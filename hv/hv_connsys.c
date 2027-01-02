/*
 * hv_connsys.c - MT8168 / MT6631 (soc1_0) Connsys MCU Power-On, Patch & RF Calibration in EL2
 *
 * Replaces ~95k lines of Linux wmt_drv + btif_drv for Windows on Arm:
 *   1. Enables MT6357 VCN18 (1.8V), VCN33_BT (3.3V), VCN28 (2.8V) & A-Die pinmux (GPIO 136..144)
 *   2. Configures Connsys EMI remap (0xB3000000 -> MCU 0xF0000000) & powers on SCPSYS conn domain
 *   3. Copies RAM images (MCU/BT/Wi-Fi, stripping 48-byte wmt_rom_patch header) into EMI while MCU
 *      CPU reset is asserted, configures EMI HW mode & AFE analog registers, then releases MCU reset
 *   4. Polls 0x18002600 == 0x1D1E and CPUPCR == 0xB04
 *   5. Initializes BTIF PIO (0x1100C000), downloads soc1_0_patch_mcu_1a_1_hdr.bin (stripping 30-byte
 *      header+checksum) via PDA, executes WMT_RESET, switches STP to FULL mode (CRC-16/ARC), sets
 *      chip ID 0x8168, queries MT6631 A-Die ID (0x6631), and runs RF front-end calibration
 *   6. Configures MT_SYSIRQ active-low polarity for Wi-Fi SPI 212 (GIC INTID 244)
 *
 * After this completes, Windows wlan_drv_gen4m (ACPI\MTK6631) talks directly to 0x18000000
 * (WPDMA/HOST_CSR) + EMI (0xB3000000 / 0xB4000000) + INTID 244 with zero runtime BTIF dependency.
 */
#include "hv_vtouch.h"

#ifndef HV_QEMU_TEST

/* Reserved EMI regions */
#define CONSYS_EMI_PA           0xB3000000ULL
#define CONSYS_EMI_SIZE         0x00400000U     /* 4 MiB */
#define WIFI_RSV_PA             0xB4000000ULL
#define WIFI_RSV_SIZE           0x00300000U     /* 3 MiB */

/* Staging header populated by UEFI OnyxConnsysDxe at 0xB4200000 before HVC #6 */
#define CONSYS_STAGE_MAGIC      0x31574643U     /* "CFW1" */
struct connsys_fw_stage {
    uint32_t magic;
    uint32_t mcu_off,   mcu_size;
    uint32_t bt_off,    bt_size;
    uint32_t wifi_off,  wifi_size;
    uint32_t patch_off, patch_size;
};

/* INFRACFG_AO (0x10001000) */
#define IFR_CG2_CLR             0x10001084ULL   /* bit 31 = CLK_IFR_BTIF */
#define IFR_CG3_CLR             0x1000108CULL   /* bit 18 = CLK_IFR_AP_DMA */
#define IFR_PROT0_STA1          0x10001228ULL
#define IFR_PROT1_STA1          0x10001258ULL
#define IFR_PROT0_CLR           0x100012A4ULL   /* bits 13, 14 */
#define IFR_PROT1_CLR           0x100012ACULL   /* bits 18, 21 */
#define IFR_CONSYS_EMI_MAP      0x10001380ULL   /* [11:0] = PA[35:24] */
#define IFR_CONSYS_PERI_MAP     0x10001388ULL   /* [27:16] = PA[35:24] */

/* GPIO / Pinmux (0x10005000) */
#define GPIO_MODE_136_139       0x100052B0ULL
#define GPIO_MODE_140_144       0x100052C0ULL
#define GPIO_DRV_ADIE           0x10005770ULL

/* SPM / SCPSYS (0x10006000) */
#define SPM_PWRON_CONFG_EN      0x10006000ULL
#define SPM_PWR_STATUS          0x10006180ULL   /* bit 1 = CONN, bit 30 = CONN_TOP_OFF */
#define SPM_PWR_STATUS_2ND      0x10006184ULL
#define SPM_CONN_PWR_CON        0x1000632CULL
#define SPM_APSRC_CTRL          0x100066F8ULL
#define SPM_DDR_EN_CTRL         0x100066FCULL

/* TOPRGU (0x10007000) */
#define WDT_SWSYSRST            0x10007018ULL   /* key 0x88<<24, bit 9=CONSYS, bit 12=CPU */

/* MT_SYSIRQ polarity register */
#define MT_SYSIRQ_INTPOL_BASE   0x10200A80ULL
#define BTIF_GIC_SPI            56U
#define WIFI_GIC_SPI            212U

/* MT6357 PMIC PWRAP registers */
#define MT6357_LDO_VCN18_CON0       0x1A58U
#define MT6357_LDO_VCN18_OP_EN_SET  0x1A5CU
#define MT6357_LDO_VCN18_OP_EN_CLR  0x1A5EU
#define MT6357_LDO_VCN33_CON0_0     0x1B1CU     /* VCN33_BT */
#define MT6357_LDO_VCN33_CON0_1     0x1B2AU     /* VCN33_WIFI */
#define MT6357_LDO_VCN33_OP_EN_SET  0x1B20U
#define MT6357_LDO_VCN33_OP_EN_CLR  0x1B22U
#define MT6357_LDO_VCN28_CON0       0x1B88U
#define MT6357_LDO_VCN28_OP_EN      0x1B8AU     /* bit 1 = HW0_OP_EN */
#define MT6357_LDO_VCN28_OP_CFG     0x1B90U     /* bit 1 = HW0_OP_CFG */
#define MT6357_VCN33_ANA_CON0       0x1C1CU     /* [9:8]: 1=3.3V, 2=3.4V, 3=3.5V */

