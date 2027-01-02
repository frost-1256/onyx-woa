/*
 * onyx-rt-hv: Physical GICv3 Owner + Virtual GICv2 (vGICD + vGICC) Emulator
 *
 * Uses GICv3 Split EOI/Deactivate (ICC_CTLR_EL1.EOImode=1):
 *   1. Physical IRQ traps to EL2 (HCR_EL2.IMO=1)
 *   2. EL2 reads ICC_IAR1_EL1, writes ICC_EOIR1_EL1 (priority drop, stays ACTIVE in GICv3)
 *   3. EL2 marks INTID pending in vGIC and asserts HCR_EL2.VI=1
 *   4. AArch32 EL1 guest takes real ARMv7 IRQ, reads vGICC_IAR -> gets INTID
 *   5. Guest clears peripheral/timer level source, writes vGICC_EOIR -> EL2 writes ICC_DIR_EL1!
 *
 * SMP: IDs 0..31 and the CPU interface are per CPU (struct vgic_cpu), SPIs are shared (struct
 * vgic_dist). One lock guards both. HCR_EL2.VI can only be written by its own CPU, so when another
 * CPU has something new to take, it gets a physical SGI and re-evaluates its state in EL2.
 */
#include "hv_dev.h"
#include "hv_vtouch.h"

#define VGIC_MAX_IRQS   288U
#define VGIC_WORDS      (VGIC_MAX_IRQS / 32U)

/* Physical GICD / GICR offsets */
#define GICD_CTLR       0x0000U
#define GICD_IGROUPR    0x0080U
#define GICD_ISENABLER  0x0100U
#define GICD_ICENABLER  0x0180U
#define GICD_ICACTIVER  0x0380U
#define GICD_IPRIORITYR 0x0400U
#define GICD_ICFGR      0x0C00U
#define GICD_IROUTER    0x6000U

#define GICR_CTLR       0x0000U
#define GICR_TYPER      0x0008U
#define GICR_WAKER      0x0014U
#define GICR_SGI_BASE   0x10000U
#define GICR_IGROUPR0   (GICR_SGI_BASE + 0x0080U)
#define GICR_ISENABLER0 (GICR_SGI_BASE + 0x0100U)
#define GICR_ICENABLER0 (GICR_SGI_BASE + 0x0180U)
#define GICR_ICPENDR0   (GICR_SGI_BASE + 0x0280U)
#define GICR_IPRIORITYR (GICR_SGI_BASE + 0x0400U)

static inline uint32_t mmio_r32(uint64_t addr) {
    return *(volatile uint32_t *)addr;
}
static inline void mmio_w32(uint64_t addr, uint32_t v) {
    *(volatile uint32_t *)addr = v;
}
static inline uint64_t mmio_r64(uint64_t addr) {
    return *(volatile uint64_t *)addr;
}
static inline void mmio_w64(uint64_t addr, uint64_t v) {
    *(volatile uint64_t *)addr = v;
}

static inline uint32_t icc_read_iar1(void) {
    uint64_t v;
    __asm__ volatile("mrs %0, S3_0_C12_C12_0" : "=r"(v));
    return (uint32_t)v;
}
static inline void icc_write_eoir1(uint32_t v) {
    uint64_t x = v;
    __asm__ volatile("msr S3_0_C12_C12_1, %0\n\tisb" :: "r"(x));
}
static inline void icc_write_dir(uint32_t v) {
    uint64_t x = v;
    __asm__ volatile("msr S3_0_C12_C11_1, %0\n\tisb" :: "r"(x));
}

/* Distributor state shared by all CPUs. Word 0 of the bitmaps is unused: IDs 0..31 are banked. */
struct vgic_dist {
    uint32_t gicd_ctlr;
    uint32_t enabled[VGIC_WORDS];
    uint32_t pending[VGIC_WORDS];
    uint32_t active[VGIC_WORDS];    /* active on any CPU */
    uint32_t hw_active[VGIC_WORDS]; /* Needs a physical deactivate on vGICC_EOIR */
    uint32_t level[VGIC_WORDS];     /* lines driven by emulated devices */
    uint32_t owned[VGIC_WORDS];     /* physical INTIDs the hypervisor keeps for itself (word 0: PPIs) */
    uint32_t igroupr[VGIC_WORDS];
    uint32_t icfgr[VGIC_MAX_IRQS / 16U];
    uint8_t  prio[VGIC_MAX_IRQS];
    uint8_t  target[VGIC_MAX_IRQS]; /* guest's GICD_ITARGETSR */
    uint8_t  route[VGIC_MAX_IRQS];  /* CPU the physical SPI is routed to */
    uint8_t  ack_cpu[VGIC_MAX_IRQS];/* CPU that acknowledged the physical SPI */
    uint32_t stat_mmio_traps;
    uint32_t stat_phys_irqs;
    uint32_t stat_virt_injects;
};

/* CPU interface plus the banked half of the distributor */
struct vgic_cpu {
    uint32_t id;
    uint32_t gicc_ctlr, gicc_pmr, gicc_bpr;
    uint32_t enabled, pending, hw_active, igroupr;  /* IDs 0..31 */
    uint32_t active[VGIC_WORDS];    /* active on this CPU: gives the running priority */
    uint32_t icfgr[2];
    uint8_t  prio[32];
    uint8_t  sgi_src[16];           /* CPUs whose SGI n is still pending here (IAR bits 12:10) */
    uint32_t vi;                    /* HCR_EL2.VI as last written by this CPU */
    uint32_t kicked;                /* physical SGI sent and not taken yet */
} __attribute__((aligned(64)));

static struct vgic_dist g_vgic;
static struct vgic_cpu  g_vcpu[HV_MAX_CPUS];
static hv_lock_t        g_vlock;

static void mt_sysirq_configure_spi(uint32_t spi);
static void vgic_update_spi(uint32_t id);

static inline struct vgic_cpu *vgic_self(void) { return &g_vcpu[hv_self()->id]; }

/* IDs 0..31 live in the CPU's bank, SPIs in the distributor */
static inline uint32_t *en_word(struct vgic_cpu *c, uint32_t w)   { return w ? &g_vgic.enabled[w]   : &c->enabled; }
static inline uint32_t *pend_word(struct vgic_cpu *c, uint32_t w) { return w ? &g_vgic.pending[w]   : &c->pending; }
static inline uint32_t *hwa_word(struct vgic_cpu *c, uint32_t w)  { return w ? &g_vgic.hw_active[w] : &c->hw_active; }
static inline uint32_t *act_word(struct vgic_cpu *c, uint32_t w)  { return w ? &g_vgic.active[w]    : &c->active[0]; }
static inline uint8_t  *prio_of(struct vgic_cpu *c, uint32_t id)  { return id < 32U ? &c->prio[id]  : &g_vgic.prio[id]; }

