#include <Base.h>
#include <Library/IoLib.h>
#include <Library/SerialPortLib.h>

#define ONYX_UART0_BASE  0x11002000U
#define ONYX_UART_THR    (ONYX_UART0_BASE + 0x00U)
#define ONYX_UART_LSR    (ONYX_UART0_BASE + 0x14U)

RETURN_STATUS
EFIAPI
SerialPortInitialize (
  VOID
  )
{
  return RETURN_SUCCESS;
}

UINTN
EFIAPI
SerialPortWrite (
  IN UINT8  *Buffer,
  IN UINTN  NumberOfBytes
  )
{
  UINTN  Count;

  if (Buffer == NULL) {
    return 0;
  }

  for (Count = 0; Count < NumberOfBytes; Count++) {
    UINTN  Spin = 0;
    while (((MmioRead32 (ONYX_UART_LSR) & 0x20U) == 0U) && (Spin++ < 50000U)) {
    }
    MmioWrite32 (ONYX_UART_THR, Buffer[Count]);
    /* Mirror early UEFI debug logs to EL2 FB console (silenced once GOP takes over via HVC #5) */
    {
      register UINT64  x0 __asm__ ("x0") = (UINT64)Buffer[Count];
      register UINT64  x1 __asm__ ("x1") = 0xFF9AA6BFULL; /* subtle gray */
      __asm__ volatile ("hvc #1" : "+r" (x0) : "r" (x1) : "x2", "x3", "memory");
    }
  }
  return NumberOfBytes;
}

UINTN
EFIAPI
SerialPortRead (
  OUT UINT8  *Buffer,
  IN  UINTN  NumberOfBytes
  )
{
  return 0;
}

BOOLEAN
EFIAPI
SerialPortPoll (
  VOID
  )
{
  return FALSE;
}

RETURN_STATUS
EFIAPI
SerialPortSetControl (
  IN UINT32  Control
  )
{
  return RETURN_UNSUPPORTED;
}

RETURN_STATUS
EFIAPI
SerialPortGetControl (
  OUT UINT32  *Control
  )
{
  if (Control != NULL) {
    *Control = 0;
  }
  return RETURN_SUCCESS;
}

RETURN_STATUS
EFIAPI
SerialPortSetAttributes (
  IN OUT UINT64              *BaudRate,
  IN OUT UINT32              *ReceiveFifoDepth,
  IN OUT UINT32              *Timeout,
  IN OUT EFI_PARITY_TYPE     *Parity,
  IN OUT UINT8               *DataBits,
  IN OUT EFI_STOP_BITS_TYPE  *StopBits
  )
{
  return RETURN_UNSUPPORTED;
}
