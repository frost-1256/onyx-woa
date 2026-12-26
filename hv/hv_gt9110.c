/*
 * hv_gt9110.c - Goodix GT9110 on I2C1, driven from the EL2 timer.
 *
 * Nothing here waits for the bus: every step starts one transfer, arms the timer for the time
 * the transfer needs, and returns to the guest. A chip that does not answer costs one register
 * read per retry and can never hang the machine.
 *
 *   I2C1 0x11008000, SDA GPIO 59, SCL GPIO 60 (mode 1)     RST GPIO 4     INT GPIO 5
 *   AVDD28 = MT6357 VLDO28, 2.8 V                          address 0x5D (INT low while RST rises),
 *                                                          0x14 is tried if nothing answers there
 */
#include "hv_vtouch.h"

#define I2C         0x11008000ULL
#define I_DATA      (I2C + 0x00)
#define I_SLAVE     (I2C + 0x04)
#define I_MASK      (I2C + 0x08)
#define I_STAT      (I2C + 0x0C)
#define I_CONTROL   (I2C + 0x10)
#define I_XLEN      (I2C + 0x14)
#define I_XACLEN    (I2C + 0x18)
#define I_DELAY     (I2C + 0x1C)
#define I_TIMING    (I2C + 0x20)
#define I_START     (I2C + 0x24)
#define I_EXTCONF   (I2C + 0x28)
#define I_FIFOCLR   (I2C + 0x38)
#define I_IOCFG     (I2C + 0x40)
#define I_HS        (I2C + 0x48)
#define I_SOFTRST   (I2C + 0x50)
#define I_DCM       (I2C + 0x54)
#define I_XLENAUX   (I2C + 0x6C)
#define I_CLKDIV    (I2C + 0x70)
#define I_HLRATIO   (I2C + 0x74)

#define TOP_UPDATE   0x10000004ULL
#define TOP_CFG7_SET 0x100000B4ULL          /* i2c_sel [2:0], gate 7, update bit 28 */
#define TOP_CFG7_CLR 0x100000B8ULL
#define IFR_CG3_CLR  0x100010C4ULL          /* bit 25 = I2C1 clock on */
#define GPIO         0x10005000ULL
#define VLDO28_CON0  0x1B32U
#define VLDO28_ANA   0x1C24U                /* [9:8] 1 = 2.8 V, 3 = 3.0 V */
#define MT6357_TOPSTATUS 0x0024U            /* active-low: bit 1 = PWRKEY, bit 3 = HOMEKEY (Vol-) */
#define KP_MEM1      0x10010004ULL          /* bit 0 = 0 while Volume Up is held */

#define PIN_RST     4U
#define PIN_INT     5U
#define GT_ID       0x8140U
#define GT_STATUS   0x814EU                 /* bit 7 ready, [3:0] contacts; 8 bytes per contact from 0x814F */

#define POLL_US     8000U                   /* 125 Hz */
#define BYTE_US     92U                     /* 9 bits at 97.5 kHz */
#define MAX_ERRORS  5U
#define VOLUP_HOLD  (2000000U / POLL_US)    /* hold Volume Up for 2 s: touch <-> mouse */

/* Panel mounting. The stock DTB has swap-x2y = 0 and Linux needs no inversion either. */
#define GT_SWAP_XY  0
#define GT_FLIP_X   0
#define GT_FLIP_Y   0

enum { S_OFF, S_POWER, S_RST_HIGH, S_INT_FREE, S_ID, S_POLL, S_STATUS, S_POINT, S_CLEAR };

static struct {
    uint32_t st, addr, errors, waited, combo;
    uint32_t rlen, want, got;               /* transfer in flight; contacts in this frame, read so far */
    uint32_t btn_div;
    uint8_t  btn_mask;                      /* bit 0 = Vol+, bit 1 = Vol- */
    uint8_t  pwr_down;                      /* physical Power button currently held */
    uint8_t  pwr_long_sent;                 /* long-press power-down already emitted */
    uint32_t pwr_ticks;                     /* 32 ms ticks Power button has been held */
    uint64_t t0;
    struct vt_frame f;
    uint32_t down;                          /* contacts in the last delivered frame */
} g;

