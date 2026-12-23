/* SPDX-License-Identifier: MIT */
/*
 * AppleMcaAudio ACX layer, 3.5 mm headphone output half: one RENDER circuit
 * for the CS42L84 DAC on MCA cluster 2 unit A (ADMAC TX ch 8), with ACXJACK
 * plug detection and hardware ACXMUTE / ACXVOLUME controls.
 *
 * Kept separate from AppleMcaAcx.c (capture-only) and AppleMcaAcxRender.c
 * (internal 6-speaker safety-gated render) so none of the speaker safety
 * invariants are disturbed.
 */

#include <initguid.h>

#include "AppleMcaAudio.h"

#include "AppleMcaKsCompat.h"

#include <ks.h>
#include <mmreg.h>
#include <ksmedia.h>

/* {7c4a91e2-52d8-4b16-8e34-1f90c2a7b851} -- AppleMcaAudio headphone circuit */
DEFINE_GUID(GUID_APPLE_MCA_HEADPHONE_COMPONENT, 0x7c4a91e2, 0x52d8, 0x4b16, 0x8e, 0x34,
            0x1f, 0x90, 0xc2, 0xa7, 0xb8, 0x51);

#define NTASI_MCA_HP_PIN_HOST_RENDER 0u
#define NTASI_MCA_HP_PIN_BRIDGE      1u
#define NTASI_MCA_HP_PIN_COUNT       2u
#define NTASI_MCA_HP_MAX_RT_PACKETS  64u

#define NTASI_MCA_HP_VOL_MIN_FIXED   (-64 * 65536) /* -64.0 dB */
#define NTASI_MCA_HP_VOL_MAX_FIXED   (0)           /*   0.0 dB */
#define NTASI_MCA_HP_VOL_STEP_FIXED  (32768)       /*   0.5 dB */

typedef struct _NTASI_MCA_HP_OBJ_CTX {
    PNTASI_MCA_ADAPTER Adapter;
} NTASI_MCA_HP_OBJ_CTX, *PNTASI_MCA_HP_OBJ_CTX;

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(NTASI_MCA_HP_OBJ_CTX, AppleMcaGetHpObjContext)

typedef struct _NTASI_MCA_HP_STREAM_CONTEXT {
    PNTASI_MCA_ADAPTER Adapter;
    ACXSTREAM          Stream;
    PACX_RTPACKET      Packets;
    PUCHAR             PacketBuffers[NTASI_MCA_HP_MAX_RT_PACKETS];
    PMDL               PacketMdls[NTASI_MCA_HP_MAX_RT_PACKETS];
    ULONG              PacketOffsets[NTASI_MCA_HP_MAX_RT_PACKETS];
    ULONG              PacketCount;
    ULONG              PacketSize;
    ULONG              ReadOffset;
    ULONG              CurrentPacket;
    ULONG              LastClientPacket;
    BOOLEAN            ClientPacketValid;
    BOOLEAN            EosSeen;
    ULONG              EosPacket;
    ULONG              EosLength;
    ULONGLONG          FramesRendered;
    ULONGLONG          LastPacketQpc;
    ULONG              SampleRate;
    BOOLEAN            Running;
} NTASI_MCA_HP_STREAM_CONTEXT, *PNTASI_MCA_HP_STREAM_CONTEXT;

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(NTASI_MCA_HP_STREAM_CONTEXT,
                                   AppleMcaGetHpStreamContext)

/* ---------------------------------------------------------- jack & ctrls -- */

static NTSTATUS AppleMcaEvtHpJackRetrievePresence(ACXJACK Jack, PBOOLEAN IsConnected)
{
    PNTASI_MCA_HP_OBJ_CTX ctx = AppleMcaGetHpObjContext(Jack);

    if (IsConnected == NULL || ctx == NULL || ctx->Adapter == NULL) {
        return STATUS_INVALID_PARAMETER;
    }
    *IsConnected = (ctx->Adapter->JackTipState == NTASI_CS42L84_PLUG) ? TRUE : FALSE;
    return STATUS_SUCCESS;
}

VOID AppleMcaAcxNotifyHeadphoneJack(PNTASI_MCA_ADAPTER Adapter)
{
    if (Adapter != NULL && Adapter->AcxHeadphoneJack != NULL) {
        AcxJackChangeStateNotification((ACXJACK)Adapter->AcxHeadphoneJack);
    }
}

static NTSTATUS AppleMcaEvtHpMuteAssign(ACXMUTE Mute, ULONG Channel, ULONG State)
{
    PNTASI_MCA_HP_OBJ_CTX ctx = AppleMcaGetHpObjContext(Mute);

    UNREFERENCED_PARAMETER(Channel);
    if (ctx == NULL || ctx->Adapter == NULL) {
        return STATUS_INVALID_DEVICE_STATE;
    }
    return AppleMcaJackSetHeadphoneMute(ctx->Adapter, (State != 0u) ? TRUE : FALSE);
}

static NTSTATUS AppleMcaEvtHpMuteRetrieve(ACXMUTE Mute, ULONG Channel, ULONG *State)
{
    PNTASI_MCA_HP_OBJ_CTX ctx = AppleMcaGetHpObjContext(Mute);

    UNREFERENCED_PARAMETER(Channel);
    if (State == NULL || ctx == NULL || ctx->Adapter == NULL) {
        return STATUS_INVALID_PARAMETER;
    }
    *State = ctx->Adapter->HeadphoneMuted ? 1u : 0u;
    return STATUS_SUCCESS;
}

