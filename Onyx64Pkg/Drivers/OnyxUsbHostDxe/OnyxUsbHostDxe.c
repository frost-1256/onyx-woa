/* OnyxUsbHostDxe.c - MT8168 SSUSB to xHCI host mode, VBUS, xHCI registration */
#include <OnyxSoc.h>
#include <Library/DebugLib.h>
#include <Library/NonDiscoverableDeviceRegistrationLib.h>
#include <Library/UefiBootServicesTableLib.h>

#define XHCI_BASE       0x11200000U
#define IPPC            0x11203E00U
#define IP_PW_CTRL0     (IPPC + 0x00)   /* bit 0 IP_SW_RST */
#define IP_PW_CTRL1     (IPPC + 0x04)   /* bit 0 IP_HOST_PDN */
#define IP_PW_CTRL2     (IPPC + 0x08)   /* bit 0 IP_DEV_PDN */
#define IP_PW_STS1      (IPPC + 0x10)   /* 0 PLL, 8 REF, 10 SYS125, 11 XHCI reset released */
#define IP_PW_STS2      (IPPC + 0x14)   /* bit 0 U2 MAC reset released */
#define IP_XHCI_CAP     (IPPC + 0x24)   /* [7:0] USB3 ports, [15:8] USB2 ports */
#define U2_CTRL(n)      (IPPC + 0x50 + 8 * (n))

#define U2_MISC         0x11CC0000U     /* u2port0. NOT 0x11E10000 */
#define U2_FM           0x11CC0100U
#define U2_COM          0x11CC0300U

/* Disabled by default for safety (avoid 5V VBUS collision if reconnected to a PC).
 * Set to 1 only when using bus-powered USB peripherals without external hub power. */
#define ONYX_ENABLE_VBUS_BOOST  0

#if ONYX_ENABLE_VBUS_BOOST
/* ---------- I2C0, FIFO (PIO) mode, at most 8 bytes each way ---------- */
#define I2C0            0x11007000U
#define I2C_DATA        (I2C0 + 0x00)
#define I2C_SLAVE       (I2C0 + 0x04)
#define I2C_MASK        (I2C0 + 0x08)
#define I2C_STAT        (I2C0 + 0x0C)
#define I2C_CONTROL     (I2C0 + 0x10)
#define I2C_XLEN        (I2C0 + 0x14)
#define I2C_XACLEN      (I2C0 + 0x18)
#define I2C_DELAY       (I2C0 + 0x1C)
#define I2C_TIMING      (I2C0 + 0x20)
#define I2C_START       (I2C0 + 0x24)
#define I2C_EXTCONF     (I2C0 + 0x28)
#define I2C_FIFOCLR     (I2C0 + 0x38)
#define I2C_IOCFG       (I2C0 + 0x40)
#define I2C_HS          (I2C0 + 0x48)
#define I2C_SOFTRST     (I2C0 + 0x50)
#define I2C_XLENAUX     (I2C0 + 0x6C)
#define I2C_CLKDIV      (I2C0 + 0x70)
#define I2C_HLRATIO     (I2C0 + 0x74)

STATIC VOID
I2cInit (VOID)
{
  MmioWrite32 (TOP_CLK_CFG_7_CLR, 0x87);        /* ungate, clear parent */
  MmioWrite32 (TOP_CLK_CFG_7_SET, 0x02);        /* univpll3_d2 = 124.8 MHz */
  MmioWrite32 (TOP_CLK_CFG_UPDATE, BIT28);
  MmioWrite32 (IFR_CG3_CLR, BIT24);
  GpioSetMode (57, 1);                          /* SDA0 */
  GpioSetMode (58, 1);                          /* SCL0 */
  MmioWrite16 (I2C_SOFTRST, 1);
  MicroSecondDelay (50);
  /* the preloader's own 100 kHz settings: 124.8 / 5 / (2 * 5 * 25) = 99.8 kHz */
  MmioWrite16 (I2C_IOCFG,   0x0003);
  MmioWrite16 (I2C_CLKDIV,  4);
  MmioWrite16 (I2C_TIMING,  0x0418);
  MmioWrite16 (I2C_HS,      0);
  MmioWrite16 (I2C_HLRATIO, 0x00C3);
  MmioWrite16 (I2C_EXTCONF, 0x8001);
  MmioWrite16 (I2C_DELAY,   2);
  MmioWrite16 (I2C_MASK,    0);                 /* polled */
}

