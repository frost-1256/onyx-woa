/*
 * OnyxAcpiDxe: Installs ACPI 6.0 tables for Windows 10X / Windows Core OS ARM64 on Fire HD 8 (onyx):
 *   - FADT (ACPI 6.0 Rev 6, HW_REDUCED_ACPI, ARM_BOOT_ARCH = PSCI_COMPLIANT | PSCI_USE_HVC)
 *   - MADT (ACPI 6.0 Rev 3, 4 x 80-byte GICv2 GICC @ 0x0C400000 with MPIDR + GICD @ 0x0C000000 GicVersion=2)
 *   - GTDT (ACPI 6.0 Rev 2, 96-byte table)
 *   - DSDT (loaded from FV section built by iasl from Dsdt.asl)
 */
#include <Uefi.h>
#include <IndustryStandard/Acpi60.h>
#include <Protocol/AcpiTable.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/DxeServicesLib.h>
#include <Library/UefiBootServicesTableLib.h>

#define ONYX_OEM_ID        'O', 'N', 'Y', 'X', '6', '4'
#define ONYX_OEM_TABLE_ID  SIGNATURE_64 ('M', 'T', '8', '1', '6', '8', ' ', ' ')
#define ONYX_CREATOR_ID    SIGNATURE_32 ('O', 'N', 'Y', 'X')

#define ONYX_CPU_COUNT     4

#pragma pack(1)
typedef struct {
  EFI_ACPI_6_0_MULTIPLE_APIC_DESCRIPTION_TABLE_HEADER  Header;
  EFI_ACPI_6_0_GIC_STRUCTURE                           Gicc[ONYX_CPU_COUNT];
  EFI_ACPI_6_0_GIC_DISTRIBUTOR_STRUCTURE               Gicd;
} ONYX_MADT_TABLE;
#pragma pack()

#define ONYX_GICC(Cpu)  {                                                    \
    .Type                     = EFI_ACPI_6_0_GIC,                            \
    .Length                   = sizeof (EFI_ACPI_6_0_GIC_STRUCTURE),         \
    .Reserved                 = 0,                                           \
    .CPUInterfaceNumber       = (Cpu),                                       \
    .AcpiProcessorUid         = (Cpu),                                       \
    .Flags                    = EFI_ACPI_6_0_GIC_ENABLED,                    \
    .ParkingProtocolVersion   = 0,                                           \
    .PerformanceInterruptGsiv = 23,                                          \
    .ParkedAddress            = 0,                                           \
    .PhysicalBaseAddress      = 0x0C400000ULL, /* EL2 Virtual GICC! */       \
    .GICV                     = 0,                                           \
    .GICH                     = 0,                                           \
    .VGICMaintenanceInterrupt = 25,                                          \
    .GICRBaseAddress          = 0,                                           \
    .MPIDR                    = (Cpu),                                       \
    .ProcessorPowerEfficiencyClass = 0,                                      \
  }

STATIC EFI_ACPI_6_0_FIXED_ACPI_DESCRIPTION_TABLE  mFadt = {
  .Header = {
    .Signature       = EFI_ACPI_6_0_FIXED_ACPI_DESCRIPTION_TABLE_SIGNATURE,
    .Length          = sizeof (EFI_ACPI_6_0_FIXED_ACPI_DESCRIPTION_TABLE),
    .Revision        = EFI_ACPI_6_0_FIXED_ACPI_DESCRIPTION_TABLE_REVISION,
    .OemId           = { ONYX_OEM_ID },
    .OemTableId      = ONYX_OEM_TABLE_ID,
    .OemRevision     = 1,
    .CreatorId       = ONYX_CREATOR_ID,
    .CreatorRevision = 1,
  },
  .PreferredPmProfile = EFI_ACPI_6_0_PM_PROFILE_DESKTOP,
  .Flags              = EFI_ACPI_6_0_HW_REDUCED_ACPI | EFI_ACPI_6_0_LOW_POWER_S0_IDLE_CAPABLE,
  .ArmBootArch        = EFI_ACPI_6_0_ARM_PSCI_COMPLIANT | EFI_ACPI_6_0_ARM_PSCI_USE_HVC,
  .MinorVersion       = EFI_ACPI_6_0_FIXED_ACPI_DESCRIPTION_TABLE_MINOR_REVISION,
};