/* CONN_MCU / MISC / AFE MMIO (0x18000000) */
#define CONN_ROLLBACK_CR        0x18001600ULL
#define CONN_MCU_HW_ID          0x18002000ULL
#define CONN_MCU_FW_ID          0x18002004ULL
#define CONN_MCU_EMI_CTRL       0x18002150ULL   /* bit 21 = 0 for HW EMI ctrl */
#define CONN_MCU_BOOT_READY     0x18002600ULL   /* expects 0x1D1E */
#define CONN_HIF_ON_CPUPCR      0x18007104ULL   /* expects 0xB04 */
#define CONN_TOP_IP_VER         0x180B1010ULL   /* expects 0x10020500 */
#define CONN_AFE_WBG_01         0x180B3010ULL
#define CONN_AFE_WBG_GPS_01     0x180B3040ULL
#define CONN_AFE_WBG_BT_RX_01   0x180B3048ULL
#define CONN_AFE_WBG_WF0_RX_01  0x180B3068ULL

/* BTIF PIO (0x1100C000) */
#define BTIF_BASE               0x1100C000ULL
#define BTIF_RBR                (BTIF_BASE + 0x00U)
#define BTIF_THR                (BTIF_BASE + 0x00U)
#define BTIF_IER                (BTIF_BASE + 0x04U)
#define BTIF_FIFOCTRL           (BTIF_BASE + 0x08U)
#define BTIF_FAKELCR            (BTIF_BASE + 0x0CU)
#define BTIF_LSR                (BTIF_BASE + 0x14U)
#define BTIF_SLEEP_EN           (BTIF_BASE + 0x48U)
#define BTIF_DMA_EN             (BTIF_BASE + 0x4CU)
#define BTIF_TRI_LVL            (BTIF_BASE + 0x60U)
#define BTIF_WAK                (BTIF_BASE + 0x64U)
#define BTIF_HANDSHAKE          (BTIF_BASE + 0x6CU)

#define BTIF_LSR_DR             (1U << 0)
#define BTIF_LSR_THRE           (1U << 5)
#define BTIF_LSR_TEMT           (1U << 6)

#define STP_TASK_BT             0U
#define STP_TASK_WMT            4U

static struct {
    uint32_t booted;
    int32_t  last_rc;
    uint32_t bt_ready;
    int32_t  bt_rc;
    uint32_t adie_id;
    uint32_t dbg_info;
    uint32_t full_mode;
    uint8_t  txseq;
    uint8_t  txack;          /* last ACKed peer rxseq (init 7 per stp_core.c:631) */
    uint8_t  expected_rxseq; /* next expected peer rxseq (init 0 per stp_core.c:634) */
    uint8_t  rxbuf[256];
} cn;

static void udelay(uint32_t us)
{
    uint64_t end = hv_cntpct() + (uint64_t)us * 13ULL;
    while (hv_cntpct() < end) {
        __asm__ volatile("yield");
    }
}

static void mdelay(uint32_t ms)
{
    udelay(ms * 1000U);
}

static void memzero_nc(uint64_t pa, uint32_t len)
{
    volatile uint32_t *p = (volatile uint32_t *)(uintptr_t)pa;
    uint32_t words = len / 4U;
    for (uint32_t i = 0; i < words; ++i) p[i] = 0U;
    hv_clean_inv(pa, len);
}

static void memcpy_to_emi(uint64_t dst_pa, uint64_t src_pa, uint32_t len)
{
    hv_clean_inv(src_pa, len);
    volatile uint8_t *dst = (volatile uint8_t *)(uintptr_t)dst_pa;
    const volatile uint8_t *src = (const volatile uint8_t *)(uintptr_t)src_pa;
    for (uint32_t i = 0; i < len; ++i) dst[i] = src[i];
    hv_clean_inv(dst_pa, len);
}

/* ------------------------------------------------------------------ BTIF PIO + STP */

static void btif_pio_init(void)
{
    /* Ungate CLK_IFR_BTIF (IFR2 bit 31) and CLK_IFR_AP_DMA (IFR3 bit 18) */
    wr32(IFR_CG2_CLR, 1U << 31);
    wr32(IFR_CG3_CLR, 1U << 18);
    hv_dsb();
    udelay(20U);

    wr32(BTIF_FAKELCR, 0U);                 /* normal mode */
    wr32(BTIF_HANDSHAKE, 1U);               /* enable new handshake */
    wr32(BTIF_SLEEP_EN, 0U);                /* keep awake */

    /* Clear RX and TX FIFOs individually (matching btif_plat.c) */
    set32(BTIF_FIFOCTRL, 1U << 1);
    clr32(BTIF_FIFOCTRL, 1U << 1);
    set32(BTIF_FIFOCTRL, 1U << 2);
    clr32(BTIF_FIFOCTRL, 1U << 2);

    wr32(BTIF_TRI_LVL, (1U << 4) | 8U);     /* rx_tri=1, tx_tri=8, loopback=0 */
    wr32(BTIF_DMA_EN, 1U << 2);             /* PIO mode (TX/RX DMA off), auto-reset on */
    wr32(BTIF_IER, 0U);                     /* polled PIO */
    hv_dsb();

    /* Pulse BTIF_WAK 0 -> 200us -> 1 to wake Connsys BTIF (hal_btif_wakeup_consys) */
    wr32(BTIF_WAK, 0U);
    hv_dsb();
    udelay(200U);
    wr32(BTIF_WAK, 1U);
    hv_dsb();
    udelay(200U);
}

