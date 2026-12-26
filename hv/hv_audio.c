/*
 * hv_audio.c - MT8168 AFE (DL1 -> INT ADDA) + MT6357 Codec + Speaker/Headphone Amp
 *
 * Drives the Fire HD 8 (2020 / onyx) audio hardware at 48 kHz 16-bit Stereo PCM from EL2,
 * fed by the virtual USB Audio Class 1.0 (UAC1) Isochronous OUT endpoint in hv_vtouch_xhci.c
 * (Windows built-in usbaudio.sys, zero Windows kernel drivers required!).
 *
 * Signal path (matching Linux 7.4 mainline + amazon-onyx.conf):
 *   dl1_ring (64 KiB EL2 RAM) -> AFE DL1 (0x11220000) -> O03_I05 / O04_I06
 *   -> INT ADDA (AUD_MOSI GPIO 49..52) -> MT6357 DACL/DACR -> HPL/HPR (0 dB)
 *   -> External Speaker Amp (GPIO 69/71=LOW 11dB, GPIO 75 5V -> 1ms -> GPIO 68 EN -> 55ms)
 *   or External Headphone Amp (GPIO 76 apa-sdn = HIGH, GPIO 127 CTIA = HIGH).
 */
#include "hv_vtouch.h"

#ifndef HV_QEMU_TEST

/* APMIXEDSYS APLL2 (196.608 MHz -> apll2_d8 = 24.576 MHz for 48 kHz AFE 24M domain) */
#define APM_AP_PLL_CON1         0x1000C00CULL   /* bit 5 = APLL2 tuner enable */
#define APM_APLL2_TUNER_CON0    0x1000C04CULL   /* PCW + 1 */
#define APM_APLL2_CON0          0x1000C360ULL   /* bit 0 = BASE_EN */
#define APM_APLL2_CON1          0x1000C364ULL   /* [26:24]=postdiv, bit 31=PCW_CHG */
#define APM_APLL2_CON2          0x1000C368ULL   /* 32-bit PCW (8 int + 24 frac) */
#define APM_APLL2_PWR_CON0      0x1000C370ULL   /* bit 0=PWR_ON, bit 1=ISO_EN */
#define APLL2_PCW_196M608       0x3C7EA932U     /* 196.608 MHz * 8 / 26 MHz * 2^24 */

/* TOPCKGEN / INFRACFG / SCPSYS / GPIO */
#define TOP_CLK_UPDATE          0x10000004ULL
#define TOP_CLK_CFG3_SET        0x10000074ULL   /* audio_sel [25:24], gate 31, update 15 */
#define TOP_CLK_CFG3_CLR        0x10000078ULL
#define TOP_CLK_CFG4_SET        0x10000084ULL   /* aud_intbus_sel [1:0], aud_2_sel [16], gate 7/23, upd 16/18 */
#define TOP_CLK_CFG4_CLR        0x10000088ULL
#define TOP_CLK_CFG5_SET        0x10000094ULL   /* aud_engen2_sel [1:0], gate 7, update 20 */
#define TOP_CLK_CFG5_CLR        0x10000098ULL

#define IFR_CG3_CLR             0x1000108CULL   /* bit 25 = CLK_IFR_AUDIO */
#define IFR_CG4_CLR             0x100010A8ULL   /* bit 4  = CLK_IFR_AUD_26M_BK */
#define IFR_PROT1_CLR           0x100012ACULL   /* bits 27, 28 = AUDIO bus protection */

#define SPM_PWR_STATUS          0x10006180ULL   /* bit 24 = PWR_STATUS_AUDIO */
#define SPM_PWR_STATUS_2ND      0x10006184ULL
#define SPM_AUD_PWR_CON         0x10006314ULL

#define GPIO_DOUT_SET(p)        (0x100050A4ULL + ((p) / 32U) * 0x10U)
#define GPIO_DOUT_CLR(p)        (0x100050A8ULL + ((p) / 32U) * 0x10U)
#define GPIO_DIR_SET(p)         (0x10005144ULL + ((p) / 32U) * 0x10U)
#define GPIO_MODE(p)            (0x100051E0ULL + ((p) / 10U) * 0x10U)
#define GPIO_DRV_49_56          0x10005720ULL   /* [25:24] drive strength for GPIO 49..56 */

/* MT8168 AFE (0x11220000) */
#define AFE_BASE                0x11220000ULL
#define AUDIO_TOP_CON0          (AFE_BASE + 0x0000U)
#define AFE_DAC_CON0            (AFE_BASE + 0x0010U)
#define AFE_DAC_CON1            (AFE_BASE + 0x0014U)
#define AFE_CONN3               (AFE_BASE + 0x002CU)
#define AFE_CONN4               (AFE_BASE + 0x0030U)
#define AFE_I2S_CON1            (AFE_BASE + 0x0034U)
#define AFE_DL1_BASE            (AFE_BASE + 0x0040U)
#define AFE_DL1_CUR             (AFE_BASE + 0x0044U)
#define AFE_DL1_END             (AFE_BASE + 0x0048U)
#define AFE_MEMIF_MSB           (AFE_BASE + 0x00CCU)
#define AFE_ADDA_DL_SRC2_CON0   (AFE_BASE + 0x0108U)
#define AFE_ADDA_DL_SRC2_CON1   (AFE_BASE + 0x010CU)
#define AFE_ADDA_UL_DL_CON0     (AFE_BASE + 0x0124U)
#define AFE_ADDA_PREDIS_CON0    (AFE_BASE + 0x0260U)
#define AFE_ADDA_PREDIS_CON1    (AFE_BASE + 0x0264U)
#define AFE_MEMIF_PBUF_SIZE     (AFE_BASE + 0x03D8U)
#define AFE_APLL_TUNER_CFG1     (AFE_BASE + 0x03F4U)
#define AFE_CONN_24BIT          (AFE_BASE + 0x0AA4U)
#define AFE_CONN_24BIT_1        (AFE_BASE + 0x0B70U)
#define AFE_ADDA_DL_SDM_DCCOMP  (AFE_BASE + 0x0C50U)
#define AFE_HD_ENGEN_ENABLE     (AFE_BASE + 0x0DD0U)

