/*
 */

/** @file
  SMBIOS Table for Apple Silicon ARM platforms
  Derived from the SurfaceDuoPkg version of the package

  Note SMBIOS 2.7.1 Required structures:
    BIOS Information (Type 0)
    System Information (Type 1)
    Board Information (Type 2)
    System Enclosure (Type 3)
    Processor Information (Type 4) - CPU Driver
    Cache Information (Type 7) - For cache that is external to processor
    System Slots (Type 9) - If system has slots
    Physical Memory Array (Type 16)
    Memory Device (Type 17) - For each socketed system-memory Device
    Memory Array Mapped Address (Type 19) - One per contiguous block per
Physical Memroy Array System Boot Information (Type 32)


  Copyright (c), 2017, Andrey Warkentin <andrey.warkentin@gmail.com>
  Copyright (c), 2018, Bingxing Wang <uefi-oss-projects@imbushuo.net>
  Copyright (c), Microsoft Corporation. All rights reserved.
 * Copyright (c) 2026 Aurora Silicon

  This program and the accompanying materials
  are licensed and made available under the terms and conditions of the BSD
License which accompanies this distribution.  The full text of the license may
be found at http://opensource.org/licenses/bsd-license.php

  THE PROGRAM IS DISTRIBUTED UNDER THE BSD LICENSE ON AN "AS IS" BASIS,
  WITHOUT WARRANTIES OR REPRESENTATIONS OF ANY KIND, EITHER EXPRESS OR IMPLIED.


  Copyright (c) 2012, Apple Inc. All rights reserved.<BR>
  Copyright (c) 2013 Linaro.org
  This program and the accompanying materials
  are licensed and made available under the terms and conditions of the BSD
License which accompanies this distribution.  The full text of the license may
be found at http://opensource.org/licenses/bsd-license.php

  THE PROGRAM IS DISTRIBUTED UNDER THE BSD LICENSE ON AN "AS IS" BASIS,
  WITHOUT WARRANTIES OR REPRESENTATIONS OF ANY KIND, EITHER EXPRESS OR IMPLIED.

**/

#include <Base.h>
#include <Guid/SmBios.h>
#include <IndustryStandard/SmBios.h>
#include <Protocol/Smbios.h>

#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/PcdLib.h>
#include <Library/PrintLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiDriverEntryPoint.h>
#include <Library/UefiLib.h>
#include <Library/AppleDTLib.h>

/* Used to read chip serial number */
//#include <Protocol/EFIChipInfo.h>

/* Used to read UEFI release information */
#include <Library/MuUefiVersionLib.h>


/***********************************************************************
        SMBIOS data definition  TYPE0  BIOS Information
************************************************************************/
SMBIOS_TABLE_TYPE0 mBIOSInfoType0 = {
    {EFI_SMBIOS_TYPE_BIOS_INFORMATION, sizeof(SMBIOS_TABLE_TYPE0), 0},
    1,      // Vendor String
    2,      // BiosVersion String
    0xE000, // BiosSegment
    3,      // BiosReleaseDate String
    0x7F,   // BiosSize
    {
        // BiosCharacteristics
        0, //  Reserved                          :2;  ///< Bits 0-1.
        0, //  Unknown                           :1;
        0, //  BiosCharacteristicsNotSupported   :1;
        0, //  IsaIsSupported                    :1;
        0, //  McaIsSupported                    :1;
        0, //  EisaIsSupported                   :1;
        1, //  PciIsSupported                    :1;
        0, //  PcmciaIsSupported                 :1;
        0, //  PlugAndPlayIsSupported            :1;
        0, //  ApmIsSupported                    :1;
        1, //  BiosIsUpgradable                  :1;
        1, //  BiosShadowingAllowed              :1;
        0, //  VlVesaIsSupported                 :1;
        0, //  EscdSupportIsAvailable            :1;
        0, //  BootFromCdIsSupported             :1;
        1, //  SelectableBootIsSupported         :1;
        0, //  RomBiosIsSocketed                 :1;
        0, //  BootFromPcmciaIsSupported         :1;
        1, //  EDDSpecificationIsSupported       :1;
        1, //  JapaneseNecFloppyIsSupported      :1;
        0, //  JapaneseToshibaFloppyIsSupported  :1;
        0, //  Floppy525_360IsSupported          :1;
        0, //  Floppy525_12IsSupported           :1;
        0, //  Floppy35_720IsSupported           :1;
        0, //  Floppy35_288IsSupported           :1;
        1, //  PrintScreenIsSupported            :1;
        1, //  Keyboard8042IsSupported           :1;
        0, //  SerialIsSupported                 :1;
        0, //  PrinterIsSupported                :1;
        0, //  CgaMonoIsSupported                :1;
        0, //  NecPc98                           :1;
        0 //  ReservedForVendor                 :32; ///< Bits 32-63. Bits 32-47
          //  reserved for BIOS vendor
          ///< and bits 48-63 reserved for System Vendor.
    },
    {
        // BIOSCharacteristicsExtensionBytes[]
        0x03, //  AcpiIsSupported                   :1;
              //  UsbLegacyIsSupported              :1;
              //  AgpIsSupported                    :1;
              //  I2OBootIsSupported                :1;
              //  Ls120BootIsSupported              :1;
              //  AtapiZipDriveBootIsSupported      :1;
              //  Boot1394IsSupported               :1;
              //  SmartBatteryIsSupported           :1;
              //  BIOSCharacteristicsExtensionBytes[1]
        0x05, //  BiosBootSpecIsSupported              :1;
              //  FunctionKeyNetworkBootIsSupported    :1;
              //  TargetContentDistributionEnabled     :1;
              //  UefiSpecificationSupported           :1;
              //  VirtualMachineSupported              :1;
              //  ExtensionByte2Reserved               :3;
    },
    0x01, // SystemBiosMajorRelease
    0x05, // SystemBiosMinorRelease
    0xFF, // EmbeddedControllerFirmwareMajorRelease
    0xFF, // EmbeddedControllerFirmwareMinorRelease
};

STATIC CHAR8 mBiosVersionString[32]     = "Aurora Mu 1.0";
STATIC CHAR8 mBiosReleaseDateString[16] = "01/01/2026";

CHAR8 *mBIOSInfoType0Strings[] = {"Aurora Silicon",       // Vendor String
                                  mBiosVersionString,     // BiosVersion String
                                  mBiosReleaseDateString, // BiosReleaseDate String
                                  NULL};

/***********************************************************************
        SMBIOS data definition  TYPE1  System Information
************************************************************************/
SMBIOS_TABLE_TYPE1 mSysInfoType1 = {
    {EFI_SMBIOS_TYPE_SYSTEM_INFORMATION, sizeof(SMBIOS_TABLE_TYPE1), 0},
    1, // Manufacturer String
    2, // ProductName String
    3, // Version String
    4, // SerialNumber String
    {
        0xc08ac5fb,
        0x2a54,
        0x4369,
        {
            0x8c,
            0x51,
            0xaf,
            0x7d,
            0x06,
            0x0a,
            0x93,
            0xcc,
        },
    },
    SystemWakeupTypeUnknown,
    5, // SKUNumber String
    6, // Family String
};
CHAR8 *mSysInfoType1Strings[] = {
    "Apple Inc.", "Not Specified", "Not Specified", "Not Specified",
    "Not Specified",      "Not Specified",        NULL};

