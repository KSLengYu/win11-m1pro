/* SPDX-License-Identifier: MIT */
#pragma once

#include <stdint.h>

#ifndef CTL_CODE
#define FILE_DEVICE_UNKNOWN 0x00000022
#define METHOD_BUFFERED     0
#define METHOD_IN_DIRECT    1
#define FILE_ANY_ACCESS     0
#define CTL_CODE(DeviceType, Function, Method, Access) \
    (((DeviceType) << 16) | ((Access) << 14) | ((Function) << 2) | (Method))
#endif

#define APPLE_DISPEXT_NT_DEVICE_NAME      L"\\Device\\AppleDisplayExt"
#define APPLE_DISPEXT_DOS_DEVICE_NAME     L"\\DosDevices\\AppleDisplayExt"
#define APPLE_DISPEXT_WIN32_DEVICE_NAME   "\\\\.\\AppleDisplayExt"
#define APPLE_DISPEXT_WIN32_DEVICE_NAME_W L"\\\\.\\AppleDisplayExt"

#define APPLE_DISPEXT_MAX_MODES           128u

/* Driver state machine values */
#define APPLE_DISPEXT_STATE_INIT          0u
#define APPLE_DISPEXT_STATE_RTKIT_UP      1u
#define APPLE_DISPEXT_STATE_DPTX_READY    2u
#define APPLE_DISPEXT_STATE_HPD_HIGH      3u
#define APPLE_DISPEXT_STATE_STREAMING     4u
#define APPLE_DISPEXT_STATE_ERROR         5u

#define APPLE_DISPEXT_TIMING_FLAG_SYNTHETIC 1u

typedef struct _APPLE_DISPEXT_TIMING_MODE {
    uint32_t Valid;
    uint32_t Width;
    uint32_t Height;
    uint16_t FpsFrac;
    uint16_t FpsInt;
    uint32_t Reserved[2]; /* Reserved[0] bit 0 = APPLE_DISPEXT_TIMING_FLAG_SYNTHETIC */
} APPLE_DISPEXT_TIMING_MODE;

typedef struct _APPLE_DISPEXT_STATUS {
    uint32_t Version;
    uint32_t State;
    uint32_t PortIndex;
    uint32_t DpConnected;
    uint32_t Hpd;
    uint32_t PowerOn;
    uint32_t LinkRateMbps;
    uint32_t ActiveLanes;
    uint32_t TimingModeCount;
    uint32_t ColorModeCount;
    uint32_t ActiveWidth;
    uint32_t ActiveHeight;
    uint32_t ActiveFps;
    uint32_t ActiveStride;
    uint32_t SwapCount;
    uint32_t DptxApCallCount;
    int32_t  LastError;
    uint32_t LastStep;
    uint64_t RtkitEndpointsMask;
    uint64_t FbIova[2];
    APPLE_DISPEXT_TIMING_MODE Modes[APPLE_DISPEXT_MAX_MODES];
} APPLE_DISPEXT_STATUS;

typedef struct _APPLE_DISPEXT_SET_MODE_REQ {
    uint32_t Width;
    uint32_t Height;
    uint32_t FpsInt;
} APPLE_DISPEXT_SET_MODE_REQ;

#define APPLE_DISPEXT_PRESENT_FLAG_BLANK  1u

typedef struct _APPLE_DISPEXT_PRESENT_REQ {
    uint32_t Width;
    uint32_t Height;
    uint32_t Pitch;
    uint32_t Flags;
} APPLE_DISPEXT_PRESENT_REQ;

