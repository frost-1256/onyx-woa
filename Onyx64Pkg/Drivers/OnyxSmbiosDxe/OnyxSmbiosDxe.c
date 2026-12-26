/** @file
  SMBIOS 3.0 tables for Amazon Fire HD 8 (2020 / onyx, MediaTek MT8168A).
  Exposes CPU name ("MediaTek MT8168A"), caches, LPDDR4 memory, and system
  identity to Windows 10 ARM64 Task Manager / msinfo32 / Settings.
**/

#include <Uefi.h>
#include <IndustryStandard/SmBios.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Protocol/Smbios.h>

STATIC
EFI_STATUS
AddSmbiosRecord (
  IN  EFI_SMBIOS_PROTOCOL  *Smbios,
  IN  CONST VOID           *Header,
  IN  UINTN                HeaderSize,
  IN  CONST CHAR8 * CONST  *Strings,
  IN  UINTN                StringCount,
  OUT EFI_SMBIOS_HANDLE    *HandleOut OPTIONAL
  )
{
  UINTN                  TotalSize;
  UINTN                  i;
  UINT8                  *Buf;
  UINT8                  *Ptr;
  EFI_SMBIOS_HANDLE      Handle;
  EFI_STATUS             Status;

  TotalSize = HeaderSize;
  if (StringCount == 0) {
    TotalSize += 2; /* double NUL terminator */
  } else {
    for (i = 0; i < StringCount; i++) {
      TotalSize += AsciiStrSize (Strings[i]);
    }
    TotalSize += 1; /* trailing NUL */
  }

  Buf = AllocateZeroPool (TotalSize);
  if (Buf == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }

  CopyMem (Buf, Header, HeaderSize);
  Ptr = Buf + HeaderSize;
  for (i = 0; i < StringCount; i++) {
    UINTN Len = AsciiStrSize (Strings[i]);
    CopyMem (Ptr, Strings[i], Len);
    Ptr += Len;
  }

  Handle = SMBIOS_HANDLE_PI_RESERVED;
  Status = Smbios->Add (Smbios, NULL, &Handle, (EFI_SMBIOS_TABLE_HEADER *)Buf);
  FreePool (Buf);

  if (!EFI_ERROR (Status) && HandleOut != NULL) {
    *HandleOut = Handle;
  }
  return Status;
}