/* MT6357 Audio Codec PWRAP registers */
#define MT6357_GPIO_DIR0        0x0088U
#define MT6357_GPIO_MODE2_SET   0x00B8U
#define MT6357_GPIO_MODE2_CLR   0x00BAU
#define MT6357_DCXO_CW14        0x07ACU
#define MT6357_LDO_VAUD28_CON0  0x1930U
#define MT6357_AUD_TOP_CKPDN    0x208CU
#define MT6357_AUDNCP_CON0      0x20B4U
#define MT6357_AUDNCP_CON1      0x20B6U
#define MT6357_AUDNCP_CON2      0x20B8U
#define MT6357_AUDNCP_CON3      0x20BAU
#define MT6357_AUDNCP_CON4      0x20BCU
#define MT6357_AFE_UL_DL_CON0   0x2108U
#define MT6357_AFE_DL_SRC2_L    0x210AU
#define MT6357_AFE_TOP_CON0     0x2110U
#define MT6357_AUDIO_TOP_CON0   0x2112U
#define MT6357_AFUNC_AUD_CON0   0x2116U
#define MT6357_AFUNC_AUD_CON2   0x211AU
#define MT6357_AFE_SGEN_CFG0    0x2140U
#define MT6357_AUDENC_ANA_CON6  0x2194U
#define MT6357_AUDDEC_ANA_CON0  0x2208U
#define MT6357_AUDDEC_ANA_CON1  0x220AU
#define MT6357_AUDDEC_ANA_CON2  0x220CU
#define MT6357_AUDDEC_ANA_CON3  0x220EU
#define MT6357_AUDDEC_ANA_CON4  0x2210U
#define MT6357_AUDDEC_ANA_CON6  0x2214U
#define MT6357_AUDDEC_ANA_CON7  0x2216U
#define MT6357_AUDDEC_ANA_CON10 0x221CU
#define MT6357_AUDDEC_ANA_CON11 0x221EU
#define MT6357_AUDDEC_ANA_CON12 0x2220U
#define MT6357_AUDDEC_ANA_CON13 0x2222U
#define MT6357_AUDDEC_ELR_0     0x2226U
#define MT6357_ZCD_CON2         0x228CU

#define DL_GAIN_0DB             8U
#define DL_GAIN_N40DB           0x1FU

/* 64 KiB DMA ring buffer @ 48 kHz 16-bit Stereo (192 B/ms -> 341.3 ms total) */
#define DL1_RING_SIZE           65536U
#define DL1_RING_MASK           (DL1_RING_SIZE - 1U)
#define DL1_BYTES_PER_MS        192U
#define DL1_TARGET_LEAD_BYTES   (DL1_BYTES_PER_MS * 36U)    /* 36 ms max queue ahead of HW */
#define DL1_RESET_LEAD_BYTES    (DL1_BYTES_PER_MS * 20U)    /* 20 ms initial lead */
#define DL1_SILENCE_TAIL        (DL1_BYTES_PER_MS * 16U)    /* 16 ms zero guard after wr_pos */

static uint8_t dl1_ring[DL1_RING_SIZE] __attribute__((aligned(4096)));

/* Q15 linear gain table for 0 dB down to -48 dB (1 dB steps) */
static const uint16_t kGainDb[49] = {
    32768, 29205, 26029, 23198, 20675, 18427, 16423, 14637,
    13045, 11627, 10362,  9235,  8231,  7336,  6538,  5827,
     5193,  4629,  4125,  3677,  3277,  2920,  2603,  2320,
     2068,  1843,  1642,  1464,  1305,  1163,  1036,   924,
      823,   734,   654,   583,   519,   463,   413,   368,
      328,   292,   260,   232,   207,   184,   164,   146,
      130
};

static struct {
    hv_lock_t lock;
    uint32_t  hw_ready;
    uint32_t  streaming;
    uint32_t  output_mode;      /* HV_AUD_OUT_SPK or HV_AUD_OUT_HP */
    uint32_t  mute;
    int16_t   vol_db88;         /* UAC1 8.8 signed dB (-48..0 dB) */
    uint32_t  gain_q15;         /* 0..32768 */
    uint32_t  wr_pos;           /* ring write offset (0..DL1_RING_SIZE-1) */
    uint32_t  rx_pkts;          /* USB Audio OUT packets received */
    uint32_t  nz_pkts;          /* USB Audio OUT packets with non-zero PCM */
    uint32_t  dl1_boot_delta;   /* 5 ms boot DMA self-test advance in bytes */
    uint64_t  last_wr_tick;     /* wall-clock fallback for can_accept() */
} au;

