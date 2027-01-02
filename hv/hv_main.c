/*
 * onyx-rt-hv: EL2 Thin Hypervisor Main & Trap Dispatcher
 */
#include "hv_dev.h"
#include "hv_vtouch.h"

static uint64_t hv_mpidr(void) {
    uint64_t v;
    __asm__ volatile("mrs %0, mpidr_el1" : "=r"(v));
    return v;
}

void hv_handle_el2_fatal(uint64_t kind, uint64_t esr, uint64_t far, uint64_t elr) {
    hv_panic_enter();
    hv_fb_set_enabled(1);
    hv_puts(COL_RED, "\n!!! EL2 FATAL TRAP kind=");
    hv_putdec(COL_RED, kind);
    hv_puts(COL_RED, " MPIDR="); hv_puthex(COL_RED, hv_mpidr(), 8);
    hv_puts(COL_RED, " ESR="); hv_puthex(COL_RED, esr, 8);
    hv_puts(COL_RED, "\n  FAR="); hv_puthex(COL_RED, far, 16);
    hv_puts(COL_RED, "\n  ELR="); hv_puthex(COL_RED, elr, 16);
    hv_puts(COL_RED, "\n");
}

void hv_handle_sync_lower(struct hv_regs *regs) {
    uint64_t esr = 0, far = 0, hpfar = 0;
    __asm__ volatile("mrs %0, esr_el2"   : "=r"(esr));
    __asm__ volatile("mrs %0, far_el2"   : "=r"(far));
    __asm__ volatile("mrs %0, hpfar_el2" : "=r"(hpfar));

    uint32_t ec  = (uint32_t)((esr >> 26) & 0x3FU);
    uint32_t iss = (uint32_t)(esr & 0xFFFFU);

    /* Data Abort from Lower EL (EC = 0x24): Stage-2 MMIO trap (vGICv2 / xHCI / vSDHCI) */
    if (ec == 0x24U) {
        uint64_t ipa = ((hpfar & 0x00000FFFFFFFFFF0ULL) << 8) | (far & 0xFFFULL);
        if (hv_vgic_mmio(regs, ipa, (uint32_t)esr) ||
            hv_xhci_mmio(regs, ipa, (uint32_t)esr) ||
            hv_usb_cdc_mmio(regs, ipa, (uint32_t)esr) ||
            hv_vsdhci_mmio(regs, ipa, (uint32_t)esr) ||
            hv_vtouch_mmio(regs, ipa, (uint32_t)esr) ||
            hv_ec_mmio(regs, ipa, (uint32_t)esr)) {
            return;
        }
        hv_panic_enter();
        hv_fb_set_enabled(1);
        hv_puts(COL_RED, "\n!!! UNHANDLED STAGE-2 DABT CPU"); hv_putdec(COL_RED, hv_self()->id);
        hv_puts(COL_RED, " IPA=");
        hv_puthex(COL_RED, ipa, 8);
        hv_puts(COL_RED, " ESR="); hv_puthex(COL_RED, esr, 8);
        hv_puts(COL_RED, "\n  ELR="); hv_puthex(COL_RED, regs->elr_el2, 8);
        hv_puts(COL_RED, " SPSR="); hv_puthex(COL_RED, regs->spsr_el2, 8);
        hv_puts(COL_RED, "\n");
        for (;;) { __asm__ volatile("wfe"); }
    }

    /* HVC from AArch64 EL1 (EC = 0x16) or AArch32 EL1 (EC = 0x12) */
    if (ec == 0x16U || ec == 0x12U) {
        if (iss == 0x0000U) {
            /* Standard PSCI 1.0 / SMCCC 1.1 over HVC #0 (used by Windows ARM64 hal.dll & UEFI) */
            uint32_t fid = (uint32_t)regs->x[0];
            switch (fid) {
            case 0x80000000U: /* SMCCC_VERSION */
                regs->x[0] = 0x00010001ULL;
                return;
            case 0x80000001U: /* SMCCC_ARCH_FEATURES */
                regs->x[0] = ((uint32_t)regs->x[1] == 0x80000000U || (uint32_t)regs->x[1] == 0x80000001U) ? 0ULL : (uint64_t)-1LL;
                return;
            case 0x84000000U: /* PSCI_VERSION -> 1.0 */
                regs->x[0] = 0x00010000ULL;
                return;
            case 0x8400000AU: { /* PSCI_FEATURES */
                uint32_t q = (uint32_t)regs->x[1];
                int ok = (q == 0x84000000U || q == 0x84000001U || q == 0xC4000001U ||
                          q == 0x84000002U || q == 0x84000003U || q == 0xC4000003U ||
                          q == 0x84000004U || q == 0xC4000004U ||
                          q == 0x84000008U || q == 0x84000009U || q == 0x8400000AU);
                regs->x[0] = ok ? 0ULL : (uint64_t)-1LL;
                return;
            }
            case 0x84000001U:
            case 0xC4000001U: /* CPU_SUSPEND -> lightweight WFI */
                __asm__ volatile("wfi");
                regs->x[0] = 0ULL;
                return;
            case 0x84000003U:
            case 0xC4000003U: /* CPU_ON */
                regs->x[0] = (uint64_t)hv_psci_cpu_on(regs->x[1], regs->x[2], regs->x[3]);
                return;
            case 0x84000004U:
            case 0xC4000004U: /* AFFINITY_INFO */
                regs->x[0] = (uint64_t)hv_psci_affinity_info(regs->x[1]);
                return;
            case 0x84000008U: /* SYSTEM_OFF */
                hv_usb_cdc_stop();
                hv_audio_shutdown();
                hv_vbus_off();
                hv_vsdhci_shutdown(0);
                hv_smc_call(0x84000008ULL, 0, 0, 0);
                for (;;) __asm__ volatile("wfi");
            case 0x84000009U: /* SYSTEM_RESET */
                hv_usb_cdc_stop();
                hv_audio_shutdown();
                hv_vbus_off();
                hv_vsdhci_shutdown(1);
                hv_smc_call(0x84000009ULL, 0, 0, 0);
                for (;;) __asm__ volatile("wfi");
            default:
                regs->x[0] = (uint64_t)-1LL; /* PSCI_NOT_SUPPORTED */
                return;
            }
        }
        if (iss == 0x0001U) {
            /* HVC #1: print char in r0 with color in r1 (0 = white) */
            char buf[2] = { (char)(regs->x[0] & 0xFFU), 0 };
            uint32_t col = (uint32_t)regs->x[1];
            if (col == 0U) col = COL_WHITE;
            hv_puts(col, buf);
            return;
        }
        if (iss == 0x0002U) {
            /* HVC #2: return vGIC stats in r0=mmio, r1=phys_irqs, r2=virt_injects */
            uint32_t m = 0, p = 0, v = 0;
            hv_vgic_get_stats(&m, &p, &v);
            regs->x[0] = m;
            regs->x[1] = p;
            regs->x[2] = v;
            return;
        }
        if (iss == 0x0003U) {
            /* HVC #3: PSCI system reset */
            hv_usb_cdc_stop();
            hv_audio_shutdown();
            hv_vbus_off();
            hv_vsdhci_shutdown(1);
            hv_smc_call(0x84000009ULL, 0, 0, 0);
            return;
        }
        if (iss == 0x0004U) {
            /* HVC #4: MSDC1 becomes the virtual SDHCI (called at ExitBootServices) */
            hv_vsdhci_enable();
            regs->x[0] = 0;
            return;
        }
        if (iss == 0x0005U) {
            /* HVC #5: UEFI GOP taking over 0xB7850000 -> silence EL2 early console */
            hv_fb_set_enabled(0);
            regs->x[0] = 0;
            return;
        }
        if (iss == 0x0006U) {
            /* HVC #6: Boot MT6631 Connsys MCU from staged firmware at x0 (returns rc in x0, A-Die in x1) */
            uint32_t adie = 0;
            int rc = hv_connsys_boot(regs->x[0], &adie);
            regs->x[0] = (uint64_t)(int64_t)rc;
            regs->x[1] = (uint64_t)adie;
            return;
        }
        if (iss == 0x0006U) {
            /* HVC #6: r0 = PA of 4 parking pages -> r0 = mask of CPUs that can be started (bit 0 always set) */
            regs->x[0] = hv_smp_set_mailbox(regs->x[0] & 0xFFFFFFFFULL);
            return;
        }
        return;
    }

    hv_panic_enter();
    hv_fb_set_enabled(1);
    hv_puts(COL_RED, "\n!!! UNHANDLED LOWER SYNC CPU"); hv_putdec(COL_RED, hv_self()->id);
    hv_puts(COL_RED, " EC=");
    hv_puthex(COL_RED, ec, 2);
    hv_puts(COL_RED, " ESR="); hv_puthex(COL_RED, esr, 8);
    hv_puts(COL_RED, "\n  FAR="); hv_puthex(COL_RED, far, 8);
    hv_puts(COL_RED, " ELR="); hv_puthex(COL_RED, regs->elr_el2, 8);
    hv_puts(COL_RED, " SPSR="); hv_puthex(COL_RED, regs->spsr_el2, 8);
    hv_puts(COL_RED, "\n");
    for (;;) { __asm__ volatile("wfe"); }
}