static NTSTATUS AppleMcaEvtHpVolumeAssign(ACXVOLUME Volume, ULONG Channel, LONG Level)
{
    PNTASI_MCA_HP_OBJ_CTX ctx = AppleMcaGetHpObjContext(Volume);
    LONG halfDb;

    if (ctx == NULL || ctx->Adapter == NULL) {
        return STATUS_INVALID_DEVICE_STATE;
    }
    if (Level < NTASI_MCA_HP_VOL_MIN_FIXED) {
        Level = NTASI_MCA_HP_VOL_MIN_FIXED;
    } else if (Level > NTASI_MCA_HP_VOL_MAX_FIXED) {
        Level = NTASI_MCA_HP_VOL_MAX_FIXED;
    }
    halfDb = Level / NTASI_MCA_HP_VOL_STEP_FIXED;
    return AppleMcaJackSetHeadphoneVolume(ctx->Adapter, Channel, halfDb);
}

static NTSTATUS AppleMcaEvtHpVolumeRetrieve(ACXVOLUME Volume, ULONG Channel, LONG *Level)
{
    PNTASI_MCA_HP_OBJ_CTX ctx = AppleMcaGetHpObjContext(Volume);
    ULONG idx = (Channel == (ULONG)-1 || Channel >= 2u) ? 0u : Channel;

    if (Level == NULL || ctx == NULL || ctx->Adapter == NULL) {
        return STATUS_INVALID_PARAMETER;
    }
    *Level = ctx->Adapter->HeadphoneVolHalfDb[idx] * NTASI_MCA_HP_VOL_STEP_FIXED;
    return STATUS_SUCCESS;
}

/* --------------------------------------------------------------- format --- */

static VOID AppleMcaFillHpFormat(PKSDATAFORMAT_WAVEFORMATEXTENSIBLE Format)
{
    const WORD block_align = (WORD)NTASI_MCA_HEADPHONE_FRAME_BYTES;

    RtlZeroMemory(Format, sizeof(*Format));
    Format->DataFormat.FormatSize = sizeof(KSDATAFORMAT_WAVEFORMATEXTENSIBLE);
    Format->DataFormat.SampleSize = block_align;
    Format->DataFormat.MajorFormat = KSDATAFORMAT_TYPE_AUDIO;
    Format->DataFormat.SubFormat = KSDATAFORMAT_SUBTYPE_PCM;
    Format->DataFormat.Specifier = KSDATAFORMAT_SPECIFIER_WAVEFORMATEX;

    Format->WaveFormatExt.Format.wFormatTag = WAVE_FORMAT_EXTENSIBLE;
    Format->WaveFormatExt.Format.nChannels = 2u;
    Format->WaveFormatExt.Format.nSamplesPerSec = NTASI_MCA_RENDER_ENDPOINT_RATE;
    Format->WaveFormatExt.Format.wBitsPerSample = 32u;
    Format->WaveFormatExt.Format.nBlockAlign = block_align;
    Format->WaveFormatExt.Format.nAvgBytesPerSec =
        NTASI_MCA_RENDER_ENDPOINT_RATE * block_align;
    Format->WaveFormatExt.Format.cbSize =
        sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX);
    Format->WaveFormatExt.Samples.wValidBitsPerSample = 24u;
    Format->WaveFormatExt.dwChannelMask = SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT;
    Format->WaveFormatExt.SubFormat = KSDATAFORMAT_SUBTYPE_PCM;
}

static NTSTATUS AppleMcaCreateHpFormatList(WDFDEVICE Device, ACXDATAFORMATLIST *OutList)
{
    KSDATAFORMAT_WAVEFORMATEXTENSIBLE format;
    ACX_DATAFORMAT_CONFIG formatConfig;
    ACX_DATAFORMAT_LIST_CONFIG listConfig;
    WDF_OBJECT_ATTRIBUTES attributes;
    ACXDATAFORMAT dataFormat = NULL;
    ACXDATAFORMATLIST list = NULL;
    NTSTATUS status;

    WDF_OBJECT_ATTRIBUTES_INIT(&attributes);
    attributes.ParentObject = Device;
    ACX_DATAFORMAT_LIST_CONFIG_INIT(&listConfig);
    status = AcxDataFormatListCreate(Device, &attributes, &listConfig, &list);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    AppleMcaFillHpFormat(&format);
    WDF_OBJECT_ATTRIBUTES_INIT(&attributes);
    attributes.ParentObject = list;
    ACX_DATAFORMAT_CONFIG_INIT_KS(&formatConfig, &format);
    status = AcxDataFormatCreate(Device, &attributes, &formatConfig, &dataFormat);
    if (!NT_SUCCESS(status)) {
        return status;
    }
    status = AcxDataFormatListAddDataFormat(list, dataFormat);
    if (!NT_SUCCESS(status)) {
        return status;
    }
    status = AcxDataFormatListAssignDefaultDataFormat(list, dataFormat);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    *OutList = list;
    return STATUS_SUCCESS;
}

/* --------------------------------------------------------- packet fetch --- */