static int btif_tx_byte(uint8_t b)
{
    uint64_t end = hv_cntpct() + 50000ULL * 13ULL; /* 50 ms timeout */
    while ((rd32(BTIF_LSR) & (BTIF_LSR_THRE | BTIF_LSR_TEMT)) == 0U) {
        if (hv_cntpct() > end) return 0;
    }
    wr8(BTIF_THR, b);
    hv_dsb();
    return 1;
}

static int btif_tx_buf(const uint8_t *buf, uint32_t len)
{
    for (uint32_t i = 0; i < len; ++i) {
        if (!btif_tx_byte(buf[i])) return 0;
    }
    return 1;
}

static int btif_rx_byte(uint8_t *out, uint32_t timeout_ms)
{
    uint64_t end = hv_cntpct() + (uint64_t)timeout_ms * 13000ULL;
    while ((rd32(BTIF_LSR) & BTIF_LSR_DR) == 0U) {
        if (hv_cntpct() > end) return 0;
        __asm__ volatile("yield");
    }
    *out = (uint8_t)(rd32(BTIF_RBR) & 0xFFU);
    return 1;
}

static void btif_drain_rx(void)
{
    while (rd32(BTIF_LSR) & BTIF_LSR_DR) {
        (void)rd32(BTIF_RBR);
    }
}

static uint16_t stp_crc16(const uint8_t *buf, uint32_t len)
{
    uint16_t crc = 0U;
    for (uint32_t i = 0; i < len; ++i) {
        crc ^= buf[i];
        for (uint32_t b = 0; b < 8U; ++b) {
            crc = (crc & 1U) ? (uint16_t)((crc >> 1) ^ 0xA001U) : (uint16_t)(crc >> 1);
        }
    }
    return crc;
}

static void stp_send_ack(void)
{
    if (!cn.full_mode) return;
    uint8_t hdr[4];
    hdr[0] = (uint8_t)(0x80U | (cn.txack & 7U));            /* seq=0 required by STP FULL ACK (stp_core.c:1110) */
    hdr[1] = 0x00U;
    hdr[2] = 0x00U;
    hdr[3] = hdr[0];
    btif_tx_buf(hdr, 4U);
}

static int stp_send_pkt(uint8_t task, const uint8_t *payload, uint32_t len)
{
    uint8_t hdr[4];
    uint8_t trl[2] = { 0, 0 };

    if (!cn.full_mode) {
        hdr[0] = 0x80U;                                     /* MAND mode: always 0x80 (stp_core.c:1160) */
        hdr[1] = (uint8_t)(((task & 0x0FU) << 4) | ((len >> 8) & 0x0FU));
        hdr[2] = (uint8_t)(len & 0xFFU);
        hdr[3] = 0x00U;
    } else {
        hdr[0] = (uint8_t)(0x80U | ((cn.txseq & 7U) << 3) | (cn.txack & 7U));
        hdr[1] = (uint8_t)(((task & 0x0FU) << 4) | ((len >> 8) & 0x0FU));
        hdr[2] = (uint8_t)(len & 0xFFU);
        hdr[3] = (uint8_t)((hdr[0] + hdr[1] + hdr[2]) & 0xFFU);
        uint16_t crc = stp_crc16(payload, len);
        trl[0] = (uint8_t)(crc & 0xFFU);
        trl[1] = (uint8_t)(crc >> 8);
        cn.txseq = (uint8_t)((cn.txseq + 1U) & 7U);
    }

    if (!btif_tx_buf(hdr, 4U)) return 0;
    if (!btif_tx_buf(payload, len)) return 0;
    if (!btif_tx_buf(trl, 2U)) return 0;
    return 1;
}