/***********************************************************************
        SMBIOS data definition  TYPE2  Board Information
************************************************************************/
SMBIOS_TABLE_TYPE2 mBoardInfoType2 = {
    {EFI_SMBIOS_TYPE_BASEBOARD_INFORMATION, sizeof(SMBIOS_TABLE_TYPE2), 0},
    1, // Manufacturer String
    2, // ProductName String
    3, // Version String
    4, // SerialNumber String
    5, // AssetTag String
    {
        // FeatureFlag
        1, //  Motherboard           :1;
        0, //  RequiresDaughterCard  :1;
        0, //  Removable             :1;
        0, //  Replaceable           :1;
        0, //  HotSwappable          :1;
        0, //  Reserved              :3;
    },
    6,                        // LocationInChassis String
    0,                        // ChassisHandle;
    BaseBoardTypeMotherBoard, // BoardType;
    0,                        // NumberOfContainedObjectHandles;
    {0}                       // ContainedObjectHandles[1];
};
CHAR8 *mBoardInfoType2Strings[] = {
    "Apple Inc.", "Not Specified", "Not Specified", "Not Specified", "Not Specified", "Not Specified", NULL};

/***********************************************************************
        SMBIOS data definition  TYPE3  Enclosure Information
************************************************************************/
SMBIOS_TABLE_TYPE3 mEnclosureInfoType3 = {
    {EFI_SMBIOS_TYPE_SYSTEM_ENCLOSURE, sizeof(SMBIOS_TABLE_TYPE3), 0},
    1,                         // Manufacturer String
    0x0A,                      // Type; Laptop
    2,                         // Version String
    3,                         // SerialNumber String
    4,                         // AssetTag String
    ChassisStateUnknown,       // BootupState;
    ChassisStateUnknown,       // PowerSupplyState;
    ChassisStateUnknown,       // ThermalState;
    ChassisStateUnknown,       // SecurityStatus;
    {0, 0, 0, 0},              // OemDefined[4];
    0,                         // Height;
    0,                         // NumberofPowerCords;
    0,                         // ContainedElementCount;
    0,                         // ContainedElementRecordLength;
    {{0}},                     // ContainedElements[1];
};
CHAR8 *mEnclosureInfoType3Strings[] = {"Apple Inc.", "Not Specified", "Not Specified", "Not Specified",
                                       NULL};

/***********************************************************************
        SMBIOS data definition  TYPE4  Processor Information
************************************************************************/
SMBIOS_TABLE_TYPE4 mProcessorInfoType4 = {
    {EFI_SMBIOS_TYPE_PROCESSOR_INFORMATION, sizeof(SMBIOS_TABLE_TYPE4), 0},
    1,                // Socket String
    CentralProcessor, // ProcessorType;				      ///< The
                      // enumeration value from PROCESSOR_TYPE_DATA.
    ProcessorFamilyIndicatorFamily2, // ProcessorFamily;        ///< The
                                     // enumeration value from
                                     // PROCESSOR_FAMILY2_DATA.
    2,                               // ProcessorManufacture String;
    {                                // ProcessorId;
     {
         // PROCESSOR_SIGNATURE
         0, //  ProcessorSteppingId:4;
         0, //  ProcessorModel:     4;
         0, //  ProcessorFamily:    4;
         0, //  ProcessorType:      2;
         0, //  ProcessorReserved1: 2;
         0, //  ProcessorXModel:    4;
         0, //  ProcessorXFamily:   8;
         0, //  ProcessorReserved2: 4;
     },

     {
         // PROCESSOR_FEATURE_FLAGS
         0, //  ProcessorFpu       :1;
         0, //  ProcessorVme       :1;
         0, //  ProcessorDe        :1;
         0, //  ProcessorPse       :1;
         0, //  ProcessorTsc       :1;
         0, //  ProcessorMsr       :1;
         0, //  ProcessorPae       :1;
         0, //  ProcessorMce       :1;
         0, //  ProcessorCx8       :1;
         0, //  ProcessorApic      :1;
         0, //  ProcessorReserved1 :1;
         0, //  ProcessorSep       :1;
         0, //  ProcessorMtrr      :1;
         0, //  ProcessorPge       :1;
         0, //  ProcessorMca       :1;
         0, //  ProcessorCmov      :1;
         0, //  ProcessorPat       :1;
         0, //  ProcessorPse36     :1;
         0, //  ProcessorPsn       :1;
         0, //  ProcessorClfsh     :1;
         0, //  ProcessorReserved2 :1;
         0, //  ProcessorDs        :1;
         0, //  ProcessorAcpi      :1;
         0, //  ProcessorMmx       :1;
         0, //  ProcessorFxsr      :1;
         0, //  ProcessorSse       :1;
         0, //  ProcessorSse2      :1;
         0, //  ProcessorSs        :1;
         0, //  ProcessorReserved3 :1;
         0, //  ProcessorTm        :1;
         0, //  ProcessorReserved4 :2;
     }},
    3, // ProcessorVersion String;
    {
        // Voltage;
        0, // ProcessorVoltageCapability5V        :1;
        0, // ProcessorVoltageCapability3_3V      :1;
        0, // ProcessorVoltageCapability2_9V      :1;
        0, // ProcessorVoltageCapabilityReserved  :1; ///< Bit 3, must be zero.
        0, // ProcessorVoltageReserved            :3; ///< Bits 4-6, must be
           // zero.
        0  // ProcessorVoltageIndicateLegacy      :1;
    },
    24,                    // ExternalClock; 24 MHz SoC reference clock
    0,                     // MaxSpeed;     0 = unknown, patched at runtime from PcdSmbiosPCoreMaxFreqMhz
    0,                     // CurrentSpeed; 0 = unknown, patched at runtime from PcdSmbiosBootFreqMhz
    0x41,                  // Status;
    ProcessorUpgradeOther, // ProcessorUpgrade;      ///< The enumeration value
                           // from PROCESSOR_UPGRADE.
    0,                     // L1CacheHandle;
    0,                     // L2CacheHandle;
    0,                     // L3CacheHandle;
    0,                     // SerialNumber;
    0,                     // AssetTag;
    4,                     // PartNumber;
    6, // CoreCount; patched at runtime from the ADT /cpus/cpuN nodes
    6, // EnabledCoreCount; patched at runtime from the ADT /cpus/cpuN nodes
    6, // ThreadCount; patched at runtime (Apple cores are single-threaded)
    0xAC,                        // ProcessorCharacteristics;
    ProcessorFamilyARMv8,        // ARM Processor Family;
    //
    // SMBIOS 3.0 (CoreCount2/EnabledCoreCount2/ThreadCount2) and 3.6
    // (ThreadEnabled).  sizeof(SMBIOS_TABLE_TYPE4) includes them, so they are
    // published whether or not they are initialised here; keep the static
    // record self-consistent with the 8-bit fields above.  All four are
    // patched at runtime from the ADT alongside CoreCount.
    //
    6, // CoreCount2;
    6, // EnabledCoreCount2;
    6, // ThreadCount2;
    6, // ThreadEnabled;
    0, // SocketType string; the SoC is not socketed, so no string is offered.
};

CHAR8 *mProcessorInfoType4Strings[] = {
    "Apple", "Apple Inc.", "Not Specified",
    "Not Specified", NULL};

//
// Runtime buffers for the Type 4 ProcessorVersion / PartNumber strings.
// The version string is what ARM64 Windows surfaces as the processor name
// (registry ProcessorNameString -> Task Manager), so it carries the real
// chip name plus the per-cluster core counts and maximum frequencies; a
// single "speed" field cannot describe a heterogeneous part honestly.
//
STATIC CHAR8 mProcessorVersionString[64];
STATIC CHAR8 mProcessorPartNumberString[8];

typedef struct {
  UINT32       ChipId;
  CONST CHAR8  *Name;
  UINT32       L1IKb;          // 0 = keep default static SMBIOS Type 7
  UINT32       L1DKb;
  UINT32       L2Kb;
  UINT32       L3Kb;
  UINT8        MemoryType;     // SMBIOS MemoryTypeLpddr4 / MemoryTypeLpddr5
  UINT16       MemorySpeedMt;  // MT/s
  CONST CHAR8  *MemoryLabel;   // "LPDDR4X", "LPDDR5", "LPDDR5X"
  UINT16       DefaultBusBits; // 0 = leave unknown if ADT mcc absent
} APPLE_SOC_SMBIOS_PROFILE;

