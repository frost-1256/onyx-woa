/*
 * OnyxConnsysDxe - Loads MT6631 Connsys firmware from ESP \woa\fw\ into the reserved staging
 * buffer at 0xB4200000 on ReadyToBoot, then invokes EL2 HVC #6 (hv_connsys_boot) so Connsys MCU
 * is powered on, patched, and RF-calibrated before Windows boots.
 */
#include <Uefi.h>
#include <Guid/FileInfo.h>
#include <Protocol/SimpleFileSystem.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/CacheMaintenanceLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiLib.h>

#define CONSYS_STAGE_PA     0xB4200000ULL
#define CONSYS_STAGE_MAX    0x00100000U     /* 1 MiB (0xB4200000..0xB42FFFFF) */
#define CONSYS_STAGE_MAGIC  0x31574643U     /* "CFW1" */

typedef struct {
  UINT32 Magic;
  UINT32 McuOff,   McuSize;
  UINT32 BtOff,    BtSize;
  UINT32 WifiOff,  WifiSize;
  UINT32 PatchOff, PatchSize;
} CONSYS_FW_STAGE;

STATIC BOOLEAN mConnsysTried = FALSE;

STATIC
EFI_STATUS
ReadFileIntoStage (
  IN  EFI_FILE_PROTOCOL  *Root,
  IN  CONST CHAR16       *Path,
  IN OUT UINT32          *Cursor,
  OUT UINT32             *OutOff,
  OUT UINT32             *OutSize
  )
{
  EFI_STATUS         Status;
  EFI_FILE_PROTOCOL  *File = NULL;
  UINT8              InfoBuf[256];
  UINTN              InfoSz = sizeof (InfoBuf);
  UINTN              FileSz;
  UINT32             Off;

  Status = Root->Open (Root, &File, (CHAR16 *)Path, EFI_FILE_MODE_READ, 0);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  Status = File->GetInfo (File, &gEfiFileInfoGuid, &InfoSz, InfoBuf);
  if (EFI_ERROR (Status)) {
    File->Close (File);
    return Status;
  }

  FileSz = (UINTN)((EFI_FILE_INFO *)InfoBuf)->FileSize;
  Off = (*Cursor + 63U) & ~63U;
  if (FileSz == 0 || Off + FileSz > CONSYS_STAGE_MAX) {
    File->Close (File);
    return EFI_OUT_OF_RESOURCES;
  }

  Status = File->Read (File, &FileSz, (VOID *)(UINTN)(CONSYS_STAGE_PA + Off));
  File->Close (File);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  *OutOff  = Off;
  *OutSize = (UINT32)FileSz;
  *Cursor  = Off + (UINT32)FileSz;
  return EFI_SUCCESS;
}

STATIC
VOID
EFIAPI
OnReadyToBoot (
  IN EFI_EVENT  Event,
  IN VOID       *Context
  )
{
  EFI_STATUS                       Status;
  EFI_HANDLE                       *Handles = NULL;
  UINTN                            Count = 0;
  UINTN                            Idx;
  EFI_SIMPLE_FILE_SYSTEM_PROTOCOL  *Fs;
  EFI_FILE_PROTOCOL                *Root = NULL;
  CONSYS_FW_STAGE                  *St = (CONSYS_FW_STAGE *)(UINTN)CONSYS_STAGE_PA;
  UINT32                           Cursor;

  (VOID)Event;
  (VOID)Context;

  if (mConnsysTried) {
    return;
  }
  mConnsysTried = TRUE;

  Status = gBS->LocateHandleBuffer (
                  ByProtocol,
                  &gEfiSimpleFileSystemProtocolGuid,
                  NULL,
                  &Count,
                  &Handles
                  );
  if (EFI_ERROR (Status) || Count == 0) {
    return;
  }

  BOOLEAN  FoundFw = FALSE;
  for (Idx = 0; Idx < Count; ++Idx) {
    Status = gBS->HandleProtocol (Handles[Idx], &gEfiSimpleFileSystemProtocolGuid, (VOID **)&Fs);
    if (EFI_ERROR (Status)) {
      continue;
    }
    Status = Fs->OpenVolume (Fs, &Root);
    if (EFI_ERROR (Status)) {
      continue;
    }

    ZeroMem (St, sizeof (*St));
    Cursor = 0x40U;

    if (EFI_ERROR (ReadFileIntoStage (Root, L"\\woa\\fw\\soc1_0_ram_mcu_1a_1_hdr.bin",   &Cursor, &St->McuOff,   &St->McuSize)) ||
        EFI_ERROR (ReadFileIntoStage (Root, L"\\woa\\fw\\soc1_0_ram_bt_1a_1_hdr.bin",    &Cursor, &St->BtOff,    &St->BtSize)) ||
        EFI_ERROR (ReadFileIntoStage (Root, L"\\woa\\fw\\soc1_0_ram_wifi_1a_1_hdr.bin",  &Cursor, &St->WifiOff,  &St->WifiSize)) ||
        EFI_ERROR (ReadFileIntoStage (Root, L"\\woa\\fw\\soc1_0_patch_mcu_1a_1_hdr.bin", &Cursor, &St->PatchOff, &St->PatchSize)))
    {
      Root->Close (Root);
      continue;
    }
    Root->Close (Root);
    FoundFw = TRUE;

    St->Magic = CONSYS_STAGE_MAGIC;
    WriteBackInvalidateDataCacheRange ((VOID *)(UINTN)CONSYS_STAGE_PA, Cursor);

    Print (L"[OnyxConnsys] Booting MT6631 Connsys MCU (%u B)...\r\n", Cursor);
    register UINT64 x0 __asm__("x0") = CONSYS_STAGE_PA;
    register UINT64 x1 __asm__("x1") = 0;
    __asm__ volatile ("hvc #6" : "+r"(x0), "+r"(x1) :: "memory");

    if ((INT64)x0 == 0) {
      Print (L"[OnyxConnsys] MT6631 ready (A-Die=0x%04x, RF cal OK)\r\n", (UINT32)x1);
      gBS->Stall (500000);
    } else {
      Print (L"[OnyxConnsys] WARN: Connsys boot rc=%d dbg=0x%08x\r\n", (INT32)(INT64)x0, (UINT32)x1);
      gBS->Stall (4000000);
    }
    break;
  }

  if (!FoundFw) {
    Print (L"[OnyxConnsys] WARN: \\woa\\fw\\ firmware files not found on ESP!\r\n");
    gBS->Stall (3000000);
  }

  FreePool (Handles);
}

EFI_STATUS
EFIAPI
OnyxConnsysEntry (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  EFI_EVENT  Evt;

  (VOID)ImageHandle;
  (VOID)SystemTable;

  return gBS->CreateEventEx (
                EVT_NOTIFY_SIGNAL,
                TPL_CALLBACK,
                OnReadyToBoot,
                NULL,
                &gEfiEventReadyToBootGuid,
                &Evt
                );
}