/* Emulated devices call this with their own lock held; SPIs only */
void hv_vgic_set_level(uint32_t intid, int level) {
    if (intid < 32U || intid >= VGIC_MAX_IRQS) return;
    uint32_t w = intid >> 5, b = 1U << (intid & 31U);
    hv_lock(&g_vlock);
    if (level) g_vgic.level[w] |= b;
    else       g_vgic.level[w] &= ~b;
    vgic_update_spi(intid);
    hv_unlock(&g_vlock);
}

/* Enable a physical interrupt for EL2; the guest's enable/disable bits no longer reach it.
 * A PPI is enabled on every CPU: whoever arms the EL2 timer gets the interrupt itself. */
void hv_vgic_own_phys(uint32_t intid) {
    if (intid >= VGIC_MAX_IRQS) return;
    uint32_t w = intid >> 5, b = 1U << (intid & 31U);
    hv_lock(&g_vlock);
    g_vgic.owned[w] |= b;
    if (w == 0U) {
        for (uint32_t i = 0; i < HV_MAX_CPUS; ++i) {
            if (g_cpu[i].gicr) mmio_w32(g_cpu[i].gicr + GICR_ISENABLER0, b);
        }
    } else {
        mt_sysirq_configure_spi(intid - 32U);
        mmio_w32(HV_GICD_BASE + GICD_ISENABLER + w * 4U, b);
    }
    __asm__ volatile("dsb sy" ::: "memory");
    hv_unlock(&g_vlock);
}

/* An INTID without a physical source: the guest's enable must not reach the real GIC */
void hv_vgic_own_virtual(uint32_t intid) {
    if (intid >= VGIC_MAX_IRQS) return;
    hv_lock(&g_vlock);
    g_vgic.owned[intid >> 5] |= 1U << (intid & 31U);
    hv_unlock(&g_vlock);
}

static void phys_gicd_wait_rwp(void) {
    for (uint32_t i = 0; i < 100000U; ++i) {
        if ((mmio_r32(HV_GICD_BASE + GICD_CTLR) & (1U << 31)) == 0U) break;
    }
}

/* Configure MT_SYSIRQ polarity for known Active-Low MT8168 SPIs */
static void mt_sysirq_configure_spi(uint32_t spi) {
    /* Known Active-Low SPIs on MT8168 (from HARDWARE_SPEC.md):
     * USB/xHCI: 67, 16; MSDC0/1: 23, 24; I2C0..3: 28..31; UART0..2: 35..37;
     * BTIF: 56 (APDMA 49, 50); Mali: 201..203; Connsys BTIF_WAK/WiFi: 211, 212 */
    int invert = 0;
    if (spi == 16U || spi == 67U || spi == 23U || spi == 24U ||
        (spi >= 28U && spi <= 31U) || (spi >= 35U && spi <= 37U) ||
        spi == 49U || spi == 50U || spi == 56U ||
        (spi >= 201U && spi <= 203U) || spi == 211U || spi == 212U) {
        invert = 1;
    }
    if (invert) {
        uint64_t reg = HV_MT_SYSIRQ_BASE + (uint64_t)(spi / 32U) * 4ULL;
        uint32_t v = mmio_r32(reg);
        mmio_w32(reg, v | (1U << (spi % 32U)));
        __asm__ volatile("dsb sy" ::: "memory");
    }
}

/* ---- Running priority (required by Windows RT hal.dll lazy IRQL replay!) ---- */
static uint32_t vgic_group_mask(const struct vgic_cpu *c) {
    return (0xFFU << ((c->gicc_bpr & 7U) + 1U)) & 0xFFU;
}

/* 0x100 = idle, otherwise the group priority of the most urgent interrupt active on this CPU */
static uint32_t vgic_running_prio(struct vgic_cpu *c) {
    uint32_t rpr = 0x100U, mask = vgic_group_mask(c);
    for (uint32_t w = 0; w < VGIC_WORDS; ++w) {
        for (uint32_t a = c->active[w]; a; a &= a - 1U) {
            uint32_t p = *prio_of(c, w * 32U + (uint32_t)__builtin_ctz(a)) & mask;
            if (p < rpr) rpr = p;
        }
    }
    return rpr;
}

/* Most urgent pending interrupt for this CPU, 1023 = none. raw: ignore PMR and running priority (HPPIR) */
static uint32_t vgic_best(struct vgic_cpu *c, int raw) {
    uint32_t best_id = 1023U, best_prio = 0x100U;
    uint32_t rpr = raw ? 0x100U : vgic_running_prio(c), mask = vgic_group_mask(c);
    for (uint32_t w = 0; w < VGIC_WORDS; ++w) {
        /* SGIs (0..15) are always enabled in GICv2; others require enabled bit */
        uint32_t en   = *en_word(c, w) | (w == 0U ? 0xFFFFU : 0U);
        uint32_t pend = (*pend_word(c, w) | g_vgic.level[w]) & en & ~*act_word(c, w);
        for (; pend; pend &= pend - 1U) {
            uint32_t id = w * 32U + (uint32_t)__builtin_ctz(pend);
            uint32_t p = *prio_of(c, id);
            if (p >= best_prio) continue;
            if (w != 0U && !(g_vgic.target[id] & (1U << c->id))) continue;
            if (!raw && (p >= c->gicc_pmr || (p & mask) >= rpr)) continue;
            best_prio = p;
            best_id = id;
        }
    }
    return best_id;
}

static int vgic_wants_irq(struct vgic_cpu *c) {
    return (g_vgic.gicd_ctlr & 1U) && (c->gicc_ctlr & 1U) && vgic_best(c, 0) != 1023U;
}

