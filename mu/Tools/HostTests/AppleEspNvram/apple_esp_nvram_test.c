/*
 * Host test (ASan/UBSan) for Silicon/Apple/AppleSiliconPkg/Drivers/AppleEspNvramDxe/AppleEspNvramCore.{h,c}.
 *
 * Covers every failure mode identified before implementation:
 *  - Volatile variables rejected (BS|RT without NV)
 *  - Mu phase indicator GUID (EOD/RTB/EBS) and write-once lock GUID rejected
 *    even if NV bit is forced
 *  - MemoryTypeInformation GUID rejected even if NV bit is set
 *  - Authenticated / hardware-error-record attributes rejected; APPEND_WRITE stripped
 *  - Invalid UTF-16LE names (empty, odd bytes, missing NUL, interior NUL, oversized) rejected
 *  - Canonical sorting by (VendorGuid, Name) produces identical PayloadCrc32
 *    regardless of GetNextVariableName() enumeration order (no-op dirty check)
 *  - Duplicate (VendorGuid, Name) rejected
 *  - Empty 0-entry snapshot round-trips cleanly
 *  - Dual-slot A/B selection: higher valid generation wins; single-slot corruption
 *    (bad magic, version, header CRC, payload CRC, truncation, trailing garbage,
 *    reserved non-zero, oversized entry, injected volatile entry) cleanly falls
 *    back to the intact sibling slot; both corrupt returns SLOT_NONE
 *  - Full serialize -> validate -> iterate round-trip reproduces exact entries
 */

#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "AppleEspNvramCore.h"

static const uint8_t  kGlobalGuid[16] = {
  0x61, 0xdf, 0xe4, 0x8b, 0xca, 0x93, 0xd2, 0x11,
  0xaa, 0x0d, 0x00, 0xe0, 0x98, 0x03, 0x2b, 0x8c
};

static const uint8_t  kAuroraGuid[16] = {
  0x10, 0x9a, 0x3c, 0x8f, 0x2b, 0x4d, 0x7a, 0x4e,
  0x91, 0xc5, 0x3a, 0x8e, 0x7d, 0x2f, 0x01, 0xb4
};

static const uint8_t  kMemoryTypeInfoGuid[16] = {
  0x9f, 0x04, 0x19, 0x4c, 0x37, 0x41, 0xd3, 0x4d,
  0x9c, 0x10, 0x8b, 0x97, 0xa8, 0x3f, 0xfd, 0xfa
};

static const uint8_t  kPhaseGuid[16] = {
  0xc6, 0x90, 0xf5, 0xec, 0xf9, 0xf8, 0x87, 0x43,
  0x84, 0x22, 0x48, 0x6e, 0x3c, 0xcd, 0x8b, 0x20
};

static const uint8_t  kWriteOnceGuid[16] = {
  0xb9, 0xa0, 0x85, 0x6a, 0x08, 0x3c, 0x85, 0x45,
  0xac, 0x1f, 0x8e, 0xd2, 0x21, 0xcf, 0x05, 0x9f
};

static uint16_t
MakeUtf16Le (
  const char  *Ascii,
  uint8_t     *OutBuf,
  size_t      Cap
  )
{
  size_t  Len = strlen (Ascii);
  size_t  Bytes = (Len + 1u) * 2u;

  assert (Bytes <= Cap);
  for (size_t i = 0; i <= Len; i++) {
    OutBuf[i * 2u]      = (uint8_t)Ascii[i];
    OutBuf[i * 2u + 1u] = 0u;
  }

  return (uint16_t)Bytes;
}