static void udelay(uint32_t us)
{
    uint64_t end = hv_cntpct() + (uint64_t)us * 13ULL;
    while (hv_cntpct() < end) {
        __asm__ volatile("yield");
    }
}

static void gpio_mode(uint32_t pin, uint32_t mode)
{
    uint32_t shift = (pin % 10U) * 3U;
    uint32_t v = rd32(GPIO_MODE(pin));
    wr32(GPIO_MODE(pin), (v & ~(7U << shift)) | ((mode & 7U) << shift));
}

static void gpio_out(uint32_t pin, int high)
{
    gpio_mode(pin, 0U);
    if (high) wr32(GPIO_DOUT_SET(pin), 1U << (pin % 32U));
    else      wr32(GPIO_DOUT_CLR(pin), 1U << (pin % 32U));
    wr32(GPIO_DIR_SET(pin), 1U << (pin % 32U));
}

static void pmic_wr(uint16_t adr, uint16_t val)
{
    /* Unconditional write: required for MT6357 SET/CLR and toggle regs (e.g. DIVCKS_CHG) */
    hv_pwrap_write(adr, val);
}

static void pmic_upd(uint16_t adr, uint16_t mask, uint16_t val)
{
    hv_pwrap_update(adr, mask, val);
}

static void recalc_gain(void)
{
    if (au.mute) {
        au.gain_q15 = 0U;
        return;
    }
    int32_t atten_db = -(int32_t)(au.vol_db88 / 256);
    if (atten_db < 0) atten_db = 0;
    if (atten_db > 48) {
        au.gain_q15 = 0U;
    } else {
        au.gain_q15 = kGainDb[atten_db];
    }
}

static void amp_power(int on)
{
    if (!on) {
        gpio_out(68U, 0);       /* tab-spk-en OFF */
        gpio_out(75U, 0);       /* spk-pa-5v-en OFF */
        gpio_out(76U, 0);       /* apa-sdn (HP amp) OFF */
        return;
    }
    if (au.output_mode == HV_AUD_OUT_HP) {
        gpio_out(68U, 0);
        gpio_out(75U, 0);
        gpio_out(127U, 1);      /* CTIA headset polarity */
        gpio_out(76U, 1);       /* apa-sdn ON */
    } else {
        gpio_out(76U, 0);       /* HP amp OFF */
        gpio_out(69U, 0);       /* Speaker gain 11 dB (Low/Low) */
        gpio_out(71U, 0);
        gpio_out(75U, 1);       /* spk-pa-5v-en ON */
        udelay(1000U);          /* 1 ms VDD ramp */
        gpio_out(68U, 1);       /* tab-spk-en ON (55 ms warmup completes naturally during stream) */
    }
}