/* All vgic_update_*() need g_vlock */
static void vgic_update_self(struct vgic_cpu *c) {
    uint64_t hcr = 0;
    uint32_t want_vi = vgic_wants_irq(c) ? 1U : 0U;
    __asm__ volatile("mrs %0, hcr_el2" : "=r"(hcr));
    if (want_vi) {
        if ((hcr & (1ULL << 7)) == 0ULL) g_vgic.stat_virt_injects++;
        hcr |= (1ULL << 7);  /* HCR_EL2.VI = 1 */
    } else {
        hcr &= ~(1ULL << 7); /* HCR_EL2.VI = 0 */
    }
    c->vi = want_vi;
    __asm__ volatile("msr hcr_el2, %0\n\tisb" :: "r"(hcr));
}

/* Another CPU is only disturbed when it has something new to take. If its reason for VI went away
 * instead, it finds out by itself: IAR returns 1023 and clears VI, a normal GICv2 spurious interrupt. */
static void vgic_update_cpu(uint32_t cpu) {
    struct vgic_cpu *c = &g_vcpu[cpu];
    if (cpu == hv_self()->id) {
        vgic_update_self(c);
    } else if (hv_cpu_state(cpu) == HV_CPU_RUNNING && !c->vi && !c->kicked && vgic_wants_irq(c)) {
        c->kicked = 1U;
        hv_kick(cpu);
    }
}

static void vgic_update_all(void) {
    for (uint32_t i = 0; i < HV_MAX_CPUS; ++i) vgic_update_cpu(i);
}

static void vgic_update_spi(uint32_t id) {
    for (uint32_t i = 0; i < HV_MAX_CPUS; ++i) {
        if (g_vgic.target[id] & (1U << i)) vgic_update_cpu(i);
    }
}

/* Send the physical SPI straight to a CPU the guest targets, so normally no kick is needed */
static void vgic_route_spi(uint32_t id) {
    uint32_t cpu = 0;
    if (g_vgic.owned[id >> 5] & (1U << (id & 31U))) return;
    for (uint32_t i = 0; i < HV_MAX_CPUS; ++i) {
        if ((g_vgic.target[id] & (1U << i)) && hv_cpu_state(i) == HV_CPU_RUNNING) { cpu = i; break; }
    }
    if (g_vgic.route[id] == cpu) return;
    g_vgic.route[id] = (uint8_t)cpu;
    mmio_w64(HV_GICD_BASE + GICD_IROUTER + (uint64_t)id * 8ULL, g_cpu[cpu].mpidr & 0xFF00FFFFFFULL);
}

/* An SPI may be deactivated by another CPU than the one that took it; then go through the distributor */
static void vgic_phys_deactivate(struct vgic_cpu *c, uint32_t id) {
    if (id < 32U || g_vgic.ack_cpu[id] == c->id) {
        icc_write_dir(id);
    } else {
        mmio_w32(HV_GICD_BASE + GICD_ICACTIVER + (id >> 5) * 4U, 1U << (id & 31U));
        __asm__ volatile("dsb sy" ::: "memory");
    }
}

/* Boot CPU: shared state and the physical distributor */
void hv_vgic_init(void) {
    /* 1. Reset virtual GICv2 state (BSS is zero) */
    for (uint32_t i = 0; i < VGIC_WORDS; ++i) g_vgic.igroupr[i] = 0xFFFFFFFFU;
    for (uint32_t i = 0; i < VGIC_MAX_IRQS; ++i) {
        g_vgic.prio[i] = 0xA0U;
        g_vgic.target[i] = 0x01U; /* CPU0 */
    }

    /* 2. Configure physical GICD: ARE_NS=1, EnableGrp1NS=1, route all SPIs to CPU0 */
    uint64_t aff = g_cpu[0].mpidr & 0xFF00FFFFFFULL;    /* same layout as GICD_IROUTER */

    mmio_w32(HV_GICD_BASE + GICD_CTLR, (1U << 4)); /* ARE_NS=1, disabled during setup */
    phys_gicd_wait_rwp();
    for (uint32_t w = 1U; w < VGIC_WORDS; ++w) {
        mmio_w32(HV_GICD_BASE + GICD_IGROUPR + w * 4U, 0xFFFFFFFFU);
        mmio_w32(HV_GICD_BASE + GICD_ICENABLER + w * 4U, 0xFFFFFFFFU);
    }
    for (uint32_t i = 32U; i < VGIC_MAX_IRQS; ++i) {
        mmio_w64(HV_GICD_BASE + GICD_IROUTER + (uint64_t)i * 8ULL, aff);
    }
    for (uint32_t i = 8U; i < VGIC_MAX_IRQS / 4U; ++i) {
        mmio_w32(HV_GICD_BASE + GICD_IPRIORITYR + i * 4U, 0xA0A0A0A0U);
    }
    mmio_w32(HV_GICD_BASE + GICD_CTLR, (1U << 4) | (1U << 1)); /* ARE_NS | EnableGrp1NS */
    phys_gicd_wait_rwp();

    /* 3. This CPU's redistributor and CPU interface */
    hv_vgic_cpu_init();
}

/* Find this CPU's redistributor by affinity. MT8168: 0x0C080000 + cpu * 0x20000 */
static uint64_t gicr_find(uint64_t mpidr) {
    uint32_t aff = (uint32_t)(((mpidr >> 32) & 0xFFU) << 24) | (uint32_t)(mpidr & 0xFFFFFFU);
    for (uint64_t a = HV_GICR_BASE; a < HV_GICR_BASE + HV_GICR_SIZE; ) {
        uint64_t typer = mmio_r64(a + GICR_TYPER);
        if ((uint32_t)(typer >> 32) == aff) return a;
        if (typer & (1U << 4)) break;                   /* Last */
        a += (typer & (1U << 1)) ? 0x40000U : 0x20000U; /* VLPIS: two more 64 KiB frames */
    }
    return HV_GICR_BASE + (uint64_t)hv_self()->id * 0x20000U;
}

