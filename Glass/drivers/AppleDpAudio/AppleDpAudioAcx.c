/* SPDX-License-Identifier: MIT */
/*
 * AppleDpAudioAcx.c -- ACX render circuit for external DisplayPort Audio.
 * Mirrors the proven AppleMcaAcxHeadphone.c structure with hardware mute,
 * volume (-64..0 dB), jack presence notifications, and 48 kHz 16-bit /
 * 24-in-32-bit stereo formats.
 */
#include <initguid.h>

#include "AppleDpAudio.h"
#include "../AppleMcaAudio/AppleMcaKsCompat.h"
#include <ks.h>
#include <mmreg.h>
#include <ksmedia.h>

/* {7e2c4a91-6b34-4f10-a58d-2c91b8f0d402} -- AppleDpAudio render circuit */
DEFINE_GUID(GUID_APPLE_DPAUDIO_COMPONENT, 0x7e2c4a91, 0x6b34, 0x4f10,
            0xa5, 0x8d, 0x2c, 0x91, 0xb8, 0xf0, 0xd4, 0x02);

#define DPA_PIN_HOST_RENDER 0u
#define DPA_PIN_BRIDGE      1u
#define DPA_PIN_COUNT       2u
#define DPA_MAX_RT_PACKETS  64u

#define DPA_VOL_MIN_FIXED   (-64 * 65536)
#define DPA_VOL_MAX_FIXED   (0)
#define DPA_VOL_STEP_FIXED  (32768) /* 0.5 dB */

typedef struct _DPA_OBJ_CTX {
    PDPA_DEVICE_CONTEXT Dev;
} DPA_OBJ_CTX, *PDPA_OBJ_CTX;

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(DPA_OBJ_CTX, DpaGetObjContext)

typedef struct _DPA_STREAM_CTX {
    PDPA_DEVICE_CONTEXT Dev;
    ACXSTREAM           Stream;
    PACX_RTPACKET       Packets;
    PUCHAR              PacketBuffers[DPA_MAX_RT_PACKETS];
    PMDL                PacketMdls[DPA_MAX_RT_PACKETS];
    ULONG               PacketOffsets[DPA_MAX_RT_PACKETS];
    ULONG               PacketCount;
    ULONG               PacketSize;
    ULONG               ReadOffset;
    ULONG               CurrentPacket;
    ULONG               LastClientPacket;
    BOOLEAN             ClientPacketValid;
    BOOLEAN             EosSeen;
    ULONG               EosPacket;
    ULONG               EosLength;
    ULONGLONG           FramesRendered;
    ULONGLONG           LastPacketQpc;
    ULONG               SampleRate;
    ULONG               SampleBits;
    ULONG               FrameBytes;
    BOOLEAN             Running;
} DPA_STREAM_CTX, *PDPA_STREAM_CTX;

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(DPA_STREAM_CTX, DpaGetStreamContext)

static NTSTATUS DpaEvtMuteAssign(ACXMUTE Mute, ULONG Channel, ULONG State)
{
    PDPA_OBJ_CTX o = DpaGetObjContext(Mute);
    UNREFERENCED_PARAMETER(Channel);
    if (!o || !o->Dev) return STATUS_INVALID_DEVICE_STATE;
    o->Dev->Muted = (State != 0u);
    return STATUS_SUCCESS;
}

static NTSTATUS DpaEvtMuteRetrieve(ACXMUTE Mute, ULONG Channel, ULONG *State)
{
    PDPA_OBJ_CTX o = DpaGetObjContext(Mute);
    UNREFERENCED_PARAMETER(Channel);
    if (!State || !o || !o->Dev) return STATUS_INVALID_PARAMETER;
    *State = o->Dev->Muted ? 1u : 0u;
    return STATUS_SUCCESS;
}

static NTSTATUS DpaEvtVolAssign(ACXVOLUME Volume, ULONG Channel, LONG Level)
{
    PDPA_OBJ_CTX o = DpaGetObjContext(Volume);
    int32_t HalfDb;
    if (!o || !o->Dev) return STATUS_INVALID_DEVICE_STATE;
    if (Level < DPA_VOL_MIN_FIXED) Level = DPA_VOL_MIN_FIXED;
    if (Level > DPA_VOL_MAX_FIXED) Level = DPA_VOL_MAX_FIXED;
    HalfDb = Level / DPA_VOL_STEP_FIXED;
    if (Channel == (ULONG)-1) {
        o->Dev->VolumeHalfDb[0] = HalfDb;
        o->Dev->VolumeHalfDb[1] = HalfDb;
    } else if (Channel < 2u) {
        o->Dev->VolumeHalfDb[Channel] = HalfDb;
    }
    return STATUS_SUCCESS;
}

