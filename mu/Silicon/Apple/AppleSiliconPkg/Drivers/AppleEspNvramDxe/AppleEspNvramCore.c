/** @file
  Portable dual-slot CRC32-verified UEFI NVRAM serialization and validation
  core implementation.

  Copyright (c) 2026 Aurora Silicon
  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include "AppleEspNvramCore.h"

//
// Raw little-endian EFI_GUID byte representations for variables that must
// never be persisted across boots:
//   - gEfiMemoryTypeInformationGuid: {4c19049f, 4137, 4dd3, {9c,10,8b,97,a8,3f,fd,fa}}
//   - gMuVarPolicyDxePhaseGuid:      {ecf590c6, f8f9, 4387, {84,22,48,6e,3c,cd,8b,20}}
//   - gMuVarPolicyWriteOnceStateVarGuid: {6a85a0b9, 3c08, 4585, {ac,1f,8e,d2,21,cf,05,9f}}
//
static const uint8_t  kMemoryTypeInfoGuid[16] = {
  0x9f, 0x04, 0x19, 0x4c, 0x37, 0x41, 0xd3, 0x4d,
  0x9c, 0x10, 0x8b, 0x97, 0xa8, 0x3f, 0xfd, 0xfa
};

static const uint8_t  kMuVarPolicyDxePhaseGuid[16] = {
  0xc6, 0x90, 0xf5, 0xec, 0xf9, 0xf8, 0x87, 0x43,
  0x84, 0x22, 0x48, 0x6e, 0x3c, 0xcd, 0x8b, 0x20
};

static const uint8_t  kMuVarPolicyWriteOnceGuid[16] = {
  0xb9, 0xa0, 0x85, 0x6a, 0x08, 0x3c, 0x85, 0x45,
  0xac, 0x1f, 0x8e, 0xd2, 0x21, 0xcf, 0x05, 0x9f
};

static bool
BytesEqual (
  const uint8_t  *A,
  const uint8_t  *B,
  size_t         Len
  )
{
  size_t  i;

  for (i = 0; i < Len; i++) {
    if (A[i] != B[i]) {
      return false;
    }
  }

  return true;
}

static int
BytesCompare (
  const uint8_t  *A,
  const uint8_t  *B,
  size_t         Len
  )
{
  size_t  i;

  for (i = 0; i < Len; i++) {
    if (A[i] < B[i]) {
      return -1;
    }

    if (A[i] > B[i]) {
      return 1;
    }
  }

  return 0;
}

static void
BytesCopy (
  uint8_t        *Dst,
  const uint8_t  *Src,
  size_t         Len
  )
{
  size_t  i;

  for (i = 0; i < Len; i++) {
    Dst[i] = Src[i];
  }
}

static uint16_t
ReadLe16 (
  const uint8_t  *P
  )
{
  return (uint16_t)P[0] | ((uint16_t)P[1] << 8);
}

static uint32_t
ReadLe32 (
  const uint8_t  *P
  )
{
  return ((uint32_t)P[0]) |
         ((uint32_t)P[1] << 8) |
         ((uint32_t)P[2] << 16) |
         ((uint32_t)P[3] << 24);
}

static uint64_t
ReadLe64 (
  const uint8_t  *P
  )
{
  return ((uint64_t)ReadLe32 (P)) | (((uint64_t)ReadLe32 (P + 4)) << 32);
}

static void
WriteLe16 (
  uint8_t   *P,
  uint16_t  V
  )
{
  P[0] = (uint8_t)(V & 0xFFu);
  P[1] = (uint8_t)((V >> 8) & 0xFFu);
}

static void
WriteLe32 (
  uint8_t   *P,
  uint32_t  V
  )
{
  P[0] = (uint8_t)(V & 0xFFu);
  P[1] = (uint8_t)((V >> 8) & 0xFFu);
  P[2] = (uint8_t)((V >> 16) & 0xFFu);
  P[3] = (uint8_t)((V >> 24) & 0xFFu);
}

static void
WriteLe64 (
  uint8_t   *P,
  uint64_t  V
  )
{
  WriteLe32 (P, (uint32_t)(V & 0xFFFFFFFFULL));
  WriteLe32 (P + 4, (uint32_t)(V >> 32));
}

uint32_t
AppleEspNvramCrc32 (
  const uint8_t  *Data,
  size_t         Len
  )
{
  uint32_t  Crc = 0xFFFFFFFFu;
  size_t    i;
  uint32_t  Bit;

  if ((Data == NULL) && (Len != 0u)) {
    return 0u;
  }

  for (i = 0; i < Len; i++) {
    Crc ^= (uint32_t)Data[i];
    for (Bit = 0; Bit < 8u; Bit++) {
      uint32_t  Mask = 0u - (Crc & 1u);
      Crc = (Crc >> 1) ^ (0xEDB88320u & Mask);
    }
  }

  return ~Crc;
}

uint32_t
AppleEspNvramSanitizeAttributes (
  uint32_t  Attributes
  )
{
  return Attributes & APPLE_NVRAM_ATTR_PERSIST_MASK;
}

static bool
IsValidUtf16LeName (
  const uint8_t  *NameUtf16Le,
  size_t         NameBytes
  )
{
  size_t  i;

  if ((NameUtf16Le == NULL) ||
      (NameBytes < 4u) ||
      (NameBytes > APPLE_ESP_NVRAM_MAX_NAME_BYTES) ||
      ((NameBytes & 1u) != 0u))
  {
    return false;
  }

  // Must end with a 2-byte NUL terminator and contain no interior NUL.
  if (ReadLe16 (NameUtf16Le + NameBytes - 2u) != 0u) {
    return false;
  }

  for (i = 0; i + 2u < NameBytes; i += 2u) {
    if (ReadLe16 (NameUtf16Le + i) == 0u) {
      return false;
    }
  }

  return true;
}

bool
AppleEspNvramShouldPersist (
  const uint8_t  VendorGuid[16],
  const uint8_t  *NameUtf16Le,
  size_t         NameBytes,
  uint32_t       Attributes
  )
{
  if (VendorGuid == NULL) {
    return false;
  }

  // Strictly non-volatile variables with BootService access.
  if ((Attributes & APPLE_NVRAM_ATTR_NV) == 0u) {
    return false;
  }

  if ((Attributes & APPLE_NVRAM_ATTR_BS) == 0u) {
    return false;
  }

  // Never persist authenticated or hardware-error-record variables.
  if ((Attributes & APPLE_NVRAM_ATTR_REJECT_MASK) != 0u) {
    return false;
  }

  if (!IsValidUtf16LeName (NameUtf16Le, NameBytes)) {
    return false;
  }

  // Defense-in-depth: never persist Mu phase indicators or policy lock vars.
  if (BytesEqual (VendorGuid, kMuVarPolicyDxePhaseGuid, 16u) ||
      BytesEqual (VendorGuid, kMuVarPolicyWriteOnceGuid, 16u))
  {
    return false;
  }

  // Never persist MemoryTypeInformation (PcdResetOnMemoryTypeInformationChange=FALSE).
  if (BytesEqual (VendorGuid, kMemoryTypeInfoGuid, 16u)) {
    return false;
  }

  return true;
}

static int
CompareEntryOrder (
  const APPLE_ESP_NVRAM_ENTRY_VIEW  *A,
  const APPLE_ESP_NVRAM_ENTRY_VIEW  *B
  )
{
  int     Cmp;
  size_t  MinName;

  Cmp = BytesCompare (A->VendorGuid, B->VendorGuid, 16u);
  if (Cmp != 0) {
    return Cmp;
  }

  MinName = (A->NameBytes < B->NameBytes) ? A->NameBytes : B->NameBytes;
  Cmp     = BytesCompare (A->NameUtf16Le, B->NameUtf16Le, MinName);
  if (Cmp != 0) {
    return Cmp;
  }

  if (A->NameBytes < B->NameBytes) {
    return -1;
  }

  if (A->NameBytes > B->NameBytes) {
    return 1;
  }

  return 0;
}

APPLE_ESP_NVRAM_STATUS
AppleEspNvramSerialize (
  const APPLE_ESP_NVRAM_ENTRY_VIEW  *Entries,
  size_t                            EntryCount,
  uint64_t                          Generation,
  uint8_t                           *OutBuf,
  size_t                            OutCap,
  size_t                            *OutTotalSize,
  uint32_t                          *OutPayloadCrc32,
  uint32_t                          *OutPersistedCount
  )
{
  size_t    Order[APPLE_ESP_NVRAM_MAX_ENTRIES];
  size_t    Kept = 0u;
  size_t    i;
  size_t    j;
  size_t    PayloadSize = 0u;
  size_t    TotalSize;
  size_t    Offset;
  uint32_t  PayloadCrc;
  uint32_t  HeaderCrc;

  if ((Generation == 0ULL) || (OutTotalSize == NULL)) {
    return APPLE_ESP_NVRAM_ERR_INVALID;
  }

  if ((EntryCount > 0u) && (Entries == NULL)) {
    return APPLE_ESP_NVRAM_ERR_INVALID;
  }

  for (i = 0; i < EntryCount; i++) {
    const APPLE_ESP_NVRAM_ENTRY_VIEW  *E = &Entries[i];

    if (!AppleEspNvramShouldPersist (E->VendorGuid, E->NameUtf16Le, E->NameBytes, E->Attributes)) {
      continue;
    }

    if ((E->DataSize > APPLE_ESP_NVRAM_MAX_DATA_BYTES) ||
        ((E->DataSize > 0u) && (E->Data == NULL)))
    {
      return APPLE_ESP_NVRAM_ERR_INVALID;
    }

    if (Kept >= APPLE_ESP_NVRAM_MAX_ENTRIES) {
      return APPLE_ESP_NVRAM_ERR_LIMIT;
    }

    // Insertion sort by canonical (VendorGuid, Name) so PayloadCrc32 is
    // invariant to GetNextVariableName() enumeration order.
    j = Kept;
    while (j > 0u && CompareEntryOrder (E, &Entries[Order[j - 1u]]) < 0) {
      Order[j] = Order[j - 1u];
      j--;
    }

    // Reject duplicate (VendorGuid, Name) keys in a single snapshot.
    if (j > 0u && CompareEntryOrder (E, &Entries[Order[j - 1u]]) == 0) {
      return APPLE_ESP_NVRAM_ERR_INVALID;
    }

    Order[j] = i;
    Kept++;
  }

  for (i = 0; i < Kept; i++) {
    const APPLE_ESP_NVRAM_ENTRY_VIEW  *E = &Entries[Order[i]];
    size_t                            RecSize;

    RecSize = APPLE_ESP_NVRAM_ENTRY_HDR_SIZE + (size_t)E->NameBytes + (size_t)E->DataSize;
    if (RecSize > (APPLE_ESP_NVRAM_MAX_BLOB_SIZE - APPLE_ESP_NVRAM_HEADER_SIZE - PayloadSize)) {
      return APPLE_ESP_NVRAM_ERR_LIMIT;
    }

    PayloadSize += RecSize;
  }

  TotalSize     = APPLE_ESP_NVRAM_HEADER_SIZE + PayloadSize;
  *OutTotalSize = TotalSize;
  if (OutPersistedCount != NULL) {
    *OutPersistedCount = (uint32_t)Kept;
  }

  if ((OutBuf == NULL) || (OutCap < TotalSize)) {
    return APPLE_ESP_NVRAM_ERR_BUFFER_SMALL;
  }

  Offset = APPLE_ESP_NVRAM_HEADER_SIZE;
  for (i = 0; i < Kept; i++) {
    const APPLE_ESP_NVRAM_ENTRY_VIEW  *E   = &Entries[Order[i]];
    uint32_t                          Attr = AppleEspNvramSanitizeAttributes (E->Attributes);

    BytesCopy (OutBuf + Offset, E->VendorGuid, 16u);
    WriteLe32 (OutBuf + Offset + 16u, Attr);
    WriteLe16 (OutBuf + Offset + 20u, E->NameBytes);
    WriteLe16 (OutBuf + Offset + 22u, 0u);
    WriteLe32 (OutBuf + Offset + 24u, E->DataSize);
    Offset += APPLE_ESP_NVRAM_ENTRY_HDR_SIZE;

    BytesCopy (OutBuf + Offset, E->NameUtf16Le, E->NameBytes);
    Offset += E->NameBytes;

    if (E->DataSize > 0u) {
      BytesCopy (OutBuf + Offset, E->Data, E->DataSize);
      Offset += E->DataSize;
    }
  }

  PayloadCrc = AppleEspNvramCrc32 (OutBuf + APPLE_ESP_NVRAM_HEADER_SIZE, PayloadSize);

  WriteLe32 (OutBuf + 0u, APPLE_ESP_NVRAM_MAGIC);
  WriteLe16 (OutBuf + 4u, APPLE_ESP_NVRAM_VERSION);
  WriteLe16 (OutBuf + 6u, APPLE_ESP_NVRAM_HEADER_SIZE);
  WriteLe64 (OutBuf + 8u, Generation);
  WriteLe32 (OutBuf + 16u, (uint32_t)Kept);
  WriteLe32 (OutBuf + 20u, (uint32_t)PayloadSize);
  WriteLe32 (OutBuf + 24u, PayloadCrc);
  HeaderCrc = AppleEspNvramCrc32 (OutBuf, 28u);
  WriteLe32 (OutBuf + 28u, HeaderCrc);

  if (OutPayloadCrc32 != NULL) {
    *OutPayloadCrc32 = PayloadCrc;
  }

  return APPLE_ESP_NVRAM_OK;
}

static APPLE_ESP_NVRAM_STATUS
ParseAndWalk (
  const uint8_t             *Buf,
  size_t                    Len,
  APPLE_ESP_NVRAM_HEADER    *OutHeader,
  APPLE_ESP_NVRAM_ENTRY_CB  Callback,
  void                      *Ctx,
  uint32_t                  *OutVisitedCount
  )
{
  APPLE_ESP_NVRAM_HEADER  Hdr;
  uint32_t                CalcHdrCrc;
  uint32_t                CalcPayCrc;
  size_t                  Offset;
  uint32_t                i;
  uint32_t                Visited = 0u;

  if ((Buf == NULL) || (Len < APPLE_ESP_NVRAM_HEADER_SIZE) || (Len > APPLE_ESP_NVRAM_MAX_BLOB_SIZE)) {
    return APPLE_ESP_NVRAM_ERR_CORRUPT;
  }

  Hdr.Magic        = ReadLe32 (Buf + 0u);
  Hdr.Version      = ReadLe16 (Buf + 4u);
  Hdr.HeaderSize   = ReadLe16 (Buf + 6u);
  Hdr.Generation   = ReadLe64 (Buf + 8u);
  Hdr.EntryCount   = ReadLe32 (Buf + 16u);
  Hdr.PayloadSize  = ReadLe32 (Buf + 20u);
  Hdr.PayloadCrc32 = ReadLe32 (Buf + 24u);
  Hdr.HeaderCrc32  = ReadLe32 (Buf + 28u);

  if ((Hdr.Magic != APPLE_ESP_NVRAM_MAGIC) ||
      (Hdr.Version != APPLE_ESP_NVRAM_VERSION) ||
      (Hdr.HeaderSize != APPLE_ESP_NVRAM_HEADER_SIZE) ||
      (Hdr.Generation == 0ULL) ||
      (Hdr.EntryCount > APPLE_ESP_NVRAM_MAX_ENTRIES))
  {
    return APPLE_ESP_NVRAM_ERR_CORRUPT;
  }

  CalcHdrCrc = AppleEspNvramCrc32 (Buf, 28u);
  if (CalcHdrCrc != Hdr.HeaderCrc32) {
    return APPLE_ESP_NVRAM_ERR_CORRUPT;
  }

  if ((size_t)Hdr.PayloadSize != (Len - APPLE_ESP_NVRAM_HEADER_SIZE)) {
    return APPLE_ESP_NVRAM_ERR_CORRUPT;
  }

  CalcPayCrc = AppleEspNvramCrc32 (Buf + APPLE_ESP_NVRAM_HEADER_SIZE, Hdr.PayloadSize);
  if (CalcPayCrc != Hdr.PayloadCrc32) {
    return APPLE_ESP_NVRAM_ERR_CORRUPT;
  }

  //
  // First pass: strictly validate every entry before invoking any callback so
  // a corrupt trailing entry never partially restores variables.
  //
  Offset = APPLE_ESP_NVRAM_HEADER_SIZE;
  for (i = 0; i < Hdr.EntryCount; i++) {
    uint32_t  Attr;
    uint16_t  NameBytes;
    uint16_t  Reserved;
    uint32_t  DataSize;
    size_t    Remaining;

    if ((Len - Offset) < APPLE_ESP_NVRAM_ENTRY_HDR_SIZE) {
      return APPLE_ESP_NVRAM_ERR_CORRUPT;
    }

    Attr      = ReadLe32 (Buf + Offset + 16u);
    NameBytes = ReadLe16 (Buf + Offset + 20u);
    Reserved  = ReadLe16 (Buf + Offset + 22u);
    DataSize  = ReadLe32 (Buf + Offset + 24u);

    if ((Reserved != 0u) || (DataSize > APPLE_ESP_NVRAM_MAX_DATA_BYTES)) {
      return APPLE_ESP_NVRAM_ERR_CORRUPT;
    }

    Remaining = Len - Offset - APPLE_ESP_NVRAM_ENTRY_HDR_SIZE;
    if ((size_t)NameBytes > Remaining) {
      return APPLE_ESP_NVRAM_ERR_CORRUPT;
    }

    Remaining -= (size_t)NameBytes;
    if ((size_t)DataSize > Remaining) {
      return APPLE_ESP_NVRAM_ERR_CORRUPT;
    }

    if (!AppleEspNvramShouldPersist (
           Buf + Offset,
           Buf + Offset + APPLE_ESP_NVRAM_ENTRY_HDR_SIZE,
           NameBytes,
           Attr
           ))
    {
      return APPLE_ESP_NVRAM_ERR_CORRUPT;
    }

    Offset += APPLE_ESP_NVRAM_ENTRY_HDR_SIZE + (size_t)NameBytes + (size_t)DataSize;
  }

  if (Offset != Len) {
    return APPLE_ESP_NVRAM_ERR_CORRUPT;
  }

  if (OutHeader != NULL) {
    *OutHeader = Hdr;
  }

  if (Callback != NULL) {
    Offset = APPLE_ESP_NVRAM_HEADER_SIZE;
    for (i = 0; i < Hdr.EntryCount; i++) {
      APPLE_ESP_NVRAM_ENTRY_VIEW  View;

      BytesCopy (View.VendorGuid, Buf + Offset, 16u);
      View.Attributes  = AppleEspNvramSanitizeAttributes (ReadLe32 (Buf + Offset + 16u));
      View.NameBytes   = ReadLe16 (Buf + Offset + 20u);
      View.DataSize    = ReadLe32 (Buf + Offset + 24u);
      View.NameUtf16Le = Buf + Offset + APPLE_ESP_NVRAM_ENTRY_HDR_SIZE;
      View.Data        = (View.DataSize > 0u)
                         ? (View.NameUtf16Le + View.NameBytes)
                         : NULL;

      Offset += APPLE_ESP_NVRAM_ENTRY_HDR_SIZE + (size_t)View.NameBytes + (size_t)View.DataSize;
      Visited++;

      if (!Callback (Ctx, &View)) {
        break;
      }
    }
  }

  if (OutVisitedCount != NULL) {
    *OutVisitedCount = Visited;
  }

  return APPLE_ESP_NVRAM_OK;
}

APPLE_ESP_NVRAM_STATUS
AppleEspNvramValidateBlob (
  const uint8_t           *Buf,
  size_t                  Len,
  APPLE_ESP_NVRAM_HEADER  *OutHeader
  )
{
  return ParseAndWalk (Buf, Len, OutHeader, NULL, NULL, NULL);
}

APPLE_ESP_NVRAM_SLOT
AppleEspNvramSelectSlot (
  const uint8_t  *SlotABuf,
  size_t         SlotALen,
  const uint8_t  *SlotBBuf,
  size_t         SlotBLen,
  uint64_t       *OutGeneration,
  uint32_t       *OutPayloadCrc32
  )
{
  APPLE_ESP_NVRAM_HEADER  HdrA;
  APPLE_ESP_NVRAM_HEADER  HdrB;
  bool                    ValidA;
  bool                    ValidB;

  ValidA = (SlotABuf != NULL) && (AppleEspNvramValidateBlob (SlotABuf, SlotALen, &HdrA) == APPLE_ESP_NVRAM_OK);
  ValidB = (SlotBBuf != NULL) && (AppleEspNvramValidateBlob (SlotBBuf, SlotBLen, &HdrB) == APPLE_ESP_NVRAM_OK);

  if (ValidA && ValidB) {
    if (HdrB.Generation > HdrA.Generation) {
      if (OutGeneration != NULL) {
        *OutGeneration = HdrB.Generation;
      }

      if (OutPayloadCrc32 != NULL) {
        *OutPayloadCrc32 = HdrB.PayloadCrc32;
      }

      return APPLE_ESP_NVRAM_SLOT_B;
    }

    if (OutGeneration != NULL) {
      *OutGeneration = HdrA.Generation;
    }

    if (OutPayloadCrc32 != NULL) {
      *OutPayloadCrc32 = HdrA.PayloadCrc32;
    }

    return APPLE_ESP_NVRAM_SLOT_A;
  }

  if (ValidA) {
    if (OutGeneration != NULL) {
      *OutGeneration = HdrA.Generation;
    }

    if (OutPayloadCrc32 != NULL) {
      *OutPayloadCrc32 = HdrA.PayloadCrc32;
    }

    return APPLE_ESP_NVRAM_SLOT_A;
  }

  if (ValidB) {
    if (OutGeneration != NULL) {
      *OutGeneration = HdrB.Generation;
    }

    if (OutPayloadCrc32 != NULL) {
      *OutPayloadCrc32 = HdrB.PayloadCrc32;
    }

    return APPLE_ESP_NVRAM_SLOT_B;
  }

  if (OutGeneration != NULL) {
    *OutGeneration = 0ULL;
  }

  if (OutPayloadCrc32 != NULL) {
    *OutPayloadCrc32 = 0u;
  }

  return APPLE_ESP_NVRAM_SLOT_NONE;
}

APPLE_ESP_NVRAM_STATUS
AppleEspNvramIterateEntries (
  const uint8_t             *Buf,
  size_t                    Len,
  APPLE_ESP_NVRAM_ENTRY_CB  Callback,
  void                      *Ctx,
  uint32_t                  *OutVisitedCount
  )
{
  if (Callback == NULL) {
    return APPLE_ESP_NVRAM_ERR_INVALID;
  }

  return ParseAndWalk (Buf, Len, NULL, Callback, Ctx, OutVisitedCount);
}

static bool
IsZeroGuid16 (
  const uint8_t  Guid[16]
  )
{
  size_t  i;

  for (i = 0; i < 16u; i++) {
    if (Guid[i] != 0u) {
      return false;
    }
  }

  return true;
}

bool
AppleEspNvramIsVolumeCandidateEligible (
  const APPLE_ESP_NVRAM_VOLUME_CANDIDATE  *Candidate
  )
{
  const uint32_t  RequiredFlags = APPLE_ESP_VOL_FLAG_GPT_ESP |
                                  APPLE_ESP_VOL_FLAG_WRITABLE |
                                  APPLE_ESP_VOL_FLAG_HAS_EFI_DIR;
  const uint32_t  RejectFlags   = APPLE_ESP_VOL_FLAG_REMOVABLE |
                                  APPLE_ESP_VOL_FLAG_EXTERNAL_BUS |
                                  APPLE_ESP_VOL_FLAG_NON_DISK_MEDIA;

  if (Candidate == NULL) {
    return false;
  }

  if ((Candidate->Flags & RequiredFlags) != RequiredFlags) {
    return false;
  }

  if ((Candidate->Flags & RejectFlags) != 0u) {
    return false;
  }

  if (Candidate->PartitionNumber == 0u) {
    return false;
  }

  if (IsZeroGuid16 (Candidate->UniquePartitionGuid)) {
    return false;
  }

  return true;
}

bool
AppleEspNvramSelectVolume (
  const APPLE_ESP_NVRAM_VOLUME_CANDIDATE  *Candidates,
  size_t                                  Count,
  size_t                                  *OutSelectedIndex
  )
{
  bool    Found   = false;
  size_t  BestIdx = 0u;
  size_t  i;

  if (OutSelectedIndex != NULL) {
    *OutSelectedIndex = 0u;
  }

  if ((Candidates == NULL) || (Count == 0u)) {
    return false;
  }

  for (i = 0; i < Count; i++) {
    if (!AppleEspNvramIsVolumeCandidateEligible (&Candidates[i])) {
      continue;
    }

    if (!Found) {
      BestIdx = i;
      Found   = true;
      continue;
    }

    if (Candidates[i].PartitionNumber < Candidates[BestIdx].PartitionNumber) {
      BestIdx = i;
    } else if (Candidates[i].PartitionNumber == Candidates[BestIdx].PartitionNumber) {
      if (BytesCompare (
            Candidates[i].UniquePartitionGuid,
            Candidates[BestIdx].UniquePartitionGuid,
            16u
            ) < 0)
      {
        BestIdx = i;
      }
    }
  }

  if (Found && (OutSelectedIndex != NULL)) {
    *OutSelectedIndex = BestIdx;
  }

  return Found;
}
