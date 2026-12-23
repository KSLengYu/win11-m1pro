/** @file
 * Copyright (c) 2023, amarioguy (AppleWOA authors).
 * 
 * Module Name:
 *  AcpiPlatformDxe.c
 * 
 * Abstract:
 *  ACPI platform driver. Installs ACPI tables for the platform (device specific and SoC general)
 *  Based off the sample driver in MdeModulePkg.
 * 
 * Environment:
 *  UEFI Driver Execution Environment (DXE)/UEFI boot services
 * 
 * License:
 *  Copyright (c) 2026 Aurora Silicon
 *  SPDX-License-Identifier: BSD-2-Clause-Patent OR MIT
 * 
**/

#include <PiDxe.h>

#include <Protocol/AcpiTable.h>
#include <Protocol/FirmwareVolume2.h>

#include <Library/BaseLib.h>
#include <Library/ArmHvcLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/AppleDTLib.h>
#include <Library/AmlLib/AmlLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/DxeServicesTableLib.h>
#include <Library/DebugLib.h>
#include <Library/HobLib.h>
#include <Library/PcdLib.h>
#include <Library/PrintLib.h>

#include <IndustryStandard/Acpi.h>
#include <IndustryStandard/Acpi63.h>
#include <IndustryStandard/WirelessHandoff.h>
#include <Drivers/NtasiMadtTrim.h>
#include <IndustryStandard/WirelessHandoff.h>
#include <IndustryStandard/GpuBackingPool.h>
#include <IndustryStandard/AuraN1Handoff.h>
#include <Library/IoLib.h>
#include <Drivers/AppleAnsHardware.h>
//
// Moved out of this directory on 2026-07-30 so AppleNANDStorageDxe can share
// the one copy instead of a second module growing its own PMGR resolution.
// AppleAnsPmgrDomain.h is the EDK2-side wrapper; it includes the
// dependency-free arithmetic header the host test compiles verbatim.
//
#include <Drivers/AppleAnsPmgrDomain.h>
#include <Drivers/NtasiMemoryMapDump.h>
#include "AuraG17GpuDevice.h"
#include "AuraJ813DisplayDevice.h"
#include "AuraJ516cGpuDevice.h"
#include "AuraJ313GpuDevice.h"
#include "AuraJ804GpuDevice.h"
#include "AuraGenericGpuDevice.h"
#include "AuraUsbAcpiPublisher.h"
#include "AuraPmpPublisher.h"
#include "AuraSecBootPublisher.h"
#include "AuraLps0Publisher.h"

#include <AuroraNv2Ctl.h>

STATIC
BOOLEAN
IsStaticGpuSsdt (
  IN CONST EFI_ACPI_DESCRIPTION_HEADER  *Hdr
  )
{
  if ((Hdr == NULL) ||
      (Hdr->Signature != EFI_ACPI_6_3_SECONDARY_SYSTEM_DESCRIPTION_TABLE_SIGNATURE))
  {
    return FALSE;
  }

  return (CompareMem (&Hdr->OemTableId, "AURA817F", 8) == 0) ||
         (CompareMem (&Hdr->OemTableId, "AURA817P", 8) == 0) ||
         (CompareMem (&Hdr->OemTableId, "AURA817G", 8) == 0) ||
         (CompareMem (&Hdr->OemTableId, "AURA815F", 8) == 0) ||
         (CompareMem (&Hdr->OemTableId, "AURA815G", 8) == 0) ||
         (CompareMem (&Hdr->OemTableId, "AURA603F", 8) == 0) ||
         (CompareMem (&Hdr->OemTableId, "AURA810F", 8) == 0) ||
         (CompareMem (&Hdr->OemTableId, "AURA6030", 8) == 0);
}

#define APPLE_ANS_ACPI_OEM_ID        "NTASP "

STATIC
VOID
AppleAcpiStripMadtGicMsiFrames (
  IN OUT EFI_ACPI_DESCRIPTION_HEADER  *Table,
  IN OUT UINTN                        *TableSize
  )
{
  UINT8   *Bytes;
  UINTN   ReadOff;
  UINTN   WriteOff;
  UINTN   OrigLen;
  UINT32  Removed = 0;

  if (Table == NULL || TableSize == NULL || *TableSize < sizeof (EFI_ACPI_6_3_MULTIPLE_APIC_DESCRIPTION_TABLE_HEADER)) {
    return;
  }

  Bytes    = (UINT8 *)Table;
  OrigLen  = *TableSize;
  ReadOff  = sizeof (EFI_ACPI_6_3_MULTIPLE_APIC_DESCRIPTION_TABLE_HEADER);
  WriteOff = ReadOff;

  while (ReadOff + 2 <= OrigLen) {
    UINT8  Type = Bytes[ReadOff];
    UINT8  Len  = Bytes[ReadOff + 1];
    if (Len < 2 || ReadOff + Len > OrigLen) {
      return;
    }
    if (Type == EFI_ACPI_6_3_GIC_MSI_FRAME) {
      Removed++;
    } else {
      if (WriteOff != ReadOff) {
        CopyMem (Bytes + WriteOff, Bytes + ReadOff, Len);
      }
      WriteOff += Len;
    }
    ReadOff += Len;
  }

  if (Removed > 0) {
    Table->Length = (UINT32)WriteOff;
    *TableSize    = WriteOff;
    DEBUG ((
      DEBUG_ERROR,
      "AcpiPlatformEntryPoint: bare-metal EL1 -> stripped %u GICv2m MADT subtable(s) (len %u -> %u)\n",
      Removed,
      (UINT32)OrigLen,
      (UINT32)WriteOff
      ));
  }
}

STATIC
BOOLEAN
AuroraNv2IsArmed (
  VOID
  )
{
  ARM_HVC_ARGS  Call;

  ZeroMem (&Call, sizeof (Call));
  Call.Arg0 = AURORA_NV2_CTL_MAGIC;
  Call.Arg1 = AURORA_NV2_CTL_OP_QUERY;
  ArmCallHvc (&Call);
  return (Call.Arg0 == AURORA_NV2_CTL_ACK) &&
         ((Call.Arg1 & AURORA_NV2_CTL_CAP_ARMED) != 0ULL);
}
#include "AcpiPlatformInternal.h"

//
// ACPI 6.4 s6.2.5 device-properties UUID, daffd814-6eba-4d8c-8a91-bc9bbf4aa301.
//
CONST EFI_GUID  gAppleAnsDsdPropertiesGuid = {
  0xdaffd814, 0x6eba, 0x4d8c,
  { 0x8a, 0x91, 0xbc, 0x9b, 0xbf, 0x4a, 0xa3, 0x01 }
};

EFI_STATUS
AppleAnsAddMemoryResource (
  IN AML_OBJECT_NODE_HANDLE  CrsNode,
  IN UINT64                  Base,
  IN UINT64                  Length
  )
{
  if ((Length == 0) || (Base > MAX_UINT64 - (Length - 1))) {
    return EFI_INVALID_PARAMETER;
  }

  return AmlCodeGenRdQWordMemory (
           TRUE,                       // ResourceConsumer
           TRUE,                       // PosDecode
           TRUE,                       // MinFixed
           TRUE,                       // MaxFixed
           AmlMemoryNonCacheable,
           TRUE,                       // ReadWrite
           0,
           Base,
           Base + Length - 1,
           0,
           Length,
           0,
           NULL,
           AmlAddressRangeMemory,
           TRUE,
           CrsNode,
           NULL
           );
}


/**
  Locate the first Firmware Volume instance that contains the given ACPI table
  storage file GUID.

  @param  TableStorageFileGuid  GUID of the FFS file holding ACPI tables
  @param  Instance              Return pointer to the matching FV protocol

  @return EFI_SUCCESS           The matching FV instance was located.
  @return EFI_NOT_FOUND         No FV contained the requested storage file.
  @return EFI_OUT_OF_RESOURCES  Not enough resources to enumerate FVs.

**/
STATIC
EFI_STATUS
LocateFvInstanceWithTables (
  IN  CONST EFI_GUID                 *TableStorageFileGuid,
  OUT EFI_FIRMWARE_VOLUME2_PROTOCOL  **Instance
  )
{
  EFI_STATUS                     Status;
  EFI_HANDLE                     *HandleBuffer;
  UINTN                          NumberOfHandles;
  EFI_FV_FILETYPE                FileType;
  UINT32                         FvStatus;
  EFI_FV_FILE_ATTRIBUTES         Attributes;
  UINTN                          Size;
  UINTN                          Index;
  EFI_FIRMWARE_VOLUME2_PROTOCOL  *FvInstance;

  FvStatus = 0;

  Status = gBS->LocateHandleBuffer (
                  ByProtocol,
                  &gEfiFirmwareVolume2ProtocolGuid,
                  NULL,
                  &NumberOfHandles,
                  &HandleBuffer
                  );
  if (EFI_ERROR (Status)) {
    return Status;
  }

  for (Index = 0; Index < NumberOfHandles; Index++) {
    Status = gBS->HandleProtocol (
                    HandleBuffer[Index],
                    &gEfiFirmwareVolume2ProtocolGuid,
                    (VOID **)&FvInstance
                    );
    ASSERT_EFI_ERROR (Status);

    Status = FvInstance->ReadFile (
                           FvInstance,
                           TableStorageFileGuid,
                           NULL,
                           &Size,
                           &FileType,
                           &Attributes,
                           &FvStatus
                           );
    if (Status == EFI_SUCCESS) {
      *Instance = FvInstance;
      break;
    }
  }

  gBS->FreePool (HandleBuffer);

  return Status;
}

