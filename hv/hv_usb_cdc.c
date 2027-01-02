/*
 * hv_usb_cdc.c - Bare-metal EL2 MT8168 MTU3 USB 2.0 High-Speed Dual CDC-ACM Gadget
 *
 * Exposes two standard USB CDC-ACM serial functions over the tablet's USB-C port
 * (using IAD 0xEF/0x02/0x01; binds Linux in-box cdc_acm with zero host drivers):
 *   - /dev/ttyACM0 (IF 0/1, EP1 Bulk IN/OUT, EP3 Int IN):
 *       100% 8-bit transparent binary bridge <-> virtual xHCI Port 3 (Windows COMx)
 *   - /dev/ttyACM1 (IF 2/3, EP2 Bulk IN/OUT, EP4 Int IN):
 *       EL2 Hypervisor Control Console (status, ping, reboot, poweroff, vbus)
 *       so the host can inspect/reset the device even if Windows is hung.
 *
 * Coexistence with xHCI & USB-C VBUS safety:
 *   - Default at boot: hv_vbus is OFF (UFP/Device mode). Both IP_PW_CTRL1 (host)
 *     and IP_PW_CTRL2 (device) stay powered so Windows USBXHCI.SYS on 0x11200000
 *     never bus-hangs; u2port0 is forced to Device mode (FORCE_IDDIG=1, RG_IDDIG=1).
 *   - Stages 0x11201000..0x11203FFF (MTU3 MAC + IPPC) and 0x11CC0000..0x11CC0FFF
 *     (U2PHY) are unmapped in Stage-2 so UEFI OnyxUsbHostDxe / guest cannot clobber them.
 *   - When hv_vbus_toggle() enables OTG 5V VBUS (after its hardware VBUS_PRESENT
 *     interlock passes), hv_usb_cdc_set_host_mode(1) cleanly disconnects D+, disables
 *     MTU3 device mode, and switches u2port0 to Host mode. Turning VBUS off (or OCP)
 *     switches back to Device mode.
 */
#include "hv_vtouch.h"

/* Shared SPSC-like ring buffers (always compiled, including HV_QEMU_TEST) */
#define CDC_RING_SZ   65536U
#define CDC_RING_MSK  (CDC_RING_SZ - 1U)

struct cdc_ring {
    uint8_t  buf[CDC_RING_SZ];
    uint32_t head;
    uint32_t tail;
};

static hv_lock_t ring_lock;             /* leaf lock only: never call outside while held */
static struct cdc_ring h2g_ring;        /* Linux PC /dev/ttyACM0 -> Windows COMx */
static struct cdc_ring g2h_ring;        /* Windows COMx -> Linux PC /dev/ttyACM0 */

static uint32_t ring_avail_l(const struct cdc_ring *r)
{
    return (r->head - r->tail) & CDC_RING_MSK;
}

static uint32_t ring_space_l(const struct cdc_ring *r)
{
    return CDC_RING_MSK - ring_avail_l(r);
}

static uint32_t ring_write_l(struct cdc_ring *r, const uint8_t *src, uint32_t len)
{
    uint32_t sp = ring_space_l(r);
    if (len > sp) len = sp;
    uint32_t h = r->head;
    for (uint32_t i = 0; i < len; ++i) {
        r->buf[h] = src[i];
        h = (h + 1U) & CDC_RING_MSK;
    }
    r->head = h;
    return len;
}

static uint32_t ring_read_l(struct cdc_ring *r, uint8_t *dst, uint32_t len)
{
    uint32_t av = ring_avail_l(r);
    if (len > av) len = av;
    uint32_t t = r->tail;
    for (uint32_t i = 0; i < len; ++i) {
        dst[i] = r->buf[t];
        t = (t + 1U) & CDC_RING_MSK;
    }
    r->tail = t;
    return len;
}

uint32_t hv_usb_cdc_h2g_avail(void)
{
    hv_lock(&ring_lock);
    uint32_t v = ring_avail_l(&h2g_ring);
    hv_unlock(&ring_lock);
    return v;
}

uint32_t hv_usb_cdc_h2g_read(uint8_t *dst, uint32_t len)
{
    hv_lock(&ring_lock);
    uint32_t n = ring_read_l(&h2g_ring, dst, len);
    hv_unlock(&ring_lock);
    return n;
}

uint32_t hv_usb_cdc_g2h_space(void)
{
    hv_lock(&ring_lock);
    uint32_t v = ring_space_l(&g2h_ring);
    hv_unlock(&ring_lock);
    return v;
}

uint32_t hv_usb_cdc_g2h_write(const uint8_t *src, uint32_t len)
{
    hv_lock(&ring_lock);
    uint32_t n = ring_write_l(&g2h_ring, src, len);
    hv_unlock(&ring_lock);
    return n;
}

#ifndef HV_QEMU_TEST

/* ------------------------------------------------------------------ MT8168 HW addresses */
#define MTU3_MAC        0x11201000ULL
#define MTU3_MAC_END    0x11204000ULL
#define MTU3_IPPC       0x11203E00ULL

#define U2_MISC         0x11CC0000ULL
#define U2_FM           0x11CC0100ULL
#define U2_COM          0x11CC0300ULL
#define U2_PHY_END      0x11CC1000ULL

/* Clocks & PMIC (same proven addresses as OnyxSoc.h / OnyxUsbHostDxe.c) */
#define TOP_CLK_UPDATE  0x10000004ULL
#define TOP_CFG6_SET    0x100000A4ULL
#define TOP_CFG6_CLR    0x100000A8ULL
#define TOP_CG1         0x10000104ULL
#define IFR_CG0_CLR     0x10001084ULL
#define IFR_CG4_CLR     0x100010D4ULL
#define APM_UNIV_USB_EN 0x1000C204ULL
#define MT6357_VUSB33_CON0  0x199CU
#define MT6357_VUSB33_ANA   0x1C88U

/* SSUSB_DEV registers (offset from MTU3_MAC) */
#define U3D_LV1ISR              0x0000U
#define U3D_LV1IER              0x0004U
#define U3D_LV1IESR             0x0008U
#define U3D_LV1IECR             0x000CU
#define U3D_EPISR               0x0080U
#define U3D_EPIER               0x0084U
#define U3D_EPIESR              0x0088U
#define U3D_EPIECR              0x008CU
#define U3D_EP0CSR              0x0100U
#define U3D_RXCOUNT0            0x0108U
#define U3D_TX1CSR0             0x0110U
#define U3D_TX1CSR1             0x0114U
#define U3D_TX1CSR2             0x0118U
#define U3D_RX1CSR0             0x0210U
#define U3D_RX1CSR1             0x0214U
#define U3D_RX1CSR2             0x0218U
#define U3D_FIFO0               0x0300U
#define U3D_QCR0                0x0400U
#define U3D_QCR1                0x0404U
#define U3D_QCR3                0x040CU
#define U3D_QFCR                0x0428U
#define U3D_TXQHIAR1            0x0484U
#define U3D_RXQHIAR1            0x04C4U
#define U3D_TXQCSR1             0x0510U
#define U3D_TXQSAR1             0x0514U
#define U3D_TXQCPR1             0x0518U
#define U3D_RXQCSR1             0x0610U
#define U3D_RXQSAR1             0x0614U
#define U3D_RXQCPR1             0x0618U
#define U3D_QISAR0              0x0700U
#define U3D_QIER0               0x0704U
#define U3D_QIESR0              0x0708U
#define U3D_QIECR0              0x070CU
#define U3D_QISAR1              0x0710U
#define U3D_QIER1               0x0714U
#define U3D_QIESR1              0x0718U
#define U3D_QIECR1              0x071CU
#define U3D_TQERRIR0            0x0780U
#define U3D_TQERRIESR0          0x0788U
#define U3D_RQERRIR0            0x07C0U
#define U3D_RQERRIESR0          0x07C8U
#define U3D_RQERRIR1            0x07D0U
#define U3D_RQERRIESR1          0x07D8U
#define U3D_CAP_EPNTXFFSZ       0x0C08U
#define U3D_CAP_EPNRXFFSZ       0x0C0CU
#define U3D_CAP_EPINFO          0x0C10U
#define U3D_MISC_CTRL           0x0C84U

#define MU3D_EP_TXCR0(ep)       (U3D_TX1CSR0 + ((ep) - 1U) * 0x10U)
#define MU3D_EP_TXCR1(ep)       (U3D_TX1CSR1 + ((ep) - 1U) * 0x10U)
#define MU3D_EP_TXCR2(ep)       (U3D_TX1CSR2 + ((ep) - 1U) * 0x10U)
#define MU3D_EP_RXCR0(ep)       (U3D_RX1CSR0 + ((ep) - 1U) * 0x10U)
#define MU3D_EP_RXCR1(ep)       (U3D_RX1CSR1 + ((ep) - 1U) * 0x10U)
#define MU3D_EP_RXCR2(ep)       (U3D_RX1CSR2 + ((ep) - 1U) * 0x10U)
#define USB_QMU_TQHIAR(ep)      (U3D_TXQHIAR1 + ((ep) - 1U) * 4U)
#define USB_QMU_RQHIAR(ep)      (U3D_RXQHIAR1 + ((ep) - 1U) * 4U)
#define USB_QMU_TQCSR(ep)       (U3D_TXQCSR1 + ((ep) - 1U) * 0x10U)
#define USB_QMU_TQSAR(ep)       (U3D_TXQSAR1 + ((ep) - 1U) * 0x10U)
#define USB_QMU_TQCPR(ep)       (U3D_TXQCPR1 + ((ep) - 1U) * 0x10U)
#define USB_QMU_RQCSR(ep)       (U3D_RXQCSR1 + ((ep) - 1U) * 0x10U)
#define USB_QMU_RQSAR(ep)       (U3D_RXQSAR1 + ((ep) - 1U) * 0x10U)
#define USB_QMU_RQCPR(ep)       (U3D_RXQCPR1 + ((ep) - 1U) * 0x10U)

/* EPCTL CSR */
#define U3D_DEVICE_CONF         0x0800U
#define U3D_EP_RST              0x0804U
#define U3D_DEV_LINK_INTR_EN    0x0850U
#define U3D_DEV_LINK_INTR       0x0854U

/* USB3 MAC CSR (only used if is_u3_ip) */
#define U3D_LTSSM_CTRL          0x1410U
#define U3D_USB3_CONFIG         0x141CU
#define U3D_LTSSM_INTR_EN       0x153CU
#define U3D_LTSSM_INTR          0x1540U
#define U3D_U3U2_SWITCH_CTRL    0x1570U
#define U3D_LINK_POWER_CTRL     0x1610U

/* USB2 CSR */
#define U3D_POWER_MGMT          0x2404U
#define U3D_USB2_TEST_MODE      0x2414U
#define U3D_COMMON_USB_INTR_EN  0x2418U
#define U3D_COMMON_USB_INTR     0x241CU
#define U3D_LINK_RESET_INFO     0x2424U
#define U3D_USB20_LPM_PARAM     0x2444U

/* IPPC registers (offset from MTU3_IPPC) */
#define IP_PW_CTRL0             0x0000U
#define IP_PW_CTRL1             0x0004U
#define IP_PW_CTRL2             0x0008U
#define IP_PW_STS1              0x0010U
#define IP_PW_STS2              0x0014U
#define IP_XHCI_CAP             0x0024U
#define IP_DEV_CAP              0x0028U
#define IP_U3_CTRL0             0x0030U
#define IP_U2_CTRL(p)           (0x0050U + (p) * 8U)
#define IP_DEV_RST_CTRL         0x0098U
#define IP_HW_SUB_ID            0x00A4U

/* Bits */
#define LV1_EP_CTRL             (1U << 5)
#define LV1_MAC2                (1U << 4)
#define LV1_MAC3                (1U << 2)
#define LV1_QMU                 (1U << 1)
#define LV1_BMU                 (1U << 0)

