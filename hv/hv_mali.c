/*
 * hv_mali.c - MT8168 Mali-G52 MC1 (0x13040000) hardware power-on & MFGPLL clock control
 *
 * Executed once in EL2 before entering UEFI/Windows so Windows WDDM 2.0 (maliwddm.sys)
 * finds SCPSYS mfg powered on, MFGPLL locked at 800 MHz (stock rated OPP at VCORE = 0.80 V),
 * bus protection released, BG3D un-gated, and GPU_ID = 0x74021000 immediately readable.
 * Also supports glitchless live MFGPLL frequency changes via EL2 USB control (`el2 gpu`).
 */
#include "hv_vtouch.h"

#ifndef HV_QEMU_TEST

#define TOP_CLK_UPDATE      0x10000004ULL
#define TOP_CLK_CFG1        0x10000050ULL
#define TOP_CLK_CFG1_SET    0x10000054ULL
#define TOP_CLK_CFG1_CLR    0x10000058ULL

#define INFRA_PROT_CLR      0x100012A4ULL
#define INFRA_PROT_STA1     0x10001228ULL

#define SPM_PWR_STATUS      0x10006180ULL
#define SPM_PWR_STATUS_2ND  0x10006184ULL
#define SPM_MFG_PWR_CON     0x10006338ULL

#define APMIX_MFGPLL_CON0   0x1000C218ULL
#define APMIX_MFGPLL_CON1   0x1000C21CULL
#define APMIX_MFGPLL_PWR    0x1000C224ULL

#define MFG_CG_CLR          0x13000008ULL
#define MALI_GPU_ID         0x13040000ULL

static hv_lock_t mali_clk_lock;
static uint32_t  mali_cur_mhz = 800U;

static void udelay(uint32_t us)
{
    uint64_t end = hv_cntpct() + (uint64_t)us * 13ULL;
    while (hv_cntpct() < end) {
        __asm__ volatile("yield");
    }
}

static uint32_t mfgpll_calc_con1(uint32_t mhz, uint32_t *out_pd)
{
    /*
     * MT8168 MFGPLL div_table: <= 950 MHz uses pd=2 (postdiv=4, VCO = 1800..3800 MHz),
     * matching Preloader's pd=2 so PCW updates apply glitchlessly without toggling PLL_EN.
     * > 950 MHz switches to pd=1 (postdiv=2, VCO = 1902..2100 MHz) with PLL_EN toggle.
     */
    uint32_t pd = (mhz > 950U) ? 1U : 2U;
    uint32_t vco = mhz << pd;
    uint32_t pcw = (uint32_t)(((uint64_t)vco * 16384ULL) / 26ULL);
    if (out_pd) *out_pd = pd;
    return (1U << 31) | (pd << 24) | (pcw & 0x3FFFFFU);
}

uint32_t hv_mali_get_mhz(void)
{
    uint32_t con1 = rd32(APMIX_MFGPLL_CON1);
    uint32_t pd = (con1 >> 24) & 7U;
    uint32_t pcw = con1 & 0x3FFFFFU;
    if (pcw == 0U || pd > 4U) return mali_cur_mhz;
    uint64_t div = (1ULL << pd) * 16384ULL;
    return (uint32_t)(((uint64_t)pcw * 26ULL + (div >> 1)) / div);
}

int hv_mali_set_mhz(uint32_t mhz, uint32_t vcore_mv)
{
    if (mhz < 450U || mhz > 1050U) return 0;
    if (vcore_mv != 0U && (vcore_mv < 800U || vcore_mv > 850U)) return 0;

    hv_lock(&mali_clk_lock);
    uint32_t cur = hv_mali_get_mhz();
    if (vcore_mv != 0U && mhz >= cur) {
        if (!hv_vcore_set_mv(vcore_mv)) {
            hv_unlock(&mali_clk_lock);
            return 0;
        }
    }

    /* Glitchless switch: park mfg_sel on clk26m (parent 0), reprogram MFGPLL, switch back to mfgpll_ck (parent 1) */
    wr32(TOP_CLK_CFG1_CLR, 0x03U);
    wr32(TOP_CLK_UPDATE, 1U << 4);
    hv_dsb();
    udelay(5U);

    uint32_t new_pd = 2U;
    uint32_t new_con1 = mfgpll_calc_con1(mhz, &new_pd);
    uint32_t old_pd = (rd32(APMIX_MFGPLL_CON1) >> 24) & 7U;
    if (old_pd != new_pd) {
        /* MT8168 APMIXEDSYS only latches a new POSTDIV while PLL_EN=0 */
        clr32(APMIX_MFGPLL_CON0, 1U << 0);
        hv_dsb();
        udelay(5U);
        wr32(APMIX_MFGPLL_CON1, new_con1 & ~(1U << 31));
        hv_dsb();
        set32(APMIX_MFGPLL_CON0, 1U << 0);
        hv_dsb();
        udelay(30U);
    } else {
        wr32(APMIX_MFGPLL_CON1, new_con1);
        hv_dsb();
        udelay(30U);
    }

    wr32(TOP_CLK_CFG1_SET, 0x01U);
    wr32(TOP_CLK_UPDATE, 1U << 4);
    hv_dsb();
    udelay(5U);

    if (vcore_mv != 0U && mhz < cur) {
        (void)hv_vcore_set_mv(vcore_mv);
    }

    mali_cur_mhz = mhz;
    hv_unlock(&mali_clk_lock);
    return 1;
}