static NTSTATUS DpaEvtVolRetrieve(ACXVOLUME Volume, ULONG Channel, LONG *Level)
{
    PDPA_OBJ_CTX o = DpaGetObjContext(Volume);
    ULONG idx = (Channel == (ULONG)-1 || Channel >= 2u) ? 0u : Channel;
    if (!Level || !o || !o->Dev) return STATUS_INVALID_PARAMETER;
    *Level = o->Dev->VolumeHalfDb[idx] * DPA_VOL_STEP_FIXED;
    return STATUS_SUCCESS;
}

static NTSTATUS DpaEvtJackPresence(ACXJACK Jack, PBOOLEAN IsConnected)
{
    PDPA_OBJ_CTX o = DpaGetObjContext(Jack);
    if (!IsConnected || !o || !o->Dev) return STATUS_INVALID_PARAMETER;
    *IsConnected = o->Dev->MonitorConnected ? TRUE : FALSE;
    return STATUS_SUCCESS;
}

static VOID DpaFillFormat(PKSDATAFORMAT_WAVEFORMATEXTENSIBLE Fmt, ULONG Rate,
                          ULONG ContainerBits, ULONG ValidBits)
{
    WORD BlockAlign = (WORD)(2u * (ContainerBits / 8u));
    RtlZeroMemory(Fmt, sizeof(*Fmt));
    Fmt->DataFormat.FormatSize = sizeof(KSDATAFORMAT_WAVEFORMATEXTENSIBLE);
    Fmt->DataFormat.SampleSize = BlockAlign;
    Fmt->DataFormat.MajorFormat = KSDATAFORMAT_TYPE_AUDIO;
    Fmt->DataFormat.SubFormat = KSDATAFORMAT_SUBTYPE_PCM;
    Fmt->DataFormat.Specifier = KSDATAFORMAT_SPECIFIER_WAVEFORMATEX;
    Fmt->WaveFormatExt.Format.wFormatTag = WAVE_FORMAT_EXTENSIBLE;
    Fmt->WaveFormatExt.Format.nChannels = 2;
    Fmt->WaveFormatExt.Format.nSamplesPerSec = Rate;
    Fmt->WaveFormatExt.Format.wBitsPerSample = (WORD)ContainerBits;
    Fmt->WaveFormatExt.Format.nBlockAlign = BlockAlign;
    Fmt->WaveFormatExt.Format.nAvgBytesPerSec = Rate * BlockAlign;
    Fmt->WaveFormatExt.Format.cbSize = sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX);
    Fmt->WaveFormatExt.Samples.wValidBitsPerSample = (WORD)ValidBits;
    Fmt->WaveFormatExt.dwChannelMask = SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT;
    Fmt->WaveFormatExt.SubFormat = KSDATAFORMAT_SUBTYPE_PCM;
}

static NTSTATUS DpaCreateFormatList(WDFDEVICE Device, ACXDATAFORMATLIST *OutList)
{
    KSDATAFORMAT_WAVEFORMATEXTENSIBLE Fmt;
    ACX_DATAFORMAT_CONFIG FmtCfg;
    ACX_DATAFORMAT_LIST_CONFIG ListCfg;
    WDF_OBJECT_ATTRIBUTES Attr;
    ACXDATAFORMATLIST List = NULL;
    ACXDATAFORMAT Df16 = NULL;
    ACXDATAFORMAT Df24 = NULL;
    NTSTATUS St;

    WDF_OBJECT_ATTRIBUTES_INIT(&Attr);
    Attr.ParentObject = Device;
    ACX_DATAFORMAT_LIST_CONFIG_INIT(&ListCfg);
    St = AcxDataFormatListCreate(Device, &Attr, &ListCfg, &List);
    if (!NT_SUCCESS(St)) return St;

    DpaFillFormat(&Fmt, 48000u, 16u, 16u);
    WDF_OBJECT_ATTRIBUTES_INIT(&Attr);
    Attr.ParentObject = List;
    ACX_DATAFORMAT_CONFIG_INIT_KS(&FmtCfg, &Fmt);
    St = AcxDataFormatCreate(Device, &Attr, &FmtCfg, &Df16);
    if (!NT_SUCCESS(St)) return St;
    St = AcxDataFormatListAddDataFormat(List, Df16);
    if (!NT_SUCCESS(St)) return St;

    DpaFillFormat(&Fmt, 48000u, 32u, 24u);
    WDF_OBJECT_ATTRIBUTES_INIT(&Attr);
    Attr.ParentObject = List;
    ACX_DATAFORMAT_CONFIG_INIT_KS(&FmtCfg, &Fmt);
    St = AcxDataFormatCreate(Device, &Attr, &FmtCfg, &Df24);
    if (!NT_SUCCESS(St)) return St;
    St = AcxDataFormatListAddDataFormat(List, Df24);
    if (!NT_SUCCESS(St)) return St;

    St = AcxDataFormatListAssignDefaultDataFormat(List, Df16);
    if (!NT_SUCCESS(St)) return St;
    *OutList = List;
    return STATUS_SUCCESS;
}