#define EP0_ISR                 (1U << 0)
#define SETUPEND_ISR            (1U << 16)
#define EP0_SENDSTALL           (1U << 25)
#define EP0_FIFOFULL            (1U << 23)
#define EP0_SENTSTALL           (1U << 22)
#define EP0_DPHTX               (1U << 20)
#define EP0_DATAEND             (1U << 19)
#define EP0_TXPKTRDY            (1U << 18)
#define EP0_SETUPPKTRDY         (1U << 17)
#define EP0_RXPKTRDY            (1U << 16)
#define EP0_W1C_BITS            (~(EP0_RXPKTRDY | EP0_SETUPPKTRDY | EP0_SENTSTALL))

#define TX_DMAREQEN             (1U << 29)
#define TX_FIFOEMPTY            (1U << 24)
#define TX_SENTSTALL            (1U << 22)
#define TX_SENDSTALL            (1U << 21)
#define TX_W1C_BITS             (~TX_SENTSTALL)
#define RX_DMAREQEN             (1U << 29)
#define RX_SENTSTALL            (1U << 22)
#define RX_SENDSTALL            (1U << 21)
#define RX_RXPKTRDY             (1U << 16)
#define RX_W1C_BITS             (~(RX_SENTSTALL | RX_RXPKTRDY))

#define QMU_TX_ZLP(ep)          (1U << (ep))
#define QMU_RX_ZLP(ep)          (1U << (ep))
#define QMU_RX_COZ(ep)          ((1U << 16) << (ep))
#define QMU_Q_ACTIVE            (1U << 15)
#define QMU_Q_STOP              (1U << 2)
#define QMU_Q_RESUME            (1U << 1)
#define QMU_Q_START             (1U << 0)
#define QMU_TX_DONE_INT(ep)     (1U << (ep))
#define QMU_RX_DONE_INT(ep)     ((1U << 16) << (ep))
#define QMU_TX_ERR(ep)          ((1U << (ep)) | ((1U << 16) << (ep)))
#define QMU_RX_ERR(ep)          ((1U << (ep)) | ((1U << 16) << (ep)))
#define QMU_RX_ZLP_ERR(ep)      ((1U << 16) << (ep))

#define LPM_BESL_STALL          (1U << 14)
#define LPM_BESLD_STALL         (1U << 13)
#define LPM_HRWE                (1U << 10)
#define SOFT_CONN               (1U << 6)
#define HS_ENABLE               (1U << 5)
#define SUSPENDM_ENABLE         (1U << 0)

#define U2_RESET_INTR           (1U << 2)
#define U2_RESUME_INTR          (1U << 1)
#define U2_SUSPEND_INTR         (1U << 0)

#define U2_PORT_RG_IDDIG        (1U << 12)
#define U2_PORT_FORCE_IDDIG     (1U << 11)
#define U2_PORT_VBUSVALID       (1U << 9)
#define U2_PORT_OTG_SEL         (1U << 7)
#define U2_PORT_HOST            (1U << 2)
#define U2_PORT_PDN             (1U << 1)
#define U2_PORT_DIS             (1U << 0)
#define U2_PORT_HOST_SEL        (U2_PORT_VBUSVALID | U2_PORT_HOST)

#define MTU3_INTID              48U     /* GIC SPI 16 (32 + 16), active-low via MT_SYSIRQ */

#define GPD_HWO                 (1U << 0)
#define GPD_BPS                 (1U << 2)
#define GPD_IOC                 (1U << 7)
#define GPD_EXT_ZLP             (1U << 5)

#define EP_TYPE_BULK            0U
#define EP_TYPE_INT             1U

#define DEV_ADDR_MSK            (0x7FU << 24)
#define DEV_SPEED_FS            1U
#define DEV_SPEED_HS            3U

#define USB_POLL_ACTIVE_US      500U
#define USB_POLL_IDLE_US        1000U

#define LO(v) ((uint8_t)((v) & 0xFFU))
#define HI(v) ((uint8_t)(((v) >> 8) & 0xFFU))

static inline uint32_t mrd(uint32_t off)          { return rd32(MTU3_MAC + off); }
static inline void     mwr(uint32_t off, uint32_t v) { wr32(MTU3_MAC + off, v); }
static inline void     mset(uint32_t off, uint32_t b) { mwr(off, mrd(off) | b); }
static inline void     mclr(uint32_t off, uint32_t b) { mwr(off, mrd(off) & ~b); }
static inline uint32_t ird(uint32_t off)          { return rd32(MTU3_IPPC + off); }
static inline void     iwr(uint32_t off, uint32_t v) { wr32(MTU3_IPPC + off, v); }
static inline void     iset(uint32_t off, uint32_t b) { iwr(off, ird(off) | b); }
static inline void     iclr(uint32_t off, uint32_t b) { iwr(off, ird(off) & ~b); }

static void udelay(uint32_t us)
{
    uint64_t end = hv_cntpct() + (uint64_t)us * 13ULL;
    while (hv_cntpct() < end) {
        __asm__ volatile("yield");
    }
}

/* ------------------------------------------------------------------ QMU descriptors */
struct mtu3_gpd {
    uint8_t  flag;
    uint8_t  chksum;
    uint16_t data_buf_len;
    uint32_t next_gpd;
    uint32_t buffer;
    uint16_t buf_len;
    uint8_t  ext_len;
    uint8_t  ext_flag;
};
_Static_assert(sizeof(struct mtu3_gpd) == 16U, "mtu3_gpd must be 16 bytes");

/* Each GPD sits on its own 64-byte cache line so CPU updates never race HW writeback. */
struct mtu3_gpd_slot {
    struct mtu3_gpd g;
    uint8_t pad[48];
} __attribute__((aligned(64)));

#define RX_SLOTS  8U
#define RX_BUFSZ  4096U
#define TX_BUFSZ  4096U

static struct mtu3_gpd_slot rx_gpd[2][RX_SLOTS] __attribute__((aligned(64))); /* [0]=EP1, [1]=EP2 */
static struct mtu3_gpd_slot tx_gpd[2][2]        __attribute__((aligned(64))); /* [0]=EP1, [1]=EP2 */
static uint8_t rx_buf[2][RX_SLOTS][RX_BUFSZ]    __attribute__((aligned(64)));
static uint8_t tx_buf[2][TX_BUFSZ]              __attribute__((aligned(64)));

/* ------------------------------------------------------------------ USB descriptors */
/* VID:PID 1D6B:0104 (Linux Foundation Multifunction Composite Gadget); cdc_acm binds by class. */
static const uint8_t dev_desc_dual[18] = {
    18, 1, 0x00, 0x02,          /* USB 2.00 */
    0xEF, 0x02, 0x01,           /* Misc / Common / IAD */
    64,                         /* bMaxPacketSize0 */
    0x6B, 0x1D, 0x04, 0x01,     /* 1D6B:0104 */
    0x00, 0x01,                 /* bcdDevice 1.00 */
    1, 2, 3, 1                  /* iMfg, iProd, iSerial, bNumConfigs */
};

static const uint8_t dev_desc_single[18] = {
    18, 1, 0x00, 0x02,
    0x02, 0x02, 0x00,           /* CDC / ACM */
    64,
    0x6B, 0x1D, 0x04, 0x01,
    0x00, 0x01,
    1, 2, 3, 1
};

static const uint8_t dev_qual_dual[10] = {
    10, 6, 0x00, 0x02, 0xEF, 0x02, 0x01, 64, 1, 0
};
static const uint8_t dev_qual_single[10] = {
    10, 6, 0x00, 0x02, 0x02, 0x02, 0x00, 64, 1, 0
};

#define CFG_DUAL_LEN    141U
#define CFG_SINGLE_LEN   67U
static uint8_t cfg_buf[CFG_DUAL_LEN];

static const uint8_t cfg_dual_tmpl[CFG_DUAL_LEN] = {
    /* Config descriptor (9): Bus-Powered (0x80), 500 mA (250 * 2 mA) so host PC grants full USB power */
    9, 2, LO(CFG_DUAL_LEN), HI(CFG_DUAL_LEN), 4, 1, 0, 0x80, 250,
    /* Function 0: ACM0 - Windows COMx bridge (IF 0 & 1) */
    8, 0x0B, 0, 2, 0x02, 0x02, 0x01, 4,
    9, 4, 0, 0, 1, 0x02, 0x02, 0x01, 4,
    5, 0x24, 0x00, 0x10, 0x01,
    5, 0x24, 0x01, 0x00, 1,
    4, 0x24, 0x02, 0x02,
    5, 0x24, 0x06, 0, 1,
    7, 5, 0x83, 0x03, 16, 0, 10,
    9, 4, 1, 0, 2, 0x0A, 0x00, 0x00, 0,
    7, 5, 0x01, 0x02, 0x00, 0x02, 0,    /* offset 61: EP1 OUT (wMaxPacketSize at 65..66) */
    7, 5, 0x81, 0x02, 0x00, 0x02, 0,    /* offset 68: EP1 IN  (wMaxPacketSize at 72..73) */
    /* Function 1: ACM1 - EL2 control console (IF 2 & 3) */
    8, 0x0B, 2, 2, 0x02, 0x02, 0x01, 5,
    9, 4, 2, 0, 1, 0x02, 0x02, 0x01, 5,
    5, 0x24, 0x00, 0x10, 0x01,
    5, 0x24, 0x01, 0x00, 3,
    4, 0x24, 0x02, 0x02,
    5, 0x24, 0x06, 2, 3,
    7, 5, 0x84, 0x03, 16, 0, 10,
    9, 4, 3, 0, 2, 0x0A, 0x00, 0x00, 0,
    7, 5, 0x02, 0x02, 0x00, 0x02, 0,    /* offset 127: EP2 OUT (wMaxPacketSize at 131..132) */
    7, 5, 0x82, 0x02, 0x00, 0x02, 0,    /* offset 134: EP2 IN  (wMaxPacketSize at 138..139) */
};

static const uint8_t cfg_single_tmpl[CFG_SINGLE_LEN] = {
    9, 2, LO(CFG_SINGLE_LEN), HI(CFG_SINGLE_LEN), 2, 1, 0, 0x80, 250,
    9, 4, 0, 0, 1, 0x02, 0x02, 0x01, 4,
    5, 0x24, 0x00, 0x10, 0x01,
    5, 0x24, 0x01, 0x00, 1,
    4, 0x24, 0x02, 0x02,
    5, 0x24, 0x06, 0, 1,
    7, 5, 0x83, 0x03, 16, 0, 10,
    9, 4, 1, 0, 2, 0x0A, 0x00, 0x00, 0,
    7, 5, 0x01, 0x02, 0x00, 0x02, 0,    /* offset 53: EP1 OUT (wMaxPacketSize at 57..58) */
    7, 5, 0x81, 0x02, 0x00, 0x02, 0,    /* offset 60: EP1 IN  (wMaxPacketSize at 64..65) */
};

static const uint8_t str0[] = { 4, 3, 0x09, 0x04 };
static const uint8_t str1[] = { 10, 3, 'O',0,'n',0,'y',0,'x',0 };
static const uint8_t str2[] = {
    40, 3, 'O',0,'n',0,'y',0,'x',0,'-',0,'W',0,'O',0,'A',0,' ',0,
    'U',0,'S',0,'B',0,' ',0,'S',0,'e',0,'r',0,'i',0,'a',0,'l',0
};
static const uint8_t str3[] = { 18, 3, 'O',0,'N',0,'Y',0,'X',0,'0',0,'0',0,'0',0,'1',0 };
static const uint8_t str4[] = {
    32, 3, 'O',0,'n',0,'y',0,'x',0,' ',0,'W',0,'i',0,'n',0,' ',0,'B',0,'r',0,'i',0,'d',0,'g',0,'e',0
};
static const uint8_t str5[] = {
    28, 3, 'O',0,'n',0,'y',0,'x',0,' ',0,'E',0,'L',0,'2',0,' ',0,'C',0,'t',0,'r',0,'l',0
};
_Static_assert(sizeof str1 == 10U && sizeof str2 == 40U && sizeof str3 == 18U &&
               sizeof str4 == 32U && sizeof str5 == 28U, "USB string descriptor length mismatch");

/* ------------------------------------------------------------------ state */
enum { EP0_SETUP = 0, EP0_TX, EP0_TX_END, EP0_RX };

#define CTL_TX_SZ  8192U
#define CTL_CMD_SZ 128U

