/*
 * hv_xhci.c - pass-through xHCI with one correction.
 *
 * MediaTek's xHC has no periodic scheduler of its own: software must put scheduling hints into
 * the RsvdO words 5 and 6 of every interrupt/isochronous endpoint context. USBXHCI.SYS writes
 * words 0..4 only. When the guest rings the command doorbell, fill the hints into the Input
 * Context of each new Configure Endpoint command, then ring the real doorbell.
 */
#include "hv_dev.h"

#define XHCI_PA         0x11200000ULL
#define TRB_LINK        6U
#define TRB_CONFIG_EP   12U

/* word 5 */
#define EP_BPKTS(n)     ((n) & 0x7FU)
#define EP_BCSCOUNT(n)  (((n) & 7U) << 8)
/* word 6 */
#define EP_BOFFSET(n)   ((n) & 0x3FFFU)

static struct {
    uint32_t op, db;            /* register offsets, 0 = not read yet */
    uint32_t dcbaa;
    uint32_t cr_deq, cr_cycle;  /* where the command ring was last scanned */
    uint32_t rr;                /* spreads periodic endpoints over microframes */
} x;
static hv_lock_t x_lock;        /* guards x and keeps "scan the ring, then ring the doorbell" together */

static void fix_input_ctx(uint32_t in, uint32_t slot)
{
    if ((in & 0xFU) || !hv_guest_ram(in, 33U * 32U)) return;
    hv_clean_inv(in, 33U * 32U);
    uint32_t add = rd32(in + 4U);
    uint32_t speed = 0, tt_slot = 0;

    if (x.dcbaa && hv_guest_ram(x.dcbaa + slot * 8U, 8U)) {
        hv_clean_inv(x.dcbaa + slot * 8U, 8U);
        uint32_t dev = rd32(x.dcbaa + slot * 8U) & ~0x3FU;
        if (hv_guest_ram(dev, 32U)) {           /* output slot context, written by the xHC */
            hv_clean_inv(dev, 32U);
            speed   = (rd32(dev) >> 20) & 0xFU;
            tt_slot = rd32(dev + 8U) & 0xFFU;
        }
    }
    for (uint32_t dci = 2U; dci < 32U; ++dci) {
        if (!(add & (1U << dci))) continue;
        uint32_t ep   = in + (dci + 1U) * 32U;  /* HCCPARAMS1.CSZ = 0: 32-byte contexts */
        uint32_t w0   = rd32(ep), w1 = rd32(ep + 4U);
        uint32_t type = (w1 >> 3) & 7U;         /* 1 iso out, 3 int out, 5 iso in, 7 int in */
        if (!(type & 1U) || rd32(ep + 20U)) continue;
        uint32_t esit = 1U << (((w0 >> 16) & 0xFFU) > 6U ? 6U : ((w0 >> 16) & 0xFFU));
        uint32_t w5, w6 = 0;

        if (speed == 3U) {                      /* high speed */
            w5 = EP_BPKTS(((w1 >> 8) & 0xFFU) + 1U);
            w6 = EP_BOFFSET(x.rr++ % esit);
        } else if (tt_slot == 0U) {             /* low/full speed directly on the root port */
            w5 = EP_BPKTS(1U);
        } else {                                /* low/full speed behind a high-speed hub */
            uint32_t mps = w1 >> 16, cs = (mps + 187U) / 188U;
            uint32_t uf  = (cs <= 1U) ? (x.rr & 3U) : 0U;    /* start split never in Y6 */
            uint32_t fr  = (x.rr >> 2) % (esit >= 8U ? esit / 8U : 1U);
            x.rr++;
            if (type != 1U) {                   /* extra complete splits, hardware limit 7 */
                uint32_t last = uf + 2U + cs - 1U;
                cs += (last == 7U) ? 1U : 2U;
                if (cs > 7U) cs = 7U;
            }
            w5 = EP_BPKTS(1U) | EP_BCSCOUNT(cs);
            w6 = EP_BOFFSET(uf + fr * 8U);
        }
        wr32(ep + 20U, w5);
        wr32(ep + 24U, w6);
    }
    hv_clean_inv(in, 33U * 32U);
}

