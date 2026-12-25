/*
 * hv_vtouch_xhci.c - an xHCI 1.0 controller that exists only in EL2, with one permanently
 * attached full-speed USB HID device on port 1: a five-finger touch screen, plus an absolute
 * mouse that can take its place. Windows drives it with USBXHCI, USBHUB3, HIDUSB and HIDCLASS.
 *
 * Port 2 is a SuperSpeed port that never has a device. It has to exist: USBHUB3 allocates
 * "number of USB 3.0 ports * 16" bytes with WdfMemoryCreate(), which fails with
 * STATUS_INVALID_PARAMETER for 0, and then the root hub does not start (Code 10).
 *
 * All commands and transfers finish inside the trapped doorbell write. Interrupts are a level on
 * a virtual-only INTID. Every access to guest RAM goes through gr()/gw(), which push the guest's
 * cache lines out first, because EL2 maps guest RAM Non-cacheable and works on DRAM itself.
 */
#include "hv_vtouch.h"

#define VT_IPA      0x11250000ULL       /* MSDC2: unused on this board; the page is unmapped in stage 2 */
#define VT_INTID    250U                /* SPI 218, not wired to anything known; virtual only */

#define R_PORT      0x420U
#define R_PORT_SS   0x430U              /* port 2, USB 3.0, always empty */
#define R_XECP      0x500U
#define R_RT        0x600U
#define R_DB        0x800U
#define NSLOTS      4U
#define DCI_IN      3U                  /* endpoint 0x81 */

/* completion codes */
#define CC_OK       1U
#define CC_TRB      5U
#define CC_STALL    6U
#define CC_NOSLOTS  9U
#define CC_SLOTOFF  11U
#define CC_SHORT    13U
#define CC_PARAM    17U
#define CC_CTXSTATE 19U
#define CC_CRSTOP   24U
#define CC_STOPPED  26U
#define CC_STOPLEN  27U

#define TRB_IOC     (1U << 5)
#define TRB_CH      (1U << 4)
#define TRB_ISP     (1U << 2)
#define TRB_IDT     (1U << 6)
#define TRB_TYPE(w) (((w) >> 10) & 0x3FU)

enum { EP_OFF, EP_RUN, EP_HALT, EP_STOP };
enum { SL_OFF, SL_ENABLED, SL_DEFAULT, SL_ADDRESSED, SL_CONFIGURED };

struct trb  { uint32_t w[4]; };
struct ep   { uint32_t st, deq, ccs, edtla, shrt; };
struct slot {
    uint32_t st, ctx;
    struct ep ep[2];                    /* [0] = EP0, [1] = 0x81 */
    /* control transfer in progress */
    const uint8_t *src;
    uint32_t left, stall;
    uint8_t  small[36];
};

static struct {
    uint32_t cmd, sts, dnctrl, dcbaa, config;
    uint32_t cr_deq, cr_ccs, crr;
    uint32_t iman, imod, erstsz, erstba, erdp, ehb;
    uint32_t seg, idx, base, size, pcs;                     /* event ring producer */
    uint32_t s_seg, s_idx, s_base, s_size, s_pcs;           /* kept across save/restore state */
    uint32_t ped, pls, chg, pwake, pic;                     /* root port 1 */
    uint32_t ss_pls, ss_pwake, ss_pic;                      /* root port 2 */
    uint32_t line;
    struct slot slot[NSLOTS];
} x;
hv_lock_t hv_vt_lock;                   /* x and d here, g in hv_gt9110.c */

/* ------------------------------------------------------------------ guest RAM */

static uint32_t gr(uint32_t pa)
{
    if ((pa & 3U) || !hv_guest_ram(pa, 4U)) return 0;
    hv_clean_inv(pa, 4U);
    return rd32(pa);
}

static void gw(uint32_t pa, const uint32_t *v, uint32_t n)
{
    if ((pa & 3U) || !hv_guest_ram(pa, n * 4U)) return;
    hv_clean_inv(pa, n * 4U);           /* neighbours in the same line may be dirty */
    for (uint32_t i = 0; i < n; ++i) wr32(pa + i * 4U, v[i]);
    hv_clean_inv(pa, n * 4U);           /* drop a line that was fetched speculatively meanwhile */
}

static void gw_bytes(uint32_t pa, const uint8_t *s, uint32_t n)
{
    if (!n || !hv_guest_ram(pa, n)) return;
    hv_clean_inv(pa, n);
    for (uint32_t i = 0; i < n; ++i) wr8(pa + i, s[i]);
    hv_clean_inv(pa, n);
}

/* next valid TRB of a ring, following links. 0 = the ring is empty */
static int trb_get(uint32_t *deq, uint32_t *ccs, struct trb *t)
{
    for (uint32_t n = 0; n < 4U; ++n) {
        if ((*deq & 0xFU) || !hv_guest_ram(*deq, 16U)) return 0;
        hv_clean_inv(*deq, 16U);
        t->w[3] = rd32(*deq + 12U);
        if ((t->w[3] & 1U) != *ccs) return 0;
        for (uint32_t i = 0; i < 3U; ++i) t->w[i] = rd32(*deq + i * 4U);
        if (TRB_TYPE(t->w[3]) != 6U) return 1;
        *deq = t->w[0] & ~0xFU;
        if (t->w[3] & 2U) *ccs ^= 1U;
    }
    return 0;
}

/* ------------------------------------------------------------------ event ring, interrupter 0 */

static void irq_line(void)
{
    uint32_t on = (x.iman & 3U) == 3U && (x.cmd & 4U);
    if (on == x.line) return;
    x.line = on;
    hv_vgic_set_level(VT_INTID, (int)on);
}