/**
  This function calculates and updates an UINT8 checksum.

  @param  Buffer          Pointer to buffer to checksum
  @param  Size            Number of bytes to checksum

**/
VOID
AppleAcpiPlatformChecksum (
  IN UINT8  *Buffer,
  IN UINTN  Size
  )
{
  UINTN  ChecksumOffset;

  ChecksumOffset = OFFSET_OF (EFI_ACPI_DESCRIPTION_HEADER, Checksum);

  //
  // Set checksum to 0 first
  //
  Buffer[ChecksumOffset] = 0;

  //
  // Update checksum value
  //
  Buffer[ChecksumOffset] = CalculateCheckSum8 (Buffer, Size);
}

//
// -------------------------------------------------------------------------
// MADT trimming
// -------------------------------------------------------------------------
//
// The SoC packages' MADT is sized to the die; a binned machine has fewer cores
// than that. Publishing a GICC for a core that is not there makes Windows issue
// PSCI CPU_ON for it and answer the failure with SYSTEM_RESET.
//
// The arithmetic and the table surgery live in Include/Drivers/NtasiMadtTrim.h
// so they can be tested without an ADT (Tests/test_madt_adt_trim.c). All that
// is left here is the ADT lookup itself.
//

//
// PcdCoreCount is the die's core count and therefore an upper bound on the ADT
// index. Scanning a little past it costs nothing and absorbs a machine whose
// ADT numbers its cores less densely than we assume.
//
#define APPLE_ADT_CPU_SCAN_LIMIT(CoreCount)  ((CoreCount) + 8)

/**
  Whether the live ADT lists this core.

  @param[in] Id       The core, as decomposed from a GICC's MPIDR.
  @param[in] Context  Unused.

  @retval NTASI_MADT_TRUE   The ADT has a /cpus/cpuN node naming this core.
  @retval NTASI_MADT_FALSE  It does not.
**/
STATIC
NTASI_MADT_BOOL
AppleAcpiAdtHasCpu (
  IN NTASI_MADT_CPU_ID  Id,
  IN VOID               *Context
  )
{
  UINTN  Index;

  (VOID)Context;

  for (Index = 0; Index < APPLE_ADT_CPU_SCAN_LIMIT (PcdGet32 (PcdCoreCount)); Index++) {
    CHAR8      NodeName[24];
    dt_node_t  *Node;
    UINTN      PropSize;
    UINT32     *Reg;

    AsciiSPrint (NodeName, ARRAY_SIZE (NodeName), "/cpus/cpu%d", Index);
    Node = dt_get (NodeName);
    if (Node == NULL) {
      //
      // A hole is ordinary: m1n1's run_guest.py deletes /cpus/cpuN outright for
      // every core not passed to -C, so a single-core hypervisor boot leaves
      // only cpu0. Keep scanning rather than stopping at the first gap.
      //
      continue;
    }

    Reg = (UINT32 *)dt_node_prop (Node, "reg", &PropSize);
    if ((Reg == NULL) || (PropSize < sizeof (UINT32))) {
      continue;
    }

    if (NtasiMadtCpuIdEquals (NtasiMadtCpuIdFromAdtReg (*Reg), Id)) {
      return NTASI_MADT_TRUE;
    }
  }

  return NTASI_MADT_FALSE;
}

/**
  Cut the MADT down to the cores this unit actually has.

  Does nothing when the ADT is unavailable, on the principle that a table sized
  to the die is a better failure than an empty one.

  @param[in,out] Table      The MADT.
  @param[in,out] TableSize  Its length; updated on return.
**/
STATIC
VOID
AppleAcpiTrimMadtToAdt (
  IN OUT EFI_ACPI_DESCRIPTION_HEADER  *Table,
  IN OUT UINTN                        *TableSize
  )
{
  NTASI_MADT_TRIM_RESULT  Result;
  NTASI_MADT_U64          Size = (NTASI_MADT_U64)*TableSize;

  if (dt_get ("/cpus") == NULL) {
    DEBUG ((DEBUG_WARN, "%a: no /cpus in the ADT; publishing the die-sized MADT\n",
            __FUNCTION__));
    return;
  }

  Result = NtasiMadtTrim ((NTASI_MADT_U8 *)Table, &Size, AppleAcpiAdtHasCpu, NULL);

  if (!Result.Rewritten) {
    if (Result.Dropped != 0) {
      DEBUG ((DEBUG_ERROR, "%a: %d CPU(s) absent from the ADT but none matched; "
              "keeping the die-sized MADT\n", __FUNCTION__, Result.Dropped));
    }

    return;
  }

  *TableSize = (UINTN)Size;
  DEBUG ((DEBUG_ERROR, "%a: MADT trimmed to %d CPU(s), %d absent from the ADT\n",
          __FUNCTION__, Result.Kept, Result.Dropped));
}

STATIC
BOOLEAN
AppleAcpiBuildLiveCpuUidMask (
  IN  EFI_FIRMWARE_VOLUME2_PROTOCOL  *FwVol,
  OUT UINT64                         *UidMaskOut
  )
{
  UINTN                           ScanIdx;
  EFI_STATUS                      Status;
  EFI_ACPI_COMMON_HEADER          *ScanTable;
  UINTN                           Size;
  UINT32                          FvStatus;
  UINT64                          Mask;

  *UidMaskOut = 0ULL;
  if ((FwVol == NULL) || (dt_get ("/cpus") == NULL)) {
    return FALSE;
  }

  for (ScanIdx = 0; ; ScanIdx++) {
    ScanTable = NULL;
    Size      = 0;
    FvStatus  = 0;
    Status    = FwVol->ReadSection (
                         FwVol,
                         (EFI_GUID *)PcdGetPtr (PcdSocAcpiTableStorageFile),
                         EFI_SECTION_RAW,
                         ScanIdx,
                         (VOID **)&ScanTable,
                         &Size,
                         &FvStatus
                         );
    if (EFI_ERROR (Status)) {
      break;
    }

    if ((Size >= sizeof (EFI_ACPI_6_3_MULTIPLE_APIC_DESCRIPTION_TABLE_HEADER)) &&
        (((EFI_ACPI_DESCRIPTION_HEADER *)ScanTable)->Signature ==
         EFI_ACPI_6_3_MULTIPLE_APIC_DESCRIPTION_TABLE_SIGNATURE))
    {
      UINT8   *Bytes   = (UINT8 *)ScanTable;
      UINTN   TableLen = ((EFI_ACPI_DESCRIPTION_HEADER *)ScanTable)->Length;
      UINTN   Off      = NTASI_MADT_HEADER_SIZE;

      if (TableLen > Size) {
        TableLen = Size;
      }

      Mask = 0ULL;
      while (Off + 2u <= TableLen) {
        UINT8  Type = Bytes[Off];
        UINT8  Len  = Bytes[Off + 1u];

        if ((Len < 2u) || (Off + Len > TableLen)) {
          break;
        }
        if ((Type == NTASI_MADT_TYPE_GICC) &&
            (Len >= NTASI_MADT_GICC_MPIDR_OFFSET + 8u))
        {
          UINT32  Uid;
          UINT64  Mpidr;

          CopyMem (&Uid, Bytes + Off + NTASI_MADT_GICC_UID_OFFSET, sizeof (Uid));
          Mpidr = NtasiMadtGiccMpidr (Bytes + Off);
          if ((Uid < 64u) &&
              (AppleAcpiAdtHasCpu (NtasiMadtCpuIdFromMpidr (Mpidr), NULL) == NTASI_MADT_TRUE))
          {
            Mask |= (1ULL << Uid);
          }
        }
        Off += Len;
      }

      gBS->FreePool (ScanTable);
      if (Mask != 0ULL) {
        *UidMaskOut = Mask;
        return TRUE;
      }
      return FALSE;
    }

    gBS->FreePool (ScanTable);
  }

  return FALSE;
}

STATIC
VOID
AppleAcpiPatchCpuSsdtMask (
  IN OUT EFI_ACPI_COMMON_HEADER  **Table,
  IN OUT UINTN                   *TableSize,
  IN     UINT64                  LiveCpuUidMask
  )
{
  EFI_ACPI_DESCRIPTION_HEADER  *Header  = (EFI_ACPI_DESCRIPTION_HEADER *)*Table;
  EFI_ACPI_DESCRIPTION_HEADER  *Updated = NULL;
  AML_ROOT_NODE_HANDLE         Root     = NULL;
  AML_NODE_HANDLE              MaskNode = NULL;
  EFI_STATUS                   Status;

  if ((Header == NULL) ||
      (Header->Signature != SIGNATURE_32 ('S', 'S', 'D', 'T')))
  {
    return;
  }

  Status = AmlParseDefinitionBlock (Header, &Root);
  if (EFI_ERROR (Status)) {
    return;
  }

  Status = AmlFindNode (Root, "\\_SB.DIE0.CMAS", &MaskNode);
  if (EFI_ERROR (Status) || (MaskNode == NULL)) {
    goto Done;
  }

  Status = AmlNameOpUpdateInteger ((AML_OBJECT_NODE_HANDLE)MaskNode, LiveCpuUidMask);
  if (EFI_ERROR (Status)) {
    goto Done;
  }

  Status = AmlSerializeDefinitionBlock (Root, &Updated);
  if (!EFI_ERROR (Status) && (Updated != NULL)) {
    gBS->FreePool (*Table);
    *Table     = (EFI_ACPI_COMMON_HEADER *)Updated;
    *TableSize = Updated->Length;
    Updated    = NULL;
    DEBUG ((
      DEBUG_ERROR,
      "%a: CPU SSDT CMAS patched to 0x%Lx\n",
      __FUNCTION__,
      LiveCpuUidMask
      ));
  }

Done:
  if (Updated != NULL) {
    gBS->FreePool (Updated);
  }
  if (Root != NULL) {
    AmlDeleteTree (Root);
  }
}

