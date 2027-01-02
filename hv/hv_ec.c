/*
 * hv_ec.c - EL2 Virtual Platform EC (0x11251000) & Virtual PWM v4 Backlight (0x11252000)
 *
 * Bridges MT6357 Fuel Gauge (PWRAP 0x0D08/0x0D0A/0x0D8A) + MT6370 Charger/ADC/WLED
 * (I2C0 0x34 / TCPC 0x4E) to:
 *   1) Windows ACPI CmBatt.sys (PNP0C0A) & AC Adapter (ACPI0003) via trapped MMIO @ 0x11251000
 *   2) MT6370 WLED 11-bit backlight dimming (0..1365, GPIO 79 bl_en) via:
 *      - EL2 OSK utility bar [-]/[+] buttons
 *      - EC MMIO 0x11251020 (0..100%)
 *      - Virtual Rockchip PWM v4 block @ 0x11252000 (for maliwddm DXGK_BRIGHTNESS_INTERFACE)
 */
#include "hv_vtouch.h"

#define EC_IPA          0x11251000ULL
#define PWM_IPA         0x11252000ULL
#define BTST_IPA        0x11253000ULL

#define MT6370_PMU      0x34U
#define MT6370_TCPC     0x4EU

/* MT6370 charger / ADC / WLED registers (I2C0 0x34) */
#define MT6370_CHG_ADC      0x21U   /* [7:4] chan (4=VBAT), bit 0 = START */
#define MT6370_CHG_STAT     0x4AU   /* [7:6] 0=READY, 1=CHARGING, 2=DONE, 3=FAULT */
#define MT6370_ADC_DATA_H   0x4CU   /* 2-byte big-endian; VBAT scale = 5 mV/LSB */
#define MT6370_BL_EN        0xA0U   /* bit 6 = BL_EN, bit 7 = EXT_EN, [5:2] = CH */
#define MT6370_BL_DIM2_L    0xA4U   /* [2:0] low 3 bits of (brightness - 1) */
#define MT6370_BL_DIM2_H    0xA5U   /* [7:0] high 8 bits of (brightness - 1) */

#define BL_MAX_RAW      1365U       /* Amazon Fire HD 8 2020 stock max brightness */

/* MT6357 Fuel Gauge ADC registers (PWRAP) */
#define MT6357_FGADC_CON0       0x0D08U /* bit 0 = FG_ON */
#define MT6357_FGADC_CON1       0x0D0AU /* [3:0] 1=READ_PRE, 8=CLEAR; bit 15 = LATCHDATA_ST */
#define MT6357_FGADC_CUR_CON0   0x0D8AU /* signed 16-bit current: 314.331 uA * 0.98 / LSB */

/* GPIO 79 (bl_en, Active High) */
#define GPIO_DOUT_SET(p) (0x100050A4ULL + ((p) / 32U) * 0x10U)
#define GPIO_DOUT_CLR(p) (0x100050A8ULL + ((p) / 32U) * 0x10U)
#define GPIO_DIR_SET(p)  (0x10005144ULL + ((p) / 32U) * 0x10U)
#define GPIO_MODE(p)     (0x100051E0ULL + ((p) / 10U) * 0x10U)

#define BAT_DESIGN_MAH  4561U       /* Amazon Fire HD 8 2020 Li-ion design capacity */
#define BAT_R_INT_MOHM  95          /* Factory internal resistance 95 mOhm */

/* Official Amazon Fire HD 8 2020 OCV-to-capacity table (uV, %) from mt8168-amazon-onyx.dts */
static const struct {
    int32_t uv;
    int32_t pct;
} kOcvTable[] = {
    { 4243800, 100 }, { 4189034, 95 }, { 4138008, 90 },
    { 4089522,  85 }, { 4045876, 80 }, { 4001621, 75 },
    { 3967125,  70 }, { 3929945, 65 }, { 3879784, 60 },
    { 3849106,  55 }, { 3827750, 50 }, { 3810459, 45 },
    { 3796559,  40 }, { 3784962, 35 }, { 3770942, 30 },
    { 3753452,  25 }, { 3735342, 20 }, { 3705488, 15 },
    { 3686980,  10 }, { 3627720,  5 }, { 3073000,  0 },
};

