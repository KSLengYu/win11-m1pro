/** @file
  Aurora CSM - Class-2 x86_64 & IA32 UEFI 2.x Firmware Runtime (Module E).

  Provides:
  - Unified read-only filesystem engine over UDF 1.02 (ECMA-167), ISO-9660
    (ECMA-119), and El Torito 0xEF FAT12/16/32 boot images (efisys.bin)
  - PE32+ (x86_64) & PE32 (IA32) UEFI image loader with base relocations
  - Identity-mapped 4-level page tables & GDT for 64-bit Long Mode (and flat
    32-bit Protected Mode for IA32) while preserving 0xC0000 VGA/VBE Option
    ROM & INT 10h IVT (Class-2 UEFI with CSM for Windows 7 x64)
  - Complete Boot Services, Runtime Services, GOP, BlockIo, DiskIo,
    SimpleFileSystem, EFI_FILE_PROTOCOL, LoadedImage, DevicePath, ConIn,
    ConOut, UnicodeCollation, and Configuration Tables (ACPI 2.0 + SMBIOS)

  Copyright (c) 2026 Aurora Silicon
  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include "AuroraCsmMachine.h"

// ---------------------------------------------------------------------------
// UEFI Service Hypercall IDs (1..120 -> emitted via MOV EAX, id; OUT 0xEA, AL; RET)
// ---------------------------------------------------------------------------
enum {
  UEFI_SVC_SUCCESS                = 1,
  UEFI_SVC_UNSUPPORTED            = 2,

  // Boot Services (10..55)
  UEFI_SVC_BS_RAISE_TPL           = 10,
  UEFI_SVC_BS_RESTORE_TPL         = 11,
  UEFI_SVC_BS_ALLOC_PAGES         = 12,
  UEFI_SVC_BS_FREE_PAGES          = 13,
  UEFI_SVC_BS_GET_MEM_MAP         = 14,
  UEFI_SVC_BS_ALLOC_POOL          = 15,
  UEFI_SVC_BS_FREE_POOL           = 16,
  UEFI_SVC_BS_CREATE_EVENT        = 17,
  UEFI_SVC_BS_SET_TIMER           = 18,
  UEFI_SVC_BS_WAIT_FOR_EVENT      = 19,
  UEFI_SVC_BS_SIGNAL_EVENT        = 20,
  UEFI_SVC_BS_CLOSE_EVENT         = 21,
  UEFI_SVC_BS_CHECK_EVENT         = 22,
  UEFI_SVC_BS_INSTALL_PROTO       = 23,
  UEFI_SVC_BS_REINSTALL_PROTO     = 24,
  UEFI_SVC_BS_UNINSTALL_PROTO     = 25,
  UEFI_SVC_BS_HANDLE_PROTO        = 26,
  UEFI_SVC_BS_REG_PROTO_NOTIFY    = 27,
  UEFI_SVC_BS_LOCATE_HANDLE       = 28,
  UEFI_SVC_BS_LOCATE_DEV_PATH     = 29,
  UEFI_SVC_BS_INSTALL_CFG_TBL     = 30,
  UEFI_SVC_BS_LOAD_IMAGE          = 31,
  UEFI_SVC_BS_START_IMAGE         = 32,
  UEFI_SVC_BS_EXIT                = 33,
  UEFI_SVC_BS_UNLOAD_IMAGE        = 34,
  UEFI_SVC_BS_EXIT_BOOT_SVCS      = 35,
  UEFI_SVC_BS_GET_MONOTONIC       = 36,
  UEFI_SVC_BS_STALL               = 37,
  UEFI_SVC_BS_SET_WATCHDOG        = 38,
  UEFI_SVC_BS_CONNECT_CTRL        = 39,
  UEFI_SVC_BS_DISCONNECT_CTRL     = 40,
  UEFI_SVC_BS_OPEN_PROTO          = 41,
  UEFI_SVC_BS_CLOSE_PROTO         = 42,
  UEFI_SVC_BS_OPEN_PROTO_INFO     = 43,
  UEFI_SVC_BS_PROTOS_PER_HANDLE   = 44,
  UEFI_SVC_BS_LOCATE_HANDLE_BUF   = 45,
  UEFI_SVC_BS_LOCATE_PROTO        = 46,
  UEFI_SVC_BS_INSTALL_MULTI       = 47,
  UEFI_SVC_BS_UNINSTALL_MULTI     = 48,
  UEFI_SVC_BS_CALC_CRC32          = 49,
  UEFI_SVC_BS_COPY_MEM            = 50,
  UEFI_SVC_BS_SET_MEM             = 51,
  UEFI_SVC_BS_CREATE_EVENT_EX     = 52,
  UEFI_SVC_START_IMAGE_DONE       = 53,

  // Runtime Services (60..73)
  UEFI_SVC_RT_GET_TIME            = 60,
  UEFI_SVC_RT_SET_TIME            = 61,
  UEFI_SVC_RT_GET_WAKEUP          = 62,
  UEFI_SVC_RT_SET_WAKEUP          = 63,
  UEFI_SVC_RT_SET_VIRT_MAP        = 64,
  UEFI_SVC_RT_CONVERT_PTR         = 65,
  UEFI_SVC_RT_GET_VAR             = 66,
  UEFI_SVC_RT_GET_NEXT_VAR        = 67,
  UEFI_SVC_RT_SET_VAR             = 68,
  UEFI_SVC_RT_GET_HIGH_MONO       = 69,
  UEFI_SVC_RT_RESET_SYSTEM        = 70,
  UEFI_SVC_RT_UPDATE_CAPSULE      = 71,
  UEFI_SVC_RT_QUERY_CAPSULE       = 72,
  UEFI_SVC_RT_QUERY_VAR_INFO      = 73,

  // Protocols (80..118)
  UEFI_SVC_GOP_QUERY_MODE         = 80,
  UEFI_SVC_GOP_SET_MODE           = 81,
  UEFI_SVC_GOP_BLT                = 82,

  UEFI_SVC_BLKIO_RESET            = 83,
  UEFI_SVC_BLKIO_READ             = 84,
  UEFI_SVC_BLKIO_WRITE            = 85,
  UEFI_SVC_BLKIO_FLUSH            = 86,

  UEFI_SVC_DISKIO_READ            = 87,
  UEFI_SVC_DISKIO_WRITE           = 88,

  UEFI_SVC_SFS_OPEN_VOLUME        = 89,

  UEFI_SVC_FILE_OPEN              = 90,
  UEFI_SVC_FILE_CLOSE             = 91,
  UEFI_SVC_FILE_DELETE            = 92,
  UEFI_SVC_FILE_READ              = 93,
  UEFI_SVC_FILE_WRITE             = 94,
  UEFI_SVC_FILE_GET_POS           = 95,
  UEFI_SVC_FILE_SET_POS           = 96,
  UEFI_SVC_FILE_GET_INFO          = 97,
  UEFI_SVC_FILE_SET_INFO          = 98,
  UEFI_SVC_FILE_FLUSH             = 99,

  UEFI_SVC_CONIN_RESET            = 100,
  UEFI_SVC_CONIN_READ_KEY         = 101,

  UEFI_SVC_CONOUT_RESET           = 102,
  UEFI_SVC_CONOUT_OUTPUT          = 103,
  UEFI_SVC_CONOUT_TEST            = 104,
  UEFI_SVC_CONOUT_QUERY_MODE      = 105,
  UEFI_SVC_CONOUT_SET_MODE        = 106,
  UEFI_SVC_CONOUT_SET_ATTR        = 107,
  UEFI_SVC_CONOUT_CLEAR           = 108,
  UEFI_SVC_CONOUT_SET_CURSOR      = 109,
  UEFI_SVC_CONOUT_ENABLE_CURSOR   = 110,

  UEFI_SVC_UCOL_STRICOLL          = 111,
  UEFI_SVC_UCOL_METAIMATCH        = 112,
  UEFI_SVC_UCOL_STRLWR            = 113,
  UEFI_SVC_UCOL_STRUPR            = 114,
  UEFI_SVC_UCOL_FATTOSTR          = 115,
  UEFI_SVC_UCOL_STRTOFAT          = 116,

  UEFI_SVC_SNP_START              = 120,
  UEFI_SVC_SNP_STOP               = 121,
  UEFI_SVC_SNP_INIT               = 122,
  UEFI_SVC_SNP_RESET              = 123,
  UEFI_SVC_SNP_SHUTDOWN           = 124,
  UEFI_SVC_SNP_GET_STATUS         = 125,
  UEFI_SVC_SNP_TRANSMIT           = 126,
  UEFI_SVC_SNP_RECEIVE            = 127,
  UEFI_SVC_PXE_START              = 128,
  UEFI_SVC_PXE_STOP               = 129,
  UEFI_SVC_PXE_DHCP               = 130,
  UEFI_SVC_PXE_MTFTP              = 131,

  UEFI_SVC_MAX                    = 136
};

// UEFI Memory Types
enum {
  CSM_EFI_RESERVED_MEM       = 0,
  CSM_EFI_LOADER_CODE        = 1,
  CSM_EFI_LOADER_DATA        = 2,
  CSM_EFI_BS_CODE            = 3,
  CSM_EFI_BS_DATA            = 4,
  CSM_EFI_RT_CODE            = 5,
  CSM_EFI_RT_DATA            = 6,
  CSM_EFI_CONVENTIONAL_MEM   = 7,
  CSM_EFI_UNUSABLE_MEM       = 8,
  CSM_EFI_ACPI_RECLAIM_MEM   = 9,
  CSM_EFI_ACPI_NVS_MEM       = 10,
  CSM_EFI_MMIO               = 11
};

#define CSM_EFI_MEMORY_UC       0x0000000000000001ULL
#define CSM_EFI_MEMORY_WC       0x0000000000000002ULL
#define CSM_EFI_MEMORY_WT       0x0000000000000004ULL
#define CSM_EFI_MEMORY_WB       0x0000000000000008ULL
#define CSM_EFI_MEMORY_RUNTIME  0x8000000000000000ULL

// ---------------------------------------------------------------------------
// Standard UEFI GUIDs (16 bytes LE)
// ---------------------------------------------------------------------------
typedef struct {
  CSM_U32 Data1;
  CSM_U16 Data2;
  CSM_U16 Data3;
  CSM_U8  Data4[8];
} CSM_GUID;

static const CSM_GUID gGuidGop           = { 0x9042A9DEu, 0x23DCu, 0x4A38u, { 0x96, 0xFB, 0x7A, 0xDE, 0xD0, 0x80, 0x51, 0x6A } };
static const CSM_GUID gGuidBlockIo       = { 0x964E5B21u, 0x6459u, 0x11D2u, { 0x8E, 0x39, 0x00, 0xA0, 0xC9, 0x69, 0x72, 0x3B } };
static const CSM_GUID gGuidDiskIo        = { 0xCE345171u, 0xBA0Bu, 0x11D2u, { 0x8E, 0x4F, 0x00, 0xA0, 0xC9, 0x69, 0x72, 0x3B } };
static const CSM_GUID gGuidSimpleFs      = { 0x964E5B22u, 0x6459u, 0x11D2u, { 0x8E, 0x39, 0x00, 0xA0, 0xC9, 0x69, 0x72, 0x3B } };
static const CSM_GUID gGuidLoadedImage   = { 0x5B1B31A1u, 0x9562u, 0x11D2u, { 0x8E, 0x3F, 0x00, 0xA0, 0xC9, 0x69, 0x72, 0x3B } };
static const CSM_GUID gGuidLoadedImgDp   = { 0xBC62157Eu, 0x3E33u, 0x4FECu, { 0x99, 0x20, 0x2D, 0x3B, 0x36, 0xD7, 0x50, 0xDF } };
static const CSM_GUID gGuidDevicePath    = { 0x09576E91u, 0x6D3Fu, 0x11D2u, { 0x8E, 0x39, 0x00, 0xA0, 0xC9, 0x69, 0x72, 0x3B } };
static const CSM_GUID gGuidConIn         = { 0x387477C1u, 0x69C7u, 0x11D2u, { 0x8E, 0x39, 0x00, 0xA0, 0xC9, 0x69, 0x72, 0x3B } };
static const CSM_GUID gGuidConOut        = { 0x387477C2u, 0x69C7u, 0x11D2u, { 0x8E, 0x39, 0x00, 0xA0, 0xC9, 0x69, 0x72, 0x3B } };
static const CSM_GUID gGuidUnicodeCol    = { 0x1D85CD7Fu, 0xF43Du, 0x11D2u, { 0x9A, 0x0C, 0x00, 0x90, 0x27, 0x3F, 0xC1, 0x4D } };
static const CSM_GUID gGuidUnicodeCol2   = { 0xA4C751FCu, 0x23AEu, 0x4C3Eu, { 0x92, 0xE9, 0x49, 0x64, 0xCF, 0x63, 0xF3, 0x49 } };
static const CSM_GUID gGuidFileInfo      = { 0x09576E92u, 0x6D6Fu, 0x11D2u, { 0x8E, 0x39, 0x00, 0xA0, 0xC9, 0x69, 0x72, 0x3B } };
static const CSM_GUID gGuidFsInfo        = { 0x09576E93u, 0x6D6Fu, 0x11D2u, { 0x8E, 0x39, 0x00, 0xA0, 0xC9, 0x69, 0x72, 0x3B } };
static const CSM_GUID gGuidFsVolLabel    = { 0xDB47D7D3u, 0xFE81u, 0x11D3u, { 0x9A, 0x35, 0x00, 0x90, 0x27, 0x3F, 0xC1, 0x4D } };
static const CSM_GUID gGuidAcpi20        = { 0x8868E871u, 0xE4F1u, 0x11D3u, { 0xBC, 0x22, 0x00, 0x80, 0xC7, 0x3C, 0x88, 0x81 } };
static const CSM_GUID gGuidAcpi10        = { 0xEB9D2D30u, 0x2D88u, 0x11D3u, { 0x9A, 0x16, 0x00, 0x90, 0x27, 0x3F, 0xC1, 0x4D } };
static const CSM_GUID gGuidSmbios        = { 0xEB9D2D31u, 0x2D88u, 0x11D3u, { 0x9A, 0x16, 0x00, 0x90, 0x27, 0x3F, 0xC1, 0x4D } };
static const CSM_GUID gGuidGlobalVar     = { 0x8BE4DF61u, 0x93CAu, 0x11D2u, { 0xAA, 0x0Du, 0x00, 0xE0, 0x98, 0x03, 0x2B, 0x8C } };
static const CSM_GUID gGuidSnp           = { 0xA19832B9u, 0xAC25u, 0x11D3u, { 0x9A, 0x2Du, 0x00, 0x90, 0x27, 0x3F, 0xC1, 0x4D } };
static const CSM_GUID gGuidPxeBc         = { 0x03C4E603u, 0xAC28u, 0x11D3u, { 0x9A, 0x2Du, 0x00, 0x90, 0x27, 0x3F, 0xC1, 0x4D } };

// ---------------------------------------------------------------------------
// Extended Internal UEFI State (freestanding, zero-malloc)
// ---------------------------------------------------------------------------
#define CSM_UEFI_MAX_PROTOS     96
#define CSM_UEFI_MAX_IMAGES     16
#define CSM_UEFI_MAX_VARS       32
#define CSM_UEFI_MAX_IMG_DEPTH  8
#define CSM_UEFI_GOP_MODES      3

typedef struct {
  CSM_U32 Width;
  CSM_U32 Height;
} UEFI_GOP_MODE_DESC;

static const UEFI_GOP_MODE_DESC gGopModes[CSM_UEFI_GOP_MODES] = {
  { 1024u, 768u },
  {  800u, 600u },
  { 1280u, 800u }
};

typedef struct {
  CSM_BOOL Used;
  CSM_U64  Handle;
  CSM_GUID Guid;
  CSM_U64  Interface;
} UEFI_PROTO_BINDING;

typedef struct {
  CSM_BOOL Used;
  CSM_U64  Handle;
  CSM_U64  LoadedImgGpa;
  CSM_U64  ImageBase;
  CSM_U64  ImageSize;
  CSM_U64  EntryPoint;
  CSM_U64  ParentHandle;
} UEFI_IMAGE_REC;

typedef struct {
  CSM_U64  CallerRsp;
  CSM_U64  CallerRetRip;
  CSM_U64  SavedRegs[8];  // RBX, RBP, RSI, RDI, R12, R13, R14, R15
  CSM_U64  ExitDataSizePtr;
  CSM_U64  ExitDataPtr;
  CSM_U64  ImageHandle;
} UEFI_START_FRAME;

typedef struct {
  CSM_BOOL Used;
  CSM_GUID VendorGuid;
  CSM_U32  Attrs;
  CSM_U32  DataSize;
  char     Name[64];
  CSM_U8   Data[256];
} UEFI_VAR_REC;

typedef struct {
  CSM_U64            FwAllocCur;
  CSM_U64            FwAllocEnd;
  CSM_U64            PoolCur;
  CSM_U64            PoolEnd;
  CSM_U64            NextHandleVal;
  CSM_U64            CurrentTpl;
  CSM_U64            MonotonicCount;
  CSM_U32            GopCurMode;
  CSM_U64            ConOutModeGpa;
  CSM_S32            ConOutCol;
  CSM_S32            ConOutRow;
  CSM_S32            ConOutAttr;
  CSM_U64            ConInEventHandle;
  CSM_U64            GopHandleGpa;
  CSM_U64            ConHandleGpa;
  CSM_U64            HddHandleGpa;
  CSM_U64            HddBlockIoGpa;
  CSM_U64            HddBlockIoMediaGpa;
  CSM_U64            HddDiskIoGpa;
  CSM_U64            HddDevicePathGpa;
  CSM_U64            UnicodeHandleGpa;
  CSM_U64            NetHandleGpa;
  CSM_U64            NetDevicePathGpa;
  CSM_U64            SnpProtocolGpa;
  CSM_U64            SnpModeGpa;
  CSM_U64            SnpWaitEventHandle;
  CSM_U64            PxeBcProtocolGpa;
  CSM_U64            PxeBcModeGpa;
  CSM_U64            ConfigTableGpa;
  CSM_U32            ConfigTableCount;
  UEFI_PROTO_BINDING Protos[CSM_UEFI_MAX_PROTOS];
  UEFI_IMAGE_REC     Images[CSM_UEFI_MAX_IMAGES];
  UEFI_START_FRAME   StartStack[CSM_UEFI_MAX_IMG_DEPTH];
  CSM_U32            StartDepth;
  UEFI_VAR_REC       Vars[CSM_UEFI_MAX_VARS];
  // FAT BPB cached geometry for El Torito 0xEF image
  CSM_U32            FatType;          // 12, 16, or 32
  CSM_U32            FatBytesPerSec;
  CSM_U32            FatSecPerClus;
  CSM_U32            FatRsvdSecs;
  CSM_U32            FatNumFats;
  CSM_U32            FatRootEntCnt;
  CSM_U32            FatSectorsPerFat;
  CSM_U32            FatRootDirSec;
  CSM_U32            FatDataStartSec;
  CSM_U32            FatRootCluster;
  CSM_U32            FatTotalClusters;
} CSM_UEFI_EXT;

static CSM_UEFI_EXT gUefiExt;

// ---------------------------------------------------------------------------
// Basic Helpers: Status, Memory, CRC32, GUID, Strings
// ---------------------------------------------------------------------------
static CSM_U64
UefiErr(const CSM_MACHINE *M, CSM_U64 Code)
{
  return M->Uefi.Is64Bit ? (0x8000000000000000ULL | Code) : (0x80000000ULL | Code);
}

#undef EFI_SUCCESS
#undef EFI_LOAD_ERROR
#undef EFI_INVALID_PARAMETER
#undef EFI_UNSUPPORTED
#undef EFI_BAD_BUFFER_SIZE
#undef EFI_BUFFER_TOO_SMALL
#undef EFI_NOT_READY
#undef EFI_DEVICE_ERROR
#undef EFI_WRITE_PROTECTED
#undef EFI_OUT_OF_RESOURCES
#undef EFI_NOT_FOUND
#define EFI_SUCCESS            0ULL
#define EFI_LOAD_ERROR         UefiErr(M, 1ULL)
#define EFI_INVALID_PARAMETER  UefiErr(M, 2ULL)
#define EFI_UNSUPPORTED        UefiErr(M, 3ULL)
#define EFI_BAD_BUFFER_SIZE    UefiErr(M, 4ULL)
#define EFI_BUFFER_TOO_SMALL   UefiErr(M, 5ULL)
#define EFI_NOT_READY          UefiErr(M, 6ULL)
#define EFI_DEVICE_ERROR       UefiErr(M, 7ULL)
#define EFI_WRITE_PROTECTED    UefiErr(M, 8ULL)
#define EFI_OUT_OF_RESOURCES   UefiErr(M, 9ULL)
#define EFI_NOT_FOUND          UefiErr(M, 14ULL)

static CSM_U32
UefiPtrSize(const CSM_MACHINE *M)
{
  return M->Uefi.Is64Bit ? 8u : 4u;
}

static CSM_BOOL
UefiReadMem(CSM_MACHINE *M, CSM_U64 VAddr, CSM_U32 Len, void *Out)
{
  CSM_CPU_STATE *Cpu = CsmCurCpu(M);
  if (Len == 0u) return CSM_TRUE;
  if (Cpu->ExcPending) return CSM_FALSE;
  if (!M->Uefi.Is64Bit) VAddr &= 0xFFFFFFFFULL;
  if ((Cpu->ModeFlags & CSM_MODE_PG) == 0u) {
    return CsmPhysRead(M, VAddr, Len, Out);
  }
  return CsmMemRead(M, X86_SEG_DS, VAddr, Len, Out);
}

static CSM_BOOL
UefiWriteMem(CSM_MACHINE *M, CSM_U64 VAddr, CSM_U32 Len, const void *In)
{
  CSM_CPU_STATE *Cpu = CsmCurCpu(M);
  if (Len == 0u) return CSM_TRUE;
  if (Cpu->ExcPending) return CSM_FALSE;
  if (!M->Uefi.Is64Bit) VAddr &= 0xFFFFFFFFULL;
  if ((Cpu->ModeFlags & CSM_MODE_PG) == 0u) {
    return CsmPhysWrite(M, VAddr, Len, In);
  }
  return CsmMemWrite(M, X86_SEG_DS, VAddr, Len, In);
}

static CSM_U16
UefiRead16(CSM_MACHINE *M, CSM_U64 VAddr)
{
  CSM_U8 B[2] = { 0, 0 };
  UefiReadMem(M, VAddr, 2u, B);
  return CsmReadLe16(B);
}

static CSM_U32
UefiRead32(CSM_MACHINE *M, CSM_U64 VAddr)
{
  CSM_U8 B[4] = { 0, 0, 0, 0 };
  UefiReadMem(M, VAddr, 4u, B);
  return CsmReadLe32(B);
}

static CSM_U64
UefiRead64(CSM_MACHINE *M, CSM_U64 VAddr)
{
  CSM_U8 B[8] = { 0 };
  UefiReadMem(M, VAddr, 8u, B);
  return CsmReadLe64(B);
}

static CSM_U64
UefiReadPtr(CSM_MACHINE *M, CSM_U64 VAddr)
{
  return M->Uefi.Is64Bit ? UefiRead64(M, VAddr) : (CSM_U64)UefiRead32(M, VAddr);
}

static void
UefiWrite16(CSM_MACHINE *M, CSM_U64 VAddr, CSM_U16 V)
{
  CSM_U8 B[2];
  CsmWriteLe16(B, V);
  UefiWriteMem(M, VAddr, 2u, B);
}

static void
UefiWrite32(CSM_MACHINE *M, CSM_U64 VAddr, CSM_U32 V)
{
  CSM_U8 B[4];
  CsmWriteLe32(B, V);
  UefiWriteMem(M, VAddr, 4u, B);
}

static void
UefiWrite64(CSM_MACHINE *M, CSM_U64 VAddr, CSM_U64 V)
{
  CSM_U8 B[8];
  CsmWriteLe64(B, V);
  UefiWriteMem(M, VAddr, 8u, B);
}

static void
UefiWritePtr(CSM_MACHINE *M, CSM_U64 VAddr, CSM_U64 V)
{
  if (M->Uefi.Is64Bit) {
    UefiWrite64(M, VAddr, V);
  } else {
    UefiWrite32(M, VAddr, (CSM_U32)V);
  }
}

static void
UefiWriteGuid(CSM_MACHINE *M, CSM_U64 VAddr, const CSM_GUID *G)
{
  CSM_U8 B[16];
  CsmWriteLe32(B + 0, G->Data1);
  CsmWriteLe16(B + 4, G->Data2);
  CsmWriteLe16(B + 6, G->Data3);
  CsmCopyMem(B + 8, G->Data4, 8u);
  UefiWriteMem(M, VAddr, 16u, B);
}

static CSM_BOOL
UefiReadGuid(CSM_MACHINE *M, CSM_U64 VAddr, CSM_GUID *G)
{
  CSM_U8 B[16];
  if (!UefiReadMem(M, VAddr, 16u, B)) return CSM_FALSE;
  G->Data1 = CsmReadLe32(B + 0);
  G->Data2 = CsmReadLe16(B + 4);
  G->Data3 = CsmReadLe16(B + 6);
  CsmCopyMem(G->Data4, B + 8, 8u);
  return CSM_TRUE;
}

static CSM_BOOL
UefiGuidEqual(const CSM_GUID *A, const CSM_GUID *B)
{
  return A->Data1 == B->Data1 && A->Data2 == B->Data2 && A->Data3 == B->Data3 &&
         CsmCmpMem(A->Data4, B->Data4, 8u) == 0;
}

static CSM_U32
UefiCalcCrc32(const CSM_U8 *Data, CSM_SIZE Len)
{
  CSM_U32 Crc = 0xFFFFFFFFu;
  for (CSM_SIZE i = 0; i < Len; i++) {
    Crc ^= (CSM_U32)Data[i];
    for (CSM_U32 b = 0; b < 8u; b++) {
      if (Crc & 1u) {
        Crc = (Crc >> 1) ^ 0xEDB88320u;
      } else {
        Crc >>= 1;
      }
    }
  }
  return ~Crc;
}

static char
UefiToUpper(char C)
{
  return (C >= 'a' && C <= 'z') ? (char)(C - 'a' + 'A') : C;
}

static char
UefiToLower(char C)
{
  return (C >= 'A' && C <= 'Z') ? (char)(C - 'A' + 'a') : C;
}

static int
UefiStrCaseCmp(const char *A, const char *B)
{
  while (*A && *B) {
    char Ca = UefiToUpper(*A);
    char Cb = UefiToUpper(*B);
    if (Ca != Cb) return (int)(unsigned char)Ca - (int)(unsigned char)Cb;
    A++;
    B++;
  }
  return (int)(unsigned char)UefiToUpper(*A) - (int)(unsigned char)UefiToUpper(*B);
}

static void
UefiReadUtf16ToAscii(CSM_MACHINE *M, CSM_U64 VAddr, char *Out, CSM_SIZE Cap)
{
  CSM_SIZE I = 0;
  if (!Out || Cap == 0u) return;
  if (VAddr == 0u) {
    Out[0] = '\0';
    return;
  }
  while (I + 1u < Cap) {
    CSM_U16 Ch = UefiRead16(M, VAddr + I * 2u);
    if (Ch == 0u) break;
    Out[I++] = (Ch < 128u) ? (char)Ch : '?';
  }
  Out[I] = '\0';
}

static void
UefiWriteAsciiToUtf16(CSM_MACHINE *M, CSM_U64 VAddr, const char *Str)
{
  CSM_SIZE I = 0;
  while (Str && Str[I]) {
    UefiWrite16(M, VAddr + I * 2u, (CSM_U16)(CSM_U8)Str[I]);
    I++;
  }
  UefiWrite16(M, VAddr + I * 2u, 0u);
}

// ---------------------------------------------------------------------------
// Calling Convention Argument Reader (x64 MS-ABI & IA32 cdecl)
// ---------------------------------------------------------------------------
static CSM_U64
UefiArg(CSM_MACHINE *M, CSM_U32 Idx)
{
  CSM_CPU_STATE *Cpu = CsmCurCpu(M);
  if (M->Uefi.Is64Bit) {
    switch (Idx) {
      case 0: return Cpu->Regs[X86_RCX];
      case 1: return Cpu->Regs[X86_RDX];
      case 2: return Cpu->Regs[X86_R8];
      case 3: return Cpu->Regs[X86_R9];
      default: {
        CSM_U64 Addr = Cpu->Regs[X86_RSP] + 0x28ULL + (CSM_U64)(Idx - 4u) * 8ULL;
        return UefiRead64(M, Addr);
      }
    }
  } else {
    CSM_U64 Esp = Cpu->Regs[X86_RSP] & 0xFFFFFFFFULL;
    return (CSM_U64)UefiRead32(M, Esp + 4ULL + (CSM_U64)Idx * 4ULL);
  }
}

// Read 64-bit integer argument on IA32 (occupies two consecutive stack slots)
static CSM_U64
UefiArg64Ia32(CSM_MACHINE *M, CSM_U32 SlotIdx)
{
  CSM_CPU_STATE *Cpu = CsmCurCpu(M);
  CSM_U64 Esp = Cpu->Regs[X86_RSP] & 0xFFFFFFFFULL;
  return UefiRead64(M, Esp + 4ULL + (CSM_U64)SlotIdx * 4ULL);
}

// ---------------------------------------------------------------------------
// Firmware Bump Allocator (inside FwReserveBase + CSM_UEFI_RT_OFF)
// ---------------------------------------------------------------------------
static CSM_U64
UefiFwAlloc(CSM_MACHINE *M, CSM_U32 Size, CSM_U32 Align)
{
  if (Align < 8u) Align = 8u;
  CSM_U64 Addr = CSM_ALIGN_UP(gUefiExt.FwAllocCur, (CSM_U64)Align);
  if (Addr + Size > gUefiExt.FwAllocEnd) {
    return 0ULL;
  }
  gUefiExt.FwAllocCur = Addr + Size;
  CSM_U8 Zero[256];
  CsmZeroMem(Zero, sizeof(Zero));
  CSM_U32 Done = 0;
  while (Done < Size) {
    CSM_U32 Chunk = CSM_MIN(Size - Done, (CSM_U32)sizeof(Zero));
    CsmPhysWrite(M, Addr + Done, Chunk, Zero);
    Done += Chunk;
  }
  return Addr;
}

static CSM_U64
UefiTrampolineGpa(const CSM_MACHINE *M, CSM_U32 SvcId)
{
  return M->Uefi.TrampolineBaseGpa + (CSM_U64)SvcId * 16ULL;
}

// ---------------------------------------------------------------------------
// Interval-Based Guest UEFI Memory Map & Page / Pool Allocators
// ---------------------------------------------------------------------------
static void
UefiMemMapCoalesce(CSM_MACHINE *M)
{
  CSM_U32 N = M->Uefi.MemMapCount;
  if (N <= 1u) return;

  // Insertion sort by PhysStart
  for (CSM_U32 i = 1u; i < N; i++) {
    CSM_U32 Type = M->Uefi.MemMap[i].Type;
    CSM_U64 Start = M->Uefi.MemMap[i].PhysStart;
    CSM_U64 Pages = M->Uefi.MemMap[i].NumPages;
    CSM_U64 Attr  = M->Uefi.MemMap[i].Attribute;
    CSM_U32 j = i;
    while (j > 0u && M->Uefi.MemMap[j - 1u].PhysStart > Start) {
      M->Uefi.MemMap[j] = M->Uefi.MemMap[j - 1u];
      j--;
    }
    M->Uefi.MemMap[j].Type      = Type;
    M->Uefi.MemMap[j].PhysStart = Start;
    M->Uefi.MemMap[j].NumPages  = Pages;
    M->Uefi.MemMap[j].Attribute = Attr;
  }

  // Merge adjacent identical-type intervals
  CSM_U32 Out = 0;
  for (CSM_U32 i = 0; i < N; i++) {
    if (M->Uefi.MemMap[i].NumPages == 0u) continue;
    if (Out > 0u &&
        M->Uefi.MemMap[Out - 1u].Type == M->Uefi.MemMap[i].Type &&
        M->Uefi.MemMap[Out - 1u].Attribute == M->Uefi.MemMap[i].Attribute &&
        M->Uefi.MemMap[Out - 1u].PhysStart + M->Uefi.MemMap[Out - 1u].NumPages * 4096ULL ==
          M->Uefi.MemMap[i].PhysStart) {
      M->Uefi.MemMap[Out - 1u].NumPages += M->Uefi.MemMap[i].NumPages;
    } else {
      M->Uefi.MemMap[Out++] = M->Uefi.MemMap[i];
    }
  }
  M->Uefi.MemMapCount = Out;
}

static CSM_BOOL
UefiMemMapAdd(CSM_MACHINE *M, CSM_U32 Type, CSM_U64 PhysStart, CSM_U64 NumPages, CSM_U64 Attr)
{
  if (NumPages == 0u || M->Uefi.MemMapCount >= CSM_UEFI_MAX_MEMDESC) {
    return CSM_FALSE;
  }
  CSM_U32 Idx = M->Uefi.MemMapCount++;
  M->Uefi.MemMap[Idx].Type      = Type;
  M->Uefi.MemMap[Idx].PhysStart = PhysStart;
  M->Uefi.MemMap[Idx].NumPages  = NumPages;
  M->Uefi.MemMap[Idx].Attribute = Attr;
  UefiMemMapCoalesce(M);
  return CSM_TRUE;
}

static CSM_BOOL
UefiAllocPagesInternal(CSM_MACHINE *M, CSM_U32 AllocType, CSM_U32 MemType,
                       CSM_U64 Pages, CSM_U64 *AddrInOut)
{
  if (Pages == 0u || !AddrInOut) return CSM_FALSE;
  CSM_U64 Bytes = Pages * 4096ULL;

  CSM_S32 BestIdx   = -1;
  CSM_U64 Chosen    = 0;

  if (AllocType == 2u) {
    // AllocateAddress: exact address requested
    CSM_U64 Req = *AddrInOut & ~0xFFFULL;
    for (CSM_U32 i = 0; i < M->Uefi.MemMapCount; i++) {
      if (M->Uefi.MemMap[i].Type != CSM_EFI_CONVENTIONAL_MEM) continue;
      CSM_U64 S = M->Uefi.MemMap[i].PhysStart;
      CSM_U64 E = S + M->Uefi.MemMap[i].NumPages * 4096ULL;
      if (Req >= S && Req + Bytes <= E) {
        BestIdx = (CSM_S32)i;
        Chosen  = Req;
        break;
      }
    }
  } else if (AllocType == 1u) {
    // AllocateMaxAddress: highest region ending <= MaxAddr (guard 64-bit MaxAddr + 1 overflow!)
    CSM_U64 MaxAddr = *AddrInOut;
    CSM_U64 MaxLim  = (MaxAddr >= 0xFFFFFFFFFFFFF000ULL) ? 0xFFFFFFFFFFFFF000ULL : ((MaxAddr + 1ULL) & ~0xFFFULL);
    for (CSM_S32 i = (CSM_S32)M->Uefi.MemMapCount - 1; i >= 0; i--) {
      if (M->Uefi.MemMap[i].Type != CSM_EFI_CONVENTIONAL_MEM) continue;
      CSM_U64 S = M->Uefi.MemMap[i].PhysStart;
      CSM_U64 E = S + M->Uefi.MemMap[i].NumPages * 4096ULL;
      CSM_U64 Limit = CSM_MIN(E, MaxLim);
      if (Limit > S && (Limit - S) >= Bytes) {
        BestIdx = i;
        Chosen  = Limit - Bytes;
        break;
      }
    }
  } else if (AllocType == 0u) {
    // AllocateAnyPages: prefer LowRam >= 2 MiB first (keeps < 1 MiB free & avoids >4G unless needed)
    for (CSM_S32 i = (CSM_S32)M->Uefi.MemMapCount - 1; i >= 0; i--) {
      if (M->Uefi.MemMap[i].Type != CSM_EFI_CONVENTIONAL_MEM) continue;
      CSM_U64 S = M->Uefi.MemMap[i].PhysStart;
      CSM_U64 E = S + M->Uefi.MemMap[i].NumPages * 4096ULL;
      if (S >= CSM_GPA_PCI_HOLE_BASE) continue;
      if (E <= 0x00200000ULL) continue;
      CSM_U64 Lo = CSM_MAX(S, 0x00200000ULL);
      if (E > Lo && (E - Lo) >= Bytes) {
        BestIdx = i;
        Chosen  = E - Bytes;
        break;
      }
    }
    // Fallback to any conventional region (including above-4G for 64-bit or < 2 MiB)
    if (BestIdx < 0) {
      for (CSM_S32 i = (CSM_S32)M->Uefi.MemMapCount - 1; i >= 0; i--) {
        if (M->Uefi.MemMap[i].Type != CSM_EFI_CONVENTIONAL_MEM) continue;
        CSM_U64 S = M->Uefi.MemMap[i].PhysStart;
        CSM_U64 E = S + M->Uefi.MemMap[i].NumPages * 4096ULL;
        if (!M->Uefi.Is64Bit && S >= 0x100000000ULL) continue;
        if (E - S >= Bytes) {
          BestIdx = i;
          Chosen  = E - Bytes;
          break;
        }
      }
    }
  } else {
    return CSM_FALSE;
  }

  if (BestIdx < 0) return CSM_FALSE;

  CSM_U64 OrigS   = M->Uefi.MemMap[BestIdx].PhysStart;
  CSM_U64 OrigE   = OrigS + M->Uefi.MemMap[BestIdx].NumPages * 4096ULL;
  CSM_U64 OrigAtr = M->Uefi.MemMap[BestIdx].Attribute;
  CSM_U64 NewAttr = CSM_EFI_MEMORY_WB;
  if (MemType == CSM_EFI_RT_CODE || MemType == CSM_EFI_RT_DATA) {
    NewAttr |= CSM_EFI_MEMORY_RUNTIME;
  }

  CSM_U64 BeforePages = (Chosen - OrigS) / 4096ULL;
  CSM_U64 AfterPages  = (OrigE - (Chosen + Bytes)) / 4096ULL;
  CSM_U32 NeededSlots = (BeforePages > 0u ? 1u : 0u) + (AfterPages > 0u ? 1u : 0u);
  if (M->Uefi.MemMapCount + NeededSlots > CSM_UEFI_MAX_MEMDESC) {
    return CSM_FALSE;
  }

  // Replace BestIdx with the allocated slice, append before/after slices, then coalesce
  M->Uefi.MemMap[BestIdx].Type      = MemType;
  M->Uefi.MemMap[BestIdx].PhysStart = Chosen;
  M->Uefi.MemMap[BestIdx].NumPages  = Pages;
  M->Uefi.MemMap[BestIdx].Attribute = NewAttr;

  if (BeforePages > 0u) {
    CSM_U32 Idx = M->Uefi.MemMapCount++;
    M->Uefi.MemMap[Idx].Type      = CSM_EFI_CONVENTIONAL_MEM;
    M->Uefi.MemMap[Idx].PhysStart = OrigS;
    M->Uefi.MemMap[Idx].NumPages  = BeforePages;
    M->Uefi.MemMap[Idx].Attribute = OrigAtr;
  }
  if (AfterPages > 0u) {
    CSM_U32 Idx = M->Uefi.MemMapCount++;
    M->Uefi.MemMap[Idx].Type      = CSM_EFI_CONVENTIONAL_MEM;
    M->Uefi.MemMap[Idx].PhysStart = Chosen + Bytes;
    M->Uefi.MemMap[Idx].NumPages  = AfterPages;
    M->Uefi.MemMap[Idx].Attribute = OrigAtr;
  }

  UefiMemMapCoalesce(M);
  M->Uefi.MapKey++;
  *AddrInOut = Chosen;
  return CSM_TRUE;
}

static CSM_BOOL
UefiFreePagesInternal(CSM_MACHINE *M, CSM_U64 Addr, CSM_U64 Pages)
{
  if ((Addr & 0xFFFULL) != 0ULL || Pages == 0u) return CSM_FALSE;
  CSM_U64 End = Addr + Pages * 4096ULL;

  for (CSM_U32 i = 0; i < M->Uefi.MemMapCount; i++) {
    CSM_U64 S = M->Uefi.MemMap[i].PhysStart;
    CSM_U64 E = S + M->Uefi.MemMap[i].NumPages * 4096ULL;
    if (Addr >= S && End <= E && M->Uefi.MemMap[i].Type != CSM_EFI_CONVENTIONAL_MEM) {
      CSM_U32 OrigType = M->Uefi.MemMap[i].Type;
      CSM_U64 OrigAtr  = M->Uefi.MemMap[i].Attribute;
      CSM_U64 Before   = (Addr - S) / 4096ULL;
      CSM_U64 After    = (E - End) / 4096ULL;
      CSM_U32 Need     = (Before > 0u ? 1u : 0u) + (After > 0u ? 1u : 0u);
      if (M->Uefi.MemMapCount + Need > CSM_UEFI_MAX_MEMDESC) return CSM_FALSE;

      M->Uefi.MemMap[i].Type      = CSM_EFI_CONVENTIONAL_MEM;
      M->Uefi.MemMap[i].PhysStart = Addr;
      M->Uefi.MemMap[i].NumPages  = Pages;
      M->Uefi.MemMap[i].Attribute = CSM_EFI_MEMORY_WB;

      if (Before > 0u) {
        CSM_U32 k = M->Uefi.MemMapCount++;
        M->Uefi.MemMap[k].Type      = OrigType;
        M->Uefi.MemMap[k].PhysStart = S;
        M->Uefi.MemMap[k].NumPages  = Before;
        M->Uefi.MemMap[k].Attribute = OrigAtr;
      }
      if (After > 0u) {
        CSM_U32 k = M->Uefi.MemMapCount++;
        M->Uefi.MemMap[k].Type      = OrigType;
        M->Uefi.MemMap[k].PhysStart = End;
        M->Uefi.MemMap[k].NumPages  = After;
        M->Uefi.MemMap[k].Attribute = OrigAtr;
      }
      UefiMemMapCoalesce(M);
      M->Uefi.MapKey++;
      return CSM_TRUE;
    }
  }
  return CSM_FALSE;
}

static CSM_BOOL
UefiAllocPoolInternal(CSM_MACHINE *M, CSM_U32 PoolType, CSM_U64 Size, CSM_U64 *OutPtr)
{
  if (!OutPtr) return CSM_FALSE;
  if (Size == 0u) Size = 16u;
  CSM_U64 Aligned = CSM_ALIGN_UP(Size, 16ULL);

  // Small allocations (< 64 KiB) use a 1 MiB bump pool arena to keep MemMap compact
  if (Aligned < 65536ULL && PoolType != CSM_EFI_RT_DATA && PoolType != CSM_EFI_RT_CODE) {
    if (gUefiExt.PoolCur + Aligned + 16ULL > gUefiExt.PoolEnd) {
      CSM_U64 Chunk = 0;
      if (!UefiAllocPagesInternal(M, 0u, CSM_EFI_BS_DATA, 256ULL, &Chunk)) {
        return CSM_FALSE;
      }
      gUefiExt.PoolCur = Chunk;
      gUefiExt.PoolEnd = Chunk + 256ULL * 4096ULL;
    }
    CSM_U64 Base = gUefiExt.PoolCur;
    gUefiExt.PoolCur += Aligned + 16ULL;
    CsmPhysWrite64(M, Base, 0ULL);  // 0 pages => arena allocation (no-op on FreePool)
    CsmPhysWrite64(M, Base + 8u, Aligned);
    *OutPtr = Base + 16ULL;
    return CSM_TRUE;
  }

  CSM_U64 TotalPages = (Aligned + 4096ULL + 4095ULL) / 4096ULL;
  CSM_U64 Base = 0;
  if (!UefiAllocPagesInternal(M, 0u, PoolType, TotalPages, &Base)) {
    return CSM_FALSE;
  }
  CsmPhysWrite64(M, Base, TotalPages);
  CsmPhysWrite64(M, Base + 8u, Aligned);
  *OutPtr = Base + 4096ULL;  // Page-aligned for large buffers
  return CSM_TRUE;
}

static void
UefiFreePoolInternal(CSM_MACHINE *M, CSM_U64 Ptr)
{
  if (Ptr < 4096ULL) return;
  // Check if page-aligned large pool allocation
  if ((Ptr & 0xFFFULL) == 0ULL) {
    CSM_U64 Base = Ptr - 4096ULL;
    CSM_U64 Pages = CsmPhysRead64(M, Base);
    if (Pages > 0ULL && Pages < 0x100000ULL) {
      UefiFreePagesInternal(M, Base, Pages);
    }
  }
}

// ---------------------------------------------------------------------------
// Backing ISO Filesystems: FAT12/16/32 (efisys.bin), UDF 1.02, ISO-9660
// ---------------------------------------------------------------------------
static CSM_BOOL
IsoRead(CSM_MACHINE *M, CSM_U64 Off, CSM_U32 Len, void *Out)
{
  if (!M->Host.ReadDisk || Off + Len > M->Bios.CdSizeBytes) return CSM_FALSE;
  return M->Host.ReadDisk(M->Host.Ctx, CSM_DRIVE_CDROM, Off, Len, Out);
}

// --- FAT12 / FAT16 / FAT32 over El Torito 0xEF image ---
static CSM_BOOL
FatInitFromElTorito(CSM_MACHINE *M)
{
  if (M->Bios.ElToritoEfiLba == 0u) return CSM_FALSE;
  CSM_U64 ImgOff = (CSM_U64)M->Bios.ElToritoEfiLba * 2048ULL;
  CSM_U8 Bpb[512];
  if (!IsoRead(M, ImgOff, 512u, Bpb)) return CSM_FALSE;

  CSM_U16 BytesPerSec = CsmReadLe16(Bpb + 11);
  CSM_U8  SecPerClus  = Bpb[13];
  CSM_U16 RsvdSecs    = CsmReadLe16(Bpb + 14);
  CSM_U8  NumFats     = Bpb[16];
  CSM_U16 RootEntCnt  = CsmReadLe16(Bpb + 17);
  CSM_U16 TotSec16    = CsmReadLe16(Bpb + 19);
  CSM_U16 FatSz16     = CsmReadLe16(Bpb + 22);
  CSM_U32 TotSec32    = CsmReadLe32(Bpb + 32);
  CSM_U32 FatSz32     = CsmReadLe32(Bpb + 36);

  if (BytesPerSec != 512u && BytesPerSec != 1024u && BytesPerSec != 2048u && BytesPerSec != 4096u) {
    return CSM_FALSE;
  }
  if (SecPerClus == 0u || (SecPerClus & (SecPerClus - 1u)) != 0u || NumFats == 0u || RsvdSecs == 0u) {
    return CSM_FALSE;
  }

  CSM_U32 TotSec = (TotSec16 != 0u) ? (CSM_U32)TotSec16 : TotSec32;
  CSM_U32 FatSz  = (FatSz16 != 0u) ? (CSM_U32)FatSz16 : FatSz32;
  if (TotSec == 0u || FatSz == 0u) return CSM_FALSE;

  CSM_U32 RootDirSecs = ((CSM_U32)RootEntCnt * 32u + (BytesPerSec - 1u)) / BytesPerSec;
  CSM_U32 DataStart   = (CSM_U32)RsvdSecs + (CSM_U32)NumFats * FatSz + RootDirSecs;
  if (DataStart >= TotSec) return CSM_FALSE;

  CSM_U32 DataSecs = TotSec - DataStart;
  CSM_U32 Clusters = DataSecs / SecPerClus;

  gUefiExt.FatBytesPerSec   = BytesPerSec;
  gUefiExt.FatSecPerClus    = SecPerClus;
  gUefiExt.FatRsvdSecs      = RsvdSecs;
  gUefiExt.FatNumFats       = NumFats;
  gUefiExt.FatRootEntCnt    = RootEntCnt;
  gUefiExt.FatSectorsPerFat = FatSz;
  gUefiExt.FatRootDirSec    = (CSM_U32)RsvdSecs + (CSM_U32)NumFats * FatSz;
  gUefiExt.FatDataStartSec  = DataStart;
  gUefiExt.FatTotalClusters = Clusters;

  if (Clusters < 4085u) {
    gUefiExt.FatType = 12u;
    gUefiExt.FatRootCluster = 0u;
  } else if (Clusters < 65525u) {
    gUefiExt.FatType = 16u;
    gUefiExt.FatRootCluster = 0u;
  } else {
    gUefiExt.FatType = 32u;
    gUefiExt.FatRootCluster = CsmReadLe32(Bpb + 44);
  }

  M->Uefi.HasFatBootImg = CSM_TRUE;
  M->Uefi.FatImgOffset  = ImgOff;
  M->Uefi.FatImgSize    = (CSM_U64)TotSec * (CSM_U64)BytesPerSec;
  return CSM_TRUE;
}

static CSM_U32
FatNextCluster(CSM_MACHINE *M, CSM_U32 Clus)
{
  CSM_U64 FatBase = M->Uefi.FatImgOffset + (CSM_U64)gUefiExt.FatRsvdSecs * gUefiExt.FatBytesPerSec;
  if (gUefiExt.FatType == 12u) {
    CSM_U64 Off = FatBase + (CSM_U64)Clus + ((CSM_U64)Clus / 2ULL);
    CSM_U8 B[2];
    if (!IsoRead(M, Off, 2u, B)) return 0xFFFFFFFFu;
    CSM_U16 V = CsmReadLe16(B);
    V = (Clus & 1u) ? (CSM_U16)(V >> 4) : (CSM_U16)(V & 0x0FFFu);
    return (V >= 0x0FF8u) ? 0xFFFFFFFFu : (CSM_U32)V;
  } else if (gUefiExt.FatType == 16u) {
    CSM_U8 B[2];
    if (!IsoRead(M, FatBase + (CSM_U64)Clus * 2ULL, 2u, B)) return 0xFFFFFFFFu;
    CSM_U16 V = CsmReadLe16(B);
    return (V >= 0xFFF8u) ? 0xFFFFFFFFu : (CSM_U32)V;
  } else {
    CSM_U8 B[4];
    if (!IsoRead(M, FatBase + (CSM_U64)Clus * 4ULL, 4u, B)) return 0xFFFFFFFFu;
    CSM_U32 V = CsmReadLe32(B) & 0x0FFFFFFFu;
    return (V >= 0x0FFFFFF8u) ? 0xFFFFFFFFu : V;
  }
}

static CSM_U64
FatClusterOffset(const CSM_MACHINE *M, CSM_U32 Clus)
{
  CSM_U64 Sec = (CSM_U64)gUefiExt.FatDataStartSec + (CSM_U64)(Clus - 2u) * (CSM_U64)gUefiExt.FatSecPerClus;
  return M->Uefi.FatImgOffset + Sec * (CSM_U64)gUefiExt.FatBytesPerSec;
}

static CSM_BOOL
FatReadFileData(CSM_MACHINE *M, CSM_U32 StartClus, CSM_U64 FileSize,
                CSM_U64 Offset, CSM_U32 Length, void *Out, CSM_U32 *ActualOut)
{
  if (ActualOut) *ActualOut = 0u;
  if (Offset >= FileSize || Length == 0u) return CSM_TRUE;
  CSM_U32 Want = (CSM_U32)CSM_MIN((CSM_U64)Length, FileSize - Offset);
  CSM_U32 ClusBytes = gUefiExt.FatSecPerClus * gUefiExt.FatBytesPerSec;
  if (ClusBytes == 0u || StartClus < 2u) return CSM_FALSE;

  CSM_U32 SkipClus = (CSM_U32)(Offset / ClusBytes);
  CSM_U32 InClus   = (CSM_U32)(Offset % ClusBytes);
  CSM_U32 Cur = StartClus;
  for (CSM_U32 i = 0; i < SkipClus; i++) {
    Cur = FatNextCluster(M, Cur);
    if (Cur < 2u || Cur == 0xFFFFFFFFu) return CSM_FALSE;
  }

  CSM_U8 *Dst = (CSM_U8 *)Out;
  CSM_U32 Done = 0;
  while (Done < Want && Cur >= 2u && Cur != 0xFFFFFFFFu) {
    CSM_U32 Chunk = CSM_MIN(Want - Done, ClusBytes - InClus);
    if (!IsoRead(M, FatClusterOffset(M, Cur) + InClus, Chunk, Dst + Done)) {
      return CSM_FALSE;
    }
    Done += Chunk;
    InClus = 0;
    if (Done < Want) {
      Cur = FatNextCluster(M, Cur);
    }
  }
  if (ActualOut) *ActualOut = Done;
  return CSM_TRUE;
}

static void
FatFormatShortName(const CSM_U8 *Ent, char *Out, CSM_SIZE Cap)
{
  CSM_SIZE P = 0;
  CSM_SIZE BaseEnd = 8;
  while (BaseEnd > 0 && Ent[BaseEnd - 1] == ' ') BaseEnd--;
  for (CSM_SIZE i = 0; i < BaseEnd && P + 1 < Cap; i++) {
    Out[P++] = (char)Ent[i];
  }
  CSM_SIZE ExtEnd = 3;
  while (ExtEnd > 0 && Ent[8 + ExtEnd - 1] == ' ') ExtEnd--;
  if (ExtEnd > 0 && P + 1 < Cap) {
    Out[P++] = '.';
    for (CSM_SIZE i = 0; i < ExtEnd && P + 1 < Cap; i++) {
      Out[P++] = (char)Ent[8 + i];
    }
  }
  Out[P] = '\0';
}

typedef struct {
  CSM_BOOL Found;
  CSM_BOOL IsDir;
  CSM_U32  StartClus;
  CSM_U64  Size;
  char     Name[128];
} FAT_DIR_RESULT;

static CSM_BOOL
FatWalkDir(CSM_MACHINE *M, CSM_U32 DirClus, const char *TargetName,
           CSM_U32 TargetIndex, FAT_DIR_RESULT *Res)
{
  CsmZeroMem(Res, sizeof(*Res));
  CSM_BOOL IsFixedRoot = (DirClus == 0u && gUefiExt.FatType != 32u);
  CSM_U32 ClusBytes = gUefiExt.FatSecPerClus * gUefiExt.FatBytesPerSec;
  CSM_U32 CurClus = (DirClus == 0u && gUefiExt.FatType == 32u) ? gUefiExt.FatRootCluster : DirClus;
  CSM_U64 FixedOff = M->Uefi.FatImgOffset + (CSM_U64)gUefiExt.FatRootDirSec * gUefiExt.FatBytesPerSec;
  CSM_U32 FixedBytes = gUefiExt.FatRootEntCnt * 32u;

  char LfnBuf[260];
  CsmZeroMem(LfnBuf, sizeof(LfnBuf));
  CSM_BOOL HasLfn = CSM_FALSE;
  CSM_U32 ValidIdx = 0;
  CSM_U32 Pos = 0;

  while (CSM_TRUE) {
    CSM_U8 Sec[512];
    CSM_U32 ChunkLen = 512u;
    CSM_U64 ReadOff = 0;

    if (IsFixedRoot) {
      if (Pos >= FixedBytes) break;
      ChunkLen = CSM_MIN(512u, FixedBytes - Pos);
      ReadOff = FixedOff + Pos;
    } else {
      if (CurClus < 2u || CurClus == 0xFFFFFFFFu) break;
      CSM_U32 InClus = Pos % ClusBytes;
      ChunkLen = CSM_MIN(512u, ClusBytes - InClus);
      ReadOff = FatClusterOffset(M, CurClus) + InClus;
    }

    if (!IsoRead(M, ReadOff, ChunkLen, Sec)) break;

    for (CSM_U32 o = 0; o + 32u <= ChunkLen; o += 32u) {
      const CSM_U8 *E = Sec + o;
      if (E[0] == 0x00u) return CSM_FALSE;
      if (E[0] == 0xE5u) {
        HasLfn = CSM_FALSE;
        continue;
      }
      if (E[11] == 0x0Fu) {
        // VFAT LFN entry
        CSM_U8 Seq = (CSM_U8)(E[0] & 0x3Fu);
        if (E[0] & 0x40u) {
          CsmZeroMem(LfnBuf, sizeof(LfnBuf));
          HasLfn = CSM_TRUE;
        }
        if (HasLfn && Seq >= 1u && Seq <= 20u) {
          CSM_U32 Base = (CSM_U32)(Seq - 1u) * 13u;
          static const CSM_U8 Offs[13] = { 1, 3, 5, 7, 9, 14, 16, 18, 20, 22, 24, 28, 30 };
          for (CSM_U32 k = 0; k < 13u && Base + k < sizeof(LfnBuf) - 1u; k++) {
            CSM_U16 Ch = CsmReadLe16(E + Offs[k]);
            if (Ch == 0x0000u || Ch == 0xFFFFu) {
              LfnBuf[Base + k] = '\0';
              break;
            }
            LfnBuf[Base + k] = (Ch < 128u) ? (char)Ch : '?';
          }
        }
        continue;
      }
      if ((E[11] & 0x08u) != 0u) {
        HasLfn = CSM_FALSE;
        continue;  // Volume label
      }

      char ShortName[16];
      FatFormatShortName(E, ShortName, sizeof(ShortName));
      const char *UseName = (HasLfn && LfnBuf[0] != '\0') ? LfnBuf : ShortName;

      CSM_BOOL Match = CSM_FALSE;
      if (TargetName) {
        Match = (UefiStrCaseCmp(UseName, TargetName) == 0 ||
                 UefiStrCaseCmp(ShortName, TargetName) == 0);
      } else {
        if (ValidIdx == TargetIndex) Match = CSM_TRUE;
        ValidIdx++;
      }

      if (Match) {
        Res->Found     = CSM_TRUE;
        Res->IsDir     = (E[11] & 0x10u) != 0u;
        Res->StartClus = ((CSM_U32)CsmReadLe16(E + 20) << 16) | (CSM_U32)CsmReadLe16(E + 26);
        Res->Size      = (CSM_U64)CsmReadLe32(E + 28);
        CsmStrCopy(Res->Name, sizeof(Res->Name), UseName);
        return CSM_TRUE;
      }
      HasLfn = CSM_FALSE;
    }

    Pos += ChunkLen;
    if (!IsFixedRoot && (Pos % ClusBytes) == 0u) {
      CurClus = FatNextCluster(M, CurClus);
    }
  }
  return CSM_FALSE;
}

static CSM_BOOL
FatLookupPath(CSM_MACHINE *M, const char *Path, FAT_DIR_RESULT *Res)
{
  if (!M->Uefi.HasFatBootImg) return CSM_FALSE;
  while (*Path == '\\' || *Path == '/') Path++;
  if (*Path == '\0') {
    CsmZeroMem(Res, sizeof(*Res));
    Res->Found     = CSM_TRUE;
    Res->IsDir     = CSM_TRUE;
    Res->StartClus = (gUefiExt.FatType == 32u) ? gUefiExt.FatRootCluster : 0u;
    Res->Size      = 0u;
    return CSM_TRUE;
  }

  CSM_U32 CurDir = (gUefiExt.FatType == 32u) ? gUefiExt.FatRootCluster : 0u;
  const char *P = Path;
  while (*P) {
    char Comp[128];
    CSM_SIZE L = 0;
    while (*P && *P != '\\' && *P != '/') {
      if (L + 1 < sizeof(Comp)) Comp[L++] = *P;
      P++;
    }
    Comp[L] = '\0';
    while (*P == '\\' || *P == '/') P++;
    if (L == 0u || (L == 1u && Comp[0] == '.')) continue;

    if (!FatWalkDir(M, CurDir, Comp, 0u, Res)) return CSM_FALSE;
    if (*P != '\0') {
      if (!Res->IsDir) return CSM_FALSE;
      CurDir = Res->StartClus;
    }
  }
  return Res->Found;
}

// --- UDF 1.02 (ECMA-167) Parser for Windows 7 SP1 x64 DVD ISOs ---
static CSM_BOOL
UdfInit(CSM_MACHINE *M)
{
  if (M->Bios.CdSizeBytes < 260ULL * 2048ULL) return CSM_FALSE;
  CSM_U8 Sec[2048];
  // Anchor Volume Descriptor Pointer at sector 256
  if (!IsoRead(M, 256ULL * 2048ULL, 2048u, Sec)) return CSM_FALSE;
  if (CsmReadLe16(Sec + 0) != 2u) return CSM_FALSE;

  CSM_U32 VdsLen = CsmReadLe32(Sec + 16);
  CSM_U32 VdsLoc = CsmReadLe32(Sec + 20);
  CSM_U32 VdsSecs = VdsLen / 2048u;
  if (VdsLoc == 0u || VdsSecs == 0u || VdsSecs > 64u) return CSM_FALSE;

  CSM_U32 PartStart = 0;
  CSM_BOOL HavePart = CSM_FALSE;
  CSM_U32 FsdLoc    = 0;
  CSM_BOOL HaveLvd  = CSM_FALSE;

  for (CSM_U32 i = 0; i < VdsSecs; i++) {
    if (!IsoRead(M, (CSM_U64)(VdsLoc + i) * 2048ULL, 2048u, Sec)) break;
    CSM_U16 Tag = CsmReadLe16(Sec + 0);
    if (Tag == 8u) break;  // Terminating descriptor
    if (Tag == 5u && !HavePart) {
      // Partition Descriptor
      PartStart = CsmReadLe32(Sec + 188);
      HavePart  = CSM_TRUE;
    } else if (Tag == 6u && !HaveLvd) {
      // Logical Volume Descriptor -> FSD long_ad at offset 248
      FsdLoc  = CsmReadLe32(Sec + 252);
      HaveLvd = CSM_TRUE;
    }
  }

  if (!HavePart || !HaveLvd) return CSM_FALSE;

  // Read File Set Descriptor at (PartStart + FsdLoc)
  if (!IsoRead(M, (CSM_U64)(PartStart + FsdLoc) * 2048ULL, 2048u, Sec)) return CSM_FALSE;
  if (CsmReadLe16(Sec + 0) != 256u) return CSM_FALSE;

  CSM_U32 RootIcbLen = CsmReadLe32(Sec + 400) & 0x3FFFFFFFu;
  CSM_U32 RootIcbLoc = CsmReadLe32(Sec + 404);
  if (RootIcbLen == 0u) return CSM_FALSE;

  M->Uefi.HasUdf          = CSM_TRUE;
  M->Uefi.UdfPartStartLba = PartStart;
  M->Uefi.UdfRootIcbLoc   = RootIcbLoc;
  M->Uefi.UdfRootIcbLen   = RootIcbLen;
  return CSM_TRUE;
}

static CSM_BOOL
UdfReadIcbInfo(CSM_MACHINE *M, CSM_U32 IcbLoc, CSM_BOOL *IsDirOut, CSM_U64 *SizeOut)
{
  CSM_U8 Fe[2048];
  if (!IsoRead(M, (CSM_U64)(M->Uefi.UdfPartStartLba + IcbLoc) * 2048ULL, 2048u, Fe)) {
    return CSM_FALSE;
  }
  CSM_U16 Tag = CsmReadLe16(Fe + 0);
  if (Tag != 261u && Tag != 266u) return CSM_FALSE;
  if (IsDirOut) *IsDirOut = (Fe[27] == 4u);
  if (SizeOut)  *SizeOut  = CsmReadLe64(Fe + 56);
  return CSM_TRUE;
}

static CSM_BOOL
UdfReadIcbData(CSM_MACHINE *M, CSM_U32 IcbLoc, CSM_U64 Offset, CSM_U32 Length,
               void *Out, CSM_U32 *ActualOut)
{
  if (ActualOut) *ActualOut = 0u;
  CSM_U8 Fe[2048];
  if (!IsoRead(M, (CSM_U64)(M->Uefi.UdfPartStartLba + IcbLoc) * 2048ULL, 2048u, Fe)) {
    return CSM_FALSE;
  }
  CSM_U16 Tag = CsmReadLe16(Fe + 0);
  if (Tag != 261u && Tag != 266u) return CSM_FALSE;

  CSM_U64 InfoLen = CsmReadLe64(Fe + 56);
  if (Offset >= InfoLen || Length == 0u) return CSM_TRUE;
  CSM_U32 Want = (CSM_U32)CSM_MIN((CSM_U64)Length, InfoLen - Offset);

  CSM_U16 IcbFlags = CsmReadLe16(Fe + 34);
  CSM_U32 AdType   = IcbFlags & 3u;
  CSM_U32 LenEa, LenAd, AdOff;
  if (Tag == 261u) {
    LenEa = CsmReadLe32(Fe + 168);
    LenAd = CsmReadLe32(Fe + 172);
    AdOff = 176u + LenEa;
  } else {
    LenEa = CsmReadLe32(Fe + 208);
    LenAd = CsmReadLe32(Fe + 212);
    AdOff = 216u + LenEa;
  }
  if (AdOff + LenAd > 2048u) return CSM_FALSE;

  CSM_U8 *Dst = (CSM_U8 *)Out;

  // Type 3: Inline data embedded directly in FE/EFE
  if (AdType == 3u) {
    if (Offset + Want > LenAd) Want = (CSM_U32)(LenAd - Offset);
    CsmCopyMem(Dst, Fe + AdOff + Offset, Want);
    if (ActualOut) *ActualOut = Want;
    return CSM_TRUE;
  }

  CSM_U32 DescSize = (AdType == 0u) ? 8u : ((AdType == 1u) ? 16u : 20u);
  CSM_U8  AdBuf[2048];
  CsmCopyMem(AdBuf, Fe + AdOff, LenAd);
  CSM_U32 AdBytes = LenAd;
  CSM_U32 AdPos   = 0;

  CSM_U64 FilePos = 0;
  CSM_U32 Done    = 0;
  CSM_U32 ChainGuard = 0;

  while (Done < Want && AdPos + DescSize <= AdBytes && ChainGuard < 64u) {
    CSM_U32 RawLen = CsmReadLe32(AdBuf + AdPos);
    CSM_U32 ExtType = (RawLen >> 30) & 3u;
    CSM_U32 ExtLen  = RawLen & 0x3FFFFFFFu;
    CSM_U32 ExtLoc  = (AdType == 2u) ? CsmReadLe32(AdBuf + AdPos + 12)
                                     : CsmReadLe32(AdBuf + AdPos + 4);
    AdPos += DescSize;

    if (ExtLen == 0u) break;

    if (ExtType == 3u) {
      // Continuation allocation descriptor extent
      CSM_U32 NextBytes = CSM_MIN(ExtLen, 2048u);
      if (!IsoRead(M, (CSM_U64)(M->Uefi.UdfPartStartLba + ExtLoc) * 2048ULL, NextBytes, AdBuf)) {
        break;
      }
      AdBytes = NextBytes;
      AdPos   = 0;
      ChainGuard++;
      continue;
    }

    if (FilePos + ExtLen > Offset) {
      CSM_U64 Skip   = (Offset + Done > FilePos) ? (Offset + Done - FilePos) : 0ULL;
      CSM_U64 Avail  = (CSM_U64)ExtLen - Skip;
      CSM_U32 Chunk  = (CSM_U32)CSM_MIN((CSM_U64)(Want - Done), Avail);
      if (ExtType == 0u) {
        CSM_U64 IsoOff = (CSM_U64)(M->Uefi.UdfPartStartLba + ExtLoc) * 2048ULL + Skip;
        if (!IsoRead(M, IsoOff, Chunk, Dst + Done)) return CSM_FALSE;
      } else {
        CsmZeroMem(Dst + Done, Chunk);
      }
      Done += Chunk;
    }
    FilePos += ExtLen;
  }

  if (ActualOut) *ActualOut = Done;
  return CSM_TRUE;
}

static void
UdfDecodeDstring(const CSM_U8 *Src, CSM_U32 Len, char *Out, CSM_SIZE Cap)
{
  if (!Out || Cap == 0u) return;
  Out[0] = '\0';
  if (Len <= 1u) return;
  CSM_U8 CompId = Src[0];
  CSM_SIZE P = 0;
  if (CompId == 8u) {
    for (CSM_U32 i = 1u; i < Len && P + 1u < Cap; i++) {
      Out[P++] = (char)Src[i];
    }
  } else if (CompId == 16u) {
    for (CSM_U32 i = 1u; i + 1u < Len && P + 1u < Cap; i += 2u) {
      CSM_U16 Ch = (CSM_U16)(((CSM_U16)Src[i] << 8) | Src[i + 1u]);
      Out[P++] = (Ch < 128u) ? (char)Ch : '?';
    }
  }
  Out[P] = '\0';
}

typedef struct {
  CSM_BOOL Found;
  CSM_BOOL IsDir;
  CSM_U32  IcbLoc;
  CSM_U64  Size;
  char     Name[128];
} UDF_DIR_RESULT;

static CSM_BOOL
UdfWalkDir(CSM_MACHINE *M, CSM_U32 DirIcbLoc, const char *TargetName,
           CSM_U32 TargetIndex, UDF_DIR_RESULT *Res)
{
  CsmZeroMem(Res, sizeof(*Res));
  CSM_BOOL IsDir = CSM_FALSE;
  CSM_U64 DirSize = 0;
  if (!UdfReadIcbInfo(M, DirIcbLoc, &IsDir, &DirSize) || !IsDir) return CSM_FALSE;

  CSM_U64 Pos = 0;
  CSM_U32 ValidIdx = 0;
  CSM_U8  FidHdr[512];

  while (Pos + 38ULL <= DirSize) {
    CSM_U32 ReadLen = (CSM_U32)CSM_MIN(512ULL, DirSize - Pos);
    CSM_U32 Got = 0;
    if (!UdfReadIcbData(M, DirIcbLoc, Pos, ReadLen, FidHdr, &Got) || Got < 38u) break;

    if (CsmReadLe16(FidHdr + 0) != 257u) break;  // Not FID
    CSM_U8  Chars    = FidHdr[18];
    CSM_U8  LenFid   = FidHdr[19];
    CSM_U32 ChildIcb = CsmReadLe32(FidHdr + 24);
    CSM_U16 LenImp   = CsmReadLe16(FidHdr + 36);
    CSM_U32 RecLen   = ((38u + (CSM_U32)LenImp + (CSM_U32)LenFid) + 3u) & ~3u;
    if (RecLen == 0u) break;

    if ((Chars & 0x0Cu) == 0u && LenFid > 0u && 38u + LenImp + LenFid <= Got) {
      char Name[128];
      UdfDecodeDstring(FidHdr + 38u + LenImp, LenFid, Name, sizeof(Name));
      CSM_BOOL Match = CSM_FALSE;
      if (TargetName) {
        Match = (UefiStrCaseCmp(Name, TargetName) == 0);
      } else {
        if (ValidIdx == TargetIndex) Match = CSM_TRUE;
        ValidIdx++;
      }
      if (Match) {
        Res->Found  = CSM_TRUE;
        Res->IcbLoc = ChildIcb;
        CsmStrCopy(Res->Name, sizeof(Res->Name), Name);
        UdfReadIcbInfo(M, ChildIcb, &Res->IsDir, &Res->Size);
        return CSM_TRUE;
      }
    }
    Pos += RecLen;
  }
  return CSM_FALSE;
}

static CSM_BOOL
UdfLookupPath(CSM_MACHINE *M, const char *Path, UDF_DIR_RESULT *Res)
{
  if (!M->Uefi.HasUdf) return CSM_FALSE;
  while (*Path == '\\' || *Path == '/') Path++;
  if (*Path == '\0') {
    CsmZeroMem(Res, sizeof(*Res));
    Res->Found  = CSM_TRUE;
    Res->IsDir  = CSM_TRUE;
    Res->IcbLoc = M->Uefi.UdfRootIcbLoc;
    UdfReadIcbInfo(M, Res->IcbLoc, &Res->IsDir, &Res->Size);
    return CSM_TRUE;
  }

  CSM_U32 CurIcb = M->Uefi.UdfRootIcbLoc;
  const char *P = Path;
  while (*P) {
    char Comp[128];
    CSM_SIZE L = 0;
    while (*P && *P != '\\' && *P != '/') {
      if (L + 1 < sizeof(Comp)) Comp[L++] = *P;
      P++;
    }
    Comp[L] = '\0';
    while (*P == '\\' || *P == '/') P++;
    if (L == 0u || (L == 1u && Comp[0] == '.')) continue;

    if (!UdfWalkDir(M, CurIcb, Comp, 0u, Res)) return CSM_FALSE;
    if (*P != '\0') {
      if (!Res->IsDir) return CSM_FALSE;
      CurIcb = Res->IcbLoc;
    }
  }
  return Res->Found;
}

// --- ISO-9660 (ECMA-119) Parser ---
static CSM_BOOL
Iso9660Init(CSM_MACHINE *M)
{
  if (M->Bios.CdSizeBytes < 17ULL * 2048ULL) return CSM_FALSE;
  CSM_U8 Sec[2048];
  for (CSM_U32 Lba = 16u; Lba < 32u; Lba++) {
    if (!IsoRead(M, (CSM_U64)Lba * 2048ULL, 2048u, Sec)) break;
    if (Sec[0] == 0xFFu) break;
    if (Sec[0] == 0x01u && CsmCmpMem(Sec + 1, "CD001", 5) == 0) {
      M->Uefi.HasIso9660  = CSM_TRUE;
      M->Uefi.IsoRootLba  = CsmReadLe32(Sec + 156 + 2);
      M->Uefi.IsoRootSize = CsmReadLe32(Sec + 156 + 10);
      return CSM_TRUE;
    }
  }
  return CSM_FALSE;
}

typedef struct {
  CSM_BOOL Found;
  CSM_BOOL IsDir;
  CSM_U32  Lba;
  CSM_U32  Size;
  char     Name[128];
} ISO_DIR_RESULT;

static CSM_BOOL
Iso9660WalkDir(CSM_MACHINE *M, CSM_U32 DirLba, CSM_U32 DirSize,
               const char *TargetName, CSM_U32 TargetIndex, ISO_DIR_RESULT *Res)
{
  CsmZeroMem(Res, sizeof(*Res));
  CSM_U32 Off = 0;
  CSM_U32 ValidIdx = 0;
  CSM_U8  Sec[2048];

  while (Off < DirSize) {
    CSM_U32 SecIdx = Off / 2048u;
    if (!IsoRead(M, (CSM_U64)(DirLba + SecIdx) * 2048ULL, 2048u, Sec)) break;

    CSM_U32 P = 0;
    while (P < 2048u && Off + P < DirSize) {
      CSM_U8 RecLen = Sec[P];
      if (RecLen == 0u) break;
      if (RecLen < 34u || P + RecLen > 2048u) break;

      CSM_U8 NameLen = Sec[P + 32];
      // Skip "." (0x00) and ".." (0x01)
      if (!(NameLen == 1u && (Sec[P + 33] == 0x00u || Sec[P + 33] == 0x01u))) {
        char Name[128];
        CSM_SIZE L = 0;
        for (CSM_U32 i = 0; i < NameLen && L + 1 < sizeof(Name); i++) {
          char C = (char)Sec[P + 33 + i];
          if (C == ';') break;
          Name[L++] = C;
        }
        while (L > 0 && Name[L - 1] == '.') L--;
        Name[L] = '\0';

        CSM_BOOL Match = CSM_FALSE;
        if (TargetName) {
          Match = (UefiStrCaseCmp(Name, TargetName) == 0);
        } else {
          if (ValidIdx == TargetIndex) Match = CSM_TRUE;
          ValidIdx++;
        }
        if (Match) {
          Res->Found = CSM_TRUE;
          Res->IsDir = (Sec[P + 25] & 0x02u) != 0u;
          Res->Lba   = CsmReadLe32(Sec + P + 2);
          Res->Size  = CsmReadLe32(Sec + P + 10);
          CsmStrCopy(Res->Name, sizeof(Res->Name), Name);
          return CSM_TRUE;
        }
      }
      P += RecLen;
    }
    Off += 2048u;
  }
  return CSM_FALSE;
}

static CSM_BOOL
Iso9660LookupPath(CSM_MACHINE *M, const char *Path, ISO_DIR_RESULT *Res)
{
  if (!M->Uefi.HasIso9660) return CSM_FALSE;
  while (*Path == '\\' || *Path == '/') Path++;
  if (*Path == '\0') {
    CsmZeroMem(Res, sizeof(*Res));
    Res->Found = CSM_TRUE;
    Res->IsDir = CSM_TRUE;
    Res->Lba   = M->Uefi.IsoRootLba;
    Res->Size  = M->Uefi.IsoRootSize;
    return CSM_TRUE;
  }

  CSM_U32 CurLba  = M->Uefi.IsoRootLba;
  CSM_U32 CurSize = M->Uefi.IsoRootSize;
  const char *P = Path;
  while (*P) {
    char Comp[128];
    CSM_SIZE L = 0;
    while (*P && *P != '\\' && *P != '/') {
      if (L + 1 < sizeof(Comp)) Comp[L++] = *P;
      P++;
    }
    Comp[L] = '\0';
    while (*P == '\\' || *P == '/') P++;
    if (L == 0u || (L == 1u && Comp[0] == '.')) continue;

    if (!Iso9660WalkDir(M, CurLba, CurSize, Comp, 0u, Res)) return CSM_FALSE;
    if (*P != '\0') {
      if (!Res->IsDir) return CSM_FALSE;
      CurLba  = Res->Lba;
      CurSize = Res->Size;
    }
  }
  return Res->Found;
}

// --- Unified Virtual Filesystem Lookup (UDF -> ISO-9660 -> El Torito FAT) ---
typedef struct {
  CSM_BOOL Found;
  CSM_BOOL IsDir;
  CSM_BOOL IsUdf;
  CSM_BOOL IsFat;
  CSM_U64  DataOffset;  // Byte offset for ISO-9660, IcbLoc for UDF, 0 for FAT
  CSM_U32  FatCluster;
  CSM_U64  FileSize;
} VFS_LOOKUP;

static CSM_BOOL
VfsLookup(CSM_MACHINE *M, const char *Path, VFS_LOOKUP *Out)
{
  CsmZeroMem(Out, sizeof(*Out));

  // Root directory opens with UDF > ISO9660 > FAT preference
  const char *Trim = Path;
  while (*Trim == '\\' || *Trim == '/') Trim++;

  if (*Trim == '\0') {
    if (M->Uefi.HasUdf) {
      Out->Found      = CSM_TRUE;
      Out->IsDir      = CSM_TRUE;
      Out->IsUdf      = CSM_TRUE;
      Out->DataOffset = M->Uefi.UdfRootIcbLoc;
      return CSM_TRUE;
    }
    if (M->Uefi.HasIso9660) {
      Out->Found      = CSM_TRUE;
      Out->IsDir      = CSM_TRUE;
      Out->DataOffset = (CSM_U64)M->Uefi.IsoRootLba * 2048ULL;
      Out->FileSize   = M->Uefi.IsoRootSize;
      return CSM_TRUE;
    }
    if (M->Uefi.HasFatBootImg) {
      Out->Found      = CSM_TRUE;
      Out->IsDir      = CSM_TRUE;
      Out->IsFat      = CSM_TRUE;
      Out->FatCluster = (gUefiExt.FatType == 32u) ? gUefiExt.FatRootCluster : 0u;
      return CSM_TRUE;
    }
    return CSM_FALSE;
  }

  // 1. Try UDF
  if (M->Uefi.HasUdf) {
    UDF_DIR_RESULT Ur;
    if (UdfLookupPath(M, Trim, &Ur)) {
      Out->Found      = CSM_TRUE;
      Out->IsDir      = Ur.IsDir;
      Out->IsUdf      = CSM_TRUE;
      Out->DataOffset = Ur.IcbLoc;
      Out->FileSize   = Ur.Size;
      return CSM_TRUE;
    }
  }

  // 2. Try ISO-9660
  if (M->Uefi.HasIso9660) {
    ISO_DIR_RESULT Ir;
    if (Iso9660LookupPath(M, Trim, &Ir)) {
      Out->Found      = CSM_TRUE;
      Out->IsDir      = Ir.IsDir;
      Out->DataOffset = (CSM_U64)Ir.Lba * 2048ULL;
      Out->FileSize   = Ir.Size;
      return CSM_TRUE;
    }
  }

  // 3. Try El Torito FAT (efisys.bin)
  if (M->Uefi.HasFatBootImg) {
    FAT_DIR_RESULT Fr;
    if (FatLookupPath(M, Trim, &Fr)) {
      Out->Found      = CSM_TRUE;
      Out->IsDir      = Fr.IsDir;
      Out->IsFat      = CSM_TRUE;
      Out->FatCluster = Fr.StartClus;
      Out->FileSize   = Fr.Size;
      return CSM_TRUE;
    }
  }

  return CSM_FALSE;
}

static CSM_BOOL
VfsReadFile(CSM_MACHINE *M, const VFS_LOOKUP *F, CSM_U64 Offset, CSM_U32 Len,
            void *Out, CSM_U32 *ActualOut)
{
  if (F->IsUdf) {
    return UdfReadIcbData(M, (CSM_U32)F->DataOffset, Offset, Len, Out, ActualOut);
  }
  if (F->IsFat) {
    return FatReadFileData(M, F->FatCluster, F->FileSize, Offset, Len, Out, ActualOut);
  }
  if (Offset >= F->FileSize) {
    if (ActualOut) *ActualOut = 0u;
    return CSM_TRUE;
  }
  CSM_U32 Want = (CSM_U32)CSM_MIN((CSM_U64)Len, F->FileSize - Offset);
  if (!IsoRead(M, F->DataOffset + Offset, Want, Out)) return CSM_FALSE;
  if (ActualOut) *ActualOut = Want;
  return CSM_TRUE;
}

static void
UefiProbeFilesystems(CSM_MACHINE *M)
{
  if (!M->Uefi.HasFatBootImg) FatInitFromElTorito(M);
  if (!M->Uefi.HasUdf)        UdfInit(M);
  if (!M->Uefi.HasIso9660)    Iso9660Init(M);
}

// ---------------------------------------------------------------------------
// PE32+ (x86_64) & PE32 (IA32) Image Loader
// ---------------------------------------------------------------------------
static CSM_BOOL
UefiLoadPeFromBuffer(CSM_MACHINE *M, const CSM_U8 *Buf, CSM_U32 BufLen,
                     CSM_BOOL Expect64, CSM_U64 *BaseOut, CSM_U64 *SizeOut, CSM_U64 *EntryOut)
{
  if (!Buf || BufLen < 0x100u) return CSM_FALSE;
  if (Buf[0] != 'M' || Buf[1] != 'Z') return CSM_FALSE;

  CSM_U32 PeOff = CsmReadLe32(Buf + 0x3C);
  if (PeOff + 0xF8u > BufLen) return CSM_FALSE;
  if (CsmCmpMem(Buf + PeOff, "PE\0\0", 4) != 0) return CSM_FALSE;

  CSM_U16 Machine     = CsmReadLe16(Buf + PeOff + 4);
  CSM_U16 NumSections = CsmReadLe16(Buf + PeOff + 6);
  CSM_U16 OptHdrSize  = CsmReadLe16(Buf + PeOff + 20);
  CSM_U32 OptOff      = PeOff + 24u;
  if (OptOff + OptHdrSize > BufLen) return CSM_FALSE;

  CSM_U16 Magic = CsmReadLe16(Buf + OptOff);
  if (Expect64) {
    if (Machine != 0x8664u || Magic != 0x020Bu) return CSM_FALSE;
  } else {
    if (Machine != 0x014Cu || Magic != 0x010Bu) return CSM_FALSE;
  }

  CSM_U32 EntryRva   = CsmReadLe32(Buf + OptOff + 16);
  CSM_U64 PrefBase   = Expect64 ? CsmReadLe64(Buf + OptOff + 24)
                                : (CSM_U64)CsmReadLe32(Buf + OptOff + 28);
  CSM_U32 SizeOfImg  = CsmReadLe32(Buf + OptOff + 56);
  CSM_U32 SizeOfHdrs = CsmReadLe32(Buf + OptOff + 60);
  CSM_U32 NumDataDir = Expect64 ? CsmReadLe32(Buf + OptOff + 108)
                                : CsmReadLe32(Buf + OptOff + 92);
  CSM_U32 DataDirOff = OptOff + (Expect64 ? 112u : 96u);

  if (SizeOfImg == 0u || SizeOfHdrs > SizeOfImg || SizeOfHdrs > BufLen) return CSM_FALSE;

  CSM_U64 Pages = ((CSM_U64)SizeOfImg + 4095ULL) / 4096ULL;
  CSM_U64 LoadBase = PrefBase;
  CSM_BOOL Allocated = CSM_FALSE;

  // Try preferred base if within conventional low RAM
  if (PrefBase >= 0x00100000ULL && PrefBase + Pages * 4096ULL < M->FwReserveBase) {
    Allocated = UefiAllocPagesInternal(M, 2u, CSM_EFI_LOADER_CODE, Pages, &LoadBase);
  }
  if (!Allocated) {
    LoadBase = 0;
    if (!UefiAllocPagesInternal(M, 0u, CSM_EFI_LOADER_CODE, Pages, &LoadBase)) {
      return CSM_FALSE;
    }
  }

  // Zero full image footprint
  CSM_U8 Zero[4096];
  CsmZeroMem(Zero, sizeof(Zero));
  for (CSM_U64 p = 0; p < Pages; p++) {
    CsmPhysWrite(M, LoadBase + p * 4096ULL, 4096u, Zero);
  }

  // Copy PE headers
  CsmPhysWrite(M, LoadBase, SizeOfHdrs, Buf);

  // Copy sections
  CSM_U32 SecTblOff = OptOff + OptHdrSize;
  for (CSM_U16 s = 0; s < NumSections; s++) {
    CSM_U32 EOff = SecTblOff + (CSM_U32)s * 40u;
    if (EOff + 40u > BufLen) break;
    CSM_U32 VirtAddr = CsmReadLe32(Buf + EOff + 12);
    CSM_U32 RawSize  = CsmReadLe32(Buf + EOff + 16);
    CSM_U32 RawPtr   = CsmReadLe32(Buf + EOff + 20);
    if (RawSize == 0u || RawPtr >= BufLen) continue;
    CSM_U32 CopyLen = CSM_MIN(RawSize, BufLen - RawPtr);
    if ((CSM_U64)VirtAddr + CopyLen <= (CSM_U64)SizeOfImg) {
      CsmPhysWrite(M, LoadBase + VirtAddr, CopyLen, Buf + RawPtr);
    }
  }

  // Apply base relocations if relocated
  CSM_S64 Delta = (CSM_S64)(LoadBase - PrefBase);
  if (Delta != 0 && NumDataDir > 5u && DataDirOff + 6u * 8u <= BufLen) {
    CSM_U32 RelocRva  = CsmReadLe32(Buf + DataDirOff + 5u * 8u);
    CSM_U32 RelocSize = CsmReadLe32(Buf + DataDirOff + 5u * 8u + 4u);
    CSM_U32 Pos = 0;
    while (RelocRva != 0u && Pos + 8u <= RelocSize && RelocRva + Pos + 8u <= SizeOfImg) {
      CSM_U32 PageRva   = CsmPhysRead32(M, LoadBase + RelocRva + Pos);
      CSM_U32 BlockSize = CsmPhysRead32(M, LoadBase + RelocRva + Pos + 4u);
      if (BlockSize < 8u || Pos + BlockSize > RelocSize) break;
      CSM_U32 Entries = (BlockSize - 8u) / 2u;
      for (CSM_U32 e = 0; e < Entries; e++) {
        CSM_U16 Ent  = CsmPhysRead16(M, LoadBase + RelocRva + Pos + 8u + e * 2u);
        CSM_U16 Type = (CSM_U16)(Ent >> 12);
        CSM_U16 Off  = (CSM_U16)(Ent & 0x0FFFu);
        CSM_U64 FixAddr = LoadBase + PageRva + Off;
        if (PageRva + Off + 8u > SizeOfImg) continue;
        if (Type == 10u) {
          // IMAGE_REL_BASED_DIR64
          CSM_U64 V = CsmPhysRead64(M, FixAddr);
          CsmPhysWrite64(M, FixAddr, (CSM_U64)((CSM_S64)V + Delta));
        } else if (Type == 3u) {
          // IMAGE_REL_BASED_HIGHLOW
          CSM_U32 V = CsmPhysRead32(M, FixAddr);
          CsmPhysWrite32(M, FixAddr, (CSM_U32)((CSM_S64)V + Delta));
        }
      }
      Pos += BlockSize;
    }
  }

  CsmSmcNotifyWrite(M, LoadBase, SizeOfImg);
  *BaseOut  = LoadBase;
  *SizeOut  = (CSM_U64)SizeOfImg;
  *EntryOut = LoadBase + EntryRva;
  return CSM_TRUE;
}

static CSM_BOOL
UefiLoadPeFromVfs(CSM_MACHINE *M, const char *Path, CSM_BOOL Expect64,
                  CSM_U64 *BaseOut, CSM_U64 *SizeOut, CSM_U64 *EntryOut)
{
  VFS_LOOKUP Lk;
  if (!VfsLookup(M, Path, &Lk) || Lk.IsDir || Lk.FileSize == 0u || Lk.FileSize > 32ULL * 1024ULL * 1024ULL) {
    return CSM_FALSE;
  }

  // Temporarily stage raw PE bytes in contiguous Low RAM via AllocateMaxAddress
  CSM_U64 StagingPages = (Lk.FileSize + 4095ULL) / 4096ULL;
  CSM_U64 StagingGpa   = M->FwReserveBase - 1ULL;
  if (!UefiAllocPagesInternal(M, 1u, CSM_EFI_BS_DATA, StagingPages, &StagingGpa)) {
    return CSM_FALSE;
  }

  CSM_U32 Actual = 0;
  CSM_BOOL ReadOk = VfsReadFile(M, &Lk, 0ULL, (CSM_U32)Lk.FileSize, M->Ram + StagingGpa, &Actual);
  CSM_BOOL LoadOk = CSM_FALSE;
  if (ReadOk && Actual == (CSM_U32)Lk.FileSize) {
    LoadOk = UefiLoadPeFromBuffer(M, M->Ram + StagingGpa, Actual, Expect64, BaseOut, SizeOut, EntryOut);
  }
  UefiFreePagesInternal(M, StagingGpa, StagingPages);
  return LoadOk;
}

// ---------------------------------------------------------------------------
// Public: CsmUefiDetectBootable
// ---------------------------------------------------------------------------
CSM_BOOL
CsmUefiDetectBootable(CSM_MACHINE *M, CSM_BOOL *HasX64, CSM_BOOL *HasIa32)
{
  if (HasX64)  *HasX64  = CSM_FALSE;
  if (HasIa32) *HasIa32 = CSM_FALSE;
  if (!M || M->Bios.CdSizeBytes == 0u) return CSM_FALSE;

  UefiProbeFilesystems(M);

  VFS_LOOKUP Lk;
  CSM_BOOL X64  = VfsLookup(M, "\\EFI\\BOOT\\BOOTX64.EFI", &Lk) && !Lk.IsDir && Lk.FileSize > 256u;
  CSM_BOOL Ia32 = VfsLookup(M, "\\EFI\\BOOT\\BOOTIA32.EFI", &Lk) && !Lk.IsDir && Lk.FileSize > 256u;

  if (HasX64)  *HasX64  = X64;
  if (HasIa32) *HasIa32 = Ia32;
  return (X64 || Ia32);
}

// ---------------------------------------------------------------------------
// Protocol Registry & Device Path / LoadedImage Builders
// ---------------------------------------------------------------------------
static CSM_U64
UefiNewHandle(void)
{
  CSM_U64 H = gUefiExt.NextHandleVal;
  gUefiExt.NextHandleVal += 0x10ULL;
  return H;
}

static CSM_BOOL
UefiBindProtocol(CSM_U64 Handle, const CSM_GUID *Guid, CSM_U64 Interface)
{
  for (CSM_U32 i = 0; i < CSM_UEFI_MAX_PROTOS; i++) {
    if (gUefiExt.Protos[i].Used &&
        gUefiExt.Protos[i].Handle == Handle &&
        UefiGuidEqual(&gUefiExt.Protos[i].Guid, Guid)) {
      gUefiExt.Protos[i].Interface = Interface;
      return CSM_TRUE;
    }
  }
  for (CSM_U32 i = 0; i < CSM_UEFI_MAX_PROTOS; i++) {
    if (!gUefiExt.Protos[i].Used) {
      gUefiExt.Protos[i].Used      = CSM_TRUE;
      gUefiExt.Protos[i].Handle    = Handle;
      gUefiExt.Protos[i].Guid      = *Guid;
      gUefiExt.Protos[i].Interface = Interface;
      return CSM_TRUE;
    }
  }
  return CSM_FALSE;
}

static CSM_BOOL
UefiFindProtocol(CSM_U64 Handle, const CSM_GUID *Guid, CSM_U64 *OutIface)
{
  for (CSM_U32 i = 0; i < CSM_UEFI_MAX_PROTOS; i++) {
    if (gUefiExt.Protos[i].Used &&
        gUefiExt.Protos[i].Handle == Handle &&
        UefiGuidEqual(&gUefiExt.Protos[i].Guid, Guid)) {
      *OutIface = gUefiExt.Protos[i].Interface;
      return CSM_TRUE;
    }
  }
  return CSM_FALSE;
}

static CSM_U64
UefiBuildFileDevicePath(CSM_MACHINE *M, const char *Path)
{
  CSM_SIZE Len = CsmStrLen(Path);
  CSM_U32 NodeLen = (CSM_U32)(4u + (Len + 1u) * 2u);
  CSM_U64 Gpa = UefiFwAlloc(M, NodeLen + 4u, 8u);
  if (!Gpa) return 0ULL;

  // Media Device Path (0x04), File Path (0x04)
  CsmPhysWrite8 (M, Gpa + 0u, 0x04u);
  CsmPhysWrite8 (M, Gpa + 1u, 0x04u);
  CsmPhysWrite16(M, Gpa + 2u, (CSM_U16)NodeLen);
  UefiWriteAsciiToUtf16(M, Gpa + 4u, Path);

  // End Entire Device Path (0x7F, 0xFF, len=4)
  CsmPhysWrite8 (M, Gpa + NodeLen + 0u, 0x7Fu);
  CsmPhysWrite8 (M, Gpa + NodeLen + 1u, 0xFFu);
  CsmPhysWrite16(M, Gpa + NodeLen + 2u, 4u);
  return Gpa;
}

static CSM_U64
UefiCreateLoadedImageProto(CSM_MACHINE *M, CSM_U64 ParentHandle, CSM_U64 DevHandle,
                           const char *FilePath, CSM_U64 ImgBase, CSM_U64 ImgSize)
{
  CSM_U32 P = UefiPtrSize(M);
  CSM_U64 FpGpa = FilePath ? UefiBuildFileDevicePath(M, FilePath) : 0ULL;
  // EFI_LOADED_IMAGE_PROTOCOL layout:
  // x64: Rev(4)+Pad(4)+Parent(8)+ST(8)+Dev(8)+FilePath(8)+Rsvd(8)+LoadOptSz(4)+Pad(4)+LoadOpt(8)+Base(8)+Size(8)+CodeType(4)+DataType(4)+Unload(8) = 96
  // ia32: Rev(4)+Parent(4)+ST(4)+Dev(4)+FilePath(4)+Rsvd(4)+LoadOptSz(4)+LoadOpt(4)+Base(4)+Size(8)+CodeType(4)+DataType(4)+Unload(4) = 56
  CSM_U64 Gpa = UefiFwAlloc(M, M->Uefi.Is64Bit ? 96u : 64u, 8u);
  if (!Gpa) return 0ULL;

  if (M->Uefi.Is64Bit) {
    CsmPhysWrite32(M, Gpa + 0u,  0x00001000u);  // Revision
    CsmPhysWrite64(M, Gpa + 8u,  ParentHandle);
    CsmPhysWrite64(M, Gpa + 16u, M->Uefi.SystemTableGpa);
    CsmPhysWrite64(M, Gpa + 24u, DevHandle);
    CsmPhysWrite64(M, Gpa + 32u, FpGpa);
    CsmPhysWrite64(M, Gpa + 40u, 0ULL);
    CsmPhysWrite32(M, Gpa + 48u, 0u);
    CsmPhysWrite64(M, Gpa + 56u, 0ULL);
    CsmPhysWrite64(M, Gpa + 64u, ImgBase);
    CsmPhysWrite64(M, Gpa + 72u, ImgSize);
    CsmPhysWrite32(M, Gpa + 80u, CSM_EFI_LOADER_CODE);
    CsmPhysWrite32(M, Gpa + 84u, CSM_EFI_LOADER_DATA);
    CsmPhysWrite64(M, Gpa + 88u, UefiTrampolineGpa(M, UEFI_SVC_UNSUPPORTED));
  } else {
    (void)P;
    CsmPhysWrite32(M, Gpa + 0u,  0x00001000u);
    CsmPhysWrite32(M, Gpa + 4u,  (CSM_U32)ParentHandle);
    CsmPhysWrite32(M, Gpa + 8u,  (CSM_U32)M->Uefi.SystemTableGpa);
    CsmPhysWrite32(M, Gpa + 12u, (CSM_U32)DevHandle);
    CsmPhysWrite32(M, Gpa + 16u, (CSM_U32)FpGpa);
    CsmPhysWrite32(M, Gpa + 20u, 0u);
    CsmPhysWrite32(M, Gpa + 24u, 0u);
    CsmPhysWrite32(M, Gpa + 28u, 0u);
    CsmPhysWrite32(M, Gpa + 32u, (CSM_U32)ImgBase);
    CsmPhysWrite64(M, Gpa + 36u, ImgSize);
    CsmPhysWrite32(M, Gpa + 44u, CSM_EFI_LOADER_CODE);
    CsmPhysWrite32(M, Gpa + 48u, CSM_EFI_LOADER_DATA);
    CsmPhysWrite32(M, Gpa + 52u, (CSM_U32)UefiTrampolineGpa(M, UEFI_SVC_UNSUPPORTED));
  }
  return Gpa;
}

static CSM_U64
UefiCreateFileProto(CSM_MACHINE *M, const VFS_LOOKUP *Lk, const char *Path)
{
  CSM_S32 Slot = -1;
  for (CSM_U32 i = 0; i < CSM_UEFI_MAX_FILES; i++) {
    if (!M->Uefi.Files[i].Used) {
      Slot = (CSM_S32)i;
      break;
    }
  }
  if (Slot < 0) return 0ULL;

  CSM_U32 P = UefiPtrSize(M);
  // EFI_FILE_PROTOCOL: Revision (8B) + 10 fn pointers (8B or 4B each)
  CSM_U64 ProtoGpa = UefiFwAlloc(M, 8u + 10u * P, 8u);
  if (!ProtoGpa) return 0ULL;

  CsmPhysWrite64(M, ProtoGpa + 0u, 0x0000000000010000ULL);  // EFI_FILE_PROTOCOL_REVISION
  static const CSM_U32 FileSvcs[10] = {
    UEFI_SVC_FILE_OPEN, UEFI_SVC_FILE_CLOSE, UEFI_SVC_FILE_DELETE,
    UEFI_SVC_FILE_READ, UEFI_SVC_FILE_WRITE, UEFI_SVC_FILE_GET_POS,
    UEFI_SVC_FILE_SET_POS, UEFI_SVC_FILE_GET_INFO, UEFI_SVC_FILE_SET_INFO,
    UEFI_SVC_FILE_FLUSH
  };
  for (CSM_U32 k = 0; k < 10u; k++) {
    CSM_U64 Tramp = UefiTrampolineGpa(M, FileSvcs[k]);
    if (M->Uefi.Is64Bit) CsmPhysWrite64(M, ProtoGpa + 8u + k * 8u, Tramp);
    else                 CsmPhysWrite32(M, ProtoGpa + 8u + k * 4u, (CSM_U32)Tramp);
  }

  M->Uefi.Files[Slot].Used          = CSM_TRUE;
  M->Uefi.Files[Slot].IsDir         = Lk->IsDir;
  M->Uefi.Files[Slot].IsUdf         = Lk->IsUdf;
  M->Uefi.Files[Slot].IsFat         = Lk->IsFat;
  M->Uefi.Files[Slot].DataOffset    = Lk->DataOffset;
  M->Uefi.Files[Slot].FileSize      = Lk->FileSize;
  M->Uefi.Files[Slot].Position      = 0ULL;
  M->Uefi.Files[Slot].FatCluster    = Lk->FatCluster;
  M->Uefi.Files[Slot].DirEntryIdx   = 0u;
  M->Uefi.Files[Slot].GuestProtoGpa = ProtoGpa;
  CsmStrCopy(M->Uefi.Files[Slot].Path, sizeof(M->Uefi.Files[Slot].Path), Path ? Path : "");

  return ProtoGpa;
}

static CSM_S32
UefiFindFileSlot(const CSM_MACHINE *M, CSM_U64 ProtoGpa)
{
  for (CSM_U32 i = 0; i < CSM_UEFI_MAX_FILES; i++) {
    if (M->Uefi.Files[i].Used && M->Uefi.Files[i].GuestProtoGpa == ProtoGpa) {
      return (CSM_S32)i;
    }
  }
  return -1;
}

// ---------------------------------------------------------------------------
// UEFI Tables & Trampolines Setup
// ---------------------------------------------------------------------------
static void
UefiWriteTableCrc(CSM_MACHINE *M, CSM_U64 TableGpa, CSM_U32 Size)
{
  CsmPhysWrite32(M, TableGpa + 16u, 0u);
  CSM_U32 Crc = UefiCalcCrc32(M->Ram + TableGpa, Size);
  CsmPhysWrite32(M, TableGpa + 16u, Crc);
}

static void
UefiEmitTrampolines(CSM_MACHINE *M)
{
  M->Uefi.TrampolineBaseGpa = UefiFwAlloc(M, UEFI_SVC_MAX * 16u, 4096u);
  for (CSM_U32 id = 0; id < UEFI_SVC_MAX; id++) {
    CSM_U64 Gpa = UefiTrampolineGpa(M, id);
    CSM_U8 Code[16];
    CsmSetMem(Code, 0x90u, sizeof(Code));
    if (id == UEFI_SVC_START_IMAGE_DONE) {
      // Save child return status in RAX/EAX on stack before MOV EAX, id
      // 50               PUSH RAX (or EAX)
      // B8 id 00 00 00   MOV EAX, id
      // E6 EA            OUT 0xEA, AL
      // C3               RET
      Code[0] = 0x50u;
      Code[1] = 0xB8u;
      CsmWriteLe32(Code + 2, id);
      Code[6] = 0xE6u;
      Code[7] = (CSM_U8)CSM_HYPERCALL_PORT_UEFI;
      Code[8] = 0xC3u;
    } else {
      // B8 id 00 00 00   MOV EAX, id
      // E6 EA            OUT 0xEA, AL
      // C3               RET
      Code[0] = 0xB8u;
      CsmWriteLe32(Code + 1, id);
      Code[5] = 0xE6u;
      Code[6] = (CSM_U8)CSM_HYPERCALL_PORT_UEFI;
      Code[7] = 0xC3u;
    }
    CsmPhysWrite(M, Gpa, sizeof(Code), Code);
  }
}

static void
UefiSeedDefaultVars(void)
{
  static const CSM_U8 ZeroByte[1] = { 0 };
  static const CSM_U8 ZeroU16[2]  = { 0, 0 };
  static const CSM_U8 ZeroU64[8]  = { 0 };
  CSM_U32 idx = 0;

  gUefiExt.Vars[idx].Used = CSM_TRUE;
  gUefiExt.Vars[idx].VendorGuid = gGuidGlobalVar;
  gUefiExt.Vars[idx].Attrs = 0x06u;
  gUefiExt.Vars[idx].DataSize = 1u;
  CsmStrCopy(gUefiExt.Vars[idx].Name, sizeof(gUefiExt.Vars[idx].Name), "SecureBoot");
  CsmCopyMem(gUefiExt.Vars[idx].Data, ZeroByte, 1u);
  idx++;

  gUefiExt.Vars[idx].Used = CSM_TRUE;
  gUefiExt.Vars[idx].VendorGuid = gGuidGlobalVar;
  gUefiExt.Vars[idx].Attrs = 0x06u;
  gUefiExt.Vars[idx].DataSize = 1u;
  CsmStrCopy(gUefiExt.Vars[idx].Name, sizeof(gUefiExt.Vars[idx].Name), "SetupMode");
  CsmCopyMem(gUefiExt.Vars[idx].Data, ZeroByte, 1u);
  idx++;

  gUefiExt.Vars[idx].Used = CSM_TRUE;
  gUefiExt.Vars[idx].VendorGuid = gGuidGlobalVar;
  gUefiExt.Vars[idx].Attrs = 0x07u;
  gUefiExt.Vars[idx].DataSize = 2u;
  CsmStrCopy(gUefiExt.Vars[idx].Name, sizeof(gUefiExt.Vars[idx].Name), "BootCurrent");
  CsmCopyMem(gUefiExt.Vars[idx].Data, ZeroU16, 2u);
  idx++;

  gUefiExt.Vars[idx].Used = CSM_TRUE;
  gUefiExt.Vars[idx].VendorGuid = gGuidGlobalVar;
  gUefiExt.Vars[idx].Attrs = 0x07u;
  gUefiExt.Vars[idx].DataSize = 2u;
  CsmStrCopy(gUefiExt.Vars[idx].Name, sizeof(gUefiExt.Vars[idx].Name), "BootOrder");
  CsmCopyMem(gUefiExt.Vars[idx].Data, ZeroU16, 2u);
  idx++;

  gUefiExt.Vars[idx].Used = CSM_TRUE;
  gUefiExt.Vars[idx].VendorGuid = gGuidGlobalVar;
  gUefiExt.Vars[idx].Attrs = 0x06u;
  gUefiExt.Vars[idx].DataSize = 8u;
  CsmStrCopy(gUefiExt.Vars[idx].Name, sizeof(gUefiExt.Vars[idx].Name), "OsIndicationsSupported");
  CsmCopyMem(gUefiExt.Vars[idx].Data, ZeroU64, 8u);
  idx++;

  gUefiExt.Vars[idx].Used = CSM_TRUE;
  gUefiExt.Vars[idx].VendorGuid = gGuidGlobalVar;
  gUefiExt.Vars[idx].Attrs = 0x07u;
  gUefiExt.Vars[idx].DataSize = 6u;
  CsmStrCopy(gUefiExt.Vars[idx].Name, sizeof(gUefiExt.Vars[idx].Name), "PlatformLang");
  CsmCopyMem(gUefiExt.Vars[idx].Data, "en-US", 6u);
}

static void
UefiBuildAllTables(CSM_MACHINE *M)
{
  CSM_U32 P = UefiPtrSize(M);

  UefiEmitTrampolines(M);

  // 1. Boot Services Table (24 + 44 * P bytes)
  CSM_U32 BsSize = 24u + 44u * P;
  M->Uefi.BootServicesGpa = UefiFwAlloc(M, BsSize, 16u);
  CsmPhysWrite64(M, M->Uefi.BootServicesGpa + 0u,  0x56524553544F4F42ULL);  // "BOOTSERV"
  CsmPhysWrite32(M, M->Uefi.BootServicesGpa + 8u,  0x00020046u);            // UEFI 2.70
  CsmPhysWrite32(M, M->Uefi.BootServicesGpa + 12u, BsSize);

  static const CSM_U32 BsSvcs[44] = {
    UEFI_SVC_BS_RAISE_TPL, UEFI_SVC_BS_RESTORE_TPL,
    UEFI_SVC_BS_ALLOC_PAGES, UEFI_SVC_BS_FREE_PAGES, UEFI_SVC_BS_GET_MEM_MAP,
    UEFI_SVC_BS_ALLOC_POOL, UEFI_SVC_BS_FREE_POOL,
    UEFI_SVC_BS_CREATE_EVENT, UEFI_SVC_BS_SET_TIMER, UEFI_SVC_BS_WAIT_FOR_EVENT,
    UEFI_SVC_BS_SIGNAL_EVENT, UEFI_SVC_BS_CLOSE_EVENT, UEFI_SVC_BS_CHECK_EVENT,
    UEFI_SVC_BS_INSTALL_PROTO, UEFI_SVC_BS_REINSTALL_PROTO, UEFI_SVC_BS_UNINSTALL_PROTO,
    UEFI_SVC_BS_HANDLE_PROTO, 0u, UEFI_SVC_BS_REG_PROTO_NOTIFY,
    UEFI_SVC_BS_LOCATE_HANDLE, UEFI_SVC_BS_LOCATE_DEV_PATH, UEFI_SVC_BS_INSTALL_CFG_TBL,
    UEFI_SVC_BS_LOAD_IMAGE, UEFI_SVC_BS_START_IMAGE, UEFI_SVC_BS_EXIT,
    UEFI_SVC_BS_UNLOAD_IMAGE, UEFI_SVC_BS_EXIT_BOOT_SVCS,
    UEFI_SVC_BS_GET_MONOTONIC, UEFI_SVC_BS_STALL, UEFI_SVC_BS_SET_WATCHDOG,
    UEFI_SVC_BS_CONNECT_CTRL, UEFI_SVC_BS_DISCONNECT_CTRL,
    UEFI_SVC_BS_OPEN_PROTO, UEFI_SVC_BS_CLOSE_PROTO, UEFI_SVC_BS_OPEN_PROTO_INFO,
    UEFI_SVC_BS_PROTOS_PER_HANDLE, UEFI_SVC_BS_LOCATE_HANDLE_BUF, UEFI_SVC_BS_LOCATE_PROTO,
    UEFI_SVC_BS_INSTALL_MULTI, UEFI_SVC_BS_UNINSTALL_MULTI,
    UEFI_SVC_BS_CALC_CRC32, UEFI_SVC_BS_COPY_MEM, UEFI_SVC_BS_SET_MEM,
    UEFI_SVC_BS_CREATE_EVENT_EX
  };
  for (CSM_U32 i = 0; i < 44u; i++) {
    CSM_U64 Fn = (BsSvcs[i] != 0u) ? UefiTrampolineGpa(M, BsSvcs[i]) : 0ULL;
    if (M->Uefi.Is64Bit) CsmPhysWrite64(M, M->Uefi.BootServicesGpa + 24u + i * 8u, Fn);
    else                 CsmPhysWrite32(M, M->Uefi.BootServicesGpa + 24u + i * 4u, (CSM_U32)Fn);
  }
  UefiWriteTableCrc(M, M->Uefi.BootServicesGpa, BsSize);

  // 2. Runtime Services Table (24 + 14 * P bytes)
  CSM_U32 RtSize = 24u + 14u * P;
  M->Uefi.RuntimeServicesGpa = UefiFwAlloc(M, RtSize, 16u);
  CsmPhysWrite64(M, M->Uefi.RuntimeServicesGpa + 0u,  0x56524553544E5552ULL);  // "RUNTSERV"
  CsmPhysWrite32(M, M->Uefi.RuntimeServicesGpa + 8u,  0x00020046u);
  CsmPhysWrite32(M, M->Uefi.RuntimeServicesGpa + 12u, RtSize);

  static const CSM_U32 RtSvcs[14] = {
    UEFI_SVC_RT_GET_TIME, UEFI_SVC_RT_SET_TIME, UEFI_SVC_RT_GET_WAKEUP, UEFI_SVC_RT_SET_WAKEUP,
    UEFI_SVC_RT_SET_VIRT_MAP, UEFI_SVC_RT_CONVERT_PTR,
    UEFI_SVC_RT_GET_VAR, UEFI_SVC_RT_GET_NEXT_VAR, UEFI_SVC_RT_SET_VAR,
    UEFI_SVC_RT_GET_HIGH_MONO, UEFI_SVC_RT_RESET_SYSTEM,
    UEFI_SVC_RT_UPDATE_CAPSULE, UEFI_SVC_RT_QUERY_CAPSULE, UEFI_SVC_RT_QUERY_VAR_INFO
  };
  for (CSM_U32 i = 0; i < 14u; i++) {
    CSM_U64 Fn = UefiTrampolineGpa(M, RtSvcs[i]);
    if (M->Uefi.Is64Bit) CsmPhysWrite64(M, M->Uefi.RuntimeServicesGpa + 24u + i * 8u, Fn);
    else                 CsmPhysWrite32(M, M->Uefi.RuntimeServicesGpa + 24u + i * 4u, (CSM_U32)Fn);
  }
  UefiWriteTableCrc(M, M->Uefi.RuntimeServicesGpa, RtSize);

  // 3. GOP Protocol (1024x768x32 at CSM_GPA_LFB_BASE)
  M->Uefi.GopModeInfoGpa = UefiFwAlloc(M, 36u, 16u);
  CsmPhysWrite32(M, M->Uefi.GopModeInfoGpa + 0u,  0u);                    // Version
  CsmPhysWrite32(M, M->Uefi.GopModeInfoGpa + 4u,  gGopModes[0].Width);    // HorizontalRes
  CsmPhysWrite32(M, M->Uefi.GopModeInfoGpa + 8u,  gGopModes[0].Height);   // VerticalRes
  CsmPhysWrite32(M, M->Uefi.GopModeInfoGpa + 12u, 1u);                    // PixelBGRR8Bit
  CsmPhysWrite32(M, M->Uefi.GopModeInfoGpa + 32u, gGopModes[0].Width);    // PixelsPerScanLine

  // EFI_GRAPHICS_OUTPUT_PROTOCOL_MODE
  M->Uefi.GopModeGpa = UefiFwAlloc(M, M->Uefi.Is64Bit ? 40u : 32u, 16u);
  CsmPhysWrite32(M, M->Uefi.GopModeGpa + 0u, CSM_UEFI_GOP_MODES);         // MaxMode
  CsmPhysWrite32(M, M->Uefi.GopModeGpa + 4u, 0u);                         // Mode = 0
  if (M->Uefi.Is64Bit) {
    CsmPhysWrite64(M, M->Uefi.GopModeGpa + 8u,  M->Uefi.GopModeInfoGpa);
    CsmPhysWrite64(M, M->Uefi.GopModeGpa + 16u, 36ULL);
    CsmPhysWrite64(M, M->Uefi.GopModeGpa + 24u, CSM_GPA_LFB_BASE);
    CsmPhysWrite64(M, M->Uefi.GopModeGpa + 32u, CSM_GPA_LFB_SIZE);
  } else {
    CsmPhysWrite32(M, M->Uefi.GopModeGpa + 8u,  (CSM_U32)M->Uefi.GopModeInfoGpa);
    CsmPhysWrite32(M, M->Uefi.GopModeGpa + 12u, 36u);
    CsmPhysWrite64(M, M->Uefi.GopModeGpa + 16u, CSM_GPA_LFB_BASE);
    CsmPhysWrite32(M, M->Uefi.GopModeGpa + 24u, (CSM_U32)CSM_GPA_LFB_SIZE);
  }

  M->Uefi.GopProtocolGpa = UefiFwAlloc(M, 4u * P, 16u);
  if (M->Uefi.Is64Bit) {
    CsmPhysWrite64(M, M->Uefi.GopProtocolGpa + 0u,  UefiTrampolineGpa(M, UEFI_SVC_GOP_QUERY_MODE));
    CsmPhysWrite64(M, M->Uefi.GopProtocolGpa + 8u,  UefiTrampolineGpa(M, UEFI_SVC_GOP_SET_MODE));
    CsmPhysWrite64(M, M->Uefi.GopProtocolGpa + 16u, UefiTrampolineGpa(M, UEFI_SVC_GOP_BLT));
    CsmPhysWrite64(M, M->Uefi.GopProtocolGpa + 24u, M->Uefi.GopModeGpa);
  } else {
    CsmPhysWrite32(M, M->Uefi.GopProtocolGpa + 0u,  (CSM_U32)UefiTrampolineGpa(M, UEFI_SVC_GOP_QUERY_MODE));
    CsmPhysWrite32(M, M->Uefi.GopProtocolGpa + 4u,  (CSM_U32)UefiTrampolineGpa(M, UEFI_SVC_GOP_SET_MODE));
    CsmPhysWrite32(M, M->Uefi.GopProtocolGpa + 8u,  (CSM_U32)UefiTrampolineGpa(M, UEFI_SVC_GOP_BLT));
    CsmPhysWrite32(M, M->Uefi.GopProtocolGpa + 12u, (CSM_U32)M->Uefi.GopModeGpa);
  }

  // 4. Console In & Console Out
  gUefiExt.ConInEventHandle = UefiNewHandle();
  M->Uefi.Events[0].Used = CSM_TRUE;
  M->Uefi.Events[0].Type = 0x80000000u;

  M->Uefi.ConInProtocolGpa = UefiFwAlloc(M, 3u * P, 16u);
  if (M->Uefi.Is64Bit) {
    CsmPhysWrite64(M, M->Uefi.ConInProtocolGpa + 0u,  UefiTrampolineGpa(M, UEFI_SVC_CONIN_RESET));
    CsmPhysWrite64(M, M->Uefi.ConInProtocolGpa + 8u,  UefiTrampolineGpa(M, UEFI_SVC_CONIN_READ_KEY));
    CsmPhysWrite64(M, M->Uefi.ConInProtocolGpa + 16u, gUefiExt.ConInEventHandle);
  } else {
    CsmPhysWrite32(M, M->Uefi.ConInProtocolGpa + 0u, (CSM_U32)UefiTrampolineGpa(M, UEFI_SVC_CONIN_RESET));
    CsmPhysWrite32(M, M->Uefi.ConInProtocolGpa + 4u, (CSM_U32)UefiTrampolineGpa(M, UEFI_SVC_CONIN_READ_KEY));
    CsmPhysWrite32(M, M->Uefi.ConInProtocolGpa + 8u, (CSM_U32)gUefiExt.ConInEventHandle);
  }

  // SIMPLE_TEXT_OUTPUT_MODE (24 bytes)
  gUefiExt.ConOutModeGpa = UefiFwAlloc(M, 24u, 8u);
  gUefiExt.ConOutAttr = 0x07;
  CsmPhysWrite32(M, gUefiExt.ConOutModeGpa + 0u,  1u);    // MaxMode = 1
  CsmPhysWrite32(M, gUefiExt.ConOutModeGpa + 4u,  0u);    // Mode = 0 (80x25)
  CsmPhysWrite32(M, gUefiExt.ConOutModeGpa + 8u,  0x07u); // Attribute
  CsmPhysWrite32(M, gUefiExt.ConOutModeGpa + 12u, 0u);    // CursorColumn
  CsmPhysWrite32(M, gUefiExt.ConOutModeGpa + 16u, 0u);    // CursorRow
  CsmPhysWrite8 (M, gUefiExt.ConOutModeGpa + 20u, 1u);    // CursorVisible

  M->Uefi.ConOutProtocolGpa = UefiFwAlloc(M, 10u * P, 16u);
  static const CSM_U32 ConOutSvcs[9] = {
    UEFI_SVC_CONOUT_RESET, UEFI_SVC_CONOUT_OUTPUT, UEFI_SVC_CONOUT_TEST,
    UEFI_SVC_CONOUT_QUERY_MODE, UEFI_SVC_CONOUT_SET_MODE, UEFI_SVC_CONOUT_SET_ATTR,
    UEFI_SVC_CONOUT_CLEAR, UEFI_SVC_CONOUT_SET_CURSOR, UEFI_SVC_CONOUT_ENABLE_CURSOR
  };
  for (CSM_U32 i = 0; i < 9u; i++) {
    CSM_U64 Fn = UefiTrampolineGpa(M, ConOutSvcs[i]);
    if (M->Uefi.Is64Bit) CsmPhysWrite64(M, M->Uefi.ConOutProtocolGpa + i * 8u, Fn);
    else                 CsmPhysWrite32(M, M->Uefi.ConOutProtocolGpa + i * 4u, (CSM_U32)Fn);
  }
  if (M->Uefi.Is64Bit) CsmPhysWrite64(M, M->Uefi.ConOutProtocolGpa + 9u * 8u, gUefiExt.ConOutModeGpa);
  else                 CsmPhysWrite32(M, M->Uefi.ConOutProtocolGpa + 9u * 4u, (CSM_U32)gUefiExt.ConOutModeGpa);

  // 5. Boot Volume Device Path:
  //    - Parent Raw Optical Drive: Acpi(PNP0A03,0) / Pci(1F,2) / Sata(1,FFFF,0) / EndEntire
  //    - Boot Partition (FsHandle): Acpi(PNP0A03,0) / Pci(1F,2) / Sata(1,FFFF,0) / CDROM(0,Start,Secs) / EndEntire
  //    - GOP Display Device Path:   Acpi(PNP0A03,0) / Pci(02,0) / EndEntire
  CSM_U64 CdRawDpGpa = UefiFwAlloc(M, 40u, 8u);
  CSM_U64 GopDpGpa   = UefiFwAlloc(M, 32u, 8u);
  {
    CSM_U64 CdSecs = (M->Host.GetDiskSize != NULL)
                       ? (M->Host.GetDiskSize(M->Host.Ctx, CSM_DRIVE_CDROM) / 2048ULL)
                       : 0ULL;
    if (CdSecs == 0ULL) CdSecs = 65536ULL;
    CSM_U64 PartStart = (M->Bios.ElToritoEfiLba > 0u) ? (CSM_U64)M->Bios.ElToritoEfiLba : 0ULL;
    CSM_U64 PartSecs  = (M->Bios.ElToritoEfiSectors > 0u) ? ((CSM_U64)M->Bios.ElToritoEfiSectors + 3ULL) / 4ULL : CdSecs;
    if (PartStart + PartSecs > CdSecs) { PartStart = 0ULL; PartSecs = CdSecs; }

    // Parent Raw CD-ROM Device Path
    CsmPhysWrite8 (M, CdRawDpGpa + 0u,  0x02u); CsmPhysWrite8 (M, CdRawDpGpa + 1u,  0x01u);
    CsmPhysWrite16(M, CdRawDpGpa + 2u,  12u);   CsmPhysWrite32(M, CdRawDpGpa + 4u,  0x0A0341D0u);
    CsmPhysWrite32(M, CdRawDpGpa + 8u,  0u);
    CsmPhysWrite8 (M, CdRawDpGpa + 12u, 0x01u); CsmPhysWrite8 (M, CdRawDpGpa + 13u, 0x01u);
    CsmPhysWrite16(M, CdRawDpGpa + 14u, 6u);    CsmPhysWrite8 (M, CdRawDpGpa + 16u, 0x02u);
    CsmPhysWrite8 (M, CdRawDpGpa + 17u, 0x1Fu);
    CsmPhysWrite8 (M, CdRawDpGpa + 18u, 0x03u); CsmPhysWrite8 (M, CdRawDpGpa + 19u, 0x12u);
    CsmPhysWrite16(M, CdRawDpGpa + 20u, 10u);   CsmPhysWrite16(M, CdRawDpGpa + 22u, 1u);
    CsmPhysWrite16(M, CdRawDpGpa + 24u, 0xFFFFu); CsmPhysWrite16(M, CdRawDpGpa + 26u, 0u);
    CsmPhysWrite8 (M, CdRawDpGpa + 28u, 0x7Fu); CsmPhysWrite8 (M, CdRawDpGpa + 29u, 0xFFu);
    CsmPhysWrite16(M, CdRawDpGpa + 30u, 4u);

    // GOP Device Path: Acpi(PNP0A03,0) / Pci(02,0) / EndEntire
    CsmPhysWrite8 (M, GopDpGpa + 0u,  0x02u); CsmPhysWrite8 (M, GopDpGpa + 1u,  0x01u);
    CsmPhysWrite16(M, GopDpGpa + 2u,  12u);   CsmPhysWrite32(M, GopDpGpa + 4u,  0x0A0341D0u);
    CsmPhysWrite32(M, GopDpGpa + 8u,  0u);
    CsmPhysWrite8 (M, GopDpGpa + 12u, 0x01u); CsmPhysWrite8 (M, GopDpGpa + 13u, 0x01u);
    CsmPhysWrite16(M, GopDpGpa + 14u, 6u);    CsmPhysWrite8 (M, GopDpGpa + 16u, 0x00u);
    CsmPhysWrite8 (M, GopDpGpa + 17u, 0x02u);
    CsmPhysWrite8 (M, GopDpGpa + 18u, 0x7Fu); CsmPhysWrite8 (M, GopDpGpa + 19u, 0xFFu);
    CsmPhysWrite16(M, GopDpGpa + 20u, 4u);

    // Logical Boot Volume Device Path (FsHandle)
    M->Uefi.DevicePathGpa = UefiFwAlloc(M, 64u, 8u);
    CsmCopyMem(M->Ram + M->Uefi.DevicePathGpa, M->Ram + CdRawDpGpa, 28u);
    // CDROM Media Device Path node (type=4, sub=2, len=24)
    CsmPhysWrite8 (M, M->Uefi.DevicePathGpa + 28u, 0x04u);
    CsmPhysWrite8 (M, M->Uefi.DevicePathGpa + 29u, 0x02u);
    CsmPhysWrite16(M, M->Uefi.DevicePathGpa + 30u, 24u);
    CsmPhysWrite32(M, M->Uefi.DevicePathGpa + 32u, 0u);
    CsmPhysWrite64(M, M->Uefi.DevicePathGpa + 36u, PartStart);
    CsmPhysWrite64(M, M->Uefi.DevicePathGpa + 44u, PartSecs);
    // End Entire (type=0x7F, sub=0xFF, len=4)
    CsmPhysWrite8 (M, M->Uefi.DevicePathGpa + 52u, 0x7Fu);
    CsmPhysWrite8 (M, M->Uefi.DevicePathGpa + 53u, 0xFFu);
    CsmPhysWrite16(M, M->Uefi.DevicePathGpa + 54u, 4u);
  }

  // 6. BlockIo + DiskIo + SimpleFileSystem for CD-ROM (Partition handle + Parent Raw handle)
  M->Uefi.BlockIoMediaGpa = UefiFwAlloc(M, 32u, 8u);
  CSM_U64 CdBlocks = (M->Bios.CdSizeBytes >= 2048ULL) ? (M->Bios.CdSizeBytes / 2048ULL - 1ULL) : 0ULL;
  CsmPhysWrite32(M, M->Uefi.BlockIoMediaGpa + 0u,  1u);         // MediaId
  CsmPhysWrite8 (M, M->Uefi.BlockIoMediaGpa + 4u,  1u);         // RemovableMedia
  CsmPhysWrite8 (M, M->Uefi.BlockIoMediaGpa + 5u,  1u);         // MediaPresent
  CsmPhysWrite8 (M, M->Uefi.BlockIoMediaGpa + 6u,  1u);         // LogicalPartition = TRUE (CDROM boot partition)
  CsmPhysWrite8 (M, M->Uefi.BlockIoMediaGpa + 7u,  1u);         // ReadOnly
  CsmPhysWrite8 (M, M->Uefi.BlockIoMediaGpa + 8u,  0u);         // WriteCaching
  CsmPhysWrite32(M, M->Uefi.BlockIoMediaGpa + 12u, 2048u);      // BlockSize
  CsmPhysWrite32(M, M->Uefi.BlockIoMediaGpa + 16u, 1u);         // IoAlign
  CsmPhysWrite64(M, M->Uefi.BlockIoMediaGpa + 24u, CdBlocks);   // LastBlock

  CSM_U64 CdRawMediaGpa = UefiFwAlloc(M, 32u, 8u);
  CsmCopyMem(M->Ram + CdRawMediaGpa, M->Ram + M->Uefi.BlockIoMediaGpa, 32u);
  CsmPhysWrite8 (M, CdRawMediaGpa + 6u, 0u);                    // LogicalPartition = FALSE (parent raw CD-ROM)
  CSM_U64 CdRawBlkIoGpa = UefiFwAlloc(M, 8u + 5u * P, 16u);
  CsmPhysWrite64(M, CdRawBlkIoGpa + 0u, 0x0000000000010000ULL);
  if (M->Uefi.Is64Bit) {
    CsmPhysWrite64(M, CdRawBlkIoGpa + 8u,  CdRawMediaGpa);
    CsmPhysWrite64(M, CdRawBlkIoGpa + 16u, UefiTrampolineGpa(M, UEFI_SVC_BLKIO_RESET));
    CsmPhysWrite64(M, CdRawBlkIoGpa + 24u, UefiTrampolineGpa(M, UEFI_SVC_BLKIO_READ));
    CsmPhysWrite64(M, CdRawBlkIoGpa + 32u, UefiTrampolineGpa(M, UEFI_SVC_BLKIO_WRITE));
    CsmPhysWrite64(M, CdRawBlkIoGpa + 40u, UefiTrampolineGpa(M, UEFI_SVC_BLKIO_FLUSH));
  } else {
    CsmPhysWrite32(M, CdRawBlkIoGpa + 8u,  (CSM_U32)CdRawMediaGpa);
    CsmPhysWrite32(M, CdRawBlkIoGpa + 12u, (CSM_U32)UefiTrampolineGpa(M, UEFI_SVC_BLKIO_RESET));
    CsmPhysWrite32(M, CdRawBlkIoGpa + 16u, (CSM_U32)UefiTrampolineGpa(M, UEFI_SVC_BLKIO_READ));
    CsmPhysWrite32(M, CdRawBlkIoGpa + 20u, (CSM_U32)UefiTrampolineGpa(M, UEFI_SVC_BLKIO_WRITE));
    CsmPhysWrite32(M, CdRawBlkIoGpa + 24u, (CSM_U32)UefiTrampolineGpa(M, UEFI_SVC_BLKIO_FLUSH));
  }

  M->Uefi.BlockIoProtocolGpa = UefiFwAlloc(M, 8u + 5u * P, 16u);
  CsmPhysWrite64(M, M->Uefi.BlockIoProtocolGpa + 0u, 0x0000000000010000ULL);
  if (M->Uefi.Is64Bit) {
    CsmPhysWrite64(M, M->Uefi.BlockIoProtocolGpa + 8u,  M->Uefi.BlockIoMediaGpa);
    CsmPhysWrite64(M, M->Uefi.BlockIoProtocolGpa + 16u, UefiTrampolineGpa(M, UEFI_SVC_BLKIO_RESET));
    CsmPhysWrite64(M, M->Uefi.BlockIoProtocolGpa + 24u, UefiTrampolineGpa(M, UEFI_SVC_BLKIO_READ));
    CsmPhysWrite64(M, M->Uefi.BlockIoProtocolGpa + 32u, UefiTrampolineGpa(M, UEFI_SVC_BLKIO_WRITE));
    CsmPhysWrite64(M, M->Uefi.BlockIoProtocolGpa + 40u, UefiTrampolineGpa(M, UEFI_SVC_BLKIO_FLUSH));
  } else {
    CsmPhysWrite32(M, M->Uefi.BlockIoProtocolGpa + 8u,  (CSM_U32)M->Uefi.BlockIoMediaGpa);
    CsmPhysWrite32(M, M->Uefi.BlockIoProtocolGpa + 12u, (CSM_U32)UefiTrampolineGpa(M, UEFI_SVC_BLKIO_RESET));
    CsmPhysWrite32(M, M->Uefi.BlockIoProtocolGpa + 16u, (CSM_U32)UefiTrampolineGpa(M, UEFI_SVC_BLKIO_READ));
    CsmPhysWrite32(M, M->Uefi.BlockIoProtocolGpa + 20u, (CSM_U32)UefiTrampolineGpa(M, UEFI_SVC_BLKIO_WRITE));
    CsmPhysWrite32(M, M->Uefi.BlockIoProtocolGpa + 24u, (CSM_U32)UefiTrampolineGpa(M, UEFI_SVC_BLKIO_FLUSH));
  }

  M->Uefi.DiskIoProtocolGpa = UefiFwAlloc(M, 8u + 2u * P, 16u);
  CsmPhysWrite64(M, M->Uefi.DiskIoProtocolGpa + 0u, 0x0000000000010000ULL);
  if (M->Uefi.Is64Bit) {
    CsmPhysWrite64(M, M->Uefi.DiskIoProtocolGpa + 8u,  UefiTrampolineGpa(M, UEFI_SVC_DISKIO_READ));
    CsmPhysWrite64(M, M->Uefi.DiskIoProtocolGpa + 16u, UefiTrampolineGpa(M, UEFI_SVC_DISKIO_WRITE));
  } else {
    CsmPhysWrite32(M, M->Uefi.DiskIoProtocolGpa + 8u,  (CSM_U32)UefiTrampolineGpa(M, UEFI_SVC_DISKIO_READ));
    CsmPhysWrite32(M, M->Uefi.DiskIoProtocolGpa + 12u, (CSM_U32)UefiTrampolineGpa(M, UEFI_SVC_DISKIO_WRITE));
  }

  M->Uefi.FsProtocolGpa = UefiFwAlloc(M, 8u + P, 16u);
  CsmPhysWrite64(M, M->Uefi.FsProtocolGpa + 0u, 0x0000000000010000ULL);
  if (M->Uefi.Is64Bit) CsmPhysWrite64(M, M->Uefi.FsProtocolGpa + 8u, UefiTrampolineGpa(M, UEFI_SVC_SFS_OPEN_VOLUME));
  else                 CsmPhysWrite32(M, M->Uefi.FsProtocolGpa + 8u, (CSM_U32)UefiTrampolineGpa(M, UEFI_SVC_SFS_OPEN_VOLUME));

  // 7. Unicode Collation Protocol
  CSM_U64 LangStrGpa = UefiFwAlloc(M, 8u, 8u);
  CsmPhysWrite(M, LangStrGpa, 3u, "en");
  M->Uefi.UnicodeCollationGpa = UefiFwAlloc(M, 7u * P, 16u);
  static const CSM_U32 UcolSvcs[6] = {
    UEFI_SVC_UCOL_STRICOLL, UEFI_SVC_UCOL_METAIMATCH, UEFI_SVC_UCOL_STRLWR,
    UEFI_SVC_UCOL_STRUPR, UEFI_SVC_UCOL_FATTOSTR, UEFI_SVC_UCOL_STRTOFAT
  };
  for (CSM_U32 i = 0; i < 6u; i++) {
    CSM_U64 Fn = UefiTrampolineGpa(M, UcolSvcs[i]);
    if (M->Uefi.Is64Bit) CsmPhysWrite64(M, M->Uefi.UnicodeCollationGpa + i * 8u, Fn);
    else                 CsmPhysWrite32(M, M->Uefi.UnicodeCollationGpa + i * 4u, (CSM_U32)Fn);
  }
  if (M->Uefi.Is64Bit) CsmPhysWrite64(M, M->Uefi.UnicodeCollationGpa + 6u * 8u, LangStrGpa);
  else                 CsmPhysWrite32(M, M->Uefi.UnicodeCollationGpa + 6u * 4u, (CSM_U32)LangStrGpa);

  // 8. Configuration Tables (ACPI 2.0, ACPI 1.0, SMBIOS)
  CSM_U32 CfgEntSize = 16u + P;
  gUefiExt.ConfigTableGpa   = UefiFwAlloc(M, 16u * CfgEntSize, 16u);
  gUefiExt.ConfigTableCount = 0u;

  if (M->AcpiRsdpGpa != 0ULL) {
    CSM_U64 E = gUefiExt.ConfigTableGpa + (CSM_U64)gUefiExt.ConfigTableCount * CfgEntSize;
    UefiWriteGuid(M, E, &gGuidAcpi20);
    if (M->Uefi.Is64Bit) CsmPhysWrite64(M, E + 16u, M->AcpiRsdpGpa);
    else                 CsmPhysWrite32(M, E + 16u, (CSM_U32)M->AcpiRsdpGpa);
    gUefiExt.ConfigTableCount++;

    E = gUefiExt.ConfigTableGpa + (CSM_U64)gUefiExt.ConfigTableCount * CfgEntSize;
    UefiWriteGuid(M, E, &gGuidAcpi10);
    if (M->Uefi.Is64Bit) CsmPhysWrite64(M, E + 16u, M->AcpiRsdpGpa);
    else                 CsmPhysWrite32(M, E + 16u, (CSM_U32)M->AcpiRsdpGpa);
    gUefiExt.ConfigTableCount++;
  }
  if (M->SmbiosGpa != 0ULL) {
    CSM_U64 E = gUefiExt.ConfigTableGpa + (CSM_U64)gUefiExt.ConfigTableCount * CfgEntSize;
    UefiWriteGuid(M, E, &gGuidSmbios);
    if (M->Uefi.Is64Bit) CsmPhysWrite64(M, E + 16u, M->SmbiosGpa);
    else                 CsmPhysWrite32(M, E + 16u, (CSM_U32)M->SmbiosGpa);
    gUefiExt.ConfigTableCount++;
  }

  // 9. Register Handles & Protocol Bindings
  gUefiExt.ConHandleGpa     = UefiNewHandle();
  gUefiExt.GopHandleGpa     = UefiNewHandle();
  M->Uefi.FsHandleGpa       = UefiNewHandle();
  gUefiExt.UnicodeHandleGpa = UefiNewHandle();

  UefiBindProtocol(gUefiExt.ConHandleGpa,     &gGuidConIn,        M->Uefi.ConInProtocolGpa);
  UefiBindProtocol(gUefiExt.ConHandleGpa,     &gGuidConOut,       M->Uefi.ConOutProtocolGpa);
  UefiBindProtocol(gUefiExt.GopHandleGpa,     &gGuidGop,          M->Uefi.GopProtocolGpa);
  UefiBindProtocol(gUefiExt.GopHandleGpa,     &gGuidDevicePath,   GopDpGpa);
  {
    CSM_U64 CdRawH = UefiNewHandle();
    UefiBindProtocol(CdRawH, &gGuidBlockIo,    CdRawBlkIoGpa);
    UefiBindProtocol(CdRawH, &gGuidDiskIo,     M->Uefi.DiskIoProtocolGpa);
    UefiBindProtocol(CdRawH, &gGuidDevicePath, CdRawDpGpa);
  }
  UefiBindProtocol(M->Uefi.FsHandleGpa,       &gGuidSimpleFs,     M->Uefi.FsProtocolGpa);
  UefiBindProtocol(M->Uefi.FsHandleGpa,       &gGuidBlockIo,      M->Uefi.BlockIoProtocolGpa);
  UefiBindProtocol(M->Uefi.FsHandleGpa,       &gGuidDiskIo,       M->Uefi.DiskIoProtocolGpa);
  UefiBindProtocol(M->Uefi.FsHandleGpa,       &gGuidDevicePath,   M->Uefi.DevicePathGpa);
  UefiBindProtocol(gUefiExt.UnicodeHandleGpa, &gGuidUnicodeCol,   M->Uefi.UnicodeCollationGpa);
  UefiBindProtocol(gUefiExt.UnicodeHandleGpa, &gGuidUnicodeCol2,  M->Uefi.UnicodeCollationGpa);

  // Optional HDD BlockIo / DiskIo handle if virtual HDD is attached
  if (M->Bios.HddSizeBytes >= 512ULL) {
    gUefiExt.HddHandleGpa = UefiNewHandle();
    gUefiExt.HddBlockIoMediaGpa = UefiFwAlloc(M, 32u, 8u);
    CSM_U64 HddBlocks = M->Bios.HddSizeBytes / 512ULL - 1ULL;
    CsmPhysWrite32(M, gUefiExt.HddBlockIoMediaGpa + 0u,  2u);        // MediaId
    CsmPhysWrite8 (M, gUefiExt.HddBlockIoMediaGpa + 4u,  0u);        // Fixed
    CsmPhysWrite8 (M, gUefiExt.HddBlockIoMediaGpa + 5u,  1u);        // Present
    CsmPhysWrite8 (M, gUefiExt.HddBlockIoMediaGpa + 7u,  0u);        // Writable
    CsmPhysWrite32(M, gUefiExt.HddBlockIoMediaGpa + 12u, 512u);      // BlockSize
    CsmPhysWrite32(M, gUefiExt.HddBlockIoMediaGpa + 16u, 1u);        // IoAlign
    CsmPhysWrite64(M, gUefiExt.HddBlockIoMediaGpa + 24u, HddBlocks);

    gUefiExt.HddBlockIoGpa = UefiFwAlloc(M, 8u + 5u * P, 16u);
    CsmPhysWrite64(M, gUefiExt.HddBlockIoGpa + 0u, 0x0000000000010000ULL);
    if (M->Uefi.Is64Bit) {
      CsmPhysWrite64(M, gUefiExt.HddBlockIoGpa + 8u,  gUefiExt.HddBlockIoMediaGpa);
      CsmPhysWrite64(M, gUefiExt.HddBlockIoGpa + 16u, UefiTrampolineGpa(M, UEFI_SVC_BLKIO_RESET));
      CsmPhysWrite64(M, gUefiExt.HddBlockIoGpa + 24u, UefiTrampolineGpa(M, UEFI_SVC_BLKIO_READ));
      CsmPhysWrite64(M, gUefiExt.HddBlockIoGpa + 32u, UefiTrampolineGpa(M, UEFI_SVC_BLKIO_WRITE));
      CsmPhysWrite64(M, gUefiExt.HddBlockIoGpa + 40u, UefiTrampolineGpa(M, UEFI_SVC_BLKIO_FLUSH));
    } else {
      CsmPhysWrite32(M, gUefiExt.HddBlockIoGpa + 8u,  (CSM_U32)gUefiExt.HddBlockIoMediaGpa);
      CsmPhysWrite32(M, gUefiExt.HddBlockIoGpa + 12u, (CSM_U32)UefiTrampolineGpa(M, UEFI_SVC_BLKIO_RESET));
      CsmPhysWrite32(M, gUefiExt.HddBlockIoGpa + 16u, (CSM_U32)UefiTrampolineGpa(M, UEFI_SVC_BLKIO_READ));
      CsmPhysWrite32(M, gUefiExt.HddBlockIoGpa + 20u, (CSM_U32)UefiTrampolineGpa(M, UEFI_SVC_BLKIO_WRITE));
      CsmPhysWrite32(M, gUefiExt.HddBlockIoGpa + 24u, (CSM_U32)UefiTrampolineGpa(M, UEFI_SVC_BLKIO_FLUSH));
    }
    gUefiExt.HddDiskIoGpa = UefiFwAlloc(M, 8u + 2u * P, 16u);
    CsmPhysWrite64(M, gUefiExt.HddDiskIoGpa + 0u, 0x0000000000010000ULL);
    if (M->Uefi.Is64Bit) {
      CsmPhysWrite64(M, gUefiExt.HddDiskIoGpa + 8u,  UefiTrampolineGpa(M, UEFI_SVC_DISKIO_READ));
      CsmPhysWrite64(M, gUefiExt.HddDiskIoGpa + 16u, UefiTrampolineGpa(M, UEFI_SVC_DISKIO_WRITE));
    } else {
      CsmPhysWrite32(M, gUefiExt.HddDiskIoGpa + 8u,  (CSM_U32)UefiTrampolineGpa(M, UEFI_SVC_DISKIO_READ));
      CsmPhysWrite32(M, gUefiExt.HddDiskIoGpa + 12u, (CSM_U32)UefiTrampolineGpa(M, UEFI_SVC_DISKIO_WRITE));
    }
    UefiBindProtocol(gUefiExt.HddHandleGpa, &gGuidBlockIo, gUefiExt.HddBlockIoGpa);
    UefiBindProtocol(gUefiExt.HddHandleGpa, &gGuidDiskIo,  gUefiExt.HddDiskIoGpa);
  }

  // 9b. Network Handle: EFI_SIMPLE_NETWORK_PROTOCOL + EFI_PXE_BASE_CODE_PROTOCOL + DevicePath
  if (!M->Host.DisableNic) {
    CSM_U8 Mac[6] = { 0x52u, 0x54u, 0x00u, 0x41u, 0x55u, 0x01u };
    if (M->Host.Net.NetGetMac) {
      M->Host.Net.NetGetMac(M->Host.Net.Ctx, Mac);
    } else {
      CsmCopyMem(Mac, M->E1000.Mac, 6u);
    }
    CSM_BOOL LinkUp = M->Host.Net.NetLinkUp ? M->Host.Net.NetLinkUp(M->Host.Net.Ctx) : CSM_FALSE;

    // DevicePath: Acpi(PNP0A03,0) / Pci(03,0) / MAC(Mac, 1) / EndEntire = 12 + 6 + 37 + 4 = 59 bytes
    gUefiExt.NetDevicePathGpa = UefiFwAlloc(M, 64u, 8u);
    CsmPhysWrite8 (M, gUefiExt.NetDevicePathGpa + 0u,  0x02u);
    CsmPhysWrite8 (M, gUefiExt.NetDevicePathGpa + 1u,  0x01u);
    CsmPhysWrite16(M, gUefiExt.NetDevicePathGpa + 2u,  12u);
    CsmPhysWrite32(M, gUefiExt.NetDevicePathGpa + 4u,  0x0A0341D0u);
    CsmPhysWrite32(M, gUefiExt.NetDevicePathGpa + 8u,  0u);
    CsmPhysWrite8 (M, gUefiExt.NetDevicePathGpa + 12u, 0x01u);
    CsmPhysWrite8 (M, gUefiExt.NetDevicePathGpa + 13u, 0x01u);
    CsmPhysWrite16(M, gUefiExt.NetDevicePathGpa + 14u, 6u);
    CsmPhysWrite8 (M, gUefiExt.NetDevicePathGpa + 16u, CSM_PCI_FN_E1000);
    CsmPhysWrite8 (M, gUefiExt.NetDevicePathGpa + 17u, CSM_PCI_DEV_E1000);
    CsmPhysWrite8 (M, gUefiExt.NetDevicePathGpa + 18u, 0x03u); // Messaging
    CsmPhysWrite8 (M, gUefiExt.NetDevicePathGpa + 19u, 0x0Bu); // MAC Address
    CsmPhysWrite16(M, gUefiExt.NetDevicePathGpa + 20u, 37u);
    CsmPhysWrite  (M, gUefiExt.NetDevicePathGpa + 22u, 6u, Mac);
    CsmPhysWrite8 (M, gUefiExt.NetDevicePathGpa + 54u, 1u);    // IfType = Ethernet
    CsmPhysWrite8 (M, gUefiExt.NetDevicePathGpa + 55u, 0x7Fu);
    CsmPhysWrite8 (M, gUefiExt.NetDevicePathGpa + 56u, 0xFFu);
    CsmPhysWrite16(M, gUefiExt.NetDevicePathGpa + 57u, 4u);

    // EFI_SIMPLE_NETWORK_MODE (0x290 bytes)
    gUefiExt.SnpModeGpa = UefiFwAlloc(M, 0x290u, 16u);
    CsmPhysWrite32(M, gUefiExt.SnpModeGpa + 0x000u, 2u);    // EfiSimpleNetworkInitialized
    CsmPhysWrite32(M, gUefiExt.SnpModeGpa + 0x004u, 6u);    // HwAddressSize
    CsmPhysWrite32(M, gUefiExt.SnpModeGpa + 0x008u, 14u);   // MediaHeaderSize
    CsmPhysWrite32(M, gUefiExt.SnpModeGpa + 0x00Cu, 1500u); // MaxPacketSize
    CsmPhysWrite32(M, gUefiExt.SnpModeGpa + 0x018u, 0x1Fu); // ReceiveFilterMask
    CsmPhysWrite32(M, gUefiExt.SnpModeGpa + 0x01Cu, 0x05u); // ReceiveFilterSetting
    CsmPhysWrite32(M, gUefiExt.SnpModeGpa + 0x020u, 8u);    // MaxMCastFilterCount
    CsmPhysWrite  (M, gUefiExt.SnpModeGpa + 0x228u, 6u, Mac); // CurrentAddress
    {
      CSM_U8 Bcast[6] = { 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu };
      CsmPhysWrite(M, gUefiExt.SnpModeGpa + 0x248u, 6u, Bcast); // BroadcastAddress
    }
    CsmPhysWrite  (M, gUefiExt.SnpModeGpa + 0x268u, 6u, Mac); // PermanentAddress
    CsmPhysWrite8 (M, gUefiExt.SnpModeGpa + 0x288u, 1u);    // IfType = Ethernet
    CsmPhysWrite8 (M, gUefiExt.SnpModeGpa + 0x289u, 1u);    // MacAddressChangeable
    CsmPhysWrite8 (M, gUefiExt.SnpModeGpa + 0x28Bu, 1u);    // MediaPresentSupported
    CsmPhysWrite8 (M, gUefiExt.SnpModeGpa + 0x28Cu, LinkUp ? 1u : 0u);

    gUefiExt.SnpWaitEventHandle = UefiNewHandle();
    gUefiExt.SnpProtocolGpa     = UefiFwAlloc(M, 8u + 15u * P, 16u);
    CsmPhysWrite64(M, gUefiExt.SnpProtocolGpa + 0u, 0x0000000000010000ULL);
    static const CSM_U32 SnpSvcs[13] = {
      UEFI_SVC_SNP_START, UEFI_SVC_SNP_STOP, UEFI_SVC_SNP_INIT, UEFI_SVC_SNP_RESET,
      UEFI_SVC_SNP_SHUTDOWN, UEFI_SVC_SUCCESS, UEFI_SVC_SUCCESS, UEFI_SVC_UNSUPPORTED,
      UEFI_SVC_UNSUPPORTED, UEFI_SVC_UNSUPPORTED, UEFI_SVC_SNP_GET_STATUS,
      UEFI_SVC_SNP_TRANSMIT, UEFI_SVC_SNP_RECEIVE
    };
    for (CSM_U32 i = 0; i < 13u; i++) {
      CSM_U64 Fn = UefiTrampolineGpa(M, SnpSvcs[i]);
      if (M->Uefi.Is64Bit) CsmPhysWrite64(M, gUefiExt.SnpProtocolGpa + 8u + i * 8u, Fn);
      else                 CsmPhysWrite32(M, gUefiExt.SnpProtocolGpa + 8u + i * 4u, (CSM_U32)Fn);
    }
    if (M->Uefi.Is64Bit) {
      CsmPhysWrite64(M, gUefiExt.SnpProtocolGpa + 8u + 13u * 8u, gUefiExt.SnpWaitEventHandle);
      CsmPhysWrite64(M, gUefiExt.SnpProtocolGpa + 8u + 14u * 8u, gUefiExt.SnpModeGpa);
    } else {
      CsmPhysWrite32(M, gUefiExt.SnpProtocolGpa + 8u + 13u * 4u, (CSM_U32)gUefiExt.SnpWaitEventHandle);
      CsmPhysWrite32(M, gUefiExt.SnpProtocolGpa + 8u + 14u * 4u, (CSM_U32)gUefiExt.SnpModeGpa);
    }

    // EFI_PXE_BASE_CODE_MODE (0x2800 bytes) & EFI_PXE_BASE_CODE_PROTOCOL
    gUefiExt.PxeBcModeGpa     = UefiFwAlloc(M, 0x2800u, 16u);
    gUefiExt.PxeBcProtocolGpa = UefiFwAlloc(M, 8u + 13u * P, 16u);
    CsmPhysWrite64(M, gUefiExt.PxeBcProtocolGpa + 0u, 0x0000000000010000ULL);
    static const CSM_U32 PxeSvcs[12] = {
      UEFI_SVC_PXE_START, UEFI_SVC_PXE_STOP, UEFI_SVC_PXE_DHCP, UEFI_SVC_UNSUPPORTED,
      UEFI_SVC_PXE_MTFTP, UEFI_SVC_UNSUPPORTED, UEFI_SVC_UNSUPPORTED, UEFI_SVC_SUCCESS,
      UEFI_SVC_UNSUPPORTED, UEFI_SVC_SUCCESS, UEFI_SVC_SUCCESS, UEFI_SVC_SUCCESS
    };
    for (CSM_U32 i = 0; i < 12u; i++) {
      CSM_U64 Fn = UefiTrampolineGpa(M, PxeSvcs[i]);
      if (M->Uefi.Is64Bit) CsmPhysWrite64(M, gUefiExt.PxeBcProtocolGpa + 8u + i * 8u, Fn);
      else                 CsmPhysWrite32(M, gUefiExt.PxeBcProtocolGpa + 8u + i * 4u, (CSM_U32)Fn);
    }
    if (M->Uefi.Is64Bit) CsmPhysWrite64(M, gUefiExt.PxeBcProtocolGpa + 8u + 12u * 8u, gUefiExt.PxeBcModeGpa);
    else                 CsmPhysWrite32(M, gUefiExt.PxeBcProtocolGpa + 8u + 12u * 4u, (CSM_U32)gUefiExt.PxeBcModeGpa);

    // Populate PXE_BASE_CODE_MODE from live M->Pxe state (if PXE lease already acquired)
    CsmPhysWrite8(M, gUefiExt.PxeBcModeGpa + 0x00u, 1u);  // Started
    CsmPhysWrite8(M, gUefiExt.PxeBcModeGpa + 0x06u, 1u);  // AutoArp
    CsmPhysWrite8(M, gUefiExt.PxeBcModeGpa + 0x11u, 64u); // TTL
    if (M->Pxe.Valid) {
      CSM_U8 IpBe[4], MaskBe[4];
      IpBe[0]   = (CSM_U8)(M->Pxe.ClientIp   >> 24); IpBe[1]   = (CSM_U8)(M->Pxe.ClientIp   >> 16);
      IpBe[2]   = (CSM_U8)(M->Pxe.ClientIp   >> 8);  IpBe[3]   = (CSM_U8)(M->Pxe.ClientIp);
      MaskBe[0] = (CSM_U8)(M->Pxe.SubnetMask >> 24); MaskBe[1] = (CSM_U8)(M->Pxe.SubnetMask >> 16);
      MaskBe[2] = (CSM_U8)(M->Pxe.SubnetMask >> 8);  MaskBe[3] = (CSM_U8)(M->Pxe.SubnetMask);
      CsmPhysWrite8(M, gUefiExt.PxeBcModeGpa + 0x08u, M->Pxe.CachedDiscoverLen > 0u ? 1u : 0u);
      CsmPhysWrite8(M, gUefiExt.PxeBcModeGpa + 0x09u, M->Pxe.CachedAckLen > 0u ? 1u : 0u);
      CsmPhysWrite (M, gUefiExt.PxeBcModeGpa + 0x14u, 4u, IpBe);
      CsmPhysWrite (M, gUefiExt.PxeBcModeGpa + 0x24u, 4u, MaskBe);
      if (M->Pxe.CachedDiscoverLen > 0u) {
        CsmPhysWrite(M, gUefiExt.PxeBcModeGpa + 0x34u, M->Pxe.CachedDiscoverLen, M->Pxe.CachedDiscover);
      }
      if (M->Pxe.CachedAckLen > 0u) {
        CsmPhysWrite(M, gUefiExt.PxeBcModeGpa + 0x5F4u, M->Pxe.CachedAckLen, M->Pxe.CachedAck);
      }
    }

    gUefiExt.NetHandleGpa = UefiNewHandle();
    UefiBindProtocol(gUefiExt.NetHandleGpa, &gGuidDevicePath, gUefiExt.NetDevicePathGpa);
    UefiBindProtocol(gUefiExt.NetHandleGpa, &gGuidSnp,        gUefiExt.SnpProtocolGpa);
    if (!M->Host.DisablePxe) {
      UefiBindProtocol(gUefiExt.NetHandleGpa, &gGuidPxeBc,    gUefiExt.PxeBcProtocolGpa);
    }
  }

  // 10. System Table (120 bytes x64 / 72 bytes IA32)
  CSM_U64 VendorStrGpa = UefiFwAlloc(M, 32u, 8u);
  UefiWriteAsciiToUtf16(M, VendorStrGpa, "Aurora CSM");

  CSM_U32 StSize = M->Uefi.Is64Bit ? 120u : 72u;
  M->Uefi.SystemTableGpa = UefiFwAlloc(M, StSize, 16u);
  CsmPhysWrite64(M, M->Uefi.SystemTableGpa + 0u,  0x5453595320494249ULL);  // "IBI SYST"
  CsmPhysWrite32(M, M->Uefi.SystemTableGpa + 8u,  0x00020046u);
  CsmPhysWrite32(M, M->Uefi.SystemTableGpa + 12u, StSize);

  if (M->Uefi.Is64Bit) {
    CsmPhysWrite64(M, M->Uefi.SystemTableGpa + 24u,  VendorStrGpa);
    CsmPhysWrite32(M, M->Uefi.SystemTableGpa + 32u,  0x00010000u);
    CsmPhysWrite64(M, M->Uefi.SystemTableGpa + 40u,  gUefiExt.ConHandleGpa);
    CsmPhysWrite64(M, M->Uefi.SystemTableGpa + 48u,  M->Uefi.ConInProtocolGpa);
    CsmPhysWrite64(M, M->Uefi.SystemTableGpa + 56u,  gUefiExt.ConHandleGpa);
    CsmPhysWrite64(M, M->Uefi.SystemTableGpa + 64u,  M->Uefi.ConOutProtocolGpa);
    CsmPhysWrite64(M, M->Uefi.SystemTableGpa + 72u,  gUefiExt.ConHandleGpa);
    CsmPhysWrite64(M, M->Uefi.SystemTableGpa + 80u,  M->Uefi.ConOutProtocolGpa);
    CsmPhysWrite64(M, M->Uefi.SystemTableGpa + 88u,  M->Uefi.RuntimeServicesGpa);
    CsmPhysWrite64(M, M->Uefi.SystemTableGpa + 96u,  M->Uefi.BootServicesGpa);
    CsmPhysWrite64(M, M->Uefi.SystemTableGpa + 104u, (CSM_U64)gUefiExt.ConfigTableCount);
    CsmPhysWrite64(M, M->Uefi.SystemTableGpa + 112u, gUefiExt.ConfigTableGpa);
  } else {
    CsmPhysWrite32(M, M->Uefi.SystemTableGpa + 24u, (CSM_U32)VendorStrGpa);
    CsmPhysWrite32(M, M->Uefi.SystemTableGpa + 28u, 0x00010000u);
    CsmPhysWrite32(M, M->Uefi.SystemTableGpa + 32u, (CSM_U32)gUefiExt.ConHandleGpa);
    CsmPhysWrite32(M, M->Uefi.SystemTableGpa + 36u, (CSM_U32)M->Uefi.ConInProtocolGpa);
    CsmPhysWrite32(M, M->Uefi.SystemTableGpa + 40u, (CSM_U32)gUefiExt.ConHandleGpa);
    CsmPhysWrite32(M, M->Uefi.SystemTableGpa + 44u, (CSM_U32)M->Uefi.ConOutProtocolGpa);
    CsmPhysWrite32(M, M->Uefi.SystemTableGpa + 48u, (CSM_U32)gUefiExt.ConHandleGpa);
    CsmPhysWrite32(M, M->Uefi.SystemTableGpa + 52u, (CSM_U32)M->Uefi.ConOutProtocolGpa);
    CsmPhysWrite32(M, M->Uefi.SystemTableGpa + 56u, (CSM_U32)M->Uefi.RuntimeServicesGpa);
    CsmPhysWrite32(M, M->Uefi.SystemTableGpa + 60u, (CSM_U32)M->Uefi.BootServicesGpa);
    CsmPhysWrite32(M, M->Uefi.SystemTableGpa + 64u, gUefiExt.ConfigTableCount);
    CsmPhysWrite32(M, M->Uefi.SystemTableGpa + 68u, (CSM_U32)gUefiExt.ConfigTableGpa);
  }
  UefiWriteTableCrc(M, M->Uefi.SystemTableGpa, StSize);
}

// ---------------------------------------------------------------------------
// 64-bit Long Mode / 32-bit Flat Protected Mode CPU Setup
// ---------------------------------------------------------------------------
static void
UefiSetupCpuMode(CSM_MACHINE *M, CSM_BOOL Boot64Bit)
{
  CsmCpuReset(M);
  M->Cpu.A20Enabled = 1u;

  // Build GDT in firmware reserved region
  CSM_U64 GdtGpa = UefiFwAlloc(M, 64u, 16u);
  CsmPhysWrite64(M, GdtGpa + 0x00u, 0x0000000000000000ULL);  // 0x00: Null
  CsmPhysWrite64(M, GdtGpa + 0x08u, 0x00CF9A000000FFFFULL);  // 0x08: 32-bit Code
  CsmPhysWrite64(M, GdtGpa + 0x10u, 0x00CF92000000FFFFULL);  // 0x10: 32-bit/64-bit Data
  CsmPhysWrite64(M, GdtGpa + 0x18u, 0x00AF9A000000FFFFULL);  // 0x18: 64-bit Code (L=1)
  CsmPhysWrite64(M, GdtGpa + 0x20u, 0x00CF92000000FFFFULL);  // 0x20: 64-bit Data

  M->Cpu.GdtrBase  = GdtGpa;
  M->Cpu.GdtrLimit = 0x27u;

  // Build valid 256-entry IDT in UEFI firmware reserved region (EOI + IRETQ/IRETD stub)
  // and mask legacy 8259A PIC IRQs until the guest OS configures its own IDT/APIC.
  M->Pic.Master.Imr = 0xFFu;
  M->Pic.Slave.Imr  = 0xFFu;
  if (Boot64Bit) {
    // 64-bit interrupt stub: push rax; mov al, 0x20; out 0x20, al; out 0xA0, al; pop rax; iretq
    static const CSM_U8 kIsr64[] = {
      0x50, 0xB0, 0x20, 0xE6, 0x20, 0xE6, 0xA0, 0x58, 0x48, 0xCF
    };
    CSM_U64 IsrGpa = UefiFwAlloc(M, 32u, 16u);
    CSM_U64 IdtGpa = UefiFwAlloc(M, 256u * 16u, 16u);
    CsmPhysWrite(M, IsrGpa, sizeof(kIsr64), kIsr64);
    for (CSM_U32 v = 0; v < 256u; v++) {
      CSM_U64 E = IdtGpa + (CSM_U64)v * 16u;
      CsmPhysWrite16(M, E + 0u,  (CSM_U16)(IsrGpa & 0xFFFFu));
      CsmPhysWrite16(M, E + 2u,  0x0018u);  // 64-bit CS
      CsmPhysWrite8 (M, E + 4u,  0x00u);    // IST=0
      CsmPhysWrite8 (M, E + 5u,  0x8Eu);    // Present, DPL=0, 64-bit Interrupt Gate
      CsmPhysWrite16(M, E + 6u,  (CSM_U16)((IsrGpa >> 16) & 0xFFFFu));
      CsmPhysWrite32(M, E + 8u,  (CSM_U32)((IsrGpa >> 32) & 0xFFFFFFFFu));
      CsmPhysWrite32(M, E + 12u, 0u);
    }
    M->Cpu.IdtrBase  = IdtGpa;
    M->Cpu.IdtrLimit = 256u * 16u - 1u;
  } else {
    // 32-bit interrupt stub: push eax; mov al, 0x20; out 0x20, al; out 0xA0, al; pop eax; iretd
    static const CSM_U8 kIsr32[] = {
      0x50, 0xB0, 0x20, 0xE6, 0x20, 0xE6, 0xA0, 0x58, 0xCF
    };
    CSM_U64 IsrGpa = UefiFwAlloc(M, 32u, 16u);
    CSM_U64 IdtGpa = UefiFwAlloc(M, 256u * 8u, 16u);
    CsmPhysWrite(M, IsrGpa, sizeof(kIsr32), kIsr32);
    for (CSM_U32 v = 0; v < 256u; v++) {
      CSM_U64 E = IdtGpa + (CSM_U64)v * 8u;
      CsmPhysWrite16(M, E + 0u, (CSM_U16)(IsrGpa & 0xFFFFu));
      CsmPhysWrite16(M, E + 2u, 0x0008u);  // 32-bit CS
      CsmPhysWrite8 (M, E + 4u, 0x00u);
      CsmPhysWrite8 (M, E + 5u, 0x8Eu);    // Present, DPL=0, 32-bit Interrupt Gate
      CsmPhysWrite16(M, E + 6u, (CSM_U16)((IsrGpa >> 16) & 0xFFFFu));
    }
    M->Cpu.IdtrBase  = IdtGpa;
    M->Cpu.IdtrLimit = 256u * 8u - 1u;
  }

  if (Boot64Bit) {
    // Identity-mapped 4-level paging with 2 MiB pages covering 0..4 GiB + HighRamSize
    CSM_U64 TotalGb = 4ULL;
    if (M->HighRamSize > 0ULL) {
      TotalGb += (M->HighRamSize + 0x3FFFFFFFULL) / 0x40000000ULL;
    }
    if (TotalGb > 64ULL) TotalGb = 64ULL;

    CSM_U64 Pml4 = UefiFwAlloc(M, 4096u, 4096u);
    CSM_U64 Pdpt = UefiFwAlloc(M, 4096u, 4096u);
    CsmPhysWrite64(M, Pml4 + 0u, Pdpt | 0x03ULL);  // Present | Writable

    for (CSM_U64 gb = 0; gb < TotalGb; gb++) {
      CSM_U64 Pd = UefiFwAlloc(M, 4096u, 4096u);
      CsmPhysWrite64(M, Pdpt + gb * 8u, Pd | 0x03ULL);
      for (CSM_U64 i = 0; i < 512u; i++) {
        CSM_U64 Phys = (gb << 30) | (i << 21);
        // Present | Writable | PS (2 MiB page)
        CsmPhysWrite64(M, Pd + i * 8u, Phys | 0x83ULL);
      }
    }

    M->Cpu.Cr3  = Pml4;
    M->Cpu.Cr4  = X86_CR4_PAE | X86_CR4_PSE | X86_CR4_OSFXSR | X86_CR4_OSXMMEXCPT;
    M->Cpu.Efer = X86_EFER_LME | X86_EFER_LMA | X86_EFER_NXE;
    M->Cpu.Cr0  = X86_CR0_PE | X86_CR0_MP | X86_CR0_ET | X86_CR0_NE | X86_CR0_WP | X86_CR0_PG;

    CsmCpuUpdateMode(&M->Cpu);
    CsmLoadSegment(M, X86_SEG_CS, 0x18u);
    CsmLoadSegment(M, X86_SEG_DS, 0x20u);
    CsmLoadSegment(M, X86_SEG_ES, 0x20u);
    CsmLoadSegment(M, X86_SEG_SS, 0x20u);
    CsmLoadSegment(M, X86_SEG_FS, 0x20u);
    CsmLoadSegment(M, X86_SEG_GS, 0x20u);
  } else {
    // Flat 32-bit Protected Mode (no paging)
    M->Cpu.Cr4  = X86_CR4_OSFXSR | X86_CR4_OSXMMEXCPT;
    M->Cpu.Efer = 0ULL;
    M->Cpu.Cr0  = X86_CR0_PE | X86_CR0_MP | X86_CR0_ET | X86_CR0_NE;

    CsmCpuUpdateMode(&M->Cpu);
    CsmLoadSegment(M, X86_SEG_CS, 0x08u);
    CsmLoadSegment(M, X86_SEG_DS, 0x10u);
    CsmLoadSegment(M, X86_SEG_ES, 0x10u);
    CsmLoadSegment(M, X86_SEG_SS, 0x10u);
    CsmLoadSegment(M, X86_SEG_FS, 0x10u);
    CsmLoadSegment(M, X86_SEG_GS, 0x10u);
  }

  CsmCpuUpdateMode(&M->Cpu);
  CsmTlbFlushAll(&M->Cpu);
}

// ---------------------------------------------------------------------------
// Public: CsmUefiPrepareBootFromBuffer / CsmUefiPrepareBoot
// ---------------------------------------------------------------------------
static CSM_BOOL
UefiPrepareBootInternal(CSM_MACHINE *M, const CSM_U8 *PeBuf, CSM_U32 PeLen,
                        CSM_BOOL Boot64Bit, const char *BootPath)
{
  if (!M || !M->Ram) return CSM_FALSE;

  CsmZeroMem(&M->Uefi, sizeof(M->Uefi));
  CsmZeroMem(&gUefiExt, sizeof(gUefiExt));

  M->Uefi.Active        = CSM_TRUE;
  M->Uefi.Is64Bit       = Boot64Bit;
  M->Uefi.MapKey        = 1ULL;
  gUefiExt.FwAllocCur   = M->FwReserveBase + CSM_UEFI_RT_OFF;
  gUefiExt.FwAllocEnd   = M->FwReserveBase + CSM_UEFI_RT_OFF + CSM_UEFI_RT_SIZE;
  gUefiExt.NextHandleVal = 0x55454600ULL;

  // Build initial UEFI Memory Map preserving Class-2 CSM IVT/BDA/EBDA/VGA/BIOS ROM!
  UefiMemMapAdd(M, CSM_EFI_RESERVED_MEM,     0x00000000ULL, 1ULL, CSM_EFI_MEMORY_WB);
  UefiMemMapAdd(M, CSM_EFI_CONVENTIONAL_MEM, 0x00001000ULL, 0x9EULL, CSM_EFI_MEMORY_WB);
  UefiMemMapAdd(M, CSM_EFI_RESERVED_MEM,     0x0009F000ULL, 0x61ULL, CSM_EFI_MEMORY_UC);
  if (M->FwReserveBase > CSM_GPA_EXT_RAM_BASE) {
    UefiMemMapAdd(M, CSM_EFI_CONVENTIONAL_MEM, CSM_GPA_EXT_RAM_BASE,
                  (M->FwReserveBase - CSM_GPA_EXT_RAM_BASE) / 4096ULL, CSM_EFI_MEMORY_WB);
  }
  UefiMemMapAdd(M, CSM_EFI_ACPI_RECLAIM_MEM, M->FwReserveBase + CSM_ACPI_RECLAIM_OFF,
                CSM_ACPI_RECLAIM_SIZE / 4096ULL, CSM_EFI_MEMORY_WB);
  UefiMemMapAdd(M, CSM_EFI_ACPI_NVS_MEM, M->FwReserveBase + CSM_ACPI_NVS_OFF,
                CSM_ACPI_NVS_SIZE / 4096ULL, CSM_EFI_MEMORY_WB);
  UefiMemMapAdd(M, CSM_EFI_RT_CODE, M->FwReserveBase + CSM_UEFI_RT_OFF,
                CSM_UEFI_RT_SIZE / 4096ULL, CSM_EFI_MEMORY_WB | CSM_EFI_MEMORY_RUNTIME);
  if (M->HighRamSize > 0ULL) {
    UefiMemMapAdd(M, CSM_EFI_CONVENTIONAL_MEM, CSM_GPA_HIGH_RAM_BASE,
                  M->HighRamSize / 4096ULL, CSM_EFI_MEMORY_WB);
  }

  if (M->Bios.CdSizeBytes > 0ULL) {
    UefiProbeFilesystems(M);
  }
  UefiSeedDefaultVars();
  UefiBuildAllTables(M);

  // Switch Bochs VBE / GOP display to 1024x768x32 at LFB 0xE0000000
  CsmVgaSetMode(M, gGopModes[0].Width, gGopModes[0].Height, 32u, CSM_TRUE);

  const char *UsePath = BootPath ? BootPath
                                 : (Boot64Bit ? "\\EFI\\BOOT\\BOOTX64.EFI" : "\\EFI\\BOOT\\BOOTIA32.EFI");
  CSM_U64 ImgBase = 0, ImgSize = 0, Entry = 0;
  CSM_BOOL Loaded = CSM_FALSE;
  if (PeBuf != NULL && PeLen > 0u) {
    Loaded = UefiLoadPeFromBuffer(M, PeBuf, PeLen, Boot64Bit, &ImgBase, &ImgSize, &Entry);
  } else {
    Loaded = UefiLoadPeFromVfs(M, UsePath, Boot64Bit, &ImgBase, &ImgSize, &Entry);
  }
  if (!Loaded) {
    CsmLogMsg(M, "[UEFI] Failed to load %s\n", UsePath);
    return CSM_FALSE;
  }

  CSM_U64 DevHandle = (PeBuf != NULL && gUefiExt.NetHandleGpa != 0ULL)
                        ? gUefiExt.NetHandleGpa : M->Uefi.FsHandleGpa;
  CSM_U64 DevDp     = (PeBuf != NULL && gUefiExt.NetDevicePathGpa != 0ULL)
                        ? gUefiExt.NetDevicePathGpa : M->Uefi.DevicePathGpa;

  M->Uefi.ImageBaseGpa   = ImgBase;
  M->Uefi.ImageSize      = ImgSize;
  M->Uefi.EntryPointGpa  = Entry;
  M->Uefi.ImageHandleGpa = UefiNewHandle();
  M->Uefi.LoadedImageGpa = UefiCreateLoadedImageProto(M, 0ULL, DevHandle,
                                                      UsePath, ImgBase, ImgSize);

  UefiBindProtocol(M->Uefi.ImageHandleGpa, &gGuidLoadedImage, M->Uefi.LoadedImageGpa);
  UefiBindProtocol(M->Uefi.ImageHandleGpa, &gGuidLoadedImgDp, DevDp);

  gUefiExt.Images[0].Used         = CSM_TRUE;
  gUefiExt.Images[0].Handle       = M->Uefi.ImageHandleGpa;
  gUefiExt.Images[0].LoadedImgGpa = M->Uefi.LoadedImageGpa;
  gUefiExt.Images[0].ImageBase    = ImgBase;
  gUefiExt.Images[0].ImageSize    = ImgSize;
  gUefiExt.Images[0].EntryPoint   = Entry;

  // Allocate 256 KiB UEFI stack
  CSM_U64 StackBase = 0;
  if (!UefiAllocPagesInternal(M, 0u, CSM_EFI_BS_DATA, 64ULL, &StackBase)) {
    return CSM_FALSE;
  }
  M->Uefi.StackTopGpa = StackBase + 64ULL * 4096ULL;

  // Configure CPU in 64-bit Long Mode or 32-bit Protected Mode
  UefiSetupCpuMode(M, Boot64Bit);

  CSM_U64 ExitTramp = UefiTrampolineGpa(M, UEFI_SVC_START_IMAGE_DONE);
  M->Cpu.Rip    = Entry;
  M->Cpu.Rflags = 0x00000202ULL;

  if (Boot64Bit) {
    CSM_U64 Rsp = (M->Uefi.StackTopGpa - 0x40ULL) & ~0xFULL;
    Rsp -= 8ULL;
    CsmPhysWrite64(M, Rsp, ExitTramp);
    M->Cpu.Regs[X86_RSP] = Rsp;
    M->Cpu.Regs[X86_RCX] = M->Uefi.ImageHandleGpa;
    M->Cpu.Regs[X86_RDX] = M->Uefi.SystemTableGpa;
  } else {
    CSM_U64 Esp = (M->Uefi.StackTopGpa - 0x40ULL) & ~0xFULL;
    CsmPhysWrite32(M, Esp + 0u, (CSM_U32)ExitTramp);
    CsmPhysWrite32(M, Esp + 4u, (CSM_U32)M->Uefi.ImageHandleGpa);
    CsmPhysWrite32(M, Esp + 8u, (CSM_U32)M->Uefi.SystemTableGpa);
    M->Cpu.Regs[X86_RSP] = Esp;
  }

  CsmLogMsg(M, "[UEFI] Booting %s (%s%s) base=0x%llx size=0x%llx entry=0x%llx ST=0x%llx\n",
            UsePath, Boot64Bit ? "x86_64" : "IA32",
            (PeBuf != NULL) ? ", PXE-NBP" : "",
            (unsigned long long)ImgBase, (unsigned long long)ImgSize,
            (unsigned long long)Entry, (unsigned long long)M->Uefi.SystemTableGpa);
  return CSM_TRUE;
}

CSM_BOOL
CsmUefiPrepareBootFromBuffer(CSM_MACHINE *M, const CSM_U8 *PeBuf, CSM_U32 PeLen,
                             CSM_BOOL Boot64Bit, const char *BootPath)
{
  return UefiPrepareBootInternal(M, PeBuf, PeLen, Boot64Bit, BootPath);
}

CSM_BOOL
CsmUefiPrepareBoot(CSM_MACHINE *M, CSM_BOOL Boot64Bit)
{
  return UefiPrepareBootInternal(M, NULL, 0u, Boot64Bit, NULL);
}

// ---------------------------------------------------------------------------
// UEFI Hypercall Handlers: File / Directory Info Helpers
// ---------------------------------------------------------------------------
static CSM_U64
UefiWriteFileInfo(CSM_MACHINE *M, CSM_U64 DstVAddr, CSM_U64 *BufSizeInOut,
                  const char *Name, CSM_U64 FileSize, CSM_BOOL IsDir)
{
  CSM_SIZE NameLen = CsmStrLen(Name);
  CSM_U64 Needed = 80ULL + (CSM_U64)(NameLen + 1u) * 2ULL;
  if (*BufSizeInOut < Needed) {
    *BufSizeInOut = Needed;
    return EFI_BUFFER_TOO_SMALL;
  }

  CSM_U8 Hdr[80];
  CsmZeroMem(Hdr, sizeof(Hdr));
  CsmWriteLe64(Hdr + 0,  Needed);
  CsmWriteLe64(Hdr + 8,  FileSize);
  CsmWriteLe64(Hdr + 16, CSM_ALIGN_UP(FileSize, 2048ULL));
  // Valid EFI_TIME timestamps (2026-01-01)
  CsmWriteLe16(Hdr + 24, 2026u); Hdr[26] = 1u; Hdr[27] = 1u;
  CsmWriteLe16(Hdr + 40, 2026u); Hdr[42] = 1u; Hdr[43] = 1u;
  CsmWriteLe16(Hdr + 56, 2026u); Hdr[58] = 1u; Hdr[59] = 1u;
  CsmWriteLe64(Hdr + 72, IsDir ? 0x10ULL : 0x01ULL);  // EFI_FILE_DIRECTORY | READ_ONLY

  UefiWriteMem(M, DstVAddr, 80u, Hdr);
  UefiWriteAsciiToUtf16(M, DstVAddr + 80u, Name);
  *BufSizeInOut = Needed;
  return EFI_SUCCESS;
}

static void
UefiJoinPath(const char *Base, const char *Rel, char *Out, CSM_SIZE Cap)
{
  if (!Rel || Rel[0] == '\0') {
    CsmStrCopy(Out, Cap, Base ? Base : "");
    return;
  }
  if (Rel[0] == '\\' || Rel[0] == '/') {
    CsmStrCopy(Out, Cap, Rel);
    return;
  }
  CSM_SIZE P = 0;
  if (Base && Base[0]) {
    while (Base[P] && P + 1 < Cap) {
      Out[P] = Base[P];
      P++;
    }
    if (P > 0 && Out[P - 1] != '\\' && Out[P - 1] != '/' && P + 1 < Cap) {
      Out[P++] = '\\';
    }
  }
  CSM_SIZE R = 0;
  while (Rel[R] && P + 1 < Cap) {
    Out[P++] = Rel[R++];
  }
  Out[P] = '\0';
}

// ---------------------------------------------------------------------------
// UEFI Device Path Parsing for BS->LoadImage (FilePath node extraction)
// ---------------------------------------------------------------------------
static CSM_BOOL
UefiExtractFilePathFromDp(CSM_MACHINE *M, CSM_U64 DpVAddr, char *Out, CSM_SIZE Cap)
{
  if (!DpVAddr || !Out || Cap == 0u) return CSM_FALSE;
  Out[0] = '\0';
  CSM_U64 Cur = DpVAddr;
  CSM_SIZE Pos = 0;

  for (CSM_U32 step = 0; step < 32u; step++) {
    CSM_U8 Hdr[4];
    if (!UefiReadMem(M, Cur, 4u, Hdr)) break;
    CSM_U8  Type = Hdr[0];
    CSM_U8  Sub  = Hdr[1];
    CSM_U16 Len  = CsmReadLe16(Hdr + 2);
    if (Type == 0x7Fu) break;  // End of Device Path
    if (Len < 4u || Len > 1024u) break;

    if (Type == 0x04u && Sub == 0x04u && Len > 4u) {
      // Media File Path Node
      char Seg[256];
      UefiReadUtf16ToAscii(M, Cur + 4u, Seg, sizeof(Seg));
      if (Pos > 0 && Out[Pos - 1] != '\\' && Seg[0] != '\\' && Pos + 1 < Cap) {
        Out[Pos++] = '\\';
      }
      for (CSM_SIZE i = 0; Seg[i] && Pos + 1 < Cap; i++) {
        Out[Pos++] = Seg[i];
      }
      Out[Pos] = '\0';
    }
    Cur += Len;
  }
  return Out[0] != '\0';
}

// ---------------------------------------------------------------------------
// Wildcard Match for UnicodeCollation->MetaiMatch
// ---------------------------------------------------------------------------
static CSM_BOOL
UefiMetaMatch(const char *Str, const char *Pat)
{
  while (*Pat) {
    if (*Pat == '*') {
      Pat++;
      if (!*Pat) return CSM_TRUE;
      while (*Str) {
        if (UefiMetaMatch(Str, Pat)) return CSM_TRUE;
        Str++;
      }
      return CSM_FALSE;
    } else if (*Pat == '?') {
      if (!*Str) return CSM_FALSE;
      Str++;
      Pat++;
    } else {
      if (UefiToUpper(*Str) != UefiToUpper(*Pat)) return CSM_FALSE;
      Str++;
      Pat++;
    }
  }
  return *Str == '\0';
}

// ---------------------------------------------------------------------------
// Key Polling Helper for ConIn->ReadKeyStroke (PS/2 + BIOS KeyQueue + Serial)
// ---------------------------------------------------------------------------
static CSM_BOOL
UefiPollKey(CSM_MACHINE *M, CSM_U16 *ScanOut, CSM_U16 *CharOut)
{
  *ScanOut = 0u;
  *CharOut = 0u;

  // 1. Check BIOS KeyQueue first
  if (M->Bios.KeyCount > 0u) {
    CSM_U16 K = M->Bios.KeyQueue[M->Bios.KeyHead];
    M->Bios.KeyHead = (M->Bios.KeyHead + 1u) & 63u;
    M->Bios.KeyCount--;
    CSM_U8 Sc = (CSM_U8)(K >> 8);
    CSM_U8 Ch = (CSM_U8)(K & 0xFFu);
    if (Ch != 0u) {
      *CharOut = (CSM_U16)Ch;
      return CSM_TRUE;
    }
    if (Sc == 0x01u) { *ScanOut = 0x17u; return CSM_TRUE; }  // ESC
    if (Sc == 0x48u) { *ScanOut = 0x01u; return CSM_TRUE; }  // Up
    if (Sc == 0x50u) { *ScanOut = 0x02u; return CSM_TRUE; }  // Down
    if (Sc == 0x4Du) { *ScanOut = 0x03u; return CSM_TRUE; }  // Right
    if (Sc == 0x4Bu) { *ScanOut = 0x04u; return CSM_TRUE; }  // Left
    return CSM_TRUE;
  }

  // 2. Poll PS/2 output buffer directly (UEFI doesn't run real-mode INT 09h)
  for (CSM_U32 tries = 0; tries < 8u; tries++) {
    CSM_U8 Sts = (CSM_U8)CsmIoRead(M, 0x64u, 1u);
    if ((Sts & 0x01u) == 0u || (Sts & 0x20u) != 0u) break;
    CSM_U8 Sc = (CSM_U8)CsmIoRead(M, 0x60u, 1u);
    if (Sc == 0xE0u || (Sc & 0x80u) != 0u) continue;
    if (Sc == 0x01u) { *ScanOut = 0x17u; return CSM_TRUE; }  // ESC
    if (Sc == 0x1Cu) { *CharOut = 0x0Du; return CSM_TRUE; }  // Enter
    if (Sc == 0x39u) { *CharOut = ' ';   return CSM_TRUE; }  // Space
    if (Sc == 0x0Eu) { *CharOut = 0x08u; return CSM_TRUE; }  // Backspace
    if (Sc == 0x48u) { *ScanOut = 0x01u; return CSM_TRUE; }  // Up
    if (Sc == 0x50u) { *ScanOut = 0x02u; return CSM_TRUE; }  // Down
    if (Sc == 0x4Du) { *ScanOut = 0x03u; return CSM_TRUE; }  // Right
    if (Sc == 0x4Bu) { *ScanOut = 0x04u; return CSM_TRUE; }  // Left
    if (Sc >= 0x3Bu && Sc <= 0x44u) {
      *ScanOut = (CSM_U16)(0x0Bu + (Sc - 0x3Bu));            // F1..F10
      return CSM_TRUE;
    }
    static const char Map[59] =
      "\0\x1b" "1234567890-=\x08\x09" "qwertyuiop[]\x0d\0" "asdfghjkl;'`\0\\zxcvbnm,./\0*\0 ";
    if (Sc < 58u && Map[Sc] != 0) {
      *CharOut = (CSM_U16)(CSM_U8)Map[Sc];
      return CSM_TRUE;
    }
  }

  // 3. Fallback to serial input if connected
  CSM_U8 SCh = 0;
  if (M->Host.SerialIn && M->Host.SerialIn(M->Host.Ctx, &SCh)) {
    if (SCh == 0x1Bu) *ScanOut = 0x17u;
    else              *CharOut = (CSM_U16)SCh;
    return CSM_TRUE;
  }
  return CSM_FALSE;
}

// ---------------------------------------------------------------------------
// Public: CsmUefiHypercall
// ---------------------------------------------------------------------------
void
CsmUefiHypercall(CSM_MACHINE *M, CSM_U32 ServiceId)
{
  if (!M || !M->Uefi.Active) return;

  CSM_U64 Ret = EFI_SUCCESS;
  CSM_U32 P   = UefiPtrSize(M);

  switch (ServiceId) {
    case UEFI_SVC_SUCCESS:
      Ret = EFI_SUCCESS;
      break;

    case UEFI_SVC_UNSUPPORTED:
      Ret = EFI_UNSUPPORTED;
      break;

    // -----------------------------------------------------------------------
    // Boot Services
    // -----------------------------------------------------------------------
    case UEFI_SVC_BS_RAISE_TPL:
    {
      CSM_U64 Old = gUefiExt.CurrentTpl;
      gUefiExt.CurrentTpl = UefiArg(M, 0);
      Ret = Old;
      break;
    }

    case UEFI_SVC_BS_RESTORE_TPL:
      gUefiExt.CurrentTpl = UefiArg(M, 0);
      Ret = EFI_SUCCESS;
      break;

    case UEFI_SVC_BS_ALLOC_PAGES:
    {
      CSM_U32 Type    = (CSM_U32)UefiArg(M, 0);
      CSM_U32 MemType = (CSM_U32)UefiArg(M, 1);
      CSM_U64 Pages   = UefiArg(M, 2);
      CSM_U64 MemPtr  = UefiArg(M, 3);
      if (!MemPtr) { Ret = EFI_INVALID_PARAMETER; break; }
      CSM_U64 Addr = UefiRead64(M, MemPtr);
      if (!UefiAllocPagesInternal(M, Type, MemType, Pages, &Addr)) {
        Ret = EFI_OUT_OF_RESOURCES;
        break;
      }
      UefiWrite64(M, MemPtr, Addr);
      Ret = EFI_SUCCESS;
      break;
    }

    case UEFI_SVC_BS_FREE_PAGES:
    {
      CSM_U64 Addr  = M->Uefi.Is64Bit ? UefiArg(M, 0) : UefiArg64Ia32(M, 0);
      CSM_U64 Pages = M->Uefi.Is64Bit ? UefiArg(M, 1) : UefiArg(M, 2);
      Ret = UefiFreePagesInternal(M, Addr, Pages) ? EFI_SUCCESS : EFI_NOT_FOUND;
      break;
    }

    case UEFI_SVC_BS_GET_MEM_MAP:
    {
      CSM_U64 MapSzPtr  = UefiArg(M, 0);
      CSM_U64 MapBufPtr = UefiArg(M, 1);
      CSM_U64 KeyPtr    = UefiArg(M, 2);
      CSM_U64 DescSzPtr = UefiArg(M, 3);
      CSM_U64 DescVerPtr = UefiArg(M, 4);
      if (!MapSzPtr) { Ret = EFI_INVALID_PARAMETER; break; }

      const CSM_U32 DescSize = 48u;  // UEFI EFI_MEMORY_DESCRIPTOR (40B padded to 48B)
      CSM_U64 Need = (CSM_U64)M->Uefi.MemMapCount * DescSize;
      CSM_U64 Have = UefiReadPtr(M, MapSzPtr);

      if (DescSzPtr)  UefiWritePtr(M, DescSzPtr, DescSize);
      if (DescVerPtr) UefiWrite32(M, DescVerPtr, 1u);
      UefiWritePtr(M, MapSzPtr, Need);

      if (Have < Need || !MapBufPtr) {
        Ret = EFI_BUFFER_TOO_SMALL;
        break;
      }

      for (CSM_U32 i = 0; i < M->Uefi.MemMapCount; i++) {
        CSM_U8 Ent[48];
        CsmZeroMem(Ent, sizeof(Ent));
        CsmWriteLe32(Ent + 0,  M->Uefi.MemMap[i].Type);
        CsmWriteLe64(Ent + 8,  M->Uefi.MemMap[i].PhysStart);
        CsmWriteLe64(Ent + 16, M->Uefi.MemMap[i].PhysStart);  // VirtualStart = identity
        CsmWriteLe64(Ent + 24, M->Uefi.MemMap[i].NumPages);
        CsmWriteLe64(Ent + 32, M->Uefi.MemMap[i].Attribute);
        UefiWriteMem(M, MapBufPtr + (CSM_U64)i * DescSize, DescSize, Ent);
      }
      if (KeyPtr) UefiWritePtr(M, KeyPtr, M->Uefi.MapKey);
      Ret = EFI_SUCCESS;
      break;
    }

    case UEFI_SVC_BS_ALLOC_POOL:
    {
      CSM_U32 PoolType = (CSM_U32)UefiArg(M, 0);
      CSM_U64 Size     = UefiArg(M, 1);
      CSM_U64 BufPtr   = UefiArg(M, 2);
      if (!BufPtr) { Ret = EFI_INVALID_PARAMETER; break; }
      CSM_U64 Ptr = 0;
      if (!UefiAllocPoolInternal(M, PoolType, Size, &Ptr)) {
        Ret = EFI_OUT_OF_RESOURCES;
        break;
      }
      UefiWritePtr(M, BufPtr, Ptr);
      Ret = EFI_SUCCESS;
      break;
    }

    case UEFI_SVC_BS_FREE_POOL:
      UefiFreePoolInternal(M, UefiArg(M, 0));
      Ret = EFI_SUCCESS;
      break;

    case UEFI_SVC_BS_CREATE_EVENT:
    case UEFI_SVC_BS_CREATE_EVENT_EX:
    {
      CSM_U32 Type      = (CSM_U32)UefiArg(M, 0);
      CSM_U64 NotifyTpl = UefiArg(M, 1);
      CSM_U64 NotifyFn  = UefiArg(M, 2);
      CSM_U64 NotifyCtx = UefiArg(M, 3);
      CSM_U64 EvPtr     = (ServiceId == UEFI_SVC_BS_CREATE_EVENT_EX) ? UefiArg(M, 5) : UefiArg(M, 4);
      if (!EvPtr) { Ret = EFI_INVALID_PARAMETER; break; }

      CSM_S32 Slot = -1;
      for (CSM_U32 i = 1u; i < CSM_UEFI_MAX_EVENTS; i++) {
        if (!M->Uefi.Events[i].Used) { Slot = (CSM_S32)i; break; }
      }
      if (Slot < 0) { Ret = EFI_OUT_OF_RESOURCES; break; }

      M->Uefi.Events[Slot].Used            = CSM_TRUE;
      M->Uefi.Events[Slot].Type            = Type;
      M->Uefi.Events[Slot].NotifyTpl       = NotifyTpl;
      M->Uefi.Events[Slot].NotifyFn        = NotifyFn;
      M->Uefi.Events[Slot].NotifyCtx       = NotifyCtx;
      M->Uefi.Events[Slot].Signaled        = CSM_FALSE;
      M->Uefi.Events[Slot].TimerDeadlineNs = 0ULL;
      M->Uefi.Events[Slot].TimerPeriodNs   = 0ULL;
      UefiWritePtr(M, EvPtr, 0x45560000ULL | (CSM_U64)(CSM_U32)Slot);
      Ret = EFI_SUCCESS;
      break;
    }

    case UEFI_SVC_BS_SET_TIMER:
    {
      CSM_U64 Ev    = UefiArg(M, 0);
      CSM_U32 Type  = (CSM_U32)UefiArg(M, 1);
      CSM_U64 Trig  = M->Uefi.Is64Bit ? UefiArg(M, 2) : UefiArg64Ia32(M, 2);  // 100ns units
      CSM_U32 Slot  = (CSM_U32)(Ev & 0xFFFFu);
      if ((Ev & ~0xFFFFULL) != 0x45560000ULL || Slot >= CSM_UEFI_MAX_EVENTS || !M->Uefi.Events[Slot].Used) {
        Ret = EFI_INVALID_PARAMETER;
        break;
      }
      CSM_U64 NowNs = M->Host.GetTicksNs ? M->Host.GetTicksNs(M->Host.Ctx) : 0ULL;
      M->Uefi.Events[Slot].Signaled = CSM_FALSE;
      if (Type == 0u) {
        M->Uefi.Events[Slot].TimerDeadlineNs = 0ULL;
        M->Uefi.Events[Slot].TimerPeriodNs   = 0ULL;
      } else if (Type == 1u) {
        M->Uefi.Events[Slot].TimerPeriodNs   = Trig * 100ULL;
        M->Uefi.Events[Slot].TimerDeadlineNs = NowNs + Trig * 100ULL;
      } else if (Type == 2u) {
        M->Uefi.Events[Slot].TimerPeriodNs   = 0ULL;
        M->Uefi.Events[Slot].TimerDeadlineNs = NowNs + Trig * 100ULL;
      }
      Ret = EFI_SUCCESS;
      break;
    }

    case UEFI_SVC_BS_WAIT_FOR_EVENT:
    {
      CSM_U64 Count  = UefiArg(M, 0);
      CSM_U64 EvArr  = UefiArg(M, 1);
      CSM_U64 IdxPtr = UefiArg(M, 2);
      if (Count == 0u || !EvArr) { Ret = EFI_INVALID_PARAMETER; break; }

      CSM_U64 FoundIdx = 0;
      CSM_BOOL Found = CSM_FALSE;
      CSM_U64 EarliestDeadline = 0ULL;
      CSM_BOOL HasConIn = CSM_FALSE;
      for (CSM_U64 i = 0; i < Count; i++) {
        CSM_U64 Ev = UefiReadPtr(M, EvArr + i * P);
        if (Ev == gUefiExt.ConInEventHandle) {
          HasConIn = CSM_TRUE;
        } else if ((Ev & ~0xFFFFULL) == 0x45560000ULL) {
          CSM_U32 Slot = (CSM_U32)(Ev & 0xFFFFu);
          if (Slot < CSM_UEFI_MAX_EVENTS && M->Uefi.Events[Slot].Used &&
              M->Uefi.Events[Slot].TimerDeadlineNs != 0ULL) {
            if (EarliestDeadline == 0ULL || M->Uefi.Events[Slot].TimerDeadlineNs < EarliestDeadline) {
              EarliestDeadline = M->Uefi.Events[Slot].TimerDeadlineNs;
            }
          }
        }
      }

      // Spin-wait (polling host input and display) until an event signals or timer expires
      CSM_U64 StartNs = M->Host.GetTicksNs ? M->Host.GetTicksNs(M->Host.Ctx) : 0ULL;
      CSM_U64 MaxWaitNs = StartNs + 2000000000ULL;
      if (EarliestDeadline != 0ULL && EarliestDeadline < MaxWaitNs) {
        MaxWaitNs = EarliestDeadline;
      }

      for (;;) {
        CSM_U64 NowNs = M->Host.GetTicksNs ? M->Host.GetTicksNs(M->Host.Ctx) : MaxWaitNs;
        CsmVgaPresentIfDirty(M);
        if (HasConIn && M->Host.PollInput) {
          CSM_INPUT_EVENT Evs[16];
          CSM_U32 n = M->Host.PollInput(M->Host.Ctx, Evs, 16u);
          for (CSM_U32 k = 0; k < n; k++) {
            if (Evs[k].Kind == CSM_INPUT_EXIT_REQUEST) {
              M->Running = CSM_FALSE;
              M->ExitReason = CSM_EXIT_USER_ESC;
              Found = CSM_TRUE;
              FoundIdx = 0;
              break;
            }
            CsmDevicesProcessInput(M, &Evs[k]);
            if (Evs[k].Kind == CSM_INPUT_KEY_DOWN && Evs[k].Param2 != 0 && M->Bios.KeyCount < 64u) {
              CSM_U16 Kw = (CSM_U16)(((Evs[k].Param1 & 0xFFu) << 8) | (Evs[k].Param2 & 0xFFu));
              M->Bios.KeyQueue[M->Bios.KeyTail] = Kw;
              M->Bios.KeyTail = (M->Bios.KeyTail + 1u) & 63u;
              M->Bios.KeyCount++;
            }
          }
          if (!M->Running) break;
        }

        for (CSM_U64 i = 0; i < Count; i++) {
          CSM_U64 Ev = UefiReadPtr(M, EvArr + i * P);
          if (Ev == gUefiExt.ConInEventHandle) {
            if (M->Bios.KeyCount > 0u) { Found = CSM_TRUE; FoundIdx = i; break; }
          } else if ((Ev & ~0xFFFFULL) == 0x45560000ULL) {
            CSM_U32 Slot = (CSM_U32)(Ev & 0xFFFFu);
            if (Slot < CSM_UEFI_MAX_EVENTS && M->Uefi.Events[Slot].Used) {
              if (M->Uefi.Events[Slot].TimerDeadlineNs != 0ULL &&
                  NowNs >= M->Uefi.Events[Slot].TimerDeadlineNs) {
                M->Uefi.Events[Slot].Signaled = CSM_TRUE;
                if (M->Uefi.Events[Slot].TimerPeriodNs != 0ULL) {
                  M->Uefi.Events[Slot].TimerDeadlineNs = NowNs + M->Uefi.Events[Slot].TimerPeriodNs;
                } else {
                  M->Uefi.Events[Slot].TimerDeadlineNs = 0ULL;
                }
              }
              if (M->Uefi.Events[Slot].Signaled) {
                M->Uefi.Events[Slot].Signaled = CSM_FALSE;
                Found = CSM_TRUE;
                FoundIdx = i;
                break;
              }
            }
          }
        }
        if (Found || !M->Host.GetTicksNs || NowNs >= MaxWaitNs) {
          break;
        }
      }

      if (!Found) {
        FoundIdx = 0;
      }
      if (IdxPtr) UefiWritePtr(M, IdxPtr, FoundIdx);
      Ret = EFI_SUCCESS;
      break;
    }

    case UEFI_SVC_BS_SIGNAL_EVENT:
    {
      CSM_U64 Ev = UefiArg(M, 0);
      CSM_U32 Slot = (CSM_U32)(Ev & 0xFFFFu);
      if ((Ev & ~0xFFFFULL) == 0x45560000ULL && Slot < CSM_UEFI_MAX_EVENTS && M->Uefi.Events[Slot].Used) {
        M->Uefi.Events[Slot].Signaled = CSM_TRUE;
      }
      Ret = EFI_SUCCESS;
      break;
    }

    case UEFI_SVC_BS_CLOSE_EVENT:
    {
      CSM_U64 Ev = UefiArg(M, 0);
      CSM_U32 Slot = (CSM_U32)(Ev & 0xFFFFu);
      if ((Ev & ~0xFFFFULL) == 0x45560000ULL && Slot > 0u && Slot < CSM_UEFI_MAX_EVENTS) {
        M->Uefi.Events[Slot].Used = CSM_FALSE;
      }
      Ret = EFI_SUCCESS;
      break;
    }

    case UEFI_SVC_BS_CHECK_EVENT:
    {
      CSM_U64 Ev = UefiArg(M, 0);
      if (Ev == gUefiExt.ConInEventHandle) {
        Ret = (M->Bios.KeyCount > 0u) ? EFI_SUCCESS : EFI_NOT_READY;
        break;
      }
      CSM_U32 Slot = (CSM_U32)(Ev & 0xFFFFu);
      if ((Ev & ~0xFFFFULL) == 0x45560000ULL && Slot < CSM_UEFI_MAX_EVENTS && M->Uefi.Events[Slot].Used) {
        CSM_U64 NowNs = M->Host.GetTicksNs ? M->Host.GetTicksNs(M->Host.Ctx) : 0ULL;
        if (M->Uefi.Events[Slot].TimerDeadlineNs != 0ULL &&
            NowNs >= M->Uefi.Events[Slot].TimerDeadlineNs) {
          M->Uefi.Events[Slot].Signaled = CSM_TRUE;
          if (M->Uefi.Events[Slot].TimerPeriodNs != 0ULL) {
            M->Uefi.Events[Slot].TimerDeadlineNs = NowNs + M->Uefi.Events[Slot].TimerPeriodNs;
          } else {
            M->Uefi.Events[Slot].TimerDeadlineNs = 0ULL;
          }
        }
        if (M->Uefi.Events[Slot].Signaled) {
          M->Uefi.Events[Slot].Signaled = CSM_FALSE;
          Ret = EFI_SUCCESS;
        } else {
          Ret = EFI_NOT_READY;
        }
      } else {
        Ret = EFI_INVALID_PARAMETER;
      }
      break;
    }

    case UEFI_SVC_BS_INSTALL_PROTO:
    {
      CSM_U64 HandlePtr = UefiArg(M, 0);
      CSM_U64 GuidPtr   = UefiArg(M, 1);
      CSM_U64 Iface     = UefiArg(M, 3);
      if (!HandlePtr || !GuidPtr) { Ret = EFI_INVALID_PARAMETER; break; }
      CSM_GUID G;
      UefiReadGuid(M, GuidPtr, &G);
      CSM_U64 H = UefiReadPtr(M, HandlePtr);
      if (H == 0ULL) {
        H = UefiNewHandle();
        UefiWritePtr(M, HandlePtr, H);
      }
      Ret = UefiBindProtocol(H, &G, Iface) ? EFI_SUCCESS : EFI_OUT_OF_RESOURCES;
      break;
    }

    case UEFI_SVC_BS_REINSTALL_PROTO:
    {
      CSM_U64 H       = UefiArg(M, 0);
      CSM_U64 GuidPtr = UefiArg(M, 1);
      CSM_U64 NewIf   = UefiArg(M, 3);
      CSM_GUID G;
      if (!GuidPtr || !UefiReadGuid(M, GuidPtr, &G)) { Ret = EFI_INVALID_PARAMETER; break; }
      Ret = UefiBindProtocol(H, &G, NewIf) ? EFI_SUCCESS : EFI_NOT_FOUND;
      break;
    }

    case UEFI_SVC_BS_UNINSTALL_PROTO:
    {
      CSM_U64 H       = UefiArg(M, 0);
      CSM_U64 GuidPtr = UefiArg(M, 1);
      CSM_GUID G;
      if (!GuidPtr || !UefiReadGuid(M, GuidPtr, &G)) { Ret = EFI_INVALID_PARAMETER; break; }
      for (CSM_U32 i = 0; i < CSM_UEFI_MAX_PROTOS; i++) {
        if (gUefiExt.Protos[i].Used && gUefiExt.Protos[i].Handle == H &&
            UefiGuidEqual(&gUefiExt.Protos[i].Guid, &G)) {
          gUefiExt.Protos[i].Used = CSM_FALSE;
          break;
        }
      }
      Ret = EFI_SUCCESS;
      break;
    }

    case UEFI_SVC_BS_HANDLE_PROTO:
    case UEFI_SVC_BS_OPEN_PROTO:
    {
      CSM_U64 Handle   = UefiArg(M, 0);
      CSM_U64 GuidPtr  = UefiArg(M, 1);
      CSM_U64 IfacePtr = UefiArg(M, 2);
      if (!GuidPtr) { Ret = EFI_INVALID_PARAMETER; break; }
      CSM_GUID G;
      UefiReadGuid(M, GuidPtr, &G);
      CSM_U64 Iface = 0;
      if (UefiFindProtocol(Handle, &G, &Iface)) {
        if (IfacePtr) UefiWritePtr(M, IfacePtr, Iface);
        Ret = EFI_SUCCESS;
      } else {
        if (IfacePtr) UefiWritePtr(M, IfacePtr, 0ULL);
        Ret = EFI_UNSUPPORTED;
      }
      break;
    }

    case UEFI_SVC_BS_CLOSE_PROTO:
    case UEFI_SVC_BS_REG_PROTO_NOTIFY:
    case UEFI_SVC_BS_CONNECT_CTRL:
    case UEFI_SVC_BS_DISCONNECT_CTRL:
    case UEFI_SVC_BS_SET_WATCHDOG:
    case UEFI_SVC_BS_UNLOAD_IMAGE:
      Ret = EFI_SUCCESS;
      break;

    case UEFI_SVC_BS_LOCATE_HANDLE:
    {
      CSM_U32 SearchType = (CSM_U32)UefiArg(M, 0);
      CSM_U64 GuidPtr    = UefiArg(M, 1);
      CSM_U64 BufSzPtr   = UefiArg(M, 3);
      CSM_U64 BufPtr     = UefiArg(M, 4);
      if (!BufSzPtr) { Ret = EFI_INVALID_PARAMETER; break; }

      CSM_GUID G;
      CSM_BOOL ByProto = (SearchType == 2u && GuidPtr != 0ULL);
      if (ByProto) UefiReadGuid(M, GuidPtr, &G);

      CSM_U64 Matches[CSM_UEFI_MAX_PROTOS];
      CSM_U32 Cnt = 0;
      for (CSM_U32 i = 0; i < CSM_UEFI_MAX_PROTOS; i++) {
        if (!gUefiExt.Protos[i].Used) continue;
        if (ByProto && !UefiGuidEqual(&gUefiExt.Protos[i].Guid, &G)) continue;
        CSM_BOOL Dup = CSM_FALSE;
        for (CSM_U32 k = 0; k < Cnt; k++) {
          if (Matches[k] == gUefiExt.Protos[i].Handle) { Dup = CSM_TRUE; break; }
        }
        if (!Dup) Matches[Cnt++] = gUefiExt.Protos[i].Handle;
      }

      if (Cnt == 0u) {
        UefiWritePtr(M, BufSzPtr, 0ULL);
        Ret = EFI_NOT_FOUND;
        break;
      }
      CSM_U64 Need = (CSM_U64)Cnt * P;
      CSM_U64 Have = UefiReadPtr(M, BufSzPtr);
      UefiWritePtr(M, BufSzPtr, Need);
      if (Have < Need || !BufPtr) {
        Ret = EFI_BUFFER_TOO_SMALL;
        break;
      }
      for (CSM_U32 k = 0; k < Cnt; k++) {
        UefiWritePtr(M, BufPtr + (CSM_U64)k * P, Matches[k]);
      }
      Ret = EFI_SUCCESS;
      break;
    }

    case UEFI_SVC_BS_LOCATE_HANDLE_BUF:
    {
      CSM_U32 SearchType = (CSM_U32)UefiArg(M, 0);
      CSM_U64 GuidPtr    = UefiArg(M, 1);
      CSM_U64 NoHandPtr  = UefiArg(M, 3);
      CSM_U64 BufOutPtr  = UefiArg(M, 4);
      if (!NoHandPtr || !BufOutPtr) { Ret = EFI_INVALID_PARAMETER; break; }

      CSM_GUID G;
      CSM_BOOL ByProto = (SearchType == 2u && GuidPtr != 0ULL);
      if (ByProto) UefiReadGuid(M, GuidPtr, &G);

      CSM_U64 Matches[CSM_UEFI_MAX_PROTOS];
      CSM_U32 Cnt = 0;
      for (CSM_U32 i = 0; i < CSM_UEFI_MAX_PROTOS; i++) {
        if (!gUefiExt.Protos[i].Used) continue;
        if (ByProto && !UefiGuidEqual(&gUefiExt.Protos[i].Guid, &G)) continue;
        CSM_BOOL Dup = CSM_FALSE;
        for (CSM_U32 k = 0; k < Cnt; k++) {
          if (Matches[k] == gUefiExt.Protos[i].Handle) { Dup = CSM_TRUE; break; }
        }
        if (!Dup) Matches[Cnt++] = gUefiExt.Protos[i].Handle;
      }
      if (Cnt == 0u) {
        UefiWritePtr(M, NoHandPtr, 0ULL);
        UefiWritePtr(M, BufOutPtr, 0ULL);
        Ret = EFI_NOT_FOUND;
        break;
      }
      CSM_U64 PoolBuf = 0;
      if (!UefiAllocPoolInternal(M, CSM_EFI_BS_DATA, (CSM_U64)Cnt * P, &PoolBuf)) {
        Ret = EFI_OUT_OF_RESOURCES;
        break;
      }
      for (CSM_U32 k = 0; k < Cnt; k++) {
        UefiWritePtr(M, PoolBuf + (CSM_U64)k * P, Matches[k]);
      }
      UefiWritePtr(M, NoHandPtr, Cnt);
      UefiWritePtr(M, BufOutPtr, PoolBuf);
      Ret = EFI_SUCCESS;
      break;
    }

    case UEFI_SVC_BS_LOCATE_PROTO:
    {
      CSM_U64 GuidPtr  = UefiArg(M, 0);
      CSM_U64 IfacePtr = UefiArg(M, 2);
      if (!GuidPtr || !IfacePtr) { Ret = EFI_INVALID_PARAMETER; break; }
      CSM_GUID G;
      UefiReadGuid(M, GuidPtr, &G);
      CSM_BOOL Found = CSM_FALSE;
      for (CSM_U32 i = 0; i < CSM_UEFI_MAX_PROTOS; i++) {
        if (gUefiExt.Protos[i].Used && UefiGuidEqual(&gUefiExt.Protos[i].Guid, &G)) {
          UefiWritePtr(M, IfacePtr, gUefiExt.Protos[i].Interface);
          Found = CSM_TRUE;
          break;
        }
      }
      if (!Found) {
        UefiWritePtr(M, IfacePtr, 0ULL);
        Ret = EFI_NOT_FOUND;
      } else {
        Ret = EFI_SUCCESS;
      }
      break;
    }

    case UEFI_SVC_BS_LOCATE_DEV_PATH:
    {
      // LocateDevicePath(Protocol, &DevicePath, &Device) — UEFI 2.10 spec exact prefix match
      CSM_U64 GuidPtr = UefiArg(M, 0);
      CSM_U64 DpPtr   = UefiArg(M, 1);
      CSM_U64 DevPtr  = UefiArg(M, 2);
      if (!GuidPtr || !DpPtr || !DevPtr) { Ret = EFI_INVALID_PARAMETER; break; }
      CSM_U64 InDp = UefiReadPtr(M, DpPtr);
      if (!InDp) { Ret = EFI_INVALID_PARAMETER; break; }

      CSM_GUID G;
      UefiReadGuid(M, GuidPtr, &G);

      // Compute byte length of a UEFI device path excluding the 4-byte End-of-Path node (0x7F/0xFF)
      CSM_U64 BestHandle = 0ULL;
      CSM_S32 BestLen    = -1;

      for (CSM_U32 i = 0; i < CSM_UEFI_MAX_PROTOS; i++) {
        if (!gUefiExt.Protos[i].Used || !UefiGuidEqual(&gUefiExt.Protos[i].Guid, &G)) {
          continue;
        }
        CSM_U64 H = gUefiExt.Protos[i].Handle;
        CSM_U64 HDp = 0ULL;
        if (!UefiFindProtocol(H, &gGuidDevicePath, &HDp) || HDp == 0ULL) {
          continue;
        }
        // Walk handle's device path nodes and compare byte-for-byte against InDp prefix
        CSM_U32 Off = 0u;
        CSM_BOOL Match = CSM_TRUE;
        while (Off < 1024u) {
          CSM_U8 HdrH[4], HdrI[4];
          if (!UefiReadMem(M, HDp + Off, 4u, HdrH)) { Match = CSM_FALSE; break; }
          CSM_U16 LenH = (CSM_U16)(HdrH[2] | ((CSM_U16)HdrH[3] << 8));
          if (HdrH[0] == 0x7Fu && HdrH[1] == 0xFFu) {
            break;  // End of handle's device path -> full prefix match!
          }
          if (LenH < 4u || Off + LenH > 1024u) { Match = CSM_FALSE; break; }
          if (!UefiReadMem(M, InDp + Off, 4u, HdrI)) { Match = CSM_FALSE; break; }
          CSM_U16 LenI = (CSM_U16)(HdrI[2] | ((CSM_U16)HdrI[3] << 8));
          if (HdrI[0] != HdrH[0] || HdrI[1] != HdrH[1] || LenI != LenH) {
            Match = CSM_FALSE;
            break;
          }
          CSM_U8 BufH[256], BufI[256];
          CSM_U32 CmpLen = (LenH <= 256u) ? LenH : 256u;
          if (!UefiReadMem(M, HDp + Off, CmpLen, BufH) ||
              !UefiReadMem(M, InDp + Off, CmpLen, BufI) ||
              CsmCmpMem(BufH, BufI, CmpLen) != 0) {
            Match = CSM_FALSE;
            break;
          }
          Off += LenH;
        }
        if (Match && (CSM_S32)Off > BestLen) {
          BestLen    = (CSM_S32)Off;
          BestHandle = H;
        }
      }

      if (BestHandle != 0ULL) {
        UefiWritePtr(M, DevPtr, BestHandle);
        UefiWritePtr(M, DpPtr, InDp + (CSM_U64)BestLen);
        Ret = EFI_SUCCESS;
      } else {
        // Fallback: if FsHandle supports Protocol, return it without advancing
        CSM_U64 Dummy = 0;
        if (UefiFindProtocol(M->Uefi.FsHandleGpa, &G, &Dummy)) {
          UefiWritePtr(M, DevPtr, M->Uefi.FsHandleGpa);
          Ret = EFI_SUCCESS;
        } else {
          Ret = EFI_NOT_FOUND;
        }
      }
      break;
    }

    case UEFI_SVC_BS_PROTOS_PER_HANDLE:
    {
      CSM_U64 H        = UefiArg(M, 0);
      CSM_U64 BufOut   = UefiArg(M, 1);
      CSM_U64 CountOut = UefiArg(M, 2);
      if (!BufOut || !CountOut) { Ret = EFI_INVALID_PARAMETER; break; }
      CSM_U32 Cnt = 0;
      for (CSM_U32 i = 0; i < CSM_UEFI_MAX_PROTOS; i++) {
        if (gUefiExt.Protos[i].Used && gUefiExt.Protos[i].Handle == H) Cnt++;
      }
      CSM_U64 Pool = 0;
      if (Cnt > 0u && !UefiAllocPoolInternal(M, CSM_EFI_BS_DATA, (CSM_U64)Cnt * (P + 16u), &Pool)) {
        Ret = EFI_OUT_OF_RESOURCES;
        break;
      }
      CSM_U32 k = 0;
      for (CSM_U32 i = 0; i < CSM_UEFI_MAX_PROTOS; i++) {
        if (gUefiExt.Protos[i].Used && gUefiExt.Protos[i].Handle == H) {
          CSM_U64 GAddr = Pool + (CSM_U64)Cnt * P + (CSM_U64)k * 16u;
          UefiWriteGuid(M, GAddr, &gUefiExt.Protos[i].Guid);
          UefiWritePtr(M, Pool + (CSM_U64)k * P, GAddr);
          k++;
        }
      }
      UefiWritePtr(M, BufOut, Pool);
      UefiWritePtr(M, CountOut, Cnt);
      Ret = EFI_SUCCESS;
      break;
    }

    case UEFI_SVC_BS_INSTALL_CFG_TBL:
    {
      CSM_U64 GuidPtr = UefiArg(M, 0);
      CSM_U64 Table   = UefiArg(M, 1);
      if (!GuidPtr || gUefiExt.ConfigTableCount >= 16u) { Ret = EFI_OUT_OF_RESOURCES; break; }
      CSM_GUID G;
      UefiReadGuid(M, GuidPtr, &G);
      CSM_U32 EntSz = 16u + P;
      CSM_U64 E = gUefiExt.ConfigTableGpa + (CSM_U64)gUefiExt.ConfigTableCount * EntSz;
      UefiWriteGuid(M, E, &G);
      UefiWritePtr(M, E + 16u, Table);
      gUefiExt.ConfigTableCount++;
      if (M->Uefi.Is64Bit) {
        CsmPhysWrite64(M, M->Uefi.SystemTableGpa + 104u, (CSM_U64)gUefiExt.ConfigTableCount);
        UefiWriteTableCrc(M, M->Uefi.SystemTableGpa, 120u);
      } else {
        CsmPhysWrite32(M, M->Uefi.SystemTableGpa + 64u, gUefiExt.ConfigTableCount);
        UefiWriteTableCrc(M, M->Uefi.SystemTableGpa, 72u);
      }
      Ret = EFI_SUCCESS;
      break;
    }

    case UEFI_SVC_BS_LOAD_IMAGE:
    {
      // LoadImage(BootPolicy, ParentHandle, DevicePath, SourceBuffer, SourceSize, &ImageHandle)
      CSM_U64 Parent   = UefiArg(M, 1);
      CSM_U64 DevPath  = UefiArg(M, 2);
      CSM_U64 SrcBuf   = UefiArg(M, 3);
      CSM_U64 SrcSize  = UefiArg(M, 4);
      CSM_U64 OutHand  = UefiArg(M, 5);
      if (!OutHand) { Ret = EFI_INVALID_PARAMETER; break; }

      CSM_S32 Slot = -1;
      for (CSM_U32 i = 0; i < CSM_UEFI_MAX_IMAGES; i++) {
        if (!gUefiExt.Images[i].Used) { Slot = (CSM_S32)i; break; }
      }
      if (Slot < 0) { Ret = EFI_OUT_OF_RESOURCES; break; }

      char Path[256];
      CsmZeroMem(Path, sizeof(Path));
      UefiExtractFilePathFromDp(M, DevPath, Path, sizeof(Path));

      CSM_U64 Base = 0, Size = 0, Entry = 0;
      CSM_BOOL Ok = CSM_FALSE;
      if (SrcBuf != 0ULL && SrcSize > 0ULL && SrcSize <= 32ULL * 1024ULL * 1024ULL) {
        CSM_U64 StgPages = (SrcSize + 4095ULL) / 4096ULL;
        CSM_U64 Stg = M->FwReserveBase - 1ULL;
        if (UefiAllocPagesInternal(M, 1u, CSM_EFI_BS_DATA, StgPages, &Stg)) {
          if (UefiReadMem(M, SrcBuf, (CSM_U32)SrcSize, M->Ram + Stg)) {
            Ok = UefiLoadPeFromBuffer(M, M->Ram + Stg, (CSM_U32)SrcSize, M->Uefi.Is64Bit, &Base, &Size, &Entry);
          }
          UefiFreePagesInternal(M, Stg, StgPages);
        }
      } else if (Path[0] != '\0') {
        Ok = UefiLoadPeFromVfs(M, Path, M->Uefi.Is64Bit, &Base, &Size, &Entry);
      }

      if (!Ok) { Ret = EFI_LOAD_ERROR; break; }

      CSM_U64 H = UefiNewHandle();
      CSM_U64 LiGpa = UefiCreateLoadedImageProto(M, Parent, M->Uefi.FsHandleGpa,
                                                 Path[0] ? Path : "\\image.efi", Base, Size);
      UefiBindProtocol(H, &gGuidLoadedImage, LiGpa);
      UefiBindProtocol(H, &gGuidLoadedImgDp, DevPath ? DevPath : M->Uefi.DevicePathGpa);

      gUefiExt.Images[Slot].Used         = CSM_TRUE;
      gUefiExt.Images[Slot].Handle       = H;
      gUefiExt.Images[Slot].LoadedImgGpa = LiGpa;
      gUefiExt.Images[Slot].ImageBase    = Base;
      gUefiExt.Images[Slot].ImageSize    = Size;
      gUefiExt.Images[Slot].EntryPoint   = Entry;
      gUefiExt.Images[Slot].ParentHandle = Parent;

      UefiWritePtr(M, OutHand, H);
      CsmLogMsg(M, "[UEFI] LoadImage %s -> handle=0x%llx base=0x%llx entry=0x%llx\n",
                Path[0] ? Path : "<mem>", (unsigned long long)H,
                (unsigned long long)Base, (unsigned long long)Entry);
      Ret = EFI_SUCCESS;
      break;
    }

    case UEFI_SVC_BS_START_IMAGE:
    {
      CSM_U64 ImgH    = UefiArg(M, 0);
      CSM_U64 ExSzPtr = UefiArg(M, 1);
      CSM_U64 ExDtPtr = UefiArg(M, 2);

      CSM_S32 Slot = -1;
      for (CSM_U32 i = 0; i < CSM_UEFI_MAX_IMAGES; i++) {
        if (gUefiExt.Images[i].Used && gUefiExt.Images[i].Handle == ImgH) {
          Slot = (CSM_S32)i;
          break;
        }
      }
      if (Slot < 0 || gUefiExt.StartDepth >= CSM_UEFI_MAX_IMG_DEPTH) {
        Ret = EFI_INVALID_PARAMETER;
        break;
      }

      // Save caller context; redirect trampoline's RET straight into child EntryPoint!
      CSM_CPU_STATE    *Cpu = CsmCurCpu(M);
      UEFI_START_FRAME *F   = &gUefiExt.StartStack[gUefiExt.StartDepth++];
      F->CallerRsp       = Cpu->Regs[X86_RSP];
      F->CallerRetRip    = UefiReadPtr(M, Cpu->Regs[X86_RSP]);
      F->SavedRegs[0]    = Cpu->Regs[X86_RBX];
      F->SavedRegs[1]    = Cpu->Regs[X86_RBP];
      F->SavedRegs[2]    = Cpu->Regs[X86_RSI];
      F->SavedRegs[3]    = Cpu->Regs[X86_RDI];
      F->SavedRegs[4]    = Cpu->Regs[X86_R12];
      F->SavedRegs[5]    = Cpu->Regs[X86_R13];
      F->SavedRegs[6]    = Cpu->Regs[X86_R14];
      F->SavedRegs[7]    = Cpu->Regs[X86_R15];
      F->ExitDataSizePtr = ExSzPtr;
      F->ExitDataPtr     = ExDtPtr;
      F->ImageHandle     = ImgH;

      CSM_U64 DoneTramp = UefiTrampolineGpa(M, UEFI_SVC_START_IMAGE_DONE);
      if (M->Uefi.Is64Bit) {
        // Align child stack so AFTER trampoline's RET pops EntryPoint, RSP % 16 == 8 and [RSP] == DoneTramp
        CSM_U64 ChildRsp = (F->CallerRsp - 0x40ULL) & ~0xFULL;
        ChildRsp -= 8ULL;  // [ChildRsp] = DoneTramp
        UefiWrite64(M, ChildRsp, DoneTramp);
        ChildRsp -= 8ULL;  // [ChildRsp] = EntryPoint (popped by trampoline RET)
        UefiWrite64(M, ChildRsp, gUefiExt.Images[Slot].EntryPoint);
        Cpu->Regs[X86_RSP] = ChildRsp;
        Cpu->Regs[X86_RCX] = ImgH;
        Cpu->Regs[X86_RDX] = M->Uefi.SystemTableGpa;
      } else {
        CSM_U64 ChildEsp = ((F->CallerRsp & 0xFFFFFFFFULL) - 0x40ULL) & ~0xFULL;
        UefiWrite32(M, ChildEsp + 0u,  (CSM_U32)gUefiExt.Images[Slot].EntryPoint);
        UefiWrite32(M, ChildEsp + 4u,  (CSM_U32)DoneTramp);
        UefiWrite32(M, ChildEsp + 8u,  (CSM_U32)ImgH);
        UefiWrite32(M, ChildEsp + 12u, (CSM_U32)M->Uefi.SystemTableGpa);
        Cpu->Regs[X86_RSP] = ChildEsp;
      }
      return;
    }

    case UEFI_SVC_START_IMAGE_DONE:
    case UEFI_SVC_BS_EXIT:
    {
      CSM_CPU_STATE *Cpu = CsmCurCpu(M);
      CSM_U64 ExitStatus = 0;
      CSM_U64 ExitSz     = 0;
      CSM_U64 ExitData   = 0;
      if (ServiceId == UEFI_SVC_START_IMAGE_DONE) {
        // Trampoline pushed child's RAX/EAX onto [RSP] before OUT 0xEA
        ExitStatus = UefiReadPtr(M, Cpu->Regs[X86_RSP]);
      } else {
        ExitStatus = UefiArg(M, 1);
        ExitSz     = UefiArg(M, 2);
        ExitData   = UefiArg(M, 3);
      }

      if (gUefiExt.StartDepth == 0u) {
        // Root UEFI boot image returned / called Exit
        CsmLogMsg(M, "[UEFI] Root image exited with status=0x%llx\n", (unsigned long long)ExitStatus);
        M->Running    = CSM_FALSE;
        M->ExitReason = CSM_EXIT_SHUTDOWN;
        Ret = ExitStatus;
        break;
      }

      // Restore StartImage caller frame so trampoline's RET returns cleanly to StartImage caller
      UEFI_START_FRAME *F = &gUefiExt.StartStack[--gUefiExt.StartDepth];
      if (F->ExitDataSizePtr) UefiWritePtr(M, F->ExitDataSizePtr, ExitSz);
      if (F->ExitDataPtr)     UefiWritePtr(M, F->ExitDataPtr, ExitData);

      Cpu->Regs[X86_RBX] = F->SavedRegs[0];
      Cpu->Regs[X86_RBP] = F->SavedRegs[1];
      Cpu->Regs[X86_RSI] = F->SavedRegs[2];
      Cpu->Regs[X86_RDI] = F->SavedRegs[3];
      Cpu->Regs[X86_R12] = F->SavedRegs[4];
      Cpu->Regs[X86_R13] = F->SavedRegs[5];
      Cpu->Regs[X86_R14] = F->SavedRegs[6];
      Cpu->Regs[X86_R15] = F->SavedRegs[7];
      Cpu->Regs[X86_RSP] = F->CallerRsp;
      UefiWritePtr(M, F->CallerRsp, F->CallerRetRip);
      Ret = ExitStatus;
      break;
    }

    case UEFI_SVC_BS_EXIT_BOOT_SVCS:
    {
      CSM_U64 Key = UefiArg(M, 1);
      if (Key != M->Uefi.MapKey) {
        Ret = EFI_INVALID_PARAMETER;
        break;
      }
      M->Uefi.BootServicesExited = CSM_TRUE;
      CsmLogMsg(M, "[UEFI] ExitBootServices succeeded (MapKey=%llu)\n",
                (unsigned long long)Key);
      Ret = EFI_SUCCESS;
      break;
    }

    case UEFI_SVC_BS_GET_MONOTONIC:
    {
      CSM_U64 OutPtr = UefiArg(M, 0);
      if (!OutPtr) { Ret = EFI_INVALID_PARAMETER; break; }
      UefiWrite64(M, OutPtr, ++gUefiExt.MonotonicCount);
      Ret = EFI_SUCCESS;
      break;
    }

    case UEFI_SVC_BS_STALL:
    {
      CSM_U64 Micros = UefiArg(M, 0);
      if (Micros > 0ULL && Micros <= 5000000ULL && M->Host.GetTicksNs) {
        CSM_U64 EndNs = M->Host.GetTicksNs(M->Host.Ctx) + Micros * 1000ULL;
        while (M->Host.GetTicksNs(M->Host.Ctx) < EndNs) {
          if (M->Host.PollInput) {
            CSM_INPUT_EVENT Evs[8];
            CSM_U32 n = M->Host.PollInput(M->Host.Ctx, Evs, 8u);
            for (CSM_U32 k = 0; k < n; k++) {
              if (Evs[k].Kind == CSM_INPUT_EXIT_REQUEST) {
                M->Running = CSM_FALSE;
                M->ExitReason = CSM_EXIT_USER_ESC;
                break;
              }
              CsmDevicesProcessInput(M, &Evs[k]);
              if (Evs[k].Kind == CSM_INPUT_KEY_DOWN && Evs[k].Param2 != 0 && M->Bios.KeyCount < 64u) {
                CSM_U16 Kw = (CSM_U16)(((Evs[k].Param1 & 0xFFu) << 8) | (Evs[k].Param2 & 0xFFu));
                M->Bios.KeyQueue[M->Bios.KeyTail] = Kw;
                M->Bios.KeyTail = (M->Bios.KeyTail + 1u) & 63u;
                M->Bios.KeyCount++;
              }
            }
            if (!M->Running) break;
          }
        }
      }
      Ret = EFI_SUCCESS;
      break;
    }

    case UEFI_SVC_BS_OPEN_PROTO_INFO:
    {
      CSM_U64 CntPtr = UefiArg(M, 3);
      CSM_U64 BufPtr = UefiArg(M, 2);
      if (CntPtr) UefiWritePtr(M, CntPtr, 0ULL);
      if (BufPtr) UefiWritePtr(M, BufPtr, 0ULL);
      Ret = EFI_SUCCESS;
      break;
    }

    case UEFI_SVC_BS_INSTALL_MULTI:
    case UEFI_SVC_BS_UNINSTALL_MULTI:
    {
      // Variadic: (HandlePtr, Guid1, Iface1, ..., NULL)
      CSM_U64 HandlePtr = UefiArg(M, 0);
      if (!HandlePtr) { Ret = EFI_INVALID_PARAMETER; break; }
      CSM_U64 H = UefiReadPtr(M, HandlePtr);
      if (H == 0ULL && ServiceId == UEFI_SVC_BS_INSTALL_MULTI) {
        H = UefiNewHandle();
        UefiWritePtr(M, HandlePtr, H);
      }
      for (CSM_U32 idx = 1u; idx < 16u; idx += 2u) {
        CSM_U64 GuidPtr = UefiArg(M, idx);
        if (GuidPtr == 0ULL) break;
        CSM_U64 Iface = UefiArg(M, idx + 1u);
        CSM_GUID G;
        UefiReadGuid(M, GuidPtr, &G);
        if (ServiceId == UEFI_SVC_BS_INSTALL_MULTI) {
          UefiBindProtocol(H, &G, Iface);
        } else {
          for (CSM_U32 i = 0; i < CSM_UEFI_MAX_PROTOS; i++) {
            if (gUefiExt.Protos[i].Used && gUefiExt.Protos[i].Handle == H &&
                UefiGuidEqual(&gUefiExt.Protos[i].Guid, &G)) {
              gUefiExt.Protos[i].Used = CSM_FALSE;
            }
          }
        }
      }
      Ret = EFI_SUCCESS;
      break;
    }

    case UEFI_SVC_BS_CALC_CRC32:
    {
      CSM_U64 DataPtr = UefiArg(M, 0);
      CSM_U64 DataLen = UefiArg(M, 1);
      CSM_U64 CrcPtr  = UefiArg(M, 2);
      if (!DataPtr || !CrcPtr) { Ret = EFI_INVALID_PARAMETER; break; }
      CSM_U32 Crc = 0xFFFFFFFFu;
      CSM_U8 Tmp[1024];
      CSM_U64 Done = 0;
      while (Done < DataLen) {
        CSM_U32 Chunk = (CSM_U32)CSM_MIN(DataLen - Done, (CSM_U64)sizeof(Tmp));
        if (!UefiReadMem(M, DataPtr + Done, Chunk, Tmp)) {
          Ret = EFI_INVALID_PARAMETER;
          break;
        }
        for (CSM_U32 i = 0; i < Chunk; i++) {
          Crc ^= (CSM_U32)Tmp[i];
          for (CSM_U32 b = 0; b < 8u; b++) {
            Crc = (Crc & 1u) ? ((Crc >> 1) ^ 0xEDB88320u) : (Crc >> 1);
          }
        }
        Done += Chunk;
      }
      if (Ret == EFI_SUCCESS) {
        UefiWrite32(M, CrcPtr, ~Crc);
      }
      break;
    }

    case UEFI_SVC_BS_COPY_MEM:
    {
      CSM_U64 Dst = UefiArg(M, 0);
      CSM_U64 Src = UefiArg(M, 1);
      CSM_U64 Len = UefiArg(M, 2);
      CSM_U8  Tmp[4096];
      if (Dst < Src || Dst >= Src + Len) {
        CSM_U64 Done = 0;
        while (Done < Len) {
          CSM_U32 Chunk = (CSM_U32)CSM_MIN(Len - Done, (CSM_U64)sizeof(Tmp));
          UefiReadMem(M, Src + Done, Chunk, Tmp);
          UefiWriteMem(M, Dst + Done, Chunk, Tmp);
          Done += Chunk;
        }
      } else if (Dst > Src) {
        CSM_U64 Rem = Len;
        while (Rem > 0u) {
          CSM_U32 Chunk = (CSM_U32)CSM_MIN(Rem, (CSM_U64)sizeof(Tmp));
          Rem -= Chunk;
          UefiReadMem(M, Src + Rem, Chunk, Tmp);
          UefiWriteMem(M, Dst + Rem, Chunk, Tmp);
        }
      }
      Ret = EFI_SUCCESS;
      break;
    }

    case UEFI_SVC_BS_SET_MEM:
    {
      CSM_U64 Buf = UefiArg(M, 0);
      CSM_U64 Len = UefiArg(M, 1);
      CSM_U8  Val = (CSM_U8)(UefiArg(M, 2) & 0xFFu);
      CSM_U8  Tmp[4096];
      CsmSetMem(Tmp, Val, sizeof(Tmp));
      CSM_U64 Done = 0;
      while (Done < Len) {
        CSM_U32 Chunk = (CSM_U32)CSM_MIN(Len - Done, (CSM_U64)sizeof(Tmp));
        UefiWriteMem(M, Buf + Done, Chunk, Tmp);
        Done += Chunk;
      }
      Ret = EFI_SUCCESS;
      break;
    }

    // -----------------------------------------------------------------------
    // Runtime Services
    // -----------------------------------------------------------------------
    case UEFI_SVC_RT_GET_TIME:
    {
      CSM_U64 TimePtr = UefiArg(M, 0);
      CSM_U64 CapPtr  = UefiArg(M, 1);
      if (!TimePtr) { Ret = EFI_INVALID_PARAMETER; break; }
      CSM_U16 Y = 2026;
      CSM_U8  Mon = 1, Day = 1, H = 0, Min = 0, S = 0;
      if (M->Host.GetWallClock) {
        M->Host.GetWallClock(M->Host.Ctx, &Y, &Mon, &Day, &H, &Min, &S);
      }
      CSM_U8 T[16];
      CsmZeroMem(T, sizeof(T));
      CsmWriteLe16(T + 0, Y);
      T[2] = Mon; T[3] = Day; T[4] = H; T[5] = Min; T[6] = S;
      CsmWriteLe16(T + 12, 0x07FFu);  // Unspecified timezone
      UefiWriteMem(M, TimePtr, 16u, T);
      if (CapPtr) {
        CSM_U8 C[12];
        CsmWriteLe32(C + 0, 1u);        // Resolution = 1 Hz
        CsmWriteLe32(C + 4, 50000000u); // Accuracy
        C[8] = 0u;
        UefiWriteMem(M, CapPtr, 12u, C);
      }
      Ret = EFI_SUCCESS;
      break;
    }

    case UEFI_SVC_RT_SET_TIME:
      Ret = EFI_SUCCESS;
      break;

    case UEFI_SVC_RT_GET_WAKEUP:
    case UEFI_SVC_RT_SET_WAKEUP:
    case UEFI_SVC_RT_UPDATE_CAPSULE:
    case UEFI_SVC_RT_QUERY_CAPSULE:
      Ret = EFI_UNSUPPORTED;
      break;

    case UEFI_SVC_RT_SET_VIRT_MAP:
      CsmLogMsg(M, "[UEFI] SetVirtualAddressMap called\n");
      Ret = EFI_SUCCESS;
      break;

    case UEFI_SVC_RT_CONVERT_PTR:
      Ret = EFI_SUCCESS;
      break;

    case UEFI_SVC_RT_GET_VAR:
    {
      CSM_CPU_STATE *Cpu = CsmCurCpu(M);
      CSM_U64 NamePtr = UefiArg(M, 0);
      CSM_U64 GuidPtr = UefiArg(M, 1);
      CSM_U64 AttrPtr = UefiArg(M, 2);
      CSM_U64 SzPtr   = UefiArg(M, 3);
      CSM_U64 DataPtr = UefiArg(M, 4);
      if (Cpu->ExcPending) break;
      if (!NamePtr || !GuidPtr || !SzPtr) { Ret = EFI_INVALID_PARAMETER; break; }

      char Name[64];
      UefiReadUtf16ToAscii(M, NamePtr, Name, sizeof(Name));
      CSM_GUID G;
      UefiReadGuid(M, GuidPtr, &G);
      if (Cpu->ExcPending) break;

      CSM_S32 Found = -1;
      for (CSM_U32 i = 0; i < CSM_UEFI_MAX_VARS; i++) {
        if (gUefiExt.Vars[i].Used &&
            UefiGuidEqual(&gUefiExt.Vars[i].VendorGuid, &G) &&
            CsmCmpMem(gUefiExt.Vars[i].Name, Name, CsmStrLen(Name) + 1u) == 0) {
          Found = (CSM_S32)i;
          break;
        }
      }
      if (Found < 0) { Ret = EFI_NOT_FOUND; break; }

      CSM_U64 Have = UefiReadPtr(M, SzPtr);
      if (Cpu->ExcPending) break;
      CSM_U64 Need = gUefiExt.Vars[Found].DataSize;
      if (AttrPtr) UefiWrite32(M, AttrPtr, gUefiExt.Vars[Found].Attrs);
      UefiWritePtr(M, SzPtr, Need);
      if (Cpu->ExcPending) break;
      if (Have < Need) { Ret = EFI_BUFFER_TOO_SMALL; break; }
      if (Need > 0u && DataPtr) {
        UefiWriteMem(M, DataPtr, (CSM_U32)Need, gUefiExt.Vars[Found].Data);
      }
      Ret = EFI_SUCCESS;
      break;
    }

    case UEFI_SVC_RT_GET_NEXT_VAR:
    {
      CSM_CPU_STATE *Cpu = CsmCurCpu(M);
      CSM_U64 SzPtr   = UefiArg(M, 0);
      CSM_U64 NamePtr = UefiArg(M, 1);
      CSM_U64 GuidPtr = UefiArg(M, 2);
      if (Cpu->ExcPending) break;
      if (!SzPtr || !NamePtr || !GuidPtr) { Ret = EFI_INVALID_PARAMETER; break; }

      char CurName[64];
      UefiReadUtf16ToAscii(M, NamePtr, CurName, sizeof(CurName));
      CSM_GUID CurG;
      UefiReadGuid(M, GuidPtr, &CurG);
      if (Cpu->ExcPending) break;

      CSM_S32 Next = -1;
      if (CurName[0] == '\0') {
        for (CSM_U32 i = 0; i < CSM_UEFI_MAX_VARS; i++) {
          if (gUefiExt.Vars[i].Used) { Next = (CSM_S32)i; break; }
        }
      } else {
        CSM_BOOL Saw = CSM_FALSE;
        for (CSM_U32 i = 0; i < CSM_UEFI_MAX_VARS; i++) {
          if (!gUefiExt.Vars[i].Used) continue;
          if (Saw) { Next = (CSM_S32)i; break; }
          if (UefiGuidEqual(&gUefiExt.Vars[i].VendorGuid, &CurG) &&
              CsmCmpMem(gUefiExt.Vars[i].Name, CurName, CsmStrLen(CurName) + 1u) == 0) {
            Saw = CSM_TRUE;
          }
        }
      }
      if (Next < 0) { Ret = EFI_NOT_FOUND; break; }

      CSM_U64 Need = (CsmStrLen(gUefiExt.Vars[Next].Name) + 1u) * 2ULL;
      CSM_U64 Have = UefiReadPtr(M, SzPtr);
      if (Cpu->ExcPending) break;
      UefiWritePtr(M, SzPtr, Need);
      if (Cpu->ExcPending) break;
      if (Have < Need) { Ret = EFI_BUFFER_TOO_SMALL; break; }
      UefiWriteAsciiToUtf16(M, NamePtr, gUefiExt.Vars[Next].Name);
      UefiWriteGuid(M, GuidPtr, &gUefiExt.Vars[Next].VendorGuid);
      Ret = EFI_SUCCESS;
      break;
    }

    case UEFI_SVC_RT_SET_VAR:
    {
      CSM_CPU_STATE *Cpu = CsmCurCpu(M);
      CSM_U64 NamePtr = UefiArg(M, 0);
      CSM_U64 GuidPtr = UefiArg(M, 1);
      CSM_U32 Attrs   = (CSM_U32)UefiArg(M, 2);
      CSM_U64 Sz      = UefiArg(M, 3);
      CSM_U64 DataPtr = UefiArg(M, 4);
      if (Cpu->ExcPending) break;
      if (!NamePtr || !GuidPtr) { Ret = EFI_INVALID_PARAMETER; break; }

      char Name[64];
      UefiReadUtf16ToAscii(M, NamePtr, Name, sizeof(Name));
      CSM_GUID G;
      UefiReadGuid(M, GuidPtr, &G);
      if (Cpu->ExcPending) break;

      CSM_S32 Slot = -1;
      for (CSM_U32 i = 0; i < CSM_UEFI_MAX_VARS; i++) {
        if (gUefiExt.Vars[i].Used &&
            UefiGuidEqual(&gUefiExt.Vars[i].VendorGuid, &G) &&
            CsmCmpMem(gUefiExt.Vars[i].Name, Name, CsmStrLen(Name) + 1u) == 0) {
          Slot = (CSM_S32)i;
          break;
        }
      }
      if (Sz == 0u) {
        if (Slot >= 0) gUefiExt.Vars[Slot].Used = CSM_FALSE;
        Ret = EFI_SUCCESS;
        break;
      }
      if (Sz > sizeof(gUefiExt.Vars[0].Data)) { Ret = EFI_OUT_OF_RESOURCES; break; }
      CSM_U8 TmpData[sizeof(gUefiExt.Vars[0].Data)];
      CsmZeroMem(TmpData, (CSM_SIZE)Sz);
      if (DataPtr && !UefiReadMem(M, DataPtr, (CSM_U32)Sz, TmpData)) {
        break;
      }
      if (Cpu->ExcPending) break;
      if (Slot < 0) {
        for (CSM_U32 i = 0; i < CSM_UEFI_MAX_VARS; i++) {
          if (!gUefiExt.Vars[i].Used) { Slot = (CSM_S32)i; break; }
        }
      }
      if (Slot < 0) { Ret = EFI_OUT_OF_RESOURCES; break; }

      gUefiExt.Vars[Slot].Used       = CSM_TRUE;
      gUefiExt.Vars[Slot].VendorGuid = G;
      gUefiExt.Vars[Slot].Attrs      = Attrs;
      gUefiExt.Vars[Slot].DataSize   = (CSM_U32)Sz;
      CsmStrCopy(gUefiExt.Vars[Slot].Name, sizeof(gUefiExt.Vars[Slot].Name), Name);
      if (DataPtr) CsmCopyMem(gUefiExt.Vars[Slot].Data, TmpData, (CSM_SIZE)Sz);
      Ret = EFI_SUCCESS;
      break;
    }

    case UEFI_SVC_RT_GET_HIGH_MONO:
    {
      CSM_CPU_STATE *Cpu = CsmCurCpu(M);
      CSM_U64 Ptr = UefiArg(M, 0);
      CSM_U64 NextMono = gUefiExt.MonotonicCount + 1ULL;
      if (Ptr) UefiWrite32(M, Ptr, (CSM_U32)(NextMono >> 32));
      if (!Cpu->ExcPending) {
        gUefiExt.MonotonicCount = NextMono;
      }
      Ret = EFI_SUCCESS;
      break;
    }

    case UEFI_SVC_RT_RESET_SYSTEM:
    {
      CSM_U32 ResetType = (CSM_U32)UefiArg(M, 0);
      CsmLogMsg(M, "[UEFI] ResetSystem(type=%u)\n", ResetType);
      M->Running    = CSM_FALSE;
      M->ExitReason = (ResetType == 2u) ? CSM_EXIT_SHUTDOWN : CSM_EXIT_REBOOT;
      Ret = EFI_SUCCESS;
      break;
    }

    case UEFI_SVC_RT_QUERY_VAR_INFO:
    {
      CSM_U64 MaxSto = UefiArg(M, 1);
      CSM_U64 RemSto = UefiArg(M, 2);
      CSM_U64 MaxVar = UefiArg(M, 3);
      if (MaxSto) UefiWrite64(M, MaxSto, 8192ULL);
      if (RemSto) UefiWrite64(M, RemSto, 4096ULL);
      if (MaxVar) UefiWrite64(M, MaxVar, 256ULL);
      Ret = EFI_SUCCESS;
      break;
    }

    // -----------------------------------------------------------------------
    // Graphics Output Protocol (GOP)
    // -----------------------------------------------------------------------
    case UEFI_SVC_GOP_QUERY_MODE:
    {
      CSM_U32 ModeNum = (CSM_U32)UefiArg(M, 1);
      CSM_U64 SzPtr   = UefiArg(M, 2);
      CSM_U64 InfoPtr = UefiArg(M, 3);
      if (ModeNum >= CSM_UEFI_GOP_MODES || !SzPtr || !InfoPtr) {
        Ret = EFI_INVALID_PARAMETER;
        break;
      }
      CSM_U64 Pool = 0;
      if (!UefiAllocPoolInternal(M, CSM_EFI_BS_DATA, 36u, &Pool)) {
        Ret = EFI_OUT_OF_RESOURCES;
        break;
      }
      CsmPhysWrite32(M, Pool + 0u,  0u);
      CsmPhysWrite32(M, Pool + 4u,  gGopModes[ModeNum].Width);
      CsmPhysWrite32(M, Pool + 8u,  gGopModes[ModeNum].Height);
      CsmPhysWrite32(M, Pool + 12u, 1u);  // PixelBlueGreenRedReserved8BitPerColor
      CsmPhysWrite32(M, Pool + 16u, 0u);
      CsmPhysWrite32(M, Pool + 20u, 0u);
      CsmPhysWrite32(M, Pool + 24u, 0u);
      CsmPhysWrite32(M, Pool + 28u, 0u);
      CsmPhysWrite32(M, Pool + 32u, gGopModes[ModeNum].Width);

      UefiWritePtr(M, SzPtr, 36ULL);
      UefiWritePtr(M, InfoPtr, Pool);
      Ret = EFI_SUCCESS;
      break;
    }

    case UEFI_SVC_GOP_SET_MODE:
    {
      CSM_U32 ModeNum = (CSM_U32)UefiArg(M, 1);
      if (ModeNum >= CSM_UEFI_GOP_MODES) { Ret = EFI_UNSUPPORTED; break; }
      gUefiExt.GopCurMode = ModeNum;
      CSM_U32 W = gGopModes[ModeNum].Width;
      CSM_U32 H = gGopModes[ModeNum].Height;
      CsmPhysWrite32(M, M->Uefi.GopModeGpa + 4u, ModeNum);
      CsmPhysWrite32(M, M->Uefi.GopModeInfoGpa + 4u,  W);
      CsmPhysWrite32(M, M->Uefi.GopModeInfoGpa + 8u,  H);
      CsmPhysWrite32(M, M->Uefi.GopModeInfoGpa + 32u, W);
      CsmVgaSetMode(M, W, H, 32u, CSM_TRUE);
      Ret = EFI_SUCCESS;
      break;
    }

    case UEFI_SVC_GOP_BLT:
    {
      // Blt(This, BltBuffer, BltOperation, SrcX, SrcY, DstX, DstY, Width, Height, Delta)
      CSM_U64 BltBuf = UefiArg(M, 1);
      CSM_U32 Op     = (CSM_U32)UefiArg(M, 2);
      CSM_U32 SrcX   = (CSM_U32)UefiArg(M, 3);
      CSM_U32 SrcY   = (CSM_U32)UefiArg(M, 4);
      CSM_U32 DstX   = (CSM_U32)UefiArg(M, 5);
      CSM_U32 DstY   = (CSM_U32)UefiArg(M, 6);
      CSM_U32 Width  = (CSM_U32)UefiArg(M, 7);
      CSM_U32 Height = (CSM_U32)UefiArg(M, 8);
      CSM_U32 Delta  = (CSM_U32)UefiArg(M, 9);

      CSM_U32 FbW = gGopModes[gUefiExt.GopCurMode].Width;
      CSM_U32 FbH = gGopModes[gUefiExt.GopCurMode].Height;
      if (Delta == 0u) Delta = Width * 4u;

      if (Op == 0u) {
        // EfiBltVideoFill
        CSM_U32 Pixel = UefiRead32(M, BltBuf);
        for (CSM_U32 y = 0; y < Height && DstY + y < FbH; y++) {
          CSM_U64 RowOff = ((CSM_U64)(DstY + y) * FbW + DstX) * 4ULL;
          for (CSM_U32 x = 0; x < Width && DstX + x < FbW; x++) {
            CsmWriteLe32(M->Vram + RowOff + (CSM_U64)x * 4ULL, Pixel);
          }
        }
        M->Vga.Dirty = CSM_TRUE;
      } else if (Op == 1u) {
        // EfiBltVideoToBltBuffer
        for (CSM_U32 y = 0; y < Height && SrcY + y < FbH; y++) {
          CSM_U32 CopyW = (SrcX + Width <= FbW) ? Width : (FbW > SrcX ? FbW - SrcX : 0u);
          if (CopyW > 0u) {
            CSM_U64 FbOff  = ((CSM_U64)(SrcY + y) * FbW + SrcX) * 4ULL;
            CSM_U64 BufOff = BltBuf + (CSM_U64)(DstY + y) * Delta + (CSM_U64)DstX * 4ULL;
            UefiWriteMem(M, BufOff, CopyW * 4u, M->Vram + FbOff);
          }
        }
      } else if (Op == 2u) {
        // EfiBltBufferToVideo
        for (CSM_U32 y = 0; y < Height && DstY + y < FbH; y++) {
          CSM_U32 CopyW = (DstX + Width <= FbW) ? Width : (FbW > DstX ? FbW - DstX : 0u);
          if (CopyW > 0u) {
            CSM_U64 FbOff  = ((CSM_U64)(DstY + y) * FbW + DstX) * 4ULL;
            CSM_U64 BufOff = BltBuf + (CSM_U64)(SrcY + y) * Delta + (CSM_U64)SrcX * 4ULL;
            UefiReadMem(M, BufOff, CopyW * 4u, M->Vram + FbOff);
          }
        }
        M->Vga.Dirty = CSM_TRUE;
      } else if (Op == 3u) {
        // EfiBltVideoToVideo
        if (DstY <= SrcY) {
          for (CSM_U32 y = 0; y < Height && SrcY + y < FbH && DstY + y < FbH; y++) {
            CSM_U32 CopyW = CSM_MIN(Width, CSM_MIN(FbW - SrcX, FbW - DstX));
            CsmMoveMem(M->Vram + ((CSM_U64)(DstY + y) * FbW + DstX) * 4ULL,
                       M->Vram + ((CSM_U64)(SrcY + y) * FbW + SrcX) * 4ULL,
                       (CSM_SIZE)CopyW * 4u);
          }
        } else {
          for (CSM_U32 y = Height; y > 0u; y--) {
            CSM_U32 sy = SrcY + y - 1u;
            CSM_U32 dy = DstY + y - 1u;
            if (sy >= FbH || dy >= FbH) continue;
            CSM_U32 CopyW = CSM_MIN(Width, CSM_MIN(FbW - SrcX, FbW - DstX));
            CsmMoveMem(M->Vram + ((CSM_U64)dy * FbW + DstX) * 4ULL,
                       M->Vram + ((CSM_U64)sy * FbW + SrcX) * 4ULL,
                       (CSM_SIZE)CopyW * 4u);
          }
        }
        M->Vga.Dirty = CSM_TRUE;
      } else {
        Ret = EFI_INVALID_PARAMETER;
      }
      break;
    }

    // -----------------------------------------------------------------------
    // BlockIo & DiskIo Protocols (CD-ROM 2048B + Optional HDD 512B)
    // -----------------------------------------------------------------------
    case UEFI_SVC_BLKIO_RESET:
    case UEFI_SVC_BLKIO_FLUSH:
      Ret = EFI_SUCCESS;
      break;

    case UEFI_SVC_BLKIO_READ:
    case UEFI_SVC_BLKIO_WRITE:
    {
      CSM_U64 This   = UefiArg(M, 0);
      CSM_U64 Lba    = M->Uefi.Is64Bit ? UefiArg(M, 2) : UefiArg64Ia32(M, 2);
      CSM_U64 BufSz  = M->Uefi.Is64Bit ? UefiArg(M, 3) : UefiArg(M, 4);
      CSM_U64 BufPtr = M->Uefi.Is64Bit ? UefiArg(M, 4) : UefiArg(M, 5);

      CSM_BOOL IsHdd    = (gUefiExt.HddBlockIoGpa != 0ULL && This == gUefiExt.HddBlockIoGpa);
      CSM_U32  DriveId  = IsHdd ? CSM_DRIVE_HDD : CSM_DRIVE_CDROM;
      CSM_U32  BlkSz    = IsHdd ? 512u : 2048u;
      CSM_U64  DiskSz   = IsHdd ? M->Bios.HddSizeBytes : M->Bios.CdSizeBytes;
      CSM_U64  ByteOff  = Lba * (CSM_U64)BlkSz;

      if (ServiceId == UEFI_SVC_BLKIO_WRITE && !IsHdd) { Ret = EFI_WRITE_PROTECTED; break; }
      if (ByteOff + BufSz > DiskSz) { Ret = EFI_INVALID_PARAMETER; break; }

      CSM_U8 Tmp[8192];
      CSM_U64 Done = 0;
      while (Done < BufSz) {
        CSM_U32 Chunk = (CSM_U32)CSM_MIN(BufSz - Done, (CSM_U64)sizeof(Tmp));
        if (ServiceId == UEFI_SVC_BLKIO_READ) {
          if (!M->Host.ReadDisk || !M->Host.ReadDisk(M->Host.Ctx, DriveId, ByteOff + Done, Chunk, Tmp)) {
            Ret = EFI_DEVICE_ERROR;
            break;
          }
          UefiWriteMem(M, BufPtr + Done, Chunk, Tmp);
        } else {
          UefiReadMem(M, BufPtr + Done, Chunk, Tmp);
          if (!M->Host.WriteDisk || !M->Host.WriteDisk(M->Host.Ctx, DriveId, ByteOff + Done, Chunk, Tmp)) {
            Ret = EFI_DEVICE_ERROR;
            break;
          }
        }
        Done += Chunk;
      }
      break;
    }

    case UEFI_SVC_DISKIO_READ:
    case UEFI_SVC_DISKIO_WRITE:
    {
      CSM_U64 This   = UefiArg(M, 0);
      CSM_U64 Offset = M->Uefi.Is64Bit ? UefiArg(M, 2) : UefiArg64Ia32(M, 2);
      CSM_U64 BufSz  = M->Uefi.Is64Bit ? UefiArg(M, 3) : UefiArg(M, 4);
      CSM_U64 BufPtr = M->Uefi.Is64Bit ? UefiArg(M, 4) : UefiArg(M, 5);

      CSM_BOOL IsHdd  = (gUefiExt.HddDiskIoGpa != 0ULL && This == gUefiExt.HddDiskIoGpa);
      CSM_U32  DriveId = IsHdd ? CSM_DRIVE_HDD : CSM_DRIVE_CDROM;
      CSM_U64  DiskSz  = IsHdd ? M->Bios.HddSizeBytes : M->Bios.CdSizeBytes;

      if (ServiceId == UEFI_SVC_DISKIO_WRITE && !IsHdd) { Ret = EFI_WRITE_PROTECTED; break; }
      if (Offset + BufSz > DiskSz) { Ret = EFI_INVALID_PARAMETER; break; }

      CSM_U8 Tmp[8192];
      CSM_U64 Done = 0;
      while (Done < BufSz) {
        CSM_U32 Chunk = (CSM_U32)CSM_MIN(BufSz - Done, (CSM_U64)sizeof(Tmp));
        if (ServiceId == UEFI_SVC_DISKIO_READ) {
          if (!M->Host.ReadDisk || !M->Host.ReadDisk(M->Host.Ctx, DriveId, Offset + Done, Chunk, Tmp)) {
            Ret = EFI_DEVICE_ERROR;
            break;
          }
          UefiWriteMem(M, BufPtr + Done, Chunk, Tmp);
        } else {
          UefiReadMem(M, BufPtr + Done, Chunk, Tmp);
          if (!M->Host.WriteDisk || !M->Host.WriteDisk(M->Host.Ctx, DriveId, Offset + Done, Chunk, Tmp)) {
            Ret = EFI_DEVICE_ERROR;
            break;
          }
        }
        Done += Chunk;
      }
      break;
    }

    // -----------------------------------------------------------------------
    // SimpleFileSystem & EFI_FILE_PROTOCOL (UDF / ISO-9660 / FAT)
    // -----------------------------------------------------------------------
    case UEFI_SVC_SFS_OPEN_VOLUME:
    {
      CSM_U64 RootPtr = UefiArg(M, 1);
      if (!RootPtr) { Ret = EFI_INVALID_PARAMETER; break; }
      VFS_LOOKUP Lk;
      if (!VfsLookup(M, "\\", &Lk)) { Ret = EFI_DEVICE_ERROR; break; }
      CSM_U64 FileGpa = UefiCreateFileProto(M, &Lk, "");
      if (!FileGpa) { Ret = EFI_OUT_OF_RESOURCES; break; }
      UefiWritePtr(M, RootPtr, FileGpa);
      Ret = EFI_SUCCESS;
      break;
    }

    case UEFI_SVC_FILE_OPEN:
    {
      CSM_U64 This      = UefiArg(M, 0);
      CSM_U64 NewHPtr   = UefiArg(M, 1);
      CSM_U64 NamePtr   = UefiArg(M, 2);
      CSM_S32 BaseSlot  = UefiFindFileSlot(M, This);
      if (BaseSlot < 0 || !NewHPtr || !NamePtr) { Ret = EFI_INVALID_PARAMETER; break; }

      char Rel[256], Full[256];
      UefiReadUtf16ToAscii(M, NamePtr, Rel, sizeof(Rel));
      UefiJoinPath(M->Uefi.Files[BaseSlot].Path, Rel, Full, sizeof(Full));

      VFS_LOOKUP Lk;
      if (!VfsLookup(M, Full, &Lk)) {
        Ret = EFI_NOT_FOUND;
        break;
      }
      CSM_U64 ChildGpa = UefiCreateFileProto(M, &Lk, Full);
      if (!ChildGpa) { Ret = EFI_OUT_OF_RESOURCES; break; }
      UefiWritePtr(M, NewHPtr, ChildGpa);
      Ret = EFI_SUCCESS;
      break;
    }

    case UEFI_SVC_FILE_CLOSE:
    {
      CSM_S32 Slot = UefiFindFileSlot(M, UefiArg(M, 0));
      if (Slot >= 0) M->Uefi.Files[Slot].Used = CSM_FALSE;
      Ret = EFI_SUCCESS;
      break;
    }

    case UEFI_SVC_FILE_DELETE:
    case UEFI_SVC_FILE_WRITE:
    case UEFI_SVC_FILE_SET_INFO:
      Ret = EFI_WRITE_PROTECTED;
      break;

    case UEFI_SVC_FILE_FLUSH:
      Ret = EFI_SUCCESS;
      break;

    case UEFI_SVC_FILE_READ:
    {
      CSM_U64 This   = UefiArg(M, 0);
      CSM_U64 SzPtr  = UefiArg(M, 1);
      CSM_U64 BufPtr = UefiArg(M, 2);
      CSM_S32 Slot   = UefiFindFileSlot(M, This);
      if (Slot < 0 || !SzPtr) { Ret = EFI_INVALID_PARAMETER; break; }

      CSM_U64 ReqSz = UefiReadPtr(M, SzPtr);
      if (M->Uefi.Files[Slot].IsDir) {
        // Directory iteration: return next EFI_FILE_INFO or 0 bytes at end
        char EntName[128];
        CSM_U64 EntSize = 0;
        CSM_BOOL EntDir = CSM_FALSE;
        CSM_BOOL Have   = CSM_FALSE;

        if (M->Uefi.Files[Slot].IsUdf) {
          UDF_DIR_RESULT Ur;
          Have = UdfWalkDir(M, (CSM_U32)M->Uefi.Files[Slot].DataOffset, NULL,
                            M->Uefi.Files[Slot].DirEntryIdx, &Ur);
          if (Have) { CsmStrCopy(EntName, sizeof(EntName), Ur.Name); EntSize = Ur.Size; EntDir = Ur.IsDir; }
        } else if (M->Uefi.Files[Slot].IsFat) {
          FAT_DIR_RESULT Fr;
          Have = FatWalkDir(M, M->Uefi.Files[Slot].FatCluster, NULL,
                            M->Uefi.Files[Slot].DirEntryIdx, &Fr);
          if (Have) { CsmStrCopy(EntName, sizeof(EntName), Fr.Name); EntSize = Fr.Size; EntDir = Fr.IsDir; }
        } else {
          ISO_DIR_RESULT Ir;
          Have = Iso9660WalkDir(M, (CSM_U32)(M->Uefi.Files[Slot].DataOffset / 2048ULL),
                                (CSM_U32)M->Uefi.Files[Slot].FileSize, NULL,
                                M->Uefi.Files[Slot].DirEntryIdx, &Ir);
          if (Have) { CsmStrCopy(EntName, sizeof(EntName), Ir.Name); EntSize = Ir.Size; EntDir = Ir.IsDir; }
        }

        if (!Have) {
          UefiWritePtr(M, SzPtr, 0ULL);
          Ret = EFI_SUCCESS;
          break;
        }
        CSM_U64 OutSz = ReqSz;
        Ret = UefiWriteFileInfo(M, BufPtr, &OutSz, EntName, EntSize, EntDir);
        UefiWritePtr(M, SzPtr, OutSz);
        if (Ret == EFI_SUCCESS) {
          M->Uefi.Files[Slot].DirEntryIdx++;
        }
        break;
      }

      // Regular file read
      VFS_LOOKUP Lk;
      CsmZeroMem(&Lk, sizeof(Lk));
      Lk.Found      = CSM_TRUE;
      Lk.IsUdf      = M->Uefi.Files[Slot].IsUdf;
      Lk.IsFat      = M->Uefi.Files[Slot].IsFat;
      Lk.DataOffset = M->Uefi.Files[Slot].DataOffset;
      Lk.FatCluster = M->Uefi.Files[Slot].FatCluster;
      Lk.FileSize   = M->Uefi.Files[Slot].FileSize;

      CSM_U8 Tmp[8192];
      CSM_U64 Done = 0;
      while (Done < ReqSz && M->Uefi.Files[Slot].Position < Lk.FileSize) {
        CSM_U32 Chunk = (CSM_U32)CSM_MIN(ReqSz - Done, (CSM_U64)sizeof(Tmp));
        CSM_U32 Got = 0;
        if (!VfsReadFile(M, &Lk, M->Uefi.Files[Slot].Position, Chunk, Tmp, &Got)) {
          Ret = EFI_DEVICE_ERROR;
          break;
        }
        if (Got == 0u) break;
        UefiWriteMem(M, BufPtr + Done, Got, Tmp);
        M->Uefi.Files[Slot].Position += Got;
        Done += Got;
      }
      UefiWritePtr(M, SzPtr, Done);
      break;
    }

    case UEFI_SVC_FILE_GET_POS:
    {
      CSM_S32 Slot   = UefiFindFileSlot(M, UefiArg(M, 0));
      CSM_U64 PosPtr = UefiArg(M, 1);
      if (Slot < 0 || !PosPtr) { Ret = EFI_INVALID_PARAMETER; break; }
      UefiWrite64(M, PosPtr, M->Uefi.Files[Slot].Position);
      Ret = EFI_SUCCESS;
      break;
    }

    case UEFI_SVC_FILE_SET_POS:
    {
      CSM_S32 Slot = UefiFindFileSlot(M, UefiArg(M, 0));
      CSM_U64 Pos  = M->Uefi.Is64Bit ? UefiArg(M, 1) : UefiArg64Ia32(M, 1);
      if (Slot < 0) { Ret = EFI_INVALID_PARAMETER; break; }
      if (M->Uefi.Files[Slot].IsDir) {
        if (Pos != 0ULL) { Ret = EFI_UNSUPPORTED; break; }
        M->Uefi.Files[Slot].DirEntryIdx = 0u;
        M->Uefi.Files[Slot].Position    = 0ULL;
      } else {
        M->Uefi.Files[Slot].Position = (Pos == 0xFFFFFFFFFFFFFFFFULL) ? M->Uefi.Files[Slot].FileSize : Pos;
      }
      Ret = EFI_SUCCESS;
      break;
    }

    case UEFI_SVC_FILE_GET_INFO:
    {
      CSM_S32 Slot    = UefiFindFileSlot(M, UefiArg(M, 0));
      CSM_U64 GuidPtr = UefiArg(M, 1);
      CSM_U64 SzPtr   = UefiArg(M, 2);
      CSM_U64 BufPtr  = UefiArg(M, 3);
      if (Slot < 0 || !GuidPtr || !SzPtr) { Ret = EFI_INVALID_PARAMETER; break; }

      CSM_GUID G;
      UefiReadGuid(M, GuidPtr, &G);
      CSM_U64 Have = UefiReadPtr(M, SzPtr);

      if (UefiGuidEqual(&G, &gGuidFileInfo)) {
        // Extract basename from path
        const char *Pth = M->Uefi.Files[Slot].Path;
        const char *Base = Pth;
        for (const char *q = Pth; *q; q++) {
          if (*q == '\\' || *q == '/') Base = q + 1;
        }
        CSM_U64 OutSz = Have;
        Ret = UefiWriteFileInfo(M, BufPtr, &OutSz, Base,
                                M->Uefi.Files[Slot].FileSize, M->Uefi.Files[Slot].IsDir);
        UefiWritePtr(M, SzPtr, OutSz);
      } else if (UefiGuidEqual(&G, &gGuidFsInfo)) {
        const char *VolName = "AURORA_CSM";
        CSM_U64 Need = 36ULL + (CsmStrLen(VolName) + 1u) * 2ULL;
        UefiWritePtr(M, SzPtr, Need);
        if (Have < Need) { Ret = EFI_BUFFER_TOO_SMALL; break; }
        CSM_U8 Info[36];
        CsmZeroMem(Info, sizeof(Info));
        CsmWriteLe64(Info + 0,  Need);
        Info[8] = 1u;  // ReadOnly
        CsmWriteLe64(Info + 16, M->Bios.CdSizeBytes);
        CsmWriteLe64(Info + 24, 0ULL);
        CsmWriteLe32(Info + 32, 2048u);
        UefiWriteMem(M, BufPtr, 36u, Info);
        UefiWriteAsciiToUtf16(M, BufPtr + 36u, VolName);
        Ret = EFI_SUCCESS;
      } else if (UefiGuidEqual(&G, &gGuidFsVolLabel)) {
        const char *VolName = "AURORA_CSM";
        CSM_U64 Need = (CsmStrLen(VolName) + 1u) * 2ULL;
        UefiWritePtr(M, SzPtr, Need);
        if (Have < Need) { Ret = EFI_BUFFER_TOO_SMALL; break; }
        UefiWriteAsciiToUtf16(M, BufPtr, VolName);
        Ret = EFI_SUCCESS;
      } else {
        Ret = EFI_UNSUPPORTED;
      }
      break;
    }

    // -----------------------------------------------------------------------
    // Simple Text Input / Output Protocols
    // -----------------------------------------------------------------------
    case UEFI_SVC_CONIN_RESET:
      M->Bios.KeyHead = M->Bios.KeyTail = M->Bios.KeyCount = 0u;
      Ret = EFI_SUCCESS;
      break;

    case UEFI_SVC_CONIN_READ_KEY:
    {
      CSM_U64 KeyPtr = UefiArg(M, 1);
      if (!KeyPtr) { Ret = EFI_INVALID_PARAMETER; break; }
      CSM_U16 Scan = 0, Char = 0;
      if (!UefiPollKey(M, &Scan, &Char)) {
        Ret = EFI_NOT_READY;
        break;
      }
      UefiWrite16(M, KeyPtr + 0u, Scan);
      UefiWrite16(M, KeyPtr + 2u, Char);
      Ret = EFI_SUCCESS;
      break;
    }

    case UEFI_SVC_CONOUT_RESET:
    case UEFI_SVC_CONOUT_TEST:
    case UEFI_SVC_CONOUT_ENABLE_CURSOR:
      Ret = EFI_SUCCESS;
      break;

    case UEFI_SVC_CONOUT_OUTPUT:
    {
      CSM_U64 StrPtr = UefiArg(M, 1);
      if (!StrPtr) { Ret = EFI_INVALID_PARAMETER; break; }
      for (CSM_U32 i = 0; i < 4096u; i++) {
        CSM_U16 Ch = UefiRead16(M, StrPtr + (CSM_U64)i * 2u);
        if (Ch == 0u) break;
        if (Ch == '\r') {
          gUefiExt.ConOutCol = 0;
        } else if (Ch == '\n') {
          gUefiExt.ConOutRow++;
          if (gUefiExt.ConOutRow >= 25) gUefiExt.ConOutRow = 24;
        } else {
          gUefiExt.ConOutCol++;
          if (gUefiExt.ConOutCol >= 80) {
            gUefiExt.ConOutCol = 0;
            gUefiExt.ConOutRow++;
            if (gUefiExt.ConOutRow >= 25) gUefiExt.ConOutRow = 24;
          }
        }
        if (M->Host.SerialOut && Ch < 128u) {
          M->Host.SerialOut(M->Host.Ctx, (CSM_U8)Ch);
        }
      }
      CsmPhysWrite32(M, gUefiExt.ConOutModeGpa + 12u, (CSM_U32)gUefiExt.ConOutCol);
      CsmPhysWrite32(M, gUefiExt.ConOutModeGpa + 16u, (CSM_U32)gUefiExt.ConOutRow);
      Ret = EFI_SUCCESS;
      break;
    }

    case UEFI_SVC_CONOUT_QUERY_MODE:
    {
      CSM_U64 ModeNum = UefiArg(M, 1);
      CSM_U64 ColsPtr = UefiArg(M, 2);
      CSM_U64 RowsPtr = UefiArg(M, 3);
      if (ModeNum != 0u) { Ret = EFI_UNSUPPORTED; break; }
      if (ColsPtr) UefiWritePtr(M, ColsPtr, 80ULL);
      if (RowsPtr) UefiWritePtr(M, RowsPtr, 25ULL);
      Ret = EFI_SUCCESS;
      break;
    }

    case UEFI_SVC_CONOUT_SET_MODE:
      Ret = (UefiArg(M, 1) == 0u) ? EFI_SUCCESS : EFI_UNSUPPORTED;
      break;

    case UEFI_SVC_CONOUT_SET_ATTR:
      gUefiExt.ConOutAttr = (CSM_S32)UefiArg(M, 1);
      CsmPhysWrite32(M, gUefiExt.ConOutModeGpa + 8u, (CSM_U32)gUefiExt.ConOutAttr);
      Ret = EFI_SUCCESS;
      break;

    case UEFI_SVC_CONOUT_CLEAR:
      gUefiExt.ConOutCol = 0;
      gUefiExt.ConOutRow = 0;
      CsmPhysWrite32(M, gUefiExt.ConOutModeGpa + 12u, 0u);
      CsmPhysWrite32(M, gUefiExt.ConOutModeGpa + 16u, 0u);
      Ret = EFI_SUCCESS;
      break;

    case UEFI_SVC_CONOUT_SET_CURSOR:
      gUefiExt.ConOutCol = (CSM_S32)UefiArg(M, 1);
      gUefiExt.ConOutRow = (CSM_S32)UefiArg(M, 2);
      CsmPhysWrite32(M, gUefiExt.ConOutModeGpa + 12u, (CSM_U32)gUefiExt.ConOutCol);
      CsmPhysWrite32(M, gUefiExt.ConOutModeGpa + 16u, (CSM_U32)gUefiExt.ConOutRow);
      Ret = EFI_SUCCESS;
      break;

    // -----------------------------------------------------------------------
    // Unicode Collation Protocol
    // -----------------------------------------------------------------------
    case UEFI_SVC_UCOL_STRICOLL:
    {
      char A[256], B[256];
      UefiReadUtf16ToAscii(M, UefiArg(M, 1), A, sizeof(A));
      UefiReadUtf16ToAscii(M, UefiArg(M, 2), B, sizeof(B));
      Ret = (CSM_U64)(CSM_S64)UefiStrCaseCmp(A, B);
      break;
    }

    case UEFI_SVC_UCOL_METAIMATCH:
    {
      char S[256], Pat[256];
      UefiReadUtf16ToAscii(M, UefiArg(M, 1), S, sizeof(S));
      UefiReadUtf16ToAscii(M, UefiArg(M, 2), Pat, sizeof(Pat));
      Ret = UefiMetaMatch(S, Pat) ? 1ULL : 0ULL;
      break;
    }

    case UEFI_SVC_UCOL_STRLWR:
    case UEFI_SVC_UCOL_STRUPR:
    {
      CSM_U64 StrPtr = UefiArg(M, 1);
      for (CSM_U32 i = 0; i < 4096u; i++) {
        CSM_U16 Ch = UefiRead16(M, StrPtr + (CSM_U64)i * 2u);
        if (Ch == 0u) break;
        if (Ch < 128u) {
          CSM_U16 N = (ServiceId == UEFI_SVC_UCOL_STRLWR) ? (CSM_U16)(CSM_U8)UefiToLower((char)Ch)
                                                          : (CSM_U16)(CSM_U8)UefiToUpper((char)Ch);
          if (N != Ch) UefiWrite16(M, StrPtr + (CSM_U64)i * 2u, N);
        }
      }
      Ret = EFI_SUCCESS;
      break;
    }

    case UEFI_SVC_UCOL_FATTOSTR:
    {
      CSM_U64 FatSz  = UefiArg(M, 1);
      CSM_U64 FatPtr = UefiArg(M, 2);
      CSM_U64 DstPtr = UefiArg(M, 3);
      for (CSM_U64 i = 0; i < FatSz; i++) {
        CSM_U8 B = 0;
        UefiReadMem(M, FatPtr + i, 1u, &B);
        UefiWrite16(M, DstPtr + i * 2u, (CSM_U16)B);
      }
      UefiWrite16(M, DstPtr + FatSz * 2u, 0u);
      Ret = EFI_SUCCESS;
      break;
    }

    case UEFI_SVC_UCOL_STRTOFAT:
    {
      CSM_U64 StrPtr = UefiArg(M, 1);
      CSM_U64 FatSz  = UefiArg(M, 2);
      CSM_U64 FatPtr = UefiArg(M, 3);
      for (CSM_U64 i = 0; i < FatSz; i++) {
        CSM_U16 Ch = UefiRead16(M, StrPtr + i * 2u);
        CSM_U8  B  = (Ch < 128u) ? (CSM_U8)UefiToUpper((char)Ch) : '_';
        UefiWriteMem(M, FatPtr + i, 1u, &B);
        if (Ch == 0u) break;
      }
      Ret = 0ULL;  // FALSE (no long filename needed)
      break;
    }

    // -----------------------------------------------------------------------
    // Simple Network Protocol (SNP) & PXE Base Code Protocol
    // -----------------------------------------------------------------------
    case UEFI_SVC_SNP_START:
    case UEFI_SVC_SNP_STOP:
    case UEFI_SVC_SNP_INIT:
    case UEFI_SVC_SNP_RESET:
    case UEFI_SVC_SNP_SHUTDOWN:
      Ret = EFI_SUCCESS;
      break;

    case UEFI_SVC_SNP_GET_STATUS:
    {
      CSM_U64 IntStsPtr = UefiArg(M, 1);
      CSM_U64 TxBufPtr  = UefiArg(M, 2);
      if (IntStsPtr) UefiWrite32(M, IntStsPtr, 0u);
      if (TxBufPtr)  UefiWritePtr(M, TxBufPtr, 0ULL);
      if (gUefiExt.SnpModeGpa != 0ULL && M->Host.Net.NetLinkUp) {
        CsmPhysWrite8(M, gUefiExt.SnpModeGpa + 0x28Cu,
                      M->Host.Net.NetLinkUp(M->Host.Net.Ctx) ? 1u : 0u);
      }
      Ret = EFI_SUCCESS;
      break;
    }

    case UEFI_SVC_SNP_TRANSMIT:
    {
      // Transmit(This, HeaderSize, BufferSize, Buffer, SrcAddr, DestAddr, Protocol)
      CSM_U64 HdrSz   = UefiArg(M, 1);
      CSM_U64 BufSz   = UefiArg(M, 2);
      CSM_U64 BufPtr  = UefiArg(M, 3);
      CSM_U64 SrcPtr  = UefiArg(M, 4);
      CSM_U64 DstPtr  = UefiArg(M, 5);
      CSM_U64 ProtoPtr = UefiArg(M, 6);
      if (!M->Host.Net.NetTx) { Ret = EFI_DEVICE_ERROR; break; }
      if (!BufPtr || BufSz == 0u || BufSz > CSM_E1000_MAX_FRAME_SIZE) {
        Ret = EFI_INVALID_PARAMETER;
        break;
      }
      CSM_U8 Frame[CSM_E1000_MAX_FRAME_SIZE];
      UefiReadMem(M, BufPtr, (CSM_U32)BufSz, Frame);
      if (HdrSz >= 14u && DstPtr && ProtoPtr) {
        UefiReadMem(M, DstPtr, 6u, Frame + 0);
        if (SrcPtr) {
          UefiReadMem(M, SrcPtr, 6u, Frame + 6);
        } else {
          CsmCopyMem(Frame + 6, M->E1000.Mac, 6u);
        }
        CSM_U16 EthType = UefiRead16(M, ProtoPtr);
        Frame[12] = (CSM_U8)(EthType >> 8);
        Frame[13] = (CSM_U8)(EthType & 0xFFu);
      }
      Ret = M->Host.Net.NetTx(M->Host.Net.Ctx, Frame, (CSM_U32)BufSz)
              ? EFI_SUCCESS : EFI_DEVICE_ERROR;
      break;
    }

    case UEFI_SVC_SNP_RECEIVE:
    {
      // Receive(This, HeaderSize, BufferSize, Buffer, SrcAddr, DestAddr, Protocol)
      CSM_U64 HdrSzPtr = UefiArg(M, 1);
      CSM_U64 BufSzPtr = UefiArg(M, 2);
      CSM_U64 BufPtr   = UefiArg(M, 3);
      CSM_U64 SrcPtr   = UefiArg(M, 4);
      CSM_U64 DstPtr   = UefiArg(M, 5);
      CSM_U64 ProtoPtr = UefiArg(M, 6);
      if (!M->Host.Net.NetRx || !BufSzPtr || !BufPtr) { Ret = EFI_NOT_READY; break; }
      CSM_U8 Frame[CSM_E1000_MAX_FRAME_SIZE];
      CSM_U32 Got = M->Host.Net.NetRx(M->Host.Net.Ctx, Frame, sizeof(Frame));
      if (Got == 0u) { Ret = EFI_NOT_READY; break; }
      CSM_U64 Cap = UefiReadPtr(M, BufSzPtr);
      UefiWritePtr(M, BufSzPtr, (CSM_U64)Got);
      if (Cap < (CSM_U64)Got) { Ret = EFI_BUFFER_TOO_SMALL; break; }
      UefiWriteMem(M, BufPtr, Got, Frame);
      if (HdrSzPtr) UefiWritePtr(M, HdrSzPtr, 14ULL);
      if (DstPtr && Got >= 6u) UefiWriteMem(M, DstPtr, 6u, Frame + 0);
      if (SrcPtr && Got >= 12u) UefiWriteMem(M, SrcPtr, 6u, Frame + 6);
      if (ProtoPtr && Got >= 14u) {
        CSM_U16 EthType = (CSM_U16)(((CSM_U16)Frame[12] << 8) | Frame[13]);
        UefiWrite16(M, ProtoPtr, EthType);
      }
      Ret = EFI_SUCCESS;
      break;
    }

    case UEFI_SVC_PXE_START:
      if (gUefiExt.PxeBcModeGpa != 0ULL) CsmPhysWrite8(M, gUefiExt.PxeBcModeGpa + 0x00u, 1u);
      Ret = EFI_SUCCESS;
      break;

    case UEFI_SVC_PXE_STOP:
      if (gUefiExt.PxeBcModeGpa != 0ULL) CsmPhysWrite8(M, gUefiExt.PxeBcModeGpa + 0x00u, 0u);
      Ret = EFI_SUCCESS;
      break;

    case UEFI_SVC_PXE_DHCP:
    {
      if (!M->Host.Net.NetTx || !M->Host.Net.NetRx) { Ret = EFI_DEVICE_ERROR; break; }
      if (!M->Pxe.Valid) {
        CSM_U8 Tmp[4096];
        CSM_U32 Got = 0;
        CsmPxeInit(&M->Pxe, &M->Host.Net, M->Uefi.Is64Bit ? CSM_PXE_ARCH_UEFI_X64 : CSM_PXE_ARCH_UEFI_IA32);
        CsmPxeBoot(&M->Pxe, &M->Host.Net, Tmp, sizeof(Tmp), &Got);
      }
      if (!M->Pxe.Valid) { Ret = EFI_DEVICE_ERROR; break; }
      if (gUefiExt.PxeBcModeGpa != 0ULL) {
        CSM_U8 IpBe[4], MaskBe[4];
        IpBe[0]   = (CSM_U8)(M->Pxe.ClientIp   >> 24); IpBe[1]   = (CSM_U8)(M->Pxe.ClientIp   >> 16);
        IpBe[2]   = (CSM_U8)(M->Pxe.ClientIp   >> 8);  IpBe[3]   = (CSM_U8)(M->Pxe.ClientIp);
        MaskBe[0] = (CSM_U8)(M->Pxe.SubnetMask >> 24); MaskBe[1] = (CSM_U8)(M->Pxe.SubnetMask >> 16);
        MaskBe[2] = (CSM_U8)(M->Pxe.SubnetMask >> 8);  MaskBe[3] = (CSM_U8)(M->Pxe.SubnetMask);
        CsmPhysWrite8(M, gUefiExt.PxeBcModeGpa + 0x08u, M->Pxe.CachedDiscoverLen > 0u ? 1u : 0u);
        CsmPhysWrite8(M, gUefiExt.PxeBcModeGpa + 0x09u, M->Pxe.CachedAckLen > 0u ? 1u : 0u);
        CsmPhysWrite (M, gUefiExt.PxeBcModeGpa + 0x14u, 4u, IpBe);
        CsmPhysWrite (M, gUefiExt.PxeBcModeGpa + 0x24u, 4u, MaskBe);
        if (M->Pxe.CachedDiscoverLen > 0u) {
          CsmPhysWrite(M, gUefiExt.PxeBcModeGpa + 0x34u, M->Pxe.CachedDiscoverLen, M->Pxe.CachedDiscover);
        }
        if (M->Pxe.CachedAckLen > 0u) {
          CsmPhysWrite(M, gUefiExt.PxeBcModeGpa + 0x5F4u, M->Pxe.CachedAckLen, M->Pxe.CachedAck);
        }
      }
      Ret = EFI_SUCCESS;
      break;
    }

    case UEFI_SVC_PXE_MTFTP:
    {
      // Mtftp(This, Operation, BufferPtr, Overwrite, BufferSizePtr, BlockSizePtr,
      //       ServerIpPtr, FilenamePtr, Info, DontUseBuffer)
      CSM_U32 Op       = (CSM_U32)UefiArg(M, 1);
      CSM_U64 BufPtr   = UefiArg(M, 2);
      CSM_U64 BufSzPtr = UefiArg(M, 4);
      CSM_U64 SrvIpPtr = UefiArg(M, 6);
      CSM_U64 NamePtr  = UefiArg(M, 7);
      if (!M->Host.Net.NetTx || !M->Host.Net.NetRx || !BufSzPtr || !NamePtr) {
        Ret = EFI_INVALID_PARAMETER;
        break;
      }
      char Fname[128];
      for (CSM_U32 k = 0; k < sizeof(Fname) - 1u; k++) {
        CSM_U8 Ch = 0;
        UefiReadMem(M, NamePtr + k, 1u, &Ch);
        Fname[k] = (char)Ch;
        if (Ch == 0u) break;
      }
      Fname[sizeof(Fname) - 1u] = '\0';
      CSM_U32 SrvIp = M->Pxe.ServerIp;
      if (SrvIpPtr) {
        CSM_U8 IpB[4];
        UefiReadMem(M, SrvIpPtr, 4u, IpB);
        SrvIp = ((CSM_U32)IpB[0] << 24) | ((CSM_U32)IpB[1] << 16) | ((CSM_U32)IpB[2] << 8) | IpB[3];
      }
      CSM_U64 StageCap = CSM_MIN(4ULL * 1024ULL * 1024ULL,
                                 (M->FwReserveBase > 0x01000000ULL) ? (M->FwReserveBase - 0x01000000ULL) : 0x00100000ULL);
      CSM_U64 StageGpa = M->FwReserveBase - 1ULL;
      CSM_U64 StagePages = (StageCap + 4095ULL) / 4096ULL;
      if (!UefiAllocPagesInternal(M, 1u, CSM_EFI_BS_DATA, StagePages, &StageGpa)) {
        Ret = EFI_OUT_OF_RESOURCES;
        break;
      }
      CSM_U32 GotLen = 0;
      CSM_BOOL Ok = CsmPxeTftpDownload(&M->Pxe, &M->Host.Net, SrvIp, Fname,
                                       M->Ram + StageGpa, (CSM_U32)StageCap, &GotLen);
      if (!Ok) {
        UefiFreePagesInternal(M, StageGpa, StagePages);
        Ret = EFI_NOT_FOUND;
        break;
      }
      CSM_U64 GuestCap = UefiReadPtr(M, BufSzPtr);
      UefiWritePtr(M, BufSzPtr, (CSM_U64)GotLen);
      if (Op == 0u) {
        // EFI_PXE_BASE_CODE_TFTP_GET_FILE_SIZE
        Ret = EFI_SUCCESS;
      } else if (Op == 1u) {
        // EFI_PXE_BASE_CODE_TFTP_READ_FILE
        if (!BufPtr || GuestCap < (CSM_U64)GotLen) {
          Ret = EFI_BUFFER_TOO_SMALL;
        } else {
          UefiWriteMem(M, BufPtr, GotLen, M->Ram + StageGpa);
          Ret = EFI_SUCCESS;
        }
      } else {
        Ret = EFI_UNSUPPORTED;
      }
      UefiFreePagesInternal(M, StageGpa, StagePages);
      break;
    }

    default:
      Ret = EFI_UNSUPPORTED;
      break;
  }

  CSM_CPU_STATE *Cpu = CsmCurCpu(M);
  if (!Cpu->ExcPending) {
    Cpu->Regs[X86_RAX] = M->Uefi.Is64Bit ? Ret : (Ret & 0xFFFFFFFFULL);
  }
}
