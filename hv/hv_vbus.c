/*
 * hv_vbus.c - Safe, Default-OFF, Runtime-Toggleable USB-C OTG 5V VBUS Control
 *
 * Hardware safety guarantees (protecting connected PCs / chargers):
 *  1. ALWAYS OFF at boot and forced OFF on PSCI SYSTEM_OFF / SYSTEM_RESET.
 *  2. Hardware VBUS_PRESENT interlock: before enabling OTG 5V output, reads
 *     MT6370 TCPC (I2C0 0x4E) reg 0x1E BIT2 (VBUS_PRESENT). If external 5V
 *     from a PC or charger is detected, refuses to turn on!
 *  3. Clean turn-off: disables boost (MT6370 0x34 OPA_MODE=0, restores 0x33=0x73)
 *     or WPC OTG switch (GPIO17 -> 3 ms -> GPIO18) and returns TCPC ROLE_CONTROL
 *     (0x1A) to Sink Rd (0x0A) so reconnecting to a PC works normally.
 *  4. Periodic health check detects hardware OCP shutoff and syncs state.
 */
#include "hv_vtouch.h"

#ifndef HV_QEMU_TEST

/* TOPCKGEN / INFRACFG / GPIO */
#define TOP_CLK_UPDATE  0x10000004ULL
#define TOP_CFG7_SET    0x100000B4ULL
#define TOP_CFG7_CLR    0x100000B8ULL
#define IFR_CG3_CLR     0x100010C4ULL       /* bit 24 = I2C0 */

#define GPIO_DIN(p)      (0x10005000ULL + ((p) / 32U) * 0x10U)
#define GPIO_DOUT_SET(p) (0x100050A4ULL + ((p) / 32U) * 0x10U)
#define GPIO_DOUT_CLR(p) (0x100050A8ULL + ((p) / 32U) * 0x10U)
#define GPIO_DIR_SET(p)  (0x10005144ULL + ((p) / 32U) * 0x10U)
#define GPIO_MODE(p)     (0x100051E0ULL + ((p) / 10U) * 0x10U)

/* I2C0 PIO (0x11007000, SDA GPIO 57, SCL GPIO 58) */
#define I2C0            0x11007000ULL
#define I0_DATA         (I2C0 + 0x00U)
#define I0_SLAVE        (I2C0 + 0x04U)
#define I0_MASK         (I2C0 + 0x08U)
#define I0_STAT         (I2C0 + 0x0CU)
#define I0_CONTROL      (I2C0 + 0x10U)
#define I0_XLEN         (I2C0 + 0x14U)
#define I0_XACLEN       (I2C0 + 0x18U)
#define I0_DELAY        (I2C0 + 0x1CU)
#define I0_TIMING       (I2C0 + 0x20U)
#define I0_START        (I2C0 + 0x24U)
#define I0_EXTCONF      (I2C0 + 0x28U)
#define I0_FIFOCLR      (I2C0 + 0x38U)
#define I0_IOCFG        (I2C0 + 0x40U)
#define I0_HS           (I2C0 + 0x48U)
#define I0_SOFTRST      (I2C0 + 0x50U)
#define I0_XLENAUX      (I2C0 + 0x6CU)
#define I0_CLKDIV       (I2C0 + 0x70U)
#define I0_HLRATIO      (I2C0 + 0x74U)

#define MT6370_PMU      0x34U
#define MT6370_TCPC     0x4EU

static struct {
    hv_lock_t lock;
    int       state;        /* HV_VBUS_OFF / HV_VBUS_ON / HV_VBUS_BLOCKED_EXT5V */
    uint32_t  is_wpc;
    uint32_t  inited;
    uint32_t  aicr_override_ma;
    uint32_t  last_aicr_ma;
} vb;

static void udelay(uint32_t us)
{
    uint64_t end = hv_cntpct() + (uint64_t)us * 13ULL;
    while (hv_cntpct() < end) {
        __asm__ volatile("yield");
    }
}

