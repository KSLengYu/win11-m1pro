/** @file
  Aurora CSM - Legacy PC/AT BIOS CSM Runtime (Module E).

  Manages VGA/BIOS ROM placement, IVT/BDA/EBDA initialization, El Torito
  ISO-9660 boot catalog parsing (both BIOS 0x00 and UEFI 0xEF entries),
  Legacy BIOS boot loading, and real-mode INT 09h/11h/12h/13h/14h/15h/16h/
  18h/19h/1Ah (including EDD 3.0, El Torito 4Bh, E820, PCI BIOS 2.1) services.

  Copyright (c) 2026 Aurora Silicon
  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include "AuroraCsmMachine.h"
#include "AuroraCsmVgaRom.h"
#include "AuroraCsmBiosRom.h"

// ---------------------------------------------------------------------------
// Internal Real-Mode Stack / Register Helpers
// ---------------------------------------------------------------------------
static CSM_U64
BiosStackLinear(CSM_MACHINE *M)
{
  CSM_CPU_STATE *Cpu = CsmCurCpu(M);
  return Cpu->Seg[X86_SEG_SS].Base + (Cpu->Regs[X86_RSP] & 0xFFFFu);
}

static CSM_U32
BiosGetEax(CSM_MACHINE *M)
{
  CSM_CPU_STATE *Cpu = CsmCurCpu(M);
  CSM_U16 SavedAx = CsmPhysRead16(M, BiosStackLinear(M));
  return (CSM_U32)((Cpu->Regs[X86_RAX] & 0xFFFF0000ULL) | (CSM_U64)SavedAx);
}

static CSM_U16
BiosGetAx(CSM_MACHINE *M)
{
  return CsmPhysRead16(M, BiosStackLinear(M));
}

static void
BiosSetAx(CSM_MACHINE *M, CSM_U16 Val)
{
  CSM_CPU_STATE *Cpu = CsmCurCpu(M);
  CsmPhysWrite16(M, BiosStackLinear(M), Val);
  Cpu->Regs[X86_RAX] = (Cpu->Regs[X86_RAX] & ~0xFFFFULL) | (CSM_U64)Val;
}

static void
BiosSetAh(CSM_MACHINE *M, CSM_U8 Ah)
{
  CSM_U16 Ax = BiosGetAx(M);
  Ax = (CSM_U16)((Ax & 0x00FFu) | ((CSM_U16)Ah << 8));
  BiosSetAx(M, Ax);
}

static void
BiosSetAl(CSM_MACHINE *M, CSM_U8 Al)
{
  CSM_U16 Ax = BiosGetAx(M);
  Ax = (CSM_U16)((Ax & 0xFF00u) | (CSM_U16)Al);
  BiosSetAx(M, Ax);
}

static void
BiosSetEax(CSM_MACHINE *M, CSM_U32 Val)
{
  CSM_CPU_STATE *Cpu = CsmCurCpu(M);
  CsmPhysWrite16(M, BiosStackLinear(M), (CSM_U16)(Val & 0xFFFFu));
  Cpu->Regs[X86_RAX] = (CSM_U64)Val;
}

static void
BiosSetIretFlag(CSM_MACHINE *M, CSM_U16 Mask, CSM_BOOL Set)
{
  CSM_U64 FlagsAddr = BiosStackLinear(M) + 6u;
  CSM_U16 Flags = CsmPhysRead16(M, FlagsAddr);
  if (Set) {
    Flags |= Mask;
  } else {
    Flags &= (CSM_U16)(~Mask);
  }
  CsmPhysWrite16(M, FlagsAddr, Flags);
}

static CSM_U64
BiosRealAddr(CSM_MACHINE *M, X86_SEG_ID Seg, CSM_U16 Off)
{
  return CsmCurCpu(M)->Seg[Seg].Base + (CSM_U64)Off;
}

static CSM_U8
BiosToBcd(CSM_U8 Val)
{
  return (CSM_U8)(((Val / 10u) << 4) | (Val % 10u));
}

static void
BiosSetIvt(CSM_MACHINE *M, CSM_U8 Vec, CSM_U16 Seg, CSM_U16 Off)
{
  CSM_U64 Addr = (CSM_U64)Vec * 4u;
  CsmPhysWrite16(M, Addr, Off);
  CsmPhysWrite16(M, Addr + 2u, Seg);
}

// ---------------------------------------------------------------------------
// Set-1 PS/2 Scancode -> ASCII Translation & BIOS Keyboard Ring Buffer
// ---------------------------------------------------------------------------
static const CSM_U8 gScancodeNormal[128] = {
  0x00, 0x1B, '1',  '2',  '3',  '4',  '5',  '6',  '7',  '8',  '9',  '0',  '-',  '=',  0x08, 0x09,
  'q',  'w',  'e',  'r',  't',  'y',  'u',  'i',  'o',  'p',  '[',  ']',  0x0D, 0x00, 'a',  's',
  'd',  'f',  'g',  'h',  'j',  'k',  'l',  ';',  '\'', '`',  0x00, '\\', 'z',  'x',  'c',  'v',
  'b',  'n',  'm',  ',',  '.',  '/',  0x00, '*',  0x00, ' ',  0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, '7',  '8',  '9',  '-',  '4',  '5',  '6',  '+',  '1',
  '2',  '3',  '0',  '.',  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00
};

static const CSM_U8 gScancodeShift[128] = {
  0x00, 0x1B, '!',  '@',  '#',  '$',  '%',  '^',  '&',  '*',  '(',  ')',  '_',  '+',  0x08, 0x09,
  'Q',  'W',  'E',  'R',  'T',  'Y',  'U',  'I',  'O',  'P',  '{',  '}',  0x0D, 0x00, 'A',  'S',
  'D',  'F',  'G',  'H',  'J',  'K',  'L',  ':',  '"',  '~',  0x00, '|',  'Z',  'X',  'C',  'V',
  'B',  'N',  'M',  '<',  '>',  '?',  0x00, '*',  0x00, ' ',  0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, '7',  '8',  '9',  '-',  '4',  '5',  '6',  '+',  '1',
  '2',  '3',  '0',  '.',  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00
};

static void
BiosPushKey(CSM_MACHINE *M, CSM_U16 KeyWord)
{
  // Mirror into M->Bios.KeyQueue
  if (M->Bios.KeyCount < 64u) {
    M->Bios.KeyQueue[M->Bios.KeyTail] = KeyWord;
    M->Bios.KeyTail = (M->Bios.KeyTail + 1u) & 63u;
    M->Bios.KeyCount++;
  }

  // Push into BDA keyboard ring buffer (0x041E..0x043D)
  CSM_U16 BufStart = CsmPhysRead16(M, CSM_GPA_BDA_BASE + 0x80u);
  CSM_U16 BufEnd   = CsmPhysRead16(M, CSM_GPA_BDA_BASE + 0x82u);
  CSM_U16 Head     = CsmPhysRead16(M, CSM_GPA_BDA_BASE + 0x1Au);
  CSM_U16 Tail     = CsmPhysRead16(M, CSM_GPA_BDA_BASE + 0x1Cu);

  if (BufStart < 0x1Eu || BufEnd <= BufStart || BufEnd > 0x100u) {
    BufStart = 0x1Eu;
    BufEnd   = 0x3Eu;
  }
  if (Tail < BufStart || Tail >= BufEnd) {
    Tail = BufStart;
  }
  CSM_U16 NextTail = (CSM_U16)(Tail + 2u);
  if (NextTail >= BufEnd) {
    NextTail = BufStart;
  }
  if (NextTail != Head) {
    CsmPhysWrite16(M, CSM_GPA_BDA_BASE + Tail, KeyWord);
    CsmPhysWrite16(M, CSM_GPA_BDA_BASE + 0x1Cu, NextTail);
  }
}

static void
BiosProcessScancode(CSM_MACHINE *M, CSM_U8 Sc)
{
  CSM_U8 Shift = CsmPhysRead8(M, CSM_GPA_BDA_BASE + 0x17u);
  CSM_U8 Ext   = CsmPhysRead8(M, CSM_GPA_BDA_BASE + 0x18u);

  if (Sc == 0xE0u || Sc == 0xE1u) {
    return;
  }

  CSM_BOOL Break = (Sc & 0x80u) != 0u;
  CSM_U8 Code = (CSM_U8)(Sc & 0x7Fu);

  // Track modifier keys in BDA 0x0417 / 0x0418
  switch (Code) {
    case 0x2Au:  // Left Shift
      if (Break) Shift &= (CSM_U8)~0x02u; else Shift |= 0x02u;
      CsmPhysWrite8(M, CSM_GPA_BDA_BASE + 0x17u, Shift);
      return;
    case 0x36u:  // Right Shift
      if (Break) Shift &= (CSM_U8)~0x01u; else Shift |= 0x01u;
      CsmPhysWrite8(M, CSM_GPA_BDA_BASE + 0x17u, Shift);
      return;
    case 0x1Du:  // Ctrl
      if (Break) { Shift &= (CSM_U8)~0x04u; Ext &= (CSM_U8)~0x01u; }
      else       { Shift |= 0x04u;          Ext |= 0x01u; }
      CsmPhysWrite8(M, CSM_GPA_BDA_BASE + 0x17u, Shift);
      CsmPhysWrite8(M, CSM_GPA_BDA_BASE + 0x18u, Ext);
      return;
    case 0x38u:  // Alt
      if (Break) { Shift &= (CSM_U8)~0x08u; Ext &= (CSM_U8)~0x02u; }
      else       { Shift |= 0x08u;          Ext |= 0x02u; }
      CsmPhysWrite8(M, CSM_GPA_BDA_BASE + 0x17u, Shift);
      CsmPhysWrite8(M, CSM_GPA_BDA_BASE + 0x18u, Ext);
      return;
    case 0x3Au:  // Caps Lock
      if (!Break) {
        Shift ^= 0x40u;
        CsmPhysWrite8(M, CSM_GPA_BDA_BASE + 0x17u, Shift);
      }
      return;
    default:
      break;
  }

  if (Break) {
    return;
  }

  CSM_BOOL Shifted = (Shift & 0x03u) != 0u;
  CSM_U8 Ascii = Shifted ? gScancodeShift[Code] : gScancodeNormal[Code];
  if ((Shift & 0x40u) != 0u) {
    if (Ascii >= 'a' && Ascii <= 'z') {
      Ascii = (CSM_U8)(Ascii - 'a' + 'A');
    } else if (Ascii >= 'A' && Ascii <= 'Z') {
      Ascii = (CSM_U8)(Ascii - 'A' + 'a');
    }
  }
  if ((Shift & 0x04u) != 0u && Ascii >= 0x40u && Ascii <= 0x7Fu) {
    Ascii = (CSM_U8)(Ascii & 0x1Fu);
  }
  if ((Shift & 0x08u) != 0u) {
    Ascii = 0x00u;
  }

  BiosPushKey(M, (CSM_U16)(((CSM_U16)Code << 8) | (CSM_U16)Ascii));
}

static void
BiosDrainPs2Keys(CSM_MACHINE *M)
{
  // If keyboard bytes sit in PS/2 output buffer while IRQ1 was masked, translate them
  for (CSM_U32 i = 0; i < 16u; i++) {
    CSM_U8 Sts = (CSM_U8)CsmIoRead(M, 0x64u, 1u);
    if ((Sts & 0x01u) == 0u || (Sts & 0x20u) != 0u) {
      break;
    }
    CSM_U8 Sc = (CSM_U8)CsmIoRead(M, 0x60u, 1u);
    BiosProcessScancode(M, Sc);
  }
}

static CSM_BOOL
BiosGetKey(CSM_MACHINE *M, CSM_BOOL Consume, CSM_U16 *OutKey)
{
  // Prefer BDA keyboard ring buffer if non-empty
  CSM_U16 BufStart = CsmPhysRead16(M, CSM_GPA_BDA_BASE + 0x80u);
  CSM_U16 BufEnd   = CsmPhysRead16(M, CSM_GPA_BDA_BASE + 0x82u);
  CSM_U16 Head     = CsmPhysRead16(M, CSM_GPA_BDA_BASE + 0x1Au);
  CSM_U16 Tail     = CsmPhysRead16(M, CSM_GPA_BDA_BASE + 0x1Cu);

  if (BufStart < 0x1Eu || BufEnd <= BufStart || BufEnd > 0x100u) {
    BufStart = 0x1Eu;
    BufEnd   = 0x3Eu;
  }

  if (Head == Tail && M->Bios.KeyCount == 0u) {
    BiosDrainPs2Keys(M);
    Head = CsmPhysRead16(M, CSM_GPA_BDA_BASE + 0x1Au);
    Tail = CsmPhysRead16(M, CSM_GPA_BDA_BASE + 0x1Cu);
  }

  if (Head != Tail && Head >= BufStart && Head < BufEnd) {
    CSM_U16 Key = CsmPhysRead16(M, CSM_GPA_BDA_BASE + Head);
    if (Consume) {
      CSM_U16 NextHead = (CSM_U16)(Head + 2u);
      if (NextHead >= BufEnd) {
        NextHead = BufStart;
      }
      CsmPhysWrite16(M, CSM_GPA_BDA_BASE + 0x1Au, NextHead);
      if (M->Bios.KeyCount > 0u) {
        M->Bios.KeyHead = (M->Bios.KeyHead + 1u) & 63u;
        M->Bios.KeyCount--;
      }
    }
    *OutKey = Key;
    return CSM_TRUE;
  }

  if (M->Bios.KeyCount > 0u) {
    CSM_U16 Key = M->Bios.KeyQueue[M->Bios.KeyHead];
    if (Consume) {
      M->Bios.KeyHead = (M->Bios.KeyHead + 1u) & 63u;
      M->Bios.KeyCount--;
    }
    *OutKey = Key;
    return CSM_TRUE;
  }

  return CSM_FALSE;
}

// ---------------------------------------------------------------------------
// El Torito ISO-9660 Boot Catalog Parser
// ---------------------------------------------------------------------------
static void
BiosParseElTorito(CSM_MACHINE *M)
{
  if (!M->Host.ReadDisk || M->Bios.CdSizeBytes < 2048ULL * 18ULL) {
    return;
  }

  CSM_U8 Sec[2048];
  CSM_U32 CatalogLba = 0;

  // Scan Primary/Boot Volume Descriptors starting at sector 16
  for (CSM_U32 Lba = 16u; Lba < 32u; Lba++) {
    if (!M->Host.ReadDisk(M->Host.Ctx, CSM_DRIVE_CDROM, (CSM_U64)Lba * 2048ULL, 2048u, Sec)) {
      break;
    }
    if (Sec[0] == 0xFFu) {
      break;  // Volume Descriptor Set Terminator
    }
    if (Sec[0] == 0x00u &&
        CsmCmpMem(Sec + 1, "CD001", 5) == 0 &&
        Sec[6] == 0x01u &&
        CsmCmpMem(Sec + 7, "EL TORITO SPECIFICATION", 23) == 0) {
      CatalogLba = CsmReadLe32(Sec + 0x47);
      break;
    }
  }

  if (CatalogLba == 0u || (CSM_U64)CatalogLba * 2048ULL + 2048ULL > M->Bios.CdSizeBytes) {
    return;
  }

  if (!M->Host.ReadDisk(M->Host.Ctx, CSM_DRIVE_CDROM, (CSM_U64)CatalogLba * 2048ULL, 2048u, Sec)) {
    return;
  }

  // Validate El Torito Validation Entry (offset 0, 32 bytes)
  if (Sec[0] != 0x01u || Sec[30] != 0x55u || Sec[31] != 0xAAu) {
    return;
  }
  CSM_U16 Sum = 0;
  for (CSM_U32 i = 0; i < 32u; i += 2u) {
    Sum = (CSM_U16)(Sum + CsmReadLe16(Sec + i));
  }
  if (Sum != 0u) {
    return;
  }

  CSM_U8 DefaultPlatform = Sec[1];

  // Initial / Default Entry at offset 32
  const CSM_U8 *Def = Sec + 32;
  if (Def[0] == 0x88u) {
    CSM_U8  MediaType  = (CSM_U8)(Def[1] & 0x0Fu);
    CSM_U16 LoadSeg    = CsmReadLe16(Def + 2);
    CSM_U16 SecCount   = CsmReadLe16(Def + 6);
    CSM_U32 LoadRba    = CsmReadLe32(Def + 8);
    if (DefaultPlatform == 0x00u) {
      M->Bios.ElToritoMediaType   = MediaType;
      M->Bios.ElToritoLoadSeg     = (LoadSeg != 0u) ? LoadSeg : 0x07C0u;
      M->Bios.ElToritoBootSectors = (SecCount != 0u) ? SecCount : 4u;
      M->Bios.ElToritoBootLba     = LoadRba;
    } else if (DefaultPlatform == 0xEFu) {
      M->Bios.ElToritoEfiLba      = LoadRba;
      M->Bios.ElToritoEfiSectors  = SecCount;
    }
  }

  // Walk Section Headers & Section Entries starting at offset 64
  CSM_U32 Off = 64u;
  while (Off + 32u <= 2048u) {
    const CSM_U8 *Hdr = Sec + Off;
    if (Hdr[0] != 0x90u && Hdr[0] != 0x91u) {
      break;
    }
    CSM_BOOL IsLast       = (Hdr[0] == 0x91u);
    CSM_U8   SecPlatform  = Hdr[1];
    CSM_U16  NumEntries   = CsmReadLe16(Hdr + 2);
    Off += 32u;

    for (CSM_U16 e = 0; e < NumEntries && Off + 32u <= 2048u; e++) {
      const CSM_U8 *Ent = Sec + Off;
      Off += 32u;

      if (Ent[0] == 0x88u) {
        CSM_U8  MediaType = (CSM_U8)(Ent[1] & 0x0Fu);
        CSM_U16 LoadSeg   = CsmReadLe16(Ent + 2);
        CSM_U16 SecCount  = CsmReadLe16(Ent + 6);
        CSM_U32 LoadRba   = CsmReadLe32(Ent + 8);

        if (SecPlatform == 0x00u && M->Bios.ElToritoBootLba == 0u) {
          M->Bios.ElToritoMediaType   = MediaType;
          M->Bios.ElToritoLoadSeg     = (LoadSeg != 0u) ? LoadSeg : 0x07C0u;
          M->Bios.ElToritoBootSectors = (SecCount != 0u) ? SecCount : 4u;
          M->Bios.ElToritoBootLba     = LoadRba;
        } else if (SecPlatform == 0xEFu && M->Bios.ElToritoEfiLba == 0u) {
          M->Bios.ElToritoEfiLba      = LoadRba;
          M->Bios.ElToritoEfiSectors  = SecCount;
        }
      }

      // Skip any Section Entry Extensions (indicator 0x44)
      while (Off + 32u <= 2048u && Sec[Off] == 0x44u) {
        Off += 32u;
      }
    }

    if (IsLast) {
      break;
    }
  }

  if (M->Bios.ElToritoBootLba != 0u || M->Bios.ElToritoEfiLba != 0u) {
    CsmLogMsg(M, "[BIOS] El Torito: BIOS LBA=%u (%u secs, seg=0x%04x) EFI LBA=%u (%u secs)\n",
              M->Bios.ElToritoBootLba, M->Bios.ElToritoBootSectors, M->Bios.ElToritoLoadSeg,
              M->Bios.ElToritoEfiLba, M->Bios.ElToritoEfiSectors);
  }
}

// ---------------------------------------------------------------------------
// IVT / BDA / EBDA Setup Helper
// ---------------------------------------------------------------------------
static void
BiosInitTables(CSM_MACHINE *M)
{
  // 1. Initialize all 256 IVT entries to default dummy IRET
  for (CSM_U32 v = 0; v < 256u; v++) {
    BiosSetIvt(M, (CSM_U8)v, 0xF000u, CSM_BIOSROM_INT_DUMMY_IRET);
  }

  // Install hardware IRQ & BIOS service vectors
  BiosSetIvt(M, 0x08u, 0xF000u, CSM_BIOSROM_INT08_ENTRY);
  BiosSetIvt(M, 0x09u, 0xF000u, CSM_BIOSROM_INT09_ENTRY);
  for (CSM_U8 v = 0x0Au; v <= 0x0Fu; v++) {
    BiosSetIvt(M, v, 0xF000u, CSM_BIOSROM_IRQ_MASTER_EOI);
  }

  BiosSetIvt(M, 0x10u, 0xC000u, CSM_VGAROM_INT10_OFFSET);
  BiosSetIvt(M, 0x11u, 0xF000u, CSM_BIOSROM_INT11_ENTRY);
  BiosSetIvt(M, 0x12u, 0xF000u, CSM_BIOSROM_INT12_ENTRY);
  BiosSetIvt(M, 0x13u, 0xF000u, CSM_BIOSROM_INT13_ENTRY);
  BiosSetIvt(M, 0x14u, 0xF000u, CSM_BIOSROM_INT14_ENTRY);
  BiosSetIvt(M, 0x15u, 0xF000u, CSM_BIOSROM_INT15_ENTRY);
  BiosSetIvt(M, 0x16u, 0xF000u, CSM_BIOSROM_INT16_ENTRY);
  BiosSetIvt(M, 0x18u, 0xF000u, CSM_BIOSROM_INT18_ENTRY);
  BiosSetIvt(M, 0x19u, 0xF000u, CSM_BIOSROM_INT19_ENTRY);
  BiosSetIvt(M, 0x1Au, 0xF000u, CSM_BIOSROM_INT1A_ENTRY);
  BiosSetIvt(M, 0x1Cu, 0xF000u, CSM_BIOSROM_INT1C_ENTRY);

  BiosSetIvt(M, 0x70u, 0xF000u, CSM_BIOSROM_INT70_ENTRY);
  for (CSM_U8 v = 0x71u; v <= 0x77u; v++) {
    BiosSetIvt(M, v, 0xF000u, CSM_BIOSROM_IRQ_SLAVE_EOI);
  }

  // 2. Initialize BDA (0x0400..0x04FF)
  CSM_U8 Zero256[256];
  CsmZeroMem(Zero256, sizeof(Zero256));
  CsmPhysWrite(M, CSM_GPA_BDA_BASE, sizeof(Zero256), Zero256);

  CsmPhysWrite16(M, CSM_GPA_BDA_BASE + 0x00u, 0x03F8u);                        // COM1
  CsmPhysWrite16(M, CSM_GPA_BDA_BASE + 0x0Eu, (CSM_U16)(CSM_GPA_EBDA_BASE >> 4)); // EBDA seg
  CsmPhysWrite16(M, CSM_GPA_BDA_BASE + 0x10u, 0x0027u);                        // Equipment word
  CsmPhysWrite16(M, CSM_GPA_BDA_BASE + 0x13u, 639u);                           // Base RAM KiB
  CsmPhysWrite16(M, CSM_GPA_BDA_BASE + 0x1Au, 0x001Eu);                        // KbdBufHead
  CsmPhysWrite16(M, CSM_GPA_BDA_BASE + 0x1Cu, 0x001Eu);                        // KbdBufTail
  CsmPhysWrite8 (M, CSM_GPA_BDA_BASE + 0x49u, 0x03u);                          // VideoMode 03h
  CsmPhysWrite16(M, CSM_GPA_BDA_BASE + 0x4Au, 80u);                            // ScreenCols
  CsmPhysWrite16(M, CSM_GPA_BDA_BASE + 0x4Cu, 0x1000u);                        // VideoPageSize
  CsmPhysWrite16(M, CSM_GPA_BDA_BASE + 0x60u, 0x0607u);                        // CursorShape
  CsmPhysWrite8 (M, CSM_GPA_BDA_BASE + 0x62u, 0x00u);                          // ActivePage
  CsmPhysWrite16(M, CSM_GPA_BDA_BASE + 0x63u, 0x03D4u);                        // CrtcPort
  CsmPhysWrite8 (M, CSM_GPA_BDA_BASE + 0x75u, (M->Bios.HddSizeBytes > 0u) ? 1u : 0u);
  CsmPhysWrite16(M, CSM_GPA_BDA_BASE + 0x80u, 0x001Eu);                        // KbdBufStart
  CsmPhysWrite16(M, CSM_GPA_BDA_BASE + 0x82u, 0x003Eu);                        // KbdBufEnd
  CsmPhysWrite8 (M, CSM_GPA_BDA_BASE + 0x84u, 24u);                            // ScreenRows - 1
  CsmPhysWrite16(M, CSM_GPA_BDA_BASE + 0x85u, 16u);                            // CharHeight
  CsmPhysWrite8 (M, CSM_GPA_BDA_BASE + 0x87u, 0x60u);
  CsmPhysWrite8 (M, CSM_GPA_BDA_BASE + 0x88u, 0x09u);
  CsmPhysWrite8 (M, CSM_GPA_BDA_BASE + 0x89u, 0x51u);
  CsmPhysWrite8 (M, CSM_GPA_BDA_BASE + 0x8Au, 0x0Bu);
  CsmPhysWrite16(M, CSM_GPA_BDA_BASE + 0xF0u, 0x0003u);                        // Current VBE mode
  CsmPhysWrite8 (M, CSM_GPA_BDA_BASE + 0xF2u, 6u);                             // DAC width

  // 3. Initialize 1 KiB EBDA at 0x9FC00
  for (CSM_U32 off = 0; off < 1024u; off += 256u) {
    CsmPhysWrite(M, CSM_GPA_EBDA_BASE + off, 256u, Zero256);
  }
  CsmPhysWrite8(M, CSM_GPA_EBDA_BASE, 1u);  // EBDA size = 1 KiB

  // 4. Clear legacy VGA 80x25 text buffer at 0xB8000
  for (CSM_U32 i = 0; i < 2000u; i++) {
    CsmPhysWrite16(M, 0x000B8000ULL + (CSM_U64)i * 2u, 0x0720u);
  }
}

// ---------------------------------------------------------------------------
// Public: CsmBiosInit
// ---------------------------------------------------------------------------
CSM_BOOL
CsmBiosInit(CSM_MACHINE *M)
{
  if (!M || !M->Ram || !M->VgaRom || !M->BiosRom) {
    return CSM_FALSE;
  }

  // Copy 16-bit VGA/VBE Option ROM (0xC0000) & Legacy BIOS ROM (0xF0000)
  CsmZeroMem(M->VgaRom, CSM_GPA_VGAROM_SIZE);
  CsmCopyMem(M->VgaRom, gAuroraCsmVgaRom, CSM_VGAROM_IMAGE_SIZE);

  CsmZeroMem(M->BiosRom, CSM_GPA_BIOS_SIZE);
  CsmCopyMem(M->BiosRom + CSM_BIOSROM_LOAD_OFFSET, gAuroraCsmBiosRom, CSM_BIOSROM_IMAGE_SIZE);

  CsmZeroMem(&M->Bios, sizeof(M->Bios));
  if (M->Host.GetDiskSize) {
    M->Bios.CdSizeBytes  = M->Host.GetDiskSize(M->Host.Ctx, CSM_DRIVE_CDROM);
    M->Bios.HddSizeBytes = M->Host.GetDiskSize(M->Host.Ctx, CSM_DRIVE_HDD);
  }

  BiosInitTables(M);
  BiosParseElTorito(M);

  // Build Legacy PXE 2.1 Option ROM (0xC8000..0xC9FFF, PCIR + $PnP + PXENV+ + !PXE)
  if (!M->Host.DisablePxe && !M->Host.DisableNic) {
    CsmPxeInit(&M->Pxe, &M->Host.Net, CSM_PXE_ARCH_BIOS_X86);
    CsmPxeBuildOptionRom(&M->Pxe, M->Ram + CSM_GPA_PXEROM_BASE,
                         (CSM_U32)CSM_GPA_PXEROM_SIZE,
                         (CSM_U16)(CSM_GPA_PXEROM_BASE >> 4));
    CsmSmcNotifyWrite(M, CSM_GPA_PXEROM_BASE, (CSM_U32)CSM_GPA_PXEROM_SIZE);
  }
  return CSM_TRUE;
}

CSM_BOOL
CsmBiosPreparePxeBoot(CSM_MACHINE *M, const CSM_U8 *NbpBuf, CSM_U32 NbpLen)
{
  if (!M || !M->Ram || !NbpBuf || NbpLen == 0u ||
      0x7C00ULL + (CSM_U64)NbpLen > CSM_GPA_LOW_MEM_END) {
    return CSM_FALSE;
  }

  // Refresh Legacy PXE Option ROM at 0xC8000 with live cached DHCP DISCOVER & ACK packets
  CsmPxeBuildOptionRom(&M->Pxe, M->Ram + CSM_GPA_PXEROM_BASE,
                       (CSM_U32)CSM_GPA_PXEROM_SIZE,
                       (CSM_U16)(CSM_GPA_PXEROM_BASE >> 4));
  CsmSmcNotifyWrite(M, CSM_GPA_PXEROM_BASE, (CSM_U32)CSM_GPA_PXEROM_SIZE);

  // Load Legacy x86 Network Bootstrap Program (NBP) at 0000:7C00
  CsmPhysWrite(M, 0x7C00ULL, NbpLen, NbpBuf);
  CsmSmcNotifyWrite(M, 0x7C00ULL, NbpLen);

  // PXE 2.1 Spec Section 4.4.5 Real-Mode Entry State:
  //   CS:IP = 0000:7C00
  //   ES:BX = RomSeg:PxenvPlusOff (PXENV+ structure)
  //   [SS:SP+4] = far pointer to !PXE structure (Off16, Seg16)
  CsmCpuReset(M);
  M->Cpu.A20Enabled = 1u;
  CsmLoadSegment(M, X86_SEG_DS, 0x0000u);
  CsmLoadSegment(M, X86_SEG_ES, M->Pxe.RomSeg);
  CsmLoadSegment(M, X86_SEG_FS, 0x0000u);
  CsmLoadSegment(M, X86_SEG_GS, 0x0000u);
  CsmLoadSegment(M, X86_SEG_SS, 0x0000u);
  CsmLoadSegment(M, X86_SEG_CS, 0x0000u);
  M->Cpu.Rip           = 0x7C00ULL;
  M->Cpu.Regs[X86_RSP] = 0x7BF0ULL;
  M->Cpu.Regs[X86_RBX] = (CSM_U64)M->Pxe.PxenvPlusOff;
  M->Cpu.Regs[X86_RDX] = 0x0000ULL;
  M->Cpu.Rflags        = 0x00000202ULL;
  CsmPhysWrite16(M, 0x7BF0ULL + 0u, 0x0000u);
  CsmPhysWrite16(M, 0x7BF0ULL + 2u, 0x0000u);
  CsmPhysWrite16(M, 0x7BF0ULL + 4u, M->Pxe.BangPxeOff);
  CsmPhysWrite16(M, 0x7BF0ULL + 6u, M->Pxe.RomSeg);
  CsmCpuUpdateMode(&M->Cpu);

  CsmLogMsg(M, "[PXE-BIOS] Booting NBP '%s' (%u bytes) -> 0000:7C00 (PXENV+ %04x:%04x, !PXE %04x:%04x, IP=%u.%u.%u.%u)\n",
            M->Pxe.BootFile, NbpLen,
            M->Pxe.RomSeg, M->Pxe.PxenvPlusOff,
            M->Pxe.RomSeg, M->Pxe.BangPxeOff,
            (M->Pxe.ClientIp >> 24) & 0xFFu, (M->Pxe.ClientIp >> 16) & 0xFFu,
            (M->Pxe.ClientIp >> 8)  & 0xFFu,  M->Pxe.ClientIp        & 0xFFu);
  return CSM_TRUE;
}

// ---------------------------------------------------------------------------
// Public: CsmBiosPrepareBoot
// ---------------------------------------------------------------------------
CSM_BOOL
CsmBiosPrepareBoot(CSM_MACHINE *M)
{
  if (!M || !M->Ram || !M->Host.ReadDisk) {
    return CSM_FALSE;
  }

  CSM_U16 BootCs  = 0x0000u;
  CSM_U16 BootIp  = 0x7C00u;
  CSM_U8  BootDrv = 0x80u;
  CSM_BOOL Loaded = CSM_FALSE;

  // 0. If user prioritized USB or SATA HDD first (BootDeviceOrder 2 or 3), try HDD MBR before CD-ROM!
  if ((M->Host.BootDeviceOrder == 2u || M->Host.BootDeviceOrder == 3u) &&
      M->Bios.HddSizeBytes >= 512u) {
    CSM_U8 Mbr[512];
    if (M->Host.ReadDisk(M->Host.Ctx, CSM_DRIVE_HDD, 0ULL, 512u, Mbr) &&
        Mbr[510] == 0x55u && Mbr[511] == 0xAAu) {
      CsmPhysWrite(M, 0x7C00ULL, 512u, Mbr);
      M->Bios.BootFromCd = CSM_FALSE;
      M->Bios.BootDrive  = 0x80u;
      BootCs  = 0x0000u;
      BootIp  = 0x7C00u;
      BootDrv = 0x80u;
      Loaded  = CSM_TRUE;
      CsmLogMsg(M, "[BIOS] Loaded priority USB/HDD MBR -> 0000:7C00 DL=0x80\n");
    }
  }

  // 1. El Torito BIOS boot image on CD-ROM (No-Emulation, Floppy Emulation 1.2/1.44/2.88M, or HDD Emulation)
  if (!Loaded && M->Bios.ElToritoBootLba != 0u && M->Bios.CdSizeBytes > 0u) {
    CSM_U8  Media    = M->Bios.ElToritoMediaType;
    CSM_U16 LoadSeg  = (M->Bios.ElToritoLoadSeg != 0u) ? M->Bios.ElToritoLoadSeg : 0x07C0u;
    CSM_U16 Sectors  = (Media >= 1u && Media <= 4u) ? 1u
                       : ((M->Bios.ElToritoBootSectors != 0u) ? M->Bios.ElToritoBootSectors : 4u);
    CSM_U64 LoadPhys = ((CSM_U64)LoadSeg) << 4;
    CSM_U32 LoadLen  = (CSM_U32)Sectors * 512u;
    CSM_U64 IsoOff   = (CSM_U64)M->Bios.ElToritoBootLba * 2048ULL;

    if (LoadPhys + LoadLen <= CSM_GPA_LOW_MEM_END &&
        IsoOff + LoadLen <= M->Bios.CdSizeBytes &&
        M->Host.ReadDisk(M->Host.Ctx, CSM_DRIVE_CDROM, IsoOff, LoadLen, M->Ram + LoadPhys)) {
      CsmSmcNotifyWrite(M, LoadPhys, LoadLen);
      M->Bios.BootFromCd = CSM_TRUE;
      if (Media >= 1u && Media <= 3u) {
        // El Torito 1.2M / 1.44M / 2.88M Floppy Emulation (MS-DOS / FreeDOS / Win3.1 / Win9x boot CDs!)
        M->Bios.BootDrive = 0x00u;
        BootDrv = 0x00u;
      } else if (Media == 4u) {
        // El Torito Hard Disk Emulation
        M->Bios.BootDrive = 0x80u;
        BootDrv = 0x80u;
      } else {
        M->Bios.BootDrive = 0xE0u;
        BootDrv = 0xE0u;
      }
      if (LoadSeg == 0x07C0u) {
        BootCs = 0x0000u;
        BootIp = 0x7C00u;
      } else {
        BootCs = LoadSeg;
        BootIp = 0x0000u;
      }
      Loaded = CSM_TRUE;
      CsmLogMsg(M, "[BIOS] Loaded El Torito boot image: LBA=%u media=%u len=%u -> 0x%llx (%04x:%04x) DL=0x%02x\n",
                M->Bios.ElToritoBootLba, Media, LoadLen, (unsigned long long)LoadPhys, BootCs, BootIp, BootDrv);
    }
  }

  // 2. HDD MBR (sector 0 with 0x55 0xAA)
  if (!Loaded && M->Bios.HddSizeBytes >= 512u) {
    CSM_U8 Mbr[512];
    if (M->Host.ReadDisk(M->Host.Ctx, CSM_DRIVE_HDD, 0ULL, 512u, Mbr) &&
        Mbr[510] == 0x55u && Mbr[511] == 0xAAu) {
      CsmPhysWrite(M, 0x7C00ULL, 512u, Mbr);
      M->Bios.BootFromCd = CSM_FALSE;
      M->Bios.BootDrive  = 0x80u;
      BootCs  = 0x0000u;
      BootIp  = 0x7C00u;
      BootDrv = 0x80u;
      Loaded  = CSM_TRUE;
      CsmLogMsg(M, "[BIOS] Loaded HDD MBR -> 0000:7C00 DL=0x80\n");
    }
  }

  // 3. Raw boot sector / floppy image (<= 2.88 MiB -> DL=0x00) / hybrid ISO on CD-ROM (sector 0 with 0x55 0xAA)
  if (!Loaded && M->Bios.CdSizeBytes >= 512u) {
    CSM_U8 Mbr[512];
    if (M->Host.ReadDisk(M->Host.Ctx, CSM_DRIVE_CDROM, 0ULL, 512u, Mbr) &&
        Mbr[510] == 0x55u && Mbr[511] == 0xAAu) {
      CSM_BOOL IsFloppy = (M->Bios.CdSizeBytes <= 2949120ULL); // <= 2.88 MiB raw floppy (.img/.ima/.flp)
      CsmPhysWrite(M, 0x7C00ULL, 512u, Mbr);
      M->Bios.BootFromCd = CSM_TRUE;
      M->Bios.BootDrive  = IsFloppy ? 0x00u : 0x80u;
      BootCs  = 0x0000u;
      BootIp  = 0x7C00u;
      BootDrv = M->Bios.BootDrive;
      Loaded  = CSM_TRUE;
      CsmLogMsg(M, "[BIOS] Loaded %s boot sector -> 0000:7C00 DL=0x%02x\n",
                IsFloppy ? "16-bit floppy" : "hybrid ISO/raw disk", BootDrv);
    }
  }

  if (!Loaded) {
    CsmLogMsg(M, "[BIOS] No bootable El Torito image or MBR found\n");
    return CSM_FALSE;
  }

  // Set clean 16-bit Real Mode CPU entry state
  CsmCpuReset(M);
  M->Cpu.A20Enabled = 1u;
  CsmLoadSegment(M, X86_SEG_DS, 0x0000u);
  CsmLoadSegment(M, X86_SEG_ES, 0x0000u);
  CsmLoadSegment(M, X86_SEG_FS, 0x0000u);
  CsmLoadSegment(M, X86_SEG_GS, 0x0000u);
  CsmLoadSegment(M, X86_SEG_SS, 0x0000u);
  CsmLoadSegment(M, X86_SEG_CS, BootCs);
  M->Cpu.Rip            = (CSM_U64)BootIp;
  M->Cpu.Regs[X86_RSP]  = 0x7C00ULL;
  M->Cpu.Regs[X86_RDX]  = (CSM_U64)BootDrv;
  M->Cpu.Rflags         = 0x00000202ULL;  // IF=1
  CsmCpuUpdateMode(&M->Cpu);

  return CSM_TRUE;
}

// ---------------------------------------------------------------------------
// INT 13h: Disk / EDD 3.0 / El Torito Services
// ---------------------------------------------------------------------------
// Standard SeaBIOS / EDD LBA-assisted HDD CHS geometry translation.
// Matches BIOSes since 1994: inspects MBR partition table end-head when valid,
// otherwise uses the standard 504M/1G/2G/4G/8G head-doubling table.
static void
BiosComputeHddChs(const CSM_MACHINE *M, CSM_U64 DiskSize, CSM_U32 *HeadsOut, CSM_U32 *SptOut)
{
  CSM_U64 Secs = DiskSize / 512ULL;
  CSM_U32 Spt = 63u;
  CSM_U32 Heads;

  if (Secs <= 1024ULL * 16ULL * 63ULL)      Heads = 16u;
  else if (Secs <= 1024ULL * 32ULL * 63ULL) Heads = 32u;
  else if (Secs <= 1024ULL * 64ULL * 63ULL) Heads = 64u;
  else if (Secs <= 1024ULL * 128ULL * 63ULL) Heads = 128u;
  else                                       Heads = 255u;

  // If the HDD MBR has a valid partition with standard CHS end_head (15/31/63/127/254),
  // honor the geometry the partition table was formatted with.
  if (M && M->Host.ReadDisk && DiskSize >= 512ULL) {
    CSM_U8 Mbr[512];
    if (M->Host.ReadDisk(M->Host.Ctx, CSM_DRIVE_HDD, 0ULL, 512u, Mbr) &&
        Mbr[510] == 0x55u && Mbr[511] == 0xAAu) {
      for (CSM_U32 p = 0; p < 4u; p++) {
        const CSM_U8 *E = Mbr + 446u + p * 16u;
        CSM_U8 Type = E[4];
        CSM_U8 EndH = E[5];
        CSM_U8 EndS = (CSM_U8)(E[6] & 0x3Fu);
        if (Type != 0u && EndS == 63u &&
            (EndH == 15u || EndH == 31u || EndH == 63u || EndH == 127u || EndH == 254u)) {
          Heads = (CSM_U32)EndH + 1u;
          Spt   = 63u;
          break;
        }
      }
    }
  }

  *HeadsOut = Heads;
  *SptOut   = Spt;
}

static CSM_BOOL
BiosResolveDriveEx(const CSM_MACHINE *M, CSM_U8 Dl,
                   CSM_U32 *DriveIdOut, CSM_U32 *SectorSizeOut, CSM_U64 *DiskSizeOut,
                   CSM_U64 *BaseOffOut, CSM_U32 *HeadsOut, CSM_U32 *SptOut, CSM_BOOL *IsFloppyOut)
{
  *BaseOffOut  = 0ULL;
  *HeadsOut    = 16u;
  *SptOut      = 63u;
  *IsFloppyOut = CSM_FALSE;

  // Floppy drive A: (DL=0x00): El Torito floppy emulation OR raw floppy image (<= 2.88 MiB)
  if (Dl == 0x00u && M->Bios.BootFromCd && M->Bios.BootDrive == 0x00u && M->Bios.CdSizeBytes > 0u) {
    CSM_U8  Media = M->Bios.ElToritoMediaType;
    CSM_U64 Base  = (M->Bios.ElToritoBootLba != 0u && Media >= 1u && Media <= 3u)
                    ? ((CSM_U64)M->Bios.ElToritoBootLba * 2048ULL) : 0ULL;
    CSM_U64 FlpSz = M->Bios.CdSizeBytes - Base;
    CSM_U32 Spt   = 18u;
    if (Media == 1u || (Media == 0u && FlpSz == 1228800ULL))      { Spt = 15u; FlpSz = 1228800ULL; }
    else if (Media == 2u || (Media == 0u && FlpSz == 1474560ULL)) { Spt = 18u; FlpSz = 1474560ULL; }
    else if (Media == 3u || (Media == 0u && FlpSz == 2949120ULL)) { Spt = 36u; FlpSz = 2949120ULL; }
    else if (FlpSz == 737280ULL)                                  { Spt = 9u; }
    else if (FlpSz == 368640ULL)                                  { Spt = 9u; }
    if (Base + FlpSz > M->Bios.CdSizeBytes) FlpSz = M->Bios.CdSizeBytes - Base;
    *DriveIdOut    = CSM_DRIVE_CDROM;
    *SectorSizeOut = 512u;
    *DiskSizeOut   = FlpSz;
    *BaseOffOut    = Base;
    *HeadsOut      = 2u;
    *SptOut        = Spt;
    *IsFloppyOut   = CSM_TRUE;
    return CSM_TRUE;
  }

  if (Dl == 0xE0u || (M->Bios.BootFromCd && Dl == M->Bios.BootDrive && Dl >= 0xE0u)) {
    if (M->Bios.CdSizeBytes == 0u) {
      return CSM_FALSE;
    }
    *DriveIdOut    = CSM_DRIVE_CDROM;
    *SectorSizeOut = 2048u;
    *DiskSizeOut   = M->Bios.CdSizeBytes;
    return CSM_TRUE;
  }

  if (Dl == 0x80u) {
    if (M->Bios.BootFromCd && M->Bios.BootDrive == 0x80u && M->Bios.CdSizeBytes > 0u) {
      CSM_U64 Base = (M->Bios.ElToritoBootLba != 0u && M->Bios.ElToritoMediaType == 4u)
                     ? ((CSM_U64)M->Bios.ElToritoBootLba * 2048ULL) : 0ULL;
      *DriveIdOut    = CSM_DRIVE_CDROM;
      *SectorSizeOut = 512u;
      *DiskSizeOut   = (M->Bios.CdSizeBytes > Base) ? (M->Bios.CdSizeBytes - Base) : 0ULL;
      *BaseOffOut    = Base;
      return (*DiskSizeOut >= 512u);
    }
    if (M->Bios.HddSizeBytes > 0u) {
      *DriveIdOut    = CSM_DRIVE_HDD;
      *SectorSizeOut = 512u;
      *DiskSizeOut   = M->Bios.HddSizeBytes;
      BiosComputeHddChs(M, M->Bios.HddSizeBytes, HeadsOut, SptOut);
      return CSM_TRUE;
    }
  }

  return CSM_FALSE;
}

static CSM_BOOL
BiosResolveDrive(const CSM_MACHINE *M, CSM_U8 Dl,
                 CSM_U32 *DriveIdOut, CSM_U32 *SectorSizeOut, CSM_U64 *DiskSizeOut)
{
  CSM_U64  BaseOff;
  CSM_U32  Heads, Spt;
  CSM_BOOL IsFloppy;
  return BiosResolveDriveEx(M, Dl, DriveIdOut, SectorSizeOut, DiskSizeOut,
                            &BaseOff, &Heads, &Spt, &IsFloppy);
}

static void
BiosHandleInt13(CSM_MACHINE *M)
{
  CSM_CPU_STATE *Cpu = CsmCurCpu(M);
  CSM_U16 Ax = BiosGetAx(M);
  CSM_U8  Ah = (CSM_U8)(Ax >> 8);
  CSM_U8  Al = (CSM_U8)(Ax & 0xFFu);
  CSM_U8  Dl = (CSM_U8)(Cpu->Regs[X86_RDX] & 0xFFu);

  CSM_U32 DriveId    = CSM_DRIVE_CDROM;
  CSM_U32 SectorSize = 512u;
  CSM_U64 DiskSize   = 0;

  switch (Ah) {
    case 0x00u:  // Reset Disk System
    case 0x01u:  // Get Last Status
      BiosSetAh(M, 0x00u);
      BiosSetIretFlag(M, X86_FLAG_CF, CSM_FALSE);
      return;

    case 0x02u:  // CHS Read Sectors
    case 0x03u:  // CHS Write Sectors
    {
      CSM_U64  BaseOff = 0;
      CSM_U32  Heads = 16u, Spt = 63u;
      CSM_BOOL IsFloppy = CSM_FALSE;
      if (!BiosResolveDriveEx(M, Dl, &DriveId, &SectorSize, &DiskSize,
                              &BaseOff, &Heads, &Spt, &IsFloppy)) {
        BiosSetAh(M, 0x01u);
        BiosSetIretFlag(M, X86_FLAG_CF, CSM_TRUE);
        return;
      }
      CSM_U16 Cx = (CSM_U16)(Cpu->Regs[X86_RCX] & 0xFFFFu);
      CSM_U8  Dh = (CSM_U8)((Cpu->Regs[X86_RDX] >> 8) & 0xFFu);
      CSM_U16 Bx = (CSM_U16)(Cpu->Regs[X86_RBX] & 0xFFFFu);

      CSM_U32 Cyl  = (CSM_U32)(Cx >> 8) | (((CSM_U32)(Cx & 0xC0u)) << 2);
      CSM_U32 Sec  = (CSM_U32)(Cx & 0x3Fu);
      CSM_U32 Head = (CSM_U32)Dh;
      CSM_U32 Cnt  = (CSM_U32)Al;

      if (Sec == 0u || Cnt == 0u) {
        BiosSetAh(M, 0x01u);
        BiosSetIretFlag(M, X86_FLAG_CF, CSM_TRUE);
        return;
      }

      CSM_U64 Lba     = (((CSM_U64)Cyl * (CSM_U64)Heads) + (CSM_U64)Head) * (CSM_U64)Spt + (CSM_U64)(Sec - 1u);
      CSM_U64 ByteOff = Lba * (CSM_U64)SectorSize;
      CSM_U32 Total   = Cnt * SectorSize;
      CSM_U64 DstPhys = BiosRealAddr(M, X86_SEG_ES, Bx);

      if (ByteOff + Total > DiskSize) {
        BiosSetAh(M, 0x04u);
        BiosSetIretFlag(M, X86_FLAG_CF, CSM_TRUE);
        return;
      }

      CSM_U8 Tmp[4096];
      CSM_U32 Done = 0;
      CSM_BOOL Ok = CSM_TRUE;
      while (Done < Total) {
        CSM_U32 Chunk = CSM_MIN(Total - Done, (CSM_U32)sizeof(Tmp));
        if (Ah == 0x02u) {
          if (!M->Host.ReadDisk ||
              !M->Host.ReadDisk(M->Host.Ctx, DriveId, BaseOff + ByteOff + Done, Chunk, Tmp)) {
            Ok = CSM_FALSE;
            break;
          }
          CsmPhysWrite(M, DstPhys + Done, Chunk, Tmp);
        } else {
          if (DriveId == CSM_DRIVE_CDROM || !M->Host.WriteDisk) {
            BiosSetAh(M, 0x03u);
            BiosSetIretFlag(M, X86_FLAG_CF, CSM_TRUE);
            return;
          }
          CsmPhysRead(M, DstPhys + Done, Chunk, Tmp);
          if (!M->Host.WriteDisk(M->Host.Ctx, DriveId, BaseOff + ByteOff + Done, Chunk, Tmp)) {
            Ok = CSM_FALSE;
            break;
          }
        }
        Done += Chunk;
      }

      if (!Ok) {
        BiosSetAh(M, 0x04u);
        BiosSetIretFlag(M, X86_FLAG_CF, CSM_TRUE);
        return;
      }
      BiosSetAx(M, (CSM_U16)Al);  // AH=0, AL=sectors transferred
      BiosSetIretFlag(M, X86_FLAG_CF, CSM_FALSE);
      return;
    }

    case 0x08u:  // Get Drive Parameters
    {
      CSM_U64  BaseOff = 0;
      CSM_U32  Heads = 16u, Spt = 63u;
      CSM_BOOL IsFloppy = CSM_FALSE;
      if (!BiosResolveDriveEx(M, Dl, &DriveId, &SectorSize, &DiskSize,
                              &BaseOff, &Heads, &Spt, &IsFloppy)) {
        BiosSetAh(M, 0x07u);
        BiosSetIretFlag(M, X86_FLAG_CF, CSM_TRUE);
        return;
      }
      CSM_U64 TotalSecs = DiskSize / (CSM_U64)SectorSize;
      CSM_U64 Cyls = TotalSecs / ((CSM_U64)Heads * (CSM_U64)Spt);
      if (Cyls == 0u) Cyls = 1u;
      if (Cyls > 1024u) Cyls = 1024u;
      CSM_U32 MaxCyl = (CSM_U32)(Cyls - 1u);

      CSM_U16 Cx = (CSM_U16)(((MaxCyl & 0xFFu) << 8) | (((MaxCyl >> 8) & 0x03u) << 6) | (Spt & 0x3Fu));
      CSM_U8  NumDrives = IsFloppy ? 1u : ((M->Bios.HddSizeBytes > 0u) ? 1u : (M->Bios.BootFromCd ? 1u : 0u));
      CSM_U16 Dx = (CSM_U16)(((Heads - 1u) << 8) | NumDrives);
      CSM_U16 Bx = IsFloppy ? ((Spt == 36u) ? 0x0006u : (Spt == 15u ? 0x0002u : 0x0004u)) : 0x0000u;

      Cpu->Regs[X86_RCX] = (Cpu->Regs[X86_RCX] & ~0xFFFFULL) | Cx;
      Cpu->Regs[X86_RDX] = (Cpu->Regs[X86_RDX] & ~0xFFFFULL) | Dx;
      Cpu->Regs[X86_RBX] = (Cpu->Regs[X86_RBX] & ~0xFFFFULL) | Bx;
      BiosSetAx(M, 0x0000u);
      BiosSetIretFlag(M, X86_FLAG_CF, CSM_FALSE);
      return;
    }

    case 0x15u:  // Get Disk Type
    {
      CSM_U64  BaseOff = 0;
      CSM_U32  Heads = 16u, Spt = 63u;
      CSM_BOOL IsFloppy = CSM_FALSE;
      if (!BiosResolveDriveEx(M, Dl, &DriveId, &SectorSize, &DiskSize,
                              &BaseOff, &Heads, &Spt, &IsFloppy)) {
        BiosSetAh(M, 0x00u);
        BiosSetIretFlag(M, X86_FLAG_CF, CSM_TRUE);
        return;
      }
      if (IsFloppy) {
        BiosSetAh(M, 0x02u);  // Floppy with change-line support
        BiosSetIretFlag(M, X86_FLAG_CF, CSM_FALSE);
        return;
      }
      CSM_U64 Secs = DiskSize / (CSM_U64)SectorSize;
      if (Secs > 0xFFFFFFFFULL) Secs = 0xFFFFFFFFULL;
      Cpu->Regs[X86_RCX] = (Cpu->Regs[X86_RCX] & ~0xFFFFULL) | ((Secs >> 16) & 0xFFFFu);
      Cpu->Regs[X86_RDX] = (Cpu->Regs[X86_RDX] & ~0xFFFFULL) | (Secs & 0xFFFFu);
      BiosSetAh(M, 0x03u);  // Hard disk / fixed-block drive
      BiosSetIretFlag(M, X86_FLAG_CF, CSM_FALSE);
      return;
    }

    case 0x16u:  // Floppy Disk Change-Line Status (required by MS-DOS / FreeDOS / Win3.1)
      BiosSetAh(M, 0x00u);  // Media not changed
      BiosSetIretFlag(M, X86_FLAG_CF, CSM_FALSE);
      return;

    case 0x41u:  // EDD Check Extensions Present
    {
      if ((Cpu->Regs[X86_RBX] & 0xFFFFu) != 0x55AAu ||
          !BiosResolveDrive(M, Dl, &DriveId, &SectorSize, &DiskSize)) {
        BiosSetAh(M, 0x01u);
        BiosSetIretFlag(M, X86_FLAG_CF, CSM_TRUE);
        return;
      }
      BiosSetAh(M, 0x30u);  // EDD 3.0
      Cpu->Regs[X86_RBX] = (Cpu->Regs[X86_RBX] & ~0xFFFFULL) | 0xAA55u;
      Cpu->Regs[X86_RCX] = (Cpu->Regs[X86_RCX] & ~0xFFFFULL) | 0x0007u;
      BiosSetIretFlag(M, X86_FLAG_CF, CSM_FALSE);
      return;
    }

    case 0x42u:  // EDD Extended Read Sectors
    case 0x43u:  // EDD Extended Write Sectors
    {
      if (!BiosResolveDrive(M, Dl, &DriveId, &SectorSize, &DiskSize)) {
        BiosSetAh(M, 0x01u);
        BiosSetIretFlag(M, X86_FLAG_CF, CSM_TRUE);
        return;
      }
      CSM_U16 Si = (CSM_U16)(Cpu->Regs[X86_RSI] & 0xFFFFu);
      CSM_U64 DapAddr = BiosRealAddr(M, X86_SEG_DS, Si);
      CSM_U8  Dap[24];
      CsmZeroMem(Dap, sizeof(Dap));
      CsmPhysRead(M, DapAddr, 16u, Dap);

      CSM_U8  DapSize = Dap[0];
      CSM_U16 Count   = CsmReadLe16(Dap + 2);
      CSM_U16 BufOff  = CsmReadLe16(Dap + 4);
      CSM_U16 BufSeg  = CsmReadLe16(Dap + 6);
      CSM_U64 Lba     = CsmReadLe64(Dap + 8);

      CSM_U64 DstPhys = (((CSM_U64)BufSeg) << 4) + (CSM_U64)BufOff;
      if (BufOff == 0xFFFFu && BufSeg == 0xFFFFu && DapSize >= 24u) {
        CsmPhysRead(M, DapAddr + 16u, 8u, Dap + 16u);
        DstPhys = CsmReadLe64(Dap + 16u);
      }

      if (Count == 0u) {
        BiosSetAh(M, 0x00u);
        BiosSetIretFlag(M, X86_FLAG_CF, CSM_FALSE);
        return;
      }

      CSM_U64 ByteOff = Lba * (CSM_U64)SectorSize;
      CSM_U64 Total64 = (CSM_U64)Count * (CSM_U64)SectorSize;
      if (ByteOff >= DiskSize) {
        BiosSetAh(M, 0x04u);
        BiosSetIretFlag(M, X86_FLAG_CF, CSM_TRUE);
        return;
      }
      if (ByteOff + Total64 > DiskSize) {
        Total64 = DiskSize - ByteOff;
      }

      CSM_U8 Tmp[8192];
      CSM_U64 Done = 0;
      CSM_BOOL Ok = CSM_TRUE;
      while (Done < Total64) {
        CSM_U32 Chunk = (CSM_U32)CSM_MIN(Total64 - Done, (CSM_U64)sizeof(Tmp));
        if (Ah == 0x42u) {
          if (!M->Host.ReadDisk ||
              !M->Host.ReadDisk(M->Host.Ctx, DriveId, ByteOff + Done, Chunk, Tmp)) {
            Ok = CSM_FALSE;
            break;
          }
          CsmPhysWrite(M, DstPhys + Done, Chunk, Tmp);
        } else {
          if (DriveId == CSM_DRIVE_CDROM || !M->Host.WriteDisk) {
            BiosSetAh(M, 0x03u);
            BiosSetIretFlag(M, X86_FLAG_CF, CSM_TRUE);
            return;
          }
          CsmPhysRead(M, DstPhys + Done, Chunk, Tmp);
          if (!M->Host.WriteDisk(M->Host.Ctx, DriveId, ByteOff + Done, Chunk, Tmp)) {
            Ok = CSM_FALSE;
            break;
          }
        }
        Done += Chunk;
      }

      if (!Ok) {
        BiosSetAh(M, 0x04u);
        BiosSetIretFlag(M, X86_FLAG_CF, CSM_TRUE);
        return;
      }
      BiosSetAh(M, 0x00u);
      BiosSetIretFlag(M, X86_FLAG_CF, CSM_FALSE);
      return;
    }

    case 0x48u:  // EDD Get Drive Parameters
    {
      if (!BiosResolveDrive(M, Dl, &DriveId, &SectorSize, &DiskSize)) {
        BiosSetAh(M, 0x01u);
        BiosSetIretFlag(M, X86_FLAG_CF, CSM_TRUE);
        return;
      }
      CSM_U16 Si = (CSM_U16)(Cpu->Regs[X86_RSI] & 0xFFFFu);
      CSM_U64 BufAddr = BiosRealAddr(M, X86_SEG_DS, Si);
      CSM_U16 CallerSize = CsmPhysRead16(M, BufAddr);
      if (CallerSize < 26u) {
        BiosSetAh(M, 0x01u);
        BiosSetIretFlag(M, X86_FLAG_CF, CSM_TRUE);
        return;
      }

      CSM_U8 Out[30];
      CsmZeroMem(Out, sizeof(Out));
      CSM_U16 WriteSize = (CallerSize >= 30u) ? 30u : 26u;
      CSM_U64 TotalSecs = DiskSize / (CSM_U64)SectorSize;
      CSM_U16 Flags = (DriveId == CSM_DRIVE_CDROM) ? 0x000Cu : 0x0002u;

      CsmWriteLe16(Out + 0, WriteSize);
      CsmWriteLe16(Out + 2, Flags);
      CsmWriteLe32(Out + 4, 1024u);
      CsmWriteLe32(Out + 8, 16u);
      CsmWriteLe32(Out + 12, 63u);
      CsmWriteLe64(Out + 16, TotalSecs);
      CsmWriteLe16(Out + 24, (CSM_U16)SectorSize);
      if (WriteSize >= 30u) {
        CsmWriteLe32(Out + 26, 0xFFFFFFFFu);
      }

      CsmPhysWrite(M, BufAddr, WriteSize, Out);
      BiosSetAh(M, 0x00u);
      BiosSetIretFlag(M, X86_FLAG_CF, CSM_FALSE);
      return;
    }

    case 0x4Bu:  // El Torito Bootable CD-ROM Get Status / Terminate Emulation
    {
      if (Al != 0x00u && Al != 0x01u) {
        BiosSetAh(M, 0x01u);
        BiosSetIretFlag(M, X86_FLAG_CF, CSM_TRUE);
        return;
      }
      CSM_U16 Si = (CSM_U16)(Cpu->Regs[X86_RSI] & 0xFFFFu);
      CSM_U64 PktAddr = BiosRealAddr(M, X86_SEG_DS, Si);
      CSM_U8  Pkt[19];
      CsmZeroMem(Pkt, sizeof(Pkt));

      Pkt[0] = 0x13u;  // Packet size = 19 bytes
      Pkt[1] = M->Bios.ElToritoMediaType;
      Pkt[2] = M->Bios.BootFromCd ? M->Bios.BootDrive : 0xE0u;
      Pkt[3] = 0x00u;  // Controller index
      CsmWriteLe32(Pkt + 4, M->Bios.ElToritoBootLba);
      CsmWriteLe16(Pkt + 8, 0x0000u);
      CsmWriteLe16(Pkt + 10, 0x0000u);
      CsmWriteLe16(Pkt + 12, M->Bios.ElToritoLoadSeg ? M->Bios.ElToritoLoadSeg : 0x07C0u);
      CsmWriteLe16(Pkt + 14, M->Bios.ElToritoBootSectors);
      // Bytes 16..18 = 0 (CHS geometry unused for no-emulation)

      CsmPhysWrite(M, PktAddr, sizeof(Pkt), Pkt);
      BiosSetAh(M, 0x00u);
      BiosSetIretFlag(M, X86_FLAG_CF, CSM_FALSE);
      return;
    }

    default:
      BiosSetAh(M, 0x01u);
      BiosSetIretFlag(M, X86_FLAG_CF, CSM_TRUE);
      return;
  }
}

// ---------------------------------------------------------------------------
// INT 15h: E820 Memory Map, A20, ExtMem Copy (87h), SysCfg (C0h), APM
// ---------------------------------------------------------------------------
typedef struct {
  CSM_U64 Base;
  CSM_U64 Length;
  CSM_U32 Type;
} BIOS_E820_ENTRY;

static CSM_U32
BiosBuildE820Map(const CSM_MACHINE *M, BIOS_E820_ENTRY *Entries, CSM_U32 Cap)
{
  CSM_U32 N = 0;
  CSM_U64 FwBase = M->FwReserveBase;
  if (FwBase < CSM_GPA_EXT_RAM_BASE) {
    FwBase = M->LowRamSize;
  }

  if (N < Cap) {
    Entries[N++] = (BIOS_E820_ENTRY){ 0x00000000ULL, CSM_GPA_LOW_MEM_END, 1u };
  }
  if (N < Cap) {
    Entries[N++] = (BIOS_E820_ENTRY){ CSM_GPA_EBDA_BASE, 0x00000400ULL, 2u };
  }
  if (N < Cap) {
    Entries[N++] = (BIOS_E820_ENTRY){ CSM_GPA_RSDP_BASE, 0x00020000ULL, 2u };
  }
  if (FwBase > CSM_GPA_EXT_RAM_BASE && N < Cap) {
    Entries[N++] = (BIOS_E820_ENTRY){ CSM_GPA_EXT_RAM_BASE, FwBase - CSM_GPA_EXT_RAM_BASE, 1u };
  }
  if (M->FwReserveBase >= CSM_GPA_EXT_RAM_BASE) {
    if (N < Cap) {
      Entries[N++] = (BIOS_E820_ENTRY){ M->FwReserveBase + CSM_ACPI_RECLAIM_OFF, CSM_ACPI_RECLAIM_SIZE, 3u };
    }
    if (N < Cap) {
      Entries[N++] = (BIOS_E820_ENTRY){ M->FwReserveBase + CSM_ACPI_NVS_OFF, CSM_ACPI_NVS_SIZE, 4u };
    }
    if (N < Cap) {
      Entries[N++] = (BIOS_E820_ENTRY){ M->FwReserveBase + CSM_UEFI_RT_OFF, CSM_UEFI_RT_SIZE, 2u };
    }
  }
  if (N < Cap) {
    Entries[N++] = (BIOS_E820_ENTRY){ CSM_GPA_IOAPIC_BASE, 0x01400000ULL, 2u };
  }
  if (M->HighRamSize > 0ULL && N < Cap) {
    Entries[N++] = (BIOS_E820_ENTRY){ CSM_GPA_HIGH_RAM_BASE, M->HighRamSize, 1u };
  }
  return N;
}

static void
BiosHandleInt15(CSM_MACHINE *M)
{
  CSM_CPU_STATE *Cpu = CsmCurCpu(M);
  CSM_U32 Eax = BiosGetEax(M);
  CSM_U16 Ax  = (CSM_U16)(Eax & 0xFFFFu);
  CSM_U8  Ah  = (CSM_U8)(Ax >> 8);
  CSM_U8  Al  = (CSM_U8)(Ax & 0xFFu);

  // E820h: Query System Address Map
  if (Ax == 0xE820u) {
    CSM_U32 Edx = (CSM_U32)(Cpu->Regs[X86_RDX] & 0xFFFFFFFFULL);
    CSM_U32 Ebx = (CSM_U32)(Cpu->Regs[X86_RBX] & 0xFFFFFFFFULL);
    CSM_U32 Ecx = (CSM_U32)(Cpu->Regs[X86_RCX] & 0xFFFFFFFFULL);

    BIOS_E820_ENTRY Map[16];
    CSM_U32 Count = BiosBuildE820Map(M, Map, 16u);

    if (Edx != 0x534D4150u || Ecx < 20u || Ebx >= Count) {
      BiosSetAh(M, 0x86u);
      BiosSetIretFlag(M, X86_FLAG_CF, CSM_TRUE);
      return;
    }

    CSM_U8 Buf[24];
    CsmWriteLe64(Buf + 0,  Map[Ebx].Base);
    CsmWriteLe64(Buf + 8,  Map[Ebx].Length);
    CsmWriteLe32(Buf + 16, Map[Ebx].Type);
    CsmWriteLe32(Buf + 20, 1u);  // ACPI 3.0 extended attrs: valid

    CSM_U32 WriteLen = (Ecx >= 24u) ? 24u : 20u;
    CSM_U16 Di = (CSM_U16)(Cpu->Regs[X86_RDI] & 0xFFFFu);
    CsmPhysWrite(M, BiosRealAddr(M, X86_SEG_ES, Di), WriteLen, Buf);

    BiosSetEax(M, 0x534D4150u);  // 'SMAP'
    Cpu->Regs[X86_RBX] = (Ebx + 1u < Count) ? (CSM_U64)(Ebx + 1u) : 0ULL;
    Cpu->Regs[X86_RCX] = (CSM_U64)WriteLen;
    BiosSetIretFlag(M, X86_FLAG_CF, CSM_FALSE);
    return;
  }

  // E801h: Get Memory Size for >64 MiB
  if (Ax == 0xE801u) {
    CSM_U64 UsableTop = (M->FwReserveBase > CSM_GPA_EXT_RAM_BASE) ? M->FwReserveBase : M->LowRamSize;
    CSM_U64 Above1M   = (UsableTop > 0x00100000ULL) ? (UsableTop - 0x00100000ULL) : 0ULL;
    CSM_U16 Low15M    = (CSM_U16)CSM_MIN(Above1M / 1024ULL, 15360ULL);
    CSM_U16 Above16M  = 0;
    if (UsableTop > 0x01000000ULL) {
      CSM_U64 Blocks64K = (UsableTop - 0x01000000ULL) / 65536ULL;
      Above16M = (Blocks64K > 0xFFFFULL) ? 0xFFFFu : (CSM_U16)Blocks64K;
    }
    BiosSetAx(M, Low15M);
    Cpu->Regs[X86_RBX] = (Cpu->Regs[X86_RBX] & ~0xFFFFULL) | Above16M;
    Cpu->Regs[X86_RCX] = (Cpu->Regs[X86_RCX] & ~0xFFFFULL) | Low15M;
    Cpu->Regs[X86_RDX] = (Cpu->Regs[X86_RDX] & ~0xFFFFULL) | Above16M;
    BiosSetIretFlag(M, X86_FLAG_CF, CSM_FALSE);
    return;
  }

  // 2400h..2403h: A20 Gate Control
  if (Ah == 0x24u) {
    switch (Al) {
      case 0x00u:
        CsmSetA20All(M, 0u);
        BiosSetAh(M, 0x00u);
        BiosSetIretFlag(M, X86_FLAG_CF, CSM_FALSE);
        return;
      case 0x01u:
        CsmSetA20All(M, 1u);
        BiosSetAh(M, 0x00u);
        BiosSetIretFlag(M, X86_FLAG_CF, CSM_FALSE);
        return;
      case 0x02u:
        BiosSetAx(M, (CSM_U16)(Cpu->A20Enabled ? 0x0001u : 0x0000u));
        BiosSetIretFlag(M, X86_FLAG_CF, CSM_FALSE);
        return;
      case 0x03u:
        BiosSetAh(M, 0x00u);
        Cpu->Regs[X86_RBX] = (Cpu->Regs[X86_RBX] & ~0xFFFFULL) | 0x0003u;
        BiosSetIretFlag(M, X86_FLAG_CF, CSM_FALSE);
        return;
      default:
        BiosSetAh(M, 0x86u);
        BiosSetIretFlag(M, X86_FLAG_CF, CSM_TRUE);
        return;
    }
  }

  // 53xxh: APM BIOS
  if (Ah == 0x53u) {
    switch (Al) {
      case 0x00u:  // APM Installation Check
        BiosSetAx(M, 0x0102u);  // APM 1.2
        Cpu->Regs[X86_RBX] = (Cpu->Regs[X86_RBX] & ~0xFFFFULL) | 0x504Du;  // 'PM'
        Cpu->Regs[X86_RCX] = (Cpu->Regs[X86_RCX] & ~0xFFFFULL) | 0x0003u;
        BiosSetIretFlag(M, X86_FLAG_CF, CSM_FALSE);
        return;
      case 0x01u: case 0x02u: case 0x03u: case 0x04u: case 0x08u: case 0x0Eu:
        BiosSetAh(M, 0x00u);
        BiosSetIretFlag(M, X86_FLAG_CF, CSM_FALSE);
        return;
      case 0x07u:  // Set Power State
      {
        CSM_U16 Bx = (CSM_U16)(Cpu->Regs[X86_RBX] & 0xFFFFu);
        CSM_U16 Cx = (CSM_U16)(Cpu->Regs[X86_RCX] & 0xFFFFu);
        if (Bx == 0x0001u && Cx == 0x0003u) {
          CsmLogMsg(M, "[BIOS] APM Power Off requested\n");
          M->Running    = CSM_FALSE;
          M->ExitReason = CSM_EXIT_SHUTDOWN;
        }
        BiosSetAh(M, 0x00u);
        BiosSetIretFlag(M, X86_FLAG_CF, CSM_FALSE);
        return;
      }
      default:
        BiosSetAh(M, 0x86u);
        BiosSetIretFlag(M, X86_FLAG_CF, CSM_TRUE);
        return;
    }
  }

  switch (Ah) {
    case 0x86u:  // Wait (CX:DX microseconds)
      BiosSetAh(M, 0x00u);
      BiosSetIretFlag(M, X86_FLAG_CF, CSM_FALSE);
      return;

    case 0x87u:  // Copy Extended Memory Block (CX = words, ES:SI = GDT)
    {
      CSM_U32 Bytes = (CSM_U32)(Cpu->Regs[X86_RCX] & 0xFFFFu) * 2u;
      CSM_U16 Si    = (CSM_U16)(Cpu->Regs[X86_RSI] & 0xFFFFu);
      CSM_U64 Gdt   = BiosRealAddr(M, X86_SEG_ES, Si);
      CSM_U8  SrcDesc[8], DstDesc[8];
      CsmPhysRead(M, Gdt + 0x10u, 8u, SrcDesc);
      CsmPhysRead(M, Gdt + 0x18u, 8u, DstDesc);

      CSM_U64 SrcBase = (CSM_U64)SrcDesc[2] | ((CSM_U64)SrcDesc[3] << 8) |
                        ((CSM_U64)SrcDesc[4] << 16) | ((CSM_U64)SrcDesc[7] << 24);
      CSM_U64 DstBase = (CSM_U64)DstDesc[2] | ((CSM_U64)DstDesc[3] << 8) |
                        ((CSM_U64)DstDesc[4] << 16) | ((CSM_U64)DstDesc[7] << 24);

      CSM_U8 Buf[4096];
      CSM_U32 Done = 0;
      while (Done < Bytes) {
        CSM_U32 Chunk = CSM_MIN(Bytes - Done, (CSM_U32)sizeof(Buf));
        CsmPhysRead(M, SrcBase + Done, Chunk, Buf);
        CsmPhysWrite(M, DstBase + Done, Chunk, Buf);
        Done += Chunk;
      }
      BiosSetAh(M, 0x00u);
      BiosSetIretFlag(M, X86_FLAG_CF, CSM_FALSE);
      return;
    }

    case 0x88u:  // Get Extended Memory Size (KiB above 1 MiB, max 64512)
    {
      CSM_U64 UsableTop = (M->FwReserveBase > CSM_GPA_EXT_RAM_BASE) ? M->FwReserveBase : M->LowRamSize;
      CSM_U64 Kb = (UsableTop > 0x00100000ULL) ? ((UsableTop - 0x00100000ULL) / 1024ULL) : 0ULL;
      if (Kb > 0xFC00ULL) Kb = 0xFC00ULL;
      BiosSetAx(M, (CSM_U16)Kb);
      BiosSetIretFlag(M, X86_FLAG_CF, CSM_FALSE);
      return;
    }

    case 0xC0u:  // Get System Configuration Table
      CsmLoadSegment(M, X86_SEG_ES, 0xF000u);
      Cpu->Regs[X86_RBX] = (Cpu->Regs[X86_RBX] & ~0xFFFFULL) | CSM_BIOSROM_SYS_CONFIG_TABLE;
      BiosSetAh(M, 0x00u);
      BiosSetIretFlag(M, X86_FLAG_CF, CSM_FALSE);
      return;

    case 0xC1u:  // Return EBDA Segment Address
      CsmLoadSegment(M, X86_SEG_ES, (CSM_U16)(CSM_GPA_EBDA_BASE >> 4));
      BiosSetAh(M, 0x00u);
      BiosSetIretFlag(M, X86_FLAG_CF, CSM_FALSE);
      return;

    case 0xC2u:  // PS/2 Pointing Device BIOS Interface (Windows 3.1 / DOS mouse drivers)
      switch (Al) {
        case 0x00u:  // Enable/Disable (BH=0 disable, 1 enable)
          M->Ps2.MouseReporting = (((Cpu->Regs[X86_RBX] >> 8) & 0xFFu) != 0u);
          BiosSetAh(M, 0x00u);
          BiosSetIretFlag(M, X86_FLAG_CF, CSM_FALSE);
          return;
        case 0x01u:  // Reset
          M->Ps2.MouseReporting = CSM_FALSE;
          Cpu->Regs[X86_RBX] = (Cpu->Regs[X86_RBX] & ~0xFFFFULL) | 0x00AAu;
          BiosSetAh(M, 0x00u);
          BiosSetIretFlag(M, X86_FLAG_CF, CSM_FALSE);
          return;
        case 0x04u:  // Get Device ID
          Cpu->Regs[X86_RBX] = (Cpu->Regs[X86_RBX] & ~0xFF00ULL) | ((CSM_U64)M->Ps2.MouseId << 8);
          BiosSetAh(M, 0x00u);
          BiosSetIretFlag(M, X86_FLAG_CF, CSM_FALSE);
          return;
        case 0x02u: case 0x03u: case 0x05u: case 0x06u: case 0x07u:
          BiosSetAh(M, 0x00u);
          BiosSetIretFlag(M, X86_FLAG_CF, CSM_FALSE);
          return;
        default:
          BiosSetAh(M, 0x01u);
          BiosSetIretFlag(M, X86_FLAG_CF, CSM_TRUE);
          return;
      }

    case 0xECu:  // AMD64 Target Operating Mode Callback (Windows x64 bootmgr)
      BiosSetAh(M, 0x00u);
      BiosSetIretFlag(M, X86_FLAG_CF, CSM_FALSE);
      return;

    default:
      BiosSetAh(M, 0x86u);
      BiosSetIretFlag(M, X86_FLAG_CF, CSM_TRUE);
      return;
  }
}

// ---------------------------------------------------------------------------
// INT 1Ah: RTC + PCI BIOS 2.1
// ---------------------------------------------------------------------------
static CSM_U32
BiosPciCfgAddr(CSM_U8 Bus, CSM_U8 DevFn, CSM_U16 Reg)
{
  return 0x80000000u | ((CSM_U32)Bus << 16) | ((CSM_U32)DevFn << 8) | ((CSM_U32)Reg & 0xFCu);
}

static void
BiosHandleInt1A(CSM_MACHINE *M)
{
  CSM_U16 Ax = BiosGetAx(M);
  CSM_U8  Ah = (CSM_U8)(Ax >> 8);
  CSM_U8  Al = (CSM_U8)(Ax & 0xFFu);

  switch (Ah) {
    case 0x00u:  // Read System Clock Counter
    {
      CSM_U32 Ticks = CsmPhysRead32(M, CSM_GPA_BDA_BASE + 0x6Cu);
      if (M->Host.GetTicksNs) {
        CSM_U64 NowNs = M->Host.GetTicksNs(M->Host.Ctx);
        CSM_U64 ElapNs = (NowNs >= M->BootStartNs) ? (NowNs - M->BootStartNs) : 0ULL;
        CSM_U32 RealTicks = (CSM_U32)(((ElapNs / 1000000ULL) * 182065ULL) / 10000000ULL);
        if (RealTicks > Ticks && RealTicks < 0x001800B0u) {
          Ticks = RealTicks;
          CsmPhysWrite32(M, CSM_GPA_BDA_BASE + 0x6Cu, Ticks);
        }
      }
      CSM_CPU_STATE *Cpu = CsmCurCpu(M);
      CSM_U8  Over  = CsmPhysRead8 (M, CSM_GPA_BDA_BASE + 0x70u);
      CsmPhysWrite8(M, CSM_GPA_BDA_BASE + 0x70u, 0u);
      Cpu->Regs[X86_RCX] = (Cpu->Regs[X86_RCX] & ~0xFFFFULL) | ((Ticks >> 16) & 0xFFFFu);
      Cpu->Regs[X86_RDX] = (Cpu->Regs[X86_RDX] & ~0xFFFFULL) | (Ticks & 0xFFFFu);
      BiosSetAl(M, Over);
      BiosSetIretFlag(M, X86_FLAG_CF, CSM_FALSE);
      return;
    }

    case 0x01u:  // Set System Clock Counter
    {
      CSM_CPU_STATE *Cpu = CsmCurCpu(M);
      CSM_U32 Ticks = (((CSM_U32)(Cpu->Regs[X86_RCX] & 0xFFFFu)) << 16) |
                      ((CSM_U32)(Cpu->Regs[X86_RDX] & 0xFFFFu));
      CsmPhysWrite32(M, CSM_GPA_BDA_BASE + 0x6Cu, Ticks);
      CsmPhysWrite8 (M, CSM_GPA_BDA_BASE + 0x70u, 0u);
      BiosSetIretFlag(M, X86_FLAG_CF, CSM_FALSE);
      return;
    }

    case 0x02u:  // Read RTC Time (BCD)
    {
      CSM_CPU_STATE *Cpu = CsmCurCpu(M);
      CSM_U16 Y = 2026;
      CSM_U8  Mon = 1, Day = 1, H = 0, Min = 0, S = 0;
      if (M->Host.GetWallClock) {
        M->Host.GetWallClock(M->Host.Ctx, &Y, &Mon, &Day, &H, &Min, &S);
      }
      CSM_U16 Cx = (CSM_U16)(((CSM_U16)BiosToBcd(H) << 8) | BiosToBcd(Min));
      CSM_U16 Dx = (CSM_U16)((CSM_U16)BiosToBcd(S) << 8);
      Cpu->Regs[X86_RCX] = (Cpu->Regs[X86_RCX] & ~0xFFFFULL) | Cx;
      Cpu->Regs[X86_RDX] = (Cpu->Regs[X86_RDX] & ~0xFFFFULL) | Dx;
      BiosSetAh(M, 0x00u);
      BiosSetIretFlag(M, X86_FLAG_CF, CSM_FALSE);
      return;
    }

    case 0x03u:  // Set RTC Time
    case 0x05u:  // Set RTC Date
      BiosSetAh(M, 0x00u);
      BiosSetIretFlag(M, X86_FLAG_CF, CSM_FALSE);
      return;

    case 0x04u:  // Read RTC Date (BCD)
    {
      CSM_CPU_STATE *Cpu = CsmCurCpu(M);
      CSM_U16 Y = 2026;
      CSM_U8  Mon = 1, Day = 1, H = 0, Min = 0, S = 0;
      if (M->Host.GetWallClock) {
        M->Host.GetWallClock(M->Host.Ctx, &Y, &Mon, &Day, &H, &Min, &S);
      }
      CSM_U16 Cx = (CSM_U16)(((CSM_U16)BiosToBcd((CSM_U8)(Y / 100u)) << 8) |
                             BiosToBcd((CSM_U8)(Y % 100u)));
      CSM_U16 Dx = (CSM_U16)(((CSM_U16)BiosToBcd(Mon) << 8) | BiosToBcd(Day));
      Cpu->Regs[X86_RCX] = (Cpu->Regs[X86_RCX] & ~0xFFFFULL) | Cx;
      Cpu->Regs[X86_RDX] = (Cpu->Regs[X86_RDX] & ~0xFFFFULL) | Dx;
      BiosSetAh(M, 0x00u);
      BiosSetIretFlag(M, X86_FLAG_CF, CSM_FALSE);
      return;
    }

    case 0xB1u:  // PCI BIOS 2.1
    {
      CSM_CPU_STATE *Cpu = CsmCurCpu(M);
      switch (Al) {
        case 0x01u:  // Installation Check
          BiosSetAx(M, 0x0001u);  // AH=00 present, AL=01 Config Mech #1
          Cpu->Regs[X86_RBX] = (Cpu->Regs[X86_RBX] & ~0xFFFFULL) | 0x0210u;  // PCI 2.1
          Cpu->Regs[X86_RCX] = (Cpu->Regs[X86_RCX] & ~0xFFFFULL) | 0x0000u;  // Last bus 0
          Cpu->Regs[X86_RDX] = 0x20494350ULL;  // "PCI "
          BiosSetIretFlag(M, X86_FLAG_CF, CSM_FALSE);
          return;

        case 0x02u:  // Find PCI Device (CX=DevId, DX=VendId, SI=Index)
        {
          CSM_U16 DevId  = (CSM_U16)(Cpu->Regs[X86_RCX] & 0xFFFFu);
          CSM_U16 VendId = (CSM_U16)(Cpu->Regs[X86_RDX] & 0xFFFFu);
          CSM_U16 Idx    = (CSM_U16)(Cpu->Regs[X86_RSI] & 0xFFFFu);
          CSM_U16 Seen   = 0;
          for (CSM_U32 i = 0; i < M->Pci.DevCount && i < CSM_PCI_MAX_DEVS; i++) {
            const CSM_PCI_DEV *D = &M->Pci.Devs[i];
            if (!D->Present) continue;
            if ((VendId == 0xFFFFu || CsmReadLe16(D->Cfg + 0) == VendId) &&
                (DevId  == 0xFFFFu || CsmReadLe16(D->Cfg + 2) == DevId)) {
              if (Seen == Idx) {
                Cpu->Regs[X86_RBX] = (Cpu->Regs[X86_RBX] & ~0xFFFFULL) | D->DevFn;
                BiosSetAh(M, 0x00u);
                BiosSetIretFlag(M, X86_FLAG_CF, CSM_FALSE);
                return;
              }
              Seen++;
            }
          }
          BiosSetAh(M, 0x86u);
          BiosSetIretFlag(M, X86_FLAG_CF, CSM_TRUE);
          return;
        }

        case 0x03u:  // Find PCI Class Code (ECX[23:0]=Class, SI=Index)
        {
          CSM_U32 Want = (CSM_U32)(Cpu->Regs[X86_RCX] & 0x00FFFFFFULL);
          CSM_U16 Idx  = (CSM_U16)(Cpu->Regs[X86_RSI] & 0xFFFFu);
          CSM_U16 Seen = 0;
          for (CSM_U32 i = 0; i < M->Pci.DevCount && i < CSM_PCI_MAX_DEVS; i++) {
            const CSM_PCI_DEV *D = &M->Pci.Devs[i];
            if (!D->Present) continue;
            CSM_U32 Cls = ((CSM_U32)D->Cfg[0x0Bu] << 16) |
                          ((CSM_U32)D->Cfg[0x0Au] << 8)  |
                          (CSM_U32)D->Cfg[0x09u];
            if (Cls == Want) {
              if (Seen == Idx) {
                Cpu->Regs[X86_RBX] = (Cpu->Regs[X86_RBX] & ~0xFFFFULL) | D->DevFn;
                BiosSetAh(M, 0x00u);
                BiosSetIretFlag(M, X86_FLAG_CF, CSM_FALSE);
                return;
              }
              Seen++;
            }
          }
          BiosSetAh(M, 0x86u);
          BiosSetIretFlag(M, X86_FLAG_CF, CSM_TRUE);
          return;
        }

        case 0x08u: case 0x09u: case 0x0Au:  // Read Config Byte / Word / Dword
        {
          CSM_U8  Bus   = (CSM_U8)((Cpu->Regs[X86_RBX] >> 8) & 0xFFu);
          CSM_U8  DevFn = (CSM_U8)(Cpu->Regs[X86_RBX] & 0xFFu);
          CSM_U16 Reg   = (CSM_U16)(Cpu->Regs[X86_RDI] & 0xFFu);
          CSM_U32 Size  = (Al == 0x08u) ? 1u : ((Al == 0x09u) ? 2u : 4u);
          CsmIoWrite(M, 0x0CF8u, 4u, BiosPciCfgAddr(Bus, DevFn, Reg));
          CSM_U32 Val = CsmIoRead(M, (CSM_U16)(0x0CFCu + (Reg & 3u)), Size);
          if (Size == 1u) {
            Cpu->Regs[X86_RCX] = (Cpu->Regs[X86_RCX] & ~0xFFULL) | (Val & 0xFFu);
          } else if (Size == 2u) {
            Cpu->Regs[X86_RCX] = (Cpu->Regs[X86_RCX] & ~0xFFFFULL) | (Val & 0xFFFFu);
          } else {
            Cpu->Regs[X86_RCX] = (CSM_U64)Val;
          }
          BiosSetAh(M, 0x00u);
          BiosSetIretFlag(M, X86_FLAG_CF, CSM_FALSE);
          return;
        }

        case 0x0Bu: case 0x0Cu: case 0x0Du:  // Write Config Byte / Word / Dword
        {
          CSM_U8  Bus   = (CSM_U8)((Cpu->Regs[X86_RBX] >> 8) & 0xFFu);
          CSM_U8  DevFn = (CSM_U8)(Cpu->Regs[X86_RBX] & 0xFFu);
          CSM_U16 Reg   = (CSM_U16)(Cpu->Regs[X86_RDI] & 0xFFu);
          CSM_U32 Size  = (Al == 0x0Bu) ? 1u : ((Al == 0x0Cu) ? 2u : 4u);
          CSM_U32 Val   = (CSM_U32)(Cpu->Regs[X86_RCX] & 0xFFFFFFFFULL);
          CsmIoWrite(M, 0x0CF8u, 4u, BiosPciCfgAddr(Bus, DevFn, Reg));
          CsmIoWrite(M, (CSM_U16)(0x0CFCu + (Reg & 3u)), Size, Val);
          BiosSetAh(M, 0x00u);
          BiosSetIretFlag(M, X86_FLAG_CF, CSM_FALSE);
          return;
        }

        default:
          BiosSetAh(M, 0x81u);
          BiosSetIretFlag(M, X86_FLAG_CF, CSM_TRUE);
          return;
      }
    }

    default:
      BiosSetIretFlag(M, X86_FLAG_CF, CSM_TRUE);
      return;
  }
}

// ---------------------------------------------------------------------------
// Public: CsmBiosHypercall
// ---------------------------------------------------------------------------
void
CsmBiosHypercall(CSM_MACHINE *M, CSM_U32 ServiceId)
{
  if (!M) {
    return;
  }

  // Non-BIOS writes to port 0xE9 act as Bochs debug console output
  if (ServiceId < 0x80u || ServiceId > 0x8Fu) {
    if (M->Host.SerialOut) {
      M->Host.SerialOut(M->Host.Ctx, (CSM_U8)(ServiceId & 0xFFu));
    }
    return;
  }

  switch (ServiceId) {
    case CSM_BIOS_SVC_INT09:
    {
      CSM_U8 Sc = (CSM_U8)CsmIoRead(M, 0x60u, 1u);
      BiosProcessScancode(M, Sc);
      CsmIoWrite(M, 0x20u, 1u, 0x20u);  // PIC1 EOI
      return;
    }

    case CSM_BIOS_SVC_INT11:
      BiosSetAx(M, CsmPhysRead16(M, CSM_GPA_BDA_BASE + 0x10u));
      return;

    case CSM_BIOS_SVC_INT12:
      BiosSetAx(M, CsmPhysRead16(M, CSM_GPA_BDA_BASE + 0x13u));
      return;

    case CSM_BIOS_SVC_INT13:
      BiosHandleInt13(M);
      return;

    case CSM_BIOS_SVC_INT14:
    {
      CSM_U16 Ax = BiosGetAx(M);
      CSM_U8  Ah = (CSM_U8)(Ax >> 8);
      CSM_U8  Al = (CSM_U8)(Ax & 0xFFu);
      switch (Ah) {
        case 0x00u:  // Initialize serial port
        case 0x03u:  // Get serial port status
          BiosSetAx(M, 0x6010u);
          return;
        case 0x01u:  // Send character
          if (M->Host.SerialOut) {
            M->Host.SerialOut(M->Host.Ctx, Al);
          }
          BiosSetAh(M, 0x60u);
          return;
        case 0x02u:  // Receive character
        {
          CSM_U8 Ch = 0;
          if (M->Host.SerialIn && M->Host.SerialIn(M->Host.Ctx, &Ch)) {
            BiosSetAx(M, (CSM_U16)Ch);
          } else {
            BiosSetAh(M, 0x80u);  // Timeout
          }
          return;
        }
        default:
          return;
      }
    }

    case CSM_BIOS_SVC_INT15:
      BiosHandleInt15(M);
      return;

    case CSM_BIOS_SVC_INT16:
    {
      CSM_U16 Ax = BiosGetAx(M);
      CSM_U8  Ah = (CSM_U8)(Ax >> 8);
      switch (Ah) {
        case 0x01u:
        case 0x11u:  // Check / Peek keystroke
        {
          CSM_U16 Key = 0;
          if (BiosGetKey(M, CSM_FALSE, &Key)) {
            BiosSetAx(M, Key);
            BiosSetIretFlag(M, X86_FLAG_ZF, CSM_FALSE);
          } else {
            BiosSetIretFlag(M, X86_FLAG_ZF, CSM_TRUE);
          }
          return;
        }
        case 0x02u:  // Get shift flags
          BiosSetAl(M, CsmPhysRead8(M, CSM_GPA_BDA_BASE + 0x17u));
          return;
        case 0x12u:  // Get extended shift flags
        {
          CSM_U8 Lo = CsmPhysRead8(M, CSM_GPA_BDA_BASE + 0x17u);
          CSM_U8 Hi = CsmPhysRead8(M, CSM_GPA_BDA_BASE + 0x18u);
          BiosSetAx(M, (CSM_U16)(((CSM_U16)Hi << 8) | Lo));
          return;
        }
        case 0x03u:  // Set typematic rate
          return;
        case 0x05u:  // Push keystroke CX into keyboard buffer
          BiosPushKey(M, (CSM_U16)(CsmCurCpu(M)->Regs[X86_RCX] & 0xFFFFu));
          BiosSetAl(M, 0x00u);
          return;
        default:
          return;
      }
    }

    case CSM_BIOS_SVC_INT16_WAIT:
    {
      CSM_CPU_STATE *Cpu = CsmCurCpu(M);
      CSM_U16 Key = 0;
      if (BiosGetKey(M, CSM_TRUE, &Key)) {
        BiosSetAx(M, Key);
        Cpu->Rflags &= ~X86_FLAG_CF;
      } else {
        Cpu->Rflags |= X86_FLAG_CF;
      }
      return;
    }

    case CSM_BIOS_SVC_INT18:
      CsmLogMsg(M, "[BIOS] INT 18h: No bootable device\n");
      M->Running    = CSM_FALSE;
      M->ExitReason = CSM_EXIT_BOOT_ERROR;
      return;

    case CSM_BIOS_SVC_INT19:
    {
      CSM_CPU_STATE *Cpu = CsmCurCpu(M);
      if (!CsmBiosPrepareBoot(M)) {
        M->Running    = CSM_FALSE;
        M->ExitReason = CSM_EXIT_BOOT_ERROR;
        return;
      }
      // Build IRET frame at 0000:7BF8 so stub's POP AX; IRET enters boot sector with SP=0x7C00
      Cpu->Regs[X86_RSP] = 0x7BF8ULL;
      CSM_U64 Stk = BiosStackLinear(M);
      CsmPhysWrite16(M, Stk + 0u, 0x0000u);
      CsmPhysWrite16(M, Stk + 2u, (CSM_U16)(Cpu->Rip & 0xFFFFu));
      CsmPhysWrite16(M, Stk + 4u, Cpu->Seg[X86_SEG_CS].Selector);
      CsmPhysWrite16(M, Stk + 6u, 0x0202u);
      return;
    }

    case CSM_BIOS_SVC_INT1A:
      BiosHandleInt1A(M);
      return;

    case CSM_BIOS_SVC_POST:
      BiosInitTables(M);
      return;

    default:
      return;
  }
}