//
// Unified per-SoC SMBIOS profile table indexed by ADT /chosen chip-id.
// Fall back to PcdSmbiosCpuModel / default static tables for unknown IDs.
//
STATIC CONST APPLE_SOC_SMBIOS_PROFILE mAppleSocProfiles[] = {
  { 0x8103, "Apple M1",       0,   0,        0,         0, MemoryTypeLpddr4, 4266, "LPDDR4X",   0 },
  { 0x6000, "Apple M1 Pro",   0,   0,        0,         0, MemoryTypeLpddr5, 6400, "LPDDR5",    0 },
  { 0x6001, "Apple M1 Max",   0,   0,        0,         0, MemoryTypeLpddr5, 6400, "LPDDR5",    0 },
  { 0x6002, "Apple M1 Ultra", 0,   0,        0,         0, MemoryTypeLpddr5, 6400, "LPDDR5",    0 },
  { 0x8112, "Apple M2",       0,   0,        0,         0, MemoryTypeLpddr5, 6400, "LPDDR5",    0 },
  { 0x6020, "Apple M2 Pro",   0,   0,        0,         0, MemoryTypeLpddr5, 6400, "LPDDR5",    0 },
  { 0x6021, "Apple M2 Max",   0,   0,        0,         0, MemoryTypeLpddr5, 6400, "LPDDR5",    0 },
  { 0x6022, "Apple M2 Ultra", 0,   0,        0,         0, MemoryTypeLpddr5, 6400, "LPDDR5",    0 },
  { 0x8122, "Apple M3",       0,   0,        0,         0, MemoryTypeLpddr5, 6400, "LPDDR5",    0 },
  { 0x6030, "Apple M3 Pro", 192, 128, 16 * 1024, 24 * 1024, MemoryTypeLpddr5, 6400, "LPDDR5",  192 },
  { 0x6031, "Apple M3 Max", 192, 128, 16 * 1024, 48 * 1024, MemoryTypeLpddr5, 6400, "LPDDR5",  512 },
  { 0x6034, "Apple M3 Max", 192, 128, 16 * 1024, 48 * 1024, MemoryTypeLpddr5, 6400, "LPDDR5",  384 },
  { 0x8132, "Apple M4",     192, 128, 16 * 1024, 16 * 1024, MemoryTypeLpddr5, 7500, "LPDDR5X",   0 },
  { 0x6040, "Apple M4 Pro", 192, 128, 16 * 1024, 16 * 1024, MemoryTypeLpddr5, 7500, "LPDDR5X",   0 },
  { 0x6041, "Apple M4 Max", 192, 128, 16 * 1024, 16 * 1024, MemoryTypeLpddr5, 7500, "LPDDR5X",   0 },
  { 0x8142, "Apple M5",     192, 128, 16 * 1024, 16 * 1024, MemoryTypeLpddr5, 9600, "LPDDR5X", 128 },
};

STATIC CONST APPLE_SOC_SMBIOS_PROFILE *
FindAppleSocProfile (
  IN UINT32  ChipId
  )
{
  UINTN  Index;

  for (Index = 0; Index < ARRAY_SIZE (mAppleSocProfiles); Index++) {
    if (mAppleSocProfiles[Index].ChipId == ChipId) {
      return &mAppleSocProfiles[Index];
    }
  }

  return NULL;
}

/**
  Read the SoC chip identifier (e.g. 0x6020 for T6020/M2 Pro) from the
  ADT /chosen node. Returns 0 when the node or property is absent
  (dt_get_u32 would dereference NULL in that case, so guard it here).
**/
STATIC UINT32 GetAdtChipId(VOID)
{
  dt_node_t *ChosenNode;
  UINT32    *ChipIdProp;
  UINTN     ChipIdLength;

  ChosenNode = dt_get("/chosen");
  if (ChosenNode == NULL) {
    return 0;
  }

  ChipIdLength = 0;
  ChipIdProp = dt_node_prop(ChosenNode, "chip-id", &ChipIdLength);
  if ((ChipIdProp == NULL) || (ChipIdLength < sizeof(UINT32))) {
    return 0;
  }

  return *ChipIdProp;
}

/**
  Return the amount of physically installed DRAM in bytes.

  PcdSystemMemorySize only covers the RAM window this firmware was handed
  by its loader (under the m1n1 hypervisor that excludes m1n1's own
  reservations and Apple's preboot carveouts), so it understates the
  installed capacity. The iBoot/m1n1 boot-args carry the real DRAM size in
  mem_size_actual; the entry point copied them to PcdBootArgsPointer.
**/
STATIC UINT64 GetInstalledMemoryBytes(VOID)
{
  struct boot_args *BootArgs;
  UINT64           MemSizeActual;

  MemSizeActual = 0;
  BootArgs = (struct boot_args *)(UINTN)FixedPcdGet64(PcdBootArgsPointer);
  if (BootArgs != NULL) {
    switch (BootArgs->revision) {
      case 1:
        MemSizeActual = BootArgs->rv1.mem_size_actual;
        break;
      case 2:
        MemSizeActual = BootArgs->rv2.mem_size_actual;
        break;
      case 3:
        MemSizeActual = BootArgs->rv3.mem_size_actual;
        break;
      default:
        break;
    }
  }

  //
  // Sanity-gate the boot-args value (zero or absurd sizes) and fall back
  // to the published UEFI memory window so we never report less than the
  // OS can already see.
  //
  if ((MemSizeActual == 0) || (MemSizeActual > (1ULL << 40))) {
    DEBUG((DEBUG_WARN,
      "SmbiosInfoDxe: boot-args mem_size_actual unusable (0x%lx), "
      "falling back to PcdSystemMemorySize\n", MemSizeActual));
    MemSizeActual = PcdGet64(PcdSystemMemorySize);
  }

  return MemSizeActual;
}

/***********************************************************************
        SMBIOS data definition  TYPE7  Cache Information
************************************************************************/
STATIC VOID SetCacheSize(
    IN OUT SMBIOS_TABLE_TYPE7 *Table,
    IN     UINT32             SizeKb)
{
  if (SizeKb >= 1024 && (SizeKb % 64) == 0) {
    UINT32 Units64K = SizeKb / 64;
    Table->MaximumCacheSize.Size            = (UINT16)(Units64K & 0x7FFF);
    Table->MaximumCacheSize.Granularity64K  = 1;
    Table->InstalledSize.Size               = (UINT16)(Units64K & 0x7FFF);
    Table->InstalledSize.Granularity64K     = 1;
    Table->MaximumCacheSize2.Size           = Units64K;
    Table->MaximumCacheSize2.Granularity64K = 1;
    Table->InstalledSize2.Size              = Units64K;
    Table->InstalledSize2.Granularity64K    = 1;
  } else {
    Table->MaximumCacheSize.Size            = (UINT16)(SizeKb & 0x7FFF);
    Table->MaximumCacheSize.Granularity64K  = 0;
    Table->InstalledSize.Size               = (UINT16)(SizeKb & 0x7FFF);
    Table->InstalledSize.Granularity64K     = 0;
    Table->MaximumCacheSize2.Size           = SizeKb;
    Table->MaximumCacheSize2.Granularity64K = 0;
    Table->InstalledSize2.Size              = SizeKb;
    Table->InstalledSize2.Granularity64K    = 0;
  }
}