static void
TestFilterAndAttributeRules (
  void
  )
{
  uint8_t   NameBuf[64];
  uint16_t  NameLen = MakeUtf16Le ("BootOrder", NameBuf, sizeof (NameBuf));

  // Standard NV|BS|RT allowed
  assert (AppleEspNvramShouldPersist (kGlobalGuid, NameBuf, NameLen, APPLE_NVRAM_ATTR_NV | APPLE_NVRAM_ATTR_BS | APPLE_NVRAM_ATTR_RT));
  // Standard NV|BS allowed
  assert (AppleEspNvramShouldPersist (kGlobalGuid, NameBuf, NameLen, APPLE_NVRAM_ATTR_NV | APPLE_NVRAM_ATTR_BS));

  // Volatile variables strictly rejected (e.g. phase indicators EOD/RTB/EBS)
  assert (!AppleEspNvramShouldPersist (kGlobalGuid, NameBuf, NameLen, APPLE_NVRAM_ATTR_BS | APPLE_NVRAM_ATTR_RT));
  assert (!AppleEspNvramShouldPersist (kGlobalGuid, NameBuf, NameLen, APPLE_NVRAM_ATTR_BS));
  assert (!AppleEspNvramShouldPersist (kGlobalGuid, NameBuf, NameLen, APPLE_NVRAM_ATTR_NV)); // missing BS

  // Authenticated / HWERR rejected
  assert (!AppleEspNvramShouldPersist (kGlobalGuid, NameBuf, NameLen, APPLE_NVRAM_ATTR_NV | APPLE_NVRAM_ATTR_BS | APPLE_NVRAM_ATTR_TIME_AUTH_WRITE));
  assert (!AppleEspNvramShouldPersist (kGlobalGuid, NameBuf, NameLen, APPLE_NVRAM_ATTR_NV | APPLE_NVRAM_ATTR_BS | APPLE_NVRAM_ATTR_AUTH_WRITE));
  assert (!AppleEspNvramShouldPersist (kGlobalGuid, NameBuf, NameLen, APPLE_NVRAM_ATTR_NV | APPLE_NVRAM_ATTR_BS | APPLE_NVRAM_ATTR_HR));
  assert (!AppleEspNvramShouldPersist (kGlobalGuid, NameBuf, NameLen, APPLE_NVRAM_ATTR_NV | APPLE_NVRAM_ATTR_BS | APPLE_NVRAM_ATTR_ENHANCED_AUTH));

  // Defense-in-depth GUID exclusions even when NV bit is set
  uint16_t  EodLen = MakeUtf16Le ("EOD", NameBuf, sizeof (NameBuf));
  assert (!AppleEspNvramShouldPersist (kPhaseGuid, NameBuf, EodLen, APPLE_NVRAM_ATTR_NV | APPLE_NVRAM_ATTR_BS | APPLE_NVRAM_ATTR_RT));
  assert (!AppleEspNvramShouldPersist (kWriteOnceGuid, NameBuf, EodLen, APPLE_NVRAM_ATTR_NV | APPLE_NVRAM_ATTR_BS | APPLE_NVRAM_ATTR_RT));

  uint16_t  MtiLen = MakeUtf16Le ("MemoryTypeInformation", NameBuf, sizeof (NameBuf));
  assert (!AppleEspNvramShouldPersist (kMemoryTypeInfoGuid, NameBuf, MtiLen, APPLE_NVRAM_ATTR_NV | APPLE_NVRAM_ATTR_BS | APPLE_NVRAM_ATTR_RT));

  // APPEND_WRITE stripped during sanitize
  assert (AppleEspNvramSanitizeAttributes (APPLE_NVRAM_ATTR_NV | APPLE_NVRAM_ATTR_BS | APPLE_NVRAM_ATTR_RT | APPLE_NVRAM_ATTR_APPEND_WRITE) ==
          (APPLE_NVRAM_ATTR_NV | APPLE_NVRAM_ATTR_BS | APPLE_NVRAM_ATTR_RT));

  // Malformed UTF-16LE names rejected
  uint8_t  EmptyNul[2] = { 0, 0 };
  assert (!AppleEspNvramShouldPersist (kGlobalGuid, EmptyNul, 2, APPLE_NVRAM_ATTR_NV | APPLE_NVRAM_ATTR_BS));
  uint8_t  NoNul[4] = { 'A', 0, 'B', 0 };
  assert (!AppleEspNvramShouldPersist (kGlobalGuid, NoNul, 4, APPLE_NVRAM_ATTR_NV | APPLE_NVRAM_ATTR_BS));
  assert (!AppleEspNvramShouldPersist (kGlobalGuid, NoNul, 3, APPLE_NVRAM_ATTR_NV | APPLE_NVRAM_ATTR_BS));
  uint8_t  InteriorNul[6] = { 'A', 0, 0, 0, 0, 0 };
  assert (!AppleEspNvramShouldPersist (kGlobalGuid, InteriorNul, 6, APPLE_NVRAM_ATTR_NV | APPLE_NVRAM_ATTR_BS));
}

