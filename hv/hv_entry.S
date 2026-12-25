/*
 * onyx-rt-hv: EL2 Thin Hypervisor Entry, Vector Table, and AArch32 Guest Launcher
 */
#include "hv_smp.h"

.section .text.head, "ax"
.global _image_start
_image_start:
    b       _start
    nop
    .quad   0x0                         /* text_offset = 0 */
    .quad   _image_end - _image_start   /* image_size */
    .quad   0xA                         /* LE, 4K pages, anywhere in RAM */
    .quad   0
    .quad   0
    .quad   0
    .ascii  "ARM\x64"
    .word   0

.section .text, "ax"
.global _start
_start:
    msr     daifset, #0xf               /* Mask D, A, I, F */

    /* Stop TOPRGU watchdog immediately (0x10007000 = 0x22000000) */
    movz    x9, #0x7000
    movk    x9, #0x1000, lsl #16
    movz    x10, #0x2200, lsl #16
    str     w10, [x9]
    dsb     sy

    /* Save DTB pointer from U-Boot (x0) in x19 */
    mov     x19, x0

    /* Boot CPU: first 16 KiB slot of the EL2 stacks */
    adrp    x9, _hv_stacks
    add     x9, x9, :lo12:_hv_stacks
    add     x9, x9, #(1 << HV_STACK_SHIFT)
    mov     sp, x9

    /* Zero BSS */
    adrp    x9, _bss_start
    add     x9, x9, :lo12:_bss_start
    adrp    x10, _bss_end
    add     x10, x10, :lo12:_bss_end
1:  cmp     x9, x10
    b.hs    2f
    str     xzr, [x9], #8
    b       1b
2:
    /* Install EL2 exception vector table */
    adrp    x9, _hv_vectors
    add     x9, x9, :lo12:_hv_vectors
    msr     vbar_el2, x9
    isb

    /* EL2 instruction cache on; hv_mmu_init() turns on the MMU and the data cache */
    ic      iallu
    dsb     sy
    mrs     x9, sctlr_el2
    orr     x9, x9, #(1 << 12)
    msr     sctlr_el2, x9
    isb

    mov     x0, x19
    bl      hv_main

3:  wfe
    b       3b

/*
 * PSCI CPU_ON lands here on CPUs 1..3: EL2, MMU and caches off, x0 = CPU index.
 * No memory write is allowed before hv_mmu_on(): the other CPUs already use these lines cached.
 */
.global _secondary_entry
_secondary_entry:
    msr     daifset, #0xf
    mov     x19, x0
    cmp     x19, #HV_MAX_CPUS
    b.hs    4f
    adrp    x9, _hv_vectors
    add     x9, x9, :lo12:_hv_vectors
    msr     vbar_el2, x9
    isb
    bl      hv_mmu_on
    adrp    x9, _hv_stacks
    add     x9, x9, :lo12:_hv_stacks
    add     x10, x19, #1
    add     x9, x9, x10, lsl #HV_STACK_SHIFT
    mov     sp, x9
    msr     vbar_el1, xzr
    mov     x0, x19
    bl      hv_secondary_main
4:  wfe
    b       4b

