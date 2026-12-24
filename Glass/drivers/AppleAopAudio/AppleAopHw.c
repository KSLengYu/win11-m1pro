/* SPDX-License-Identifier: MIT */
/*
 * AppleAopAudio hardware layer: AOP boot decision, ASC/RTKit transport, AFK
 * endpoint bring-up, EPIC audio configuration, aop_dart inspection, and the
 * polled ADMAC capture ring.
 *
 * Every wire format used here lives in the four host-tested cores next door.
 * This file is the part that cannot be host-tested: MMIO, allocation, waiting.
 * It is written so that the untestable part is as thin as possible and so that
 * every decision it makes is recorded in the telemetry block.
 */

#include "AppleAopAudio.h"
#include "AppleAopT8152Core.h"
#include "../../common/adt/AppleAdtCore.h"

/* After AppleAopAudio.h: acpiioct.h is written against ntddk.h's typedefs and
 * does not include it itself. */
#include <acpiioct.h>

/* --------------------------------------------------------------- MMIO ---- */

ULONG AppleAopRead32(PVOID Base, ULONG Offset)
{
    return READ_REGISTER_ULONG((volatile ULONG *)((PUCHAR)Base + Offset));
}

VOID AppleAopWrite32(PVOID Base, ULONG Offset, ULONG Value)
{
    WRITE_REGISTER_ULONG((volatile ULONG *)((PUCHAR)Base + Offset), Value);
}

static ULONGLONG AppleAopRead64(PVOID Base, ULONG Offset)
{
    return READ_REGISTER_ULONG64((volatile ULONG64 *)((PUCHAR)Base + Offset));
}

static VOID AppleAopWrite64(PVOID Base, ULONG Offset, ULONGLONG Value)
{
    WRITE_REGISTER_ULONG64((volatile ULONG64 *)((PUCHAR)Base + Offset), Value);
}

/* ------------------------------------------------- ASC transport glue ---- */

static uint32_t AppleAopAscCpuRead32(void *opaque, uint32_t offset)
{
    PNTASI_AOP_ADAPTER adapter = (PNTASI_AOP_ADAPTER)opaque;

    return AppleAopRead32(adapter->Mapped[NTASI_AOP_RES_ASC], offset);
}

static void AppleAopAscCpuWrite32(void *opaque, uint32_t offset, uint32_t value)
{
    PNTASI_AOP_ADAPTER adapter = (PNTASI_AOP_ADAPTER)opaque;

    AppleAopWrite32(adapter->Mapped[NTASI_AOP_RES_ASC], offset, value);
}

static uint32_t AppleAopAscMailboxRead32(void *opaque, uint32_t offset)
{
    PNTASI_AOP_ADAPTER adapter = (PNTASI_AOP_ADAPTER)opaque;

    return AppleAopRead32(adapter->Mailbox, offset);
}

static uint64_t AppleAopAscMailboxRead64(void *opaque, uint32_t offset)
{
    PNTASI_AOP_ADAPTER adapter = (PNTASI_AOP_ADAPTER)opaque;

    return AppleAopRead64(adapter->Mailbox, offset);
}

static void AppleAopAscMailboxWrite64(void *opaque, uint32_t offset, uint64_t value)
{
    PNTASI_AOP_ADAPTER adapter = (PNTASI_AOP_ADAPTER)opaque;

    AppleAopWrite64(adapter->Mailbox, offset, value);
}

static void AppleAopAscBarrier(void *opaque)
{
    UNREFERENCED_PARAMETER(opaque);
    KeMemoryBarrier();
}

/*
 * One microsecond per poll.  KeStallExecutionProcessor is legal at any IRQL and
 * every caller here is bounded by a poll count, so the worst case is a fixed
 * number of microseconds rather than an unbounded spin.
 */
static void AppleAopAscService(void *opaque)
{
    UNREFERENCED_PARAMETER(opaque);
    KeStallExecutionProcessor(NTASI_AOP_POLL_STALL_US);
}

static const struct ntasi_asc_ops AppleAopAscOps = {
    AppleAopAscCpuRead32,
    AppleAopAscCpuWrite32,
    AppleAopAscMailboxRead32,
    AppleAopAscMailboxRead64,
    AppleAopAscMailboxWrite64,
    AppleAopAscBarrier,
    AppleAopAscBarrier,
    AppleAopAscService,
    NULL,
    NULL,
};

/* ------------------------------------------------------ boot decision ---- */

/*
 * THE ONE-SHOT MEASUREMENT.  Five reads, no writes, in the order
 * AppleAopBootCore.h specifies.  This runs before anything else touches the
 * coprocessor precisely so that a boot which then fails still answers the
 * question "was the AOP already running?".
 */
NTSTATUS AppleAopProbeBoot(PNTASI_AOP_ADAPTER Adapter)
{
    struct ntasi_aop_boot_probe *probe = &Adapter->BootProbe;
    PVOID asc = Adapter->Mapped[NTASI_AOP_RES_ASC];
    PVOID sram = Adapter->Mapped[NTASI_AOP_RES_SRAM];
    int rc;

    if (asc == NULL || sram == NULL || Adapter->Mailbox == NULL)
        return STATUS_DEVICE_CONFIGURATION_ERROR;

    RtlZeroMemory(probe, sizeof(*probe));
    probe->cpu_control = AppleAopRead32(asc, NTASI_AOP_CPU_CONTROL);
    probe->i2a_control = AppleAopRead32(Adapter->Mailbox, NTASI_ASC_MBOX_I2A_CONTROL);
    probe->a2i_control = AppleAopRead32(Adapter->Mailbox, NTASI_ASC_MBOX_A2I_CONTROL);
    probe->bootargs_offset = AppleAopRead32(sram, NTASI_AOP_BOOTARGS_PTR_OFFSET);
    probe->bootargs_size = AppleAopRead32(sram, NTASI_AOP_BOOTARGS_PTR_SIZE);
    probe->sram_length = Adapter->MappedLength[NTASI_AOP_RES_SRAM];

    Adapter->Telemetry.CpuControl = probe->cpu_control;
    Adapter->Telemetry.I2aControl = probe->i2a_control;
    Adapter->Telemetry.A2iControl = probe->a2i_control;
    Adapter->Telemetry.BootargsOffset = probe->bootargs_offset;
    Adapter->Telemetry.BootargsSize = probe->bootargs_size;
    Adapter->Telemetry.SramLength = probe->sram_length;
    /* The five one-shot reads above have now happened. */
    Adapter->Telemetry.Sampled |= NTASI_AOP_SAMPLED_BOOT_PROBE;

    rc = ntasi_aop_boot_plan(probe, Adapter->BootPolicy, &Adapter->BootPlan);
    if (rc != NTASI_AOP_OK)
        return STATUS_DEVICE_CONFIGURATION_ERROR;

    Adapter->Telemetry.BootMode = (ULONG)Adapter->BootPlan.mode;
    Adapter->Telemetry.BootReason = (ULONG)Adapter->BootPlan.reason;
    Adapter->Telemetry.BootPolicy = (ULONG)Adapter->BootPolicy;
    Adapter->Telemetry.CpuRunningBefore = Adapter->BootPlan.cpu_running ? 1 : 0;
    Adapter->Telemetry.MailboxDirty = Adapter->BootPlan.mailbox_dirty ? 1 : 0;
    Adapter->Telemetry.BootargsPlausible = Adapter->BootPlan.bootargs_plausible ? 1 : 0;
    /*
     * BootMode 0 is ATTACH, a positive claim about the coprocessor.  Only now,
     * once the plan has actually been computed, may it be read as one.
     */
    Adapter->Telemetry.Sampled |= NTASI_AOP_SAMPLED_BOOT_PLAN;
    return STATUS_SUCCESS;
}

/*
 * COLD_BOOT only.  Patch the four T6020 bootarg keys in place and release the
 * core.  This is byte-for-byte what aop.rs does, with one deliberate
 * divergence: a value too wide for its declared field is an error here rather
 * than a silent truncation.  On T6020 that matters -- EC0p is 0x010000000000,
 * and if the firmware declared a 4-byte slot, aop.rs would quietly write 0.
 */
static NTSTATUS AppleAopPatchBootargsAndStart(PNTASI_AOP_ADAPTER Adapter)
{
    PVOID sram = Adapter->Mapped[NTASI_AOP_RES_SRAM];
    struct ntasi_aop_bootarg_patch patches[NTASI_AOP_BOOTARG_PATCH_COUNT];
    PUCHAR blob = NULL;
    ULONG offset = Adapter->BootProbe.bootargs_offset;
    ULONG size = Adapter->BootProbe.bootargs_size;
    size_t applied = 0;
    ULONG index;
    ULONG control;
    NTSTATUS status = STATUS_SUCCESS;
    int rc;

    if (!Adapter->BootPlan.bootargs_plausible)
        return STATUS_DEVICE_CONFIGURATION_ERROR;

    blob = (PUCHAR)ExAllocatePool2(POOL_FLAG_NON_PAGED, size, NTASI_AOP_POOL_TAG);
    if (blob == NULL)
        return STATUS_INSUFFICIENT_RESOURCES;

    /*
     * AOP SRAM is a device window: copy it a dword at a time with
     * READ_REGISTER rather than RtlCopyMemory, which is not defined against
     * MMIO.  `size` is validated as a multiple-safe span by the boot core's
     * plausibility rule, but the tail is handled byte-wise anyway.
     */
    for (index = 0; index + 4u <= size; index += 4u) {
        ULONG value = AppleAopRead32(sram, offset + index);

        blob[index + 0] = (UCHAR)(value & 0xffu);
        blob[index + 1] = (UCHAR)((value >> 8) & 0xffu);
        blob[index + 2] = (UCHAR)((value >> 16) & 0xffu);
        blob[index + 3] = (UCHAR)((value >> 24) & 0xffu);
    }
    for (; index < size; index++) {
        ULONG value = AppleAopRead32(sram, offset + (index & ~3u));

        blob[index] = (UCHAR)((value >> (8u * (index & 3u))) & 0xffu);
    }

    rc = Adapter->IsT6000
             ? ntasi_aop_bootargs_t6000_patches(patches, RTL_NUMBER_OF(patches))
             : ntasi_aop_bootargs_t6020_patches(patches, RTL_NUMBER_OF(patches));
    if (rc != NTASI_AOP_OK) {
        status = STATUS_INTERNAL_ERROR;
        goto done;
    }

    rc = ntasi_aop_bootargs_patch(blob, size, patches, RTL_NUMBER_OF(patches), &applied);
    if (rc != NTASI_AOP_OK) {
        /*
         * A key that is too wide for its slot, or a blob whose records do not
         * tile it, is not something to write back.  Fail closed and leave the
         * coprocessor exactly as it was found.
         */
        status = STATUS_DEVICE_DATA_ERROR;
        goto done;
    }

    Adapter->Telemetry.BootargsPatchApplied = (ULONG)applied;
    Adapter->Telemetry.Sampled |= NTASI_AOP_SAMPLED_BOOTARGS_SCAN;
    if (applied != NTASI_AOP_BOOTARG_PATCH_COUNT) {
        /*
         * aop.rs silently skips absent keys.  This driver refuses: a firmware
         * whose bootargs do not carry the four keys we know about is not the
         * firmware this code was written against.
         */
        status = STATUS_DEVICE_DATA_ERROR;
        goto done;
    }

    for (index = 0; index + 4u <= size; index += 4u) {
        ULONG value = (ULONG)blob[index + 0] | ((ULONG)blob[index + 1] << 8) |
                      ((ULONG)blob[index + 2] << 16) | ((ULONG)blob[index + 3] << 24);

        AppleAopWrite32(sram, offset + index, value);
    }
    Adapter->Telemetry.BootargsPatched = 1;
    Adapter->Telemetry.Sampled |= NTASI_AOP_SAMPLED_BOOTARGS_WRITE;

    control = AppleAopRead32(Adapter->Mapped[NTASI_AOP_RES_ASC], NTASI_AOP_CPU_CONTROL);
    AppleAopWrite32(Adapter->Mapped[NTASI_AOP_RES_ASC], NTASI_AOP_CPU_CONTROL,
                    ntasi_aop_cpu_run_value(control));

done:
    ExFreePoolWithTag(blob, NTASI_AOP_POOL_TAG);
    return status;
}

/* ----------------------------------------------------- RTKit handshake --- */

/*
 * The AOP's own RTKit boot.  ../AppleRtkit/AppleRtkitRuntimeCore.c is not used
 * here for one concrete reason: it discards every EPMAP bit for an endpoint at
 * or above 0x20, and the AOP publishes its entire AFK block there.  The codec
 * (AppleRtkitCore.c) and the transport (AppleAscCore.c) are reused unchanged.
 */

#define NTASI_AOP_MGMT_PING        3u
#define NTASI_AOP_MGMT_PONG        4u
#define NTASI_AOP_MGMT_START_EP    5u
#define NTASI_AOP_MGMT_SET_IOP_PWR 6u
#define NTASI_AOP_MGMT_IOP_PWR_ACK 7u
#define NTASI_AOP_MGMT_SET_AP_PWR  0x0bu
#define NTASI_AOP_MGMT_AP_PWR_ACK  0x0bu

#define NTASI_AOP_MGMT_START_EP_SHIFT 32u
#define NTASI_AOP_MGMT_START_EP_FLAG  (1ull << 1)

#define NTASI_AOP_PWR_STATE_ON   0x20u
#define NTASI_AOP_PWR_STATE_INIT 0x220u

#define NTASI_AOP_RTKIT_MSG_BUF_REQ  1u
#define NTASI_AOP_RTKIT_BUF_SZ_SHIFT 44u
#define NTASI_AOP_RTKIT_BUF_SZ_MASK  0xffull
#define NTASI_AOP_RTKIT_BUF_IOVA_MASK 0xfffffffffffull

#define NTASI_AOP_SYSLOG_LOG         5u
#define NTASI_AOP_SYSLOG_INIT        8u
#define NTASI_AOP_IOREPORT_ACK8      8u
#define NTASI_AOP_IOREPORT_ACKC      0xcu

#define NTASI_AOP_OSLOG_TYPE_SHIFT   56u
#define NTASI_AOP_OSLOG_TYPE_BUF_REQ 1u
#define NTASI_AOP_OSLOG_TYPE_LOG     2u
#define NTASI_AOP_OSLOG_SIZE_SHIFT   36u
#define NTASI_AOP_OSLOG_SIZE_MASK    0xfffffull
#define NTASI_AOP_OSLOG_IOVA_MASK    0xfffffffffull
#define NTASI_AOP_OSLOG_RESERVED_MASK 0x00ffffff00000000ull

#define NTASI_AOP_SYSBUF_CRASHLOG    0u
#define NTASI_AOP_SYSBUF_SYSLOG      1u
#define NTASI_AOP_SYSBUF_IOREPORT    2u
#define NTASI_AOP_SYSBUF_OSLOG       3u

static NTSTATUS AppleAopAllocateSharedWithCache(ULONG Length,
                                                MEMORY_CACHING_TYPE CacheType,
                                                PNTASI_AOP_SHARED_BUFFER Buffer);
static NTSTATUS AppleAopAllocateShared(ULONG Length, PNTASI_AOP_SHARED_BUFFER Buffer);

static VOID AppleAopPollYield(ULONG *Polls, ULONG FastLimit)
{
    if (*Polls >= FastLimit && KeGetCurrentIrql() == PASSIVE_LEVEL) {
        LARGE_INTEGER interval;

        interval.QuadPart = -10000LL; /* 1 ms relative */
        (VOID)KeDelayExecutionThread(KernelMode, FALSE, &interval);
        *Polls += 1000u;
    } else {
        KeStallExecutionProcessor(NTASI_AOP_POLL_STALL_US);
        *Polls += 1u;
    }
}

typedef struct _NTASI_AOP_INBOUND {
    struct ntasi_asc_message Message;
    BOOLEAN Valid;
} NTASI_AOP_INBOUND;

static NTSTATUS AppleAopSend(PNTASI_AOP_ADAPTER Adapter, UCHAR Endpoint, ULONGLONG Payload)
{
    struct ntasi_asc_message message;

    message.payload = Payload;
    message.endpoint = Endpoint;
    if (ntasi_asc_send(&Adapter->Asc, &message) != NTASI_ASC_OK)
        return STATUS_IO_TIMEOUT;
    return STATUS_SUCCESS;
}

static ULONG AppleAopRemainingUs(ULONGLONG Deadline)
{
    ULONGLONG now = KeQueryInterruptTime();
    ULONGLONG remainUs;

    if (now >= Deadline)
        return 0;
    remainUs = (Deadline - now + 9ull) / 10ull;
    return (remainUs > 0xffffffffull) ? 0xffffffffu : (ULONG)remainUs;
}

static NTSTATUS AppleAopReceive(PNTASI_AOP_ADAPTER Adapter, ULONG PollLimit,
                                NTASI_AOP_INBOUND *Out)
{
    ULONGLONG deadline;
    ULONG polls = 0;

    Out->Valid = FALSE;
    if (PollLimit <= 1u) {
        int rc = ntasi_asc_receive(&Adapter->Asc, &Out->Message);

        if (rc == NTASI_ASC_OK) {
            Out->Valid = TRUE;
            Adapter->Telemetry.Sampled |= NTASI_AOP_SAMPLED_RTKIT_CRASH;
            return STATUS_SUCCESS;
        }
        return (rc == NTASI_ASC_NO_MESSAGE) ? STATUS_IO_TIMEOUT : STATUS_IO_DEVICE_ERROR;
    }

    deadline = KeQueryInterruptTime() + (ULONGLONG)PollLimit * 10ull;
    for (;;) {
        int rc = ntasi_asc_receive(&Adapter->Asc, &Out->Message);

        if (rc == NTASI_ASC_OK) {
            Out->Valid = TRUE;
            Adapter->Telemetry.Sampled |= NTASI_AOP_SAMPLED_RTKIT_CRASH;
            return STATUS_SUCCESS;
        }
        if (rc != NTASI_ASC_NO_MESSAGE)
            return STATUS_IO_DEVICE_ERROR;
        if (KeQueryInterruptTime() >= deadline)
            break;
        AppleAopPollYield(&polls, 200u);
    }
    return STATUS_IO_TIMEOUT;
}

static NTSTATUS AppleAopReplySysBuffer(PNTASI_AOP_ADAPTER Adapter, UCHAR Endpoint,
                                       ULONG Slot, ULONGLONG Payload)
{
    ULONG pages4k = (ULONG)((Payload >> NTASI_AOP_RTKIT_BUF_SZ_SHIFT) &
                            NTASI_AOP_RTKIT_BUF_SZ_MASK);
    ULONGLONG addr = Payload & NTASI_AOP_RTKIT_BUF_IOVA_MASK;
    ULONG rawLen;
    ULONG allocLen;
    ULONGLONG reply;
    NTSTATUS status;

    if (addr != 0)
        return STATUS_SUCCESS; /* SRAM pre-allocated by IOP: no reply */

    rawLen = pages4k * 4096u;
    allocLen = (rawLen + 16383u) & ~16383u;
    if (allocLen == 0 || allocLen > NTASI_AOP_RTKIT_SYSBUF_MAX)
        return STATUS_DEVICE_PROTOCOL_ERROR;
    if (Adapter->SysBuffers[Slot].Virtual != NULL)
        return STATUS_DEVICE_PROTOCOL_ERROR;

    status = AppleAopAllocateShared(allocLen, &Adapter->SysBuffers[Slot]);
    if (!NT_SUCCESS(status))
        return status;

    KeMemoryBarrier();
    reply = ((ULONGLONG)NTASI_AOP_RTKIT_MSG_BUF_REQ << NTASI_RTKIT_MGMT_TYPE_SHIFT) |
            ((ULONGLONG)pages4k << NTASI_AOP_RTKIT_BUF_SZ_SHIFT) |
            (Adapter->SysBuffers[Slot].DeviceAddress & NTASI_AOP_RTKIT_BUF_IOVA_MASK);
    return AppleAopSend(Adapter, Endpoint, reply);
}