static struct {
    hv_lock_t lock;
    uint32_t  bat_state;        /* ACPI _BST[0]: bit0=dischg, bit1=chg, bit2=crit */
    uint32_t  bat_rate_ma;      /* ACPI _BST[1]: abs(current) in mA */
    uint32_t  bat_rem_mah;      /* ACPI _BST[2]: remaining mAh */
    uint32_t  bat_volt_mv;      /* ACPI _BST[3]: voltage in mV */
    uint32_t  ac_online;        /* ACPI _PSR: 0 or 1 */
    uint32_t  bat_pct;          /* 0..100 */
    int32_t   bat_cur_ma;       /* signed: +charging, -discharging */
    uint32_t  pct_inited;
    uint32_t  adc_pending;
    uint32_t  bl_raw;           /* 0..1365 */
    uint32_t  bl_pct;           /* 0..100 */
    uint32_t  pwm_pending_duty; /* shadow duty for virtual PWM v4 block */
} ec;

#ifndef HV_QEMU_TEST

static void udelay(uint32_t us)
{
    uint64_t end = hv_cntpct() + (uint64_t)us * 13ULL;
    while (hv_cntpct() < end) {
        __asm__ volatile("yield");
    }
}

static void gpio79_set(int high)
{
    uint32_t pin = 79U;
    uint32_t shift = (pin % 10U) * 3U;
    uint32_t v = rd32(GPIO_MODE(pin));
    wr32(GPIO_MODE(pin), v & ~(7U << shift));
    if (high) wr32(GPIO_DOUT_SET(pin), 1U << (pin % 32U));
    else      wr32(GPIO_DOUT_CLR(pin), 1U << (pin % 32U));
    wr32(GPIO_DIR_SET(pin), 1U << (pin % 32U));
}

static int32_t ocv_to_pct(int32_t ocv_uv)
{
    uint32_t n = (uint32_t)(sizeof kOcvTable / sizeof kOcvTable[0]);
    if (ocv_uv >= kOcvTable[0].uv) return 100;
    if (ocv_uv <= kOcvTable[n - 1U].uv) return 0;
    for (uint32_t i = 0; i + 1U < n; ++i) {
        if (ocv_uv >= kOcvTable[i + 1U].uv) {
            int32_t hi_v = kOcvTable[i].uv, lo_v = kOcvTable[i + 1U].uv;
            int32_t hi_p = kOcvTable[i].pct, lo_p = kOcvTable[i + 1U].pct;
            int32_t dv = hi_v - lo_v;
            if (dv <= 0) return lo_p;
            return lo_p + (int32_t)(((int64_t)(ocv_uv - lo_v) * (hi_p - lo_p) + dv / 2) / dv);
        }
    }
    return 50;
}

static int read_fg_current_ma(int32_t *out_ma)
{
    uint16_t con0 = 0, st = 0, raw = 0;
    if (!hv_pwrap_read(MT6357_FGADC_CON0, &con0) || !(con0 & 1U)) return 0;

    if (!hv_pwrap_update(MT6357_FGADC_CON1, 0x000FU, 0x0001U)) return 0;
    int got = 0;
    for (uint32_t i = 0; i < 100U; ++i) {
        if (hv_pwrap_read(MT6357_FGADC_CON1, &st) && (st & 0x8000U)) { got = 1; break; }
        udelay(50U);
    }
    if (got) {
        got = hv_pwrap_read(MT6357_FGADC_CUR_CON0, &raw);
    }
    /* Always clear latch */
    hv_pwrap_update(MT6357_FGADC_CON1, 0x000FU, 0x0008U);
    for (uint32_t i = 0; i < 100U; ++i) {
        if (hv_pwrap_read(MT6357_FGADC_CON1, &st) && !(st & 0x8000U)) break;
        udelay(50U);
    }
    hv_pwrap_update(MT6357_FGADC_CON1, 0x000FU, 0x0000U);

    if (!got) return 0;
    int64_t cur_ua = ((int64_t)(int16_t)raw * 314331LL * 980LL) / 1000000LL;
    *out_ma = (int32_t)(cur_ua / 1000LL);
    return 1;
}

static void apply_bl_hw(uint32_t raw)
{
    if (raw > BL_MAX_RAW) raw = BL_MAX_RAW;
    if (raw > 0U) {
        uint32_t code = raw - 1U;
        uint8_t buf[3] = { MT6370_BL_DIM2_L, (uint8_t)(code & 0x07U), (uint8_t)((code >> 3) & 0xFFU) };
        hv_i2c0_wr_n(MT6370_PMU, buf, 3U);
        gpio79_set(1);
        hv_i2c0_upd(MT6370_PMU, MT6370_BL_EN, 1U << 6, 1U << 6);
    } else {
        hv_i2c0_upd(MT6370_PMU, MT6370_BL_EN, 1U << 6, 0U);
        gpio79_set(0);
    }
}

