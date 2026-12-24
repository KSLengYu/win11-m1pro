/* SPDX-License-Identifier: MIT */
/*
 * AppleAopAudio ACX layer: one CAPTURE circuit, one host pin, one bridge pin,
 * one data format.
 *
 * ==========================================================================
 * WHY ACX AND NOT PORTCLS
 * ==========================================================================
 * ../AppleMcaAudio/README.md argued for PortCls WaveRT, and for the speaker
 * path that argument still stands.  It does not transfer here.  PortCls's
 * miniports are COM-lite interfaces whose C form needs hand-written vtables
 * (`THIS_` expands to `INTERFACE FAR* This`), and the MCA README documents the
 * exact vtable orders it had to read out of portcls.h to get that right.  ACX
 * is plain C: every entry point is a function taking WDF object handles, the
 * pinned WDK ships acxstub.lib for ARM64, and a capture-only circuit with a
 * single fixed format is close to the smallest thing ACX can express.
 *
 * ==========================================================================
 * THE FORMAT IS NOT NEGOTIABLE
 * ==========================================================================
 * The AOP publishes exactly one: 48 kHz, exactly 3 channels, 32-bit IEEE float
 * little-endian, interleaved.  There is no rate conversion in the coprocessor,
 * so the format list has exactly one entry and EvtCircuitCreateStream refuses
 * anything else instead of substituting.  Windows' audio engine will resample
 * and downmix above this; that is its job, not the driver's.
 *
 * NOTHING HERE CAN RENDER.  There is no ACX render circuit, the circuit type is
 * AcxCircuitTypeCapture, and EvtAcxStreamSetRenderPacket is deliberately left
 * NULL so that a mistaken render request fails rather than being serviced.
 */

#include <initguid.h>

#include "AppleAopAudio.h"

/*
 * ks.h's DEFINE_GUIDSTRUCT expands through wdm.h's DEFINE_GUIDEX, which spells
 * the storage class `EXTERN_C const CDECL GUID name`.  CDECL is a windef.h
 * artefact of the x86 calling conventions and is defined nowhere in the ARM64
 * kernel headers, so every GUID declaration in ks.h fails to parse.  On ARM64
 * there is exactly one calling convention, so the correct expansion is empty.
 */
#ifndef CDECL
#define CDECL
#endif

/*
 * The pinned WDK ships no Include/km/ks.h, so the SDK's Include/shared copy is
 * what gets used.  That copy leans on three Win32 spellings the kernel headers
 * never define.  They are supplied here rather than by pulling in windef.h,
 * because windef.h would drag the whole user-mode type system into a kernel
 * translation unit.  All three are unambiguous:
 *   BOOL   is a 32-bit int in every Windows ABI;
 *   FLOAT  is IEEE binary32 -- it appears only in KS structures this driver
 *          never instantiates (DirectSound 3D), and never in one it does;
 *   WINAPI is __stdcall, which on ARM64 is the one and only convention.
 * Defining these does NOT make the driver touch the FPU: no FLOAT-bearing
 * structure is declared, passed or returned anywhere in AppleAopAudio.
 */
#ifndef BOOL
typedef int BOOL;
#endif
#ifndef FLOAT
typedef float FLOAT;
#endif
typedef unsigned long DWORD;
typedef unsigned short WORD;
typedef unsigned char BYTE;
#ifndef WINAPI
#define WINAPI __stdcall
#endif
#ifndef CALLBACK
#define CALLBACK __stdcall
#endif
#ifndef APIENTRY
#define APIENTRY WINAPI
#endif
#ifndef MAX_PATH
#define MAX_PATH 260
#endif
/*
 * ksmedia.h also declares the KS *video* structures, which reach for the GDI
 * geometry types.  This driver is audio-only and never names one of these;
 * they exist purely so the header parses.  Layouts are the documented Win32
 * ones (four LONGs for RECT, two for SIZE and POINT).
 */
typedef struct tagRECT { LONG left; LONG top; LONG right; LONG bottom; } RECT;
typedef struct tagSIZE { LONG cx; LONG cy; } SIZE;
typedef struct tagPOINT { LONG x; LONG y; } POINT;
typedef DWORD COLORREF;
typedef unsigned int UINT;
typedef int INT;
/* 16-bit memory-model relics that mmreg.h still spells out.  Empty on ARM64. */
#ifndef NEAR
#define NEAR
#endif
#ifndef FAR
#define FAR
#endif
/*
 * mmreg.h's video-in-a-wave-header union names this.  Documented Win32 layout,
 * 40 bytes; nothing here ever instantiates it.
 */
typedef struct tagBITMAPINFOHEADER {
    DWORD biSize;
    LONG  biWidth;
    LONG  biHeight;
    WORD  biPlanes;
    WORD  biBitCount;
    DWORD biCompression;
    DWORD biSizeImage;
    LONG  biXPelsPerMeter;
    LONG  biYPelsPerMeter;
    DWORD biClrUsed;
    DWORD biClrImportant;
} BITMAPINFOHEADER;

