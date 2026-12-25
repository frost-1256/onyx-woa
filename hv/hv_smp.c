/*
 * hv_smp.c - CPU bring-up (PSCI) and the ACPI parking protocol v1, served from EL2.
 *
 * CPUs 1..3 are started once, at boot, and wait here in EL2. hal.dll later copies its start
 * context into the CPU's mailbox page, writes the entry address and CPU ID and sends SGI 0
 * through the virtual GICD. hv_vgic.c turns that into a physical SGI for a parked CPU; the CPU
 * checks its own mailbox and drops into the guest.
 *
 * Only an SGI sent to that CPU by name counts. If a broadcast could start it too, one arriving just
 * after the mailbox became valid would do so, and the HAL's own SGI 0 would then hit a running CPU
 * as a stray interrupt.
 */
#include "hv_dev.h"

#define PSCI_CPU_ON_64      0xC4000003ULL
#define MBOX_SIZE           0x1000U
#define MBOX_CPU_ID         0x00U
#define MBOX_ENTRY_LO       0x08U
#define MBOX_ENTRY_HI       0x0CU
#define MBOX_NO_CPU         0xFFFFFFFFU

struct hv_cpu g_cpu[HV_MAX_CPUS];
uint32_t g_hv_panic;

static uint64_t g_mbox;                         /* guest PA of 4 pages, 0 = not registered */
static uint32_t g_online = 1U;                  /* CPUs that reached EL2 and answered a kick */
extern uint8_t _hv_stacks[];

void hv_secondary_main(uint32_t cpu) __attribute__((noreturn));

void hv_cpu_init(uint32_t cpu)
{
    struct hv_cpu *c = &g_cpu[cpu];
    uint64_t mpidr;
    __asm__ volatile("mrs %0, mpidr_el1" : "=r"(mpidr));
    c->id = cpu;
    c->mpidr = mpidr;
    c->stack_top = (uint64_t)(uintptr_t)_hv_stacks + ((uint64_t)(cpu + 1U) << HV_STACK_SHIFT);
    __asm__ volatile("msr tpidr_el2, %0\n\tisb" :: "r"(c));
}

/* Physical SGI to one CPU: it traps out of the guest, or leaves its parking loop */
void hv_kick(uint32_t cpu)
{
    uint64_t m = g_cpu[cpu].mpidr;
    uint64_t v = (1ULL << (m & 15U)) | (((m >> 8) & 0xFFU) << 16) | ((uint64_t)HV_KICK_SGI << 24) |
                 (((m >> 16) & 0xFFU) << 32) | (((m >> 32) & 0xFFU) << 48);
    __asm__ volatile("dsb ish\n\tmsr S3_0_C12_C11_5, %0\n\tisb" :: "r"(v) : "memory");   /* ICC_SGI1R_EL1 */
}

/* ---- Fatal stop: the message must stay on the screen, so nobody else may go on drawing ---- */
void hv_panic_check(void)
{
    if (__atomic_load_n(&g_hv_panic, __ATOMIC_ACQUIRE)) {
        for (;;) __asm__ volatile("wfe");
    }
}

void hv_panic_enter(void)
{
    struct hv_cpu *me = hv_self();
    /* No exclusives here: this may run before the MMU is on. A tie only garbles the text. */
    __atomic_store_n(&g_hv_panic, 1U, __ATOMIC_RELEASE);
    for (uint32_t i = 0; i < HV_MAX_CPUS; ++i) {
        if (&g_cpu[i] != me && hv_cpu_state(i) != HV_CPU_OFF) hv_kick(i);
    }
}

/* ---- Parking protocol ---- */

/* HVC #6 from OnyxAcpiDxe: r0 = 4 contiguous EfiReservedMemoryType pages, page n for CPU n */
uint32_t hv_smp_set_mailbox(uint64_t base)
{
    if ((base & (MBOX_SIZE - 1U)) || !hv_guest_ram(base, (uint64_t)HV_MAX_CPUS * MBOX_SIZE)) return 1U;
    /* No dirty line may survive: hal.dll writes these pages uncached and an eviction would undo that */
    hv_clean_inv(base, HV_MAX_CPUS * MBOX_SIZE);
    for (uint32_t i = 0; i < HV_MAX_CPUS; ++i) {
        wr32(base + i * MBOX_SIZE + MBOX_CPU_ID, MBOX_NO_CPU);
        wr32(base + i * MBOX_SIZE + MBOX_ENTRY_LO, 0);
        wr32(base + i * MBOX_SIZE + MBOX_ENTRY_HI, 0);
    }
    hv_dsb();
    __atomic_store_n(&g_mbox, base, __ATOMIC_RELEASE);
    return g_online;
}

/* Guest PSCI CPU_ON (0xC4000003): wakes a parked secondary CPU into AArch64 EL1h */
int64_t hv_psci_cpu_on(uint64_t target_mpidr, uint64_t entry_pa, uint64_t ctx)
{
    uint64_t want = target_mpidr & 0xFF00FFFFFFULL;
    for (uint32_t i = 1U; i < HV_MAX_CPUS; ++i) {
        if ((g_cpu[i].mpidr & 0xFF00FFFFFFULL) != want) continue;
        uint32_t st = hv_cpu_state(i);
        if (st == HV_CPU_RUNNING) return -4;        /* PSCI_ALREADY_ON */
        if (st != HV_CPU_PARKED)  return -2;        /* PSCI_INVALID_PARAMETERS */
        if ((entry_pa & 3ULL) || !hv_guest_ram(entry_pa & ~0xFFFULL, 0x1000U)) return -9; /* INVALID_ADDRESS */
        g_cpu[i].psci_ctx = ctx;
        __atomic_store_n(&g_cpu[i].psci_entry, entry_pa, __ATOMIC_RELEASE);
        __atomic_store_n(&g_cpu[i].wake, 1U, __ATOMIC_RELEASE);
        hv_kick(i);
        return 0;                                   /* PSCI_SUCCESS */
    }
    return -2;                                      /* PSCI_INVALID_PARAMETERS */
}

