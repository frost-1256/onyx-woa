/*
 * onyx-rt-hv: ARMv8 Stage-2 MMU Page Tables (4 KiB granule, 32-bit IPA = 4 GiB)
 *
 * Identity-maps RAM, Framebuffer (NC), and Peripherals (Device-nGnRE),
 * while UNMAPPING ONLY:
 *   - 0x0C000000..0x0C00FFFF : vGICD (traps to EL2 virtual GICv2 distributor!)
 *   - 0x0C080000..0x0C0FFFFF : physical GICR (hidden from guest)
 *   - 0x0C400000..0x0C401FFF : vGICC (traps to EL2 virtual GICv2 CPU interface!)
 *   - 0x41000000..0x411FFFFF : EL2 hypervisor private RAM
 *   - 0x54600000..0x547FFFFF : ATF EL3 EMI-protected window
 *   - 0xB4E00000..0xB77FFFFF : TEE protected carveout
 *   - 0xB8800000..0xBFFFFFFF : MTEE protected carveout
 */
#include "hv_dev.h"

/* Stage-2 Descriptor Attributes (ARMv8 ARM D5.3) */
#define S2_TYPE_TABLE   0x3ULL
#define S2_TYPE_BLOCK   0x1ULL
#define S2_TYPE_PAGE    0x3ULL

#define S2_AF           (1ULL << 10)
#define S2_SH_NONE      (0ULL << 8)
#define S2_SH_INNER     (3ULL << 8)
#define S2_AP_RW        (3ULL << 6)
#define S2_XN           (1ULL << 54)

/* MemAttr[5:2] for Stage-2 */
#define S2_ATTR_DEV_nGnRE   (1ULL << 2)   /* Device-nGnRE */
#define S2_ATTR_NORM_NC     (5ULL << 2)   /* Outer NC, Inner NC (ideal for FB scanout!) */
#define S2_ATTR_NORM_WB     (15ULL << 2)  /* Outer WB, Inner WB */

#define S2_BLOCK_DEV    (S2_TYPE_BLOCK | S2_ATTR_DEV_nGnRE | S2_AP_RW | S2_SH_NONE  | S2_AF | S2_XN)
#define S2_PAGE_DEV     (S2_TYPE_PAGE  | S2_ATTR_DEV_nGnRE | S2_AP_RW | S2_SH_NONE  | S2_AF | S2_XN)
#define S2_BLOCK_RAM    (S2_TYPE_BLOCK | S2_ATTR_NORM_WB   | S2_AP_RW | S2_SH_INNER | S2_AF)
#define S2_BLOCK_FB     (S2_TYPE_BLOCK | S2_ATTR_NORM_NC   | S2_AP_RW | S2_SH_INNER | S2_AF | S2_XN)

static uint64_t g_vtcr, g_vttbr;

/* Page tables: 4 KiB aligned in BSS, shared by all CPUs */
static uint64_t s2_l1[512]       __attribute__((aligned(4096)));
static uint64_t s2_l2_mmio[512]  __attribute__((aligned(4096)));
static uint64_t s2_l2_ram1[512]  __attribute__((aligned(4096)));
static uint64_t s2_l2_ram2[512]  __attribute__((aligned(4096)));
static uint64_t s2_l3_gicd[512]  __attribute__((aligned(4096)));
static uint64_t s2_l3_gicc[512]  __attribute__((aligned(4096)));
static uint64_t s2_l3_112[512]   __attribute__((aligned(4096)));  /* 0x11200000: xHCI, MSDC0, MSDC1 */
static uint64_t s2_l3_11c[512]   __attribute__((aligned(4096)));  /* 0x11C00000: PHYs, MSDC TOPs */