/* Receive next STP frame for want_task (skips header-only ACKs & FW logs); returns payload length or -1 */
static int stp_recv_pkt(uint8_t want_task, uint8_t *out, uint32_t max_len, uint32_t timeout_ms)
{
    uint64_t deadline = hv_cntpct() + (uint64_t)timeout_ms * 13000ULL;

    for (;;) {
        uint8_t hdr[4];
        /* Sync on header byte 0 (bit 7 = 1) */
        for (;;) {
            if (hv_cntpct() > deadline) return -1;
            uint32_t rem_ms = (uint32_t)((deadline - hv_cntpct()) / 13000ULL) + 1U;
            if (!btif_rx_byte(&hdr[0], rem_ms)) return -1;
            if (hdr[0] & 0x80U) break;
        }
        for (uint32_t i = 1U; i < 4U; ++i) {
            if (!btif_rx_byte(&hdr[i], 200U)) return -1;
        }

        uint32_t type = (hdr[1] >> 4) & 0x0FU;
        uint32_t len  = ((uint32_t)(hdr[1] & 0x0FU) << 8) | hdr[2];

        if (cn.full_mode) {
            uint8_t csum = (uint8_t)((hdr[0] + hdr[1] + hdr[2]) & 0xFFU);
            if (csum != hdr[3]) continue;
            if (len == 0U) continue; /* pure ACK / header-only frame */
        }

        uint8_t trl[2] = { 0, 0 };
        for (uint32_t i = 0; i < len; ++i) {
            uint8_t b = 0;
            if (!btif_rx_byte(&b, 200U)) return -1;
            if (i < max_len) out[i] = b;
        }
        if (!btif_rx_byte(&trl[0], 200U) || !btif_rx_byte(&trl[1], 200U)) return -1;

        /* Only ACK/advance txack on real sequenced data tasks (BT=0, WMT=4; not FW log=5/INFO=6).
         * Per stp_core.c:1338-1343, txack is the LAST received seq (NOT seq+1), while expected_rxseq is seq+1. */
        if (cn.full_mode && (type == STP_TASK_BT || type == STP_TASK_WMT)) {
            uint8_t rxseq = (uint8_t)((hdr[0] >> 3) & 7U);
            if (rxseq != (cn.expected_rxseq & 7U)) {
                /* Duplicate/retransmitted frame: re-ACK last valid txack and keep waiting */
                stp_send_ack();
                continue;
            }
            cn.txack = rxseq;
            cn.expected_rxseq = (uint8_t)((rxseq + 1U) & 7U);
            stp_send_ack();
        }
        if (type == want_task) {
            return (int)(len < max_len ? len : max_len);
        }
    }
}

static int wmt_cmd_expect(const uint8_t *cmd, uint32_t cmd_len,
                          const uint8_t *exp, uint32_t exp_len,
                          uint8_t *out, uint32_t out_max, uint32_t timeout_ms)
{
    uint8_t *rb = out ? out : cn.rxbuf;
    uint32_t rmax = out ? out_max : sizeof(cn.rxbuf);
    for (uint32_t i = 0; i < 4U && i < rmax; ++i) rb[i] = 0U;

    if (!stp_send_pkt(STP_TASK_WMT, cmd, cmd_len)) {
        cn.dbg_info = (1U << 24) | ((rd32(BTIF_LSR) & 0xFFU) << 16);
        return -1;
    }
    int rlen = stp_recv_pkt(STP_TASK_WMT, rb, rmax, timeout_ms);
    if (rlen < (int)exp_len) {
        cn.dbg_info = (2U << 24) | ((rd32(BTIF_LSR) & 0xFFU) << 16) |
                      ((uint32_t)(rlen & 0xFF) << 8) | rb[0];
        return -2;
    }
    for (uint32_t i = 0; i < exp_len; ++i) {
        if (rb[i] != exp[i]) {
            cn.dbg_info = (3U << 24) | ((uint32_t)i << 16) | ((uint32_t)rb[i] << 8) | exp[i];
            return -3;
        }
    }
    return rlen;
}

/* ------------------------------------------------------------------ Hardware Power-On */

