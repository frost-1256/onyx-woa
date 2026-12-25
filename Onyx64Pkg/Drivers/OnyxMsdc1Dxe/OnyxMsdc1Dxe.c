/* OnyxMsdc1Dxe.c - read-only BlockIO for the microSD slot (MSDC1). MSDC0/eMMC is never addressed. */
#include <OnyxSoc.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/CacheMaintenanceLib.h>
#include <Library/DebugLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Protocol/BlockIo.h>
#include <Protocol/DevicePath.h>

#define MSDC          0x11240000U
#define MSDC_TOP      0x11C90000U
#if (MSDC == 0x11230000U) || (MSDC_TOP == 0x11CD0000U)
  #error this driver must never point at the eMMC controller
#endif

#define MSDC_CFG        (MSDC + 0x00)
#define MSDC_IOCON      (MSDC + 0x04)
#define MSDC_PS         (MSDC + 0x08)
#define MSDC_INT        (MSDC + 0x0C)
#define MSDC_INTEN      (MSDC + 0x10)
#define MSDC_FIFOCS     (MSDC + 0x14)
#define SDC_CFG         (MSDC + 0x30)
#define SDC_CMD         (MSDC + 0x34)
#define SDC_ARG         (MSDC + 0x38)
#define SDC_STS         (MSDC + 0x3C)
#define SDC_RESP0       (MSDC + 0x40)
#define SDC_BLK_NUM     (MSDC + 0x50)
#define SDC_ADV_CFG0    (MSDC + 0x64)
#define DMA_SA_H4BIT    (MSDC + 0x8C)
#define MSDC_DMA_SA     (MSDC + 0x90)
#define MSDC_DMA_CTRL   (MSDC + 0x98)
#define MSDC_DMA_CFG    (MSDC + 0x9C)
#define MSDC_DMA_LEN    (MSDC + 0xA8)
#define MSDC_PATCH0     (MSDC + 0xB0)
#define MSDC_PATCH1     (MSDC + 0xB4)
#define MSDC_PATCH2     (MSDC + 0xB8)
#define EMMC50_CFG0     (MSDC + 0x208)
#define SDC_FIFO_CFG    (MSDC + 0x228)
#define TOP_CONTROL     (MSDC_TOP + 0x00)
#define TOP_CMD         (MSDC_TOP + 0x04)

#define INT_CMDRDY      BIT8
#define INT_CMDTMO      BIT9
#define INT_RSPCRC      BIT10
#define INT_XFER_COMPL  BIT12
#define INT_DATTMO      BIT14
#define INT_DATCRC      BIT15
#define INT_CMD_ALL     (INT_CMDRDY | INT_CMDTMO | INT_RSPCRC)
#define INT_DAT_ALL     (INT_XFER_COMPL | INT_DATTMO | INT_DATCRC)

/* SDC_CMD response types */
#define RSP_NONE  0U
#define RSP_R1    1U            /* also R5, R6, R7 */
#define RSP_R2    2U
#define RSP_R3    3U
#define RSP_R1B   7U
#define CMD_SINGLE      BIT11
#define CMD_MULTI       BIT12
#define CMD_STOP        BIT14
#define CMD_BLKLEN(n)   ((UINT32)(n) << 16)

/*
 * 0: this driver is all there is; Windows does not see the slot (no SDH0 in the DSDT).
 * 1: at ExitBootServices the hypervisor takes MSDC1 over as a virtual SDHCI (HVC #4).
 */
#define ONYX_VSDHCI_HANDOFF  1

#define BOUNCE_BYTES    SIZE_1MB
#define MAX_BLOCKS      (BOUNCE_BYTES / 512)

#pragma pack(1)
typedef struct {
  VENDOR_DEVICE_PATH          Ctrl;
  SD_DEVICE_PATH              Sd;       /* Messaging / 0x1A: tells bootmgfw this is SD */
  EFI_DEVICE_PATH_PROTOCOL    End;
} ONYX_SD_DP;
#pragma pack()

STATIC UINT8    *mBounce;
STATIC BOOLEAN  mHighCap;
STATIC UINT32   mRca;