static struct {
    hv_lock_t lock;
    uint32_t  inited;
    uint32_t  host_mode;
    uint32_t  is_u3_ip;
    uint32_t  gen2cp;
    uint32_t  dual_acm;
    uint32_t  speed;            /* DEV_SPEED_HS or DEV_SPEED_FS */
    uint32_t  maxp;             /* 512 or 64 */
    uint32_t  configured;
    uint32_t  ep0_state;
    uint32_t  ep0_stall_mask;
    uint8_t   ep0_small[16];
    const uint8_t *ep0_tx_ptr;
    uint32_t  ep0_tx_left;
    uint32_t  ep0_tx_zlp;
    uint8_t   ep0_rx_buf[16];
    uint32_t  ep0_rx_expect;
    uint32_t  ep0_rx_got;
    uint32_t  ep0_rx_op;        /* 0 none, 1 line_coding acm0, 2 line_coding acm1 */
    uint8_t   line_coding[2][7];
    uint8_t   dtr_rts[2];
    /* Bulk endpoint QMU state ([0]=EP1/ACM0, [1]=EP2/ACM1) */
    uint32_t  rx_deq[2];
    uint32_t  rx_enq[2];
    uint32_t  tx_busy[2];
    uint32_t  tx_len[2];
    uint32_t  tx_slot[2];
    uint32_t  ep_in_halt[5];
    uint32_t  ep_out_halt[3];
    /* Counters */
    uint64_t  boot_cntpct;
    uint32_t  irq_cnt;
    uint32_t  ep0_setup_cnt;
    uint32_t  reset_cnt;
    uint32_t  speed_cnt;
    uint32_t  h2g_rx_bytes;
    uint32_t  h2g_drop_bytes;
    uint32_t  g2h_tx_bytes;
    /* ACM1 EL2 control console */
    char      ctl_cmd[CTL_CMD_SZ];
    uint32_t  ctl_cmd_len;
    uint8_t   ctl_tx[CTL_TX_SZ];
    uint32_t  ctl_tx_head;
    uint32_t  ctl_tx_tail;
    uint32_t  pending_action;   /* 0 none, 1 reboot, 2 poweroff */
    uint64_t  action_deadline;
} c;

static void copy_bytes(uint8_t *dst, const uint8_t *src, uint32_t n)
{
    for (uint32_t i = 0; i < n; ++i) dst[i] = src[i];
}

static uint32_t ilog2_u32(uint32_t v)
{
    uint32_t r = 0;
    while ((v >> 1) != 0U) { v >>= 1; ++r; }
    return r;
}

static void ctl_putc(char ch)
{
    uint32_t next = (c.ctl_tx_head + 1U) & (CTL_TX_SZ - 1U);
    if (next == c.ctl_tx_tail) return;
    c.ctl_tx[c.ctl_tx_head] = (uint8_t)ch;
    c.ctl_tx_head = next;
}

static void ctl_puts(const char *s)
{
    while (*s) ctl_putc(*s++);
}

static void ctl_putu(uint32_t v)
{
    char buf[12];
    uint32_t n = 0;
    if (v == 0U) { ctl_putc('0'); return; }
    while (v && n < sizeof buf) { buf[n++] = (char)('0' + (v % 10U)); v /= 10U; }
    while (n) ctl_putc(buf[--n]);
}

static void ctl_puti(int32_t v)
{
    if (v < 0) { ctl_putc('-'); ctl_putu((uint32_t)(-(int64_t)v)); }
    else ctl_putu((uint32_t)v);
}

static void ctl_puthex(uint32_t v)
{
    static const char hx[] = "0123456789abcdef";
    ctl_puts("0x");
    for (int i = 28; i >= 0; i -= 4) ctl_putc(hx[(v >> i) & 0xFU]);
}

static int str_eq(const char *a, const char *b)
{
    while (*a && *b) { if (*a != *b) return 0; ++a; ++b; }
    return *a == *b;
}

static int str_pfx(const char *s, const char *p)
{
    while (*p) { if (*s++ != *p++) return 0; }
    return 1;
}

static const char *parse_u32(const char *s, uint32_t *out)
{
    while (*s == ' ') ++s;
    if (*s < '0' || *s > '9') return 0;
    uint32_t v = 0U;
    while (*s >= '0' && *s <= '9') {
        v = v * 10U + (uint32_t)(*s - '0');
        ++s;
    }
    *out = v;
    return s;
}

static void ctl_exec_cmd(void)
{
    c.ctl_cmd[c.ctl_cmd_len] = 0;
    const char *cmd = c.ctl_cmd;
    if (cmd[0] == 0) return;

    if (str_eq(cmd, "ping")) {
        ctl_puts("pong\r\n");
    } else if (str_eq(cmd, "help")) {
        ctl_puts("cmds: ping status clk chg \"chg <ma>\" sdhci \"cpu/gpu/mm/main/msdc\" wifilog vbus \"vbus off\" reboot poweroff help\r\n");
    } else if (str_eq(cmd, "chg")) {
        uint8_t pmu[10], tcpc[4];
        uint32_t aicr = 0U;
        hv_chg_get_diag(pmu, tcpc, &aicr);
        ctl_puts("bat="); ctl_putu(hv_ec_get_bat_pct());
        ctl_puts("% mv="); ctl_putu(hv_ec_get_bat_mv());
        ctl_puts(" ma="); ctl_puti(hv_ec_get_bat_ma());
        ctl_puts(" ac="); ctl_putu(hv_ec_get_ac_online());
        ctl_puts(" aicr="); ctl_putu(aicr);
        ctl_puts(" c1="); ctl_puthex(pmu[0]);
        ctl_puts(" c2="); ctl_puthex(pmu[1]);
        ctl_puts(" c3="); ctl_puthex(pmu[2]);
        ctl_puts(" c4="); ctl_puthex(pmu[3]);
        ctl_puts(" c6="); ctl_puthex(pmu[4]);
        ctl_puts(" c7="); ctl_puthex(pmu[5]);
        ctl_puts(" wdt="); ctl_puthex(pmu[6]);
        ctl_puts(" usb="); ctl_puthex(pmu[7]);
        ctl_puts(" st="); ctl_puthex(pmu[8]);
        ctl_puts(" ovp="); ctl_puthex(pmu[9]);
        ctl_puts(" tc_rc="); ctl_puthex(tcpc[0]);
        ctl_puts(" tc_cc="); ctl_puthex(tcpc[1]);
        ctl_puts(" tc_pw="); ctl_puthex(tcpc[2]);
        ctl_puts(" tc_9b="); ctl_puthex(tcpc[3]);
        ctl_puts("\r\n");
    } else if (str_pfx(cmd, "chg ")) {
        uint32_t ma = 0U;
        const char *p = parse_u32(cmd + 4, &ma);
        if (!p) {
            ctl_puts("ERR usage: chg <0(auto) or 500..2500>\r\n");
        } else {
            int ok = hv_chg_set_aicr_ma(ma);
            ctl_puts(ok ? "OK" : "ERR");
            ctl_puts(" bat_ma="); ctl_puti(hv_ec_get_bat_ma());
            ctl_puts(" ac="); ctl_putu(hv_ec_get_ac_online());
            ctl_puts("\r\n");
        }
    } else if (str_eq(cmd, "sdhci")) {
        uint32_t d[14];
        hv_vsdhci_get_diag(d, 14U);
        ctl_puts("cfg="); ctl_puthex(d[0]);
        ctl_puts(" ps="); ctl_puthex(d[1]);
        ctl_puts(" iocon="); ctl_puthex(d[2]);
        ctl_puts(" top_c="); ctl_puthex(d[3]);
        ctl_puts(" top_cmd="); ctl_puthex(d[4]);
        ctl_puts(" vmc_h="); ctl_puthex(d[5]);
        ctl_puts(" hc2="); ctl_puthex(d[6]);
        ctl_puts(" flg="); ctl_puthex(d[7]);
        ctl_puts(" tap="); ctl_putu(d[8]);
        ctl_puts(" rmap="); ctl_puthex(d[9]);
        ctl_puts(" fmap="); ctl_puthex(d[10]);
        ctl_puts(" c11_19="); ctl_puthex(d[11]);
        ctl_puts(" crc="); ctl_puthex(d[12]);
        ctl_puts(" drv="); ctl_puthex(d[13]);
        ctl_puts("\r\n");
    } else if (str_eq(cmd, "clk")) {
        uint32_t vp = 0U, vs = 0U, vc = 0U;
        hv_cpufreq_get_voltages(&vp, &vs, &vc);
        ctl_puts("cpu="); ctl_putu(hv_cpufreq_get_mhz());
        ctl_puts(" armpll="); ctl_putu(hv_pll_read_mhz(0x1000C310ULL));
        ctl_puts(" vproc="); ctl_putu(vp);
        ctl_puts(" vsram="); ctl_putu(vs);
        ctl_puts(" gpu="); ctl_putu(hv_mali_get_mhz());
        ctl_puts(" mfg_c1="); ctl_puthex(rd32(0x1000C21CULL));
        ctl_puts(" vcore="); ctl_putu(vc);
        ctl_puts(" main="); ctl_putu(hv_pll_read_mhz(0x1000C22CULL));
        ctl_puts(" univ="); ctl_putu(hv_pll_read_mhz(0x1000C20CULL));
        ctl_puts(" mm="); ctl_putu(hv_pll_read_mhz(0x1000C334ULL));
        ctl_puts(" msdc="); ctl_putu(hv_pll_read_mhz(0x1000C354ULL));
        ctl_puts(" mpll="); ctl_putu(hv_pll_read_mhz(0x1000C344ULL));
        ctl_puts(" cfg0="); ctl_puthex(rd32(0x10000040ULL));
        ctl_puts(" cfg1="); ctl_puthex(rd32(0x10000050ULL));
        ctl_puts(" cfg5="); ctl_puthex(rd32(0x10000090ULL));
        ctl_puts(" msdc1="); ctl_puthex(rd32(0x11240000ULL));
        ctl_puts(" temp_c="); ctl_puti(hv_cpufreq_get_temp_c());
        ctl_puts("\r\n");
    } else if (str_pfx(cmd, "cpu ")) {
        uint32_t mhz = 0U, mv = 0U;
        const char *p = parse_u32(cmd + 4, &mhz);
        if (!p) {
            ctl_puts("ERR usage: cpu <1400..2400> [vproc_mv 800..1088]\r\n");
        } else {
            const char *p2 = parse_u32(p, &mv);
            if (!p2) mv = 0U;
            int ok = hv_cpufreq_set_target(mhz, mv);
            uint32_t vp = 0U, vs = 0U, vc = 0U;
            hv_cpufreq_get_voltages(&vp, &vs, &vc);
            ctl_puts(ok ? "OK" : "ERR");
            ctl_puts(" cpu="); ctl_putu(hv_cpufreq_get_mhz());
            ctl_puts(" armpll="); ctl_putu(hv_pll_read_mhz(0x1000C310ULL));
            ctl_puts(" vproc="); ctl_putu(vp);
            ctl_puts(" vsram="); ctl_putu(vs);
            ctl_puts(" temp_c="); ctl_puti(hv_cpufreq_get_temp_c());
            ctl_puts("\r\n");
        }
    } else if (str_pfx(cmd, "gpu ")) {
        uint32_t mhz = 0U, mv = 0U;
        const char *p = parse_u32(cmd + 4, &mhz);
        if (!p) {
            ctl_puts("ERR usage: gpu <450..1050> [vcore_mv 800..850]\r\n");
        } else {
            const char *p2 = parse_u32(p, &mv);
            if (!p2) mv = 0U;
            int ok = hv_mali_set_mhz(mhz, mv);
            uint32_t vp = 0U, vs = 0U, vc = 0U;
            hv_cpufreq_get_voltages(&vp, &vs, &vc);
            ctl_puts(ok ? "OK" : "ERR");
            ctl_puts(" gpu="); ctl_putu(hv_mali_get_mhz());
            ctl_puts(" vcore="); ctl_putu(vc);
            ctl_puts(" temp_c="); ctl_puti(hv_cpufreq_get_temp_c());
            ctl_puts("\r\n");
        }
    } else if (str_pfx(cmd, "mm ")) {
        uint32_t mhz = 0U;
        const char *p = parse_u32(cmd + 3, &mhz);
        if (!p) {
            ctl_puts("ERR usage: mm <400..700>\r\n");
        } else {
            int ok = hv_bus_set_mm(mhz);
            ctl_puts(ok ? "OK" : "ERR");
            ctl_puts(" mm="); ctl_putu(hv_pll_read_mhz(0x1000C334ULL));
            ctl_puts(" temp_c="); ctl_puti(hv_cpufreq_get_temp_c());
            ctl_puts("\r\n");
        }
    } else if (str_pfx(cmd, "main ")) {
        uint32_t mhz = 0U;
        const char *p = parse_u32(cmd + 5, &mhz);
        if (!p) {
            ctl_puts("ERR usage: main <1000..1500>\r\n");
        } else {
            int ok = hv_bus_set_main(mhz);
            ctl_puts(ok ? "OK" : "ERR");
            ctl_puts(" main="); ctl_putu(hv_pll_read_mhz(0x1000C22CULL));
            ctl_puts(" temp_c="); ctl_puti(hv_cpufreq_get_temp_c());
            ctl_puts("\r\n");
        }
    } else if (str_pfx(cmd, "msdc ")) {
        uint32_t mhz = 0U;
        const char *p = parse_u32(cmd + 5, &mhz);
        if (!p) {
            ctl_puts("ERR usage: msdc <350..520>\r\n");
        } else {
            int ok = hv_bus_set_msdc(mhz);
            ctl_puts(ok ? "OK" : "ERR");
            ctl_puts(" msdc="); ctl_putu(hv_pll_read_mhz(0x1000C354ULL));
            ctl_puts(" temp_c="); ctl_puti(hv_cpufreq_get_temp_c());
            ctl_puts("\r\n");
        }
    } else if (str_eq(cmd, "wifilog")) {
        /* Read persistent mtk6631w.sys kernel log from EMI DRAM (0xB33FC000) */
        const volatile uint32_t *hdr = (const volatile uint32_t *)0xB33FC000ULL;
        const volatile char *data = (const volatile char *)(0xB33FC000ULL + 24ULL);
        hv_clean_inv(0xB33FC000ULL, 16384U);
        uint32_t magic = hdr[0];
        uint32_t head = hdr[1];
        uint32_t len = hdr[2];
        uint32_t seq = hdr[3];
        uint32_t inprog = hdr[4];
        uint32_t crashes = hdr[5];
        ctl_puts("magic="); ctl_puthex(magic);
        ctl_puts(" seq="); ctl_putu(seq);
        ctl_puts(" inprog="); ctl_putu(inprog);
        ctl_puts(" crashes="); ctl_putu(crashes);
        ctl_puts(" len="); ctl_putu(len);
        ctl_puts("\r\n");
        if (magic == 0x4F4E5959U && len > 0U && len <= (16384U - 24U)) {
            uint32_t cap = 16384U - 24U;
            uint32_t show = (len > 6144U) ? 6144U : len;
            uint32_t start = ((head % cap) + cap - show) % cap;
            for (uint32_t i = 0; i < show; ++i) {
                char ch = data[(start + i) % cap];
                if (ch == '\n') ctl_putc('\r');
                if ((uint8_t)ch >= 0x20U || ch == '\n' || ch == '\r' || ch == '\t')
                    ctl_putc(ch);
            }
            ctl_puts("\r\n");
        }
    } else if (str_eq(cmd, "status")) {
        uint32_t up = (uint32_t)((hv_cntpct() - c.boot_cntpct) / 13000000ULL);
        uint32_t vcfg = 0, vdtr = 0, vrx = 0, vtx = 0;
        hv_vtouch_cdc_diag(&vcfg, &vdtr, &vrx, &vtx);
        int32_t wrc = 0, brc = 0;
        uint32_t adie = 0, tried = 0, bt_seq = 0, bt_adie = 0;
        hv_connsys_get_status(&wrc, &adie, &tried);
        hv_connsys_get_bt_handoff(&bt_seq, &brc, &bt_adie);
        int vst = hv_vbus_get_state();
        ctl_puts("up="); ctl_putu(up);
        ctl_puts(" cpu_mhz="); ctl_putu(hv_cpufreq_get_mhz());
        ctl_puts(" gpu_mhz="); ctl_putu(hv_mali_get_mhz());
        ctl_puts(" temp_c="); ctl_puti(hv_cpufreq_get_temp_c());
        ctl_puts(" bat="); ctl_putu(hv_ec_get_bat_pct());
        ctl_puts(" ac="); ctl_putu(hv_ec_get_ac_online());
        ctl_puts(" vbus=");
        ctl_puts(vst == HV_VBUS_ON ? "ON" : (vst == HV_VBUS_BLOCKED_EXT5V ? "PC5V" : "OFF"));
        ctl_puts(" mode="); ctl_puts(c.host_mode ? "HOST" : "DEV");
        ctl_puts(" dual="); ctl_putu(c.dual_acm);
        ctl_puts(" cfg="); ctl_putu(c.configured);
        ctl_puts(" spd="); ctl_puts(c.speed == DEV_SPEED_HS ? "HS" : "FS");
        ctl_puts(" irq="); ctl_putu(c.irq_cnt);
        ctl_puts(" sup="); ctl_putu(c.ep0_setup_cnt);
        ctl_puts(" rst="); ctl_putu(c.reset_cnt);
        ctl_puts(" dtr0="); ctl_putu(c.dtr_rts[0]);
        ctl_puts(" dtr1="); ctl_putu(c.dtr_rts[1]);
        ctl_puts(" h2g="); ctl_putu(c.h2g_rx_bytes);
        ctl_puts(" drop="); ctl_putu(c.h2g_drop_bytes);
        ctl_puts(" g2h="); ctl_putu(c.g2h_tx_bytes);
        ctl_puts(" vcfg="); ctl_putu(vcfg);
        ctl_puts(" vdtr="); ctl_putu(vdtr);
        ctl_puts(" vrx="); ctl_putu(vrx);
        ctl_puts(" vtx="); ctl_putu(vtx);
        ctl_puts(" wifi_rc="); ctl_puti(wrc);
        ctl_puts(" wifi_tried="); ctl_putu(tried);
        ctl_puts(" bt_rc="); ctl_puti(brc);
        ctl_puts(" adie="); ctl_puthex(adie);
        ctl_puts("\r\n");
    } else if (str_eq(cmd, "vbus")) {
        int vst = hv_vbus_get_state();
        ctl_puts("vbus=");
        ctl_puts(vst == HV_VBUS_ON ? "ON\r\n" : (vst == HV_VBUS_BLOCKED_EXT5V ? "BLOCKED_EXT5V\r\n" : "OFF\r\n"));
    } else if (str_eq(cmd, "vbus off")) {
        hv_vbus_off();
        ctl_puts("OK vbus=OFF\r\n");
    } else if (str_eq(cmd, "reboot")) {
        ctl_puts("OK rebooting\r\n");
        c.pending_action = 1U;
        c.action_deadline = hv_cntpct() + 50000ULL * 13ULL; /* 50 ms to flush TX */
    } else if (str_eq(cmd, "poweroff")) {
        ctl_puts("OK powering off\r\n");
        c.pending_action = 2U;
        c.action_deadline = hv_cntpct() + 50000ULL * 13ULL;
    } else {
        ctl_puts("ERR unknown cmd (try help)\r\n");
    }
}