/* Called with Ctx->StreamLock held! */
VOID DpaAcxPullFramesLocked(
    _Inout_ PDPA_DEVICE_CONTEXT Ctx,
    _Out_writes_bytes_(PeriodBytes) uint8_t *Dst,
    _In_ uint32_t PeriodFrames,
    _In_ uint32_t PeriodBytes,
    _In_ uint32_t Bits,
    _Out_ BOOLEAN *OutUnderrun)
{
    PDPA_STREAM_CTX s = (PDPA_STREAM_CTX)Ctx->AcxStreamCtx;
    uint32_t Remaining = PeriodBytes;
    uint32_t OutOff = 0u;
    int32_t GainQ15 = ntasi_dpaud_db_half_to_q15(
        (Ctx->VolumeHalfDb[0] + Ctx->VolumeHalfDb[1]) / 2);
    BOOLEAN Muted = Ctx->Muted;
    BOOLEAN HadData = FALSE;

    *OutUnderrun = FALSE;
    if (s == NULL || !s->Running || s->PacketCount == 0u || s->PacketSize == 0u) {
        RtlZeroMemory(Dst, PeriodBytes);
        return;
    }

    while (Remaining > 0u) {
        ULONG PktIdx = s->ReadOffset / s->PacketSize;
        ULONG InPkt = s->ReadOffset % s->PacketSize;
        ULONG Space = s->PacketSize - InPkt;
        ULONG Chunk = (Remaining < Space) ? Remaining : Space;
        ULONG Frames = Chunk / s->FrameBytes;
        BOOLEAN HaveClient = (s->ClientPacketValid &&
                              ((s->LastClientPacket - s->CurrentPacket) < 0x80000000u));
        ULONG CopyBytes = 0u;

        if (PktIdx >= s->PacketCount) {
            s->ReadOffset = 0u;
            break;
        }
        if (HaveClient) {
            CopyBytes = Chunk;
            if (s->EosSeen) {
                if (s->CurrentPacket == s->EosPacket) {
                    if (InPkt >= s->EosLength) CopyBytes = 0u;
                    else if (InPkt + CopyBytes > s->EosLength) {
                        CopyBytes = s->EosLength - InPkt;
                        CopyBytes -= CopyBytes % s->FrameBytes;
                    }
                } else if ((s->CurrentPacket - s->EosPacket) < 0x80000000u) {
                    CopyBytes = 0u;
                }
            }
        }
        if (CopyBytes > 0u) {
            PUCHAR Src = s->PacketBuffers[PktIdx] + s->PacketOffsets[PktIdx] + InPkt;
            ULONG CopyFrames = CopyBytes / s->FrameBytes;
            if (Bits == 16u) {
                ntasi_dpaud_convert_s16((int16_t *)(Dst + OutOff), (const int16_t *)Src,
                                        CopyFrames, GainQ15, Muted);
            } else {
                ntasi_dpaud_convert_s24in32_to_s24le((int32_t *)(Dst + OutOff), (const int32_t *)Src,
                                                     CopyFrames, GainQ15, Muted);
            }
            HadData = TRUE;
        }
        if (CopyBytes < Chunk) {
            RtlZeroMemory(Dst + OutOff + CopyBytes, Chunk - CopyBytes);
        }
        OutOff += Chunk;
        Remaining -= Chunk;
        s->ReadOffset += Chunk;
        s->FramesRendered += Frames;
        Ctx->FramesRendered += Frames;

        if ((s->ReadOffset % s->PacketSize) == 0u) {
            LARGE_INTEGER Qpc = KeQueryPerformanceCounter(NULL);
            ULONG Completed = s->CurrentPacket;
            s->LastPacketQpc = (ULONGLONG)Qpc.QuadPart;
            s->CurrentPacket++;
            if (s->ReadOffset >= s->PacketSize * s->PacketCount) {
                s->ReadOffset = 0u;
            }
            if (Ctx->PendingNotifyCount < DPA_MAX_PENDING_NOTIFIES) {
                DPA_PACKET_NOTIFY *Pn = &Ctx->PendingNotifies[Ctx->PendingNotifyCount++];
                WdfObjectReference(s->Stream);
                Pn->Stream = s->Stream;
                Pn->Packet = Completed;
                Pn->Qpc = s->LastPacketQpc;
            }
        }
    }
    UNREFERENCED_PARAMETER(PeriodFrames);
    if (!HadData && s->ClientPacketValid && !s->EosSeen) {
        *OutUnderrun = TRUE;
    }
}

