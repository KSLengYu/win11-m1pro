/** @file
  Aurora CSM - ACPI 2.0 & SMBIOS 2.7 Table Builder.

  Constructs PC/AT ACPI 2.0 tables (RSDP v2, RSDT, XSDT, FADT rev 3, FACS,
  DSDT, MADT, HPET) and SMBIOS 2.7 tables (Types 0, 1, 3, 4, 16, 17, 19, 127)
  compliant with Microsoft Windows 7 SP1 x64 & x86 (acpi.sys, hal.dll, pci.sys).

  Copyright (c) 2026 Aurora Silicon
  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include "AuroraCsmMachine.h"
#include "AuroraCsmDsdtAml.h"

#define CSM_SMBIOS_GPA_BASE     0x000E1000ULL
#define CSM_SMBIOS_TBL_OFF      0x20ULL

static CSM_U8
AcpiChecksum (
  const CSM_U8  *Data,
  CSM_SIZE      Len
  )
{
  CSM_U8    Sum;
  CSM_SIZE  I;

  Sum = 0;
  for (I = 0; I < Len; I++) {
    Sum = (CSM_U8)(Sum + Data[I]);
  }
  return (CSM_U8)(0u - Sum);
}

static void
AcpiWriteGas (
  CSM_U8   *Dst,
  CSM_U8   SpaceId,
  CSM_U8   BitWidth,
  CSM_U8   BitOffset,
  CSM_U8   AccessSize,
  CSM_U64  Address
  )
{
  Dst[0] = SpaceId;
  Dst[1] = BitWidth;
  Dst[2] = BitOffset;
  Dst[3] = AccessSize;
  CsmWriteLe64 (Dst + 4, Address);
}

static void
AcpiFillHeader (
  CSM_U8      *Hdr,
  const char  Sig[4],
  CSM_U32     Length,
  CSM_U8      Revision,
  const char  OemTableId[8]
  )
{
  CsmZeroMem (Hdr, 36);
  CsmCopyMem (Hdr + 0, Sig, 4);
  CsmWriteLe32 (Hdr + 4, Length);
  Hdr[8] = Revision;
  Hdr[9] = 0;
  CsmCopyMem (Hdr + 10, "AURORA", 6);
  CsmCopyMem (Hdr + 16, OemTableId, 8);
  CsmWriteLe32 (Hdr + 24, 1u);
  CsmCopyMem (Hdr + 28, "ACSM", 4);
  CsmWriteLe32 (Hdr + 32, 1u);
}

static void
AcpiFinalizeTable (
  CSM_U8    *Buf,
  CSM_SIZE  Len
  )
{
  Buf[9] = 0;
  Buf[9] = AcpiChecksum (Buf, Len);
}

// ---------------------------------------------------------------------------
// SMBIOS 2.7 Builder
// ---------------------------------------------------------------------------

typedef struct {
  CSM_U8    Buf[4096];
  CSM_SIZE  Pos;
  CSM_U16   MaxStructSize;
  CSM_U16   StructCount;
} SMBIOS_BUILDER;

static void
SmbiosAppendStr (
  SMBIOS_BUILDER  *B,
  const char      *S
  )
{
  CSM_SIZE  Len;

  Len = CsmStrLen (S);
  if (B->Pos + Len + 1 < sizeof (B->Buf)) {
    CsmCopyMem (B->Buf + B->Pos, S, Len);
    B->Buf[B->Pos + Len] = '\0';
    B->Pos += Len + 1;
  }
}

static void
SmbiosEndStruct (
  SMBIOS_BUILDER  *B,
  CSM_SIZE        StartPos,
  CSM_BOOL        HasStrings
  )
{
  CSM_SIZE  StructLen;

  if (!HasStrings) {
    if (B->Pos + 2 <= sizeof (B->Buf)) {
      B->Buf[B->Pos++] = 0;
      B->Buf[B->Pos++] = 0;
    }
  } else {
    if (B->Pos + 1 <= sizeof (B->Buf)) {
      B->Buf[B->Pos++] = 0;
    }
  }

  StructLen = B->Pos - StartPos;
  if (StructLen > B->MaxStructSize) {
    B->MaxStructSize = (CSM_U16)StructLen;
  }
  B->StructCount++;
}

static void
BuildSmbiosTables (
  CSM_MACHINE  *M
  )
{
  static SMBIOS_BUILDER  B;
  CSM_U8                 Eps[31];
  CSM_SIZE        Start;
  CSM_U8          *S;
  CSM_U64         RamBytes;
  CSM_U64         RamKb;
  CSM_U64         RamMb;
  CSM_U32         MaxCapKb;
  CSM_U16         MemSizeField;
  CSM_U32         EndKb;

  CsmZeroMem (&B, sizeof (B));

  RamBytes = (M->RamSize > 0) ? M->RamSize : (512ULL * 1024ULL * 1024ULL);
  RamKb    = RamBytes / 1024ULL;
  RamMb    = RamBytes / (1024ULL * 1024ULL);
  if (RamMb == 0) {
    RamMb = 1;
  }

  // --- Type 0: BIOS Information (24 bytes) ---
  Start = B.Pos;
  S     = B.Buf + B.Pos;
  CsmZeroMem (S, 24);
  S[0] = 0;                           // Type 0
  S[1] = 24;                          // Formatted length
  CsmWriteLe16 (S + 2, 0x0000);       // Handle
  S[4] = 1;                           // Vendor string #1
  S[5] = 2;                           // BIOS Version string #2
  CsmWriteLe16 (S + 6, 0xE000);       // BIOS Starting Address Segment
  S[8] = 3;                           // Release Date string #3
  S[9] = 1;                           // ROM Size: (1 + 1) * 64 KiB = 128 KiB
  // Characteristics: PCI (7), BIOS shadowing (10), Boot from CD (15),
  // Selectable boot (16), EDD (19), Int 13h/Int 10h/Int 17h services
  CsmWriteLe64 (S + 10, (1ULL << 7) | (1ULL << 10) | (1ULL << 15) | (1ULL << 16) | (1ULL << 19));
  S[18] = 0x03;                       // Ext Byte 1: ACPI supported (0), USB legacy (1)
  S[19] = 0x05;                       // Ext Byte 2: BIOS Boot Spec (0), Targeted Content (2)
  S[20] = 1;                          // System BIOS Major Release
  S[21] = 0;                          // System BIOS Minor Release
  S[22] = 0xFF;                       // Embedded Controller Major (N/A)
  S[23] = 0xFF;                       // Embedded Controller Minor (N/A)
  B.Pos += 24;
  SmbiosAppendStr (&B, "Aurora Silicon");
  SmbiosAppendStr (&B, "Aurora CSM 1.0");
  SmbiosAppendStr (&B, "12/08/2026");
  SmbiosEndStruct (&B, Start, CSM_TRUE);

  // --- Type 1: System Information (27 bytes) ---
  Start = B.Pos;
  S     = B.Buf + B.Pos;
  CsmZeroMem (S, 27);
  S[0] = 1;
  S[1] = 27;
  CsmWriteLe16 (S + 2, 0x0100);
  S[4] = 1;                           // Manufacturer
  S[5] = 2;                           // Product Name
  S[6] = 3;                           // Version
  S[7] = 4;                           // Serial Number
  // Deterministic non-zero UUID
  S[8]  = 0x41; S[9]  = 0x55; S[10] = 0x52; S[11] = 0x4F;
  S[12] = 0x52; S[13] = 0x41; S[14] = 0x43; S[15] = 0x53;
  S[16] = 0x4D; S[17] = 0x00; S[18] = 0x20; S[19] = 0x26;
  S[20] = 0x00; S[21] = 0x00; S[22] = 0x00; S[23] = 0x01;
  S[24] = 0x06;                       // Wake-up Type: Power Switch
  S[25] = 5;                          // SKU Number
  S[26] = 6;                          // Family
  B.Pos += 27;
  SmbiosAppendStr (&B, "Aurora Silicon");
  SmbiosAppendStr (&B, "Aurora CSM Virtual PC");
  SmbiosAppendStr (&B, "1.0");
  SmbiosAppendStr (&B, "ACSM-0001");
  SmbiosAppendStr (&B, "ACSM-PC");
  SmbiosAppendStr (&B, "x86_64");
  SmbiosEndStruct (&B, Start, CSM_TRUE);

  // --- Type 3: System Enclosure / Chassis (21 bytes) ---
  Start = B.Pos;
  S     = B.Buf + B.Pos;
  CsmZeroMem (S, 21);
  S[0]  = 3;
  S[1]  = 21;
  CsmWriteLe16 (S + 2, 0x0300);
  S[4]  = 1;                          // Manufacturer
  S[5]  = 0x03;                       // Type: Desktop
  S[6]  = 2;                          // Version
  S[7]  = 0;                          // Serial Number
  S[8]  = 0;                          // Asset Tag
  S[9]  = 0x03;                       // Boot-up State: Safe
  S[10] = 0x03;                       // Power Supply State: Safe
  S[11] = 0x03;                       // Thermal State: Safe
  S[12] = 0x03;                       // Security Status: None
  S[17] = 0;                          // Height: Unspecified
  S[18] = 1;                          // Number of Power Cords
  B.Pos += 21;
  SmbiosAppendStr (&B, "Aurora Silicon");
  SmbiosAppendStr (&B, "1.0");
  SmbiosEndStruct (&B, Start, CSM_TRUE);

  // --- Type 4: Processor Information (42 bytes) ---
  Start = B.Pos;
  S     = B.Buf + B.Pos;
  CsmZeroMem (S, 42);
  S[0] = 4;
  S[1] = 42;
  CsmWriteLe16 (S + 2, 0x0400);
  S[4] = 1;                           // Socket Designation
  S[5] = 0x03;                        // Processor Type: Central Processor
  S[6] = 0xB3;                        // Processor Family: Xeon / Core
  S[7] = 2;                           // Manufacturer
  CsmWriteLe32 (S + 8, 0x000206A7u);  // Processor ID (EAX signature)
  CsmWriteLe32 (S + 12, 0xBFEBFBFFu); // Processor ID (EDX features)
  S[16] = 3;                          // Processor Version
  S[17] = 0x8C;                       // Voltage: 1.2V
  CsmWriteLe16 (S + 18, 100);         // External Clock: 100 MHz
  CsmWriteLe16 (S + 20, 3000);        // Max Speed: 3000 MHz
  CsmWriteLe16 (S + 22, 3000);        // Current Speed: 3000 MHz
  S[24] = 0x41;                       // Status: Populated & Enabled
  S[25] = 0x01;                       // Processor Upgrade: Other
  CsmWriteLe16 (S + 26, 0xFFFF);      // L1 Cache Handle
  CsmWriteLe16 (S + 28, 0xFFFF);      // L2 Cache Handle
  CsmWriteLe16 (S + 30, 0xFFFF);      // L3 Cache Handle
  CSM_U8 CpuCnt = (CSM_U8)((M->NumVcpus >= 1u && M->NumVcpus <= CSM_MAX_VCPUS) ? M->NumVcpus : 1u);
  S[35] = CpuCnt;                     // Core Count
  S[36] = CpuCnt;                     // Core Enabled
  S[37] = CpuCnt;                     // Thread Count
  CsmWriteLe16 (S + 38, 0x0004);      // Processor Characteristics: 64-bit Capable
  CsmWriteLe16 (S + 40, 0x00B3);      // Processor Family 2
  B.Pos += 42;
  SmbiosAppendStr (&B, "CPU0");
  SmbiosAppendStr (&B, "GenuineIntel");
  SmbiosAppendStr (&B, "Aurora Virtual x86_64 CPU");
  SmbiosEndStruct (&B, Start, CSM_TRUE);

  // --- Type 16: Physical Memory Array (23 bytes) ---
  Start = B.Pos;
  S     = B.Buf + B.Pos;
  CsmZeroMem (S, 23);
  S[0] = 16;
  S[1] = 23;
  CsmWriteLe16 (S + 2, 0x1000);
  S[4] = 0x03;                        // Location: System board
  S[5] = 0x03;                        // Use: System memory
  S[6] = 0x03;                        // Memory Error Correction: None
  if (RamKb >= 0x80000000ULL) {
    MaxCapKb = 0x80000000u;
    CsmWriteLe64 (S + 15, RamBytes);  // Extended Maximum Capacity (bytes)
  } else {
    MaxCapKb = (CSM_U32)RamKb;
  }
  CsmWriteLe32 (S + 7, MaxCapKb);
  CsmWriteLe16 (S + 11, 0xFFFE);      // Memory Error Info Handle: Not Provided
  CsmWriteLe16 (S + 13, 1);           // Number of Memory Devices
  B.Pos += 23;
  SmbiosEndStruct (&B, Start, CSM_FALSE);

  // --- Type 17: Memory Device (34 bytes) ---
  Start = B.Pos;
  S     = B.Buf + B.Pos;
  CsmZeroMem (S, 34);
  S[0] = 17;
  S[1] = 34;
  CsmWriteLe16 (S + 2, 0x1100);
  CsmWriteLe16 (S + 4, 0x1000);       // Physical Memory Array Handle
  CsmWriteLe16 (S + 6, 0xFFFE);       // Error Info Handle
  CsmWriteLe16 (S + 8, 64);           // Total Width (bits)
  CsmWriteLe16 (S + 10, 64);          // Data Width (bits)
  if (RamMb >= 0x7FFFULL) {
    MemSizeField = 0x7FFF;
    CsmWriteLe32 (S + 28, (CSM_U32)RamMb);  // Extended Size (MB)
  } else {
    MemSizeField = (CSM_U16)RamMb;
  }
  CsmWriteLe16 (S + 12, MemSizeField);
  S[14] = 0x09;                       // Form Factor: DIMM
  S[15] = 0;                          // Device Set
  S[16] = 1;                          // Device Locator
  S[17] = 2;                          // Bank Locator
  S[18] = 0x18;                       // Memory Type: DDR3
  CsmWriteLe16 (S + 19, 0x0080);      // Type Detail: Synchronous
  CsmWriteLe16 (S + 21, 1600);        // Speed: 1600 MT/s
  S[23] = 3;                          // Manufacturer
  CsmWriteLe16 (S + 32, 1600);        // Configured Memory Clock Speed
  B.Pos += 34;
  SmbiosAppendStr (&B, "DIMM 0");
  SmbiosAppendStr (&B, "BANK 0");
  SmbiosAppendStr (&B, "Aurora Silicon");
  SmbiosEndStruct (&B, Start, CSM_TRUE);

  // --- Type 19: Memory Array Mapped Address (31 bytes) ---
  Start = B.Pos;
  S     = B.Buf + B.Pos;
  CsmZeroMem (S, 31);
  S[0] = 19;
  S[1] = 31;
  CsmWriteLe16 (S + 2, 0x1300);
  if (RamKb > 0xFFFFFFFFULL) {
    CsmWriteLe32 (S + 4, 0xFFFFFFFFu);
    CsmWriteLe32 (S + 8, 0xFFFFFFFFu);
    CsmWriteLe64 (S + 15, 0ULL);
    CsmWriteLe64 (S + 23, RamBytes - 1ULL);
  } else {
    EndKb = (RamKb > 0) ? (CSM_U32)(RamKb - 1ULL) : 0u;
    CsmWriteLe32 (S + 4, 0u);
    CsmWriteLe32 (S + 8, EndKb);
  }
  CsmWriteLe16 (S + 12, 0x1000);      // Memory Array Handle
  S[14] = 1;                          // Partition Width
  B.Pos += 31;
  SmbiosEndStruct (&B, Start, CSM_FALSE);

  // --- Type 127: End-of-Table (4 bytes) ---
  Start = B.Pos;
  S     = B.Buf + B.Pos;
  CsmZeroMem (S, 4);
  S[0] = 127;
  S[1] = 4;
  CsmWriteLe16 (S + 2, 0x7F00);
  B.Pos += 4;
  SmbiosEndStruct (&B, Start, CSM_FALSE);

  // --- SMBIOS 2.7 Entry Point Structure (31 bytes at CSM_SMBIOS_GPA_BASE) ---
  CsmZeroMem (Eps, sizeof (Eps));
  CsmCopyMem (Eps + 0, "_SM_", 4);
  Eps[4] = 0;                                             // Entry Point Checksum
  Eps[5] = 0x1F;                                          // Entry Point Length (31)
  Eps[6] = 2;                                             // Major Version 2
  Eps[7] = 7;                                             // Minor Version 7
  CsmWriteLe16 (Eps + 8, B.MaxStructSize);                // Max Structure Size
  Eps[10] = 0;                                            // Entry Point Revision
  CsmCopyMem (Eps + 16, "_DMI_", 5);                      // Intermediate Anchor
  Eps[21] = 0;                                            // Intermediate Checksum
  CsmWriteLe16 (Eps + 22, (CSM_U16)B.Pos);                // Structure Table Length
  CsmWriteLe32 (Eps + 24, (CSM_U32)(CSM_SMBIOS_GPA_BASE + CSM_SMBIOS_TBL_OFF));
  CsmWriteLe16 (Eps + 28, B.StructCount);                 // Number of Structures
  Eps[30] = 0x27;                                         // SMBIOS BCD Revision 2.7

  // Compute Intermediate Checksum (bytes 16..30) first, then Entry Point Checksum (bytes 0..30)
  Eps[21] = AcpiChecksum (Eps + 16, 15);
  Eps[4]  = AcpiChecksum (Eps, 31);

  CsmPhysWrite (M, CSM_SMBIOS_GPA_BASE, sizeof (Eps), Eps);
  CsmPhysWrite (M, CSM_SMBIOS_GPA_BASE + CSM_SMBIOS_TBL_OFF, (CSM_U32)B.Pos, B.Buf);

  M->SmbiosGpa = CSM_SMBIOS_GPA_BASE;
}

// ---------------------------------------------------------------------------
// ACPI 2.0 Table Builder
// ---------------------------------------------------------------------------

void
CsmAcpiBuildTables (
  CSM_MACHINE  *M
  )
{
  CSM_U64  ReclaimCur;
  CSM_U64  FacsGpa;
  CSM_U64  DsdtGpa;
  CSM_U64  FadtGpa;
  CSM_U64  MadtGpa;
  CSM_U64  HpetGpa;
  CSM_U64  RsdtGpa;
  CSM_U64  XsdtGpa;

  CSM_U8   Facs[64];
  CSM_U8   DsdtHdr[36];
  CSM_U8   Fadt[244];
  CSM_U8   Madt[128u + CSM_MAX_VCPUS * 8u];
  CSM_SIZE MadtLen;
  CSM_U8   Hpet[56];
  CSM_U8   Rsdt[48];
  CSM_U8   Xsdt[60];
  CSM_U8   Rsdp[36];
  CSM_U32  FadtFlags;
  CSM_U8   DsdtSum;
  CSM_SIZE I;

  if (!M) {
    return;
  }

  ReclaimCur = M->FwReserveBase + CSM_ACPI_RECLAIM_OFF;
  FacsGpa    = CSM_ALIGN_UP (M->FwReserveBase + CSM_ACPI_NVS_OFF, 64ULL);

  // 1. FACS (64 bytes in ACPI NVS region)
  CsmZeroMem (Facs, sizeof (Facs));
  CsmCopyMem (Facs + 0, "FACS", 4);
  CsmWriteLe32 (Facs + 4, (CSM_U32)sizeof (Facs));
  Facs[32] = 1;  // Version 1
  CsmPhysWrite (M, FacsGpa, (CSM_U32)sizeof (Facs), Facs);

  // 2. DSDT (precompiled AML from AuroraCsmDsdtAml.h, placed in ACPI Reclaim)
  DsdtGpa = CSM_ALIGN_UP (ReclaimCur, 16ULL);
  CsmPhysWrite (M, DsdtGpa, (CSM_U32)sizeof (gAuroraCsmDsdtAml), gAuroraCsmDsdtAml);
  // Verify and enforce exact checksum on DSDT
  DsdtSum = 0;
  for (I = 0; I < sizeof (gAuroraCsmDsdtAml); I++) {
    if (I != 9) {
      DsdtSum = (CSM_U8)(DsdtSum + gAuroraCsmDsdtAml[I]);
    }
  }
  CsmCopyMem (DsdtHdr, gAuroraCsmDsdtAml, 36);
  DsdtHdr[9] = (CSM_U8)(0u - DsdtSum);
  CsmPhysWrite (M, DsdtGpa, 36, DsdtHdr);
  ReclaimCur = DsdtGpa + sizeof (gAuroraCsmDsdtAml);

  // 3. FADT (FACP, ACPI 2.0 Revision 3, 244 bytes)
  FadtGpa = CSM_ALIGN_UP (ReclaimCur, 16ULL);
  CsmZeroMem (Fadt, sizeof (Fadt));
  AcpiFillHeader (Fadt, "FACP", (CSM_U32)sizeof (Fadt), 3, "CSMFADT ");

  CsmWriteLe32 (Fadt + 36, (CSM_U32)FacsGpa);       // FIRMWARE_CTRL
  CsmWriteLe32 (Fadt + 40, (CSM_U32)DsdtGpa);       // DSDT
  Fadt[44] = 0;                                     // Reserved (ACPI 2.0)
  Fadt[45] = 1;                                     // Preferred_PM_Profile: Desktop
  CsmWriteLe16 (Fadt + 46, 9);                      // SCI_INT = IRQ 9
  CsmWriteLe32 (Fadt + 48, 0x000000B2u);            // SMI_CMD
  Fadt[52] = 0xF1;                                  // ACPI_ENABLE
  Fadt[53] = 0xF0;                                  // ACPI_DISABLE
  Fadt[54] = 0;                                     // S4BIOS_REQ
  Fadt[55] = 0;                                     // PSTATE_CNT
  CsmWriteLe32 (Fadt + 56, 0x00000600u);            // PM1a_EVT_BLK
  CsmWriteLe32 (Fadt + 60, 0x00000000u);            // PM1b_EVT_BLK
  CsmWriteLe32 (Fadt + 64, 0x00000604u);            // PM1a_CNT_BLK
  CsmWriteLe32 (Fadt + 68, 0x00000000u);            // PM1b_CNT_BLK
  CsmWriteLe32 (Fadt + 72, 0x00000000u);            // PM2_CNT_BLK
  CsmWriteLe32 (Fadt + 76, 0x00000608u);            // PM_TMR_BLK
  CsmWriteLe32 (Fadt + 80, 0x00000620u);            // GPE0_BLK
  CsmWriteLe32 (Fadt + 84, 0x00000000u);            // GPE1_BLK
  Fadt[88] = 4;                                     // PM1_EVT_LEN
  Fadt[89] = 2;                                     // PM1_CNT_LEN
  Fadt[90] = 0;                                     // PM2_CNT_LEN
  Fadt[91] = 4;                                     // PM_TMR_LEN
  Fadt[92] = 8;                                     // GPE0_BLK_LEN
  Fadt[93] = 0;                                     // GPE1_BLK_LEN
  Fadt[94] = 0;                                     // GPE1_BASE
  Fadt[95] = 0;                                     // CST_CNT
  CsmWriteLe16 (Fadt + 96, 0x0FFF);                 // P_LVL2_LAT (disabled)
  CsmWriteLe16 (Fadt + 98, 0x0FFF);                 // P_LVL3_LAT (disabled)
  CsmWriteLe16 (Fadt + 100, 0);                     // FLUSH_SIZE
  CsmWriteLe16 (Fadt + 102, 0);                     // FLUSH_STRIDE
  Fadt[104] = 0;                                    // DUTY_OFFSET
  Fadt[105] = 0;                                    // DUTY_WIDTH
  Fadt[106] = 0;                                    // DAY_ALRM
  Fadt[107] = 0;                                    // MON_ALRM
  Fadt[108] = 0x32;                                 // CENTURY (CMOS 0x32)
  CsmWriteLe16 (Fadt + 109, 0x0003);                // IAPC_BOOT_ARCH: LEGACY_DEVICES | 8042
  Fadt[111] = 0;                                    // Reserved

  // Flags: WBINVD (0) | PROC_C1 (2) | PWR_BUTTON (4) | SLP_BUTTON (5) |
  //        FIX_RTC (6) | TMR_VAL_EXT (8, 32-bit PM_TMR) | RESET_REG_SUP (10).
  // HW_REDUCED_ACPI (20) MUST remain 0 for Windows 7!
  FadtFlags = (1u << 0) | (1u << 2) | (1u << 4) | (1u << 5) |
              (1u << 6) | (1u << 8) | (1u << 10);
  CsmWriteLe32 (Fadt + 112, FadtFlags);

  // RESET_REG: System I/O 0xCF9, 8-bit, value 0x06
  AcpiWriteGas (Fadt + 116, 1, 8, 0, 1, 0x0000000000000CF9ULL);
  Fadt[128] = 0x06;                                 // RESET_VALUE

  // 64-bit Extended Addresses (ACPI 2.0)
  CsmWriteLe64 (Fadt + 132, FacsGpa);               // X_FIRMWARE_CTRL
  CsmWriteLe64 (Fadt + 140, DsdtGpa);               // X_DSDT
  AcpiWriteGas (Fadt + 148, 1, 32, 0, 2, 0x0600ULL);// X_PM1a_EVT_BLK
  AcpiWriteGas (Fadt + 172, 1, 16, 0, 2, 0x0604ULL);// X_PM1a_CNT_BLK
  AcpiWriteGas (Fadt + 208, 1, 32, 0, 3, 0x0608ULL);// X_PM_TMR_BLK
  AcpiWriteGas (Fadt + 220, 1, 64, 0, 1, 0x0620ULL);// X_GPE0_BLK

  AcpiFinalizeTable (Fadt, sizeof (Fadt));
  CsmPhysWrite (M, FadtGpa, (CSM_U32)sizeof (Fadt), Fadt);
  ReclaimCur = FadtGpa + sizeof (Fadt);

  // 4. MADT (APIC, Revision 2)
  MadtGpa = CSM_ALIGN_UP (ReclaimCur, 16ULL);
  CsmZeroMem (Madt, sizeof (Madt));
  MadtLen = 36;
  CsmWriteLe32 (Madt + MadtLen, (CSM_U32)CSM_GPA_LAPIC_BASE);  // Local APIC Address
  MadtLen += 4;
  CsmWriteLe32 (Madt + MadtLen, 0x00000001u);                  // Flags: PCAT_COMPAT
  MadtLen += 4;

  // Type 0: Processor Local APIC (CPUs 0..NumVcpus-1, APIC IDs 0..N-1, Enabled)
  {
    CSM_U32 N = (M->NumVcpus >= 1u && M->NumVcpus <= CSM_MAX_VCPUS) ? M->NumVcpus : 1u;
    for (CSM_U32 CpuIdx = 0; CpuIdx < N; CpuIdx++) {
      Madt[MadtLen + 0] = 0;                            // Type
      Madt[MadtLen + 1] = 8;                            // Length
      Madt[MadtLen + 2] = (CSM_U8)CpuIdx;               // ACPI Processor ID
      Madt[MadtLen + 3] = (CSM_U8)CpuIdx;               // APIC ID
      CsmWriteLe32 (Madt + MadtLen + 4, 1u);            // Flags: Enabled
      MadtLen += 8;
    }
  }

  // Type 1: I/O APIC (ID 0, 0xFEC00000, GSI Base 0)
  Madt[MadtLen + 0] = 1;                            // Type
  Madt[MadtLen + 1] = 12;                           // Length
  Madt[MadtLen + 2] = 0;                            // I/O APIC ID
  Madt[MadtLen + 3] = 0;                            // Reserved
  CsmWriteLe32 (Madt + MadtLen + 4, (CSM_U32)CSM_GPA_IOAPIC_BASE);
  CsmWriteLe32 (Madt + MadtLen + 8, 0u);            // GSI Base
  MadtLen += 12;

  // Type 2: Interrupt Source Override (ISA IRQ 0 -> GSI 2, bus-conforming)
  Madt[MadtLen + 0] = 2;                            // Type
  Madt[MadtLen + 1] = 10;                           // Length
  Madt[MadtLen + 2] = 0;                            // Bus: ISA
  Madt[MadtLen + 3] = 0;                            // Source: IRQ 0
  CsmWriteLe32 (Madt + MadtLen + 4, 2u);            // GSI 2
  CsmWriteLe16 (Madt + MadtLen + 8, 0x0000);        // Flags: conforms to ISA
  MadtLen += 10;

  // Type 2: Interrupt Source Override (ISA IRQ 9 -> GSI 9, Active-Low Level)
  Madt[MadtLen + 0] = 2;                            // Type
  Madt[MadtLen + 1] = 10;                           // Length
  Madt[MadtLen + 2] = 0;                            // Bus: ISA
  Madt[MadtLen + 3] = 9;                            // Source: IRQ 9 (ACPI SCI)
  CsmWriteLe32 (Madt + MadtLen + 4, 9u);            // GSI 9
  CsmWriteLe16 (Madt + MadtLen + 8, 0x000F);        // Polarity=ActiveLow(11b) | Trigger=Level(11b)
  MadtLen += 10;

  // Type 4: Local APIC NMI (All processors, LINT1, Active-High Edge)
  Madt[MadtLen + 0] = 4;                            // Type
  Madt[MadtLen + 1] = 6;                            // Length
  Madt[MadtLen + 2] = 0xFF;                         // ACPI Processor UID (All)
  CsmWriteLe16 (Madt + MadtLen + 3, 0x0005);        // Active-High(01b) | Edge(01b)
  Madt[MadtLen + 5] = 1;                            // LINT1
  MadtLen += 6;

  AcpiFillHeader (Madt, "APIC", (CSM_U32)MadtLen, 2, "CSMMADT ");
  AcpiFinalizeTable (Madt, MadtLen);
  CsmPhysWrite (M, MadtGpa, (CSM_U32)MadtLen, Madt);
  ReclaimCur = MadtGpa + MadtLen;

  // 5. HPET Table (56 bytes, Revision 1)
  HpetGpa = CSM_ALIGN_UP (ReclaimCur, 16ULL);
  CsmZeroMem (Hpet, sizeof (Hpet));
  AcpiFillHeader (Hpet, "HPET", (CSM_U32)sizeof (Hpet), 1, "CSMHPET ");
  CsmWriteLe32 (Hpet + 36, 0x0000A201u);            // Event Timer Block ID (matches HPET CAP[31:0])
  AcpiWriteGas (Hpet + 40, 0, 64, 0, 0, CSM_GPA_HPET_BASE);
  Hpet[52] = 0;                                     // HPET Number
  CsmWriteLe16 (Hpet + 53, 0x0080);                 // Minimum Clock Tick
  Hpet[55] = 0;                                     // Page Protection
  AcpiFinalizeTable (Hpet, sizeof (Hpet));
  CsmPhysWrite (M, HpetGpa, (CSM_U32)sizeof (Hpet), Hpet);
  ReclaimCur = HpetGpa + sizeof (Hpet);

  // 6. RSDT (3 entries: FADT, MADT, HPET -> 36 + 12 = 48 bytes)
  RsdtGpa = CSM_ALIGN_UP (ReclaimCur, 16ULL);
  CsmZeroMem (Rsdt, sizeof (Rsdt));
  AcpiFillHeader (Rsdt, "RSDT", (CSM_U32)sizeof (Rsdt), 1, "CSMRSDT ");
  CsmWriteLe32 (Rsdt + 36, (CSM_U32)FadtGpa);
  CsmWriteLe32 (Rsdt + 40, (CSM_U32)MadtGpa);
  CsmWriteLe32 (Rsdt + 44, (CSM_U32)HpetGpa);
  AcpiFinalizeTable (Rsdt, sizeof (Rsdt));
  CsmPhysWrite (M, RsdtGpa, (CSM_U32)sizeof (Rsdt), Rsdt);
  ReclaimCur = RsdtGpa + sizeof (Rsdt);

  // 7. XSDT (3 entries: FADT, MADT, HPET -> 36 + 24 = 60 bytes)
  XsdtGpa = CSM_ALIGN_UP (ReclaimCur, 16ULL);
  CsmZeroMem (Xsdt, sizeof (Xsdt));
  AcpiFillHeader (Xsdt, "XSDT", (CSM_U32)sizeof (Xsdt), 1, "CSMXSDT ");
  CsmWriteLe64 (Xsdt + 36, FadtGpa);
  CsmWriteLe64 (Xsdt + 44, MadtGpa);
  CsmWriteLe64 (Xsdt + 52, HpetGpa);
  AcpiFinalizeTable (Xsdt, sizeof (Xsdt));
  CsmPhysWrite (M, XsdtGpa, (CSM_U32)sizeof (Xsdt), Xsdt);

  // 8. RSDP v2 (36 bytes at CSM_GPA_RSDP_BASE = 0xE0000)
  CsmZeroMem (Rsdp, sizeof (Rsdp));
  CsmCopyMem (Rsdp + 0, "RSD PTR ", 8);
  Rsdp[8] = 0;                                      // ACPI 1.0 Checksum (bytes 0..19)
  CsmCopyMem (Rsdp + 9, "AURORA", 6);
  Rsdp[15] = 2;                                     // Revision 2 (ACPI 2.0+)
  CsmWriteLe32 (Rsdp + 16, (CSM_U32)RsdtGpa);       // RsdtAddress
  CsmWriteLe32 (Rsdp + 20, (CSM_U32)sizeof (Rsdp)); // Length (36)
  CsmWriteLe64 (Rsdp + 24, XsdtGpa);                // XsdtAddress
  Rsdp[32] = 0;                                     // Extended Checksum (bytes 0..35)
  Rsdp[8]  = AcpiChecksum (Rsdp, 20);
  Rsdp[32] = AcpiChecksum (Rsdp, sizeof (Rsdp));
  CsmPhysWrite (M, CSM_GPA_RSDP_BASE, (CSM_U32)sizeof (Rsdp), Rsdp);

  M->AcpiRsdpGpa = CSM_GPA_RSDP_BASE;

  // 9. SMBIOS 2.7 Entry Point + Structures at 0xE1000
  BuildSmbiosTables (M);
}