SMBIOS_TABLE_TYPE7 mCacheInfoType7_L1IC = {
    .Hdr                 = {EFI_SMBIOS_TYPE_CACHE_INFORMATION, sizeof(SMBIOS_TABLE_TYPE7), 0},
    .SocketDesignation   = 1,
    .CacheConfiguration  = 0x0280, // Level 1, Internal, Enabled, Write-Back
    .MaximumCacheSize    = {.Size = 320, .Granularity64K = 0},
    .InstalledSize       = {.Size = 320, .Granularity64K = 0},
    .SupportedSRAMType   = {.Synchronous = 1},
    .CurrentSRAMType     = {.Synchronous = 1},
    .CacheSpeed          = 0,
    .ErrorCorrectionType = CacheErrorParity,
    .SystemCacheType     = CacheTypeInstruction,
    .Associativity       = CacheAssociativity16Way,
    .MaximumCacheSize2   = {.Size = 320, .Granularity64K = 0},
    .InstalledSize2      = {.Size = 320, .Granularity64K = 0},
};
CHAR8 *mCacheInfoType7_L1IC_Strings[] = {"L1 Instruction Cache", NULL};


SMBIOS_TABLE_TYPE7 mCacheInfoType7_L1DC = {
    .Hdr                 = {EFI_SMBIOS_TYPE_CACHE_INFORMATION, sizeof(SMBIOS_TABLE_TYPE7), 0},
    .SocketDesignation   = 1,
    .CacheConfiguration  = 0x0280, // Level 1, Internal, Enabled, Write-Back
    .MaximumCacheSize    = {.Size = 192, .Granularity64K = 0},
    .InstalledSize       = {.Size = 192, .Granularity64K = 0},
    .SupportedSRAMType   = {.Synchronous = 1},
    .CurrentSRAMType     = {.Synchronous = 1},
    .CacheSpeed          = 0,
    .ErrorCorrectionType = CacheErrorParity,
    .SystemCacheType     = CacheTypeData,
    .Associativity       = CacheAssociativity16Way,
    .MaximumCacheSize2   = {.Size = 192, .Granularity64K = 0},
    .InstalledSize2      = {.Size = 192, .Granularity64K = 0},
};
CHAR8 *mCacheInfoType7_L1DC_Strings[] = {"L1 Data Cache", NULL};


SMBIOS_TABLE_TYPE7 mCacheInfoType7_L2C = {
    .Hdr                 = {EFI_SMBIOS_TYPE_CACHE_INFORMATION, sizeof(SMBIOS_TABLE_TYPE7), 0},
    .SocketDesignation   = 1,
    .CacheConfiguration  = 0x0281, // Level 2, Internal, Enabled, Write-Back
    .MaximumCacheSize    = {.Size = 256, .Granularity64K = 1}, // 16 MB
    .InstalledSize       = {.Size = 256, .Granularity64K = 1}, // 16 MB
    .SupportedSRAMType   = {.Synchronous = 1},
    .CurrentSRAMType     = {.Synchronous = 1},
    .CacheSpeed          = 0,
    .ErrorCorrectionType = CacheErrorSingleBit,
    .SystemCacheType     = CacheTypeUnified,
    .Associativity       = CacheAssociativity16Way,
    .MaximumCacheSize2   = {.Size = 256, .Granularity64K = 1},
    .InstalledSize2      = {.Size = 256, .Granularity64K = 1},
};
CHAR8 *mCacheInfoType7_L2C_Strings[] = {"L2 Cache", NULL};


// Apple Silicon's System Level Cache (SLC) serves as the shared L3 cache.
SMBIOS_TABLE_TYPE7 mCacheInfoType7_L3C = {
    .Hdr                 = {EFI_SMBIOS_TYPE_CACHE_INFORMATION, sizeof(SMBIOS_TABLE_TYPE7), 0},
    .SocketDesignation   = 1,
    .CacheConfiguration  = 0x0282, // Level 3, Internal, Enabled, Write-Back
    .MaximumCacheSize    = {.Size = 128, .Granularity64K = 1}, // 8 MB default
    .InstalledSize       = {.Size = 128, .Granularity64K = 1},
    .SupportedSRAMType   = {.Synchronous = 1},
    .CurrentSRAMType     = {.Synchronous = 1},
    .CacheSpeed          = 0,
    .ErrorCorrectionType = CacheErrorSingleBit,
    .SystemCacheType     = CacheTypeUnified,
    .Associativity       = CacheAssociativity16Way,
    .MaximumCacheSize2   = {.Size = 128, .Granularity64K = 1},
    .InstalledSize2      = {.Size = 128, .Granularity64K = 1},
};
CHAR8 *mCacheInfoType7_L3CStrings[] = {"L3/System Level Cache", NULL};

/***********************************************************************
        SMBIOS data definition  TYPE16  Physical Memory ArrayInformation
************************************************************************/
SMBIOS_TABLE_TYPE16 mPhyMemArrayInfoType16 = {
    {EFI_SMBIOS_TYPE_PHYSICAL_MEMORY_ARRAY, sizeof(SMBIOS_TABLE_TYPE16), 0},
    MemoryArrayLocationSystemBoard, // Location;                       ///< The
                                    // enumeration value from
                                    // MEMORY_ARRAY_LOCATION.
    MemoryArrayUseSystemMemory,     // Use;                            ///< The
                                    // enumeration value from MEMORY_ARRAY_USE.
    MemoryErrorCorrectionNone,      // MemoryErrorCorrection;          ///< The
                                    // enumeration value from
                                    // MEMORY_ERROR_CORRECTION.
    0x80000000,                     // MaximumCapacity;
    0xFFFE,                         // MemoryErrorInformationHandle;
    1,                              // NumberOfMemoryDevices;
    0x200000000ULL,                 // ExtendedMaximumCapacity;
};
CHAR8 *mPhyMemArrayInfoType16Strings[] = {NULL};

/***********************************************************************
        SMBIOS data definition  TYPE17  Memory Device Information
************************************************************************/
SMBIOS_TABLE_TYPE17 mMemDevInfoType17 = {
    .Hdr                          = {EFI_SMBIOS_TYPE_MEMORY_DEVICE, sizeof(SMBIOS_TABLE_TYPE17), 0},
    .MemoryArrayHandle            = 0, // Patched in PhyMemArrayInfoUpdateSmbiosType16()
    .MemoryErrorInformationHandle = 0xFFFE,
    .TotalWidth                   = 0xFFFF,
    .DataWidth                    = 0xFFFF,
    .Size                         = 0x2000,
    .FormFactor                   = MemoryFormFactorRowOfChips,
    .DeviceSet                    = 0,
    .DeviceLocator                = 1, // "On SoC"
    .BankLocator                  = 2, // "Bank 0"
    .MemoryType                   = MemoryTypeLpddr4,
    .TypeDetail                   = {.Synchronous = 1},
    .Speed                        = 4266,
    .Manufacturer                 = 3, // Runtime ADT dram-vendor
    .SerialNumber                 = 4,
    .AssetTag                     = 5,
    .PartNumber                   = 6, // Runtime DRAM config string
    .Attributes                   = 0,
    .ExtendedSize                 = 0,
    .ConfiguredMemoryClockSpeed   = 4266,
    .MemoryTechnology             = MemoryTechnologyDram,
    .MemoryOperatingModeCapability = {.Bits = {.VolatileMemory = 1}},
};

STATIC CHAR8 mMemVendorString[32] = "Apple On-Package";
STATIC CHAR8 mMemPartNumberString[32] = "LPDDR4X-4266";

// 1-based SMBIOS string indices: 1=DeviceLocator, 2=BankLocator, 3=Manufacturer,
// 4=SerialNumber, 5=AssetTag, 6=PartNumber.
CHAR8 *mMemDevInfoType17Strings[] = {"On SoC", "Bank 0", mMemVendorString, "Not Specified", "Not Specified", mMemPartNumberString, NULL};