ULONG AppleMcaAcxHeadphoneFetchLocked(PNTASI_MCA_ADAPTER Adapter, int32_t *Out,
                                      ULONG Frames)
{
    PNTASI_MCA_HP_STREAM_CONTEXT ctx =
        (PNTASI_MCA_HP_STREAM_CONTEXT)Adapter->AcxHeadphoneStreamContext;
    PUCHAR out = (PUCHAR)Out;
    ULONG remaining;
    ULONG real_frames = 0;

    if (ctx == NULL || !ctx->Running || ctx->PacketSize == 0u ||
        ctx->PacketCount == 0u ||
        ctx->PacketCount > NTASI_MCA_HP_MAX_RT_PACKETS ||
        ctx->PacketBuffers[0] == NULL) {
        return 0;
    }

    remaining = Frames * NTASI_MCA_HEADPHONE_FRAME_BYTES;

    while (remaining != 0u) {
        ULONG packet_index = ctx->ReadOffset / ctx->PacketSize;
        ULONG in_packet = ctx->ReadOffset % ctx->PacketSize;
        ULONG available = ctx->PacketSize - in_packet;
        ULONG chunk = (remaining < available) ? remaining : available;
        BOOLEAN have_client_data = FALSE;
        ULONG copy_bytes = 0u;
        PUCHAR pkt_base;

        if (packet_index >= ctx->PacketCount) {
            ctx->ReadOffset = 0;
            packet_index = 0;
            in_packet = 0;
            available = ctx->PacketSize;
            chunk = (remaining < available) ? remaining : available;
        }
        if (ctx->PacketBuffers[packet_index] == NULL) {
            ctx->ReadOffset = 0;
            break;
        }

        if (!ctx->ClientPacketValid ||
            (ctx->LastClientPacket - ctx->CurrentPacket) < ctx->PacketCount) {
            have_client_data = TRUE;
        }

        if (have_client_data) {
            copy_bytes = chunk;
            if (ctx->EosSeen) {
                ULONG past_eos = ctx->CurrentPacket - ctx->EosPacket;

                if (ctx->CurrentPacket == ctx->EosPacket) {
                    if (in_packet >= ctx->EosLength) {
                        copy_bytes = 0u;
                    } else if (in_packet + copy_bytes > ctx->EosLength) {
                        copy_bytes = ctx->EosLength - in_packet;
                        copy_bytes -= copy_bytes % NTASI_MCA_HEADPHONE_FRAME_BYTES;
                    }
                } else if (past_eos < 0x80000000u) {
                    copy_bytes = 0u;
                }
            }
        }

        pkt_base = ctx->PacketBuffers[packet_index] + ctx->PacketOffsets[packet_index];
        if (copy_bytes > 0u) {
            RtlCopyMemory(out, pkt_base + in_packet, copy_bytes);
            real_frames += copy_bytes / NTASI_MCA_HEADPHONE_FRAME_BYTES;
        }
        if (copy_bytes < chunk) {
            RtlZeroMemory(out + copy_bytes, chunk - copy_bytes);
        }
        out += chunk;
        remaining -= chunk;
        ctx->ReadOffset += chunk;
        ctx->FramesRendered += chunk / NTASI_MCA_HEADPHONE_FRAME_BYTES;

        if (ctx->ReadOffset % ctx->PacketSize == 0u) {
            LARGE_INTEGER qpc = KeQueryPerformanceCounter(NULL);
            ULONG completed = ctx->CurrentPacket;

            ctx->LastPacketQpc = (ULONGLONG)qpc.QuadPart;
            ctx->CurrentPacket++;
            if (ctx->ReadOffset >= ctx->PacketSize * ctx->PacketCount) {
                ctx->ReadOffset = 0;
            }
            if (Adapter->PendingNotifyCount < NTASI_MCA_MAX_PENDING_NOTIFIES) {
                NTASI_MCA_PACKET_NOTIFY *pn =
                    &Adapter->PendingNotifies[Adapter->PendingNotifyCount++];
                WdfObjectReference(ctx->Stream);
                pn->Stream = ctx->Stream;
                pn->Packet = completed;
                pn->Qpc = ctx->LastPacketQpc;
            } else {
                (VOID)AcxRtStreamNotifyPacketComplete(ctx->Stream, completed,
                                                      ctx->LastPacketQpc);
            }
        }
    }

    return (real_frames > 0u) ? Frames : 0u;
}

/* ----------------------------------------------------- stream callbacks --- */

static VOID AppleMcaFreeHpPacketArray(PNTASI_MCA_HP_STREAM_CONTEXT Context)
{
    ULONG index;

    if (Context->Packets != NULL) {
        ExFreePoolWithTag(Context->Packets, NTASI_MCA_POOL_TAG);
        Context->Packets = NULL;
    }
    for (index = 0; index < NTASI_MCA_HP_MAX_RT_PACKETS; index++) {
        if (Context->PacketMdls[index] != NULL) {
            IoFreeMdl(Context->PacketMdls[index]);
            Context->PacketMdls[index] = NULL;
        }
        if (Context->PacketBuffers[index] != NULL) {
            ExFreePoolWithTag(Context->PacketBuffers[index], NTASI_MCA_POOL_TAG);
            Context->PacketBuffers[index] = NULL;
        }
        Context->PacketOffsets[index] = 0;
    }
    Context->PacketCount = 0;
    Context->PacketSize = 0;
    Context->ReadOffset = 0;
    Context->CurrentPacket = 0;
    Context->FramesRendered = 0;
    Context->LastClientPacket = 0;
    Context->ClientPacketValid = FALSE;
    Context->EosSeen = FALSE;
    Context->EosPacket = 0;
    Context->EosLength = 0;
}

