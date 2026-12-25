/*
 * hv_mmu.c - EL2 stage-1 MMU, identity map of the low 4 GiB.
 *
 *   hypervisor window 0x41000000 (2 MiB)   Normal WB, Inner Shareable: locks and per-CPU data
 *   guest RAM and framebuffer              Normal Non-cacheable: EL2 keeps reading and writing
 *                                          DRAM itself, exactly as it did with the MMU off, so
 *                                          every hv_clean_inv() in the device code stays right
 *   peripherals                            Device-nGnRE
 *   ATF, TEE, MTEE carveouts               not mapped (Normal memory may be read speculatively)
 *
 * This table must not name guest RAM that hv_stage2.c hides from the guest.
 */
#include "hv_dev.h"

#define D_BLOCK     1ULL
#define D_TABLE     3ULL
#define D_AF        (1ULL << 10)
#define D_ISH       (3ULL << 8)
#define D_OSH       (2ULL << 8)
#define D_AP_RW     (1ULL << 6)                 /* AP[1] is RES1 in the EL2 regime */
#define D_XN        (1ULL << 54)
#define D_ATTR(n)   ((uint64_t)(n) << 2)
#define MAIR_VALUE  0x0000000000FF4404ULL       /* 0: Device-nGnRE, 1: Normal NC, 2: Normal WB */

#define B_DEV       (D_BLOCK | D_ATTR(0) | D_AP_RW | D_AF | D_XN)
#define B_NC        (D_BLOCK | D_ATTR(1) | D_AP_RW | D_OSH | D_AF | D_XN)
#define B_WB        (D_BLOCK | D_ATTR(2) | D_AP_RW | D_ISH | D_AF)

extern uint8_t _image_start[], _bss_start[], _image_end[];

static uint64_t el2_l1[512] __attribute__((aligned(4096)));
static uint64_t el2_l2[3][512] __attribute__((aligned(4096)));

/* Read by hv_mmu_on() on every CPU, on secondaries with the MMU still off. Written once below
 * while the MMU is off, so DRAM holds it; its own cache line, so nothing dirties it later. */
struct { uint64_t mair, tcr, ttbr, sctlr; } g_hv_mmu __attribute__((aligned(64)));

static uint64_t el2_block(uint64_t pa)
{
    if (pa < 0x40000000ULL)                         return pa | B_DEV;
    if (pa == HV_BASE_ADDR)                         return pa | B_WB;
    if (pa == 0x54600000ULL)                        return 0;           /* ATF */
    if (pa >= 0xB4E00000ULL && pa < 0xB7800000ULL)  return 0;           /* TEE */
    if (pa >= 0xB8800000ULL)                        return 0;           /* MTEE */
    return pa | B_NC;
}

void hv_mmu_init(void)
{
    for (uint32_t g = 0; g < 3U; ++g) {
        for (uint32_t i = 0; i < 512U; ++i)
            el2_l2[g][i] = el2_block(((uint64_t)g << 30) | ((uint64_t)i << 21));
        el2_l1[g] = (uint64_t)(uintptr_t)el2_l2[g] | D_TABLE;
    }

    uint64_t ps;
    __asm__ volatile("mrs %0, id_aa64mmfr0_el1" : "=r"(ps));
    ps &= 7ULL;
    if (ps > 2ULL) ps = 2ULL;
    g_hv_mmu.mair  = MAIR_VALUE;
    /* T0SZ=32 (start at level 1), 4 KiB, walks WB WA Inner Shareable; bits 31 and 23 are RES1 */
    g_hv_mmu.tcr   = (1ULL << 31) | (1ULL << 23) | (ps << 16) | (3ULL << 12) |
                     (1ULL << 10) | (1ULL << 8) | 32ULL;
    g_hv_mmu.ttbr  = (uint64_t)(uintptr_t)el2_l1;
    g_hv_mmu.sctlr = 0x30C50830ULL | (1ULL << 12) | (1ULL << 3) | (1ULL << 2) | 1ULL;  /* RES1, I, SA, C, M */

    /* Everything written so far went straight to DRAM. Drop cache lines left from U-Boot so they
     * cannot hide it: the loaded image is clean+invalidated, BSS and the live stack invalidated. */
    hv_dsb();
    for (uint64_t p = (uint64_t)(uintptr_t)_image_start & ~63ULL; p < (uint64_t)(uintptr_t)_bss_start; p += 64U)
        hv_dc_civac(p);
    hv_dsb();
    for (uint64_t p = (uint64_t)(uintptr_t)_bss_start; p < (uint64_t)(uintptr_t)_image_end; p += 64U)
        __asm__ volatile("dc ivac, %0" :: "r"(p));
    hv_dsb();
    hv_mmu_on();
}