STATIC ONYX_MADT_TABLE  mMadt = {
  .Header = {
    .Header = {
      .Signature       = EFI_ACPI_6_0_MULTIPLE_APIC_DESCRIPTION_TABLE_SIGNATURE,
      .Length          = sizeof (ONYX_MADT_TABLE),
      .Revision        = EFI_ACPI_6_0_MULTIPLE_APIC_DESCRIPTION_TABLE_REVISION,
      .OemId           = { ONYX_OEM_ID },
      .OemTableId      = ONYX_OEM_TABLE_ID,
      .OemRevision     = 1,
      .CreatorId       = ONYX_CREATOR_ID,
      .CreatorRevision = 1,
    },
    .LocalApicAddress = 0x0C400000,
    .Flags            = 0,
  },
  .Gicc = {
    ONYX_GICC (0),
    ONYX_GICC (1),
    ONYX_GICC (2),
    ONYX_GICC (3),
  },
  .Gicd = {
    .Type                = EFI_ACPI_6_0_GICD,
    .Length              = sizeof (EFI_ACPI_6_0_GIC_DISTRIBUTOR_STRUCTURE),
    .Reserved1           = 0,
    .GicId               = 0,
    .PhysicalBaseAddress = 0x0C000000ULL, /* EL2 Virtual GICD! */
    .SystemVectorBase    = 0,
    .GicVersion          = EFI_ACPI_6_0_GIC_V2,
  },
};

STATIC EFI_ACPI_6_0_GENERIC_TIMER_DESCRIPTION_TABLE  mGtdt = {
  .Header = {
    .Signature       = EFI_ACPI_6_0_GENERIC_TIMER_DESCRIPTION_TABLE_SIGNATURE,
    .Length          = sizeof (EFI_ACPI_6_0_GENERIC_TIMER_DESCRIPTION_TABLE),
    .Revision        = EFI_ACPI_6_0_GENERIC_TIMER_DESCRIPTION_TABLE_REVISION,
    .OemId           = { ONYX_OEM_ID },
    .OemTableId      = ONYX_OEM_TABLE_ID,
    .OemRevision     = 1,
    .CreatorId       = ONYX_CREATOR_ID,
    .CreatorRevision = 1,
  },
  .CntControlBasePhysicalAddress = 0xFFFFFFFFFFFFFFFFULL,
  .Reserved                      = 0,
  .SecurePL1TimerGSIV            = 29,
  .SecurePL1TimerFlags           = EFI_ACPI_6_0_GTDT_TIMER_FLAG_TIMER_INTERRUPT_POLARITY,
  .NonSecurePL1TimerGSIV         = 30,
  .NonSecurePL1TimerFlags        = EFI_ACPI_6_0_GTDT_TIMER_FLAG_TIMER_INTERRUPT_POLARITY,
  .VirtualTimerGSIV              = 27,
  .VirtualTimerFlags             = EFI_ACPI_6_0_GTDT_TIMER_FLAG_TIMER_INTERRUPT_POLARITY | BIT2,
  .NonSecurePL2TimerGSIV         = 26,
  .NonSecurePL2TimerFlags        = EFI_ACPI_6_0_GTDT_TIMER_FLAG_TIMER_INTERRUPT_POLARITY,
  .CntReadBasePhysicalAddress    = 0xFFFFFFFFFFFFFFFFULL,
  .PlatformTimerCount            = 0,
  .PlatformTimerOffset           = 0,
};

EFI_STATUS
EFIAPI
OnyxAcpiInitialize (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  EFI_STATUS               Status;
  EFI_ACPI_TABLE_PROTOCOL  *AcpiTable;
  UINTN                    TableKey;
  VOID                     *DsdtBuffer = NULL;
  UINTN                    DsdtSize   = 0;

  Status = gBS->LocateProtocol (&gEfiAcpiTableProtocolGuid, NULL, (VOID **)&AcpiTable);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  /* Install DSDT first so AcpiTableDxe links it into FADT */
  Status = GetSectionFromFv (
             &gEfiCallerIdGuid,
             EFI_SECTION_RAW,
             0,
             &DsdtBuffer,
             &DsdtSize
             );
  if (EFI_ERROR (Status) || (DsdtBuffer == NULL) || (DsdtSize < sizeof (EFI_ACPI_DESCRIPTION_HEADER))) {
    DEBUG ((DEBUG_ERROR, "OnyxAcpi: DSDT section missing (%r)\n", Status));
    return EFI_NOT_FOUND;
  }

  Status = AcpiTable->InstallAcpiTable (AcpiTable, DsdtBuffer, DsdtSize, &TableKey);
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "OnyxAcpi: DSDT install failed (%r)\n", Status));
  }

  Status = AcpiTable->InstallAcpiTable (AcpiTable, &mFadt, sizeof (mFadt), &TableKey);
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "OnyxAcpi: FADT install failed (%r)\n", Status));
  }

  Status = AcpiTable->InstallAcpiTable (AcpiTable, &mMadt, sizeof (mMadt), &TableKey);
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "OnyxAcpi: MADT install failed (%r)\n", Status));
  }

  Status = AcpiTable->InstallAcpiTable (AcpiTable, &mGtdt, sizeof (mGtdt), &TableKey);
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "OnyxAcpi: GTDT install failed (%r)\n", Status));
  }

  return EFI_SUCCESS;
}