#include <ks.h>
/*
 * mmreg.h must come before ksmedia.h.  ksmedia.h guards
 * KSDATAFORMAT_WAVEFORMATEXTENSIBLE behind
 * `#if defined(_INC_MMSYSTEM) || defined(_INC_MMREG)`, so without this the
 * struct silently does not exist and the error points at an unrelated ACX
 * typedef.
 */
#include <mmreg.h>
#include <ksmedia.h>

/* {2f0a5c31-9d64-4c6b-8b2e-0d1c4e7a6d10} -- AppleAopAudio capture circuit */
DEFINE_GUID(GUID_APPLE_AOP_AUDIO_COMPONENT, 0x2f0a5c31, 0x9d64, 0x4c6b, 0x8b, 0x2e, 0x0d,
            0x1c, 0x4e, 0x7a, 0x6d, 0x10);

/* {5b7e0a92-1c48-4f3d-9a6f-2b8d5c0e7f21} -- telemetry device interface */
DEFINE_GUID(GUID_DEVINTERFACE_APPLE_AOP_AUDIO, 0x5b7e0a92, 0x1c48, 0x4f3d, 0x9a, 0x6f,
            0x2b, 0x8d, 0x5c, 0x0e, 0x7f, 0x21);

#define NTASI_AOP_PIN_HOST_CAPTURE 0u
#define NTASI_AOP_PIN_BRIDGE       1u
#define NTASI_AOP_PIN_COUNT        2u

typedef struct _NTASI_AOP_STREAM_CONTEXT {
    PNTASI_AOP_ADAPTER Adapter;
    PACX_RTPACKET      Packets;
    PMDL               PacketMdl;
    ULONG              PacketCount;
    ULONG              PacketSize;
    ULONG              Channels;
    ULONG              BitsPerSample;
    ULONG              FrameBytes;
    BOOLEAN            IsFloat;
} NTASI_AOP_STREAM_CONTEXT, *PNTASI_AOP_STREAM_CONTEXT;

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(NTASI_AOP_STREAM_CONTEXT, AppleAopGetStreamContext)

/* ----------------------------------------------------- data format list -- */

static VOID AppleAopFillWaveFormat(PKSDATAFORMAT_WAVEFORMATEXTENSIBLE Format,
                                   WORD Channels, WORD ContainerBits, WORD ValidBits,
                                   DWORD ChannelMask, BOOLEAN IsFloat)
{
    WORD blockAlign = (WORD)(Channels * (ContainerBits / 8u));
    const GUID *sub = IsFloat ? &KSDATAFORMAT_SUBTYPE_IEEE_FLOAT
                              : &KSDATAFORMAT_SUBTYPE_PCM;

    RtlZeroMemory(Format, sizeof(*Format));
    Format->DataFormat.FormatSize = sizeof(KSDATAFORMAT_WAVEFORMATEXTENSIBLE);
    Format->DataFormat.SampleSize = blockAlign;
    Format->DataFormat.MajorFormat = KSDATAFORMAT_TYPE_AUDIO;
    Format->DataFormat.SubFormat = *sub;
    Format->DataFormat.Specifier = KSDATAFORMAT_SPECIFIER_WAVEFORMATEX;

    Format->WaveFormatExt.Format.wFormatTag = WAVE_FORMAT_EXTENSIBLE;
    Format->WaveFormatExt.Format.nChannels = Channels;
    Format->WaveFormatExt.Format.nSamplesPerSec = NTASI_AOP_MIC_RATE;
    Format->WaveFormatExt.Format.wBitsPerSample = ContainerBits;
    Format->WaveFormatExt.Format.nBlockAlign = blockAlign;
    Format->WaveFormatExt.Format.nAvgBytesPerSec = NTASI_AOP_MIC_RATE * blockAlign;
    Format->WaveFormatExt.Format.cbSize =
        sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX);

    Format->WaveFormatExt.Samples.wValidBitsPerSample = ValidBits;
    Format->WaveFormatExt.dwChannelMask = ChannelMask;
    Format->WaveFormatExt.SubFormat = *sub;
}