static void gpio_set_mode(uint32_t pin, uint32_t mode)
{
    uint32_t shift = (pin % 10U) * 3U;
    uint32_t v = rd32(GPIO_MODE(pin));
    v = (v & ~(7U << shift)) | ((mode & 7U) << shift);
    wr32(GPIO_MODE(pin), v);
}

static void i2c0_init(void)
{
    wr32(TOP_CFG7_CLR, 0x87U);
    wr32(TOP_CFG7_SET, 0x02U);              /* univpll3_d2 = 124.8 MHz */
    wr32(TOP_CLK_UPDATE, 1U << 28);
    wr32(IFR_CG3_CLR, 1U << 24);            /* I2C0 clock on */
    gpio_set_mode(57U, 1U);                 /* SDA0 */
    gpio_set_mode(58U, 1U);                 /* SCL0 */
    wr16(I0_SOFTRST, 1U);
    udelay(50U);
    wr16(I0_IOCFG,   0x0003U);
    wr16(I0_CLKDIV,  4U);
    wr16(I0_TIMING,  0x0418U);
    wr16(I0_HS,      0U);
    wr16(I0_HLRATIO, 0x00C3U);
    wr16(I0_EXTCONF, 0x8001U);
    wr16(I0_DELAY,   2U);
    wr16(I0_MASK,    0U);
    hv_dsb();
}

static int i2c0_xfer(uint8_t addr, const uint8_t *w, uint32_t wlen, uint8_t *r, uint32_t rlen)
{
    wr16(I0_STAT, 0x1FU);
    wr16(I0_FIFOCLR, 1U);
    wr16(I0_SLAVE, (uint32_t)addr << 1);
    wr16(I0_CONTROL, rlen ? 0x003AU : 0x0028U);
    wr16(I0_XLEN, wlen);
    wr16(I0_XLENAUX, rlen);
    wr16(I0_XACLEN, rlen ? 2U : 1U);
    for (uint32_t i = 0; i < wlen; ++i) wr16(I0_DATA, w[i]);
    wr16(I0_START, 1U);

    uint32_t st = 0;
    uint64_t end = hv_cntpct() + 5000ULL * 13ULL;
    while (hv_cntpct() < end) {
        st = rd16(I0_STAT);
        if (st & 0x000FU) break;
    }
    if ((st & 0x000FU) != 0x0001U) {
        wr16(I0_STAT, 0x1FU);
        i2c0_init();
        return 0;
    }
    for (uint32_t i = 0; i < rlen; ++i) r[i] = (uint8_t)rd16(I0_DATA);
    wr16(I0_STAT, 0x1FU);
    return 1;
}

static int reg_rd(uint8_t dev, uint8_t reg, uint8_t *val)
{
    return i2c0_xfer(dev, &reg, 1U, val, 1U);
}

static int reg_wr(uint8_t dev, uint8_t reg, uint8_t val)
{
    uint8_t buf[2] = { reg, val };
    return i2c0_xfer(dev, buf, 2U, NULL, 0U);
}

static int reg_upd(uint8_t dev, uint8_t reg, uint8_t mask, uint8_t val)
{
    uint8_t old = 0;
    if (!reg_rd(dev, reg, &old)) return 0;
    return reg_wr(dev, reg, (uint8_t)((old & ~mask) | (val & mask)));
}

static void vbus_hw_off_locked(void)
{
    static const uint8_t hidden[5] = { 0x07U, 0x96U, 0x69U, 0xC3U, 0x3CU };

    if (vb.is_wpc) {
        gpio_set_mode(17U, 0U);
        gpio_set_mode(18U, 0U);
        wr32(GPIO_DOUT_CLR(17U), 1U << 17);     /* USBC_OTG_EN = 0 */
        wr32(GPIO_DIR_SET(17U), (1U << 17) | (1U << 18));
        udelay(3000U);
        wr32(GPIO_DOUT_CLR(18U), 1U << 18);     /* NCP3902 input FET back on */
    } else {
        uint8_t devid = 0;
        if (reg_rd(MT6370_PMU, 0x00U, &devid) && (devid & 0xF0U) == 0xE0U) {
            i2c0_xfer(MT6370_PMU, hidden, 5U, NULL, 0U);
            reg_upd(MT6370_PMU, 0x11U, 1U << 0, 0U);    /* OPA_MODE = 0 (boost OFF) */
            reg_wr(MT6370_PMU, 0x33U, 0x73U);           /* restore normal gate drive */
            reg_wr(MT6370_PMU, 0x07U, 0x00U);           /* exit hidden mode */
        }
    }
    /* Restore Type-C ROLE_CONTROL to Sink Rd (0x0A) so PC/charger attach works safely */
    reg_wr(MT6370_TCPC, 0x1AU, 0x0AU);
    vb.state = HV_VBUS_OFF;
}

