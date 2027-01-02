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
enum { HV_TMR_VSDHCI = 0, HV_TMR_TOUCH = 1, HV_TMR_THERMAL = 2, HV_TMR_ACCEL = 3, HV_TMR_AUDIO = 4, HV_TMR_USB = 5, HV_TMR_COUNT };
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
void hv_vtouch_consumer(uint8_t bits);
void hv_vtouch_sysctrl(uint8_t bits);
void hv_vtouch_accel(int16_t mg_x, int16_t mg_y, int16_t mg_z);
void hv_vtouch_audio_timer(void);
void hv_vtouch_audio_diag(uint32_t *cfg_ok, uint32_t *db_cnt, uint32_t *last_trb, uint32_t *last_err);
int  hv_vtouch_cdc_kick(void);
void hv_vtouch_cdc_diag(uint32_t *cfg, uint32_t *dtr_rts, uint32_t *rx_bytes, uint32_t *tx_bytes);

/* ---- hv_osk.c: EL2 always-on-top DISP_OVL0 Layer 3 on-screen keyboard ---- */
void hv_osk_init(void);
void hv_osk_set_ready(int ready);
void hv_osk_filter(struct vt_frame *f);
void hv_osk_refresh_bar(void);
void hv_osk_refresh_bar_locked(void);

/* ---- hv_cpufreq.c: EL2 2.0 GHz boost, thermal throttle, & shared PWRAP ---- */
int      hv_pwrap_read(uint16_t adr, uint16_t *out);
int      hv_pwrap_write(uint16_t adr, uint16_t val);
int      hv_pwrap_update(uint16_t adr, uint16_t mask, uint16_t val);
void     hv_cpufreq_init(void);
void     hv_cpufreq_timer(void);
uint32_t hv_cpufreq_get_mhz(void);
int32_t  hv_cpufreq_get_temp_c(void);
void     hv_cpufreq_set_standby(int standby);
int      hv_cpufreq_set_target(uint32_t mhz, uint32_t vproc_mv);
void     hv_cpufreq_get_voltages(uint32_t *vproc_mv, uint32_t *vsram_mv, uint32_t *vcore_mv);
int      hv_vcore_set_mv(uint32_t mv);
uint32_t hv_pll_read_mhz(uint64_t con1_addr);
int      hv_bus_set_mm(uint32_t mhz);
int      hv_bus_set_main(uint32_t mhz);
int      hv_bus_set_msdc(uint32_t mhz);

/* ---- hv_vbus.c: Safe default-OFF toggleable USB-C OTG 5V VBUS & shared I2C0 ---- */
enum { HV_VBUS_OFF = 0, HV_VBUS_ON = 1, HV_VBUS_BLOCKED_EXT5V = 2 };
void hv_vbus_init(void);
int  hv_vbus_toggle(void);
void hv_vbus_off(void);
int  hv_vbus_get_state(void);
int  hv_vbus_poll(void);
void hv_chg_maintain(void);
int  hv_chg_set_aicr_ma(uint32_t ma);
void hv_chg_get_diag(uint8_t *pmu_out, uint8_t *tcpc_out, uint32_t *aicr_ma);
int  hv_i2c0_rd_n(uint8_t dev, uint8_t reg, uint8_t *buf, uint32_t len);
int  hv_i2c0_rd(uint8_t dev, uint8_t reg, uint8_t *val);
int  hv_i2c0_wr_n(uint8_t dev, const uint8_t *buf, uint32_t len);
int  hv_i2c0_wr(uint8_t dev, uint8_t reg, uint8_t val);
int  hv_i2c0_upd(uint8_t dev, uint8_t reg, uint8_t mask, uint8_t val);

/* ---- hv_ec.c: EL2 Platform EC (ACPI Battery/AC + MT6370 WLED Backlight) ---- */
void     hv_ec_init(void);
int      hv_ec_poll(void);
int      hv_ec_mmio(struct hv_regs *regs, uint64_t ipa, uint32_t esr);
void     hv_ec_set_bl_raw(uint32_t raw);
void     hv_ec_set_bl_pct(uint32_t pct);
void     hv_ec_step_bl(int32_t delta_pct);
uint32_t hv_ec_get_bat_pct(void);
uint32_t hv_ec_get_ac_online(void);
uint32_t hv_ec_get_bl_pct(void);
uint32_t hv_ec_get_bat_mv(void);
int32_t  hv_ec_get_bat_ma(void);

/* ---- hv_accel.c: MC3416 3-axis accelerometer on I2C2 (0x4C) ---- */
void hv_accel_init(void);
void hv_accel_timer(void);
void hv_accel_get_xyz(int16_t *x, int16_t *y, int16_t *z, uint32_t *ready);

/* ---- hv_audio.c: MT8168 AFE DL1 + MT6357 Codec (48 kHz 16-bit Stereo) ---- */
enum { HV_AUD_OUT_SPK = 0, HV_AUD_OUT_HP = 1 };
void     hv_audio_init(void);
void     hv_audio_start(void);
void     hv_audio_stop(void);
void     hv_audio_shutdown(void);
int      hv_audio_can_accept(uint32_t bytes);
void     hv_audio_write(const uint8_t *pcm, uint32_t len);
void     hv_audio_set_mute(uint32_t mute);
uint32_t hv_audio_get_mute(void);
void     hv_audio_set_vol(int16_t db88);
int16_t  hv_audio_get_vol(void);
uint32_t hv_audio_toggle_output(void);
uint32_t hv_audio_get_output(void);
uint32_t hv_audio_is_streaming(void);
uint32_t hv_audio_get_rx_pkts(void);
uint32_t hv_audio_get_nz_pkts(void);
uint32_t hv_audio_get_boot_delta(void);
void     hv_audio_diag_beep(void);
/* ---- hv_connsys.c: MT8168/MT6631 Connsys MCU boot, patch & RF calibration ---- */
int  hv_connsys_boot(uint64_t stage_pa, uint32_t *out_adie);
void hv_connsys_get_status(int32_t *rc, uint32_t *adie, uint32_t *tried);
void hv_connsys_get_bt_handoff(uint32_t *seq_ack_flags, int32_t *bt_rc, uint32_t *adie);

/* ---- hv_usb_cdc.c: EL2 MT8168 MTU3 HS Dual CDC-ACM Gadget & shared rings ---- */
void     hv_usb_cdc_init(void);
void     hv_usb_cdc_set_host_mode(int host);
void     hv_usb_cdc_stop(void);
void     hv_usb_cdc_phys_irq(void);
void     hv_usb_cdc_timer(void);
int      hv_usb_cdc_mmio(struct hv_regs *regs, uint64_t ipa, uint32_t esr);
uint32_t hv_usb_cdc_h2g_avail(void);
uint32_t hv_usb_cdc_h2g_read(uint8_t *dst, uint32_t len);
uint32_t hv_usb_cdc_g2h_space(void);
uint32_t hv_usb_cdc_g2h_write(const uint8_t *src, uint32_t len);
#endif