STATIC EFI_STATUS
I2cXfer (UINT8 Addr, CONST UINT8 *Wr, UINTN WrLen, UINT8 *Rd, UINTN RdLen)
{
  UINTN   Idx;
  UINT16  Stat = 0;

  MmioWrite16 (I2C_STAT, 0x1F);
  MmioWrite16 (I2C_FIFOCLR, 1);
  MmioWrite16 (I2C_SLAVE, (UINT16)(Addr << 1));
  MmioWrite16 (I2C_CONTROL, (RdLen != 0) ? 0x003A : 0x0028);
  MmioWrite16 (I2C_XLEN, (UINT16)WrLen);
  MmioWrite16 (I2C_XLENAUX, (UINT16)RdLen);
  MmioWrite16 (I2C_XACLEN, (RdLen != 0) ? 2 : 1);
  for (Idx = 0; Idx < WrLen; Idx++) {
    MmioWrite16 (I2C_DATA, Wr[Idx]);
  }
  MmioWrite16 (I2C_START, 1);
  for (Idx = 0; Idx < 5000; Idx++) {
    Stat = MmioRead16 (I2C_STAT);
    if ((Stat & 0x000F) != 0) {
      break;
    }
    MicroSecondDelay (1);
  }
  if ((Stat & 0x000F) != 0x0001) {              /* anything but TRANSAC_COMP alone */
    MmioWrite16 (I2C_STAT, 0x1F);
    I2cInit ();
    return ((Stat & 0x0006) != 0) ? EFI_NO_RESPONSE : EFI_TIMEOUT;
  }
  for (Idx = 0; Idx < RdLen; Idx++) {
    Rd[Idx] = (UINT8)MmioRead16 (I2C_DATA);
  }
  MmioWrite16 (I2C_STAT, 0x1F);
  return EFI_SUCCESS;
}

STATIC EFI_STATUS
RegRd (UINT8 Dev, UINT8 Reg, UINT8 *Val)
{
  return I2cXfer (Dev, &Reg, 1, Val, 1);
}

STATIC EFI_STATUS
RegWr (UINT8 Dev, UINT8 Reg, UINT8 Val)
{
  UINT8  Buf[2] = { Reg, Val };
  return I2cXfer (Dev, Buf, 2, NULL, 0);
}

STATIC EFI_STATUS
RegUpd (UINT8 Dev, UINT8 Reg, UINT8 Mask, UINT8 Val)
{
  UINT8       Old;
  EFI_STATUS  Status = RegRd (Dev, Reg, &Old);

  return EFI_ERROR (Status) ? Status : RegWr (Dev, Reg, (UINT8)((Old & ~Mask) | (Val & Mask)));
}

/* ---------- VBUS ---------- */
#define PMU   0x34    /* MT6370 charger / boost */
#define TCPC  0x4E    /* MT6370 Type-C port controller */

STATIC BOOLEAN    mVbusOn = FALSE;
STATIC EFI_EVENT  mVbusTimer;
STATIC EFI_EVENT  mExitBs;

STATIC EFI_STATUS
VbusOnBoost (VOID)
{
  STATIC CONST UINT8  Hidden[5] = { 0x07, 0x96, 0x69, 0xC3, 0x3C };
  UINT8               Val;
  EFI_STATUS          Status;

  Status = RegRd (PMU, 0x00, &Val);
  if (EFI_ERROR (Status) || ((Val & 0xF0) != 0xE0)) {
    return EFI_NOT_FOUND;                       /* not an MT6370 */
  }
  I2cXfer (PMU, Hidden, sizeof (Hidden), NULL, 0);
  RegUpd (PMU, 0x1D, BIT7, 0);                  /* charger watchdog OFF: nobody kicks it */
  RegUpd (PMU, 0x1A, 0x07, 3);                  /* OTG_OC = 1.3 A (stock DT value) */
  RegUpd (PMU, 0x15, 0xFC, 25 << 2);            /* 4.425 V + 25 * 25 mV = 5.05 V */
  RegWr  (PMU, 0x33, 0x7C);                     /* slower low-side gate drive for boost */
  RegUpd (PMU, 0x11, BIT0, BIT0);               /* OPA_MODE = boost */
  MicroSecondDelay (20000);
  Status = RegRd (PMU, 0x11, &Val);
  if (EFI_ERROR (Status) || ((Val & BIT0) == 0)) {
    RegUpd (PMU, 0x11, BIT0, 0);
    RegWr  (PMU, 0x33, 0x73);
    Status = EFI_DEVICE_ERROR;
  } else {
    RegWr (PMU, 0x35, 0x00);
  }
  RegWr (PMU, 0x07, 0x00);                      /* leave hidden mode */
  return Status;
}

