/*
 * Host harness for AppleNANDStorageDxe's write allowlist scan.
 *
 * Tests/test_ans_hiber_write.py cuts AnsScanEspWriteRanges, AnsLbaRangeInEsp
 * and the helpers they call out of AppleNANDStorageDxe.c verbatim into
 * scan.inc. This file models what those functions call:
 *
 *   ntasi_ans_block_read  reads a sparse disk image (LBA, block) records;
 *                         blocks the image does not list read as zeros.
 *   dt_get / dt_prop      /chosen with aura,windows-hiber-write-v1 absent, a
 *                         4-byte value, or a 2-byte value.
 *   CalculateCrc32        the IEEE CRC32 UEFI boot services compute.
 *   FAT32 data writes     the board label PCD is empty (no FAT32 data
 *                         partition is writable), as on J815.
 *
 * Output: one JSON line with the allowlisted ranges, the answer of
 * AnsLbaRangeInEsp for each probe, and the debug format strings printed.
 *
 * Copyright (c) 2026 Aurora Silicon
 * SPDX-License-Identifier: MIT
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define IN
#define OUT
#define CONST    const
#define STATIC   static
#define VOID     void
#define EFIAPI
#define TRUE     true
#define FALSE    false
typedef uint8_t   UINT8;
typedef uint16_t  UINT16;
typedef uint32_t  UINT32;
typedef uint64_t  UINT64;
typedef uintptr_t UINTN;
typedef intptr_t  INTN;
typedef char      CHAR8;
typedef uint16_t  CHAR16;
typedef bool      BOOLEAN;
typedef UINTN     EFI_STATUS;
typedef UINT64    EFI_LBA;

#define EFI_SUCCESS     0
#define EFI_ERROR(s)    ((INTN)(s) < 0)
#define SIZE_1GB        0x40000000ULL
#define ARRAY_SIZE(a)   (sizeof (a) / sizeof ((a)[0]))
#define CompareMem(a, b, n)  memcmp ((a), (b), (n))
#define CopyMem(d, s, n)     memcpy ((d), (s), (n))
#define SetMem(d, n, v)      memset ((d), (v), (n))

#define DEBUG_WARN   0x00000002
#define DEBUG_INFO   0x00000040
#define DEBUG_ERROR  0x80000000

typedef struct {
  UINT32  Data1;
  UINT16  Data2;
  UINT16  Data3;
  UINT8   Data4[8];
} EFI_GUID;

typedef struct {
  UINT64  Signature;
  UINT32  Revision;
  UINT32  HeaderSize;
  UINT32  CRC32;
  UINT32  Reserved;
} EFI_TABLE_HEADER;

#define EFI_PTAB_HEADER_ID  0x5452415020494645ULL

#pragma pack(push, 1)
typedef struct {
  EFI_TABLE_HEADER  Header;
  EFI_LBA           MyLBA;
  EFI_LBA           AlternateLBA;
  EFI_LBA           FirstUsableLBA;
  EFI_LBA           LastUsableLBA;
  EFI_GUID          DiskGUID;
  EFI_LBA           PartitionEntryLBA;
  UINT32            NumberOfPartitionEntries;
  UINT32            SizeOfPartitionEntry;
  UINT32            PartitionEntryArrayCRC32;
} EFI_PARTITION_TABLE_HEADER;

typedef struct {
  EFI_GUID  PartitionTypeGUID;
  EFI_GUID  UniquePartitionGUID;
  EFI_LBA   StartingLBA;
  EFI_LBA   EndingLBA;
  UINT64    Attributes;
  CHAR16    PartitionName[36];
} EFI_PARTITION_ENTRY;
#pragma pack(pop)

_Static_assert (sizeof (EFI_PARTITION_TABLE_HEADER) == 92, "GPT header layout");
_Static_assert (sizeof (EFI_PARTITION_ENTRY) == 128, "GPT entry layout");

static const EFI_GUID  gEfiPartTypeSystemPartGuid = {
  0xC12A7328, 0xF81F, 0x11D2, { 0xBA, 0x4B, 0x00, 0xA0, 0xC9, 0x3E, 0xC9, 0x3B }
};

static BOOLEAN
CompareGuid (const EFI_GUID *A, const EFI_GUID *B)
{
  return memcmp (A, B, sizeof (*A)) == 0;
}

static BOOLEAN
IsZeroGuid (const EFI_GUID *A)
{
  static const EFI_GUID  Zero;

  return memcmp (A, &Zero, sizeof (*A)) == 0;
}

static void *
AllocateZeroPool (UINTN Size)
{
  return calloc (1, Size);
}

static void
FreePool (void *Buffer)
{
  free (Buffer);
}

/* ---- debug: record format strings ---------------------------------------- */
static const char  *Logs[64];
static unsigned    LogCount;