static NTSTATUS AppleMcaEvtHpStreamPrepareHardware(ACXSTREAM Stream)
{
    PNTASI_MCA_HP_STREAM_CONTEXT ctx = AppleMcaGetHpStreamContext(Stream);

    if (ctx == NULL || ctx->Adapter == NULL) {
        return STATUS_INVALID_DEVICE_STATE;
    }
    return STATUS_SUCCESS;
}

static NTSTATUS AppleMcaEvtHpStreamReleaseHardware(ACXSTREAM Stream)
{
    PNTASI_MCA_HP_STREAM_CONTEXT ctx = AppleMcaGetHpStreamContext(Stream);

    if (ctx == NULL || ctx->Adapter == NULL) {
        return STATUS_SUCCESS;
    }
    AppleMcaJackStopPlayback(ctx->Adapter);
    WdfSpinLockAcquire(ctx->Adapter->CaptureLock);
    ctx->ReadOffset = 0;
    ctx->CurrentPacket = 0;
    ctx->FramesRendered = 0;
    ctx->LastClientPacket = 0;
    ctx->ClientPacketValid = FALSE;
    ctx->EosSeen = FALSE;
    ctx->EosPacket = 0;
    ctx->EosLength = 0;
    WdfSpinLockRelease(ctx->Adapter->CaptureLock);
    return STATUS_SUCCESS;
}

static NTSTATUS AppleMcaEvtHpStreamRun(ACXSTREAM Stream)
{
    PNTASI_MCA_HP_STREAM_CONTEXT ctx = AppleMcaGetHpStreamContext(Stream);
    NTSTATUS status;

    if (ctx == NULL || ctx->Adapter == NULL) {
        return STATUS_INVALID_DEVICE_STATE;
    }

    AppleMcaWakeCaptureTimer(ctx->Adapter);

    WdfSpinLockAcquire(ctx->Adapter->CaptureLock);
    ctx->Running = TRUE;
    ctx->Adapter->AcxHeadphoneStreamRunning = TRUE;
    WdfSpinLockRelease(ctx->Adapter->CaptureLock);

    status = AppleMcaJackStartPlayback(ctx->Adapter, ctx->SampleRate);
    if (!NT_SUCCESS(status)) {
        WdfSpinLockAcquire(ctx->Adapter->CaptureLock);
        ctx->Running = FALSE;
        ctx->Adapter->AcxHeadphoneStreamRunning = FALSE;
        WdfSpinLockRelease(ctx->Adapter->CaptureLock);
        return status;
    }
    return STATUS_SUCCESS;
}

static NTSTATUS AppleMcaEvtHpStreamPause(ACXSTREAM Stream)
{
    PNTASI_MCA_HP_STREAM_CONTEXT ctx = AppleMcaGetHpStreamContext(Stream);

    if (ctx == NULL || ctx->Adapter == NULL) {
        return STATUS_INVALID_DEVICE_STATE;
    }

    WdfSpinLockAcquire(ctx->Adapter->CaptureLock);
    ctx->Running = FALSE;
    ctx->Adapter->AcxHeadphoneStreamRunning = FALSE;
    WdfSpinLockRelease(ctx->Adapter->CaptureLock);

    AppleMcaJackStopPlayback(ctx->Adapter);
    return STATUS_SUCCESS;
}

static NTSTATUS AppleMcaEvtHpStreamGetHwLatency(ACXSTREAM Stream, ULONG *FifoSize,
                                                ULONG *Delay)
{
    UNREFERENCED_PARAMETER(Stream);
    *FifoSize = 0x18u * 4u;
    *Delay = 0u;
    return STATUS_SUCCESS;
}

