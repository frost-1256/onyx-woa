/* hv_smp.h - per-CPU state, EL2 spinlock and CPU bring-up */
#ifndef HV_SMP_H
#define HV_SMP_H

/* Shared with hv_entry.S */
#define HV_MAX_CPUS         4
#define HV_STACK_SHIFT      14                  /* 16 KiB EL2 stack per CPU */
#define HV_HCR_GUEST        0x80000613          /* RW=1 (AArch64 EL1) | VM | SWIO | IMO | FB | BSU=IS */
#define HV_CPU_STACK_TOP    0                   /* offsetof(struct hv_cpu, stack_top) */

#ifndef __ASSEMBLER__
#include <stdint.h>
#include <stddef.h>

/* INTID of the physical SGI one hypervisor CPU uses to pull another one into EL2.
 * 0..7 are the non-secure ones Linux uses on this SoC; the firmware keeps 8..15 for itself. */
#define HV_KICK_SGI         0U

enum { HV_CPU_OFF = 0, HV_CPU_PARKED = 1, HV_CPU_RUNNING = 2 };

struct hv_cpu {
    uint64_t stack_top;         /* must stay first, see HV_CPU_STACK_TOP */
    uint64_t mpidr;
    uint64_t gicr;              /* this CPU's physical redistributor frame, 0 = not set up */
    uint32_t id;
    uint32_t state;             /* HV_CPU_*; PARKED -> RUNNING happens under the vGIC lock */
    uint32_t wake;              /* parked, and the guest sent this CPU an SGI by name */
    uint32_t kicks;             /* kicks taken while parked */
    int32_t  psci;              /* result of PSCI CPU_ON */
    uint64_t psci_entry;        /* guest PA from guest PSCI CPU_ON */
    uint64_t psci_ctx;          /* guest x0 context_id from guest PSCI CPU_ON */
} __attribute__((aligned(64)));
_Static_assert(offsetof(struct hv_cpu, stack_top) == HV_CPU_STACK_TOP, "hv_entry.S offset");

extern struct hv_cpu g_cpu[HV_MAX_CPUS];
extern uint32_t g_hv_panic;

static inline struct hv_cpu *hv_self(void)
{
    uint64_t p;
    __asm__ volatile("mrs %0, tpidr_el2" : "=r"(p));
    return (struct hv_cpu *)p;
}
static inline uint32_t hv_cpu_state(uint32_t cpu)
{
    return __atomic_load_n(&g_cpu[cpu].state, __ATOMIC_ACQUIRE);
}

/*
 * Ticket lock. Needs the EL2 MMU on: exclusives are only guaranteed on Normal Inner-Shareable
 * Write-Back memory, and a Cortex-A53 faults on them ("unsupported exclusive") for Device memory,
 * which is what every EL2 data access is while the MMU is off.
 * Order: device lock (xHCI, vSDHCI, vTouch) -> timer lock or vGIC lock. The console lock is a leaf.
 */
typedef union {
    uint32_t v;
    struct { uint16_t owner, next; } t;
} hv_lock_t;

static inline void hv_lock(hv_lock_t *l)
{
    uint32_t mine, tmp, fail;
    __asm__ volatile(
        "1: ldaxr   %w0, %3\n"
        "   add     %w1, %w0, #0x10, lsl #12\n"         /* next++ */
        "   stxr    %w2, %w1, %3\n"
        "   cbnz    %w2, 1b\n"
        "   eor     %w1, %w0, %w0, ror #16\n"
        "   cbz     %w1, 3f\n"                          /* next == owner: ours */
        "   sevl\n"
        "2: wfe\n"
        "   ldaxrh  %w2, %4\n"                          /* arms the monitor: the unlock wakes us */
        "   eor     %w1, %w2, %w0, lsr #16\n"
        "   cbnz    %w1, 2b\n"
        "3:\n"
        : "=&r"(mine), "=&r"(tmp), "=&r"(fail), "+Q"(l->v)
        : "Q"(l->t.owner)
        : "cc", "memory");
}
static inline void hv_unlock(hv_lock_t *l)
{
    __atomic_store_n(&l->t.owner, (uint16_t)(l->t.owner + 1U), __ATOMIC_RELEASE);
}

/* hv_mmu.c */
void hv_mmu_init(void);                         /* boot CPU, once, before anything takes a lock */

/* hv_smp.c */
void     hv_cpu_init(uint32_t cpu);
void     hv_smp_boot(void);
void     hv_kick(uint32_t cpu);
uint32_t hv_smp_set_mailbox(uint64_t base);     /* HVC #6; returns the mask of usable CPUs */
int64_t  hv_psci_cpu_on(uint64_t target_mpidr, uint64_t entry_pa, uint64_t ctx);
int64_t  hv_psci_affinity_info(uint64_t target_mpidr);
void     hv_panic_enter(void);
void     hv_panic_check(void);

/* hv_stage2.c / hv_vgic.c, per CPU */
void     hv_stage2_load(void);
void     hv_vgic_cpu_init(void);
void     hv_vgic_cpu_start(void);
uint32_t hv_gic_ack(void);                      /* physical IAR + EOIR; >= 1020: nothing pending */
void     hv_gic_deactivate(uint32_t intid);

/* hv_entry.S */
void hv_mmu_on(void);
void _secondary_entry(void);
void hv_enter_guest_a64(uint64_t entry_pa, uint64_t x0, uint64_t x1, uint64_t x2) __attribute__((noreturn));
#endif
#endif