STATIC
BOOLEAN
AppleAcpiPpttRemapOffset (
  IN  CONST UINT32  *OldOffs,
  IN  CONST UINT32  *NewOffs,
  IN  UINTN         KeptCount,
  IN  UINT32        OldOffset,
  OUT UINT32        *NewOffset
  )
{
  UINTN  Idx;

  if (OldOffset == 0u) {
    *NewOffset = 0u;
    return TRUE;
  }

  for (Idx = 0; Idx < KeptCount; Idx++) {
    if (OldOffs[Idx] == OldOffset) {
      *NewOffset = NewOffs[Idx];
      return TRUE;
    }
  }

  return FALSE;
}

STATIC
VOID
AppleAcpiTrimPpttToUidMask (
  IN OUT EFI_ACPI_DESCRIPTION_HEADER  *Table,
  IN OUT UINTN                        *TableSize,
  IN     UINT64                       LiveCpuUidMask
  )
{
  UINT8   *Bytes;
  UINTN   OrigLen;
  UINTN   ReadOff;
  UINTN   WriteOff;
  UINTN   FinalLen;
  UINT32  OldOffs[128];
  UINT32  NewOffs[128];
  UINTN   KeptCount;
  UINT32  Dropped;
  UINTN   Idx;

  if ((Table == NULL) || (TableSize == NULL) ||
      (*TableSize < sizeof (EFI_ACPI_DESCRIPTION_HEADER)))
  {
    return;
  }

  Bytes     = (UINT8 *)Table;
  OrigLen   = *TableSize;
  ReadOff   = sizeof (EFI_ACPI_DESCRIPTION_HEADER);
  WriteOff  = ReadOff;
  KeptCount = 0;
  Dropped   = 0;

  while (ReadOff + sizeof (EFI_ACPI_6_3_PPTT_STRUCTURE_HEADER) <= OrigLen) {
    EFI_ACPI_6_3_PPTT_STRUCTURE_HEADER  *Hdr =
      (EFI_ACPI_6_3_PPTT_STRUCTURE_HEADER *)(Bytes + ReadOff);
    BOOLEAN  Drop = FALSE;

    if ((Hdr->Length < sizeof (EFI_ACPI_6_3_PPTT_STRUCTURE_HEADER)) ||
        (ReadOff + Hdr->Length > OrigLen))
    {
      return;
    }

    if ((Hdr->Type == EFI_ACPI_6_3_PPTT_TYPE_PROCESSOR) &&
        (Hdr->Length >= sizeof (EFI_ACPI_6_3_PPTT_STRUCTURE_PROCESSOR)))
    {
      EFI_ACPI_6_3_PPTT_STRUCTURE_PROCESSOR  Proc;

      CopyMem (&Proc, Bytes + ReadOff, sizeof (Proc));
      if ((Proc.Flags.NodeIsALeaf == EFI_ACPI_6_3_PPTT_NODE_IS_LEAF) &&
          (Proc.Flags.AcpiProcessorIdValid == EFI_ACPI_6_3_PPTT_PROCESSOR_ID_VALID) &&
          (Proc.AcpiProcessorId < 64u) &&
          ((LiveCpuUidMask & (1ULL << Proc.AcpiProcessorId)) == 0ULL))
      {
        Drop = TRUE;
      }
    }

    if (Drop) {
      Dropped++;
    } else {
      if (KeptCount >= ARRAY_SIZE (OldOffs)) {
        return;
      }
      OldOffs[KeptCount] = (UINT32)ReadOff;
      NewOffs[KeptCount] = (UINT32)WriteOff;
      KeptCount++;
      WriteOff += Hdr->Length;
    }

    ReadOff += Hdr->Length;
  }

  if (Dropped == 0u) {
    return;
  }

  FinalLen = WriteOff;

  // Validate all internal PPTT offset references before mutating the table so
  // any unresolvable offset aborts the trim cleanly without corrupting PPTT.
  for (Idx = 0; Idx < KeptCount; Idx++) {
    UINTN   Off  = OldOffs[Idx];
    UINT8   Type = Bytes[Off];
    UINT8   Len  = Bytes[Off + 1u];
    UINT32  Mapped;

    if (Type == EFI_ACPI_6_3_PPTT_TYPE_PROCESSOR) {
      EFI_ACPI_6_3_PPTT_STRUCTURE_PROCESSOR  Proc;
      UINT32                                 ResIdx;

      if (Len < sizeof (Proc)) {
        return;
      }
      CopyMem (&Proc, Bytes + Off, sizeof (Proc));
      if (Proc.NumberOfPrivateResources > (UINT32)((Len - sizeof (Proc)) / sizeof (UINT32))) {
        return;
      }
      if (!AppleAcpiPpttRemapOffset (OldOffs, NewOffs, KeptCount, Proc.Parent, &Mapped)) {
        return;
      }
      for (ResIdx = 0; ResIdx < Proc.NumberOfPrivateResources; ResIdx++) {
        UINT32  ResOff;
        CopyMem (&ResOff, Bytes + Off + sizeof (Proc) + (UINTN)ResIdx * sizeof (UINT32), sizeof (ResOff));
        if (!AppleAcpiPpttRemapOffset (OldOffs, NewOffs, KeptCount, ResOff, &Mapped)) {
          return;
        }
      }
    } else if (Type == EFI_ACPI_6_3_PPTT_TYPE_CACHE) {
      EFI_ACPI_6_3_PPTT_STRUCTURE_CACHE  Cache;

      if (Len < sizeof (Cache)) {
        return;
      }
      CopyMem (&Cache, Bytes + Off, sizeof (Cache));
      if (!AppleAcpiPpttRemapOffset (OldOffs, NewOffs, KeptCount, Cache.NextLevelOfCache, &Mapped)) {
        return;
      }
    }
  }

  for (Idx = 0; Idx < KeptCount; Idx++) {
    UINT8  Type;
    UINT8  Len;

    ReadOff  = OldOffs[Idx];
    WriteOff = NewOffs[Idx];
    Type     = Bytes[ReadOff];
    Len      = Bytes[ReadOff + 1u];

    if (WriteOff != ReadOff) {
      CopyMem (Bytes + WriteOff, Bytes + ReadOff, Len);
    }

    if (Type == EFI_ACPI_6_3_PPTT_TYPE_PROCESSOR) {
      EFI_ACPI_6_3_PPTT_STRUCTURE_PROCESSOR  Proc;
      UINT32                                 ResIdx;

      CopyMem (&Proc, Bytes + WriteOff, sizeof (Proc));
      if (Proc.Parent != 0u) {
        UINT32  NewParent;
        AppleAcpiPpttRemapOffset (OldOffs, NewOffs, KeptCount, Proc.Parent, &NewParent);
        Proc.Parent = NewParent;
        CopyMem (Bytes + WriteOff, &Proc, sizeof (Proc));
      }
      for (ResIdx = 0; ResIdx < Proc.NumberOfPrivateResources; ResIdx++) {
        UINTN   ResByteOff = WriteOff + sizeof (Proc) + (UINTN)ResIdx * sizeof (UINT32);
        UINT32  ResOff;
        UINT32  NewResOff;

        CopyMem (&ResOff, Bytes + ResByteOff, sizeof (ResOff));
        if (ResOff != 0u) {
          AppleAcpiPpttRemapOffset (OldOffs, NewOffs, KeptCount, ResOff, &NewResOff);
          CopyMem (Bytes + ResByteOff, &NewResOff, sizeof (NewResOff));
        }
      }
    } else if (Type == EFI_ACPI_6_3_PPTT_TYPE_CACHE) {
      EFI_ACPI_6_3_PPTT_STRUCTURE_CACHE  Cache;

      CopyMem (&Cache, Bytes + WriteOff, sizeof (Cache));
      if (Cache.NextLevelOfCache != 0u) {
        UINT32  NewNext;
        AppleAcpiPpttRemapOffset (
          OldOffs,
          NewOffs,
          KeptCount,
          Cache.NextLevelOfCache,
          &NewNext
          );
        Cache.NextLevelOfCache = NewNext;
        CopyMem (Bytes + WriteOff, &Cache, sizeof (Cache));
      }
    }
  }

  Table->Length = (UINT32)FinalLen;
  *TableSize    = FinalLen;
  DEBUG ((
    DEBUG_ERROR,
    "%a: PPTT trimmed %u absent leaf core(s) (len %u -> %u)\n",
    __FUNCTION__,
    Dropped,
    (UINT32)OrigLen,
    (UINT32)FinalLen
    ));
}

// EFI_STATUS AcpiPlatformInstallMadtTable(VOID) {
//   //
//   // We need to install an MADT - we can use the same table regardless of
//   // whether we're using a vGIC or not.
//   //
  
//   return EFI_UNSUPPORTED;
// }

