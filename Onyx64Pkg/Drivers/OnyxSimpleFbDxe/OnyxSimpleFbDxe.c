#include <Uefi.h>
#include <Protocol/GraphicsOutput.h>
#include <Protocol/DevicePath.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/FrameBufferBltLib.h>
#include <Library/IoLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/PcdLib.h>
#include <Library/UefiBootServicesTableLib.h>

#pragma pack(1)
typedef struct {
  VENDOR_DEVICE_PATH          Vendor;
  EFI_DEVICE_PATH_PROTOCOL    End;
} ONYX_FB_DEVICE_PATH;
#pragma pack()

STATIC ONYX_FB_DEVICE_PATH  mFbDevicePath = {
  {
    {
      HARDWARE_DEVICE_PATH,
      HW_VENDOR_DP,
      { (UINT8)(sizeof (VENDOR_DEVICE_PATH)), (UINT8)(sizeof (VENDOR_DEVICE_PATH) >> 8) }
    },
    { 0x4f4e5958, 0x5254, 0x4642, { 0x47, 0x4f, 0x50, 0x30, 0x30, 0x30, 0x30, 0x31 } }
  },
  {
    END_DEVICE_PATH_TYPE,
    END_ENTIRE_DEVICE_PATH_SUBTYPE,
    { (UINT8)(sizeof (EFI_DEVICE_PATH_PROTOCOL)), (UINT8)(sizeof (EFI_DEVICE_PATH_PROTOCOL) >> 8) }
  }
};

STATIC EFI_GRAPHICS_OUTPUT_MODE_INFORMATION  mModeInfo = {
  0,                                       /* Version */
  800,                                     /* HorizontalResolution */
  1280,                                    /* VerticalResolution */
  PixelBlueGreenRedReserved8BitPerColor,   /* PixelFormat (matches MT8168 OVL0 ARGB8888) */
  { 0, 0, 0, 0 },
  800                                      /* PixelsPerScanLine */
};

STATIC EFI_GRAPHICS_OUTPUT_PROTOCOL_MODE  mGopMode = {
  1,                                              /* MaxMode */
  0,                                              /* Mode */
  &mModeInfo,                                     /* Info */
  sizeof (EFI_GRAPHICS_OUTPUT_MODE_INFORMATION),  /* SizeOfInfo */
  0xB7850000ULL,                                  /* FrameBufferBase */
  0x003E8000U                                     /* FrameBufferSize */
};

STATIC FRAME_BUFFER_CONFIGURE  *mBltConfigure = NULL;
STATIC UINTN                   mBltConfigureSize = 0;

STATIC
EFI_STATUS
EFIAPI
OnyxGopQueryMode (
  IN  EFI_GRAPHICS_OUTPUT_PROTOCOL          *This,
  IN  UINT32                                ModeNumber,
  OUT UINTN                                 *SizeOfInfo,
  OUT EFI_GRAPHICS_OUTPUT_MODE_INFORMATION  **Info
  )
{
  if ((Info == NULL) || (SizeOfInfo == NULL) || (ModeNumber >= mGopMode.MaxMode)) {
    return EFI_INVALID_PARAMETER;
  }
  *Info = AllocateCopyPool (sizeof (EFI_GRAPHICS_OUTPUT_MODE_INFORMATION), &mModeInfo);
  if (*Info == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }
  *SizeOfInfo = sizeof (EFI_GRAPHICS_OUTPUT_MODE_INFORMATION);
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
OnyxGopSetMode (
  IN  EFI_GRAPHICS_OUTPUT_PROTOCOL  *This,
  IN  UINT32                        ModeNumber
  )
{
  EFI_GRAPHICS_OUTPUT_BLT_PIXEL  Black;

  if (ModeNumber >= mGopMode.MaxMode) {
    return EFI_UNSUPPORTED;
  }
  ZeroMem (&Black, sizeof (Black));
  FrameBufferBlt (
    mBltConfigure,
    &Black,
    EfiBltVideoFill,
    0, 0, 0, 0,
    mModeInfo.HorizontalResolution,
    mModeInfo.VerticalResolution,
    0
    );
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
OnyxGopBlt (
  IN  EFI_GRAPHICS_OUTPUT_PROTOCOL       *This,
  IN  EFI_GRAPHICS_OUTPUT_BLT_PIXEL      *BltBuffer OPTIONAL,
  IN  EFI_GRAPHICS_OUTPUT_BLT_OPERATION  BltOperation,
  IN  UINTN                              SourceX,
  IN  UINTN                              SourceY,
  IN  UINTN                              DestinationX,
  IN  UINTN                              DestinationY,
  IN  UINTN                              Width,
  IN  UINTN                              Height,
  IN  UINTN                              Delta OPTIONAL
  )
{
  return FrameBufferBlt (
           mBltConfigure,
           BltBuffer,
           BltOperation,
           SourceX,
           SourceY,
           DestinationX,
           DestinationY,
           Width,
           Height,
           Delta
           );
}

STATIC EFI_GRAPHICS_OUTPUT_PROTOCOL  mGop = {
  OnyxGopQueryMode,
  OnyxGopSetMode,
  OnyxGopBlt,
  &mGopMode
};

EFI_STATUS
EFIAPI
OnyxSimpleFbInitialize (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  EFI_STATUS     Status;
  RETURN_STATUS  BltStatus;
  EFI_HANDLE     Handle = NULL;

  mModeInfo.HorizontalResolution = FixedPcdGet32 (PcdOnyxFbWidth);
  mModeInfo.VerticalResolution   = FixedPcdGet32 (PcdOnyxFbHeight);
  mModeInfo.PixelsPerScanLine    = FixedPcdGet32 (PcdOnyxFbWidth);
  mGopMode.FrameBufferBase       = FixedPcdGet32 (PcdOnyxFbBase);
  mGopMode.FrameBufferSize       = FixedPcdGet32 (PcdOnyxFbSize);

  BltStatus = FrameBufferBltConfigure (
                (VOID *)(UINTN)mGopMode.FrameBufferBase,
                &mModeInfo,
                mBltConfigure,
                &mBltConfigureSize
                );
  if (BltStatus == RETURN_BUFFER_TOO_SMALL) {
    mBltConfigure = AllocatePool (mBltConfigureSize);
    if (mBltConfigure == NULL) {
      return EFI_OUT_OF_RESOURCES;
    }
    BltStatus = FrameBufferBltConfigure (
                  (VOID *)(UINTN)mGopMode.FrameBufferBase,
                  &mModeInfo,
                  mBltConfigure,
                  &mBltConfigureSize
                  );
  }
  if (RETURN_ERROR (BltStatus)) {
    return EFI_DEVICE_ERROR;
  }

  /* Ensure MT8168 OVL0 Layer 0 uses constant opaque alpha (BGRX/XRGB) so Alpha=0x00 pixels are visible */
  MmioAndThenOr32 (0x1400B030U, ~BIT8, 0xFFU);
  MmioOr32 (0x1400B044U, BIT28);

  /* Keep EL2 early console alive during DXE init (OnyxPlatformBootManagerLib silences it via HVC #5
   * right before BDS draws the UEFI banner, so any DXE driver hang/assert stays visible on screen!) */

  Status = gBS->InstallMultipleProtocolInterfaces (
                  &Handle,
                  &gEfiGraphicsOutputProtocolGuid, &mGop,
                  &gEfiDevicePathProtocolGuid,     &mFbDevicePath,
                  NULL
                  );
  return Status;
}