static uint32_t read_bl_hw(void)
{
    uint8_t en = 0, dim[2] = { 0, 0 };
    if (!hv_i2c0_rd(MT6370_PMU, MT6370_BL_EN, &en)) return BL_MAX_RAW;
    if (!(en & (1U << 6))) return 0U;
    if (!hv_i2c0_rd_n(MT6370_PMU, MT6370_BL_DIM2_L, dim, 2U)) return BL_MAX_RAW;
    uint32_t raw = (((uint32_t)dim[1] << 3) | (dim[0] & 0x07U)) + 1U;
    if (raw > BL_MAX_RAW) raw = BL_MAX_RAW;
    return raw;
}

static void update_battery_sample(uint32_t vbat_mv, int32_t cur_ma, uint32_t ac, uint32_t chg_stat)
{
    /* IR-drop compensated open-circuit voltage */
    int32_t ocv_uv = (int32_t)vbat_mv * 1000 - cur_ma * BAT_R_INT_MOHM;
    int32_t inst_pct = ocv_to_pct(ocv_uv);
    if (ac && chg_stat == 2U) inst_pct = 100;
    else if (inst_pct < 1) inst_pct = 1;

    uint32_t pct;
    if (!ec.pct_inited) {
        pct = (uint32_t)inst_pct;
        ec.pct_inited = 1U;
    } else {
        /* Gentle smoothing (3/4 old + 1/4 new) to prevent jitter */
        pct = (ec.bat_pct * 3U + (uint32_t)inst_pct + 2U) / 4U;
        if (ac && chg_stat == 2U) pct = 100U;
    }
    if (pct > 100U) pct = 100U;

    uint32_t st = 0U;
    if (ac) {
        if (chg_stat == 1U || (chg_stat != 2U && cur_ma > 20)) st = 2U; /* Charging */
        else if (cur_ma < -30) st = 1U;                                /* Discharging */
        else st = 0U;                                                  /* Full / AC idle */
    } else {
        st = 1U;                                                       /* Discharging */
    }
    if (pct <= 5U) st |= 4U;                                           /* Critical */

    uint32_t rate = (uint32_t)(cur_ma < 0 ? -cur_ma : cur_ma);
    if (rate > 5000U) rate = 5000U;

    hv_lock(&ec.lock);
    ec.bat_volt_mv = vbat_mv;
    ec.bat_cur_ma  = cur_ma;
    ec.ac_online   = ac;
    ec.bat_pct     = pct;
    ec.bat_state   = st;
    ec.bat_rate_ma = rate;
    ec.bat_rem_mah = (pct * BAT_DESIGN_MAH + 50U) / 100U;
    hv_unlock(&ec.lock);
}

int hv_ec_poll(void)
{
    uint32_t prev_pct = ec.bat_pct;
    uint32_t prev_ac  = ec.ac_online;

    /* 0. Maintain MT6370 charger configuration (AICR/MIVR/CHG_EN) when not in OTG boost */
    if (hv_vbus_get_state() != HV_VBUS_ON) {
        hv_chg_maintain();
    }

    /* 1. Read AC / external VBUS presence (excluding our own OTG boost) */
    uint8_t tcpc_pwr = 0, chg_reg = 0, ovp_reg = 0;
    uint32_t ac = 0U, chg_stat = 0U;
    int otg = (hv_vbus_get_state() == HV_VBUS_ON);
    if (!otg && hv_i2c0_rd(MT6370_TCPC, 0x1EU, &tcpc_pwr)) {
        if (tcpc_pwr & (1U << 2)) ac = 1U;
    }
    if (!otg && hv_i2c0_rd(MT6370_PMU, 0xD8U, &ovp_reg)) {
        if ((ovp_reg & (1U << 4)) == 0U) ac = 1U; /* bit 4 = VBUS_UVP (0 = VBUS good) */
    }
    if (hv_i2c0_rd(MT6370_PMU, MT6370_CHG_STAT, &chg_reg)) {
        chg_stat = (chg_reg >> 6) & 3U;
        if (!otg && (chg_stat == 1U || chg_stat == 2U)) ac = 1U;
    }

    /* 2. Read completed MT6370 VBAT ADC (non-blocking) and kick next conversion */
    uint32_t vbat_mv = ec.bat_volt_mv ? ec.bat_volt_mv : 3850U;
    uint8_t adc_ctl = 0;
    if (ec.adc_pending && hv_i2c0_rd(MT6370_PMU, MT6370_CHG_ADC, &adc_ctl) && !(adc_ctl & 1U)) {
        uint8_t raw[2] = { 0, 0 };
        if (hv_i2c0_rd_n(MT6370_PMU, MT6370_ADC_DATA_H, raw, 2U)) {
            uint32_t mv = (((uint32_t)raw[0] << 8) | raw[1]) * 5U;
            if (mv >= 2800U && mv <= 4550U) vbat_mv = mv;
        }
        ec.adc_pending = 0U;
    }
    if (!ec.adc_pending) {
        if (hv_i2c0_wr(MT6370_PMU, MT6370_CHG_ADC, (4U << 4) | 1U)) {
            ec.adc_pending = 1U;
        }
    }

    /* 3. Read MT6357 FGADC instantaneous current */
    int32_t cur_ma = ec.bat_cur_ma;
    read_fg_current_ma(&cur_ma);

    update_battery_sample(vbat_mv, cur_ma, ac, chg_stat);
    return (ec.bat_pct != prev_pct || ec.ac_online != prev_ac);
}

