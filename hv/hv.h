#ifndef ONYX_RT_HV_H
#define ONYX_RT_HV_H

#include <stdint.h>
#include <stddef.h>

/* Hardware base addresses (MT8168 / onyx) */
#ifndef HV_UART0_BASE                   /* scripts/qemu-smp-test.sh overrides these four */
#define HV_UART0_BASE       0x11002000ULL
#define HV_GICD_BASE        0x0C000000ULL
#define HV_GICR_BASE        0x0C080000ULL
#define HV_GICR_SIZE        0x00080000ULL
#endif
#define HV_FB_BASE          0xB7850000ULL
#define HV_FB_W             800U
#define HV_FB_H             1280U
#define HV_WDT_BASE         0x10007000ULL
#define VGICD_IPA           0x0C000000ULL    /* what the guest sees, trapped by stage 2 */
#define VGICC_IPA           0x0C400000ULL
#define HV_MT_SYSIRQ_BASE   0x10200A80ULL

/* Memory layout for Stage 1 */
#define HV_BASE_ADDR        0x41000000ULL
#define HV_RESERVED_END     0x41200000ULL
#define GUEST_LOAD_ADDR     0x41200000U

/* Colors (ARGB8888) */
#define COL_BG              0xFF0A0F1EU
#define COL_WHITE           0xFFF0F4FFU
#define COL_CYAN            0xFF56D4FFU
#define COL_GREEN           0xFF39FF88U
#define COL_YELLOW          0xFFFFD84DU
#define COL_RED             0xFFFF5566U
#define COL_GRAY            0xFF9AA6BFU

/* Saved AArch64 registers on EL2 trap from Lower EL (AArch32 or AArch64) */
struct hv_regs {
    uint64_t x[31];     /* x0..x30 (AArch32 r0..r12 map to x0..x12, banked SP/LR to x13..x23) */
    uint64_t elr_el2;
    uint64_t spsr_el2;
};

/* hv_fb.c */
void hv_fb_init(void);
void hv_fb_set_enabled(int enabled);
void hv_fb_set_cursor(uint32_t col, uint32_t row);
const uint8_t *hv_fb_glyph(char ch);
void hv_puts(uint32_t color, const char *s);
void hv_puthex(uint32_t color, uint64_t v, int digits);
void hv_putdec(uint32_t color, uint64_t v);

/* hv_stage2.c */
void hv_stage2_init(void);

/* hv_vgic.c */
void hv_vgic_init(void);
void hv_handle_irq(struct hv_regs *regs);
int  hv_vgic_mmio(struct hv_regs *regs, uint64_t ipa, uint32_t esr);
void hv_vgic_get_stats(uint32_t *mmio_traps, uint32_t *phys_irqs, uint32_t *virt_injects);

/* hv_entry.S */
uint64_t hv_smc_call(uint64_t x0, uint64_t x1, uint64_t x2, uint64_t x3);

/* hv_main.c */
void hv_handle_sync_lower(struct hv_regs *regs);
void hv_handle_el2_fatal(uint64_t kind, uint64_t esr, uint64_t far, uint64_t elr);

#endif