STATIC VOID
VbusOnSwitch (VOID)                             /* wireless-charging boards only */
{
  GpioSetMode (17, 0);
  GpioSetMode (18, 0);
  MmioWrite32 (GPIO_DOUT_CLR (17), BIT17);
  MmioWrite32 (GPIO_DOUT_SET (18), BIT18);      /* NCP3902 input FET off */
  MmioWrite32 (GPIO_DIR_SET (17), BIT17 | BIT18);
  MicroSecondDelay (3000);
  MmioWrite32 (GPIO_DOUT_SET (17), BIT17);      /* USBC_OTG_EN */
}

STATIC VOID EFIAPI
VbusTick (EFI_EVENT Event, VOID *Context)
{
  STATIC UINTN  Absent = 0;
  UINT8         Pwr;

  if (mVbusOn || EFI_ERROR (RegRd (TCPC, 0x1E, &Pwr))) {
    return;
  }
  if ((Pwr & BIT3) == 0) {
    RegWr (TCPC, 0x23, 0x33);                   /* EnableVbusDetect */
    return;
  }
  if ((Pwr & BIT2) != 0) {                      /* PC or powered hub feeds VBUS: never fight it */
    Absent = 0;
    return;
  }
  if (++Absent < 2) {
    return;
  }
  RegWr (TCPC, 0x1A, 0x05);                     /* ROLE_CONTROL: Rp default on CC1 and CC2 */
  GpioSetMode (122, 0);
  if ((MmioRead32 (GPIO_DIN (122)) & BIT26) != 0) {
    VbusOnSwitch ();
    mVbusOn = TRUE;
  } else {
    mVbusOn = !EFI_ERROR (VbusOnBoost ());
  }
  DEBUG ((DEBUG_ERROR, "OnyxUsbHost: VBUS source %a\n", mVbusOn ? "on" : "FAILED"));
}
#endif

/* ---------- PHY + IPPC ---------- */
STATIC VOID
PhyHostInit (VOID)
{
  UINT32  Fm, Cal;

  MmioAnd32 (U2_COM + 0x68, ~(BIT26 | BIT18));  /* no UART mode, no forced suspend */
  MmioAnd32 (U2_COM + 0x68, ~(BIT23 | BIT21 | BIT20 | BIT19 | BIT17 |
                              (0xFU << 10) | BIT7 | BIT6 | (3U << 4) | BIT2));
  MmioAnd32 (U2_COM + 0x6C, ~BIT16);            /* UART_EN off */
  MmioOr32  (U2_COM + 0x00, BIT5);              /* internal R on */
  MmioAnd32 (U2_COM + 0x14, ~BIT11);
  MmioAnd32 (U2_COM + 0x20, ~(BIT9 | BIT8));    /* DP/DM are USB, not GPIO */
  MmioAndThenOr32 (U2_COM + 0x18, ~(BIT23 | 0xFU), 2);         /* BC1.1 off, squelch 2 */
  MmioOr32  (U2_COM + 0x18, BIT20);             /* VBUS comparator on */
  /* VBUSVALID, AVALID, not SESSEND; ID forced to 0 = host */
  MmioAndThenOr32 (U2_COM + 0x6C, ~(BIT4 | BIT1), BIT9 | BIT5 | BIT2);
  MicroSecondDelay (800);

  /* high-speed slew rate calibration against the 26 MHz reference */
  MmioOr32 (U2_COM + 0x14, BIT15);
  MicroSecondDelay (1);
  MmioOr32 (U2_FM + 0x10, BIT8);
  MmioAndThenOr32 (U2_FM + 0x00, ~((3U << 26) | 0xFFFFFFU), 1024);
  MmioOr32 (U2_FM + 0x00, BIT24);
  OnyxPoll (U2_FM + 0x10, BIT0, BIT0, 200);
  Fm = MmioRead32 (U2_FM + 0x0C);
  MmioAnd32 (U2_FM + 0x00, ~BIT24);
  MmioAnd32 (U2_FM + 0x10, ~BIT8);
  Cal = (Fm != 0) ? (((26U * 28U * 1024U) / Fm) + 500U) / 1000U : 4U;
  MmioAndThenOr32 (U2_COM + 0x14, ~((7U << 12) | BIT15), (Cal & 7U) << 12);
}

