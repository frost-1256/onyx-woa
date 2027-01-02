/* hv_timer.c - one hypervisor timer (CNTHP, INTID 26) for several one-shot deadlines
 *
 * SMP: the deadlines are shared, but CNTHP and its interrupt exist once per CPU. Whoever changes
 * the list programs its own timer to the earliest deadline, so each deadline is covered by at
 * least one CPU. Two CPUs may wake for the same one; the first takes it, the other finds nothing.
 */
#include "hv_vtouch.h"

static uint64_t deadline[HV_TMR_COUNT];         /* CNTPCT value, 0 = not armed */
static hv_lock_t t_lock;                        /* never held while a user's handler runs */

static void program(void)
{
    uint64_t next = 0;
    for (uint32_t i = 0; i < HV_TMR_COUNT; ++i) {
        if (deadline[i] && (!next || deadline[i] < next)) next = deadline[i];
    }
#ifdef HV_HOST_TEST
    host_cnthp(next);
#else
    if (next) {
        __asm__ volatile("msr cnthp_cval_el2, %0\n\tmsr cnthp_ctl_el2, %1\n\tisb"
                         :: "r"(next), "r"(1ULL));
    } else {
        __asm__ volatile("msr cnthp_ctl_el2, xzr\n\tisb");
    }
#endif
}

void hv_timer_arm(uint32_t slot, uint32_t us)
{
    hv_lock(&t_lock);
    deadline[slot] = hv_cntpct() + (uint64_t)us * 13U;      /* 13 MHz */
    program();
    hv_unlock(&t_lock);
}

void hv_timer_cancel(uint32_t slot)
{
    hv_lock(&t_lock);
    deadline[slot] = 0;
    program();
    hv_unlock(&t_lock);
}

void hv_timer_irq(void)
{
    uint32_t due = 0;
    hv_lock(&t_lock);
    uint64_t now = hv_cntpct();
    for (uint32_t i = 0; i < HV_TMR_COUNT; ++i) {
        if (!deadline[i] || deadline[i] > now) continue;
        deadline[i] = 0;
        due |= 1U << i;
    }
    program();
    hv_unlock(&t_lock);
    /* These take their device lock and usually arm the timer again */
    if (due & (1U << HV_TMR_VSDHCI))  hv_vsdhci_timer_irq();
    if (due & (1U << HV_TMR_TOUCH))   hv_gt9110_timer();
    if (due & (1U << HV_TMR_THERMAL)) hv_cpufreq_timer();
    if (due & (1U << HV_TMR_ACCEL))   hv_accel_timer();
    if (due & (1U << HV_TMR_AUDIO))   hv_vtouch_audio_timer();
    if (due & (1U << HV_TMR_USB))     hv_usb_cdc_timer();
}

void hv_timer_init(void)
{
    for (uint32_t i = 0; i < HV_TMR_COUNT; ++i) deadline[i] = 0;
    program();
    hv_vgic_own_phys(26U);
}
