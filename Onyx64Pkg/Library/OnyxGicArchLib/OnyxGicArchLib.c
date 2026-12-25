#include <Library/ArmGicLib.h>

/* Always report GICv2 so EDK2 uses onyx-rt-hv's EL2 virtual GICv2 MMIO (0x0C000000 / 0x0C400000)
 * instead of detecting hardware GICv3 system registers (which EL3 locked to SRE=1). */
ARM_GIC_ARCH_REVISION
EFIAPI
ArmGicGetSupportedArchRevision (
  VOID
  )
{
  return ARM_GIC_ARCH_REVISION_2;
}