static int connsys_hw_power_on(const struct connsys_fw_stage *st, uint64_t stage_pa)
{
    /* 0. Clear Connsys EMI (preserve top 16 KiB at 0xB33FC000 for persistent driver crash log) */
    memzero_nc(CONSYS_EMI_PA, CONSYS_EMI_SIZE - 0x4000U);
    wr32(IFR_CONSYS_EMI_MAP,  (rd32(IFR_CONSYS_EMI_MAP)  & 0xFFFFF000U) | (uint32_t)((CONSYS_EMI_PA >> 24) & 0xFFFU));
    wr32(IFR_CONSYS_PERI_MAP, (rd32(IFR_CONSYS_PERI_MAP) & 0xF000FFFFU) | (0x010U << 16));
    hv_dsb();

    /* 1. Power on MT6357 VCN18 (1.8V SW) & VCN33_BT (3.3V SW) */
    hv_pwrap_write(MT6357_LDO_VCN18_OP_EN_SET, 0x0001U);
    hv_pwrap_write(MT6357_LDO_VCN18_OP_EN_CLR, 0x000EU);
    hv_pwrap_update(MT6357_LDO_VCN18_CON0, 0x0001U, 0x0001U);

    hv_pwrap_write(MT6357_LDO_VCN33_OP_EN_SET, 0x0001U);
    hv_pwrap_write(MT6357_LDO_VCN33_OP_EN_CLR, 0x000EU);
    hv_pwrap_update(MT6357_VCN33_ANA_CON0, 0x0300U, 0x0100U); /* 3.30 V */
    hv_pwrap_update(MT6357_LDO_VCN33_CON0_0, 0x0001U, 0x0001U); /* VCN33_BT ON */
    hv_pwrap_update(MT6357_LDO_VCN33_CON0_1, 0x0001U, 0x0001U); /* VCN33_WIFI ON */

    /* 2. D-Die <-> A-Die interface pinmux (GPIO 136..144 -> FUNC1) */
    wr32(GPIO_MODE_136_139, (rd32(GPIO_MODE_136_139) & 0xC003FFFFU) | 0x09240000U);
    wr32(GPIO_MODE_140_144, (rd32(GPIO_MODE_140_144) & 0xFFFF8000U) | 0x00001249U);
    wr32(GPIO_DRV_ADIE,     (rd32(GPIO_DRV_ADIE)     & 0xF0FFFFFFU));
    hv_dsb();
    udelay(150U);

    /* 3. Enable VCN28 (2.8V, HW0 mode) */
    hv_pwrap_update(MT6357_LDO_VCN28_OP_EN,  1U << 1, 1U << 1);
    hv_pwrap_update(MT6357_LDO_VCN28_OP_CFG, 1U << 1, 0U);
    hv_pwrap_update(MT6357_LDO_VCN28_CON0,   0x0001U, 0x0001U);
    udelay(150U);

    /* 4. Assert Connsys CPU SW reset (WDT_SWSYSRST bit 12) */
    wr32(WDT_SWSYSRST, (rd32(WDT_SWSYSRST) | (1U << 12)) | (0x88U << 24));
    hv_dsb();

    /* 5. Power on SCPSYS conn domain (0x1000632C) */
    wr32(SPM_PWRON_CONFG_EN, (rd32(SPM_PWRON_CONFG_EN) & 0x0000FFFFU) | 0x0B160001U);
    set32(SPM_CONN_PWR_CON, 1U << 2);       /* PWR_ON */
    if (!poll32(SPM_PWR_STATUS, 1U << 1, 1U << 1, 10000U)) return -10;
    set32(SPM_CONN_PWR_CON, 1U << 3);       /* PWR_ON_2ND */
    if (!poll32(SPM_PWR_STATUS_2ND, 1U << 1, 1U << 1, 10000U)) return -11;
    clr32(SPM_CONN_PWR_CON, 1U << 4);       /* PWR_CLK_DIS = 0 */
    udelay(2U);
    clr32(SPM_CONN_PWR_CON, 1U << 1);       /* PWR_ISO = 0 */
    wr32(WDT_SWSYSRST, (rd32(WDT_SWSYSRST) & ~(1U << 9)) | (0x88U << 24)); /* deassert CONSYS domain RST */
    set32(SPM_CONN_PWR_CON, 1U << 0);       /* PWR_RST_B = 1 */
    (void)poll32(SPM_PWR_STATUS,     1U << 30, 1U << 30, 5000U);
    (void)poll32(SPM_PWR_STATUS_2ND, 1U << 30, 1U << 30, 5000U);

    /* Release INFRACFG_AO bus protection */
    wr32(IFR_PROT0_CLR, (1U << 13) | (1U << 14));
    if (!poll32(IFR_PROT0_STA1, (1U << 13) | (1U << 14), 0U, 10000U)) return -12;
    wr32(IFR_PROT1_CLR, (1U << 18) | (1U << 21));
    if (!poll32(IFR_PROT1_STA1, (1U << 18) | (1U << 21), 0U, 10000U)) return -13;

    wr32(SPM_APSRC_CTRL,  0x00000005U);
    wr32(SPM_DDR_EN_CTRL, 0x00050505U);
    hv_dsb();
    udelay(20U);

    /* 6. Poll Connsys IP Version == 0x10020500 */
    uint32_t ip_ver = 0;
    for (uint32_t i = 0; i < 15U; ++i) {
        ip_ver = rd32(CONN_TOP_IP_VER);
        if (ip_ver == 0x10020500U) break;
        mdelay(15U);
    }
    if (ip_ver != 0x10020500U) return -14;

    /* 7. Copy 3 ROM-patch RAM images into EMI while MCU CPU is still held in reset
     *    (each file starts with a 48-byte struct wmt_rom_patch; EMI offset from hdr[0x19..0x1A]) */
    const uint32_t offs[3]  = { st->mcu_off,  st->bt_off,  st->wifi_off  };
    const uint32_t sizes[3] = { st->mcu_size, st->bt_size, st->wifi_size };
    for (uint32_t i = 0; i < 3U; ++i) {
        if (sizes[i] <= 48U) return -15;
        uint64_t src = stage_pa + offs[i];
        hv_clean_inv(src, 48U);
        const volatile uint8_t *hdr = (const volatile uint8_t *)(uintptr_t)src;
        uint32_t emi_off = ((uint32_t)hdr[0x1AU] << 16) | ((uint32_t)hdr[0x19U] << 8);
        uint32_t body_sz = sizes[i] - 48U;
        if (emi_off + body_sz > CONSYS_EMI_SIZE) return -16;
        memcpy_to_emi(CONSYS_EMI_PA + emi_off, src + 48ULL, body_sz);
    }

    /* 8. EMI HW mode, rollback CR, and AFE analog defaults */
    clr32(CONN_MCU_EMI_CTRL, 1U << 21);
    wr32(CONN_ROLLBACK_CR, (rd32(CONN_ROLLBACK_CR) & 0xFF7FFFFFU) | 0x00800000U);
    wr32(CONN_AFE_WBG_01,        0x00000004U);
    wr32(CONN_AFE_WBG_GPS_01,    0xEF904400U);
    wr32(CONN_AFE_WBG_BT_RX_01,  0xEFC82200U);
    wr32(CONN_AFE_WBG_WF0_RX_01, 0xFBF21102U);
    hv_dsb();

    /* 9. Release Connsys CPU SW reset and wait for ROM boot ready (0x1D1E & CPUPCR 0xB04) */
    wr32(WDT_SWSYSRST, (rd32(WDT_SWSYSRST) & ~(1U << 12)) | (0x88U << 24));
    hv_dsb();

    uint32_t ready = 0;
    for (uint32_t i = 0; i < 20U; ++i) {
        ready = rd32(CONN_MCU_BOOT_READY);
        if (ready == 0x1D1EU) break;
        mdelay(15U);
    }
    if (ready != 0x1D1EU) return -17;

    uint32_t pcr = 0;
    for (uint32_t i = 0; i < 20U; ++i) {
        pcr = rd32(CONN_HIF_ON_CPUPCR);
        if (pcr == 0x0B04U) break;
        mdelay(15U);
    }
    if (pcr != 0x0B04U) return -18;
    mdelay(20U);
    return 0;
}

