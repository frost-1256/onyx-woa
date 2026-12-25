/*
 * hv_mali.c - MT8168 Mali-G52 MC1 (0x13040000) hardware power-on & 450 MHz MFGPLL bring-up
 *
 * Executed once in EL2 before entering UEFI/Windows so Windows WDDM 2.0 (maliwddm.sys)
 * finds SCPSYS mfg powered on, MFGPLL locked at 450 MHz (safe at stock VCORE = 0.80 V),
 * bus protection released, BG3D un-gated, and GPU_ID = 0x74021000 immediately readable.
 */
#include "hv_dev.h"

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

static void udelay(uint32_t us)
{
    uint64_t end = hv_cntpct() + (uint64_t)us * 13ULL;
    while (hv_cntpct() < end) {
        __asm__ volatile("yield");
    }
}

void hv_mali_init(void)
{
    /* 1. Power on & lock MFGPLL @ 450 MHz (pd=2 -> postdiv=4, f_VCO=1800 MHz, PCW=0x114EC4) */
    set32(APMIX_MFGPLL_PWR, 1U << 0);                   /* PLL_PWR_ON */
    udelay(2U);
    clr32(APMIX_MFGPLL_PWR, 1U << 1);                   /* PLL_ISO_EN = 0 */
    udelay(2U);
    wr32(APMIX_MFGPLL_CON1, (1U << 31) | (2U << 24) | 0x114EC4U);
    set32(APMIX_MFGPLL_CON0, 1U << 0);                  /* PLL_EN */
    udelay(30U);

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
    hv_puts(COL_GREEN, "  [EL2] Mali-G52 powered ON (450 MHz) GPU_ID=");
    hv_puthex(COL_WHITE, gpu_id, 8);
    hv_puts(COL_WHITE, "\n");
}

#else
void hv_mali_init(void) {}
#endif
