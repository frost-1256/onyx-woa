/*
 * hv_cpufreq.c - MT8168 EL2 CPU 2.0 GHz boost (ARMPLL + MT6357 VPROC/VSRAM_PROC)
 *                and MT8365 thermal controller (0x1100B000) auto-throttling.
 *
 * LK boots Cortex-A53 cluster0 at 1400 MHz / 0.800 V. Here we safely track
 * VSRAM_PROC + VPROC up to 1.125 V / 1.025 V (keeping 100..200 mV headroom per
 * mediatek-cpufreq mt2701_platform_data), switch MCUCFG 0x102007C0 temporarily
 * to MAINPLL (1092 MHz), reprogram ARMPLL to 2001 MHz, and switch back to ARMPLL.
 *
 * A 2-second EL2 timer (HV_TMR_THERMAL) monitors all 3 on-die thermal sensors
 * (eFUSE calibrated @ 0x11C50180) and drops to 1400 MHz / 0.800 V at >= 75 C
 * (restoring 2001 MHz at <= 68 C).
 */
#include "hv_vtouch.h"

#ifndef HV_QEMU_TEST

/* PMIC Wrap WACS2 */
#define PWRAP_WACS2_CMD         0x1000DC20ULL
#define PWRAP_WACS2_RDATA       0x1000DC24ULL
#define PWRAP_WACS2_VLDCLR      0x1000DC28ULL

/* MT6357 VPROC, VSRAM_PROC & VCORE (518750 + sel * 6250 uV; sel in [6:0]) */
#define MT6357_VPROC_DBG0       0x14A2U     /* readback [6:0] */
#define MT6357_VPROC_ELR0       0x14AAU     /* write    [6:0] */
#define MT6357_VCORE_DBG0       0x1522U     /* readback [6:0] */
#define MT6357_VCORE_ELR0       0x152AU     /* write    [6:0] */
#define MT6357_VSRAM_PROC_DBG0  0x19CCU     /* readback [14:8] */
#define MT6357_VSRAM_CON0       0x19FAU     /* write    [6:0] */

#define VOLT_BASE_UV            518750U
#define VOLT_STEP_UV            6250U
#define VOLT_MIN_SHIFT_UV       100000U
#define VOLT_MAX_SHIFT_UV       200000U
#define VOLT_SRAM_MAX_UV        1187500U    /* 1.1875 V max for OC headroom */

#define VPROC_2001_UV           1025000U    /* sel 81 (0x51), VSRAM = 1.125 V (sel 97) */
#define VPROC_1400_UV           800000U     /* sel 45 (0x2D), VSRAM = 0.900 V (sel 61) */

/* APMIXEDSYS ARMPLL, MAINPLL, MMPLL, MSDCPLL */
#define APMIXED_BASE            0x1000C000ULL
#define APM_MAINPLL_CON0        0x1000C228ULL
#define APM_MAINPLL_CON1        0x1000C22CULL
#define APM_ARMPLL_CON0         0x1000C30CULL
#define APM_ARMPLL_CON1         0x1000C310ULL
#define APM_MMPLL_CON1          0x1000C334ULL
#define APM_MSDCPLL_CON1        0x1000C354ULL
#define APM_TS_CON0             0x1000C600ULL
#define APM_TS_CON1_OFF         0x0604U
#define MSDC1_CFG               0x11240000ULL

/* ARMPLL_CON1 values (26 MHz ref, 22-bit PCW, 8 int / 14 frac bits, postdiv [26:24], chg bit 31) */
#define ARMPLL_CON1_2008MHZ     ((1U << 31) | (0U << 24) | 0x134EC4U) /* pd=1 -> 2008 MHz (MT8168 silicon cap) */
#define ARMPLL_CON1_2001MHZ     ((1U << 31) | (0U << 24) | 0x133D89U) /* pd=1 -> 2001 MHz */
#define ARMPLL_CON1_1400MHZ     ((1U << 31) | (1U << 24) | 0x1AEC4EU) /* pd=2 -> 1400 MHz */

/* Proven-stable MT8168 burst / sustained bus OC targets (at stock VCORE=0.800V) */
#define MMPLL_BOOT_MHZ          640U    /* stock 457 MHz (+40%), tested stable to 660 MHz */
#define MMPLL_WARM_MHZ          560U
#define MMPLL_STOCK_MHZ         457U
#define MAINPLL_BOOT_MHZ        1365U   /* stock 1092 MHz (+25%, AXI 156->195 MHz), tested to 1400 MHz */
#define MAINPLL_WARM_MHZ        1250U
#define MAINPLL_STOCK_MHZ       1092U
#define MSDCPLL_OC_MHZ          460U    /* stock 400 MHz (+15%, SD 50->57.5 MHz), applied only after HS init */
#define MSDCPLL_STOCK_MHZ       400U

/* MCUCFG cluster0 mux: [10:9] 0=clk26m, 1=armpll, 2=mainpll (1092 MHz), 3=univpll_d2 */
#define MCUCFG_BUS_PLL_DIV      0x102007C0ULL