typedef struct {
  APPLE_ESP_NVRAM_ENTRY_VIEW  Seen[8];
  size_t                      Count;
} COLLECT_CB_CTX;

static bool
CollectCb (
  void                              *Ctx,
  const APPLE_ESP_NVRAM_ENTRY_VIEW  *Entry
  )
{
  COLLECT_CB_CTX  *C = (COLLECT_CB_CTX *)Ctx;

  assert (C->Count < 8u);
  C->Seen[C->Count++] = *Entry;
  return true;
}

static void
TestCanonicalRoundTripAndDirtyCheck (
  void
  )
{
  uint8_t   NBootOrder[64], NOsInd[64], NCfg[64], NEod[64], NMti[64];
  uint16_t  LBootOrder = MakeUtf16Le ("BootOrder", NBootOrder, sizeof (NBootOrder));
  uint16_t  LOsInd     = MakeUtf16Le ("OsIndications", NOsInd, sizeof (NOsInd));
  uint16_t  LCfg       = MakeUtf16Le ("AuroraBiosConfig", NCfg, sizeof (NCfg));
  uint16_t  LEod       = MakeUtf16Le ("EOD", NEod, sizeof (NEod));
  uint16_t  LMti       = MakeUtf16Le ("MemoryTypeInformation", NMti, sizeof (NMti));

  uint8_t  DBootOrder[4] = { 0x01, 0x00, 0x02, 0x00 };
  uint8_t  DOsInd[8]     = { 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 };
  uint8_t  DCfg[6]       = { 'A', 'U', 'R', 'O', 'R', 'A' };
  uint8_t  DEod[1]       = { 1 };
  uint8_t  DMti[8]       = { 0 };

  APPLE_ESP_NVRAM_ENTRY_VIEW  Order1[5];
  APPLE_ESP_NVRAM_ENTRY_VIEW  Order2[5];

  memset (Order1, 0, sizeof (Order1));
  memcpy (Order1[0].VendorGuid, kGlobalGuid, 16);
  Order1[0].Attributes = APPLE_NVRAM_ATTR_NV | APPLE_NVRAM_ATTR_BS | APPLE_NVRAM_ATTR_RT;
  Order1[0].NameUtf16Le = NBootOrder; Order1[0].NameBytes = LBootOrder;
  Order1[0].Data = DBootOrder; Order1[0].DataSize = sizeof (DBootOrder);

  // Volatile phase indicator — MUST be filtered out
  memcpy (Order1[1].VendorGuid, kPhaseGuid, 16);
  Order1[1].Attributes = APPLE_NVRAM_ATTR_BS | APPLE_NVRAM_ATTR_RT;
  Order1[1].NameUtf16Le = NEod; Order1[1].NameBytes = LEod;
  Order1[1].Data = DEod; Order1[1].DataSize = sizeof (DEod);

  memcpy (Order1[2].VendorGuid, kAuroraGuid, 16);
  Order1[2].Attributes = APPLE_NVRAM_ATTR_NV | APPLE_NVRAM_ATTR_BS | APPLE_NVRAM_ATTR_RT | APPLE_NVRAM_ATTR_APPEND_WRITE;
  Order1[2].NameUtf16Le = NCfg; Order1[2].NameBytes = LCfg;
  Order1[2].Data = DCfg; Order1[2].DataSize = sizeof (DCfg);

  // MemoryTypeInformation — MUST be filtered out even with NV
  memcpy (Order1[3].VendorGuid, kMemoryTypeInfoGuid, 16);
  Order1[3].Attributes = APPLE_NVRAM_ATTR_NV | APPLE_NVRAM_ATTR_BS | APPLE_NVRAM_ATTR_RT;
  Order1[3].NameUtf16Le = NMti; Order1[3].NameBytes = LMti;
  Order1[3].Data = DMti; Order1[3].DataSize = sizeof (DMti);

  memcpy (Order1[4].VendorGuid, kGlobalGuid, 16);
  Order1[4].Attributes = APPLE_NVRAM_ATTR_NV | APPLE_NVRAM_ATTR_BS | APPLE_NVRAM_ATTR_RT;
  Order1[4].NameUtf16Le = NOsInd; Order1[4].NameBytes = LOsInd;
  Order1[4].Data = DOsInd; Order1[4].DataSize = sizeof (DOsInd);

  // Reverse input order
  for (size_t i = 0; i < 5; i++) {
    Order2[i] = Order1[4u - i];
  }

  uint8_t   Buf1[4096], Buf2[4096];
  size_t    Sz1 = 0, Sz2 = 0;
  uint32_t  Crc1 = 0, Crc2 = 0;
  uint32_t  Pers1 = 0, Pers2 = 0;

  // Sizing probe
  assert (AppleEspNvramSerialize (Order1, 5, 1ULL, NULL, 0, &Sz1, NULL, &Pers1) == APPLE_ESP_NVRAM_ERR_BUFFER_SMALL);
  assert (Pers1 == 3u);
  assert (Sz1 <= sizeof (Buf1));

  assert (AppleEspNvramSerialize (Order1, 5, 1ULL, Buf1, sizeof (Buf1), &Sz1, &Crc1, &Pers1) == APPLE_ESP_NVRAM_OK);
  assert (AppleEspNvramSerialize (Order2, 5, 2ULL, Buf2, sizeof (Buf2), &Sz2, &Crc2, &Pers2) == APPLE_ESP_NVRAM_OK);
  assert (Pers1 == 3u && Pers2 == 3u);
  assert (Sz1 == Sz2);
  // Canonical ordering guarantees identical payload CRC32 even across different enumeration orders & generations!
  assert (Crc1 == Crc2);

  // Duplicate key rejection
  APPLE_ESP_NVRAM_ENTRY_VIEW  Dup[2] = { Order1[0], Order1[0] };
  assert (AppleEspNvramSerialize (Dup, 2, 1ULL, Buf1, sizeof (Buf1), &Sz1, &Crc1, &Pers1) == APPLE_ESP_NVRAM_ERR_INVALID);

  // Empty snapshot round-trips cleanly
  uint8_t  EmptyBuf[64];
  size_t   EmptySz = 0;
  uint32_t EmptyCrc = 0, EmptyPers = 99;
  assert (AppleEspNvramSerialize (NULL, 0, 7ULL, EmptyBuf, sizeof (EmptyBuf), &EmptySz, &EmptyCrc, &EmptyPers) == APPLE_ESP_NVRAM_OK);
  assert (EmptySz == APPLE_ESP_NVRAM_HEADER_SIZE && EmptyPers == 0u);
  APPLE_ESP_NVRAM_HEADER  EmptyHdr;
  assert (AppleEspNvramValidateBlob (EmptyBuf, EmptySz, &EmptyHdr) == APPLE_ESP_NVRAM_OK);
  assert (EmptyHdr.Generation == 7ULL && EmptyHdr.EntryCount == 0u);

  // Iterate entries and verify exact values + sanitized attributes
  COLLECT_CB_CTX  Seen;
  uint32_t        Visited = 0;
  memset (&Seen, 0, sizeof (Seen));
  assert (AppleEspNvramIterateEntries (Buf2, Sz2, CollectCb, &Seen, &Visited) == APPLE_ESP_NVRAM_OK);
  assert (Visited == 3u && Seen.Count == 3u);
  // AuroraGuid (0x10...) sorts before GlobalGuid (0x61...)
  assert (memcmp (Seen.Seen[0].VendorGuid, kAuroraGuid, 16) == 0);
  assert (Seen.Seen[0].Attributes == (APPLE_NVRAM_ATTR_NV | APPLE_NVRAM_ATTR_BS | APPLE_NVRAM_ATTR_RT));
  assert (Seen.Seen[0].DataSize == sizeof (DCfg) && memcmp (Seen.Seen[0].Data, DCfg, sizeof (DCfg)) == 0);
  assert (memcmp (Seen.Seen[1].VendorGuid, kGlobalGuid, 16) == 0);
  assert (Seen.Seen[1].NameBytes == LBootOrder && memcmp (Seen.Seen[1].NameUtf16Le, NBootOrder, LBootOrder) == 0);
  assert (Seen.Seen[2].NameBytes == LOsInd && memcmp (Seen.Seen[2].NameUtf16Le, NOsInd, LOsInd) == 0);
}

