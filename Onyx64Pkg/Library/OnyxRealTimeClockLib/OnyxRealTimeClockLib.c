#include <Uefi.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/RealTimeClockLib.h>
#include <Library/TimeBaseLib.h>
#include <Library/TimerLib.h>

STATIC UINT32  mBaseEpoch = 1798070400U; /* 2026-12-24 00:00:00 UTC */
STATIC UINT64  mStartTicks = 0;

EFI_STATUS
EFIAPI
LibGetTime (
  OUT EFI_TIME               *Time,
  OUT EFI_TIME_CAPABILITIES  *Capabilities OPTIONAL
  )
{
  UINT64  ElapsedNs;
  UINT32  Epoch;

  if (Time == NULL) {
    return EFI_INVALID_PARAMETER;
  }
  ElapsedNs = GetTimeInNanoSecond (GetPerformanceCounter () - mStartTicks);
  Epoch     = mBaseEpoch + (UINT32)DivU64x32 (ElapsedNs, 1000000000U);
  EpochToEfiTime (Epoch, Time);
  if (Capabilities != NULL) {
    Capabilities->Resolution = 1;
    Capabilities->Accuracy   = 50000000;
    Capabilities->SetsToZero = FALSE;
  }
  return EFI_SUCCESS;
}

EFI_STATUS
EFIAPI
LibSetTime (
  IN EFI_TIME  *Time
  )
{
  if (Time == NULL) {
    return EFI_INVALID_PARAMETER;
  }
  mBaseEpoch  = (UINT32)EfiTimeToEpoch (Time);
  mStartTicks = GetPerformanceCounter ();
  return EFI_SUCCESS;
}

EFI_STATUS
EFIAPI
LibGetWakeupTime (
  OUT BOOLEAN   *Enabled,
  OUT BOOLEAN   *Pending,
  OUT EFI_TIME  *Time
  )
{
  return EFI_UNSUPPORTED;
}

EFI_STATUS
EFIAPI
LibSetWakeupTime (
  IN BOOLEAN    Enabled,
  OUT EFI_TIME  *Time
  )
{
  return EFI_UNSUPPORTED;
}

EFI_STATUS
EFIAPI
LibRtcInitialize (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  mStartTicks = GetPerformanceCounter ();
  return EFI_SUCCESS;
}