/* ------------------------------------------------------------------ PHY & clocks */
static void u2_phy_init(int host)
{
    clr32(U2_COM + 0x68U, (1U << 26) | (1U << 18));
    clr32(U2_COM + 0x68U, (1U << 23) | (1U << 21) | (1U << 20) | (1U << 19) | (1U << 17) |
                          (0xFU << 10) | (1U << 7) | (1U << 6) | (3U << 4) | (1U << 2));
    clr32(U2_COM + 0x6CU, 1U << 16);            /* UART_EN off */
    set32(U2_COM + 0x00U, 1U << 5);             /* internal R on */
    clr32(U2_COM + 0x14U, 1U << 11);            /* HS_100U_U3_EN off */
    clr32(U2_COM + 0x20U, (1U << 9) | (1U << 8)); /* DP/DM are USB, not GPIO */
    wr32(U2_COM + 0x18U, (rd32(U2_COM + 0x18U) & ~((1U << 23) | 0xFU)) | 2U | (1U << 20));
    if (host) {
        wr32(U2_COM + 0x6CU, (rd32(U2_COM + 0x6CU) & ~((1U << 4) | (1U << 1))) |
                             (1U << 9) | (1U << 5) | (1U << 2));
    } else {
        wr32(U2_COM + 0x6CU, (rd32(U2_COM + 0x6CU) & ~(1U << 4)) |
                             (1U << 9) | (1U << 5) | (1U << 2) | (1U << 1));
    }
    udelay(800U);

    /* HS slew rate calibration against 26 MHz reference */
    set32(U2_COM + 0x14U, 1U << 15);
    udelay(1U);
    set32(U2_FM + 0x10U, 1U << 8);
    wr32(U2_FM + 0x00U, (rd32(U2_FM + 0x00U) & ~((3U << 26) | 0xFFFFFFU)) | 1024U);
    set32(U2_FM + 0x00U, 1U << 24);
    poll32(U2_FM + 0x10U, 1U << 0, 1U << 0, 200U);
    uint32_t fm = rd32(U2_FM + 0x0CU);
    clr32(U2_FM + 0x00U, 1U << 24);
    clr32(U2_FM + 0x10U, 1U << 8);
    uint32_t cal = fm ? (((26U * 28U * 1024U) / fm) + 500U) / 1000U : 4U;
    wr32(U2_COM + 0x14U, (rd32(U2_COM + 0x14U) & ~((7U << 12) | (1U << 15))) | ((cal & 7U) << 12));
}

static void ssusb_clocks_on(void)
{
    /* VUSB33 3.0 V analog supply (lock-safe via hv_pwrap_update) */
    hv_pwrap_update(MT6357_VUSB33_ANA, 0x0700U, 0x0300U);
    hv_pwrap_update(MT6357_VUSB33_CON0, 0x0001U, 0x0001U);
    udelay(300U);

    set32(APM_UNIV_USB_EN, 3U);
    wr32(TOP_CFG6_CLR, 0x00838300U);
    wr32(TOP_CFG6_SET, 0x00030300U);
    wr32(TOP_CLK_UPDATE, (1U << 26) | (1U << 25));
    set32(TOP_CG1, (1U << 23) | (1U << 22) | (1U << 8));
    wr32(IFR_CG0_CLR, 1U << 8);
    wr32(IFR_CG4_CLR, (1U << 11) | (1U << 10) | (1U << 9));
    udelay(10U);
}

static void ssusb_wait_clocks(int need_xhci)
{
    uint32_t want1 = (1U << 10) | (1U << 8) | (1U << 0); /* SYS125 | REF | SYSPLL */
    if (need_xhci) want1 |= (1U << 11);                  /* XHCI_RST_B */
    if (c.is_u3_ip) want1 |= (1U << 16);                 /* U3_MAC_RST_B */
    poll32(MTU3_IPPC + IP_PW_STS1, want1, want1, 20000U);
    poll32(MTU3_IPPC + IP_PW_STS2, 1U, 1U, 10000U);
}

/* ------------------------------------------------------------------ EP0 FIFO helpers */
static void ep0_write_fifo(const uint8_t *src, uint32_t len)
{
    uint32_t i = 0;
    while (i + 4U <= len) {
        uint32_t w = (uint32_t)src[i] |
                     ((uint32_t)src[i + 1U] << 8) |
                     ((uint32_t)src[i + 2U] << 16) |
                     ((uint32_t)src[i + 3U] << 24);
        mwr(U3D_FIFO0, w);
        i += 4U;
    }
    if (i + 2U <= len) {
        uint16_t h = (uint16_t)((uint16_t)src[i] | ((uint16_t)src[i + 1U] << 8));
        wr16(MTU3_MAC + U3D_FIFO0, h);
        i += 2U;
    }
    if (i < len) {
        wr8(MTU3_MAC + U3D_FIFO0, src[i]);
    }
}