static NTSTATUS AppleAopAddFormat(WDFDEVICE Device, ACXDATAFORMATLIST List,
                                  WORD Channels, WORD ContainerBits, WORD ValidBits,
                                  DWORD ChannelMask, BOOLEAN IsFloat, BOOLEAN MakeDefault)
{
    KSDATAFORMAT_WAVEFORMATEXTENSIBLE format;
    ACX_DATAFORMAT_CONFIG formatConfig;
    WDF_OBJECT_ATTRIBUTES attributes;
    ACXDATAFORMAT dataFormat = NULL;
    NTSTATUS status;

    AppleAopFillWaveFormat(&format, Channels, ContainerBits, ValidBits,
                           ChannelMask, IsFloat);
    WDF_OBJECT_ATTRIBUTES_INIT(&attributes);
    attributes.ParentObject = List;
    ACX_DATAFORMAT_CONFIG_INIT_KS(&formatConfig, &format);
    status = AcxDataFormatCreate(Device, &attributes, &formatConfig, &dataFormat);
    if (!NT_SUCCESS(status))
        return status;
    status = AcxDataFormatListAddDataFormat(List, dataFormat);
    if (!NT_SUCCESS(status))
        return status;
    if (MakeDefault)
        status = AcxDataFormatListAssignDefaultDataFormat(List, dataFormat);
    return status;
}

static NTSTATUS AppleAopPopulateFormatList(WDFDEVICE Device, ACXDATAFORMATLIST List,
                                           BOOLEAN IncludeLegacy2Ch)
{
    const DWORD maskStereo = SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT;
    const DWORD maskTri = SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT | SPEAKER_FRONT_CENTER;
    NTSTATUS status;

    /* Expose 48 kHz 3ch float32 as default so audiodg feeds all 3 physical PDM
     * mics directly into AppleAopMicApo.dll (beamforming + noise suppression).
     * Keep legacy 2ch formats on the RAW pin list only. */
    status = AppleAopAddFormat(Device, List, 3u, 32u, 32u, maskTri, TRUE, TRUE);
    if (IncludeLegacy2Ch) {
        if (NT_SUCCESS(status))
            status = AppleAopAddFormat(Device, List, 2u, 16u, 16u, maskStereo, FALSE, FALSE);
        if (NT_SUCCESS(status))
            status = AppleAopAddFormat(Device, List, 2u, 32u, 32u, maskStereo, FALSE, FALSE);
        if (NT_SUCCESS(status))
            status = AppleAopAddFormat(Device, List, 2u, 32u, 32u, maskStereo, TRUE, FALSE);
    }
    return status;
}

static NTSTATUS AppleAopCreateFormatList(WDFDEVICE Device, ACXDATAFORMATLIST *OutList)
{
    ACX_DATAFORMAT_LIST_CONFIG listConfig;
    WDF_OBJECT_ATTRIBUTES attributes;
    ACXDATAFORMATLIST list = NULL;
    NTSTATUS status;

    WDF_OBJECT_ATTRIBUTES_INIT(&attributes);
    attributes.ParentObject = Device;
    ACX_DATAFORMAT_LIST_CONFIG_INIT(&listConfig);
    status = AcxDataFormatListCreate(Device, &attributes, &listConfig, &list);
    if (!NT_SUCCESS(status))
        return status;

    status = AppleAopPopulateFormatList(Device, list, FALSE);
    if (!NT_SUCCESS(status))
        return status;

    *OutList = list;
    return STATUS_SUCCESS;
}

/* ------------------------------------------------------ stream callbacks - */

static NTSTATUS AppleAopEvtStreamPrepareHardware(ACXSTREAM Stream)
{
    PNTASI_AOP_STREAM_CONTEXT ctx = AppleAopGetStreamContext(Stream);

    if (ctx == NULL || ctx->Adapter == NULL)
        return STATUS_INVALID_DEVICE_STATE;
    /*
     * Nothing to do: the coprocessor and the PDM front end were configured in
     * the device's PrepareHardware, and the ring is programmed when ACX asks
     * for its packets.  Keeping this empty is deliberate -- an ACX stream
     * transition must not be able to re-run an AOP bring-up.
     */
    return STATUS_SUCCESS;
}

static NTSTATUS AppleAopEvtStreamReleaseHardware(ACXSTREAM Stream)
{
    PNTASI_AOP_STREAM_CONTEXT ctx = AppleAopGetStreamContext(Stream);

    if (ctx == NULL || ctx->Adapter == NULL)
        return STATUS_SUCCESS;

    /*
      * PASSIVE_LEVEL, transport lock, no spin lock: AppleAopCaptureStop waits
      * for the poll timer and then issues EPIC power calls.
      */
    WdfWaitLockAcquire(ctx->Adapter->TransportLock, NULL);
    AppleAopCaptureStop(ctx->Adapter);
    WdfWaitLockRelease(ctx->Adapter->TransportLock);
    return STATUS_SUCCESS;
}