/* Every CPU once: physical redistributor and CPU interface */
void hv_vgic_cpu_init(void) {
    struct hv_cpu *h = hv_self();
#ifdef HV_QEMU_TEST
    /* On real onyx MT8168 silicon, EL3 ATF sets ICC_SRE_EL3.Enable=0 and forces SRE=1,
     * so accessing ICC_SRE_EL2 traps (ESR=0x02000000). Only set it under QEMU virt. */
    uint64_t sre;
    __asm__ volatile("mrs %0, S3_4_C12_C9_5" : "=r"(sre));                  /* ICC_SRE_EL2 */
    __asm__ volatile("msr S3_4_C12_C9_5, %0\n\tisb" :: "r"(sre | 9ULL));    /* SRE | Enable */
#endif
    __asm__ volatile("msr cnthp_ctl_el2, xzr\n\tisb");

    uint64_t gicr = gicr_find(h->mpidr);
    uint32_t waker = mmio_r32(gicr + GICR_WAKER);
    waker &= ~(1U << 1); /* Clear ProcessorSleep */
    mmio_w32(gicr + GICR_WAKER, waker);
    for (uint32_t i = 0; i < 100000U; ++i) {
        if ((mmio_r32(gicr + GICR_WAKER) & (1U << 2)) == 0U) break;
    }

    /* PPI/SGI frame: all Group1NS, disabled except the kick SGI and EL2-owned PPIs, priority 0xA0 */
    mmio_w32(gicr + GICR_IGROUPR0, 0xFFFFFFFFU);
    mmio_w32(gicr + GICR_ICENABLER0, 0xFFFFFFFFU);
    for (uint32_t i = 0; i < 100000U; ++i) {
        if ((mmio_r32(gicr + GICR_CTLR) & (1U << 3)) == 0U) break;  /* RWP */
    }
    mmio_w32(gicr + GICR_ICPENDR0, 0xFFFFFFFFU);
    for (uint32_t i = 0; i < 8U; ++i) {
        mmio_w32(gicr + GICR_IPRIORITYR + i * 4U, 0xA0A0A0A0U);
    }
    mmio_w32(gicr + GICR_ISENABLER0, (1U << HV_KICK_SGI) | g_vgic.owned[0]);
    __asm__ volatile("dsb sy" ::: "memory");
    h->gicr = gicr;

    /* Physical GICv3 CPU interface (Split EOImode=1!) */
    uint64_t pmr = 0xFFULL;
    uint64_t bpr = 0ULL;
    uint64_t ctlr = (1ULL << 1); /* EOImode = 1 (Split EOI / DIR!) */
    uint64_t igrpen = 1ULL;
    __asm__ volatile("msr S3_0_C4_C6_0, %0"   :: "r"(pmr));    /* ICC_PMR_EL1 */
    __asm__ volatile("msr S3_0_C12_C12_3, %0" :: "r"(bpr));    /* ICC_BPR1_EL1 */
    __asm__ volatile("msr S3_0_C12_C12_4, %0" :: "r"(ctlr));   /* ICC_CTLR_EL1 */
    __asm__ volatile("msr S3_0_C12_C12_7, %0" :: "r"(igrpen)); /* ICC_IGRPEN1_EL1 */
    __asm__ volatile("dsb sy\n\tisb" ::: "memory");
}

/* Right before this CPU enters the guest: its virtual CPU interface as after reset */
void hv_vgic_cpu_start(void) {
    struct vgic_cpu *c = vgic_self();
    hv_lock(&g_vlock);
    for (uint32_t i = 0; i < sizeof(*c) / 4U; ++i) ((volatile uint32_t *)c)[i] = 0; /* no memset() here */
    c->id = hv_self()->id;
    c->enabled = 0xFFFFU;
    c->igroupr = 0xFFFFFFFFU;
    for (uint32_t i = 0; i < 32U; ++i) c->prio[i] = 0xA0U;
    __atomic_store_n(&hv_self()->state, HV_CPU_RUNNING, __ATOMIC_RELEASE);
    hv_unlock(&g_vlock);
}

uint32_t hv_gic_ack(void) {
    uint32_t intid = icc_read_iar1() & 0xFFFFFFU;
    if (intid < 1020U) icc_write_eoir1(intid);  /* Priority drop only (EOImode=1), stays active */
    return intid;
}
void hv_gic_deactivate(uint32_t intid) { icc_write_dir(intid); }

/* Physical IRQ taken at EL2 (HCR_EL2.IMO=1) */
void hv_handle_irq(struct hv_regs *regs) {
    (void)regs;
    /* Priority drop only (EOImode=1): IRQ stays ACTIVE in physical GICv3
     * so level sources (like Generic Timer PPI 30) cannot re-fire until guest EOIR! */
    uint32_t intid = hv_gic_ack();
    if (intid >= 1020U) return; /* Spurious */

    struct vgic_cpu *c = vgic_self();
    uint32_t w = intid >> 5, b = 1U << (intid & 31U);

    if (intid == HV_KICK_SGI) {
        icc_write_dir(intid);   /* first, so a kick sent from here on is a new one */
        hv_panic_check();
        hv_lock(&g_vlock);
        c->kicked = 0;
        vgic_update_self(c);
        hv_unlock(&g_vlock);
        return;
    }
    if (intid < 16U || intid >= VGIC_MAX_IRQS) {
        icc_write_dir(intid);
        return;
    }
    if (g_vgic.owned[w] & b) {  /* set once, before the line is enabled */
        if (intid == 56U) hv_vsdhci_phys_irq();
        if (intid == 48U) hv_usb_cdc_phys_irq();
        if (intid == 26U) hv_timer_irq();
        icc_write_dir(intid);
        return;
    }

    hv_lock(&g_vlock);
    g_vgic.stat_phys_irqs++;
    *pend_word(c, w) |= b;
    *hwa_word(c, w) |= b;
    if (w == 0U) {
        vgic_update_self(c);
    } else {
        g_vgic.ack_cpu[intid] = (uint8_t)c->id;
        vgic_update_spi(intid);
    }
    hv_unlock(&g_vlock);
}

/* Map AArch32 register number (SRT 0..14) to saved AArch64 register slot in struct hv_regs */
static uint64_t *a32_reg_slot(struct hv_regs *regs, uint32_t srt) {
    if (srt <= 12U) return &regs->x[srt];
    uint32_t mode = (uint32_t)(regs->spsr_el2 & 0xFU);
    if (srt == 13U) { /* SP */
        switch (mode) {
        case 0x3U: return &regs->x[19]; /* SP_svc */
        case 0x2U: return &regs->x[17]; /* SP_irq */
        case 0x7U: return &regs->x[21]; /* SP_abt */
        case 0xBU: return &regs->x[23]; /* SP_und */
        case 0x1U: return &regs->x[29]; /* SP_fiq */
        default:   return &regs->x[13]; /* SP_usr/sys */
        }
    }
    if (srt == 14U) { /* LR */
        switch (mode) {
        case 0x3U: return &regs->x[18]; /* LR_svc */
        case 0x2U: return &regs->x[16]; /* LR_irq */
        case 0x7U: return &regs->x[20]; /* LR_abt */
        case 0xBU: return &regs->x[22]; /* LR_und */
        case 0x1U: return &regs->x[30]; /* LR_fiq */
        default:   return &regs->x[14]; /* LR_usr/sys */
        }
    }
    return &regs->x[0];
}