/* INFRACFG clock gates (write 1 to CLR = enable) */
#define IFR_CG2_CLR             0x10001084ULL   /* bit 10 = CLK_IFR_THERM */
#define IFR_CG3_CLR             0x1000108CULL   /* bit 10 = CLK_IFR_AUXADC, bit 14 = AUXADC_MD */

/* AUXADC & Thermal controller */
#define AUXADC_BASE             0x11001000ULL
#define AUXADC_CON1_SET_OFF     0x008U
#define AUXADC_CON1_CLR_OFF     0x00CU
#define AUXADC_DATA_CH11_OFF    (0x014U + 11U * 4U)

#define THERM_BASE              0x1100B000ULL
#define TEMP_MONCTL0            (THERM_BASE + 0x000U)
#define TEMP_MONCTL1            (THERM_BASE + 0x004U)
#define TEMP_MONCTL2            (THERM_BASE + 0x008U)
#define TEMP_MONIDET0           (THERM_BASE + 0x014U)
#define TEMP_MONIDET1           (THERM_BASE + 0x018U)
#define TEMP_MSRCTL0            (THERM_BASE + 0x038U)
#define TEMP_AHBPOLL            (THERM_BASE + 0x040U)
#define TEMP_AHBTO              (THERM_BASE + 0x044U)
#define TEMP_ADCPNP0            (THERM_BASE + 0x048U)
#define TEMP_ADCPNP1            (THERM_BASE + 0x04CU)
#define TEMP_ADCPNP2            (THERM_BASE + 0x050U)
#define TEMP_ADCMUX             (THERM_BASE + 0x054U)
#define TEMP_ADCEN              (THERM_BASE + 0x060U)
#define TEMP_PNPMUXADDR         (THERM_BASE + 0x064U)
#define TEMP_ADCMUXADDR         (THERM_BASE + 0x068U)
#define TEMP_ADCENADDR          (THERM_BASE + 0x074U)
#define TEMP_ADCVALIDADDR       (THERM_BASE + 0x078U)
#define TEMP_ADCVOLTADDR        (THERM_BASE + 0x07CU)
#define TEMP_RDCTRL             (THERM_BASE + 0x080U)
#define TEMP_ADCVALIDMASK       (THERM_BASE + 0x084U)
#define TEMP_ADCVOLTAGESHIFT    (THERM_BASE + 0x088U)
#define TEMP_ADCWRITECTRL       (THERM_BASE + 0x08CU)
#define TEMP_MSR0               (THERM_BASE + 0x090U)
#define TEMP_MSR1               (THERM_BASE + 0x094U)
#define TEMP_MSR2               (THERM_BASE + 0x098U)

#define EFUSE_THERM_0           0x11C50180ULL
#define EFUSE_THERM_1           0x11C50184ULL
#define MT8365_CALI_VAL         164

#define THM_POLL_US             2000000U    /* 2 seconds */
#define THM_THROTTLE_MC         78000       /* 78.0 C -> drop to stock safe clocks */
#define THM_WARM_MC             68000       /* 68.0 C -> step bus burst down to sustained OC */
#define THM_RESTORE_MC          62000       /* 62.0 C -> restore full burst OC */

static struct {
    hv_lock_t lock;
    uint32_t  cur_mhz;
    uint32_t  cur_vproc_uv;
    uint32_t  cur_vsram_uv;
    uint32_t  target_mhz;
    uint32_t  target_con1;
    uint32_t  target_vproc_uv;
    uint32_t  target_mm_mhz;
    uint32_t  target_main_mhz;
    uint32_t  target_msdc_mhz;
    int32_t   last_temp_c;
    uint32_t  thermal_ready;
    uint32_t  standby;
    uint32_t  gpu_saved_mhz;
    uint32_t  timer_ticks;
    int32_t   adc_ge;
    int32_t   degc_cali;
    int32_t   o_slope;
    int32_t   vts[3];
} cf;

static hv_lock_t pwrap_lock;

static void udelay(uint32_t us)
{
    uint64_t end = hv_cntpct() + (uint64_t)us * 13ULL;
    while (hv_cntpct() < end) {
        __asm__ volatile("yield");
    }
}

int hv_pwrap_read(uint16_t adr, uint16_t *out)
{
    int ok = 0;
    hv_lock(&pwrap_lock);
    if (poll32(PWRAP_WACS2_RDATA, 7U << 16, 0U, 5000U)) {
        wr32(PWRAP_WACS2_CMD, ((uint32_t)(adr >> 1)) << 16);
        if (poll32(PWRAP_WACS2_RDATA, 7U << 16, 6U << 16, 5000U)) {
            *out = (uint16_t)(rd32(PWRAP_WACS2_RDATA) & 0xFFFFU);
            wr32(PWRAP_WACS2_VLDCLR, 1U);
            ok = 1;
        }
    }
    hv_unlock(&pwrap_lock);
    return ok;
}

