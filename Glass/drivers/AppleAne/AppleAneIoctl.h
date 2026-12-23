/* SPDX-License-Identifier: MIT */
/*
 * AppleAneIoctl.h - Shared kernel/user ABI for \\.\AppleAne (T8142 / H17 ANE).
 */
#ifndef APPLE_ANE_IOCTL_H_
#define APPLE_ANE_IOCTL_H_

#ifndef _KERNEL_MODE
#include <stdint.h>
#include <winioctl.h>
#else
typedef unsigned char      uint8_t;
typedef signed char        int8_t;
typedef unsigned short     uint16_t;
typedef signed short       int16_t;
typedef unsigned int       uint32_t;
typedef signed int         int32_t;
typedef unsigned long long uint64_t;
typedef signed long long   int64_t;
#endif

#define APPLE_ANE_DEVICE_NAME      L"\\Device\\AppleAne"
#define APPLE_ANE_DOS_DEVICE_NAME  L"\\DosDevices\\AppleAne"
#define APPLE_ANE_USER_PATH        "\\\\.\\AppleAne"

#define FILE_DEVICE_APPLE_ANE      0x00008145u

#define IOCTL_ANE_GET_CAPS \
    CTL_CODE(FILE_DEVICE_APPLE_ANE, 0x800, METHOD_BUFFERED, FILE_ANY_ACCESS)

#define IOCTL_ANE_LOAD_PROGRAM \
    CTL_CODE(FILE_DEVICE_APPLE_ANE, 0x801, METHOD_BUFFERED, FILE_ANY_ACCESS)

#define IOCTL_ANE_EXECUTE \
    CTL_CODE(FILE_DEVICE_APPLE_ANE, 0x802, METHOD_BUFFERED, FILE_ANY_ACCESS)

#define IOCTL_ANE_UNLOAD_PROGRAM \
    CTL_CODE(FILE_DEVICE_APPLE_ANE, 0x803, METHOD_BUFFERED, FILE_ANY_ACCESS)

#define IOCTL_ANE_POWER_CYCLE \
    CTL_CODE(FILE_DEVICE_APPLE_ANE, 0x804, METHOD_BUFFERED, FILE_ANY_ACCESS)

#define IOCTL_ANE_INIT \
    CTL_CODE(FILE_DEVICE_APPLE_ANE, 0x805, METHOD_BUFFERED, FILE_ANY_ACCESS)

#define IOCTL_ANE_READ_FWLOG \
    CTL_CODE(FILE_DEVICE_APPLE_ANE, 0x806, METHOD_BUFFERED, FILE_ANY_ACCESS)

typedef struct _ANE_INIT_IN {
    uint32_t TargetStage;     /* 0 or 5 = full init; 1=ADT, 2=+Power/CE, 3=+DART/DAPF, 5=+Boot */
    uint32_t Reserved;
} ANE_INIT_IN;

#define ANE_IOCTL_VERSION          1u

/* Bring-up stages */
#define ANE_STAGE_INIT             0u
#define ANE_STAGE_ADT              1u
#define ANE_STAGE_POWERED          2u
#define ANE_STAGE_DART             3u
#define ANE_STAGE_BOOTED           4u
#define ANE_STAGE_READY            5u
#define ANE_STAGE_ERROR            6u

#define ANE_MAX_REGIONS            8u
#define ANE_MAX_SURFACES           16u
#define ANE_AUX_COUNT              4u
#define ANE_MAX_CUSTOM_BARS        2u

/* Region kinds matching Linux ane_h16_hwx */
#define ANE_REGION_TEXT            1u
#define ANE_REGION_KERNEL          2u
#define ANE_REGION_SCRATCH         3u
#define ANE_REGION_SURFACE         4u

/* Surface directions */
#define ANE_DIR_INPUT              1u /* host -> ANE */
#define ANE_DIR_OUTPUT             2u /* ANE -> host */
#define ANE_DIR_SCRATCH            3u /* ANE internal __DATA scratch */