static NTSTATUS AppleMcaEvtHpStreamAllocateRtPackets(ACXSTREAM Stream,
                                                     ULONG PacketCount,
                                                     ULONG PacketSize,
                                                     PACX_RTPACKET *Packets)
{
    PNTASI_MCA_HP_STREAM_CONTEXT ctx = AppleMcaGetHpStreamContext(Stream);
    PACX_RTPACKET packets = NULL;
    PUCHAR buffers[NTASI_MCA_HP_MAX_RT_PACKETS];
    PMDL mdls[NTASI_MCA_HP_MAX_RT_PACKETS];
    ULONG offsets[NTASI_MCA_HP_MAX_RT_PACKETS];
    ULONG packetAllocBytes;
    ULONG firstPacketOffset;
    NTSTATUS status;
    ULONG index;

    if (ctx == NULL || ctx->Adapter == NULL) {
        return STATUS_INVALID_DEVICE_STATE;
    }
    if (PacketCount == 0u || PacketSize == 0u ||
        (PacketSize % NTASI_MCA_HEADPHONE_FRAME_BYTES) != 0u ||
        PacketCount > NTASI_MCA_HP_MAX_RT_PACKETS || PacketSize > (1u << 20)) {
        return STATUS_INVALID_PARAMETER;
    }

    AppleMcaFreeHpPacketArray(ctx);
    RtlZeroMemory(buffers, sizeof(buffers));
    RtlZeroMemory(mdls, sizeof(mdls));
    RtlZeroMemory(offsets, sizeof(offsets));

    packetAllocBytes = ((PacketSize + PAGE_SIZE - 1u) / PAGE_SIZE) * PAGE_SIZE;
    firstPacketOffset = packetAllocBytes - PacketSize;

    packets = (PACX_RTPACKET)ExAllocatePool2(POOL_FLAG_NON_PAGED,
                                             sizeof(ACX_RTPACKET) * PacketCount,
                                             NTASI_MCA_POOL_TAG);
    if (packets == NULL) {
        status = STATUS_INSUFFICIENT_RESOURCES;
        goto fail;
    }

    for (index = 0; index < PacketCount; index++) {
        PUCHAR buf = (PUCHAR)ExAllocatePool2(POOL_FLAG_NON_PAGED, packetAllocBytes,
                                             NTASI_MCA_POOL_TAG);
        PMDL mdl;

        if (buf == NULL) {
            status = STATUS_INSUFFICIENT_RESOURCES;
            goto fail;
        }
        buffers[index] = buf;
        mdl = IoAllocateMdl(buf, packetAllocBytes, FALSE, FALSE, NULL);
        if (mdl == NULL) {
            status = STATUS_INSUFFICIENT_RESOURCES;
            goto fail;
        }
        MmBuildMdlForNonPagedPool(mdl);
        mdls[index] = mdl;
        offsets[index] = (index == 0u) ? firstPacketOffset : 0u;

        ACX_RTPACKET_INIT(&packets[index]);
        WDF_MEMORY_DESCRIPTOR_INIT_MDL(&packets[index].RtPacketBuffer, mdl,
                                       packetAllocBytes);
        packets[index].RtPacketOffset = offsets[index];
        packets[index].RtPacketSize = PacketSize;
    }

    WdfSpinLockAcquire(ctx->Adapter->CaptureLock);
    ctx->Packets = packets;
    for (index = 0; index < PacketCount; index++) {
        ctx->PacketBuffers[index] = buffers[index];
        ctx->PacketMdls[index] = mdls[index];
        ctx->PacketOffsets[index] = offsets[index];
    }
    ctx->PacketCount = PacketCount;
    ctx->PacketSize = PacketSize;
    ctx->ReadOffset = 0;
    ctx->CurrentPacket = 0;
    ctx->FramesRendered = 0;
    ctx->LastClientPacket = 0;
    ctx->ClientPacketValid = FALSE;
    ctx->EosSeen = FALSE;
    ctx->EosPacket = 0;
    ctx->EosLength = 0;
    WdfSpinLockRelease(ctx->Adapter->CaptureLock);

    *Packets = packets;
    return STATUS_SUCCESS;

fail:
    for (index = 0; index < PacketCount; index++) {
        if (mdls[index] != NULL) {
            IoFreeMdl(mdls[index]);
        }
        if (buffers[index] != NULL) {
            ExFreePoolWithTag(buffers[index], NTASI_MCA_POOL_TAG);
        }
    }
    if (packets != NULL) {
        ExFreePoolWithTag(packets, NTASI_MCA_POOL_TAG);
    }
    return status;
}

static VOID AppleMcaEvtHpStreamFreeRtPackets(ACXSTREAM Stream, PACX_RTPACKET Packets,
                                             ULONG PacketCount)
{
    PNTASI_MCA_HP_STREAM_CONTEXT ctx = AppleMcaGetHpStreamContext(Stream);

    UNREFERENCED_PARAMETER(Packets);
    UNREFERENCED_PARAMETER(PacketCount);
    if (ctx == NULL) {
        return;
    }
    if (ctx->Adapter != NULL) {
        WdfSpinLockAcquire(ctx->Adapter->CaptureLock);
        ctx->Running = FALSE;
        WdfSpinLockRelease(ctx->Adapter->CaptureLock);
    }
    AppleMcaFreeHpPacketArray(ctx);
}

static NTSTATUS AppleMcaEvtHpStreamSetRenderPacket(ACXSTREAM Stream, ULONG Packet,
                                                    ULONG Flags,
                                                    ULONG EosPacketLength)
{
    PNTASI_MCA_HP_STREAM_CONTEXT ctx = AppleMcaGetHpStreamContext(Stream);
    NTSTATUS status = STATUS_SUCCESS;

    if (ctx == NULL || ctx->Adapter == NULL || ctx->PacketCount == 0u) {
        return STATUS_INVALID_DEVICE_STATE;
    }

    WdfSpinLockAcquire(ctx->Adapter->CaptureLock);
    switch (ntasi_mca_render_packet_verdict(ctx->CurrentPacket, ctx->PacketCount,
                                            ctx->EosSeen != FALSE, Packet, Flags)) {
    case NTASI_MCA_RENDER_PACKET_OK:
        ctx->LastClientPacket = Packet;
        ctx->ClientPacketValid = TRUE;
        if ((Flags & (ULONG)KSSTREAM_HEADER_OPTIONSF_ENDOFSTREAM) != 0u) {
            ctx->EosSeen = TRUE;
            ctx->EosPacket = Packet;
            ctx->EosLength = (EosPacketLength < ctx->PacketSize)
                                 ? EosPacketLength
                                 : ctx->PacketSize;
        }
        break;
    case NTASI_MCA_RENDER_PACKET_LATE:
        status = STATUS_DATA_LATE_ERROR;
        break;
    case NTASI_MCA_RENDER_PACKET_OVERRUN:
        status = STATUS_DATA_OVERRUN;
        break;
    case NTASI_MCA_RENDER_PACKET_AFTER_EOS:
        status = STATUS_INVALID_DEVICE_STATE;
        break;
    default:
        status = STATUS_INVALID_PARAMETER;
        break;
    }
    WdfSpinLockRelease(ctx->Adapter->CaptureLock);
    return status;
}