static int vbus_hw_on_locked(void)
{
    static const uint8_t hidden[5] = { 0x07U, 0x96U, 0x69U, 0xC3U, 0x3CU };
    uint8_t pwr = 0;

    if (!reg_rd(MT6370_TCPC, 0x1EU, &pwr)) return HV_VBUS_OFF;
    if ((pwr & (1U << 3)) == 0U) {
        reg_wr(MT6370_TCPC, 0x23U, 0x33U);      /* EnableVbusDetect */
        udelay(5000U);
        if (!reg_rd(MT6370_TCPC, 0x1EU, &pwr)) return HV_VBUS_OFF;
    }

    /* HARDWARE INTERLOCK: NEVER turn on 5V boost if external VBUS (PC/charger) is present! */
    if ((pwr & (1U << 2)) != 0U) {
        vb.state = HV_VBUS_BLOCKED_EXT5V;
        return vb.state;
    }

    /* Advertise Rp default on CC1/CC2 so USB-C OTG peripherals recognize Host power */
    reg_wr(MT6370_TCPC, 0x1AU, 0x05U);

    if (vb.is_wpc) {
        gpio_set_mode(17U, 0U);
        gpio_set_mode(18U, 0U);
        wr32(GPIO_DOUT_CLR(17U), 1U << 17);
        wr32(GPIO_DOUT_SET(18U), 1U << 18);     /* NCP3902 input FET off */
        wr32(GPIO_DIR_SET(17U), (1U << 17) | (1U << 18));
        udelay(3000U);
        wr32(GPIO_DOUT_SET(17U), 1U << 17);     /* USBC_OTG_EN = 1 */
        vb.state = HV_VBUS_ON;
        return vb.state;
    }

    uint8_t val = 0;
    if (!reg_rd(MT6370_PMU, 0x00U, &val) || (val & 0xF0U) != 0xE0U) {
        reg_wr(MT6370_TCPC, 0x1AU, 0x0AU);
        vb.state = HV_VBUS_OFF;
        return vb.state;
    }

    i2c0_xfer(MT6370_PMU, hidden, 5U, NULL, 0U);
    reg_upd(MT6370_PMU, 0x1DU, 1U << 7, 0U);            /* charger WDT off */
    reg_upd(MT6370_PMU, 0x1AU, 0x07U, 3U);              /* OTG_OC = 1.3 A */
    reg_upd(MT6370_PMU, 0x15U, 0xFCU, (uint8_t)(25U << 2)); /* 5.05 V */
    reg_wr(MT6370_PMU, 0x33U, 0x7CU);
    reg_upd(MT6370_PMU, 0x11U, 1U << 0, 1U << 0);       /* OPA_MODE = boost */
    udelay(20000U);

    val = 0;
    if (!reg_rd(MT6370_PMU, 0x11U, &val) || (val & 1U) == 0U) {
        reg_upd(MT6370_PMU, 0x11U, 1U << 0, 0U);
        reg_wr(MT6370_PMU, 0x33U, 0x73U);
        reg_wr(MT6370_PMU, 0x07U, 0x00U);
        reg_wr(MT6370_TCPC, 0x1AU, 0x0AU);
        vb.state = HV_VBUS_OFF;
        return vb.state;
    }
    reg_wr(MT6370_PMU, 0x35U, 0x00U);
    reg_wr(MT6370_PMU, 0x07U, 0x00U);                   /* exit hidden mode */

    vb.state = HV_VBUS_ON;
    return vb.state;
}