static void next(uint32_t st, uint32_t us) { g.st = st; hv_timer_arm(HV_TMR_TOUCH, us); }

/* ---------- GPIO, PMIC ---------- */
static void pin_out(uint32_t pin, uint32_t high)
{
    wr32(GPIO + (high ? 0xA4U : 0xA8U), 1U << pin);
    clr32(GPIO + 0x1E0U, 7U << (pin * 3U));                 /* mode 0 = GPIO; pins 0..9 */
    wr32(GPIO + 0x144U, 1U << pin);
}

static void pmic_update(uint32_t adr, uint32_t mask, uint32_t val)
{
    hv_pwrap_update((uint16_t)adr, (uint16_t)mask, (uint16_t)val);
}

/* ---------- I2C1, FIFO mode, up to 8 bytes each way ---------- */
static void i2c_init(void)
{
    wr32(TOP_CFG7_CLR, 0x87U);
    wr32(TOP_CFG7_SET, 0x02U);                              /* 124.8 MHz */
    wr32(TOP_UPDATE, 1U << 28);
    wr32(IFR_CG3_CLR, 1U << 25);
    wr32(GPIO + 0x230U, (rd32(GPIO + 0x230U) & ~(7U << 27)) | (1U << 27));  /* GPIO 59 = SDA1 */
    wr32(GPIO + 0x240U, (rd32(GPIO + 0x240U) & ~7U) | 1U);                  /* GPIO 60 = SCL1 */
    hv_dsb();
    wr16(I_SOFTRST, 1U);
    wr16(I_IOCFG,   0x0003U);                               /* open drain */
    wr16(I_DCM,     0U);                                    /* no clock gating, as in Linux */
    wr16(I_CLKDIV,  4U);                                    /* 24.96 MHz */
    wr16(I_TIMING,  0x0418U);                               /* 100 kHz, the stock speed of this bus */
    wr16(I_HS,      0U);
    wr16(I_HLRATIO, 0x00C3U);
    wr16(I_EXTCONF, 0x8001U);
    wr16(I_DELAY,   2U);
    wr16(I_MASK,    0U);                                    /* polled; INTID 61 stays silent */
}

/* start: write a register address (and one byte if rlen == 0), then read rlen bytes */
static void i2c_start(uint32_t reg, uint32_t rlen, uint32_t st)
{
    wr16(I_STAT, 0x1FU);
    wr16(I_FIFOCLR, 1U);
    wr16(I_SLAVE, g.addr << 1);
    wr16(I_CONTROL, rlen ? 0x003AU : 0x0028U);              /* ACK error, clock stretch, [DIR_CHANGE, RS] */
    wr16(I_XLEN, rlen ? 2U : 3U);
    wr16(I_XLENAUX, rlen);
    wr16(I_XACLEN, rlen ? 2U : 1U);
    wr16(I_DATA, reg >> 8);
    wr16(I_DATA, reg & 0xFFU);
    if (!rlen) wr16(I_DATA, 0U);
    hv_dsb();
    wr16(I_START, 1U);
    g.rlen = rlen;
    g.waited = 0;
    next(st, (rlen ? 4U + rlen : 4U) * BYTE_US + 100U);
}

/* 1 = done, 0 = still running (timer armed again), -1 = failed */
static int i2c_result(uint8_t *buf)
{
    uint32_t s = rd16(I_STAT);
    if (s & 0x0EU) return -1;                               /* no ACK, arbitration lost */
    if (!(s & 1U)) {
        if (++g.waited > 40U) return -1;                    /* 8 ms: clock held low by the chip */
        hv_timer_arm(HV_TMR_TOUCH, 200U);
        return 0;
    }
    for (uint32_t i = 0; i < g.rlen; ++i) buf[i] = (uint8_t)rd16(I_DATA);
    wr16(I_STAT, 0x1FU);
    return 1;
}

