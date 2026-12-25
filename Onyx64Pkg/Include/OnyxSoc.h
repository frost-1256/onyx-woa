/* OnyxSoc.h - MT8168 register map shared by OnyxUsbHostDxe and OnyxMsdc1Dxe */
#ifndef ONYX_SOC_H_
#define ONYX_SOC_H_

#include <Uefi.h>
#include <Library/IoLib.h>
#include <Library/TimerLib.h>

/* TOPCKGEN */
#define TOP_CLK_CFG_UPDATE   0x10000004U
#define TOP_CLK_CFG_3_SET    0x10000074U   /* msdc30_1_sel = [18:16], gate = 23, update = bit 14 */
#define TOP_CLK_CFG_3_CLR    0x10000078U
#define TOP_CLK_CFG_6_SET    0x100000A4U   /* ssusb_sys [9:8]/15/25, ssusb_xhci [17:16]/23/26 */
#define TOP_CLK_CFG_6_CLR    0x100000A8U
#define TOP_CLK_CFG_7_SET    0x100000B4U   /* i2c_sel [2:0]/7/28 */
#define TOP_CLK_CFG_7_CLR    0x100000B8U
#define TOP_CG1              0x10000104U   /* 1 = clock ON (inverted gate) */

/* INFRACFG: writing 1 to a CLR register turns the clock ON */
#define IFR_CG0_CLR          0x10001084U   /* bit 8  ICUSB (USB AXI/DMA) */
#define IFR_CG1_CLR          0x1000108CU   /* bit 4  MSDC1 HCLK */
#define IFR_CG3_SET          0x100010C0U
#define IFR_CG3_CLR          0x100010C4U   /* bit 10 MSDC1 SRC, bit 24 I2C0 */
#define IFR_CG4_CLR          0x100010D4U   /* bit 9 SSUSB_SYS, 10 SSUSB_REF, 11 SSUSB_XHCI */

/* APMIXEDSYS */
#define APM_UNIV_USB_EN      0x1000C204U   /* bit 0 univ_en, bit 1 usb20_en */
#define APM_MSDCPLL_CON0     0x1000C350U
#define APM_MSDCPLL_CON1     0x1000C354U
#define APM_MSDCPLL_PWR      0x1000C35CU

/* GPIO (syscfg-pctl). +0 RW, +4 SET, +8 CLR */
#define GPIO_DIN(p)          (0x10005000U + ((p) / 32U) * 0x10U)
#define GPIO_DOUT_SET(p)     (0x100050A4U + ((p) / 32U) * 0x10U)
#define GPIO_DOUT_CLR(p)     (0x100050A8U + ((p) / 32U) * 0x10U)
#define GPIO_DIR_SET(p)      (0x10005144U + ((p) / 32U) * 0x10U)
#define GPIO_DIR_CLR(p)      (0x10005148U + ((p) / 32U) * 0x10U)
#define GPIO_MODE(p)         (0x100051E0U + ((p) / 10U) * 0x10U)
#define GPIO_PUPD_80         0x10005080U   /* R1/R0/PUPD of pins 86..95 */
#define GPIO_IES_0           0x10005410U
#define GPIO_IES_1           0x10005420U
#define GPIO_DRV_740         0x10005740U
#define GPIO_PULLEN_0        0x10005860U
#define GPIO_PULLSEL_0       0x10005900U

/* PMIC wrapper, WACS2 channel */
#define PWRAP_WACS2_CMD      0x1000DC20U
#define PWRAP_WACS2_RDATA    0x1000DC24U
#define PWRAP_WACS2_VLDCLR   0x1000DC28U

/* MT6357 LDOs: enable = bit 0 */
#define MT6357_VUSB33_CON0   0x199CU
#define MT6357_VUSB33_ANA    0x1C88U       /* [10:8] 3 = 3.0 V, 4 = 3.1 V */
#define MT6357_VMC_CON0      0x1AB0U
#define MT6357_VMC_ANA       0x1C3CU       /* [11:8] 4 = 1.8 V, 11 = 3.0 V */
#define MT6357_VMCH_CON0     0x1AC4U
#define MT6357_VMCH_ANA      0x1C38U       /* [10:8] 2 = 2.9 V, 3 = 3.0 V */

STATIC inline BOOLEAN
OnyxPoll (UINT32 Reg, UINT32 Mask, UINT32 Want, UINT32 TimeoutUs)
{
  while ((MmioRead32 (Reg) & Mask) != Want) {
    if (TimeoutUs-- == 0) {
      return FALSE;
    }
    MicroSecondDelay (1);
  }
  return TRUE;
}

STATIC inline EFI_STATUS
PmicRead (UINT16 Adr, UINT16 *Val)
{
  if (!OnyxPoll (PWRAP_WACS2_RDATA, 7U << 16, 0, 10000)) {
    return EFI_TIMEOUT;
  }
  MmioWrite32 (PWRAP_WACS2_CMD, (UINT32)(Adr >> 1) << 16);
  if (!OnyxPoll (PWRAP_WACS2_RDATA, 7U << 16, 6U << 16, 10000)) {
    return EFI_TIMEOUT;
  }
  *Val = (UINT16)MmioRead32 (PWRAP_WACS2_RDATA);
  MmioWrite32 (PWRAP_WACS2_VLDCLR, 1);
  return EFI_SUCCESS;
}

STATIC inline EFI_STATUS
PmicUpdate (UINT16 Adr, UINT16 Mask, UINT16 Val)
{
  UINT16      Old;
  EFI_STATUS  Status = PmicRead (Adr, &Old);

  if (EFI_ERROR (Status)) {
    return Status;
  }
  if (!OnyxPoll (PWRAP_WACS2_RDATA, 7U << 16, 0, 10000)) {
    return EFI_TIMEOUT;
  }
  MmioWrite32 (PWRAP_WACS2_CMD,
    BIT31 | ((UINT32)(Adr >> 1) << 16) | (UINT16)((Old & ~Mask) | (Val & Mask)));
  return EFI_SUCCESS;
}

STATIC inline VOID
GpioSetMode (UINT32 Pin, UINT32 Mode)
{
  UINT32  Shift = (Pin % 10U) * 3U;
  MmioAndThenOr32 (GPIO_MODE (Pin), ~(7U << Shift), Mode << Shift);
}
#endif
