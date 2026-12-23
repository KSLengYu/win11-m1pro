/** @file
  Carrier AHCI disk, D1: the boards that have one and the launcher's /chosen
  handshake property (CARRIER_AHCI_ADT_PROPERTY).

  The carrier (aura) emulates an AHCI 1.3.1 HBA for a Windows guest; the
  launcher writes /chosen/aura,windows-ahci-v1 once the carrier attached a
  disk and hooked the ABAR. Little-endian, 24 or 40 bytes:
    +0x00 u64 ABAR base
    +0x08 u64 ABAR size
    +0x10 u32 GSIV (the board's AHCI SPI)
    +0x14 u32 boot: 0 = AHCI disk first, 1 = appended RAM disk first
    +0x18 u64 carrier store base   (40-byte form only)
    +0x20 u64 carrier store top    (40-byte form only, exclusive)

  Every value must equal the board's row in CarrierAhciBoardFind(); the
  store must be non-empty, 16 KiB aligned at both ends and clear of the ABAR.

  Header-only and free of UEFI services so the same code runs in
  CarrierAhciDxe, in the J804 platform drivers that read the store range
  (J804AhciHandshake.h) and in the host test
  (Tools/HostTests/CarrierAhciHandshake).

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#ifndef CARRIER_AHCI_HANDSHAKE_H_
#define CARRIER_AHCI_HANDSHAKE_H_

#define CARRIER_AHCI_ADT_PROPERTY        "aura,windows-ahci-v1"
#define CARRIER_AHCI_ADT_PROPERTY_SIZE   40
#define CARRIER_AHCI_ADT_PROPERTY_SHORT  24
#define CARRIER_AHCI_BOOT_DISK           0
#define CARRIER_AHCI_BOOT_RAMDISK        1
#define CARRIER_AHCI_STORE_ALIGN         0x4000ULL

//
// One row per board whose carrier emulates the AHCI disk. Name is the ADT
// root target-type (also matched as the prefix of the root compatible) and
// the log tag; UniqueId is what NonDiscoverablePciDeviceDxe reports through
// PciIo->GetLocation().
//
typedef struct {
  CONST CHAR8    *Name;
  UINT64         AbarBase;
  UINT64         AbarSize;
  UINT32         Gsiv;
  UINT32         UniqueId;
} CARRIER_AHCI_BOARD;

typedef struct {
  UINT64     AbarBase;
  UINT64     AbarSize;
  UINT32     Gsiv;
  UINT32     Boot;
  UINT64     StoreBase;
  UINT64     StoreTop;
  BOOLEAN    HasStore;
} CARRIER_AHCI_HANDSHAKE;

typedef enum {
  CarrierAhciHandshakeOk = 0,
  CarrierAhciHandshakeBadLength,
  CarrierAhciHandshakeBadAbar,
  CarrierAhciHandshakeBadGsiv,
  CarrierAhciHandshakeBadBoot,
  CarrierAhciHandshakeBadStore
} CARRIER_AHCI_HANDSHAKE_STATUS;

/**
  TRUE when the NUL-terminated Name equals the first Length bytes of Value
  up to its NUL (Prefix FALSE), or starts Value (Prefix TRUE). ADT strings
  carry their NUL inside Length.
**/
STATIC inline
BOOLEAN
CarrierAhciAdtStringIs (
  IN CONST CHAR8  *Value,
  IN UINTN        Length,
  IN CONST CHAR8  *Name,
  IN BOOLEAN      Prefix
  )
{
  UINTN  Index;

  if (Value == NULL) {
    return FALSE;
  }

  for (Index = 0; Name[Index] != '\0'; Index++) {
    if ((Index >= Length) || (Value[Index] != Name[Index])) {
      return FALSE;
    }
  }

  return (BOOLEAN)(Prefix || ((Index < Length) && (Value[Index] == '\0')));
}

/**
  The board row for an ADT root, from its target-type (exact) or, when that
  is missing or unknown, its compatible (prefix, e.g. "J804AP"). NULL when
  the board has no carrier AHCI disk.
**/
STATIC inline
CONST CARRIER_AHCI_BOARD *
CarrierAhciBoardFind (
  IN CONST CHAR8  *TargetType  OPTIONAL,
  IN UINTN        TargetTypeLength,
  IN CONST CHAR8  *Compatible  OPTIONAL,
  IN UINTN        CompatibleLength
  )
{
  STATIC CONST CARRIER_AHCI_BOARD  Boards[] = {
    // MacBook Pro 14" M6 (T8152); J804Windows.h J804_AHCI_BASE/SIZE, J804_GSIV_AHCI.
    { "J804", 0xF40000000ULL, 0x4000ULL, 990, 0x804A },
    // MacBook Air 15" M5 (T8142); aura's T8142 carrier AHCI SPI.
    { "J815", 0xF40000000ULL, 0x4000ULL, 972, 0x815A },
  };
  UINTN                            Index;

  for (Index = 0; Index < sizeof (Boards) / sizeof (Boards[0]); Index++) {
    if (CarrierAhciAdtStringIs (TargetType, TargetTypeLength, Boards[Index].Name, FALSE)) {
      return &Boards[Index];
    }
  }

  for (Index = 0; Index < sizeof (Boards) / sizeof (Boards[0]); Index++) {
    if (CarrierAhciAdtStringIs (Compatible, CompatibleLength, Boards[Index].Name, TRUE)) {
      return &Boards[Index];
    }
  }

  return NULL;
}