static NTSTATUS AppleAopHandleSystemMessage(PNTASI_AOP_ADAPTER Adapter,
                                            const NTASI_AOP_INBOUND *Inbound)
{
    UCHAR ep = (UCHAR)Inbound->Message.endpoint;
    ULONGLONG payload = Inbound->Message.payload;
    UCHAR msgType = ntasi_rtkit_mgmt_type(payload);

    switch (ep) {
    case NTASI_RTKIT_EP_CRASHLOG:
        if (!Adapter->CrashlogReady && msgType == NTASI_AOP_RTKIT_MSG_BUF_REQ) {
            Adapter->CrashlogReady = TRUE;
            return AppleAopReplySysBuffer(Adapter, ep, NTASI_AOP_SYSBUF_CRASHLOG, payload);
        }
        Adapter->Telemetry.RtkitCrashed = 1;
        Adapter->Telemetry.Sampled |= NTASI_AOP_SAMPLED_RTKIT_CRASH;
        return STATUS_DEVICE_HARDWARE_ERROR;

    case NTASI_RTKIT_EP_SYSLOG:
        if (msgType == NTASI_AOP_RTKIT_MSG_BUF_REQ)
            return AppleAopReplySysBuffer(Adapter, ep, NTASI_AOP_SYSBUF_SYSLOG, payload);
        if (msgType == NTASI_AOP_SYSLOG_LOG)
            return AppleAopSend(Adapter, ep, payload);
        return STATUS_SUCCESS;

    case NTASI_RTKIT_EP_IOREPORT:
        if (msgType == NTASI_AOP_RTKIT_MSG_BUF_REQ)
            return AppleAopReplySysBuffer(Adapter, ep, NTASI_AOP_SYSBUF_IOREPORT, payload);
        if (msgType == NTASI_AOP_IOREPORT_ACK8 || msgType == NTASI_AOP_IOREPORT_ACKC)
            return AppleAopSend(Adapter, ep, payload);
        return STATUS_SUCCESS;

    case NTASI_RTKIT_EP_OSLOG: {
        ULONG oslogType = (ULONG)(payload >> NTASI_AOP_OSLOG_TYPE_SHIFT);

        if (oslogType == NTASI_AOP_OSLOG_TYPE_BUF_REQ) {
            ULONG sz = (ULONG)((payload >> NTASI_AOP_OSLOG_SIZE_SHIFT) &
                               NTASI_AOP_OSLOG_SIZE_MASK);
            ULONGLONG addr = (payload & NTASI_AOP_OSLOG_IOVA_MASK) << 12;
            ULONG allocLen;
            ULONGLONG reply;
            NTSTATUS status;

            if (addr != 0)
                return STATUS_SUCCESS;
            if (sz == 0)
                return STATUS_DEVICE_PROTOCOL_ERROR;
            allocLen = (sz + 16383u) & ~16383u;
            if (allocLen == 0 || allocLen > NTASI_AOP_RTKIT_SYSBUF_MAX)
                return STATUS_DEVICE_PROTOCOL_ERROR;
            if (Adapter->SysBuffers[NTASI_AOP_SYSBUF_OSLOG].Virtual != NULL)
                return STATUS_DEVICE_PROTOCOL_ERROR;

            status = AppleAopAllocateShared(allocLen,
                                            &Adapter->SysBuffers[NTASI_AOP_SYSBUF_OSLOG]);
            if (!NT_SUCCESS(status))
                return status;

            KeMemoryBarrier();
            reply = ((ULONGLONG)NTASI_AOP_OSLOG_TYPE_BUF_REQ << NTASI_AOP_OSLOG_TYPE_SHIFT) |
                    ((ULONGLONG)sz << NTASI_AOP_OSLOG_SIZE_SHIFT) |
                    ((Adapter->SysBuffers[NTASI_AOP_SYSBUF_OSLOG].DeviceAddress >> 12) &
                     NTASI_AOP_OSLOG_IOVA_MASK);
            return AppleAopSend(Adapter, ep, reply);
        }
        if (oslogType == NTASI_AOP_OSLOG_TYPE_LOG &&
            (payload & NTASI_AOP_OSLOG_RESERVED_MASK) == 0)
            return AppleAopSend(Adapter, ep, payload);
        return STATUS_SUCCESS;
    }

    default:
        if (msgType == NTASI_AOP_RTKIT_MSG_BUF_REQ &&
            (payload & NTASI_AOP_RTKIT_BUF_IOVA_MASK) == 0)
            return AppleAopSend(Adapter, ep, payload & NTASI_RTKIT_MGMT_TYPE_MASK);
        return STATUS_SUCCESS;
    }
}

static ULONGLONG AppleAopMgmt(UCHAR Type, ULONGLONG Base)
{
    return ntasi_rtkit_with_mgmt_type(Base, Type);
}

static NTSTATUS AppleAopRtkitBoot(PNTASI_AOP_ADAPTER Adapter)
{
    NTASI_AOP_INBOUND inbound;
    NTSTATUS status;
    uint16_t minVersion = 0;
    uint16_t maxVersion = 0;
    uint16_t wantVersion = 0;
    ULONG guard;
    BOOLEAN epmapDone = FALSE;

    /*
     * Wake.  A core that iBoot left running is already past HELLO, so it will
     * not send one spontaneously; SET_IOP_PWR_STATE = INIT is what makes it
     * re-run the whole HELLO/EPMAP sequence.  This is the single message that
     * makes the ATTACH path work at all, and it is also harmless on a core we
     * just released from reset, which is why both paths converge here.
     */
    status = AppleAopSend(Adapter, NTASI_RTKIT_EP_MGMT,
                          AppleAopMgmt(NTASI_AOP_MGMT_SET_IOP_PWR,
                                       NTASI_AOP_PWR_STATE_INIT));
    if (!NT_SUCCESS(status))
        return status;

    /* HELLO */
    for (guard = 0; guard < 64u; guard++) {
        status = AppleAopReceive(Adapter, NTASI_AOP_MAILBOX_POLL_LIMIT, &inbound);
        if (!NT_SUCCESS(status))
            return status;
        if (inbound.Message.endpoint == NTASI_RTKIT_EP_MGMT &&
            ntasi_rtkit_mgmt_type(inbound.Message.payload) == NTASI_RTKIT_MGMT_HELLO)
            break;
    }
    if (guard >= 64u)
        return STATUS_IO_TIMEOUT;

    ntasi_rtkit_hello_parse(inbound.Message.payload, &minVersion, &maxVersion);
    Adapter->Telemetry.RtkitHelloMinVersion = minVersion;
    Adapter->Telemetry.RtkitHelloMaxVersion = maxVersion;
    Adapter->Telemetry.Sampled |= NTASI_AOP_SAMPLED_RTKIT_HELLO;
    if (!ntasi_rtkit_hello_negotiate(minVersion, maxVersion, &wantVersion))
        return STATUS_REVISION_MISMATCH;
    Adapter->Telemetry.RtkitNegotiatedVersion = wantVersion;

    status = AppleAopSend(Adapter, NTASI_RTKIT_EP_MGMT,
                          ntasi_rtkit_hello_ack(wantVersion));
    if (!NT_SUCCESS(status))
        return status;

    /* EPMAP: record every endpoint, including the AFK block at 0x20..0x2e. */
    for (guard = 0; guard < 64u && !epmapDone; guard++) {
        uint8_t base = 0;
        uint32_t bitmap = 0;
        bool last = false;
        unsigned int bit;
        ULONGLONG reply;

        status = AppleAopReceive(Adapter, NTASI_AOP_MAILBOX_POLL_LIMIT, &inbound);
        if (!NT_SUCCESS(status))
            return status;
        if (inbound.Message.endpoint != NTASI_RTKIT_EP_MGMT ||
            ntasi_rtkit_mgmt_type(inbound.Message.payload) != NTASI_RTKIT_MGMT_EPMAP)
            continue;

        ntasi_rtkit_epmap_parse(inbound.Message.payload, &base, &bitmap, &last);
        for (bit = 0; bit < 32u; bit++) {
            uint8_t endpoint;

            if ((bitmap & (UINT32_C(1) << bit)) == 0)
                continue;
            endpoint = ntasi_rtkit_epmap_endpoint(base, bit);
            if (endpoint < NTASI_AOP_RTKIT_SYSTEM_ENDPOINT_LIMIT) {
                Adapter->Telemetry.RtkitSystemEndpoints |= (1ul << endpoint);
            } else if (endpoint >= NTASI_AOP_AFK_EP_FIRST &&
                       endpoint < NTASI_AOP_AFK_EP_FIRST + 32u) {
                ULONG slot = (ULONG)endpoint - NTASI_AOP_AFK_EP_FIRST;

                Adapter->Telemetry.RtkitAppEndpoints |= (1ul << slot);
                if (slot < NTASI_AOP_AFK_EP_COUNT)
                    Adapter->Endpoints[slot].Present = TRUE;
            }
        }

        reply = AppleAopMgmt(NTASI_RTKIT_MGMT_EPMAP,
                             (ULONGLONG)base << NTASI_RTKIT_EPMAP_BASE_SHIFT);
        reply |= last ? NTASI_RTKIT_EPMAP_DONE : 1ull;
        status = AppleAopSend(Adapter, NTASI_RTKIT_EP_MGMT, reply);
        if (!NT_SUCCESS(status))
            return status;
        epmapDone = last ? TRUE : FALSE;
    }
    if (!epmapDone)
        return STATUS_IO_TIMEOUT;

    /*
     * A complete EPMAP has been walked, so an endpoint bit that is clear now
     * means "the coprocessor did not advertise it" rather than "we never
     * asked".  Both bitmaps are only interpretable with this bit set.
     */
    Adapter->Telemetry.Sampled |= NTASI_AOP_SAMPLED_RTKIT_EPMAP;

    /*
     * Start the system endpoints in rtkit.c order, then any remaining
     * advertised system endpoints (1..31).
     */
    {
        static const UCHAR required[] = { NTASI_RTKIT_EP_DEBUG,
                                          NTASI_RTKIT_EP_CRASHLOG,
                                          NTASI_RTKIT_EP_SYSLOG,
                                          NTASI_RTKIT_EP_IOREPORT,
                                          NTASI_RTKIT_EP_OSLOG };
        ULONG startedMask = 0;
        ULONG index;
        UCHAR ep;

        for (index = 0; index < RTL_NUMBER_OF(required); index++) {
            UCHAR endpoint = required[index];

            if ((Adapter->Telemetry.RtkitSystemEndpoints & (1ul << endpoint)) == 0)
                continue;
            startedMask |= (1ul << endpoint);
            status = AppleAopSend(
                Adapter, NTASI_RTKIT_EP_MGMT,
                AppleAopMgmt(NTASI_AOP_MGMT_START_EP,
                             ((ULONGLONG)endpoint << NTASI_AOP_MGMT_START_EP_SHIFT) |
                                 NTASI_AOP_MGMT_START_EP_FLAG));
            if (!NT_SUCCESS(status))
                return status;
        }
        for (ep = 1u; ep < NTASI_AOP_RTKIT_SYSTEM_ENDPOINT_LIMIT; ep++) {
            if ((Adapter->Telemetry.RtkitSystemEndpoints & (1ul << ep)) == 0)
                continue;
            if ((startedMask & (1ul << ep)) != 0)
                continue;
            status = AppleAopSend(
                Adapter, NTASI_RTKIT_EP_MGMT,
                AppleAopMgmt(NTASI_AOP_MGMT_START_EP,
                             ((ULONGLONG)ep << NTASI_AOP_MGMT_START_EP_SHIFT) |
                                 NTASI_AOP_MGMT_START_EP_FLAG));
            if (!NT_SUCCESS(status))
                return status;
        }
    }

    /* Wait for the IOP power acknowledgement, servicing system endpoints. */
    for (guard = 0; guard < 256u; guard++) {
        status = AppleAopReceive(Adapter, NTASI_AOP_MAILBOX_POLL_LIMIT, &inbound);
        if (!NT_SUCCESS(status))
            return status;
        if (inbound.Message.endpoint == NTASI_RTKIT_EP_MGMT &&
            ntasi_rtkit_mgmt_type(inbound.Message.payload) ==
                NTASI_AOP_MGMT_IOP_PWR_ACK)
            break;
        if (inbound.Message.endpoint != NTASI_RTKIT_EP_MGMT &&
            inbound.Message.endpoint < NTASI_AOP_RTKIT_SYSTEM_ENDPOINT_LIMIT) {
            status = AppleAopHandleSystemMessage(Adapter, &inbound);
            if (!NT_SUCCESS(status))
                return status;
        }
    }
    if (guard >= 256u)
        return STATUS_IO_TIMEOUT;

    status = AppleAopSend(Adapter, NTASI_RTKIT_EP_MGMT,
                          AppleAopMgmt(NTASI_AOP_MGMT_SET_AP_PWR,
                                       NTASI_AOP_PWR_STATE_ON));
    if (!NT_SUCCESS(status))
        return status;

    /* Briefly drain system endpoints while waiting for AP_PWR_ACK (200 ms). */
    {
        ULONGLONG deadline = KeQueryInterruptTime() + 2000000ull; /* 200 ms */

        for (;;) {
            ULONG remainUs = AppleAopRemainingUs(deadline);

            if (remainUs == 0)
                break;
            status = AppleAopReceive(Adapter, remainUs, &inbound);
            if (status == STATUS_IO_TIMEOUT)
                break;
            if (!NT_SUCCESS(status))
                return status;
            if (inbound.Message.endpoint == NTASI_RTKIT_EP_MGMT &&
                ntasi_rtkit_mgmt_type(inbound.Message.payload) ==
                    NTASI_AOP_MGMT_AP_PWR_ACK)
                break;
            if (inbound.Message.endpoint > 0u &&
                inbound.Message.endpoint < NTASI_AOP_RTKIT_SYSTEM_ENDPOINT_LIMIT) {
                status = AppleAopHandleSystemMessage(Adapter, &inbound);
                if (!NT_SUCCESS(status))
                    return status;
            }
        }
    }

    Adapter->Telemetry.RtkitBooted = 1;
    Adapter->Telemetry.Sampled |= NTASI_AOP_SAMPLED_RTKIT_BOOTED;
    return STATUS_SUCCESS;
}

static BOOLEAN AppleAopReadLastColdTelemetry(PNTASI_AOP_ADAPTER Adapter,
                                             PNTASI_AOP_TELEMETRY_REPORT OutSaved)
{
    DECLARE_CONST_UNICODE_STRING(coldValueName, L"AppleAopAudioLastColdTelemetryV3");
    WDFKEY key = NULL;
    ULONG valueLen = 0;
    ULONG valueType = 0;
    NTSTATUS status;

    if (Adapter == NULL || Adapter->Device == NULL || OutSaved == NULL)
        return FALSE;

    RtlZeroMemory(OutSaved, sizeof(*OutSaved));
    status = WdfDeviceOpenRegistryKey(Adapter->Device, PLUGPLAY_REGKEY_DEVICE,
                                      KEY_READ, WDF_NO_OBJECT_ATTRIBUTES, &key);
    if (!NT_SUCCESS(status))
        return FALSE;

    status = WdfRegistryQueryValue(key, &coldValueName, (ULONG)sizeof(*OutSaved),
                                   OutSaved, &valueLen, &valueType);
    WdfRegistryClose(key);

    if (!NT_SUCCESS(status) || valueType != REG_BINARY ||
        valueLen != (ULONG)sizeof(*OutSaved))
        return FALSE;

    if (OutSaved->Version != NTASI_AOP_TELEMETRY_VERSION ||
        OutSaved->Size != (ULONG)sizeof(*OutSaved) ||
        OutSaved->Signature != NTASI_AOP_TELEMETRY_SIGNATURE ||
        (OutSaved->Sampled & NTASI_AOP_SAMPLED_RTKIT_EPMAP) == 0 ||
        OutSaved->RtkitAppEndpoints == 0)
        return FALSE;

    return TRUE;
}

static NTSTATUS AppleAopRtkitAttachLive(PNTASI_AOP_ADAPTER Adapter)
{
    NTASI_AOP_TELEMETRY_REPORT saved;
    NTASI_AOP_INBOUND inbound;
    ULONG slot;
    ULONGLONG deadline;
    NTSTATUS status;
    BOOLEAN targeted = FALSE;

    if (!AppleAopReadLastColdTelemetry(Adapter, &saved))
        return STATUS_IO_TIMEOUT;

    status = AppleAopSend(Adapter, NTASI_RTKIT_EP_MGMT,
                          AppleAopMgmt(NTASI_AOP_MGMT_SET_AP_PWR,
                                       NTASI_AOP_PWR_STATE_ON));
    if (!NT_SUCCESS(status))
        return status;

    deadline = KeQueryInterruptTime() + 1500000ull; /* 150 ms */
    for (;;) {
        ULONG remainUs = AppleAopRemainingUs(deadline);

        if (remainUs == 0)
            break;
        status = AppleAopReceive(Adapter, remainUs, &inbound);
        if (status == STATUS_IO_TIMEOUT)
            break;
        if (!NT_SUCCESS(status))
            return status;
        if (inbound.Message.endpoint == NTASI_RTKIT_EP_MGMT) {
            UCHAR mgmtType = ntasi_rtkit_mgmt_type(inbound.Message.payload);

            if (mgmtType == NTASI_AOP_MGMT_AP_PWR_ACK)
                break;
            if (mgmtType == NTASI_AOP_MGMT_PING) {
                status = AppleAopSend(Adapter, NTASI_RTKIT_EP_MGMT,
                                      AppleAopMgmt(NTASI_AOP_MGMT_PONG, 0ull));
                if (!NT_SUCCESS(status))
                    return status;
            }
        } else if (inbound.Message.endpoint > 0u &&
                   inbound.Message.endpoint < NTASI_AOP_RTKIT_SYSTEM_ENDPOINT_LIMIT) {
            status = AppleAopHandleSystemMessage(Adapter, &inbound);
            if (!NT_SUCCESS(status))
                return status;
        }
    }

    Adapter->Telemetry.RtkitHelloMinVersion = saved.RtkitHelloMinVersion;
    Adapter->Telemetry.RtkitHelloMaxVersion = saved.RtkitHelloMaxVersion;
    Adapter->Telemetry.RtkitNegotiatedVersion = saved.RtkitNegotiatedVersion;
    Adapter->Telemetry.RtkitSystemEndpoints = saved.RtkitSystemEndpoints;
    Adapter->Telemetry.RtkitAppEndpoints = saved.RtkitAppEndpoints;
    Adapter->Telemetry.RtkitBooted = 1;
    Adapter->Telemetry.Sampled |= NTASI_AOP_SAMPLED_RTKIT_EPMAP |
                                  NTASI_AOP_SAMPLED_RTKIT_BOOTED;

    for (slot = 0; slot < NTASI_AOP_AFK_EP_COUNT; slot++)
        Adapter->Endpoints[slot].Present = FALSE;

    if ((saved.Sampled & NTASI_AOP_SAMPLED_AUDIO_SERVICE) != 0 &&
        saved.AudioServiceFound &&
        saved.AudioEndpoint >= NTASI_AOP_AFK_EP_FIRST &&
        saved.AudioEndpoint < NTASI_AOP_AFK_EP_FIRST + NTASI_AOP_AFK_EP_COUNT) {
        ULONG audioSlot = saved.AudioEndpoint - NTASI_AOP_AFK_EP_FIRST;

        if ((saved.RtkitAppEndpoints & (1ul << audioSlot)) != 0) {
            Adapter->Endpoints[audioSlot].Present = TRUE;
            targeted = TRUE;
        }
    }

    if (!targeted) {
        for (slot = 0; slot < NTASI_AOP_AFK_EP_COUNT; slot++) {
            if ((saved.RtkitAppEndpoints & (1ul << slot)) != 0)
                Adapter->Endpoints[slot].Present = TRUE;
        }
    }

    return STATUS_SUCCESS;
}

/* ------------------------------------------------ AFK endpoint bring-up -- */

static VOID AppleAopFreeShared(PNTASI_AOP_SHARED_BUFFER Buffer)
{
    if (Buffer->RawVirtual != NULL) {
        MmFreeContiguousMemorySpecifyCache(Buffer->RawVirtual, Buffer->RawLength,
                                           Buffer->CacheType);
    } else if (Buffer->Virtual != NULL) {
        MmFreeContiguousMemorySpecifyCache(Buffer->Virtual, Buffer->Length,
                                           Buffer->CacheType);
    }
    Buffer->RawVirtual = NULL;
    Buffer->RawLength = 0;
    Buffer->Virtual = NULL;
    Buffer->Length = 0;
    Buffer->DeviceAddress = 0;
    Buffer->Physical.QuadPart = 0;
    Buffer->CacheType = MmCached;
}

/*
 * Allocate a coprocessor-visible buffer aligned to the 16 KiB dart-aop page.
 * The device address is the physical address, which is correct ONLY when the
 * aop_dart stream is in bypass; every caller checks
 * Adapter->Telemetry.DataPathState first.  A 42-bit ceiling is imposed because
 * aop.rs sets exactly that DMA mask.
 */
#define NTASI_AOP_DMA_ADDRESS_LIMIT 0x40000000000ull /* 1 << 42 */

static NTSTATUS AppleAopAllocateSharedWithCache(ULONG Length,
                                                MEMORY_CACHING_TYPE CacheType,
                                                PNTASI_AOP_SHARED_BUFFER Buffer)
{
    PHYSICAL_ADDRESS low;
    PHYSICAL_ADDRESS high;
    PHYSICAL_ADDRESS boundary;
    ULONG alignedLen;
    ULONG rawLen;
    PVOID rawVa;
    ULONGLONG rawPa;
    ULONG pad;

    RtlZeroMemory(Buffer, sizeof(*Buffer));
    if (Length == 0 || Length > 0xffffffffu - (2u * NTASI_AOP_DART_PAGE_SIZE))
        return STATUS_INVALID_PARAMETER;

    alignedLen = (Length + NTASI_AOP_DART_PAGE_SIZE - 1u) &
                 ~(NTASI_AOP_DART_PAGE_SIZE - 1u);
    rawLen = alignedLen + NTASI_AOP_DART_PAGE_SIZE;
    low.QuadPart = 0;
    high.QuadPart = (LONGLONG)(NTASI_AOP_DMA_ADDRESS_LIMIT - 1ull);
    boundary.QuadPart = 0;

    rawVa = MmAllocateContiguousMemorySpecifyCache(rawLen, low, high,
                                                   boundary, CacheType);
    if (rawVa == NULL)
        return STATUS_INSUFFICIENT_RESOURCES;

    RtlZeroMemory(rawVa, rawLen);
    rawPa = (ULONGLONG)MmGetPhysicalAddress(rawVa).QuadPart;
    pad = (ULONG)((NTASI_AOP_DART_PAGE_SIZE -
                   (rawPa & (NTASI_AOP_DART_PAGE_SIZE - 1ull))) &
                  (NTASI_AOP_DART_PAGE_SIZE - 1ull));

    Buffer->RawVirtual = rawVa;
    Buffer->RawLength = rawLen;
    Buffer->Virtual = (PUCHAR)rawVa + pad;
    Buffer->Physical.QuadPart = (LONGLONG)(rawPa + pad);
    Buffer->DeviceAddress = rawPa + pad;
    Buffer->Length = Length;
    Buffer->CacheType = CacheType;
    return STATUS_SUCCESS;
}

