#include <Uefi.h>
#include <Guid/EventGroup.h>
#include <Guid/ShellVariableGuid.h>
#include <Protocol/GraphicsOutput.h>
#include <Protocol/SimpleTextIn.h>
#include <Protocol/SimpleFileSystem.h>
#include <Protocol/LoadedImage.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/DevicePathLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/PlatformBootManagerLib.h>
#include <Library/PrintLib.h>
#include <Library/UefiBootManagerLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiLib.h>

VOID
EFIAPI
PlatformBootManagerBeforeConsole (
  VOID
  )
{
  STATIC BOOLEAN            mEndOfDxeSignaled = FALSE;
  EFI_STATUS                Status;
  EFI_HANDLE                *Handles = NULL;
  UINTN                     Count    = 0;
  UINTN                     Idx;
  EFI_DEVICE_PATH_PROTOCOL  *Dp;

  /* Signal EndOfDxe once so SecurityStubDxe allows loading 3rd-party EFI binaries (bootmgfw.efi!) */
  if (!mEndOfDxeSignaled) {
    mEndOfDxeSignaled = TRUE;
    EfiEventGroupSignal (&gEfiEndOfDxeEventGroupGuid);
  }

  /* Add all Graphics Output Protocol handles to ConOut */
  Status = gBS->LocateHandleBuffer (
                  ByProtocol,
                  &gEfiGraphicsOutputProtocolGuid,
                  NULL,
                  &Count,
                  &Handles
                  );
  if (!EFI_ERROR (Status)) {
    for (Idx = 0; Idx < Count; Idx++) {
      Status = gBS->HandleProtocol (Handles[Idx], &gEfiDevicePathProtocolGuid, (VOID **)&Dp);
      if (!EFI_ERROR (Status) && (Dp != NULL)) {
        EfiBootManagerUpdateConsoleVariable (ConOut, Dp, NULL);
      }
    }
    FreePool (Handles);
  }

  /* Add all SimpleTextIn handles (e.g., UsbKbDxe) to ConIn so USB keyboards work in Shell/BootMgr */
  Handles = NULL;
  Count   = 0;
  Status = gBS->LocateHandleBuffer (
                  ByProtocol,
                  &gEfiSimpleTextInProtocolGuid,
                  NULL,
                  &Count,
                  &Handles
                  );
  if (!EFI_ERROR (Status)) {
    for (Idx = 0; Idx < Count; Idx++) {
      Status = gBS->HandleProtocol (Handles[Idx], &gEfiDevicePathProtocolGuid, (VOID **)&Dp);
      if (!EFI_ERROR (Status) && (Dp != NULL)) {
        EfiBootManagerUpdateConsoleVariable (ConIn, Dp, NULL);
      }
    }
    FreePool (Handles);
  }
}

STATIC
VOID
TryBootWindowsRt (
  VOID
  )
{
  EFI_STATUS                       Status;
  EFI_HANDLE                       *Handles = NULL;
  UINTN                            Count    = 0;
  UINTN                            Idx;
  EFI_SIMPLE_FILE_SYSTEM_PROTOCOL  *Fs;
  EFI_FILE_PROTOCOL                *Root;
  EFI_FILE_PROTOCOL                *File;
  EFI_DEVICE_PATH_PROTOCOL         *FilePath;
  EFI_HANDLE                       ImageHandle = NULL;

  STATIC CONST CHAR16  *BootPaths[] = {
    L"\\EFI\\Microsoft\\Boot\\bootmgfw.efi",
    L"\\EFI\\Boot\\bootaa64.efi"
  };

  Status = gBS->LocateHandleBuffer (
                  ByProtocol,
                  &gEfiSimpleFileSystemProtocolGuid,
                  NULL,
                  &Count,
                  &Handles
                  );
  if (EFI_ERROR (Status)) {
    Print (L"[OnyxRtUEFI] No FAT filesystems found (%r)\r\n", Status);
    return;
  }

  Print (L"[Onyx64UEFI] Scanning %u FAT volume(s) for Windows 10X / ARM64...\r\n", (UINT32)Count);

  for (Idx = 0; Idx < Count; Idx++) {
    UINTN  PathIdx;
    Status = gBS->HandleProtocol (Handles[Idx], &gEfiSimpleFileSystemProtocolGuid, (VOID **)&Fs);
    if (EFI_ERROR (Status)) continue;
    Status = Fs->OpenVolume (Fs, &Root);
    if (EFI_ERROR (Status)) continue;

    for (PathIdx = 0; PathIdx < ARRAY_SIZE (BootPaths); PathIdx++) {
      Status = Root->Open (Root, &File, (CHAR16 *)BootPaths[PathIdx], EFI_FILE_MODE_READ, 0);
      if (!EFI_ERROR (Status)) {
        File->Close (File);
        Root->Close (Root);
        Print (L"[OnyxRtUEFI] Found %s on FS%u:! Loading...\r\n", BootPaths[PathIdx], (UINT32)Idx);
        FilePath = FileDevicePath (Handles[Idx], BootPaths[PathIdx]);
        if (FilePath != NULL) {
          UINTN   ExitDataSize = 0;
          CHAR16  *ExitData    = NULL;
          Status = gBS->LoadImage (TRUE, gImageHandle, FilePath, NULL, 0, &ImageHandle);
          Print (L"[OnyxRtUEFI] LoadImage(%s) -> %r (0x%x)\r\n", BootPaths[PathIdx], Status, (UINT32)Status);
          if (!EFI_ERROR (Status)) {
            EfiSignalEventReadyToBoot ();
            Print (L"[OnyxRtUEFI] Calling StartImage(%s)...\r\n", BootPaths[PathIdx]);
            Status = gBS->StartImage (ImageHandle, &ExitDataSize, &ExitData);
            Print (L"[OnyxRtUEFI] StartImage(%s) returned: %r (0x%x)\r\n", BootPaths[PathIdx], Status, (UINT32)Status);
            if ((ExitData != NULL) && (ExitDataSize > 0)) {
              Print (L"[OnyxRtUEFI] ExitData: %s\r\n", ExitData);
              FreePool (ExitData);
            }
          }
          FreePool (FilePath);
        }
        Print (L"[OnyxRtUEFI] Waiting 15s before trying next / UEFI Shell...\r\n");
        gBS->Stall (15000000);
        /* Try next boot path on same volume if this one returned */
        Status = Fs->OpenVolume (Fs, &Root);
        if (EFI_ERROR (Status)) break;
      }
    }
    Root->Close (Root);
  }
  FreePool (Handles);
}