/* ------------------------------------------------------------------ WMT Patch & RF Cal */

static int connsys_wmt_init(const struct connsys_fw_stage *st, uint64_t stage_pa)
{
    cn.full_mode = 0U;
    cn.txseq = 0U;
    cn.txack = 0U;

    btif_pio_init();
    btif_drain_rx();

    /* 1. PDA download of soc1_0_patch_mcu_1a_1_hdr.bin (strip 28B WMT_PATCH + 2B checksum = 30B) */
    if (st->patch_size <= 30U) return -20;
    uint64_t psrc = stage_pa + st->patch_off;
    hv_clean_inv(psrc, st->patch_size);
    const uint8_t *pfile = (const uint8_t *)(uintptr_t)psrc;
    uint32_t body_sz = st->patch_size - 30U;

    uint8_t pda_cfg_cmd[21] = {
        0x01, 0x01, 0x11, 0x00, 0x00,
        0x00, pfile[0x19], pfile[0x1A], pfile[0x1B],
        (uint8_t)(body_sz & 0xFFU),
        (uint8_t)((body_sz >> 8) & 0xFFU),
        (uint8_t)((body_sz >> 16) & 0xFFU),
        (uint8_t)((body_sz >> 24) & 0xFFU),
        0x00, 0x00, 0x00, 0x00,
        0x2F, 0x02, 0x02, 0x00
    };
    static const uint8_t pda_cfg_evt[5] = { 0x02, 0x01, 0x01, 0x00, 0x00 };
    if (wmt_cmd_expect(pda_cfg_cmd, sizeof(pda_cfg_cmd), pda_cfg_evt, sizeof(pda_cfg_evt), NULL, 0, 1000U) < 0)
        return -21;

    /* Raw 12-byte PDA header + raw patch body (no STP framing) */
    uint32_t total_pda = body_sz + 12U;
    uint8_t pda_hdr[12] = {
        (uint8_t)(total_pda & 0xFFU),
        (uint8_t)((total_pda >> 8) & 0xFFU),
        (uint8_t)((total_pda >> 16) & 0xFFU),
        (uint8_t)((total_pda >> 24) & 0xFFU),
        0, 0, 0, 0, 0, 0, 0, 0
    };
    if (!btif_tx_buf(pda_hdr, 12U)) return -22;
    if (!btif_tx_buf(pfile + 30U, body_sz)) return -23;
    mdelay(10U);

    /* 2. WMT_RESET_CMD: jump into patched MCU firmware */
    static const uint8_t rst_cmd[5] = { 0x01, 0x07, 0x01, 0x00, 0x04 };
    static const uint8_t rst_evt[5] = { 0x02, 0x07, 0x01, 0x00, 0x00 };
    if (wmt_cmd_expect(rst_cmd, sizeof(rst_cmd), rst_evt, sizeof(rst_evt), NULL, 0, 2000U) < 0)
        return -24;

    /* 3. Switch BTIF STP from MAND mode to FULL mode (with CRC-16 + ACK) */
    static const uint8_t qstp_cmd[5] = { 0x01, 0x04, 0x01, 0x00, 0x04 };
    static const uint8_t qstp_evt[5] = { 0x02, 0x04, 0x06, 0x00, 0x00 };
    if (wmt_cmd_expect(qstp_cmd, sizeof(qstp_cmd), qstp_evt, sizeof(qstp_evt), NULL, 0, 1000U) < 0)
        return -25;

    static const uint8_t sstp_cmd[9] = { 0x01, 0x04, 0x05, 0x00, 0x03, 0xDB, 0x0E, 0x68, 0x01 };
    static const uint8_t sstp_evt[6] = { 0x02, 0x04, 0x02, 0x00, 0x00, 0x03 };
    if (wmt_cmd_expect(sstp_cmd, sizeof(sstp_cmd), sstp_evt, sizeof(sstp_evt), NULL, 0, 1000U) < 0)
        return -26;

    cn.full_mode = 1U;
    cn.txseq = 0U;
    cn.txack = 7U;
    cn.expected_rxseq = 0U;
    mdelay(10U);

    if (wmt_cmd_expect(qstp_cmd, sizeof(qstp_cmd), qstp_evt, sizeof(qstp_evt), NULL, 0, 1000U) < 0)
        return -27;

    /* 4. Set chip ID = 0x8168 */
    static const uint8_t cid_cmd[9] = { 0x01, 0x02, 0x05, 0x00, 0x11, 0x68, 0x81, 0x00, 0x00 };
    static const uint8_t cid_evt[5] = { 0x02, 0x02, 0x01, 0x00, 0x00 };
    if (wmt_cmd_expect(cid_cmd, sizeof(cid_cmd), cid_evt, sizeof(cid_evt), NULL, 0, 1000U) < 0)
        return -28;

    /* 5. Query A-Die ID (expected 0x6631 on Fire HD 8 MT6631) */
    static const uint8_t adie_cmd[5] = { 0x01, 0x02, 0x01, 0x00, 0x12 };
    static const uint8_t adie_evt[5] = { 0x02, 0x02, 0x05, 0x00, 0x00 };
    uint8_t abuf[16] = { 0 };
    if (wmt_cmd_expect(adie_cmd, sizeof(adie_cmd), adie_evt, sizeof(adie_evt), abuf, sizeof(abuf), 1000U) < 9)
        return -29;
    cn.adie_id = (uint32_t)abuf[5] | ((uint32_t)abuf[6] << 8) |
                 ((uint32_t)abuf[7] << 16) | ((uint32_t)abuf[8] << 24);

    /* 5b. Configure Wi-Fi Antenna Swap (from Fire HD 8 WMT_SOC.cfg: mode=1, main_polarity=1) */
    static const uint8_t ant_cmd[7] = { 0x01, 0x14, 0x03, 0x00, 0x06, 0x02, 0x01 };
    static const uint8_t ant_evt[6] = { 0x02, 0x14, 0x02, 0x00, 0x00, 0x06 };
    (void)wmt_cmd_expect(ant_cmd, sizeof(ant_cmd), ant_evt, sizeof(ant_evt), NULL, 0, 1000U);

    /* 6. Run RF Front-End Calibration (allow up to 12 seconds).
     *    Per wmt_core.c:714 ("workaround RF calibration data EVT, do not care this EVT"),
     *    the MCU returns {0x02, 0x14, 0xC2, 0x00, ...} (194B calibration payload). */
    static const uint8_t cal_cmd[5] = { 0x01, 0x14, 0x01, 0x00, 0x01 };
    static const uint8_t cal_evt[2] = { 0x02, 0x14 };
    if (wmt_cmd_expect(cal_cmd, sizeof(cal_cmd), cal_evt, sizeof(cal_evt), NULL, 0, 12000U) < 0)
        return -30;

    /* 7. WMT_STRAP_CONF_CMD_FM_COMM */
    static const uint8_t stp_fm_cmd[6] = { 0x01, 0x05, 0x02, 0x00, 0x02, 0x02 };
    static const uint8_t stp_fm_evt[6] = { 0x02, 0x05, 0x02, 0x00, 0x00, 0x02 };
    if (wmt_cmd_expect(stp_fm_cmd, sizeof(stp_fm_cmd), stp_fm_evt, sizeof(stp_fm_evt), NULL, 0, 1000U) < 0)
        return -31;

    /* 8. Power ON MT6631 Bluetooth core via WMT_FUNC_CTRL(BT=0, ON=1)
     *    Non-fatal for Wi-Fi if BT fails; status exported via 0x11253000 for mtk6631b.sys. */
    cn.bt_ready = 0U;
    cn.bt_rc = -32;
    {
        static const uint8_t bt_on_cmd[6] = { 0x01, 0x06, 0x02, 0x00, 0x00, 0x01 };
        static const uint8_t bt_on_evt[5] = { 0x02, 0x06, 0x01, 0x00, 0x00 };
        if (wmt_cmd_expect(bt_on_cmd, sizeof(bt_on_cmd), bt_on_evt, sizeof(bt_on_evt), NULL, 0, 3000U) >= 0) {
            /* Drain any immediate boot-time BT events cleanly (maintaining txack, bounded) */
            uint8_t tmp[64];
            for (uint32_t d = 0; d < 8U && stp_recv_pkt(STP_TASK_BT, tmp, sizeof(tmp), 40U) > 0; ++d) {}

            /* Smoke-test HCI_Reset (0x0C03) over STP BT_TASK_INDX=0 */
            static const uint8_t hci_rst[4] = { 0x01, 0x03, 0x0C, 0x00 };
            if (stp_send_pkt(STP_TASK_BT, hci_rst, sizeof(hci_rst))) {
                int got_cc = 0;
                for (uint32_t tries = 0; tries < 6U; ++tries) {
                    int blen = stp_recv_pkt(STP_TASK_BT, tmp, sizeof(tmp), 500U);
                    if (blen < 0) break;
                    if (blen >= 7 && tmp[0] == 0x04U && tmp[1] == 0x0EU &&
                        tmp[4] == 0x03U && tmp[5] == 0x0CU && tmp[6] == 0x00U) {
                        got_cc = 1;
                        break;
                    }
                }
                if (got_cc) {
                    /* Ensure valid BD_ADDR: query Read_BD_ADDR (0x1009); set local fallback if all-zero */
                    static const uint8_t hci_rd_bd[4] = { 0x01, 0x09, 0x10, 0x00 };
                    if (stp_send_pkt(STP_TASK_BT, hci_rd_bd, sizeof(hci_rd_bd))) {
                        int blen = stp_recv_pkt(STP_TASK_BT, tmp, sizeof(tmp), 500U);
                        if (blen >= 13 && tmp[0] == 0x04U && tmp[1] == 0x0EU &&
                            tmp[4] == 0x09U && tmp[5] == 0x10U && tmp[6] == 0x00U) {
                            uint8_t sum = tmp[7] | tmp[8] | tmp[9] | tmp[10] | tmp[11] | tmp[12];
                            if (sum == 0U) {
                                /* MediaTek vendor Set BD_ADDR (0xFC1A): 02:66:31:81:68:02 */
                                static const uint8_t hci_set_bd[10] = {
                                    0x01, 0x1A, 0xFC, 0x06, 0x02, 0x68, 0x81, 0x31, 0x66, 0x02
                                };
                                if (stp_send_pkt(STP_TASK_BT, hci_set_bd, sizeof(hci_set_bd))) {
                                    (void)stp_recv_pkt(STP_TASK_BT, tmp, sizeof(tmp), 500U);
                                }
                            }
                        }
                    }
                    /* Settle any trailing STP ACKs/events so (txseq, txack) is completely quiet for handoff */
                    for (uint32_t d = 0; d < 8U && stp_recv_pkt(STP_TASK_BT, tmp, sizeof(tmp), 30U) > 0; ++d) {}
                    cn.bt_ready = 1U;
                    cn.bt_rc = 0;
                } else {
                    cn.bt_rc = -33;
                }
            } else {
                cn.bt_rc = -34;
            }
        }
    }

    return 0;
}

