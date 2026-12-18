// SPDX-License-Identifier: BSD-2-Clause-Patent
/** @file
  J804 (T8152 / M6) Apple N1 wireless bus handoff and guarded EL2 census
  validator (NW1H v1 contract).

  Header-only and free of UEFI services so the same validation runs in
  J804N1AcpiDxe and in host unit tests.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#ifndef J804_N1_HANDOFF_H_
#define J804_N1_HANDOFF_H_

#define J804_N1_HANDOFF_PROPERTY  "aura,windows-n1-v1"
#define J804_N1_HANDOFF_BYTES     128u
#define J804_N1_ACPI_TABLE_ID     "AURA804N"
#define J804_N1_HID               "AURA8040"

#define J804_N1_MAGIC             0x4831574Eu /* "NW1H" */
#define J804_N1_VERSION           1u
#define J804_N1_FLAGS             7u
#define J804_N1_CHIP_ID           0x8152u
#define J804_N1_BOARD_ID          0x22u
#define J804_N1_PROFILE           0x32354776u /* CEN_CORE_PROFILE */

#define J804_N1_READ_REQUEST      0x4E3152443332ULL /* "N1RD32" */
#define J804_N1_READ_ACK          0x4E3141434B31ULL /* "N1ACK1" */
#define J804_N1_CAPS_ADDRESS      0x4E3143415053ULL /* "N1CAPS" */
#define J804_N1_CAP_RELINK        (1u << 0)
#define J804_N1_CAP_TLBI          (1u << 1)

#define J804_N1_ECAM_BASE         0x1CB0000000ULL
#define J804_N1_ECAM_SIZE         0x200000ULL
#define J804_N1_DART_BASE         0x388000000ULL
#define J804_N1_DART_SIZE         0x20000ULL
#define J804_N1_PORT_BASE         0x388028000ULL
#define J804_N1_PORT_SIZE         0x4000ULL
#define J804_N1_PHY_BASE          0x38F010000ULL
#define J804_N1_PHY_SIZE          0x1000ULL
#define J804_N1_PERST_BASE        0x31A00000CULL
#define J804_N1_PERST_SIZE        0x4ULL
#define J804_N1_BAR_BASE          0xB80000000ULL
#define J804_N1_BAR_SIZE          0x600000ULL

#define J804_N1_DART_PARAMS3      0x2A2A0300u /* 42-bit PA, 42-bit VA, Gen3 v3.0 */

typedef struct {
  VOID  *Context;
  INTN  (*Read32)(VOID *Context, UINT64 Address, UINT32 *Value);
} J804_N1_READER;

STATIC
UINT16
J804N1U16 (
  IN CONST UINT8  *Ptr
  )
{
  return (UINT16)(Ptr[0] | ((UINT16)Ptr[1] << 8));
}

STATIC
UINT32
J804N1U32 (
  IN CONST UINT8  *Ptr
  )
{
  return (UINT32)Ptr[0] |
         ((UINT32)Ptr[1] << 8) |
         ((UINT32)Ptr[2] << 16) |
         ((UINT32)Ptr[3] << 24);
}

STATIC
UINT64
J804N1U64 (
  IN CONST UINT8  *Ptr
  )
{
  return (UINT64)J804N1U32 (Ptr) | ((UINT64)J804N1U32 (Ptr + 4) << 32);
}