//
// Modern Standby (S0 low-power idle) on aura's Windows boot.  aura publishes
// /chosen/aura,windows-s0ix-v1 = 1 only when its boot config asks for it
// (winsleep=1), and /chosen/aura,windows-psci-suspend-v1 = 1 when it
// implements PSCI CPU_SUSPEND, which the board's _LPI states (and so
// Windows' idle path under Modern Standby) depend on.  With both, set
// LOW_POWER_S0_IDLE_CAPABLE in whichever FADT is being installed; otherwise
// explicitly clear it so family or board FADTs that ship with the bit pre-set
// never advertise Modern Standby on non-sleep boots.  Callers run this before
// the table is checksummed.
//
STATIC
BOOLEAN
AppleAuraChosenFlag (
  IN dt_node_t    *Chosen,
  IN CONST CHAR8  *Name
  )
{
  CONST VOID  *Property;
  UINTN       Length = 0;
  UINT32      Value;

  // dt_prop, not dt_get_prop: an absent marker is the normal default and
  // must not print a missing-property warning.
  Property = (Chosen != NULL) ? dt_prop (Chosen, Name, &Length) : NULL;
  if ((Property == NULL) || (Length != sizeof (Value))) {
    return FALSE;
  }

  CopyMem (&Value, Property, sizeof (Value));
  return (BOOLEAN)(Value == 1);
}

STATIC
VOID
AppleApplyS0ixPolicy (
  IN OUT EFI_ACPI_DESCRIPTION_HEADER  *Header
  )
{
  EFI_ACPI_6_3_FIXED_ACPI_DESCRIPTION_TABLE  *Fadt;
  dt_node_t                                  *Chosen;
  BOOLEAN                                    S0ixRequested;
  BOOLEAN                                    PsciSuspend;
  BOOLEAN                                    WasSet;

  if (Header->Signature != EFI_ACPI_1_0_FIXED_ACPI_DESCRIPTION_TABLE_SIGNATURE) {
    return;
  }

  if (Header->Length < OFFSET_OF (EFI_ACPI_6_3_FIXED_ACPI_DESCRIPTION_TABLE, Flags) + sizeof (UINT32)) {
    DEBUG ((DEBUG_ERROR, "Aura S0ix: FADT too short (%u); flags untouched\n", Header->Length));
    return;
  }

  Fadt          = (EFI_ACPI_6_3_FIXED_ACPI_DESCRIPTION_TABLE *)Header;
  Chosen        = dt_get ("/chosen");
  S0ixRequested = AppleAuraChosenFlag (Chosen, "aura,windows-s0ix-v1");
  PsciSuspend   = AppleAuraChosenFlag (Chosen, "aura,windows-psci-suspend-v1");

  if (S0ixRequested && PsciSuspend) {
    Fadt->Flags |= EFI_ACPI_6_3_LOW_POWER_S0_IDLE_CAPABLE;
    DEBUG ((DEBUG_INIT | DEBUG_INFO, "Aura S0ix: FADT LOW_POWER_S0_IDLE_CAPABLE set (flags 0x%08x)\n", Fadt->Flags));
    return;
  }

  WasSet       = (BOOLEAN)((Fadt->Flags & EFI_ACPI_6_3_LOW_POWER_S0_IDLE_CAPABLE) != 0);
  Fadt->Flags &= ~EFI_ACPI_6_3_LOW_POWER_S0_IDLE_CAPABLE;
  if (S0ixRequested) {
    DEBUG ((DEBUG_WARN, "Aura S0ix: requested without PSCI CPU_SUSPEND; FADT LOW_POWER_S0_IDLE_CAPABLE cleared (flags 0x%08x)\n", Fadt->Flags));
  } else if (WasSet) {
    DEBUG ((DEBUG_INIT | DEBUG_INFO, "Aura S0ix: FADT LOW_POWER_S0_IDLE_CAPABLE cleared (flags 0x%08x)\n", Fadt->Flags));
  }
}

STATIC
EFI_STATUS
AppleApplyUsbDisabledPolicy (
  IN OUT EFI_ACPI_COMMON_HEADER  **Table
  )
{
  EFI_ACPI_DESCRIPTION_HEADER  *Header = (EFI_ACPI_DESCRIPTION_HEADER *)*Table;
  EFI_ACPI_DESCRIPTION_HEADER  *Updated = NULL;
  AML_ROOT_NODE_HANDLE          Root = NULL;
  AML_NODE_HANDLE               Policy = NULL;
  CONST VOID                   *Property;
  UINTN                        Length;
  UINT32                        Disabled;
  EFI_STATUS                    Status;

  // Board packages whose DSDT defines \_SB.AUSD opt in via PcdAppleUsbDisabledAcpiPolicy.
  if (!FixedPcdGetBool (PcdAppleUsbDisabledAcpiPolicy) ||
      (Header->Signature != SIGNATURE_32 ('D', 'S', 'D', 'T')))
  {
    return EFI_SUCCESS;
  }

  Property = dt_get_prop ("/chosen", "aura,windows-usb-disabled", &Length);
  if (Property != NULL) {
    if (Length != sizeof (Disabled)) {
      return EFI_COMPROMISED_DATA;
    }
    CopyMem (&Disabled, Property, sizeof (Disabled));
    if (Disabled != 1) {
      return EFI_COMPROMISED_DATA;
    }
  } else {
    Disabled = 0;
  }

  Status = AmlParseDefinitionBlock (Header, &Root);
  if (EFI_ERROR (Status)) {
    goto Done;
  }
  Status = AmlFindNode (Root, "\\_SB.AUSD", &Policy);
  if (EFI_ERROR (Status) || (Policy == NULL)) {
    Status = EFI_COMPROMISED_DATA;
    goto Done;
  }
  Status = AmlNameOpUpdateInteger ((AML_OBJECT_NODE_HANDLE)Policy, Disabled ? 1 : 0);
  if (EFI_ERROR (Status)) {
    goto Done;
  }
  {
    AML_NODE_HANDLE  X0Node = NULL;
    AML_NODE_HANDLE  X1Node = NULL;
    AML_NODE_HANDLE  X2Node = NULL;
    AML_NODE_HANDLE  X3Node = NULL;
    UINT64           X0En   = (!Disabled && (dt_get ("usb-drd0") != NULL)) ? 1 : 0;
    UINT64           X1En   = (!Disabled && (dt_get ("usb-drd1") != NULL)) ? 1 : 0;
    UINT64           X2En   = (!Disabled && (dt_get ("usb-drd2") != NULL)) ? 1 : 0;
    UINT64           X3En   = (!Disabled && (dt_get ("usb-drd3") != NULL)) ? 1 : 0;

    if (!EFI_ERROR (AmlFindNode (Root, "\\_SB.X0EN", &X0Node)) && (X0Node != NULL)) {
      Status = AmlNameOpUpdateInteger ((AML_OBJECT_NODE_HANDLE)X0Node, X0En);
      if (EFI_ERROR (Status)) {
        goto Done;
      }
    }
    if (!EFI_ERROR (AmlFindNode (Root, "\\_SB.X1EN", &X1Node)) && (X1Node != NULL)) {
      Status = AmlNameOpUpdateInteger ((AML_OBJECT_NODE_HANDLE)X1Node, X1En);
      if (EFI_ERROR (Status)) {
        goto Done;
      }
    }
    if (!EFI_ERROR (AmlFindNode (Root, "\\_SB.X2EN", &X2Node)) && (X2Node != NULL)) {
      Status = AmlNameOpUpdateInteger ((AML_OBJECT_NODE_HANDLE)X2Node, X2En);
      if (EFI_ERROR (Status)) {
        goto Done;
      }
    }
    if (!EFI_ERROR (AmlFindNode (Root, "\\_SB.X3EN", &X3Node)) && (X3Node != NULL)) {
      Status = AmlNameOpUpdateInteger ((AML_OBJECT_NODE_HANDLE)X3Node, X3En);
      if (EFI_ERROR (Status)) {
        goto Done;
      }
    }
    Status = AmlSerializeDefinitionBlock (Root, &Updated);
    if (!EFI_ERROR (Status)) {
      gBS->FreePool (*Table);
      *Table  = (EFI_ACPI_COMMON_HEADER *)Updated;
      Updated = NULL;
      DEBUG ((
        DEBUG_INIT | DEBUG_INFO,
        "Aura USB: policy applied (AUSD=%u X0EN=%llu X1EN=%llu X2EN=%llu X3EN=%llu)\n",
        Disabled, X0En, X1En, X2En, X3En
        ));
    }
  }

Done:
  if (Updated != NULL) {
    gBS->FreePool (Updated);
  }
  if (Root != NULL) {
    AmlDeleteTree (Root);
  }
  return Status;
}

// The manual-DVFS owner SSDT is absent unless Aura explicitly transfers
// ownership. Legacy and malformed markers never enable it.
STATIC
BOOLEAN
AppleCpuFreqTableAdmitted (
  IN CONST EFI_ACPI_DESCRIPTION_HEADER  *Table,
  IN UINTN                              Size
  )
{
  CONST VOID  *Property;
  UINTN       Length;
  UINT32       Value;

  if (Size < sizeof (*Table)) {
    return FALSE;
  }
  if ((Table->Signature != SIGNATURE_32 ('S', 'S', 'D', 'T')) ||
      !FixedPcdGetBool (PcdAppleCpuFreqAcpiPolicy) ||
      (CompareMem ((CONST CHAR8 *)&Table->OemTableId + 4, "CPUF", 4) != 0))
  {
    return TRUE;
  }
  Property = dt_get_prop ("/chosen", "aura,windows-cpufreq-v1", &Length);
  if ((Property == NULL) || (Length != sizeof (Value))) {
    return FALSE;
  }
  CopyMem (&Value, Property, sizeof (Value));
  if (Value != 1) {
    return FALSE;
  }
  Property = dt_get_prop ("/chosen", "chip-id", &Length);
  if ((Property == NULL) || (Length != sizeof (Value))) {
    return FALSE;
  }
  CopyMem (&Value, Property, sizeof (Value));
  if (Value != FixedPcdGet32 (PcdAppleSocIdentifier)) {
    return FALSE;
  }
  DEBUG ((DEBUG_INIT | DEBUG_INFO, "Aura CPU frequency: SoC 0x%x manual ownership; publishing AURA8142\n", Value));
  return TRUE;
}