int hv_connsys_boot(uint64_t stage_pa, uint32_t *out_adie)
{
    if (cn.booted) {
        if (out_adie) *out_adie = cn.adie_id;
        return 0;
    }
    cn.last_rc = -99;
    if (stage_pa < WIFI_RSV_PA || stage_pa + sizeof(struct connsys_fw_stage) > WIFI_RSV_PA + WIFI_RSV_SIZE) {
        cn.last_rc = -1;
        return -1;
    }

    hv_clean_inv(stage_pa, sizeof(struct connsys_fw_stage));
    struct connsys_fw_stage st;
    const volatile uint32_t *sp = (const volatile uint32_t *)(uintptr_t)stage_pa;
    uint32_t *dp = (uint32_t *)&st;
    for (uint32_t i = 0; i < sizeof(st) / 4U; ++i) dp[i] = sp[i];
    if (st.magic != CONSYS_STAGE_MAGIC) { cn.last_rc = -2; return -2; }

    int rc = connsys_hw_power_on(&st, stage_pa);
    if (rc < 0) { cn.last_rc = rc; return rc; }

    rc = connsys_wmt_init(&st, stage_pa);
    if (rc < 0) {
        cn.last_rc = rc;
        if (out_adie) *out_adie = cn.dbg_info;
        return rc;
    }

    /* Configure MT_SYSIRQ active-low polarity for Wi-Fi SPI 212 (INTID 244) & BTIF SPI 56 (INTID 88) */
    {
        uint64_t wf_reg = MT_SYSIRQ_INTPOL_BASE + (uint64_t)(WIFI_GIC_SPI / 32U) * 4ULL;
        uint64_t bt_reg = MT_SYSIRQ_INTPOL_BASE + (uint64_t)(BTIF_GIC_SPI / 32U) * 4ULL;
        set32(wf_reg, 1U << (WIFI_GIC_SPI % 32U));
        set32(bt_reg, 1U << (BTIF_GIC_SPI % 32U));
        wr32(BTIF_IER, 0U); /* keep BTIF IRQ masked until Windows mtk6631b.sys loads */
        hv_dsb();
    }

    /* Scrub staging area inside wifi-reserve-memory so wlan_drv_gen4m sees clean 3 MiB pool */
    memzero_nc(WIFI_RSV_PA, WIFI_RSV_SIZE);

    cn.last_rc = 0;
    cn.booted = 1U;
    if (out_adie) *out_adie = cn.adie_id;
    return 0;
}