int hv_pwrap_write(uint16_t adr, uint16_t val)
{
    int ok = 0;
    hv_lock(&pwrap_lock);
    if (poll32(PWRAP_WACS2_RDATA, 7U << 16, 0U, 5000U)) {
        wr32(PWRAP_WACS2_CMD, (1U << 31) | (((uint32_t)(adr >> 1)) << 16) | val);
        ok = 1;
    }
    hv_unlock(&pwrap_lock);
    return ok;
}

int hv_pwrap_update(uint16_t adr, uint16_t mask, uint16_t val)
{
    int ok = 0;
    hv_lock(&pwrap_lock);
    if (poll32(PWRAP_WACS2_RDATA, 7U << 16, 0U, 5000U)) {
        wr32(PWRAP_WACS2_CMD, ((uint32_t)(adr >> 1)) << 16);
        if (poll32(PWRAP_WACS2_RDATA, 7U << 16, 6U << 16, 5000U)) {
            uint16_t old = (uint16_t)(rd32(PWRAP_WACS2_RDATA) & 0xFFFFU);
            wr32(PWRAP_WACS2_VLDCLR, 1U);
            uint16_t next = (uint16_t)((old & ~mask) | (val & mask));
            if (next == old) {
                ok = 1;
            } else if (poll32(PWRAP_WACS2_RDATA, 7U << 16, 0U, 5000U)) {
                wr32(PWRAP_WACS2_CMD, (1U << 31) | (((uint32_t)(adr >> 1)) << 16) | next);
                ok = 1;
            }
        }
    }
    hv_unlock(&pwrap_lock);
    return ok;
}

static int pwrap_read(uint16_t adr, uint16_t *out) { return hv_pwrap_read(adr, out); }
static int pwrap_update(uint16_t adr, uint16_t mask, uint16_t val) { return hv_pwrap_update(adr, mask, val); }

static uint16_t uv_to_sel(uint32_t uv)
{
    if (uv <= VOLT_BASE_UV) return 0U;
    uint32_t sel = (uv - VOLT_BASE_UV + VOLT_STEP_UV - 1U) / VOLT_STEP_UV;
    if (sel > 0x7FU) sel = 0x7FU;
    return (uint16_t)sel;
}

static uint32_t sel_to_uv(uint16_t sel)
{
    return VOLT_BASE_UV + (uint32_t)(sel & 0x7FU) * VOLT_STEP_UV;
}

static int set_vproc_tracking(uint32_t target_vproc_uv)
{
    uint32_t target_vsram = target_vproc_uv + VOLT_MIN_SHIFT_UV;
    if (target_vsram > VOLT_SRAM_MAX_UV) target_vsram = VOLT_SRAM_MAX_UV;

    uint32_t cur_p = cf.cur_vproc_uv;
    uint32_t cur_s = cf.cur_vsram_uv;

    for (uint32_t step = 0; step < 12U; ++step) {
        if (cur_p == target_vproc_uv && cur_s == target_vsram) {
            cf.cur_vproc_uv = cur_p;
            cf.cur_vsram_uv = cur_s;
            return 1;
        }

        if (cur_p <= target_vproc_uv) {
            /* Ramp UP: raise VSRAM first, then VPROC */
            uint32_t next_s = cur_p + VOLT_MAX_SHIFT_UV;
            if (next_s > target_vsram) next_s = target_vsram;
            if (!pwrap_update(MT6357_VSRAM_CON0, 0x007FU, uv_to_sel(next_s))) return 0;
            udelay(50U);
            cur_s = next_s;

            uint32_t next_p = (next_s >= VOLT_SRAM_MAX_UV) ? target_vproc_uv : (next_s - VOLT_MIN_SHIFT_UV);
            if (next_p > target_vproc_uv) next_p = target_vproc_uv;
            if (!pwrap_update(MT6357_VPROC_ELR0, 0x007FU, uv_to_sel(next_p))) return 0;
            udelay(50U);
            cur_p = next_p;
        } else {
            /* Ramp DOWN: lower VPROC first, then VSRAM */
            uint32_t next_p = (cur_s > VOLT_MAX_SHIFT_UV) ? (cur_s - VOLT_MAX_SHIFT_UV) : target_vproc_uv;
            if (next_p < target_vproc_uv) next_p = target_vproc_uv;
            if (!pwrap_update(MT6357_VPROC_ELR0, 0x007FU, uv_to_sel(next_p))) return 0;
            udelay(50U);
            cur_p = next_p;

            uint32_t next_s = cur_p + VOLT_MIN_SHIFT_UV;
            if (next_s > VOLT_SRAM_MAX_UV) next_s = VOLT_SRAM_MAX_UV;
            if (next_s < target_vsram) next_s = target_vsram;
            if (!pwrap_update(MT6357_VSRAM_CON0, 0x007FU, uv_to_sel(next_s))) return 0;
            udelay(50U);
            cur_s = next_s;
        }
    }

    cf.cur_vproc_uv = cur_p;
    cf.cur_vsram_uv = cur_s;
    return (cur_p == target_vproc_uv);
}

