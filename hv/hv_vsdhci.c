/* hv_vsdhci.c - SDHCI 3.00 register model on top of MSDC1 (0x11240000). Never touches 0x11230000. */
#include "hv_dev.h"
#include "hv_vtouch.h"

#define VS_IPA      0x11240000ULL       /* same page, unmapped in stage 2 */
#define M           0x11240000ULL
#define MTOP        0x11C90000ULL
#define IFR_CG3_SET 0x100010C0ULL
#define IFR_CG3_CLR 0x100010C4ULL
#define GPIO_DIN0   0x10005000ULL
#define GPIO_DRV740 0x10005740ULL
#define VS_INTID    56U                 /* SPI 24 */

#define MT6357_VMC_CON0   0x1AB0U
#define MT6357_VMC_ANA    0x1C3CU       /* [11:8] 4 = 1.8 V, 11 (0xB) = 3.0 V */
#define MT6357_VMCH_CON0  0x1AC4U
#define MT6357_VMCH_ANA   0x1C38U       /* [10:8] 3 = 3.0 V */

#define CFG    (M + 0x00)
#define IOCON  (M + 0x04)
#define PS     (M + 0x08)
#define INT_   (M + 0x0C)
#define INTEN  (M + 0x10)
#define FIFOCS (M + 0x14)
#define TXDATA (M + 0x18)
#define RXDATA (M + 0x1C)
#define SCFG   (M + 0x30)
#define SCMD   (M + 0x34)
#define SARG   (M + 0x38)
#define SSTS   (M + 0x3C)
#define RESP0  (M + 0x40)
#define BLKNUM (M + 0x50)
#define SA_H4  (M + 0x8C)
#define DMA_SA (M + 0x90)
#define DMA_CT (M + 0x98)
#define DMA_CF (M + 0x9C)
#define TOP_CTL (MTOP + 0x00)
#define TOP_CMD (MTOP + 0x04)

#define I_CMDRDY  (1U << 8)
#define I_CMDTMO  (1U << 9)
#define I_RSPCRC  (1U << 10)
#define I_XFER    (1U << 12)
#define I_DATTMO  (1U << 14)
#define I_DATCRC  (1U << 15)
#define I_CMD     (I_CMDRDY | I_CMDTMO | I_RSPCRC)
#define I_DAT     (I_XFER | I_DATTMO | I_DATCRC)

/* SDHCI status, normal in 15:0, error in 31:16 */
#define S_CC      (1U << 0)
#define S_TC      (1U << 1)
#define S_BWR     (1U << 4)
#define S_BRR     (1U << 5)
#define S_ERR     (1U << 15)
#define E_CTO     (1U << 16)
#define E_CCRC    (1U << 17)
#define E_DTO     (1U << 20)
#define E_DCRC    (1U << 21)
#define E_ADMA    (1U << 25)

/* 3.3 V VDD1, high speed, ADMA2, 32-bit, 512-byte blocks, 200 MHz base clock, 50 MHz timeout, embedded slot */
#define VS_CAP0     0x4128C8B2U
/* UHS-I: SDR50 (bit 0) | SDR104 (bit 1) | DDR50 (bit 2) | Use Tuning for SDR50 (bit 13) */
#define VS_CAP1_UHS 0x00002007U
#define VS_VER      0x0002U             /* 3.00. 0x0001 = 2.00 makes sdbus skip auto CMD23 */

static const uint8_t kTuningBlk4Bit[64] = {
    0xff, 0x0f, 0xff, 0x00, 0xff, 0xcc, 0xc3, 0xcc,
    0xc3, 0x3c, 0xcc, 0xff, 0xfe, 0xff, 0xfe, 0xef,
    0xff, 0xdf, 0xff, 0xdd, 0xff, 0xfb, 0xff, 0xfb,
    0xbf, 0xff, 0x7f, 0xff, 0x77, 0xf7, 0xbd, 0xef,
    0xff, 0xf0, 0xff, 0xf0, 0x0f, 0xfc, 0xcc, 0x3c,
    0xcc, 0x33, 0xcc, 0xcf, 0xff, 0xef, 0xff, 0xee,
    0xff, 0xfd, 0xff, 0xfd, 0xdf, 0xff, 0xbf, 0xff,
    0xbb, 0xff, 0xf7, 0xff, 0xf7, 0x7f, 0x7b, 0xde,
};

#define BD_MAX    1024U
struct gpd { uint32_t info, next, ptr, len, arg, blknum, cmd, pad; };
struct bd  { uint32_t info, next, ptr, len; };
static struct gpd gpd[2] __attribute__((aligned(64)));
static struct bd  bd[BD_MAX] __attribute__((aligned(64)));