typedef struct _ANE_CAPS_OUT {
    uint32_t Version;
    uint32_t Stage;
    uint32_t LastError;
    uint32_t FailStep;

    uint32_t SocId;           /* 0x8142 */
    uint32_t ChipFamily;      /* 17 */
    uint32_t AneType;         /* 0x210 */
    uint32_t HwxSubtype;      /* 9 */

    uint32_t ConfigTick;      /* From CONFIG_GET (0x03) */
    uint32_t SharedAllocCount;
    uint64_t SharedAllocBytes;
    uint32_t ColdBoots;
    uint32_t ActivePrograms;
    uint64_t ExecCount;
    uint64_t ExecErrors;

    /* Live hardware telemetry */
    uint32_t PmgrSys;
    uint32_t PmgrCpu;
    uint32_t PmgrSub;
    uint32_t PwgateReq;
    uint32_t PwgateAck;
    uint32_t WrapperStatus;
    uint32_t PadWrap;
    uint64_t Rvbar;
    uint64_t CeState;
    uint64_t CeError;
    uint32_t DartVer[3];
    uint32_t DartErr[3];
    uint64_t DartErrAddr[3];
    uint32_t Scratch[8];

    /* Live ADT discovery (also surfaces ISP & BT factory data from RAM-LOW ADT) */
    uint32_t AdtValid;
    uint32_t AneAdtFound;
    uint64_t AdtPhys;
    uint64_t AneTextPhys;
    uint64_t AneTextIova;
    uint32_t AneTextSize;
    uint32_t AneDataSize;
    uint64_t AneDataPhys;
    uint64_t AneDataIova;

    uint32_t IspAdtFound;
    uint32_t IspPlatformId;
    uint64_t IspTextPhys;
    uint64_t IspTextIova;
    uint32_t IspTextSize;
    uint32_t IspDataSize;
    uint64_t IspDataPhys;
    uint64_t IspDataIova;

    uint32_t AveAdtFound;
    uint32_t AveTextSize;
    uint64_t AveTextPhys;
    uint64_t AveDataPhys;

    uint32_t BtMacValid;
    uint8_t  BtMac[6];
    uint8_t  WifiMacValid;
    uint8_t  PadMac;
    uint8_t  WifiMac[6];
    uint8_t  PadMac2[2];

    uint8_t  ResourceInfo[100];
    uint32_t Reserved;
} ANE_CAPS_OUT;

/*
 * Variable-length LOAD_PROGRAM request payload:
 *   ANE_LOAD_PROGRAM_IN header, followed by:
 *   - HWX segment data blobs (at DataOffset into PayloadBytes)
 *   - 4 auxiliary LOAD sections (Generic, Operation, Procedure, TextProperties)
 */
typedef struct _ANE_REGION_DESC {
    uint32_t Kind;            /* ANE_REGION_* */
    uint32_t Writable;        /* 0=RO, 1=RW */
    uint64_t VmAddr;          /* Mach-O VM address */
    uint64_t Size;            /* Logical region size */
    uint64_t FileOffset;      /* Offset of initial bytes inside Payload */
    uint64_t FileSize;        /* Number of bytes to copy (<= Size) */
} ANE_REGION_DESC;

typedef struct _ANE_SURFACE_DESC {
    uint32_t BufferIndex;     /* Binding index in EXECUTE descriptor */
    uint32_t Direction;       /* ANE_DIR_INPUT (1), ANE_DIR_OUTPUT (2), ANE_DIR_SCRATCH (3) */
    uint32_t RegionIndex;     /* Index into Regions[] */
    uint32_t WireClass;       /* Wire class from generic section (0=in/scratch, 1=out) */
    uint64_t Size;            /* Logical surface byte span */
    uint64_t WireSize;        /* Wire buffer size declared in generic section */
} ANE_SURFACE_DESC;

typedef struct _ANE_CUSTOM_BAR {
    uint32_t Configuration;
    uint32_t ValueType;
    uint32_t Bar;
    uint8_t  BitOffset;
    uint8_t  BitWidth;
    uint16_t Flags;
    uint64_t Value;
} ANE_CUSTOM_BAR;

typedef struct _ANE_LOAD_PROGRAM_IN {
    uint32_t RegionCount;
    uint32_t SurfaceCount;
    uint32_t TextRegionIdx;   /* Region containing __TEXT,__text */
    uint32_t KernelRegionIdx; /* Region containing __KERN_0 (or TextRegionIdx if none) */
    uint64_t TextSecOffset;   /* Offset of __TEXT,__text inside TextRegion */
    uint64_t TextSecSize;     /* Size of __TEXT,__text */
    uint64_t KernelSecOffset; /* Offset of __KERN_0 (or __TEXT,__const) inside KernelRegion */
    uint64_t KernelSecSize;   /* Size of __KERN_0 (or __TEXT,__const) */
    uint32_t HasKernelSeg;    /* 1 = round KernelSecSize up to 16 KiB page end */
    uint32_t PayloadBytes;    /* Total trailing payload bytes after this header */

    /* Offsets & sizes of the 4 aux sections inside trailing payload */
    uint32_t AuxOffset[ANE_AUX_COUNT];
    uint32_t AuxSize[ANE_AUX_COUNT];

    /* Optional H15/H16 custom BAR descriptors (0 on H17) */
    uint32_t CustomBarCount;
    uint32_t CustomBarReserved;
    ANE_CUSTOM_BAR CustomBars[ANE_MAX_CUSTOM_BARS];

    ANE_REGION_DESC Regions[ANE_MAX_REGIONS];
    ANE_SURFACE_DESC Surfaces[ANE_MAX_SURFACES];
    /* Followed immediately by PayloadBytes of raw data */
} ANE_LOAD_PROGRAM_IN;