STATIC EFI_STATUS
MsdcReset (VOID)
{
  MmioOr32 (MSDC_CFG, BIT2);
  if (!OnyxPoll (MSDC_CFG, BIT2, 0, 10000)) {
    return EFI_TIMEOUT;
  }
  MmioOr32 (MSDC_FIFOCS, BIT31);
  if (!OnyxPoll (MSDC_FIFOCS, BIT31, 0, 10000)) {
    return EFI_TIMEOUT;
  }
  MmioWrite32 (MSDC_INT, MmioRead32 (MSDC_INT));
  return EFI_SUCCESS;
}

/* Source 200 MHz. CKMOD 0: SCLK = 200 MHz / (4 * Div). Div 125 = 400 kHz, 2 = 25 MHz, 1 = 50 MHz */
STATIC VOID
MsdcSetDiv (UINT32 Div)
{
  MmioAnd32 (MSDC_CFG, ~BIT1);                              /* card clock off */
  MmioWrite32 (IFR_CG3_SET, BIT10);                         /* gate source while switching */
  MmioAndThenOr32 (MSDC_CFG, ~((3U << 20) | (0xFFFU << 8) | BIT22), Div << 8);
  MmioWrite32 (IFR_CG3_CLR, BIT10);
  OnyxPoll (MSDC_CFG, BIT7, BIT7, 10000);                   /* CKSTB */
  MmioOr32 (MSDC_CFG, BIT1);
}

STATIC EFI_STATUS
MsdcHostInit (VOID)
{
  UINT32  Pb1, Pb2;

  /* --- pins: 87 CMD, 88 CLK, 89..92 DAT0..3 = function 1; 7 = card detect input --- */
  MmioAndThenOr32 (GPIO_MODE (87), ~0x3FE00000U, 0x09200000U);   /* pins 87, 88, 89 */
  MmioAndThenOr32 (GPIO_MODE (90), ~0x000001FFU, 0x00000049U);   /* pins 90, 91, 92 */
  MmioAndThenOr32 (GPIO_PUPD_80, ~0x001FFFF8U, 0x00049388U);     /* CMD/DAT up 01, CLK down 10 */
  MmioAndThenOr32 (GPIO_DRV_740, ~0x07770000U, 0x01110000U);     /* 4 mA */
  MmioOr32 (GPIO_IES_0, 0xF0000000U | BIT1);
  MmioOr32 (GPIO_IES_1, BIT1 | BIT0);
  GpioSetMode (7, 0);
  MmioWrite32 (GPIO_DIR_CLR (7), BIT7);
  MmioOr32 (GPIO_PULLEN_0, BIT7);
  MmioOr32 (GPIO_PULLSEL_0, BIT7);

  /* --- power cycle: puts the card back to 3 V signalling whatever ran before --- */
  PmicUpdate (MT6357_VMC_CON0,  1, 0);
  PmicUpdate (MT6357_VMCH_CON0, 1, 0);
  MicroSecondDelay (100000);
  PmicUpdate (MT6357_VMCH_ANA, 0x0700, 0x0300);             /* 3.0 V, the board's maximum */
  PmicUpdate (MT6357_VMC_ANA,  0x0F00, 0x0B00);             /* 3.0 V */
  PmicUpdate (MT6357_VMCH_CON0, 1, 1);
  MicroSecondDelay (1000);
  PmicUpdate (MT6357_VMC_CON0,  1, 1);
  MicroSecondDelay (10000);

  /* --- MSDCPLL 400 MHz. Shared with eMMC: only touched when it is off --- */
  if ((MmioRead32 (APM_MSDCPLL_CON0) & BIT0) == 0) {
    MmioOr32  (APM_MSDCPLL_PWR, BIT0);
    MicroSecondDelay (1);
    MmioAnd32 (APM_MSDCPLL_PWR, ~BIT1);
    MicroSecondDelay (1);
    MmioWrite32 (APM_MSDCPLL_CON1, 0x831EC4EC);             /* /8, PCW 0x1EC4EC */
    MmioOr32  (APM_MSDCPLL_CON0, BIT0);
    MicroSecondDelay (20);
  }
  MmioWrite32 (TOP_CLK_CFG_3_CLR, 0x00870000);
  MmioWrite32 (TOP_CLK_CFG_3_SET, 0x00010000);              /* msdcpll_d2 = 200 MHz */
  MmioWrite32 (TOP_CLK_CFG_UPDATE, BIT14);
  MmioWrite32 (IFR_CG1_CLR, BIT4);
  MmioWrite32 (IFR_CG3_CLR, BIT10);
  MicroSecondDelay (10);

  /* --- controller --- */
  MmioOr32 (MSDC_CFG, BIT1 | BIT0);                         /* SD/MMC mode */
  if (EFI_ERROR (MsdcReset ())) {
    return EFI_DEVICE_ERROR;
  }
  MmioWrite32 (MSDC_INTEN, 0);
  MmioAnd32 (MSDC_PS, ~BIT0);                               /* no internal card detect */
  MmioWrite32 (TOP_CONTROL, 0);
  MmioWrite32 (TOP_CMD, 0);
  MmioWrite32 (MSDC_IOCON, 0);
  MmioWrite32 (MSDC_PATCH0, 0x403C0446);
  Pb2 = MmioRead32 (MSDC_PATCH2);
  Pb1 = 0xFFFE4309;
  if ((MmioRead32 (MSDC + 0x21C) & (0xFU << 24)) == 0) {
    Pb1 |= BIT16;                                           /* single burst if AXI_LEN is 0 */
  }
  MmioAnd32 (SDC_FIFO_CFG, ~(BIT25 | BIT24));
  Pb2 = (Pb2 & ~(BIT15 | (3U << 2))) | (3U << 2) | BIT28 | BIT1;
  MmioWrite32 (MSDC_PATCH1, Pb1);
  MmioWrite32 (MSDC_PATCH2, Pb2);
  MmioOr32 (EMMC50_CFG0, BIT4);
  MmioWrite32 (TOP_CONTROL, BIT15 | BIT13);
  MmioWrite32 (TOP_CMD, BIT11);
  MmioAnd32 (SDC_ADV_CFG0, ~BIT19);
  /* 1-bit bus, no SDIO, data timeout (3 + 1) * 2^20 clocks */
  MmioAndThenOr32 (SDC_CFG, ~((0xFFU << 24) | BIT20 | BIT19 | (3U << 16) | BIT1), 3U << 24);
  MsdcSetDiv (125);
  MicroSecondDelay (1000);                                  /* > 74 clocks at 400 kHz */
  return EFI_SUCCESS;
}