//
// TRUE when PEI published the wireless DART reservation HOB. It does so only
// after authenticating the NWH2 v2 descriptor, which Aura writes once it has
// powered apcie and armed its DART: the root complex behind PCI0 is up.
//
STATIC
BOOLEAN
ApplePcieHandoffPresent (
  VOID
  )
{
  STATIC CONST EFI_GUID                      HobGuid = NTASI_WIRELESS_DART_RESERVATION_HOB_GUID;
  VOID                                       *GuidHob;
  CONST NTASI_WIRELESS_DART_RESERVATION_HOB  *Reservation;

  GuidHob = GetFirstGuidHob (&HobGuid);
  if (GuidHob == NULL) {
    return FALSE;
  }
  Reservation = GET_GUID_HOB_DATA (GuidHob);
  return (GET_GUID_HOB_DATA_SIZE (GuidHob) >= sizeof (*Reservation)) &&
         (Reservation->Signature == NTASI_WIRELESS_DART_RESERVATION_HOB_SIGNATURE) &&
         (Reservation->Version == NTASI_WIRELESS_DART_RESERVATION_HOB_VERSION) &&
         (Reservation->StructureSize == sizeof (*Reservation));
}

//
// Boards that opt in via PcdApplePcieHandoffAcpiPolicy define \_SB.PCEN and
// gate PCI0's _STA on it. Set it from ApplePcieHandoffPresent().
//
STATIC
EFI_STATUS
AppleApplyPcieHandoffPolicy (
  IN OUT EFI_ACPI_COMMON_HEADER  **Table
  )
{
  EFI_ACPI_DESCRIPTION_HEADER  *Header  = (EFI_ACPI_DESCRIPTION_HEADER *)*Table;
  EFI_ACPI_DESCRIPTION_HEADER  *Updated = NULL;
  AML_ROOT_NODE_HANDLE         Root     = NULL;
  AML_NODE_HANDLE              Enable   = NULL;
  BOOLEAN                      Present;
  EFI_STATUS                   Status;

  if (!FixedPcdGetBool (PcdApplePcieHandoffAcpiPolicy) ||
      (Header->Signature != SIGNATURE_32 ('D', 'S', 'D', 'T')))
  {
    return EFI_SUCCESS;
  }

  Present = ApplePcieHandoffPresent ();
  Status  = AmlParseDefinitionBlock (Header, &Root);
  if (EFI_ERROR (Status)) {
    goto Done;
  }
  Status = AmlFindNode (Root, "\\_SB.PCEN", &Enable);
  if (EFI_ERROR (Status) || (Enable == NULL)) {
    Status = EFI_COMPROMISED_DATA;
    goto Done;
  }
  Status = AmlNameOpUpdateInteger ((AML_OBJECT_NODE_HANDLE)Enable, Present ? 1 : 0);
  if (EFI_ERROR (Status)) {
    goto Done;
  }
  Status = AmlSerializeDefinitionBlock (Root, &Updated);
  if (!EFI_ERROR (Status)) {
    gBS->FreePool (*Table);
    *Table  = (EFI_ACPI_COMMON_HEADER *)Updated;
    Updated = NULL;
    DEBUG ((
      DEBUG_INIT | DEBUG_INFO,
      "Aura PCIe: %a (PCEN=%u)\n",
      Present ? "handoff present; PCI0 published" : "no handoff from Aura this boot; PCI0 hidden",
      Present ? 1U : 0U
      ));
  }

Done:
  if (Updated != NULL) {
    gBS->FreePool (Updated);
  }
  if (Root != NULL) {
    AmlDeleteTree (Root);
  }
  return Status;
}

STATIC
BOOLEAN
AppleMcfgTableAdmitted (
  IN CONST EFI_ACPI_DESCRIPTION_HEADER  *Table,
  IN UINTN                              Size
  )
{
  if (Size < sizeof (*Table)) {
    return FALSE;
  }
  if ((Table->Signature != SIGNATURE_32 ('M', 'C', 'F', 'G')) ||
      !FixedPcdGetBool (PcdApplePcieHandoffAcpiPolicy))
  {
    return TRUE;
  }
  if (!ApplePcieHandoffPresent ()) {
    DEBUG ((DEBUG_INIT | DEBUG_INFO, "Aura PCIe: no handoff from Aura this boot; MCFG withheld\n"));
    return FALSE;
  }
  return TRUE;
}

STATIC
BOOLEAN
AppleMtpTableAdmitted (
  IN CONST EFI_ACPI_DESCRIPTION_HEADER  *Table,
  IN UINTN                              Size
  )
{
  CONST VOID  *Property;
  UINTN       Length;
  UINT32       Disabled;

  if (Size < sizeof (*Table)) {
    return FALSE;
  }
  if ((Table->Signature != SIGNATURE_32 ('S', 'S', 'D', 'T')) ||
      !FixedPcdGetBool (PcdAppleMtpAcpiPolicy) ||
      (CompareMem ((CONST CHAR8 *)&Table->OemTableId + 4, "MTP\0", 4) != 0))
  {
    return TRUE;
  }

  Property = dt_get_prop ("/chosen", "aura,windows-mtp-disabled", &Length);
  if (Property == NULL) {
    // Legacy m1n1 provides the established handoff without an Aura marker.
    return TRUE;
  }
  if (Length != sizeof (Disabled)) {
    DEBUG ((DEBUG_ERROR, "Aura MTP: malformed handoff policy; MTP0 withheld\n"));
    return FALSE;
  }
  CopyMem (&Disabled, Property, sizeof (Disabled));
  if (Disabled != 0) {
    DEBUG ((DEBUG_INIT | DEBUG_INFO, "Aura MTP: handoff unavailable (%u); MTP0 withheld\n", Disabled));
    return FALSE;
  }
  DEBUG ((DEBUG_INIT | DEBUG_INFO, "Aura MTP: prepared handoff; publishing MTP0\n"));
  return TRUE;
}

STATIC
BOOLEAN
AppleN1TableAdmitted (
  IN CONST EFI_ACPI_DESCRIPTION_HEADER  *Table,
  IN UINTN                              Size
  )
{
  CONST VOID             *Record;
  CONST VOID             *Property;
  UINTN                  Length;
  UINT32                  Chip;
  UINT32                  Board;
  struct aura_n1_reader   Reader = { NULL, AuraN1Read32 };
  int                     Result;

  if ((Size < sizeof (*Table)) ||
      (CompareMem (&Table->OemTableId, AURA_N1_ACPI_TABLE_ID, 8) != 0))
  {
    return TRUE;
  }

  if (!FixedPcdGetBool (PcdAppleN1BusHandoff)) {
    DEBUG ((DEBUG_INIT | DEBUG_INFO, "Aura N1: profile disabled; AURA8130 withheld\n"));
    return FALSE;
  }

  // Property lookup and byte validation happen before the first MMIO read.
  // Absence of the record never authorizes probing a powered-down controller.
  Record = dt_get_prop ("/chosen", AURA_N1_HANDOFF_PROPERTY, &Length);
  if ((Record == NULL) || (Length != AURA_N1_HANDOFF_BYTES)) {
    DEBUG ((DEBUG_ERROR, "Aura N1: no valid-sized handoff; AURA8130 withheld\n"));
    return FALSE;
  }

  Property = dt_get_prop ("/chosen", "chip-id", &Length);
  if ((Property == NULL) || (Length != sizeof (Chip))) {
    return FALSE;
  }
  CopyMem (&Chip, Property, sizeof (Chip));
  Property = dt_get_prop ("/chosen", "board-id", &Length);
  if ((Property == NULL) || (Length != sizeof (Board))) {
    return FALSE;
  }
  CopyMem (&Board, Property, sizeof (Board));

  Result = aura_n1_validate (Record, AURA_N1_HANDOFF_BYTES, Chip, Board, &Reader);
  if (Result != 0) {
    DEBUG ((DEBUG_ERROR, "Aura N1: handoff/readback rejected (%d); AURA8130 withheld\n", Result));
    return FALSE;
  }

  DEBUG ((DEBUG_INIT | DEBUG_INFO, "Aura N1: cold ROM and clean SID0 verified; publishing AURA8130\n"));
  return TRUE;
}

#define J804_MEDIA_CAPS_CALL  0x4A384D4544434150ULL /* "J8MEDCAP" */
#define J804_MEDIA_CAPS_ACK   0x4A384D45444F4BULL   /* "J8MEDOK\0" */
#define J804_MEDIA_CAP_AUDIO  (1ULL << 0)
#define J804_MEDIA_CAP_ISP    (1ULL << 1)
#define J804_MEDIA_CAP_MESA   (1ULL << 2)
#define J804_MEDIA_CAP_ANE    (1ULL << 4)