void hv_mali_init(void)
{
    /* 1. Power on & lock MFGPLL @ 800 MHz (pd=2 -> postdiv=4, f_VCO=3200 MHz, stock rated @ VCORE=0.80 V) */
    set32(APMIX_MFGPLL_PWR, 1U << 0);                   /* PLL_PWR_ON */
    udelay(2U);
    clr32(APMIX_MFGPLL_PWR, 1U << 1);                   /* PLL_ISO_EN = 0 */
    udelay(2U);
    wr32(APMIX_MFGPLL_CON1, mfgpll_calc_con1(800U, 0));
    set32(APMIX_MFGPLL_CON0, 1U << 0);                  /* PLL_EN */
    udelay(30U);
    mali_cur_mhz = 800U;

    /* 2. Unmask topckgen mfg_sel and switch parent to mfgpll_ck (parent 1) */
    wr32(TOP_CLK_CFG1_CLR, 0x83U);                      /* clear gate bit 7 + mux [1:0] */
    wr32(TOP_CLK_CFG1_SET, 0x01U);                      /* parent 1 = mfgpll_ck */
    wr32(TOP_CLK_UPDATE, 1U << 4);                      /* mfg_sel update */
    hv_dsb();
    udelay(5U);

    /* 3. Power on SCPSYS mfg domain (PWR_CON 0x10006338, STA BIT(4)) */
    if ((rd32(SPM_PWR_STATUS) & (1U << 4)) == 0U ||
        (rd32(SPM_PWR_STATUS_2ND) & (1U << 4)) == 0U) {
        set32(SPM_MFG_PWR_CON, 1U << 2);                /* PWR_ON */
        if (!poll32(SPM_PWR_STATUS, 1U << 4, 1U << 4, 5000U)) {
            hv_puts(COL_YELLOW, "  [EL2] WARN: Mali MFG PWR_STATUS timeout\n");
            return;
        }
        set32(SPM_MFG_PWR_CON, 1U << 3);                /* PWR_ON_2ND */
        if (!poll32(SPM_PWR_STATUS_2ND, 1U << 4, 1U << 4, 5000U)) {
            hv_puts(COL_YELLOW, "  [EL2] WARN: Mali MFG PWR_STATUS_2ND timeout\n");
            return;
        }
    }
    clr32(SPM_MFG_PWR_CON, 1U << 4);                    /* PWR_CLK_DIS = 0 */
    clr32(SPM_MFG_PWR_CON, 1U << 1);                    /* PWR_ISO = 0 */
    set32(SPM_MFG_PWR_CON, 1U << 0);                    /* PWR_RST_B = 1 */
    clr32(SPM_MFG_PWR_CON, 3U << 8);                    /* SRAM_PDN[9:8] = 0 */
    if (!poll32(SPM_MFG_PWR_CON, 3U << 12, 0U, 5000U)) {
        hv_puts(COL_YELLOW, "  [EL2] WARN: Mali MFG SRAM_PDN_ACK timeout\n");
        return;
    }

    /* 4. Release INFRACFG MFG bus protection (step 2 then step 1) */
    wr32(INFRA_PROT_CLR, (1U << 21) | (1U << 22));
    wr32(INFRA_PROT_CLR, (1U << 25));
    hv_dsb();
    udelay(10U);

    /* 5. Un-gate MFG BG3D clock (0x13000008 bit 0) */
    wr32(MFG_CG_CLR, 1U << 0);
    hv_dsb();
    udelay(5U);

    /* 6. Verify Mali-G52 responds with GPU_ID = 0x74021000 */
    uint32_t gpu_id = rd32(MALI_GPU_ID);
    hv_puts(COL_GREEN, "  [EL2] Mali-G52 powered ON (800 MHz) GPU_ID=");
    hv_puthex(COL_WHITE, gpu_id, 8);
    hv_puts(COL_WHITE, "\n");
}

#else
void hv_mali_init(void) {}
int hv_mali_set_mhz(uint32_t mhz, uint32_t vcore_mv) { (void)mhz; (void)vcore_mv; return 1; }
uint32_t hv_mali_get_mhz(void) { return 800U; }
#endif