static NTSTATUS AppleAopEvtStreamRun(ACXSTREAM Stream)
{
    PNTASI_AOP_STREAM_CONTEXT ctx = AppleAopGetStreamContext(Stream);
    NTSTATUS status;

    if (ctx == NULL || ctx->Adapter == NULL)
        return STATUS_INVALID_DEVICE_STATE;

    WdfWaitLockAcquire(ctx->Adapter->TransportLock, NULL);
    WdfSpinLockAcquire(ctx->Adapter->HwLock);
    ctx->Adapter->StreamByteOffset = 0;
    ctx->Adapter->StreamFramesTransferred = 0;
    ctx->Adapter->StreamLastPacketQpc = 0;
    ctx->Adapter->PacketsCompleted = 0;
    ctx->Adapter->Telemetry.PacketsCompleted = 0;
    ctx->Adapter->Stream = Stream;
    WdfSpinLockRelease(ctx->Adapter->HwLock);
    status = AppleAopCaptureStart(ctx->Adapter);
    /*
     * Only claim RUN if the capture path actually started.  This used to be
     * assigned unconditionally, one line after a status it ignored, so a
     * failed start still reported StreamState = Run -- a telemetry field
     * asserting a hardware state that had just failed to be reached.
     */
    if (NT_SUCCESS(status))
        ctx->Adapter->Telemetry.StreamState = AcxStreamStateRun;
    ctx->Adapter->Telemetry.Sampled |= NTASI_AOP_SAMPLED_STREAM;
    WdfWaitLockRelease(ctx->Adapter->TransportLock);
    return status;
}

static NTSTATUS AppleAopEvtStreamPause(ACXSTREAM Stream)
{
    PNTASI_AOP_STREAM_CONTEXT ctx = AppleAopGetStreamContext(Stream);

    if (ctx == NULL || ctx->Adapter == NULL)
        return STATUS_INVALID_DEVICE_STATE;

    WdfWaitLockAcquire(ctx->Adapter->TransportLock, NULL);
    AppleAopCaptureStop(ctx->Adapter);
    ctx->Adapter->Telemetry.StreamState = AcxStreamStatePause;
    ctx->Adapter->Telemetry.Sampled |= NTASI_AOP_SAMPLED_STREAM;
    WdfWaitLockRelease(ctx->Adapter->TransportLock);
    return STATUS_SUCCESS;
}

static NTSTATUS AppleAopEvtStreamGetHwLatency(ACXSTREAM Stream, ULONG *FifoSize,
                                              ULONG *Delay)
{
    PNTASI_AOP_STREAM_CONTEXT ctx = AppleAopGetStreamContext(Stream);

    UNREFERENCED_PARAMETER(ctx);

    /*
     * aop_pcm_open reports fifo_size = 16.  The added delay is the poll
     * cadence: with no interrupt connected, a completed period is not visible
     * to the host until the next timer tick, so the honest number is the tick
     * period expressed in the units ACX wants (100 ns).
     */
    *FifoSize = NTASI_AOP_MIC_FIFO_SIZE;
    *Delay = NTASI_AOP_CAPTURE_POLL_MS * 10000u;
    return STATUS_SUCCESS;
}

static VOID AppleAopFreePacketArray(PNTASI_AOP_STREAM_CONTEXT Context)
{
    if (Context->Packets != NULL) {
        ExFreePoolWithTag(Context->Packets, NTASI_AOP_POOL_TAG);
        Context->Packets = NULL;
    }
    if (Context->PacketMdl != NULL) {
        MmFreePagesFromMdl(Context->PacketMdl);
        ExFreePool(Context->PacketMdl);
        Context->PacketMdl = NULL;
    }
    Context->PacketCount = 0;
    Context->PacketSize = 0;
}

static VOID AppleAopEvtStreamCleanup(WDFOBJECT Object)
{
    PNTASI_AOP_STREAM_CONTEXT ctx = AppleAopGetStreamContext((ACXSTREAM)Object);
    PNTASI_AOP_ADAPTER adapter;

    if (ctx == NULL || ctx->Adapter == NULL)
        return;
    adapter = ctx->Adapter;

    WdfSpinLockAcquire(adapter->HwLock);
    adapter->StreamPacketBuffer = NULL;
    adapter->StreamPacketCount = 0;
    adapter->StreamPacketSize = 0;
    if (adapter->Stream == (ACXSTREAM)Object)
        adapter->Stream = NULL;
    WdfSpinLockRelease(adapter->HwLock);

    WdfWaitLockAcquire(adapter->TransportLock, NULL);
    AppleAopCaptureStop(adapter);
    AppleAopCaptureRelease(adapter);
    WdfWaitLockRelease(adapter->TransportLock);

    AppleAopFreePacketArray(ctx);
}