/* void hv_mmu_on(void): leaf, uses no stack, clobbers x9-x12 */
.global hv_mmu_on
hv_mmu_on:
    adrp    x9, g_hv_mmu
    add     x9, x9, :lo12:g_hv_mmu
    ldp     x10, x11, [x9]
    msr     mair_el2, x10
    msr     tcr_el2, x11
    ldp     x10, x11, [x9, #16]
    msr     ttbr0_el2, x10
    dsb     sy
    isb
    tlbi    alle2
    ic      iallu
    dsb     sy
    isb
    msr     sctlr_el2, x11              /* M | C | I | SA */
    isb
    ret

/* Macro to save all 31 GPRs + ELR_EL2 + SPSR_EL2 into struct hv_regs (272 bytes, 16B aligned) */
.macro SAVE_REGS
    sub     sp, sp, #272
    stp     x0,  x1,  [sp, #0]
    stp     x2,  x3,  [sp, #16]
    stp     x4,  x5,  [sp, #32]
    stp     x6,  x7,  [sp, #48]
    stp     x8,  x9,  [sp, #64]
    stp     x10, x11, [sp, #80]
    stp     x12, x13, [sp, #96]
    stp     x14, x15, [sp, #112]
    stp     x16, x17, [sp, #128]
    stp     x18, x19, [sp, #144]
    stp     x20, x21, [sp, #160]
    stp     x22, x23, [sp, #176]
    stp     x24, x25, [sp, #192]
    stp     x26, x27, [sp, #208]
    stp     x28, x29, [sp, #224]
    str     x30,      [sp, #240]
    mrs     x0, elr_el2
    mrs     x1, spsr_el2
    stp     x0,  x1,  [sp, #248]
.endm

.macro RESTORE_REGS
    ldp     x0,  x1,  [sp, #248]
    msr     elr_el2,  x0
    msr     spsr_el2, x1
    ldp     x0,  x1,  [sp, #0]
    ldp     x2,  x3,  [sp, #16]
    ldp     x4,  x5,  [sp, #32]
    ldp     x6,  x7,  [sp, #48]
    ldp     x8,  x9,  [sp, #64]
    ldp     x10, x11, [sp, #80]
    ldp     x12, x13, [sp, #96]
    ldp     x14, x15, [sp, #112]
    ldp     x16, x17, [sp, #128]
    ldp     x18, x19, [sp, #144]
    ldp     x20, x21, [sp, #160]
    ldp     x22, x23, [sp, #176]
    ldp     x24, x25, [sp, #192]
    ldp     x26, x27, [sp, #208]
    ldp     x28, x29, [sp, #224]
    ldr     x30,      [sp, #240]
    add     sp, sp, #272
.endm

.balign 0x800
.global _hv_vectors
_hv_vectors:
    /* 0x000: Current EL with SP0 */
    .balign 0x80
    b       _el2_fatal_sync
    .balign 0x80
    b       _el2_fatal_irq
    .balign 0x80
    b       _el2_fatal_fiq
    .balign 0x80
    b       _el2_fatal_serr

    /* 0x200: Current EL with SPx */
    .balign 0x80
    b       _el2_fatal_sync
    .balign 0x80
    b       _el2_fatal_irq
    .balign 0x80
    b       _el2_fatal_fiq
    .balign 0x80
    b       _el2_fatal_serr

    /* 0x400: Lower EL AArch64 */
    .balign 0x80
    b       _lower_sync
    .balign 0x80
    b       _lower_irq
    .balign 0x80
    b       _el2_fatal_fiq
    .balign 0x80
    b       _el2_fatal_serr

    /* 0x600: Lower EL AArch32 */
    .balign 0x80
    b       _lower_sync
    .balign 0x80
    b       _lower_irq
    .balign 0x80
    b       _el2_fatal_fiq
    .balign 0x80
    b       _el2_fatal_serr

_lower_sync:
    SAVE_REGS
    mov     x0, sp
    bl      hv_handle_sync_lower
    RESTORE_REGS
    eret

_lower_irq:
    SAVE_REGS
    mov     x0, sp
    bl      hv_handle_irq
    RESTORE_REGS
    eret

_el2_fatal_sync:
    mov     x0, #1
    b       _el2_fatal_common
_el2_fatal_irq:
    mov     x0, #2
    b       _el2_fatal_common
_el2_fatal_fiq:
    mov     x0, #3
    b       _el2_fatal_common
_el2_fatal_serr:
    mov     x0, #4
_el2_fatal_common:
    mrs     x1, esr_el2
    mrs     x2, far_el2
    mrs     x3, elr_el2
    bl      hv_handle_el2_fatal
1:  wfe
    b       1b

/*
 * void hv_enter_guest_a64(uint64_t entry_pa, uint64_t x0, uint64_t x1, uint64_t x2)
 * Drops from EL2 AArch64 into AArch64 EL1h with Stage-2 + vGICv2 active!
 * Used by the boot CPU and by every secondary CPU woken via PSCI or ACPI parking.
 */
.global hv_enter_guest_a64
hv_enter_guest_a64:
    /* Never returns: give this CPU its whole EL2 stack back */
    mrs     x9, tpidr_el2
    ldr     x9, [x9, #HV_CPU_STACK_TOP]
    mov     sp, x9
    /* Allow EL1 full access to Generic Timer, FP/SIMD, and PMCCNTR (HPMN = PMCR.N!) */
    mov     x9, #3
    msr     cnthctl_el2, x9
    msr     cntvoff_el2, xzr
    msr     cptr_el2, xzr
    msr     hstr_el2, xzr
    mrs     x9, pmcr_el0
    ubfx    x9, x9, #11, #5             /* HPMN = PMCR_EL0.N */
    msr     mdcr_el2, x9
    msr     pmccfiltr_el0, xzr
    msr     tcr_el1, xzr
    msr     ttbr0_el1, xzr
    msr     ttbr1_el1, xzr
    msr     mair_el1, xzr
    msr     vbar_el1, xzr
    msr     contextidr_el1, xzr
    msr     cntkctl_el1, xzr
    msr     cntv_ctl_el0, xzr
    msr     cntp_ctl_el0, xzr
    movz    x9, #0x0030, lsl #16        /* CPACR_EL1.FPEN = 0b11 (no FP/SIMD traps at EL1/EL0) */
    msr     cpacr_el1, x9

    /* Set VPIDR_EL2 / VMPIDR_EL2 to match real hardware */
    mrs     x9, midr_el1
    msr     vpidr_el2, x9
    mrs     x9, mpidr_el1
    msr     vmpidr_el2, x9

    /* Reset AArch64 EL1 SCTLR (MMU off, caches off, LE, RES1 bits set) */
    movz    x9, #0x0800
    movk    x9, #0x30D0, lsl #16
    msr     sctlr_el1, x9

    /* HCR_EL2: RW=1 (AArch64 EL1), VM, SWIO, IMO, FB, BSU=inner shareable */
    ldr     x9, =HV_HCR_GUEST
    msr     hcr_el2, x9

    /* Entry PC & AArch64 EL1h with D|A|I|F masked (0x3C5) */
    msr     elr_el2, x0
    mov     x10, #0x3C5
    msr     spsr_el2, x10

    /* Clean instruction cache and flush Stage-1/2 TLBs */
    dsb     sy
    ic      iallu
    tlbi    vmalls12e1
    dsb     sy
    isb

    /* Guest x0, x1, x2 as passed in, everything else zero */
    mov     x0, x1
    mov     x1, x2
    mov     x2, x3
    mov     x3, xzr
    mov     x4, xzr
    mov     x5, xzr
    mov     x6, xzr
    mov     x7, xzr
    mov     x8, xzr
    mov     x9, xzr
    mov     x10, xzr
    mov     x11, xzr
    mov     x12, xzr
    mov     x13, xzr
    mov     x14, xzr
    mov     x15, xzr
    mov     x16, xzr
    mov     x17, xzr
    mov     x18, xzr
    mov     x19, xzr
    mov     x20, xzr
    mov     x21, xzr
    mov     x22, xzr
    mov     x23, xzr
    mov     x24, xzr
    mov     x25, xzr
    mov     x26, xzr
    mov     x27, xzr
    mov     x28, xzr
    mov     x29, xzr
    mov     x30, xzr
    eret

.global hv_smc_call
hv_smc_call:
    smc     #0
    ret

.section .bss
.balign 16
.global _hv_stacks
_hv_stacks:
    .space  HV_MAX_CPUS << HV_STACK_SHIFT