static struct {
    uint32_t r[64];                     /* 0x00..0xFF as last written */
    uint32_t sts;
    uint32_t resp[4];
    uint32_t admaerr;
    uint32_t xm;                        /* transfer mode of the running data command, bit 31 = active, 30 = auto CMD12 */
    uint32_t busy;                      /* holding back TC until DAT0 goes high */
    uint32_t pio_buf[128], pio_pos, pio_words, pio_left, pio_dir;   /* dir: 0 none, 1 read, 2 write, 3 tune */
    /* UHS-I state & diagnostics (preserved across Software Reset All) */
    uint32_t sig18v;
    uint32_t tried_uhs;
    uint32_t tuned_ok;
    uint32_t uhs_fail_cnt;
    uint32_t cmd11_cnt;
    uint32_t cmd19_cnt;
    uint32_t tune_rise_map;
    uint32_t tune_fall_map;
    uint32_t tune_tap;
    uint32_t tune_edge;
    uint32_t err_ccrc;
    uint32_t err_dcrc;
} s;
static hv_lock_t s_lock;                /* the whole model, MSDC1 and gpd/bd; taken before the vGIC lock */

static void vs_udelay(uint32_t us)
{
    uint64_t end = hv_cntpct() + (uint64_t)us * 13ULL;
    while (hv_cntpct() < end) {
        __asm__ volatile("yield");
    }
}

static void ms_reset_tuning(void)
{
    wr32(IOCON, 0U);
    wr32(TOP_CTL, (1U << 15) | (1U << 13));     /* SDC_RX_ENH_EN | PAD_DAT_RD_RXDLY_SEL, dly=0 */
    wr32(TOP_CMD, (1U << 11));                  /* PAD_CMD_RD_RXDLY_SEL, dly=0 */
    hv_dsb();
}

static void ms_set_io_18v(int en18)
{
    if (en18) {
        s.tried_uhs = 1U;
        s.sig18v = 1U;
        hv_pwrap_update(MT6357_VMC_ANA, 0x0F00U, 0x0400U);  /* VMC = 1.8 V */
        wr32(GPIO_DRV740, (rd32(GPIO_DRV740) & ~0x07770000U) | 0x02220000U); /* 6 mA UHS */
        hv_dsb();
        vs_udelay(5000U);
    } else {
        s.sig18v = 0U;
        hv_pwrap_update(MT6357_VMC_ANA, 0x0F00U, 0x0B00U);  /* VMC = 3.0 V */
        wr32(GPIO_DRV740, (rd32(GPIO_DRV740) & ~0x07770000U) | 0x01110000U); /* 4 mA 3.0V */
        ms_reset_tuning();
        hv_dsb();
        vs_udelay(5000U);
    }
}

static void ms_slot_power(int on)
{
    if (!on) {
        clr32(CFG, 2U);
        if (s.tried_uhs && !s.tuned_ok) {
            s.uhs_fail_cnt++;
        }
        s.tried_uhs = 0U;
        s.tuned_ok = 0U;
        s.sig18v = 0U;
        s.r[0x3C / 4] &= 0x0000FFFFU;           /* clear Host Control 2 */
        ms_reset_tuning();
        hv_pwrap_update(MT6357_VMC_CON0,  1U, 0U);
        hv_pwrap_update(MT6357_VMCH_CON0, 1U, 0U);
        vs_udelay(25000U);
        hv_pwrap_update(MT6357_VMCH_ANA, 0x0700U, 0x0300U); /* 3.0 V */
        hv_pwrap_update(MT6357_VMC_ANA,  0x0F00U, 0x0B00U); /* 3.0 V */
        wr32(GPIO_DRV740, (rd32(GPIO_DRV740) & ~0x07770000U) | 0x01110000U);
        hv_dsb();
    } else {
        hv_pwrap_update(MT6357_VMCH_ANA, 0x0700U, 0x0300U); /* 3.0 V */
        hv_pwrap_update(MT6357_VMC_ANA,  0x0F00U, 0x0B00U); /* 3.0 V */
        hv_pwrap_update(MT6357_VMCH_CON0, 1U, 1U);
        vs_udelay(1000U);
        hv_pwrap_update(MT6357_VMC_CON0,  1U, 1U);
        vs_udelay(10000U);
    }
}

static void vs_line(void)
{
    uint32_t en = s.r[0x38 / 4];
    hv_vgic_set_level(VS_INTID, (s.sts & en & ~S_ERR) != 0U);
}
static void vs_raise(uint32_t bits)
{
    s.sts |= bits & s.r[0x34 / 4];
    if (s.sts & 0xFFFF0000U) s.sts |= S_ERR; else s.sts &= ~S_ERR;
    vs_line();
}