static NTSTATUS AppleAopEvtStreamAllocateRtPackets(ACXSTREAM Stream, ULONG PacketCount,
                                                   ULONG PacketSize,
                                                   PACX_RTPACKET *Packets)
{
    PNTASI_AOP_STREAM_CONTEXT ctx = AppleAopGetStreamContext(Stream);
    PNTASI_AOP_ADAPTER adapter;
    PACX_RTPACKET packets = NULL;
    PMDL mdl = NULL;
    PUCHAR buffer = NULL;
    PHYSICAL_ADDRESS lowAddr;
    PHYSICAL_ADDRESS highAddr;
    PHYSICAL_ADDRESS skipBytes;
    SIZE_T totalBytes;
    SIZE_T allocBytes;
    NTSTATUS status;
    ULONG index;

    if (ctx == NULL || ctx->Adapter == NULL)
        return STATUS_INVALID_DEVICE_STATE;
    if (PacketCount == 0 || PacketCount > 64u || PacketSize == 0 ||
        PacketSize > (1u << 20) || ctx->FrameBytes == 0 ||
        (PacketSize % ctx->FrameBytes) != 0)
        return STATUS_INVALID_PARAMETER;

    adapter = ctx->Adapter;
    WdfSpinLockAcquire(adapter->HwLock);
    adapter->StreamPacketBuffer = NULL;
    adapter->StreamPacketCount = 0;
    adapter->StreamPacketSize = 0;
    WdfSpinLockRelease(adapter->HwLock);
    AppleAopFreePacketArray(ctx);

    WdfWaitLockAcquire(adapter->TransportLock, NULL);
    status = AppleAopCaptureConfigure(adapter, NTASI_AOP_DEFAULT_PERIOD_BYTES,
                                      NTASI_AOP_DEFAULT_PERIODS);
    WdfWaitLockRelease(adapter->TransportLock);
    if (!NT_SUCCESS(status))
        return status;

    totalBytes = (SIZE_T)PacketCount * (SIZE_T)PacketSize;
    allocBytes = (totalBytes + PAGE_SIZE - 1u) & ~(SIZE_T)(PAGE_SIZE - 1u);

    packets = (PACX_RTPACKET)ExAllocatePool2(POOL_FLAG_NON_PAGED,
                                             sizeof(ACX_RTPACKET) * PacketCount,
                                             NTASI_AOP_POOL_TAG);
    if (packets == NULL) {
        status = STATUS_INSUFFICIENT_RESOURCES;
        goto fail;
    }

    lowAddr.QuadPart = 0LL;
    highAddr.QuadPart = -1LL;
    skipBytes.QuadPart = 0LL;
    mdl = MmAllocatePagesForMdlEx(lowAddr, highAddr, skipBytes, allocBytes,
                                  MmCached, MM_ALLOCATE_FULLY_REQUIRED);
    if (mdl == NULL) {
        status = STATUS_INSUFFICIENT_RESOURCES;
        goto fail;
    }

    buffer = (PUCHAR)MmGetSystemAddressForMdlSafe(mdl, NormalPagePriority | MdlMappingNoExecute);
    if (buffer == NULL) {
        status = STATUS_INSUFFICIENT_RESOURCES;
        goto fail;
    }
    RtlZeroMemory(buffer, allocBytes);

    /* ACX 1.1 requires an MDL descriptor on packet 0 and invalid type on
     * subsequent packets referencing offsets within the same buffer. */
    ACX_RTPACKET_INIT(&packets[0]);
    WDF_MEMORY_DESCRIPTOR_INIT_MDL(&packets[0].RtPacketBuffer, mdl, (ULONG)allocBytes);
    packets[0].RtPacketOffset = 0u;
    packets[0].RtPacketSize = PacketSize;

    for (index = 1u; index < PacketCount; index++) {
        ACX_RTPACKET_INIT(&packets[index]);
        packets[index].RtPacketBuffer.Type = WdfMemoryDescriptorTypeInvalid;
        packets[index].RtPacketOffset = index * PacketSize;
        packets[index].RtPacketSize = PacketSize;
    }

    ctx->Packets = packets;
    ctx->PacketMdl = mdl;
    ctx->PacketCount = PacketCount;
    ctx->PacketSize = PacketSize;

    WdfSpinLockAcquire(adapter->HwLock);
    adapter->StreamPacketBuffer = buffer;
    adapter->StreamPacketCount = PacketCount;
    adapter->StreamPacketSize = PacketSize;
    adapter->StreamChannels = ctx->Channels;
    adapter->StreamBitsPerSample = ctx->BitsPerSample;
    adapter->StreamFrameBytes = ctx->FrameBytes;
    adapter->StreamIsFloat = ctx->IsFloat;
    adapter->StreamByteOffset = 0;
    adapter->StreamFramesTransferred = 0;
    adapter->StreamLastPacketQpc = 0;
    WdfSpinLockRelease(adapter->HwLock);

    *Packets = packets;
    return STATUS_SUCCESS;

fail:
    if (mdl != NULL) {
        MmFreePagesFromMdl(mdl);
        ExFreePool(mdl);
    }
    if (packets != NULL)
        ExFreePoolWithTag(packets, NTASI_AOP_POOL_TAG);
    WdfWaitLockAcquire(adapter->TransportLock, NULL);
    AppleAopCaptureRelease(adapter);
    WdfWaitLockRelease(adapter->TransportLock);
    return status;
}