/***********************************************************************
        SMBIOS data definition  TYPE19  Memory Array Mapped Address Information
************************************************************************/
SMBIOS_TABLE_TYPE19 mMemArrMapInfoType19 = {
    {
        EFI_SMBIOS_TYPE_MEMORY_ARRAY_MAPPED_ADDRESS,
        sizeof(SMBIOS_TABLE_TYPE19),
        0,
    },
    0xFFFFFFFF, // StartingAddress;
    0xFFFFFFFF, // EndingAddress;
    0,          // MemoryArrayHandle;
    0,          // PartitionWidth;
    0x800000000,          // ExtendedStartingAddress;
    0xA00000000,          // ExtendedEndingAddress;
};
CHAR8 *mMemArrMapInfoType19Strings[] = {NULL};

/**

  Create SMBIOS record.

  Converts a fixed SMBIOS structure and an array of pointers to strings into
  an SMBIOS record where the strings are cat'ed on the end of the fixed record
  and terminated via a double NULL and add to SMBIOS table.

  SMBIOS_TABLE_TYPE32 gSmbiosType12 = {
    { EFI_SMBIOS_TYPE_SYSTEM_CONFIGURATION_OPTIONS, sizeof
(SMBIOS_TABLE_TYPE12), 0 }, 1 // StringCount
  };

  CHAR8 *gSmbiosType12Strings[] = {
    "Not Found",
    NULL
  };

  ...

  LogSmbiosData (
    (EFI_SMBIOS_TABLE_HEADER*)&gSmbiosType12,
    gSmbiosType12Strings
    );

  @param  Template    Fixed SMBIOS structure, required.
  @param  StringPack  Array of strings to convert to an SMBIOS string pack.
                      NULL is OK.
  @param  DataSmbiosHande  The new SMBIOS record handle .
                      NULL is OK.
**/

EFI_STATUS
EFIAPI
LogSmbiosData(
    IN EFI_SMBIOS_TABLE_HEADER *Template, IN CHAR8 **StringPack,
    OUT EFI_SMBIOS_HANDLE *DataSmbiosHande)
{
  EFI_STATUS               Status;
  EFI_SMBIOS_PROTOCOL *    Smbios;
  EFI_SMBIOS_HANDLE        SmbiosHandle;
  EFI_SMBIOS_TABLE_HEADER *Record;
  UINTN                    Index;
  UINTN                    StringSize;
  UINTN                    Size;
  CHAR8 *                  Str;

  //
  // Locate Smbios protocol.
  //
  Status = gBS->LocateProtocol(&gEfiSmbiosProtocolGuid, NULL, (VOID **)&Smbios);

  if (EFI_ERROR(Status)) {
    return Status;
  }

  // Calculate the size of the fixed record and optional string pack

  Size = Template->Length;
  if (StringPack == NULL) {
    // At least a double null is required
    Size += 2;
  }
  else {
    for (Index = 0; StringPack[Index] != NULL; Index++) {
      StringSize = AsciiStrSize(StringPack[Index]);
      Size += StringSize;
    }
    if (StringPack[0] == NULL) {
      // At least a double null is required
      Size += 1;
    }

    // Don't forget the terminating double null
    Size += 1;
  }

  // Copy over Template
  Record = (EFI_SMBIOS_TABLE_HEADER *)AllocateZeroPool(Size);
  if (Record == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }
  CopyMem(Record, Template, Template->Length);

  // Append string pack
  Str = ((CHAR8 *)Record) + Record->Length;

  for (Index = 0; StringPack[Index] != NULL; Index++) {
    StringSize = AsciiStrSize(StringPack[Index]);
    CopyMem(Str, StringPack[Index], StringSize);
    Str += StringSize;
  }

  *Str         = 0;
  SmbiosHandle = SMBIOS_HANDLE_PI_RESERVED;
  Status       = Smbios->Add(Smbios, gImageHandle, &SmbiosHandle, Record);

  if ((Status == EFI_SUCCESS) && (DataSmbiosHande != NULL)) {
    *DataSmbiosHande = SmbiosHandle;
  }

  ASSERT_EFI_ERROR(Status);
  FreePool(Record);
  return Status;
}


/***********************************************************************
        ADT identity (PcdSmbiosLiftAdtIdentity)
************************************************************************/

//
// Storage for identity strings copied out of the ADT. SMBIOS strings must stay
// valid until LogSmbiosData has copied them, so they live here, not on the
// stack. Nothing in this block is compiled in: every value is read from the
// device tree of the machine the firmware is running on.
//
#define ADT_IDENTITY_STRING_MAX  64

STATIC CHAR8 mAdtModel[ADT_IDENTITY_STRING_MAX];         // root "model", e.g. Mac18,1
STATIC CHAR8 mAdtTargetType[ADT_IDENTITY_STRING_MAX];    // root "target-type", e.g. J804
STATIC CHAR8 mAdtBoardName[ADT_IDENTITY_STRING_MAX];     // root "compatible"[0], e.g. J804AP
STATIC CHAR8 mAdtProductName[ADT_IDENTITY_STRING_MAX];   // /product "product-name"
STATIC CHAR8 mAdtSerial[ADT_IDENTITY_STRING_MAX];        // root "serial-number"
STATIC CHAR8 mAdtBoardSerial[ADT_IDENTITY_STRING_MAX];   // root "mlb-serial-number"

/**
  Copy the first NUL-terminated string of an ADT property into Buffer.
  Only printable ASCII is accepted; anything else, an empty value or a
  missing property leaves Buffer empty and returns FALSE.
**/
STATIC
BOOLEAN
CopyAdtString (
  IN  dt_node_t    *Node,
  IN  CONST CHAR8  *Property,
  OUT CHAR8        *Buffer,
  IN  UINTN        BufferSize
  )
{
  CONST CHAR8  *Value;
  UINTN       Length;
  UINTN        Index;

  Buffer[0] = '\0';
  if (Node == NULL) {
    return FALSE;
  }

  Length = 0;
  Value  = dt_node_prop (Node, Property, &Length);
  if ((Value == NULL) || (Length == 0)) {
    return FALSE;
  }

  for (Index = 0; (Index < Length) && (Index + 1 < BufferSize); Index++) {
    if (Value[Index] == '\0') {
      break;
    }

    if ((Value[Index] < 0x20) || (Value[Index] > 0x7E)) {
      Buffer[0] = '\0';
      return FALSE;
    }

    Buffer[Index] = Value[Index];
  }

  Buffer[Index] = '\0';
  return Index != 0;
}

/**
  Read the identity strings from the ADT. Returns FALSE if the feature is off
  or the ADT root is missing; individual missing properties fall back to the
  PcdSmbiosSystem* strings (or "Not Specified" for serial numbers).
**/
STATIC
BOOLEAN
ReadAdtIdentity (
  VOID
  )
{
  dt_node_t  *Root;

  if (!FixedPcdGetBool (PcdSmbiosLiftAdtIdentity)) {
    return FALSE;
  }

  Root = (dt_node_t *)(UINTN)FixedPcdGet64 (PcdAdtPointer);
  if (Root == NULL) {
    return FALSE;
  }

  CopyAdtString (Root, "model", mAdtModel, sizeof (mAdtModel));
  CopyAdtString (Root, "target-type", mAdtTargetType, sizeof (mAdtTargetType));
  CopyAdtString (Root, "compatible", mAdtBoardName, sizeof (mAdtBoardName));
  CopyAdtString (Root, "serial-number", mAdtSerial, sizeof (mAdtSerial));
  CopyAdtString (Root, "mlb-serial-number", mAdtBoardSerial, sizeof (mAdtBoardSerial));
  CopyAdtString (dt_get ("/product"), "product-name", mAdtProductName, sizeof (mAdtProductName));

  if ((mAdtModel[0] != '\0') &&
      (AsciiStrCmp (mAdtModel, (CONST CHAR8 *)FixedPcdGetPtr (PcdSmbiosSystemModelNumber)) != 0))
  {
    DEBUG ((
      DEBUG_WARN,
      "SmbiosInfoDxe: ADT model %a differs from the build's %a; reporting the ADT value\n",
      mAdtModel,
      (CONST CHAR8 *)FixedPcdGetPtr (PcdSmbiosSystemModelNumber)
      ));
  }

  // Never log the serial numbers themselves.
  DEBUG ((
    DEBUG_INFO,
    "SmbiosInfoDxe: ADT identity model=%a target=%a board=%a serial %a, board serial %a\n",
    mAdtModel,
    mAdtTargetType,
    mAdtBoardName,
    (mAdtSerial[0] != '\0') ? "present" : "absent",
    (mAdtBoardSerial[0] != '\0') ? "present" : "absent"
    ));
  return TRUE;
}