static void irq_eval(void)
{
    if (!x.ehb && x.size && x.base + x.idx * 16U != x.erdp) {
        x.ehb = 1;
        x.iman |= 1U;
        x.sts |= 8U;                                        /* EINT */
    }
    irq_line();
}

static void ev_segment(uint32_t n)
{
    x.seg = n;
    x.idx = 0;
    x.base = gr(x.erstba + n * 16U) & ~0x3FU;
    x.size = gr(x.erstba + n * 16U + 8U) & 0xFFFFU;
}

static void ev_post(uint32_t a, uint32_t b, uint32_t c, uint32_t d)
{
    if (!(x.cmd & 1U) || !x.size) return;
    uint32_t v[4] = { a, b, c, d | x.pcs };
    gw(x.base + x.idx * 16U, v, 4U);
    if (++x.idx == x.size) {
        uint32_t n = x.seg + 1U;
        if (n >= x.erstsz) { n = 0; x.pcs ^= 1U; }
        ev_segment(n);
    }
    irq_eval();
}

static void ev_xfer(uint32_t sl, uint32_t dci, uint32_t lo, uint32_t hi, uint32_t cc, uint32_t len, uint32_t ed)
{
    ev_post(lo, hi, (cc << 24) | (len & 0xFFFFFFU), (sl << 24) | (dci << 16) | (32U << 10) | (ed << 2));
}

static void ev_port(uint32_t bits)
{
    x.chg |= bits;
    x.sts |= 0x10U;                                         /* PCD */
    ev_post(1U << 24, 0, CC_OK << 24, 34U << 10);
}

/* ------------------------------------------------------------------ USB device: descriptors */

#define LO(v) ((v) & 0xFFU)
#define HI(v) (((v) >> 8) & 0xFFU)

/* 1077 x 1723 = the 8 inch, 800 x 1280 panel in units of 0.1 mm (unit 0x11, exponent -2) */
#define FINGER \
    0x05,0x0D, 0x09,0x22, 0xA1,0x02,                    /* digitizer, finger, logical collection */ \
    0x09,0x42, 0x09,0x32, 0x15,0x00, 0x25,0x01,         /* tip switch, in range */ \
    0x75,0x01, 0x95,0x02, 0x81,0x02, \
    0x95,0x06, 0x81,0x03, \
    0x09,0x51, 0x25,0x7F, 0x75,0x08, 0x95,0x01, 0x81,0x02, /* contact identifier */ \
    0x05,0x01, 0x55,0x0E, 0x65,0x11, 0x35,0x00, 0x75,0x10, \
    0x09,0x30, 0x26,LO(VT_W-1U),HI(VT_W-1U), 0x46,LO(1077),HI(1077), 0x81,0x02, \
    0x09,0x31, 0x26,LO(VT_H-1U),HI(VT_H-1U), 0x46,LO(1723),HI(1723), 0x81,0x02, \
    0x45,0x00, 0x55,0x00, 0x65,0x00, \
    0xC0

#define RID_TOUCH   1U
#define RID_MAXCNT  2U
#define RID_MOUSE   3U
#define RID_KBD     4U
#define LEN_TOUCH   (1U + VT_MAX_CONTACTS * 6U + 3U)        /* 34 */
#define LEN_MOUSE   6U
#define LEN_KBD     9U

static const uint8_t report_desc[] = {
    0x05,0x0D, 0x09,0x04, 0xA1,0x01, 0x85,RID_TOUCH,        /* touch screen, application */
    FINGER, FINGER, FINGER, FINGER, FINGER,
    0x05,0x0D, 0x55,0x0C, 0x66,0x01,0x10,                   /* scan time, 100 us, 16 bits */
    0x47,0xFF,0xFF,0x00,0x00, 0x27,0xFF,0xFF,0x00,0x00,
    0x75,0x10, 0x95,0x01, 0x09,0x56, 0x81,0x02,
    0x45,0x00, 0x55,0x00, 0x65,0x00,
    0x09,0x54, 0x25,VT_MAX_CONTACTS, 0x75,0x08, 0x81,0x02,  /* contact count */
    0x85,RID_MAXCNT, 0x09,0x55, 0xB1,0x02,                  /* contact count maximum, feature */
    0xC0,
    0x05,0x01, 0x09,0x02, 0xA1,0x01, 0x85,RID_MOUSE,        /* mouse, absolute, one button */
    0x09,0x01, 0xA1,0x00,
    0x05,0x09, 0x19,0x01, 0x29,0x03, 0x15,0x00, 0x25,0x01, 0x95,0x03, 0x75,0x01, 0x81,0x02,
    0x95,0x01, 0x75,0x05, 0x81,0x03,
    0x05,0x01, 0x09,0x30, 0x09,0x31, 0x26,0xFF,0x7F, 0x75,0x10, 0x95,0x02, 0x81,0x02,
    0xC0, 0xC0,
    0x05,0x01, 0x09,0x06, 0xA1,0x01, 0x85,RID_KBD,          /* keyboard, application (for EL2 OSK) */
    0x05,0x07, 0x19,0xE0, 0x29,0xE7,
    0x15,0x00, 0x25,0x01, 0x75,0x01, 0x95,0x08, 0x81,0x02,  /* 8 modifier bits */
    0x95,0x01, 0x75,0x08, 0x81,0x01,                        /* reserved byte */
    0x95,0x05, 0x75,0x01, 0x05,0x08, 0x19,0x01, 0x29,0x05, 0x91,0x02, /* 5 LED bits */
    0x95,0x01, 0x75,0x03, 0x91,0x01,                        /* 3 LED padding bits */
    0x95,0x06, 0x75,0x08, 0x15,0x00, 0x25,0x65,
    0x05,0x07, 0x19,0x00, 0x29,0x65, 0x81,0x00,             /* 6-key rollover array */
    0xC0
};