static VOID DpaFreePackets(PDPA_STREAM_CTX s)
{
    ULONG i;
    if (s->Packets != NULL) {
        ExFreePoolWithTag(s->Packets, DPA_TAG);
        s->Packets = NULL;
    }
    for (i = 0u; i < DPA_MAX_RT_PACKETS; i++) {
        if (s->PacketMdls[i] != NULL) {
            IoFreeMdl(s->PacketMdls[i]);
            s->PacketMdls[i] = NULL;
        }
        if (s->PacketBuffers[i] != NULL) {
            ExFreePoolWithTag(s->PacketBuffers[i], DPA_TAG);
            s->PacketBuffers[i] = NULL;
        }
        s->PacketOffsets[i] = 0u;
    }
    s->PacketCount = 0u;
    s->PacketSize = 0u;
    s->ReadOffset = 0u;
    s->CurrentPacket = 0u;
    s->ClientPacketValid = FALSE;
    s->EosSeen = FALSE;
}

static NTSTATUS DpaEvtStreamPrepare(ACXSTREAM Stream)
{
    UNREFERENCED_PARAMETER(Stream);
    return STATUS_SUCCESS;
}

static NTSTATUS DpaEvtStreamRelease(ACXSTREAM Stream)
{
    PDPA_STREAM_CTX s = DpaGetStreamContext(Stream);
    if (s && s->Dev) DpaSioStopStream(s->Dev);
    return STATUS_SUCCESS;
}

static NTSTATUS DpaEvtStreamRun(ACXSTREAM Stream)
{
    PDPA_STREAM_CTX s = DpaGetStreamContext(Stream);
    NTSTATUS St;
    if (!s || !s->Dev) return STATUS_INVALID_DEVICE_STATE;

    WdfSpinLockAcquire(s->Dev->StreamLock);
    s->Running = TRUE;
    s->Dev->AcxStreamRunning = TRUE;
    WdfSpinLockRelease(s->Dev->StreamLock);

    St = DpaSioStartStream(s->Dev, s->SampleRate, s->SampleBits, 2u);
    if (!NT_SUCCESS(St)) {
        WdfSpinLockAcquire(s->Dev->StreamLock);
        s->Running = FALSE;
        s->Dev->AcxStreamRunning = FALSE;
        WdfSpinLockRelease(s->Dev->StreamLock);
    }
    return St;
}

static NTSTATUS DpaEvtStreamPause(ACXSTREAM Stream)
{
    PDPA_STREAM_CTX s = DpaGetStreamContext(Stream);
    if (!s || !s->Dev) return STATUS_INVALID_DEVICE_STATE;
    WdfSpinLockAcquire(s->Dev->StreamLock);
    s->Running = FALSE;
    s->Dev->AcxStreamRunning = FALSE;
    WdfSpinLockRelease(s->Dev->StreamLock);
    DpaSioStopStream(s->Dev);
    return STATUS_SUCCESS;
}

static NTSTATUS DpaEvtStreamGetLatency(ACXSTREAM Stream, ULONG *FifoSize, ULONG *Delay)
{
    UNREFERENCED_PARAMETER(Stream);
    *FifoSize = 0x800u;
    *Delay = 0u;
    return STATUS_SUCCESS;
}