STATIC EFI_STATUS
MsdcCmd (UINT32 Idx, UINT32 Arg, UINT32 Rsp, UINT32 Extra, UINT32 *Resp)
{
  UINT32  Int, Us;

  if (!OnyxPoll (SDC_STS, BIT1, 0, 20000)) {
    MsdcReset ();
    return EFI_TIMEOUT;
  }
  if ((Rsp == RSP_R1B) || ((Extra & (CMD_SINGLE | CMD_MULTI)) != 0)) {
    if (!OnyxPoll (SDC_STS, BIT0, 0, 20000) || !OnyxPoll (MSDC_PS, BIT16, BIT16, 1000000)) {
      MsdcReset ();
      return EFI_TIMEOUT;
    }
  }
  MmioWrite32 (MSDC_INT, INT_CMD_ALL);
  MmioWrite32 (SDC_ARG, Arg);
  MmioWrite32 (SDC_CMD, Idx | (Rsp << 7) | Extra);
  for (Us = 0; ; Us++) {
    Int = MmioRead32 (MSDC_INT) & INT_CMD_ALL;
    if (Int != 0) {
      break;
    }
    if (Us > 500000) {
      Int = INT_CMDTMO;
      break;
    }
    MicroSecondDelay (1);
  }
  MmioWrite32 (MSDC_INT, Int);
  if ((Int & INT_CMDRDY) == 0) {
    MsdcReset ();
    return ((Int & INT_CMDTMO) != 0) ? EFI_TIMEOUT : EFI_CRC_ERROR;
  }
  if (Resp != NULL) {
    if (Rsp == RSP_R2) {                                    /* Resp[0] = bits 127:96 */
      Resp[0] = MmioRead32 (SDC_RESP0 + 12);
      Resp[1] = MmioRead32 (SDC_RESP0 + 8);
      Resp[2] = MmioRead32 (SDC_RESP0 + 4);
      Resp[3] = MmioRead32 (SDC_RESP0);
    } else {
      Resp[0] = MmioRead32 (SDC_RESP0);
    }
  }
  return EFI_SUCCESS;
}

