/*
 * hv_accel.c - mCube MC3416 3-axis accelerometer on I2C2 (0x11009000, addr 0x4C)
 *
 * Ported directly from Linux 7.4 drivers/iio/accel/mc3416.c and mt8168-amazon-onyx-2g.dts:
 *   - I2C2: 0x11009000, clock IFR_CG3_CLR bit 26 (0x100010C4), GPIO 61 SDA2 / GPIO 62 SCL2 (mode 1)
 *   - Supply: MT6357 VIO28 (0x1944 bit 0)
 *   - Settings: +-8g (4096 LSB/g), 2048 Hz internal rate, LPF div16 (128 Hz)
 *   - Mount matrix (onyx): x = -raw_y, y = -raw_x, z = -raw_z (matches Windows HID Sensor axes)
 */
#include "hv_vtouch.h"

#ifndef HV_QEMU_TEST

#define TOP_CLK_UPDATE  0x10000004ULL
#define TOP_CFG7_SET    0x100000B4ULL
#define TOP_CFG7_CLR    0x100000B8ULL
#define IFR_CG3_CLR     0x100010C4ULL       /* bit 26 = CLK_IFR_I2C2_AXI */
#define GPIO_MODE(p)    (0x100051E0ULL + ((p) / 10U) * 0x10U)

#define MT6357_VIO28_CON0   0x1944U

#define I2C2            0x11009000ULL
#define I2_DATA         (I2C2 + 0x00U)
#define I2_SLAVE        (I2C2 + 0x04U)
#define I2_MASK         (I2C2 + 0x08U)
#define I2_STAT         (I2C2 + 0x0CU)
#define I2_CONTROL      (I2C2 + 0x10U)
#define I2_XLEN         (I2C2 + 0x14U)
#define I2_XACLEN       (I2C2 + 0x18U)
#define I2_DELAY        (I2C2 + 0x1CU)
#define I2_TIMING       (I2C2 + 0x20U)
#define I2_START        (I2C2 + 0x24U)
#define I2_EXTCONF      (I2C2 + 0x28U)
#define I2_FIFOCLR      (I2C2 + 0x38U)
#define I2_IOCFG        (I2C2 + 0x40U)
#define I2_HS           (I2C2 + 0x48U)
#define I2_SOFTRST      (I2C2 + 0x50U)
#define I2_DCM          (I2C2 + 0x54U)
#define I2_XLENAUX      (I2C2 + 0x6CU)
#define I2_CLKDIV       (I2C2 + 0x70U)
#define I2_HLRATIO      (I2C2 + 0x74U)

/* MC3416 registers */
#define MC_INTR_CTRL    0x06U
#define MC_MODE         0x07U
#define MC_MODE_WAKE    0x41U
#define MC_MODE_STANDBY 0x43U
#define MC_SR           0x08U
#define MC_SR_2048HZ    0x05U
#define MC_XOUT_L       0x0DU
#define MC_CHIP_ID      0x18U
#define MC_ID_VAL       0xA0U
#define MC_RANGE        0x20U
#define MC_RANGE_8G_LPF ((2U << 4) | 9U)    /* +-8g, LPF rate/16 (128 Hz) */

#define ACCEL_POLL_US   100000U             /* 10 Hz (100 ms) */

static struct {
    hv_lock_t lock;
    uint8_t   addr;
    uint32_t  ready;
    uint32_t  errors;
    int16_t   lx, ly, lz;
} ac;

static void udelay(uint32_t us)
{
    uint64_t end = hv_cntpct() + (uint64_t)us * 13ULL;
    while (hv_cntpct() < end) {
        __asm__ volatile("yield");
    }
}

static void gpio_set_mode(uint32_t pin, uint32_t mode)
{
    uint32_t shift = (pin % 10U) * 3U;
    uint32_t v = rd32(GPIO_MODE(pin));
    v = (v & ~(7U << shift)) | ((mode & 7U) << shift);
    wr32(GPIO_MODE(pin), v);
}

static void i2c2_init(void)
{
    wr32(TOP_CFG7_CLR, 0x87U);
    wr32(TOP_CFG7_SET, 0x02U);              /* univpll3_d2 = 124.8 MHz */
    wr32(TOP_CLK_UPDATE, 1U << 28);
    wr32(IFR_CG3_CLR, 1U << 26);            /* I2C2 clock on */
    gpio_set_mode(61U, 1U);                 /* SDA2 */
    gpio_set_mode(62U, 1U);                 /* SCL2 */
    wr16(I2_SOFTRST, 1U);
    udelay(50U);
    wr16(I2_IOCFG,   0x0003U);
    wr16(I2_DCM,     0U);                   /* no clock gating, matching hv_gt9110.c & Linux */
    wr16(I2_CLKDIV,  4U);
    wr16(I2_TIMING,  0x0418U);
    wr16(I2_HS,      0U);
    wr16(I2_HLRATIO, 0x00C3U);
    wr16(I2_EXTCONF, 0x8001U);
    wr16(I2_DELAY,   2U);
    wr16(I2_MASK,    0U);
    hv_dsb();
}