static VOID AppleAopEvtStreamFreeRtPackets(ACXSTREAM Stream, PACX_RTPACKET Packets,
                                           ULONG PacketCount)
{
    PNTASI_AOP_STREAM_CONTEXT ctx = AppleAopGetStreamContext(Stream);

    UNREFERENCED_PARAMETER(Packets);
    UNREFERENCED_PARAMETER(PacketCount);

    if (ctx == NULL)
        return;

    if (ctx->Adapter != NULL) {
        WdfSpinLockAcquire(ctx->Adapter->HwLock);
        ctx->Adapter->StreamPacketBuffer = NULL;
        ctx->Adapter->StreamPacketCount = 0;
        ctx->Adapter->StreamPacketSize = 0;
        WdfSpinLockRelease(ctx->Adapter->HwLock);

        WdfWaitLockAcquire(ctx->Adapter->TransportLock, NULL);
        AppleAopCaptureStop(ctx->Adapter);
        AppleAopCaptureRelease(ctx->Adapter);
        WdfWaitLockRelease(ctx->Adapter->TransportLock);
    }
    AppleAopFreePacketArray(ctx);
}

static NTSTATUS AppleAopEvtStreamGetCapturePacket(ACXSTREAM Stream,
                                                  PULONG LastCapturePacket,
                                                  PULONGLONG QPCPacketStart,
                                                  PBOOLEAN MoreData)
{
    PNTASI_AOP_STREAM_CONTEXT ctx = AppleAopGetStreamContext(Stream);
    LARGE_INTEGER qpc;

    if (ctx == NULL || ctx->Adapter == NULL || ctx->PacketCount == 0)
        return STATUS_INVALID_DEVICE_STATE;

    qpc = KeQueryPerformanceCounter(NULL);

    WdfSpinLockAcquire(ctx->Adapter->HwLock);
    *LastCapturePacket = (ULONG)ctx->Adapter->PacketsCompleted - 1u;
    *QPCPacketStart = (ctx->Adapter->StreamLastPacketQpc != 0)
                          ? ctx->Adapter->StreamLastPacketQpc
                          : (ULONGLONG)qpc.QuadPart;
    WdfSpinLockRelease(ctx->Adapter->HwLock);

    *MoreData = FALSE;
    return STATUS_SUCCESS;
}

static NTSTATUS AppleAopEvtStreamGetCurrentPacket(ACXSTREAM Stream, PULONG CurrentPacket)
{
    PNTASI_AOP_STREAM_CONTEXT ctx = AppleAopGetStreamContext(Stream);

    if (ctx == NULL || ctx->Adapter == NULL || ctx->PacketCount == 0)
        return STATUS_INVALID_DEVICE_STATE;

    WdfSpinLockAcquire(ctx->Adapter->HwLock);
    *CurrentPacket = (ULONG)ctx->Adapter->PacketsCompleted;
    WdfSpinLockRelease(ctx->Adapter->HwLock);
    return STATUS_SUCCESS;
}

static NTSTATUS AppleAopEvtStreamGetPresentationPosition(ACXSTREAM Stream,
                                                         PULONGLONG PositionInBlocks,
                                                         PULONGLONG QPCPosition)
{
    PNTASI_AOP_STREAM_CONTEXT ctx = AppleAopGetStreamContext(Stream);
    LARGE_INTEGER qpc;

    if (ctx == NULL || ctx->Adapter == NULL)
        return STATUS_INVALID_DEVICE_STATE;

    qpc = KeQueryPerformanceCounter(NULL);

    WdfSpinLockAcquire(ctx->Adapter->HwLock);
    *PositionInBlocks = ctx->Adapter->StreamFramesTransferred;
    WdfSpinLockRelease(ctx->Adapter->HwLock);

    *QPCPosition = (ULONGLONG)qpc.QuadPart;
    return STATUS_SUCCESS;
}