static NTSTATUS AppleAopAllocateShared(ULONG Length, PNTASI_AOP_SHARED_BUFFER Buffer)
{
    return AppleAopAllocateSharedWithCache(Length, MmCached, Buffer);
}

static PUCHAR AppleAopRingBase(PNTASI_AOP_AFK_ENDPOINT_STATE State,
                               const struct ntasi_aop_afk_ring *Ring)
{
    return (PUCHAR)State->Shared.Virtual + Ring->offset;
}

static ULONG AppleAopRingLoad32(PNTASI_AOP_AFK_ENDPOINT_STATE State, ULONG Offset)
{
    ULONG value;

    RtlCopyMemory(&value, (PUCHAR)State->Shared.Virtual + Offset, sizeof(value));
    return value;
}

static VOID AppleAopRingStore32(PNTASI_AOP_AFK_ENDPOINT_STATE State, ULONG Offset,
                                ULONG Value)
{
    RtlCopyMemory((PUCHAR)State->Shared.Virtual + Offset, &Value, sizeof(Value));
}

static NTSTATUS AppleAopEpicReadEntry(PNTASI_AOP_AFK_ENDPOINT_STATE State,
                                      PUCHAR Buffer, ULONG BufferLength,
                                      PULONG OutLength, PULONG OutChannel,
                                      PULONG OutType);

static VOID AppleAopRecordAfkFailure(PNTASI_AOP_ADAPTER Adapter, ULONG Slot,
                                     UCHAR Endpoint, ULONG Code, ULONG Opcode,
                                     ULONG State)
{
    Adapter->AfkDebug[1] |= (1ul << Slot);
    if (Adapter->AfkDebug[2] == 0) {
        Adapter->AfkDebug[2] = Endpoint;
        Adapter->AfkDebug[3] = Code;
        Adapter->AfkDebug[4] = Opcode;
        Adapter->AfkDebug[5] = State;
    }
}

static VOID AppleAopRecordBrokerService(PNTASI_AOP_ADAPTER Adapter,
                                        UCHAR Ep,
                                        ULONG Chan,
                                        const char *Name)
{
    ULONG k;
    PNTASI_AOP_SENSOR_SVC_ENTRY dst;

    if (Adapter == NULL || Name == NULL || Name[0] == '\0')
        return;

    for (k = 0u; k < Adapter->BrokerServiceCount; k++) {
        if (Adapter->BrokerServices[k].Ep == Ep &&
            Adapter->BrokerServices[k].Chan == Chan) {
            return;
        }
    }
    if (Adapter->BrokerServiceCount >= NTASI_AOP_BROKER_MAX_SERVICES)
        return;

    dst = &Adapter->BrokerServices[Adapter->BrokerServiceCount++];
    dst->Ep = Ep;
    dst->Reserved[0] = 0u;
    dst->Reserved[1] = 0u;
    dst->Reserved[2] = 0u;
    dst->Chan = Chan;
    for (k = 0u; k < sizeof(dst->Name) - 1u && Name[k] != '\0'; k++)
        dst->Name[k] = Name[k];
    dst->Name[k] = '\0';
}

static VOID AppleAopEnqueueSensorReport(PNTASI_AOP_ADAPTER Adapter,
                                        UCHAR Ep,
                                        USHORT Subtype,
                                        ULONG Chan,
                                        const UCHAR *Data,
                                        ULONG Len)
{
    ULONG slotIdx;
    ULONG copyLen;

    if (Adapter == NULL)
        return;
    copyLen = (Len <= NTASI_AOP_BROKER_REPORT_MAX_BYTES)
                  ? Len
                  : NTASI_AOP_BROKER_REPORT_MAX_BYTES;
    if (Adapter->SensorReportCount >= NTASI_AOP_BROKER_MAX_REPORTS) {
        slotIdx = Adapter->SensorReportHead;
        Adapter->SensorReportHead =
            (Adapter->SensorReportHead + 1u) % NTASI_AOP_BROKER_MAX_REPORTS;
    } else {
        slotIdx = (Adapter->SensorReportHead + Adapter->SensorReportCount) %
                  NTASI_AOP_BROKER_MAX_REPORTS;
        Adapter->SensorReportCount++;
    }
    Adapter->SensorReports[slotIdx].Ep = Ep;
    Adapter->SensorReports[slotIdx].Reserved0 = 0u;
    Adapter->SensorReports[slotIdx].Subtype = Subtype;
    Adapter->SensorReports[slotIdx].Chan = Chan;
    Adapter->SensorReports[slotIdx].Len = copyLen;
    if (copyLen > 0u && Data != NULL)
        RtlCopyMemory(Adapter->SensorReports[slotIdx].Data, Data, copyLen);
}

static VOID AppleAopHandleBrokerEpicMessage(PNTASI_AOP_ADAPTER Adapter,
                                            UCHAR Ep,
                                            ULONG Channel,
                                            const UCHAR *Raw,
                                            ULONG Length)
{
    struct ntasi_aop_epic_header header;
    struct ntasi_aop_service_announce announce;
    const UCHAR *body;
    ULONG bodyLen;

    if (Adapter == NULL || Raw == NULL || Length < NTASI_AOP_EPIC_HEADER_SIZE)
        return;
    if (ntasi_aop_epic_header_decode(Raw, Length, &header) != NTASI_AOP_OK)
        return;
    if (header.sub_version >= 4u && Length >= 0x22u) {
        header.tag = (uint16_t)Raw[0x20u] |
                     ((uint16_t)Raw[0x21u] << 8);
    }

    body = Raw + NTASI_AOP_EPIC_HEADER_SIZE;
    bodyLen = Length - NTASI_AOP_EPIC_HEADER_SIZE;

    if (header.category == NTASI_AOP_EPIC_CATEGORY_REPORT) {
        if (header.subtype == NTASI_AOP_EPIC_SUBTYPE_STD_SERVICE) {
            if (ntasi_aop_service_announce_parse(body, bodyLen, &announce) != NTASI_AOP_OK)
                return;
            Adapter->AfkDebug[8]++;
            AppleAopRecordBrokerService(Adapter, Ep, announce.channel, announce.name);
            if (ntasi_aop_service_is_audio(&announce)) {
                Adapter->AudioEndpoint = Ep;
                Adapter->AudioChannel = announce.channel;
                Adapter->AudioEpicSubVersion = (header.sub_version >= 4u) ? 4u : 2u;
                Adapter->AudioServiceFound = TRUE;
                Adapter->Telemetry.AudioEndpoint = Ep;
                Adapter->Telemetry.AudioChannel = announce.channel;
                Adapter->Telemetry.AudioServiceFound = 1;
                Adapter->Telemetry.Sampled |= NTASI_AOP_SAMPLED_AUDIO_SERVICE;
                Adapter->AfkDebug[7] = Adapter->AudioEpicSubVersion;
                Adapter->AfkDebug[9] = Adapter->AudioEndpoint;
                Adapter->AfkDebug[10] = Adapter->AudioChannel;
            }
        } else if (header.subtype == 0x00C4u || header.subtype == 0x00C2u ||
                   header.subtype == 0x00C1u) {
            AppleAopEnqueueSensorReport(Adapter, Ep, header.subtype, Channel, body, bodyLen);
        }
    } else if (header.category == NTASI_AOP_EPIC_CATEGORY_REPLY) {
        ULONG extraLen = (bodyLen > 4u) ? (bodyLen - 4u) : 0u;

        if (extraLen > NTASI_AOP_BROKER_EPIC_EXTRA_MAX)
            extraLen = NTASI_AOP_BROKER_EPIC_EXTRA_MAX;
        Adapter->BrokerReplyReceived = TRUE;
        Adapter->BrokerReplyEp = Ep;
        Adapter->BrokerReplyChan = Channel;
        Adapter->BrokerReplyRc = (bodyLen >= 4u)
            ? ((ULONG)body[0] | ((ULONG)body[1] << 8) |
               ((ULONG)body[2] << 16) | ((ULONG)body[3] << 24))
            : 0xFFFFFFFFu;
        Adapter->BrokerReplyExtraLen = extraLen;
        if (extraLen > 0u)
            RtlCopyMemory(Adapter->BrokerReplyExtra, body + 4u, extraLen);
    }
}

static VOID AppleAopDrainAfkRx(PNTASI_AOP_ADAPTER Adapter, ULONG Slot,
                               PUCHAR Scratch, ULONG ScratchLen)
{
    PNTASI_AOP_AFK_ENDPOINT_STATE state;
    ULONG guard;

    if (Scratch == NULL || ScratchLen == 0 || Slot >= NTASI_AOP_AFK_EP_COUNT)
        return;
    state = &Adapter->Endpoints[Slot];
    if (state->Shared.Virtual == NULL || !state->Core.have_rx)
        return;

    for (guard = 0; guard < 64u; guard++) {
        ULONG length = 0;
        ULONG channel = 0;
        ULONG type = 0;
        NTSTATUS read = AppleAopEpicReadEntry(state, Scratch, ScratchLen,
                                              &length, &channel, &type);

        if (read == STATUS_NO_MORE_ENTRIES || !NT_SUCCESS(read))
            break;
        AppleAopHandleBrokerEpicMessage(Adapter, state->Core.index, channel, Scratch, length);
    }
}

static VOID AppleAopHandleAfkDoorbell(PNTASI_AOP_ADAPTER Adapter, ULONG Slot,
                                      ULONGLONG Payload, PUCHAR Scratch,
                                      ULONG ScratchLen)
{
    PNTASI_AOP_AFK_ENDPOINT_STATE state;
    UCHAR endpoint;
    struct ntasi_aop_afk_event event;
    ULONG opcode = ntasi_aop_afk_msg_opcode(Payload);
    NTSTATUS status = STATUS_SUCCESS;
    int rc;

    if (Slot >= NTASI_AOP_AFK_EP_COUNT)
        return;
    state = &Adapter->Endpoints[Slot];
    if (!state->Present)
        return;

    endpoint = (UCHAR)(NTASI_AOP_AFK_EP_FIRST + Slot);
    Adapter->AfkDebug[0]++;

    rc = ntasi_aop_afk_endpoint_recv(&state->Core, Payload, &event);
    if (rc != NTASI_AOP_OK) {
        AppleAopRecordAfkFailure(Adapter, Slot, endpoint, (ULONG)(-(LONG)rc),
                                 opcode, (ULONG)state->Core.state);
        return;
    }

    switch (event.action) {
    case NTASI_AOP_ACT_SEND_INIT_ACK:
        status = AppleAopSend(Adapter, endpoint, ntasi_aop_afk_msg_init_ack());
        break;

    case NTASI_AOP_ACT_ALLOC_BUFFER: {
        ULONG length = (ULONG)event.param;
        ULONGLONG doorbell = 0;

        Adapter->AfkDebug[6] = length;
        if (length == 0 || length > NTASI_AOP_AFK_BUFFER_MAX) {
            status = STATUS_DEVICE_PROTOCOL_ERROR;
            break;
        }
        if (!NT_SUCCESS(AppleAopDartInspect(Adapter))) {
            status = STATUS_DEVICE_NOT_READY;
            break;
        }
        status = AppleAopAllocateShared(length, &state->Shared);
        if (!NT_SUCCESS(status))
            break;
        if (ntasi_aop_afk_msg_getbuf_ack(state->Shared.DeviceAddress, &doorbell) !=
            NTASI_AOP_OK) {
            AppleAopFreeShared(&state->Shared);
            status = STATUS_DEVICE_CONFIGURATION_ERROR;
            break;
        }
        KeMemoryBarrier();
        status = AppleAopSend(Adapter, endpoint, doorbell);
        if (!NT_SUCCESS(status))
            AppleAopFreeShared(&state->Shared);
        break;
    }

    case NTASI_AOP_ACT_SET_RX:
    case NTASI_AOP_ACT_SET_TX: {
        struct ntasi_aop_afk_ring ring;
        struct ntasi_aop_afk_event followUp;
        uint32_t bufsz;
        uint32_t offset;
        uint32_t unusedSize = 0;
        BOOLEAN isRx = (event.action == NTASI_AOP_ACT_SET_RX) ? TRUE : FALSE;

        if (state->Shared.Virtual == NULL) {
            status = STATUS_DEVICE_PROTOCOL_ERROR;
            break;
        }
        ntasi_aop_afk_rb_decode_init(event.param, &unusedSize, &offset);
        if (offset + 4u > state->Shared.Length) {
            status = STATUS_DEVICE_PROTOCOL_ERROR;
            break;
        }
        KeMemoryBarrier();
        bufsz = AppleAopRingLoad32(state, offset);
        if (ntasi_aop_afk_ring_parse(event.param, bufsz, state->Shared.Length,
                                     &ring) != NTASI_AOP_OK) {
            status = STATUS_DEVICE_PROTOCOL_ERROR;
            break;
        }
        if (ntasi_aop_afk_endpoint_set_ring(&state->Core, isRx ? true : false, &ring,
                                            &followUp) != NTASI_AOP_OK) {
            status = STATUS_DEVICE_PROTOCOL_ERROR;
            break;
        }
        if (followUp.action == NTASI_AOP_ACT_SEND_START)
            status = AppleAopSend(Adapter, endpoint, ntasi_aop_afk_msg_start());
        break;
    }

    case NTASI_AOP_ACT_SEND_START:
        status = AppleAopSend(Adapter, endpoint, ntasi_aop_afk_msg_start());
        break;

    case NTASI_AOP_ACT_DRAIN_RX:
        AppleAopDrainAfkRx(Adapter, Slot, Scratch, ScratchLen);
        break;

    case NTASI_AOP_ACT_NONE:
    default:
        break;
    }

    if (!NT_SUCCESS(status)) {
        AppleAopRecordAfkFailure(Adapter, Slot, endpoint, (ULONG)status,
                                 opcode, (ULONG)state->Core.state);
        return;
    }
    if (state->Core.state == NTASI_AOP_EP_RUNNING && !state->Running) {
        state->Running = TRUE;
        Adapter->Telemetry.AfkEndpointsStarted |= (1ul << Slot);
        AppleAopDrainAfkRx(Adapter, Slot, Scratch, ScratchLen);
    }
}

static NTSTATUS AppleAopPumpMailboxOnce(PNTASI_AOP_ADAPTER Adapter, PUCHAR Scratch,
                                        ULONG ScratchLen, PBOOLEAN OutSawAny)
{
    ULONG guard;
    BOOLEAN sawAny = FALSE;
    NTSTATUS status = STATUS_SUCCESS;

    for (guard = 0; guard < 64u; guard++) {
        NTASI_AOP_INBOUND inbound;
        NTSTATUS recvStatus = AppleAopReceive(Adapter, 1u, &inbound);
        UCHAR ep;

        if (recvStatus == STATUS_IO_TIMEOUT)
            break;
        if (!NT_SUCCESS(recvStatus)) {
            status = recvStatus;
            break;
        }
        sawAny = TRUE;
        ep = (UCHAR)inbound.Message.endpoint;

        if (ep == NTASI_RTKIT_EP_MGMT) {
            if (ntasi_rtkit_mgmt_type(inbound.Message.payload) ==
                NTASI_AOP_MGMT_PING) {
                status = AppleAopSend(Adapter, NTASI_RTKIT_EP_MGMT,
                                      AppleAopMgmt(NTASI_AOP_MGMT_PONG, 0ull));
                if (!NT_SUCCESS(status))
                    break;
            }
        } else if (ep < NTASI_AOP_RTKIT_SYSTEM_ENDPOINT_LIMIT) {
            status = AppleAopHandleSystemMessage(Adapter, &inbound);
            if (!NT_SUCCESS(status))
                break;
        } else if (ep >= NTASI_AOP_AFK_EP_FIRST &&
                   ep < NTASI_AOP_AFK_EP_FIRST + NTASI_AOP_AFK_EP_COUNT) {
            AppleAopHandleAfkDoorbell(Adapter,
                                      (ULONG)ep - NTASI_AOP_AFK_EP_FIRST,
                                      inbound.Message.payload, Scratch, ScratchLen);
        }
    }

    if (OutSawAny != NULL)
        *OutSawAny = sawAny;
    return status;
}

static NTSTATUS AppleAopStartAllAfkEndpoints(PNTASI_AOP_ADAPTER Adapter,
                                             BOOLEAN LiveReattach)
{
    UCHAR *scratch = (UCHAR *)ExAllocatePool2(POOL_FLAG_NON_PAGED,
                                              NTASI_AOP_EPIC_MSG_MAX,
                                              NTASI_AOP_POOL_TAG);
    ULONG slot;
    ULONGLONG deadline;
    ULONG polls = 0;

    if (scratch == NULL)
        return STATUS_INSUFFICIENT_RESOURCES;

    RtlZeroMemory(Adapter->AfkDebug, sizeof(Adapter->AfkDebug));
    Adapter->AudioEpicSubVersion = 2u;

    if (LiveReattach) {
        /* Phase 1: send AFK INIT only (no MGMT_START_EP yet). */
        for (slot = 0; slot < NTASI_AOP_AFK_EP_COUNT; slot++) {
            PNTASI_AOP_AFK_ENDPOINT_STATE state = &Adapter->Endpoints[slot];
            UCHAR endpoint = (UCHAR)(NTASI_AOP_AFK_EP_FIRST + slot);
            BOOLEAN sawAny = FALSE;
            NTSTATUS status;

            if (!state->Present || state->Shared.Virtual != NULL)
                continue;
            ntasi_aop_afk_endpoint_init(&state->Core, endpoint);

            status = AppleAopSend(Adapter, endpoint, ntasi_aop_afk_msg_init());
            if (!NT_SUCCESS(status)) {
                AppleAopRecordAfkFailure(Adapter, slot, endpoint, (ULONG)status,
                                         NTASI_AOP_AFK_OPC_INIT,
                                         (ULONG)state->Core.state);
                continue;
            }
            (VOID)AppleAopPumpMailboxOnce(Adapter, scratch, NTASI_AOP_EPIC_MSG_MAX,
                                          &sawAny);
        }

        deadline = KeQueryInterruptTime() + 10000000ull; /* 1000 ms */
        while (!Adapter->AudioServiceFound && KeQueryInterruptTime() < deadline) {
            BOOLEAN sawAny = FALSE;

            (VOID)AppleAopPumpMailboxOnce(Adapter, scratch, NTASI_AOP_EPIC_MSG_MAX,
                                          &sawAny);
            if (!sawAny) {
                for (slot = 0; slot < NTASI_AOP_AFK_EP_COUNT; slot++) {
                    if (Adapter->Endpoints[slot].Running) {
                        AppleAopDrainAfkRx(Adapter, slot, scratch,
                                           NTASI_AOP_EPIC_MSG_MAX);
                    }
                }
                if (!Adapter->AudioServiceFound && KeQueryInterruptTime() < deadline)
                    AppleAopPollYield(&polls, 200u);
            } else {
                polls = 0;
            }
        }

        if (Adapter->AudioServiceFound || Adapter->AfkDebug[0] != 0u) {
            ExFreePoolWithTag(scratch, NTASI_AOP_POOL_TAG);
            return STATUS_SUCCESS;
        }

        /* Phase 2 fallback: no doorbell arrived, send MGMT_START_EP + INIT. */
        polls = 0;
        for (slot = 0; slot < NTASI_AOP_AFK_EP_COUNT; slot++) {
            PNTASI_AOP_AFK_ENDPOINT_STATE state = &Adapter->Endpoints[slot];
            UCHAR endpoint = (UCHAR)(NTASI_AOP_AFK_EP_FIRST + slot);
            BOOLEAN sawAny = FALSE;
            NTSTATUS status;

            if (!state->Present || state->Shared.Virtual != NULL)
                continue;
            ntasi_aop_afk_endpoint_init(&state->Core, endpoint);

            status = AppleAopSend(Adapter, NTASI_RTKIT_EP_MGMT,
                                  AppleAopMgmt(NTASI_AOP_MGMT_START_EP,
                                               ((ULONGLONG)endpoint
                                                << NTASI_AOP_MGMT_START_EP_SHIFT) |
                                                   NTASI_AOP_MGMT_START_EP_FLAG));
            if (!NT_SUCCESS(status)) {
                AppleAopRecordAfkFailure(Adapter, slot, endpoint, (ULONG)status,
                                         NTASI_AOP_MGMT_START_EP,
                                         (ULONG)state->Core.state);
                continue;
            }
            status = AppleAopSend(Adapter, endpoint, ntasi_aop_afk_msg_init());
            if (!NT_SUCCESS(status)) {
                AppleAopRecordAfkFailure(Adapter, slot, endpoint, (ULONG)status,
                                         NTASI_AOP_AFK_OPC_INIT,
                                         (ULONG)state->Core.state);
                continue;
            }
            (VOID)AppleAopPumpMailboxOnce(Adapter, scratch, NTASI_AOP_EPIC_MSG_MAX,
                                          &sawAny);
        }

        deadline = KeQueryInterruptTime() + 25000000ull; /* 2500 ms */
        while (!Adapter->AudioServiceFound && KeQueryInterruptTime() < deadline) {
            BOOLEAN sawAny = FALSE;

            (VOID)AppleAopPumpMailboxOnce(Adapter, scratch, NTASI_AOP_EPIC_MSG_MAX,
                                          &sawAny);
            if (!sawAny) {
                for (slot = 0; slot < NTASI_AOP_AFK_EP_COUNT; slot++) {
                    if (Adapter->Endpoints[slot].Running) {
                        AppleAopDrainAfkRx(Adapter, slot, scratch,
                                           NTASI_AOP_EPIC_MSG_MAX);
                    }
                }
                if (!Adapter->AudioServiceFound && KeQueryInterruptTime() < deadline)
                    AppleAopPollYield(&polls, 200u);
            } else {
                polls = 0;
            }
        }

        ExFreePoolWithTag(scratch, NTASI_AOP_POOL_TAG);
        return STATUS_SUCCESS;
    }

    for (slot = 0; slot < NTASI_AOP_AFK_EP_COUNT; slot++) {
        PNTASI_AOP_AFK_ENDPOINT_STATE state = &Adapter->Endpoints[slot];
        UCHAR endpoint = (UCHAR)(NTASI_AOP_AFK_EP_FIRST + slot);
        BOOLEAN sawAny = FALSE;
        NTSTATUS status;

        if (!state->Present || state->Shared.Virtual != NULL)
            continue;
        ntasi_aop_afk_endpoint_init(&state->Core, endpoint);

        status = AppleAopSend(Adapter, NTASI_RTKIT_EP_MGMT,
                              AppleAopMgmt(NTASI_AOP_MGMT_START_EP,
                                           ((ULONGLONG)endpoint
                                            << NTASI_AOP_MGMT_START_EP_SHIFT) |
                                               NTASI_AOP_MGMT_START_EP_FLAG));
        if (!NT_SUCCESS(status)) {
            AppleAopRecordAfkFailure(Adapter, slot, endpoint, (ULONG)status,
                                     NTASI_AOP_MGMT_START_EP,
                                     (ULONG)state->Core.state);
            continue;
        }
        status = AppleAopSend(Adapter, endpoint, ntasi_aop_afk_msg_init());
        if (!NT_SUCCESS(status)) {
            AppleAopRecordAfkFailure(Adapter, slot, endpoint, (ULONG)status,
                                     NTASI_AOP_AFK_OPC_INIT,
                                     (ULONG)state->Core.state);
            continue;
        }
        (VOID)AppleAopPumpMailboxOnce(Adapter, scratch, NTASI_AOP_EPIC_MSG_MAX,
                                      &sawAny);
    }

    deadline = KeQueryInterruptTime() + 40000000ull; /* 4000 ms */
    while (!Adapter->AudioServiceFound && KeQueryInterruptTime() < deadline) {
        BOOLEAN sawAny = FALSE;

        (VOID)AppleAopPumpMailboxOnce(Adapter, scratch, NTASI_AOP_EPIC_MSG_MAX,
                                      &sawAny);
        if (!sawAny) {
            for (slot = 0; slot < NTASI_AOP_AFK_EP_COUNT; slot++) {
                if (Adapter->Endpoints[slot].Running) {
                    AppleAopDrainAfkRx(Adapter, slot, scratch,
                                       NTASI_AOP_EPIC_MSG_MAX);
                }
            }
            if (!Adapter->AudioServiceFound && KeQueryInterruptTime() < deadline)
                AppleAopPollYield(&polls, 200u);
        } else {
            polls = 0;
        }
    }

    ExFreePoolWithTag(scratch, NTASI_AOP_POOL_TAG);
    return STATUS_SUCCESS;
}