typedef struct _ANE_LOAD_PROGRAM_OUT {
    uint32_t ProgramHandle;   /* 1-based driver handle */
    uint32_t FwProgramId;     /* Firmware-assigned program ID */
    uint32_t FwProcessId;     /* Firmware-assigned process ID */
    uint32_t SharedAllocCount;
    uint32_t LastError;
    uint32_t FailStep;
    uint64_t LoadElapsedUs;
} ANE_LOAD_PROGRAM_OUT;

/*
 * Variable-length EXECUTE request / response:
 *   Input buffer:  ANE_EXECUTE_IN + concatenated input surface payloads
 *                  (in order of input Surfaces[] matching Direction == ANE_DIR_INPUT)
 *   Output buffer: ANE_EXECUTE_OUT + concatenated output surface payloads
 *                  (in order of output Surfaces[] matching Direction == ANE_DIR_OUTPUT)
 */
typedef struct _ANE_EXECUTE_IN {
    uint32_t ProgramHandle;
    uint32_t ProcedureId;     /* Usually 0 */
    uint32_t Flags;           /* Extra execute flags (bit 0 QUEUED auto-managed) */
    uint32_t PoisonOutput;    /* Non-zero: fill output surface with 0xFF before run */
    uint32_t InputBytes;      /* Total bytes of input surface data following header */
    uint32_t Reserved;
    /* Followed by InputBytes of input tensor data */
} ANE_EXECUTE_IN;

typedef struct _ANE_EXECUTE_OUT {
    uint32_t EventState;      /* 1 = SUCCESS, 2 = FAILURE */
    uint32_t LastError;
    uint32_t FailStep;
    uint32_t OutputBytes;     /* Total bytes of output surface data written after header */
    uint64_t HwTimestamp;     /* From EVENT_REPORT +0x28 */
    uint64_t HostElapsedUs;   /* Wall-clock QPC microseconds */
    uint32_t DartErr[3];
    uint32_t Reserved;
    /* Followed by OutputBytes of output tensor data */
} ANE_EXECUTE_OUT;

typedef struct _ANE_UNLOAD_PROGRAM_IN {
    uint32_t ProgramHandle;
} ANE_UNLOAD_PROGRAM_IN;

/*
 * MCDM / WDDM D3DKMTEscape envelope (Type = D3DKMT_ESCAPE_DRIVERPRIVATE).
 * Buffer layout: [ANE_ESCAPE_HEADER][Payload bytes (max(InSize, OutSize))].
 */
#define ANE_ESCAPE_MAGIC           0x414E4531u /* 'ANE1' */

typedef struct _ANE_ESCAPE_HEADER {
    uint32_t Magic;           /* ANE_ESCAPE_MAGIC */
    uint32_t IoControlCode;   /* IOCTL_ANE_* */
    uint32_t InSize;          /* Bytes of input payload following header */
    uint32_t OutSize;         /* Capacity of output payload following header */
    int32_t  Status;          /* NTSTATUS populated by KMD */
    uint32_t OutWritten;      /* Bytes written to payload by KMD */
    uint64_t Reserved;
} ANE_ESCAPE_HEADER;

/*
 * Optional Node 0 WDDM DMA submit payload (PrivateDriverData in D3DKMTRender /
 * D3DKMTSubmitCommand) to execute real H17 ANE inferences inside a tracked WDDM
 * Node 0 fence so Windows Task Manager displays authentic live NPU utilization.
 */
#define ANE_SUBMIT_MAGIC           0x414E4553u /* 'ANES' */

typedef struct _ANE_SUBMIT_EXEC_REQ {
    uint32_t Magic;           /* ANE_SUBMIT_MAGIC */
    uint32_t ProgramHandle;   /* Loaded program handle from IOCTL_ANE_LOAD_PROGRAM */
    uint32_t ProcedureId;     /* Usually 0 */
    uint32_t RepeatCount;     /* Number of back-to-back H17 inferences to run (1..256) */
} ANE_SUBMIT_EXEC_REQ;

#endif /* APPLE_ANE_IOCTL_H_ */