int64_t hv_psci_affinity_info(uint64_t target_mpidr)
{
    uint64_t want = target_mpidr & 0xFF00FFFFFFULL;
    for (uint32_t i = 0U; i < HV_MAX_CPUS; ++i) {
        if ((g_cpu[i].mpidr & 0xFF00FFFFFFULL) != want) continue;
        return hv_cpu_state(i) == HV_CPU_RUNNING ? 0 : 1; /* 0 = ON, 1 = OFF */
    }
    return -2;
}

/* Runs on the parked CPU itself. Returns only if neither PSCI nor mailbox has a valid request. */
static void park_try_start(uint32_t cpu)
{
    struct hv_cpu *c = &g_cpu[cpu];
    uint64_t psci_ep = __atomic_load_n(&c->psci_entry, __ATOMIC_ACQUIRE);
    if (psci_ep) {
        __atomic_store_n(&c->psci_entry, 0ULL, __ATOMIC_RELEASE);
        hv_clean_inv(psci_ep & ~0xFFFULL, 0x1000U);
        hv_vgic_cpu_start();
        hv_enter_guest_a64(psci_ep, c->psci_ctx, 0, 0);
    }

    uint64_t base = __atomic_load_n(&g_mbox, __ATOMIC_ACQUIRE);
    if (!base) return;
    uint64_t mb = base + (uint64_t)cpu * MBOX_SIZE;

    hv_clean_inv(mb, MBOX_SIZE);
    uint32_t id = rd32(mb + MBOX_CPU_ID);
    hv_dsb();                                   /* the HAL writes the ID last */
    uint64_t entry = (uint64_t)rd32(mb + MBOX_ENTRY_LO) | ((uint64_t)rd32(mb + MBOX_ENTRY_HI) << 32);
    if (id != cpu || entry == 0ULL || !hv_guest_ram(entry & ~0xFFFULL, 0x1000U)) return;

    /* The entry stub and the page table pointer next to it are fetched with the MMU off */
    hv_clean_inv(entry & ~0xFFFULL, 0x1000U);
    /* Protocol: clearing the jump address acknowledges it, and the request cannot be used twice */
    wr32(mb + MBOX_ENTRY_LO, 0);
    wr32(mb + MBOX_ENTRY_HI, 0);
    hv_dsb();

    hv_vgic_cpu_start();                        /* clean virtual CPU interface, state = RUNNING */
    hv_enter_guest_a64(entry, mb, 0, 0);
}

void hv_secondary_main(uint32_t cpu)
{
    struct hv_cpu *c = &g_cpu[cpu];
    hv_cpu_init(cpu);
    hv_stage2_load();
    /* IMO routes physical interrupts to EL2, which is also what lets them end the WFI below */
    __asm__ volatile("msr hcr_el2, %0\n\tisb" :: "r"((uint64_t)HV_HCR_GUEST));
    hv_vgic_cpu_init();
    __atomic_store_n(&c->state, HV_CPU_PARKED, __ATOMIC_RELEASE);

    for (;;) {
        /* PSTATE.I stays set: a pending interrupt still ends WFI (it would not end WFE) */
        __asm__ volatile("dsb sy\n\twfi\n\tisb" ::: "memory");
        for (uint32_t id = hv_gic_ack(); id < 1020U; id = hv_gic_ack()) {
            hv_gic_deactivate(id);
            if (id != HV_KICK_SGI) continue;
            hv_panic_check();
            __atomic_store_n(&c->kicks, c->kicks + 1U, __ATOMIC_RELEASE);
            if (__atomic_exchange_n(&c->wake, 0U, __ATOMIC_ACQUIRE)) park_try_start(cpu);
        }
    }
}

static int wait_for(uint32_t *p, uint32_t want, uint32_t us)
{
    uint64_t end = hv_cntpct() + (uint64_t)us * 13U;
    while (__atomic_load_n(p, __ATOMIC_ACQUIRE) < want) {
        if (hv_cntpct() > end) return 0;
    }
    return 1;
}

/* Boot CPU, after hv_stage2_init() and hv_vgic_init() */
void hv_smp_boot(void)
{
    uint64_t self = g_cpu[0].mpidr & 0xFF00FFFFFFULL;
    for (uint32_t i = 1U; i < HV_MAX_CPUS; ++i) {
        struct hv_cpu *c = &g_cpu[i];
        c->psci = (int32_t)hv_smc_call(PSCI_CPU_ON_64, (self & ~0xFFULL) | i,
                                       (uint64_t)(uintptr_t)_secondary_entry, i);
        hv_puts(COL_GRAY, "  [SMP] CPU"); hv_putdec(COL_WHITE, i);
        if (c->psci != 0 || !wait_for(&c->state, HV_CPU_PARKED, 200000U)) {
            hv_puts(COL_RED, " not started, PSCI="); hv_puthex(COL_RED, (uint32_t)c->psci, 8);
            hv_puts(COL_RED, "\n");
            continue;
        }
        hv_kick(i);                             /* same path hal.dll's wake-up will take */
        if (!wait_for(&c->kicks, 1U, 100000U)) {
            hv_puts(COL_RED, " in EL2, but SGI not received\n");
            continue;
        }
        g_online |= 1U << i;
        hv_puts(COL_GREEN, " parked in EL2, SGI ok, GICR="); hv_puthex(COL_WHITE, c->gicr, 8);
        hv_puts(COL_WHITE, "\n");
    }
}
