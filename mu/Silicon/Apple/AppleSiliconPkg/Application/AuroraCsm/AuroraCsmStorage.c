/** @file
  Aurora CSM - Virtual Storage Subsystem (AHCI 1.3 + PIIX3 IDE/ATAPI + BM DMA).

  Provides Intel ICH9 AHCI 1.3 (Port 0 = ATAPI CD-ROM, Port 1 = SATA HDD) and
  legacy PIIX3 Primary/Secondary IDE with Bus Master DMA and a shared SCSI MMC
  ATAPI packet engine for Microsoft Windows 7 SP1 x64 & x86 inbox drivers
  (msahci.sys, pciide.sys, atapi.sys, cdrom.sys, disk.sys).

  Copyright (c) 2026 Aurora Silicon
  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include "AuroraCsmMachine.h"

// ---------------------------------------------------------------------------
// Static Fallback Bounce Buffers & IDE LBA48/DMA Shadow State
// ---------------------------------------------------------------------------

#define CSM_AHCI_TMP_FALLBACK_SIZE  (256u * 1024u)
#define CSM_IDE_PIO_FALLBACK_SIZE   (128u * 1024u)

static CSM_U8   sAhciFallbackTmp[CSM_AHCI_TMP_FALLBACK_SIZE];
static CSM_U8   sIdeFallbackPio[2][CSM_IDE_PIO_FALLBACK_SIZE];

// LBA48 High-Order Bytes (HOB): [0]=SectorCount, [1]=LbaLow, [2]=LbaMid, [3]=LbaHigh
static CSM_U8   sIdeHob[2][4];
// Pending IDE Bus Master DMA request metadata per channel
typedef struct {
  CSM_BOOL  Pending;
  CSM_BOOL  IsWrite;
  CSM_BOOL  IsAtapi;
  CSM_U64   ByteOffset;
  CSM_U32   ByteLength;
  CSM_U32   DriveId;
  CSM_BOOL  UsePioBuf;
  CSM_BOOL  AtapiErr;
} IDE_DMA_REQ;

static IDE_DMA_REQ  sIdeDma[2];

// ---------------------------------------------------------------------------
// Endian & ATA String Helpers
// ---------------------------------------------------------------------------

static inline CSM_U16
ReadBe16 (
  const CSM_U8  *P
  )
{
  return (CSM_U16)(((CSM_U16)P[0] << 8) | (CSM_U16)P[1]);
}

static inline CSM_U32
ReadBe32 (
  const CSM_U8  *P
  )
{
  return ((CSM_U32)P[0] << 24) | ((CSM_U32)P[1] << 16) |
         ((CSM_U32)P[2] << 8)  | (CSM_U32)P[3];
}

static inline void
WriteBe16 (
  CSM_U8   *P,
  CSM_U16  V
  )
{
  P[0] = (CSM_U8)((V >> 8) & 0xFFu);
  P[1] = (CSM_U8)(V & 0xFFu);
}

static inline void
WriteBe32 (
  CSM_U8   *P,
  CSM_U32  V
  )
{
  P[0] = (CSM_U8)((V >> 24) & 0xFFu);
  P[1] = (CSM_U8)((V >> 16) & 0xFFu);
  P[2] = (CSM_U8)((V >> 8) & 0xFFu);
  P[3] = (CSM_U8)(V & 0xFFu);
}

static void
AtaPutStr (
  CSM_U16     *Words,
  CSM_SIZE    StartWord,
  CSM_SIZE    NumWords,
  const char  *Str
  )
{
  CSM_SIZE  I;
  CSM_SIZE  Len;
  CSM_U8    C0;
  CSM_U8    C1;

  Len = CsmStrLen (Str);
  for (I = 0; I < NumWords; I++) {
    C0 = (I * 2 < Len) ? (CSM_U8)Str[I * 2] : (CSM_U8)' ';
    C1 = (I * 2 + 1 < Len) ? (CSM_U8)Str[I * 2 + 1] : (CSM_U8)' ';
    Words[StartWord + I] = (CSM_U16)(((CSM_U16)C0 << 8) | (CSM_U16)C1);
  }
}

static CSM_U64
StorageGetDiskSize (
  CSM_MACHINE  *M,
  CSM_U32      DriveId
  )
{
  if (!M || !M->Host.GetDiskSize) {
    return 0;
  }
  return M->Host.GetDiskSize (M->Host.Ctx, DriveId);
}

static CSM_BOOL
StorageReadDiskPadded (
  CSM_MACHINE  *M,
  CSM_U32      DriveId,
  CSM_U64      ByteOffset,
  CSM_U32      Length,
  CSM_U8       *OutBuf
  )
{
  CSM_U64  DiskSize;
  CSM_U32  Avail;

  if (Length == 0) {
    return CSM_TRUE;
  }
  if (!M || !M->Host.ReadDisk) {
    CsmZeroMem (OutBuf, Length);
    return CSM_FALSE;
  }

  DiskSize = StorageGetDiskSize (M, DriveId);
  if (ByteOffset >= DiskSize) {
    CsmZeroMem (OutBuf, Length);
    return CSM_TRUE;
  }

  if (ByteOffset + Length > DiskSize) {
    Avail = (CSM_U32)(DiskSize - ByteOffset);
    CsmZeroMem (OutBuf + Avail, Length - Avail);
  } else {
    Avail = Length;
  }

  return M->Host.ReadDisk (M->Host.Ctx, DriveId, ByteOffset, Avail, OutBuf);
}

static CSM_BOOL
StorageWriteDisk (
  CSM_MACHINE   *M,
  CSM_U32       DriveId,
  CSM_U64       ByteOffset,
  CSM_U32       Length,
  const CSM_U8  *InBuf
  )
{
  if (Length == 0) {
    return CSM_TRUE;
  }
  if (!M || !M->Host.WriteDisk) {
    return CSM_FALSE;
  }
  return M->Host.WriteDisk (M->Host.Ctx, DriveId, ByteOffset, Length, InBuf);
}

// ---------------------------------------------------------------------------
// ATA IDENTIFY (0xEC) and IDENTIFY PACKET (0xA1) Builders
// ---------------------------------------------------------------------------

static void
BuildIdentifyHdd (
  CSM_MACHINE  *M,
  CSM_U8       Out512[512]
  )
{
  CSM_U16   W[256];
  CSM_U64   DiskSize;
  CSM_U64   TotalSectors;
  CSM_U32   Lba28;
  CSM_U8    Sum;
  CSM_SIZE  I;

  CsmZeroMem (W, sizeof (W));
  DiskSize     = StorageGetDiskSize (M, CSM_DRIVE_HDD);
  TotalSectors = DiskSize / 512ULL;
  Lba28        = (TotalSectors > 0x0FFFFFFFULL) ? 0x0FFFFFFFu : (CSM_U32)TotalSectors;

  W[0]  = 0x0040u;                               // Fixed disk
  W[1]  = 16383u;                                // Cylinders
  W[3]  = 16u;                                   // Heads
  W[6]  = 63u;                                   // Sectors/track
  AtaPutStr (W, 10, 10, "ACSM-HDD-0001");
  AtaPutStr (W, 23, 4,  "1.0");
  AtaPutStr (W, 27, 20, "AURORA CSM VIRTUAL HDD");
  W[47] = 0x8010u;                               // Max 16 sectors per R/W multiple
  W[49] = 0x0300u;                               // LBA + DMA supported
  W[50] = 0x4000u;                               // Capabilities valid
  W[53] = 0x0007u;                               // Words 54-58, 64-70, 88 valid
  W[54] = 16383u;
  W[55] = 16u;
  W[56] = 63u;
  W[57] = (CSM_U16)(Lba28 & 0xFFFFu);
  W[58] = (CSM_U16)((Lba28 >> 16) & 0xFFFFu);
  W[59] = 0x0110u;                               // Multiple sector setting valid (16)
  W[60] = (CSM_U16)(Lba28 & 0xFFFFu);
  W[61] = (CSM_U16)((Lba28 >> 16) & 0xFFFFu);
  W[63] = 0x0407u;                               // MWDMA0-2 supported, MWDMA2 active
  W[64] = 0x0003u;                               // PIO3-4 supported
  W[65] = 120u;
  W[66] = 120u;
  W[67] = 120u;
  W[68] = 120u;
  W[75] = 0x001Fu;                               // Queue depth 32
  W[76] = 0x0006u;                               // SATA Gen1 + Gen2
  W[80] = 0x01F0u;                               // ATA-4 .. ATA-8
  W[82] = 0x346Bu;                               // Write cache, power mgmt, buffers
  W[83] = 0x7400u;                               // LBA48 (bit 10) + FLUSH CACHE (EXT)
  W[84] = 0x4000u;
  W[85] = 0x3469u;
  W[86] = 0xB400u;                               // LBA48 enabled
  W[87] = 0x4000u;
  W[88] = 0x407Fu;                               // UDMA0-6 supported, UDMA6 active
  W[93] = 0x6001u;                               // Hardware reset result
  W[100] = (CSM_U16)(TotalSectors & 0xFFFFULL);
  W[101] = (CSM_U16)((TotalSectors >> 16) & 0xFFFFULL);
  W[102] = (CSM_U16)((TotalSectors >> 32) & 0xFFFFULL);
  W[103] = (CSM_U16)((TotalSectors >> 48) & 0xFFFFULL);
  W[106] = 0x4000u;                              // 512-byte sectors

  for (I = 0; I < 256; I++) {
    CsmWriteLe16 (Out512 + I * 2, W[I]);
  }
  Out512[510] = 0xA5;
  Sum = 0;
  for (I = 0; I < 511; I++) {
    Sum = (CSM_U8)(Sum + Out512[I]);
  }
  Out512[511] = (CSM_U8)(0u - Sum);
}

static void
BuildIdentifyAtapi (
  CSM_U8  Out512[512]
  )
{
  CSM_U16   W[256];
  CSM_U8    Sum;
  CSM_SIZE  I;

  CsmZeroMem (W, sizeof (W));

  W[0]  = 0x85C0u;                               // ATAPI, CD-ROM (5), Removable, 12B packet
  AtaPutStr (W, 10, 10, "ACSM-CD-0001");
  AtaPutStr (W, 23, 4,  "1.0");
  AtaPutStr (W, 27, 20, "AURORA CSM ATAPI CD-ROM");
  W[49] = 0x0300u;                               // DMA + LBA supported
  W[53] = 0x0007u;                               // Words 64-70, 88 valid
  W[62] = 0x0000u;
  W[63] = 0x0407u;                               // MWDMA0-2 supported, MWDMA2 active
  W[64] = 0x0003u;                               // PIO3-4
  W[65] = 120u;
  W[66] = 120u;
  W[67] = 120u;
  W[68] = 120u;
  W[71] = 30u;
  W[72] = 30u;
  W[76] = 0x0006u;                               // SATA Gen1 + Gen2
  W[80] = 0x01F0u;                               // ATA/ATAPI-4 .. 8
  W[82] = 0x0214u;                               // PACKET + DEVICE RESET + Removable
  W[83] = 0x4000u;
  W[84] = 0x4000u;
  W[85] = 0x0214u;
  W[86] = 0x4000u;
  W[87] = 0x4000u;
  W[88] = 0x407Fu;                               // UDMA0-6 supported, UDMA6 active
  W[93] = 0x6001u;

  for (I = 0; I < 256; I++) {
    CsmWriteLe16 (Out512 + I * 2, W[I]);
  }
  Out512[510] = 0xA5;
  Sum = 0;
  for (I = 0; I < 511; I++) {
    Sum = (CSM_U8)(Sum + Out512[I]);
  }
  Out512[511] = (CSM_U8)(0u - Sum);
}

// ---------------------------------------------------------------------------
// Shared ATAPI SCSI MMC Packet Engine (CSM_DRIVE_CDROM)
// ---------------------------------------------------------------------------

typedef struct {
  CSM_BOOL  CheckCondition;   // TRUE -> error, Sense updated
  CSM_BOOL  IsDiskRead;       // TRUE -> stream ByteLen from CDROM at ByteOff
  CSM_U64   DiskByteOff;
  CSM_U32   DiskByteLen;
  CSM_U32   MetaLen;          // Bytes written into MetaBuf (when !IsDiskRead)
} ATAPI_RESULT;

static void
LbaToMsf (
  CSM_U32  Lba,
  CSM_U8   Out[4]
  )
{
  CSM_U32  Adj;
  CSM_U32  Min;

  Adj    = Lba + 150u;
  Min    = Adj / (75u * 60u);
  Out[0] = 0;
  Out[1] = (CSM_U8)((Min > 255u) ? 255u : Min);
  Out[2] = (CSM_U8)((Adj / 75u) % 60u);
  Out[3] = (CSM_U8)(Adj % 75u);
}

static void
AtapiSetSense (
  CSM_U8        *SenseKey,
  CSM_U8        *Asc,
  CSM_U8        *Ascq,
  CSM_U8        Sk,
  CSM_U8        Code,
  CSM_U8        Qual,
  ATAPI_RESULT  *Res
  )
{
  *SenseKey           = Sk;
  *Asc                = Code;
  *Ascq               = Qual;
  Res->CheckCondition = CSM_TRUE;
  Res->IsDiskRead     = CSM_FALSE;
  Res->MetaLen        = 0;
}

static void
AtapiHandlePacket (
  CSM_MACHINE   *M,
  const CSM_U8  Cdb[12],
  CSM_U8        *SenseKey,
  CSM_U8        *Asc,
  CSM_U8        *Ascq,
  CSM_U8        *MetaBuf,
  CSM_U32       MetaCap,
  ATAPI_RESULT  *Res
  )
{
  CSM_U8   Op;
  CSM_U64  CdSize;
  CSM_U64  TotalBlocks;
  CSM_U32  LastLba;
  CSM_U32  AllocLen;
  CSM_U32  Lba;
  CSM_U32  Blocks;

  CsmZeroMem (Res, sizeof (*Res));
  Op          = Cdb[0];
  CdSize      = StorageGetDiskSize (M, CSM_DRIVE_CDROM);
  TotalBlocks = (CdSize + 2047ULL) / 2048ULL;
  LastLba     = (TotalBlocks > 0) ? (CSM_U32)(TotalBlocks - 1ULL) : 0u;

  switch (Op) {
    case 0x00:  // TEST UNIT READY
      if (CdSize == 0) {
        AtapiSetSense (SenseKey, Asc, Ascq, 0x02, 0x3A, 0x00, Res);
      } else {
        *SenseKey = 0; *Asc = 0; *Ascq = 0;
      }
      return;

    case 0x03:  // REQUEST SENSE
    {
      CSM_U8  Sense[18];
      CsmZeroMem (Sense, sizeof (Sense));
      Sense[0]  = 0x70;
      Sense[2]  = *SenseKey;
      Sense[7]  = 10;
      Sense[12] = *Asc;
      Sense[13] = *Ascq;
      *SenseKey = 0; *Asc = 0; *Ascq = 0;
      AllocLen  = Cdb[4];
      if (AllocLen == 0) {
        AllocLen = 18;
      }
      Res->MetaLen = CSM_MIN (AllocLen, CSM_MIN ((CSM_U32)sizeof (Sense), MetaCap));
      CsmCopyMem (MetaBuf, Sense, Res->MetaLen);
      return;
    }

    case 0x12:  // INQUIRY
    {
      CSM_BOOL  Evpd;
      CSM_U8    Page;
      CSM_U8    Inq[36];

      Evpd     = (Cdb[1] & 0x01u) != 0;
      Page     = Cdb[2];
      AllocLen = ReadBe16 (Cdb + 3);
      if (AllocLen == 0) {
        return;
      }

      if (!Evpd) {
        CsmZeroMem (Inq, sizeof (Inq));
        Inq[0] = 0x05;  // CD/DVD-ROM
        Inq[1] = 0x80;  // Removable
        Inq[2] = 0x05;  // SPC-3
        Inq[3] = 0x32;  // Response data format 2
        Inq[4] = 31;    // Additional length (36 - 5)
        CsmCopyMem (Inq + 8,  "AURORA  ", 8);
        CsmCopyMem (Inq + 16, "CSM ATAPI CDROM ", 16);
        CsmCopyMem (Inq + 32, "1.0 ", 4);
        Res->MetaLen = CSM_MIN (AllocLen, CSM_MIN ((CSM_U32)sizeof (Inq), MetaCap));
        CsmCopyMem (MetaBuf, Inq, Res->MetaLen);
      } else if (Page == 0x00) {
        static const CSM_U8  Vpd0[6] = { 0x05, 0x00, 0x00, 0x02, 0x00, 0x80 };
        Res->MetaLen = CSM_MIN (AllocLen, CSM_MIN ((CSM_U32)sizeof (Vpd0), MetaCap));
        CsmCopyMem (MetaBuf, Vpd0, Res->MetaLen);
      } else if (Page == 0x80) {
        static const CSM_U8  Vpd80[12] = {
          0x05, 0x80, 0x00, 0x08, 'A', 'C', 'S', 'M', 'C', 'D', '0', '1'
        };
        Res->MetaLen = CSM_MIN (AllocLen, CSM_MIN ((CSM_U32)sizeof (Vpd80), MetaCap));
        CsmCopyMem (MetaBuf, Vpd80, Res->MetaLen);
      } else {
        AtapiSetSense (SenseKey, Asc, Ascq, 0x05, 0x24, 0x00, Res);
      }
      return;
    }

    case 0x1A:  // MODE SENSE (6)
    case 0x5A:  // MODE SENSE (10)
    {
      CSM_BOOL  Is10;
      CSM_U8    PageCode;
      CSM_U8    Buf[64];
      CSM_U32   HdrLen;
      CSM_U32   Pos;

      Is10     = (Op == 0x5A);
      PageCode = (CSM_U8)(Cdb[2] & 0x3Fu);
      AllocLen = Is10 ? (CSM_U32)ReadBe16 (Cdb + 7) : (CSM_U32)Cdb[4];
      CsmZeroMem (Buf, sizeof (Buf));
      HdrLen = Is10 ? 8u : 4u;
      Pos    = HdrLen;

      if (Is10) {
        Buf[2] = (CdSize > 0) ? 0x70u : 0x71u;  // 120mm data disc / no disc
      } else {
        Buf[1] = (CdSize > 0) ? 0x70u : 0x71u;
      }

      if (PageCode == 0x01 || PageCode == 0x3F) {
        // Read/Write Error Recovery Parameters Page (0x01, 12 bytes)
        Buf[Pos + 0] = 0x01;
        Buf[Pos + 1] = 0x0A;
        Pos += 12;
      }
      if (PageCode == 0x2A || PageCode == 0x3F) {
        // CD/DVD Capabilities & Mechanical Status Page (0x2A, 28 bytes)
        Buf[Pos + 0]  = 0x2A;
        Buf[Pos + 1]  = 0x1A;                   // Page length 26
        Buf[Pos + 2]  = 0x07;                   // Reads CD-R, CD-RW, Method 2
        Buf[Pos + 3]  = 0x00;                   // Read-only
        Buf[Pos + 4]  = 0x71;                   // Audio, Mode 2 Form 1/2, Multisession
        Buf[Pos + 5]  = 0x60;                   // CD-DA / accurate
        Buf[Pos + 6]  = 0x29;                   // Tray loading, Lock, Eject
        Buf[Pos + 7]  = 0x00;
        WriteBe16 (Buf + Pos + 8,  0x108Au);    // Max read speed (4234 KB/s)
        WriteBe16 (Buf + Pos + 10, 0x0002u);    // Volume levels
        WriteBe16 (Buf + Pos + 12, 0x0800u);    // Buffer size 2048 KB
        WriteBe16 (Buf + Pos + 14, 0x108Au);    // Current read speed
        Pos += 28;
      } else if (PageCode != 0x01 && PageCode != 0x0E) {
        AtapiSetSense (SenseKey, Asc, Ascq, 0x05, 0x24, 0x00, Res);
        return;
      }

      if (Is10) {
        WriteBe16 (Buf + 0, (CSM_U16)(Pos - 2u));
      } else {
        Buf[0] = (CSM_U8)(Pos - 1u);
      }

      Res->MetaLen = CSM_MIN (AllocLen, CSM_MIN (Pos, MetaCap));
      CsmCopyMem (MetaBuf, Buf, Res->MetaLen);
      return;
    }

    case 0x1B:  // START/STOP UNIT
    case 0x1E:  // PREVENT/ALLOW MEDIUM REMOVAL
    case 0x2B:  // SEEK (10)
    case 0x35:  // SYNCHRONIZE CACHE
      *SenseKey = 0; *Asc = 0; *Ascq = 0;
      return;

    case 0x25:  // READ CAPACITY (10)
    {
      CSM_U8  Cap[8];
      if (CdSize == 0) {
        AtapiSetSense (SenseKey, Asc, Ascq, 0x02, 0x3A, 0x00, Res);
        return;
      }
      WriteBe32 (Cap + 0, LastLba);
      WriteBe32 (Cap + 4, 2048u);
      Res->MetaLen = CSM_MIN (8u, MetaCap);
      CsmCopyMem (MetaBuf, Cap, Res->MetaLen);
      return;
    }

    case 0x28:  // READ (10)
    case 0xA8:  // READ (12)
      if (CdSize == 0) {
        AtapiSetSense (SenseKey, Asc, Ascq, 0x02, 0x3A, 0x00, Res);
        return;
      }
      Lba    = ReadBe32 (Cdb + 2);
      Blocks = (Op == 0x28) ? (CSM_U32)ReadBe16 (Cdb + 7) : ReadBe32 (Cdb + 6);
      if (Blocks == 0) {
        return;
      }
      if ((CSM_U64)Lba >= TotalBlocks) {
        AtapiSetSense (SenseKey, Asc, Ascq, 0x05, 0x21, 0x00, Res);
        return;
      }
      Res->IsDiskRead  = CSM_TRUE;
      Res->DiskByteOff = (CSM_U64)Lba * 2048ULL;
      Res->DiskByteLen = Blocks * 2048u;
      return;

    case 0x43:  // READ TOC / PMA / ATIP
    {
      CSM_BOOL  Msf;
      CSM_U8    Format;
      CSM_U8    Track;
      CSM_U8    Toc[64];
      CSM_U32   Len;

      if (CdSize == 0) {
        AtapiSetSense (SenseKey, Asc, Ascq, 0x02, 0x3A, 0x00, Res);
        return;
      }
      Msf      = (Cdb[1] & 0x02u) != 0;
      Format   = (CSM_U8)(Cdb[2] & 0x0Fu);
      if (Format == 0) {
        Format = (CSM_U8)((Cdb[9] >> 6) & 0x03u);
      }
      Track    = Cdb[6];
      AllocLen = ReadBe16 (Cdb + 7);
      CsmZeroMem (Toc, sizeof (Toc));

      if (Format == 0) {
        // Formatted TOC
        CSM_U32  Pos;
        Toc[2] = 1;  // First track
        Toc[3] = 1;  // Last track
        Pos    = 4;
        if (Track <= 1) {
          Toc[Pos + 1] = 0x14;  // ADR=1, Control=4 (Data track)
          Toc[Pos + 2] = 0x01;  // Track 1
          if (Msf) {
            LbaToMsf (0, Toc + Pos + 4);
          } else {
            WriteBe32 (Toc + Pos + 4, 0u);
          }
          Pos += 8;
        }
        // Lead-out track 0xAA
        Toc[Pos + 1] = 0x14;
        Toc[Pos + 2] = 0xAA;
        if (Msf) {
          LbaToMsf ((CSM_U32)TotalBlocks, Toc + Pos + 4);
        } else {
          WriteBe32 (Toc + Pos + 4, (CSM_U32)TotalBlocks);
        }
        Pos += 8;
        WriteBe16 (Toc + 0, (CSM_U16)(Pos - 2u));
        Len = Pos;
      } else if (Format == 1) {
        // Multi-session info
        WriteBe16 (Toc + 0, 10u);
        Toc[2]  = 1;     // First complete session
        Toc[3]  = 1;     // Last complete session
        Toc[5]  = 0x14;
        Toc[6]  = 0x01;  // First track in last session
        if (Msf) {
          LbaToMsf (0, Toc + 8);
        } else {
          WriteBe32 (Toc + 8, 0u);
        }
        Len = 12;
      } else if (Format == 2) {
        // Raw Full TOC (4 descriptors: A0, A1, A2, Track 1)
        CSM_U8  MsfEnd[4];
        LbaToMsf ((CSM_U32)TotalBlocks, MsfEnd);
        WriteBe16 (Toc + 0, 46u);
        Toc[2] = 1;
        Toc[3] = 1;
        // Descriptor 0: A0 (First track = 1, CD-ROM disc type = 0)
        Toc[4 + 0] = 1; Toc[4 + 1] = 0x14; Toc[4 + 3] = 0xA0; Toc[4 + 8] = 1;
        // Descriptor 1: A1 (Last track = 1)
        Toc[15 + 0] = 1; Toc[15 + 1] = 0x14; Toc[15 + 3] = 0xA1; Toc[15 + 8] = 1;
        // Descriptor 2: A2 (Lead-out MSF)
        Toc[26 + 0] = 1; Toc[26 + 1] = 0x14; Toc[26 + 3] = 0xA2;
        Toc[26 + 8] = MsfEnd[1]; Toc[26 + 9] = MsfEnd[2]; Toc[26 + 10] = MsfEnd[3];
        // Descriptor 3: Track 1 at 00:02:00
        Toc[37 + 0] = 1; Toc[37 + 1] = 0x14; Toc[37 + 3] = 0x01;
        Toc[37 + 8] = 0; Toc[37 + 9] = 2; Toc[37 + 10] = 0;
        Len = 48;
      } else {
        AtapiSetSense (SenseKey, Asc, Ascq, 0x05, 0x24, 0x00, Res);
        return;
      }

      Res->MetaLen = CSM_MIN (AllocLen, CSM_MIN (Len, MetaCap));
      CsmCopyMem (MetaBuf, Toc, Res->MetaLen);
      return;
    }

    case 0x46:  // GET CONFIGURATION
    {
      CSM_U8   Rt;
      CSM_U16  StartFeat;
      CSM_U16  CurProf;
      CSM_U8   Buf[96];
      CSM_U32  Pos;

      Rt        = (CSM_U8)(Cdb[1] & 0x03u);
      StartFeat = ReadBe16 (Cdb + 2);
      AllocLen  = ReadBe16 (Cdb + 7);
      CurProf   = (CdSize > 700ULL * 1024ULL * 1024ULL) ? 0x0010u : 0x0008u;  // DVD-ROM or CD-ROM
      if (CdSize == 0) {
        CurProf = 0x0000u;
      }

      CsmZeroMem (Buf, sizeof (Buf));
      WriteBe16 (Buf + 6, CurProf);
      Pos = 8;

      // Feature 0x0000: Profile List (12 bytes)
      if ((Rt == 2 && StartFeat == 0x0000) || (Rt != 2 && StartFeat <= 0x0000)) {
        WriteBe16 (Buf + Pos + 0, 0x0000u);
        Buf[Pos + 2] = 0x03;  // Persistent | Current
        Buf[Pos + 3] = 8;
        WriteBe16 (Buf + Pos + 4, 0x0010u);  // DVD-ROM
        Buf[Pos + 6] = (CurProf == 0x0010u) ? 0x01u : 0x00u;
        WriteBe16 (Buf + Pos + 8, 0x0008u);  // CD-ROM
        Buf[Pos + 10] = (CurProf == 0x0008u) ? 0x01u : 0x00u;
        Pos += 12;
      }
      // Feature 0x0001: Core Feature (12 bytes)
      if ((Rt == 2 && StartFeat == 0x0001) || (Rt != 2 && StartFeat <= 0x0001)) {
        WriteBe16 (Buf + Pos + 0, 0x0001u);
        Buf[Pos + 2] = 0x0B;  // Version 2, Persistent | Current
        Buf[Pos + 3] = 8;
        WriteBe32 (Buf + Pos + 4, 0x00000002u);  // ATAPI interface
        Buf[Pos + 8] = 0x01;                     // DBE=1
        Pos += 12;
      }
      // Feature 0x0002: Morphing Feature (8 bytes)
      if ((Rt == 2 && StartFeat == 0x0002) || (Rt != 2 && StartFeat <= 0x0002)) {
        WriteBe16 (Buf + Pos + 0, 0x0002u);
        Buf[Pos + 2] = 0x07;
        Buf[Pos + 3] = 4;
        Buf[Pos + 4] = 0x02;  // OCEvent
        Pos += 8;
      }
      // Feature 0x0003: Removable Medium Feature (8 bytes)
      if ((Rt == 2 && StartFeat == 0x0003) || (Rt != 2 && StartFeat <= 0x0003)) {
        WriteBe16 (Buf + Pos + 0, 0x0003u);
        Buf[Pos + 2] = 0x03;
        Buf[Pos + 3] = 4;
        Buf[Pos + 4] = 0x29;  // Tray type, Eject, Lock
        Pos += 8;
      }
      // Feature 0x0010: Random Readable Feature (12 bytes)
      if ((Rt == 2 && StartFeat == 0x0010) || (Rt != 2 && StartFeat <= 0x0010)) {
        WriteBe16 (Buf + Pos + 0, 0x0010u);
        Buf[Pos + 2] = (CdSize > 0) ? 0x01u : 0x00u;
        Buf[Pos + 3] = 8;
        WriteBe32 (Buf + Pos + 4, 2048u);
        WriteBe16 (Buf + Pos + 8, 1u);
        Pos += 12;
      }
      // Feature 0x001E: CD Read Feature (8 bytes)
      if ((Rt == 2 && StartFeat == 0x001E) || (Rt != 2 && StartFeat <= 0x001E)) {
        WriteBe16 (Buf + Pos + 0, 0x001Eu);
        Buf[Pos + 2] = (CurProf == 0x0008u) ? 0x01u : 0x00u;
        Buf[Pos + 3] = 4;
        Pos += 8;
      }
      // Feature 0x001F: DVD Read Feature (8 bytes)
      if ((Rt == 2 && StartFeat == 0x001F) || (Rt != 2 && StartFeat <= 0x001F)) {
        WriteBe16 (Buf + Pos + 0, 0x001Fu);
        Buf[Pos + 2] = (CurProf == 0x0010u) ? 0x01u : 0x00u;
        Buf[Pos + 3] = 4;
        Pos += 8;
      }

      WriteBe32 (Buf + 0, Pos - 4u);
      Res->MetaLen = CSM_MIN (AllocLen, CSM_MIN (Pos, MetaCap));
      CsmCopyMem (MetaBuf, Buf, Res->MetaLen);
      return;
    }

    case 0x4A:  // GET EVENT STATUS NOTIFICATION
    {
      CSM_BOOL  Polled;
      CSM_U8    ClassReq;
      CSM_U8    Buf[8];
      CSM_U32   Len;

      Polled   = (Cdb[1] & 0x01u) != 0;
      ClassReq = Cdb[4];
      AllocLen = ReadBe16 (Cdb + 7);
      if (!Polled) {
        AtapiSetSense (SenseKey, Asc, Ascq, 0x05, 0x24, 0x00, Res);
        return;
      }
      CsmZeroMem (Buf, sizeof (Buf));
      Buf[3] = 0x10;  // Supported class: Media (bit 4)
      if (ClassReq & 0x10u) {
        WriteBe16 (Buf + 0, 6u);                   // Event data len (bytes after header[0..1])
        Buf[2] = 0x04;                             // Notification class = Media (4)
        Buf[4] = 0x00;                             // Media event = No Change
        Buf[5] = (CdSize > 0) ? 0x02u : 0x00u;     // Bit 1 = Media Present, Bit 0 = Door Closed
        Len    = 8;
      } else {
        WriteBe16 (Buf + 0, 2u);
        Buf[2] = 0x80;                             // NEA = No Event Available
        Len    = 4;
      }
      Res->MetaLen = CSM_MIN (AllocLen, CSM_MIN (Len, MetaCap));
      CsmCopyMem (MetaBuf, Buf, Res->MetaLen);
      return;
    }

    case 0x51:  // READ DISC INFORMATION
    {
      CSM_U8  Info[34];
      if (CdSize == 0) {
        AtapiSetSense (SenseKey, Asc, Ascq, 0x02, 0x3A, 0x00, Res);
        return;
      }
      AllocLen = ReadBe16 (Cdb + 7);
      CsmZeroMem (Info, sizeof (Info));
      WriteBe16 (Info + 0, 32u);
      Info[2] = 0x0E;  // Finalized disc, complete last session
      Info[3] = 1;     // First track
      Info[4] = 1;     // Number of sessions (LSB)
      Info[5] = 1;     // First track in last session (LSB)
      Info[6] = 1;     // Last track in last session (LSB)
      Res->MetaLen = CSM_MIN (AllocLen, CSM_MIN ((CSM_U32)sizeof (Info), MetaCap));
      CsmCopyMem (MetaBuf, Info, Res->MetaLen);
      return;
    }

    case 0xBD:  // MECHANISM STATUS
    {
      CSM_U8  St[8];
      AllocLen = ReadBe16 (Cdb + 8);
      CsmZeroMem (St, sizeof (St));
      Res->MetaLen = CSM_MIN (AllocLen, CSM_MIN ((CSM_U32)sizeof (St), MetaCap));
      CsmCopyMem (MetaBuf, St, Res->MetaLen);
      return;
    }

    default:
      AtapiSetSense (SenseKey, Asc, Ascq, 0x05, 0x20, 0x00, Res);
      return;
  }
}

// ---------------------------------------------------------------------------
// AHCI 1.3 Controller (PCI 00:1F.2, ABAR = 0xFEBF0000, IRQ 11)
// ---------------------------------------------------------------------------

static void
AhciUpdateIrq (
  CSM_MACHINE  *M
  )
{
  CSM_U32   I;
  CSM_U32   Pending;
  CSM_BOOL  Assert;

  Pending = 0;
  for (I = 0; I < CSM_AHCI_PORTS; I++) {
    if ((M->Ahci.Ports[I].Is & M->Ahci.Ports[I].Ie) != 0) {
      Pending |= (1u << I);
    }
  }
  M->Ahci.Is |= Pending;

  Assert = ((M->Ahci.Ghc & 0x02u) != 0) && (M->Ahci.Is != 0);
  CsmIrqSet (M, 11, Assert);
}

static void
AhciWriteD2hFis (
  CSM_MACHINE    *M,
  CSM_AHCI_PORT  *P,
  CSM_U8         Status,
  CSM_U8         Error,
  CSM_U64        Lba,
  CSM_U16        SecCount,
  CSM_U8         Device,
  CSM_BOOL       RaiseInt
  )
{
  CSM_U64  FbBase;
  CSM_U8   Fis[20];

  P->Tfd = (CSM_U32)Status | ((CSM_U32)Error << 8);
  FbBase = ((CSM_U64)P->Fbu << 32) | (CSM_U64)(P->Fb & ~0xFFu);
  if (FbBase == 0 || (P->Cmd & (1u << 4)) == 0) {
    return;
  }

  CsmZeroMem (Fis, sizeof (Fis));
  Fis[0]  = 0x34;                              // Register D2H FIS
  Fis[1]  = RaiseInt ? 0x40u : 0x00u;          // Interrupt bit
  Fis[2]  = Status;
  Fis[3]  = Error;
  Fis[4]  = (CSM_U8)(Lba & 0xFFu);
  Fis[5]  = (CSM_U8)((Lba >> 8) & 0xFFu);
  Fis[6]  = (CSM_U8)((Lba >> 16) & 0xFFu);
  Fis[7]  = Device;
  Fis[8]  = (CSM_U8)((Lba >> 24) & 0xFFu);
  Fis[9]  = (CSM_U8)((Lba >> 32) & 0xFFu);
  Fis[10] = (CSM_U8)((Lba >> 40) & 0xFFu);
  Fis[12] = (CSM_U8)(SecCount & 0xFFu);
  Fis[13] = (CSM_U8)((SecCount >> 8) & 0xFFu);

  CsmPhysWrite (M, FbBase + 0x40ULL, (CSM_U32)sizeof (Fis), Fis);
}

static void
AhciWritePioSetupFis (
  CSM_MACHINE    *M,
  CSM_AHCI_PORT  *P,
  CSM_U8         EndStatus,
  CSM_U8         Error,
  CSM_U16        XferCount,
  CSM_BOOL       DevToHost
  )
{
  CSM_U64  FbBase;
  CSM_U8   Fis[20];

  FbBase = ((CSM_U64)P->Fbu << 32) | (CSM_U64)(P->Fb & ~0xFFu);
  if (FbBase == 0 || (P->Cmd & (1u << 4)) == 0) {
    return;
  }

  CsmZeroMem (Fis, sizeof (Fis));
  Fis[0]  = 0x5F;                              // PIO Setup FIS
  Fis[1]  = DevToHost ? 0x60u : 0x40u;         // I=1, D=DevToHost
  Fis[2]  = 0x58;                              // Status with DRQ
  Fis[3]  = Error;
  Fis[15] = EndStatus;
  CsmWriteLe16 (Fis + 16, XferCount);

  CsmPhysWrite (M, FbBase + 0x20ULL, (CSM_U32)sizeof (Fis), Fis);
}

static void
AhciPostSignatureFis (
  CSM_MACHINE    *M,
  CSM_AHCI_PORT  *P,
  CSM_BOOL       RaiseInt
  )
{
  CSM_U64  SigLba;

  if (!P->Present) {
    P->Sig  = 0xFFFFFFFFu;
    P->Ssts = 0;
    P->Tfd  = 0x0000007Fu;
    return;
  }

  P->Ssts = 0x00000113u;  // Active, Gen1, Device present + Phy comm
  if (P->IsAtapi) {
    P->Sig = 0xEB140101u;
    SigLba = 0x00EB1401ULL;  // LbaLow=0x01, LbaMid=0x14, LbaHigh=0xEB
  } else {
    P->Sig = 0x00000101u;
    SigLba = 0x00000001ULL;  // LbaLow=0x01, LbaMid=0x00, LbaHigh=0x00
  }

  AhciWriteD2hFis (M, P, 0x50, 0x01, SigLba, 1, 0x00, RaiseInt);
}

static void
AhciResetPort (
  CSM_MACHINE  *M,
  CSM_U32      Idx
  )
{
  CSM_AHCI_PORT  *P;
  CSM_U64        Sz;

  P = &M->Ahci.Ports[Idx];
  CsmZeroMem (P, sizeof (*P));

  if (Idx == 0) {
    Sz         = StorageGetDiskSize (M, CSM_DRIVE_CDROM);
    P->IsAtapi = CSM_TRUE;
    P->DriveId = CSM_DRIVE_CDROM;
    P->Present = (Sz > 0);
  } else {
    Sz         = StorageGetDiskSize (M, CSM_DRIVE_HDD);
    P->IsAtapi = CSM_FALSE;
    P->DriveId = CSM_DRIVE_HDD;
    P->Present = (Sz > 0);
  }

  if (P->Present) {
    P->Cmd  = 0x00000006u | (P->IsAtapi ? (1u << 24) : 0u);  // POD | SUD | ATAPI
    P->Ssts = 0x00000113u;
    P->Tfd  = 0x00000050u;
    P->Sig  = P->IsAtapi ? 0xEB140101u : 0x00000101u;
  } else {
    P->Cmd  = 0x00000000u;
    P->Ssts = 0x00000000u;
    P->Tfd  = 0x0000007Fu;
    P->Sig  = 0xFFFFFFFFu;
  }
}

static void
AhciResetHba (
  CSM_MACHINE  *M
  )
{
  CSM_U64  HddSize;
  CSM_U32  I;

  HddSize = StorageGetDiskSize (M, CSM_DRIVE_HDD);

  // CAP: S64A (31) | SCLO (24) | ISS=Gen2 (21) | SAM (18) | PMD (15) |
  //      SSC (14) | PSC (13) | NCS=31 (12:8) | NP=1 (4:0, 2 ports)
  M->Ahci.Cap  = 0x8124FF01u;
  M->Ahci.Ghc  = 0x80000000u;  // AE=1 (AHCI Enable), IE=0
  M->Ahci.Is   = 0;
  M->Ahci.Pi   = (HddSize > 0) ? 0x00000003u : 0x00000001u;
  M->Ahci.Vs   = 0x00010300u;  // AHCI 1.3.0
  M->Ahci.Cap2 = 0;

  for (I = 0; I < CSM_AHCI_PORTS; I++) {
    AhciResetPort (M, I);
  }
  AhciUpdateIrq (M);
}

// Scatter-gather PRDT transfer helpers (arbitrary transfer sizes!)
typedef struct {
  CSM_U64   Ctba;
  CSM_U16   Prdtl;
  CSM_U16   CurEntry;
  CSM_U32   CurOff;
  CSM_U32   TotalXfer;
  CSM_BOOL  AnyIntBit;
} AHCI_PRDT_CURSOR;

static void
AhciPrdtInit (
  AHCI_PRDT_CURSOR  *Cur,
  CSM_U64           Ctba,
  CSM_U16           Prdtl
  )
{
  Cur->Ctba      = Ctba;
  Cur->Prdtl     = Prdtl;
  Cur->CurEntry  = 0;
  Cur->CurOff    = 0;
  Cur->TotalXfer = 0;
  Cur->AnyIntBit = CSM_FALSE;
}

static CSM_U32
AhciPrdtCopyToGuest (
  CSM_MACHINE       *M,
  AHCI_PRDT_CURSOR  *Cur,
  const CSM_U8      *Src,
  CSM_U32           Len
  )
{
  CSM_U32  Done;

  Done = 0;
  while (Done < Len && Cur->CurEntry < Cur->Prdtl) {
    CSM_U8   Ent[16];
    CSM_U64  Dba;
    CSM_U32  Dw3;
    CSM_U32  EntLen;
    CSM_U32  Avail;
    CSM_U32  Chunk;

    CsmPhysRead (M, Cur->Ctba + 0x80ULL + (CSM_U64)Cur->CurEntry * 16ULL, 16, Ent);
    Dba    = (CSM_U64)CsmReadLe32 (Ent + 0) | ((CSM_U64)CsmReadLe32 (Ent + 4) << 32);
    Dw3    = CsmReadLe32 (Ent + 12);
    EntLen = (Dw3 & 0x003FFFFFu) + 1u;
    if (Dw3 & 0x80000000u) {
      Cur->AnyIntBit = CSM_TRUE;
    }

    Avail = EntLen - Cur->CurOff;
    Chunk = CSM_MIN (Len - Done, Avail);
    CsmPhysWrite (M, Dba + Cur->CurOff, Chunk, Src + Done);

    Done           += Chunk;
    Cur->CurOff    += Chunk;
    Cur->TotalXfer += Chunk;
    if (Cur->CurOff >= EntLen) {
      Cur->CurEntry++;
      Cur->CurOff = 0;
    }
  }
  return Done;
}

static CSM_U32
AhciPrdtCopyFromGuest (
  CSM_MACHINE       *M,
  AHCI_PRDT_CURSOR  *Cur,
  CSM_U8            *Dst,
  CSM_U32           Len
  )
{
  CSM_U32  Done;

  Done = 0;
  while (Done < Len && Cur->CurEntry < Cur->Prdtl) {
    CSM_U8   Ent[16];
    CSM_U64  Dba;
    CSM_U32  Dw3;
    CSM_U32  EntLen;
    CSM_U32  Avail;
    CSM_U32  Chunk;

    CsmPhysRead (M, Cur->Ctba + 0x80ULL + (CSM_U64)Cur->CurEntry * 16ULL, 16, Ent);
    Dba    = (CSM_U64)CsmReadLe32 (Ent + 0) | ((CSM_U64)CsmReadLe32 (Ent + 4) << 32);
    Dw3    = CsmReadLe32 (Ent + 12);
    EntLen = (Dw3 & 0x003FFFFFu) + 1u;
    if (Dw3 & 0x80000000u) {
      Cur->AnyIntBit = CSM_TRUE;
    }

    Avail = EntLen - Cur->CurOff;
    Chunk = CSM_MIN (Len - Done, Avail);
    CsmPhysRead (M, Dba + Cur->CurOff, Chunk, Dst + Done);

    Done           += Chunk;
    Cur->CurOff    += Chunk;
    Cur->TotalXfer += Chunk;
    if (Cur->CurOff >= EntLen) {
      Cur->CurEntry++;
      Cur->CurOff = 0;
    }
  }
  return Done;
}

static CSM_U32
AhciStreamDiskToPrdt (
  CSM_MACHINE       *M,
  CSM_U32           DriveId,
  CSM_U64           ByteOffset,
  CSM_U32           TotalBytes,
  AHCI_PRDT_CURSOR  *Cur
  )
{
  CSM_U8   *Tmp;
  CSM_U32  TmpSize;
  CSM_U32  Rem;
  CSM_U64  Off;
  CSM_U32  Copied;

  Tmp     = (M->Ahci.XferTmp != NULL) ? M->Ahci.XferTmp : sAhciFallbackTmp;
  TmpSize = (M->Ahci.XferTmp != NULL && M->Ahci.XferTmpSize > 0)
            ? M->Ahci.XferTmpSize
            : CSM_AHCI_TMP_FALLBACK_SIZE;

  Rem = TotalBytes;
  Off = ByteOffset;
  while (Rem > 0 && Cur->CurEntry < Cur->Prdtl) {
    CSM_U32  Chunk = CSM_MIN (Rem, TmpSize);
    StorageReadDiskPadded (M, DriveId, Off, Chunk, Tmp);
    Copied = AhciPrdtCopyToGuest (M, Cur, Tmp, Chunk);
    Off += Copied;
    Rem -= Copied;
    if (Copied == 0) {
      break;
    }
  }
  return Cur->TotalXfer;
}

static CSM_U32
AhciStreamPrdtToDisk (
  CSM_MACHINE       *M,
  CSM_U32           DriveId,
  CSM_U64           ByteOffset,
  CSM_U32           TotalBytes,
  AHCI_PRDT_CURSOR  *Cur
  )
{
  CSM_U8   *Tmp;
  CSM_U32  TmpSize;
  CSM_U32  Rem;
  CSM_U64  Off;
  CSM_U32  Copied;

  Tmp     = (M->Ahci.XferTmp != NULL) ? M->Ahci.XferTmp : sAhciFallbackTmp;
  TmpSize = (M->Ahci.XferTmp != NULL && M->Ahci.XferTmpSize > 0)
            ? M->Ahci.XferTmpSize
            : CSM_AHCI_TMP_FALLBACK_SIZE;

  Rem = TotalBytes;
  Off = ByteOffset;
  while (Rem > 0 && Cur->CurEntry < Cur->Prdtl) {
    CSM_U32  Chunk = CSM_MIN (Rem, TmpSize);
    Copied = AhciPrdtCopyFromGuest (M, Cur, Tmp, Chunk);
    if (Copied == 0) {
      break;
    }
    StorageWriteDisk (M, DriveId, Off, Copied, Tmp);
    Off += Copied;
    Rem -= Copied;
  }
  return Cur->TotalXfer;
}

static void
AhciExecSlot (
  CSM_MACHINE  *M,
  CSM_U32      PortIdx,
  CSM_U32      Slot
  )
{
  CSM_AHCI_PORT     *P;
  CSM_U64           ClbBase;
  CSM_U64           HdrAddr;
  CSM_U8            Hdr[32];
  CSM_U32           Dw0;
  CSM_U16           Prdtl;
  CSM_U64           Ctba;
  CSM_U8            Cfis[64];
  CSM_U8            Acmd[16];
  AHCI_PRDT_CURSOR  Cur;
  CSM_U8            Cmd;
  CSM_U8            Status;
  CSM_U8            Error;
  CSM_U64           RespLba;
  CSM_U16           RespSecCnt;
  CSM_BOOL          IsPio;
  CSM_BOOL          DevToHost;

  P       = &M->Ahci.Ports[PortIdx];
  ClbBase = ((CSM_U64)P->Clbu << 32) | (CSM_U64)(P->Clb & ~0x3FFu);
  HdrAddr = ClbBase + (CSM_U64)Slot * 32ULL;
  CsmPhysRead (M, HdrAddr, 32, Hdr);

  Dw0   = CsmReadLe32 (Hdr + 0);
  Prdtl = (CSM_U16)((Dw0 >> 16) & 0xFFFFu);
  Ctba  = (CSM_U64)CsmReadLe32 (Hdr + 8) | ((CSM_U64)CsmReadLe32 (Hdr + 12) << 32);
  Ctba &= ~0x7FULL;

  CsmPhysRead (M, Ctba, 64, Cfis);
  AhciPrdtInit (&Cur, Ctba, Prdtl);

  // Only Register H2D FIS (0x27)
  if (Cfis[0] != 0x27) {
    CsmPhysWrite32 (M, HdrAddr + 4ULL, 0u);
    P->Ci &= ~(1u << Slot);
    return;
  }

  // Control update (C bit == 0): check SRST (bit 2 of Control Cfis[15])
  if ((Cfis[1] & 0x80u) == 0) {
    if (Cfis[15] & 0x04u) {
      P->Tfd = 0x80u;  // BSY during soft reset
    } else {
      AhciPostSignatureFis (M, P, CSM_TRUE);
      P->Is |= 0x01u;
    }
    CsmPhysWrite32 (M, HdrAddr + 4ULL, 0u);
    P->Ci &= ~(1u << Slot);
    AhciUpdateIrq (M);
    return;
  }

  Cmd        = Cfis[2];
  Status     = 0x50;  // DRDY | DSC
  Error      = 0x00;
  RespLba    = 0;
  RespSecCnt = 0;
  IsPio      = CSM_FALSE;
  DevToHost  = CSM_TRUE;

  // ATAPI Packet Command (0xA0 or Command Header A bit)
  if (Cmd == 0xA0 || (Dw0 & (1u << 5)) != 0) {
    if (!P->IsAtapi) {
      Status = 0x51;
      Error  = 0x04;  // ABRT
    } else {
      CSM_U8        MetaBuf[256];
      ATAPI_RESULT  Res;

      CsmPhysRead (M, Ctba + 0x40ULL, 16, Acmd);
      AtapiHandlePacket (M, Acmd, &P->SenseKey, &P->Asc, &P->Ascq,
                         MetaBuf, (CSM_U32)sizeof (MetaBuf), &Res);
      if (Res.CheckCondition) {
        Status = 0x51;
        Error  = (CSM_U8)(P->SenseKey << 4);
      } else if (Res.IsDiskRead) {
        AhciStreamDiskToPrdt (M, P->DriveId, Res.DiskByteOff, Res.DiskByteLen, &Cur);
      } else if (Res.MetaLen > 0) {
        AhciPrdtCopyToGuest (M, &Cur, MetaBuf, Res.MetaLen);
      }
      RespSecCnt = 0x03;  // I/O=1, CoD=1 (Status phase)
    }
  } else {
    // Standard ATA / SATA Commands
    switch (Cmd) {
      case 0x00:  // NOP
      case 0xE7:  // FLUSH CACHE
      case 0xEA:  // FLUSH CACHE EXT
      case 0xEF:  // SET FEATURES
      case 0xC6:  // SET MULTIPLE MODE
      case 0xE0:  // STANDBY IMMEDIATE
      case 0xE1:  // IDLE IMMEDIATE
      case 0x40:  // READ VERIFY SECTORS
      case 0x42:  // READ VERIFY SECTORS EXT
        break;

      case 0xE5:  // CHECK POWER MODE
        RespSecCnt = 0xFF;  // Active / Idle
        break;

      case 0x08:  // DEVICE RESET
        AhciPostSignatureFis (M, P, CSM_TRUE);
        CsmPhysWrite32 (M, HdrAddr + 4ULL, 0u);
        P->Is |= 0x01u;
        P->Ci &= ~(1u << Slot);
        AhciUpdateIrq (M);
        return;

      case 0xEC:  // IDENTIFY DEVICE
        if (P->IsAtapi) {
          // MUST abort with ATAPI signature so msahci.sys sends 0xA1!
          Status  = 0x51;
          Error   = 0x04;
          RespLba = 0x00EB1401ULL;
        } else {
          CSM_U8  IdBuf[512];
          BuildIdentifyHdd (M, IdBuf);
          AhciPrdtCopyToGuest (M, &Cur, IdBuf, 512);
          IsPio = CSM_TRUE;
        }
        break;

      case 0xA1:  // IDENTIFY PACKET DEVICE
        if (!P->IsAtapi) {
          Status = 0x51;
          Error  = 0x04;
        } else {
          CSM_U8  IdBuf[512];
          BuildIdentifyAtapi (IdBuf);
          AhciPrdtCopyToGuest (M, &Cur, IdBuf, 512);
          IsPio = CSM_TRUE;
        }
        break;

      case 0x20:  // READ SECTORS (28-bit PIO)
      case 0xC4:  // READ MULTIPLE (28-bit PIO)
      case 0xC8:  // READ DMA (28-bit)
      case 0x24:  // READ SECTORS EXT (48-bit PIO)
      case 0x29:  // READ MULTIPLE EXT (48-bit PIO)
      case 0x25:  // READ DMA EXT (48-bit)
      {
        CSM_BOOL  Is48;
        CSM_U64   Lba;
        CSM_U32   Count;

        if (P->IsAtapi) {
          Status = 0x51;
          Error  = 0x04;
          break;
        }
        Is48 = (Cmd == 0x24 || Cmd == 0x29 || Cmd == 0x25);
        IsPio = (Cmd == 0x20 || Cmd == 0xC4 || Cmd == 0x24 || Cmd == 0x29);
        if (Is48) {
          CSM_U16  C16;
          Lba = (CSM_U64)Cfis[4] | ((CSM_U64)Cfis[5] << 8) | ((CSM_U64)Cfis[6] << 16) |
                ((CSM_U64)Cfis[8] << 24) | ((CSM_U64)Cfis[9] << 32) | ((CSM_U64)Cfis[10] << 40);
          C16   = (CSM_U16)((CSM_U16)Cfis[12] | ((CSM_U16)Cfis[13] << 8));
          Count = (C16 == 0) ? 65536u : (CSM_U32)C16;
        } else {
          Lba = (CSM_U64)Cfis[4] | ((CSM_U64)Cfis[5] << 8) | ((CSM_U64)Cfis[6] << 16) |
                ((CSM_U64)(Cfis[7] & 0x0Fu) << 24);
          Count = (Cfis[12] == 0) ? 256u : (CSM_U32)Cfis[12];
        }
        AhciStreamDiskToPrdt (M, P->DriveId, Lba * 512ULL, Count * 512u, &Cur);
        break;
      }

      case 0x30:  // WRITE SECTORS (28-bit PIO)
      case 0xC5:  // WRITE MULTIPLE (28-bit PIO)
      case 0xCA:  // WRITE DMA (28-bit)
      case 0x34:  // WRITE SECTORS EXT (48-bit PIO)
      case 0x39:  // WRITE MULTIPLE EXT (48-bit PIO)
      case 0x35:  // WRITE DMA EXT (48-bit)
      {
        CSM_BOOL  Is48;
        CSM_U64   Lba;
        CSM_U32   Count;

        if (P->IsAtapi) {
          Status = 0x51;
          Error  = 0x04;
          break;
        }
        Is48      = (Cmd == 0x34 || Cmd == 0x39 || Cmd == 0x35);
        IsPio     = (Cmd == 0x30 || Cmd == 0xC5 || Cmd == 0x34 || Cmd == 0x39);
        DevToHost = CSM_FALSE;
        if (Is48) {
          CSM_U16  C16;
          Lba = (CSM_U64)Cfis[4] | ((CSM_U64)Cfis[5] << 8) | ((CSM_U64)Cfis[6] << 16) |
                ((CSM_U64)Cfis[8] << 24) | ((CSM_U64)Cfis[9] << 32) | ((CSM_U64)Cfis[10] << 40);
          C16   = (CSM_U16)((CSM_U16)Cfis[12] | ((CSM_U16)Cfis[13] << 8));
          Count = (C16 == 0) ? 65536u : (CSM_U32)C16;
        } else {
          Lba = (CSM_U64)Cfis[4] | ((CSM_U64)Cfis[5] << 8) | ((CSM_U64)Cfis[6] << 16) |
                ((CSM_U64)(Cfis[7] & 0x0Fu) << 24);
          Count = (Cfis[12] == 0) ? 256u : (CSM_U32)Cfis[12];
        }
        AhciStreamPrdtToDisk (M, P->DriveId, Lba * 512ULL, Count * 512u, &Cur);
        break;
      }

      case 0xF8:  // READ NATIVE MAX ADDRESS (28-bit)
      case 0x27:  // READ NATIVE MAX ADDRESS EXT (48-bit)
      {
        CSM_U64  Sectors = StorageGetDiskSize (M, P->DriveId) / 512ULL;
        CSM_U64  MaxLba  = (Sectors > 0) ? (Sectors - 1ULL) : 0ULL;
        if (Cmd == 0xF8 && MaxLba > 0x0FFFFFFFULL) {
          MaxLba = 0x0FFFFFFFULL;
        }
        RespLba = MaxLba;
        break;
      }

      case 0xB0:  // SMART
        if (Cfis[3] == 0xDA) {
          RespLba = 0x00C24F00ULL;  // Threshold not exceeded
        } else {
          Status = 0x51;
          Error  = 0x04;
        }
        break;

      default:
        Status = 0x51;
        Error  = 0x04;  // ABRT
        break;
    }
  }

  // Update PRDBC in Command Header
  CsmPhysWrite32 (M, HdrAddr + 4ULL, Cur.TotalXfer);

  // Post PIO Setup FIS if PIO data command
  if (IsPio && Error == 0) {
    CSM_U16  PioCnt = (Cur.TotalXfer > 0xFFFFu) ? 0xFFFFu : (CSM_U16)Cur.TotalXfer;
    AhciWritePioSetupFis (M, P, Status, Error, PioCnt, DevToHost);
    P->Is |= 0x02u;  // PSS
  }

  // Post D2H Register FIS
  AhciWriteD2hFis (M, P, Status, Error, RespLba, RespSecCnt, 0x40, CSM_TRUE);
  P->Is |= 0x01u;  // DHRS
  if (Cur.AnyIntBit) {
    P->Is |= 0x20u;  // DPS
  }

  P->Ci &= ~(1u << Slot);
  AhciUpdateIrq (M);
}

static void
AhciProcessPortCommands (
  CSM_MACHINE  *M,
  CSM_U32      PortIdx
  )
{
  CSM_AHCI_PORT  *P;
  CSM_U32        Slot;

  P = &M->Ahci.Ports[PortIdx];
  if (!P->Present || (P->Cmd & 0x01u) == 0) {
    return;
  }

  for (Slot = 0; Slot < 32; Slot++) {
    if (P->Ci & (1u << Slot)) {
      AhciExecSlot (M, PortIdx, Slot);
    }
  }
}

CSM_U32
CsmAhciRead (
  CSM_MACHINE  *M,
  CSM_U32      Off
  )
{
  CSM_U32        PortIdx;
  CSM_U32        Reg;
  CSM_AHCI_PORT  *P;

  if (!M) {
    return 0;
  }

  if (Off < 0x100u) {
    switch (Off) {
      case 0x00: return M->Ahci.Cap;
      case 0x04: return M->Ahci.Ghc;
      case 0x08: return M->Ahci.Is;
      case 0x0C: return M->Ahci.Pi;
      case 0x10: return M->Ahci.Vs;
      case 0x24: return M->Ahci.Cap2;
      default:   return 0;
    }
  }

  PortIdx = (Off - 0x100u) / 0x80u;
  Reg     = (Off - 0x100u) % 0x80u;
  if (PortIdx >= CSM_AHCI_PORTS || (M->Ahci.Pi & (1u << PortIdx)) == 0) {
    return 0;
  }

  P = &M->Ahci.Ports[PortIdx];
  switch (Reg) {
    case 0x00: return P->Clb;
    case 0x04: return P->Clbu;
    case 0x08: return P->Fb;
    case 0x0C: return P->Fbu;
    case 0x10: return P->Is;
    case 0x14: return P->Ie;
    case 0x18: return P->Cmd;
    case 0x20: return P->Tfd;
    case 0x24: return P->Sig;
    case 0x28: return P->Ssts;
    case 0x2C: return P->Sctl;
    case 0x30: return P->Serr;
    case 0x34: return P->Sact;
    case 0x38: return P->Ci;
    default:   return 0;
  }
}

void
CsmAhciWrite (
  CSM_MACHINE  *M,
  CSM_U32      Off,
  CSM_U32      Val
  )
{
  CSM_U32        PortIdx;
  CSM_U32        Reg;
  CSM_AHCI_PORT  *P;

  if (!M) {
    return;
  }

  if (Off < 0x100u) {
    switch (Off) {
      case 0x04:  // GHC
        if (Val & 0x01u) {
          AhciResetHba (M);
          return;
        }
        M->Ahci.Ghc = (Val & 0x00000002u) | 0x80000000u;  // Preserve AE=1
        AhciUpdateIrq (M);
        return;

      case 0x08:  // IS (W1C)
        M->Ahci.Is &= ~Val;
        AhciUpdateIrq (M);
        return;

      default:
        return;
    }
  }

  PortIdx = (Off - 0x100u) / 0x80u;
  Reg     = (Off - 0x100u) % 0x80u;
  if (PortIdx >= CSM_AHCI_PORTS || (M->Ahci.Pi & (1u << PortIdx)) == 0) {
    return;
  }

  P = &M->Ahci.Ports[PortIdx];
  switch (Reg) {
    case 0x00: P->Clb  = Val & ~0x3FFu; break;
    case 0x04: P->Clbu = Val;           break;
    case 0x08: P->Fb   = Val & ~0xFFu;  break;
    case 0x0C: P->Fbu  = Val;           break;

    case 0x10:  // PxIS (W1C)
      P->Is &= ~Val;
      if ((P->Is & P->Ie) == 0) {
        M->Ahci.Is &= ~(1u << PortIdx);
      }
      AhciUpdateIrq (M);
      break;

    case 0x14:  // PxIE
      P->Ie = Val;
      if ((P->Is & P->Ie) == 0) {
        M->Ahci.Is &= ~(1u << PortIdx);
      }
      AhciUpdateIrq (M);
      break;

    case 0x18:  // PxCMD
    {
      CSM_BOOL  PrevFre = (P->Cmd & (1u << 4)) != 0;
      CSM_BOOL  NewFre  = (Val & (1u << 4)) != 0;
      CSM_BOOL  NewSt   = (Val & (1u << 0)) != 0;

      // Writable bits: ST(0), SUD(1), POD(2), FRE(4), ATAPI(24), DLAE(25), ALPE(26), ASP(27)
      P->Cmd = (Val & 0x0F000017u) | (P->IsAtapi ? (1u << 24) : 0u);
      if (NewFre) {
        P->Cmd |= (1u << 14);  // FR
      }
      if (NewSt) {
        P->Cmd |= (1u << 15);  // CR
      } else {
        P->Ci                = 0;
        P->PendingCi         = 0;
        P->PendingDeadlineNs = 0;
      }

      if (Val & (1u << 3)) {
        // CLO: Command List Override clears BSY and DRQ
        P->Tfd &= ~0x88u;
      }

      if (!PrevFre && NewFre && P->Present) {
        AhciPostSignatureFis (M, P, CSM_FALSE);
      }
      if (NewSt && P->Ci != 0) {
        if (M->NumVcpus > 1u && M->Host.GetTicksNs != NULL) {
          P->PendingCi |= P->Ci;
          P->PendingDeadlineNs = M->Host.GetTicksNs (M->Host.Ctx) + 40000ULL;
        } else {
          AhciProcessPortCommands (M, PortIdx);
        }
      }
      break;
    }

    case 0x2C:  // PxSCTL
    {
      CSM_U32  PrevDet = P->Sctl & 0x0Fu;
      CSM_U32  NewDet  = Val & 0x0Fu;
      P->Sctl = Val;
      if (NewDet == 1u) {
        // COMRESET asserted
        P->Ssts              = 0;
        P->Tfd               = 0x0000007Fu;
        P->Ci                = 0;
        P->PendingCi         = 0;
        P->PendingDeadlineNs = 0;
      } else if (NewDet == 0u && (PrevDet == 1u || P->Present)) {
        // COMRESET deasserted -> re-establish link & signature FIS
        if (P->Present) {
          P->Serr |= 0x00010000u;  // DIAG.N
          AhciPostSignatureFis (M, P, CSM_FALSE);
        } else {
          P->Ssts = 0;
          P->Tfd  = 0x0000007Fu;
          P->Sig  = 0xFFFFFFFFu;
        }
      }
      break;
    }

    case 0x30:  // PxSERR (W1C)
      P->Serr &= ~Val;
      break;

    case 0x34:  // PxSACT (R/W1S)
      P->Sact |= Val;
      break;

    case 0x38:  // PxCI (R/W1S)
      P->Ci |= Val;
      if (M->NumVcpus > 1u && M->Host.GetTicksNs != NULL) {
        // Defer completion ~40 us on SMP so StorPort finishes AhciHwStartIo before
        // another vCPU takes the AHCI completion IRQ (prevents Win11 24H2 storport race).
        P->PendingCi |= Val;
        P->PendingDeadlineNs = M->Host.GetTicksNs (M->Host.Ctx) + 40000ULL;
      } else {
        AhciProcessPortCommands (M, PortIdx);
      }
      break;

    default:
      break;
  }
}

void
CsmAhciTick (
  CSM_MACHINE  *M,
  CSM_U64      NowNs
  )
{
  CSM_U32  PortIdx;

  if (!M) {
    return;
  }
  for (PortIdx = 0; PortIdx < CSM_AHCI_PORTS; PortIdx++) {
    CSM_AHCI_PORT  *P = &M->Ahci.Ports[PortIdx];
    if (P->PendingCi != 0u && NowNs >= P->PendingDeadlineNs) {
      P->PendingCi = 0u;
      AhciProcessPortCommands (M, PortIdx);
    }
  }
}

// ---------------------------------------------------------------------------
// Legacy PIIX3 IDE / ATAPI + Bus Master DMA
// ---------------------------------------------------------------------------

static CSM_U8
IdeChannelIrq (
  CSM_U32  ChanIdx
  )
{
  return (ChanIdx == 0) ? 14u : 15u;
}

static CSM_U32
IdeChannelDriveId (
  CSM_U32  ChanIdx
  )
{
  return (ChanIdx == 0) ? CSM_DRIVE_HDD : CSM_DRIVE_CDROM;
}

static CSM_BOOL
IdeChannelIsAtapi (
  CSM_U32  ChanIdx
  )
{
  return (ChanIdx == 1);
}

static CSM_BOOL
IdeChannelHasDrive (
  CSM_MACHINE  *M,
  CSM_U32      ChanIdx
  )
{
  return StorageGetDiskSize (M, IdeChannelDriveId (ChanIdx)) > 0;
}

static CSM_BOOL
IdeDrivePresent (
  CSM_MACHINE  *M,
  CSM_U32      ChanIdx
  )
{
  CSM_IDE_CHAN  *C = &M->Ide.Chan[ChanIdx];
  if (C->SelectedDrive != 0) {
    return CSM_FALSE;  // Only Master (drive 0) populated on each channel
  }
  return IdeChannelHasDrive (M, ChanIdx);
}

static void
IdeRaiseIrq (
  CSM_MACHINE  *M,
  CSM_U32      ChanIdx
  )
{
  CSM_IDE_CHAN  *C = &M->Ide.Chan[ChanIdx];
  C->IrqPending = CSM_TRUE;
  C->BmStatus  |= 0x04u;  // Bus Master Interrupt bit
  if ((C->DevCtrl & 0x02u) == 0) {
    CsmIrqSet (M, IdeChannelIrq (ChanIdx), CSM_TRUE);
  }
}

static void
IdeClearIrq (
  CSM_MACHINE  *M,
  CSM_U32      ChanIdx
  )
{
  CSM_IDE_CHAN  *C = &M->Ide.Chan[ChanIdx];
  C->IrqPending = CSM_FALSE;
  CsmIrqSet (M, IdeChannelIrq (ChanIdx), CSM_FALSE);
}

static CSM_U8 *
IdeGetPioBuf (
  CSM_IDE_CHAN  *C,
  CSM_U32       ChanIdx,
  CSM_U32       *CapOut
  )
{
  if (C->PioBuf != NULL && C->PioBufCap > 0u) {
    if (CapOut != NULL) {
      *CapOut = C->PioBufCap;
    }
    return C->PioBuf;
  }
  if (CapOut != NULL) {
    *CapOut = CSM_IDE_PIO_FALLBACK_SIZE;
  }
  return sIdeFallbackPio[ChanIdx];
}

static void
IdeResetChannel (
  CSM_MACHINE  *M,
  CSM_U32      ChanIdx
  )
{
  CSM_IDE_CHAN  *C = &M->Ide.Chan[ChanIdx];
  CSM_BOOL      Present;

  C->DataErr          = 0x01;
  C->SectorCount      = 0x01;
  C->LbaLow           = 0x01;
  C->PioSize          = 0;
  C->PioPos           = 0;
  C->PioWrite         = CSM_FALSE;
  C->PioStreamActive  = CSM_FALSE;
  C->PioStreamDriveId = 0;
  C->PioStreamDiskOff = 0;
  C->PioStreamRem     = 0;
  C->PioChunkRem      = 0;
  C->AtapiPacketPhase = CSM_FALSE;
  C->AtapiCmdPos      = 0;
  C->AtapiDma         = 0;
  C->SenseKey         = 0;
  C->Asc              = 0;
  C->Ascq             = 0;
  CsmZeroMem (&sIdeDma[ChanIdx], sizeof (sIdeDma[ChanIdx]));

  Present = StorageGetDiskSize (M, IdeChannelDriveId (ChanIdx)) > 0;
  if (Present) {
    if (IdeChannelIsAtapi (ChanIdx)) {
      C->LbaMid  = 0x14;
      C->LbaHigh = 0xEB;
      C->Status  = 0x50;
    } else {
      C->LbaMid  = 0x00;
      C->LbaHigh = 0x00;
      C->Status  = 0x50;
    }
    C->BmStatus = 0x20;  // Drive 0 DMA capable
  } else {
    C->LbaMid   = 0xFF;
    C->LbaHigh  = 0xFF;
    C->Status   = 0xFF;  // Floating bus (no drives on channel)
    C->BmStatus = 0x00;
  }
  IdeClearIrq (M, ChanIdx);
}

static void
IdeExecuteBmDma (
  CSM_MACHINE  *M,
  CSM_U32      ChanIdx
  )
{
  CSM_IDE_CHAN  *C;
  IDE_DMA_REQ   *Req;
  CSM_U32       PrdtAddr;
  CSM_U32       Rem;
  CSM_U64       DiskOff;
  CSM_U32       BufPos;
  CSM_U8        ChunkBuf[2048];
  CSM_U32       Entries;

  C   = &M->Ide.Chan[ChanIdx];
  Req = &sIdeDma[ChanIdx];
  if (!Req->Pending) {
    return;
  }

  PrdtAddr = C->BmPrdt & ~3u;
  Rem      = Req->ByteLength;
  DiskOff  = Req->ByteOffset;
  BufPos   = 0;
  Entries  = 0;

  while (Rem > 0 && Entries < 1024u) {
    CSM_U8   Prd[8];
    CSM_U32  BufAddr;
    CSM_U32  ByteCnt;
    CSM_U16  Flags;
    CSM_U32  ToCopy;

    CsmPhysRead (M, (CSM_U64)PrdtAddr + (CSM_U64)Entries * 8ULL, 8, Prd);
    BufAddr = CsmReadLe32 (Prd + 0);
    ByteCnt = (CSM_U32)CsmReadLe16 (Prd + 4);
    Flags   = CsmReadLe16 (Prd + 6);
    if (ByteCnt == 0) {
      ByteCnt = 65536u;
    }

    ToCopy = CSM_MIN (Rem, ByteCnt);
    if (Req->UsePioBuf) {
      CSM_U32  PioCap = 0;
      CSM_U8   *Buf   = IdeGetPioBuf (C, ChanIdx, &PioCap);
      CSM_U32  Avail  = (BufPos < PioCap) ? (PioCap - BufPos) : 0u;
      CSM_U32  Safe   = CSM_MIN (ToCopy, Avail);
      if (Safe > 0u) {
        if (Req->IsWrite) {
          CsmPhysRead (M, (CSM_U64)BufAddr, Safe, Buf + BufPos);
        } else {
          CsmPhysWrite (M, (CSM_U64)BufAddr, Safe, Buf + BufPos);
        }
        BufPos += Safe;
      }
    } else {
      CSM_U32  Left = ToCopy;
      CSM_U32  Off  = 0;
      while (Left > 0) {
        CSM_U32  Step = CSM_MIN (Left, (CSM_U32)sizeof (ChunkBuf));
        if (Req->IsWrite) {
          CsmPhysRead (M, (CSM_U64)BufAddr + Off, Step, ChunkBuf);
          StorageWriteDisk (M, Req->DriveId, DiskOff, Step, ChunkBuf);
        } else {
          StorageReadDiskPadded (M, Req->DriveId, DiskOff, Step, ChunkBuf);
          CsmPhysWrite (M, (CSM_U64)BufAddr + Off, Step, ChunkBuf);
        }
        DiskOff += Step;
        Off     += Step;
        Left    -= Step;
      }
    }

    Rem -= ToCopy;
    Entries++;
    if (Flags & 0x8000u) {
      break;  // EOT
    }
  }

  Req->Pending  = CSM_FALSE;
  C->BmCmd     &= ~0x01u;
  C->BmStatus  &= ~0x01u;  // Active = 0
  C->BmStatus  |= 0x04u;   // Interrupt = 1
  if (Req->IsAtapi) {
    C->SectorCount = 0x03;  // I/O=1, CoD=1
    C->Status      = Req->AtapiErr ? 0x51u : 0x50u;
    C->DataErr     = Req->AtapiErr ? (CSM_U8)(C->SenseKey << 4) : 0u;
  } else {
    C->Status      = 0x50;
    C->DataErr     = 0x00;
  }
  IdeRaiseIrq (M, ChanIdx);
}

static void
IdeFinishAtapiPacket (
  CSM_MACHINE  *M,
  CSM_U32      ChanIdx
  )
{
  CSM_IDE_CHAN  *C;
  ATAPI_RESULT  Res;
  CSM_U8        *Buf;
  CSM_U32       PioCap;

  C   = &M->Ide.Chan[ChanIdx];
  Buf = IdeGetPioBuf (C, ChanIdx, &PioCap);
  C->AtapiPacketPhase = CSM_FALSE;
  C->PioStreamActive  = CSM_FALSE;
  C->PioStreamRem     = 0;
  C->PioChunkRem      = 0;

  AtapiHandlePacket (M, C->AtapiCmd, &C->SenseKey, &C->Asc, &C->Ascq,
                     Buf, PioCap, &Res);

  if (Res.CheckCondition) {
    C->DataErr     = (CSM_U8)(C->SenseKey << 4);
    C->SectorCount = 0x03;  // I/O=1, CoD=1
    C->Status      = 0x51;  // DRDY | DSC | ERR
    IdeRaiseIrq (M, ChanIdx);
    return;
  }

  if (C->AtapiDma && (Res.IsDiskRead || Res.MetaLen > 0)) {
    IDE_DMA_REQ  *Req = &sIdeDma[ChanIdx];
    Req->Pending    = CSM_TRUE;
    Req->IsWrite    = CSM_FALSE;
    Req->IsAtapi    = CSM_TRUE;
    Req->DriveId    = CSM_DRIVE_CDROM;
    Req->AtapiErr   = CSM_FALSE;
    if (Res.IsDiskRead) {
      Req->UsePioBuf  = CSM_FALSE;
      Req->ByteOffset = Res.DiskByteOff;
      Req->ByteLength = Res.DiskByteLen;
    } else {
      Req->UsePioBuf  = CSM_TRUE;
      Req->ByteOffset = 0;
      Req->ByteLength = CSM_MIN (Res.MetaLen, PioCap);
    }
    if (C->BmCmd & 0x01u) {
      IdeExecuteBmDma (M, ChanIdx);
    } else {
      C->Status = 0x58;  // Ready for BM DMA start
    }
    return;
  }

  // PIO transfer (streams arbitrarily large reads in PioCap chunks without ever overflowing)
  if (Res.IsDiskRead) {
    CSM_U32  LoadLen    = CSM_MIN (Res.DiskByteLen, PioCap);
    CSM_U32  FirstChunk = CSM_MIN (Res.DiskByteLen, 0x8000u);
    StorageReadDiskPadded (M, CSM_DRIVE_CDROM, Res.DiskByteOff, LoadLen, Buf);
    C->PioSize          = LoadLen;
    C->PioPos           = 0;
    C->PioWrite         = CSM_FALSE;
    C->PioStreamActive  = (Res.DiskByteLen > LoadLen);
    C->PioStreamDriveId = CSM_DRIVE_CDROM;
    C->PioStreamDiskOff = Res.DiskByteOff + (CSM_U64)LoadLen;
    C->PioStreamRem     = Res.DiskByteLen - LoadLen;
    C->PioChunkRem      = FirstChunk;
    C->SectorCount      = 0x02;  // I/O=1, CoD=0 (Data In)
    C->LbaMid           = (CSM_U8)(FirstChunk & 0xFFu);
    C->LbaHigh          = (CSM_U8)((FirstChunk >> 8) & 0xFFu);
    C->Status           = 0x58;  // DRDY | DSC | DRQ
    IdeRaiseIrq (M, ChanIdx);
  } else if (Res.MetaLen > 0) {
    // Round up odd lengths to even 16-bit word transfer
    CSM_U32  MetaClamped = CSM_MIN (Res.MetaLen, PioCap);
    CSM_U32  XferLen     = (MetaClamped + 1u) & ~1u;
    if (XferLen > PioCap) {
      XferLen = PioCap & ~1u;
    }
    if (XferLen > MetaClamped && XferLen <= PioCap) {
      Buf[MetaClamped] = 0;
    }
    C->PioSize     = XferLen;
    C->PioPos      = 0;
    C->PioWrite    = CSM_FALSE;
    C->PioChunkRem = XferLen;
    C->SectorCount = 0x02;  // I/O=1, CoD=0
    C->LbaMid      = (CSM_U8)(MetaClamped & 0xFFu);
    C->LbaHigh     = (CSM_U8)((MetaClamped >> 8) & 0xFFu);
    C->Status      = 0x58;
    IdeRaiseIrq (M, ChanIdx);
  } else {
    C->SectorCount = 0x03;  // I/O=1, CoD=1
    C->Status      = 0x50;
    IdeRaiseIrq (M, ChanIdx);
  }
}

static CSM_U64
IdeExtractLba (
  CSM_IDE_CHAN  *C,
  CSM_U32       ChanIdx,
  CSM_BOOL      Is48
  )
{
  if (Is48) {
    return (CSM_U64)C->LbaLow |
           ((CSM_U64)C->LbaMid << 8) |
           ((CSM_U64)C->LbaHigh << 16) |
           ((CSM_U64)sIdeHob[ChanIdx][1] << 24) |
           ((CSM_U64)sIdeHob[ChanIdx][2] << 32) |
           ((CSM_U64)sIdeHob[ChanIdx][3] << 40);
  }
  return (CSM_U64)C->LbaLow |
         ((CSM_U64)C->LbaMid << 8) |
         ((CSM_U64)C->LbaHigh << 16) |
         ((CSM_U64)(C->DriveHead & 0x0Fu) << 24);
}

static CSM_U32
IdeExtractCount (
  CSM_IDE_CHAN  *C,
  CSM_U32       ChanIdx,
  CSM_BOOL      Is48
  )
{
  if (Is48) {
    CSM_U16  C16 = (CSM_U16)((CSM_U16)C->SectorCount | ((CSM_U16)sIdeHob[ChanIdx][0] << 8));
    return (C16 == 0) ? 65536u : (CSM_U32)C16;
  }
  return (C->SectorCount == 0) ? 256u : (CSM_U32)C->SectorCount;
}

static CSM_U64  sIdePioWriteOff[2];

static void
IdeExecCommand (
  CSM_MACHINE  *M,
  CSM_U32      ChanIdx,
  CSM_U8       Cmd
  )
{
  CSM_IDE_CHAN  *C;
  CSM_BOOL      IsAtapi;
  CSM_U8        *Buf;
  CSM_U32       PioCap;

  C = &M->Ide.Chan[ChanIdx];
  if (!IdeDrivePresent (M, ChanIdx)) {
    C->Status  = 0x00;
    C->DataErr = 0x04;
    return;
  }

  IsAtapi = IdeChannelIsAtapi (ChanIdx);
  Buf     = IdeGetPioBuf (C, ChanIdx, &PioCap);
  C->DataErr          = 0x00;
  C->PioStreamActive  = CSM_FALSE;
  C->PioStreamRem     = 0;
  C->PioChunkRem      = 0;

  switch (Cmd) {
    case 0x08:  // ATAPI DEVICE RESET
      if (IsAtapi) {
        IdeResetChannel (M, ChanIdx);
      } else {
        C->DataErr = 0x04;
        C->Status  = 0x51;
        IdeRaiseIrq (M, ChanIdx);
      }
      return;

    case 0xEC:  // IDENTIFY DEVICE
      if (IsAtapi) {
        C->DataErr = 0x04;
        C->LbaMid  = 0x14;
        C->LbaHigh = 0xEB;
        C->Status  = 0x51;
      } else {
        BuildIdentifyHdd (M, Buf);
        C->PioSize  = 512;
        C->PioPos   = 0;
        C->PioWrite = CSM_FALSE;
        C->Status   = 0x58;
      }
      IdeRaiseIrq (M, ChanIdx);
      return;

    case 0xA1:  // IDENTIFY PACKET DEVICE
      if (!IsAtapi) {
        C->DataErr = 0x04;
        C->Status  = 0x51;
      } else {
        BuildIdentifyAtapi (Buf);
        C->PioSize  = 512;
        C->PioPos   = 0;
        C->PioWrite = CSM_FALSE;
        C->Status   = 0x58;
      }
      IdeRaiseIrq (M, ChanIdx);
      return;

    case 0xA0:  // ATAPI PACKET
      if (!IsAtapi) {
        C->DataErr = 0x04;
        C->Status  = 0x51;
        IdeRaiseIrq (M, ChanIdx);
        return;
      }
      C->AtapiDma         = C->Features & 0x01u;
      C->AtapiPacketPhase = CSM_TRUE;
      C->AtapiCmdPos      = 0;
      C->SectorCount      = 0x01;  // CoD=1, I/O=0 (awaiting 12B packet)
      C->Status           = 0x58;  // DRDY | DSC | DRQ
      return;

    case 0x20:  // READ SECTORS (28-bit PIO)
    case 0xC4:  // READ MULTIPLE (28-bit PIO)
    case 0x24:  // READ SECTORS EXT (48-bit PIO)
    case 0x29:  // READ MULTIPLE EXT (48-bit PIO)
    {
      CSM_BOOL  Is48;
      CSM_U64   Lba;
      CSM_U32   Cnt;
      CSM_U32   Bytes;

      if (IsAtapi) {
        C->DataErr = 0x04;
        C->Status  = 0x51;
        IdeRaiseIrq (M, ChanIdx);
        return;
      }
      Is48  = (Cmd == 0x24 || Cmd == 0x29);
      Lba   = IdeExtractLba (C, ChanIdx, Is48);
      Cnt   = IdeExtractCount (C, ChanIdx, Is48);
      Bytes = Cnt * 512u;
      {
        CSM_U32  LoadLen = CSM_MIN (Bytes, PioCap);
        StorageReadDiskPadded (M, CSM_DRIVE_HDD, Lba * 512ULL, LoadLen, Buf);
        C->PioSize          = LoadLen;
        C->PioPos           = 0;
        C->PioWrite         = CSM_FALSE;
        C->PioStreamActive  = (Bytes > LoadLen);
        C->PioStreamDriveId = CSM_DRIVE_HDD;
        C->PioStreamDiskOff = Lba * 512ULL + (CSM_U64)LoadLen;
        C->PioStreamRem     = Bytes - LoadLen;
        C->Status           = 0x58;
      }
      IdeRaiseIrq (M, ChanIdx);
      return;
    }

    case 0x30:  // WRITE SECTORS (28-bit PIO)
    case 0xC5:  // WRITE MULTIPLE (28-bit PIO)
    case 0x34:  // WRITE SECTORS EXT (48-bit PIO)
    case 0x39:  // WRITE MULTIPLE EXT (48-bit PIO)
    {
      CSM_BOOL  Is48;
      CSM_U64   Lba;
      CSM_U32   Cnt;
      CSM_U32   Bytes;

      if (IsAtapi) {
        C->DataErr = 0x04;
        C->Status  = 0x51;
        IdeRaiseIrq (M, ChanIdx);
        return;
      }
      Is48  = (Cmd == 0x34 || Cmd == 0x39);
      Lba   = IdeExtractLba (C, ChanIdx, Is48);
      Cnt   = IdeExtractCount (C, ChanIdx, Is48);
      Bytes = Cnt * 512u;
      {
        CSM_U32  ChunkLen = CSM_MIN (Bytes, PioCap);
        sIdePioWriteOff[ChanIdx] = Lba * 512ULL;
        C->PioSize               = ChunkLen;
        C->PioPos                = 0;
        C->PioWrite              = CSM_TRUE;
        C->PioStreamActive       = (Bytes > ChunkLen);
        C->PioStreamDriveId      = CSM_DRIVE_HDD;
        C->PioStreamDiskOff      = Lba * 512ULL + (CSM_U64)ChunkLen;
        C->PioStreamRem          = Bytes - ChunkLen;
        C->Status                = 0x58;
      }
      return;
    }

    case 0xC8:  // READ DMA (28-bit)
    case 0x25:  // READ DMA EXT (48-bit)
    case 0xCA:  // WRITE DMA (28-bit)
    case 0x35:  // WRITE DMA EXT (48-bit)
    {
      CSM_BOOL     Is48;
      CSM_BOOL     IsWr;
      CSM_U64      Lba;
      CSM_U32      Cnt;
      IDE_DMA_REQ  *Req;

      if (IsAtapi) {
        C->DataErr = 0x04;
        C->Status  = 0x51;
        IdeRaiseIrq (M, ChanIdx);
        return;
      }
      Is48 = (Cmd == 0x25 || Cmd == 0x35);
      IsWr = (Cmd == 0xCA || Cmd == 0x35);
      Lba  = IdeExtractLba (C, ChanIdx, Is48);
      Cnt  = IdeExtractCount (C, ChanIdx, Is48);

      Req             = &sIdeDma[ChanIdx];
      Req->Pending    = CSM_TRUE;
      Req->IsWrite    = IsWr;
      Req->IsAtapi    = CSM_FALSE;
      Req->DriveId    = CSM_DRIVE_HDD;
      Req->UsePioBuf  = CSM_FALSE;
      Req->ByteOffset = Lba * 512ULL;
      Req->ByteLength = Cnt * 512u;

      if (C->BmCmd & 0x01u) {
        IdeExecuteBmDma (M, ChanIdx);
      } else {
        C->Status = 0x58;
      }
      return;
    }

    case 0xE7:  // FLUSH CACHE
    case 0xEA:  // FLUSH CACHE EXT
    case 0xEF:  // SET FEATURES
    case 0xC6:  // SET MULTIPLE MODE
    case 0xE0:  // STANDBY IMMEDIATE
    case 0xE1:  // IDLE IMMEDIATE
    case 0x91:  // INITIALIZE DEVICE PARAMETERS
    case 0x10:  // RECALIBRATE
    case 0x40:  // READ VERIFY SECTORS
    case 0x42:  // READ VERIFY SECTORS EXT
      C->Status = 0x50;
      IdeRaiseIrq (M, ChanIdx);
      return;

    case 0xE5:  // CHECK POWER MODE
      C->SectorCount = 0xFF;
      C->Status      = 0x50;
      IdeRaiseIrq (M, ChanIdx);
      return;

    default:
      C->DataErr = 0x04;
      C->Status  = 0x51;
      IdeRaiseIrq (M, ChanIdx);
      return;
  }
}

static CSM_BOOL
IdeDecodePort (
  CSM_U16   Port,
  CSM_U32   *ChanOut,
  CSM_U16   *RegOut,
  CSM_BOOL  *IsCtrlOut
  )
{
  if (Port >= 0x1F0u && Port <= 0x1F7u) {
    *ChanOut   = 0;
    *RegOut    = (CSM_U16)(Port - 0x1F0u);
    *IsCtrlOut = CSM_FALSE;
    return CSM_TRUE;
  }
  if (Port == 0x3F6u || Port == 0x3F7u) {
    *ChanOut   = 0;
    *RegOut    = (CSM_U16)(Port - 0x3F6u);
    *IsCtrlOut = CSM_TRUE;
    return CSM_TRUE;
  }
  if (Port >= 0x170u && Port <= 0x177u) {
    *ChanOut   = 1;
    *RegOut    = (CSM_U16)(Port - 0x170u);
    *IsCtrlOut = CSM_FALSE;
    return CSM_TRUE;
  }
  if (Port == 0x376u || Port == 0x377u) {
    *ChanOut   = 1;
    *RegOut    = (CSM_U16)(Port - 0x376u);
    *IsCtrlOut = CSM_TRUE;
    return CSM_TRUE;
  }
  return CSM_FALSE;
}

CSM_U32
CsmIdeIoRead (
  CSM_MACHINE  *M,
  CSM_U16      Port,
  CSM_U32      Size
  )
{
  CSM_U32       ChanIdx;
  CSM_U16       Reg;
  CSM_BOOL      IsCtrl;
  CSM_IDE_CHAN  *C;
  CSM_U8        *Buf;

  if (!M || !IdeDecodePort (Port, &ChanIdx, &Reg, &IsCtrl)) {
    return 0xFFFFFFFFu;
  }

  C = &M->Ide.Chan[ChanIdx];

  if (IsCtrl) {
    if (Reg == 0) {
      // Alternate Status (does NOT clear IRQ!)
      // ATA floating bus returns 0xFF when no drives exist on the channel;
      // 0x00 when Master is present and absent Slave is selected.
      if (!IdeChannelHasDrive (M, ChanIdx)) {
        return 0xFFu;
      }
      return IdeDrivePresent (M, ChanIdx) ? C->Status : 0x00u;
    }
    return 0xFFu;
  }

  if (!IdeChannelHasDrive (M, ChanIdx)) {
    // Floating ATA bus: pull-up resistors drive all bits high when channel is empty
    return (Size == 4u) ? 0xFFFFFFFFu : (Size == 2u) ? 0xFFFFu : 0xFFu;
  }

  if (Reg == 0) {
    // Data port (1, 2, or 4 bytes)
    CSM_U32  Val;
    CSM_U32  I;
    CSM_U32  ReadBytes = 0;
    CSM_U32  PioCap    = 0;

    if (C->PioWrite || C->PioPos >= C->PioSize) {
      return 0;
    }
    Buf = IdeGetPioBuf (C, ChanIdx, &PioCap);
    Val = 0;
    for (I = 0; I < Size && I < 4u; I++) {
      if (C->PioPos < C->PioSize) {
        Val |= ((CSM_U32)Buf[C->PioPos++] << (I * 8u));
        ReadBytes++;
      }
    }
    if (C->PioChunkRem > 0u) {
      C->PioChunkRem = (ReadBytes >= C->PioChunkRem) ? 0u : (C->PioChunkRem - ReadBytes);
    }
    if (C->PioPos >= C->PioSize && C->PioStreamActive && C->PioStreamRem > 0u) {
      CSM_U32  NextLoad = CSM_MIN (C->PioStreamRem, PioCap);
      StorageReadDiskPadded (M, C->PioStreamDriveId, C->PioStreamDiskOff, NextLoad, Buf);
      C->PioStreamDiskOff += (CSM_U64)NextLoad;
      C->PioStreamRem     -= NextLoad;
      if (C->PioStreamRem == 0u) {
        C->PioStreamActive = CSM_FALSE;
      }
      C->PioPos  = 0;
      C->PioSize = NextLoad;
    }
    if (C->PioPos >= C->PioSize && (!C->PioStreamActive || C->PioStreamRem == 0u)) {
      C->PioPos          = 0;
      C->PioSize         = 0;
      C->PioStreamActive = CSM_FALSE;
      C->PioStreamRem    = 0;
      C->PioChunkRem     = 0;
      if (IdeChannelIsAtapi (ChanIdx)) {
        C->SectorCount = 0x03;  // I/O=1, CoD=1 (Status phase)
      }
      C->Status = 0x50;  // Clear DRQ
      IdeRaiseIrq (M, ChanIdx);
    } else if (!IdeChannelIsAtapi (ChanIdx) && (C->PioPos % 512u) == 0) {
      IdeRaiseIrq (M, ChanIdx);
    } else if (IdeChannelIsAtapi (ChanIdx) && C->PioChunkRem == 0u) {
      CSM_U32  TotalRem  = (C->PioSize - C->PioPos) + (C->PioStreamActive ? C->PioStreamRem : 0u);
      CSM_U32  NextChunk = CSM_MIN (TotalRem, 0x8000u);
      C->PioChunkRem = NextChunk;
      C->LbaMid      = (CSM_U8)(NextChunk & 0xFFu);
      C->LbaHigh     = (CSM_U8)((NextChunk >> 8) & 0xFFu);
      IdeRaiseIrq (M, ChanIdx);
    }
    return Val;
  }

  if (!IdeDrivePresent (M, ChanIdx)) {
    if (Reg == 6) {
      return C->DriveHead;
    }
    return 0x00u;
  }

  switch (Reg) {
    case 1: return C->DataErr;
    case 2: return (C->DevCtrl & 0x80u) ? sIdeHob[ChanIdx][0] : C->SectorCount;
    case 3: return (C->DevCtrl & 0x80u) ? sIdeHob[ChanIdx][1] : C->LbaLow;
    case 4: return (C->DevCtrl & 0x80u) ? sIdeHob[ChanIdx][2] : C->LbaMid;
    case 5: return (C->DevCtrl & 0x80u) ? sIdeHob[ChanIdx][3] : C->LbaHigh;
    case 6: return C->DriveHead;
    case 7:
      IdeClearIrq (M, ChanIdx);
      return C->Status;
    default:
      return 0xFFu;
  }
}

void
CsmIdeIoWrite (
  CSM_MACHINE  *M,
  CSM_U16      Port,
  CSM_U32      Size,
  CSM_U32      Val
  )
{
  CSM_U32       ChanIdx;
  CSM_U16       Reg;
  CSM_BOOL      IsCtrl;
  CSM_IDE_CHAN  *C;
  CSM_U8        *Buf;

  if (!M || !IdeDecodePort (Port, &ChanIdx, &Reg, &IsCtrl)) {
    return;
  }

  C = &M->Ide.Chan[ChanIdx];

  if (IsCtrl) {
    if (Reg == 0) {
      CSM_U8  Prev = C->DevCtrl;
      C->DevCtrl = (CSM_U8)Val;
      if ((Prev & 0x04u) != 0 && (Val & 0x04u) == 0) {
        // SRST falling edge -> reset channel & post signatures
        IdeResetChannel (M, ChanIdx);
      } else if (Val & 0x04u) {
        C->Status = 0x80;  // BSY while SRST high
      }
      if (Val & 0x02u) {
        // nIEN=1 disables IRQ
        CsmIrqSet (M, IdeChannelIrq (ChanIdx), CSM_FALSE);
      }
    }
    return;
  }

  if (Reg == 0) {
    // Data port write (ATAPI 12-byte packet OR ATA PIO write)
    CSM_U32  I;

    if (C->AtapiPacketPhase) {
      for (I = 0; I < Size && I < 4u; I++) {
        if (C->AtapiCmdPos < 12u) {
          C->AtapiCmd[C->AtapiCmdPos++] = (CSM_U8)((Val >> (I * 8u)) & 0xFFu);
        }
      }
      if (C->AtapiCmdPos >= 12u) {
        IdeFinishAtapiPacket (M, ChanIdx);
      }
      return;
    }

    if (C->PioWrite && C->PioPos < C->PioSize) {
      CSM_U32  PioCap = 0;
      Buf = IdeGetPioBuf (C, ChanIdx, &PioCap);
      for (I = 0; I < Size && I < 4u; I++) {
        if (C->PioPos < C->PioSize && C->PioPos < PioCap) {
          Buf[C->PioPos++] = (CSM_U8)((Val >> (I * 8u)) & 0xFFu);
        }
      }
      if (C->PioPos >= C->PioSize) {
        StorageWriteDisk (M, CSM_DRIVE_HDD, sIdePioWriteOff[ChanIdx], C->PioSize, Buf);
        if (C->PioStreamActive && C->PioStreamRem > 0u) {
          CSM_U32  NextChunk = CSM_MIN (C->PioStreamRem, PioCap);
          sIdePioWriteOff[ChanIdx] += (CSM_U64)C->PioSize;
          C->PioSize                = NextChunk;
          C->PioPos                 = 0;
          C->PioStreamRem          -= NextChunk;
          if (C->PioStreamRem == 0u) {
            C->PioStreamActive = CSM_FALSE;
          }
          IdeRaiseIrq (M, ChanIdx);
        } else {
          C->PioPos          = 0;
          C->PioSize         = 0;
          C->PioWrite        = CSM_FALSE;
          C->PioStreamActive = CSM_FALSE;
          C->PioStreamRem    = 0;
          C->Status          = 0x50;
          IdeRaiseIrq (M, ChanIdx);
        }
      } else if ((C->PioPos % 512u) == 0) {
        IdeRaiseIrq (M, ChanIdx);
      }
    }
    return;
  }

  switch (Reg) {
    case 1:
      C->Features = (CSM_U8)Val;
      break;
    case 2:
      sIdeHob[ChanIdx][0] = C->SectorCount;
      C->SectorCount      = (CSM_U8)Val;
      break;
    case 3:
      sIdeHob[ChanIdx][1] = C->LbaLow;
      C->LbaLow           = (CSM_U8)Val;
      break;
    case 4:
      sIdeHob[ChanIdx][2] = C->LbaMid;
      C->LbaMid           = (CSM_U8)Val;
      break;
    case 5:
      sIdeHob[ChanIdx][3] = C->LbaHigh;
      C->LbaHigh          = (CSM_U8)Val;
      break;
    case 6:
      C->DriveHead     = (CSM_U8)(Val | 0xA0u);
      C->SelectedDrive = (CSM_U8)((Val >> 4) & 1u);
      break;
    case 7:
      IdeExecCommand (M, ChanIdx, (CSM_U8)Val);
      break;
    default:
      break;
  }
}

CSM_U32
CsmIdeBmRead (
  CSM_MACHINE  *M,
  CSM_U16      Off,
  CSM_U32      Size
  )
{
  CSM_U32       ChanIdx;
  CSM_U16       Reg;
  CSM_IDE_CHAN  *C;
  CSM_U32       Val;

  if (!M || Off >= 16u) {
    return 0xFFFFFFFFu;
  }

  ChanIdx = (Off >= 8u) ? 1u : 0u;
  Reg     = (CSM_U16)(Off & 7u);
  C       = &M->Ide.Chan[ChanIdx];

  switch (Reg) {
    case 0:
      Val = C->BmCmd;
      break;
    case 2:
      Val = C->BmStatus;
      break;
    case 4:
    case 5:
    case 6:
    case 7:
      Val = C->BmPrdt >> ((Reg - 4u) * 8u);
      break;
    default:
      Val = 0;
      break;
  }

  if (Size == 1u) {
    return Val & 0xFFu;
  }
  if (Size == 2u) {
    return Val & 0xFFFFu;
  }
  return Val;
}

void
CsmIdeBmWrite (
  CSM_MACHINE  *M,
  CSM_U16      Off,
  CSM_U32      Size,
  CSM_U32      Val
  )
{
  CSM_U32       ChanIdx;
  CSM_U16       Reg;
  CSM_IDE_CHAN  *C;

  if (!M || Off >= 16u) {
    return;
  }

  ChanIdx = (Off >= 8u) ? 1u : 0u;
  Reg     = (CSM_U16)(Off & 7u);
  C       = &M->Ide.Chan[ChanIdx];

  switch (Reg) {
    case 0:
    {
      CSM_U8  Prev = C->BmCmd;
      C->BmCmd = (CSM_U8)(Val & 0x09u);  // Start/Stop (0) | Direction (3)
      if ((Prev & 0x01u) == 0 && (C->BmCmd & 0x01u) != 0) {
        C->BmStatus |= 0x01u;  // Active
        IdeExecuteBmDma (M, ChanIdx);
      } else if ((C->BmCmd & 0x01u) == 0) {
        C->BmStatus &= ~0x01u;
      }
      break;
    }

    case 2:
      // Bits 1 (Error) and 2 (Interrupt) are W1C; bits 5..6 DMA cap RW
      C->BmStatus &= (CSM_U8)(~(Val & 0x06u));
      C->BmStatus  = (CSM_U8)((C->BmStatus & ~0x60u) | (Val & 0x60u));
      break;

    case 4:
    case 5:
    case 6:
    case 7:
    {
      CSM_U32  Shift = (Reg - 4u) * 8u;
      CSM_U32  Mask;
      if (Size == 1u) {
        Mask = 0xFFu << Shift;
      } else if (Size == 2u) {
        Mask = 0xFFFFu << Shift;
      } else {
        Mask = 0xFFFFFFFFu;
      }
      C->BmPrdt = (C->BmPrdt & ~Mask) | ((Val << Shift) & Mask);
      break;
    }

    default:
      break;
  }
}

// ---------------------------------------------------------------------------
// Storage Initialization
// ---------------------------------------------------------------------------

void
CsmStorageInit (
  CSM_MACHINE  *M
  )
{
  CSM_U8   *SavedAhciTmp;
  CSM_U32  SavedAhciTmpSize;
  CSM_U8   *SavedPio[2];
  CSM_U32  SavedPioCap[2];
  CSM_U32  I;

  if (!M) {
    return;
  }

  // Preserve any caller-supplied bounce buffers before resetting state
  SavedAhciTmp     = M->Ahci.XferTmp;
  SavedAhciTmpSize = M->Ahci.XferTmpSize;
  SavedPio[0]      = M->Ide.Chan[0].PioBuf;
  SavedPioCap[0]   = M->Ide.Chan[0].PioBufCap;
  SavedPio[1]      = M->Ide.Chan[1].PioBuf;
  SavedPioCap[1]   = M->Ide.Chan[1].PioBufCap;

  CsmZeroMem (&M->Ahci, sizeof (M->Ahci));
  CsmZeroMem (&M->Ide, sizeof (M->Ide));
  CsmZeroMem (sIdeHob, sizeof (sIdeHob));
  CsmZeroMem (sIdeDma, sizeof (sIdeDma));
  CsmZeroMem (sIdePioWriteOff, sizeof (sIdePioWriteOff));

  M->Ahci.XferTmp     = (SavedAhciTmp != NULL) ? SavedAhciTmp : sAhciFallbackTmp;
  M->Ahci.XferTmpSize = (SavedAhciTmp != NULL && SavedAhciTmpSize > 0)
                        ? SavedAhciTmpSize
                        : CSM_AHCI_TMP_FALLBACK_SIZE;

  for (I = 0; I < 2; I++) {
    if (SavedPio[I] != NULL && SavedPioCap[I] > 0u) {
      M->Ide.Chan[I].PioBuf    = SavedPio[I];
      M->Ide.Chan[I].PioBufCap = SavedPioCap[I];
    } else {
      M->Ide.Chan[I].PioBuf    = sIdeFallbackPio[I];
      M->Ide.Chan[I].PioBufCap = CSM_IDE_PIO_FALLBACK_SIZE;
    }
    M->Ide.Chan[I].DriveHead = 0xA0;
    IdeResetChannel (M, I);
  }

  AhciResetHba (M);
}