static NTSTATUS AppleMcaEvtHpStreamGetCurrentPacket(ACXSTREAM Stream,
                                                    PULONG CurrentPacket)
{
    PNTASI_MCA_HP_STREAM_CONTEXT ctx = AppleMcaGetHpStreamContext(Stream);

    if (ctx == NULL || ctx->Adapter == NULL || ctx->PacketCount == 0u) {
        return STATUS_INVALID_DEVICE_STATE;
    }
    WdfSpinLockAcquire(ctx->Adapter->CaptureLock);
    *CurrentPacket = ctx->CurrentPacket;
    WdfSpinLockRelease(ctx->Adapter->CaptureLock);
    return STATUS_SUCCESS;
}

static NTSTATUS AppleMcaEvtHpStreamGetPresentationPosition(ACXSTREAM Stream,
                                                           PULONGLONG PositionInBlocks,
                                                           PULONGLONG QPCPosition)
{
    PNTASI_MCA_HP_STREAM_CONTEXT ctx = AppleMcaGetHpStreamContext(Stream);
    LARGE_INTEGER qpc;

    if (ctx == NULL || ctx->Adapter == NULL) {
        return STATUS_INVALID_DEVICE_STATE;
    }
    qpc = KeQueryPerformanceCounter(NULL);
    WdfSpinLockAcquire(ctx->Adapter->CaptureLock);
    *PositionInBlocks = ctx->FramesRendered;
    WdfSpinLockRelease(ctx->Adapter->CaptureLock);
    *QPCPosition = (ULONGLONG)qpc.QuadPart;
    return STATUS_SUCCESS;
}

static VOID AppleMcaEvtHpStreamCleanup(WDFOBJECT Object)
{
    PNTASI_MCA_HP_STREAM_CONTEXT ctx = AppleMcaGetHpStreamContext((ACXSTREAM)Object);
    KIRQL irql;

    if (ctx == NULL || ctx->Adapter == NULL) {
        return;
    }
    irql = KeGetCurrentIrql();

    WdfSpinLockAcquire(ctx->Adapter->CaptureLock);
    ctx->Running = FALSE;
    if (ctx->Adapter->AcxHeadphoneStreamContext == ctx) {
        ctx->Adapter->AcxHeadphoneStreamContext = NULL;
        ctx->Adapter->AcxHeadphoneStreamRunning = FALSE;
    }
    if (irql != PASSIVE_LEVEL) {
        AppleMcaDmaStopHeadphoneRender(ctx->Adapter);
    }
    WdfSpinLockRelease(ctx->Adapter->CaptureLock);

    if (irql == PASSIVE_LEVEL) {
        AppleMcaJackStopPlayback(ctx->Adapter);
    }
    AppleMcaFreeHpPacketArray(ctx);
}