static void ms_reset(void)
{
    set32(CFG, 1U << 2);       poll32(CFG, 1U << 2, 0, 1000);
    set32(FIFOCS, 1U << 31);   poll32(FIFOCS, 1U << 31, 0, 1000);
    wr32(INTEN, 0);
    wr32(INT_, rd32(INT_));
    s.xm = 0; s.busy = 0; s.pio_dir = 0;
}

static int dat0_high(void) { return (rd32(PS) & (1U << 16)) != 0U && !(rd32(SSTS) & 1U); }

static void timer_arm(uint32_t us) { hv_timer_arm(HV_TMR_VSDHCI, us); }

/* raise TC now, or when the card releases DAT0 */
static void finish_busy(void)
{
    if (dat0_high()) { s.busy = 0; s.xm = 0; vs_raise(S_TC); }
    else             { s.busy = 1; timer_arm(100); }
}

/* returns 0 or the SDHCI error bit */
static uint32_t ms_cmd(uint32_t raw, uint32_t arg)
{
    if (!poll32(SSTS, 2U, 0, 20000)) { ms_reset(); return E_CTO; }
    wr32(INT_, I_CMD);
    wr32(SARG, arg);
    wr32(SCMD, raw);
    uint64_t end = hv_cntpct() + 100000ULL * 13U;
    uint32_t st;
    do { st = rd32(INT_) & I_CMD; } while (!st && hv_cntpct() < end);
    wr32(INT_, st);
    if (st & I_CMDRDY) return 0;
    if (st & I_RSPCRC) { s.err_ccrc++; return E_CCRC; }
    return E_CTO;
}

static void ms_set_top_delay(uint32_t dly)
{
    uint32_t d = dly & 0x1FU;
    wr32(TOP_CMD, (1U << 11) | (d << 5));
    wr32(TOP_CTL, (1U << 15) | (1U << 13) | (d << 7));
    hv_dsb();
}

static int ms_probe_cmd19(void)
{
    uint32_t buf[16];
    set32(CFG, 1U << 3);                /* PIO mode */
    set32(FIFOCS, 1U << 31);
    poll32(FIFOCS, 1U << 31, 0, 1000);
    wr32(INT_, I_CMD | I_DAT);
    wr32(BLKNUM, 1U);
    if (!poll32(SSTS, 3U, 0, 5000)) { ms_reset(); return 0; }
    wr32(SARG, 0U);
    /* CMD19, R1, single-block read, 64 bytes */
    wr32(SCMD, 19U | (1U << 7) | (1U << 11) | (64U << 16));
    uint64_t end = hv_cntpct() + 5000ULL * 13ULL;
    uint32_t st;
    do { st = rd32(INT_) & I_CMD; } while (!st && hv_cntpct() < end);
    wr32(INT_, st);
    if (!(st & I_CMDRDY)) { ms_reset(); return 0; }

    end = hv_cntpct() + 5000ULL * 13ULL;
    uint32_t i = 0U;
    while (i < 16U) {
        if ((rd32(FIFOCS) & 0xFFU) >= 4U) { buf[i++] = rd32(RXDATA); continue; }
        uint32_t dst = rd32(INT_) & (I_DATTMO | I_DATCRC);
        if (dst || hv_cntpct() >= end) { ms_reset(); return 0; }
    }
    end = hv_cntpct() + 5000ULL * 13ULL;
    uint32_t dst = 0U;
    while (hv_cntpct() < end) {
        dst = rd32(INT_) & I_DAT;
        if (dst) break;
    }
    wr32(INT_, dst);
    if ((dst & (I_XFER | I_DATTMO | I_DATCRC)) != I_XFER) { ms_reset(); return 0; }

    const uint8_t *b = (const uint8_t *)buf;
    for (uint32_t k = 0U; k < 64U; ++k) {
        if (b[k] != kTuningBlk4Bit[k]) return 0;
    }
    return 1;
}

static void ms_find_best_window(uint32_t map, uint32_t *out_start, uint32_t *out_len, uint32_t *out_phase)
{
    uint32_t best_s = 0U, best_l = 0U, pos = 0U;
    while (pos < 32U) {
        uint32_t len = 0U;
        while (pos + len < 32U && (map & (1U << (pos + len)))) ++len;
        if (len > best_l) {
            best_s = pos;
            best_l = len;
        }
        pos += len ? len : 1U;
        if (len >= 12U && best_s < 4U) break;
    }
    *out_start = best_s;
    *out_len = best_l;
    if (best_l == 0U) {
        *out_phase = 0U;
    } else if (best_s == 0U) {
        *out_phase = (best_s + best_l / 3U) & 0x1FU;
    } else {
        *out_phase = (best_s + best_l / 2U) & 0x1FU;
    }
}

