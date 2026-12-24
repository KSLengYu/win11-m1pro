/* SPDX-License-Identifier: MIT */
/*
 * AppleNvramIoctl.h - Shared IOCTL contract for AppleNvram.sys (Phase 3B).
 *
 * Exposes read-only GET_INFO / READ IOCTLs plus safe inactive-bank WRITE_BANK
 * IOCTL with kernel-side bank header, generation, CRC32, and boot-volume checks.
 */
#ifndef APPLE_NVRAM_IOCTL_H_
#define APPLE_NVRAM_IOCTL_H_

#include <stdint.h>

#ifndef _KERNEL_MODE
#include <winioctl.h>
#endif

#define APPLE_NVRAM_NT_DEVICE_NAME   L"\\Device\\AppleNvram"
#define APPLE_NVRAM_DOS_DEVICE_NAME  L"\\DosDevices\\AppleNvram"
#define APPLE_NVRAM_WIN32_PATH       L"\\\\.\\AppleNvram"

/* {8F7B2C41-3D19-4E8A-9C52-6A1E04D8B731} */
#define GUID_DEVINTERFACE_APPLE_NVRAM_INIT \
    { 0x8f7b2c41u, 0x3d19u, 0x4e8au, { 0x9cu, 0x52u, 0x6au, 0x1eu, 0x04u, 0xd8u, 0xb7u, 0x31u } }

#ifdef DEFINE_GUID
DEFINE_GUID(GUID_DEVINTERFACE_APPLE_NVRAM,
    0x8f7b2c41u, 0x3d19u, 0x4e8au,
    0x9cu, 0x52u, 0x6au, 0x1eu, 0x04u, 0xd8u, 0xb7u, 0x31u);
#endif

#define FILE_DEVICE_APPLE_NVRAM      0x8051u
#define APPLE_NVRAM_INFO_VERSION     3u
#define APPLE_NVRAM_MAX_PMGR_SLOTS   8u
#define APPLE_NVRAM_MAX_READ_CHUNK   65536u
#define APPLE_NVRAM_BANK_BYTES       65536u
#define APPLE_NVRAM_MIN_SAFE_OFFSET  0x700000ULL

#define IOCTL_APPLE_NVRAM_GET_INFO \
    CTL_CODE(FILE_DEVICE_APPLE_NVRAM, 0x800, METHOD_BUFFERED, FILE_READ_ACCESS)

#define IOCTL_APPLE_NVRAM_READ \
    CTL_CODE(FILE_DEVICE_APPLE_NVRAM, 0x801, METHOD_BUFFERED, FILE_READ_ACCESS)

#define IOCTL_APPLE_NVRAM_WRITE_BANK \
    CTL_CODE(FILE_DEVICE_APPLE_NVRAM, 0x802, METHOD_BUFFERED, FILE_READ_ACCESS | FILE_WRITE_ACCESS)

typedef struct _APPLE_NVRAM_INFO {
    uint32_t StructSize;
    uint32_t Version;
    uint32_t ReadOnly;
    uint32_t Ready;
    uint32_t FailStep;
    uint32_t NtStatus;

    uint32_t ChipId;
    uint32_t PmgrCount;
    uint32_t PmgrStatesBefore[APPLE_NVRAM_MAX_PMGR_SLOTS];
    uint32_t PmgrStatesAfter[APPLE_NVRAM_MAX_PMGR_SLOTS];

    uint64_t SpiPa;
    uint64_t SpiSize;
    uint64_t NvramOffset;
    uint64_t NvramSize;

    uint32_t ShiftCfgBefore;
    uint32_t ShiftCfgAfter;
    uint32_t ClkDiv;
    uint32_t StatusReg1;

    uint32_t CfgBefore;
    uint32_t PinBefore;
    uint32_t PinCfgBefore;
    uint32_t ClkDivBefore;
    uint32_t SckCfgBefore;
    uint32_t SckPhasesBefore;
    uint32_t UnkPhaseBefore;
    uint32_t WokeFromDpd;

    uint64_t Gpio0Pa;
    uint32_t Spi1PinRegs[4]; /* pins 10, 11, 32, 33 on T6000 pinctrl_ap */

    uint8_t  JedecId[3];
    uint8_t  Pad0;
    uint32_t FlashCapacityBytes;

    uint8_t  RawRdIdPreWake[4];
    uint8_t  RawRdIdPostWake[4];

    uint32_t AnvramBankSize;
    uint32_t AnvramBankCount;
} APPLE_NVRAM_INFO;

typedef struct _APPLE_NVRAM_READ_REQ {
    uint32_t Offset;
    uint32_t Length;
} APPLE_NVRAM_READ_REQ;

typedef struct _APPLE_NVRAM_WRITE_BANK_REQ {
    uint32_t BankIndex;
    uint32_t ExpectedActiveBank;
    uint32_t ExpectedActiveGen;
    uint32_t NewGen;
    uint32_t DataCrc32;
    uint32_t Reserved;
    uint8_t  Data[APPLE_NVRAM_BANK_BYTES];
} APPLE_NVRAM_WRITE_BANK_REQ;

typedef struct _APPLE_NVRAM_WRITE_BANK_RESP {
    uint32_t BankIndex;
    uint32_t WrittenGen;
    uint32_t SectorsErased;
    uint32_t PagesProgrammed;
    uint32_t ReadbackCrc32;
    uint32_t Verified;
} APPLE_NVRAM_WRITE_BANK_RESP;

#endif /* APPLE_NVRAM_IOCTL_H_ */