/* ---------- frames ---------- */
static void add_point(const uint8_t *p)                     /* id, x (LE), y (LE), size (LE) */
{
    uint32_t x = p[1] | ((uint32_t)p[2] << 8), y = p[3] | ((uint32_t)p[4] << 8);
#if GT_SWAP_XY
    uint32_t t = x; x = y; y = t;
#endif
    if (x >= VT_W) x = VT_W - 1U;
    if (y >= VT_H) y = VT_H - 1U;
#if GT_FLIP_X
    x = VT_W - 1U - x;
#endif
#if GT_FLIP_Y
    y = VT_H - 1U - y;
#endif
    g.f.p[g.f.n++] = (struct vt_point){ p[0] & 0x0FU, x, y };
}

static void deliver(void)
{
    /* Ignore accidental touches while display backlight is off (Modern Standby) */
    if (hv_ec_get_bl_pct() == 0U) {
        g.f.n = 0;
        if (g.down) {
            g.f.time = (uint32_t)(hv_cntpct() / 1300U);
            hv_vtouch_frame(&g.f);
            g.down = 0;
        }
        return;
    }
    g.f.time = (uint32_t)(hv_cntpct() / 1300U);
    hv_osk_filter(&g.f);
    if (g.f.n || g.down) hv_vtouch_frame(&g.f);
    g.down = g.f.n;
}

static void poll_again(void)
{
    uint64_t used = (hv_cntpct() - g.t0) / 13U;
    next(S_POLL, used + 1000U < POLL_US ? POLL_US - (uint32_t)used : 1000U);
}

static void failed(void)
{
    i2c_init();
    if (g.st != S_ID && ++g.errors < MAX_ERRORS) { next(S_POLL, POLL_US); return; }
    g.f.n = 0;                                              /* never leave a finger stuck on the screen */
    deliver();
    g.errors = 0;
    next(S_POWER, 1000000U);                                /* reset the chip, one try per second */
}

/* Poll physical Vol+ (KP_MEM1 bit 0), Vol- (MT6357 bit 3), and Power (MT6357 bit 1) every ~32 ms */
static void check_buttons(void)
{
    if ((++g.btn_div & 3U) != 0U) return;

    uint8_t cur = 0U;
    uint8_t pwr = 0U;
    if ((rd32(KP_MEM1) & 1U) == 0U) cur |= 0x01U;           /* Volume Up */
    uint16_t top = 0xFFFFU;
    if (hv_pwrap_read(MT6357_TOPSTATUS, &top)) {
        if ((top & (1U << 3)) == 0U) cur |= 0x02U;          /* Volume Down */
        if ((top & (1U << 1)) == 0U) pwr = 1U;              /* Power Button (PWRKEY) */
    }

    if (cur != g.btn_mask) {
        g.btn_mask = cur;
        /* Send HID Consumer Control (bit 0 = Vol+, bit 1 = Vol-); suppress during 2-key combo */
        hv_vtouch_consumer((cur == 0x03U) ? 0U : cur);
    }

    /* Physical Power button: short press -> Sleep/Wake (Modern Standby), 2.5s hold -> Power Down */
    if (pwr) {
        if (!g.pwr_down) {
            g.pwr_down = 1U;
            g.pwr_ticks = 0U;
            g.pwr_long_sent = 0U;
        } else if (!g.pwr_long_sent && ++g.pwr_ticks >= 78U) { /* ~2.5 s */
            g.pwr_long_sent = 1U;
            hv_vtouch_sysctrl(0x01U);                       /* System Power Down */
            hv_vtouch_sysctrl(0x00U);
        }
    } else if (g.pwr_down) {
        g.pwr_down = 0U;
        if (!g.pwr_long_sent) {
            if (hv_ec_get_bl_pct() == 0U) {
                /* Screen is asleep: wake Windows Modern Standby + USB host */
                hv_vtouch_sysctrl(0x04U);                   /* System Wake Up */
                hv_vtouch_sysctrl(0x00U);
                hv_vtouch_key_report(0x02U, 0x00U);         /* harmless LShift tap to ensure display wake */
                hv_vtouch_key_report(0x00U, 0x00U);
            } else {
                /* Screen is awake: enter Windows Modern Standby (Sleep) */
                hv_vtouch_sysctrl(0x02U);                   /* System Sleep */
                hv_vtouch_sysctrl(0x00U);
            }
        }
        g.pwr_ticks = 0U;
        g.pwr_long_sent = 0U;
    }

    /* Hold Vol+ AND Vol- together for 2 s to toggle touch <-> mouse fallback */
    if (cur == 0x03U) {
        if (++g.combo == (VOLUP_HOLD / 4U)) hv_vtouch_toggle_mode();
    } else {
        g.combo = 0U;
    }
}