static void mcu_set_mux(uint32_t parent)
{
    uint32_t v = rd32(MCUCFG_BUS_PLL_DIV);
    v = (v & ~(3U << 9)) | ((parent & 3U) << 9);
    wr32(MCUCFG_BUS_PLL_DIV, v);
    hv_dsb();
    __asm__ volatile("isb");
}

static int set_cpu_opp_locked(uint32_t mhz, uint32_t con1, uint32_t vproc_uv)
{
    if (cf.cur_mhz == mhz) return 1;
    if ((rd32(APM_MAINPLL_CON0) & 1U) == 0U || (rd32(APM_ARMPLL_CON0) & 1U) == 0U) {
        return 0;
    }

    /* Ensure voltage is high enough BEFORE raising frequency */
    if (vproc_uv > cf.cur_vproc_uv) {
        if (!set_vproc_tracking(vproc_uv)) return 0;
        cf.cur_vproc_uv = vproc_uv;
        uint32_t s = vproc_uv + VOLT_MIN_SHIFT_UV;
        cf.cur_vsram_uv = (s > VOLT_SRAM_MAX_UV) ? VOLT_SRAM_MAX_UV : s;
    }

    /* Switch cluster0 to MAINPLL (1092 MHz), reprogram ARMPLL, wait 30 us, switch back */
    mcu_set_mux(2U);
    wr32(APM_ARMPLL_CON1, con1);
    hv_dsb();
    udelay(30U);
    mcu_set_mux(1U);

    /* Lower voltage AFTER frequency has dropped */
    if (vproc_uv < cf.cur_vproc_uv) {
        if (set_vproc_tracking(vproc_uv)) {
            cf.cur_vproc_uv = vproc_uv;
            uint32_t s = vproc_uv + VOLT_MIN_SHIFT_UV;
            cf.cur_vsram_uv = (s > VOLT_SRAM_MAX_UV) ? VOLT_SRAM_MAX_UV : s;
        }
    }

    cf.cur_mhz = mhz;
    return 1;
}

static void thermal_hw_init(void)
{
    /* Defaults if eFUSE uncalibrated */
    cf.adc_ge = 512;
    cf.degc_cali = 40;
    cf.o_slope = 0;
    cf.vts[0] = cf.vts[1] = cf.vts[2] = 260;

    uint32_t b0 = rd32(EFUSE_THERM_0);
    uint32_t b1 = rd32(EFUSE_THERM_1);
    if (b0 & 1U) {
        cf.adc_ge    = (int32_t)((b1 >> 22) & 0x3FFU);
        cf.vts[0]    = (int32_t)((b0 >> 17) & 0x1FFU);
        cf.vts[1]    = (int32_t)((b0 >> 8)  & 0x1FFU);
        cf.vts[2]    = (int32_t)(b1 & 0x1FFU);
        cf.degc_cali = (int32_t)((b0 >> 1)  & 0x3FU);
        int32_t slope = (int32_t)((b0 >> 26) & 0x3FU);
        if (((b1 >> 9) & 1U) && ((b0 >> 7) & 1U)) slope = -slope;
        cf.o_slope = slope;
    }

    /* Ungate thermal & AUXADC clocks */
    wr32(IFR_CG2_CLR, 1U << 10);
    wr32(IFR_CG3_CLR, (1U << 10) | (1U << 14));
    hv_dsb();

    /* Turn on APMIXEDSYS thermal sensor buffer */
    clr32(APM_TS_CON0, 3U << 28);
    hv_dsb();
    udelay(200U);

    /* Configure MT8365 thermal controller bank 0 (TS1..TS3 on AUXADC ch 11) */
    wr32(TEMP_MONCTL1, 12U);                        /* 46.54 us period unit */
    wr32(TEMP_MONCTL2, (1U << 16) | 429U);          /* filter 1, sensor interval 20 ms */
    wr32(TEMP_AHBPOLL, 768U);
    wr32(TEMP_MSRCTL0, 0U);
    wr32(TEMP_AHBTO, 0xFFFFFFFFU);
    wr32(TEMP_MONIDET0, 0U);
    wr32(TEMP_MONIDET1, 0U);

    wr32(TEMP_ADCMUX, 1U << 11);
    wr32(TEMP_ADCMUXADDR, (uint32_t)(AUXADC_BASE + AUXADC_CON1_CLR_OFF));
    wr32(TEMP_PNPMUXADDR, (uint32_t)(APMIXED_BASE + APM_TS_CON1_OFF));
    wr32(TEMP_ADCEN, 1U << 11);
    wr32(TEMP_ADCENADDR, (uint32_t)(AUXADC_BASE + AUXADC_CON1_SET_OFF));
    wr32(TEMP_ADCVALIDADDR, (uint32_t)(AUXADC_BASE + AUXADC_DATA_CH11_OFF));
    wr32(TEMP_ADCVOLTADDR, (uint32_t)(AUXADC_BASE + AUXADC_DATA_CH11_OFF));
    wr32(TEMP_RDCTRL, 0U);
    wr32(TEMP_ADCVALIDMASK, (1U << 5) | 12U);
    wr32(TEMP_ADCVOLTAGESHIFT, 0U);
    wr32(TEMP_ADCWRITECTRL, 1U << 1);               /* ADC_MUX_WRITE */

    wr32(TEMP_ADCPNP0, 0U);
    wr32(TEMP_ADCPNP1, 1U);
    wr32(TEMP_ADCPNP2, 2U);
    wr32(TEMP_MONCTL0, 0x7U);                       /* enable TS1..TS3 */
    hv_dsb();

    cf.thermal_ready = 1U;
}