void hv_vbus_init(void)
{
    hv_lock(&vb.lock);
    i2c0_init();
    gpio_set_mode(122U, 0U);
    vb.is_wpc = (rd32(GPIO_DIN(122U)) & (1U << (122U % 32U))) ? 1U : 0U;
    vb.inited = 1U;

    /* Guarantee OTG VBUS boost is OFF on boot without disturbing an active PC/charger attach */
    if (vb.is_wpc) {
        gpio_set_mode(17U, 0U);
        if (rd32(GPIO_DIN(17U)) & (1U << 17)) {
            vbus_hw_off_locked();
        } else {
            vb.state = HV_VBUS_OFF;
        }
    } else {
        uint8_t opa = 0;
        if (reg_rd(MT6370_PMU, 0x11U, &opa) && (opa & 1U)) {
            vbus_hw_off_locked();
        } else {
            vb.state = HV_VBUS_OFF;
        }
    }

    /* Disable TCPC auto-idle so I2C reads to 0x4E (VBUS/CC status) never NACK */
    reg_upd(MT6370_TCPC, 0x9BU, 1U << 3, 0U);

    /* Ensure TCPC ROLE_CONTROL is Sink Rd (0x0A) and VBUS detector is active */
    if (vb.state != HV_VBUS_ON) {
        reg_wr(MT6370_TCPC, 0x1AU, 0x0AU);
    }
    uint8_t pwr = 0;
    if (reg_rd(MT6370_TCPC, 0x1EU, &pwr) && (pwr & (1U << 3)) == 0U) {
        reg_wr(MT6370_TCPC, 0x23U, 0x33U);
    }
    hv_unlock(&vb.lock);

    hv_chg_maintain();
    hv_puts(COL_GREEN, "  [EL2] USB-C OTG VBUS: OFF by default (safe toggle in [KB] panel)\n");
}

int hv_vbus_toggle(void)
{
    int prev, st;
    hv_lock(&vb.lock);
    if (!vb.inited) i2c0_init();
    prev = vb.state;
    if (vb.state == HV_VBUS_ON) {
        vbus_hw_off_locked();
        st = vb.state;
    } else {
        st = vbus_hw_on_locked();
    }
    hv_unlock(&vb.lock);
    if (prev != HV_VBUS_ON && st == HV_VBUS_ON) {
        hv_usb_cdc_set_host_mode(1);
    } else if (prev == HV_VBUS_ON && st == HV_VBUS_OFF) {
        hv_usb_cdc_set_host_mode(0);
    }
    return st;
}

void hv_vbus_off(void)
{
    hv_lock(&vb.lock);
    if (vb.inited && vb.state == HV_VBUS_ON) {
        vbus_hw_off_locked();
    }
    hv_unlock(&vb.lock);
}

int hv_vbus_get_state(void)
{
    return vb.state;
}

int hv_vbus_poll(void)
{
    int changed = 0, back_to_dev = 0;
    hv_lock(&vb.lock);
    if (vb.inited && vb.state == HV_VBUS_ON && !vb.is_wpc) {
        uint8_t val = 0;
        if (reg_rd(MT6370_PMU, 0x11U, &val) && (val & 1U) == 0U) {
            /* Hardware OCP/fault dropped boost -> clean up cleanly */
            vbus_hw_off_locked();
            changed = 1;
            back_to_dev = 1;
        }
    } else if (vb.inited && vb.state == HV_VBUS_BLOCKED_EXT5V) {
        /* Clear the transient red warning once external 5V is unplugged */
        uint8_t pwr = 0;
        if (reg_rd(MT6370_TCPC, 0x1EU, &pwr) && (pwr & (1U << 2)) == 0U) {
            vb.state = HV_VBUS_OFF;
            changed = 1;
        }
    }
    hv_unlock(&vb.lock);
    if (back_to_dev) hv_usb_cdc_set_host_mode(0);
    return changed;
}

