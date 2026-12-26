/* SPDX-License-Identifier: MIT */
#pragma once

#include <stdint.h>

#ifndef CTL_CODE
#define FILE_DEVICE_UNKNOWN 0x00000022
#define METHOD_BUFFERED     0
#define FILE_ANY_ACCESS     0
#define CTL_CODE(DeviceType, Function, Method, Access) \
    (((DeviceType) << 16) | ((Access) << 14) | ((Function) << 2) | (Method))
#endif

#define APPLE_DPAUDIO_NT_DEVICE_NAME    L"\\Device\\AppleDpAudio"
#define APPLE_DPAUDIO_DOS_DEVICE_NAME   L"\\DosDevices\\AppleDpAudio"
#define APPLE_DPAUDIO_WIN32_DEVICE_NAME "\\\\.\\AppleDpAudio"

typedef struct _APPLE_DPAUDIO_STATUS {
    uint32_t Version;
    uint32_t SioBooted;
    uint32_t SioProtocol;
    uint32_t DartInstalled;
    uint32_t DartError[2];
    uint32_t DartTcr0Before;
    uint32_t DartTcr0After;
    uint32_t DartTtbr0After;
    uint32_t SegCount;
    uint32_t FwDataMappings;
    uint32_t FwParamCount;
    uint32_t MonitorConnected;
    uint32_t AvModeCount;
    uint32_t SlotIndex;
    uint32_t ActiveChannel;
    uint32_t StreamRunning;
    uint32_t SampleRate;
    uint32_t SampleBits;
    uint32_t Channels;
    uint32_t IssuedCount;
    uint32_t ReportCount;
    uint32_t NackCount;
    uint32_t UnderrunCount;
    uint64_t FramesRendered;
    uint32_t LastStep;
    int32_t  LastError;
    uint32_t DiagDetail;
    uint32_t DartSid2TcrBefore;
    uint32_t DartSid2TcrAfter;
    uint32_t DartStrenonAfter;
    uint32_t RtkLastEp;
    uint32_t RtkUnexpCount;
    uint64_t RtkLastPayload;
    uint32_t RtkCpuStatusBefore;
    uint32_t RtkCpuStatusAfter;
    uint64_t DartErrAddr[2];
    uint64_t SioPa;
    uint64_t SioMboxPa;
    uint64_t Seg0Remap;
    uint32_t Seg0Size;
    uint32_t CpuCtrlBefore;
    uint32_t CpuCtrlAfter;
    uint32_t A2iCtrl;
    uint32_t I2aCtrl;
    uint32_t StaleDrained;
} APPLE_DPAUDIO_STATUS;

typedef struct _APPLE_DPAUDIO_TONE_REQ {
    uint32_t DurationMs;
    uint32_t SampleRate;
    uint32_t SampleBits;
} APPLE_DPAUDIO_TONE_REQ;

typedef struct _APPLE_DPAUDIO_TONE_RESP {
    uint32_t IssuedCount;
    uint32_t ReportCount;
    uint32_t NackCount;
    uint32_t DartError[2];
    uint32_t LastStep;
    int32_t  LastError;
} APPLE_DPAUDIO_TONE_RESP;

#define IOCTL_APPLE_DPAUDIO_GET_STATUS \
    CTL_CODE(FILE_DEVICE_UNKNOWN, 0x801, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_APPLE_DPAUDIO_TONE_TEST \
    CTL_CODE(FILE_DEVICE_UNKNOWN, 0x802, METHOD_BUFFERED, FILE_ANY_ACCESS)