void hv_connsys_get_status(int32_t *rc, uint32_t *adie, uint32_t *tried)
{
    if (rc)    *rc    = cn.last_rc;
    if (adie)  *adie  = (cn.last_rc == 0) ? cn.adie_id : cn.dbg_info;
    if (tried) *tried = (cn.booted || cn.last_rc != 0) ? 1U : 0U;
}

void hv_connsys_get_bt_handoff(uint32_t *seq_ack_flags, int32_t *bt_rc, uint32_t *adie)
{
    if (seq_ack_flags) {
        *seq_ack_flags = (cn.full_mode ? (1U << 24) : 0U) |
                         (cn.bt_ready  ? (1U << 16) : 0U) |
                         ((uint32_t)(cn.txseq & 7U) << 8) |
                         (uint32_t)(cn.txack & 7U);
    }
    if (bt_rc) *bt_rc = cn.bt_rc;
    if (adie)  *adie  = cn.adie_id;
}

#else
int hv_connsys_boot(uint64_t stage_pa, uint32_t *out_adie)
{
    (void)stage_pa;
    if (out_adie) *out_adie = 0x6631U;
    return 0;
}
void hv_connsys_get_status(int32_t *rc, uint32_t *adie, uint32_t *tried)
{
    if (rc) *rc = 0;
    if (adie) *adie = 0x6631U;
    if (tried) *tried = 1U;
}
void hv_connsys_get_bt_handoff(uint32_t *seq_ack_flags, int32_t *bt_rc, uint32_t *adie)
{
    if (seq_ack_flags) *seq_ack_flags = (1U << 24) | (1U << 16);
    if (bt_rc) *bt_rc = 0;
    if (adie)  *adie  = 0x6631U;
}
#endif