static NTSTATUS AppleMcaEvtHpCircuitCreateStream(WDFDEVICE Device, ACXCIRCUIT Circuit,
                                                 ACXPIN Pin, PACXSTREAM_INIT StreamInit,
                                                 ACXDATAFORMAT StreamFormat,
                                                 const GUID *SignalProcessingMode,
                                                 ACXOBJECTBAG VarArguments)
{
    PNTASI_MCA_ADAPTER adapter = AppleMcaAdapterFromDevice(Device);
    ACX_STREAM_CALLBACKS streamCallbacks;
    ACX_RT_STREAM_CALLBACKS rtCallbacks;
    WDF_OBJECT_ATTRIBUTES attributes;
    PNTASI_MCA_HP_STREAM_CONTEXT ctx;
    ACXSTREAM stream = NULL;
    NTSTATUS status;

    UNREFERENCED_PARAMETER(SignalProcessingMode);
    UNREFERENCED_PARAMETER(VarArguments);

    if (adapter == NULL || !adapter->JackReady || !adapter->DartInstalled) {
        return STATUS_DEVICE_NOT_READY;
    }
    if (AcxPinGetId(Pin) != NTASI_MCA_HP_PIN_HOST_RENDER) {
        return STATUS_NOT_SUPPORTED;
    }
    if (AcxDataFormatGetSampleRate(StreamFormat) != NTASI_MCA_RENDER_ENDPOINT_RATE ||
        AcxDataFormatGetChannelsCount(StreamFormat) != 2u ||
        AcxDataFormatGetBitsPerSample(StreamFormat) != 32u) {
        return STATUS_NOT_SUPPORTED;
    }

    ACX_STREAM_CALLBACKS_INIT(&streamCallbacks);
    streamCallbacks.EvtAcxStreamPrepareHardware = AppleMcaEvtHpStreamPrepareHardware;
    streamCallbacks.EvtAcxStreamReleaseHardware = AppleMcaEvtHpStreamReleaseHardware;
    streamCallbacks.EvtAcxStreamRun = AppleMcaEvtHpStreamRun;
    streamCallbacks.EvtAcxStreamPause = AppleMcaEvtHpStreamPause;
    status = AcxStreamInitAssignAcxStreamCallbacks(StreamInit, &streamCallbacks);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    ACX_RT_STREAM_CALLBACKS_INIT(&rtCallbacks);
    rtCallbacks.EvtAcxStreamGetHwLatency = AppleMcaEvtHpStreamGetHwLatency;
    rtCallbacks.EvtAcxStreamAllocateRtPackets = AppleMcaEvtHpStreamAllocateRtPackets;
    rtCallbacks.EvtAcxStreamFreeRtPackets = AppleMcaEvtHpStreamFreeRtPackets;
    rtCallbacks.EvtAcxStreamSetRenderPacket = AppleMcaEvtHpStreamSetRenderPacket;
    rtCallbacks.EvtAcxStreamGetCurrentPacket = AppleMcaEvtHpStreamGetCurrentPacket;
    rtCallbacks.EvtAcxStreamGetPresentationPosition =
        AppleMcaEvtHpStreamGetPresentationPosition;
    status = AcxStreamInitAssignAcxRtStreamCallbacks(StreamInit, &rtCallbacks);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    AcxStreamInitSetAcxRtStreamSupportsNotifications(StreamInit);

    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attributes, NTASI_MCA_HP_STREAM_CONTEXT);
    attributes.EvtCleanupCallback = AppleMcaEvtHpStreamCleanup;
    status = AcxRtStreamCreate(Device, Circuit, &attributes, &StreamInit, &stream);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    ctx = AppleMcaGetHpStreamContext(stream);
    RtlZeroMemory(ctx, sizeof(*ctx));
    ctx->Adapter = adapter;
    ctx->Stream = stream;
    ctx->SampleRate = NTASI_MCA_RENDER_ENDPOINT_RATE;

    WdfSpinLockAcquire(adapter->CaptureLock);
    if (adapter->AcxHeadphoneStreamContext != NULL) {
        WdfSpinLockRelease(adapter->CaptureLock);
        ctx->Adapter = NULL;
        return STATUS_DEVICE_BUSY;
    }
    adapter->AcxHeadphoneStreamContext = ctx;
    WdfSpinLockRelease(adapter->CaptureLock);
    return STATUS_SUCCESS;
}

/* ----------------------------------------------------------- circuit ------ */