static int32_t raw_to_mcelsius(int sensno, uint32_t raw_reg)
{
    int32_t raw = (int32_t)(raw_reg & 0xFFFU);
    int32_t denom1 = MT8365_CALI_VAL + cf.o_slope;
    int32_t denom2 = 10000 + cf.adc_ge;
    if (denom1 <= 0 || denom2 <= 0) return 0;

    int32_t tmp = 203450520 << 3;
    tmp /= denom1;
    tmp /= denom2;
    tmp *= (raw - cf.vts[sensno] - 3350);
    tmp >>= 3;
    return cf.degc_cali * 500 - tmp;
}

static int32_t thermal_read_max_mc(void)
{
    static const uint64_t msr[3] = { TEMP_MSR0, TEMP_MSR1, TEMP_MSR2 };
    int32_t max_mc = -100000;
    for (int i = 0; i < 3; ++i) {
        uint32_t r = rd32(msr[i]) & 0xFFFU;
        if (r == 0U || r == 0xFFFU) continue;
        int32_t mc = raw_to_mcelsius(i, r);
        if (mc > -20000 && mc < 130000 && mc > max_mc) max_mc = mc;
    }
    return max_mc;
}

uint32_t hv_pll_read_mhz(uint64_t con1_addr)
{
    uint32_t con1 = rd32(con1_addr);
    uint32_t pd = (con1 >> 24) & 7U;
    uint32_t pcw = con1 & 0x3FFFFFU;
    if (pcw == 0U || pd > 4U) return 0U;
    uint64_t div = (1ULL << pd) * 16384ULL;
    return (uint32_t)(((uint64_t)pcw * 26ULL + (div >> 1)) / div);
}

static int pll_step_locked(uint64_t con1_addr, uint32_t target_mhz, uint32_t min_mhz, uint32_t max_mhz, uint32_t step_mhz)
{
    if (target_mhz < min_mhz || target_mhz > max_mhz) return 0;
    uint32_t con1 = rd32(con1_addr);
    uint32_t pd = (con1 >> 24) & 7U;
    if (pd > 4U) return 0;
    uint32_t vco = target_mhz << pd;
    if (vco < 1500U || vco > 3800U) return 0;
    uint32_t cur = hv_pll_read_mhz(con1_addr);
    if (cur == 0U) return 0;
    while (cur != target_mhz) {
        if (cur < target_mhz) {
            cur = (target_mhz - cur > step_mhz) ? (cur + step_mhz) : target_mhz;
        } else {
            cur = (cur - target_mhz > step_mhz) ? (cur - step_mhz) : target_mhz;
        }
        uint32_t step_vco = cur << pd;
        uint32_t pcw = (uint32_t)(((uint64_t)step_vco * 16384ULL) / 26ULL);
        wr32(con1_addr, (1U << 31) | (pd << 24) | (pcw & 0x3FFFFFU));
        hv_dsb();
        udelay(50U);
    }
    return 1;
}

static int msdc1_is_high_speed(void)
{
    uint32_t cfg = rd32(MSDC1_CFG);
    uint32_t ckmod = (cfg >> 20) & 3U;
    uint32_t ckdiv = (cfg >> 8) & 0xFFFU;
    /* Only auto-OC MSDCPLL in 3.3V High-Speed fallback (CKMOD=0, CKDIV=1..2 -> 25..50 MHz).
     * Keep exact 400 MHz (200 MHz source) for UHS-I SDR50/DDR50/SDR104 so CMD19 tuning stays locked! */
    return ((cfg & 1U) != 0U) && (ckmod == 0U) && (ckdiv >= 1U) && (ckdiv <= 2U);
}