STATIC
CHAR8 *
AdtOrPcd (
  IN CHAR8        *AdtValue,
  IN CONST CHAR8  *Fallback
  )
{
  return (AdtValue[0] != '\0') ? AdtValue : (CHAR8 *)Fallback;
}

STATIC VOID FormatCompileDateSmbios(OUT CHAR8 *Buffer, IN UINTN BufferSize)
{
  STATIC CONST CHAR8 * CONST Months[12] = {
    "Jan", "Feb", "Mar", "Apr", "May", "Jun",
    "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"
  };
  CONST CHAR8 *CompileDate = __DATE__; // "Mmm DD YYYY"
  UINTN       Month = 1;
  UINTN       Day   = 1;
  UINTN       Index;

  for (Index = 0; Index < 12; Index++) {
    if (AsciiStrnCmp(CompileDate, Months[Index], 3) == 0) {
      Month = Index + 1;
      break;
    }
  }
  Day = (CompileDate[4] == ' ') ? (UINTN)(CompileDate[5] - '0')
                                : (UINTN)((CompileDate[4] - '0') * 10 + (CompileDate[5] - '0'));
  AsciiSPrint(Buffer, BufferSize, "%02u/%02u/%.4a", (UINT32)Month, (UINT32)Day, CompileDate + 7);
}

/***********************************************************************
        SMBIOS data update  TYPE0  BIOS Information
************************************************************************/
VOID BIOSInfoUpdateSmbiosType0(VOID)
{
  UINTN      VersionBufferLength = sizeof(mBiosVersionString);
  UINTN      DateBufferLength    = sizeof(mBiosReleaseDateString);
  EFI_STATUS Status;

  Status = GetUefiVersionStringAscii(mBiosVersionString, &VersionBufferLength);
  if (EFI_ERROR(Status) || (AsciiStrCmp(mBiosVersionString, "000.2000.00.00") == 0)) {
    AsciiSPrint(mBiosVersionString, sizeof(mBiosVersionString), "Aurora Mu 1.0");
  }

  Status = GetBuildDateStringAscii(mBiosReleaseDateString, &DateBufferLength);
  if (EFI_ERROR(Status) || (AsciiStrCmp(mBiosReleaseDateString, "00/00/2000") == 0)) {
    FormatCompileDateSmbios(mBiosReleaseDateString, sizeof(mBiosReleaseDateString));
  }

  LogSmbiosData(
      (EFI_SMBIOS_TABLE_HEADER *)&mBIOSInfoType0, mBIOSInfoType0Strings, NULL);
}

/***********************************************************************
        SMBIOS data update  TYPE1  System Information
************************************************************************/

VOID SysInfoUpdateSmbiosType1(VOID)
{
  // Identity from the ADT when PcdSmbiosLiftAdtIdentity is set: ProductName
  // is the model identifier (as on other Macs), Version the marketing name.
  if (ReadAdtIdentity ()) {
    mSysInfoType1Strings[1] = AdtOrPcd (mAdtModel, (CONST CHAR8 *)FixedPcdGetPtr (PcdSmbiosSystemModelNumber));
    mSysInfoType1Strings[2] = AdtOrPcd (mAdtProductName, (CONST CHAR8 *)FixedPcdGetPtr (PcdSmbiosSystemModel));
    mSysInfoType1Strings[3] = AdtOrPcd (mAdtSerial, "Not Specified");
    mSysInfoType1Strings[4] = AdtOrPcd (mAdtTargetType, (CONST CHAR8 *)FixedPcdGetPtr (PcdSmbiosSystemSku));
    mSysInfoType1Strings[5] = (CHAR8 *)FixedPcdGetPtr (PcdSmbiosSystemFamily);
    if (FixedPcdGetBool (PcdSmbiosDisplayProductName)) {
      // Windows shows ProductName as the device's model: a name, not "Mac17,3".
      mSysInfoType1Strings[1] = (CHAR8 *)FixedPcdGetPtr (PcdSmbiosSystemModel);
      mSysInfoType1Strings[2] = AdtOrPcd (mAdtModel, (CONST CHAR8 *)FixedPcdGetPtr (PcdSmbiosSystemModelNumber));
    }
  }

  LogSmbiosData(
      (EFI_SMBIOS_TABLE_HEADER *)&mSysInfoType1, mSysInfoType1Strings, NULL);
}

/***********************************************************************
        SMBIOS data update  TYPE2  Board Information
************************************************************************/
VOID BoardInfoUpdateSmbiosType2(VOID)
{
  // Board name and logic-board serial from the ADT (PcdSmbiosLiftAdtIdentity).
  if (FixedPcdGetBool (PcdSmbiosLiftAdtIdentity)) {
    mBoardInfoType2Strings[1] = AdtOrPcd (mAdtBoardName, (CONST CHAR8 *)FixedPcdGetPtr (PcdSmbiosSystemSku));
    mBoardInfoType2Strings[3] = AdtOrPcd (mAdtBoardSerial, "Not Specified");
  }

  LogSmbiosData(
      (EFI_SMBIOS_TABLE_HEADER *)&mBoardInfoType2, mBoardInfoType2Strings,
      NULL);
}

/***********************************************************************
        SMBIOS data update  TYPE3  Enclosure Information
************************************************************************/
VOID EnclosureInfoUpdateSmbiosType3(VOID)
{
  // System serial from the ADT (PcdSmbiosLiftAdtIdentity).
  if (FixedPcdGetBool (PcdSmbiosLiftAdtIdentity)) {
    mEnclosureInfoType3Strings[2] = AdtOrPcd (mAdtSerial, "Not Specified");
  }

  LogSmbiosData(
      (EFI_SMBIOS_TABLE_HEADER *)&mEnclosureInfoType3,
      mEnclosureInfoType3Strings, NULL);
}