static int ms_run_tuning(void)
{
    uint32_t rise_map = 0U, fall_map = 0U;
    uint32_t rs = 0U, rl = 0U, rp = 0U;
    uint32_t fs = 0U, fl = 0U, fp = 0U;
    uint32_t edge = 0U;

    s.cmd19_cnt++;
    /* Sweep 0: Rising edge (exact mtk-sd.c msdc_tune_together) */
    wr32(IOCON, 0U);
    for (uint32_t i = 0U; i < 32U; ++i) {
        ms_set_top_delay(i);
        if (ms_probe_cmd19()) rise_map |= (1U << i);
    }
    ms_find_best_window(rise_map, &rs, &rl, &rp);

    /* Sweep 1: Falling DAT edge if rising window is narrow */
    if (rl < 12U && !(rs == 0U && rl >= 4U)) {
        wr32(IOCON, (1U << 2) | (1U << 8));     /* DSPL | W_DSPL */
        for (uint32_t i = 0U; i < 32U; ++i) {
            ms_set_top_delay(i);
            if (ms_probe_cmd19()) fall_map |= (1U << i);
        }
        ms_find_best_window(fall_map, &fs, &fl, &fp);
        if (fl > rl) edge = 1U;
    }
    /* Sweep 2: Falling CMD+DAT edge if both above found nothing */
    if (rl == 0U && fl == 0U) {
        wr32(IOCON, (1U << 1) | (1U << 2) | (1U << 8)); /* RSPL | DSPL | W_DSPL */
        for (uint32_t i = 0U; i < 32U; ++i) {
            ms_set_top_delay(i);
            if (ms_probe_cmd19()) fall_map |= (1U << i);
        }
        ms_find_best_window(fall_map, &fs, &fl, &fp);
        if (fl > 0U) edge = 2U;
    }

    s.tune_rise_map = rise_map;
    s.tune_fall_map = fall_map;
    uint32_t best_len = (edge == 0U) ? rl : fl;
    uint32_t best_tap = (edge == 0U) ? rp : fp;

    if (best_len == 0U) {
        ms_reset_tuning();
        s.tune_tap = 0xFFU;
        s.tune_edge = 0U;
        s.tuned_ok = 0U;
        return 0;
    }

    if (edge == 0U)      wr32(IOCON, 0U);
    else if (edge == 1U) wr32(IOCON, (1U << 2) | (1U << 8));
    else                 wr32(IOCON, (1U << 1) | (1U << 2) | (1U << 8));
    ms_set_top_delay(best_tap);
    s.tune_tap = best_tap;
    s.tune_edge = edge;
    s.tuned_ok = 1U;
    return 1;
}

static uint32_t csum16(const void *p)
{
    const uint8_t *b = p; uint32_t t = 0;
    for (int i = 0; i < 16; ++i) t += b[i];
    return (0xFFU - (t & 0xFFU)) & 0xFFU;
}

/* ADMA2 (32-bit) to MSDC buffer descriptors. IPA == PA. 0 = bad table */
static int build_bds(uint32_t table, uint32_t total)
{
    uint32_t n = 0, guard = 0;
    while (total) {
        if (++guard > 4096U || (table & 3U) || !hv_guest_ram(table, 8U)) return 0;
        hv_clean_inv(table, 8U);
        uint32_t a = rd32(table), adr = rd32(table + 4U);
        uint32_t act = (a >> 4) & 3U, len = a >> 16;
        if (!(a & 1U)) return 0;
        if (act == 3U) { table = adr; continue; }
        if (act == 2U) {
            if (len == 0U) len = 65536U;
            if (len > total) len = total;
            if ((adr & 3U) || (len & 3U) || n >= BD_MAX || !hv_guest_ram(adr, len)) return 0;
            bd[n].info = 0;
            bd[n].next = (uint32_t)(uintptr_t)&bd[n + 1U < BD_MAX ? n + 1U : 0U];
            bd[n].ptr  = adr;
            bd[n].len  = len;
            total -= len;
            ++n;
        }
        if ((a & 2U) && total) return 0;
        table += 8U;
    }
    bd[n - 1U].info = 1U;                                       /* EOL */
    for (uint32_t i = 0; i < n; ++i) bd[i].info |= csum16(&bd[i]) << 8;
    gpd[1] = (struct gpd){0};
    gpd[0] = (struct gpd){0};
    gpd[0].next = (uint32_t)(uintptr_t)&gpd[1];
    gpd[0].ptr  = (uint32_t)(uintptr_t)&bd[0];
    gpd[0].info = 3U;                                           /* HWO | BDP */
    gpd[0].info |= csum16(&gpd[0]) << 8;
    /* EL2 memory is cached now and MSDC1 does not snoop */
    hv_clean_inv((uint64_t)(uintptr_t)bd, n * (uint32_t)sizeof(bd[0]));
    hv_clean_inv((uint64_t)(uintptr_t)gpd, sizeof(gpd));
    return 1;
}