static void mt6357_codec_power_on(void)
{
    /* 1. Enable VAUD28 (2.8 V audio rail) */
    pmic_upd(MT6357_LDO_VAUD28_CON0, 0x0001U, 0x0001U);
    udelay(500U);

    /* 2. Analog clocks: CLK_BUF -> AUDGLB -> CLKSQ -> AUD_TOP_CKPDN */
    pmic_upd(MT6357_DCXO_CW14, 1U << 13, 1U << 13);             /* XO_AUDIO_EN_M */
    pmic_upd(MT6357_AUDDEC_ANA_CON11, 1U << 4, 0U);             /* AUDGLB power up (active low) */
    pmic_upd(MT6357_AUDENC_ANA_CON6, 1U << 0, 1U << 0);         /* CLKSQ_EN */
    pmic_upd(MT6357_AUD_TOP_CKPDN,
             (1U << 6) | (1U << 5) | (1U << 2) | (1U << 1), 0U);/* ungate NCP/ZCD/AUDIF/AUD */
    udelay(250U);

    /* 3. Digital clocks & AFE_ON inside MT6357 */
    pmic_upd(MT6357_AUDIO_TOP_CON0,
             (1U << 7) | (1U << 6) | (1U << 2), 0U);            /* ungate AFE/DAC/PWR_CLK */
    udelay(250U);
    pmic_upd(MT6357_AFE_UL_DL_CON0, 1U << 0, 1U << 0);          /* AFE_ON */
    pmic_upd(MT6357_AFE_TOP_CON0, 1U << 0, 0U);                 /* Normal path (not sine gen) */
    pmic_upd(MT6357_AFE_DL_SRC2_L, 1U << 0, 1U << 0);           /* DL SRC ON */

    /* 4. Enable MT6357 MOSI pins (GPIO 8..11 -> AUD_*_MOSI) */
    pmic_wr(MT6357_GPIO_MODE2_CLR, 0xFFFFU);
    pmic_wr(MT6357_GPIO_MODE2_SET, (1U << 0) | (1U << 3) | (1U << 6) | (1U << 9));

    /* 5. SDM audio FIFO & scrambler power-on (mt_audio_in_event PRE_PMU) */
    pmic_upd(MT6357_AUDDEC_ANA_CON6, 1U << 9, 0U);              /* HP main CMFB disable */
    pmic_wr(MT6357_AFUNC_AUD_CON2, (1U << 2) | (1U << 1));      /* NORMAL, AFIFO_CLK_ON, RST */
    pmic_wr(MT6357_AFUNC_AUD_CON0,
            (1U << 15) | (4U << 12) | (1U << 11) | (1U << 9) |
            (1U << 8) | (1U << 7) | (1U << 5) | (1U << 0));
    pmic_wr(MT6357_AFUNC_AUD_CON2, (1U << 1) | (1U << 0));      /* TEST_PATH, CLK_ON, RELEASE */
    pmic_wr(MT6357_AFUNC_AUD_CON2, (1U << 3) | (1U << 1) | (1U << 0)); /* FIFO_EN */

    /* 6. configure_downlinks(true): NCP + capless LDOs + NVREG + IBIST + AUD_CLK + DAC LNM */
    pmic_upd(MT6357_AUDDEC_ELR_0, 1U << 12, 1U << 12);
    pmic_upd(MT6357_AUDDEC_ANA_CON0, (1U << 13) | (1U << 12), (1U << 13) | (1U << 12));
    pmic_upd(MT6357_AUDDEC_ANA_CON3, 1U << 4, 1U << 4);
    pmic_upd(MT6357_AUDDEC_ANA_CON4, 1U << 4, 1U << 4);
    pmic_upd(MT6357_AUDDEC_ANA_CON2, (1U << 10) | (1U << 9), 1U << 9); /* HPP_SHORT_2VCM=0, REFN_DERES=1 */
    pmic_upd(MT6357_AUDDEC_ANA_CON7, 1U << 2, 0U);              /* Headphone Vin degain = 0 dB */
    pmic_wr(MT6357_AUDNCP_CON1, 0x0001U);
    pmic_wr(MT6357_AUDNCP_CON2, 0x002CU);                       /* 604 kHz */
    pmic_wr(MT6357_AUDNCP_CON0, 0x0001U);                       /* DIVCKS_CHG */
    pmic_wr(MT6357_AUDNCP_CON4, 0x0002U);                       /* 150 us soft start */
    pmic_wr(MT6357_AUDNCP_CON3, 0x0000U);                       /* NCP enable */
    udelay(260U);
    pmic_upd(MT6357_AUDDEC_ANA_CON12,
             (1U << 12) | (1U << 6) | (1U << 4) | (1U << 2) | (1U << 0),
             (1U << 12) | (1U << 6) | (1U << 4) | (1U << 2) | (1U << 0));
    pmic_upd(MT6357_AUDDEC_ANA_CON13, 1U << 0, 1U << 0);        /* NVREG -1.2 V */
    udelay(110U);
    pmic_upd(MT6357_AUDDEC_ANA_CON10, 1U << 8, 0U);             /* IBIST enable (active low) */
    pmic_upd(MT6357_AUDDEC_ANA_CON11, 1U << 0, 1U << 0);        /* RSTB_DECODER */
    pmic_upd(MT6357_AUDDEC_ANA_CON6, 1U << 0, 1U << 0);         /* DAC low-noise mode */
    udelay(110U);

    /* 7. Power up DACL & DACR and route HPL/HPR Mux = DAC (value 2) */
    pmic_upd(MT6357_AUDDEC_ANA_CON0,
             (3U << 10) | (3U << 8) | 0x000FU,
             (2U << 10) | (2U << 8) | 0x000FU);

    /* 8. Pop-free Headphone output stage bring-up (hp_main_mux_event POST_PMU) */
    pmic_upd(MT6357_ZCD_CON2, (0x1FU << 7) | 0x1FU, (DL_GAIN_N40DB << 7) | DL_GAIN_N40DB);
    pmic_upd(MT6357_AUDDEC_ANA_CON2, (7U << 4) | 7U, (3U << 4) | 3U);
    pmic_upd(MT6357_AUDDEC_ANA_CON1, (1U << 3) | (1U << 2), (1U << 3) | (1U << 2));
    pmic_upd(MT6357_AUDDEC_ANA_CON1, (1U << 5) | (1U << 4), (1U << 5) | (1U << 4));
    pmic_upd(MT6357_AUDDEC_ANA_CON6,
             (1U << 11) | (1U << 10) | (1U << 7),
             (1U << 11) | (1U << 10) | (1U << 7));
    pmic_upd(MT6357_AUDDEC_ANA_CON0, (1U << 7) | (1U << 6), (1U << 7) | (1U << 6));
    pmic_upd(MT6357_AUDDEC_ANA_CON0, (1U << 5) | (1U << 4), (1U << 5) | (1U << 4));
    pmic_upd(MT6357_AUDDEC_ANA_CON1, (1U << 7) | (1U << 6), (1U << 7) | (1U << 6));
    pmic_upd(MT6357_AUDDEC_ANA_CON6, 1U << 9, 1U << 9);         /* main CMFB ON */
    pmic_upd(MT6357_AUDDEC_ANA_CON6, (1U << 11) | (1U << 10), 0U); /* aux CMFB OFF */
    pmic_upd(MT6357_AUDDEC_ANA_CON1, (1U << 1) | (1U << 0), (1U << 1) | (1U << 0));

    /* Ramp HP main output stage 0..7 */
    for (uint16_t st = 0; st <= 7U; ++st) {
        pmic_upd(MT6357_AUDDEC_ANA_CON1, (7U << 12) | (7U << 8),
                 (uint16_t)((st << 12) | (st << 8)));
        udelay(600U);
    }
    udelay(1000U);
    /* Ramp HP aux feedback loop gain 0..15 */
    for (uint16_t st = 0; st <= 15U; ++st) {
        pmic_upd(MT6357_AUDDEC_ANA_CON6, 0xF000U, (uint16_t)(st << 12));
        udelay(600U);
    }
    pmic_upd(MT6357_AUDDEC_ANA_CON1, (1U << 5) | (1U << 4), 0U);
    /* Set HPL/HPR gain to 0 dB (stock UCM2 'Headphone Volume 10,10' -> DL_GAIN_0DB = 8) */
    pmic_upd(MT6357_ZCD_CON2, (0x1FU << 7) | 0x1FU, (DL_GAIN_0DB << 7) | DL_GAIN_0DB);
    pmic_upd(MT6357_AUDDEC_ANA_CON1, (1U << 3) | (1U << 2), 0U);
    pmic_upd(MT6357_AUDDEC_ANA_CON1, (1U << 7) | (1U << 6), 0U);
    udelay(100U);
}