STATIC EFI_STATUS
SsusbHostInit (VOID)
{
  UINT32  Cap, Num, Idx;

  /* 3.0 V analog supply */
  PmicUpdate (MT6357_VUSB33_ANA, 0x0700, 0x0300);
  PmicUpdate (MT6357_VUSB33_CON0, 0x0001, 0x0001);
  MicroSecondDelay (300);

  /* clocks */
  MmioOr32 (APM_UNIV_USB_EN, BIT1 | BIT0);
  MmioWrite32 (TOP_CLK_CFG_6_CLR, 0x00838300);  /* ungate both, clear parents */
  MmioWrite32 (TOP_CLK_CFG_6_SET, 0x00030300);  /* both univpll3_d2 = 124.8 MHz */
  MmioWrite32 (TOP_CLK_CFG_UPDATE, BIT26 | BIT25);
  MmioOr32 (TOP_CG1, BIT23 | BIT22 | BIT8);     /* phy ref, top, 48 MHz: 1 = ON */
  MmioWrite32 (IFR_CG0_CLR, BIT8);
  MmioWrite32 (IFR_CG4_CLR, BIT11 | BIT10 | BIT9);
  MicroSecondDelay (10);

  PhyHostInit ();

  /* whole IP reset: also ends any device-mode DMA that U-Boot fastboot left armed */
  MmioOr32  (IP_PW_CTRL0, BIT0);
  MicroSecondDelay (1);
  MmioAnd32 (IP_PW_CTRL0, ~BIT0);
  MmioOr32  (IP_PW_CTRL2, BIT0);                /* device side off */

  Cap = MmioRead32 (IP_XHCI_CAP);
  Num = (Cap >> 8) & 0xFF;                      /* onyx: 2 USB2 ports, 0 USB3 ports */
  if ((Num == 0) || (Num > 5)) {
    return EFI_DEVICE_ERROR;
  }
  MmioAnd32 (IP_PW_CTRL1, ~BIT0);               /* host side on */
  for (Idx = 0; Idx < Num; Idx++) {
    MmioAndThenOr32 (U2_CTRL (Idx), ~(BIT1 | BIT0), BIT9 | BIT2);
  }
  MmioAndThenOr32 (U2_CTRL (0), ~BIT12, BIT11); /* force IDDIG = 0 (A-device) */

  if (!OnyxPoll (IP_PW_STS1, 0xD01, 0xD01, 20000) ||
      !OnyxPoll (IP_PW_STS2, BIT0, BIT0, 10000))
  {
    DEBUG ((DEBUG_ERROR, "OnyxUsbHost: clocks not stable %08x %08x\n",
            MmioRead32 (IP_PW_STS1), MmioRead32 (IP_PW_STS2)));
    return EFI_TIMEOUT;
  }
  DEBUG ((DEBUG_ERROR,
    "OnyxUsbHost: cap %08x hcs1 %08x hcc %08x db %08x rt %08x\n",
    MmioRead32 (XHCI_BASE), MmioRead32 (XHCI_BASE + 4), MmioRead32 (XHCI_BASE + 0x10),
    MmioRead32 (XHCI_BASE + 0x14), MmioRead32 (XHCI_BASE + 0x18)));
  return EFI_SUCCESS;
}

#if ONYX_ENABLE_VBUS_BOOST
STATIC VOID EFIAPI
OnExitBs (EFI_EVENT Event, VOID *Context)
{
  gBS->SetTimer (mVbusTimer, TimerCancel, 0);   /* host mode and VBUS stay on for Windows */
}
#endif

EFI_STATUS EFIAPI
OnyxUsbHostInitialize (EFI_HANDLE ImageHandle, EFI_SYSTEM_TABLE *SystemTable)
{
  EFI_STATUS  Status;

#if ONYX_ENABLE_VBUS_BOOST
  I2cInit ();
#endif
  Status = SsusbHostInit ();
  if (EFI_ERROR (Status)) {
    return Status;
  }
#if ONYX_ENABLE_VBUS_BOOST
  gBS->CreateEvent (EVT_TIMER | EVT_NOTIFY_SIGNAL, TPL_CALLBACK, VbusTick, NULL, &mVbusTimer);
  gBS->SetTimer (mVbusTimer, TimerPeriodic, 5000000);          /* 500 ms */
  gBS->CreateEvent (EVT_SIGNAL_EXIT_BOOT_SERVICES, TPL_NOTIFY, OnExitBs, NULL, &mExitBs);
#endif

  return RegisterNonDiscoverableMmioDevice (
           NonDiscoverableDeviceTypeXhci,
           NonDiscoverableDeviceDmaTypeNonCoherent,
           NULL,
           NULL,
           1,
           (UINTN)XHCI_BASE,
           (UINTN)0x1000
           );
}