static void pio_fill(void)                                      /* one block from the FIFO */
{
    uint64_t end = hv_cntpct() + 200000ULL * 13U;
    uint32_t i = 0;
    while (i < s.pio_words) {
        if ((rd32(FIFOCS) & 0xFFU) >= 4U) { s.pio_buf[i++] = rd32(RXDATA); continue; }
        uint32_t st = rd32(INT_) & (I_DATTMO | I_DATCRC);
        if (st || hv_cntpct() > end) {
            ms_reset();
            vs_raise((st & I_DATCRC) ? E_DCRC : E_DTO);
            return;
        }
    }
    s.pio_pos = 0;
    vs_raise(S_BRR);
}

static void data_done(void)
{
    if (s.xm & (1U << 30)) {                                    /* auto CMD12 */
        ms_cmd(12U | (7U << 7) | (1U << 14), 0);
        s.resp[3] = rd32(RESP0);
    }
    s.pio_dir = 0;
    finish_busy();
}

static void pio_end(void)
{
    if (!poll32(INT_, I_XFER, I_XFER, 200000)) { ms_reset(); vs_raise(E_DTO); return; }
    wr32(INT_, I_DAT);
    data_done();
}

static void vs_issue(void)
{
    uint32_t c = s.r[0x0C / 4], xm = c & 0xFFFFU, cmd = c >> 16;
    uint32_t idx = (cmd >> 8) & 0x3FU, rt = cmd & 3U, data = cmd & 0x20U;
    uint32_t blk = s.r[1] & 0xFFFU, cnt = (xm & 2U) ? s.r[1] >> 16 : 1U, err;
    uint32_t rsp = (rt == 0U) ? 0U : (rt == 1U) ? 2U : (rt == 3U) ? 7U : (cmd & 8U) ? 1U : 3U;
    uint32_t raw = idx | (rsp << 7);
    uint32_t multi = cnt > 1U || idx == 18U || idx == 25U;

    if (s.pio_dir == 3U) s.pio_dir = 0U;                        /* clear leftover tuning read */

    /* SDHCI 3.00 Tuning (CMD19 while Host Control 2 Execute Tuning bit 6 is set) */
    if (idx == 19U && (s.r[0x3C / 4] & (1U << 22))) {
        int ok = ms_run_tuning();
        s.r[0x3C / 4] &= ~(1U << 22);                           /* clear Execute Tuning */
        if (ok) s.r[0x3C / 4] |= (1U << 23);                    /* set Sampling Clock Select */
        else    s.r[0x3C / 4] &= ~(1U << 23);
        const uint32_t *tw = (const uint32_t *)(const void *)kTuningBlk4Bit;
        for (uint32_t i = 0U; i < 16U; ++i) s.pio_buf[i] = tw[i];
        s.pio_words = 16U; s.pio_left = 1U; s.pio_pos = 0U; s.pio_dir = 3U;
        vs_raise(S_BRR);
        return;
    }

    if (idx == 11U) {
        raw |= 1U << 30;                                        /* MT8168 SDC_CMD_VOL_SWITCH */
        s.cmd11_cnt++;
    }
    if (idx == 12U) {
        raw |= 1U << 14;
        wr32(INTEN, 0);
        wr32(DMA_CT, (6U << 12) | (1U << 8) | 2U);              /* abort: stop any DMA */
        s.xm = 0; s.pio_dir = 0;
    }
    if (data) {
        if (!blk || (blk & 3U) || blk > 512U || !cnt) { vs_raise(E_DTO); return; }
        raw |= (blk << 16) | (multi ? 2U << 11 : 1U << 11) | ((xm & 0x10U) ? 0U : 1U << 13);
        if ((xm & 1U) && !build_bds(s.r[0x58 / 4], blk * cnt)) {
            s.admaerr = 1U; vs_raise(E_ADMA); return;
        }
        if ((xm & 0xCU) == 8U) {                                /* auto CMD23 */
            err = ms_cmd(23U | (1U << 7), s.r[0]);
            if (err) { vs_raise(err); return; }
        }
        wr32(INT_, I_DAT);
        set32(FIFOCS, 1U << 31); poll32(FIFOCS, 1U << 31, 0, 1000);
        if (xm & 1U) clr32(CFG, 1U << 3); else set32(CFG, 1U << 3);
        wr32(BLKNUM, cnt);
    }
    err = ms_cmd(raw, s.r[2]);
    if (err) { ms_reset(); vs_raise(err); return; }

    if (rt == 1U) {                                             /* SDHCI drops the CRC byte */
        uint32_t a = rd32(RESP0), b = rd32(RESP0 + 4), d = rd32(RESP0 + 8), e = rd32(RESP0 + 12);
        s.resp[0] = (a >> 8) | (b << 24);
        s.resp[1] = (b >> 8) | (d << 24);
        s.resp[2] = (d >> 8) | (e << 24);
        s.resp[3] = e >> 8;
    } else if (rt) {
        s.resp[0] = rd32(RESP0);
    }
    if (!data) {
        vs_raise(S_CC);
        if (rt == 3U) finish_busy();
        return;
    }
    s.xm = xm | (1U << 31) | (((xm & 4U) && multi) ? 1U << 30 : 0U);
    if (xm & 1U) {
        clr32(SA_H4, 0xFU);
        wr32(DMA_CF, 2U);                                       /* descriptor checksums on */
        wr32(DMA_SA, (uint32_t)(uintptr_t)&gpd[0]);
        wr32(INTEN, I_DAT);
        wr32(DMA_CT, (6U << 12) | (1U << 8) | 1U);              /* descriptor mode, start */
        vs_raise(S_CC);
    } else {
        s.pio_words = blk / 4U; s.pio_left = cnt; s.pio_pos = 0;
        s.pio_dir = (xm & 0x10U) ? 1U : 2U;
        vs_raise(S_CC);
        if (s.pio_dir == 1U) pio_fill(); else vs_raise(S_BWR);
    }
}