static NTSTATUS DpaEvtStreamAllocRtPackets(ACXSTREAM Stream, ULONG PacketCount,
                                           ULONG PacketSize, PACX_RTPACKET *Packets)
{
    PDPA_STREAM_CTX s = DpaGetStreamContext(Stream);
    PACX_RTPACKET Pkts = NULL;
    ULONG AllocBytes;
    ULONG FirstOff;
    ULONG i;

    if (!s || !s->Dev) return STATUS_INVALID_DEVICE_STATE;
    if (PacketCount == 0u || PacketSize == 0u ||
        (PacketSize % s->FrameBytes) != 0u ||
        PacketCount > DPA_MAX_RT_PACKETS || PacketSize > (1u << 20)) {
        return STATUS_INVALID_PARAMETER;
    }
    DpaFreePackets(s);
    AllocBytes = ((PacketSize + PAGE_SIZE - 1u) / PAGE_SIZE) * PAGE_SIZE;
    FirstOff = AllocBytes - PacketSize;
    Pkts = (PACX_RTPACKET)ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(ACX_RTPACKET) * PacketCount, DPA_TAG);
    if (!Pkts) return STATUS_INSUFFICIENT_RESOURCES;

    for (i = 0u; i < PacketCount; i++) {
        PUCHAR Buf = (PUCHAR)ExAllocatePool2(POOL_FLAG_NON_PAGED, AllocBytes, DPA_TAG);
        PMDL Mdl = Buf ? IoAllocateMdl(Buf, AllocBytes, FALSE, FALSE, NULL) : NULL;
        if (!Buf || !Mdl) {
            if (Mdl) IoFreeMdl(Mdl);
            if (Buf) ExFreePoolWithTag(Buf, DPA_TAG);
            DpaFreePackets(s);
            ExFreePoolWithTag(Pkts, DPA_TAG);
            return STATUS_INSUFFICIENT_RESOURCES;
        }
        MmBuildMdlForNonPagedPool(Mdl);
        s->PacketBuffers[i] = Buf;
        s->PacketMdls[i] = Mdl;
        s->PacketOffsets[i] = (i == 0u) ? FirstOff : 0u;
        ACX_RTPACKET_INIT(&Pkts[i]);
        WDF_MEMORY_DESCRIPTOR_INIT_MDL(&Pkts[i].RtPacketBuffer, Mdl, AllocBytes);
        Pkts[i].RtPacketOffset = s->PacketOffsets[i];
        Pkts[i].RtPacketSize = PacketSize;
    }
    WdfSpinLockAcquire(s->Dev->StreamLock);
    s->Packets = Pkts;
    s->PacketCount = PacketCount;
    s->PacketSize = PacketSize;
    s->ReadOffset = 0u;
    s->CurrentPacket = 0u;
    s->FramesRendered = 0u;
    s->ClientPacketValid = FALSE;
    s->EosSeen = FALSE;
    WdfSpinLockRelease(s->Dev->StreamLock);
    *Packets = Pkts;
    return STATUS_SUCCESS;
}

static VOID DpaEvtStreamFreeRtPackets(ACXSTREAM Stream, PACX_RTPACKET Packets, ULONG PacketCount)
{
    PDPA_STREAM_CTX s = DpaGetStreamContext(Stream);
    UNREFERENCED_PARAMETER(Packets);
    UNREFERENCED_PARAMETER(PacketCount);
    if (!s) return;
    if (s->Dev) {
        WdfSpinLockAcquire(s->Dev->StreamLock);
        s->Running = FALSE;
        WdfSpinLockRelease(s->Dev->StreamLock);
    }
    DpaFreePackets(s);
}

static NTSTATUS DpaEvtStreamSetRenderPacket(ACXSTREAM Stream, ULONG Packet,
                                            ULONG Flags, ULONG EosPacketLength)
{
    PDPA_STREAM_CTX s = DpaGetStreamContext(Stream);
    if (!s || !s->Dev || s->PacketCount == 0u) return STATUS_INVALID_DEVICE_STATE;
    WdfSpinLockAcquire(s->Dev->StreamLock);
    if (s->EosSeen) {
        WdfSpinLockRelease(s->Dev->StreamLock);
        return STATUS_INVALID_DEVICE_STATE;
    }
    s->LastClientPacket = Packet;
    s->ClientPacketValid = TRUE;
    if ((Flags & (ULONG)KSSTREAM_HEADER_OPTIONSF_ENDOFSTREAM) != 0u) {
        s->EosSeen = TRUE;
        s->EosPacket = Packet;
        s->EosLength = (EosPacketLength < s->PacketSize) ? EosPacketLength : s->PacketSize;
    }
    WdfSpinLockRelease(s->Dev->StreamLock);
    return STATUS_SUCCESS;
}

static NTSTATUS DpaEvtStreamGetCurrentPacket(ACXSTREAM Stream, PULONG CurrentPacket)
{
    PDPA_STREAM_CTX s = DpaGetStreamContext(Stream);
    if (!s || !s->Dev || s->PacketCount == 0u) return STATUS_INVALID_DEVICE_STATE;
    WdfSpinLockAcquire(s->Dev->StreamLock);
    *CurrentPacket = s->CurrentPacket;
    WdfSpinLockRelease(s->Dev->StreamLock);
    return STATUS_SUCCESS;
}