/* Dma: physical (= virtual) address, below 4 GiB, 64-byte aligned */
STATIC EFI_STATUS
MsdcReadDma (UINT32 Idx, UINT32 Arg, UINT32 BlkLen, UINT32 Blocks, VOID *Dma)
{
  UINTN       Bytes = (UINTN)BlkLen * Blocks;
  UINT32      Int, Us, R1;
  EFI_STATUS  Status;

  WriteBackInvalidateDataCacheRange (Dma, Bytes);
  MmioAnd32 (MSDC_CFG, ~BIT3);                              /* DMA, not PIO */
  MmioWrite32 (MSDC_DMA_CFG, 0);
  MmioOr32 (MSDC_FIFOCS, BIT31);
  OnyxPoll (MSDC_FIFOCS, BIT31, 0, 1000);
  MmioWrite32 (MSDC_INT, INT_DAT_ALL | INT_CMD_ALL);
  MmioAnd32 (DMA_SA_H4BIT, ~0xFU);
  MmioWrite32 (MSDC_DMA_SA, (UINT32)(UINTN)Dma);
  MmioWrite32 (MSDC_DMA_LEN, (UINT32)Bytes);
  MmioWrite32 (SDC_BLK_NUM, Blocks);

  Status = MsdcCmd (Idx, Arg, RSP_R1,
             ((Blocks > 1) ? CMD_MULTI : CMD_SINGLE) | CMD_BLKLEN (BlkLen), &R1);
  if (EFI_ERROR (Status)) {
    return Status;
  }
  /* basic DMA: 64-byte burst, last buffer, start */
  MmioWrite32 (MSDC_DMA_CTRL, (6U << 12) | BIT10 | BIT0);
  for (Us = 0, Int = 0; Us < 5000000; Us++) {
    Int = MmioRead32 (MSDC_INT) & INT_DAT_ALL;
    if (Int != 0) {
      break;
    }
    MicroSecondDelay (1);
  }
  MmioWrite32 (MSDC_DMA_CTRL, (6U << 12) | BIT10 | BIT1);   /* stop */
  OnyxPoll (MSDC_DMA_CFG, BIT0, 0, 10000);
  MmioWrite32 (MSDC_INT, INT_DAT_ALL);
  if (Blocks > 1) {
    MsdcCmd (12, 0, RSP_R1B, CMD_STOP, NULL);
  }
  if ((Int & (INT_XFER_COMPL | INT_DATTMO | INT_DATCRC)) != INT_XFER_COMPL) {
    MsdcReset ();
    return ((Int & INT_DATCRC) != 0) ? EFI_CRC_ERROR : EFI_TIMEOUT;
  }
  InvalidateDataCacheRange (Dma, Bytes);
  return EFI_SUCCESS;
}

STATIC UINT64
CsdBlocks (CONST UINT32 *Csd)
{
  if ((Csd[0] >> 30) == 1) {                                /* CSD v2: SDHC / SDXC */
    return ((UINT64)((((Csd[1] & 0x3FU) << 16) | (Csd[2] >> 16)) + 1U)) << 10;
  } else {                                                  /* CSD v1: SDSC */
    UINT32  BlLen = (Csd[1] >> 16) & 0xFU;
    UINT32  CSize = ((Csd[1] & 0x3FFU) << 2) | (Csd[2] >> 30);
    UINT32  Mult  = (Csd[2] >> 15) & 7U;
    return LShiftU64 ((UINT64)(CSize + 1U), Mult + 2U + BlLen - 9U);
  }
}