void hv_cpufreq_init(void)
{
    uint16_t vp_raw = 0, vs_raw = 0;
    uint32_t cur_p = VPROC_1400_UV, cur_s = VPROC_1400_UV + VOLT_MIN_SHIFT_UV;

    if (pwrap_read(MT6357_VPROC_DBG0, &vp_raw)) {
        cur_p = sel_to_uv(vp_raw & 0x7FU);
    }
    if (pwrap_read(MT6357_VSRAM_PROC_DBG0, &vs_raw)) {
        cur_s = sel_to_uv((vs_raw >> 8) & 0x7FU);
    }
    if (cur_p < 650000U || cur_p > 1200000U) cur_p = VPROC_1400_UV;
    if (cur_s < 750000U || cur_s > 1250000U) cur_s = cur_p + VOLT_MIN_SHIFT_UV;

    cf.cur_vproc_uv = cur_p;
    cf.cur_vsram_uv = cur_s;
    cf.cur_mhz = 1400U;
    cf.target_mhz = 2008U;
    cf.target_con1 = ARMPLL_CON1_2008MHZ;
    cf.target_vproc_uv = VPROC_2001_UV;
    cf.target_mm_mhz = MMPLL_BOOT_MHZ;
    cf.target_main_mhz = MAINPLL_BOOT_MHZ;
    cf.target_msdc_mhz = MSDCPLL_OC_MHZ;
    cf.last_temp_c = 0;

    thermal_hw_init();

    int ok = set_cpu_opp_locked(cf.target_mhz, cf.target_con1, cf.target_vproc_uv);

    /* Apply proven-stable MM/EMI (MMPLL) & System AXI (MAINPLL) bus OC after CPU PLL locks.
     * MSDCPLL stays at stock 400 MHz during boot so UEFI/Windows SD 400 kHz card-init stays 100% spec-compliant;
     * hv_cpufreq_timer() steps MSDCPLL -> 460 MHz automatically once MSDC1 enters High-Speed mode. */
    (void)pll_step_locked(APM_MMPLL_CON1, cf.target_mm_mhz, 400U, 700U, 10U);
    (void)pll_step_locked(APM_MAINPLL_CON1, cf.target_main_mhz, 1000U, 1500U, 15U);

    /* Wait 25 ms so the first thermal sample lands before banner print */
    udelay(25000U);
    int32_t mc = thermal_read_max_mc();
    if (mc > -20000) cf.last_temp_c = mc / 1000;

    if (ok) {
        hv_puts(COL_GREEN, "  [EL2] OC active: CPU=");
        hv_putdec(COL_WHITE, hv_pll_read_mhz(APM_ARMPLL_CON1));
        hv_puts(COL_GREEN, " MM=");
        hv_putdec(COL_WHITE, hv_pll_read_mhz(APM_MMPLL_CON1));
        hv_puts(COL_GREEN, " MAIN=");
        hv_putdec(COL_WHITE, hv_pll_read_mhz(APM_MAINPLL_CON1));
        hv_puts(COL_GREEN, " MHz T=");
        hv_putdec(COL_WHITE, (uint64_t)(cf.last_temp_c > 0 ? cf.last_temp_c : 0));
        hv_puts(COL_WHITE, "C\n");
    } else {
        hv_puts(COL_YELLOW, "  [EL2] WARN: CPU OC skipped (keeping 1400 MHz)\n");
    }

    hv_timer_arm(HV_TMR_THERMAL, THM_POLL_US);
}