/***********************************************************************
        SMBIOS data update  TYPE4  Processor Information
************************************************************************/
VOID ProcessorInfoUpdateSmbiosType4(IN UINTN MaxCpus)
{
  EFI_SMBIOS_HANDLE SmbiosHandle;
  UINT32            Index;
  UINT32            ECoreCount;
  UINT32            PCoreCount;
  UINT32            TotalCoreCount;
  UINT32            ChipId;
  CONST CHAR8       *ChipName;
  UINT32            ECoreMaxMhz;
  UINT32            PCoreMaxMhz;
  UINT32            BootFreqMhz;
  CHAR8             CpuNodeName[16];

  ECoreCount  = 0;
  PCoreCount  = 0;
  ChipName    = NULL;
  ECoreMaxMhz = FixedPcdGet32(PcdSmbiosECoreMaxFreqMhz);
  PCoreMaxMhz = FixedPcdGet32(PcdSmbiosPCoreMaxFreqMhz);
  BootFreqMhz = FixedPcdGet32(PcdSmbiosBootFreqMhz);

  //
  // Count the cores that actually exist on this machine from the ADT.
  // ADT cpu node numbering is sparse on binned parts (a 10-core J414s
  // has cpu0..cpu6 and cpu8..cpu10, with no cpu7), so probe every slot
  // up to the family-wide PcdCoreCount and classify each present node by
  // its "cluster-type" property ('E' or 'P', as consumed by m1n1).
  //
  for (Index = 0; Index < PcdGet32(PcdCoreCount); Index++) {
    dt_node_t *CpuNode;
    CONST CHAR8 *ClusterType;
    UINTN ClusterTypeLength;

    AsciiSPrint(CpuNodeName, sizeof(CpuNodeName), "/cpus/cpu%u", Index);
    CpuNode = dt_get(CpuNodeName);
    if (CpuNode == NULL) {
      continue;
    }

    ClusterTypeLength = 0;
    ClusterType = dt_node_prop(CpuNode, "cluster-type", &ClusterTypeLength);
    if ((ClusterType != NULL) && (ClusterTypeLength >= 1) && (ClusterType[0] == 'P')) {
      PCoreCount++;
    } else {
      ECoreCount++;
    }
  }
  TotalCoreCount = ECoreCount + PCoreCount;

  //
  // Resolve the marketing chip name and cache geometry from the unified SoC profile table.
  //
  ChipId = GetAdtChipId();
  CONST APPLE_SOC_SMBIOS_PROFILE *SocProfile = FindAppleSocProfile(ChipId);
  if (SocProfile != NULL) {
    ChipName = SocProfile->Name;
  }
  if (ChipName == NULL) {
    ChipName = (CONST CHAR8 *)PcdGetPtr(PcdSmbiosCpuModel);
  }

  //
  // ProcessorVersion is the marketing name and nothing else -- "Apple M2 Pro".
  // An earlier revision appended the cluster split and per-cluster maximum
  // frequencies here, which put a frequency in the one Type 4 field that is
  // documented to carry only the processor's name, and duplicated data that
  // MaxSpeed/CurrentSpeed already carry in their own fields.  Core counts go
  // in CoreCount/CoreEnabled/ThreadCount, which are populated below.
  //
  AsciiSPrint(
    mProcessorVersionString, sizeof(mProcessorVersionString),
    "%a", ChipName);
  mProcessorInfoType4Strings[2] = mProcessorVersionString;

  if (ChipId != 0) {
    AsciiSPrint(
      mProcessorPartNumberString, sizeof(mProcessorPartNumberString),
      "T%x", ChipId);
    mProcessorInfoType4Strings[3] = mProcessorPartNumberString;
  } else {
    //
    // No ADT chip-id: fall back to the per-family part identifier from the
    // DSC (T602XFamilyPkg.dsc.inc sets "T602x") rather than shipping the
    // literal string "Not Specified", which is what a Type 4 string is
    // rendered as when it carries no information.
    //
    mProcessorInfoType4Strings[3] = (CHAR8 *)PcdGetPtr(PcdSmbiosCpuIdentifier);
  }

  //
  // MaxSpeed: fastest cluster's maximum p-state.
  // CurrentSpeed: the P-cluster clock the machine actually boots (and,
  // absent an OS DVFS driver, keeps running) at.
  //
  if (PCoreMaxMhz != 0) {
    mProcessorInfoType4.MaxSpeed = (UINT16)PCoreMaxMhz;
  }
  if (BootFreqMhz != 0) {
    mProcessorInfoType4.CurrentSpeed = (UINT16)BootFreqMhz;
  }

  if (TotalCoreCount == 0) {
    // ADT unavailable: fall back to the build-time core count.
    TotalCoreCount = (UINT32)MaxCpus;
  }
  if ((TotalCoreCount != 0) && (TotalCoreCount < 0xFF)) {
    mProcessorInfoType4.CoreCount        = (UINT8)TotalCoreCount;
    mProcessorInfoType4.EnabledCoreCount = (UINT8)TotalCoreCount;
    mProcessorInfoType4.ThreadCount      = (UINT8)TotalCoreCount;
    //
    // SMBIOS 3.0 widened the three counts to 16 bits and 3.6 added
    // ThreadEnabled.  sizeof(SMBIOS_TABLE_TYPE4) covers all four, so the
    // record's Length advertises them to consumers; leaving them at their
    // zero-initialised value publishes "unknown" (DMTF SMBIOS 3.6.0 7.5.9:
    // the wide fields carry the count when it does not fit in 8 bits, and
    // must otherwise agree with the 8-bit fields).  Apple cores are
    // single-threaded, so ThreadEnabled equals the enabled core count.
    //
    mProcessorInfoType4.CoreCount2        = (UINT16)TotalCoreCount;
    mProcessorInfoType4.EnabledCoreCount2 = (UINT16)TotalCoreCount;
    mProcessorInfoType4.ThreadCount2      = (UINT16)TotalCoreCount;
    mProcessorInfoType4.ThreadEnabled     = (UINT16)TotalCoreCount;
  }

  if ((SocProfile != NULL) && (SocProfile->L1IKb != 0)) {
    SetCacheSize(&mCacheInfoType7_L1IC, SocProfile->L1IKb);
    SetCacheSize(&mCacheInfoType7_L1DC, SocProfile->L1DKb);
    SetCacheSize(&mCacheInfoType7_L2C, SocProfile->L2Kb);
    SetCacheSize(&mCacheInfoType7_L3C, SocProfile->L3Kb);
  }

  DEBUG((DEBUG_INFO,
    "SmbiosInfoDxe: Type4 '%a' cores=%u (%uE+%uP) max=%u MHz boot=%u MHz\n",
    mProcessorVersionString, TotalCoreCount, ECoreCount, PCoreCount,
    mProcessorInfoType4.MaxSpeed, mProcessorInfoType4.CurrentSpeed));

  LogSmbiosData(
      (EFI_SMBIOS_TABLE_HEADER *)&mCacheInfoType7_L1DC, mCacheInfoType7_L1DC_Strings,
      &SmbiosHandle);
  mProcessorInfoType4.L1CacheHandle = (UINT16)SmbiosHandle;
  LogSmbiosData(
      (EFI_SMBIOS_TABLE_HEADER *)&mCacheInfoType7_L2C, mCacheInfoType7_L2C_Strings,
      &SmbiosHandle);
  mProcessorInfoType4.L2CacheHandle = (UINT16)SmbiosHandle;
  LogSmbiosData(
      (EFI_SMBIOS_TABLE_HEADER *)&mCacheInfoType7_L3C, mCacheInfoType7_L3CStrings,
      &SmbiosHandle);
  mProcessorInfoType4.L3CacheHandle = (UINT16)SmbiosHandle;

  LogSmbiosData(
      (EFI_SMBIOS_TABLE_HEADER *)&mProcessorInfoType4,
      mProcessorInfoType4Strings, NULL);
}

/***********************************************************************
        SMBIOS data update  TYPE7  Cache Information
************************************************************************/
VOID CacheInfoUpdateSmbiosType7(VOID)
{
  LogSmbiosData(
      (EFI_SMBIOS_TABLE_HEADER *)&mCacheInfoType7_L1IC, mCacheInfoType7_L1IC_Strings,
      NULL);
}

/***********************************************************************
        SMBIOS data update  TYPE16  Physical Memory Array Information
************************************************************************/
VOID PhyMemArrayInfoUpdateSmbiosType16(VOID)
{
  EFI_SMBIOS_HANDLE MemArraySmbiosHande;
  UINT64            InstalledKilobytes;

  //
  // Report the real installed capacity (memory is soldered, so the
  // maximum equals the installed amount).
  //
  InstalledKilobytes = GetInstalledMemoryBytes() >> 10;
  if ((InstalledKilobytes != 0) && (InstalledKilobytes < 0x80000000ULL)) {
    mPhyMemArrayInfoType16.MaximumCapacity         = (UINT32)InstalledKilobytes;
    mPhyMemArrayInfoType16.ExtendedMaximumCapacity = 0;
  }

  LogSmbiosData(
      (EFI_SMBIOS_TABLE_HEADER *)&mPhyMemArrayInfoType16,
      mPhyMemArrayInfoType16Strings, &MemArraySmbiosHande);

  //
  // Update the memory device and mapped-address array handles.
  //
  mMemDevInfoType17.MemoryArrayHandle = MemArraySmbiosHande;
  mMemArrMapInfoType19.MemoryArrayHandle = MemArraySmbiosHande;
}