static VOID AppleAopAfkStopEndpoint(PNTASI_AOP_ADAPTER Adapter,
                                    PNTASI_AOP_AFK_ENDPOINT_STATE State)
{
    NTASI_AOP_INBOUND inbound;
    ULONG poll;

    State->Present = FALSE;
    State->Running = FALSE;
    if (State->Shared.Virtual == NULL)
        return;
    if (!NT_SUCCESS(AppleAopSend(Adapter, State->Core.index,
                                 ntasi_aop_afk_msg_shutdown())))
        return;

    for (poll = 0; poll < NTASI_AOP_CALL_POLL_LIMIT; poll++) {
        NTSTATUS status = AppleAopReceive(Adapter, 1u, &inbound);

        if (status == STATUS_IO_TIMEOUT)
            continue;
        if (!NT_SUCCESS(status))
            return;
        if (inbound.Message.endpoint == State->Core.index &&
            ntasi_aop_afk_msg_opcode(inbound.Message.payload) ==
                NTASI_AOP_AFK_OPC_SHUTDOWN_ACK) {
            AppleAopFreeShared(&State->Shared);
            return;
        }
    }
    /* Retain the pages while firmware may still DMA to them. */
}

/* -------------------------------------------------------- EPIC traffic --- */

/*
 * Read one queue entry out of an endpoint's RX ring.  Returns
 * STATUS_NO_MORE_ENTRIES when the ring is empty.  Every offset comes from the
 * host-tested core; nothing here computes a ring pointer by hand.
 */
static NTSTATUS AppleAopEpicReadEntry(PNTASI_AOP_AFK_ENDPOINT_STATE State,
                                      PUCHAR Buffer, ULONG BufferLength,
                                      PULONG OutLength, PULONG OutChannel,
                                      PULONG OutType)
{
    const struct ntasi_aop_afk_ring *ring = &State->Core.rx;
    ULONG rptr;
    ULONG wptr;
    PUCHAR data;
    uint32_t size = 0;
    uint32_t channel = 0;
    uint32_t type = 0;
    ULONG entryOffset;
    uint32_t nextRptr = 0;

    if (State->Shared.Virtual == NULL || ring->buf_size == 0)
        return STATUS_DEVICE_NOT_READY;

    rptr = AppleAopRingLoad32(State, ntasi_aop_afk_ring_rptr_offset(ring));
    wptr = AppleAopRingLoad32(State, ntasi_aop_afk_ring_wptr_offset(ring));
    if (rptr == wptr)
        return STATUS_NO_MORE_ENTRIES;
    if (rptr >= ring->buf_size)
        return STATUS_DEVICE_DATA_ERROR;

    data = AppleAopRingBase(State, ring) +
           (ntasi_aop_afk_ring_data_offset(ring) - ring->offset);

    entryOffset = rptr;
    if (ntasi_aop_afk_qe_parse(data + entryOffset, NTASI_AOP_QE_SIZE, &size, &channel,
                               &type) != NTASI_AOP_OK)
        return STATUS_DEVICE_DATA_ERROR;

    /*
     * The producer restarts an entry at offset 0 when it will not fit; the core
     * decides, and the header must then be read again from the top.
     */
    if (ntasi_aop_afk_rx_rewinds(ring, rptr, size)) {
        entryOffset = 0;
        if (ntasi_aop_afk_qe_parse(data, NTASI_AOP_QE_SIZE, &size, &channel, &type) !=
            NTASI_AOP_OK)
            return STATUS_DEVICE_DATA_ERROR;
    }

    if (size > BufferLength)
        return STATUS_BUFFER_TOO_SMALL;
    if (entryOffset + NTASI_AOP_QE_SIZE + size > ring->buf_size)
        return STATUS_DEVICE_DATA_ERROR;

    RtlCopyMemory(Buffer, data + entryOffset + NTASI_AOP_QE_SIZE, size);

    if (ntasi_aop_afk_rx_advance(ring, entryOffset, size, &nextRptr) != NTASI_AOP_OK)
        return STATUS_DEVICE_DATA_ERROR;
    KeMemoryBarrier();
    AppleAopRingStore32(State, ntasi_aop_afk_ring_rptr_offset(ring), nextRptr);

    *OutLength = size;
    *OutChannel = channel;
    *OutType = type;
    return STATUS_SUCCESS;
}

static NTSTATUS AppleAopEpicWriteEntry(PNTASI_AOP_ADAPTER Adapter,
                                       PNTASI_AOP_AFK_ENDPOINT_STATE State,
                                       ULONG Channel, ULONG Type, const UCHAR *Payload,
                                       ULONG PayloadLength)
{
    const struct ntasi_aop_afk_ring *ring = &State->Core.tx;
    struct ntasi_aop_afk_tx_plan plan;
    ULONG rptr;
    ULONG wptr;
    PUCHAR data;
    UCHAR header[NTASI_AOP_QE_SIZE];

    if (State->Shared.Virtual == NULL || ring->buf_size == 0)
        return STATUS_DEVICE_NOT_READY;

    rptr = AppleAopRingLoad32(State, ntasi_aop_afk_ring_rptr_offset(ring));
    wptr = AppleAopRingLoad32(State, ntasi_aop_afk_ring_wptr_offset(ring));

    if (ntasi_aop_afk_tx_plan(ring, rptr, wptr, PayloadLength, &plan) != NTASI_AOP_OK)
        return STATUS_DEVICE_BUSY;
    if (plan.rewound && wptr + NTASI_AOP_QE_SIZE > ring->buf_size)
        return STATUS_INTERNAL_ERROR;
    if (ntasi_aop_afk_qe_pack(Channel, Type, PayloadLength, header, sizeof(header)) !=
        NTASI_AOP_OK)
        return STATUS_INTERNAL_ERROR;

    data = AppleAopRingBase(State, ring) +
           (ntasi_aop_afk_ring_data_offset(ring) - ring->offset);

    if (plan.rewound)
        RtlCopyMemory(data + wptr, header, sizeof(header));
    RtlCopyMemory(data + plan.entry_offset, header, sizeof(header));
    RtlCopyMemory(data + plan.payload_offset, Payload, PayloadLength);
    KeMemoryBarrier();
    AppleAopRingStore32(State, ntasi_aop_afk_ring_wptr_offset(ring), plan.next_wptr);
    KeMemoryBarrier();

    return AppleAopSend(Adapter, State->Core.index,
                        ntasi_aop_afk_msg_send(plan.next_wptr));
}

/*
 * Issue one EPIC wrapped call and wait for its reply.  `Payload` already
 * carries the AudioAttachDevice / AudioSetDeviceProp prologue built by
 * AppleAopAudioCore; this only wraps it in an EPIC notify header and matches
 * the reply by tag.
 */
static NTSTATUS AppleAopEpicCall(PNTASI_AOP_ADAPTER Adapter, const UCHAR *Payload,
                                 ULONG PayloadLength, PULONG OutRetcode)
{
    PNTASI_AOP_AFK_ENDPOINT_STATE state;
    ULONG slot;
    UCHAR *message = NULL;
    UCHAR *reply = NULL;
    ULONG messageLength;
    uint16_t tag = 0;
    NTSTATUS status;
    ULONGLONG deadline;
    ULONG polls = 0;

    if (!Adapter->AudioServiceFound)
        return STATUS_DEVICE_NOT_READY;
    slot = (ULONG)Adapter->AudioEndpoint - NTASI_AOP_AFK_EP_FIRST;
    if (slot >= NTASI_AOP_AFK_EP_COUNT)
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    state = &Adapter->Endpoints[slot];

    if (ntasi_aop_call_alloc(&Adapter->Calls, NTASI_AOP_EPIC_SUBTYPE_WRAPPED_CALL,
                             &tag) != NTASI_AOP_OK)
        return STATUS_INSUFFICIENT_RESOURCES;

    messageLength = NTASI_AOP_EPIC_HEADER_SIZE + PayloadLength;
    message = (UCHAR *)ExAllocatePool2(POOL_FLAG_NON_PAGED, messageLength,
                                       NTASI_AOP_POOL_TAG);
    reply = (UCHAR *)ExAllocatePool2(POOL_FLAG_NON_PAGED, NTASI_AOP_EPIC_MSG_MAX,
                                     NTASI_AOP_POOL_TAG);
    if (message == NULL || reply == NULL) {
        status = STATUS_INSUFFICIENT_RESOURCES;
        goto done;
    }

    if (ntasi_aop_epic_build_notify(state->Core.seq++, NTASI_AOP_EPIC_SUBTYPE_WRAPPED_CALL,
                                    tag, PayloadLength, message,
                                    NTASI_AOP_EPIC_HEADER_SIZE) != NTASI_AOP_OK) {
        status = STATUS_INTERNAL_ERROR;
        goto done;
    }
    if (Adapter->AudioEpicSubVersion >= 4u) {
        message[NTASI_AOP_EPIC_OFF_SUB_VERSION] = 4u;
        message[0x18u] = 0u;
        message[0x19u] = 0u;
        message[0x20u] = (UCHAR)(tag & 0xffu);
        message[0x21u] = (UCHAR)((tag >> 8) & 0xffu);
    }
    RtlCopyMemory(message + NTASI_AOP_EPIC_HEADER_SIZE, Payload, PayloadLength);

    status = AppleAopEpicWriteEntry(Adapter, state, Adapter->AudioChannel,
                                    NTASI_AOP_EPIC_TYPE_NOTIFY, message, messageLength);
    if (!NT_SUCCESS(status))
        goto done;

    deadline = KeQueryInterruptTime() + 5000000ull; /* 500 ms */
    while (KeQueryInterruptTime() < deadline) {
        struct ntasi_aop_epic_header header;
        struct ntasi_aop_reply parsed;
        ULONG length = 0;
        ULONG channel = 0;
        ULONG type = 0;

        status = AppleAopEpicReadEntry(state, reply, NTASI_AOP_EPIC_MSG_MAX, &length,
                                       &channel, &type);
        if (status == STATUS_NO_MORE_ENTRIES) {
            BOOLEAN sawAny = FALSE;
            NTSTATUS pumpStatus = AppleAopPumpMailboxOnce(Adapter, NULL, 0, &sawAny);

            if (!NT_SUCCESS(pumpStatus)) {
                status = pumpStatus;
                goto done;
            }
            if (!sawAny && KeQueryInterruptTime() < deadline) {
                AppleAopPollYield(&polls, 200u);
            } else {
                polls = 0;
            }
            status = STATUS_IO_TIMEOUT;
            continue;
        }
        if (!NT_SUCCESS(status))
            goto done;
        if (ntasi_aop_epic_header_decode(reply, length, &header) != NTASI_AOP_OK)
            continue;
        if (header.sub_version >= 4u && length >= 0x22u) {
            header.tag = (uint16_t)reply[0x20u] |
                         ((uint16_t)reply[0x21u] << 8);
        }
        if (header.category == NTASI_AOP_EPIC_CATEGORY_REPLY) {
            Adapter->AfkDebug[13] = header.sub_version;
            Adapter->AfkDebug[14] = header.tag;
            Adapter->AfkDebug[15] = header.subtype;
        }
        if (header.category != NTASI_AOP_EPIC_CATEGORY_REPLY || header.tag != tag)
            continue;
        if (ntasi_aop_reply_parse(&header, reply + NTASI_AOP_EPIC_HEADER_SIZE,
                                  length - NTASI_AOP_EPIC_HEADER_SIZE,
                                  &parsed) != NTASI_AOP_OK) {
            status = STATUS_DEVICE_DATA_ERROR;
            goto done;
        }
        (VOID)ntasi_aop_call_complete(&Adapter->Calls, tag, parsed.retcode);
        if (OutRetcode != NULL)
            *OutRetcode = parsed.retcode;
        Adapter->Telemetry.AudioLastRetcode = parsed.retcode;
        Adapter->Telemetry.AudioLastRetcodeValid = 1;
        Adapter->Telemetry.Sampled |= NTASI_AOP_SAMPLED_AUDIO_RETCODE;
        status = (parsed.retcode == 0) ? STATUS_SUCCESS : STATUS_DEVICE_DATA_ERROR;
        goto done;
    }
    status = STATUS_IO_TIMEOUT;

done:
    (VOID)ntasi_aop_call_release(&Adapter->Calls, tag);
    if (message != NULL)
        ExFreePoolWithTag(message, NTASI_AOP_POOL_TAG);
    if (reply != NULL)
        ExFreePoolWithTag(reply, NTASI_AOP_POOL_TAG);
    return status;
}

/*
 * Look for the "aop-audio" service announcement on every running AFK endpoint.
 * The endpoint number is a firmware property, not an architectural constant, so
 * the driver matches on the announced NAME.  aop.rs does the same.
 */
static NTSTATUS AppleAopFindAudioService(PNTASI_AOP_ADAPTER Adapter)
{
    UCHAR *buffer;
    ULONG slot;
    ULONGLONG deadline;
    ULONG polls = 0;
    NTSTATUS status = STATUS_NOT_FOUND;

    if (Adapter->AudioServiceFound)
        return STATUS_SUCCESS;

    buffer = (UCHAR *)ExAllocatePool2(POOL_FLAG_NON_PAGED,
                                      NTASI_AOP_EPIC_MSG_MAX,
                                      NTASI_AOP_POOL_TAG);
    if (buffer == NULL)
        return STATUS_INSUFFICIENT_RESOURCES;

    deadline = KeQueryInterruptTime() + 5000000ull; /* 500 ms */
    while (!Adapter->AudioServiceFound && KeQueryInterruptTime() < deadline) {
        BOOLEAN sawAnything = FALSE;

        for (slot = 0; slot < NTASI_AOP_AFK_EP_COUNT; slot++) {
            PNTASI_AOP_AFK_ENDPOINT_STATE state = &Adapter->Endpoints[slot];
            ULONG length = 0;
            ULONG channel = 0;
            ULONG type = 0;
            NTSTATUS read;

            if (!state->Running)
                continue;
            read = AppleAopEpicReadEntry(state, buffer, NTASI_AOP_EPIC_MSG_MAX,
                                         &length, &channel, &type);
            if (read == STATUS_NO_MORE_ENTRIES)
                continue;
            if (!NT_SUCCESS(read))
                continue;
            sawAnything = TRUE;

            AppleAopHandleBrokerEpicMessage(Adapter, state->Core.index, channel, buffer, length);
            if (Adapter->AudioServiceFound) {
                status = STATUS_SUCCESS;
                break;
            }
        }
        if (!sawAnything) {
            BOOLEAN pumpSawAny = FALSE;
            NTSTATUS pumpStatus = AppleAopPumpMailboxOnce(Adapter, buffer,
                                                          NTASI_AOP_EPIC_MSG_MAX,
                                                          &pumpSawAny);

            if (!NT_SUCCESS(pumpStatus)) {
                status = pumpStatus;
                break;
            }
            if (Adapter->AudioServiceFound) {
                status = STATUS_SUCCESS;
                break;
            }
            if (!pumpSawAny && KeQueryInterruptTime() < deadline) {
                AppleAopPollYield(&polls, 200u);
            } else {
                polls = 0;
            }
        } else {
            polls = 0;
        }
    }

    ExFreePoolWithTag(buffer, NTASI_AOP_POOL_TAG);
    return status;
}

/* -------------------------------------------------- PDM configuration ---- */

/* The PDM message dominates every other EPIC payload this driver builds. */
C_ASSERT(NTASI_AOP_PDM_MESSAGE_LEN >= NTASI_AOP_DECIMATOR_MESSAGE_LEN);
C_ASSERT(NTASI_AOP_PDM_MESSAGE_LEN >= NTASI_AOP_ATTACH_DEVICE_BUF_LEN);
C_ASSERT(NTASI_AOP_PDM_MESSAGE_LEN >= NTASI_AOP_LPAI_MESSAGE_LEN);
C_ASSERT(NTASI_AOP_PDM_MESSAGE_LEN >= NTASI_AOP_POWER_MESSAGE_LEN);


/*
 * Try to read the PDM parameter set out of the ACPI APDM buffer method.
 *
 * AOPA.asl does not emit APDM today -- filling it in means transcribing the
 * dc-2400000 `coefficients` property out of a private ADT capture -- so on
 * every machine this driver has ever seen, this function returns FALSE and the
 * caller uses the compiled-in J414s table.
 *
 * It is implemented anyway, and not as a gesture: the moment a generator for
 * APDM exists, a machine whose coefficients differ from J414s picks them up
 * without a driver rebuild.  The alternative -- leaving the read unwritten and
 * the fallback silent -- is a driver that would configure the wrong front end
 * on the first machine that is not this one.
 *
 * Every failure means "no blob", which the caller reads as "use the fallback":
 * a missing method, an ACPI implementation that does not answer, a reply that
 * is not a single Buffer argument, or a blob the host-tested parser rejects.
 * There is no path here that half-applies a blob.
 */