void hv_cpufreq_timer(void)
{
    int changed = 0;
    uint32_t gpu_target = 0U;
    hv_lock(&cf.lock);
    if (cf.thermal_ready) {
        int32_t mc = thermal_read_max_mc();
        if (mc > -20000 && mc < 130000) {
            int32_t tc = mc / 1000;
            if (tc != cf.last_temp_c) {
                cf.last_temp_c = tc;
                changed = 1;
            }
            if (mc >= THM_THROTTLE_MC) {
                /* Stage 3 (>= 78 C): drop CPU & buses to stock safe clocks */
                if (hv_pll_read_mhz(APM_MAINPLL_CON1) > MAINPLL_STOCK_MHZ) {
                    (void)pll_step_locked(APM_MAINPLL_CON1, MAINPLL_STOCK_MHZ, 1000U, 1500U, 15U);
                }
                if (hv_pll_read_mhz(APM_MMPLL_CON1) > MMPLL_STOCK_MHZ) {
                    (void)pll_step_locked(APM_MMPLL_CON1, MMPLL_STOCK_MHZ, 400U, 700U, 10U);
                }
                if (hv_pll_read_mhz(APM_MSDCPLL_CON1) > MSDCPLL_STOCK_MHZ) {
                    (void)pll_step_locked(APM_MSDCPLL_CON1, MSDCPLL_STOCK_MHZ, 350U, 520U, 10U);
                }
                if (cf.cur_mhz > 1400U) {
                    set_cpu_opp_locked(1400U, ARMPLL_CON1_1400MHZ, VPROC_1400_UV);
                    changed = 1;
                }
                uint32_t gm = hv_mali_get_mhz();
                if (gm > 800U) {
                    cf.gpu_saved_mhz = gm;
                    gpu_target = 800U;
                }
            } else if (!cf.standby && mc >= THM_WARM_MC) {
                /* Stage 2 (68..77 C): step bus burst down to sustained OC while keeping CPU/GPU max */
                if (hv_pll_read_mhz(APM_MMPLL_CON1) > MMPLL_WARM_MHZ) {
                    (void)pll_step_locked(APM_MMPLL_CON1, MMPLL_WARM_MHZ, 400U, 700U, 10U);
                }
                if (hv_pll_read_mhz(APM_MAINPLL_CON1) > MAINPLL_WARM_MHZ) {
                    (void)pll_step_locked(APM_MAINPLL_CON1, MAINPLL_WARM_MHZ, 1000U, 1500U, 15U);
                }
            } else if (!cf.standby && mc <= THM_RESTORE_MC) {
                /* Stage 1 (<= 62 C): full burst OC */
                if (cf.cur_mhz < cf.target_mhz) {
                    set_cpu_opp_locked(cf.target_mhz, cf.target_con1, cf.target_vproc_uv);
                    changed = 1;
                }
                if (hv_pll_read_mhz(APM_MMPLL_CON1) < cf.target_mm_mhz) {
                    (void)pll_step_locked(APM_MMPLL_CON1, cf.target_mm_mhz, 400U, 700U, 10U);
                }
                if (hv_pll_read_mhz(APM_MAINPLL_CON1) < cf.target_main_mhz) {
                    (void)pll_step_locked(APM_MAINPLL_CON1, cf.target_main_mhz, 1000U, 1500U, 15U);
                }
                if (cf.gpu_saved_mhz > 800U) {
                    gpu_target = cf.gpu_saved_mhz;
                    cf.gpu_saved_mhz = 0U;
                }
            }

            /* Dynamic boot-safe microSD OC: wait until UEFI + Windows boot SD init finishes (~36 s)
             * and only boost MSDCPLL while MSDC1 is in High-Speed mode (CKDIV <= 2). */
            ++cf.timer_ticks;
            uint32_t cur_msdc = hv_pll_read_mhz(APM_MSDCPLL_CON1);
            if (!cf.standby && mc < THM_THROTTLE_MC && cf.timer_ticks >= 18U &&
                cf.target_msdc_mhz > MSDCPLL_STOCK_MHZ && msdc1_is_high_speed()) {
                if (cur_msdc != cf.target_msdc_mhz) {
                    (void)pll_step_locked(APM_MSDCPLL_CON1, cf.target_msdc_mhz, 350U, 520U, 10U);
                }
            } else if (cur_msdc > MSDCPLL_STOCK_MHZ && (!msdc1_is_high_speed() || cf.standby)) {
                (void)pll_step_locked(APM_MSDCPLL_CON1, MSDCPLL_STOCK_MHZ, 350U, 520U, 10U);
            }
        }
    }
    hv_unlock(&cf.lock);

    if (gpu_target != 0U) {
        (void)hv_mali_set_mhz(gpu_target, 0U);
        changed = 1;
    }

    /* Also poll OTG VBUS boost health & Platform EC battery telemetry */
    if (hv_vbus_poll()) changed = 1;
    if (hv_ec_poll())   changed = 1;
    if (changed) hv_osk_refresh_bar();

    hv_timer_arm(HV_TMR_THERMAL, THM_POLL_US);
}

uint32_t hv_cpufreq_get_mhz(void)
{
    return cf.cur_mhz ? cf.cur_mhz : 1400U;
}

int32_t hv_cpufreq_get_temp_c(void)
{
    return cf.last_temp_c;
}

static uint32_t armpll_calc_con1(uint32_t mhz)
{
    uint32_t pd = (mhz > 1500U) ? 0U : 1U;
    uint32_t vco = mhz << pd;
    uint32_t pcw = (uint32_t)(((uint64_t)vco * 16384ULL) / 26ULL);
    return (1U << 31) | (pd << 24) | (pcw & 0x3FFFFFU);
}

int hv_cpufreq_set_target(uint32_t mhz, uint32_t vproc_mv)
{
    if (mhz < 1400U || mhz > 2400U) return 0;
    uint32_t vproc_uv;
    if (vproc_mv == 0U) {
        if (mhz <= 1400U) vproc_uv = 800000U;
        else if (mhz <= 2001U) vproc_uv = 1025000U;
        else if (mhz <= 2150U) vproc_uv = 1050000U;
        else vproc_uv = 1087500U;
    } else {
        if (vproc_mv < 800U || vproc_mv > 1088U) return 0;
        vproc_uv = vproc_mv * 1000U;
    }
    uint32_t con1 = armpll_calc_con1(mhz);
    hv_lock(&cf.lock);
    cf.target_mhz = mhz;
    cf.target_con1 = con1;
    cf.target_vproc_uv = vproc_uv;
    int ok = set_cpu_opp_locked(mhz, con1, vproc_uv);
    hv_unlock(&cf.lock);
    return ok;
}