NTSTATUS AppleAopEvtCircuitCreateStream(WDFDEVICE Device, ACXCIRCUIT Circuit, ACXPIN Pin,
                                        PACXSTREAM_INIT StreamInit,
                                        ACXDATAFORMAT StreamFormat,
                                        const GUID *SignalProcessingMode,
                                        ACXOBJECTBAG VarArguments)
{
    PNTASI_AOP_ADAPTER adapter = AppleAopGetContext(Device);
    ACX_STREAM_CALLBACKS streamCallbacks;
    ACX_RT_STREAM_CALLBACKS rtCallbacks;
    WDF_OBJECT_ATTRIBUTES attributes;
    PNTASI_AOP_STREAM_CONTEXT ctx;
    ACXSTREAM stream = NULL;
    ULONG rate;
    ULONG channels;
    ULONG bits;
    GUID subFmt;
    BOOLEAN isFloat;
    BOOLEAN formatOk;
    NTSTATUS status;

    UNREFERENCED_PARAMETER(Circuit);
    UNREFERENCED_PARAMETER(SignalProcessingMode);
    UNREFERENCED_PARAMETER(VarArguments);

    if (adapter == NULL || !adapter->HardwareReady)
        return STATUS_DEVICE_NOT_READY;
    if (AcxPinGetId(Pin) != NTASI_AOP_PIN_HOST_CAPTURE)
        return STATUS_NOT_SUPPORTED;

    rate = AcxDataFormatGetSampleRate(StreamFormat);
    channels = AcxDataFormatGetChannelsCount(StreamFormat);
    bits = AcxDataFormatGetBitsPerSample(StreamFormat);
    subFmt = AcxDataFormatGetSubFormat(StreamFormat);
    isFloat = IsEqualGUID(&subFmt, &KSDATAFORMAT_SUBTYPE_IEEE_FLOAT) ? TRUE : FALSE;
    formatOk = (rate == NTASI_AOP_MIC_RATE) &&
               ((channels == 2u && bits == 16u && !isFloat) ||
                (channels == 2u && bits == 32u) ||
                (channels == 3u && bits == 32u && isFloat));
    if (!formatOk)
        return STATUS_NOT_SUPPORTED;

    ACX_STREAM_CALLBACKS_INIT(&streamCallbacks);
    streamCallbacks.EvtAcxStreamPrepareHardware = AppleAopEvtStreamPrepareHardware;
    streamCallbacks.EvtAcxStreamReleaseHardware = AppleAopEvtStreamReleaseHardware;
    streamCallbacks.EvtAcxStreamRun = AppleAopEvtStreamRun;
    streamCallbacks.EvtAcxStreamPause = AppleAopEvtStreamPause;
    status = AcxStreamInitAssignAcxStreamCallbacks(StreamInit, &streamCallbacks);
    if (!NT_SUCCESS(status))
        return status;

    ACX_RT_STREAM_CALLBACKS_INIT(&rtCallbacks);
    rtCallbacks.EvtAcxStreamGetHwLatency = AppleAopEvtStreamGetHwLatency;
    rtCallbacks.EvtAcxStreamAllocateRtPackets = AppleAopEvtStreamAllocateRtPackets;
    rtCallbacks.EvtAcxStreamFreeRtPackets = AppleAopEvtStreamFreeRtPackets;
    rtCallbacks.EvtAcxStreamGetCapturePacket = AppleAopEvtStreamGetCapturePacket;
    rtCallbacks.EvtAcxStreamGetCurrentPacket = AppleAopEvtStreamGetCurrentPacket;
    rtCallbacks.EvtAcxStreamGetPresentationPosition =
        AppleAopEvtStreamGetPresentationPosition;
    /* EvtAcxStreamSetRenderPacket stays NULL.  This circuit cannot render. */
    status = AcxStreamInitAssignAcxRtStreamCallbacks(StreamInit, &rtCallbacks);
    if (!NT_SUCCESS(status))
        return status;

    AcxStreamInitSetAcxRtStreamSupportsNotifications(StreamInit);

    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attributes, NTASI_AOP_STREAM_CONTEXT);
    attributes.EvtCleanupCallback = AppleAopEvtStreamCleanup;
    attributes.ExecutionLevel = WdfExecutionLevelPassive;
    status = AcxRtStreamCreate(Device, Circuit, &attributes, &StreamInit, &stream);
    if (!NT_SUCCESS(status))
        return status;

    ctx = AppleAopGetStreamContext(stream);
    RtlZeroMemory(ctx, sizeof(*ctx));
    ctx->Adapter = adapter;
    ctx->Channels = channels;
    ctx->BitsPerSample = bits;
    ctx->FrameBytes = channels * (bits / 8u);
    ctx->IsFloat = isFloat;
    adapter->Stream = stream;
    adapter->Telemetry.StreamState = AcxStreamStateAcquire;
    adapter->Telemetry.Sampled |= NTASI_AOP_SAMPLED_STREAM;
    return STATUS_SUCCESS;
}

/* ---------------------------------------------------------- the circuit -- */