static BOOLEAN AppleAopReadAcpiPdmBlob(PNTASI_AOP_ADAPTER Adapter,
                                       struct ntasi_aop_pdm_params *Params)
{
    union {
        ULONG64 Alignment;
        UCHAR Bytes[sizeof(ACPI_EVAL_OUTPUT_BUFFER) + NTASI_AOP_APDM_MAX_LEN];
    } reply;
    ACPI_EVAL_INPUT_BUFFER input;
    WDF_MEMORY_DESCRIPTOR inputDescriptor;
    WDF_MEMORY_DESCRIPTOR outputDescriptor;
    WDF_REQUEST_SEND_OPTIONS options;
    const ACPI_EVAL_OUTPUT_BUFFER *output;
    const ACPI_METHOD_ARGUMENT *argument;
    ULONG_PTR returned = 0;
    ULONG headerBytes;
    NTSTATUS status;

    if (Adapter->Device == NULL)
        return FALSE;

    RtlZeroMemory(&reply, sizeof(reply));
    RtlZeroMemory(&input, sizeof(input));
    input.Signature = ACPI_EVAL_INPUT_BUFFER_SIGNATURE;
    RtlCopyMemory(input.MethodName, "APDM", sizeof(input.MethodName));

    WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&inputDescriptor, &input, (ULONG)sizeof(input));
    WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&outputDescriptor, reply.Bytes,
                                      (ULONG)sizeof(reply.Bytes));
    WDF_REQUEST_SEND_OPTIONS_INIT(&options, WDF_REQUEST_SEND_OPTION_TIMEOUT);
    WDF_REQUEST_SEND_OPTIONS_SET_TIMEOUT(
        &options, WDF_REL_TIMEOUT_IN_SEC(NTASI_AOP_ACPI_EVAL_TIMEOUT_SECONDS));

    /* Internal, not public: IOCTL_ACPI_EVAL_METHOD is an internal device
     * control, and the local I/O target is the ACPI-enumerated PDO below this
     * device -- nothing has to be opened or looked up by name. */
    status = WdfIoTargetSendInternalIoctlSynchronously(
        WdfDeviceGetIoTarget(Adapter->Device), NULL, IOCTL_ACPI_EVAL_METHOD,
        &inputDescriptor, &outputDescriptor, &options, &returned);
    if (!NT_SUCCESS(status))
        return FALSE;

    headerBytes = (ULONG)FIELD_OFFSET(ACPI_EVAL_OUTPUT_BUFFER, Argument);
    if (returned < headerBytes)
        return FALSE;

    output = (const ACPI_EVAL_OUTPUT_BUFFER *)reply.Bytes;
    if (output->Signature != ACPI_EVAL_OUTPUT_BUFFER_SIGNATURE)
        return FALSE;
    if (output->Count != 1u)
        return FALSE;
    if (output->Length > returned || output->Length > sizeof(reply.Bytes))
        return FALSE;
    if (output->Length < headerBytes + FIELD_OFFSET(ACPI_METHOD_ARGUMENT, Data))
        return FALSE;

    argument = &output->Argument[0];
    if (argument->Type != ACPI_METHOD_ARGUMENT_BUFFER)
        return FALSE;
    /* The declared payload has to fit inside what acpi.sys actually returned;
     * this is the one length in the reply that firmware controls. */
    if ((ULONG)argument->DataLength >
        output->Length - headerBytes - FIELD_OFFSET(ACPI_METHOD_ARGUMENT, Data))
        return FALSE;

    if (ntasi_aop_apdm_parse(argument->Data, (size_t)argument->DataLength, Params) !=
        NTASI_AOP_OK)
        return FALSE;

    return TRUE;
}

/*
 * The PDM parameter set.  Preference order:
 *   1. the ACPI APDM buffer, which is the machine's own ADT data passed
 *      through by Mu;
 *   2. the compiled-in J414s values, which are correct for J414s only.
 * Either way the result is validated against filterLengths and the driver
 * refuses to configure the front end on a mismatch.  The "ADT says 100, Asahi
 * says 120" question is settled in AppleAopAudioCore.h: 120 is the wire array's
 * capacity and 100 is the tap count filterLengths implies.
 */
#define NTASI_AOP_ADT_MAX_MAPPERS 32u

#define NTASI_AOP_ADT_FLAG_CHIP_T6000    0x01u
#define NTASI_AOP_ADT_FLAG_PDM2_SEEN     0x02u
#define NTASI_AOP_ADT_FLAG_DC24_SEEN     0x04u
#define NTASI_AOP_ADT_FLAG_HFDC24_SEEN   0x08u
#define NTASI_AOP_ADT_FLAG_IOMMU_PARENT  0x10u
#define NTASI_AOP_ADT_FLAG_SID_RESOLVED  0x20u
#define NTASI_AOP_ADT_FLAG_PDM_APPLIED   0x40u
#define NTASI_AOP_ADT_FLAG_PDM_INVALID   0x80u

typedef struct _NTASI_AOP_ADT_MAPPER {
    const char *NodePtr;
    ULONG Phandle;
    ULONG Sid;
    BOOLEAN HasPhandle;
    BOOLEAN HasSid;
} NTASI_AOP_ADT_MAPPER;

typedef struct _NTASI_AOP_ADT_WALK_CTX {
    struct ntasi_aop_pdm_params Pdm;
    ULONG Flags;
    ULONG AdmacIommuParent;
    ULONG MapperCount;
    NTASI_AOP_ADT_MAPPER Mappers[NTASI_AOP_ADT_MAX_MAPPERS];
} NTASI_AOP_ADT_WALK_CTX;

static int AppleAopT6000AdtCallback(
    const char *const *Path,
    const uint32_t *PathLen,
    uint32_t Depth,
    const char *PropName,
    const uint8_t *PropVal,
    uint32_t PropSize,
    uint32_t PropRawSize,
    void *UserCtx)
{
    NTASI_AOP_ADT_WALK_CTX *ctx = (NTASI_AOP_ADT_WALK_CTX *)UserCtx;
    const char *nodeName = Path[Depth];
    uint32_t nodeLen = PathLen[Depth];

    (void)PropRawSize;

    if (Depth >= 2u &&
        AppleAdtStrEq(Path[Depth - 1u], PathLen[Depth - 1u], "aop-audio")) {
        if (AppleAdtStrEq(nodeName, nodeLen, "audio-pdm2")) {
            ctx->Flags |= NTASI_AOP_ADT_FLAG_PDM2_SEEN;
            if (PropSize >= 4u) {
                ULONG v = AppleAdtRd32(PropVal);
                if (AppleAdtStrEq(PropName, 32u, "bytesPerSample"))
                    ctx->Pdm.bytes_per_sample = v;
                else if (AppleAdtStrEq(PropName, 32u, "clockSource"))
                    ctx->Pdm.clock_source = v;
                else if (AppleAdtStrEq(PropName, 32u, "pdmFrequency"))
                    ctx->Pdm.pdm_frequency = v;
                else if (AppleAdtStrEq(PropName, 32u, "pdmcFrequency"))
                    ctx->Pdm.pdmc_frequency = v;
                else if (AppleAdtStrEq(PropName, 32u, "slowClockSpeed"))
                    ctx->Pdm.slow_clock_speed = v;
                else if (AppleAdtStrEq(PropName, 32u, "fastClockSpeed"))
                    ctx->Pdm.fast_clock_speed = v;
                else if (AppleAdtStrEq(PropName, 32u, "channelPolaritySelect"))
                    ctx->Pdm.channel_polarity_select = v;
                else if (AppleAdtStrEq(PropName, 32u, "channelPhaseSelect"))
                    ctx->Pdm.channel_phase_select = v;
                else if (AppleAdtStrEq(PropName, 32u, "channelCount"))
                    ctx->Pdm.channel_count = (uint8_t)v;
                else if (AppleAdtStrEq(PropName, 32u, "micTurnOnTimeMs"))
                    ctx->Pdm.mic_turn_on_time_ms = (uint16_t)v;
                else if (AppleAdtStrEq(PropName, 32u, "micSettleTimeMs"))
                    ctx->Pdm.mic_settle_time_ms = (uint16_t)v;
            }
        } else if (AppleAdtStrEq(nodeName, nodeLen, "dc-2400000")) {
            ctx->Flags |= NTASI_AOP_ADT_FLAG_DC24_SEEN;
            if (AppleAdtStrEq(PropName, 32u, "latency") && PropSize >= 4u) {
                ctx->Pdm.latency = AppleAdtRd32(PropVal);
            } else if (AppleAdtStrEq(PropName, 32u, "filterLengths") && PropSize >= 4u) {
                ctx->Pdm.filter_lengths = AppleAdtRd32(PropVal);
            } else if (AppleAdtStrEq(PropName, 32u, "ratios") && PropSize >= 3u) {
                ctx->Pdm.ratio1 = PropVal[0];
                ctx->Pdm.ratio2 = PropVal[1];
                ctx->Pdm.ratio3 = PropVal[2];
            } else if (AppleAdtStrEq(PropName, 32u, "coefficients") &&
                       PropSize > 0u && PropSize <= NTASI_AOP_PDM_COEFF_BYTES &&
                       (PropSize % 4u) == 0u) {
                RtlZeroMemory(ctx->Pdm.coefficients, sizeof(ctx->Pdm.coefficients));
                RtlCopyMemory(ctx->Pdm.coefficients, PropVal, PropSize);
                ctx->Pdm.coefficient_count = PropSize / 4u;
            }
        } else if (AppleAdtStrEq(nodeName, nodeLen, "hfdc-2400000")) {
            ctx->Flags |= NTASI_AOP_ADT_FLAG_HFDC24_SEEN;
        }
    } else if (Depth >= 2u &&
               AppleAdtStrEq(Path[Depth - 1u], PathLen[Depth - 1u], "arm-io") &&
               AppleAdtStrEq(nodeName, nodeLen, "admac-aop-audio")) {
        if (AppleAdtStrEq(PropName, 32u, "iommu-parent") && PropSize >= 4u) {
            ctx->AdmacIommuParent = AppleAdtRd32(PropVal);
            ctx->Flags |= NTASI_AOP_ADT_FLAG_IOMMU_PARENT;
        }
    } else if (Depth >= 2u &&
               AppleAdtStrEq(Path[Depth - 1u], PathLen[Depth - 1u], "dart-aop")) {
        NTASI_AOP_ADT_MAPPER *entry = NULL;

        if (ctx->MapperCount > 0u &&
            ctx->Mappers[ctx->MapperCount - 1u].NodePtr == nodeName) {
            entry = &ctx->Mappers[ctx->MapperCount - 1u];
        } else if (ctx->MapperCount < NTASI_AOP_ADT_MAX_MAPPERS) {
            entry = &ctx->Mappers[ctx->MapperCount++];
            entry->NodePtr = nodeName;
        }
        if (entry != NULL && PropSize >= 4u) {
            if (AppleAdtStrEq(PropName, 32u, "AAPL,phandle")) {
                entry->Phandle = AppleAdtRd32(PropVal);
                entry->HasPhandle = TRUE;
            } else if (AppleAdtStrEq(PropName, 32u, "reg")) {
                entry->Sid = AppleAdtRd32(PropVal);
                entry->HasSid = TRUE;
            }
        }
    }
    return 1;
}

static ULONG AppleAopT6000AdmacSid(const NTASI_AOP_ADAPTER *Adapter);

static BOOLEAN AppleAopReadT6000AdtParams(PNTASI_AOP_ADAPTER Adapter,
                                           struct ntasi_aop_pdm_params *OutParams)
{
    PHYSICAL_ADDRESS pa;
    PVOID probeMap;
    PVOID fullMap;
    uint32_t chipId;
    uint32_t fullSize;
    NTASI_AOP_ADT_WALK_CTX *ctx = NULL;
    BOOLEAN applied = FALSE;
    ULONG i;
#if defined(_M_ARM64)
    uint64_t mmfr0 = (uint64_t)_ReadStatusReg(ARM64_SYSREG(3, 0, 0, 7, 0));
    uint64_t adtPa = AppleAdtAuraEl2PaFromMmfr0(mmfr0);
#else
    uint64_t adtPa = APPLE_ADT_AURA_EL2_PA;
#endif

    Adapter->T6000AdtChipId = 0u;
    Adapter->T6000AdtFlags = 0u;

    pa.QuadPart = (LONGLONG)adtPa;
    probeMap = MmMapIoSpaceEx(pa, APPLE_ADT_PROBE_BYTES, PAGE_READONLY);
    if (probeMap == NULL)
        return FALSE;

    chipId = AppleAdtDetectChipId((const uint8_t *)probeMap, APPLE_ADT_PROBE_BYTES);
    MmUnmapIoSpace(probeMap, APPLE_ADT_PROBE_BYTES);
    if (chipId == 0u)
        return FALSE;

    Adapter->T6000AdtChipId = chipId;
    fullSize = AppleAdtMapBytesForChip(chipId);
    fullMap = MmMapIoSpaceEx(pa, fullSize, PAGE_READONLY);
    if (fullMap == NULL)
        return FALSE;

    ctx = (NTASI_AOP_ADT_WALK_CTX *)ExAllocatePool2(POOL_FLAG_NON_PAGED,
                                                    sizeof(*ctx),
                                                    NTASI_AOP_POOL_TAG);
    if (ctx == NULL) {
        MmUnmapIoSpace(fullMap, fullSize);
        return FALSE;
    }

    ntasi_aop_pdm_params_default(&ctx->Pdm);
    if (chipId == 0x6000u)
        ctx->Flags |= NTASI_AOP_ADT_FLAG_CHIP_T6000;

    (VOID)AppleAdtWalkProps((const uint8_t *)fullMap, fullSize,
                            AppleAopT6000AdtCallback, ctx);
    MmUnmapIoSpace(fullMap, fullSize);

    if ((ctx->Flags & NTASI_AOP_ADT_FLAG_IOMMU_PARENT) != 0u) {
        for (i = 0u; i < ctx->MapperCount; i++) {
            if (ctx->Mappers[i].HasPhandle && ctx->Mappers[i].HasSid &&
                ctx->Mappers[i].Phandle == ctx->AdmacIommuParent &&
                ctx->Mappers[i].Sid > 0u && ctx->Mappers[i].Sid < 16u) {
                Adapter->T6000AdmacSid = ctx->Mappers[i].Sid;
                ctx->Flags |= NTASI_AOP_ADT_FLAG_SID_RESOLVED;
                break;
            }
        }
    }

    if ((ctx->Flags & (NTASI_AOP_ADT_FLAG_PDM2_SEEN | NTASI_AOP_ADT_FLAG_DC24_SEEN)) ==
        (NTASI_AOP_ADT_FLAG_PDM2_SEEN | NTASI_AOP_ADT_FLAG_DC24_SEEN)) {
        uint32_t implied = ntasi_aop_pdm_tap_count(ctx->Pdm.filter_lengths);
        if (ntasi_aop_pdm_params_validate(&ctx->Pdm) == NTASI_AOP_OK &&
            implied == ctx->Pdm.coefficient_count) {
            *OutParams = ctx->Pdm;
            ctx->Flags |= NTASI_AOP_ADT_FLAG_PDM_APPLIED;
            applied = TRUE;
        } else {
            ctx->Flags |= NTASI_AOP_ADT_FLAG_PDM_INVALID;
        }
    } else if ((ctx->Flags & (NTASI_AOP_ADT_FLAG_PDM2_SEEN |
                              NTASI_AOP_ADT_FLAG_DC24_SEEN)) != 0u) {
        ctx->Flags |= NTASI_AOP_ADT_FLAG_PDM_INVALID;
    }

    Adapter->T6000AdtFlags = ctx->Flags;
    ExFreePoolWithTag(ctx, NTASI_AOP_POOL_TAG);
    return applied;
}

NTSTATUS AppleAopReadPdmParams(PNTASI_AOP_ADAPTER Adapter)
{
    uint32_t implied;

    Adapter->PdmFromAcpi = FALSE;
    Adapter->PdmFromAdt = FALSE;

    /*
     * ACPI first, live T6000 ADT second, compiled-in J414s table last.
     * All go through the same validation below.
     */
    if (AppleAopReadAcpiPdmBlob(Adapter, &Adapter->Pdm)) {
        Adapter->PdmFromAcpi = TRUE;
    } else if (Adapter->IsT6000 && AppleAopReadT6000AdtParams(Adapter, &Adapter->Pdm)) {
        Adapter->PdmFromAdt = TRUE;
    } else {
        ntasi_aop_pdm_params_default(&Adapter->Pdm);
    }

    implied = ntasi_aop_pdm_tap_count(Adapter->Pdm.filter_lengths);
    if (ntasi_aop_pdm_params_validate(&Adapter->Pdm) != NTASI_AOP_OK ||
        implied != Adapter->Pdm.coefficient_count) {
        Adapter->PdmValidated = FALSE;
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }

    Adapter->PdmValidated = TRUE;
    return STATUS_SUCCESS;
}

static NTSTATUS AppleAopConfigureAudio(PNTASI_AOP_ADAPTER Adapter,
                                       BOOLEAN LiveReattach)
{
    UCHAR buffer[NTASI_AOP_PDM_MESSAGE_LEN];
    size_t length = 0;
    NTSTATUS status;

    /*
     * The PDM message is the largest of the four; the others are built into
     * the same stack buffer.  These are compile-time checks, not runtime ones:
     * a shrunken message length must break the build, not the microphone.
     */

    /* AudioAttachDevice(pdm0), (hpai), (lpai) -- aop_audio.rs probe order. */
    {
        static const uint32_t devices[] = { NTASI_AOP_DEV_PDM0, NTASI_AOP_DEV_HPAI,
                                            NTASI_AOP_DEV_LPAI };
        ULONG index;

        for (index = 0; index < RTL_NUMBER_OF(devices); index++) {
            Adapter->AfkDebug[11] = 1u + index;
            if (ntasi_aop_build_attach_device(devices[index], buffer, sizeof(buffer),
                                              &length) != NTASI_AOP_OK) {
                Adapter->AfkDebug[12] = (ULONG)STATUS_INTERNAL_ERROR;
                return STATUS_INTERNAL_ERROR;
            }
            status = AppleAopEpicCall(Adapter, buffer, (ULONG)length, NULL);
            if (!NT_SUCCESS(status)) {
                if (LiveReattach && status == STATUS_DEVICE_DATA_ERROR) {
                    Adapter->AfkDebug[12] = Adapter->Telemetry.AudioLastRetcode;
                    continue;
                }
                Adapter->AfkDebug[12] = (ULONG)status;
                return status;
            }
        }
    }
    Adapter->AudioAttached = TRUE;
    Adapter->Telemetry.AudioAttached = 1;
    Adapter->Telemetry.Sampled |= NTASI_AOP_SAMPLED_AUDIO_ATTACH;

    Adapter->AfkDebug[11] = 4u;
    if (ntasi_aop_build_lpai_message(buffer, sizeof(buffer), &length) != NTASI_AOP_OK) {
        Adapter->AfkDebug[12] = (ULONG)STATUS_INTERNAL_ERROR;
        return STATUS_INTERNAL_ERROR;
    }
    status = AppleAopEpicCall(Adapter, buffer, (ULONG)length, NULL);
    if (!NT_SUCCESS(status)) {
        Adapter->AfkDebug[12] = (ULONG)status;
        return status;
    }

    if (!Adapter->PdmValidated)
        return STATUS_DEVICE_CONFIGURATION_ERROR;

    Adapter->AfkDebug[11] = 5u;
    if (ntasi_aop_build_pdm_message(&Adapter->Pdm, buffer, sizeof(buffer), &length) !=
        NTASI_AOP_OK) {
        Adapter->AfkDebug[12] = (ULONG)STATUS_INTERNAL_ERROR;
        return STATUS_INTERNAL_ERROR;
    }
    status = AppleAopEpicCall(Adapter, buffer, (ULONG)length, NULL);
    if (!NT_SUCCESS(status)) {
        Adapter->AfkDebug[12] = (ULONG)status;
        return status;
    }

    Adapter->AfkDebug[11] = 6u;
    if (ntasi_aop_build_decimator_message(&Adapter->Pdm, buffer, sizeof(buffer),
                                          &length) != NTASI_AOP_OK) {
        Adapter->AfkDebug[12] = (ULONG)STATUS_INTERNAL_ERROR;
        return STATUS_INTERNAL_ERROR;
    }
    status = AppleAopEpicCall(Adapter, buffer, (ULONG)length, NULL);
    if (!NT_SUCCESS(status)) {
        Adapter->AfkDebug[12] = (ULONG)status;
        return status;
    }

    Adapter->AudioConfigured = TRUE;
    Adapter->Telemetry.AudioConfigured = 1;
    Adapter->Telemetry.Sampled |= NTASI_AOP_SAMPLED_AUDIO_CONFIG;
    return STATUS_SUCCESS;
}

static NTSTATUS AppleAopSetPowerState(PNTASI_AOP_ADAPTER Adapter,
                                      enum ntasi_aop_pstate From,
                                      enum ntasi_aop_pstate To)
{
    static ULONG cookie = 1;
    UCHAR buffer[NTASI_AOP_POWER_MESSAGE_LEN];
    size_t length = 0;
    uint32_t target = 0;
    uint32_t unk1 = 0;

    if (ntasi_aop_pstate_transition(From, To, &target, &unk1) != NTASI_AOP_OK)
        return STATUS_INVALID_DEVICE_STATE;
    if (ntasi_aop_build_power_message(cookie++, target, unk1, buffer, sizeof(buffer),
                                      &length) != NTASI_AOP_OK)
        return STATUS_INTERNAL_ERROR;
    return AppleAopEpicCall(Adapter, buffer, (ULONG)length, NULL);
}