void hv_ec_set_bl_raw(uint32_t raw)
{
    if (raw > BL_MAX_RAW) raw = BL_MAX_RAW;
    apply_bl_hw(raw);
    hv_lock(&ec.lock);
    ec.bl_raw = raw;
    ec.pwm_pending_duty = raw;
    ec.bl_pct = (raw * 100U + BL_MAX_RAW / 2U) / BL_MAX_RAW;
    hv_unlock(&ec.lock);
    hv_cpufreq_set_standby(raw == 0U ? 1 : 0);
}

void hv_ec_set_bl_pct(uint32_t pct)
{
    if (pct > 100U) pct = 100U;
    uint32_t raw = (pct == 0U) ? 0U : ((pct * BL_MAX_RAW + 50U) / 100U);
    if (pct > 0U && raw < 25U) raw = 25U;
    apply_bl_hw(raw);
    hv_lock(&ec.lock);
    ec.bl_raw = raw;
    ec.pwm_pending_duty = raw;
    ec.bl_pct = pct;
    hv_unlock(&ec.lock);
}

void hv_ec_step_bl(int32_t delta_pct)
{
    int32_t next = (int32_t)ec.bl_pct + delta_pct;
    /* Keep interactive OSK dimming between 10% and 100% so screen never goes dark accidentally */
    if (next < 10) next = 10;
    if (next > 100) next = 100;
    hv_ec_set_bl_pct((uint32_t)next);
}

static uint32_t ec_rd(uint32_t off, uint32_t bytes)
{
    (void)bytes;
    switch (off & ~3U) {
    case 0x00U: return 0x4F4E5958U; /* "ONYX" */
    case 0x04U: return ec.bat_state;
    case 0x08U: return ec.bat_rate_ma;
    case 0x0CU: return ec.bat_rem_mah;
    case 0x10U: return ec.bat_volt_mv;
    case 0x14U: return ec.ac_online;
    case 0x18U: return ec.bat_pct;
    case 0x1CU: return (hv_cpufreq_get_mhz() << 16) | ((uint32_t)hv_cpufreq_get_temp_c() & 0xFFFFU);
    case 0x20U: return ec.bl_pct;
    case 0x24U: return ec.bl_raw;
    default:    return 0U;
    }
}

static void ec_wr(uint32_t off, uint32_t val, uint32_t bytes)
{
    (void)bytes;
    if ((off & ~3U) == 0x20U) {
        hv_ec_set_bl_pct(val);
        hv_osk_refresh_bar();
    }
}

/* Virtual Rockchip PWM v4 interface @ 0x11252000 for maliwddm backlight.c */
static uint32_t pwm_rd(uint32_t off, uint32_t bytes)
{
    (void)bytes;
    switch (off & ~3U) {
    case 0x00U: return 0x04000000U; /* VERSION major = 4 */
    case 0x04U: return 0x00000003U; /* PWM_EN | PWM_CLK_EN */
    case 0x10U: return BL_MAX_RAW;  /* PERIOD = 1365 */
    case 0x14U: return ec.bl_raw;   /* DUTY */
    default:    return 0U;
    }
}

static void pwm_wr(uint32_t off, uint32_t val, uint32_t bytes)
{
    (void)bytes;
    switch (off & ~3U) {
    case 0x14U:
        ec.pwm_pending_duty = val;
        break;
    case 0x04U:
        if (val & 0x00000004U) {    /* CTRL_UPDATE_EN */
            hv_ec_set_bl_raw(ec.pwm_pending_duty);
            hv_osk_refresh_bar();
        }
        break;
    default:
        break;
    }
}