STATIC
VOID
LaunchEmbeddedShell (
  VOID
  )
{
  EFI_STATUS                    Status;
  EFI_BOOT_MANAGER_LOAD_OPTION  ShellOption;
  MEDIA_FW_VOL_FILEPATH_DEVICE_PATH  ShellNode;
  EFI_LOADED_IMAGE_PROTOCOL     *LoadedImage;
  EFI_DEVICE_PATH_PROTOCOL      *DevicePath;

  Status = gBS->HandleProtocol (gImageHandle, &gEfiLoadedImageProtocolGuid, (VOID **)&LoadedImage);
  if (EFI_ERROR (Status)) {
    return;
  }

  EfiInitializeFwVolDevicepathNode (&ShellNode, &gUefiShellFileGuid);
  DevicePath = AppendDevicePathNode (
                 DevicePathFromHandle (LoadedImage->DeviceHandle),
                 (EFI_DEVICE_PATH_PROTOCOL *)&ShellNode
                 );
  if (DevicePath == NULL) {
    return;
  }

  Status = EfiBootManagerInitializeLoadOption (
             &ShellOption,
             LoadOptionNumberUnassigned,
             LoadOptionTypeBoot,
             LOAD_OPTION_ACTIVE,
             L"UEFI Shell (AArch64)",
             DevicePath,
             NULL,
             0
             );
  FreePool (DevicePath);
  if (!EFI_ERROR (Status)) {
    EfiBootManagerBoot (&ShellOption);
    EfiBootManagerFreeLoadOption (&ShellOption);
  }
}

VOID
EFIAPI
PlatformBootManagerAfterConsole (
  VOID
  )
{
  EFI_SYSTEM_TABLE  *St = gST;

  /* Hand off framebuffer cleanly from EL2 early console to UEFI GOP */
  __asm__ volatile ("hvc #5" ::: "x0", "x1", "x2", "x3", "memory");
  if (gST->ConOut != NULL) {
    gST->ConOut->ClearScreen (gST->ConOut);
  }

  gST->ConOut->SetAttribute (gST->ConOut, EFI_LIGHTCYAN | EFI_BACKGROUND_BLACK);
  Print (L"====================================================\r\n");
  Print (L"  Amazon Fire HD 8 (onyx / MT8168) AArch64 EDK2 UEFI\r\n");
  Print (L"  Running under onyx-10x-hv (EL2 Virtual GICv2 + PSCI 1.0)\r\n");
  Print (L"====================================================\r\n");
  gST->ConOut->SetAttribute (gST->ConOut, EFI_LIGHTGRAY | EFI_BACKGROUND_BLACK);
  Print (L"  UEFI Rev  : %u.%u  |  Arch: AArch64 (ARM64)\r\n",
         St->Hdr.Revision >> 16, St->Hdr.Revision & 0xFFFF);
  Print (L"  GOP FB    : 800x1280 ARGB8888 @ 0xB7850000\r\n");
  Print (L"  ACPI 5.0  : FADT + MADT(GICv2) + GTDT(13MHz) + DSDT(xHCI)\r\n");
  Print (L"  Memory    : 1536 MiB contiguous @ 0x54800000\r\n\r\n");

  EfiBootManagerConnectAll ();

  /* Re-bind ConIn after ConnectAll so newly attached USB keyboards register immediately */
  PlatformBootManagerBeforeConsole ();
  EfiBootManagerConnectAllDefaultConsoles ();

  /* 1. Try booting Windows RT 8.1 if staged on RAMDisk / microSD / USB */
  TryBootWindowsRt ();

  /* 2. Fall back to embedded AArch64 UEFI Shell */
  Print (L"[Onyx64UEFI] No bootmgfw.efi found yet -> launching AArch64 UEFI Shell...\r\n\r\n");
  LaunchEmbeddedShell ();
}

VOID
EFIAPI
PlatformBootManagerWaitCallback (
  IN UINT16  TimeoutRemain
  )
{
}

VOID
EFIAPI
PlatformBootManagerUnableToBoot (
  VOID
  )
{
  LaunchEmbeddedShell ();
}