/* ---- Register access (ESR_EL2.ISS.SRT is ALREADY the AArch64 view!) ---- */
static uint64_t *esr_reg_slot(struct hv_regs *regs, uint32_t srt, uint64_t *zero) {
    if (srt < 31U) return &regs->x[srt];
    *zero = 0;      /* XZR: a slot of its own per trap, CPUs must not share it */
    return zero;
}

/* ---- ISV == 0: decode Thumb-2 T4 & ARM A1 LDR/STR with write-back (hal.dll!) ---- */
struct a32_ls { uint32_t rt, rn, bytes, load, sext, len; int32_t wb; };

static int a32_decode_ls(uint32_t thumb, uint32_t hw1, uint32_t hw2, struct a32_ls *d) {
    if (thumb) {
        /* T4: 1111 100S 0szL nnnn | tttt 1PUW iiiiiiii */
        if ((hw1 & 0xFE80U) != 0xF800U || !(hw2 & 0x0800U) || !(hw2 & 0x0100U)) return 0;
        uint32_t sz = (hw1 >> 5) & 3U;
        if (sz == 3U) return 0;
        d->bytes = 1U << sz;
        d->load  = (hw1 >> 4) & 1U;
        d->sext  = (hw1 >> 8) & 1U;
        d->rn    = hw1 & 15U;
        d->rt    = hw2 >> 12;
        d->wb    = (hw2 & 0x0200U) ? (int32_t)(hw2 & 0xFFU) : -(int32_t)(hw2 & 0xFFU);
        d->len   = 4U;
    } else {
        /* A1: cccc 010P UBWL nnnn tttt iiiiiiiiiiii */
        uint32_t op = hw1 | (hw2 << 16);
        if ((op & 0x0E000000U) != 0x04000000U) return 0;
        if ((op & (1U << 24)) && !(op & (1U << 21))) return 0;
        d->bytes = (op & (1U << 22)) ? 1U : 4U;
        d->load  = (op >> 20) & 1U;
        d->sext  = 0;
        d->rn    = (op >> 16) & 15U;
        d->rt    = (op >> 12) & 15U;
        d->wb    = (op & (1U << 23)) ? (int32_t)(op & 0xFFFU) : -(int32_t)(op & 0xFFFU);
        d->len   = 4U;
    }
    return d->rt != 15U && d->rn != 15U && d->rn != d->rt;
}

/* Advance Thumb-2 IT block state inside SPSR_EL2 after emulating a trapped instruction */
static uint32_t a32_advance_it(uint32_t spsr) {
    if (!(spsr & 0x20U) || !(spsr & 0x0600FC00U)) return spsr;
    uint32_t it = ((spsr >> 8) & 0xFCU) | ((spsr >> 25) & 3U);
    it = (it & 7U) ? ((it & 0xE0U) | ((it << 1) & 0x1FU)) : 0U;
    return (spsr & ~0x0600FC00U) | ((it & 0xFCU) << 8) | ((it & 3U) << 25);
}

/* Fetch 16-bit guest instruction halfword via Stage-1+2 translation (preserves PAR_EL1) */
static int guest_fetch16(uint32_t va, uint32_t *out) {
    uint64_t par, save;
    __asm__ volatile("mrs %0, par_el1" : "=r"(save));
    __asm__ volatile("at s12e1r, %1\n\tisb\n\tmrs %0, par_el1" : "=r"(par) : "r"((uint64_t)va));
    __asm__ volatile("msr par_el1, %0" :: "r"(save));
    if (par & 1ULL) return 0;
    uint64_t pa = (par & 0x0000FFFFFFFFF000ULL) | (va & 0xFFFU);
    /* civac, not cvac: a clean can overwrite newer data on Cortex-A53 (erratum 855873) */
    __asm__ volatile("dc civac, %0\n\tdsb sy" :: "r"(pa & ~63ULL) : "memory");
    *out = *(volatile uint16_t *)pa;
    return 1;
}

struct mmio_op { uint32_t bytes, load, sext, sf, len; uint64_t *rt, *rn, zero; int32_t wb; };

/* Fetch 32-bit AArch64 guest instruction via Stage-1+2 translation (preserves PAR_EL1) */
static int guest_fetch32_a64(uint64_t va, uint32_t *out) {
    uint64_t par, save;
    __asm__ volatile("mrs %0, par_el1" : "=r"(save));
    __asm__ volatile("at s12e1r, %1\n\tisb\n\tmrs %0, par_el1" : "=r"(par) : "r"(va));
    __asm__ volatile("msr par_el1, %0" :: "r"(save));
    if (par & 1ULL) return 0;
    uint64_t pa = (par & 0x0000FFFFFFFFF000ULL) | (va & 0xFFFULL);
    __asm__ volatile("dc civac, %0\n\tdsb sy" :: "r"(pa & ~63ULL) : "memory");
    *out = *(volatile uint32_t *)pa;
    return 1;
}