#define IOCTL_APPLE_DISPEXT_GET_STATUS \
    CTL_CODE(FILE_DEVICE_UNKNOWN, 0x801, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_APPLE_DISPEXT_SET_MODE \
    CTL_CODE(FILE_DEVICE_UNKNOWN, 0x802, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_APPLE_DISPEXT_PRESENT_FRAME \
    CTL_CODE(FILE_DEVICE_UNKNOWN, 0x803, METHOD_IN_DIRECT, FILE_ANY_ACCESS)
#define IOCTL_APPLE_DISPEXT_TEST_PATTERN \
    CTL_CODE(FILE_DEVICE_UNKNOWN, 0x804, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_APPLE_DISPEXT_RECONNECT \
    CTL_CODE(FILE_DEVICE_UNKNOWN, 0x805, METHOD_BUFFERED, FILE_ANY_ACCESS)

typedef struct _APPLE_DISPEXT_COLOR_MODE {
    uint32_t Valid;
    uint32_t Colorimetry;
    uint32_t Eotf;
    uint32_t Encoding;
    uint32_t Bpp;
    uint32_t Pad;
} APPLE_DISPEXT_COLOR_MODE;

typedef struct _APPLE_DISPEXT_COLOR_INFO {
    uint32_t ActiveColorIdx;
    uint32_t ColorModeCount;
    uint32_t LayerFmt;
    uint32_t LayerColorspace;
    uint32_t LayerEotf;
    uint32_t UseSetSurface;
    APPLE_DISPEXT_COLOR_MODE Modes[16];
} APPLE_DISPEXT_COLOR_INFO;

typedef struct _APPLE_DISPEXT_COLOR_CFG {
    uint32_t ColorIdx;       /* 0xFFFFFFFF = keep current */
    uint32_t LayerFmt;       /* 0 = keep current */
    uint32_t LayerColorspace;/* 0xFFFFFFFF = keep current */
    uint32_t LayerEotf;      /* 0 = keep current */
    uint32_t UseSetSurface;  /* 0 = SWAP_SET_LAYER, 1 = SET_SURFACE */
} APPLE_DISPEXT_COLOR_CFG;

#define IOCTL_APPLE_DISPEXT_GET_COLOR_INFO \
    CTL_CODE(FILE_DEVICE_UNKNOWN, 0x806, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_APPLE_DISPEXT_SET_COLOR_CFG \
    CTL_CODE(FILE_DEVICE_UNKNOWN, 0x807, METHOD_BUFFERED, FILE_ANY_ACCESS)

#define APPLE_DISPEXT_MAX_EDID_SIZE       1024u

typedef struct _APPLE_DISPEXT_EDID {
    uint32_t Length;
    uint8_t  Data[APPLE_DISPEXT_MAX_EDID_SIZE];
} APPLE_DISPEXT_EDID;

#define IOCTL_APPLE_DISPEXT_GET_EDID \
    CTL_CODE(FILE_DEVICE_UNKNOWN, 0x808, METHOD_BUFFERED, FILE_ANY_ACCESS)

#define APPLE_DISPEXT_MAX_DIRTY_RECTS     16u
#define APPLE_DISPEXT_PRESENT_FAST_FULL   1u

typedef struct _APPLE_DISPEXT_RECT {
    uint32_t Left;
    uint32_t Top;
    uint32_t Right;
    uint32_t Bottom;
} APPLE_DISPEXT_RECT;

typedef struct _APPLE_DISPEXT_PRESENT_FAST_REQ {
    uint64_t UserPixels;
    uint32_t Width;
    uint32_t Height;
    uint32_t Pitch;
    uint32_t Flags;
    uint32_t DirtyCount;
    APPLE_DISPEXT_RECT Dirty[APPLE_DISPEXT_MAX_DIRTY_RECTS];
} APPLE_DISPEXT_PRESENT_FAST_REQ;

typedef struct _APPLE_DISPEXT_PERF {
    uint64_t TotalFrames;
    uint64_t FastFrames;
    uint64_t SkippedFrames;
    uint64_t DirtyPixelsTotal;
    uint64_t WaitRetireCount;
    uint64_t WaitRetireUsTotal;
    uint64_t CopyUsTotal;
    uint64_t SwapUsTotal;
    uint32_t LastWaitUs;
    uint32_t LastCopyUs;
    uint32_t LastSwapUs;
    uint32_t LastDirtyPixels;
    uint32_t ActiveFps;
    uint32_t SwappedFrames;
} APPLE_DISPEXT_PERF;

#define IOCTL_APPLE_DISPEXT_PRESENT_FAST \
    CTL_CODE(FILE_DEVICE_UNKNOWN, 0x809, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_APPLE_DISPEXT_GET_PERF \
    CTL_CODE(FILE_DEVICE_UNKNOWN, 0x80A, METHOD_BUFFERED, FILE_ANY_ACCESS)

#define APPLE_DISPEXT_MAX_CRASHLOG_BYTES 1024u

typedef struct _APPLE_DISPEXT_CRASHLOG {
    uint32_t CrashCount;
    uint32_t RecoveryCount;
    uint32_t LastSlotIndex;
    uint32_t LastSwapCount;
    uint64_t LastCrashIova;
    uint32_t LastCrashSize;
    uint32_t DataLength;
    uint8_t  Data[APPLE_DISPEXT_MAX_CRASHLOG_BYTES];
    char     Summary[256];
} APPLE_DISPEXT_CRASHLOG;

#define IOCTL_APPLE_DISPEXT_GET_CRASHLOG \
    CTL_CODE(FILE_DEVICE_UNKNOWN, 0x80B, METHOD_BUFFERED, FILE_ANY_ACCESS)

#define APPLE_DISPEXT_MAX_DPTX_TRACE 64u

typedef struct _APPLE_DISPEXT_DPTX_TRACE_ENTRY {
    uint32_t Seq;
    uint32_t CallType;
    uint32_t Arg0;
    uint32_t Arg1;
    uint32_t Arg2;
    uint32_t Extra;   /* bits 0..15: rateMbps, 16..20: lanes, 21..24: LastStep, 25: inCfg, 26: skip, 27..31: State */
    uint32_t DeltaMs;
} APPLE_DISPEXT_DPTX_TRACE_ENTRY;

typedef struct _APPLE_DISPEXT_DPTX_TRACE {
    uint32_t TotalCalls;
    uint32_t Count;
    uint32_t FirstCount;
    uint32_t Reserved;
    APPLE_DISPEXT_DPTX_TRACE_ENTRY FirstEntries[APPLE_DISPEXT_MAX_DPTX_TRACE];
    APPLE_DISPEXT_DPTX_TRACE_ENTRY Entries[APPLE_DISPEXT_MAX_DPTX_TRACE];
} APPLE_DISPEXT_DPTX_TRACE;

#define IOCTL_APPLE_DISPEXT_GET_DPTX_TRACE \
    CTL_CODE(FILE_DEVICE_UNKNOWN, 0x80C, METHOD_BUFFERED, FILE_ANY_ACCESS)

#define APPLE_DISPEXT_SWAP_PATH_DIRECT    0u
#define APPLE_DISPEXT_SWAP_PATH_IBOOT     1u
#define APPLE_DISPEXT_SWAP_PATH_IOMFB     2u

typedef struct _APPLE_DISPEXT_IOMFB_INFO {
    uint32_t Supported;
    uint32_t DcpepReady;
    uint32_t OpenComplete;
    uint32_t SwapActive;
    uint32_t BringUpFailed;
    uint32_t OpenStep;
    uint32_t Boot1Step;
    int32_t  InitRc;
    int32_t  OpenRc;
    int32_t  Boot1Status;
    uint32_t OpenElapsedMs;
    uint32_t CallbacksSeen;
    uint32_t CallbacksUnknown;
    uint32_t LastUnknownCb;
    uint32_t PiodmaRequests;
    uint32_t PiodmaRejects;
    int32_t  ProbeA407Rc;
    int32_t  ProbeA408Rc;
    uint32_t ProbeA408Ret;
    uint32_t ProbeD589Seen;
    uint32_t D589Count;
    uint32_t D592Count;
    uint32_t D589InLen;
    uint32_t LastSwapId;
    uint32_t PiodmaSharedRoot;
    uint32_t ConsecSwapFailures;
    uint32_t FallbackCount;
    uint32_t ActiveSwapPath;
    uint32_t PiodmaReady;
    uint32_t MemdescAllocs;
    uint32_t IomfbDisabledAfterCrash;
    uint32_t DcpDartErr;
    uint32_t DispDartErr;
    uint32_t LastCbCount;
    uint32_t LastCbTags[8];
} APPLE_DISPEXT_IOMFB_INFO;

#define IOCTL_APPLE_DISPEXT_GET_IOMFB \
    CTL_CODE(FILE_DEVICE_UNKNOWN, 0x80D, METHOD_BUFFERED, FILE_ANY_ACCESS)

typedef struct _APPLE_DISPEXT_HDR_REQ {
    uint32_t EnableHdr;
} APPLE_DISPEXT_HDR_REQ;

typedef struct _APPLE_DISPEXT_HDR_INFO {
    uint32_t Supported;
    uint32_t Active;
    uint32_t HdrColorIdx;
    uint32_t SdrColorIdx;
    uint32_t ActiveColorIdx;
    uint32_t SurfaceFourcc;
} APPLE_DISPEXT_HDR_INFO;

#define IOCTL_APPLE_DISPEXT_SET_HDR_MODE \
    CTL_CODE(FILE_DEVICE_UNKNOWN, 0x80E, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_APPLE_DISPEXT_GET_HDR_INFO \
    CTL_CODE(FILE_DEVICE_UNKNOWN, 0x80F, METHOD_BUFFERED, FILE_ANY_ACCESS)

/* External DisplayPort Audio (DCP EP 0x29 DCPAVAudioInterface) */
#define APPLE_DISPEXT_MAX_AUDIO_MODES     32u
#define APPLE_DISPEXT_AUDIO_COOKIE_SIZE   24u

typedef struct _APPLE_DISPEXT_AUDIO_MODE {
    uint32_t SampleRate;
    uint32_t SampleBits;
    uint32_t Channels;
    uint32_t Reserved;
    uint8_t  Cookie[APPLE_DISPEXT_AUDIO_COOKIE_SIZE];
} APPLE_DISPEXT_AUDIO_MODE;

typedef struct _APPLE_DISPEXT_AUDIO_INFO {
    uint32_t Announced;
    uint32_t Open;
    uint32_t LinkStarted;
    uint32_t SlotIndex;
    uint32_t PortIndex;
    uint32_t ConnectionCookie;
    uint32_t AvChannel;
    uint32_t CmdSetVersion;
    uint32_t ModeCount;
    uint32_t ElementsBytes;
    int32_t  LastError;
    uint32_t AuxRxCount;
    char     ServiceName[64];
    char     ProviderClass[64];
    APPLE_DISPEXT_AUDIO_MODE Modes[APPLE_DISPEXT_MAX_AUDIO_MODES];
} APPLE_DISPEXT_AUDIO_INFO;

typedef struct _APPLE_DISPEXT_AUDIO_START_REQ {
    uint32_t SampleRate;
    uint32_t SampleBits;
    uint32_t Channels;
    uint32_t Flags;
} APPLE_DISPEXT_AUDIO_START_REQ;

typedef struct _APPLE_DISPEXT_AUDIO_START_RESP {
    uint32_t SlotIndex;
    uint32_t ConnectionCookie;
    uint32_t MatchedRate;
    uint32_t MatchedBits;
    uint32_t MatchedChannels;
    int32_t  LastError;
    uint8_t  Cookie[APPLE_DISPEXT_AUDIO_COOKIE_SIZE];
} APPLE_DISPEXT_AUDIO_START_RESP;

#define IOCTL_APPLE_DISPEXT_GET_AUDIO_INFO \
    CTL_CODE(FILE_DEVICE_UNKNOWN, 0x810, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_APPLE_DISPEXT_AUDIO_START \
    CTL_CODE(FILE_DEVICE_UNKNOWN, 0x811, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_APPLE_DISPEXT_AUDIO_STOP \
    CTL_CODE(FILE_DEVICE_UNKNOWN, 0x812, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_APPLE_DISPEXT_AUDIO_PROBE \
    CTL_CODE(FILE_DEVICE_UNKNOWN, 0x813, METHOD_BUFFERED, FILE_ANY_ACCESS)