static void ep0_read_fifo(uint8_t *dst, uint32_t len)
{
    uint32_t i = 0;
    while (i + 4U <= len) {
        uint32_t w = mrd(U3D_FIFO0);
        dst[i]      = (uint8_t)(w & 0xFFU);
        dst[i + 1U] = (uint8_t)((w >> 8) & 0xFFU);
        dst[i + 2U] = (uint8_t)((w >> 16) & 0xFFU);
        dst[i + 3U] = (uint8_t)((w >> 24) & 0xFFU);
        i += 4U;
    }
    if (i < len) {
        uint32_t w = mrd(U3D_FIFO0);
        for (uint32_t b = 0; i < len; ++i, ++b) {
            dst[i] = (uint8_t)((w >> (b * 8U)) & 0xFFU);
        }
    }
}

/* ------------------------------------------------------------------ QMU helpers */
static void ep_hw_reset(int is_in, uint32_t ep)
{
    uint32_t bit = ((is_in ? (1U << 16) : 1U) << ep);
    mset(U3D_EP_RST, bit);
    mclr(U3D_EP_RST, bit);
}

static void qmu_stop_ep(int is_in, uint32_t ep)
{
    uint32_t qcsr = is_in ? USB_QMU_TQCSR(ep) : USB_QMU_RQCSR(ep);
    if (mrd(qcsr) & QMU_Q_ACTIVE) {
        mwr(qcsr, QMU_Q_STOP);
        poll32(MTU3_MAC + qcsr, QMU_Q_ACTIVE, 0U, 1000U);
    }
}

static void qmu_resume_ep(int is_in, uint32_t ep)
{
    uint32_t qcsr = is_in ? USB_QMU_TQCSR(ep) : USB_QMU_RQCSR(ep);
    hv_dsb();
    mwr(qcsr, QMU_Q_RESUME);
    if (!(mrd(qcsr) & QMU_Q_ACTIVE)) {
        mwr(qcsr, QMU_Q_RESUME);
    }
}

static void rx_arm_slot(uint32_t idx, uint32_t slot)
{
    struct mtu3_gpd *g = &rx_gpd[idx][slot].g;
    uint32_t next = (slot + 1U) % RX_SLOTS;
    g->flag = 0U;
    g->chksum = 0U;
    g->data_buf_len = (uint16_t)((c.maxp >= 512U) ? RX_BUFSZ : 512U);
    g->next_gpd = (uint32_t)(uintptr_t)&rx_gpd[idx][next].g;
    g->buffer = (uint32_t)(uintptr_t)rx_buf[idx][slot];
    g->buf_len = 0U;
    g->ext_len = 0U;
    g->ext_flag = 0U;
    hv_clean_inv((uint64_t)(uintptr_t)rx_buf[idx][slot], RX_BUFSZ);
    g->flag = GPD_IOC | GPD_HWO;
    hv_clean_inv((uint64_t)(uintptr_t)g, sizeof *g);
}

static void tx_submit_buf(uint32_t idx, uint32_t len, int send_zlp)
{
    uint32_t ep = idx + 1U;
    uint32_t slot = c.tx_slot[idx];
    uint32_t next = slot ^ 1U;
    struct mtu3_gpd *g = &tx_gpd[idx][slot].g;
    struct mtu3_gpd *gn = &tx_gpd[idx][next].g;

    /* Next slot must remain HWO=0 sentinel so HW stops cleanly after this GPD. */
    gn->flag = 0U;
    gn->next_gpd = 0U;
    hv_clean_inv((uint64_t)(uintptr_t)gn, sizeof *gn);

    hv_clean_inv((uint64_t)(uintptr_t)tx_buf[idx], len);

    g->flag = 0U;
    g->chksum = 0U;
    g->data_buf_len = 0U;
    g->next_gpd = (uint32_t)(uintptr_t)gn;
    g->buffer = (uint32_t)(uintptr_t)tx_buf[idx];
    g->buf_len = (uint16_t)len;
    g->ext_len = 0U;
    g->ext_flag = send_zlp ? (uint8_t)GPD_EXT_ZLP : 0U;
    g->flag = GPD_IOC | GPD_HWO;
    hv_clean_inv((uint64_t)(uintptr_t)g, sizeof *g);

    c.tx_busy[idx] = 1U;
    c.tx_len[idx] = len;
    c.tx_slot[idx] = next;
    qmu_resume_ep(1, ep);
}

static void cfg_ep_hw(int is_in, uint32_t ep, uint32_t type, uint32_t maxp,
                      uint32_t interval, uint32_t fifo_addr, uint32_t seg_sz, uint32_t slot)
{
    uint32_t sgsz = ilog2_u32(seg_sz);
    if (is_in) {
        uint32_t csr0 = (maxp & 0x7FFU) | TX_DMAREQEN;
        uint32_t csr1 = (slot << 8) | ((type & 3U) << 4);
        uint32_t csr2 = ((interval & 0xFFU) << 24) | ((sgsz & 0xFU) << 16) | ((fifo_addr >> 4) & 0x1FFFU);
        mwr(MU3D_EP_TXCR0(ep), csr0);
        mwr(MU3D_EP_TXCR1(ep), csr1);
        mwr(MU3D_EP_TXCR2(ep), csr2);
        mwr(U3D_QIESR0, QMU_TX_DONE_INT(ep));
    } else {
        uint32_t csr0 = (maxp & 0x7FFU) | RX_DMAREQEN;
        uint32_t csr1 = (slot << 8) | ((type & 3U) << 4);
        uint32_t csr2 = ((interval & 0xFFU) << 24) | ((sgsz & 0xFU) << 16) | ((fifo_addr >> 4) & 0x1FFFU);
        mwr(MU3D_EP_RXCR0(ep), csr0);
        mwr(MU3D_EP_RXCR1(ep), csr1);
        mwr(MU3D_EP_RXCR2(ep), csr2);
        mwr(U3D_QIESR0, QMU_RX_DONE_INT(ep));
    }
}

static void deconfig_data_eps(void)
{
    uint32_t max_ep = c.dual_acm ? 2U : 1U;
    for (uint32_t ep = 1U; ep <= max_ep; ++ep) {
        qmu_stop_ep(1, ep);
        qmu_stop_ep(0, ep);
        mwr(MU3D_EP_TXCR0(ep), 0U);
        mwr(MU3D_EP_TXCR1(ep), 0U);
        mwr(MU3D_EP_TXCR2(ep), 0U);
        mwr(MU3D_EP_RXCR0(ep), 0U);
        mwr(MU3D_EP_RXCR1(ep), 0U);
        mwr(MU3D_EP_RXCR2(ep), 0U);
        mwr(U3D_QIECR0, QMU_TX_DONE_INT(ep) | QMU_RX_DONE_INT(ep));
        ep_hw_reset(1, ep);
        ep_hw_reset(0, ep);
        c.tx_busy[ep - 1U] = 0U;
        c.tx_len[ep - 1U] = 0U;
        c.tx_slot[ep - 1U] = 0U;
        c.rx_deq[ep - 1U] = 0U;
        c.rx_enq[ep - 1U] = 0U;
    }
    uint32_t max_int = c.dual_acm ? 4U : 3U;
    for (uint32_t ep = 3U; ep <= max_int; ++ep) {
        mwr(MU3D_EP_TXCR0(ep), 0U);
        mwr(MU3D_EP_TXCR1(ep), 0U);
        mwr(MU3D_EP_TXCR2(ep), 0U);
        ep_hw_reset(1, ep);
    }
    for (uint32_t i = 0; i < 5U; ++i) c.ep_in_halt[i] = 0U;
    for (uint32_t i = 0; i < 3U; ++i) c.ep_out_halt[i] = 0U;
    c.configured = 0U;
}

static void config_data_eps(void)
{
    deconfig_data_eps();

    uint32_t tx_sz = mrd(U3D_CAP_EPNTXFFSZ);
    uint32_t rx_sz = mrd(U3D_CAP_EPNRXFFSZ);
    uint32_t tx_base, tx_lim, rx_base, rx_lim;
    if (c.is_u3_ip) {
        tx_base = 0U;
        tx_lim = tx_sz;
        rx_base = 0U;
        rx_lim = rx_sz;
    } else {
        tx_base = 64U;
        tx_lim = (tx_sz / 2U) & ~63U;
        rx_base = tx_base + tx_lim;
        rx_lim = tx_lim;
    }

    uint32_t n_bulk = c.dual_acm ? 2U : 1U;
    /* Reserve 64B per interrupt IN EP (EP3, EP4). Use double-buffering on bulk EPs if FIFO allows. */
    uint32_t int_reserve = c.dual_acm ? 128U : 64U;
    uint32_t tx_slot_cfg = (tx_lim >= int_reserve + n_bulk * 1024U) ? 1U : 0U;
    uint32_t rx_slot_cfg = (rx_lim >= n_bulk * 1024U) ? 1U : 0U;

    uint32_t tx_ptr = tx_base;
    uint32_t rx_ptr = rx_base;

    for (uint32_t i = 0; i < n_bulk; ++i) {
        uint32_t ep = i + 1U;
        cfg_ep_hw(1, ep, EP_TYPE_BULK, c.maxp, 0U, tx_ptr, 512U, tx_slot_cfg);
        tx_ptr += 512U * (tx_slot_cfg + 1U);
        cfg_ep_hw(0, ep, EP_TYPE_BULK, c.maxp, 0U, rx_ptr, 512U, rx_slot_cfg);
        rx_ptr += 512U * (rx_slot_cfg + 1U);

        /* Prepare TX ring sentinel (inactive until data arrives) */
        for (uint32_t s = 0; s < 2U; ++s) {
            tx_gpd[i][s].g = (struct mtu3_gpd){ 0 };
            hv_clean_inv((uint64_t)(uintptr_t)&tx_gpd[i][s].g, sizeof(struct mtu3_gpd));
        }
        c.tx_slot[i] = 0U;
        c.tx_busy[i] = 0U;
        mwr(USB_QMU_TQSAR(ep), (uint32_t)(uintptr_t)&tx_gpd[i][0].g);
        mwr(USB_QMU_TQHIAR(ep), 0U);
        mset(U3D_QCR1, QMU_TX_ZLP(ep));
        mwr(U3D_TQERRIESR0, QMU_TX_ERR(ep));
        if (!(mrd(USB_QMU_TQCSR(ep)) & QMU_Q_ACTIVE)) {
            mwr(USB_QMU_TQCSR(ep), QMU_Q_START);
        }

        /* Prepare RX ring: arm RX_SLOTS-1 slots; last slot is HWO=0 sentinel. */
        for (uint32_t s = 0; s < RX_SLOTS; ++s) {
            rx_gpd[i][s].g = (struct mtu3_gpd){ 0 };
            hv_clean_inv((uint64_t)(uintptr_t)&rx_gpd[i][s].g, sizeof(struct mtu3_gpd));
        }
        for (uint32_t s = 0; s < RX_SLOTS - 1U; ++s) {
            rx_arm_slot(i, s);
        }
        c.rx_deq[i] = 0U;
        c.rx_enq[i] = RX_SLOTS - 1U;
        mwr(USB_QMU_RQSAR(ep), (uint32_t)(uintptr_t)&rx_gpd[i][0].g);
        mwr(USB_QMU_RQHIAR(ep), 0U);
        mclr(U3D_QCR3, QMU_RX_ZLP(ep));
        mset(U3D_QCR3, QMU_RX_COZ(ep));
        mwr(U3D_RQERRIESR0, QMU_RX_ERR(ep));
        mwr(U3D_RQERRIESR1, QMU_RX_ZLP_ERR(ep));
        if (!(mrd(USB_QMU_RQCSR(ep)) & QMU_Q_ACTIVE)) {
            mwr(USB_QMU_RQCSR(ep), QMU_Q_START);
        }
    }

    /* Notification Interrupt IN EPs (EP3, EP4): idle, no QMU traffic required */
    uint32_t n_int = c.dual_acm ? 2U : 1U;
    for (uint32_t i = 0; i < n_int; ++i) {
        uint32_t ep = 3U + i;
        cfg_ep_hw(1, ep, EP_TYPE_INT, 16U, (c.speed == DEV_SPEED_HS) ? 9U : 10U, tx_ptr, 64U, 0U);
        tx_ptr += 64U;
    }

    c.configured = 1U;
}