/* 1209:0001 is the pid.codes test pair for devices that never leave the lab */
static const uint8_t device_desc[18] = {
    18, 1, 0x10,0x01, 0, 0, 0, 64, 0x09,0x12, 0x01,0x00, 0x00,0x01, 1, 2, 0, 1
};
static const uint8_t config_desc[34] = {
    9, 2, 34,0, 1, 1, 0, 0xC0, 0,                           /* self powered, no remote wakeup */
    9, 4, 0, 0, 1, 3, 0, 0, 0,                              /* HID, no boot protocol */
    9, 0x21, 0x11,0x01, 0, 1, 0x22, LO(sizeof report_desc), HI(sizeof report_desc),
    7, 5, 0x81, 3, 64,0, 4                                  /* interrupt IN, 64 bytes, 4 ms */
};
static const uint8_t str0[] = { 4, 3, 0x09,0x04 };
static const uint8_t str1[] = { 10, 3, 'O',0, 'n',0, 'y',0, 'x',0 };
static const uint8_t str2[] = { 26, 3, 'T',0, 'o',0, 'u',0, 'c',0, 'h',0, ' ',0,
                                'S',0, 'c',0, 'r',0, 'e',0, 'e',0, 'n',0 };

/* ------------------------------------------------------------------ HID: frames to reports */

#define FIFO        8U
#define KFIFO       32U
struct vt_kbd_ev { uint8_t mod, key; };
static struct {
    struct vt_frame q[FIFO];
    uint32_t head, n;                   /* frames not yet (fully) reported */
    struct vt_kbd_ev kq[KFIFO];
    uint32_t khead, kn;                 /* keyboard reports waiting */
    struct vt_point rep[VT_MAX_CONTACTS];
    uint32_t nrep;                      /* contacts the host believes are down */
    uint32_t mode, toggle;
    uint32_t alt, usbcfg;
} d;

static const struct vt_point *find(const struct vt_point *p, uint32_t n, uint32_t id)
{
    for (uint32_t i = 0; i < n; ++i) if (p[i].id == id) return &p[i];
    return 0;
}

static uint32_t touch_report(uint8_t *b, const struct vt_frame *f, uint32_t *whole)
{
    struct vt_point now[VT_MAX_CONTACTS];
    uint32_t nn = 0, cnt = 0;

    for (uint32_t i = 0; i < LEN_TOUCH; ++i) b[i] = 0;
    b[0] = RID_TOUCH;
    /* first everything the host knows: moved, or lifted (tip = 0 once, at the last position) */
    for (uint32_t i = 0; i < d.nrep; ++i) {
        const struct vt_point *p = find(f->p, f->n, d.rep[i].id);
        const struct vt_point *q = p ? p : &d.rep[i];
        uint8_t *c = b + 1U + 6U * cnt++;
        c[0] = p ? 3U : 0U;
        c[1] = (uint8_t)q->id;
        c[2] = (uint8_t)LO(q->x); c[3] = (uint8_t)HI(q->x);
        c[4] = (uint8_t)LO(q->y); c[5] = (uint8_t)HI(q->y);
        if (p) now[nn++] = *p;
    }
    /* then new fingers, as far as there is room; the rest goes into another report */
    *whole = 1;
    for (uint32_t i = 0; i < f->n; ++i) {
        const struct vt_point *p = &f->p[i];
        if (find(d.rep, d.nrep, p->id)) continue;
        if (cnt == VT_MAX_CONTACTS) { *whole = 0; continue; }
        uint8_t *c = b + 1U + 6U * cnt++;
        c[0] = 3U;
        c[1] = (uint8_t)p->id;
        c[2] = (uint8_t)LO(p->x); c[3] = (uint8_t)HI(p->x);
        c[4] = (uint8_t)LO(p->y); c[5] = (uint8_t)HI(p->y);
        now[nn++] = *p;
    }
    for (uint32_t i = 0; i < nn; ++i) d.rep[i] = now[i];
    d.nrep = nn;
    if (!cnt) return 0;
    b[LEN_TOUCH - 3U] = (uint8_t)LO(f->time);
    b[LEN_TOUCH - 2U] = (uint8_t)HI(f->time);
    b[LEN_TOUCH - 1U] = (uint8_t)cnt;
    return LEN_TOUCH;
}

static uint32_t mouse_report(uint8_t *b, const struct vt_frame *f)
{
    const struct vt_point *p = d.nrep ? find(f->p, f->n, d.rep[0].id) : (f->n ? &f->p[0] : 0);
    if (!p && !d.nrep) return 0;
    if (p) d.rep[0] = *p;
    d.nrep = p ? 1U : 0U;
    uint32_t mx = d.rep[0].x * 0x7FFFU / (VT_W - 1U), my = d.rep[0].y * 0x7FFFU / (VT_H - 1U);
    b[0] = RID_MOUSE;
    b[1] = p ? 1U : 0U;
    b[2] = (uint8_t)LO(mx); b[3] = (uint8_t)HI(mx);
    b[4] = (uint8_t)LO(my); b[5] = (uint8_t)HI(my);
    return LEN_MOUSE;
}