static void apll2_enable_196m(void)
{
    /* Match Linux clk-pll.c exact sequence: prepare (PWR_ON -> ISO=0 -> BASE_EN=1), then set_rate */
    set32(APM_APLL2_PWR_CON0, 1U << 0);     /* PWR_ON = 1 */
    udelay(2U);
    clr32(APM_APLL2_PWR_CON0, 1U << 1);     /* ISO_EN = 0 */
    udelay(2U);
    set32(APM_APLL2_CON0, 1U << 0);         /* BASE_EN = 1 */
    udelay(20U);

    clr32(APM_AP_PLL_CON1, 1U << 5);        /* disable APLL2 tuner during reprogram */
    uint32_t c1 = rd32(APM_APLL2_CON1);
    c1 &= ~(7U << 24);
    c1 |= (3U << 24);                       /* postdiv = 1 << 3 = 8 */
    wr32(APM_APLL2_CON1, c1);
    wr32(APM_APLL2_CON2, APLL2_PCW_196M608);
    wr32(APM_APLL2_CON1, c1 | (1U << 31));  /* PCW_CHG */
    wr32(APM_APLL2_TUNER_CON0, APLL2_PCW_196M608 + 1U);
    set32(APM_AP_PLL_CON1, 1U << 5);        /* enable APLL2 tuner */
    hv_dsb();
    udelay(50U);
}