static void chg_apply_locked(void)
{
    if (!vb.inited || vb.state == HV_VBUS_ON) return;

    uint8_t devid = 0;
    if (!reg_rd(MT6370_PMU, 0x00U, &devid) || (devid & 0xF0U) != 0xE0U) return;

    /* Keep TCPC awake & VBUS detect active */
    reg_upd(MT6370_TCPC, 0x9BU, 1U << 3, 0U);
    uint8_t pwr = 0, cc = 0;
    if (reg_rd(MT6370_TCPC, 0x1EU, &pwr) && !(pwr & (1U << 3))) {
        reg_wr(MT6370_TCPC, 0x23U, 0x33U);
    }
    (void)reg_rd(MT6370_TCPC, 0x1DU, &cc);

    /* Choose input current limit (AICR) safely:
     * MIVR = 4.50 V protects any host USB port from sagging, while allowing full
     * charging current on USB 3.x / Type-C 1.5A / 3.0A / wall chargers even during USB Serial! */
    uint32_t ma = vb.aicr_override_ma;
    if (ma == 0U) {
        uint32_t cc1 = cc & 3U;
        uint32_t cc2 = (cc >> 2) & 3U;
        uint32_t rp  = (cc1 > cc2) ? cc1 : cc2;
        if (rp == 3U)      ma = 2000U;      /* Type-C 3.0A Rp */
        else if (rp == 2U) ma = 1500U;      /* Type-C 1.5A Rp */
        else               ma = 1200U;      /* Default USB / USB-A (MIVR 4.50V auto-limits if port is 500mA) */
    }
    if (ma < 500U)  ma = 500U;
    if (ma > 2500U) ma = 2500U;
    uint32_t aicr_code = (ma - 100U) / 50U;
    if (aicr_code > 63U) aicr_code = 63U;

    reg_upd(MT6370_PMU, 0x1DU, 1U << 7, 0U);                /* disable 40s charger WDT */
    reg_upd(MT6370_PMU, 0x11U, 1U << 6, 0U);                /* HZ = 0 (allow charging) */
    reg_upd(MT6370_PMU, 0x14U, 0xFEU, (uint8_t)(0x25U << 1)); /* VOREG = 4.27 V (Fire HD 8 spec) */
    reg_upd(MT6370_PMU, 0x16U, 0xFEU, (uint8_t)(0x06U << 1)); /* VMIVR = 4.50 V (host port protection) */
    reg_upd(MT6370_PMU, 0x17U, 0xFCU, (uint8_t)(19U << 2));   /* ICHG = 2000 mA */
    /* IAICR = ma, AICR_EN = 1, ILIM_EN = 0 (do not let hardware ILIM clamp to 500 mA) */
    reg_wr(MT6370_PMU, 0x13U, (uint8_t)((aicr_code << 2) | (1U << 1)));
    /* TE_EN = 1, IINLMTSEL = 2 (AICR), CFO_EN = 1, CHG_EN = 1 */
    reg_upd(MT6370_PMU, 0x12U, 0x1FU, 0x1BU);
    vb.last_aicr_ma = 100U + aicr_code * 50U;
}

void hv_chg_maintain(void)
{
    hv_lock(&vb.lock);
    chg_apply_locked();
    hv_unlock(&vb.lock);
}

int hv_chg_set_aicr_ma(uint32_t ma)
{
    if (ma != 0U && (ma < 500U || ma > 2500U)) return 0;
    hv_lock(&vb.lock);
    vb.aicr_override_ma = ma;
    chg_apply_locked();
    hv_unlock(&vb.lock);
    return 1;
}

void hv_chg_get_diag(uint8_t *pmu_out, uint8_t *tcpc_out, uint32_t *aicr_ma)
{
    static const uint8_t pmu_regs[10] = { 0x11, 0x12, 0x13, 0x14, 0x16, 0x17, 0x1D, 0x27, 0x4A, 0xD8 };
    static const uint8_t tcpc_regs[4] = { 0x1A, 0x1D, 0x1E, 0x9B };
    hv_lock(&vb.lock);
    if (!vb.inited) i2c0_init();
    if (pmu_out) {
        for (uint32_t i = 0; i < 10U; ++i) {
            uint8_t v = 0xFFU;
            (void)reg_rd(MT6370_PMU, pmu_regs[i], &v);
            pmu_out[i] = v;
        }
    }
    if (tcpc_out) {
        for (uint32_t i = 0; i < 4U; ++i) {
            uint8_t v = 0xFFU;
            (void)reg_rd(MT6370_TCPC, tcpc_regs[i], &v);
            tcpc_out[i] = v;
        }
    }
    if (aicr_ma) *aicr_ma = vb.last_aicr_ma;
    hv_unlock(&vb.lock);
}