/* ------------------------------------------------------------------ EP0 protocol */
static void patch_cfg_desc(void)
{
    if (c.dual_acm) {
        copy_bytes(cfg_buf, cfg_dual_tmpl, CFG_DUAL_LEN);
        cfg_buf[65]  = LO(c.maxp); cfg_buf[66]  = HI(c.maxp);
        cfg_buf[72]  = LO(c.maxp); cfg_buf[73]  = HI(c.maxp);
        cfg_buf[131] = LO(c.maxp); cfg_buf[132] = HI(c.maxp);
        cfg_buf[138] = LO(c.maxp); cfg_buf[139] = HI(c.maxp);
    } else {
        copy_bytes(cfg_buf, cfg_single_tmpl, CFG_SINGLE_LEN);
        cfg_buf[57] = LO(c.maxp); cfg_buf[58] = HI(c.maxp);
        cfg_buf[64] = LO(c.maxp); cfg_buf[65] = HI(c.maxp);
    }
}

static void ep0_stall(uint32_t extra_bits)
{
    uint32_t csr = mrd(U3D_EP0CSR) & EP0_W1C_BITS;
    mwr(U3D_EP0CSR, csr | EP0_SENDSTALL | extra_bits);
    c.ep0_state = EP0_SETUP;
}

static void ep0_send_chunk(void)
{
    uint32_t n = c.ep0_tx_left < 64U ? c.ep0_tx_left : 64U;
    if (n) {
        ep0_write_fifo(c.ep0_tx_ptr, n);
        c.ep0_tx_ptr += n;
        c.ep0_tx_left -= n;
    }
    if (n < 64U || (c.ep0_tx_left == 0U && !c.ep0_tx_zlp)) {
        c.ep0_state = EP0_TX_END;
    } else {
        c.ep0_state = EP0_TX;
    }
    if (n == 64U && c.ep0_tx_left == 0U && c.ep0_tx_zlp) {
        c.ep0_tx_zlp = 0U;
    }
    uint32_t csr = mrd(U3D_EP0CSR) & EP0_W1C_BITS;
    mwr(U3D_EP0CSR, csr | EP0_TXPKTRDY);
}

static void ep0_handle_setup(void)
{
    uint8_t q[8];
    c.ep0_setup_cnt++;
    ep0_read_fifo(q, 8U);

    uint32_t rt  = q[0];
    uint32_t rq  = q[1];
    uint32_t val = (uint32_t)q[2] | ((uint32_t)q[3] << 8);
    uint32_t idx = (uint32_t)q[4] | ((uint32_t)q[5] << 8);
    uint32_t len = (uint32_t)q[6] | ((uint32_t)q[7] << 8);
    uint32_t key = (rt << 8) | rq;
    uint32_t csr = mrd(U3D_EP0CSR) & EP0_W1C_BITS;

    if (len == 0U) {
        int ok = 1;
        switch (key) {
        case 0x0005U: /* SET_ADDRESS */
            mwr(U3D_DEVICE_CONF, (mrd(U3D_DEVICE_CONF) & ~DEV_ADDR_MSK) | ((val & 0x7FU) << 24));
            break;
        case 0x0009U: /* SET_CONFIGURATION */
            if (val == 0U) {
                deconfig_data_eps();
                c.dtr_rts[0] = c.dtr_rts[1] = 0U;
            } else if (val == 1U) {
                config_data_eps();
            } else {
                ok = 0;
            }
            break;
        case 0x0001U: case 0x0003U: /* CLEAR/SET_FEATURE dev */
        case 0x0101U: case 0x0103U: /* CLEAR/SET_FEATURE iface */
            break;
        case 0x0201U: case 0x0203U: { /* CLEAR/SET_FEATURE ep halt */
            uint32_t ep = idx & 0xFU;
            uint32_t is_in = (idx & 0x80U) ? 1U : 0U;
            int set = (rq == 3U);
            if (val != 0U || ep == 0U || (is_in && ep >= 5U) || (!is_in && ep >= 3U)) {
                ok = 0;
                break;
            }
            if (is_in) {
                uint32_t ecsr = mrd(MU3D_EP_TXCR0(ep)) & TX_W1C_BITS;
                ecsr = set ? (ecsr | TX_SENDSTALL) : ((ecsr & ~TX_SENDSTALL) | TX_SENTSTALL);
                mwr(MU3D_EP_TXCR0(ep), ecsr);
                c.ep_in_halt[ep] = set ? 1U : 0U;
            } else {
                uint32_t ecsr = mrd(MU3D_EP_RXCR0(ep)) & RX_W1C_BITS;
                ecsr = set ? (ecsr | RX_SENDSTALL) : ((ecsr & ~RX_SENDSTALL) | RX_SENTSTALL);
                mwr(MU3D_EP_RXCR0(ep), ecsr);
                c.ep_out_halt[ep] = set ? 1U : 0U;
            }
            if (!set) ep_hw_reset((int)is_in, ep);
            break;
        }
        case 0x2122U: /* CDC SET_CONTROL_LINE_STATE */
            if (idx == 0U)      c.dtr_rts[0] = (uint8_t)(val & 3U);
            else if (idx == 2U && c.dual_acm) c.dtr_rts[1] = (uint8_t)(val & 3U);
            else ok = 0;
            break;
        case 0x2123U: /* CDC SEND_BREAK */
            break;
        default:
            ok = 0;
            break;
        }
        if (ok) {
            mwr(U3D_EP0CSR, csr | EP0_SETUPPKTRDY | EP0_DATAEND);
            c.ep0_state = EP0_SETUP;
        } else {
            ep0_stall(EP0_SETUPPKTRDY);
        }
        return;
    }

    if (rt & 0x80U) {
        /* IN data stage */
        const uint8_t *src = c.ep0_small;
        uint32_t n = 0U;
        int ok = 1;
        for (uint32_t i = 0; i < sizeof c.ep0_small; ++i) c.ep0_small[i] = 0U;
        switch (key) {
        case 0x8006U: /* GET_DESCRIPTOR */
            switch (val) {
            case 0x0100U:
                src = c.dual_acm ? dev_desc_dual : dev_desc_single;
                n = 18U;
                break;
            case 0x0200U:
                patch_cfg_desc();
                src = cfg_buf;
                n = c.dual_acm ? CFG_DUAL_LEN : CFG_SINGLE_LEN;
                break;
            case 0x0600U:
                src = c.dual_acm ? dev_qual_dual : dev_qual_single;
                n = 10U;
                break;
            case 0x0300U: src = str0; n = sizeof str0; break;
            case 0x0301U: src = str1; n = sizeof str1; break;
            case 0x0302U: src = str2; n = sizeof str2; break;
            case 0x0303U: src = str3; n = sizeof str3; break;
            case 0x0304U: src = str4; n = sizeof str4; break;
            case 0x0305U: src = str5; n = sizeof str5; break;
            default: ok = 0; break;
            }
            break;
        case 0x8000U: c.ep0_small[0] = 1U; n = 2U; break; /* self powered */
        case 0x8100U: n = 2U; break;
        case 0x8200U: {
            uint32_t ep = idx & 0xFU;
            uint32_t is_in = (idx & 0x80U) ? 1U : 0U;
            if ((is_in && ep < 5U) && c.ep_in_halt[ep]) c.ep0_small[0] = 1U;
            if ((!is_in && ep < 3U) && c.ep_out_halt[ep]) c.ep0_small[0] = 1U;
            n = 2U;
            break;
        }
        case 0x8008U: c.ep0_small[0] = (uint8_t)c.configured; n = 1U; break;
        case 0x810AU: c.ep0_small[0] = 0U; n = 1U; break;
        case 0xA121U: /* CDC GET_LINE_CODING */
            if (idx == 0U || (idx == 2U && c.dual_acm)) {
                uint32_t ai = (idx == 2U) ? 1U : 0U;
                copy_bytes(c.ep0_small, c.line_coding[ai], 7U);
                n = 7U;
            } else {
                ok = 0;
            }
            break;
        default:
            ok = 0;
            break;
        }
        if (!ok) {
            mwr(U3D_EP0CSR, csr | EP0_SETUPPKTRDY | EP0_SENDSTALL);
            c.ep0_state = EP0_SETUP;
            return;
        }
        mwr(U3D_EP0CSR, csr | EP0_SETUPPKTRDY | EP0_DPHTX);
        c.ep0_tx_ptr = src;
        c.ep0_tx_left = (n < len) ? n : len;
        c.ep0_tx_zlp = (c.ep0_tx_left < len && c.ep0_tx_left > 0U && (c.ep0_tx_left % 64U) == 0U);
        ep0_send_chunk();
        return;
    }

    /* OUT data stage */
    if (key == 0x2120U && (idx == 0U || (idx == 2U && c.dual_acm)) && len <= sizeof c.ep0_rx_buf) {
        mwr(U3D_EP0CSR, (csr | EP0_SETUPPKTRDY) & ~EP0_DPHTX);
        c.ep0_rx_op = (idx == 2U) ? 2U : 1U;
        c.ep0_rx_expect = len;
        c.ep0_rx_got = 0U;
        c.ep0_state = EP0_RX;
        return;
    }
    mwr(U3D_EP0CSR, (csr | EP0_SETUPPKTRDY) | EP0_SENDSTALL);
    c.ep0_state = EP0_SETUP;
}

static int ep0_service(void)
{
    uint32_t st = mrd(U3D_EPISR) & mrd(U3D_EPIER);
    if (st) mwr(U3D_EPISR, st);
    if (!(st & (EP0_ISR | SETUPEND_ISR)))
        return 0;

    if (st & SETUPEND_ISR)
        c.ep0_state = EP0_SETUP;

    uint32_t csr = mrd(U3D_EP0CSR);
    if (csr & EP0_SENTSTALL) {
        mwr(U3D_EP0CSR, ((csr & EP0_W1C_BITS) & ~EP0_SENDSTALL) | EP0_SENTSTALL);
        c.ep0_state = EP0_SETUP;
        csr = mrd(U3D_EP0CSR);
    }

    switch (c.ep0_state) {
    case EP0_TX:
        /* IRQ on TXPKTRDY cleared -> push next chunk */
        if ((csr & EP0_FIFOFULL) == 0U) {
            ep0_send_chunk();
        }
        break;
    case EP0_RX:
        if (csr & EP0_RXPKTRDY) {
            uint32_t cnt = mrd(U3D_RXCOUNT0);
            uint32_t rem = c.ep0_rx_expect - c.ep0_rx_got;
            uint32_t rd_n = (cnt < rem) ? cnt : rem;
            if (rd_n) ep0_read_fifo(&c.ep0_rx_buf[c.ep0_rx_got], rd_n);
            /* Drain any excess bytes safely */
            for (uint32_t k = rd_n; k < cnt; ++k) (void)*(volatile uint8_t *)(MTU3_MAC + U3D_FIFO0);
            c.ep0_rx_got += rd_n;
            uint32_t wr_csr = (csr & EP0_W1C_BITS) | EP0_RXPKTRDY;
            if (cnt < 64U || c.ep0_rx_got >= c.ep0_rx_expect) {
                if ((c.ep0_rx_op == 1U || c.ep0_rx_op == 2U) && c.ep0_rx_got >= 7U) {
                    copy_bytes(c.line_coding[c.ep0_rx_op - 1U], c.ep0_rx_buf, 7U);
                }
                c.ep0_rx_op = 0U;
                c.ep0_state = EP0_SETUP;
                wr_csr |= EP0_DATAEND;
            }
            mwr(U3D_EP0CSR, wr_csr);
        }
        break;
    case EP0_TX_END:
        /* IRQ on final IN packet ACKed -> complete status stage with DATAEND */
        mwr(U3D_EP0CSR, (csr & EP0_W1C_BITS) | EP0_DATAEND);
        c.ep0_state = EP0_SETUP;
        break;
    case EP0_SETUP:
        if (csr & EP0_SETUPPKTRDY) {
            uint32_t cnt = mrd(U3D_RXCOUNT0);
            if (cnt == 8U) {
                ep0_handle_setup();
            } else {
                ep0_stall(EP0_SETUPPKTRDY);
            }
        }
        break;
    default:
        ep0_stall(0U);
        break;
    }
    return 1;
}