/* Decode AArch64 ISV=0 loads/stores (pre/post-index LDR/STR, LDUR/STUR, LDAR/STLR) */
static int a64_decode_ls(struct hv_regs *regs, struct mmio_op *op) {
    uint32_t insn = 0;
    if (!guest_fetch32_a64(regs->elr_el2, &insn)) return 0;
    uint32_t size = (insn >> 30) & 3U;
    uint32_t rt   = insn & 31U;
    uint32_t rn   = (insn >> 5) & 31U;
    op->len = 4U;
    op->rn  = 0;
    op->wb  = 0;

    /* LDAR/LDARB/LDARH and STLR/STLRB/STLRH */
    if ((insn & 0x3FBFFC00U) == 0x089FFC00U) {
        op->bytes = 1U << size;
        op->load  = (insn >> 22) & 1U;
        op->sext  = 0;
        op->sf    = (size == 3U) ? 1U : 0U;
        op->rt    = esr_reg_slot(regs, rt, &op->zero);
        return 1;
    }

    /* Load/store register (unscaled, post-index, pre-index) */
    if ((insn & 0x3B200000U) == 0x38000000U) {
        uint32_t mode = (insn >> 10) & 3U;
        uint32_t opc  = (insn >> 22) & 3U;
        if (mode == 2U) return 0; /* unprivileged LDTR/STTR */
        if (opc == 2U && size == 3U) return 0; /* PRFM */
        if (opc == 3U && size >= 2U) return 0;
        op->bytes = 1U << size;
        op->load  = (opc != 0U) ? 1U : 0U;
        op->sext  = (opc >= 2U) ? 1U : 0U;
        op->sf    = (opc == 2U || (opc <= 1U && size == 3U)) ? 1U : 0U;
        op->rt    = esr_reg_slot(regs, rt, &op->zero);
        if (mode == 1U || mode == 3U) {
            if (rn == 31U) return 0;
            int32_t imm9 = (int32_t)((insn >> 12) & 0x1FFU);
            if (imm9 & 0x100) imm9 -= 0x200;
            op->rn = &regs->x[rn];
            op->wb = imm9;
        }
        return 1;
    }

    /* Load/store register (unsigned immediate offset) */
    if ((insn & 0x3B000000U) == 0x39000000U) {
        uint32_t opc = (insn >> 22) & 3U;
        if (opc == 2U && size == 3U) return 0;
        if (opc == 3U && size >= 2U) return 0;
        op->bytes = 1U << size;
        op->load  = (opc != 0U) ? 1U : 0U;
        op->sext  = (opc >= 2U) ? 1U : 0U;
        op->sf    = (opc == 2U || (opc <= 1U && size == 3U)) ? 1U : 0U;
        op->rt    = esr_reg_slot(regs, rt, &op->zero);
        return 1;
    }
    return 0;
}

static int mmio_op_get(struct hv_regs *regs, uint32_t esr, struct mmio_op *op) {
    if (esr & (1U << 24)) {                                 /* ISV == 1: hardware decoded it */
        op->bytes = 1U << ((esr >> 22) & 3U);
        op->load  = !((esr >> 6) & 1U);
        op->sext  = (esr >> 21) & 1U;
        op->sf    = (esr >> 15) & 1U;
        op->len   = ((esr >> 25) & 1U) ? 4U : 2U;
        op->rt    = esr_reg_slot(regs, (esr >> 16) & 0x1FU, &op->zero);
        op->rn    = 0;
        op->wb    = 0;
        return 1;
    }
    if (!(regs->spsr_el2 & 0x10ULL)) return a64_decode_ls(regs, op);
    struct a32_ls d;
    uint32_t hw1, hw2, pc = (uint32_t)regs->elr_el2;
    if (!guest_fetch16(pc, &hw1) || !guest_fetch16(pc + 2U, &hw2)) return 0;
    if (!a32_decode_ls((uint32_t)regs->spsr_el2 & 0x20U, hw1, hw2, &d)) return 0;
    op->bytes = d.bytes; op->load = d.load; op->sext = d.sext; op->sf = 0; op->len = d.len;
    op->rt = a32_reg_slot(regs, d.rt);
    op->rn = a32_reg_slot(regs, d.rn);
    op->wb = d.wb;
    return 1;
}

static void mmio_op_finish64(struct hv_regs *regs, const struct mmio_op *op, uint64_t v) {
    if (op->load) {
        if (op->bytes == 1U) {
            v = op->sext ? (op->sf ? (uint64_t)(int64_t)(int8_t)v  : (uint64_t)(uint32_t)(int32_t)(int8_t)v)  : (v & 0xFFULL);
        } else if (op->bytes == 2U) {
            v = op->sext ? (op->sf ? (uint64_t)(int64_t)(int16_t)v : (uint64_t)(uint32_t)(int32_t)(int16_t)v) : (v & 0xFFFFULL);
        } else if (op->bytes == 4U) {
            v = op->sext ? (uint64_t)(int64_t)(int32_t)v : (v & 0xFFFFFFFFULL);
        }
        *op->rt = v;
    }
    if (op->rn) {
        if (regs->spsr_el2 & 0x10ULL) *op->rn = (uint32_t)(*op->rn + (uint32_t)op->wb);
        else                          *op->rn = (uint64_t)((int64_t)*op->rn + (int64_t)op->wb);
    }
    if (regs->spsr_el2 & 0x10ULL) {
        regs->spsr_el2 = (regs->spsr_el2 & ~0xFFFFFFFFULL) | a32_advance_it((uint32_t)regs->spsr_el2);
    }
    regs->elr_el2 += op->len;
}

static void mmio_op_finish(struct hv_regs *regs, const struct mmio_op *op, uint32_t v) {
    mmio_op_finish64(regs, op, (uint64_t)v);
}

static uint32_t vgic_pop_iar(struct vgic_cpu *c) {
    uint32_t id = 1023U;
    if ((g_vgic.gicd_ctlr & 1U) && (c->gicc_ctlr & 1U)) id = vgic_best(c, 0);
    if (id < VGIC_MAX_IRQS) {
        uint32_t w = id >> 5, b = 1U << (id & 31U);
        c->active[w] |= b;
        *act_word(c, w) |= b;
        if (id < 16U) {         /* one source CPU per IAR read, lowest first */
            uint32_t src = (uint32_t)__builtin_ctz(c->sgi_src[id]);
            c->sgi_src[id] &= (uint8_t)~(1U << src);
            if (c->sgi_src[id] == 0U) c->pending &= ~b;
            id |= src << 10;
        } else {
            *pend_word(c, w) &= ~b;
        }
    }
    vgic_update_self(c);        /* also for 1023: another CPU may have taken the reason for VI */
    return id;
}

static void vgic_eoi(struct vgic_cpu *c, uint32_t val) {
    uint32_t id = val & 0x3FFU;     /* the CPUID field of an SGI is not needed: one is active at a time */
    if (id >= VGIC_MAX_IRQS) return;
    uint32_t w = id >> 5, b = 1U << (id & 31U);
    if (!(c->active[w] & b)) return; /* Ignore EOI of an INTID not active on this CPU */
    c->active[w] &= ~b;
    *act_word(c, w) &= ~b;
    if (*hwa_word(c, w) & b) {
        *hwa_word(c, w) &= ~b;
        vgic_phys_deactivate(c, id);
    }
    if (w != 0U) vgic_update_spi(id);
    vgic_update_self(c);
}