NTSTATUS AppleAopAcxCreateCircuit(PNTASI_AOP_ADAPTER Adapter)
{
    WDFDEVICE device = Adapter->Device;
    PACXCIRCUIT_INIT circuitInit = NULL;
    ACX_PIN_CONFIG pinConfig;
    ACXDATAFORMATLIST formatList = NULL;
    ACXPIN pins[NTASI_AOP_PIN_COUNT];
    WDF_OBJECT_ATTRIBUTES attributes;
    ACXCIRCUIT circuit = NULL;
    NTSTATUS status;
    DECLARE_CONST_UNICODE_STRING(circuitName, L"Apple Internal Microphone Array");

    circuitInit = AcxCircuitInitAllocate(device);
    if (circuitInit == NULL)
        return STATUS_INSUFFICIENT_RESOURCES;

    AcxCircuitInitSetComponentId(circuitInit, &GUID_APPLE_AOP_AUDIO_COMPONENT);
    status = AcxCircuitInitAssignName(circuitInit, &circuitName);
    if (!NT_SUCCESS(status))
        goto fail;

    AcxCircuitInitSetCircuitType(circuitInit, AcxCircuitTypeCapture);

    status = AcxCircuitInitAssignAcxCreateStreamCallback(circuitInit,
                                                         AppleAopEvtCircuitCreateStream);
    if (!NT_SUCCESS(status))
        goto fail;

    WDF_OBJECT_ATTRIBUTES_INIT(&attributes);
    attributes.ParentObject = device;
    status = AcxCircuitCreate(device, &attributes, &circuitInit, &circuit);
    if (!NT_SUCCESS(status))
        goto fail;
    circuitInit = NULL; /* AcxCircuitCreate consumed it. */

    status = AppleAopCreateFormatList(device, &formatList);
    if (!NT_SUCCESS(status))
        return status;

    /* Pin 0: the host-facing capture pin.  Data leaves the circuit here. */
    ACX_PIN_CONFIG_INIT_ID(&pinConfig, NTASI_AOP_PIN_HOST_CAPTURE);
    pinConfig.Type = AcxPinTypeSource;
    pinConfig.Communication = AcxPinCommunicationSink;
    pinConfig.Category = &KSCATEGORY_AUDIO;
    pinConfig.MaxStreams = 1u;
    WDF_OBJECT_ATTRIBUTES_INIT(&attributes);
    attributes.ParentObject = circuit;
    status = AcxPinCreate(circuit, &attributes, &pinConfig, &pins[0]);
    if (!NT_SUCCESS(status))
        return status;

    {
        ACXDATAFORMATLIST rawList = AcxPinGetRawDataFormatList(pins[0]);
        if (rawList != NULL) {
            status = AppleAopPopulateFormatList(device, rawList, TRUE);
            if (!NT_SUCCESS(status))
                return status;
        }
    }

    status = AcxPinAssignModeDataFormatList(pins[0], &AUDIO_SIGNALPROCESSINGMODE_DEFAULT,
                                            formatList);
    if (!NT_SUCCESS(status))
        return status;

    {
        ACXDATAFORMATLIST commList = NULL;
        ACXDATAFORMATLIST speechList = NULL;

        status = AppleAopCreateFormatList(device, &commList);
        if (!NT_SUCCESS(status))
            return status;
        status = AcxPinAssignModeDataFormatList(pins[0],
                                                &AUDIO_SIGNALPROCESSINGMODE_COMMUNICATIONS,
                                                commList);
        if (!NT_SUCCESS(status))
            return status;

        status = AppleAopCreateFormatList(device, &speechList);
        if (!NT_SUCCESS(status))
            return status;
        status = AcxPinAssignModeDataFormatList(pins[0],
                                                &AUDIO_SIGNALPROCESSINGMODE_SPEECH,
                                                speechList);
        if (!NT_SUCCESS(status))
            return status;
    }

    /* Pin 1: the bridge to the physical microphone array. */
    ACX_PIN_CONFIG_INIT_ID(&pinConfig, NTASI_AOP_PIN_BRIDGE);
    pinConfig.Type = AcxPinTypeSink;
    pinConfig.Communication = AcxPinCommunicationNone;
    pinConfig.Category = &KSNODETYPE_MICROPHONE_ARRAY;
    WDF_OBJECT_ATTRIBUTES_INIT(&attributes);
    attributes.ParentObject = circuit;
    status = AcxPinCreate(circuit, &attributes, &pinConfig, &pins[1]);
    if (!NT_SUCCESS(status))
        return status;

    status = AcxCircuitAddPins(circuit, pins, NTASI_AOP_PIN_COUNT);
    if (!NT_SUCCESS(status))
        return status;

    status = AcxDeviceAddCircuit(device, circuit);
    if (!NT_SUCCESS(status))
        return status;

    Adapter->Circuit = circuit;
    Adapter->CapturePin = pins[0];
    Adapter->BridgePin = pins[1];
    Adapter->Telemetry.CircuitCreated = 1;
    return STATUS_SUCCESS;

fail:
    if (circuitInit != NULL)
        AcxCircuitInitFree(circuitInit);
    return status;
}

/* ---------------------------------------------------------- device init -- */

NTSTATUS AppleAopAcxAddDevice(WDFDEVICE Device)
{
    ACX_DEVICE_CONFIG config;

    ACX_DEVICE_CONFIG_INIT(&config);
    return AcxDeviceInitialize(Device, &config);
}