STATIC EFI_STATUS
CardInit (UINT64 *Blocks)
{
  UINT32      R[4], Ocr = 0, Try, V2;
  EFI_STATUS  Status;

  MsdcCmd (0, 0, RSP_NONE, 0, NULL);
  MicroSecondDelay (1000);
  Status = MsdcCmd (8, 0x1AA, RSP_R1, 0, R);
  V2     = (!EFI_ERROR (Status) && ((R[0] & 0xFFF) == 0x1AA)) ? BIT30 : 0;
  for (Try = 0; Try < 200; Try++) {                         /* up to ~2 s */
    Status = MsdcCmd (55, 0, RSP_R1, 0, R);
    if (!EFI_ERROR (Status)) {
      Status = MsdcCmd (41, V2 | 0x00060000, RSP_R3, 0, &Ocr);  /* 2.9-3.1 V, no 1.8 V request */
    }
    if (!EFI_ERROR (Status) && ((Ocr & BIT31) != 0)) {
      break;
    }
    MicroSecondDelay (10000);
  }
  if (Try == 200) {
    return EFI_NO_MEDIA;
  }
  mHighCap = (Ocr & BIT30) != 0;

  if (EFI_ERROR (Status = MsdcCmd (2, 0, RSP_R2, 0, R)))        return Status;
  if (EFI_ERROR (Status = MsdcCmd (3, 0, RSP_R1, 0, R)))        return Status;
  mRca = R[0] & 0xFFFF0000U;
  if (EFI_ERROR (Status = MsdcCmd (9, mRca, RSP_R2, 0, R)))     return Status;
  *Blocks = CsdBlocks (R);
  if (EFI_ERROR (Status = MsdcCmd (7, mRca, RSP_R1B, 0, R)))    return Status;
  if (EFI_ERROR (Status = MsdcCmd (16, 512, RSP_R1, 0, R)))     return Status;

  /* 4-bit bus */
  if (EFI_ERROR (Status = MsdcCmd (55, mRca, RSP_R1, 0, R)))    return Status;
  if (EFI_ERROR (Status = MsdcCmd (6, 2, RSP_R1, 0, R)))        return Status;
  MmioAndThenOr32 (SDC_CFG, ~(3U << 16), 1U << 16);
  MsdcSetDiv (2);                                           /* 25 MHz */

  /* CMD6 mode 1, access mode 1: High Speed. Byte 16 low nibble tells what was selected */
  Status = MsdcReadDma (6, 0x80FFFFF1, 64, 1, mBounce);
  if (!EFI_ERROR (Status) && ((mBounce[16] & 0xF) == 1)) {
    MicroSecondDelay (10);
    MsdcSetDiv (1);                                         /* 50 MHz */
  }
  return EFI_SUCCESS;
}

/* ---------- BlockIO ---------- */
STATIC EFI_BLOCK_IO_MEDIA  mMedia = {
  .MediaId = 0x53443031, .RemovableMedia = FALSE, .MediaPresent = TRUE,
  .LogicalPartition = FALSE, .ReadOnly = TRUE, .WriteCaching = FALSE,
  .BlockSize = 512, .IoAlign = 4
};

STATIC EFI_STATUS EFIAPI
SdReset (EFI_BLOCK_IO_PROTOCOL *This, BOOLEAN Extended)
{
  return EFI_SUCCESS;
}

STATIC EFI_STATUS EFIAPI
SdRead (EFI_BLOCK_IO_PROTOCOL *This, UINT32 MediaId, EFI_LBA Lba, UINTN Size, VOID *Buffer)
{
  UINT8       *Out = Buffer;
  UINTN       Left = Size / 512, Try;
  UINT32      Now;
  BOOLEAN     Direct = (((UINTN)Buffer & 63) == 0);         /* whole cache lines: DMA in place */
  EFI_STATUS  Status = EFI_SUCCESS;

  if (MediaId != mMedia.MediaId)                    return EFI_MEDIA_CHANGED;
  if (Size == 0)                                    return EFI_SUCCESS;
  if (Buffer == NULL)                               return EFI_INVALID_PARAMETER;
  if ((Size % 512) != 0)                            return EFI_BAD_BUFFER_SIZE;
  if ((Lba > mMedia.LastBlock) || (Left > mMedia.LastBlock - Lba + 1)) return EFI_INVALID_PARAMETER;

  while (Left != 0) {
    Now = (UINT32)MIN (Left, (UINTN)MAX_BLOCKS);
    for (Try = 0; Try < 3; Try++) {
      Status = MsdcReadDma ((Now > 1) ? 18 : 17,
                 mHighCap ? (UINT32)Lba : (UINT32)(Lba * 512), 512, Now,
                 Direct ? Out : mBounce);
      if (!EFI_ERROR (Status)) {
        break;
      }
    }
    if (EFI_ERROR (Status)) {
      DEBUG ((DEBUG_ERROR, "OnyxMsdc1: read lba %Lx n %x: %r\n", Lba, Now, Status));
      return EFI_DEVICE_ERROR;
    }
    if (!Direct) {
      CopyMem (Out, mBounce, (UINTN)Now * 512);
    }
    Out  += (UINTN)Now * 512;
    Lba  += Now;
    Left -= Now;
  }
  return EFI_SUCCESS;
}