STATIC
BOOLEAN
AppleJ804MediaTableAdmitted (
  IN CONST EFI_ACPI_DESCRIPTION_HEADER  *Table,
  IN UINTN                              Size
  )
{
  UINT64        RequiredCap = 0;
  ARM_HVC_ARGS  Call;

  if ((Size < sizeof (*Table)) ||
      (Table->Signature != SIGNATURE_32 ('S', 'S', 'D', 'T')))
  {
    return TRUE;
  }

  if (CompareMem (&Table->OemTableId, "J804AUD0", 8) == 0) {
    RequiredCap = J804_MEDIA_CAP_AUDIO;
  } else if (CompareMem (&Table->OemTableId, "J804ISP0", 8) == 0) {
    RequiredCap = J804_MEDIA_CAP_ISP;
  } else if (CompareMem (&Table->OemTableId, "J804MES0", 8) == 0) {
    RequiredCap = J804_MEDIA_CAP_MESA;
  } else if (CompareMem (&Table->OemTableId, "J804ANE0", 8) == 0) {
    RequiredCap = J804_MEDIA_CAP_ANE;
  } else {
    return TRUE;
  }

  ZeroMem (&Call, sizeof (Call));
  Call.Arg0 = J804_MEDIA_CAPS_CALL;
  ArmCallHvc (&Call);
  if ((Call.Arg0 != J804_MEDIA_CAPS_ACK) || ((Call.Arg1 & RequiredCap) == 0ULL)) {
    DEBUG ((
      DEBUG_INIT | DEBUG_INFO,
      "Aura J804 media: cap 0x%lx not armed by EL2; withholding %.8a\n",
      RequiredCap,
      (CONST CHAR8 *)&Table->OemTableId
      ));
    return FALSE;
  }

  return TRUE;
}
/**
  Entrypoint of Acpi Platform driver.

  @param  ImageHandle
  @param  SystemTable

  @return EFI_SUCCESS
  @return EFI_LOAD_ERROR
  @return EFI_OUT_OF_RESOURCES

**/
EFI_STATUS
EFIAPI
AcpiPlatformEntryPoint (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  EFI_STATUS                     Status;
  EFI_ACPI_TABLE_PROTOCOL        *AcpiTable;
  EFI_FIRMWARE_VOLUME2_PROTOCOL  *FwVol;
  EFI_FIRMWARE_VOLUME2_PROTOCOL  *FwVol2;
  INTN                           Instance;
  EFI_ACPI_COMMON_HEADER         *CurrentTable;
  UINTN                          TableHandle;
  UINT32                         FvStatus;
  UINTN                          TableSize;
  UINTN                          Size;
  UINT32                         Signature;
  BOOLEAN                        BoardFadtInstalled;
  BOOLEAN                        StaticGpuTableInstalled;
  BOOLEAN                        Nv2Armed;

  Instance                = 0;
  CurrentTable            = NULL;
  TableHandle             = 0;
  BoardFadtInstalled      = FALSE;
  StaticGpuTableInstalled = FALSE;
  Nv2Armed                = FALSE;

  DEBUG((DEBUG_ERROR, "%a: AcpiPlatform driver started\n", __FUNCTION__));

  //
  // Find the AcpiTable protocol
  //
  DEBUG((DEBUG_ERROR, "%a: Locating ACPI table protocol\n", __FUNCTION__));
  Status = gBS->LocateProtocol (&gEfiAcpiTableProtocolGuid, NULL, (VOID **)&AcpiTable);
  if (EFI_ERROR (Status)) {
    DEBUG((DEBUG_ERROR, "%a: Failed to locate ACPI protocol, status %r (error code %llx)\n", __FUNCTION__, Status, Status));
    ASSERT(FALSE);
    return EFI_ABORTED;
  }

  //
  // Locate the firmware volume protocol
  //
  DEBUG((DEBUG_ERROR, "%a: Locating device specific ACPI tables\n", __FUNCTION__));
  Status = LocateFvInstanceWithTables ((EFI_GUID *)PcdGetPtr (PcdDeviceAcpiTableStorageFile), &FwVol);
  if (EFI_ERROR (Status)) {
    DEBUG((DEBUG_ERROR, "%a: Failed to locate device specific tables, status %r (error code %llx)\n", __FUNCTION__, Status, Status));
    ASSERT(FALSE);
    return EFI_ABORTED;
  }

  //
  // Read tables from the storage file.
  //
  Nv2Armed = AuroraNv2IsArmed ();
  while (Status == EFI_SUCCESS) {
    Status = FwVol->ReadSection (
                      FwVol,
                      (EFI_GUID *)PcdGetPtr (PcdDeviceAcpiTableStorageFile),
                      EFI_SECTION_RAW,
                      Instance,
                      (VOID **)&CurrentTable,
                      &Size,
                      &FvStatus
                      );
    if (!EFI_ERROR (Status)) {
      //
      // Under FEAT_NV2 Virtual EL2, Hyper-V (hvaa64.exe) owns the MADT GICv3
      // controller and Aura emulates GICD/GICR/CPUIF. Suppress board-FV CSRT
      // (e.g. J514sBoardPkg/AcpiTables/CSRT.aslc) just like SoC-FV CSRT so
      // Windows does not bind HalExtAppleInterruptController against AIC3.
      //
      if (Nv2Armed &&
          (((EFI_ACPI_DESCRIPTION_HEADER *)CurrentTable)->Signature ==
           SIGNATURE_32 ('C', 'S', 'R', 'T')))
      {
        DEBUG ((DEBUG_ERROR, "%a: FEAT_NV2 armed -> skipping device CSRT (Hyper-V uses MADT GICv3)\n", __FUNCTION__));
        gBS->FreePool (CurrentTable);
        Instance++;
        CurrentTable = NULL;
        continue;
      }

      //
      // Add the table
      //
      TableHandle = 0;

      TableSize = ((EFI_ACPI_DESCRIPTION_HEADER *)CurrentTable)->Length;
      ASSERT (Size >= TableSize);
      Signature = ((EFI_ACPI_DESCRIPTION_HEADER *)CurrentTable)->Signature;

      // A withheld table is released and skipped like any other: the next
      // ReadSection must allocate afresh (CurrentTable == NULL) and read the
      // next instance.  Without both it re-read this instance into the freed
      // buffer and freed it again (boot 145, DxeCore Pool.c assert).
      if (!AppleCpuFreqTableAdmitted ((EFI_ACPI_DESCRIPTION_HEADER *)CurrentTable, Size)) {
        gBS->FreePool (CurrentTable);
        CurrentTable = NULL;
        Instance++;
        continue;
      }
      if (!AppleN1TableAdmitted ((EFI_ACPI_DESCRIPTION_HEADER *)CurrentTable, Size) ||
          !AppleMtpTableAdmitted ((EFI_ACPI_DESCRIPTION_HEADER *)CurrentTable, Size) ||
          !AppleJ804MediaTableAdmitted ((EFI_ACPI_DESCRIPTION_HEADER *)CurrentTable, Size) ||
          !AppleMcfgTableAdmitted ((EFI_ACPI_DESCRIPTION_HEADER *)CurrentTable, Size) ||
          !AppleG17GpuTableAdmitted ((EFI_ACPI_DESCRIPTION_HEADER *)CurrentTable, Size) ||
          !AppleJ813DisplayTableAdmitted ((EFI_ACPI_DESCRIPTION_HEADER *)CurrentTable, Size) ||
          !AppleJ516cGpuTableAdmitted ((EFI_ACPI_DESCRIPTION_HEADER *)CurrentTable, Size) ||
          !AppleJ313GpuTableAdmitted ((EFI_ACPI_DESCRIPTION_HEADER *)CurrentTable, Size) ||
          !AppleJ804GpuTableAdmitted ((EFI_ACPI_DESCRIPTION_HEADER *)CurrentTable, Size))
      {
        gBS->FreePool (CurrentTable);
        CurrentTable = NULL;
        Instance++;
        continue;
      }
      Status = AppleApplyUsbDisabledPolicy (&CurrentTable);
      if (EFI_ERROR (Status)) {
        DEBUG ((DEBUG_ERROR, "Aura USB: policy rejected; DSDT publication aborted: %r\n", Status));
        gBS->FreePool (CurrentTable);
        return EFI_ABORTED;
      }
      Status = AppleApplyPcieHandoffPolicy (&CurrentTable);
      if (EFI_ERROR (Status)) {
        DEBUG ((DEBUG_ERROR, "Aura PCIe: policy rejected; DSDT publication aborted: %r\n", Status));
        gBS->FreePool (CurrentTable);
        return EFI_ABORTED;
      }
      TableSize = ((EFI_ACPI_DESCRIPTION_HEADER *)CurrentTable)->Length;
      AppleApplyS0ixPolicy ((EFI_ACPI_DESCRIPTION_HEADER *)CurrentTable);

      //
      // Checksum ACPI table
      //
      AppleAcpiPlatformChecksum ((UINT8 *)CurrentTable, TableSize);

      if (IsStaticGpuSsdt ((CONST EFI_ACPI_DESCRIPTION_HEADER *)CurrentTable)) {
        StaticGpuTableInstalled = TRUE;
      }

      //
      // Install ACPI table
      //
      Status = AcpiTable->InstallAcpiTable (
                            AcpiTable,
                            CurrentTable,
                            TableSize,
                            &TableHandle
                            );

      //
      // Free memory allocated by ReadSection
      //
      gBS->FreePool (CurrentTable);

      if (EFI_ERROR (Status)) {
        return EFI_ABORTED;
      }

      //
      // A board that carries its own FADT keeps it: the device-family loop
      // below skips the family FADT when this is set.
      //
      if (Signature == EFI_ACPI_1_0_FIXED_ACPI_DESCRIPTION_TABLE_SIGNATURE) {
        BoardFadtInstalled = TRUE;
      }

      //
      // Increment the instance
      //
      Instance++;
      CurrentTable = NULL;
    }
  }

  Instance     = 0;
  CurrentTable = NULL;
  TableHandle  = 0;
  //
  // Locate the firmware volume protocol
  //
  DEBUG((DEBUG_ERROR, "%a: Locating SoC specific ACPI tables\n", __FUNCTION__));
  Status = LocateFvInstanceWithTables ((EFI_GUID *)PcdGetPtr (PcdSocAcpiTableStorageFile), &FwVol2);
  if (EFI_ERROR (Status)) {
    DEBUG((DEBUG_ERROR, "%a: Failed to locate SoC specific tables, status %r (error code %llx)\n", __FUNCTION__, Status, Status));
    ASSERT(FALSE);
    return EFI_ABORTED;
  }

  //
  // Read tables from the storage file.
  //
  Nv2Armed = AuroraNv2IsArmed ();
  {
    UINT64   LiveCpuUidMask = 0ULL;
    BOOLEAN  HasLiveCpuMask = AppleAcpiBuildLiveCpuUidMask (FwVol2, &LiveCpuUidMask);

  while (Status == EFI_SUCCESS) {
    Status = FwVol2->ReadSection (
                      FwVol2,
                      (EFI_GUID *)PcdGetPtr (PcdSocAcpiTableStorageFile),
                      EFI_SECTION_RAW,
                      Instance,
                      (VOID **)&CurrentTable,
                      &Size,
                      &FvStatus
                      );
    if (!EFI_ERROR (Status)) {
      //
      // Under FEAT_NV2 Virtual EL2, Hyper-V (hvaa64.exe) owns the MADT GICv3
      // controller and Aura emulates GICD/GICR/CPUIF. Suppress CSRT so Windows
      // does not bind HalExtAppleInterruptController (AicHal) against AIC3.
      // Bare-metal EL1 boots (Nv2Armed == FALSE) keep CSRT unchanged.
      //
      if (Nv2Armed &&
          (((EFI_ACPI_DESCRIPTION_HEADER *)CurrentTable)->Signature ==
           SIGNATURE_32 ('C', 'S', 'R', 'T')))
      {
        DEBUG ((DEBUG_ERROR, "%a: FEAT_NV2 armed -> skipping CSRT (Hyper-V uses MADT GICv3)\n", __FUNCTION__));
        gBS->FreePool (CurrentTable);
        Instance++;
        CurrentTable = NULL;
        continue;
      }

      //
      // Add the table
      //
      TableHandle = 0;

      TableSize = ((EFI_ACPI_DESCRIPTION_HEADER *)CurrentTable)->Length;
      ASSERT (Size >= TableSize);

      //
      // The SoC packages' MADT is sized to the die. Cut it down to the cores
      // this unit actually has before anything reads it -- see
      // AppleAcpiTrimMadtToAdt. This must happen before the checksum, which is
      // computed over the final length.
      //
      if (((EFI_ACPI_DESCRIPTION_HEADER *)CurrentTable)->Signature ==
          EFI_ACPI_6_3_MULTIPLE_APIC_DESCRIPTION_TABLE_SIGNATURE)
      {
        AppleAcpiTrimMadtToAdt ((EFI_ACPI_DESCRIPTION_HEADER *)CurrentTable, &TableSize);
        if (!Nv2Armed) {
          AppleAcpiStripMadtGicMsiFrames ((EFI_ACPI_DESCRIPTION_HEADER *)CurrentTable, &TableSize);
        }
      } else if (HasLiveCpuMask &&
                 (((EFI_ACPI_DESCRIPTION_HEADER *)CurrentTable)->Signature ==
                  SIGNATURE_32 ('S', 'S', 'D', 'T')))
      {
        AppleAcpiPatchCpuSsdtMask (&CurrentTable, &TableSize, LiveCpuUidMask);
      } else if (HasLiveCpuMask &&
                 (((EFI_ACPI_DESCRIPTION_HEADER *)CurrentTable)->Signature ==
                  EFI_ACPI_6_3_PROCESSOR_PROPERTIES_TOPOLOGY_TABLE_STRUCTURE_SIGNATURE))
      {
        AppleAcpiTrimPpttToUidMask (
          (EFI_ACPI_DESCRIPTION_HEADER *)CurrentTable,
          &TableSize,
          LiveCpuUidMask
          );
      }

      AppleApplyS0ixPolicy ((EFI_ACPI_DESCRIPTION_HEADER *)CurrentTable);

      //
      // Checksum ACPI table
      //
      AppleAcpiPlatformChecksum ((UINT8 *)CurrentTable, TableSize);

      if (IsStaticGpuSsdt ((CONST EFI_ACPI_DESCRIPTION_HEADER *)CurrentTable)) {
        StaticGpuTableInstalled = TRUE;
      }

      //
      // Install ACPI table
      //
      Status = AcpiTable->InstallAcpiTable (
                            AcpiTable,
                            CurrentTable,
                            TableSize,
                            &TableHandle
                            );

      //
      // Free memory allocated by ReadSection
      //
      gBS->FreePool (CurrentTable);

      if (EFI_ERROR (Status)) {
        return EFI_ABORTED;
      }

      //
      // Increment the instance
      //
      Instance++;
      CurrentTable = NULL;
    }
  }
  }


  //
  // Locate the firmware volume protocol
  //
  DEBUG((DEBUG_ERROR, "%a: Locating generic ACPI tables\n", __FUNCTION__));
  Status = LocateFvInstanceWithTables ((EFI_GUID *)PcdGetPtr (PcdGenericAcpiTableStorageFile), &FwVol2);
  if (EFI_ERROR (Status)) {
    DEBUG((DEBUG_ERROR, "%a: Failed to locate generic tables, status %r (error code %llx)\n", __FUNCTION__, Status, Status));
    ASSERT(FALSE);
    return EFI_ABORTED;
  }

  //
  // Read tables from the storage file.
  //
  while (Status == EFI_SUCCESS) {
    Status = FwVol2->ReadSection (
                      FwVol2,
                      (EFI_GUID *)PcdGetPtr (PcdGenericAcpiTableStorageFile),
                      EFI_SECTION_RAW,
                      Instance,
                      (VOID **)&CurrentTable,
                      &Size,
                      &FvStatus
                      );
    if (!EFI_ERROR (Status)) {
      //
      // Add the table
      //
      TableHandle = 0;

      TableSize = ((EFI_ACPI_DESCRIPTION_HEADER *)CurrentTable)->Length;
      ASSERT (Size >= TableSize);

      AppleApplyS0ixPolicy ((EFI_ACPI_DESCRIPTION_HEADER *)CurrentTable);

      //
      // Checksum ACPI table
      //
      AppleAcpiPlatformChecksum ((UINT8 *)CurrentTable, TableSize);

      if (IsStaticGpuSsdt ((CONST EFI_ACPI_DESCRIPTION_HEADER *)CurrentTable)) {
        StaticGpuTableInstalled = TRUE;
      }

      //
      // Install ACPI table
      //
      Status = AcpiTable->InstallAcpiTable (
                            AcpiTable,
                            CurrentTable,
                            TableSize,
                            &TableHandle
                            );

      //
      // Free memory allocated by ReadSection
      //
      gBS->FreePool (CurrentTable);

      if (EFI_ERROR (Status)) {
        return EFI_ABORTED;
      }

      //
      // Increment the instance
      //
      Instance++;
      CurrentTable = NULL;
    }
  }

  //
  // Locate the firmware volume protocol
  //
  DEBUG((DEBUG_ERROR, "%a: Locating device family ACPI tables\n", __FUNCTION__));
  Status = LocateFvInstanceWithTables ((EFI_GUID *)PcdGetPtr (PcdDeviceFamilyAcpiTableStorageFile), &FwVol2);
  if (EFI_ERROR (Status)) {
    DEBUG((DEBUG_ERROR, "%a: Failed to locate device family tables, status %r (error code %llx)\n", __FUNCTION__, Status, Status));
    ASSERT(FALSE);
    return EFI_ABORTED;
  }

  //
  // Each storage file's RAW sections are numbered from 0. Without this reset
  // the family loop starts at the SoC file's table count and never reads the
  // family FADT.
  //
  Instance     = 0;
  CurrentTable = NULL;
  TableHandle  = 0;

  //
  // Read tables from the storage file.
  //
  while (Status == EFI_SUCCESS) {
    Status = FwVol2->ReadSection (
                      FwVol2,
                      (EFI_GUID *)PcdGetPtr (PcdDeviceFamilyAcpiTableStorageFile),
                      EFI_SECTION_RAW,
                      Instance,
                      (VOID **)&CurrentTable,
                      &Size,
                      &FvStatus
                      );
    if (!EFI_ERROR (Status)) {
      //
      // A board FADT installed by the device-specific loop wins over the
      // family FADT. Installing both would make AcpiTableDxe refuse the second
      // with EFI_ACCESS_DENIED, and this loop would then return EFI_ABORTED
      // before the storage table.
      //
      if (BoardFadtInstalled &&
          (((EFI_ACPI_DESCRIPTION_HEADER *)CurrentTable)->Signature ==
           EFI_ACPI_1_0_FIXED_ACPI_DESCRIPTION_TABLE_SIGNATURE))
      {
        DEBUG ((DEBUG_INFO, "%a: board FADT installed; skipping the device-family FADT\n", __FUNCTION__));
        gBS->FreePool (CurrentTable);
        CurrentTable = NULL;
        Instance++;
        continue;
      }

      //
      // Add the table
      //
      TableHandle = 0;

      TableSize = ((EFI_ACPI_DESCRIPTION_HEADER *)CurrentTable)->Length;
      ASSERT (Size >= TableSize);

      AppleApplyS0ixPolicy ((EFI_ACPI_DESCRIPTION_HEADER *)CurrentTable);

      //
      // Checksum ACPI table
      //
      AppleAcpiPlatformChecksum ((UINT8 *)CurrentTable, TableSize);

      if (IsStaticGpuSsdt ((CONST EFI_ACPI_DESCRIPTION_HEADER *)CurrentTable)) {
        StaticGpuTableInstalled = TRUE;
      }

      //
      // Install ACPI table
      //
      Status = AcpiTable->InstallAcpiTable (
                            AcpiTable,
                            CurrentTable,
                            TableSize,
                            &TableHandle
                            );

      //
      // Free memory allocated by ReadSection
      //
      gBS->FreePool (CurrentTable);

      if (EFI_ERROR (Status)) {
        return EFI_ABORTED;
      }

      //
      // Increment the instance
      //
      Instance++;
      CurrentTable = NULL;
    }
  }

  //
  // Dynamically generate and install the MADT table.
  // We have to do this because we will only know the number of cores
  // (which is needed to allocate for redistributors correctly) at runtime.
  //

  // Temporarily disabled - using a static MADT for now

  // Status = AcpiPlatformInstallMadtTable();

#if NTASI_ENABLE_DISPLAY_ACPI_PUBLICATION && (NTASI_GPU_ACPI_HID != 24)
  // NTAS0070 must be generated from the live boot framebuffer. dxgkrnl marks
  // a POST display PDO only when one translated memory resource contains the
  // boot framebuffer interval; a static ASL table cannot satisfy that rule.
  Status = NtasiInstallDisplayTable (AcpiTable);
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "AppleDisplay ACPI: SSDT installation failed: %r\n", Status));
    return EFI_ABORTED;
  }