/* next input report, 0 = nothing to say */
static uint32_t next_report(uint8_t *b)
{
    static const struct vt_frame none;
    if (d.kn) {
        struct vt_kbd_ev ev = d.kq[d.khead];
        d.khead = (d.khead + 1U) % KFIFO;
        --d.kn;
        for (uint32_t i = 0; i < LEN_KBD; ++i) b[i] = 0;
        b[0] = RID_KBD;
        b[1] = ev.mod;
        b[3] = ev.key;
        return LEN_KBD;
    }
    while (d.n || d.toggle) {
        uint32_t len, whole = 1;
        if (d.toggle) {                                     /* lift everything in the old mode first */
            len = d.mode ? mouse_report(b, &none) : touch_report(b, &none, &whole);
            d.mode ^= 1U;
            d.toggle = 0;
        } else {
            const struct vt_frame *f = &d.q[d.head];
            len = d.mode ? mouse_report(b, f) : touch_report(b, f, &whole);
            if (whole) { d.head = (d.head + 1U) % FIFO; --d.n; }
        }
        if (len) return len;
    }
    return 0;
}

static void hid_reset(void)
{
    d.head = d.n = d.khead = d.kn = d.nrep = d.toggle = 0;
}

/* ------------------------------------------------------------------ transfers */

static void ep_ctx(uint32_t sl, uint32_t dci)               /* state and dequeue pointer to the guest */
{
    struct ep *e = &x.slot[sl - 1U].ep[dci == DCI_IN];
    uint32_t c = x.slot[sl - 1U].ctx + dci * 32U, v[2];
    v[0] = (gr(c) & ~7U) | e->st;
    gw(c, v, 1U);
    v[0] = e->deq | e->ccs;
    v[1] = 0;
    gw(c + 8U, v, 2U);
}

static void slot_ctx(uint32_t sl, uint32_t addr)
{
    static const uint8_t hw[] = { 0, 0, 1, 2, 3 };          /* SL_* to the context encoding */
    struct slot *s = &x.slot[sl - 1U];
    uint32_t v = ((uint32_t)hw[s->st] << 27) | addr;
    gw(s->ctx + 12U, &v, 1U);
}

/* One data TRB towards the guest. Returns the residual length */
static uint32_t data_in(struct ep *e, const struct trb *t, const uint8_t **src, uint32_t *left)
{
    uint32_t len = t->w[2] & 0x1FFFFU, n = len < *left ? len : *left;
    gw_bytes(t->w[0], *src, n);
    *src += n;
    *left -= n;
    e->edtla += n;
    if (n < len) e->shrt = 1;
    return len - n;
}

/* events a finished TRB asks for; the TRB is at e->deq */
static void trb_done(uint32_t sl, uint32_t dci, struct ep *e, const struct trb *t, uint32_t residual)
{
    uint32_t type = TRB_TYPE(t->w[3]), cc = e->shrt ? CC_SHORT : CC_OK;
    if (type == 7U) {                                       /* Event Data */
        if (t->w[3] & TRB_IOC) ev_xfer(sl, dci, t->w[0], t->w[1], cc, e->edtla, 1U);
        e->edtla = 0;
    } else if ((t->w[3] & TRB_IOC) || (residual && (t->w[3] & TRB_ISP))) {
        ev_xfer(sl, dci, e->deq, 0, residual ? CC_SHORT : cc, residual, 0);
    }
    e->deq += 16U;
}

static void usb_setup(struct slot *s, const uint8_t *q)
{
    uint32_t rt = q[0], rq = q[1], val = q[2] | ((uint32_t)q[3] << 8), len = q[6] | ((uint32_t)q[7] << 8);
    uint32_t n = 0;

    s->src = s->small;
    s->stall = 0;
    for (uint32_t i = 0; i < sizeof s->small; ++i) s->small[i] = 0;
    switch ((rt << 8) | rq) {
    case 0x8006:                                            /* GET_DESCRIPTOR */
        switch (val) {
        case 0x0100: s->src = device_desc; n = sizeof device_desc; break;
        case 0x0200: s->src = config_desc; n = sizeof config_desc; break;
        case 0x0300: s->src = str0; n = sizeof str0; break;
        case 0x0301: s->src = str1; n = sizeof str1; break;
        case 0x0302: s->src = str2; n = sizeof str2; break;
        default:     s->stall = 1; break;                   /* qualifier, BOS, OS string 0xEE */
        }
        break;
    case 0x8106:                                            /* GET_DESCRIPTOR, interface */
        if (val == 0x2200)      { s->src = report_desc; n = sizeof report_desc; }
        else if (val == 0x2100) { s->src = config_desc + 18; n = 9; }
        else s->stall = 1;
        break;
    case 0x8000: s->small[0] = 1; n = 2; break;             /* GET_STATUS: self powered */
    case 0x8100: case 0x8200: n = 2; break;
    case 0x8008: s->small[0] = (uint8_t)d.usbcfg; n = 1; break;
    case 0x810A: n = 1; break;                              /* GET_INTERFACE */
    case 0x0009:                                            /* SET_CONFIGURATION */
        if (val > 1U) { s->stall = 1; break; }
        d.usbcfg = val;
        hid_reset();
        break;
    case 0x010B: s->stall = val != 0U; break;               /* SET_INTERFACE */
    case 0x0001: case 0x0101: case 0x0201:                  /* CLEAR_FEATURE */
    case 0x0003: case 0x0103: case 0x0203:                  /* SET_FEATURE */
    case 0x210A: case 0x210B: case 0x2109:                  /* SET_IDLE, SET_PROTOCOL, SET_REPORT */
        break;
    case 0xA102: n = 1; break;                              /* GET_IDLE */
    case 0xA103: s->small[0] = 1; n = 1; break;             /* GET_PROTOCOL: report */
    case 0xA101:                                            /* GET_REPORT */
        s->small[0] = (uint8_t)val;
        if (val == (0x0300U | RID_MAXCNT))      { s->small[1] = VT_MAX_CONTACTS; n = 2; }
        else if (val == (0x0100U | RID_TOUCH))  n = LEN_TOUCH;
        else if (val == (0x0100U | RID_MOUSE))  n = LEN_MOUSE;
        else if (val == (0x0100U | RID_KBD))    n = LEN_KBD;
        else s->stall = 1;
        break;
    default:
        s->stall = 1;
        break;
    }
    s->left = n < len ? n : len;
}