STATIC EFI_STATUS EFIAPI
SdWrite (EFI_BLOCK_IO_PROTOCOL *This, UINT32 MediaId, EFI_LBA Lba, UINTN Size, VOID *Buffer)
{
  return EFI_WRITE_PROTECTED;                               /* on purpose: the loader only reads */
}

STATIC EFI_STATUS EFIAPI
SdFlush (EFI_BLOCK_IO_PROTOCOL *This)
{
  return EFI_SUCCESS;
}

STATIC EFI_BLOCK_IO_PROTOCOL  mBlockIo = {
  EFI_BLOCK_IO_PROTOCOL_REVISION, &mMedia, SdReset, SdRead, SdWrite, SdFlush
};

STATIC ONYX_SD_DP  mDp = {
  { { HARDWARE_DEVICE_PATH, HW_VENDOR_DP, { sizeof (VENDOR_DEVICE_PATH), 0 } },
    { 0x4f4e5958, 0x5254, 0x5344, { 0x4d, 0x53, 0x44, 0x43, 0x31, 0x30, 0x30, 0x31 } } },
  { { MESSAGING_DEVICE_PATH, MSG_SD_DP, { sizeof (SD_DEVICE_PATH), 0 } }, 1 },
  { END_DEVICE_PATH_TYPE, END_ENTIRE_DEVICE_PATH_SUBTYPE, { sizeof (EFI_DEVICE_PATH_PROTOCOL), 0 } }
};

#if ONYX_VSDHCI_HANDOFF
STATIC EFI_EVENT  mExitBs;

STATIC VOID EFIAPI
OnExitBs (EFI_EVENT Event, VOID *Context)
{
  __asm__ volatile ("hvc #4" ::: "x0", "x1", "x2", "x3", "memory");
}
#endif

EFI_STATUS EFIAPI
OnyxMsdc1Initialize (EFI_HANDLE ImageHandle, EFI_SYSTEM_TABLE *SystemTable)
{
  EFI_PHYSICAL_ADDRESS  Page = 0xFFFFFFFFULL;
  UINT64                Blocks = 0;
  EFI_HANDLE            Handle = NULL;
  EFI_STATUS            Status;

  Status = gBS->AllocatePages (AllocateMaxAddress, EfiBootServicesData,
                  EFI_SIZE_TO_PAGES (BOUNCE_BYTES), &Page);
  if (EFI_ERROR (Status)) {
    return Status;
  }
  mBounce = (UINT8 *)(UINTN)Page;
  Status  = MsdcHostInit ();
#if ONYX_VSDHCI_HANDOFF
  /* also without a card: Windows must never see the raw MSDC registers as an SDHCI */
  gBS->CreateEvent (EVT_SIGNAL_EXIT_BOOT_SERVICES, TPL_NOTIFY, OnExitBs, NULL, &mExitBs);
#endif
  if (!EFI_ERROR (Status)) {
    Status = ((MmioRead32 (GPIO_DIN (7)) & BIT7) != 0) ?    /* high = card present */
             CardInit (&Blocks) : EFI_NO_MEDIA;
  }
  if (EFI_ERROR (Status) || (Blocks == 0)) {
    DEBUG ((DEBUG_ERROR, "OnyxMsdc1: no card: %r\n", Status));
    gBS->FreePages (Page, EFI_SIZE_TO_PAGES (BOUNCE_BYTES));
#if ONYX_VSDHCI_HANDOFF
    return EFI_SUCCESS;                                     /* stay loaded: OnExitBs is still registered */
#else
    return EFI_NOT_FOUND;
#endif
  }
  mMedia.LastBlock = Blocks - 1;
  DEBUG ((DEBUG_ERROR, "OnyxMsdc1: %Lu blocks, cfg %08x\n", Blocks, MmioRead32 (MSDC_CFG)));
  return gBS->InstallMultipleProtocolInterfaces (&Handle,
                &gEfiBlockIoProtocolGuid, &mBlockIo,
                &gEfiDevicePathProtocolGuid, &mDp, NULL);
}