#endif

  // Publish ANS after the static namespace has been installed.  Failure is
  // fatal when the ADT contains ANS: silently omitting the boot controller
  // would make the Windows storage driver impossible to bind.
  Status = AcpiPlatformInstallAppleAnsTable (AcpiTable);
  if (EFI_ERROR (Status) && (Status != EFI_NOT_FOUND)) {
    DEBUG ((DEBUG_ERROR, "AppleANS ACPI: SSDT installation failed: %r\n", Status));
    return EFI_ABORTED;
  }

#if NTASI_GPU_RESOURCE_PROFILE
  NtasiPublishGpuIfEnabled (AcpiTable);
  StaticGpuTableInstalled = TRUE;
#endif

  // Fallback live-ADT unified GPU + Display SSDT (AURAAGX0) for boards that do
  // not ship a board-specific GPU SSDT. Non-fatal and opt-in via Aura marker.
  if (!StaticGpuTableInstalled) {
    EFI_STATUS  GenGpuStatus = AuraInstallGenericGpuTable (AcpiTable);
    if (EFI_ERROR (GenGpuStatus) && (GenGpuStatus != EFI_NOT_FOUND)) {
      DEBUG ((DEBUG_ERROR, "Aura Generic GPU ACPI: SSDT installation failed: %r\n", GenGpuStatus));
    }
  }