static void halt(uint32_t sl, struct ep *e, uint32_t residual, uint32_t cc)
{
    e->st = EP_HALT;
    ep_ctx(sl, 1U);
    ev_xfer(sl, 1U, e->deq, 0, cc, residual, 0);
}

static void run_control(uint32_t sl)
{
    struct slot *s = &x.slot[sl - 1U];
    struct ep *e = &s->ep[0];
    struct trb t;

    for (uint32_t n = 0; n < 512U && e->st == EP_RUN && trb_get(&e->deq, &e->ccs, &t); ++n) {
        uint32_t type = TRB_TYPE(t.w[3]), len = t.w[2] & 0x1FFFFU, residual = 0;
        switch (type) {
        case 2U: {                                          /* Setup */
            uint8_t q[8];
            if (!(t.w[3] & TRB_IDT) || len != 8U) { halt(sl, e, len, CC_TRB); return; }
            for (uint32_t i = 0; i < 8U; ++i) q[i] = (uint8_t)(t.w[i / 4U] >> ((i & 3U) * 8U));
            e->edtla = e->shrt = 0;
            usb_setup(s, q);
            break;
        }
        case 1U: case 3U:                                   /* Normal, Data */
            if (s->stall) { halt(sl, e, len, CC_STALL); return; }
            if (type == 1U || (t.w[3] & (1U << 16))) residual = data_in(e, &t, &s->src, &s->left);
            else e->edtla += len;                           /* OUT data: nothing here needs it */
            break;
        case 4U:                                            /* Status */
            if (s->stall) { halt(sl, e, 0, CC_STALL); return; }
            e->shrt = 0;
            break;
        case 7U: case 8U:                                   /* Event Data, No Op */
            break;
        default:
            halt(sl, e, len, CC_TRB);
            return;
        }
        trb_done(sl, 1U, e, &t, residual);
    }
}

static void run_input(uint32_t sl)
{
    struct slot *s = &x.slot[sl - 1U];
    struct ep *e = &s->ep[1];
    struct trb t;
    uint8_t b[LEN_TOUCH];

    while (e->st == EP_RUN && (x.cmd & 1U) && (d.kn || d.n || d.toggle) && trb_get(&e->deq, &e->ccs, &t)) {
        const uint8_t *src = b;
        uint32_t left = next_report(b), more = 1;
        if (!left) return;
        e->edtla = e->shrt = 0;
        for (uint32_t n = 0; more && n < 64U && trb_get(&e->deq, &e->ccs, &t); ++n) {
            uint32_t residual = 0;
            more = t.w[3] & TRB_CH;
            if (TRB_TYPE(t.w[3]) == 1U) residual = data_in(e, &t, &src, &left);
            trb_done(sl, DCI_IN, e, &t, residual);
        }
    }
}

static void run_inputs(void)
{
    for (uint32_t i = 1U; i <= NSLOTS; ++i) {
        if (x.slot[i - 1U].st == SL_CONFIGURED && x.slot[i - 1U].ep[1].st == EP_RUN) { run_input(i); return; }
    }
}

/* ------------------------------------------------------------------ commands */

static void input_users(void)                               /* poll the panel only while someone listens */
{
    for (uint32_t i = 0; i < NSLOTS; ++i) {
        if (x.slot[i].ep[1].st != EP_OFF) { hv_gt9110_start(); return; }
    }
    hv_gt9110_stop();
}

static void slot_off(struct slot *s)
{
    s->st = SL_OFF;
    s->ep[0].st = s->ep[1].st = EP_OFF;
}

static void load_ep(uint32_t sl, uint32_t in, uint32_t dci) /* input context to output context, running */
{
    struct ep *e = &x.slot[sl - 1U].ep[dci == DCI_IN];
    uint32_t c = in + (dci + 1U) * 32U, v[5];
    for (uint32_t i = 0; i < 5U; ++i) v[i] = gr(c + i * 4U);
    e->deq = v[2] & ~0xFU;
    e->ccs = v[2] & 1U;
    e->edtla = e->shrt = 0;
    e->st = EP_RUN;
    v[0] = (v[0] & ~7U) | EP_RUN;
    gw(x.slot[sl - 1U].ctx + dci * 32U, v, 5U);
}

static uint32_t cmd_address(uint32_t sl, uint32_t in, uint32_t bsr)
{
    struct slot *s = &x.slot[sl - 1U];
    uint32_t v[4];
    if (s->st != SL_ENABLED && (s->st != SL_DEFAULT || bsr)) return CC_CTXSTATE;
    s->ctx = gr(x.dcbaa + sl * 8U) & ~0x3FU;
    if ((gr(in + 4U) & 3U) != 3U || !hv_guest_ram(s->ctx, 32U * 32U)) return CC_PARAM;
    for (uint32_t i = 0; i < 4U; ++i) v[i] = gr(in + 32U + i * 4U);
    s->st = bsr ? SL_DEFAULT : SL_ADDRESSED;
    gw(s->ctx, v, 3U);
    slot_ctx(sl, bsr ? 0U : sl);
    load_ep(sl, in, 1U);
    return CC_OK;
}