void hv_main(uint64_t dtb_pa) {
    hv_ssusb_quiesce();     /* Stop U-Boot fastboot gadget DMA immediately! */
    hv_mmu_init();          /* locks do not work before this */
    hv_cpu_init(0);
    hv_fb_init();

    hv_puts(COL_CYAN,  "==============================================\n");
    hv_puts(COL_CYAN,  "  ONYX-WOA-HV v0.5 (Phase2: MT8168 Audio UAC1)\n");
    hv_puts(COL_CYAN,  "==============================================\n");

    uint64_t el = 0;
    __asm__ volatile("mrs %0, CurrentEL" : "=r"(el));
    el = (el >> 2) & 3ULL;
    hv_puts(COL_GRAY, "  [EL2] CurrentEL=EL"); hv_putdec(COL_GREEN, el);
    hv_puts(COL_GRAY, "  DTB="); hv_puthex(COL_WHITE, dtb_pa, 8);
    hv_puts(COL_WHITE, "\n");

    hv_stage2_init();
    hv_puts(COL_GREEN, "  [EL2] Stage-2 ready (vGIC/xHCI trapped, eMMC hidden!)\n");

    hv_vgic_init();
    hv_timer_init();        /* CNTHP, shared by vSDHCI, GT9110, thermal, and accel */
    hv_cpufreq_init();      /* Boost Cortex-A53 1.4 -> 2.0 GHz + MT8365 thermal throttle */
    hv_vbus_init();         /* Ensure USB-C OTG VBUS is OFF by default (safe toggle in OSK) */
    hv_ec_init();           /* Virtual Platform EC (ACPI Battery/AC + MT6370 WLED backlight) */
    hv_audio_init();        /* MT8168 AFE DL1 + MT6357 DAC (48kHz stereo, speaker/HP amp) */
    hv_mali_init();         /* Power on MT8168 Mali-G52 MC1 @ 450 MHz for WDDM 2.0 */
    hv_osk_init();          /* Always-on-top DISP_OVL0 Layer 3 OSK @ 0xB7C38000 */
    hv_vtouch_init();       /* Virtual xHCI: HID Touch + Kbd + Consumer Vol + Accel 3D + Audio + CDC */
    hv_usb_cdc_init();      /* MT8168 MTU3 HS Dual CDC-ACM gadget (ACM0=Win bridge, ACM1=EL2 ctrl) */
    hv_accel_init();        /* MC3416 3-axis accelerometer on I2C2 (0x4C) -> HID Sensor */
    hv_puts(COL_GREEN, "  [EL2] Physical GICv3 (EOImode=1) + vGICv2 + vTouch + OSK OK\n");

    hv_smp_boot();

    /* Check if AArch64 EDK2 UEFI FD (_FVH at +0x28) was pre-staged at GUEST_LOAD_ADDR (0x41200000) */
    uint32_t fv_sig = *(volatile uint32_t *)(uintptr_t)(GUEST_LOAD_ADDR + 0x28U);
    if (fv_sig == 0x4856465FU) {
        __asm__ volatile("dsb sy\n\tic iallu\n\tdsb sy\n\tisb" ::: "memory");
        hv_puts(COL_GREEN, "  [EL2] Detected AArch64 EDK2 UEFI (_FVH) @ ");
        hv_puthex(COL_WHITE, GUEST_LOAD_ADDR, 8);
        hv_puts(COL_WHITE, "\n");
        hv_puts(COL_CYAN,  "  [EL2] Booting AArch64 UEFI at EL1h...\n\n");
        hv_vgic_cpu_start();
        hv_enter_guest_a64(GUEST_LOAD_ADDR, dtb_pa, 0, 0);
    }

    hv_puts(COL_RED, "  [EL2] ERROR: No AArch64 UEFI FD (_FVH) staged at 0x41200000!\n");
    for (;;) { __asm__ volatile("wfe"); }
}
