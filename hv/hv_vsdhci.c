/* hv_vsdhci.c - SDHCI 3.00 register model on top of MSDC1 (0x11240000). Never touches 0x11230000. */
#include "hv_dev.h"
#include "hv_vtouch.h"

#define VS_IPA      0x11240000ULL       /* same page, unmapped in stage 2 */
#define M           0x11240000ULL
#define MTOP        0x11C90000ULL
#define IFR_CG3_SET 0x100010C0ULL
#define IFR_CG3_CLR 0x100010C4ULL
#define GPIO_DIN0   0x10005000ULL
#define VS_INTID    56U                 /* SPI 24 */

#define CFG    (M + 0x00)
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

/* 3.3 V, high speed, ADMA2, 32-bit, 512-byte blocks, 50 MHz base and timeout clock, embedded slot */
#define VS_CAP0   0x412832B2U
#define VS_CAP1   0x00000000U           /* no UHS modes: the card stays at 3.0 V */
#define VS_VER    0x0002U               /* 3.00. 0x0001 = 2.00 makes sdbus skip auto CMD23 */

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
    uint32_t pio_buf[128], pio_pos, pio_words, pio_left, pio_dir;   /* dir: 0 none, 1 read, 2 write */
} s;
static hv_lock_t s_lock;                /* the whole model, MSDC1 and gpd/bd; taken before the vGIC lock */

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
    return (st & I_RSPCRC) ? E_CCRC : E_CTO;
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
    uint32_t div = n ? 2U * n : 1U;                             /* 50 MHz / 2n = 200 MHz / (4 * 2n) */
    if (div > 0xFFFU) div = 0xFFFU;
    wr32(IFR_CG3_SET, 1U << 10);
    wr32(CFG, (rd32(CFG) & ~((3U << 20) | (0xFFFU << 8) | (1U << 22))) | (div << 8));
    wr32(IFR_CG3_CLR, 1U << 10);
    poll32(CFG, 1U << 7, 1U << 7, 1000);
    set32(CFG, 2U);
}

static uint32_t vs_get(uint32_t reg)
{
    switch (reg) {
    case 0x10: case 0x14: case 0x18: case 0x1C: return s.resp[(reg - 0x10U) / 4U];
    case 0x24: {
        uint32_t v = 0x01F80000U;                               /* lines high, not write protected */
        if (rd32(GPIO_DIN0) & (1U << 7)) v |= 0x00070000U;      /* inserted, stable, CD level */
        if (s.xm || s.busy) v |= 6U;
        if (s.pio_dir == 1U) v |= 1U << 11;
        if (s.pio_dir == 2U) v |= 1U << 10;
        return v;
    }
    case 0x2C: return (s.r[0x2C / 4] & 0x00FFFFFDU) | ((s.r[0x2C / 4] & 1U) << 1);
    case 0x30: return s.sts;
    case 0x40: return VS_CAP0;
    case 0x44: return VS_CAP1;
    case 0x54: return s.admaerr;
    case 0xFC: return (VS_VER << 16) | ((s.sts & s.r[0x38 / 4] & ~S_ERR) ? 1U : 0U);
    default:   return s.r[reg / 4U];
    }
}

static uint32_t vs_rd_locked(uint32_t off, uint32_t bytes)
{
    if (off >= 0x100U) return 0;
    if ((off & ~3U) == 0x20U) {
        if (s.pio_dir != 1U) return 0;
        uint32_t v = s.pio_buf[s.pio_pos & 127U];
        if (++s.pio_pos == s.pio_words) {
            if (--s.pio_left) pio_fill(); else pio_end();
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
    s.r[reg / 4U] = (s.r[reg / 4U] & ~m) | v;

    if (reg == 0x0CU && (m & 0xFF000000U)) {
        vs_issue();
    } else if (reg == 0x28U && (m & 0xFFU)) {
        wr32(SCFG, (rd32(SCFG) & ~(3U << 16)) | ((s.r[0x28 / 4] & 2U) ? 1U << 16 : 0U));
    } else if (reg == 0x2CU) {
        uint32_t rst = (m & 0xFF000000U) ? s.r[0x2C / 4] >> 24 : 0U;
        s.r[0x2C / 4] &= 0x00FFFFFFU;                           /* reset bits clear at once */
        if (rst) ms_reset();
        if (rst & 1U) {
            for (uint32_t i = 0; i < 64U; ++i) s.r[i] = 0;
            s.sts = 0; s.admaerr = 0;
            clr32(SCFG, 3U << 16);
            clr32(CFG, 2U);
            vs_line();
        } else if (m & 0xFFFFU) {
            set_clock(s.r[0x2C / 4]);
        }
    } else if (reg == 0x34U || reg == 0x38U) {
        s.sts &= s.r[0x34 / 4] | S_ERR;
        vs_line();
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
    hv_vgic_own_phys(VS_INTID);
}