/* physical INTID 56: only data completions are enabled in MSDC_INTEN */
static void vs_phys_irq(void)
{
    uint32_t st = rd32(INT_) & I_DAT;
    wr32(INTEN, 0);
    if (!st) return;
    wr32(DMA_CT, (6U << 12) | (1U << 8) | 2U);
    poll32(DMA_CF, 1U, 0, 1000);
    wr32(INT_, st);
    if (st & (I_DATTMO | I_DATCRC)) {
        if (st & I_DATCRC) s.err_dcrc++;
        ms_reset();
        vs_raise((st & I_DATCRC) ? E_DCRC : E_DTO);
        return;
    }
    if (s.xm) data_done();
}

void hv_vsdhci_phys_irq(void)
{
    hv_lock(&s_lock);
    vs_phys_irq();
    (void)rd32(INT_);                                           /* let the line drop before ICC_DIR */
    hv_unlock(&s_lock);
}

/* CNTHP, INTID 26, through hv_timer_irq() */
void hv_vsdhci_timer_irq(void)
{
    hv_lock(&s_lock);
    if (s.busy) finish_busy();
    hv_unlock(&s_lock);
}

static void set_clock(uint32_t v)
{
    clr32(CFG, 2U);
    if (!(v & 4U)) return;
    uint32_t n   = ((v >> 8) & 0xFFU) | ((v & 0xC0U) << 2);
    uint32_t uhs = (s.r[0x3C / 4] >> 16) & 7U;
    uint32_t mod, div;

    /* Base clock = 200 MHz (msdc30_1_sel). SDHCI freq = 200M / (2*n) for n>0, 200M for n==0. */
    if (uhs == 4U) {
        /* DDR50: CKMOD=2 -> SCLK = 200M/4 = 50M (div=0), or 200M/(8*div) */
        mod = 2U;
        div = (n <= 2U) ? 0U : (n + 1U) / 4U;
    } else if (n == 0U) {
        /* SDR104: 200 MHz (CKMOD=1 bypass 1:1) */
        mod = 1U;
        div = 0U;
    } else if (n == 1U) {
        /* SDR50: 100 MHz (CKMOD=0, div=0 -> 200M / 2) */
        mod = 0U;
        div = 0U;
    } else {
        /* <= 50 MHz: CKMOD=0 -> SCLK = 200M / (4 * div); n=2->div=1 (50M), n=4->2 (25M), n=250->125 (400k) */
        mod = 0U;
        div = (n + 1U) / 2U;
    }
    if (div > 0xFFFU) div = 0xFFFU;

    /* Max hardware data timeout (0xFF -> ~1.34 s at 200 MHz) so SDR104 writes never spuriously timeout */
    wr32(SCFG, (rd32(SCFG) & ~(0xFFU << 24)) | (0xFFU << 24));

    /* Drop 200 MHz tuning when running <= 50 MHz SDR (mtk-sd.c rule) */
    if (mod == 0U && div >= 1U) {
        ms_reset_tuning();
    }

    wr32(IFR_CG3_SET, 1U << 10);
    wr32(CFG, (rd32(CFG) & ~((3U << 20) | (0xFFFU << 8) | (1U << 22))) | (mod << 20) | (div << 8));
    wr32(IFR_CG3_CLR, 1U << 10);
    poll32(CFG, 1U << 7, 1U << 7, 1000);
    set32(CFG, 2U);
}

