/* hv_vtouch.h - touch screen: shared EL2 timer, GT9110 driver, virtual xHCI with a HID digitizer */
#ifndef HV_VTOUCH_H
#define HV_VTOUCH_H
#include "hv_dev.h"

#ifdef HV_HOST_TEST                     /* one thread, no AArch64 */
typedef int hv_lock_t;
#define hv_lock(l)      ((void)(l))
#define hv_unlock(l)    ((void)(l))
#endif

/* 8 and 16 bit access, missing in hv_dev.h */
#ifndef HV_HOST_TEST
static inline void wr16(uint64_t a, uint32_t v) { *(volatile uint16_t *)a = (uint16_t)v; }
static inline uint32_t rd16(uint64_t a) { return *(volatile uint16_t *)a; }
static inline void wr8(uint64_t a, uint32_t v) { *(volatile uint8_t *)a = (uint8_t)v; }
#endif

/* ---- hv_timer.c: CNTHP (INTID 26) shared by several users ---- */
enum { HV_TMR_VSDHCI = 0, HV_TMR_TOUCH = 1, HV_TMR_COUNT };
void hv_timer_init(void);
void hv_timer_arm(uint32_t slot, uint32_t us);
void hv_timer_cancel(uint32_t slot);
void hv_timer_irq(void);

/* ---- hv_vgic.c: an INTID that exists only in the virtual GIC ---- */
void hv_vgic_own_virtual(uint32_t intid);

/* ---- one touch frame, panel coordinates, portrait ---- */
#define VT_MAX_CONTACTS 5U              /* what the panel's GT9110 configuration reports */
#define VT_W            800U
#define VT_H            1280U
struct vt_point { uint32_t id, x, y; };
struct vt_frame { uint32_t n, time; struct vt_point p[VT_MAX_CONTACTS]; };   /* time: 100 us units */

/* ---- hv_gt9110.c ---- */
void hv_gt9110_start(void);
void hv_gt9110_stop(void);
void hv_gt9110_timer(void);

/* ---- hv_vtouch_xhci.c ---- */
extern hv_lock_t hv_vt_lock;            /* virtual xHCI, HID queue and GT9110 state machine together */
enum { VT_MODE_TOUCH = 0, VT_MODE_MOUSE = 1 };
void hv_vtouch_init(void);
int  hv_vtouch_mmio(struct hv_regs *regs, uint64_t ipa, uint32_t esr);
void hv_vtouch_frame(const struct vt_frame *f);
void hv_vtouch_toggle_mode(void);
void hv_vtouch_key_report(uint8_t mod, uint8_t key);

/* ---- hv_osk.c: EL2 always-on-top DISP_OVL0 Layer 3 on-screen keyboard ---- */
void hv_osk_init(void);
void hv_osk_set_ready(int ready);
void hv_osk_filter(struct vt_frame *f);
#endif