static void vgic_send_sgi(struct vgic_cpu *c, uint32_t val) {
    uint32_t id = val & 0xFU, filter = (val >> 24) & 0x3U, self = 1U << c->id;
    uint32_t all = (1U << HV_MAX_CPUS) - 1U;
    uint32_t to = filter == 0U ? (val >> 16) & all : filter == 1U ? all & ~self : filter == 2U ? self : 0U;
    for (; to; to &= to - 1U) {
        uint32_t t = (uint32_t)__builtin_ctz(to);
        uint32_t st = hv_cpu_state(t);
        if (st == HV_CPU_PARKED) {
            if (filter != 0U) continue; /* broadcasts are not for parked CPUs, see hv_smp.c */
            __atomic_store_n(&g_cpu[t].wake, 1U, __ATOMIC_RELEASE);
            hv_kick(t);             /* parking protocol wake-up: it looks into its mailbox */
        } else if (st == HV_CPU_RUNNING) {
            g_vcpu[t].sgi_src[id] |= (uint8_t)self;
            g_vcpu[t].pending |= 1U << id;
            vgic_update_cpu(t);
        }
    }
}

static uint32_t read_bytes(const uint8_t *p, uint32_t idx, uint32_t n, uint32_t max) {
    uint32_t val = 0;
    for (uint32_t b = 0; b < n && idx + b < max; ++b) val |= (uint32_t)p[idx + b] << (b * 8U);
    return val;
}

static uint32_t vgicd_read(struct vgic_cpu *c, uint32_t off, uint32_t bytes) {
    if (off == 0x000U) return g_vgic.gicd_ctlr;
    if (off == 0x004U) {
        /* GICD_TYPER: ITLinesNumber = (288/32)-1 = 8, CPUNumber = CPUs - 1, SecurityExtn = 0 */
        return 8U | ((HV_MAX_CPUS - 1U) << 5);
    }
    if (off == 0x008U) return 0x0200143BU; /* ARM GIC-400 (GICv2) IIDR */
    if (off >= 0x080U && off < 0x080U + VGIC_WORDS * 4U) {
        uint32_t w = (off - 0x080U) >> 2;
        return w ? g_vgic.igroupr[w] : c->igroupr;
    }
    if (off >= 0x100U && off < 0x100U + VGIC_WORDS * 4U) return *en_word(c, (off - 0x100U) >> 2);
    if (off >= 0x180U && off < 0x180U + VGIC_WORDS * 4U) return *en_word(c, (off - 0x180U) >> 2);
    if (off >= 0x200U && off < 0x200U + VGIC_WORDS * 4U) return *pend_word(c, (off - 0x200U) >> 2);
    if (off >= 0x280U && off < 0x280U + VGIC_WORDS * 4U) return *pend_word(c, (off - 0x280U) >> 2);
    if (off >= 0x300U && off < 0x300U + VGIC_WORDS * 4U) return *act_word(c, (off - 0x300U) >> 2);
    if (off >= 0x400U && off < 0x400U + VGIC_MAX_IRQS) {
        uint32_t idx = off - 0x400U;
        return idx < 32U ? read_bytes(c->prio, idx, bytes, 32U)
                         : read_bytes(g_vgic.prio, idx, bytes, VGIC_MAX_IRQS);
    }
    if (off >= 0x800U && off < 0x820U) {
        /* ITARGETSR0..7 are banked: each byte names the reading CPU. hal.dll gets its CPU ID from here */
        return 0x01010101U * (1U << c->id) & (bytes == 4U ? 0xFFFFFFFFU : (1U << (bytes * 8U)) - 1U);
    }
    if (off >= 0x820U && off < 0x800U + VGIC_MAX_IRQS) {
        return read_bytes(g_vgic.target, off - 0x800U, bytes, VGIC_MAX_IRQS);
    }
    if (off >= 0xC00U && off < 0xC00U + (VGIC_MAX_IRQS / 16U) * 4U) {
        uint32_t w = (off - 0xC00U) >> 2;
        return w < 2U ? c->icfgr[w] : g_vgic.icfgr[w];
    }
    /* GICv2 Peripheral ID registers (0xFD0..0xFFC, GIC-400) */
    if (off == 0xFE8U) return 0x2BU; /* PIDR2: ArchRev = 2 (GICv2) */
    return 0U;
}