/* ------------------------------------------------------ aop_dart state --- */

/*
 * aop_dart is READ ONLY here.  The driver decides whether the capture ring can
 * be reached at all and, if not, says why.  It does NOT install page tables.
 *
 * Installing a translation into a DART whose domain was inherited from the
 * boot chain is exactly the operation this project has repeatedly found to be
 * silent when wrong, and the AppleDart driver's own client server is scoped to
 * the wireless SID-1 handoff, not to this DART.  So: bypass is usable, and
 * anything else is refused with a named reason that one boot can confirm.
 *
 * T6000 uses the T8020 register layout. See m1n1 src/dart.c and
 * Asahi Linux's apple-dart.c and t600x-die0.dtsi for the register and SID
 * assignments.
 */
#define NTASI_AOP_DART_T6000_STREAM_ENABLE   0x00fcu
#define NTASI_AOP_DART_T6000_BYPASS_SUPPORT  0x00000001u
#define NTASI_AOP_DART_T6000_TLBCMD          0x0020u
#define NTASI_AOP_DART_T6000_TLBBUSY         (1u << 2)
#define NTASI_AOP_DART_T6000_TLBFLUSH        (1u << 20)
#define NTASI_AOP_DART_T6000_TLBSEL          0x0034u
#define NTASI_AOP_DART_T6000_ERROR           0x0040u
#define NTASI_AOP_DART_T6000_LOCK            0x0060u
#define NTASI_AOP_DART_T6000_LOCKED          (1u << 15)
#define NTASI_AOP_DART_T6000_TCR_BASE        0x0100u
#define NTASI_AOP_DART_T6000_TTBR_BASE       0x0200u
#define NTASI_AOP_DART_T6000_TTBR_STRIDE     0x0010u
#define NTASI_AOP_DART_T6000_TTBR_COUNT      4u
#define NTASI_AOP_DART_T6000_TCR_TRANSLATE   (1u << 7)
#define NTASI_AOP_DART_T6000_TCR_BYPASS_DAPF (1u << 12)
#define NTASI_AOP_DART_T6000_TCR_TRANSLATE_BYPASS_DAPF \
    (NTASI_AOP_DART_T6000_TCR_TRANSLATE | NTASI_AOP_DART_T6000_TCR_BYPASS_DAPF)
#define NTASI_AOP_DART_T6000_TCR_BYPASS      ((1u << 8) | (1u << 12))
#define NTASI_AOP_DART_T6000_TTBR_VALID      (1u << 31)
#define NTASI_AOP_DART_T6000_TTBR_ADDR_MASK  0x7fffffffu
#define NTASI_AOP_DART_T6000_ADMAC_SID       7u
#define NTASI_AOP_DART_T6000_PTE_OFFSET_MASK 0x000000fffffffc00ull
#define NTASI_AOP_DART_T6000_PTE_L1_FLAGS    0x1ull
#define NTASI_AOP_DART_T6000_PTE_L2_FLAGS    ((0xfffull << 40) | 0x1ull)
#define NTASI_AOP_T6000_ADMAC_IOVA_BASE      0x40000000ull

static ULONG AppleAopT6000AdmacSid(const NTASI_AOP_ADAPTER *Adapter)
{
    return (Adapter->T6000AdmacSid > 0u && Adapter->T6000AdmacSid < 16u)
               ? Adapter->T6000AdmacSid
               : NTASI_AOP_DART_T6000_ADMAC_SID;
}

typedef struct _NTASI_AOP_DART_LAYOUT {
    ULONG TcrBase;
    ULONG TtbrBase;
    ULONG TtbrStride;
    ULONG AdmacSid;
    ULONG TranslateOrRemap;
    ULONG BypassDart;
} NTASI_AOP_DART_LAYOUT;

static const NTASI_AOP_DART_LAYOUT AppleAopDartT6000 = {
    0x0100u, 0x0200u, 0x0010u, 7u,
    (1u << 7) | (1u << 24), (1u << 8)
};

static const NTASI_AOP_DART_LAYOUT AppleAopDartT8110 = {
    NTASI_DART_T8110_TCR_BASE_OFFSET, NTASI_DART_T8110_TTBR_BASE_OFFSET,
    NTASI_DART_T8110_TTBR_STRIDE, NTASI_AOP_DART_STREAM_ADMAC,
    NTASI_DART_T8110_TCR_TRANSLATE_ENABLE | (1u << 7), (1u << 1)
};

static VOID AppleAopDartReadTcr(PNTASI_AOP_ADAPTER Adapter,
                               const NTASI_AOP_DART_LAYOUT *Layout)
{
    PVOID dart = Adapter->Mapped[NTASI_AOP_RES_DART];
    ULONG admacSid = Adapter->IsT6000 ? AppleAopT6000AdmacSid(Adapter)
                                      : Layout->AdmacSid;

    Adapter->Telemetry.DartTcrStreamAop =
        AppleAopRead32(dart, Layout->TcrBase + NTASI_AOP_DART_STREAM_AOP * 4u);
    Adapter->Telemetry.DartTcrStreamAdmac =
        AppleAopRead32(dart, Layout->TcrBase + admacSid * 4u);
    Adapter->Telemetry.Sampled |= NTASI_AOP_SAMPLED_DART_TCR;
}

static NTSTATUS AppleAopT6000DartFlushSid(PVOID Dart, ULONG Sid)
{
    ULONG waited;

    for (waited = 0u; waited < 1000u; waited++) {
        if ((AppleAopRead32(Dart, NTASI_AOP_DART_T6000_TLBCMD) &
             NTASI_AOP_DART_T6000_TLBBUSY) == 0u) {
            break;
        }
        KeStallExecutionProcessor(1);
    }
    if (waited == 1000u)
        return STATUS_IO_TIMEOUT;

    AppleAopWrite32(Dart, NTASI_AOP_DART_T6000_TLBSEL, 1u << Sid);
    AppleAopWrite32(Dart, NTASI_AOP_DART_T6000_TLBCMD, NTASI_AOP_DART_T6000_TLBFLUSH);
    for (waited = 0u; waited < 1000u; waited++) {
        if ((AppleAopRead32(Dart, NTASI_AOP_DART_T6000_TLBCMD) &
             NTASI_AOP_DART_T6000_TLBBUSY) == 0u) {
            return STATUS_SUCCESS;
        }
        KeStallExecutionProcessor(1);
    }
    return STATUS_IO_TIMEOUT;
}

static VOID AppleAopT6000AdmacDartUninstall(PNTASI_AOP_ADAPTER Adapter)
{
    if (Adapter->T6000AdmacDartInstalled &&
        Adapter->Mapped[NTASI_AOP_RES_DART] != NULL) {
        PVOID dart = Adapter->Mapped[NTASI_AOP_RES_DART];
        const ULONG sid = AppleAopT6000AdmacSid(Adapter);
        const ULONG mask = 1u << sid;
        const ULONG tcrOff = NTASI_AOP_DART_T6000_TCR_BASE + sid * 4u;
        const ULONG ttbr0Off = NTASI_AOP_DART_T6000_TTBR_BASE +
                               sid * NTASI_AOP_DART_T6000_TTBR_STRIDE;
        ULONG stren;
        ULONG j;

        stren = AppleAopRead32(dart, NTASI_AOP_DART_T6000_STREAM_ENABLE);
        AppleAopWrite32(dart, NTASI_AOP_DART_T6000_STREAM_ENABLE, stren & ~mask);
        AppleAopWrite32(dart, tcrOff, 0u);
        for (j = 0u; j < NTASI_AOP_DART_T6000_TTBR_COUNT; j++)
            AppleAopWrite32(dart, ttbr0Off + j * 4u, 0u);
        AppleAopWrite32(dart, tcrOff, NTASI_AOP_DART_T6000_TCR_BYPASS);
        KeMemoryBarrier();
        (VOID)AppleAopT6000DartFlushSid(dart, sid);
        stren = AppleAopRead32(dart, NTASI_AOP_DART_T6000_STREAM_ENABLE);
        AppleAopWrite32(dart, NTASI_AOP_DART_T6000_STREAM_ENABLE, stren | mask);
    }

    Adapter->T6000AdmacDartInstalled = FALSE;
    AppleAopFreeShared(&Adapter->DartTables);
}

static NTSTATUS AppleAopT6000AdmacDartInstall(PNTASI_AOP_ADAPTER Adapter)
{
    PVOID dart = Adapter->Mapped[NTASI_AOP_RES_DART];
    const ULONG sid = AppleAopT6000AdmacSid(Adapter);
    const ULONG mask = 1u << sid;
    const ULONG tcrOff = NTASI_AOP_DART_T6000_TCR_BASE + sid * 4u;
    const ULONG ttbr0Off = NTASI_AOP_DART_T6000_TTBR_BASE +
                           sid * NTASI_AOP_DART_T6000_TTBR_STRIDE;
    ULONG pages;
    ULONG p;
    ULONG j;
    ULONG err;
    ULONG stren;
    ULONG ttbr;
    ULONGLONG l1Pa;
    ULONGLONG l2Pa;
    ULONGLONG ringPa;
    ULONGLONG l2Field;
    PULONGLONG l1;
    PULONGLONG l2;
    NTSTATUS status;

    if (!Adapter->IsT6000 || dart == NULL || Adapter->Ring.Virtual == NULL ||
        Adapter->Plan.mapped_bytes == 0u ||
        (Adapter->Plan.mapped_bytes % NTASI_AOP_DART_PAGE_SIZE) != 0u)
        return STATUS_INVALID_PARAMETER;

    if ((AppleAopRead32(dart, NTASI_AOP_DART_T6000_LOCK) &
         NTASI_AOP_DART_T6000_LOCKED) != 0u)
        return STATUS_ACCESS_DENIED;

    pages = Adapter->Plan.mapped_bytes / NTASI_AOP_DART_PAGE_SIZE;
    if (pages == 0u || pages > 2048u)
        return STATUS_INVALID_PARAMETER;

    status = AppleAopAllocateSharedWithCache(2u * NTASI_AOP_DART_PAGE_SIZE,
                                             MmNonCached,
                                             &Adapter->DartTables);
    if (!NT_SUCCESS(status))
        return status;

    l1Pa = (ULONGLONG)Adapter->DartTables.Physical.QuadPart;
    l2Pa = l1Pa + NTASI_AOP_DART_PAGE_SIZE;
    ringPa = (ULONGLONG)Adapter->Ring.Physical.QuadPart;
    if (((l1Pa | l2Pa | ringPa) & (NTASI_AOP_DART_PAGE_SIZE - 1ull)) != 0ull) {
        AppleAopFreeShared(&Adapter->DartTables);
        return STATUS_INVALID_ADDRESS;
    }

    if (((l1Pa >> 12) & ~(ULONGLONG)NTASI_AOP_DART_T6000_TTBR_ADDR_MASK) != 0ull) {
        AppleAopFreeShared(&Adapter->DartTables);
        return STATUS_INVALID_ADDRESS;
    }
    ttbr = (ULONG)(l1Pa >> 12) | NTASI_AOP_DART_T6000_TTBR_VALID;

    l1 = (PULONGLONG)Adapter->DartTables.Virtual;
    l2 = (PULONGLONG)((PUCHAR)Adapter->DartTables.Virtual + NTASI_AOP_DART_PAGE_SIZE);

    l2Field = ((l2Pa >> 14) << 10) & NTASI_AOP_DART_T6000_PTE_OFFSET_MASK;
    if ((l2Field >> 10) != (l2Pa >> 14)) {
        AppleAopFreeShared(&Adapter->DartTables);
        return STATUS_INVALID_ADDRESS;
    }
    l1[(SIZE_T)(NTASI_AOP_T6000_ADMAC_IOVA_BASE >> 25)] =
        l2Field | NTASI_AOP_DART_T6000_PTE_L1_FLAGS;

    for (p = 0u; p < pages; p++) {
        ULONGLONG pa = ringPa + (ULONGLONG)p * NTASI_AOP_DART_PAGE_SIZE;
        ULONGLONG pField = ((pa >> 14) << 10) & NTASI_AOP_DART_T6000_PTE_OFFSET_MASK;

        if ((pField >> 10) != (pa >> 14)) {
            AppleAopFreeShared(&Adapter->DartTables);
            return STATUS_INVALID_ADDRESS;
        }
        l2[p] = pField | NTASI_AOP_DART_T6000_PTE_L2_FLAGS;
    }

    KeMemoryBarrier();

    /* Program ADMAC SID ONLY with BYPASS_DAPF; never touch SID 0 (AOP RTKit). */
    stren = AppleAopRead32(dart, NTASI_AOP_DART_T6000_STREAM_ENABLE);
    AppleAopWrite32(dart, NTASI_AOP_DART_T6000_STREAM_ENABLE, stren & ~mask);
    AppleAopWrite32(dart, tcrOff, 0u);
    err = AppleAopRead32(dart, NTASI_AOP_DART_T6000_ERROR);
    if (err != 0u)
        AppleAopWrite32(dart, NTASI_AOP_DART_T6000_ERROR, err);
    AppleAopWrite32(dart, ttbr0Off, ttbr);
    for (j = 1u; j < NTASI_AOP_DART_T6000_TTBR_COUNT; j++)
        AppleAopWrite32(dart, ttbr0Off + j * 4u, 0u);
    KeMemoryBarrier();
    AppleAopWrite32(dart, tcrOff, NTASI_AOP_DART_T6000_TCR_TRANSLATE_BYPASS_DAPF);
    Adapter->T6000AdmacDartInstalled = TRUE;

    status = AppleAopT6000DartFlushSid(dart, sid);
    if (!NT_SUCCESS(status)) {
        AppleAopT6000AdmacDartUninstall(Adapter);
        return status;
    }

    stren = AppleAopRead32(dart, NTASI_AOP_DART_T6000_STREAM_ENABLE);
    AppleAopWrite32(dart, NTASI_AOP_DART_T6000_STREAM_ENABLE, stren | mask);

    if (AppleAopRead32(dart, tcrOff) != NTASI_AOP_DART_T6000_TCR_TRANSLATE_BYPASS_DAPF ||
        AppleAopRead32(dart, ttbr0Off) != ttbr ||
        (AppleAopRead32(dart, NTASI_AOP_DART_T6000_STREAM_ENABLE) & mask) == 0u) {
        AppleAopT6000AdmacDartUninstall(Adapter);
        return STATUS_DEVICE_HARDWARE_ERROR;
    }

    Adapter->Ring.DeviceAddress = NTASI_AOP_T6000_ADMAC_IOVA_BASE;
    Adapter->Telemetry.DartTcrStreamAdmac = NTASI_AOP_DART_T6000_TCR_TRANSLATE_BYPASS_DAPF;
    Adapter->Telemetry.DartTtbrStreamAdmac = ttbr;
    return STATUS_SUCCESS;
}

NTSTATUS AppleAopDartInspect(PNTASI_AOP_ADAPTER Adapter)
{
    const NTASI_AOP_DART_LAYOUT *layout =
        Adapter->IsT6000 ? &AppleAopDartT6000 : &AppleAopDartT8110;
    ULONG admacSid = Adapter->IsT6000 ? AppleAopT6000AdmacSid(Adapter)
                                      : layout->AdmacSid;
    PVOID dart = Adapter->Mapped[NTASI_AOP_RES_DART];
    NTASI_AOP_DATAPATH_STATE state = NtasiAopDataPathBlockedNoDart;
    ULONG log2PageSize;
    ULONG enabledStreams = 0;
    ULONG requiredStreams = 0;
    BOOLEAN geometryValid;

    if (dart == NULL)
        goto done;

    Adapter->Telemetry.DartParams1 = AppleAopRead32(dart, NTASI_DART_T8110_PARAMS1_OFFSET);
    Adapter->Telemetry.DartParams2 = AppleAopRead32(dart, NTASI_DART_T8110_PARAMS2_OFFSET);
    Adapter->Telemetry.Sampled |= NTASI_AOP_SAMPLED_DART_PARAMS;
    log2PageSize =
        (Adapter->Telemetry.DartParams1 & NTASI_DART_T8110_PARAMS1_LOG2_PAGE_SIZE_MASK) >>
        NTASI_DART_T8110_PARAMS1_LOG2_PAGE_SIZE_SHIFT;
    if (Adapter->IsT6000) {
        geometryValid =
            (Adapter->Telemetry.DartParams2 & NTASI_AOP_DART_T6000_BYPASS_SUPPORT) != 0;
        enabledStreams = AppleAopRead32(dart, NTASI_AOP_DART_T6000_STREAM_ENABLE);
        requiredStreams = (1u << NTASI_AOP_DART_STREAM_AOP) | (1u << admacSid);
    } else {
        Adapter->Telemetry.DartParams3 = AppleAopRead32(dart, NTASI_DART_T8110_PARAMS3_OFFSET);
        Adapter->Telemetry.DartParams4 = AppleAopRead32(dart, NTASI_DART_T8110_PARAMS4_OFFSET);
        geometryValid =
            (Adapter->Telemetry.DartParams4 & NTASI_DART_T8110_PARAMS4_SID_COUNT_MASK) >=
            NTASI_AOP_DART_MIN_STREAMS;
    }

    AppleAopDartReadTcr(Adapter, layout);
    Adapter->Telemetry.DartTtbrStreamAop =
        AppleAopRead32(dart, layout->TtbrBase + NTASI_AOP_DART_STREAM_AOP * layout->TtbrStride);
    Adapter->Telemetry.DartTtbrStreamAdmac =
        AppleAopRead32(dart, layout->TtbrBase + admacSid * layout->TtbrStride);
    Adapter->Telemetry.Sampled |= NTASI_AOP_SAMPLED_DART_TTBR;

    if (!geometryValid || log2PageSize != NTASI_DART_T8110_PAGE_SHIFT) {
        state = NtasiAopDataPathBlockedParams;
    } else if (Adapter->IsT6000 && Adapter->T6000AdmacDartInstalled) {
        if ((Adapter->Telemetry.DartTcrStreamAop & layout->TranslateOrRemap) != 0u ||
            (Adapter->Telemetry.DartTcrStreamAop & layout->BypassDart) == 0u ||
            (Adapter->Telemetry.DartTcrStreamAdmac &
             NTASI_AOP_DART_T6000_TCR_TRANSLATE) == 0u ||
            (Adapter->Telemetry.DartTtbrStreamAdmac &
             NTASI_AOP_DART_T6000_TTBR_VALID) == 0u ||
            (enabledStreams & requiredStreams) != requiredStreams) {
            state = NtasiAopDataPathBlockedStreamOff;
        } else {
            state = NtasiAopDataPathBypass;
        }
    } else if (((Adapter->Telemetry.DartTcrStreamAop |
                 Adapter->Telemetry.DartTcrStreamAdmac) & layout->TranslateOrRemap) != 0) {
        state = NtasiAopDataPathBlockedTranslate;
    } else if (((Adapter->Telemetry.DartTcrStreamAop &
                 Adapter->Telemetry.DartTcrStreamAdmac) & layout->BypassDart) == 0 ||
               (enabledStreams & requiredStreams) != requiredStreams) {
        state = NtasiAopDataPathBlockedStreamOff;
    } else {
        state = NtasiAopDataPathBypass;
    }

done:
    Adapter->Telemetry.DataPathState = state;
    Adapter->Telemetry.Sampled |= NTASI_AOP_SAMPLED_DATAPATH;
    return state == NtasiAopDataPathBypass ? STATUS_SUCCESS : STATUS_DEVICE_NOT_READY;
}

/* ------------------------------------------------------------ bring-up --- */