/* Read-only MT6631 Bluetooth STP handoff status block @ 0x11253000 for mtk6631b.sys */
static uint32_t btst_rd(uint32_t off, uint32_t bytes)
{
    uint32_t flags = 0, adie = 0;
    int32_t btrc = 0;
    (void)bytes;
    hv_connsys_get_bt_handoff(&flags, &btrc, &adie);
    switch (off & ~3U) {
    case 0x00U: return 0x42545354U; /* "BTST" */
    case 0x04U: return flags;       /* bit24=full_mode, bit16=bt_ready, [10:8]=txseq, [2:0]=txack */
    case 0x08U: return (uint32_t)btrc;
    case 0x0CU: return adie;
    default:    return 0U;
    }
}

static void btst_wr(uint32_t off, uint32_t val, uint32_t bytes)
{
    (void)off; (void)val; (void)bytes;
}

int hv_ec_mmio(struct hv_regs *regs, uint64_t ipa, uint32_t esr)
{
    if (ipa >= EC_IPA && ipa < EC_IPA + 0x1000ULL) {
        return hv_mmio_emulate(regs, esr, (uint32_t)(ipa - EC_IPA), ec_rd, ec_wr);
    }
    if (ipa >= PWM_IPA && ipa < PWM_IPA + 0x1000ULL) {
        return hv_mmio_emulate(regs, esr, (uint32_t)(ipa - PWM_IPA), pwm_rd, pwm_wr);
    }
    if (ipa >= BTST_IPA && ipa < BTST_IPA + 0x1000ULL) {
        return hv_mmio_emulate(regs, esr, (uint32_t)(ipa - BTST_IPA), btst_rd, btst_wr);
    }
    return 0;
}

void hv_ec_init(void)
{
    hv_s2_unmap_page(EC_IPA);
    hv_s2_unmap_page(PWM_IPA);
    hv_s2_unmap_page(BTST_IPA);

    ec.bl_raw = read_bl_hw();
    ec.pwm_pending_duty = ec.bl_raw;
    ec.bl_pct = (ec.bl_raw * 100U + BL_MAX_RAW / 2U) / BL_MAX_RAW;

    /* Trigger initial MT6370 VBAT ADC conversion and wait 40 ms once for real boot reading */
    if (hv_i2c0_wr(MT6370_PMU, MT6370_CHG_ADC, (4U << 4) | 1U)) {
        ec.adc_pending = 1U;
        udelay(40000U);
    }
    hv_ec_poll();

    hv_puts(COL_GREEN, "  [EL2] Platform EC ready: BAT=");
    hv_putdec(COL_WHITE, ec.bat_pct);
    hv_puts(COL_WHITE, "% (");
    hv_putdec(COL_WHITE, ec.bat_volt_mv);
    hv_puts(COL_WHITE, " mV");
    if (ec.ac_online) hv_puts(COL_GREEN, " AC");
    hv_puts(COL_WHITE, ") BL=");
    hv_putdec(COL_WHITE, ec.bl_pct);
    hv_puts(COL_WHITE, "%\n");
}

uint32_t hv_ec_get_bat_pct(void)  { return ec.bat_pct; }
uint32_t hv_ec_get_ac_online(void){ return ec.ac_online; }
uint32_t hv_ec_get_bl_pct(void)   { return ec.bl_pct; }
uint32_t hv_ec_get_bat_mv(void)   { return ec.bat_volt_mv; }
int32_t  hv_ec_get_bat_ma(void)   { return ec.bat_cur_ma; }

#else
void hv_ec_init(void) { ec.bat_pct = 85; ec.bat_volt_mv = 4050; ec.bat_rem_mah = 3877; ec.bl_pct = 80; ec.bl_raw = 1092; }
int  hv_ec_poll(void) { return 0; }
int  hv_ec_mmio(struct hv_regs *regs, uint64_t ipa, uint32_t esr) { (void)regs; (void)ipa; (void)esr; return 0; }
void hv_ec_set_bl_raw(uint32_t raw) { ec.bl_raw = raw; }
void hv_ec_set_bl_pct(uint32_t pct) { ec.bl_pct = pct; }
void hv_ec_step_bl(int32_t delta_pct) { (void)delta_pct; }
uint32_t hv_ec_get_bat_pct(void)  { return ec.bat_pct; }
uint32_t hv_ec_get_ac_online(void){ return ec.ac_online; }
uint32_t hv_ec_get_bl_pct(void)   { return ec.bl_pct; }
uint32_t hv_ec_get_bat_mv(void)   { return ec.bat_volt_mv; }
int32_t  hv_ec_get_bat_ma(void)   { return ec.bat_cur_ma; }
#endif