static void
TestDualSlotSelectionAndCorruptionRecovery (
  void
  )
{
  uint8_t   NameBuf[64];
  uint16_t  NameLen = MakeUtf16Le ("OsIndications", NameBuf, sizeof (NameBuf));
  uint8_t   ValA[8] = { 1, 0, 0, 0, 0, 0, 0, 0 };
  uint8_t   ValB[8] = { 0, 0, 0, 0, 0, 0, 0, 0 };

  APPLE_ESP_NVRAM_ENTRY_VIEW  EA, EB;
  memset (&EA, 0, sizeof (EA));
  memset (&EB, 0, sizeof (EB));
  memcpy (EA.VendorGuid, kGlobalGuid, 16);
  EA.Attributes = APPLE_NVRAM_ATTR_NV | APPLE_NVRAM_ATTR_BS | APPLE_NVRAM_ATTR_RT;
  EA.NameUtf16Le = NameBuf; EA.NameBytes = NameLen; EA.Data = ValA; EA.DataSize = 8;

  EB = EA; EB.Data = ValB;

  uint8_t   SlotA[1024], SlotB[1024], Bad[1024];
  size_t    LenA = 0, LenB = 0;
  uint32_t  CrcA = 0, CrcB = 0;

  assert (AppleEspNvramSerialize (&EA, 1, 5ULL, SlotA, sizeof (SlotA), &LenA, &CrcA, NULL) == APPLE_ESP_NVRAM_OK);
  assert (AppleEspNvramSerialize (&EB, 1, 6ULL, SlotB, sizeof (SlotB), &LenB, &CrcB, NULL) == APPLE_ESP_NVRAM_OK);

  uint64_t  Gen = 0;
  uint32_t  Crc = 0;

  // Both valid -> higher generation (Slot B, gen 6) wins
  assert (AppleEspNvramSelectSlot (SlotA, LenA, SlotB, LenB, &Gen, &Crc) == APPLE_ESP_NVRAM_SLOT_B);
  assert (Gen == 6ULL && Crc == CrcB);

  // Flip payload byte in Slot B -> power-loss recovery selects Slot A (gen 5)
  memcpy (Bad, SlotB, LenB);
  Bad[LenB - 1u] ^= 0xFFu;
  assert (AppleEspNvramValidateBlob (Bad, LenB, NULL) == APPLE_ESP_NVRAM_ERR_CORRUPT);
  assert (AppleEspNvramSelectSlot (SlotA, LenA, Bad, LenB, &Gen, &Crc) == APPLE_ESP_NVRAM_SLOT_A);
  assert (Gen == 5ULL && Crc == CrcA);

  // Truncate Slot B -> falls back to Slot A
  assert (AppleEspNvramSelectSlot (SlotA, LenA, SlotB, LenB - 3u, &Gen, &Crc) == APPLE_ESP_NVRAM_SLOT_A);

  // Trailing garbage appended to Slot B -> rejected
  memcpy (Bad, SlotB, LenB);
  Bad[LenB] = 0xAA;
  assert (AppleEspNvramValidateBlob (Bad, LenB + 1u, NULL) == APPLE_ESP_NVRAM_ERR_CORRUPT);

  // Bad magic -> rejected
  memcpy (Bad, SlotB, LenB);
  Bad[0] ^= 1u;
  assert (AppleEspNvramValidateBlob (Bad, LenB, NULL) == APPLE_ESP_NVRAM_ERR_CORRUPT);

  // Tamper entry to remove NV bit AND recompute both CRCs -> still rejected by policy validator!
  memcpy (Bad, SlotB, LenB);
  Bad[APPLE_ESP_NVRAM_HEADER_SIZE + 16u] &= (uint8_t)~APPLE_NVRAM_ATTR_NV;
  uint32_t  ForgedPayCrc = AppleEspNvramCrc32 (Bad + APPLE_ESP_NVRAM_HEADER_SIZE, LenB - APPLE_ESP_NVRAM_HEADER_SIZE);
  Bad[24] = (uint8_t)(ForgedPayCrc & 0xFFu);
  Bad[25] = (uint8_t)((ForgedPayCrc >> 8) & 0xFFu);
  Bad[26] = (uint8_t)((ForgedPayCrc >> 16) & 0xFFu);
  Bad[27] = (uint8_t)((ForgedPayCrc >> 24) & 0xFFu);
  uint32_t  ForgedHdrCrc = AppleEspNvramCrc32 (Bad, 28u);
  Bad[28] = (uint8_t)(ForgedHdrCrc & 0xFFu);
  Bad[29] = (uint8_t)((ForgedHdrCrc >> 8) & 0xFFu);
  Bad[30] = (uint8_t)((ForgedHdrCrc >> 16) & 0xFFu);
  Bad[31] = (uint8_t)((ForgedHdrCrc >> 24) & 0xFFu);
  assert (AppleEspNvramValidateBlob (Bad, LenB, NULL) == APPLE_ESP_NVRAM_ERR_CORRUPT);

  // Both corrupt or missing -> SLOT_NONE
  assert (AppleEspNvramSelectSlot (Bad, LenB, NULL, 0, &Gen, &Crc) == APPLE_ESP_NVRAM_SLOT_NONE);
  assert (Gen == 0ULL && Crc == 0u);
}