EFI_STATUS
EFIAPI
OnyxSmbiosEntry (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  EFI_STATUS           Status;
  EFI_SMBIOS_PROTOCOL  *Smbios;
  EFI_SMBIOS_HANDLE    ChassisHandle  = 0xFFFF;
  EFI_SMBIOS_HANDLE    L1CacheHandle  = 0xFFFF;
  EFI_SMBIOS_HANDLE    L2CacheHandle  = 0xFFFF;
  EFI_SMBIOS_HANDLE    MemArrayHandle = 0xFFFF;

  Status = gBS->LocateProtocol (&gEfiSmbiosProtocolGuid, NULL, (VOID **)&Smbios);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  /* Type 0: BIOS Information */
  {
    SMBIOS_TABLE_TYPE0 Type0;
    CONST CHAR8 *Strings[] = {
      "Onyx64Pkg / EDK2",
      "v0.2.1",
      "12/26/2026"
    };
    ZeroMem (&Type0, sizeof (Type0));
    Type0.Hdr.Type = SMBIOS_TYPE_BIOS_INFORMATION;
    Type0.Hdr.Length = sizeof (Type0);
    Type0.Vendor = 1;
    Type0.BiosVersion = 2;
    Type0.BiosReleaseDate = 3;
    Type0.BiosSize = 0x3F; /* 4 MiB */
    Type0.BIOSCharacteristicsExtensionBytes[0] = 0x03; /* ACPI + USB Legacy */
    Type0.BIOSCharacteristicsExtensionBytes[1] = 0x08; /* UEFI Specification Supported */
    Type0.SystemBiosMajorRelease = 0;
    Type0.SystemBiosMinorRelease = 2;
    Type0.ExtendedBiosSize.Size = 4;
    Type0.ExtendedBiosSize.Unit = 0; /* MiB */
    AddSmbiosRecord (Smbios, &Type0, sizeof (Type0), Strings, ARRAY_SIZE (Strings), NULL);
  }

  /* Type 1: System Information */
  {
    SMBIOS_TABLE_TYPE1 Type1;
    CONST CHAR8 *Strings[] = {
      "Amazon",
      "Fire HD 8 (10th Generation)",
      "KFONWI",
      "ONYX-MT8168",
      "KFONWI",
      "Fire Tablet"
    };
    ZeroMem (&Type1, sizeof (Type1));
    Type1.Hdr.Type = SMBIOS_TYPE_SYSTEM_INFORMATION;
    Type1.Hdr.Length = sizeof (Type1);
    Type1.Manufacturer = 1;
    Type1.ProductName = 2;
    Type1.Version = 3;
    Type1.SerialNumber = 4;
    Type1.Uuid.Data1 = 0x4F4E5958;
    Type1.Uuid.Data2 = 0x8168;
    Type1.Uuid.Data3 = 0x2020;
    Type1.WakeUpType = SystemWakeupTypePowerSwitch;
    Type1.SKUNumber = 5;
    Type1.Family = 6;
    AddSmbiosRecord (Smbios, &Type1, sizeof (Type1), Strings, ARRAY_SIZE (Strings), NULL);
  }

  /* Type 3: System Enclosure */
  {
    SMBIOS_TABLE_TYPE3 Type3;
    CONST CHAR8 *Strings[] = {
      "Amazon",
      "10th Gen",
      "ONYX-CHASSIS",
      "None"
    };
    ZeroMem (&Type3, sizeof (Type3));
    Type3.Hdr.Type = SMBIOS_TYPE_SYSTEM_ENCLOSURE;
    Type3.Hdr.Length = sizeof (Type3);
    Type3.Manufacturer = 1;
    Type3.Type = 0x1E; /* Tablet */
    Type3.Version = 2;
    Type3.SerialNumber = 3;
    Type3.AssetTag = 4;
    Type3.BootupState = ChassisStateSafe;
    Type3.PowerSupplyState = ChassisStateSafe;
    Type3.ThermalState = ChassisStateSafe;
    Type3.SecurityStatus = ChassisSecurityStatusNone;
    AddSmbiosRecord (Smbios, &Type3, sizeof (Type3), Strings, ARRAY_SIZE (Strings), &ChassisHandle);
  }

  /* Type 2: Baseboard Information */
  {
    SMBIOS_TABLE_TYPE2 Type2;
    CONST CHAR8 *Strings[] = {
      "Amazon",
      "KFONWI (onyx / MT8168A)",
      "pvt1_1",
      "ONYX-BOARD",
      "None",
      "Mainboard"
    };
    ZeroMem (&Type2, sizeof (Type2));
    Type2.Hdr.Type = SMBIOS_TYPE_BASEBOARD_INFORMATION;
    Type2.Hdr.Length = sizeof (Type2);
    Type2.Manufacturer = 1;
    Type2.ProductName = 2;
    Type2.Version = 3;
    Type2.SerialNumber = 4;
    Type2.AssetTag = 5;
    Type2.FeatureFlag.Motherboard = 1;
    Type2.LocationInChassis = 6;
    Type2.ChassisHandle = ChassisHandle;
    Type2.BoardType = BaseBoardTypeMotherBoard;
    AddSmbiosRecord (Smbios, &Type2, sizeof (Type2), Strings, ARRAY_SIZE (Strings), NULL);
  }

  /* Type 7: L1 Cache (4 x (32 KiB I + 32 KiB D) = 256 KiB total) */
  {
    SMBIOS_TABLE_TYPE7 Type7;
    CONST CHAR8 *Strings[] = { "L1 Cache" };
    ZeroMem (&Type7, sizeof (Type7));
    Type7.Hdr.Type = SMBIOS_TYPE_CACHE_INFORMATION;
    Type7.Hdr.Length = sizeof (Type7);
    Type7.SocketDesignation = 1;
    Type7.CacheConfiguration = 0x0180; /* Level 1, Enabled, Write-Back */
    Type7.MaximumCacheSize = 256;
    Type7.InstalledSize = 256;
    Type7.MaximumCacheSize2 = 256;
    Type7.InstalledSize2 = 256;
    Type7.SupportedSRAMType.Unknown = 1;
    Type7.CurrentSRAMType.Unknown = 1;
    Type7.ErrorCorrectionType = CacheErrorSingleBit;
    Type7.SystemCacheType = CacheTypeUnified;
    Type7.Associativity = CacheAssociativity4Way;
    AddSmbiosRecord (Smbios, &Type7, sizeof (Type7), Strings, ARRAY_SIZE (Strings), &L1CacheHandle);
  }

  /* Type 7: L2 Cache (512 KiB shared) */
  {
    SMBIOS_TABLE_TYPE7 Type7;
    CONST CHAR8 *Strings[] = { "L2 Cache" };
    ZeroMem (&Type7, sizeof (Type7));
    Type7.Hdr.Type = SMBIOS_TYPE_CACHE_INFORMATION;
    Type7.Hdr.Length = sizeof (Type7);
    Type7.SocketDesignation = 1;
    Type7.CacheConfiguration = 0x0181; /* Level 2, Enabled, Write-Back */
    Type7.MaximumCacheSize = 512;
    Type7.InstalledSize = 512;
    Type7.MaximumCacheSize2 = 512;
    Type7.InstalledSize2 = 512;
    Type7.SupportedSRAMType.Unknown = 1;
    Type7.CurrentSRAMType.Unknown = 1;
    Type7.ErrorCorrectionType = CacheErrorSingleBit;
    Type7.SystemCacheType = CacheTypeUnified;
    Type7.Associativity = CacheAssociativity16Way;
    AddSmbiosRecord (Smbios, &Type7, sizeof (Type7), Strings, ARRAY_SIZE (Strings), &L2CacheHandle);
  }

  /* Type 4: Processor Information -> "MediaTek MT8168A" */
  {
    SMBIOS_TABLE_TYPE4 Type4;
    CONST CHAR8 *Strings[] = {
      "SoC",
      "MediaTek",
      "MediaTek MT8168A",
      "MT8168A",
      "None",
      "MT8168A"
    };
    ZeroMem (&Type4, sizeof (Type4));
    Type4.Hdr.Type = SMBIOS_TYPE_PROCESSOR_INFORMATION;
    Type4.Hdr.Length = sizeof (Type4);
    Type4.Socket = 1;
    Type4.ProcessorType = CentralProcessor;
    Type4.ProcessorFamily = ProcessorFamilyIndicatorFamily2;
    Type4.ProcessorManufacturer = 2;
    Type4.ProcessorId.Signature.ProcessorSteppingId = 4;
    Type4.ProcessorId.Signature.ProcessorModel = 0x03;
    Type4.ProcessorId.Signature.ProcessorFamily = 0x08;
    Type4.ProcessorVersion = 3;
    Type4.Voltage.ProcessorVoltageIndicateLegacy = 1;
    Type4.Voltage.ProcessorVoltageCapability5V = 0;
    Type4.ExternalClock = 26;
    Type4.MaxSpeed = 2001;
    Type4.CurrentSpeed = 2001;
    Type4.Status = 0x41; /* Socket Populated | CPU Enabled */
    Type4.ProcessorUpgrade = ProcessorUpgradeNone;
    Type4.L1CacheHandle = L1CacheHandle;
    Type4.L2CacheHandle = L2CacheHandle;
    Type4.L3CacheHandle = 0xFFFF;
    Type4.SerialNumber = 4;
    Type4.AssetTag = 5;
    Type4.PartNumber = 6;
    Type4.CoreCount = 4;
    Type4.EnabledCoreCount = 4;
    Type4.ThreadCount = 4;
    Type4.ProcessorCharacteristics = BIT2 | BIT3 | BIT5 | BIT6 | BIT7;
    Type4.ProcessorFamily2 = ProcessorFamilyARMv8;
    Type4.CoreCount2 = 4;
    Type4.EnabledCoreCount2 = 4;
    Type4.ThreadCount2 = 4;
    AddSmbiosRecord (Smbios, &Type4, sizeof (Type4), Strings, ARRAY_SIZE (Strings), NULL);
  }

  /* Type 16: Physical Memory Array (2 GiB LPDDR4) */
  {
    SMBIOS_TABLE_TYPE16 Type16;
    ZeroMem (&Type16, sizeof (Type16));
    Type16.Hdr.Type = SMBIOS_TYPE_PHYSICAL_MEMORY_ARRAY;
    Type16.Hdr.Length = sizeof (Type16);
    Type16.Location = MemoryArrayLocationSystemBoard;
    Type16.Use = MemoryArrayUseSystemMemory;
    Type16.MemoryErrorCorrection = MemoryErrorCorrectionNone;
    Type16.MaximumCapacity = 2 * 1024 * 1024; /* KiB */
    Type16.MemoryErrorInformationHandle = 0xFFFE;
    Type16.NumberOfMemoryDevices = 1;
    AddSmbiosRecord (Smbios, &Type16, sizeof (Type16), NULL, 0, &MemArrayHandle);
  }

  /* Type 17: Memory Device (2048 MiB LPDDR4) */
  {
    SMBIOS_TABLE_TYPE17 Type17;
    CONST CHAR8 *Strings[] = {
      "RAM0",
      "BANK 0",
      "Samsung / Micron",
      "LPDDR4-2G",
      "None",
      "LPDDR4"
    };
    ZeroMem (&Type17, sizeof (Type17));
    Type17.Hdr.Type = SMBIOS_TYPE_MEMORY_DEVICE;
    Type17.Hdr.Length = sizeof (Type17);
    Type17.MemoryArrayHandle = MemArrayHandle;
    Type17.MemoryErrorInformationHandle = 0xFFFE;
    Type17.TotalWidth = 32;
    Type17.DataWidth = 32;
    Type17.Size = 2048; /* MiB */
    Type17.FormFactor = MemoryFormFactorRowOfChips;
    Type17.DeviceLocator = 1;
    Type17.BankLocator = 2;
    Type17.MemoryType = MemoryTypeLpddr4;
    Type17.TypeDetail.Synchronous = 1;
    Type17.Speed = 3200;
    Type17.Manufacturer = 3;
    Type17.SerialNumber = 4;
    Type17.AssetTag = 5;
    Type17.PartNumber = 6;
    Type17.Attributes = 1;
    Type17.ConfiguredMemoryClockSpeed = 3200;
    Type17.MinimumVoltage = 1100;
    Type17.MaximumVoltage = 1100;
    Type17.ConfiguredVoltage = 1100;
    Type17.MemoryTechnology = MemoryTechnologyDram;
    AddSmbiosRecord (Smbios, &Type17, sizeof (Type17), Strings, ARRAY_SIZE (Strings), NULL);
  }

  /* Type 19: Memory Array Mapped Address (0x40000000 .. 0xBFFFFFFF) */
  {
    SMBIOS_TABLE_TYPE19 Type19;
    ZeroMem (&Type19, sizeof (Type19));
    Type19.Hdr.Type = SMBIOS_TYPE_MEMORY_ARRAY_MAPPED_ADDRESS;
    Type19.Hdr.Length = sizeof (Type19);
    Type19.StartingAddress = 0x40000000 / 1024;
    Type19.EndingAddress = (0xBFFFFFFF / 1024);
    Type19.MemoryArrayHandle = MemArrayHandle;
    Type19.PartitionWidth = 1;
    AddSmbiosRecord (Smbios, &Type19, sizeof (Type19), NULL, 0, NULL);
  }

  /* Type 32: System Boot Information */
  {
    SMBIOS_TABLE_TYPE32 Type32;
    ZeroMem (&Type32, sizeof (Type32));
    Type32.Hdr.Type = SMBIOS_TYPE_SYSTEM_BOOT_INFORMATION;
    Type32.Hdr.Length = sizeof (Type32);
    Type32.BootStatus = BootInformationStatusNoError;
    AddSmbiosRecord (Smbios, &Type32, sizeof (Type32), NULL, 0, NULL);
  }

  DEBUG ((DEBUG_INFO, "OnyxSmbiosDxe: installed SMBIOS 3.0 tables (MediaTek MT8168A)\n"));
  return EFI_SUCCESS;
}