static uint32_t cmd_configure(uint32_t sl, uint32_t in, uint32_t dc)
{
    struct slot *s = &x.slot[sl - 1U];
    uint32_t drop, add;
    if (s->st < SL_ADDRESSED) return CC_CTXSTATE;
    drop = dc ? ~3U : gr(in);
    add  = dc ? 0U : gr(in + 4U);
    if (add & ~(1U | (1U << DCI_IN))) return CC_PARAM;      /* the device has one endpoint */
    if ((add & (1U << DCI_IN)) && ((gr(in + (DCI_IN + 1U) * 32U + 4U) >> 3) & 7U) != 7U) return CC_PARAM;
    if ((drop | add) & (1U << DCI_IN)) {
        if (s->ep[1].st != EP_OFF) { s->ep[1].st = EP_OFF; ep_ctx(sl, DCI_IN); }
        hid_reset();
    }
    if (add & (1U << DCI_IN)) load_ep(sl, in, DCI_IN);
    if (add & 1U) {
        uint32_t v = gr(in + 32U);
        gw(s->ctx, &v, 1U);                                 /* context entries */
    }
    s->st = s->ep[1].st != EP_OFF ? SL_CONFIGURED : SL_ADDRESSED;
    slot_ctx(sl, sl);
    return CC_OK;
}

static uint32_t cmd_evaluate(uint32_t sl, uint32_t in)
{
    struct slot *s = &x.slot[sl - 1U];
    uint32_t add = gr(in + 4U), v;
    if (s->st < SL_DEFAULT) return CC_CTXSTATE;
    if (add & 1U) {
        v = (gr(s->ctx + 4U) & ~0xFFFFU) | (gr(in + 36U) & 0xFFFFU);        /* max exit latency */
        gw(s->ctx + 4U, &v, 1U);
        v = (gr(s->ctx + 8U) & 0x3FFFFFU) | (gr(in + 40U) & ~0x3FFFFFU);    /* interrupter target */
        gw(s->ctx + 8U, &v, 1U);
    }
    if (add & 2U) {
        v = (gr(s->ctx + 36U) & 0xFFFFU) | (gr(in + 68U) & ~0xFFFFU);       /* EP0 packet size */
        gw(s->ctx + 36U, &v, 1U);
    }
    return CC_OK;
}

static uint32_t cmd_stop(uint32_t sl, uint32_t dci)
{
    struct ep *e = &x.slot[sl - 1U].ep[dci == DCI_IN];
    struct trb t;
    if (e->st != EP_RUN) return CC_CTXSTATE;
    /* USBXHCI waits for a transfer event that says where the ring stopped */
    if (trb_get(&e->deq, &e->ccs, &t)) ev_xfer(sl, dci, e->deq, 0, CC_STOPPED, t.w[2] & 0x1FFFFU, 0);
    else                               ev_xfer(sl, dci, e->deq, 0, CC_STOPLEN, 0, 0);
    e->st = EP_STOP;
    ep_ctx(sl, dci);
    return CC_OK;
}

static uint32_t command(const struct trb *t, uint32_t *sl)
{
    uint32_t type = TRB_TYPE(t->w[3]), in = t->w[0] & ~0xFU, dci = (t->w[3] >> 16) & 0x1FU;
    struct slot *s;

    *sl = t->w[3] >> 24;
    if (type == 23U) { *sl = 0; return CC_OK; }             /* No Op */
    if (type == 9U) {                                       /* Enable Slot */
        for (uint32_t i = 0; i < NSLOTS && i < (x.config & 0xFFU); ++i) {
            if (x.slot[i].st != SL_OFF) continue;
            x.slot[i].st = SL_ENABLED;
            *sl = i + 1U;
            return CC_OK;
        }
        *sl = 0;
        return CC_NOSLOTS;
    }
    if (type < 10U || type > 17U) return CC_TRB;
    if (*sl == 0U || *sl > NSLOTS || x.slot[*sl - 1U].st == SL_OFF) return CC_SLOTOFF;
    s = &x.slot[*sl - 1U];
    if (type >= 14U && type <= 16U && dci != 1U && dci != DCI_IN) return CC_PARAM;

    switch (type) {
    case 10U:                                               /* Disable Slot */
        slot_off(s);
        return CC_OK;
    case 11U: return cmd_address(*sl, in, (t->w[3] >> 9) & 1U);
    case 12U: return cmd_configure(*sl, in, (t->w[3] >> 9) & 1U);
    case 13U: return cmd_evaluate(*sl, in);
    case 14U: {                                             /* Reset Endpoint */
        struct ep *e = &s->ep[dci == DCI_IN];
        if (e->st != EP_HALT) return CC_CTXSTATE;
        e->st = EP_STOP;
        ep_ctx(*sl, dci);
        return CC_OK;
    }
    case 15U: return cmd_stop(*sl, dci);
    case 16U: {                                             /* Set TR Dequeue Pointer */
        struct ep *e = &s->ep[dci == DCI_IN];
        if (e->st != EP_STOP) return CC_CTXSTATE;
        e->deq = in;
        e->ccs = t->w[0] & 1U;
        e->edtla = e->shrt = 0;
        ep_ctx(*sl, dci);
        return CC_OK;
    }
    default:                                                /* 17: Reset Device */
        if (s->st < SL_ADDRESSED) return CC_CTXSTATE;
        if (s->ep[1].st != EP_OFF) { s->ep[1].st = EP_OFF; ep_ctx(*sl, DCI_IN); }
        s->st = SL_DEFAULT;
        slot_ctx(*sl, 0);
        d.usbcfg = 0;
        hid_reset();
        return CC_OK;
    }
}