static void touch_step(void)
{
    uint8_t b[8] = { 0 };
    int r;

    switch (g.st) {
    case S_POWER:
        pmic_update(VLDO28_ANA, 0x300U, 0x100U);
        pmic_update(VLDO28_CON0, 1U, 1U);
        pin_out(PIN_INT, 0);
        pin_out(PIN_RST, 0);
        next(S_RST_HIGH, 20000U);
        break;
    case S_RST_HIGH:                                        /* INT low here selects address 0x5D */
        wr32(GPIO + 0xA4U, 1U << PIN_RST);
        next(S_INT_FREE, 60000U);
        break;
    case S_INT_FREE:
        wr32(GPIO + 0x148U, 1U << PIN_INT);                 /* INT is the chip's output again */
        i2c_init();
        g.addr = 0x5DU;
        i2c_start(GT_ID, 6U, S_ID);
        break;
    case S_ID:
        r = i2c_result(b);
        if (r == 0) return;
        if (r < 0 && g.addr == 0x5DU) {                     /* the chip saw INT high at reset */
            i2c_init();
            g.addr = 0x14U;
            i2c_start(GT_ID, 6U, S_ID);
            return;
        }
        if (r < 0 || b[0] != '9' || b[1] != '1') { failed(); return; }
        i2c_start(GT_STATUS, 0U, S_CLEAR);
        break;
    case S_POLL:
        check_buttons();
        g.t0 = hv_cntpct();
        g.f.n = 0;
        i2c_start(GT_STATUS, 8U, S_STATUS);                 /* status and all of contact 0 at once */
        break;
    case S_STATUS:
        r = i2c_result(b);
        if (r == 0) return;
        if (r < 0) { failed(); return; }
        g.errors = 0;
        if (!(b[0] & 0x80U)) { poll_again(); return; }      /* nothing new */
        g.want = b[0] & 0x0FU;
        if (g.want > VT_MAX_CONTACTS) g.want = VT_MAX_CONTACTS;
        if (g.want) add_point(&b[1]);
        g.got = 1;
        if (g.want > 1U) { i2c_start(GT_STATUS + 9U, 8U, S_POINT); return; }
        deliver();
        i2c_start(GT_STATUS, 0U, S_CLEAR);
        break;
    case S_POINT:
        r = i2c_result(b);
        if (r == 0) return;
        if (r < 0) { failed(); return; }
        add_point(b);
        if (++g.got < g.want) { i2c_start(GT_STATUS + 1U + 8U * g.got, 8U, S_POINT); return; }
        deliver();
        i2c_start(GT_STATUS, 0U, S_CLEAR);                  /* the chip waits for this before the next frame */
        break;
    case S_CLEAR:
        r = i2c_result(b);
        if (r == 0) return;
        if (r < 0) { failed(); return; }
        poll_again();
        break;
    default:
        break;
    }
}

/* Timer interrupt, on any CPU */
void hv_gt9110_timer(void)
{
    hv_lock(&hv_vt_lock);
    touch_step();
    hv_unlock(&hv_vt_lock);
}

/* start and stop are called from the virtual xHCI, with hv_vt_lock held */
void hv_gt9110_start(void)
{
    if (g.st != S_OFF) return;
    g.errors = 0; g.combo = 0x80000000U; g.btn_div = 0; g.btn_mask = 0; g.down = 0; g.f.n = 0;
    hv_osk_set_ready(1);
    next(S_POWER, 1000U);
}

void hv_gt9110_stop(void)
{
    if (g.st == S_OFF) return;
    g.st = S_OFF;
    hv_timer_cancel(HV_TMR_TOUCH);
    hv_osk_set_ready(0);
}