/* Unmap one 4 KiB page of the two split device blocks: guest accesses then trap to EL2 */
void hv_s2_unmap_page(uint64_t ipa) {
    uint64_t *pte = NULL;
    if ((ipa >> 21) == (0x11200000ULL >> 21)) pte = &s2_l3_112[(ipa >> 12) & 511U];
    if ((ipa >> 21) == (0x11C00000ULL >> 21)) pte = &s2_l3_11c[(ipa >> 12) & 511U];
    if (pte) {
        *pte = 0;
        /* EL2 writes this through its cache and the walkers are coherent; the flush is only insurance */
        hv_clean_inv((uint64_t)(uintptr_t)pte, 8U);
    }
    __asm__ volatile("dsb ishst\n\ttlbi ipas2e1is, %0\n\tdsb ish\n\ttlbi vmalle1is\n\tdsb ish\n\tisb"
                     :: "r"(ipa >> 12) : "memory");
}

void hv_stage2_init(void) {
    /* Clear all tables */
    for (uint32_t i = 0; i < 512U; ++i) {
        s2_l1[i] = 0;
        s2_l2_mmio[i] = 0;
        s2_l2_ram1[i] = 0;
        s2_l2_ram2[i] = 0;
        s2_l3_gicd[i] = 0;
        s2_l3_gicc[i] = 0;
    }

    /* L1[0]: 0x0000_0000 .. 0x3FFF_FFFF (Peripherals, 2 MiB blocks) */
    for (uint32_t i = 0; i < 512U; ++i) {
        uint64_t pa = (uint64_t)i << 21;
        s2_l2_mmio[i] = pa | S2_BLOCK_DEV;
    }

    /* Split 0x0C00_0000..0x0C1F_FFFF (L2 index 96) into 4 KiB pages:
     * unmap vGICD (0x0C00_0000..0x0C00_FFFF) and physical GICR (0x0C08_0000..0x0C0F_FFFF). */
    for (uint32_t i = 0; i < 512U; ++i) {
        uint64_t pa = 0x0C000000ULL + ((uint64_t)i << 12);
        if ((pa >= 0x0C000000ULL && pa < 0x0C010000ULL) ||
            (pa >= 0x0C080000ULL && pa < 0x0C100000ULL)) {
            s2_l3_gicd[i] = 0; /* TRAP TO EL2! */
        } else {
            s2_l3_gicd[i] = pa | S2_PAGE_DEV;
        }
    }
    s2_l2_mmio[0x0C000000ULL >> 21] = ((uint64_t)(uintptr_t)s2_l3_gicd) | S2_TYPE_TABLE;

    /* Split 0x0C40_0000..0x0C5F_FFFF (L2 index 98) into 4 KiB pages:
     * unmap vGICC (0x0C40_0000..0x0C40_1FFF) + GICH/GICV (0x0C41_0000..0x0C42_FFFF). */
    for (uint32_t i = 0; i < 512U; ++i) {
        uint64_t pa = 0x0C400000ULL + ((uint64_t)i << 12);
        if (pa >= 0x0C400000ULL && pa < 0x0C430000ULL) {
            s2_l3_gicc[i] = 0; /* TRAP TO EL2! */
        } else {
            s2_l3_gicc[i] = pa | S2_PAGE_DEV;
        }
    }
    s2_l2_mmio[0x0C400000ULL >> 21] = ((uint64_t)(uintptr_t)s2_l3_gicc) | S2_TYPE_TABLE;

    /* Split the USB/MSDC blocks. The eMMC controller (MSDC0 + its TOP) is NEVER visible to the
     * guest, whatever it runs; the xHCI page traps so hv_xhci.c can inject MediaTek scheduling hints. */
    for (uint32_t i = 0; i < 512U; ++i) {
        s2_l3_112[i] = (0x11200000ULL + ((uint64_t)i << 12)) | S2_PAGE_DEV;
        s2_l3_11c[i] = (0x11C00000ULL + ((uint64_t)i << 12)) | S2_PAGE_DEV;
    }
    s2_l3_112[0x000] = 0;   /* 0x11200000 xHCI  -> hv_xhci_mmio() */
    for (uint32_t i = 0x30U; i < 0x40U; ++i) {
        s2_l3_112[i] = 0;   /* 0x11230000..0x1123FFFF MSDC0 -> refused (eMMC protection!) */
    }
    s2_l3_11c[0x0D0] = 0;   /* 0x11CD0000 MSDC0 TOP -> refused (eMMC protection!) */
    s2_l2_mmio[0x11200000ULL >> 21] = ((uint64_t)(uintptr_t)s2_l3_112) | S2_TYPE_TABLE;
    s2_l2_mmio[0x11C00000ULL >> 21] = ((uint64_t)(uintptr_t)s2_l3_11c) | S2_TYPE_TABLE;

    /* L1[1]: 0x4000_0000 .. 0x7FFF_FFFF (DRAM lower 1 GiB) */
    for (uint32_t i = 0; i < 512U; ++i) {
        uint64_t pa = 0x40000000ULL + ((uint64_t)i << 21);
        if (pa == HV_BASE_ADDR) {
            s2_l2_ram1[i] = 0; /* Protect EL2 hypervisor 2 MiB window */
        } else if (pa == 0x54600000ULL) {
            s2_l2_ram1[i] = 0; /* Protect ATF EL3 window */
        } else {
            s2_l2_ram1[i] = pa | S2_BLOCK_RAM;
        }
    }

    /* L1[2]: 0x8000_0000 .. 0xBFFF_FFFF (DRAM upper 1 GiB + OVL0 FB 0xB785_0000) */
    for (uint32_t i = 0; i < 512U; ++i) {
        uint64_t pa = 0x80000000ULL + ((uint64_t)i << 21);
        if (pa >= 0xB4E00000ULL && pa < 0xB7800000ULL) {
            s2_l2_ram2[i] = 0; /* TEE protected carveout */
        } else if (pa >= 0xB7800000ULL && pa < 0xB8600000ULL) {
            s2_l2_ram2[i] = pa | S2_BLOCK_FB; /* OVL0 FB: Normal Non-Cacheable */
        } else if (pa >= 0xB8800000ULL) {
            s2_l2_ram2[i] = 0; /* MTEE protected carveout */
        } else {
            s2_l2_ram2[i] = pa | S2_BLOCK_RAM;
        }
    }

    /* Wire L1 entries (4 x 1 GiB = 4 GiB 32-bit IPA space) */
    s2_l1[0] = ((uint64_t)(uintptr_t)s2_l2_mmio) | S2_TYPE_TABLE;
    s2_l1[1] = ((uint64_t)(uintptr_t)s2_l2_ram1) | S2_TYPE_TABLE;
    s2_l1[2] = ((uint64_t)(uintptr_t)s2_l2_ram2) | S2_TYPE_TABLE;
    s2_l1[3] = 0;

    /* Program VTCR_EL2:
     * T0SZ = 32 (4 GiB IPA), SL0 = 1 (start at L1), TG0 = 0 (4 KiB),
     * IRGN0 = 1 (WB), ORGN0 = 1 (WB), SH0 = 3 (IS), PS = min(PARange, 2=40bit), RES1 = bit 31 */
    uint64_t mmfr0 = 0;
    __asm__ volatile("mrs %0, id_aa64mmfr0_el1" : "=r"(mmfr0));
    uint64_t ps = mmfr0 & 0x7ULL;
    if (ps > 2ULL) ps = 2ULL;

    g_vtcr = (1ULL << 31) | (ps << 16) | (0ULL << 14) |
             (3ULL << 12) | (1ULL << 10) | (1ULL << 8) |
             (1ULL << 6)  | 32ULL;

    g_vttbr = (uint64_t)(uintptr_t)s2_l1;
    hv_stage2_load();
}

/* Every CPU runs this once, before it enters the guest */
void hv_stage2_load(void) {
    __asm__ volatile("dsb sy" ::: "memory");
    __asm__ volatile("msr vtcr_el2, %0"  :: "r"(g_vtcr));
    __asm__ volatile("msr vttbr_el2, %0" :: "r"(g_vttbr));
    __asm__ volatile("isb\n\ttlbi vmalls12e1\n\tdsb sy\n\tisb" ::: "memory");
}