STATIC inline
UINT64
CarrierAhciLe (
  IN CONST UINT8  *Bytes,
  IN UINTN        Count
  )
{
  UINT64  Value;

  Value = 0;
  while (Count > 0) {
    Count--;
    Value = (Value << 8) | Bytes[Count];
  }

  return Value;
}

/**
  TRUE when [Base0, Top0) and [Base1, Top1) share a byte. Both ranges are
  half-open; an empty range overlaps nothing.
**/
STATIC inline
BOOLEAN
CarrierAhciRangesOverlap (
  IN UINT64  Base0,
  IN UINT64  Top0,
  IN UINT64  Base1,
  IN UINT64  Top1
  )
{
  return (BOOLEAN)((Base0 < Top0) && (Base1 < Top1) && (Base0 < Top1) && (Base1 < Top0));
}

/**
  Decode and check the property value against Board. On any failure Out is
  zeroed and nothing may be registered.
**/
STATIC inline
CARRIER_AHCI_HANDSHAKE_STATUS
CarrierAhciParseHandshake (
  IN  CONST VOID                *Value,
  IN  UINTN                     Length,
  IN  CONST CARRIER_AHCI_BOARD  *Board,
  OUT CARRIER_AHCI_HANDSHAKE    *Out
  )
{
  CONST UINT8                    *Bytes;
  CARRIER_AHCI_HANDSHAKE         Parsed;
  CARRIER_AHCI_HANDSHAKE_STATUS  Status;
  UINTN                          Index;

  for (Index = 0; Index < sizeof (*Out); Index++) {
    ((UINT8 *)Out)[Index] = 0;
  }

  if ((Value == NULL) || (Board == NULL) ||
      ((Length != CARRIER_AHCI_ADT_PROPERTY_SIZE) && (Length != CARRIER_AHCI_ADT_PROPERTY_SHORT)))
  {
    return CarrierAhciHandshakeBadLength;
  }

  Bytes            = (CONST UINT8 *)Value;
  Parsed.AbarBase  = CarrierAhciLe (Bytes + 0x00, 8);
  Parsed.AbarSize  = CarrierAhciLe (Bytes + 0x08, 8);
  Parsed.Gsiv      = (UINT32)CarrierAhciLe (Bytes + 0x10, 4);
  Parsed.Boot      = (UINT32)CarrierAhciLe (Bytes + 0x14, 4);
  Parsed.HasStore  = (BOOLEAN)(Length == CARRIER_AHCI_ADT_PROPERTY_SIZE);
  Parsed.StoreBase = Parsed.HasStore ? CarrierAhciLe (Bytes + 0x18, 8) : 0;
  Parsed.StoreTop  = Parsed.HasStore ? CarrierAhciLe (Bytes + 0x20, 8) : 0;

  if ((Parsed.AbarBase != Board->AbarBase) || (Parsed.AbarSize != Board->AbarSize)) {
    Status = CarrierAhciHandshakeBadAbar;
  } else if (Parsed.Gsiv != Board->Gsiv) {
    Status = CarrierAhciHandshakeBadGsiv;
  } else if ((Parsed.Boot != CARRIER_AHCI_BOOT_DISK) && (Parsed.Boot != CARRIER_AHCI_BOOT_RAMDISK)) {
    Status = CarrierAhciHandshakeBadBoot;
  } else if (Parsed.HasStore &&
             ((Parsed.StoreBase >= Parsed.StoreTop) ||
              ((Parsed.StoreBase & (CARRIER_AHCI_STORE_ALIGN - 1)) != 0) ||
              ((Parsed.StoreTop & (CARRIER_AHCI_STORE_ALIGN - 1)) != 0) ||
              CarrierAhciRangesOverlap (
                Parsed.StoreBase,
                Parsed.StoreTop,
                Board->AbarBase,
                Board->AbarBase + Board->AbarSize
                )))
  {
    Status = CarrierAhciHandshakeBadStore;
  } else {
    *Out = Parsed;
    return CarrierAhciHandshakeOk;
  }

  return Status;
}

#endif