/***********************************************************************
        SMBIOS data update  TYPE17  Memory Device Information
************************************************************************/
VOID MemDevInfoUpdateSmbiosType17(VOID)
{
  UINT64      InstalledBytes;
  UINT64      InstalledMegabytes;
  UINT32      ChipId;
  dt_node_t   *ChosenNode;
  dt_node_t   *MccNode;
  CHAR8       DramTypeStr[32];
  CHAR8       DramVendorStr[32];
  CONST CHAR8 *TypeLabel;
  UINT32      *ChannelsProp;
  UINTN       ChannelsLen;

  //
  // Windows' GetPhysicallyInstalledSystemMemory (Task Manager's headline
  // memory figure) sums SMBIOS Type 17 sizes; report the real installed
  // DRAM from boot-args mem_size_actual, not a placeholder.
  //
  InstalledBytes     = GetInstalledMemoryBytes();
  InstalledMegabytes = InstalledBytes >> 20;
  if (InstalledMegabytes != 0) {
    if (InstalledMegabytes < 0x7FFF) {
      mMemDevInfoType17.Size         = (UINT16)InstalledMegabytes;
      mMemDevInfoType17.ExtendedSize = 0;
    } else {
      mMemDevInfoType17.Size         = 0x7FFF;
      mMemDevInfoType17.ExtendedSize = (UINT32)InstalledMegabytes;
    }
    mMemDevInfoType17.VolatileSize = InstalledBytes;
  }

  TypeLabel = "LPDDR4X";
  ChipId    = GetAdtChipId();
  CONST APPLE_SOC_SMBIOS_PROFILE *SocProfile = FindAppleSocProfile(ChipId);
  if (SocProfile != NULL) {
    mMemDevInfoType17.MemoryType = SocProfile->MemoryType;
    mMemDevInfoType17.Speed      = SocProfile->MemorySpeedMt;
    TypeLabel                    = SocProfile->MemoryLabel;
  }

  // Lift live DRAM type and vendor from ADT /chosen when populated by iBoot.
  ChosenNode = dt_get("/chosen");
  if (ChosenNode != NULL) {
    if (CopyAdtString(ChosenNode, "dram-type", DramTypeStr, sizeof(DramTypeStr))) {
      if (AsciiStrnCmp(DramTypeStr, "LPDDR5", 6) == 0) {
        mMemDevInfoType17.MemoryType = MemoryTypeLpddr5;
      } else if (AsciiStrnCmp(DramTypeStr, "LPDDR4", 6) == 0) {
        mMemDevInfoType17.MemoryType = MemoryTypeLpddr4;
      }
      TypeLabel = DramTypeStr;
    }
    if (CopyAdtString(ChosenNode, "dram-vendor", DramVendorStr, sizeof(DramVendorStr))) {
      AsciiSPrint(mMemVendorString, sizeof(mMemVendorString), "%a", DramVendorStr);
    }
  }

  // Lift real bus width from /arm-io/mcc dcs_num_channels (16 bits per LPDDR4/5 channel).
  MccNode = dt_get("/arm-io/mcc");
  if (MccNode != NULL) {
    ChannelsLen  = 0;
    ChannelsProp = dt_node_prop(MccNode, "dcs_num_channels", &ChannelsLen);
    if ((ChannelsProp != NULL) && (ChannelsLen >= sizeof(UINT32)) && (*ChannelsProp > 0) && (*ChannelsProp <= 64)) {
      UINT16 BusWidth = (UINT16)(*ChannelsProp * 16);
      mMemDevInfoType17.DataWidth  = BusWidth;
      mMemDevInfoType17.TotalWidth = BusWidth;
    }
  }
  if ((mMemDevInfoType17.DataWidth == 0xFFFF) && (SocProfile != NULL) && (SocProfile->DefaultBusBits != 0)) {
    mMemDevInfoType17.DataWidth  = SocProfile->DefaultBusBits;
    mMemDevInfoType17.TotalWidth = SocProfile->DefaultBusBits;
  }

  mMemDevInfoType17.ConfiguredMemoryClockSpeed = mMemDevInfoType17.Speed;
  AsciiSPrint(
    mMemPartNumberString, sizeof(mMemPartNumberString),
    "%a-%u", TypeLabel, (UINT32)mMemDevInfoType17.Speed);

  DEBUG((DEBUG_INFO,
    "SmbiosInfoDxe: Type17 installed=%lu MB type=%u speed=%u width=%u vendor='%a' part='%a'\n",
    InstalledMegabytes, mMemDevInfoType17.MemoryType,
    mMemDevInfoType17.Speed, mMemDevInfoType17.DataWidth,
    mMemVendorString, mMemPartNumberString));

  LogSmbiosData(
      (EFI_SMBIOS_TABLE_HEADER *)&mMemDevInfoType17, mMemDevInfoType17Strings,
      NULL);
}

/***********************************************************************
        SMBIOS data update  TYPE19  Memory Array Map Information
************************************************************************/
VOID MemArrMapInfoUpdateSmbiosType19(VOID)
{
  UINT64 BaseBytes = PcdGet64(PcdSystemMemoryBase);
  UINT64 SizeBytes = GetInstalledMemoryBytes();
  UINT64 StartKb   = BaseBytes >> 10;
  UINT64 EndKb     = (BaseBytes + SizeBytes - 1) >> 10;

  mMemArrMapInfoType19.PartitionWidth = 1;
  if ((StartKb < 0xFFFFFFFFULL) && (EndKb < 0xFFFFFFFFULL)) {
    mMemArrMapInfoType19.StartingAddress         = (UINT32)StartKb;
    mMemArrMapInfoType19.EndingAddress           = (UINT32)EndKb;
    mMemArrMapInfoType19.ExtendedStartingAddress = 0;
    mMemArrMapInfoType19.ExtendedEndingAddress   = 0;
  } else {
    mMemArrMapInfoType19.StartingAddress         = 0xFFFFFFFF;
    mMemArrMapInfoType19.EndingAddress           = 0xFFFFFFFF;
    mMemArrMapInfoType19.ExtendedStartingAddress = BaseBytes;
    mMemArrMapInfoType19.ExtendedEndingAddress   = BaseBytes + SizeBytes - 1;
  }

  LogSmbiosData(
      (EFI_SMBIOS_TABLE_HEADER *)&mMemArrMapInfoType19,
      mMemArrMapInfoType19Strings, NULL);
}

/***********************************************************************
        Driver Entry
************************************************************************/
EFI_STATUS
EFIAPI
SmBiosTableDxeInitialize(
    IN EFI_HANDLE ImageHandle, IN EFI_SYSTEM_TABLE *SystemTable)
{
  EFI_STATUS Status;

  BIOSInfoUpdateSmbiosType0();
  SysInfoUpdateSmbiosType1();
  BoardInfoUpdateSmbiosType2();
  EnclosureInfoUpdateSmbiosType3();
  ProcessorInfoUpdateSmbiosType4(PcdGet32(PcdCoreCount));
  CacheInfoUpdateSmbiosType7();
  PhyMemArrayInfoUpdateSmbiosType16();
  MemDevInfoUpdateSmbiosType17();
  MemArrMapInfoUpdateSmbiosType19();

  return EFI_SUCCESS;
}