static void scan_command_ring(void)
{
    for (uint32_t n = 0; n < 1024U && x.cr_deq; ++n) {
        if (!hv_guest_ram(x.cr_deq, 16U)) return;
        hv_clean_inv(x.cr_deq, 16U);
        uint32_t w0 = rd32(x.cr_deq), w3 = rd32(x.cr_deq + 12U);
        if ((w3 & 1U) != x.cr_cycle) return;
        uint32_t type = (w3 >> 10) & 0x3FU;
        if (type == TRB_LINK) {
            x.cr_deq = w0 & ~0xFU;
            if (w3 & 2U) x.cr_cycle ^= 1U;
            continue;
        }
        if (type == TRB_CONFIG_EP && !(w3 & (1U << 9))) fix_input_ctx(w0 & ~0xFU, w3 >> 24);
        x.cr_deq += 16U;
    }
}

static uint32_t xhci_rd(uint32_t off, uint32_t bytes)
{
    uint64_t a = XHCI_PA + off;
    if (bytes == 1U) return *(volatile uint8_t *)a;
    if (bytes == 2U) return *(volatile uint16_t *)a;
    return rd32(a);
}

static void xhci_wr_locked(uint32_t off, uint32_t val, uint32_t bytes)
{
    uint64_t a = XHCI_PA + off;
    if (!x.op) {
        x.op = rd32(XHCI_PA) & 0xFFU;
        x.db = rd32(XHCI_PA + 0x14U) & ~3U;
    }
    if (bytes == 4U) {
        if (off == x.op && (val & 2U)) {            /* USBCMD.HCRST */
            x.cr_deq = 0; x.dcbaa = 0; x.rr = 0;
        } else if (off == x.op + 0x18U && !(val & 6U) && !(rd32(a) & 8U)) {
            x.cr_deq = val & ~0x3FU;                /* CRCR while the ring is stopped */
            x.cr_cycle = val & 1U;
        } else if (off == x.op + 0x30U) {
            x.dcbaa = val & ~0x3FU;
        } else if (off == x.db) {
            scan_command_ring();
        }
    }
    hv_dsb();
    if (bytes == 1U)      *(volatile uint8_t *)a = (uint8_t)val;
    else if (bytes == 2U) *(volatile uint16_t *)a = (uint16_t)val;
    else                  wr32(a, val);
}

/* Reads touch no shared state and go straight through (hv_xhci_mmio) */
static void xhci_wr(uint32_t off, uint32_t val, uint32_t bytes)
{
    hv_lock(&x_lock);
    xhci_wr_locked(off, val, bytes);
    hv_unlock(&x_lock);
}

int hv_xhci_mmio(struct hv_regs *regs, uint64_t ipa, uint32_t esr)
{
    if (ipa < XHCI_PA || ipa >= XHCI_PA + 0x1000ULL) return 0;
    return hv_mmio_emulate(regs, esr, (uint32_t)(ipa - XHCI_PA), xhci_rd, xhci_wr);
}

/*
 * Call first thing in hv_main(): U-Boot's fastboot gadget is still running its DMA.
 * Without fastboot the USB block may be unclocked, and touching it would hang the bus.
 */
void hv_ssusb_quiesce(void)
{
    if ((rd32(0x10000104ULL) & (1U << 22)) == 0U ||     /* ssusb_top_ck_en, 1 = on */
        (rd32(0x10001090ULL) & (1U << 8)) != 0U ||      /* icusb, 0 = on */
        (rd32(0x100010D8ULL) & (3U << 9)) != 0U) {      /* ssusb_sys, ssusb_ref, 0 = on */
        return;
    }
    set32(0x11203E00ULL, 1U);
    for (uint64_t e = hv_cntpct() + 26U; hv_cntpct() < e; ) { }
    clr32(0x11203E00ULL, 1U);
    set32(0x11203E08ULL, 1U);
}