static int afe_power_and_init(void)
{
    /* 1. Power on SCPSYS audio domain (PWR_CON 0x10006314, STA BIT24, SRAM [12:8], ACK [17:13]) */
    if ((rd32(SPM_PWR_STATUS) & (1U << 24)) == 0U ||
        (rd32(SPM_PWR_STATUS_2ND) & (1U << 24)) == 0U) {
        set32(SPM_AUD_PWR_CON, 1U << 2);
        if (!poll32(SPM_PWR_STATUS, 1U << 24, 1U << 24, 5000U)) return 0;
        set32(SPM_AUD_PWR_CON, 1U << 3);
        if (!poll32(SPM_PWR_STATUS_2ND, 1U << 24, 1U << 24, 5000U)) return 0;
    }
    clr32(SPM_AUD_PWR_CON, 1U << 4);        /* PWR_CLK_DIS = 0 */
    clr32(SPM_AUD_PWR_CON, 1U << 1);        /* PWR_ISO = 0 */
    set32(SPM_AUD_PWR_CON, 1U << 0);        /* PWR_RST_B = 1 */
    clr32(SPM_AUD_PWR_CON, 0x1FU << 8);     /* SRAM_PDN[12:8] = 0 */
    if (!poll32(SPM_AUD_PWR_CON, 0x1FU << 13, 0U, 5000U)) return 0;

    /* 2. Release INFRACFG audio bus protection */
    wr32(IFR_PROT1_CLR, (1U << 27) | (1U << 28));
    hv_dsb();

    /* 3. Enable APLL2 (196.608 MHz), TOPCKGEN (audio, intbus, aud_2, aud_engen2=24.576MHz), INFRACFG */
    apll2_enable_196m();

    wr32(TOP_CLK_CFG3_CLR, 0x83000000U);    /* audio_sel ungate, clk26m */
    wr32(TOP_CLK_UPDATE, 1U << 15);
    wr32(TOP_CLK_CFG4_CLR, 0x00810083U);    /* aud_intbus_sel & aud_2_sel ungate */
    wr32(TOP_CLK_CFG4_SET, 0x00010001U);    /* aud_intbus=syspll1_d4, aud_2=apll2_ck */
    wr32(TOP_CLK_UPDATE, (1U << 16) | (1U << 18));
    wr32(TOP_CLK_CFG5_CLR, 0x00000083U);    /* aud_engen2_sel ungate */
    wr32(TOP_CLK_CFG5_SET, 0x00000003U);    /* aud_engen2=apll2_d8 (24.576 MHz) */
    wr32(TOP_CLK_UPDATE, 1U << 20);
    wr32(IFR_CG3_CLR, 1U << 25);            /* CLK_IFR_AUDIO */
    wr32(IFR_CG4_CLR, 1U << 4);             /* CLK_IFR_AUD_26M_BK */
    hv_dsb();
    udelay(30U);

    /* 4. Configure SoC AUD_MOSI pins (GPIO 49..52 -> mode 1, drive-strength 6 mA) */
    for (uint32_t p = 49U; p <= 52U; ++p) gpio_mode(p, 1U);
    uint32_t drv = rd32(GPIO_DRV_49_56);
    wr32(GPIO_DRV_49_56, (drv & ~(3U << 24)) | (2U << 24));

    /* 5. Ungate AFE, 24M, APLL2_TUNER, DAC, DAC_PREDIS clocks in AUDIO_TOP_CON0 + enable 24M ENGEN */
    clr32(AUDIO_TOP_CON0, (1U << 2) | (1U << 9) | (1U << 18) | (1U << 25) | (1U << 26));
    set32(AFE_HD_ENGEN_ENABLE, 1U << 1);    /* AFE_24M_PLL_EN */
    wr32(AFE_APLL_TUNER_CFG1, 0x00000435U); /* APLL2 tuner cfg 0x434 | EN */
    hv_dsb();

    /* 6. Clear DMA ring and program AFE DL1 base/end (inclusive end) */
    for (uint32_t i = 0; i < DL1_RING_SIZE; ++i) dl1_ring[i] = 0;
    hv_clean_inv((uint64_t)(uintptr_t)dl1_ring, DL1_RING_SIZE);

    uint32_t base = (uint32_t)(uintptr_t)dl1_ring;
    wr32(AFE_MEMIF_MSB, 0U);
    wr32(AFE_DL1_BASE, base);
    wr32(AFE_DL1_END, base + DL1_RING_SIZE - 1U);

    /* 7. DL1 format: 16-bit (hd=0), stereo (mono=0), 48 kHz (MT8365_FS_48K = 10) */
    clr32(AFE_MEMIF_PBUF_SIZE, 3U << 16);
    uint32_t dac1 = rd32(AFE_DAC_CON1);
    dac1 &= ~((1U << 21) | 0xFU);
    dac1 |= 10U;
    wr32(AFE_DAC_CON1, dac1);

    /* 8. Interconnect: DL1 (I05/I06) -> INT ADDA (O03/O04), 24-bit internal bus (matches Linux mt8365_afe_init_registers) */
    wr32(AFE_CONN_24BIT, 0xFFFFFFFFU);
    wr32(AFE_CONN_24BIT_1, 0x003FFFFFU);
    set32(AFE_CONN3, 1U << 5);
    set32(AFE_CONN4, 1U << 6);

    /* 9. INT ADDA DL 48 kHz (MTK_AFE_ADDA_DL_RATE_48K = 8) & I2S_CON1 (adda_link, 24M low-jitter) */
    wr32(AFE_ADDA_PREDIS_CON0, 0U);
    wr32(AFE_ADDA_PREDIS_CON1, 0U);
    uint32_t src2 = (8U << 28) | (3U << 24) | (1U << 12) | (1U << 11) | (1U << 1);
    wr32(AFE_ADDA_DL_SRC2_CON0, src2);
    wr32(AFE_ADDA_DL_SRC2_CON1, 0xF74F0000U);
    wr32(AFE_ADDA_DL_SDM_DCCOMP, 0x0700701EU);

    uint32_t i2s1 = (1U << 12) | (10U << 8) | (1U << 3) | (1U << 1);
    wr32(AFE_I2S_CON1, i2s1);

    /* 10. Enable AFE_ON, ADDA_DL_SRC2, ADDA_UL_DL_CON0, and I2S_CON1 */
    set32(AFE_DAC_CON0, 1U << 0);           /* AFE_ON */
    set32(AFE_ADDA_DL_SRC2_CON0, 1U << 0);  /* DL_SRC2_ON */
    set32(AFE_ADDA_UL_DL_CON0, 1U << 0);    /* ADDA_AFE_ON */
    set32(AFE_I2S_CON1, 1U << 0);           /* I2S_CON1_EN */
    hv_dsb();
    return 1;
}

static uint32_t hw_pos_locked(void)
{
    uint32_t base = (uint32_t)(uintptr_t)dl1_ring;
    uint32_t cur = rd32(AFE_DL1_CUR);
    if (cur < base || cur >= base + DL1_RING_SIZE) return 0U;
    return (cur - base) & ~3U;
}

static void zero_ring_range(uint32_t off, uint32_t len)
{
    uint32_t pos = off & DL1_RING_MASK;
    while (len) {
        uint32_t chunk = DL1_RING_SIZE - pos;
        if (chunk > len) chunk = len;
        for (uint32_t i = 0; i < chunk; ++i) dl1_ring[pos + i] = 0U;
        hv_clean_inv((uint64_t)(uintptr_t)(dl1_ring + pos), chunk);
        pos = (pos + chunk) & DL1_RING_MASK;
        len -= chunk;
    }
}