static void run_commands(void)
{
    struct trb t;
    x.crr = 1;
    for (uint32_t n = 0; n < 256U && trb_get(&x.cr_deq, &x.cr_ccs, &t); ++n) {
        uint32_t sl, cc = command(&t, &sl), at = x.cr_deq;
        x.cr_deq += 16U;
        ev_post(at, 0, cc << 24, (sl << 24) | (33U << 10));
    }
    input_users();
}

/* ------------------------------------------------------------------ registers */

static void port_reset_state(void)
{
    x.ped = 0;
    x.pls = 7U;                                             /* Polling: attached, not reset yet */
    x.chg = 1U << 17;                                       /* CSC */
    x.pwake = x.pic = 0;
    x.ss_pls = 5U;                                          /* RxDetect: empty */
    x.ss_pwake = x.ss_pic = 0;
}

static void hc_reset(void)
{
    x.cmd = 0; x.sts = 1U;                                  /* HCH */
    x.dnctrl = x.dcbaa = x.config = 0;
    x.cr_deq = x.cr_ccs = x.crr = 0;
    x.iman = 0; x.imod = 4000U;
    x.erstsz = x.erstba = x.erdp = x.ehb = 0;
    x.seg = x.idx = x.base = x.size = 0; x.pcs = 1U;
    x.s_size = 0;
    for (uint32_t i = 0; i < NSLOTS; ++i) slot_off(&x.slot[i]);
    port_reset_state();
    d.usbcfg = 0;
    hid_reset();
    irq_line();
    input_users();
}

static uint32_t portsc(void)
{
    return 1U | (x.ped << 1) | (x.pls << 5) | (1U << 9) | (1U << 10)        /* CCS, PP, full speed */
         | (x.pic << 14) | x.chg | x.pwake | (1U << 30);                    /* DR: not removable */
}

static void portsc_write(uint32_t v)
{
    x.chg &= ~(v & 0x00FE0000U);
    x.pwake = v & 0x0E000000U;
    x.pic = (v >> 14) & 3U;
    if (v & 0x10U) {                                        /* PR: done at once */
        x.ped = 1U;
        x.pls = 0;
        d.usbcfg = 0;
        hid_reset();
        ev_port(1U << 21);
        return;
    }
    if (v & 2U) {                                           /* PED: write 1 disables */
        x.ped = 0;
        x.pls = 7U;
        return;
    }
    if (v & (1U << 16)) {                                   /* LWS */
        uint32_t want = (v >> 5) & 0xFU;
        if (want == 3U && x.ped && x.pls == 0U) x.pls = 3U;
        else if (want == 15U && x.pls == 3U) x.pls = 15U;
        else if (want == 0U && (x.pls == 15U || x.pls == 3U)) {
            x.pls = 0;
            ev_port(1U << 22);                              /* PLC: back in U0 */
        }
    }
}

static uint32_t portsc_ss(void) { return (x.ss_pls << 5) | (1U << 9) | (x.ss_pic << 14) | x.ss_pwake; }

static void portsc_ss_write(uint32_t v)                     /* no device: a reset does nothing */
{
    x.ss_pwake = v & 0x0E000000U;
    x.ss_pic = (v >> 14) & 3U;
    if ((v & (1U << 16)) && ((v >> 5) & 0xFU) == 4U) x.ss_pls = 4U;     /* disabled */
    if ((v & (1U << 16)) && ((v >> 5) & 0xFU) == 5U) x.ss_pls = 5U;     /* enabled again */
}

static uint32_t vt_rd(uint32_t off, uint32_t bytes)
{
    uint32_t v = 0;
    (void)bytes;
    switch (off & ~3U) {
    case 0x00: v = 0x01000020U; break;                      /* version 1.00, operational at 0x20 */
    case 0x04: v = (2U << 24) | (1U << 8) | NSLOTS; break;  /* 2 ports, 1 interrupter */
    case 0x08: v = 1U << 4; break;                          /* event ring: up to 2 segments, no scratchpad */
    case 0x10: v = ((R_XECP / 4U) << 16) | 1U; break;       /* 64-bit addresses, 32-byte contexts */
    case 0x14: v = R_DB; break;
    case 0x18: v = R_RT; break;
    case 0x20: v = x.cmd; break;
    case 0x24: v = x.sts; break;
    case 0x28: v = 1U; break;                               /* 4 KiB pages */
    case 0x34: v = x.dnctrl; break;
    case 0x38: v = x.crr << 3; break;
    case 0x50: v = x.dcbaa; break;
    case 0x58: v = x.config; break;
    case R_PORT: v = portsc(); break;
    case R_PORT_SS: v = portsc_ss(); break;
    case R_XECP:       v = 0x02000402U; break;              /* Supported Protocol 2.0, next at +0x10 */
    case R_XECP + 0x10U: v = 0x03000002U; break;            /* Supported Protocol 3.0, last capability */
    case R_XECP + 4U: case R_XECP + 0x14U: v = 0x20425355U; break;      /* "USB " */
    case R_XECP + 8U:  v = 0x00000101U; break;              /* port 1, one port */
    case R_XECP + 0x18U: v = 0x00000102U; break;            /* port 2, one port */
    case R_RT: v = (uint32_t)(hv_cntpct() / 1625U) & 0x3FFFU; break;        /* MFINDEX, 125 us */
    case R_RT + 0x20U: v = x.iman; break;
    case R_RT + 0x24U: v = x.imod; break;
    case R_RT + 0x28U: v = x.erstsz; break;
    case R_RT + 0x30U: v = x.erstba; break;
    case R_RT + 0x38U: v = x.erdp | (x.ehb << 3); break;
    default: break;
    }
    return v >> ((off & 3U) * 8U);
}