static void
HostDebug (UINTN Level, const char *Format, ...)
{
  (void)Level;
  if (LogCount < ARRAY_SIZE (Logs)) {
    Logs[LogCount++] = Format;
  }
}

#define DEBUG(x)      HostDebug x
#define ANS_DEBUG(x)  DEBUG (x)

/* ---- boot services: CRC32 ------------------------------------------------ */
static EFI_STATUS
HostCalculateCrc32 (VOID *Data, UINTN Size, UINT32 *Crc)
{
  const UINT8  *Bytes = Data;
  UINT32       Value  = 0xFFFFFFFFu;

  for (UINTN Index = 0; Index < Size; Index++) {
    Value ^= Bytes[Index];
    for (int Bit = 0; Bit < 8; Bit++) {
      Value = (Value >> 1) ^ (0xEDB88320u & (0u - (Value & 1u)));
    }
  }
  *Crc = ~Value;
  return EFI_SUCCESS;
}

static struct {
  EFI_STATUS (*CalculateCrc32)(VOID *, UINTN, UINT32 *);
} HostBootServices = { HostCalculateCrc32 }, *gBS = &HostBootServices;

/* ---- ADT /chosen ---------------------------------------------------------- */
typedef struct { int Unused; } dt_node_t;
static dt_node_t   Chosen;
static const char  *MarkerMode = "absent";   /* absent | short | <u32> */
static UINT32      MarkerValue;
static UINT16      MarkerShort = 1;

static dt_node_t *
dt_get (const char *Path)
{
  return strcmp (Path, "/chosen") == 0 ? &Chosen : NULL;
}

static void *
dt_prop (dt_node_t *Node, const char *Key, UINTN *Length)
{
  if ((Node != &Chosen) || (strcmp (Key, "aura,windows-hiber-write-v1") != 0) ||
      (strcmp (MarkerMode, "absent") == 0))
  {
    return NULL;
  }
  if (strcmp (MarkerMode, "short") == 0) {
    *Length = sizeof (MarkerShort);
    return &MarkerShort;
  }
  MarkerValue = (UINT32)strtoul (MarkerMode, NULL, 0);
  *Length     = sizeof (MarkerValue);
  return &MarkerValue;
}

/* ---- block device: sparse disk image ------------------------------------- */
struct ntasi_ans_namespace {
  uint64_t  block_count;
  uint32_t  block_size;
};
struct ntasi_ans_block_device {
  struct ntasi_ans_namespace  media;
};

#define MAX_BLOCKS  64
static UINT64  DiskLba[MAX_BLOCKS];
static UINT8   *DiskData[MAX_BLOCKS];
static unsigned DiskCount;

static int
ntasi_ans_block_read (struct ntasi_ans_block_device *Device, uint64_t Lba, uint64_t Count,
                      void *Buffer, size_t BufferSize)
{
  UINT32  BlockSize = Device->media.block_size;

  if ((Count * BlockSize > BufferSize) || (Lba + Count > Device->media.block_count)) {
    return -104;
  }
  for (uint64_t Block = 0; Block < Count; Block++) {
    UINT8  *Out = (UINT8 *)Buffer + Block * BlockSize;

    memset (Out, 0, BlockSize);
    for (unsigned Index = 0; Index < DiskCount; Index++) {
      if (DiskLba[Index] == Lba + Block) {
        memcpy (Out, DiskData[Index], BlockSize);
      }
    }
  }
  return 0;
}