void hv_audio_init(void)
{
    au.output_mode = HV_AUD_OUT_SPK;
    au.mute = 0U;
    au.vol_db88 = 0;            /* 0 dB default (Windows scales volume cleanly) */
    recalc_gain();

    /* Keep amps OFF until Windows actually starts a playback stream */
    amp_power(0);

    if (!afe_power_and_init()) {
        hv_puts(COL_YELLOW, "  [EL2] WARN: AFE audio power domain init failed\n");
        return;
    }
    mt6357_codec_power_on();

    /* 5 ms silent DL1 DMA self-test: verify AFE 24M clock & DMA advance (~960 B at 48 kHz) */
    uint32_t p0 = hw_pos_locked();
    set32(AFE_DAC_CON0, 1U << 1);
    hv_dsb();
    udelay(5000U);
    uint32_t p1 = hw_pos_locked();
    clr32(AFE_DAC_CON0, 1U << 1);
    hv_dsb();
    au.dl1_boot_delta = (p1 - p0) & DL1_RING_MASK;
    au.hw_ready = 1U;

    hv_puts(au.dl1_boot_delta > 0U ? COL_GREEN : COL_YELLOW,
            "  [EL2] Audio ready: MT8168 AFE DL1 + MT6357 DAC (48kHz, DL1=+");
    hv_putdec(COL_WHITE, au.dl1_boot_delta);
    hv_puts(COL_WHITE, "B/5ms)\n");
}

void hv_audio_start(void)
{
    hv_lock(&au.lock);
    if (!au.hw_ready || au.streaming) {
        hv_unlock(&au.lock);
        return;
    }
    zero_ring_range(0U, DL1_RING_SIZE);
    set32(AFE_DAC_CON0, 1U << 1);           /* DL1_ON */
    hv_dsb();
    au.wr_pos = (hw_pos_locked() + DL1_RESET_LEAD_BYTES) & DL1_RING_MASK;
    au.last_wr_tick = hv_cntpct();
    au.streaming = 1U;
    amp_power(1);
    hv_unlock(&au.lock);
}

void hv_audio_stop(void)
{
    hv_lock(&au.lock);
    if (!au.streaming) {
        hv_unlock(&au.lock);
        return;
    }
    au.streaming = 0U;
    amp_power(0);
    clr32(AFE_DAC_CON0, 1U << 1);           /* DL1_OFF */
    hv_dsb();
    hv_unlock(&au.lock);
}

void hv_audio_shutdown(void)
{
    hv_audio_stop();
}

int hv_audio_can_accept(uint32_t bytes)
{
    if (!au.hw_ready || !au.streaming) return 1;
    uint32_t hw = hw_pos_locked();
    uint32_t queued = (au.wr_pos - hw) & DL1_RING_MASK;
    if (queued > (DL1_RING_SIZE / 2U)) return 1;    /* underrun -> accept immediately */
    if (queued + bytes <= DL1_TARGET_LEAD_BYTES) return 1;
    /* Safety guard: never stall USB Isoch permanently if DMA pointer ever pauses */
    if (hv_cntpct() - au.last_wr_tick > 13000ULL * 60ULL) return 1;
    return 0;
}

void hv_audio_write(const uint8_t *pcm, uint32_t len)
{
    hv_lock(&au.lock);
    if (!au.hw_ready || !au.streaming || len < 4U) {
        hv_unlock(&au.lock);
        return;
    }
    len &= ~3U;
    au.rx_pkts++;
    au.last_wr_tick = hv_cntpct();
    for (uint32_t i = 0; i < len; i += 4U) {
        if (pcm[i] | pcm[i + 1U] | pcm[i + 2U] | pcm[i + 3U]) {
            au.nz_pkts++;
            break;
        }
    }

    uint32_t hw = hw_pos_locked();
    uint32_t queued = (au.wr_pos - hw) & DL1_RING_MASK;
    /* Recover cleanly if HW caught up during a pause/underrun */
    if (queued > (DL1_RING_SIZE / 2U)) {
        au.wr_pos = (hw + DL1_RESET_LEAD_BYTES) & DL1_RING_MASK;
    }

    uint32_t gain = au.gain_q15;
    uint32_t pos = au.wr_pos;
    uint32_t rem = len;
    const uint8_t *src = pcm;

    while (rem) {
        uint32_t chunk = DL1_RING_SIZE - pos;
        if (chunk > rem) chunk = rem;
        uint8_t *dst = dl1_ring + pos;
        if (gain == 0U) {
            for (uint32_t i = 0; i < chunk; ++i) dst[i] = 0U;
        } else if (gain == 32768U) {
            for (uint32_t i = 0; i < chunk; ++i) dst[i] = src[i];
        } else {
            for (uint32_t i = 0; i < chunk; i += 2U) {
                int16_t s = (int16_t)((uint16_t)src[i] | ((uint16_t)src[i + 1U] << 8));
                int32_t scaled = ((int32_t)s * (int32_t)gain) >> 15;
                dst[i]      = (uint8_t)(scaled & 0xFF);
                dst[i + 1U] = (uint8_t)((scaled >> 8) & 0xFF);
            }
        }
        hv_clean_inv((uint64_t)(uintptr_t)dst, chunk);
        pos = (pos + chunk) & DL1_RING_MASK;
        src += chunk;
        rem -= chunk;
    }
    au.wr_pos = pos;
    /* Keep a 16 ms zero tail right after wr_pos so pauses never loop stale PCM */
    zero_ring_range(pos, DL1_SILENCE_TAIL);
    hv_unlock(&au.lock);
}

void hv_audio_set_mute(uint32_t mute)
{
    au.mute = mute ? 1U : 0U;
    recalc_gain();
}

uint32_t hv_audio_get_mute(void)
{
    return au.mute;
}

void hv_audio_set_vol(int16_t db88)
{
    if (db88 > 0) db88 = 0;
    if (db88 < -48 * 256) db88 = -48 * 256;
    au.vol_db88 = db88;
    recalc_gain();
}