NTSTATUS AppleAopBringUp(PNTASI_AOP_ADAPTER Adapter)
{
    NTSTATUS status;
    BOOLEAN liveReattach = FALSE;

    Adapter->Mailbox = (PUCHAR)Adapter->Mapped[NTASI_AOP_RES_ASC] + NTASI_AOP_MBOX_OFFSET;

    status = AppleAopProbeBoot(Adapter);
    if (!NT_SUCCESS(status))
        return status;

    /* The AOP has no power domain: there is no ps_aop to raise first. */

    if (ntasi_asc_init_variant(&Adapter->Asc, &AppleAopAscOps, &ntasi_asc_hw_v4, Adapter,
                               NTASI_AOP_MAILBOX_POLL_LIMIT) != NTASI_ASC_OK)
        return STATUS_INTERNAL_ERROR;
    Adapter->AscReady = TRUE;

    switch (Adapter->BootPlan.mode) {
    case NTASI_AOP_BOOT_COLD:
        status = AppleAopPatchBootargsAndStart(Adapter);
        if (!NT_SUCCESS(status))
            return status;
        break;
    case NTASI_AOP_BOOT_ATTACH:
        /* Write nothing.  The wake message below is the whole attach. */
        break;
    case NTASI_AOP_BOOT_REFUSE:
    default:
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }

    /*
     * Drain whatever the previous owner left in the IOP mailbox before HELLO.
     * A dirty mailbox desynchronises the handshake and the failure looks like a
     * protocol error a hundred messages later.
     */
    if (Adapter->BootPlan.mailbox_dirty) {
        NTASI_AOP_INBOUND drop;
        ULONG guard;

        for (guard = 0; guard < 64u; guard++) {
            if (ntasi_asc_receive(&Adapter->Asc, &drop.Message) != NTASI_ASC_OK)
                break;
        }
    }

    if (Adapter->BootPlan.mode == NTASI_AOP_BOOT_ATTACH) {
        NTASI_AOP_TELEMETRY_REPORT saved;

        if (AppleAopReadLastColdTelemetry(Adapter, &saved)) {
            status = AppleAopRtkitAttachLive(Adapter);
            if (NT_SUCCESS(status))
                liveReattach = TRUE;
        } else {
            status = AppleAopRtkitBoot(Adapter);
        }
    } else {
        status = AppleAopRtkitBoot(Adapter);
    }
    if (!NT_SUCCESS(status)) {
        Adapter->Telemetry.RtkitLastError = (LONG)status;
        Adapter->Telemetry.Sampled |= NTASI_AOP_SAMPLED_RTKIT_ERROR;
        return status;
    }

    ntasi_aop_call_table_init(&Adapter->Calls);

    status = AppleAopStartAllAfkEndpoints(Adapter, liveReattach);
    if (!NT_SUCCESS(status))
        return status;

    status = AppleAopFindAudioService(Adapter);
    if (!NT_SUCCESS(status))
        return status;

    status = AppleAopReadPdmParams(Adapter);
    if (!NT_SUCCESS(status))
        return status;

    status = AppleAopConfigureAudio(Adapter, liveReattach);
    if (!NT_SUCCESS(status))
        return status;

    if (Adapter->DmRing.Virtual == NULL) {
        if (NT_SUCCESS(AppleAopAllocateShared(0x4000u, &Adapter->DmRing)))
            RtlZeroMemory(Adapter->DmRing.Virtual, Adapter->DmRing.Length);
    }

    return STATUS_SUCCESS;
}

VOID AppleAopTearDown(PNTASI_AOP_ADAPTER Adapter)
{
    ULONG slot;

    AppleAopCaptureStop(Adapter);
    AppleAopCaptureRelease(Adapter);

    for (slot = 0; slot < NTASI_AOP_AFK_EP_COUNT; slot++)
        AppleAopAfkStopEndpoint(Adapter, &Adapter->Endpoints[slot]);

    AppleAopFreeShared(&Adapter->DmRing);

    /*
     * The coprocessor is deliberately NOT stopped.  On an ATTACH boot it was
     * running before this driver existed and something else may still depend on
     * it; on a COLD boot, halting it would leave the firmware mid-state with no
     * way to tell the difference next time.  aop.rs never stops it either.
     */
    Adapter->AscReady = FALSE;
    Adapter->AudioServiceFound = FALSE;
    Adapter->AudioAttached = FALSE;
    Adapter->AudioConfigured = FALSE;
}

/*
 * Back from D3. A running AOP kept its session, so nothing is sent to it. One
 * that hibernation left halted starts again from the loader's image; the
 * capture ring belongs to the stream and is kept. Caller holds TransportLock.
 */
VOID AppleAopResume(PNTASI_AOP_ADAPTER Adapter, BOOLEAN Hibernated)
{
    NTSTATUS status = STATUS_DEVICE_NOT_READY;
    ULONG slot;

    switch (ntasi_aop_resume_plan(AppleAopRead32(Adapter->Mapped[NTASI_AOP_RES_ASC],
                                                 NTASI_AOP_CPU_CONTROL),
                                  Hibernated != FALSE)) {
    case NTASI_AOP_RESUME_LIVE:
        return;
    case NTASI_AOP_RESUME_RESTART:
        status = STATUS_SUCCESS;
        break;
    case NTASI_AOP_RESUME_LOST:
    default:
        break;
    }

    Adapter->AscReady = FALSE;
    Adapter->AudioServiceFound = FALSE;
    Adapter->AudioAttached = FALSE;
    Adapter->AudioConfigured = FALSE;
    for (slot = 0; slot < NTASI_AOP_AFK_EP_COUNT; slot++) {
        AppleAopFreeShared(&Adapter->Endpoints[slot].Shared);
        RtlZeroMemory(&Adapter->Endpoints[slot], sizeof(Adapter->Endpoints[slot]));
    }

    if (NT_SUCCESS(status))
        status = AppleAopDartInspect(Adapter);
    if (NT_SUCCESS(status))
        status = AppleAopBringUp(Adapter);
    if (!NT_SUCCESS(status))
        DbgPrintEx(DPFLTR_IHVAUDIO_ID, DPFLTR_ERROR_LEVEL,
                   "AppleAopAudio: no capture after resume, status 0x%08x\n",
                   (ULONG)status);
}

/* --------------------------------------------------------- ADMAC ring ---- */

static ULONG AppleAopAdmacRead(PNTASI_AOP_ADAPTER Adapter, ULONG Offset)
{
    return AppleAopRead32(Adapter->Mapped[NTASI_AOP_RES_ADMAC], Offset);
}

static VOID AppleAopAdmacWrite(PNTASI_AOP_ADAPTER Adapter, ULONG Offset, ULONG Value)
{
    AppleAopWrite32(Adapter->Mapped[NTASI_AOP_RES_ADMAC], Offset, Value);
}

static NTSTATUS AppleAopAdmacSubmitDescriptor(PNTASI_AOP_ADAPTER Adapter)
{
    uint64_t address = 0;
    uint32_t length = 0;
    uint64_t next = 0;
    uint32_t words[4];
    ULONG channel = ntasi_aop_capture_channel();
    ULONG index;

    if (ntasi_aop_capture_next_descriptor(&Adapter->Plan, Adapter->Ring.DeviceAddress,
                                          Adapter->Submitted, &address, &length,
                                          &next) != NTASI_AOP_OK)
        return STATUS_DEVICE_CONFIGURATION_ERROR;

    ntasi_admac_desc_words(address, length, NTASI_ADMAC_FLAG_DESC_NOTIFY, words);
    for (index = 0; index < RTL_NUMBER_OF(words); index++)
        AppleAopAdmacWrite(Adapter, ntasi_admac_reg_desc_write(channel), words[index]);

    Adapter->Submitted = next;
    return STATUS_SUCCESS;
}

NTSTATUS AppleAopCaptureConfigure(PNTASI_AOP_ADAPTER Adapter, ULONG PeriodBytes,
                                  ULONG Periods)
{
    NTSTATUS status;

    if (Adapter->Telemetry.DataPathState != NtasiAopDataPathBypass)
        return STATUS_DEVICE_NOT_READY;

    if (ntasi_aop_capture_plan(NTASI_AOP_MIC_RATE, NTASI_AOP_MIC_CHANNELS, PeriodBytes,
                               Periods, &Adapter->Plan) != NTASI_AOP_OK)
        return STATUS_INVALID_PARAMETER;

    AppleAopCaptureRelease(Adapter);

    /*
     * aop_admac on T6000 is non-coherent; match AppleMcaDma.c by allocating
     * the DMA capture ring MmNonCached on T6000 so the CPU always reads live
     * samples instead of stale cache lines.
     */
    status = AppleAopAllocateSharedWithCache(
        Adapter->Plan.mapped_bytes,
        Adapter->IsT6000 ? MmNonCached : MmCached,
        &Adapter->Ring);
    if (!NT_SUCCESS(status))
        return status;

    /*
     * The descriptor addressing helper refuses an unaligned base, so an
     * allocator that did not give us a page-aligned block must be caught here
     * rather than producing silent aliasing inside the DART page.
     */
    if ((Adapter->Ring.DeviceAddress % NTASI_AOP_DART_PAGE_SIZE) != 0) {
        AppleAopCaptureRelease(Adapter);
        return STATUS_INVALID_ADDRESS;
    }

    if (Adapter->IsT6000) {
        status = AppleAopT6000AdmacDartInstall(Adapter);
        if (!NT_SUCCESS(status)) {
            AppleAopCaptureRelease(Adapter);
            return status;
        }
    }

    Adapter->Submitted = 0;
    Adapter->Reclaimed = 0;
    Adapter->PacketsCompleted = 0;
    Adapter->LastPeriodIndex = 0;

    Adapter->Telemetry.PlanRate = Adapter->Plan.rate;
    Adapter->Telemetry.PlanChannels = Adapter->Plan.channels;
    Adapter->Telemetry.PlanPeriodBytes = Adapter->Plan.period_bytes;
    Adapter->Telemetry.PlanPeriods = Adapter->Plan.periods;
    Adapter->Telemetry.PlanRingBytes = Adapter->Plan.ring_bytes;
    Adapter->Telemetry.PlanMappedBytes = Adapter->Plan.mapped_bytes;
    Adapter->Telemetry.PlanRingDeviceAddress = Adapter->Ring.DeviceAddress;
    Adapter->Telemetry.Sampled |= NTASI_AOP_SAMPLED_PLAN;
    Adapter->CaptureAvailable = TRUE;
    Adapter->Telemetry.CaptureAvailable = 1;
    return STATUS_SUCCESS;
}

VOID AppleAopCaptureRelease(PNTASI_AOP_ADAPTER Adapter)
{
    AppleAopT6000AdmacDartUninstall(Adapter);
    AppleAopFreeShared(&Adapter->Ring);
    Adapter->CaptureAvailable = FALSE;
    Adapter->Telemetry.CaptureAvailable = 0;
}

