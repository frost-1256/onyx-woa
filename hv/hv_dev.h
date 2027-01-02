/* hv_dev.h - helpers shared by the emulated / filtered devices */
#ifndef HV_DEV_H
#define HV_DEV_H
#include "hv.h"
#include "hv_smp.h"

#define hv_dsb()        __asm__ volatile("dsb sy" ::: "memory")
#define hv_dc_civac(p)  __asm__ volatile("dc civac, %0" :: "r"((uint64_t)(p)))
#define hv_cntpct()     ({ uint64_t v_; __asm__ volatile("isb\n\tmrs %0, cntpct_el0" : "=r"(v_)); v_; })

static inline uint32_t rd32(uint64_t a) { return *(volatile uint32_t *)a; }
static inline void     wr32(uint64_t a, uint32_t v) { *(volatile uint32_t *)a = v; }
static inline void     set32(uint64_t a, uint32_t b) { wr32(a, rd32(a) | b); }
static inline void     clr32(uint64_t a, uint32_t b) { wr32(a, rd32(a) & ~b); }

/* 13 MHz counter. 0 = timed out */
static inline int poll32(uint64_t a, uint32_t mask, uint32_t want, uint32_t us)
{
    uint64_t end = hv_cntpct() + (uint64_t)us * 13U;
    while ((rd32(a) & mask) != want) {
        if (hv_cntpct() > end) return (rd32(a) & mask) == want;
    }
    return 1;
}

/* EL2 maps guest RAM Non-cacheable, so it reads DRAM directly: push the guest's dirty lines out first.
 * For the hypervisor's own (cached) memory this hands a buffer to a DMA device. */
static inline void hv_clean_inv(uint64_t pa, uint32_t len)
{
    uint64_t p = pa & ~63ULL;
    hv_dsb();
    for (; p < pa + len; p += 64U) hv_dc_civac(p);
    hv_dsb();
}

/* RAM the guest may name in a descriptor (matches hv_stage2.c) */
static inline int hv_guest_ram(uint64_t pa, uint64_t len)
{
    uint64_t e = pa + len;
    if (len == 0 || e < pa) return 0;
    return (pa >= 0x41200000ULL && e <= 0x54600000ULL) ||
           (pa >= 0x54800000ULL && e <= 0xB3000000ULL);
}

typedef uint32_t (*hv_rd_fn)(uint32_t off, uint32_t bytes);
typedef void     (*hv_wr_fn)(uint32_t off, uint32_t val, uint32_t bytes);

/* hv_vgic.c */
int  hv_mmio_emulate(struct hv_regs *regs, uint32_t esr, uint32_t off, hv_rd_fn rd, hv_wr_fn wr);
void hv_vgic_set_level(uint32_t intid, int level);
void hv_vgic_own_phys(uint32_t intid);
/* hv_stage2.c */
void hv_s2_unmap_page(uint64_t ipa);
/* devices */
int  hv_xhci_mmio(struct hv_regs *regs, uint64_t ipa, uint32_t esr);
void hv_ssusb_quiesce(void);
void hv_vsdhci_enable(void);
void hv_vsdhci_shutdown(int power_back_on);
int  hv_vsdhci_mmio(struct hv_regs *regs, uint64_t ipa, uint32_t esr);
void hv_vsdhci_phys_irq(void);
void hv_vsdhci_timer_irq(void);
void hv_vsdhci_get_diag(uint32_t *out, uint32_t count);
void hv_mali_init(void);
int  hv_mali_set_mhz(uint32_t mhz, uint32_t vcore_mv);
uint32_t hv_mali_get_mhz(void);
#endif