int16_t hv_audio_get_vol(void)
{
    return au.vol_db88;
}

uint32_t hv_audio_toggle_output(void)
{
    hv_lock(&au.lock);
    au.output_mode = (au.output_mode == HV_AUD_OUT_SPK) ? HV_AUD_OUT_HP : HV_AUD_OUT_SPK;
    if (au.streaming) amp_power(1);
    uint32_t m = au.output_mode;
    hv_unlock(&au.lock);
    return m;
}

uint32_t hv_audio_get_output(void)
{
    return au.output_mode;
}

uint32_t hv_audio_is_streaming(void)
{
    return au.streaming;
}

uint32_t hv_audio_get_rx_pkts(void)
{
    return au.rx_pkts;
}

uint32_t hv_audio_get_nz_pkts(void)
{
    return au.nz_pkts;
}

uint32_t hv_audio_get_boot_delta(void)
{
    return au.dl1_boot_delta;
}

/* Two-stage hardware beep diagnostic:
 *  Beep 1 (200 ms): 440 Hz PCM via MT8168 AFE DL1 DMA -> INT ADDA -> MT6357 -> Amp
 *  Beep 2 (200 ms): MT6357 internal Sine Generator (SGEN DL) -> DAC -> HPL/HPR -> Amp
 */
void hv_audio_diag_beep(void)
{
    hv_lock(&au.lock);
    if (!au.hw_ready) {
        hv_unlock(&au.lock);
        return;
    }
    int was_streaming = (int)au.streaming;

    /* Fill entire 64 KiB ring with a clean ~444 Hz square/triangle wave (period = 108 samples @ 48 kHz) */
    for (uint32_t s = 0; s < DL1_RING_SIZE / 4U; ++s) {
        uint32_t ph = s % 108U;
        int16_t v = (ph < 54U) ? 8000 : -8000;
        uint32_t off = s * 4U;
        dl1_ring[off]      = (uint8_t)(v & 0xFF);
        dl1_ring[off + 1U] = (uint8_t)((v >> 8) & 0xFF);
        dl1_ring[off + 2U] = (uint8_t)(v & 0xFF);
        dl1_ring[off + 3U] = (uint8_t)((v >> 8) & 0xFF);
    }
    hv_clean_inv((uint64_t)(uintptr_t)dl1_ring, DL1_RING_SIZE);

    amp_power(1);
    udelay(60000U);                         /* full 55 ms speaker amp warmup */

    /* Stage 1: AFE DL1 DMA playback (200 ms) + measure live DMA advance */
    uint32_t p0 = hw_pos_locked();
    set32(AFE_DAC_CON0, 1U << 1);
    hv_dsb();
    udelay(200000U);
    uint32_t p1 = hw_pos_locked();
    au.dl1_boot_delta = (p1 - p0) & DL1_RING_MASK;
    if (!was_streaming) {
        clr32(AFE_DAC_CON0, 1U << 1);
        hv_dsb();
    }
    zero_ring_range(0U, DL1_RING_SIZE);
    udelay(120000U);

    /* Stage 2: MT6357 internal SGEN DL sine wave (200 ms, bypasses AFE/MOSI completely) */
    pmic_upd(MT6357_AUDIO_TOP_CON0, 1U << 1, 0U);               /* ungate TESTMODEL */
    pmic_upd(MT6357_AFE_SGEN_CFG0, (1U << 7) | (1U << 6), 1U << 7); /* SGEN_DAC_EN=1, MUTE=0 */
    pmic_upd(MT6357_AFE_TOP_CON0, 1U << 0, 1U << 0);            /* DL_SINE_ON = 1 */
    udelay(200000U);
    pmic_upd(MT6357_AFE_TOP_CON0, 1U << 0, 0U);                 /* back to Normal Path */
    pmic_upd(MT6357_AFE_SGEN_CFG0, (1U << 7) | (1U << 6), 1U << 6); /* SGEN_DAC_EN=0, MUTE=1 */

    if (!was_streaming) {
        amp_power(0);
    }
    hv_unlock(&au.lock);
}

#else
static uint32_t q_out, q_mute;
static int16_t q_vol;
void     hv_audio_init(void) {}
void     hv_audio_start(void) {}
void     hv_audio_stop(void) {}
void     hv_audio_shutdown(void) {}
int      hv_audio_can_accept(uint32_t bytes) { (void)bytes; return 1; }
void     hv_audio_write(const uint8_t *pcm, uint32_t len) { (void)pcm; (void)len; }
void     hv_audio_set_mute(uint32_t mute) { q_mute = mute ? 1U : 0U; }
uint32_t hv_audio_get_mute(void) { return q_mute; }
void     hv_audio_set_vol(int16_t db88) { q_vol = db88; }
int16_t  hv_audio_get_vol(void) { return q_vol; }
uint32_t hv_audio_toggle_output(void) { q_out ^= 1U; return q_out; }
uint32_t hv_audio_get_output(void) { return q_out; }
uint32_t hv_audio_is_streaming(void) { return 0U; }
uint32_t hv_audio_get_rx_pkts(void) { return 0U; }
uint32_t hv_audio_get_nz_pkts(void) { return 0U; }
uint32_t hv_audio_get_boot_delta(void) { return 0U; }
void     hv_audio_diag_beep(void) {}
#endif