NTSTATUS AppleAopCaptureStart(PNTASI_AOP_ADAPTER Adapter)
{
    ULONG channel = ntasi_aop_capture_channel();
    ULONG irqIndex = ntasi_aop_capture_irq_index();
    uint32_t busWidth = 0;
    uint32_t fifoctl = 0;
    uint32_t carveout = 0;
    ULONG sramSize;
    uint32_t allocated = 0;
    NTSTATUS status;
    ULONG index;

    if (!Adapter->CaptureAvailable || !Adapter->AudioConfigured ||
        !NT_SUCCESS(AppleAopDartInspect(Adapter)))
        return STATUS_DEVICE_NOT_READY;
    if (!ntasi_aop_capture_channel_is_rx(channel))
        return STATUS_INTERNAL_ERROR;

    if (ntasi_aop_capture_bus_width(&busWidth) != NTASI_AOP_OK ||
        ntasi_aop_capture_fifoctl(&fifoctl) != NTASI_AOP_OK)
        return STATUS_INTERNAL_ERROR;

    /*
     * Power ADMAC on first ("idle" -> "pw1 "), arm RX channel 1, and ONLY THEN
     * transition hpai to "pwrd" (matching AppleAopT8152Hw.c and aop_audio.py).
     */
    status = AppleAopSetPowerState(Adapter, NTASI_AOP_PSTATE_OFF, NTASI_AOP_PSTATE_IDLE);
    if (!NT_SUCCESS(status))
        return status;

    sramSize = AppleAopAdmacRead(Adapter, NTASI_ADMAC_REG_RX_SRAM_SIZE);
    if (ntasi_admac_alloc_carveout(sramSize, &allocated, &carveout) != NTASI_ADMAC_OK) {
        (VOID)AppleAopSetPowerState(Adapter, NTASI_AOP_PSTATE_IDLE, NTASI_AOP_PSTATE_OFF);
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    AppleAopAdmacWrite(Adapter, ntasi_admac_reg_chan_ctl(channel),
                       NTASI_ADMAC_CHAN_CTL_RST_RINGS | 0x2u);
    AppleAopAdmacWrite(Adapter, ntasi_admac_reg_chan_ctl(channel), 0);
    if ((AppleAopAdmacRead(Adapter, ntasi_admac_reg_desc_ring(channel)) &
         NTASI_ADMAC_RING_ERR) != 0u) {
        AppleAopAdmacWrite(Adapter, ntasi_admac_reg_desc_ring(channel),
                           NTASI_ADMAC_RING_ERR);
    }
    if ((AppleAopAdmacRead(Adapter, ntasi_admac_reg_report_ring(channel)) &
         NTASI_ADMAC_RING_ERR) != 0u) {
        AppleAopAdmacWrite(Adapter, ntasi_admac_reg_report_ring(channel),
                           NTASI_ADMAC_RING_ERR);
    }
    AppleAopAdmacWrite(Adapter, ntasi_admac_reg_chan_sram_carveout(channel), carveout);
    AppleAopAdmacWrite(Adapter, ntasi_admac_reg_bus_width(channel), busWidth);
    AppleAopAdmacWrite(Adapter, ntasi_admac_reg_chan_fifoctl(channel), fifoctl);

    /*
     * Mask the channel's interrupt at the AOP instance's OWN output index.
     * Index 2, not 1.  This driver polls, so the mask is set to zero
     * deliberately: an unmasked line with no ISR connected would be a
     * permanently asserted level interrupt nobody acknowledges.
     */
    AppleAopAdmacWrite(Adapter, ntasi_admac_reg_chan_intmask(channel, irqIndex), 0);

    /*
     * Everything above ran at PASSIVE_LEVEL without the ring spin lock, because
     * the power transitions are EPIC calls: they allocate, they poll for
     * milliseconds, and they must not happen under a spin lock.  Only the ring
     * state below is shared with the poll timer.
     */
    WdfSpinLockAcquire(Adapter->HwLock);
    Adapter->Submitted = 0;
    Adapter->Reclaimed = 0;
    Adapter->PacketsCompleted = 0;
    Adapter->LastPeriodIndex = 0;
    Adapter->CaptureReadPos = 0;
    Adapter->StreamByteOffset = 0;
    Adapter->StreamFramesTransferred = 0;
    Adapter->StreamLastPacketQpc = 0;

    if (Adapter->Ring.Virtual != NULL && Adapter->Plan.ring_bytes != 0u) {
        RtlZeroMemory(Adapter->Ring.Virtual, Adapter->Plan.ring_bytes);
        KeMemoryBarrier();
    }

    /* Prime the descriptor ring; it is 4 slots deep. */
    for (index = 0; index < NTASI_ADMAC_RING_DEPTH && index < Adapter->Plan.periods;
         index++) {
        if ((AppleAopAdmacRead(Adapter, ntasi_admac_reg_desc_ring(channel)) &
             NTASI_ADMAC_RING_FULL) != 0u) {
            break;
        }
        status = AppleAopAdmacSubmitDescriptor(Adapter);
        if (!NT_SUCCESS(status)) {
            AppleAopAdmacWrite(Adapter, ntasi_admac_reg_stop_for(channel),
                               ntasi_admac_start_stop_bit(channel));
            AppleAopAdmacWrite(Adapter, ntasi_admac_reg_chan_ctl(channel),
                               NTASI_ADMAC_CHAN_CTL_RST_RINGS);
            WdfSpinLockRelease(Adapter->HwLock);
            (VOID)AppleAopSetPowerState(Adapter, NTASI_AOP_PSTATE_IDLE,
                                        NTASI_AOP_PSTATE_OFF);
            return status;
        }
    }

    AppleAopAdmacWrite(Adapter, ntasi_admac_reg_start_for(channel),
                       ntasi_admac_start_stop_bit(channel));
    Adapter->CaptureRunning = TRUE;
    WdfSpinLockRelease(Adapter->HwLock);

    status = AppleAopSetPowerState(Adapter, NTASI_AOP_PSTATE_IDLE, NTASI_AOP_PSTATE_ON);
    if (!NT_SUCCESS(status)) {
        WdfSpinLockAcquire(Adapter->HwLock);
        Adapter->CaptureRunning = FALSE;
        WdfSpinLockRelease(Adapter->HwLock);
        AppleAopAdmacWrite(Adapter, ntasi_admac_reg_stop_for(channel),
                           ntasi_admac_start_stop_bit(channel));
        AppleAopAdmacWrite(Adapter, ntasi_admac_reg_chan_ctl(channel),
                           NTASI_ADMAC_CHAN_CTL_RST_RINGS);
        (VOID)AppleAopSetPowerState(Adapter, NTASI_AOP_PSTATE_IDLE,
                                    NTASI_AOP_PSTATE_OFF);
        return status;
    }

    WdfTimerStart(Adapter->CaptureTimer,
                  WDF_REL_TIMEOUT_IN_MS(NTASI_AOP_CAPTURE_POLL_MS));
    return STATUS_SUCCESS;
}

/*
 * Must be called at PASSIVE_LEVEL and WITHOUT the ring spin lock: it waits for
 * the poll timer to drain (which itself takes that spin lock) and then makes
 * EPIC calls.  An earlier revision held HwLock across WdfTimerStop(..., TRUE)
 * from the ACX pause path, which is both an IRQL violation and a deadlock with
 * the timer callback.
 */
VOID AppleAopCaptureStop(PNTASI_AOP_ADAPTER Adapter)
{
    ULONG channel = ntasi_aop_capture_channel();

    WdfSpinLockAcquire(Adapter->HwLock);
    if (!Adapter->CaptureRunning) {
        WdfSpinLockRelease(Adapter->HwLock);
        return;
    }
    Adapter->CaptureRunning = FALSE;
    WdfSpinLockRelease(Adapter->HwLock);

    WdfTimerStop(Adapter->CaptureTimer, TRUE);

    if (Adapter->AudioConfigured)
        (VOID)AppleAopSetPowerState(Adapter, NTASI_AOP_PSTATE_ON, NTASI_AOP_PSTATE_IDLE);

    if (Adapter->Mapped[NTASI_AOP_RES_ADMAC] != NULL) {
        AppleAopAdmacWrite(Adapter, ntasi_admac_reg_stop_for(channel),
                           ntasi_admac_start_stop_bit(channel));
        AppleAopAdmacWrite(Adapter, ntasi_admac_reg_chan_ctl(channel),
                           NTASI_ADMAC_CHAN_CTL_RST_RINGS);
    }

    if (Adapter->AudioConfigured)
        (VOID)AppleAopSetPowerState(Adapter, NTASI_AOP_PSTATE_IDLE, NTASI_AOP_PSTATE_OFF);
}

/*
 * The residue double-read protocol, exactly as apple-admac describes it: two
 * consecutive (report_ring, residue) samples decide how many completion reports
 * to count, because a descriptor can be loaded between the two reads.
 */
static ULONG AppleAopCaptureResidue(PNTASI_AOP_ADAPTER Adapter, PULONG OutReports)
{
    ULONG channel = ntasi_aop_capture_channel();
    ULONG ring1 = AppleAopAdmacRead(Adapter, ntasi_admac_reg_report_ring(channel));
    ULONG residue1 = AppleAopAdmacRead(Adapter, ntasi_admac_reg_residue(channel));
    ULONG ring2 = AppleAopAdmacRead(Adapter, ntasi_admac_reg_report_ring(channel));
    ULONG residue2 = AppleAopAdmacRead(Adapter, ntasi_admac_reg_residue(channel));

    if (OutReports != NULL)
        *OutReports = ntasi_admac_residue_nreports(ring1, residue1, ring2, residue2);
    return residue2;
}

NTSTATUS AppleAopCapturePosition(PNTASI_AOP_ADAPTER Adapter, PULONG Position)
{
    ULONG residue;
    uint32_t position = 0;

    if (!Adapter->CaptureRunning)
        return STATUS_DEVICE_NOT_READY;

    residue = AppleAopCaptureResidue(Adapter, NULL);
    if (ntasi_aop_capture_position(&Adapter->Plan, Adapter->Submitted, residue,
                                   &position) != NTASI_AOP_OK)
        return STATUS_DEVICE_DATA_ERROR;

    *Position = position;
    return STATUS_SUCCESS;
}

/*
 * One poll tick.  Refill the descriptor ring, and turn ring position into
 * completed-packet counts for ACX.  This is what an ISR on AIC 631 would do;
 * doing it on a timer costs latency and nothing else, which is exactly the
 * trade that lets first light happen without a GSIV.
 */
static VOID AppleAopDeliverCaptureFramesLocked(PNTASI_AOP_ADAPTER Adapter,
                                               const VOID *Src3chF32,
                                               ULONG Frames)
{
    ULONG framesLeft = Frames;
    ULONG srcFrame = 0;
    ULONG totalBytes;

    if (Adapter->StreamPacketBuffer == NULL || Adapter->StreamPacketCount == 0 ||
        Adapter->StreamPacketSize == 0 || Adapter->StreamFrameBytes == 0)
        return;

    totalBytes = Adapter->StreamPacketCount * Adapter->StreamPacketSize;

    while (framesLeft > 0) {
        ULONG inPacket = Adapter->StreamByteOffset % Adapter->StreamPacketSize;
        ULONG spaceBytes = Adapter->StreamPacketSize - inPacket;
        ULONG spaceFrames = spaceBytes / Adapter->StreamFrameBytes;
        ULONG chunkFrames = (framesLeft < spaceFrames) ? framesLeft : spaceFrames;
        PUCHAR dst = Adapter->StreamPacketBuffer + Adapter->StreamByteOffset;

        if (chunkFrames == 0) {
            Adapter->StreamByteOffset = 0;
            break;
        }

        if (Adapter->MicGainShift > 0u) {
            uint32_t scaled[64u * 3u];
            const uint32_t *src = ((const uint32_t *)Src3chF32) +
                                  (SIZE_T)srcFrame * 3u;
            ULONG sampleCount;
            ULONG s;

            if (chunkFrames > 64u)
                chunkFrames = 64u;
            sampleCount = chunkFrames * 3u;
            for (s = 0u; s < sampleCount; s++)
                scaled[s] = ntasi_aop_f32_bits_scale_pow2(src[s],
                                                          Adapter->MicGainShift);
            ntasi_t8152_convert_hpai_frames(
                scaled, dst, chunkFrames,
                Adapter->StreamChannels, Adapter->StreamBitsPerSample,
                Adapter->StreamIsFloat != FALSE);
        } else {
            ntasi_t8152_convert_hpai_frames(
                ((const uint32_t *)Src3chF32) + (SIZE_T)srcFrame * 3u,
                dst, chunkFrames,
                Adapter->StreamChannels, Adapter->StreamBitsPerSample,
                Adapter->StreamIsFloat != FALSE);
        }

        Adapter->StreamByteOffset += chunkFrames * Adapter->StreamFrameBytes;
        Adapter->StreamFramesTransferred += chunkFrames;
        srcFrame += chunkFrames;
        framesLeft -= chunkFrames;

        if (Adapter->StreamByteOffset % Adapter->StreamPacketSize == 0) {
            LARGE_INTEGER qpc = KeQueryPerformanceCounter(NULL);
            ULONG completed = (ULONG)Adapter->PacketsCompleted;

            Adapter->StreamLastPacketQpc = (ULONGLONG)qpc.QuadPart;
            Adapter->PacketsCompleted++;
            Adapter->Telemetry.PacketsCompleted = Adapter->PacketsCompleted;
            if (Adapter->StreamByteOffset >= totalBytes)
                Adapter->StreamByteOffset = 0;

            if (Adapter->Stream != NULL) {
                (VOID)AcxRtStreamNotifyPacketComplete(Adapter->Stream, completed,
                                                      Adapter->StreamLastPacketQpc);
            }
        }
    }
}

VOID AppleAopCapturePoll(PNTASI_AOP_ADAPTER Adapter)
{
    ULONG channel = ntasi_aop_capture_channel();
    ULONG reports = 0;
    ULONG descRing;
    ULONG reportRing;
    BOOLEAN ringErr = FALSE;
    ULONG index;

    if (!Adapter->CaptureRunning)
        return;

    Adapter->Telemetry.PollTicks++;
    /*
     * MSI NEVER DELIVERS ON THIS PLATFORM, so this timer is the capture path's
     * only completion drain -- the same rule Bluetooth runs under.  With this
     * bit clear, PollTicks/PollOverruns/PacketsCompleted all being 0 means the
     * DPC never ran; with it set, 0 packets against a non-zero tick count is a
     * real "the timer fires but ADMAC completes nothing" measurement.
     */
    Adapter->Telemetry.Sampled |= NTASI_AOP_SAMPLED_POLL;

    /*
     * Each ADMAC report is 4 u32 words (countval_lo, countval_hi, unk1, flags).
     * Drain every complete report while REPORT_RING_EMPTY is clear; leaving
     * partial words stalls READOUT_PROGRESS and blocks further reports.
     */
    while (reports < NTASI_ADMAC_RING_DEPTH) {
        ULONG wordIdx;
        ULONG reportWords[4];

        reportRing = AppleAopAdmacRead(Adapter, ntasi_admac_reg_report_ring(channel));
        if ((reportRing & NTASI_ADMAC_RING_EMPTY) != 0u)
            break;
        for (wordIdx = 0; wordIdx < 4u; wordIdx++) {
            reportWords[wordIdx] =
                AppleAopAdmacRead(Adapter, ntasi_admac_reg_report_read(channel));
        }
        (VOID)reportWords;
        reports++;
    }

    descRing = AppleAopAdmacRead(Adapter, ntasi_admac_reg_desc_ring(channel));
    reportRing = AppleAopAdmacRead(Adapter, ntasi_admac_reg_report_ring(channel));
    if ((descRing & NTASI_ADMAC_RING_ERR) != 0u) {
        AppleAopAdmacWrite(Adapter, ntasi_admac_reg_desc_ring(channel),
                           NTASI_ADMAC_RING_ERR);
        ringErr = TRUE;
    }
    if ((reportRing & NTASI_ADMAC_RING_ERR) != 0u) {
        AppleAopAdmacWrite(Adapter, ntasi_admac_reg_report_ring(channel),
                           NTASI_ADMAC_RING_ERR);
        ringErr = TRUE;
    }
    if (ringErr || reports >= NTASI_ADMAC_RING_DEPTH)
        Adapter->Telemetry.PollOverruns++;

    /* Refill only while the descriptor ring has a free slot. */
    for (index = 0; index < NTASI_ADMAC_RING_DEPTH; index++) {
        descRing = AppleAopAdmacRead(Adapter, ntasi_admac_reg_desc_ring(channel));
        if ((descRing & NTASI_ADMAC_RING_FULL) != 0u)
            break;
        if (!NT_SUCCESS(AppleAopAdmacSubmitDescriptor(Adapter)))
            break;
    }

    if (reports == 0u || Adapter->Ring.Virtual == NULL ||
        Adapter->Plan.ring_bytes == 0 || Adapter->Plan.period_bytes == 0 ||
        Adapter->Plan.period_frames == 0)
        return;

    KeMemoryBarrier();
    for (index = 0; index < reports; index++) {
        AppleAopDeliverCaptureFramesLocked(
            Adapter,
            (PUCHAR)Adapter->Ring.Virtual + Adapter->CaptureReadPos,
            Adapter->Plan.period_frames);
        Adapter->CaptureReadPos = (Adapter->CaptureReadPos + Adapter->Plan.period_bytes) %
                                  Adapter->Plan.ring_bytes;
        Adapter->Reclaimed = (Adapter->Reclaimed + Adapter->Plan.period_bytes) %
                             (2ull * Adapter->Plan.ring_bytes);
    }
}

VOID AppleAopEvtCaptureTimer(WDFTIMER Timer)
{
    WDFDEVICE device = (WDFDEVICE)WdfTimerGetParentObject(Timer);
    PNTASI_AOP_ADAPTER adapter = AppleAopGetContext(device);

    WdfSpinLockAcquire(adapter->HwLock);
    AppleAopCapturePoll(adapter);
    WdfSpinLockRelease(adapter->HwLock);
}

/* ----------------------------------------------------- telemetry refresh - */

VOID AppleAopRefreshVolatile(PNTASI_AOP_ADAPTER Adapter)
{
    ULONG channel = ntasi_aop_capture_channel();
    ULONG irqIndex = ntasi_aop_capture_irq_index();

    Adapter->Telemetry.AdmacChannel = channel;
    Adapter->Telemetry.AdmacIrqIndex = irqIndex;

    /*
     * aop_admac (0x293980000 on T6000) is power-gated off while hpai is in
     * "idle" state and triggers a fatal L2C bus error if read before
     * AppleAopCaptureStart() transitions hpai to "pw1 "/"pwrd".
     */
    if (Adapter->CaptureRunning && Adapter->Mapped[NTASI_AOP_RES_ADMAC] != NULL) {
        Adapter->Telemetry.AdmacImprint = AppleAopAdmacRead(Adapter,
                                                            NTASI_ADMAC_REG_IMPRINT);
        Adapter->Telemetry.AdmacTxSramSize =
            AppleAopAdmacRead(Adapter, NTASI_ADMAC_REG_TX_SRAM_SIZE);
        Adapter->Telemetry.AdmacRxSramSize =
            AppleAopAdmacRead(Adapter, NTASI_ADMAC_REG_RX_SRAM_SIZE);
        Adapter->Telemetry.AdmacChannelResidue =
            AppleAopAdmacRead(Adapter, ntasi_admac_reg_residue(channel));
        Adapter->Telemetry.AdmacChannelDescRing =
            AppleAopAdmacRead(Adapter, ntasi_admac_reg_desc_ring(channel));
        Adapter->Telemetry.AdmacChannelReportRing =
            AppleAopAdmacRead(Adapter, ntasi_admac_reg_report_ring(channel));
        Adapter->Telemetry.AdmacChannelIntStatus =
            AppleAopAdmacRead(Adapter, ntasi_admac_reg_chan_intstatus(channel, irqIndex));
        /*
         * Only the seven reads above are covered.  AdmacChannel and
         * AdmacIrqIndex sit outside this guard on purpose: they are the
         * driver's own constants echoed back, so no sampled bit may claim
         * hardware confirmed them.
         */
        Adapter->Telemetry.Sampled |= NTASI_AOP_SAMPLED_ADMAC;
    }

    if (Adapter->Mapped[NTASI_AOP_RES_DART] != NULL)
        AppleAopDartReadTcr(Adapter, Adapter->IsT6000 ? &AppleAopDartT6000
                                                     : &AppleAopDartT8110);

    if (Adapter->Mapped[NTASI_AOP_RES_ASC] != NULL)
        Adapter->Telemetry.CpuControl =
            AppleAopRead32(Adapter->Mapped[NTASI_AOP_RES_ASC], NTASI_AOP_CPU_CONTROL);
}

/* ------------------------------------------- Generic/T6000 Sensor Broker - */

static VOID AppleAopBrokerPumpAllLocked(PNTASI_AOP_ADAPTER Adapter,
                                        PUCHAR Scratch,
                                        ULONG ScratchLen)
{
    BOOLEAN sawAny = FALSE;
    ULONG slot;

    (VOID)AppleAopPumpMailboxOnce(Adapter, Scratch, ScratchLen, &sawAny);
    for (slot = 0u; slot < NTASI_AOP_AFK_EP_COUNT; slot++) {
        if (Adapter->Endpoints[slot].Running)
            AppleAopDrainAfkRx(Adapter, slot, Scratch, ScratchLen);
    }
}

NTSTATUS AppleAopSensorGetInfo(PNTASI_AOP_ADAPTER Adapter,
                               PNTASI_AOP_SENSOR_BROKER_INFO OutInfo)
{
    UCHAR *scratch = NULL;
    ULONG i;

    if (Adapter == NULL || OutInfo == NULL)
        return STATUS_INVALID_PARAMETER;
    if (KeGetCurrentIrql() != PASSIVE_LEVEL)
        return STATUS_INVALID_DEVICE_STATE;

    RtlZeroMemory(OutInfo, sizeof(*OutInfo));
    OutInfo->Version = NTASI_AOP_SENSOR_BROKER_VERSION;
    OutInfo->Size = sizeof(*OutInfo);

    scratch = (UCHAR *)ExAllocatePool2(POOL_FLAG_NON_PAGED,
                                       NTASI_AOP_EPIC_MSG_MAX,
                                       NTASI_AOP_POOL_TAG);
    if (scratch == NULL)
        return STATUS_INSUFFICIENT_RESOURCES;

    WdfWaitLockAcquire(Adapter->TransportLock, NULL);
    if (Adapter->BrokerSuspended || !Adapter->HardwareReady || !Adapter->AscReady) {
        WdfWaitLockRelease(Adapter->TransportLock);
        ExFreePoolWithTag(scratch, NTASI_AOP_POOL_TAG);
        return STATUS_SUCCESS;
    }

    AppleAopBrokerPumpAllLocked(Adapter, scratch, NTASI_AOP_EPIC_MSG_MAX);

    OutInfo->Ready = (Adapter->AudioServiceFound && Adapter->BrokerServiceCount > 0u) ? 1u : 0u;
    OutInfo->EpicSubVersion = (Adapter->AudioEpicSubVersion >= 4u) ? 4u : 2u;
    OutInfo->ServiceCount = Adapter->BrokerServiceCount;
    if (OutInfo->ServiceCount > NTASI_AOP_BROKER_MAX_SERVICES)
        OutInfo->ServiceCount = NTASI_AOP_BROKER_MAX_SERVICES;
    for (i = 0u; i < OutInfo->ServiceCount; i++)
        OutInfo->Services[i] = Adapter->BrokerServices[i];

    if (Adapter->DmRing.Virtual != NULL && Adapter->DmRing.Length >= 0x4000u) {
        OutInfo->DmRingDva = Adapter->DmRing.DeviceAddress;
        OutInfo->DmRingSize = Adapter->DmRing.Length;
    }

    WdfWaitLockRelease(Adapter->TransportLock);
    ExFreePoolWithTag(scratch, NTASI_AOP_POOL_TAG);
    return STATUS_SUCCESS;
}

NTSTATUS AppleAopSensorEpicCall(PNTASI_AOP_ADAPTER Adapter,
                                const NTASI_AOP_SENSOR_EPIC_REQ *Req,
                                PNTASI_AOP_SENSOR_EPIC_RESP Resp)
{
    PNTASI_AOP_AFK_ENDPOINT_STATE state;
    UCHAR *scratch = NULL;
    UCHAR *msg = NULL;
    ULONG slot;
    ULONG msgLen;
    ULONGLONG deadline;
    ULONG polls = 0u;
    NTSTATUS status;

    if (Adapter == NULL || Req == NULL || Resp == NULL)
        return STATUS_INVALID_PARAMETER;
    if (KeGetCurrentIrql() != PASSIVE_LEVEL)
        return STATUS_INVALID_DEVICE_STATE;
    if (Req->Ep < NTASI_AOP_AFK_EP_FIRST ||
        (ULONG)(Req->Ep - NTASI_AOP_AFK_EP_FIRST) >= NTASI_AOP_AFK_EP_COUNT ||
        Req->BodyLen > NTASI_AOP_BROKER_EPIC_BODY_MAX) {
        return STATUS_INVALID_PARAMETER;
    }

    RtlZeroMemory(Resp, sizeof(*Resp));
    Resp->Retcode = 0xFFFFFFFFu;

    msgLen = NTASI_AOP_EPIC_HEADER_SIZE + Req->BodyLen;
    scratch = (UCHAR *)ExAllocatePool2(POOL_FLAG_NON_PAGED,
                                       NTASI_AOP_EPIC_MSG_MAX,
                                       NTASI_AOP_POOL_TAG);
    msg = (UCHAR *)ExAllocatePool2(POOL_FLAG_NON_PAGED,
                                   msgLen,
                                   NTASI_AOP_POOL_TAG);
    if (scratch == NULL || msg == NULL) {
        if (scratch != NULL) ExFreePoolWithTag(scratch, NTASI_AOP_POOL_TAG);
        if (msg != NULL) ExFreePoolWithTag(msg, NTASI_AOP_POOL_TAG);
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    WdfWaitLockAcquire(Adapter->TransportLock, NULL);
    if (Adapter->BrokerSuspended || !Adapter->HardwareReady || !Adapter->AscReady) {
        status = STATUS_DEVICE_NOT_READY;
        goto done;
    }

    AppleAopBrokerPumpAllLocked(Adapter, scratch, NTASI_AOP_EPIC_MSG_MAX);

    slot = (ULONG)(Req->Ep - NTASI_AOP_AFK_EP_FIRST);
    state = &Adapter->Endpoints[slot];
    if (!state->Running || state->Shared.Virtual == NULL || !state->Core.have_tx) {
        status = STATUS_DEVICE_NOT_READY;
        goto done;
    }

    if (ntasi_aop_epic_build_notify(state->Core.seq++, Req->Subtype, 1u,
                                    Req->BodyLen, msg,
                                    NTASI_AOP_EPIC_HEADER_SIZE) != NTASI_AOP_OK) {
        status = STATUS_INVALID_PARAMETER;
        goto done;
    }
    if (Adapter->AudioEpicSubVersion >= 4u) {
        msg[NTASI_AOP_EPIC_OFF_SUB_VERSION] = 4u;
        msg[0x18u] = 0u;
        msg[0x19u] = 0u;
        msg[0x20u] = 1u;
        msg[0x21u] = 0u;
        msg[0x24u] = (UCHAR)(Req->RetLen & 0xFFu);
        msg[0x25u] = (UCHAR)((Req->RetLen >> 8) & 0xFFu);
        msg[0x26u] = (UCHAR)((Req->RetLen >> 16) & 0xFFu);
        msg[0x27u] = (UCHAR)((Req->RetLen >> 24) & 0xFFu);
    } else {
        /* EPIC v2 (T6000 / J316s): tag=1 at 0x18..0x19, inline_len=0 at 0x24..0x27. */
        msg[NTASI_AOP_EPIC_OFF_SUB_VERSION] = 2u;
        msg[0x18u] = 1u;
        msg[0x19u] = 0u;
        msg[0x24u] = 0u;
        msg[0x25u] = 0u;
        msg[0x26u] = 0u;
        msg[0x27u] = 0u;
    }
    if (Req->BodyLen > 0u)
        RtlCopyMemory(msg + NTASI_AOP_EPIC_HEADER_SIZE, Req->Body, Req->BodyLen);

    Adapter->BrokerReplyReceived = FALSE;
    status = AppleAopEpicWriteEntry(Adapter, state, Req->Chan,
                                    NTASI_AOP_EPIC_TYPE_NOTIFY, msg, msgLen);
    if (!NT_SUCCESS(status))
        goto done;

    deadline = KeQueryInterruptTime() + 3500000ull; /* 350 ms */
    while (KeQueryInterruptTime() < deadline) {
        AppleAopBrokerPumpAllLocked(Adapter, scratch, NTASI_AOP_EPIC_MSG_MAX);
        if (Adapter->BrokerReplyReceived &&
            Adapter->BrokerReplyEp == Req->Ep &&
            Adapter->BrokerReplyChan == Req->Chan) {
            Resp->Retcode = Adapter->BrokerReplyRc;
            Resp->ExtraLen = Adapter->BrokerReplyExtraLen;
            if (Resp->ExtraLen > sizeof(Resp->Extra))
                Resp->ExtraLen = (ULONG)sizeof(Resp->Extra);
            if (Resp->ExtraLen > 0u)
                RtlCopyMemory(Resp->Extra, Adapter->BrokerReplyExtra, Resp->ExtraLen);
            status = STATUS_SUCCESS;
            goto done;
        }
        AppleAopPollYield(&polls, 200u);
    }
    status = STATUS_IO_TIMEOUT;

done:
    WdfWaitLockRelease(Adapter->TransportLock);
    ExFreePoolWithTag(msg, NTASI_AOP_POOL_TAG);
    ExFreePoolWithTag(scratch, NTASI_AOP_POOL_TAG);
    return status;
}

NTSTATUS AppleAopSensorPollReports(PNTASI_AOP_ADAPTER Adapter,
                                   PNTASI_AOP_SENSOR_POLL_OUT Out)
{
    UCHAR *scratch = NULL;
    ULONG i;

    if (Adapter == NULL || Out == NULL)
        return STATUS_INVALID_PARAMETER;
    if (KeGetCurrentIrql() != PASSIVE_LEVEL)
        return STATUS_INVALID_DEVICE_STATE;

    RtlZeroMemory(Out, sizeof(*Out));

    scratch = (UCHAR *)ExAllocatePool2(POOL_FLAG_NON_PAGED,
                                       NTASI_AOP_EPIC_MSG_MAX,
                                       NTASI_AOP_POOL_TAG);
    if (scratch == NULL)
        return STATUS_INSUFFICIENT_RESOURCES;

    WdfWaitLockAcquire(Adapter->TransportLock, NULL);
    if (Adapter->BrokerSuspended || !Adapter->HardwareReady || !Adapter->AscReady) {
        WdfWaitLockRelease(Adapter->TransportLock);
        ExFreePoolWithTag(scratch, NTASI_AOP_POOL_TAG);
        return STATUS_DEVICE_NOT_READY;
    }

    AppleAopBrokerPumpAllLocked(Adapter, scratch, NTASI_AOP_EPIC_MSG_MAX);

    for (i = 0u; i < NTASI_AOP_BROKER_MAX_REPORTS && Adapter->SensorReportCount > 0u; i++) {
        Out->Reports[i] = Adapter->SensorReports[Adapter->SensorReportHead];
        Adapter->SensorReportHead =
            (Adapter->SensorReportHead + 1u) % NTASI_AOP_BROKER_MAX_REPORTS;
        Adapter->SensorReportCount--;
    }
    Out->ReportCount = i;

    if (Adapter->DmRing.Virtual != NULL && Adapter->DmRing.Length >= 0x4000u) {
        PUCHAR dmBase = (PUCHAR)Adapter->DmRing.Virtual;
        ULONG slot = *(volatile ULONG *)dmBase;

        if (slot >= 64u && slot <= 512u && (slot & 63u) == 0u) {
            ULONGLONG ts;
            ULONG len;

            KeMemoryBarrier();
            ts = *(volatile ULONGLONG *)(dmBase + slot);
            len = *(volatile ULONG *)(dmBase + slot + 8u);
            if (ts != 0ULL && len >= 28u && len <= NTASI_AOP_BROKER_DM_MAX_BYTES &&
                slot + 12u + len <= Adapter->DmRing.Length) {
                UCHAR tmp[NTASI_AOP_BROKER_DM_MAX_BYTES];

                RtlCopyMemory(tmp, dmBase + slot + 12u, len);
                KeMemoryBarrier();
                if (*(volatile ULONG *)dmBase == slot) {
                    Out->DmValid = 1u;
                    Out->DmTimestamp = ts;
                    Out->DmLen = len;
                    RtlCopyMemory(Out->DmData, tmp, len);
                }
            }
        }
    }

    WdfWaitLockRelease(Adapter->TransportLock);
    ExFreePoolWithTag(scratch, NTASI_AOP_POOL_TAG);
    return STATUS_SUCCESS;
}