static NTSTATUS DpaEvtStreamGetPosition(ACXSTREAM Stream, PULONGLONG PositionInBlocks,
                                        PULONGLONG QPCPosition)
{
    PDPA_STREAM_CTX s = DpaGetStreamContext(Stream);
    LARGE_INTEGER Qpc;
    if (!s || !s->Dev) return STATUS_INVALID_DEVICE_STATE;
    Qpc = KeQueryPerformanceCounter(NULL);
    WdfSpinLockAcquire(s->Dev->StreamLock);
    *PositionInBlocks = s->FramesRendered;
    WdfSpinLockRelease(s->Dev->StreamLock);
    *QPCPosition = (ULONGLONG)Qpc.QuadPart;
    return STATUS_SUCCESS;
}

static VOID DpaEvtStreamCleanup(WDFOBJECT Object)
{
    PDPA_STREAM_CTX s = DpaGetStreamContext((ACXSTREAM)Object);
    if (s && s->Dev) {
        WdfSpinLockAcquire(s->Dev->StreamLock);
        s->Running = FALSE;
        if (s->Dev->AcxStreamCtx == s) {
            s->Dev->AcxStreamCtx = NULL;
            s->Dev->AcxStreamRunning = FALSE;
        }
        WdfSpinLockRelease(s->Dev->StreamLock);
        DpaFreePackets(s);
    }
}

static NTSTATUS DpaEvtCreateStream(
    WDFDEVICE Device,
    ACXCIRCUIT Circuit,
    ACXPIN Pin,
    PACXSTREAM_INIT StreamInit,
    ACXDATAFORMAT StreamFormat,
    const GUID *SignalProcessingMode,
    ACXOBJECTBAG VarArguments)
{
    PDPA_DEVICE_CONTEXT Ctx = DpaGetContext(Device);
    ACX_STREAM_CALLBACKS Scb;
    ACX_RT_STREAM_CALLBACKS RtCb;
    WDF_OBJECT_ATTRIBUTES Attr;
    ACXSTREAM Stream = NULL;
    PDPA_STREAM_CTX s;
    const KSDATAFORMAT_WAVEFORMATEXTENSIBLE *Wf;
    ULONG Rate, Bits, FrameBytes;
    NTSTATUS St;

    UNREFERENCED_PARAMETER(Pin);
    UNREFERENCED_PARAMETER(SignalProcessingMode);
    UNREFERENCED_PARAMETER(VarArguments);

    Wf = (const KSDATAFORMAT_WAVEFORMATEXTENSIBLE *)AcxDataFormatGetKsDataFormat(StreamFormat);
    if (!Wf || Wf->WaveFormatExt.Format.nChannels != 2u ||
        Wf->WaveFormatExt.Format.nSamplesPerSec != 48000u) {
        return STATUS_NOT_SUPPORTED;
    }
    Rate = Wf->WaveFormatExt.Format.nSamplesPerSec;
    if (Wf->WaveFormatExt.Format.wBitsPerSample == 16u) {
        Bits = 16u;
        FrameBytes = 4u;
    } else if (Wf->WaveFormatExt.Format.wBitsPerSample == 32u) {
        Bits = 24u;
        FrameBytes = 8u;
    } else {
        return STATUS_NOT_SUPPORTED;
    }

    ACX_STREAM_CALLBACKS_INIT(&Scb);
    Scb.EvtAcxStreamPrepareHardware = DpaEvtStreamPrepare;
    Scb.EvtAcxStreamReleaseHardware = DpaEvtStreamRelease;
    Scb.EvtAcxStreamRun = DpaEvtStreamRun;
    Scb.EvtAcxStreamPause = DpaEvtStreamPause;
    St = AcxStreamInitAssignAcxStreamCallbacks(StreamInit, &Scb);
    if (!NT_SUCCESS(St)) return St;

    ACX_RT_STREAM_CALLBACKS_INIT(&RtCb);
    RtCb.EvtAcxStreamGetHwLatency = DpaEvtStreamGetLatency;
    RtCb.EvtAcxStreamAllocateRtPackets = DpaEvtStreamAllocRtPackets;
    RtCb.EvtAcxStreamFreeRtPackets = DpaEvtStreamFreeRtPackets;
    RtCb.EvtAcxStreamSetRenderPacket = DpaEvtStreamSetRenderPacket;
    RtCb.EvtAcxStreamGetCurrentPacket = DpaEvtStreamGetCurrentPacket;
    RtCb.EvtAcxStreamGetPresentationPosition = DpaEvtStreamGetPosition;
    St = AcxStreamInitAssignAcxRtStreamCallbacks(StreamInit, &RtCb);
    if (!NT_SUCCESS(St)) return St;

    AcxStreamInitSetAcxRtStreamSupportsNotifications(StreamInit);

    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&Attr, DPA_STREAM_CTX);
    Attr.EvtCleanupCallback = DpaEvtStreamCleanup;
    St = AcxRtStreamCreate(Device, Circuit, &Attr, &StreamInit, &Stream);
    if (!NT_SUCCESS(St)) return St;

    s = DpaGetStreamContext(Stream);
    RtlZeroMemory(s, sizeof(*s));
    s->Dev = Ctx;
    s->Stream = Stream;
    s->SampleRate = Rate;
    s->SampleBits = Bits;
    s->FrameBytes = FrameBytes;

    WdfSpinLockAcquire(Ctx->StreamLock);
    if (Ctx->AcxStreamCtx != NULL) {
        WdfSpinLockRelease(Ctx->StreamLock);
        s->Dev = NULL;
        return STATUS_DEVICE_BUSY;
    }
    Ctx->AcxStreamCtx = s;
    WdfSpinLockRelease(Ctx->StreamLock);
    return STATUS_SUCCESS;
}