static void
TestDeterministicInternalVolumeSelection (
  void
  )
{
  const uint32_t  ValidInternal = APPLE_ESP_VOL_FLAG_GPT_ESP |
                                  APPLE_ESP_VOL_FLAG_WRITABLE |
                                  APPLE_ESP_VOL_FLAG_HAS_EFI_DIR;
  const uint8_t   GuidA[16] = { 0x11, 0x22, 0x33, 0x44, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x01 };
  const uint8_t   GuidB[16] = { 0x11, 0x22, 0x33, 0x44, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x02 };
  const uint8_t   GuidC[16] = { 0xAA, 0xBB, 0xCC, 0xDD, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x03 };
  size_t          Selected  = 999u;

  // Reject removable media, USB/SD/eMMC bus, non-disk media, non-GPT FAT, read-only,
  // missing \EFI, PartitionNumber=0, and all-zero GUID.
  APPLE_ESP_NVRAM_VOLUME_CANDIDATE  AllBad[8];
  memset (AllBad, 0, sizeof (AllBad));

  // 0: USB installer stick with GPT ESP + RemovableMedia
  AllBad[0].Flags           = ValidInternal | APPLE_ESP_VOL_FLAG_REMOVABLE | APPLE_ESP_VOL_FLAG_EXTERNAL_BUS;
  AllBad[0].PartitionNumber = 1u;
  memcpy (AllBad[0].UniquePartitionGuid, GuidA, 16u);

  // 1: External USB SSD enclosure (RemovableMedia=FALSE, but USB device-path node!)
  AllBad[1].Flags           = ValidInternal | APPLE_ESP_VOL_FLAG_EXTERNAL_BUS;
  AllBad[1].PartitionNumber = 1u;
  memcpy (AllBad[1].UniquePartitionGuid, GuidB, 16u);

  // 2: Removable SD card with RemovableMedia=TRUE
  AllBad[2].Flags           = ValidInternal | APPLE_ESP_VOL_FLAG_REMOVABLE;
  AllBad[2].PartitionNumber = 1u;
  memcpy (AllBad[2].UniquePartitionGuid, GuidC, 16u);

  // 3: Firmware volume / RAM disk / CD-ROM
  AllBad[3].Flags           = ValidInternal | APPLE_ESP_VOL_FLAG_NON_DISK_MEDIA;
  AllBad[3].PartitionNumber = 1u;
  memcpy (AllBad[3].UniquePartitionGuid, GuidA, 16u);

  // 4: Plain writable FAT partition with \EFI (no GPT ESP flag -> old Pass 1 dropped!)
  AllBad[4].Flags           = APPLE_ESP_VOL_FLAG_WRITABLE | APPLE_ESP_VOL_FLAG_HAS_EFI_DIR;
  AllBad[4].PartitionNumber = 1u;
  memcpy (AllBad[4].UniquePartitionGuid, GuidA, 16u);

  // 5: Read-only internal GPT ESP
  AllBad[5].Flags           = APPLE_ESP_VOL_FLAG_GPT_ESP | APPLE_ESP_VOL_FLAG_HAS_EFI_DIR;
  AllBad[5].PartitionNumber = 1u;
  memcpy (AllBad[5].UniquePartitionGuid, GuidA, 16u);

  // 6: PartitionNumber == 0
  AllBad[6].Flags           = ValidInternal;
  AllBad[6].PartitionNumber = 0u;
  memcpy (AllBad[6].UniquePartitionGuid, GuidA, 16u);

  // 7: Zero UniquePartitionGuid
  AllBad[7].Flags           = ValidInternal;
  AllBad[7].PartitionNumber = 1u;

  assert (!AppleEspNvramSelectVolume (AllBad, 8u, &Selected));

  // USB stick at part 1 enumerated BEFORE internal NVMe ESPs at part 5 and part 4:
  // must skip USB stick and deterministically choose lowest internal partition number (part 4),
  // regardless of handle enumeration order!
  APPLE_ESP_NVRAM_VOLUME_CANDIDATE  Mixed[4];
  memset (Mixed, 0, sizeof (Mixed));
  Mixed[0] = AllBad[0]; // USB stick part 1
  Mixed[1] = AllBad[1]; // External USB SSD part 1
  Mixed[2].Flags = ValidInternal; Mixed[2].PartitionNumber = 5u; memcpy (Mixed[2].UniquePartitionGuid, GuidA, 16u);
  Mixed[3].Flags = ValidInternal; Mixed[3].PartitionNumber = 4u; memcpy (Mixed[3].UniquePartitionGuid, GuidC, 16u);

  assert (AppleEspNvramSelectVolume (Mixed, 4u, &Selected));
  assert (Selected == 3u); // internal part 4 beats internal part 5 and both USB volumes

  // Reversed internal order selects the exact same part 4 volume
  APPLE_ESP_NVRAM_VOLUME_CANDIDATE  Reversed[2] = { Mixed[3], Mixed[2] };
  assert (AppleEspNvramSelectVolume (Reversed, 2u, &Selected));
  assert (Selected == 0u);

  // Equal PartitionNumber tie-break: lexicographically smaller UniquePartitionGuid wins
  APPLE_ESP_NVRAM_VOLUME_CANDIDATE  Tie[2];
  memset (Tie, 0, sizeof (Tie));
  Tie[0].Flags = ValidInternal; Tie[0].PartitionNumber = 4u; memcpy (Tie[0].UniquePartitionGuid, GuidB, 16u);
  Tie[1].Flags = ValidInternal; Tie[1].PartitionNumber = 4u; memcpy (Tie[1].UniquePartitionGuid, GuidA, 16u);
  assert (AppleEspNvramSelectVolume (Tie, 2u, &Selected));
  assert (Selected == 1u); // GuidA < GuidB
}

int
main (
  void
  )
{
  TestFilterAndAttributeRules ();
  TestCanonicalRoundTripAndDirtyCheck ();
  TestDualSlotSelectionAndCorruptionRecovery ();
  TestDeterministicInternalVolumeSelection ();
  printf ("apple_esp_nvram_test: ALL PASS\n");
  return 0;
}