static void vgicd_write(struct vgic_cpu *c, uint32_t off, uint32_t val, uint32_t bytes) {
    if (off == 0x000U) {
        g_vgic.gicd_ctlr = val & 0x3U;
        vgic_update_all();
        return;
    }
    if (off >= 0x080U && off < 0x080U + VGIC_WORDS * 4U) {
        uint32_t w = (off - 0x080U) >> 2;
        if (w) g_vgic.igroupr[w] = val;
        else   c->igroupr = val;
        return;
    }
    if (off >= 0x100U && off < 0x100U + VGIC_WORDS * 4U) {
        uint32_t w = (off - 0x100U) >> 2;
        *en_word(c, w) |= val;
        if (w == 0U) {
            /* PPIs 16..31: mirror to this CPU's physical GICR_ISENABLER0 (skip EL2-owned lines) */
            uint32_t ppis = (val & 0xFFFF0000U) & ~g_vgic.owned[0];
            if (ppis) mmio_w32(hv_self()->gicr + GICR_ISENABLER0, ppis);
        } else {
            /* SPIs 32..287: ensure MT_SYSIRQ polarity then mirror to physical GICD */
            uint32_t m = val & ~g_vgic.owned[w];
            while (m) {
                uint32_t bit = (uint32_t)__builtin_ctz(m);
                uint32_t intid = w * 32U + bit;
                mt_sysirq_configure_spi(intid - 32U);
                m &= m - 1U;
            }
            mmio_w32(HV_GICD_BASE + GICD_ISENABLER + w * 4U, val & ~g_vgic.owned[w]);
        }
        __asm__ volatile("dsb sy" ::: "memory");
        if (w) vgic_update_all();
        else   vgic_update_self(c);
        return;
    }
    if (off >= 0x180U && off < 0x180U + VGIC_WORDS * 4U) {
        uint32_t w = (off - 0x180U) >> 2;
        uint32_t mask = (w == 0U) ? (val & 0xFFFF0000U) : val;
        *en_word(c, w) &= ~mask;
        mask &= ~g_vgic.owned[w];
        if (w == 0U) {
            if (mask) mmio_w32(hv_self()->gicr + GICR_ICENABLER0, mask);
        } else {
            if (mask) mmio_w32(HV_GICD_BASE + GICD_ICENABLER + w * 4U, mask);
        }
        __asm__ volatile("dsb sy" ::: "memory");
        vgic_update_self(c);
        return;
    }
    if (off >= 0x200U && off < 0x200U + VGIC_WORDS * 4U) {
        uint32_t w = (off - 0x200U) >> 2;
        *pend_word(c, w) |= (w == 0U) ? (val & 0xFFFF0000U) : val;  /* SGIs only through SGIR */
        if (w) vgic_update_all();
        else   vgic_update_self(c);
        return;
    }
    if (off >= 0x280U && off < 0x280U + VGIC_WORDS * 4U) {
        uint32_t w = (off - 0x280U) >> 2;
        *pend_word(c, w) &= ~((w == 0U) ? (val & 0xFFFF0000U) : val);
        vgic_update_self(c);
        return;
    }
    if (off >= 0x400U && off < 0x400U + VGIC_MAX_IRQS) {
        uint32_t idx = off - 0x400U;
        for (uint32_t b = 0; b < bytes && idx + b < VGIC_MAX_IRQS; ++b) {
            *prio_of(c, idx + b) = (uint8_t)((val >> (b * 8U)) & 0xF8U);
        }
        if (idx >= 32U) vgic_update_all();
        else            vgic_update_self(c);
        return;
    }
    if (off >= 0x800U && off < 0x800U + VGIC_MAX_IRQS) {
        uint32_t idx = off - 0x800U;
        for (uint32_t b = 0; b < bytes && idx + b < VGIC_MAX_IRQS; ++b) {
            uint32_t id = idx + b;
            if (id < 32U) continue;
            g_vgic.target[id] = (uint8_t)((val >> (b * 8U)) & ((1U << HV_MAX_CPUS) - 1U));
            vgic_route_spi(id);
        }
        vgic_update_all();
        return;
    }
    if (off >= 0xC00U && off < 0xC00U + (VGIC_MAX_IRQS / 16U) * 4U) {
        uint32_t w = (off - 0xC00U) >> 2;
        if (w < 2U) {
            c->icfgr[w] = val;
        } else {
            g_vgic.icfgr[w] = val;
            mmio_w32(HV_GICD_BASE + GICD_ICFGR + w * 4U, val);
        }
        return;
    }
    if (off == 0xF00U) vgic_send_sgi(c, val); /* GICD_SGIR */
}

static uint32_t vgicc_read(struct vgic_cpu *c, uint32_t off) {
    switch (off) {
    case 0x000U: return c->gicc_ctlr;
    case 0x004U: return c->gicc_pmr;
    case 0x008U: return c->gicc_bpr;
    case 0x00CU: return vgic_pop_iar(c);
    case 0x014U: { uint32_t p = vgic_running_prio(c); return p > 0xFFU ? 0xFFU : p; }
    case 0x018U: {
        uint32_t id = vgic_best(c, 1);
        return id < 16U ? id | (uint32_t)__builtin_ctz(c->sgi_src[id]) << 10 : id;
    }
    case 0x0FCU: return 0x0202143BU; /* ARM GIC-400 GICv2 CPU Interface IIDR */
    default:     return 0U;
    }
}

static void vgicc_write(struct vgic_cpu *c, uint32_t off, uint32_t val) {
    switch (off) {
    case 0x000U:
        c->gicc_ctlr = val & 0x7U;
        vgic_update_self(c);
        break;
    case 0x004U:
        c->gicc_pmr = val & 0xFFU;
        vgic_update_self(c);
        break;
    case 0x008U:
        c->gicc_bpr = val & 0x7U;
        break;
    case 0x010U:  /* GICC_EOIR */
    case 0x1000U: /* GICC_DIR */
        vgic_eoi(c, val);
        break;
    default:
        break;
    }
}

/* Generic trapped load/store emulator for xHCI shim, vTouch, and virtual SDHCI (supports 1/2/4/8-byte!) */
int hv_mmio_emulate(struct hv_regs *regs, uint32_t esr, uint32_t off, hv_rd_fn rd, hv_wr_fn wr) {
    struct mmio_op op;
    uint64_t v = 0;
    if (!mmio_op_get(regs, esr, &op)) return 0;
    if (op.bytes == 8U) {
        if (op.load) {
            v = (uint64_t)rd(off, 4U) | ((uint64_t)rd(off + 4U, 4U) << 32);
        } else {
            uint64_t w = *op.rt;
            wr(off, (uint32_t)w, 4U);
            wr(off + 4U, (uint32_t)(w >> 32), 4U);
        }
        mmio_op_finish64(regs, &op, v);
        return 1;
    }
    if (op.load) v = rd(off, op.bytes);
    else         wr(off, (uint32_t)*op.rt, op.bytes);
    mmio_op_finish64(regs, &op, v);
    return 1;
}

int hv_vgic_mmio(struct hv_regs *regs, uint64_t ipa, uint32_t esr) {
    int is_gicd = (ipa >= VGICD_IPA && ipa < VGICD_IPA + 0x10000ULL);
    int is_gicc = (ipa >= VGICC_IPA && ipa < VGICC_IPA + 0x2000ULL);
    if (!is_gicd && !is_gicc) return 0;

    struct mmio_op op;
    if (!mmio_op_get(regs, esr, &op)) return 0;

    struct vgic_cpu *c = vgic_self();
    uint32_t v = op.load ? 0U : (uint32_t)*op.rt;
    hv_lock(&g_vlock);
    g_vgic.stat_mmio_traps++;
    if (op.load) {
        v = is_gicd ? vgicd_read(c, (uint32_t)(ipa - VGICD_IPA), op.bytes)
                    : vgicc_read(c, (uint32_t)(ipa - VGICC_IPA));
    } else {
        if (is_gicd) vgicd_write(c, (uint32_t)(ipa - VGICD_IPA), v, op.bytes);
        else         vgicc_write(c, (uint32_t)(ipa - VGICC_IPA), v);
    }
    hv_unlock(&g_vlock);
    mmio_op_finish(regs, &op, v);
    return 1;
}

void hv_vgic_get_stats(uint32_t *mmio_traps, uint32_t *phys_irqs, uint32_t *virt_injects) {
    if (mmio_traps)   *mmio_traps   = g_vgic.stat_mmio_traps;
    if (phys_irqs)    *phys_irqs    = g_vgic.stat_phys_irqs;
    if (virt_injects) *virt_injects = g_vgic.stat_virt_injects;
}