static void vt_wr(uint32_t off, uint32_t v, uint32_t bytes)
{
    if (bytes != 4U || (off & 3U)) return;                  /* USBXHCI has byte writes only for USBLEGSUP */
    if (off > R_DB && off <= R_DB + NSLOTS * 4U) {
        uint32_t sl = (off - R_DB) / 4U, dci = v & 0xFFU;
        struct slot *s = &x.slot[sl - 1U];
        if (!(x.cmd & 1U) || s->st < SL_DEFAULT || (dci != 1U && dci != DCI_IN)) return;
        struct ep *e = &s->ep[dci == DCI_IN];
        if (e->st == EP_STOP) { e->st = EP_RUN; ep_ctx(sl, dci); }
        if (dci == 1U) run_control(sl); else run_input(sl);
        return;
    }
    switch (off) {
    case 0x20:                                              /* USBCMD */
        if (v & 2U) { hc_reset(); return; }
        if (v & 0x100U) {                                   /* save state */
            x.s_seg = x.seg; x.s_idx = x.idx; x.s_base = x.base; x.s_size = x.size; x.s_pcs = x.pcs;
        }
        if ((v & 0x200U) && x.s_size) {                     /* restore state */
            x.seg = x.s_seg; x.idx = x.s_idx; x.base = x.s_base; x.size = x.s_size; x.pcs = x.s_pcs;
        }
        {
            uint32_t was = x.cmd & 1U;
            x.cmd = v & 0xC0DU;
            if (x.cmd & 1U) x.sts &= ~1U; else { x.sts |= 1U; x.crr = 0; }
            if (!was && (x.cmd & 1U) && x.chg) ev_port(0);
        }
        irq_eval();
        break;
    case 0x24: x.sts &= ~(v & 0x41CU); break;
    case 0x34: x.dnctrl = v & 0xFFFFU; break;
    case 0x38:                                              /* CRCR */
        if (v & 6U) {                                       /* stop or abort: the ring is always idle here */
            if (x.crr) { x.crr = 0; ev_post(x.cr_deq, 0, CC_CRSTOP << 24, 33U << 10); }
        } else if (!x.crr) {
            x.cr_deq = v & ~0x3FU;
            x.cr_ccs = v & 1U;
        }
        break;
    case 0x50: x.dcbaa = v & ~0x3FU; break;
    case 0x58: x.config = v & 0xFFU; break;
    case R_PORT: portsc_write(v); break;
    case R_PORT_SS: portsc_ss_write(v); break;
    case R_RT + 0x20U:
        x.iman = (x.iman & ~2U & ~(v & 1U)) | (v & 2U);
        irq_line();
        break;
    case R_RT + 0x24U: x.imod = v; break;
    case R_RT + 0x28U: x.erstsz = v & 0xFFFFU; break;
    case R_RT + 0x30U:
        x.erstba = v & ~0x3FU;
        x.pcs = 1U;
        ev_segment(0);
        break;
    case R_RT + 0x38U:
        x.erdp = v & ~0xFU;
        if (v & 8U) x.ehb = 0;
        irq_eval();
        break;
    case R_DB:
        if (x.cmd & 1U) run_commands();
        break;
    default:
        break;
    }
}

/* ------------------------------------------------------------------ interface */

static uint32_t vt_rd_l(uint32_t off, uint32_t bytes)
{
    hv_lock(&hv_vt_lock);
    uint32_t v = vt_rd(off, bytes);
    hv_unlock(&hv_vt_lock);
    return v;
}
static void vt_wr_l(uint32_t off, uint32_t v, uint32_t bytes)
{
    hv_lock(&hv_vt_lock);
    vt_wr(off, v, bytes);
    hv_unlock(&hv_vt_lock);
}

int hv_vtouch_mmio(struct hv_regs *regs, uint64_t ipa, uint32_t esr)
{
    if (ipa < VT_IPA || ipa >= VT_IPA + 0x1000ULL) return 0;
    return hv_mmio_emulate(regs, esr, (uint32_t)(ipa - VT_IPA), vt_rd_l, vt_wr_l);
}

/* From hv_gt9110_timer(), with hv_vt_lock held; the same goes for hv_vtouch_toggle_mode() */
void hv_vtouch_frame(const struct vt_frame *f)
{
    if (!d.usbcfg) return;
    /* the host is slow: overwrite the last entry, so the newest state always arrives */
    uint32_t at = (d.head + (d.n == FIFO ? FIFO - 1U : d.n++)) % FIFO;
    uint32_t *to = (uint32_t *)&d.q[at];
    const uint32_t *from = (const uint32_t *)f;
    for (uint32_t i = 0; i < sizeof *f / 4U; ++i) to[i] = from[i];      /* the HV has no memcpy */
    run_inputs();
}

void hv_vtouch_toggle_mode(void)
{
    d.toggle ^= 1U;
    run_inputs();
}

void hv_vtouch_key_report(uint8_t mod, uint8_t key)
{
    if (!d.usbcfg) return;
    if (d.kn == KFIFO) {
        d.khead = (d.khead + 1U) % KFIFO;
        --d.kn;
    }
    uint32_t at = (d.khead + d.kn++) % KFIFO;
    d.kq[at].mod = mod;
    d.kq[at].key = key;
    run_inputs();
}

void hv_vtouch_init(void)
{
    d.mode = VT_MODE_TOUCH;
    hc_reset();
    hv_vgic_own_virtual(VT_INTID);
    hv_s2_unmap_page(VT_IPA);
}