static uint32_t vs_get(uint32_t reg)
{
    switch (reg) {
    case 0x10: case 0x14: case 0x18: case 0x1C: return s.resp[(reg - 0x10U) / 4U];
    case 0x24: {
        uint32_t ps = rd32(PS);
        /* Real DAT[3:0] (MSDC_PS[19:16] -> SDHCI[23:20]) & CMD (bit 24) for CMD11 voltage switch! */
        uint32_t v = 0x00080000U | (((ps >> 16) & 0xFU) << 20) | (ps & (1U << 24));
        if (rd32(GPIO_DIN0) & (1U << 7)) v |= 0x00070000U;      /* inserted, stable, CD level */
        if (s.xm || s.busy) v |= 6U;
        if (s.pio_dir == 1U || s.pio_dir == 3U) v |= 1U << 11;
        if (s.pio_dir == 2U) v |= 1U << 10;
        return v;
    }
    case 0x2C: return (s.r[0x2C / 4] & 0x00FFFFFDU) | ((s.r[0x2C / 4] & 1U) << 1);
    case 0x30: return s.sts;
    case 0x40: return VS_CAP0;
    case 0x44: return (s.uhs_fail_cnt >= 2U) ? 0x00000000U : VS_CAP1_UHS;
    case 0x54: return s.admaerr;
    case 0xFC: return (VS_VER << 16) | ((s.sts & s.r[0x38 / 4] & ~S_ERR) ? 1U : 0U);
    default:   return s.r[reg / 4U];
    }
}

static uint32_t vs_rd_locked(uint32_t off, uint32_t bytes)
{
    if (off >= 0x100U) return 0;
    if ((off & ~3U) == 0x20U) {
        if (s.pio_dir != 1U && s.pio_dir != 3U) return 0;
        uint32_t v = s.pio_buf[s.pio_pos & 127U];
        if (++s.pio_pos == s.pio_words) {
            if (s.pio_dir == 3U) s.pio_dir = 0U;
            else if (--s.pio_left) pio_fill();
            else pio_end();
        }
        return v;
    }
    (void)bytes;
    return vs_get(off & ~3U) >> ((off & 3U) * 8U);
}

static void vs_wr_locked(uint32_t off, uint32_t val, uint32_t bytes)
{
    if (off >= 0x100U) return;
    uint32_t sh = (off & 3U) * 8U, reg = off & ~3U;
    uint32_t m = (bytes == 4U ? 0xFFFFFFFFU : ((1U << (bytes * 8U)) - 1U)) << sh, v = (val << sh) & m;

    switch (reg) {
    case 0x20:
        if (s.pio_dir != 2U) return;
        poll32(FIFOCS, 0xC0U << 16, 0, 100000);                 /* below 64 of 128 bytes */
        wr32(TXDATA, val);
        if (++s.pio_pos == s.pio_words) {
            s.pio_pos = 0;
            if (--s.pio_left) vs_raise(S_BWR); else pio_end();
        }
        return;
    case 0x30:
        s.sts &= ~(v & ~S_ERR);
        if (!(s.sts & 0xFFFF0000U)) s.sts &= ~S_ERR;
        vs_line();
        return;
    case 0x10: case 0x14: case 0x18: case 0x1C: case 0x24: case 0x40: case 0x44: case 0x54: case 0xFC:
        return;                                                 /* read only */
    default:
        break;
    }
    uint32_t prev_reg = s.r[reg / 4U];
    s.r[reg / 4U] = (prev_reg & ~m) | v;

    if (reg == 0x0CU && (m & 0xFF000000U)) {
        vs_issue();
    } else if (reg == 0x28U) {
        if (m & 0xFFU) {
            wr32(SCFG, (rd32(SCFG) & ~(3U << 16)) | ((s.r[0x28 / 4] & 2U) ? 1U << 16 : 0U));
        }
        if (m & 0x0000FF00U) {
            uint32_t prev_pwr = (prev_reg >> 8) & 1U;
            uint32_t new_pwr  = (s.r[0x28 / 4] >> 8) & 1U;
            if (prev_pwr != new_pwr) ms_slot_power((int)new_pwr);
        }
    } else if (reg == 0x2CU) {
        uint32_t rst = (m & 0xFF000000U) ? s.r[0x2C / 4] >> 24 : 0U;
        s.r[0x2C / 4] &= 0x00FFFFFFU;                           /* reset bits clear at once */
        if (rst) ms_reset();
        if (rst & 1U) {
            for (uint32_t i = 0; i < 64U; ++i) s.r[i] = 0;
            s.sts = 0; s.admaerr = 0;
            clr32(SCFG, 3U << 16);
            clr32(CFG, 2U);
            ms_reset_tuning();
            vs_line();
        } else if (m & 0xFFFFU) {
            set_clock(s.r[0x2C / 4]);
        }
    } else if (reg == 0x34U || reg == 0x38U) {
        s.sts &= s.r[0x34 / 4] | S_ERR;
        vs_line();
    } else if (reg == 0x3CU && (m & 0xFFFF0000U)) {
        uint32_t prev_18  = (prev_reg >> 19) & 1U;
        uint32_t new_18   = (s.r[0x3C / 4] >> 19) & 1U;
        uint32_t prev_uhs = (prev_reg >> 16) & 7U;
        uint32_t new_uhs  = (s.r[0x3C / 4] >> 16) & 7U;
        if (prev_18 != new_18) {
            ms_set_io_18v((int)new_18);
        }
        if (prev_uhs != new_uhs && (s.r[0x2C / 4] & 4U)) {
            set_clock(s.r[0x2C / 4]);
        }
    }
}

