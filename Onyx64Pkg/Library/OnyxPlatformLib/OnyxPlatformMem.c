#include <Library/ArmPlatformLib.h>
#include <Library/DebugLib.h>
#include <Library/HobLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/PcdLib.h>

#define MAX_VIRTUAL_MEMORY_MAP_DESCRIPTORS  14

VOID
ArmPlatformGetVirtualMemoryMap (
  IN ARM_MEMORY_REGION_DESCRIPTOR  **VirtualMemoryMap
  )
{
  ARM_MEMORY_REGION_DESCRIPTOR  *Map;
  UINTN                         Idx = 0;

  Map = (ARM_MEMORY_REGION_DESCRIPTOR *)AllocatePages (
          EFI_SIZE_TO_PAGES (sizeof (ARM_MEMORY_REGION_DESCRIPTOR) * MAX_VIRTUAL_MEMORY_MAP_DESCRIPTORS)
          );
  if (Map == NULL) {
    *VirtualMemoryMap = NULL;
    return;
  }

  /* 1. Main UEFI System RAM: 0x54800000 .. 0xB47FFFFF (1.5 GiB contiguous, avoids ATF & TEE) */
  Map[Idx].PhysicalBase = FixedPcdGet64 (PcdSystemMemoryBase);
  Map[Idx].VirtualBase  = FixedPcdGet64 (PcdSystemMemoryBase);
  Map[Idx].Length       = FixedPcdGet64 (PcdSystemMemorySize);
  Map[Idx].Attributes   = ARM_MEMORY_REGION_ATTRIBUTE_WRITE_BACK;
  Idx++;

  /* 2. UEFI Firmware Device (FD): 0x41200000 .. 0x414FFFFF (3 MiB) */
  Map[Idx].PhysicalBase = FixedPcdGet64 (PcdFdBaseAddress);
  Map[Idx].VirtualBase  = FixedPcdGet64 (PcdFdBaseAddress);
  Map[Idx].Length       = FixedPcdGet32 (PcdFdSize);
  Map[Idx].Attributes   = ARM_MEMORY_REGION_ATTRIBUTE_WRITE_BACK;
  Idx++;

  /* 3. Low DRAM (294 MiB below ATF @ 0x54600000): exposed as additional System RAM for Windows 10X! */
  Map[Idx].PhysicalBase = 0x42000000ULL;
  Map[Idx].VirtualBase  = 0x42000000ULL;
  Map[Idx].Length       = 0x12600000ULL;
  Map[Idx].Attributes   = ARM_MEMORY_REGION_ATTRIBUTE_WRITE_BACK;
  Idx++;

  /* 4. OVL0 Linear Framebuffer: 0xB7850000 .. 0xB8407FFF (12 MiB, Uncached) */
  Map[Idx].PhysicalBase = 0xB7850000ULL;
  Map[Idx].VirtualBase  = 0xB7850000ULL;
  Map[Idx].Length       = 0x00BB8000ULL;
  Map[Idx].Attributes   = ARM_MEMORY_REGION_ATTRIBUTE_UNCACHED_UNBUFFERED;
  Idx++;

  /* 5. Virtual GICv2 (vGICD @ 0x0C000000, vGICC @ 0x0C400000 - trapped by EL2 Stage-2!) */
  Map[Idx].PhysicalBase = 0x0C000000ULL;
  Map[Idx].VirtualBase  = 0x0C000000ULL;
  Map[Idx].Length       = 0x00500000ULL;
  Map[Idx].Attributes   = ARM_MEMORY_REGION_ATTRIBUTE_DEVICE;
  Idx++;

  /* 6. MT8168 Peripherals (TOPRGU, PWRAP, KPD, UART0, xHCI 0x11200000, MSDC1 0x11240000, OVL0) */
  Map[Idx].PhysicalBase = 0x10000000ULL;
  Map[Idx].VirtualBase  = 0x10000000ULL;
  Map[Idx].Length       = 0x05000000ULL;
  Map[Idx].Attributes   = ARM_MEMORY_REGION_ATTRIBUTE_DEVICE;
  Idx++;

  /* 7. MT6631 Connsys / Wi-Fi AXI MMIO (0x18000000 .. 0x180FFFFF, 1 MiB) */
  Map[Idx].PhysicalBase = 0x18000000ULL;
  Map[Idx].VirtualBase  = 0x18000000ULL;
  Map[Idx].Length       = 0x00100000ULL;
  Map[Idx].Attributes   = ARM_MEMORY_REGION_ATTRIBUTE_DEVICE;
  Idx++;

  /* 8. Connsys EMI (0xB3000000, 4 MiB) + Wi-Fi PDMA Reserve (0xB4000000, 3 MiB) */
  Map[Idx].PhysicalBase = 0xB3000000ULL;
  Map[Idx].VirtualBase  = 0xB3000000ULL;
  Map[Idx].Length       = 0x01300000ULL;
  Map[Idx].Attributes   = ARM_MEMORY_REGION_ATTRIBUTE_UNCACHED_UNBUFFERED;
  Idx++;

  /* Terminator */
  Map[Idx].PhysicalBase = 0;
  Map[Idx].VirtualBase  = 0;
  Map[Idx].Length       = 0;
  Map[Idx].Attributes   = (ARM_MEMORY_REGION_ATTRIBUTES)0;

  /* Publish System Memory HOB with UC/WC/WT/WB capability bits (prevents 0xC0000017 in bootmgr!) */
  BuildResourceDescriptorHob (
    EFI_RESOURCE_SYSTEM_MEMORY,
    EFI_RESOURCE_ATTRIBUTE_PRESENT |
    EFI_RESOURCE_ATTRIBUTE_INITIALIZED |
    EFI_RESOURCE_ATTRIBUTE_TESTED |
    EFI_RESOURCE_ATTRIBUTE_UNCACHEABLE |
    EFI_RESOURCE_ATTRIBUTE_WRITE_COMBINEABLE |
    EFI_RESOURCE_ATTRIBUTE_WRITE_THROUGH_CACHEABLE |
    EFI_RESOURCE_ATTRIBUTE_WRITE_BACK_CACHEABLE,
    FixedPcdGet64 (PcdSystemMemoryBase),
    FixedPcdGet64 (PcdSystemMemorySize)
    );

  /* Also publish low DRAM 0x42000000..0x545FFFFF (294 MiB) -> total ~1.79 GiB usable RAM for Windows 10X! */
  BuildResourceDescriptorHob (
    EFI_RESOURCE_SYSTEM_MEMORY,
    EFI_RESOURCE_ATTRIBUTE_PRESENT |
    EFI_RESOURCE_ATTRIBUTE_INITIALIZED |
    EFI_RESOURCE_ATTRIBUTE_TESTED |
    EFI_RESOURCE_ATTRIBUTE_UNCACHEABLE |
    EFI_RESOURCE_ATTRIBUTE_WRITE_COMBINEABLE |
    EFI_RESOURCE_ATTRIBUTE_WRITE_THROUGH_CACHEABLE |
    EFI_RESOURCE_ATTRIBUTE_WRITE_BACK_CACHEABLE,
    0x42000000ULL,
    0x12600000ULL
    );

  /* Publish Reserved HOB for OVL0 Framebuffer so OS/Windows RT knows FB range */
  BuildResourceDescriptorHob (
    EFI_RESOURCE_MEMORY_MAPPED_IO,
    EFI_RESOURCE_ATTRIBUTE_PRESENT | EFI_RESOURCE_ATTRIBUTE_INITIALIZED | EFI_RESOURCE_ATTRIBUTE_UNCACHEABLE,
    0xB7850000ULL,
    0x00BB8000ULL
    );

  /* Publish Connsys EMI (4 MiB @ 0xB3000000) & Wi-Fi PDMA Pool (3 MiB @ 0xB4000000) as MMIO */
  BuildResourceDescriptorHob (
    EFI_RESOURCE_MEMORY_MAPPED_IO,
    EFI_RESOURCE_ATTRIBUTE_PRESENT | EFI_RESOURCE_ATTRIBUTE_INITIALIZED | EFI_RESOURCE_ATTRIBUTE_UNCACHEABLE,
    0xB3000000ULL,
    0x00400000ULL
    );
  BuildResourceDescriptorHob (
    EFI_RESOURCE_MEMORY_MAPPED_IO,
    EFI_RESOURCE_ATTRIBUTE_PRESENT | EFI_RESOURCE_ATTRIBUTE_INITIALIZED | EFI_RESOURCE_ATTRIBUTE_UNCACHEABLE,
    0xB4000000ULL,
    0x00300000ULL
    );

  *VirtualMemoryMap = Map;
}