static int i2c2_xfer(uint8_t addr, const uint8_t *w, uint32_t wlen, uint8_t *r, uint32_t rlen)
{
    wr16(I2_STAT, 0x1FU);
    wr16(I2_FIFOCLR, 1U);
    wr16(I2_SLAVE, (uint32_t)addr << 1);
    wr16(I2_CONTROL, rlen ? 0x003AU : 0x0028U);
    wr16(I2_XLEN, wlen);
    wr16(I2_XLENAUX, rlen);
    wr16(I2_XACLEN, rlen ? 2U : 1U);
    for (uint32_t i = 0; i < wlen; ++i) wr16(I2_DATA, w[i]);
    wr16(I2_START, 1U);

    uint32_t st = 0;
    uint64_t end = hv_cntpct() + 3000ULL * 13ULL;
    while (hv_cntpct() < end) {
        st = rd16(I2_STAT);
        if (st & 0x000FU) break;
    }
    if ((st & 0x000FU) != 0x0001U) {
        wr16(I2_STAT, 0x1FU);
        i2c2_init();
        return 0;
    }
    for (uint32_t i = 0; i < rlen; ++i) r[i] = (uint8_t)rd16(I2_DATA);
    wr16(I2_STAT, 0x1FU);
    return 1;
}

static int mc_rd(uint8_t addr, uint8_t reg, uint8_t *buf, uint32_t len)
{
    return i2c2_xfer(addr, &reg, 1U, buf, len);
}

static int mc_wr(uint8_t addr, uint8_t reg, uint8_t val)
{
    uint8_t b[2] = { reg, val };
    return i2c2_xfer(addr, b, 2U, NULL, 0U);
}

static int mc_start(uint8_t addr)
{
    uint8_t sr = 0;
    if (!mc_wr(addr, MC_MODE, MC_MODE_STANDBY)) return 0;
    if (!mc_rd(addr, MC_SR, &sr, 1U)) return 0;
    if (!mc_wr(addr, MC_SR, (uint8_t)((sr & ~0x07U) | MC_SR_2048HZ))) return 0;
    if (!mc_wr(addr, MC_RANGE, MC_RANGE_8G_LPF)) return 0;
    if (!mc_wr(addr, MC_INTR_CTRL, 0x00U)) return 0;
    if (!mc_wr(addr, MC_MODE, MC_MODE_WAKE)) return 0;
    return 1;
}

static int16_t clamp_mg(int32_t v)
{
    if (v > 8000) return 8000;
    if (v < -8000) return -8000;
    return (int16_t)v;
}

void hv_accel_init(void)
{
    /* Ensure VIO28 sensor rail is enabled */
    hv_pwrap_update(MT6357_VIO28_CON0, 0x0001U, 0x0001U);
    udelay(5000U);

    i2c2_init();

    static const uint8_t addrs[2] = { 0x4CU, 0x6CU };
    uint8_t id = 0;
    ac.ready = 0U;
    for (uint32_t i = 0; i < 2U; ++i) {
        if (mc_rd(addrs[i], MC_CHIP_ID, &id, 1U) && id == MC_ID_VAL) {
            ac.addr = addrs[i];
            if (mc_start(ac.addr)) {
                ac.ready = 1U;
            }
            break;
        }
    }

    if (ac.ready) {
        hv_puts(COL_GREEN, "  [EL2] MC3416 3-axis accelerometer ready @ I2C2 0x");
        hv_puthex(COL_WHITE, ac.addr, 2);
        hv_puts(COL_WHITE, "\n");
        hv_timer_arm(HV_TMR_ACCEL, ACCEL_POLL_US);
    } else {
        hv_puts(COL_YELLOW, "  [EL2] WARN: MC3416 accelerometer not detected on I2C2\n");
    }
}

void hv_accel_timer(void)
{
    uint8_t b[6] = { 0 };
    int ok = 0;

    hv_lock(&ac.lock);
    if (ac.ready) {
        ok = mc_rd(ac.addr, MC_XOUT_L, b, 6U);
        if (!ok) {
            if (++ac.errors >= 5U) {
                ac.errors = 0U;
                i2c2_init();
                mc_start(ac.addr);
            }
        } else {
            ac.errors = 0U;
        }
    }
    hv_unlock(&ac.lock);

    if (ok) {
        int32_t rx = (int16_t)((uint16_t)b[0] | ((uint16_t)b[1] << 8));
        int32_t ry = (int16_t)((uint16_t)b[2] | ((uint16_t)b[3] << 8));
        int32_t rz = (int16_t)((uint16_t)b[4] | ((uint16_t)b[5] << 8));

        /* Apply Fire HD 8 mount-matrix: x = -ry, y = -rx, z = -rz; 4096 LSB = 1000 mG */
        int16_t mx = clamp_mg((-ry * 1000) / 4096);
        int16_t my = clamp_mg((-rx * 1000) / 4096);
        int16_t mz = clamp_mg((-rz * 1000) / 4096);
        ac.lx = mx; ac.ly = my; ac.lz = mz;
        hv_vtouch_accel(mx, my, mz);
    }

    if (ac.ready) {
        hv_timer_arm(HV_TMR_ACCEL, ACCEL_POLL_US);
    }
}

void hv_accel_get_xyz(int16_t *x, int16_t *y, int16_t *z, uint32_t *ready)
{
    if (x) *x = ac.lx;
    if (y) *y = ac.ly;
    if (z) *z = ac.lz;
    if (ready) *ready = ac.ready;
}

#else
void hv_accel_init(void) {}
void hv_accel_timer(void) {}
void hv_accel_get_xyz(int16_t *x, int16_t *y, int16_t *z, uint32_t *ready)
{
    if (x) *x = 0;
    if (y) *y = 0;
    if (z) *z = 0;
    if (ready) *ready = 0;
}
#endif