NTSTATUS DpaAcxPrepareDeviceInit(_Inout_ PWDFDEVICE_INIT DeviceInit)
{
    ACX_DEVICEINIT_CONFIG Cfg;
    ACX_DEVICEINIT_CONFIG_INIT(&Cfg);
    return AcxDeviceInitInitialize(DeviceInit, &Cfg);
}

NTSTATUS DpaAcxInitializeDevice(_Inout_ PDPA_DEVICE_CONTEXT Ctx)
{
    ACX_DEVICE_CONFIG Cfg;
    ACX_DEVICE_CONFIG_INIT(&Cfg);
    return AcxDeviceInitialize(Ctx->Device, &Cfg);
}

NTSTATUS DpaAcxCreateCircuit(_Inout_ PDPA_DEVICE_CONTEXT Ctx)
{
    WDFDEVICE Device = Ctx->Device;
    PACXCIRCUIT_INIT Init = NULL;
    ACXCIRCUIT Circuit = NULL;
    ACX_MUTE_CALLBACKS MuteCb;
    ACX_MUTE_CONFIG MuteCfg;
    ACX_VOLUME_CALLBACKS VolCb;
    ACX_VOLUME_CONFIG VolCfg;
    ACX_PIN_CONFIG PinCfg;
    ACX_JACK_CALLBACKS JackCb;
    ACX_JACK_CONFIG JackCfg;
    ACXMUTE MuteElem = NULL;
    ACXVOLUME VolElem = NULL;
    ACXELEMENT Elems[2];
    ACXDATAFORMATLIST FmtList = NULL;
    ACXPIN Pins[DPA_PIN_COUNT];
    ACXJACK Jack = NULL;
    WDF_OBJECT_ATTRIBUTES Attr;
    PDPA_OBJ_CTX Obj;
    NTSTATUS St;
    DECLARE_CONST_UNICODE_STRING(CircuitName, L"Apple DisplayPort Audio");

    Init = AcxCircuitInitAllocate(Device);
    if (!Init) return STATUS_INSUFFICIENT_RESOURCES;
    AcxCircuitInitSetComponentId(Init, &GUID_APPLE_DPAUDIO_COMPONENT);
    St = AcxCircuitInitAssignName(Init, &CircuitName);
    if (!NT_SUCCESS(St)) goto fail;
    AcxCircuitInitSetCircuitType(Init, AcxCircuitTypeRender);
    St = AcxCircuitInitAssignAcxCreateStreamCallback(Init, DpaEvtCreateStream);
    if (!NT_SUCCESS(St)) goto fail;

    WDF_OBJECT_ATTRIBUTES_INIT(&Attr);
    Attr.ParentObject = Device;
    St = AcxCircuitCreate(Device, &Attr, &Init, &Circuit);
    if (!NT_SUCCESS(St)) goto fail;
    Init = NULL;

    ACX_MUTE_CALLBACKS_INIT(&MuteCb);
    MuteCb.EvtAcxMuteAssignState = DpaEvtMuteAssign;
    MuteCb.EvtAcxMuteRetrieveState = DpaEvtMuteRetrieve;
    ACX_MUTE_CONFIG_INIT(&MuteCfg);
    MuteCfg.Name = &KSNODETYPE_MUTE;
    MuteCfg.ChannelsCount = 2u;
    MuteCfg.Callbacks = &MuteCb;
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&Attr, DPA_OBJ_CTX);
    Attr.ParentObject = Circuit;
    St = AcxMuteCreate(Circuit, &Attr, &MuteCfg, &MuteElem);
    if (!NT_SUCCESS(St)) return St;
    Obj = DpaGetObjContext(MuteElem);
    Obj->Dev = Ctx;

    ACX_VOLUME_CALLBACKS_INIT(&VolCb);
    VolCb.EvtAcxVolumeAssignLevel = DpaEvtVolAssign;
    VolCb.EvtAcxVolumeRetrieveLevel = DpaEvtVolRetrieve;
    ACX_VOLUME_CONFIG_INIT(&VolCfg);
    VolCfg.Name = &KSNODETYPE_VOLUME;
    VolCfg.ChannelsCount = 2u;
    VolCfg.Minimum = DPA_VOL_MIN_FIXED;
    VolCfg.Maximum = DPA_VOL_MAX_FIXED;
    VolCfg.SteppingDelta = DPA_VOL_STEP_FIXED;
    VolCfg.Callbacks = &VolCb;
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&Attr, DPA_OBJ_CTX);
    Attr.ParentObject = Circuit;
    St = AcxVolumeCreate(Circuit, &Attr, &VolCfg, &VolElem);
    if (!NT_SUCCESS(St)) return St;
    Obj = DpaGetObjContext(VolElem);
    Obj->Dev = Ctx;

    Elems[0] = (ACXELEMENT)MuteElem;
    Elems[1] = (ACXELEMENT)VolElem;
    St = AcxCircuitAddElements(Circuit, Elems, 2u);
    if (!NT_SUCCESS(St)) return St;

    St = DpaCreateFormatList(Device, &FmtList);
    if (!NT_SUCCESS(St)) return St;

    ACX_PIN_CONFIG_INIT_ID(&PinCfg, DPA_PIN_HOST_RENDER);
    PinCfg.Type = AcxPinTypeSink;
    PinCfg.Communication = AcxPinCommunicationSink;
    PinCfg.Category = &KSCATEGORY_AUDIO;
    WDF_OBJECT_ATTRIBUTES_INIT(&Attr);
    Attr.ParentObject = Circuit;
    St = AcxPinCreate(Circuit, &Attr, &PinCfg, &Pins[0]);
    if (!NT_SUCCESS(St)) return St;
    St = AcxPinAssignModeDataFormatList(Pins[0], &AUDIO_SIGNALPROCESSINGMODE_DEFAULT, FmtList);
    if (!NT_SUCCESS(St)) return St;

    ACX_PIN_CONFIG_INIT_ID(&PinCfg, DPA_PIN_BRIDGE);
    PinCfg.Type = AcxPinTypeSource;
    PinCfg.Communication = AcxPinCommunicationNone;
    PinCfg.Category = &KSNODETYPE_DISPLAYPORT_INTERFACE;
    WDF_OBJECT_ATTRIBUTES_INIT(&Attr);
    Attr.ParentObject = Circuit;
    St = AcxPinCreate(Circuit, &Attr, &PinCfg, &Pins[1]);
    if (!NT_SUCCESS(St)) return St;

    ACX_JACK_CALLBACKS_INIT(&JackCb);
    JackCb.EvtAcxJackRetrievePresenceState = DpaEvtJackPresence;
    ACX_JACK_CONFIG_INIT(&JackCfg);
    JackCfg.Flags = AcxJackConfigJackDetection;
    JackCfg.Callbacks = &JackCb;
    JackCfg.Description.ChannelMapping = SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT;
    JackCfg.Description.Color = 0x000000u;
    JackCfg.Description.ConnectionType = AcxConnTypeOtherDigital;
    JackCfg.Description.GeoLocation = AcxGeoLocHDMI;
    JackCfg.Description.GenLocation = AcxGenLocPrimaryBox;
    JackCfg.Description.PortConnection = AcxPortConnJack;
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&Attr, DPA_OBJ_CTX);
    Attr.ParentObject = Pins[1];
    St = AcxJackCreate(Pins[1], &Attr, &JackCfg, &Jack);
    if (!NT_SUCCESS(St)) return St;
    Obj = DpaGetObjContext(Jack);
    Obj->Dev = Ctx;

    St = AcxPinAddJacks(Pins[1], &Jack, 1u);
    if (!NT_SUCCESS(St)) return St;

    St = AcxCircuitAddPins(Circuit, Pins, DPA_PIN_COUNT);
    if (!NT_SUCCESS(St)) return St;

    St = AcxDeviceAddCircuit(Device, Circuit);
    if (!NT_SUCCESS(St)) return St;

    Ctx->AcxJack = Jack;
    Ctx->AcxCircuit = Circuit;
    return STATUS_SUCCESS;

fail:
    if (Init) AcxCircuitInitFree(Init);
    return St;
}