static uint32_t h2g_space(void)
{
    hv_lock(&ring_lock);
    uint32_t v = ring_space_l(&h2g_ring);
    hv_unlock(&ring_lock);
    return v;
}

static void rx_refill_locked(uint32_t idx)
{
    uint32_t ep = idx + 1U;
    int armed_any = 0;

    for (;;) {
        uint32_t next_enq = (c.rx_enq[idx] + 1U) % RX_SLOTS;
        if (next_enq == c.rx_deq[idx]) break; /* ring full (keep 1 sentinel slot) */
        if (idx == 0U && h2g_space() < RX_BUFSZ) break;

        /* Ensure next_enq is a clean HWO=0 sentinel before arming current rx_enq */
        struct mtu3_gpd *sn = &rx_gpd[idx][next_enq].g;
        sn->flag = 0U;
        sn->next_gpd = 0U;
        hv_clean_inv((uint64_t)(uintptr_t)sn, sizeof *sn);

        rx_arm_slot(idx, c.rx_enq[idx]);
        c.rx_enq[idx] = next_enq;
        armed_any = 1;
    }
    if (armed_any) {
        qmu_resume_ep(0, ep);
    }
}

/* ------------------------------------------------------------------ QMU data pump */
static int qmu_pump_rx(uint32_t idx)
{
    int moved = 0;
    uint32_t ep = idx + 1U;

    for (uint32_t n = 0; n < RX_SLOTS; ++n) {
        uint32_t slot = c.rx_deq[idx];
        if (slot == c.rx_enq[idx]) break; /* nothing armed */
        uint32_t cpr = mrd(USB_QMU_RQCPR(ep));
        struct mtu3_gpd *g = &rx_gpd[idx][slot].g;
        if ((uint32_t)(uintptr_t)g == cpr) break;
        hv_clean_inv((uint64_t)(uintptr_t)g, sizeof *g);
        if (g->flag & GPD_HWO) break;

        uint32_t len = (g->flag & GPD_BPS) ? 0U : (uint32_t)g->buf_len;
        if (len > RX_BUFSZ) len = RX_BUFSZ;

        if (idx == 0U && len > 0U) {
            /* Hardware backpressure: leave slot queued if h2g ring has insufficient room. */
            if (h2g_space() < len) break;
            hv_clean_inv((uint64_t)(uintptr_t)rx_buf[0][slot], len);
            hv_lock(&ring_lock);
            uint32_t w = ring_write_l(&h2g_ring, rx_buf[0][slot], len);
            hv_unlock(&ring_lock);
            c.h2g_rx_bytes += w;
            if (w < len) c.h2g_drop_bytes += (len - w);
            if (w) moved = 1;
        } else if (idx == 1U && len > 0U) {
            /* ACM1 EL2 control console */
            hv_clean_inv((uint64_t)(uintptr_t)rx_buf[1][slot], len);
            for (uint32_t i = 0; i < len; ++i) {
                char ch = (char)rx_buf[1][slot][i];
                if (ch == '\r' || ch == '\n') {
                    if (c.ctl_cmd_len) {
                        ctl_exec_cmd();
                        c.ctl_cmd_len = 0U;
                    }
                } else if (ch == '\b' || ch == 0x7F) {
                    if (c.ctl_cmd_len) --c.ctl_cmd_len;
                } else if (c.ctl_cmd_len < CTL_CMD_SZ - 1U) {
                    c.ctl_cmd[c.ctl_cmd_len++] = ch;
                }
            }
            if (len) moved = 1;
        }

        c.rx_deq[idx] = (slot + 1U) % RX_SLOTS;
    }

    rx_refill_locked(idx);
    return moved;
}

static void qmu_rearm_rx_if_space(void)
{
    if (!c.configured || c.host_mode) return;
    rx_refill_locked(0U);
}

static int qmu_pump_tx(uint32_t idx)
{
    int moved = 0;
    if (c.tx_busy[idx]) {
        uint32_t last = c.tx_slot[idx] ^ 1U;
        hv_clean_inv((uint64_t)(uintptr_t)&tx_gpd[idx][last].g, sizeof(struct mtu3_gpd));
        if (tx_gpd[idx][last].g.flag & GPD_HWO) return 0;
        c.tx_busy[idx] = 0U;
        if (idx == 0U) c.g2h_tx_bytes += c.tx_len[0];
        moved = 1;
    }

    if (idx == 0U) {
        hv_lock(&ring_lock);
        uint32_t av = ring_avail_l(&g2h_ring);
        if (av) {
            uint32_t n = av < TX_BUFSZ ? av : TX_BUFSZ;
            n = ring_read_l(&g2h_ring, tx_buf[0], n);
            int empty = (ring_avail_l(&g2h_ring) == 0U);
            hv_unlock(&ring_lock);
            int zlp = (empty && n > 0U && (n % c.maxp) == 0U);
            tx_submit_buf(0, n, zlp);
            moved = 1;
        } else {
            hv_unlock(&ring_lock);
        }
    } else {
        uint32_t n = 0U;
        while (c.ctl_tx_tail != c.ctl_tx_head && n < TX_BUFSZ) {
            tx_buf[1][n++] = c.ctl_tx[c.ctl_tx_tail];
            c.ctl_tx_tail = (c.ctl_tx_tail + 1U) & (CTL_TX_SZ - 1U);
        }
        if (n) {
            int zlp = (c.ctl_tx_tail == c.ctl_tx_head && (n % c.maxp) == 0U);
            tx_submit_buf(1, n, zlp);
            moved = 1;
        }
    }
    return moved;
}

/* ------------------------------------------------------------------ device enable / disable */
static void mtu3_ep0_setup(void)
{
    uint32_t csr = mrd(U3D_EP0CSR) & EP0_W1C_BITS;
    csr = (csr & ~0x3FFU) | 64U;
    mwr(U3D_EP0CSR, csr);
    mwr(U3D_EPIESR, EP0_ISR | SETUPEND_ISR);
}

static void mtu3_hw_regs_init(void)
{
    /* Disable & clear all interrupts before enabling LV1IESR + GIC SPI 16 */
    mwr(U3D_LV1IECR, ~0U);
    mwr(U3D_EPIECR, ~0U);
    mwr(U3D_QIECR0, ~0U);
    mwr(U3D_QIECR1, ~0U);
    mwr(U3D_EPISR, ~0U);
    mwr(U3D_COMMON_USB_INTR, ~0U);
    mwr(U3D_LTSSM_INTR, ~0U);
    mwr(U3D_DEV_LINK_INTR, ~0U);
    mwr(U3D_QISAR0, ~0U);
    mwr(U3D_TQERRIR0, ~0U);
    mwr(U3D_RQERRIR0, ~0U);
    mwr(U3D_RQERRIR1, ~0U);

    if (c.is_u3_ip) {
        mclr(U3D_LINK_POWER_CTRL, 3U);
        mset(U3D_LINK_POWER_CTRL, (1U << 9) | (1U << 8));
        mclr(U3D_LTSSM_CTRL, 1U << 2);
        mset(U3D_USB2_TEST_MODE, 1U << 10);
        mset(U3D_U3U2_SWITCH_CTRL, 1U << 0);
        mclr(U3D_USB3_CONFIG, 1U);
    }

    mclr(U3D_LINK_RESET_INFO, 0xFU << 16);
    mwr(U3D_DEVICE_CONF, 0U);
    mset(U3D_POWER_MGMT, LPM_HRWE | HS_ENABLE);
    mclr(U3D_MISC_CTRL, 3U);    /* HW VBUS detect (matches Linux onyx DTS) */
    mwr(U3D_QCR0, 0U);          /* Disable QMU checksum verification */
    mwr(U3D_QFCR, 0U);          /* Keep legacy 16-bit GPD layout matching struct mtu3_gpd */

    /* Force IDDIG = B-device */
    iset(IP_U2_CTRL(0), U2_PORT_FORCE_IDDIG | U2_PORT_RG_IDDIG);

    /* Configure EP0 max packet = 64 and enable EP0 / SETUPEND interrupts */
    mtu3_ep0_setup();

    /* Enable interrupts (exact Linux mtu3_intr_enable bits; NEVER enable EMPTY_INT!) */
    mwr(U3D_COMMON_USB_INTR_EN, U2_SUSPEND_INTR | U2_RESUME_INTR | U2_RESET_INTR);
    mwr(U3D_DEV_LINK_INTR_EN, 1U);
    mwr(U3D_QIESR1, 0x00160006U); /* TXQ_CSERR|TXQ_LENERR|RXQ_CSERR|RXQ_LENERR|RXQ_ZLPERR */
    mwr(U3D_LV1IESR, LV1_BMU | LV1_QMU | LV1_MAC2 | LV1_EP_CTRL);

    /* Pull up D+ */
    mset(U3D_POWER_MGMT, SOFT_CONN | SUSPENDM_ENABLE);
}

static void mtu3_enter_device_locked(int full_reset)
{
    if (full_reset) {
        iset(IP_PW_CTRL0, 1U);
        udelay(1U);
        iclr(IP_PW_CTRL0, 1U);
    }
    /* Always pulse device SW reset (matches Linux mtu3_hw_init) */
    iset(IP_DEV_RST_CTRL, 1U);
    udelay(1U);
    iclr(IP_DEV_RST_CTRL, 1U);

    uint32_t xcap = ird(IP_XHCI_CAP);
    uint32_t num_u2 = (xcap >> 8) & 0xFFU;
    if (num_u2 > 5U) num_u2 = 2U;

    /* Keep host IP powered so Windows USBXHCI.SYS on 0x11200000 never bus-hangs!
     * u2port0 belongs to MTU3 device mode; any secondary u2port1+ stays host-selected. */
    iclr(IP_PW_CTRL1, 1U);
    for (uint32_t i = 1U; i < num_u2; ++i) {
        uint32_t v = ird(IP_U2_CTRL(i));
        v = (v & ~(U2_PORT_PDN | U2_PORT_DIS)) | U2_PORT_HOST_SEL;
        iwr(IP_U2_CTRL(i), v);
    }

    /* Power on device IP and switch u2port0 cleanly to Device mode */
    iclr(IP_PW_CTRL2, 1U);
    if (c.is_u3_ip) {
        iclr(IP_U3_CTRL0, (1U << 2) | (1U << 1) | (1U << 0));
    }
    iset(IP_U2_CTRL(0), U2_PORT_PDN | U2_PORT_DIS);
    uint32_t u2 = ird(IP_U2_CTRL(0));
    u2 &= ~(U2_PORT_PDN | U2_PORT_DIS | U2_PORT_HOST_SEL);
    u2 |= U2_PORT_OTG_SEL | U2_PORT_FORCE_IDDIG | U2_PORT_RG_IDDIG;
    iwr(IP_U2_CTRL(0), u2);

    ssusb_wait_clocks(1);

    uint32_t epinfo = mrd(U3D_CAP_EPINFO);
    uint32_t tx_eps = epinfo & 0x1FU;
    uint32_t rx_eps = (epinfo >> 8) & 0x1FU;
    c.dual_acm = (tx_eps >= 4U && rx_eps >= 2U) ? 1U : 0U;
    c.speed = DEV_SPEED_HS;
    c.maxp = 512U;
    c.configured = 0U;
    c.ep0_state = EP0_SETUP;
    c.dtr_rts[0] = c.dtr_rts[1] = 0U;
    c.host_mode = 0U;

    mtu3_hw_regs_init();
}