int hv_i2c0_rd_n(uint8_t dev, uint8_t reg, uint8_t *buf, uint32_t len)
{
    int ok;
    hv_lock(&vb.lock);
    if (!vb.inited) i2c0_init();
    ok = i2c0_xfer(dev, &reg, 1U, buf, len);
    hv_unlock(&vb.lock);
    return ok;
}

int hv_i2c0_rd(uint8_t dev, uint8_t reg, uint8_t *val)
{
    return hv_i2c0_rd_n(dev, reg, val, 1U);
}

int hv_i2c0_wr_n(uint8_t dev, const uint8_t *buf, uint32_t len)
{
    int ok;
    hv_lock(&vb.lock);
    if (!vb.inited) i2c0_init();
    ok = i2c0_xfer(dev, buf, len, NULL, 0U);
    hv_unlock(&vb.lock);
    return ok;
}

int hv_i2c0_wr(uint8_t dev, uint8_t reg, uint8_t val)
{
    uint8_t buf[2] = { reg, val };
    return hv_i2c0_wr_n(dev, buf, 2U);
}

int hv_i2c0_upd(uint8_t dev, uint8_t reg, uint8_t mask, uint8_t val)
{
    int ok = 0;
    uint8_t old = 0;
    hv_lock(&vb.lock);
    if (!vb.inited) i2c0_init();
    if (reg_rd(dev, reg, &old)) {
        ok = reg_wr(dev, reg, (uint8_t)((old & ~mask) | (val & mask)));
    }
    hv_unlock(&vb.lock);
    return ok;
}

#else
static int qemu_vbus;
void hv_vbus_init(void) { qemu_vbus = HV_VBUS_OFF; }
int  hv_vbus_toggle(void) { qemu_vbus = (qemu_vbus == HV_VBUS_ON) ? HV_VBUS_OFF : HV_VBUS_ON; return qemu_vbus; }
void hv_vbus_off(void) { qemu_vbus = HV_VBUS_OFF; }
int  hv_vbus_get_state(void) { return qemu_vbus; }
int  hv_vbus_poll(void) { return 0; }
void hv_chg_maintain(void) {}
int  hv_chg_set_aicr_ma(uint32_t ma) { (void)ma; return 1; }
void hv_chg_get_diag(uint8_t *pmu_out, uint8_t *tcpc_out, uint32_t *aicr_ma)
{
    if (pmu_out) for (int i = 0; i < 10; ++i) pmu_out[i] = 0;
    if (tcpc_out) for (int i = 0; i < 4; ++i) tcpc_out[i] = 0;
    if (aicr_ma) *aicr_ma = 0;
}
int  hv_i2c0_rd_n(uint8_t dev, uint8_t reg, uint8_t *buf, uint32_t len) { (void)dev; (void)reg; (void)buf; (void)len; return 0; }
int  hv_i2c0_rd(uint8_t dev, uint8_t reg, uint8_t *val) { (void)dev; (void)reg; *val = 0; return 0; }
int  hv_i2c0_wr_n(uint8_t dev, const uint8_t *buf, uint32_t len) { (void)dev; (void)buf; (void)len; return 0; }
int  hv_i2c0_wr(uint8_t dev, uint8_t reg, uint8_t val) { (void)dev; (void)reg; (void)val; return 0; }
int  hv_i2c0_upd(uint8_t dev, uint8_t reg, uint8_t mask, uint8_t val) { (void)dev; (void)reg; (void)mask; (void)val; return 0; }
#endif