static uint32_t vs_rd(uint32_t off, uint32_t bytes)
{
    hv_lock(&s_lock);
    uint32_t v = vs_rd_locked(off, bytes);
    hv_unlock(&s_lock);
    return v;
}
static void vs_wr(uint32_t off, uint32_t val, uint32_t bytes)
{
    hv_lock(&s_lock);
    vs_wr_locked(off, val, bytes);
    hv_unlock(&s_lock);
}

int hv_vsdhci_mmio(struct hv_regs *regs, uint64_t ipa, uint32_t esr)
{
    if (ipa < VS_IPA || ipa >= VS_IPA + 0x1000ULL) return 0;
    return hv_mmio_emulate(regs, esr, (uint32_t)(ipa - VS_IPA), vs_rd, vs_wr);
}

/* HVC #4 from OnyxMsdc1Dxe at ExitBootServices. The host side is already initialised by UEFI.
 * No lock: CPUs 1..3 are still parked in EL2 at this point. */
void hv_vsdhci_enable(void)
{
    hv_s2_unmap_page(0x11240000ULL);
    hv_s2_unmap_page(0x11C90000ULL);
    ms_reset();
    clr32(SCFG, 3U << 16);
    wr32(SCFG, (rd32(SCFG) & ~(0xFFU << 24)) | (0xFFU << 24));
    hv_vgic_own_phys(VS_INTID);
}

/* Power-cycle VMCH & restore VMC to 3.0 V before SoC reset/poweroff so U-Boot
 * never encounters a microSD card still latched in 1.8 V UHS-I signaling mode!
 * On SYSTEM_RESET (power_back_on=1), re-enable VMCH/VMC at 3.0 V after 100 ms discharge
 * so U-Boot's mmc 1 immediately sees a freshly cold-reset 3.0 V card. */
void hv_vsdhci_shutdown(int power_back_on)
{
    hv_lock(&s_lock);
    clr32(CFG, 2U);
    ms_reset_tuning();
    hv_pwrap_update(MT6357_VMC_CON0,  1U, 0U);
    hv_pwrap_update(MT6357_VMCH_CON0, 1U, 0U);
    vs_udelay(100000U);
    hv_pwrap_update(MT6357_VMCH_ANA, 0x0700U, 0x0300U);
    hv_pwrap_update(MT6357_VMC_ANA,  0x0F00U, 0x0B00U);
    wr32(GPIO_DRV740, (rd32(GPIO_DRV740) & ~0x07770000U) | 0x01110000U);
    if (power_back_on) {
        hv_pwrap_update(MT6357_VMCH_CON0, 1U, 1U);
        vs_udelay(2000U);
        hv_pwrap_update(MT6357_VMC_CON0,  1U, 1U);
        vs_udelay(10000U);
    }
    hv_dsb();
    hv_unlock(&s_lock);
}

void hv_vsdhci_get_diag(uint32_t *out, uint32_t count)
{
    if (!out || count < 14U) return;
    hv_lock(&s_lock);
    uint16_t vmc = 0U, vmch = 0U;
    (void)hv_pwrap_read(MT6357_VMC_ANA, &vmc);
    (void)hv_pwrap_read(MT6357_VMCH_ANA, &vmch);
    out[0]  = rd32(CFG);
    out[1]  = rd32(PS);
    out[2]  = rd32(IOCON);
    out[3]  = rd32(TOP_CTL);
    out[4]  = rd32(TOP_CMD);
    out[5]  = ((uint32_t)vmc << 16) | vmch;
    out[6]  = s.r[0x3C / 4] >> 16;
    out[7]  = (s.sig18v << 24) | (s.tuned_ok << 16) | (s.uhs_fail_cnt << 8) | (s.tune_edge & 0xFFU);
    out[8]  = s.tune_tap;
    out[9]  = s.tune_rise_map;
    out[10] = s.tune_fall_map;
    out[11] = (s.cmd11_cnt << 16) | (s.cmd19_cnt & 0xFFFFU);
    out[12] = (s.err_ccrc << 16) | (s.err_dcrc & 0xFFFFU);
    out[13] = rd32(GPIO_DRV740);
    hv_unlock(&s_lock);
}