/* ---- driver state the scan touches ---------------------------------------- */
typedef struct {
  struct ntasi_ans_block_device  BlockDevice;
  UINT64                         EspWriteStartLba[8];
  UINT64                         EspWriteEndLba[8];
  UINTN                          EspWriteRangeCount;
} APPLE_ANS_DEVICE;

/* J815 leaves PcdAppleAnsFat32DataWriteVolumeLabel empty. */
#define ANS_FAT_LABEL_LEN  11u
static BOOLEAN
AnsFat32DataWriteLabel (OUT CHAR8 Label[ANS_FAT_LABEL_LEN])
{
  memset (Label, ' ', ANS_FAT_LABEL_LEN);
  return FALSE;
}

static BOOLEAN
AnsFat32VolumeLabelMatches (APPLE_ANS_DEVICE *Device, UINT64 StartLba, UINT64 EndLba, UINT32 BlockSize,
                            UINT8 *Buf, const CHAR8 Label[ANS_FAT_LABEL_LEN])
{
  (void)Device; (void)StartLba; (void)EndLba; (void)BlockSize; (void)Buf; (void)Label;
  return FALSE;
}

#include "scan.inc"

int
main (int Argc, char **Argv)
{
  APPLE_ANS_DEVICE  Device;
  FILE              *File;
  UINT32            BlockSize;
  UINT64            BlockCount, Lba;

  if ((Argc < 3) || ((File = fopen (Argv[1], "rb")) == NULL) ||
      (fread (&BlockSize, 4, 1, File) != 1) || (fread (&BlockCount, 8, 1, File) != 1))
  {
    fprintf (stderr, "usage: %s DISK MARKER [LBA:BLOCKS ...]\n", Argv[0]);
    return 2;
  }
  while ((DiskCount < MAX_BLOCKS) && (fread (&Lba, 8, 1, File) == 1)) {
    DiskLba[DiskCount]  = Lba;
    DiskData[DiskCount] = malloc (BlockSize);
    if (fread (DiskData[DiskCount], 1, BlockSize, File) != BlockSize) {
      return 2;
    }
    DiskCount++;
  }
  fclose (File);
  MarkerMode = Argv[2];

  memset (&Device, 0, sizeof (Device));
  Device.BlockDevice.media.block_size  = BlockSize;
  Device.BlockDevice.media.block_count = BlockCount;
  Device.EspWriteRangeCount            = 99;   /* the scan must reset it */
  AnsScanEspWriteRanges (&Device);

  printf ("{\"ranges\":[");
  for (UINTN Index = 0; Index < Device.EspWriteRangeCount && Index < 8; Index++) {
    printf ("%s[%llu,%llu]", Index ? "," : "", (unsigned long long)Device.EspWriteStartLba[Index],
            (unsigned long long)Device.EspWriteEndLba[Index]);
  }
  printf ("],\"count\":%llu,\"probes\":[", (unsigned long long)Device.EspWriteRangeCount);
  for (int Index = 3; Index < Argc; Index++) {
    unsigned long long  ProbeLba = 0, ProbeBlocks = 0;

    sscanf (Argv[Index], "%llu:%llu", &ProbeLba, &ProbeBlocks);
    printf ("%s%s", Index > 3 ? "," : "",
            AnsLbaRangeInEsp (&Device, ProbeLba, (UINTN)ProbeBlocks) ? "true" : "false");
  }
  printf ("],\"logs\":[");
  for (unsigned Index = 0; Index < LogCount; Index++) {
    printf ("%s\"", Index ? "," : "");
    for (const char *Text = Logs[Index]; *Text; Text++) {
      if (*Text == '\n') {
        continue;
      }
      if ((*Text == '"') || (*Text == '\\')) {
        putchar ('\\');
      }
      putchar (*Text);
    }
    putchar ('"');
  }
  printf ("]}\n");
  return 0;
}