/**
  Validate the 128-byte NW1H v1 handoff record and perform the guarded EL2
  census readbacks (including N1CAPS bit 1 TLBI) for J804 (T8152 / board 0x22).

  @retval  0  Valid; authorizes installing SsdtN1 (ACPI\AURA8040).
  @retval -1  Malformed or mismatched record / identity (no HVC reads issued).
  @retval -2  Guarded EL2 HVC read failure.
  @retval -3  Hardware census or capability check rejected.
**/
STATIC
INTN
J804N1Validate (
  IN CONST VOID            *Record,
  IN UINTN                 Size,
  IN UINT32                Chip,
  IN UINT32                Board,
  IN CONST J804_N1_READER  *Reader
  )
{
  STATIC CONST UINT64  Resources[6][2] = {
    { J804_N1_ECAM_BASE,  J804_N1_ECAM_SIZE  },
    { J804_N1_DART_BASE,  J804_N1_DART_SIZE  },
    { J804_N1_PORT_BASE,  J804_N1_PORT_SIZE  },
    { J804_N1_PHY_BASE,   J804_N1_PHY_SIZE   },
    { J804_N1_PERST_BASE, J804_N1_PERST_SIZE },
    { J804_N1_BAR_BASE,   J804_N1_BAR_SIZE   },
  };
  CONST UINT8          *Bytes;
  UINT32               Value;
  UINT32               P1;
  UINT32               P3;
  UINT32               P4;
  UINTN                Index;

  Bytes = (CONST UINT8 *)Record;
  if ((Bytes == NULL) || (Size != J804_N1_HANDOFF_BYTES) ||
      (Reader == NULL) || (Reader->Read32 == NULL) ||
      (Chip != J804_N1_CHIP_ID) || (Board != J804_N1_BOARD_ID) ||
      (J804N1U32 (Bytes + 0) != J804_N1_MAGIC) ||
      (J804N1U16 (Bytes + 4) != J804_N1_VERSION) ||
      (J804N1U16 (Bytes + 6) != J804_N1_HANDOFF_BYTES) ||
      (J804N1U32 (Bytes + 8) != J804_N1_FLAGS) ||
      (J804N1U32 (Bytes + 12) != Chip) ||
      (J804N1U32 (Bytes + 16) != Board) ||
      (J804N1U32 (Bytes + 20) != J804_N1_PROFILE) ||
      (J804N1U16 (Bytes + 24) != 0x100u) ||
      (J804N1U16 (Bytes + 26) != 0x101u) ||
      (J804N1U16 (Bytes + 28) != 0x102u) ||
      (J804N1U16 (Bytes + 30) != 0u))
  {
    return -1;
  }

  for (Index = 0; Index < 6; Index++) {
    if ((J804N1U64 (Bytes + 32 + Index * 16) != Resources[Index][0]) ||
        (J804N1U64 (Bytes + 40 + Index * 16) != Resources[Index][1]))
    {
      return -1;
    }
  }

#define J804_N1_READ(Addr, Out)  do { \
    if (Reader->Read32 (Reader->Context, (Addr), &(Out)) != 0) { \
      return -2; \
    } \
  } while (0)

  /* Require EL2 Gen3 DART TLBI capability (N1CAPS bit 1). */
  J804_N1_READ (J804_N1_CAPS_ADDRESS, Value);
  if ((Value & J804_N1_CAP_TLBI) == 0) {
    return -3;
  }

  /* Endpoint access is only safe after the port confirms link-up. */
  J804_N1_READ (J804_N1_PORT_BASE + 0x208ULL, Value);
  if (((Value & 1u) == 0) || (Value == 0xFFFFFFFFu)) {
    return -3;
  }

  /* Apple Root Complex vendor/device ID: 0x106b:0x1000..0x10ff. */
  J804_N1_READ (J804_N1_ECAM_BASE, Value);
  if (((Value & 0xFFFFu) != 0x106Bu) ||
      ((Value >> 16) < 0x1000u) || ((Value >> 16) > 0x10FFu))
  {
    return -3;
  }

  /* Endpoint functions 0..2: cold ROM F0 (106b:1900/1901) + BME off. */
  for (Index = 0; Index < 3; Index++) {
    UINT64  Ecam = J804_N1_ECAM_BASE + 0x100000ULL + Index * 0x1000ULL;

    J804_N1_READ (Ecam, Value);
    if ((Index != 0) && (Value == 0xFFFFFFFFu)) {
      continue; /* Radios can appear after ROM. */
    }

    if (Index != 0) {
      if (Value != (((0x1901u + (UINT32)Index) << 16) | 0x106Bu)) {
        return -3;
      }
    } else {
      if ((Value != 0x1900106Bu) && (Value != 0x1901106Bu)) {
        return -3;
      }
    }

    J804_N1_READ (Ecam + 4ULL, Value);
    if ((Value & 4u) != 0) {
      return -3;
    }

    if ((Index == 0) && ((Value & 2u) == 0)) {
      return -3;
    }
  }

  /* Control BAR0 must be programmed at 0x80000000 (32-bit or 64-bit MMIO). */
  J804_N1_READ (J804_N1_ECAM_BASE + 0x100010ULL, Value);
  if (((Value & ~15u) != 0x80000000u) || ((Value & 1u) != 0) ||
      (((Value & 6u) != 0) && ((Value & 6u) != 4u)))
  {
    return -3;
  }

  if ((Value & 4u) != 0) {
    J804_N1_READ (J804_N1_ECAM_BASE + 0x100014ULL, Value);
    if (Value != 0) {
      return -3;
    }
  }

  /* Cold ROM stage check. */
  J804_N1_READ (J804_N1_BAR_BASE + 0x8000ULL, Value);
  if (Value != 0) {
    return -3;
  }

  /* Gen3 DART geometry, unlocked state, and clean SID0 TCR/TTBR. */
  J804_N1_READ (J804_N1_DART_BASE + 0x0ULL, P1);
  J804_N1_READ (J804_N1_DART_BASE + 0x8ULL, P3);
  J804_N1_READ (J804_N1_DART_BASE + 0xCULL, P4);
  if ((((P1 >> 24) & 15u) != 14u) ||
      (P3 != J804_N1_DART_PARAMS3) ||
      ((P4 & 511u) == 0) || ((P4 & 511u) > 256u))
  {
    return -3;
  }

  J804_N1_READ (J804_N1_DART_BASE + 0x200ULL, Value);
  if ((Value & 1u) != 0) {
    return -3;
  }

  J804_N1_READ (J804_N1_DART_BASE + 0x1000ULL, Value);
  if (Value != 0) {
    return -3;
  }

  J804_N1_READ (J804_N1_DART_BASE + 0x1400ULL, Value);
  if (Value != 0) {
    return -3;
  }

#undef J804_N1_READ
  return 0;
}

#endif