NTSTATUS AppleMcaAcxCreateHeadphoneCircuit(PNTASI_MCA_ADAPTER Adapter)
{
    WDFDEVICE device = Adapter->Device;
    PACXCIRCUIT_INIT circuitInit = NULL;
    ACX_PIN_CONFIG pinConfig;
    ACX_JACK_CALLBACKS jackCallbacks;
    ACX_JACK_CONFIG jackConfig;
    ACX_MUTE_CALLBACKS muteCallbacks;
    ACX_MUTE_CONFIG muteConfig;
    ACX_VOLUME_CALLBACKS volCallbacks;
    ACX_VOLUME_CONFIG volConfig;
    ACXDATAFORMATLIST formatList = NULL;
    ACXPIN pins[NTASI_MCA_HP_PIN_COUNT];
    ACXJACK jack = NULL;
    ACXMUTE muteElem = NULL;
    ACXVOLUME volElem = NULL;
    ACXELEMENT elements[2];
    WDF_OBJECT_ATTRIBUTES attributes;
    ACXCIRCUIT circuit = NULL;
    PNTASI_MCA_HP_OBJ_CTX objCtx;
    NTSTATUS status;
    DECLARE_CONST_UNICODE_STRING(circuitName, L"Apple Headphones");

    if (!Adapter->JackReady || !Adapter->DartInstalled) {
        return STATUS_DEVICE_NOT_READY;
    }

    circuitInit = AcxCircuitInitAllocate(device);
    if (circuitInit == NULL) {
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    AcxCircuitInitSetComponentId(circuitInit, &GUID_APPLE_MCA_HEADPHONE_COMPONENT);
    status = AcxCircuitInitAssignName(circuitInit, &circuitName);
    if (!NT_SUCCESS(status)) {
        goto fail;
    }
    AcxCircuitInitSetCircuitType(circuitInit, AcxCircuitTypeRender);
    status = AcxCircuitInitAssignAcxCreateStreamCallback(
        circuitInit, AppleMcaEvtHpCircuitCreateStream);
    if (!NT_SUCCESS(status)) {
        goto fail;
    }

    WDF_OBJECT_ATTRIBUTES_INIT(&attributes);
    attributes.ParentObject = device;
    status = AcxCircuitCreate(device, &attributes, &circuitInit, &circuit);
    if (!NT_SUCCESS(status)) {
        goto fail;
    }
    circuitInit = NULL;

    /* Hardware Mute + Volume elements wired to CS42L84 DAC controls. */
    ACX_MUTE_CALLBACKS_INIT(&muteCallbacks);
    muteCallbacks.EvtAcxMuteAssignState = AppleMcaEvtHpMuteAssign;
    muteCallbacks.EvtAcxMuteRetrieveState = AppleMcaEvtHpMuteRetrieve;
    ACX_MUTE_CONFIG_INIT(&muteConfig);
    muteConfig.Name = &KSNODETYPE_MUTE;
    muteConfig.ChannelsCount = 2u;
    muteConfig.Callbacks = &muteCallbacks;
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attributes, NTASI_MCA_HP_OBJ_CTX);
    attributes.ParentObject = circuit;
    status = AcxMuteCreate(circuit, &attributes, &muteConfig, &muteElem);
    if (!NT_SUCCESS(status)) {
        return status;
    }
    objCtx = AppleMcaGetHpObjContext(muteElem);
    objCtx->Adapter = Adapter;

    ACX_VOLUME_CALLBACKS_INIT(&volCallbacks);
    volCallbacks.EvtAcxVolumeAssignLevel = AppleMcaEvtHpVolumeAssign;
    volCallbacks.EvtAcxVolumeRetrieveLevel = AppleMcaEvtHpVolumeRetrieve;
    ACX_VOLUME_CONFIG_INIT(&volConfig);
    volConfig.Name = &KSNODETYPE_VOLUME;
    volConfig.ChannelsCount = 2u;
    volConfig.Minimum = NTASI_MCA_HP_VOL_MIN_FIXED;
    volConfig.Maximum = NTASI_MCA_HP_VOL_MAX_FIXED;
    volConfig.SteppingDelta = NTASI_MCA_HP_VOL_STEP_FIXED;
    volConfig.Callbacks = &volCallbacks;
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attributes, NTASI_MCA_HP_OBJ_CTX);
    attributes.ParentObject = circuit;
    status = AcxVolumeCreate(circuit, &attributes, &volConfig, &volElem);
    if (!NT_SUCCESS(status)) {
        return status;
    }
    objCtx = AppleMcaGetHpObjContext(volElem);
    objCtx->Adapter = Adapter;

    elements[0] = (ACXELEMENT)muteElem;
    elements[1] = (ACXELEMENT)volElem;
    status = AcxCircuitAddElements(circuit, elements, RTL_NUMBER_OF(elements));
    if (!NT_SUCCESS(status)) {
        return status;
    }

    status = AppleMcaCreateHpFormatList(device, &formatList);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    ACX_PIN_CONFIG_INIT_ID(&pinConfig, NTASI_MCA_HP_PIN_HOST_RENDER);
    pinConfig.Type = AcxPinTypeSink;
    pinConfig.Communication = AcxPinCommunicationSink;
    pinConfig.Category = &KSCATEGORY_AUDIO;
    WDF_OBJECT_ATTRIBUTES_INIT(&attributes);
    attributes.ParentObject = circuit;
    status = AcxPinCreate(circuit, &attributes, &pinConfig, &pins[0]);
    if (!NT_SUCCESS(status)) {
        return status;
    }
    status = AcxPinAssignModeDataFormatList(pins[0], &AUDIO_SIGNALPROCESSINGMODE_DEFAULT,
                                            formatList);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    ACX_PIN_CONFIG_INIT_ID(&pinConfig, NTASI_MCA_HP_PIN_BRIDGE);
    pinConfig.Type = AcxPinTypeSource;
    pinConfig.Communication = AcxPinCommunicationNone;
    pinConfig.Category = &KSNODETYPE_HEADPHONES;
    WDF_OBJECT_ATTRIBUTES_INIT(&attributes);
    attributes.ParentObject = circuit;
    status = AcxPinCreate(circuit, &attributes, &pinConfig, &pins[1]);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    ACX_JACK_CALLBACKS_INIT(&jackCallbacks);
    jackCallbacks.EvtAcxJackRetrievePresenceState = AppleMcaEvtHpJackRetrievePresence;
    ACX_JACK_CONFIG_INIT(&jackConfig);
    jackConfig.Flags = AcxJackConfigJackDetection;
    jackConfig.Callbacks = &jackCallbacks;
    jackConfig.Description.ChannelMapping = SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT;
    jackConfig.Description.Color = 0x000000u;
    jackConfig.Description.ConnectionType = AcxConnType3Point5mm;
    jackConfig.Description.GeoLocation = AcxGeoLocLeft;
    jackConfig.Description.GenLocation = AcxGenLocPrimaryBox;
    jackConfig.Description.PortConnection = AcxPortConnJack;
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attributes, NTASI_MCA_HP_OBJ_CTX);
    attributes.ParentObject = pins[1];
    status = AcxJackCreate(pins[1], &attributes, &jackConfig, &jack);
    if (!NT_SUCCESS(status)) {
        return status;
    }
    objCtx = AppleMcaGetHpObjContext(jack);
    objCtx->Adapter = Adapter;

    status = AcxPinAddJacks(pins[1], &jack, 1u);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    status = AcxCircuitAddPins(circuit, pins, NTASI_MCA_HP_PIN_COUNT);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    status = AcxDeviceAddCircuit(device, circuit);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    Adapter->AcxHeadphoneJack = jack;
    Adapter->AcxHeadphoneCircuit = circuit;
    return STATUS_SUCCESS;

fail:
    if (circuitInit != NULL) {
        AcxCircuitInitFree(circuitInit);
    }
    return status;
}