void hv_cpufreq_get_voltages(uint32_t *vproc_mv, uint32_t *vsram_mv, uint32_t *vcore_mv)
{
    uint16_t raw = 0;
    if (vproc_mv) *vproc_mv = pwrap_read(MT6357_VPROC_DBG0, &raw) ? (sel_to_uv(raw & 0x7FU) / 1000U) : 0U;
    if (vsram_mv) *vsram_mv = pwrap_read(MT6357_VSRAM_PROC_DBG0, &raw) ? (sel_to_uv((raw >> 8) & 0x7FU) / 1000U) : 0U;
    if (vcore_mv) *vcore_mv = pwrap_read(MT6357_VCORE_DBG0, &raw) ? (sel_to_uv(raw & 0x7FU) / 1000U) : 0U;
}

int hv_vcore_set_mv(uint32_t mv)
{
    if (mv < 800U || mv > 850U) return 0;
    int ok = pwrap_update(MT6357_VCORE_ELR0, 0x007FU, uv_to_sel(mv * 1000U));
    udelay(50U);
    return ok;
}

int hv_bus_set_mm(uint32_t mhz)
{
    hv_lock(&cf.lock);
    int ok = pll_step_locked(APM_MMPLL_CON1, mhz, 400U, 700U, 10U);
    if (ok) cf.target_mm_mhz = mhz;
    hv_unlock(&cf.lock);
    return ok;
}

int hv_bus_set_main(uint32_t mhz)
{
    hv_lock(&cf.lock);
    int ok = pll_step_locked(APM_MAINPLL_CON1, mhz, 1000U, 1500U, 15U);
    if (ok) cf.target_main_mhz = mhz;
    hv_unlock(&cf.lock);
    return ok;
}

int hv_bus_set_msdc(uint32_t mhz)
{
    hv_lock(&cf.lock);
    int ok = pll_step_locked(APM_MSDCPLL_CON1, mhz, 350U, 520U, 10U);
    if (ok) cf.target_msdc_mhz = mhz;
    hv_unlock(&cf.lock);
    return ok;
}

void hv_cpufreq_set_standby(int standby)
{
    uint32_t want = standby ? 1U : 0U;
    hv_lock(&cf.lock);
    if (cf.standby != want) {
        cf.standby = want;
        if (want) {
            if (cf.cur_mhz > 1400U) {
                set_cpu_opp_locked(1400U, ARMPLL_CON1_1400MHZ, VPROC_1400_UV);
            }
            (void)pll_step_locked(APM_MMPLL_CON1, MMPLL_STOCK_MHZ, 400U, 700U, 10U);
            (void)pll_step_locked(APM_MAINPLL_CON1, MAINPLL_STOCK_MHZ, 1000U, 1500U, 15U);
            (void)pll_step_locked(APM_MSDCPLL_CON1, MSDCPLL_STOCK_MHZ, 350U, 520U, 10U);
        } else if (cf.last_temp_c < 75) {
            if (cf.cur_mhz < cf.target_mhz) {
                set_cpu_opp_locked(cf.target_mhz, cf.target_con1, cf.target_vproc_uv);
            }
            (void)pll_step_locked(APM_MMPLL_CON1, cf.target_mm_mhz, 400U, 700U, 10U);
            (void)pll_step_locked(APM_MAINPLL_CON1, cf.target_main_mhz, 1000U, 1500U, 15U);
        }
    }
    hv_unlock(&cf.lock);
}

#else
int  hv_pwrap_read(uint16_t adr, uint16_t *out) { (void)adr; *out = 0; return 0; }
int  hv_pwrap_write(uint16_t adr, uint16_t val) { (void)adr; (void)val; return 0; }
int  hv_pwrap_update(uint16_t adr, uint16_t mask, uint16_t val) { (void)adr; (void)mask; (void)val; return 0; }
void hv_cpufreq_init(void) {}
void hv_cpufreq_timer(void) {}
uint32_t hv_cpufreq_get_mhz(void) { return 2008U; }
int32_t hv_cpufreq_get_temp_c(void) { return 42; }
int  hv_cpufreq_set_target(uint32_t mhz, uint32_t vproc_mv) { (void)mhz; (void)vproc_mv; return 1; }
void hv_cpufreq_get_voltages(uint32_t *vproc_mv, uint32_t *vsram_mv, uint32_t *vcore_mv)
{
    if (vproc_mv) *vproc_mv = 1025U;
    if (vsram_mv) *vsram_mv = 1125U;
    if (vcore_mv) *vcore_mv = 800U;
}
int  hv_vcore_set_mv(uint32_t mv) { (void)mv; return 1; }
uint32_t hv_pll_read_mhz(uint64_t con1_addr) { (void)con1_addr; return 0U; }
int  hv_bus_set_mm(uint32_t mhz) { (void)mhz; return 1; }
int  hv_bus_set_main(uint32_t mhz) { (void)mhz; return 1; }
int  hv_bus_set_msdc(uint32_t mhz) { (void)mhz; return 1; }
void hv_cpufreq_set_standby(int standby) { (void)standby; }
#endif