static void mtu3_enter_host_locked(void)
{
    /* Disconnect D+ and shut down device side cleanly */
    deconfig_data_eps();
    mclr(U3D_POWER_MGMT, SOFT_CONN | SUSPENDM_ENABLE);
    mwr(U3D_LV1IECR, ~0U);
    mwr(U3D_EPIECR, ~0U);
    iset(IP_PW_CTRL2, 1U);

    /* Switch PHY + u2port0 to Host mode (matching OnyxUsbHostDxe.c) */
    u2_phy_init(1);
    uint32_t xcap = ird(IP_XHCI_CAP);
    uint32_t num_u2 = (xcap >> 8) & 0xFFU;
    if (num_u2 == 0U || num_u2 > 5U) num_u2 = 2U;

    iclr(IP_PW_CTRL1, 1U);
    iset(IP_U2_CTRL(0), U2_PORT_PDN | U2_PORT_DIS);
    for (uint32_t i = 0U; i < num_u2; ++i) {
        uint32_t v = ird(IP_U2_CTRL(i));
        v = (v & ~(U2_PORT_PDN | U2_PORT_DIS)) | U2_PORT_HOST_SEL;
        if (i == 0U) v = (v & ~U2_PORT_RG_IDDIG) | U2_PORT_FORCE_IDDIG;
        iwr(IP_U2_CTRL(i), v);
    }
    ssusb_wait_clocks(1);
    c.configured = 0U;
    c.dtr_rts[0] = c.dtr_rts[1] = 0U;
    c.host_mode = 1U;
}

static int mtu3_poll_locked(void)
{
    int moved = 0;
    uint32_t lv1 = mrd(U3D_LV1ISR) & mrd(U3D_LV1IER);

    /* Link speed change */
    if (lv1 & LV1_EP_CTRL) {
        uint32_t lk = mrd(U3D_DEV_LINK_INTR) & mrd(U3D_DEV_LINK_INTR_EN);
        if (lk) mwr(U3D_DEV_LINK_INTR, lk);
        if (lk & 1U) {
            c.speed_cnt++;
            uint32_t spd = mrd(U3D_DEVICE_CONF) & 7U;
            if (spd == DEV_SPEED_FS) {
                c.speed = DEV_SPEED_FS;
                c.maxp = 64U;
            } else if (spd == DEV_SPEED_HS) {
                c.speed = DEV_SPEED_HS;
                c.maxp = 512U;
            }
            if (spd == DEV_SPEED_FS || spd == DEV_SPEED_HS) {
                mwr(U3D_USB20_LPM_PARAM, (0xFU << 4) | (4U << 8) | (0xAU << 12));
                mset(U3D_POWER_MGMT, LPM_BESL_STALL | LPM_BESLD_STALL);
                c.ep0_state = EP0_SETUP;
                mtu3_ep0_setup();
            } else {
                deconfig_data_eps();
                c.dtr_rts[0] = c.dtr_rts[1] = 0U;
            }
            moved = 1;
        }
    }

    /* USB2 common events (bus reset / suspend / resume) */
    if (lv1 & LV1_MAC2) {
        uint32_t u2 = mrd(U3D_COMMON_USB_INTR) & mrd(U3D_COMMON_USB_INTR_EN);
        if (u2) mwr(U3D_COMMON_USB_INTR, u2);
        if (u2 & U2_RESET_INTR) {
            c.reset_cnt++;
            deconfig_data_eps();
            mwr(U3D_DEVICE_CONF, mrd(U3D_DEVICE_CONF) & ~DEV_ADDR_MSK);
            c.ep0_state = EP0_SETUP;
            c.dtr_rts[0] = c.dtr_rts[1] = 0U;
            mtu3_ep0_setup();
            moved = 1;
        }
    }

    /* EP0 control transfers (strictly driven by EP0_ISR / SETUPEND_ISR) */
    if (lv1 & LV1_BMU) {
        if (ep0_service()) moved = 1;
    }

    /* Clear QMU error/done latched flags & recover RX QMU on length/checksum errors */
    if (lv1 & LV1_QMU) {
        uint32_t q1 = mrd(U3D_QISAR1) & mrd(U3D_QIER1);
        if (q1 & 0x00160000U) {
            uint32_t rerr = mrd(U3D_RQERRIR0);
            mwr(U3D_RQERRIR0, rerr);
            mwr(U3D_RQERRIR1, mrd(U3D_RQERRIR1));
            uint32_t n_bulk = c.dual_acm ? 2U : 1U;
            for (uint32_t i = 0; i < n_bulk; ++i) {
                uint32_t ep = i + 1U;
                if (rerr & QMU_RX_ERR(ep)) {
                    uint32_t cpr = mrd(USB_QMU_RQCPR(ep));
                    for (uint32_t s = 0; s < RX_SLOTS; ++s) {
                        struct mtu3_gpd *g = &rx_gpd[i][s].g;
                        if ((uint32_t)(uintptr_t)g == cpr) {
                            hv_clean_inv((uint64_t)(uintptr_t)g, sizeof *g);
                            g->flag |= GPD_BPS | GPD_HWO;
                            hv_clean_inv((uint64_t)(uintptr_t)g, sizeof *g);
                            qmu_resume_ep(0, ep);
                            break;
                        }
                    }
                }
            }
        }
        if (q1 & 0x00000006U) {
            mwr(U3D_TQERRIR0, mrd(U3D_TQERRIR0));
        }
        uint32_t q0 = mrd(U3D_QISAR0) & mrd(U3D_QIER0);
        if (q0) mwr(U3D_QISAR0, q0);
    }

    if (c.configured) {
        uint32_t n_bulk = c.dual_acm ? 2U : 1U;
        for (uint32_t i = 0; i < n_bulk; ++i) {
            if (qmu_pump_rx(i)) moved = 1;
            if (qmu_pump_tx(i)) moved = 1;
        }
        qmu_rearm_rx_if_space();
    }
    return moved;
}

/* ------------------------------------------------------------------ public API */
static void line_coding_default(uint8_t *lc)
{
    /* 115200 8N1 */
    lc[0] = 0x00U; lc[1] = 0xC2U; lc[2] = 0x01U; lc[3] = 0x00U;
    lc[4] = 0x00U; lc[5] = 0x00U; lc[6] = 0x08U;
}

void hv_usb_cdc_init(void)
{
    hv_lock(&c.lock);
    c.boot_cntpct = hv_cntpct();
    line_coding_default(c.line_coding[0]);
    line_coding_default(c.line_coding[1]);
    ssusb_clocks_on();
    u2_phy_init(0);

    uint32_t sub_id = ird(IP_HW_SUB_ID);
    uint32_t hw_ver = (sub_id >> 16) & 0xFFFFU;
    c.gen2cp = (hw_ver >= 0x1003U) ? 1U : 0U;
    c.is_u3_ip = (ird(IP_DEV_CAP) & 0xFFU) ? 1U : 0U;

    mtu3_enter_device_locked(1);
    c.inited = 1U;
    uint32_t dual = c.dual_acm;
    hv_unlock(&c.lock);

    /* Hide MTU3 MAC, IPPC, and U2PHY from UEFI OnyxUsbHostDxe / Windows */
    hv_s2_unmap_page(0x11201000ULL);
    hv_s2_unmap_page(0x11202000ULL);
    hv_s2_unmap_page(0x11203000ULL);
    hv_s2_unmap_page(0x11CC0000ULL);

    /* Own physical MTU3 GIC SPI 16 (INTID 48) for low-latency (<5us) EP0/QMU handling */
    hv_vgic_own_phys(MTU3_INTID);

    hv_timer_arm(HV_TMR_USB, USB_POLL_IDLE_US);
    hv_puts(COL_GREEN, dual
        ? "  [EL2] USB-C MTU3 HS Dual CDC-ACM ready (IRQ48, ACM0=Win, ACM1=EL2)\n"
        : "  [EL2] USB-C MTU3 HS CDC-ACM ready (IRQ48, ACM0=Win)\n");
}

void hv_usb_cdc_phys_irq(void)
{
    int moved = 0;
    uint32_t cfg = 0U;

    hv_lock(&c.lock);
    c.irq_cnt++;
    if (c.inited && !c.host_mode) {
        moved = mtu3_poll_locked();
        cfg = c.configured;
    } else if (c.inited) {
        /* Host mode: ensure device IRQs stay masked so level line never storms */
        mwr(U3D_LV1IECR, ~0U);
    }
    hv_unlock(&c.lock);

    if (moved && cfg) {
        if (hv_vtouch_cdc_kick()) {
            hv_lock(&c.lock);
            if (c.inited && !c.host_mode && c.configured) {
                qmu_pump_tx(0);
                qmu_rearm_rx_if_space();
            }
            hv_unlock(&c.lock);
        }
    }
}

void hv_usb_cdc_set_host_mode(int host)
{
    hv_lock(&c.lock);
    if (c.inited && (uint32_t)(host ? 1 : 0) != c.host_mode) {
        if (host) {
            mtu3_enter_host_locked();
        } else {
            u2_phy_init(0);
            mtu3_enter_device_locked(0);
        }
    }
    hv_unlock(&c.lock);
}

void hv_usb_cdc_stop(void)
{
    hv_timer_cancel(HV_TMR_USB);
    hv_lock(&c.lock);
    if (c.inited && !c.host_mode) {
        deconfig_data_eps();
        mclr(U3D_POWER_MGMT, SOFT_CONN | SUSPENDM_ENABLE);
        mwr(U3D_LV1IECR, ~0U);
        mwr(U3D_EPIECR, ~0U);
    }
    hv_unlock(&c.lock);
}

void hv_usb_cdc_timer(void)
{
    int moved = 0;
    uint32_t action = 0U;

    hv_lock(&c.lock);
    if (c.inited && !c.host_mode) {
        moved = mtu3_poll_locked();
        if (c.pending_action && hv_cntpct() >= c.action_deadline) {
            action = c.pending_action;
            c.pending_action = 0U;
        }
    }
    hv_unlock(&c.lock);

    if (action) {
        hv_audio_shutdown();
        hv_vbus_off();
        hv_vsdhci_shutdown(action == 1U ? 1 : 0);
        hv_smc_call(action == 2U ? 0x84000008ULL : 0x84000009ULL, 0, 0, 0);
        for (;;) __asm__ volatile("wfi");
    }

    /* Pump virtual xHCI Port 3 <-> ring buffers (never nested under c.lock!) */
    int v_moved = hv_vtouch_cdc_kick();
    if (v_moved) {
        hv_lock(&c.lock);
        if (c.inited && !c.host_mode && c.configured) {
            qmu_pump_tx(0);
            qmu_rearm_rx_if_space();
        }
        hv_unlock(&c.lock);
    }

    hv_timer_arm(HV_TMR_USB, (moved || v_moved) ? USB_POLL_ACTIVE_US : USB_POLL_IDLE_US);
}

/* Swallow guest/UEFI accesses to MTU3 MAC, IPPC, and U2PHY so OnyxUsbHostDxe exits cleanly. */
static uint32_t cdc_stub_rd(uint32_t off, uint32_t bytes) { (void)off; (void)bytes; return 0U; }
static void     cdc_stub_wr(uint32_t off, uint32_t val, uint32_t bytes) { (void)off; (void)val; (void)bytes; }

int hv_usb_cdc_mmio(struct hv_regs *regs, uint64_t ipa, uint32_t esr)
{
    if (ipa >= MTU3_MAC && ipa < MTU3_MAC_END) {
        return hv_mmio_emulate(regs, esr, (uint32_t)(ipa - MTU3_MAC), cdc_stub_rd, cdc_stub_wr);
    }
    if (ipa >= U2_MISC && ipa < U2_PHY_END) {
        return hv_mmio_emulate(regs, esr, (uint32_t)(ipa - U2_MISC), cdc_stub_rd, cdc_stub_wr);
    }
    return 0;
}

#else /* HV_QEMU_TEST */
void hv_usb_cdc_init(void) { }
void hv_usb_cdc_set_host_mode(int host) { (void)host; }
void hv_usb_cdc_stop(void) { }
void hv_usb_cdc_phys_irq(void) { }
void hv_usb_cdc_timer(void) { }
int  hv_usb_cdc_mmio(struct hv_regs *regs, uint64_t ipa, uint32_t esr) { (void)regs; (void)ipa; (void)esr; return 0; }
#endif