#if NTASI_ENABLE_WIRELESS_DART_HANDOFF
  //
  // Publish DRT0 so AppleDart/AppleBcmWifi can adopt the SID-1 page-table
  // reservation m1n1 built and PEI authenticated. EFI_NOT_FOUND (no
  // reservation published this boot -- PEI withheld it) is expected and not
  // fatal: wireless then simply behaves as if the build had this feature
  // off. Any other failure is logged but still non-fatal -- consistent
  // with "never let a firmware bug here take down a boot that would
  // otherwise reach Windows" for everything after the mandatory ANS table.
  //
  Status = NtasiInstallWirelessDartTable (AcpiTable);
  if (EFI_ERROR (Status) && (Status != EFI_NOT_FOUND)) {
    DEBUG ((DEBUG_ERROR, "WirelessDART ACPI: SSDT installation failed: %r\n", Status));
  }

#endif

#if NTASI_ENABLE_MCA_PUBLICATION || NTASI_ENABLE_AOP_PUBLICATION || NTASI_ENABLE_ISP_PUBLICATION
  //
  // Publish whichever of MCA0/AOPA/ISP0 this build selected.  The three are
  // independent flags, so this call site must be guarded by the SAME condition
  // as the definition above -- a narrower guard here would leave the function
  // defined and uncalled, and a wider one would call an undefined function.
  //
  // Non-fatal by construction: NtasiInstallMediaTables() logs and continues,
  // consistent with "never let a firmware bug here take down a boot that would
  // otherwise reach Windows" for everything after the mandatory ANS table.  The
  // matching CSRT ALI2 entries for MCA0's published GSIVs come from CSRT.aslc,
  // gated on NTASI_ENABLE_MCA_PUBLICATION alone -- AOPA and ISP0 publish AIC
  // 631 and 569, both below the carrier's 1019 limit, so they are identity
  // mapped and touch no CSRT byte.
  //
  NtasiInstallMediaTables (AcpiTable);
#endif

//
  // Publish BAT0 (NTAS0053), the devnode AppleSmcBattery.sys binds to.
  // Non-fatal by construction, like DRT0, the GPU and the media tables: a
  // machine that reaches Windows without a battery icon is strictly better
  // than one that does not reach Windows.  This publication allocates no GSIV
  // and claims no memory window, so unlike the media tables it cannot take a
  // resource away from a devnode that boots -- see the block comment on
  // NtasiInstallBatteryTable for why the SMC windows stay with SMCG.
  //
  // Unconditional: every build publishes BAT0. The publication is empty-_CRS
  // and read-only, so it cannot take a resource from a devnode that boots or
  // touch power hardware; see the block comment on NtasiInstallBatteryTable.
  //
  Status = NtasiInstallBatteryTable (AcpiTable);
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "AppleBattery ACPI: SSDT installation failed: %r\n", Status));
  }

  // Publish board-configured USB-C (TYPC) and USB4 devices with live ADT
  // tunables when guest USB-C ports are active. Non-fatal.
  EFI_STATUS  UsbAcpiStatus = AuraInstallUsbTables (AcpiTable);
  if (EFI_ERROR (UsbAcpiStatus) && (UsbAcpiStatus != EFI_NOT_FOUND)) {
    DEBUG ((DEBUG_ERROR, "Aura USB-C/USB4 ACPI: SSDT installation failed: %r\n", UsbAcpiStatus));
  }

  // Publish universal Apple M-Series PMP (\_SB.PMP0, _HID "AURAPMP0") +
  // CRC32-verified 'PMPH' live-ADT handoff blob when /arm-io/pmp* is present.
  // Non-fatal by construction (empty _CRS, no IRQ, no shared-window conflict).
  EFI_STATUS  PmpAcpiStatus = AuraInstallPmpTable (AcpiTable);
  if (EFI_ERROR (PmpAcpiStatus) && (PmpAcpiStatus != EFI_NOT_FOUND)) {
    DEBUG ((DEBUG_ERROR, "Aura PMP ACPI: SSDT installation failed: %r\n", PmpAcpiStatus));
  }

  // Publish Aurora Windows Secure Boot & SEP Attestation (\_SB.SEC0, _HID "AURASEC0")
  // + CRC32-verified 'SEC1' reserved handoff blob when /chosen/aura,windows-secboot-v1
  // is present. Non-fatal by construction (empty _CRS, no IRQ).
  EFI_STATUS  SecBootAcpiStatus = AuraInstallSecBootTable (AcpiTable);
  if (EFI_ERROR (SecBootAcpiStatus) && (SecBootAcpiStatus != EFI_NOT_FOUND)) {
    DEBUG ((DEBUG_ERROR, "Aura SecBoot ACPI: SSDT installation failed: %r\n", SecBootAcpiStatus));
  }

  // Publish universal Modern Standby LPS0 (\_SB.LPS0, _HID PNP0D80) SSDT only
  // when both /chosen/aura,windows-s0ix-v1 == 1 and
  // /chosen/aura,windows-psci-suspend-v1 == 1. Non-fatal by construction.
  EFI_STATUS  Lps0AcpiStatus = AuraInstallLps0Table (AcpiTable);
  if (EFI_ERROR (Lps0AcpiStatus) && (Lps0AcpiStatus != EFI_NOT_FOUND)) {
    DEBUG ((DEBUG_ERROR, "Aura LPS0 ACPI: SSDT installation failed: %r\n", Lps0AcpiStatus));
  }

  //
  // Dump every non-conventional memory region, in EVERY build.
  //
  // Added 2026-07-30 for the BUGCODE_USB3_DRIVER 0x144 investigation. XHC1 was
  // captured halted on USBSTS.HSE (Host System Error -- the host bus rejected
  // its DMA) with DWC3 buserr_valid=1, and the failure correlated with
  // firmware builds. Firmware's most plausible route to another master's DMA
  // fault is the memory map it hands the OS, so every build now states
  // exactly what it asked the OS to treat specially. AcpiPlatformDxe is the
  // right home because it is in EVERY build -- including baseline (which
  // boots) and wireless (which does not, and carries no ANS driver at all) --
  // so the maps can be diffed directly against each other.
  //
  // Purely observational. The ans builds dump again from
  // AppleNANDStorageDxe after its own reserved buffers exist.
  //
  NtasiDumpReservedMemoryMap ("AcpiPlatform");

  // Keep resident when AuraUsb4PolicyProtocol was installed so BDS/AuroraBios
  // can synchronize Thunderbolt IOMMU / Resizable BAR policy before OS boot.
  if (!EFI_ERROR (UsbAcpiStatus)) {
    return EFI_SUCCESS;
  }

  return EFI_REQUEST_UNLOAD_IMAGE;
}
