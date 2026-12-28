/* SPDX-License-Identifier: MIT */
/*
 * AppleAgxWddm -- WDDM 2.7 hardware-accelerated GPU scheduling (HAGS)
 * Stage-2 implementation for Node 0 (AGXW_NODE_3D).
 *
 * Uses DxgkDdiCreateContext (Flags.HwQueueSupported = 1) +
 * DxgkDdiCreateHwQueue + DxgkDdiSubmitCommandToHwQueue.
 * Stage-1 DxgkDdiCreateHwContext / DestroyHwContext / SwitchToHwContextList
 * remain STATUS_NOT_SUPPORTED.
 */

#include "AppleAgxWddm.h"

#if (DXGKDDI_INTERFACE_VERSION >= DXGKDDI_INTERFACE_VERSION_WDDM2_2)

extern VOID AppleDisplayWriteDiagValue(
    _In_ PAPPLE_DISPLAY_DEVICE Device,
    _In_z_ PCWSTR Name,
    _In_ ULONG Value,
    _In_ BOOLEAN Flush);

VOID AgxwHwSchedInitAdapter(_Inout_ PAGXW_ADAPTER Adapter)
{
    UINT i;

    if (Adapter == NULL)
        return;
    Adapter->HwSchEnabled = FALSE;
    RtlZeroMemory(&Adapter->PriorityBands, sizeof(Adapter->PriorityBands));
    if (InterlockedCompareExchange(&Adapter->HwSchedInitialized, 0, 0) == 0) {
        KeInitializeSpinLock(&Adapter->HwQueueTagLock);
        ExInitializePushLock(&Adapter->HwQueueSubmitLock);
        KeInitializeSpinLock(&Adapter->HwQueueRingLock);
        KeInitializeEvent(&Adapter->HwQueueWorkerWakeEvent,
                          SynchronizationEvent, FALSE);
        for (i = 0u; i < AGXW_NODE_COUNT; i++) {
            KeInitializeSpinLock(&Adapter->SchedulingLog[i].Lock);
        }
        (VOID)InterlockedExchange(&Adapter->HwSchedInitialized, 1);
    }
    Adapter->HwQueueWorkerThread = NULL;
    Adapter->HwQueueRing = NULL;
    Adapter->HwQueueRingHead = 0u;
    Adapter->HwQueueRingTail = 0u;
    Adapter->HwQueueRingCount = 0u;
    (VOID)InterlockedExchange(&Adapter->HwQueueWorkerRunning, 0);
    (VOID)InterlockedExchange(&Adapter->HwQueueWorkerStop, 0);
    RtlZeroMemory(Adapter->HwQueueFenceTags, sizeof(Adapter->HwQueueFenceTags));
    for (i = 0u; i < AGXW_NODE_COUNT; i++) {
        Adapter->SchedulingLog[i].BufferCpuVa = NULL;
        Adapter->SchedulingLog[i].BufferGpuVa = 0u;
        Adapter->SchedulingLog[i].NumberOfEntries = 0u;
        Adapter->SchedulingLog[i].InterruptEntry = 0u;
    }
    (VOID)InterlockedExchange(
        &Adapter->HwQueueSyntheticFenceSeq,
        (LONG)AGXW_HWQ_SYNTHETIC_FENCE_BASE);
    (VOID)InterlockedExchange(&Adapter->HwQueueActiveCount, 0);
    (VOID)InterlockedExchange(&Adapter->HwQueueCreateCount, 0);
    (VOID)InterlockedExchange(&Adapter->HwQueueSubmitCount, 0);
    (VOID)InterlockedExchange(&Adapter->HwQueueFenceSignalCount, 0);
    (VOID)InterlockedExchange(&Adapter->SignalMonitoredFenceCount, 0);
    (VOID)InterlockedExchange(&Adapter->PresentToHwQueueCount, 0);
    (VOID)InterlockedExchange(&Adapter->SetupPriorityBandsCount, 0);
    (VOID)InterlockedExchange(&Adapter->SetSchedLogCount, 0);
    (VOID)InterlockedExchange(&Adapter->SuspendContextCount, 0);
    (VOID)InterlockedExchange(&Adapter->ResumeContextCount, 0);
    (VOID)InterlockedExchange(&Adapter->NotifyFocusPresentCount, 0);
    (VOID)InterlockedExchange(&Adapter->ResetHwEngineCount, 0);
    (VOID)InterlockedExchange(&Adapter->ResumeHwEngineCount, 0);
    (VOID)InterlockedExchange(&Adapter->HwQueueDispatchIrqlCount, 0);
    (VOID)InterlockedExchange(&Adapter->HwQueueRefusedCount, 0);
    (VOID)InterlockedExchange(&Adapter->HwQueuePathACount, 0);
    (VOID)InterlockedExchange(&Adapter->HwQueuePathBCount, 0);
    (VOID)InterlockedExchange(&Adapter->HwQueueRingFullCount, 0);
    (VOID)InterlockedExchange(&Adapter->HwQueueNotifyRetryCount, 0);
    (VOID)InterlockedExchange(&Adapter->HwQueueNotifyFailCount, 0);
    (VOID)InterlockedExchange(&Adapter->HwQueueFirstDiagFlushed, 0);
    (VOID)InterlockedExchange(&Adapter->HwQueueDiagDirty, 0);
    (VOID)InterlockedExchange(&Adapter->SuspendContextWaitCount, 0);
    (VOID)InterlockedExchange(&Adapter->SuspendContextTimeoutCount, 0);
    (VOID)InterlockedExchange(&Adapter->HwQueueAbandonCount, 0);
    Adapter->HwQueueDiagLastTick = 0;
}

static VOID AgxwHwQueueWorkerThread(_In_ PVOID Context)
{
    PAGXW_ADAPTER adapter = (PAGXW_ADAPTER)Context;
    PAGXW_HWQ_RING_ITEM scratchItem;

    if (adapter == NULL) {
        PsTerminateSystemThread(STATUS_INVALID_PARAMETER);
        return;
    }
    KeSetPriorityThread(KeGetCurrentThread(), LOW_REALTIME_PRIORITY);
    scratchItem = (PAGXW_HWQ_RING_ITEM)ExAllocatePool2(
        POOL_FLAG_NON_PAGED, sizeof(*scratchItem), AGXW_HWQ_RING_POOL_TAG);
    if (scratchItem == NULL) {
        (VOID)InterlockedExchange(&adapter->HwQueueWorkerRunning, 0);
        PsTerminateSystemThread(STATUS_NO_MEMORY);
        return;
    }

    for (;;) {
        BOOLEAN haveItem = FALSE;
        BOOLEAN activeCounted = FALSE;
        KIRQL oldIrql;

        KeAcquireSpinLock(&adapter->HwQueueRingLock, &oldIrql);
        if (adapter->HwQueueRing != NULL && adapter->HwQueueRingCount != 0u) {
            UINT count = adapter->HwQueueRingCount;
            UINT head = adapter->HwQueueRingHead;
            UINT mask = AGXW_HWQ_RING_CAPACITY - 1u;
            UINT chosen = AGXW_HWQ_RING_CAPACITY;
            UINT scan;

            for (scan = 0u; scan < count; scan++) {
                UINT idx = (head + scan) & mask;
                PAGXW_HWQUEUE q = adapter->HwQueueRing[idx].HwQueue;

                if (q == NULL || q->Magic != AGXW_HWQUEUE_MAGIC ||
                    q->Destroying || q->Context == NULL ||
                    q->Context->Magic != AGXW_CONTEXT_MAGIC ||
                    InterlockedCompareExchange(
                        &q->Context->SuspendedFlag, 0, 0) == 0) {
                    chosen = scan;
                    break;
                }
            }
            if (chosen != AGXW_HWQ_RING_CAPACITY) {
                UINT chosenIdx = (head + chosen) & mask;
                PAGXW_HWQUEUE q = adapter->HwQueueRing[chosenIdx].HwQueue;

                *scratchItem = adapter->HwQueueRing[chosenIdx];
                if (q != NULL && q->Magic == AGXW_HWQUEUE_MAGIC &&
                    q->Context != NULL &&
                    q->Context->Magic == AGXW_CONTEXT_MAGIC) {
                    (VOID)InterlockedIncrement(
                        &q->Context->HwQueueGpuActiveCount);
                    activeCounted = TRUE;
                }
                if (chosen == 0u) {
                    adapter->HwQueueRing[chosenIdx].HeapPriv = NULL;
                    adapter->HwQueueRing[chosenIdx].HwQueue = NULL;
                    adapter->HwQueueRingHead = (head + 1u) & mask;
                } else {
                    UINT k;
                    UINT lastIdx;

                    for (k = chosen; k + 1u < count; k++) {
                        UINT dst = (head + k) & mask;
                        UINT src = (head + k + 1u) & mask;
                        adapter->HwQueueRing[dst] = adapter->HwQueueRing[src];
                    }
                    lastIdx = (head + count - 1u) & mask;
                    adapter->HwQueueRing[lastIdx].HeapPriv = NULL;
                    adapter->HwQueueRing[lastIdx].HwQueue = NULL;
                    adapter->HwQueueRingTail = lastIdx;
                }
                adapter->HwQueueRingCount--;
                haveItem = TRUE;
            }
        }
        KeReleaseSpinLock(&adapter->HwQueueRingLock, oldIrql);

        if (haveItem) {
            AgxwHwQueueExecuteItemPassive(adapter, scratchItem, activeCounted);
            if (scratchItem->HeapPriv != NULL) {
                ExFreePoolWithTag(scratchItem->HeapPriv, AGXW_HWQ_PRIV_POOL_TAG);
                scratchItem->HeapPriv = NULL;
            }
            continue;
        }

        if (InterlockedCompareExchange(&adapter->HwQueueWorkerStop, 0, 0) != 0)
            break;

        if (InterlockedExchange(&adapter->HwQueueDiagDirty, 0) != 0) {
            LONG submits = InterlockedCompareExchange(
                &adapter->HwQueueSubmitCount, 0, 0);
            if (submits > 0 &&
                InterlockedCompareExchange(
                    &adapter->HwQueueFirstDiagFlushed, 1, 0) == 0) {
                AgxwHwSchedPublishDiag(adapter, TRUE);
            } else {
                AgxwHwSchedPublishDiag(adapter, FALSE);
            }
        }

        {
            LARGE_INTEGER timeout;
            timeout.QuadPart = -20000000LL; /* 2 s periodic diag/stop wake */
            (VOID)KeWaitForSingleObject(
                &adapter->HwQueueWorkerWakeEvent, Executive, KernelMode,
                FALSE, &timeout);
        }
    }

    ExFreePoolWithTag(scratchItem, AGXW_HWQ_RING_POOL_TAG);
    (VOID)InterlockedExchange(&adapter->HwQueueWorkerRunning, 0);
    PsTerminateSystemThread(STATUS_SUCCESS);
}

NTSTATUS AgxwHwSchedStartWorker(_Inout_ PAGXW_ADAPTER Adapter)
{
    HANDLE threadHandle = NULL;
    PVOID threadObj = NULL;
    NTSTATUS status;

    if (Adapter == NULL || !Adapter->HwSchEnabled)
        return STATUS_SUCCESS;
    if (InterlockedCompareExchange(&Adapter->HwQueueWorkerRunning, 0, 0) != 0)
        return STATUS_SUCCESS;

    if (Adapter->HwQueueRing == NULL) {
        Adapter->HwQueueRing = (PAGXW_HWQ_RING_ITEM)ExAllocatePool2(
            POOL_FLAG_NON_PAGED,
            (SIZE_T)AGXW_HWQ_RING_CAPACITY * sizeof(AGXW_HWQ_RING_ITEM),
            AGXW_HWQ_RING_POOL_TAG);
        if (Adapter->HwQueueRing == NULL)
            return STATUS_NO_MEMORY;
    }
    Adapter->HwQueueRingHead = 0u;
    Adapter->HwQueueRingTail = 0u;
    Adapter->HwQueueRingCount = 0u;
    (VOID)InterlockedExchange(&Adapter->HwQueueWorkerStop, 0);
    (VOID)InterlockedExchange(&Adapter->HwQueueWorkerRunning, 1);

    status = PsCreateSystemThread(
        &threadHandle, THREAD_ALL_ACCESS, NULL, NULL, NULL,
        AgxwHwQueueWorkerThread, Adapter);
    if (!NT_SUCCESS(status)) {
        (VOID)InterlockedExchange(&Adapter->HwQueueWorkerRunning, 0);
        ExFreePoolWithTag(Adapter->HwQueueRing, AGXW_HWQ_RING_POOL_TAG);
        Adapter->HwQueueRing = NULL;
        return status;
    }
    status = ObReferenceObjectByHandle(
        threadHandle, SYNCHRONIZE, *PsThreadType, KernelMode,
        &threadObj, NULL);
    ZwClose(threadHandle);
    if (!NT_SUCCESS(status)) {
        Adapter->HwQueueWorkerThread = NULL;
        return status;
    }
    Adapter->HwQueueWorkerThread = (PKTHREAD)threadObj;
    return STATUS_SUCCESS;
}

VOID AgxwHwSchedStopWorker(_Inout_ PAGXW_ADAPTER Adapter)
{
    PKTHREAD threadObj;
    PAGXW_HWQ_RING_ITEM ring;
    KIRQL oldIrql;
    UINT i;

    if (Adapter == NULL ||
        InterlockedCompareExchange(&Adapter->HwSchedInitialized, 0, 0) == 0)
        return;
    (VOID)InterlockedExchange(&Adapter->HwQueueWorkerStop, 1);
    KeSetEvent(&Adapter->HwQueueWorkerWakeEvent, IO_NO_INCREMENT, FALSE);
    threadObj = Adapter->HwQueueWorkerThread;
    Adapter->HwQueueWorkerThread = NULL;
    if (threadObj != NULL) {
        if (KeGetCurrentIrql() == PASSIVE_LEVEL) {
            (VOID)KeWaitForSingleObject(
                threadObj, Executive, KernelMode, FALSE, NULL);
        }
        ObDereferenceObject(threadObj);
    }

    KeAcquireSpinLock(&Adapter->HwQueueRingLock, &oldIrql);
    ring = Adapter->HwQueueRing;
    Adapter->HwQueueRing = NULL;
    Adapter->HwQueueRingHead = 0u;
    Adapter->HwQueueRingTail = 0u;
    Adapter->HwQueueRingCount = 0u;
    KeReleaseSpinLock(&Adapter->HwQueueRingLock, oldIrql);

    if (ring != NULL) {
        for (i = 0u; i < AGXW_HWQ_RING_CAPACITY; i++) {
            if (ring[i].HeapPriv != NULL) {
                ExFreePoolWithTag(ring[i].HeapPriv, AGXW_HWQ_PRIV_POOL_TAG);
                ring[i].HeapPriv = NULL;
            }
        }
        ExFreePoolWithTag(ring, AGXW_HWQ_RING_POOL_TAG);
    }
}

VOID AgxwHwQueueNotifyMonitoredFencePassive(
    _Inout_ PAGXW_ADAPTER Adapter,
    _In_ UINT NodeOrdinal)
{
    ULONG syncTry;
    NTSTATUS status = STATUS_UNSUCCESSFUL;

    if (Adapter == NULL || KeGetCurrentIrql() != PASSIVE_LEVEL)
        return;
    for (syncTry = 0u; ; syncTry++) {
        status = AgxwCompletionNotifyMonitoredFence(Adapter, NodeOrdinal, 0u);
        if (status != STATUS_DEVICE_BUSY || syncTry >= 32u ||
            Adapter->Stopping || Adapter->PnpRetainedStop ||
            !Adapter->Started) {
            break;
        }
        (VOID)InterlockedIncrement(&Adapter->HwQueueNotifyRetryCount);
        KeStallExecutionProcessor(15u);
    }
    if (status == STATUS_DEVICE_BUSY) {
        for (syncTry = 0u; syncTry < 25u; syncTry++) {
            LARGE_INTEGER delay;
            if (Adapter->Stopping || Adapter->PnpRetainedStop ||
                !Adapter->Started) {
                break;
            }
            (VOID)InterlockedIncrement(&Adapter->HwQueueNotifyRetryCount);
            delay.QuadPart = -1000LL; /* 100 us */
            (VOID)KeDelayExecutionThread(KernelMode, FALSE, &delay);
            status = AgxwCompletionNotifyMonitoredFence(
                Adapter, NodeOrdinal, 0u);
            if (status != STATUS_DEVICE_BUSY)
                break;
        }
    }
    if (!NT_SUCCESS(status)) {
        (VOID)InterlockedIncrement(&Adapter->HwQueueNotifyFailCount);
        (VOID)InterlockedExchange(&Adapter->HwQueueDiagDirty, 1);
    }
    (VOID)AgxwCompletionQueueDpc(Adapter);
}

VOID AgxwHwSchedPublishDiag(_Inout_ PAGXW_ADAPTER Adapter, _In_ BOOLEAN Force)
{
    LARGE_INTEGER freq;
    LARGE_INTEGER now;

    if (Adapter == NULL || KeGetCurrentIrql() != PASSIVE_LEVEL)
        return;
    now = KeQueryPerformanceCounter(&freq);
    if (!Force && freq.QuadPart > 0) {
        LONGLONG minDelta = freq.QuadPart * 2; /* 2 s throttle */
        if (Adapter->HwQueueDiagLastTick != 0 &&
            (now.QuadPart - Adapter->HwQueueDiagLastTick) < minDelta) {
            return;
        }
    }
    Adapter->HwQueueDiagLastTick = now.QuadPart;
    (VOID)AppleDisplayWriteDiagValue(
        &Adapter->Display, L"AgxDiagHwSchEnabled",
        Adapter->HwSchEnabled ? 1u : 0u, FALSE);
    (VOID)AppleDisplayWriteDiagValue(
        &Adapter->Display, L"AgxDiagHwQueueCreate",
        (ULONG)InterlockedCompareExchange(&Adapter->HwQueueCreateCount, 0, 0),
        FALSE);
    (VOID)AppleDisplayWriteDiagValue(
        &Adapter->Display, L"AgxDiagHwQueueActive",
        (ULONG)InterlockedCompareExchange(&Adapter->HwQueueActiveCount, 0, 0),
        FALSE);
    (VOID)AppleDisplayWriteDiagValue(
        &Adapter->Display, L"AgxDiagHwQueueSubmit",
        (ULONG)InterlockedCompareExchange(&Adapter->HwQueueSubmitCount, 0, 0),
        FALSE);
    (VOID)AppleDisplayWriteDiagValue(
        &Adapter->Display, L"AgxDiagHwQueueFenceSig",
        (ULONG)InterlockedCompareExchange(&Adapter->HwQueueFenceSignalCount, 0, 0),
        FALSE);
    (VOID)AppleDisplayWriteDiagValue(
        &Adapter->Display, L"AgxDiagHwSigMonFence",
        (ULONG)InterlockedCompareExchange(&Adapter->SignalMonitoredFenceCount, 0, 0),
        FALSE);
    (VOID)AppleDisplayWriteDiagValue(
        &Adapter->Display, L"AgxDiagHwPresent",
        (ULONG)InterlockedCompareExchange(&Adapter->PresentToHwQueueCount, 0, 0),
        FALSE);
    (VOID)AppleDisplayWriteDiagValue(
        &Adapter->Display, L"AgxDiagHwSetupBands",
        (ULONG)InterlockedCompareExchange(&Adapter->SetupPriorityBandsCount, 0, 0),
        FALSE);
    (VOID)AppleDisplayWriteDiagValue(
        &Adapter->Display, L"AgxDiagHwSchedLog",
        (ULONG)InterlockedCompareExchange(&Adapter->SetSchedLogCount, 0, 0),
        FALSE);
    (VOID)AppleDisplayWriteDiagValue(
        &Adapter->Display, L"AgxDiagHwSuspendCtx",
        (ULONG)InterlockedCompareExchange(&Adapter->SuspendContextCount, 0, 0),
        FALSE);
    (VOID)AppleDisplayWriteDiagValue(
        &Adapter->Display, L"AgxDiagHwResumeCtx",
        (ULONG)InterlockedCompareExchange(&Adapter->ResumeContextCount, 0, 0),
        FALSE);
    (VOID)AppleDisplayWriteDiagValue(
        &Adapter->Display, L"AgxDiagHwFocusPresent",
        (ULONG)InterlockedCompareExchange(&Adapter->NotifyFocusPresentCount, 0, 0),
        FALSE);
    (VOID)AppleDisplayWriteDiagValue(
        &Adapter->Display, L"AgxDiagHwResetEng",
        (ULONG)InterlockedCompareExchange(&Adapter->ResetHwEngineCount, 0, 0),
        FALSE);
    (VOID)AppleDisplayWriteDiagValue(
        &Adapter->Display, L"AgxDiagHwResumeEng",
        (ULONG)InterlockedCompareExchange(&Adapter->ResumeHwEngineCount, 0, 0),
        FALSE);
    (VOID)AppleDisplayWriteDiagValue(
        &Adapter->Display, L"AgxDiagHwDispatchIrql",
        (ULONG)InterlockedCompareExchange(&Adapter->HwQueueDispatchIrqlCount, 0, 0),
        FALSE);
    (VOID)AppleDisplayWriteDiagValue(
        &Adapter->Display, L"AgxDiagHwPathA",
        (ULONG)InterlockedCompareExchange(&Adapter->HwQueuePathACount, 0, 0),
        FALSE);
    (VOID)AppleDisplayWriteDiagValue(
        &Adapter->Display, L"AgxDiagHwPathB",
        (ULONG)InterlockedCompareExchange(&Adapter->HwQueuePathBCount, 0, 0),
        FALSE);
    (VOID)AppleDisplayWriteDiagValue(
        &Adapter->Display, L"AgxDiagHwRingFull",
        (ULONG)InterlockedCompareExchange(&Adapter->HwQueueRingFullCount, 0, 0),
        FALSE);
    (VOID)AppleDisplayWriteDiagValue(
        &Adapter->Display, L"AgxDiagHwNotifyRetry",
        (ULONG)InterlockedCompareExchange(&Adapter->HwQueueNotifyRetryCount, 0, 0),
        FALSE);
    (VOID)AppleDisplayWriteDiagValue(
        &Adapter->Display, L"AgxDiagHwNotifyFail",
        (ULONG)InterlockedCompareExchange(&Adapter->HwQueueNotifyFailCount, 0, 0),
        FALSE);
    (VOID)AppleDisplayWriteDiagValue(
        &Adapter->Display, L"AgxDiagHwQueueRefused",
        (ULONG)InterlockedCompareExchange(&Adapter->HwQueueRefusedCount, 0, 0),
        FALSE);
    (VOID)AppleDisplayWriteDiagValue(
        &Adapter->Display, L"AgxDiagHwSuspendWaits",
        (ULONG)InterlockedCompareExchange(&Adapter->SuspendContextWaitCount, 0, 0),
        FALSE);
    (VOID)AppleDisplayWriteDiagValue(
        &Adapter->Display, L"AgxDiagHwSuspendTimeouts",
        (ULONG)InterlockedCompareExchange(&Adapter->SuspendContextTimeoutCount, 0, 0),
        FALSE);
    (VOID)AppleDisplayWriteDiagValue(
        &Adapter->Display, L"AgxDiagHwAbandonTags",
        (ULONG)InterlockedCompareExchange(&Adapter->HwQueueAbandonCount, 0, 0),
        Force);
}

VOID AgxwHwSchedLogContextState(
    _Inout_ PAGXW_ADAPTER Adapter,
    _In_ UINT NodeOrdinal,
    _In_ HANDLE hKmdContext,
    _In_ DXGK_SCHEDULING_LOG_CONTEXT_STATE NewState)
{
    PAGXW_SCHEDULING_LOG_STATE log;
    KIRQL oldIrql;
    BOOLEAN raiseIrq = FALSE;

    if (Adapter == NULL || NodeOrdinal >= AGXW_NODE_COUNT || hKmdContext == NULL)
        return;
    log = &Adapter->SchedulingLog[NodeOrdinal];
    KeAcquireSpinLock(&log->Lock, &oldIrql);
    if (log->BufferCpuVa != NULL && log->NumberOfEntries != 0u) {
        DXGK_SCHEDULING_LOG_BUFFER *buf = log->BufferCpuVa;
        UINT32 idx = buf->Header.FirstFreeEntryIndex;
        UINT32 wrap = buf->Header.WraparoundCount;
        DXGK_SCHEDULING_LOG_ENTRY *entry;

        if (idx >= log->NumberOfEntries)
            idx = 0u;
        entry = &buf->Entries[idx];
        entry->GpuTimeStamp = (UINT64)KeQueryPerformanceCounter(NULL).QuadPart;
        entry->OperationType = DXGK_SCHEDULING_LOG_OPERATION_CONTEXT_STATE_CHANGE;
        entry->ReservedOperationTypeBits = 0u;
        entry->ContextStateChange.hKmdContext = hKmdContext;
        entry->ContextStateChange.newContextState = NewState;
        if (idx == log->InterruptEntry)
            raiseIrq = TRUE;
        idx++;
        if (idx >= log->NumberOfEntries) {
            idx = 0u;
            wrap++;
        }
        KeMemoryBarrier();
        buf->Header.FirstFreeEntryIndex = idx;
        buf->Header.WraparoundCount = wrap;
    }
    KeReleaseSpinLock(&log->Lock, oldIrql);
    if (raiseIrq && KeGetCurrentIrql() == PASSIVE_LEVEL) {
        (VOID)AgxwCompletionNotifySchedLog(Adapter, NodeOrdinal, 0u);
    }
}

VOID AgxwHwQueueWriteFenceMonotonic(
    _Inout_opt_ PVOID FenceCpuVa,
    _In_ UINT64 FenceId)
{
    volatile LONG64 *ptr = (volatile LONG64 *)FenceCpuVa;

    if (ptr == NULL)
        return;
    for (;;) {
        LONG64 cur = InterlockedCompareExchange64(ptr, 0, 0);
        if ((UINT64)cur >= FenceId)
            break;
        if (InterlockedCompareExchange64(ptr, (LONG64)FenceId, cur) == cur)
            break;
    }
}

BOOLEAN AgxwHwQueueHasTag(
    _Inout_ PAGXW_ADAPTER Adapter,
    _In_ UINT32 FenceId)
{
    KIRQL oldIrql;
    UINT slot;
    BOOLEAN found = FALSE;

    if (Adapter == NULL || !Adapter->HwSchEnabled || FenceId == 0u)
        return FALSE;
    slot = FenceId & (AGXW_HWQ_FENCE_TAG_SLOTS - 1u);
    KeAcquireSpinLock(&Adapter->HwQueueTagLock, &oldIrql);
    if (Adapter->HwQueueFenceTags[slot].Active &&
        Adapter->HwQueueFenceTags[slot].FenceId == FenceId) {
        found = TRUE;
    }
    KeReleaseSpinLock(&Adapter->HwQueueTagLock, oldIrql);
    return found;
}

BOOLEAN AgxwHwQueueTagInsert(
    _Inout_ PAGXW_ADAPTER Adapter,
    _In_ UINT32 FenceId,
    _In_ PAGXW_HWQUEUE HwQueue,
    _In_ UINT64 ProgressFenceId,
    _In_opt_ PVOID ProgressFenceCpuVa,
    _In_ UINT NodeOrdinal)
{
    KIRQL oldIrql;
    UINT slot;
    BOOLEAN inserted = FALSE;

    if (Adapter == NULL || HwQueue == NULL || FenceId == 0u)
        return FALSE;
    slot = FenceId & (AGXW_HWQ_FENCE_TAG_SLOTS - 1u);
    KeAcquireSpinLock(&Adapter->HwQueueTagLock, &oldIrql);
    if (!Adapter->HwQueueFenceTags[slot].Active) {
        Adapter->HwQueueFenceTags[slot].FenceId = FenceId;
        Adapter->HwQueueFenceTags[slot].Active = TRUE;
        Adapter->HwQueueFenceTags[slot].HwQueue = HwQueue;
        Adapter->HwQueueFenceTags[slot].ProgressFenceId = ProgressFenceId;
        Adapter->HwQueueFenceTags[slot].ProgressFenceCpuVa = ProgressFenceCpuVa;
        Adapter->HwQueueFenceTags[slot].NodeOrdinal = NodeOrdinal;
        inserted = TRUE;
    }
    KeReleaseSpinLock(&Adapter->HwQueueTagLock, oldIrql);
    return inserted;
}

BOOLEAN AgxwHwQueueTagRemove(
    _Inout_ PAGXW_ADAPTER Adapter,
    _In_ UINT32 FenceId,
    _Out_opt_ AGXW_HWQ_COMPLETION_TAG *OutTag)
{
    KIRQL oldIrql;
    UINT slot;
    BOOLEAN removed = FALSE;

    if (OutTag != NULL)
        RtlZeroMemory(OutTag, sizeof(*OutTag));
    if (Adapter == NULL || FenceId == 0u)
        return FALSE;
    slot = FenceId & (AGXW_HWQ_FENCE_TAG_SLOTS - 1u);
    KeAcquireSpinLock(&Adapter->HwQueueTagLock, &oldIrql);
    if (Adapter->HwQueueFenceTags[slot].Active &&
        Adapter->HwQueueFenceTags[slot].FenceId == FenceId) {
        if (OutTag != NULL)
            *OutTag = Adapter->HwQueueFenceTags[slot];
        Adapter->HwQueueFenceTags[slot].Active = FALSE;
        Adapter->HwQueueFenceTags[slot].HwQueue = NULL;
        removed = TRUE;
    }
    KeReleaseSpinLock(&Adapter->HwQueueTagLock, oldIrql);
    return removed;
}

static VOID AgxwHwQueueFlushPendingLocked(
    _Inout_ PAGXW_HWQUEUE HwQueue,
    _In_ UINT64 UpToProgressFenceId)
{
    UINT i;

    for (i = 0u; i < AGXW_HWQUEUE_MAX_PENDING_SIGNALS; i++) {
        if (HwQueue->PendingSignals[i].Active &&
            (HwQueue->PendingSignals[i].AttachToNextSubmit ||
             HwQueue->PendingSignals[i].AfterProgressFenceId <= UpToProgressFenceId)) {
            AgxwHwQueueWriteFenceMonotonic(
                HwQueue->PendingSignals[i].SignalCpuVa,
                HwQueue->PendingSignals[i].SignalValue);
            HwQueue->PendingSignals[i].Active = FALSE;
        }
    }
}

VOID AgxwContextGpuActiveDec(_Inout_ PAGXW_CONTEXT Context)
{
    LONG cur;
    LONG next;

    if (Context == NULL)
        return;
    for (;;) {
        cur = InterlockedCompareExchange(&Context->HwQueueGpuActiveCount, 0, 0);
        next = (cur > 0) ? (cur - 1) : 0;
        if (InterlockedCompareExchange(
                &Context->HwQueueGpuActiveCount, next, cur) == cur) {
            break;
        }
    }
}

VOID AgxwHwQueueAbandonAllTags(_Inout_ PAGXW_ADAPTER Adapter)
{
    AGXW_HWQ_COMPLETION_TAG batch[16];
    UINT startIdx = 0u;

    if (Adapter == NULL)
        return;
    while (startIdx < AGXW_HWQ_FENCE_TAG_SLOTS) {
        KIRQL oldIrql;
        UINT count = 0u;
        UINT j;

        KeAcquireSpinLock(&Adapter->HwQueueTagLock, &oldIrql);
        while (startIdx < AGXW_HWQ_FENCE_TAG_SLOTS && count < RTL_NUMBER_OF(batch)) {
            if (Adapter->HwQueueFenceTags[startIdx].Active) {
                batch[count++] = Adapter->HwQueueFenceTags[startIdx];
                Adapter->HwQueueFenceTags[startIdx].Active = FALSE;
                Adapter->HwQueueFenceTags[startIdx].HwQueue = NULL;
            }
            startIdx++;
        }
        KeReleaseSpinLock(&Adapter->HwQueueTagLock, oldIrql);

        for (j = 0u; j < count; j++) {
            PAGXW_HWQUEUE hwq = batch[j].HwQueue;
            KIRQL pIrql;

            AgxwHwQueueWriteFenceMonotonic(
                batch[j].ProgressFenceCpuVa != NULL
                    ? batch[j].ProgressFenceCpuVa
                    : (hwq != NULL ? hwq->LastWritableFenceCpuVa : NULL),
                batch[j].ProgressFenceId);
            if (hwq != NULL && hwq->Magic == AGXW_HWQUEUE_MAGIC) {
                KeAcquireSpinLock(&hwq->PendingLock, &pIrql);
                if (batch[j].ProgressFenceId > hwq->LastSignaledFenceId)
                    hwq->LastSignaledFenceId = batch[j].ProgressFenceId;
                AgxwHwQueueFlushPendingLocked(hwq, hwq->LastSignaledFenceId);
                KeReleaseSpinLock(&hwq->PendingLock, pIrql);
                if (hwq->Context != NULL &&
                    hwq->Context->Magic == AGXW_CONTEXT_MAGIC) {
                    AgxwContextGpuActiveDec(hwq->Context);
                }
                (VOID)InterlockedDecrement(&hwq->InFlightCount);
            }
            (VOID)InterlockedIncrement(&Adapter->HwQueueFenceSignalCount);
            (VOID)InterlockedIncrement(&Adapter->HwQueueAbandonCount);
            (VOID)InterlockedExchange(&Adapter->HwQueueDiagDirty, 1);
        }
    }
}

VOID AgxwHwQueueCompleteTag(
    _Inout_ PAGXW_ADAPTER Adapter,
    _In_ const AGXW_HWQ_COMPLETION_TAG *Tag,
    _In_ BOOLEAN NotifyInterrupt)
{
    PAGXW_HWQUEUE hwq;
    KIRQL oldIrql;

    if (Adapter == NULL || Tag == NULL)
        return;
    hwq = Tag->HwQueue;
    /* NEVER write ReadOnlyProgressFenceCpuVa (from CreateHwQueue). */
    AgxwHwQueueWriteFenceMonotonic(
        Tag->ProgressFenceCpuVa != NULL
            ? Tag->ProgressFenceCpuVa
            : (hwq != NULL ? hwq->LastWritableFenceCpuVa : NULL),
        Tag->ProgressFenceId);
    if (hwq != NULL && hwq->Magic == AGXW_HWQUEUE_MAGIC) {
        KeAcquireSpinLock(&hwq->PendingLock, &oldIrql);
        if (Tag->ProgressFenceId > hwq->LastSignaledFenceId)
            hwq->LastSignaledFenceId = Tag->ProgressFenceId;
        AgxwHwQueueFlushPendingLocked(hwq, hwq->LastSignaledFenceId);
        KeReleaseSpinLock(&hwq->PendingLock, oldIrql);
        if (hwq->Context != NULL &&
            hwq->Context->Magic == AGXW_CONTEXT_MAGIC) {
            AgxwContextGpuActiveDec(hwq->Context);
            AgxwHwSchedLogContextState(
                Adapter, Tag->NodeOrdinal, (HANDLE)hwq->Context,
                DXGK_SCHEDULING_LOG_CONTEXT_STATE_IDLE);
        }
        (VOID)InterlockedDecrement(&hwq->InFlightCount);
    }
    (VOID)InterlockedIncrement(&Adapter->HwQueueFenceSignalCount);
    (VOID)InterlockedExchange(&Adapter->HwQueueDiagDirty, 1);
    if (NotifyInterrupt) {
        AgxwHwQueueNotifyMonitoredFencePassive(Adapter, Tag->NodeOrdinal);
    }
}

VOID AgxwHwQueueSignalFences(
    _Inout_ PAGXW_ADAPTER Adapter,
    _Inout_ PAGXW_HWQUEUE HwQueue,
    _In_ UINT64 ProgressFenceId,
    _In_opt_ PVOID ProgressFenceCpuVa,
    _In_ UINT NodeOrdinal)
{
    KIRQL oldIrql;

    if (Adapter == NULL || HwQueue == NULL)
        return;
    /* NEVER write ReadOnlyProgressFenceCpuVa (from CreateHwQueue). */
    AgxwHwQueueWriteFenceMonotonic(
        ProgressFenceCpuVa != NULL
            ? ProgressFenceCpuVa
            : HwQueue->LastWritableFenceCpuVa,
        ProgressFenceId);
    KeAcquireSpinLock(&HwQueue->PendingLock, &oldIrql);
    if (ProgressFenceId > HwQueue->LastSignaledFenceId)
        HwQueue->LastSignaledFenceId = ProgressFenceId;
    AgxwHwQueueFlushPendingLocked(HwQueue, HwQueue->LastSignaledFenceId);
    KeReleaseSpinLock(&HwQueue->PendingLock, oldIrql);
    (VOID)InterlockedIncrement(&Adapter->HwQueueFenceSignalCount);
    (VOID)InterlockedExchange(&Adapter->HwQueueDiagDirty, 1);
    AgxwHwQueueNotifyMonitoredFencePassive(Adapter, NodeOrdinal);
}

/* Stage-1 HwContext DDIs remain unsupported; Stage-2 uses DxgkDdiCreateContext. */
_Use_decl_annotations_
NTSTATUS AgxwCreateHwContext(
    CONST HANDLE hDevice,
    DXGKARG_CREATEHWCONTEXT *Args)
{
    UNREFERENCED_PARAMETER(hDevice);
    UNREFERENCED_PARAMETER(Args);
    return STATUS_NOT_SUPPORTED;
}

_Use_decl_annotations_
NTSTATUS AgxwDestroyHwContext(CONST HANDLE hHwContext)
{
    UNREFERENCED_PARAMETER(hHwContext);
    return STATUS_NOT_SUPPORTED;
}

_Use_decl_annotations_
NTSTATUS AgxwSwitchToHwContextList(
    CONST HANDLE hAdapter,
    CONST DXGKARG_SWITCHTOHWCONTEXTLIST *Args)
{
    UNREFERENCED_PARAMETER(hAdapter);
    UNREFERENCED_PARAMETER(Args);
    return STATUS_NOT_SUPPORTED;
}

_Use_decl_annotations_
NTSTATUS AgxwCreateHwQueue(
    CONST HANDLE hHwContext,
    DXGKARG_CREATEHWQUEUE *Args)
{
    PAGXW_CONTEXT context = (PAGXW_CONTEXT)hHwContext;
    PAGXW_ADAPTER adapter;
    PAGXW_HWQUEUE hwq;

    if (context == NULL || Args == NULL ||
        context->Magic != AGXW_CONTEXT_MAGIC ||
        context->Adapter == NULL) {
        return STATUS_INVALID_HANDLE;
    }
    adapter = context->Adapter;
    if (!adapter->HwSchEnabled)
        return STATUS_NOT_SUPPORTED;

    hwq = (PAGXW_HWQUEUE)ExAllocatePool2(
        POOL_FLAG_NON_PAGED, sizeof(*hwq), AGXW_HWQUEUE_POOL_TAG);
    if (hwq == NULL)
        return STATUS_NO_MEMORY;

    RtlZeroMemory(hwq, sizeof(*hwq));
    hwq->Magic = AGXW_HWQUEUE_MAGIC;
    hwq->Adapter = adapter;
    hwq->Context = context;
    hwq->RuntimeHandle = Args->hHwQueue;
    hwq->ProgressFenceHandle = Args->hHwQueueProgressFence;
    hwq->ReadOnlyProgressFenceCpuVa = Args->HwQueueProgressFenceCPUVirtualAddress;
    hwq->LastWritableFenceCpuVa = NULL;
    hwq->ProgressFenceGpuVa = (UINT64)Args->HwQueueProgressFenceGPUVirtualAddress;
    hwq->Flags = Args->Flags;
    KeInitializeSpinLock(&hwq->PendingLock);

    (VOID)InterlockedIncrement(&context->HwQueueCount);
    (VOID)InterlockedIncrement(&adapter->HwQueueActiveCount);
    (VOID)InterlockedIncrement(&adapter->HwQueueCreateCount);
    (VOID)InterlockedExchange(&adapter->HwQueueDiagDirty, 1);

    Args->hHwQueue = hwq;
    return STATUS_SUCCESS;
}

_Use_decl_annotations_
NTSTATUS AgxwDestroyHwQueue(CONST HANDLE hHwQueue)
{
    PAGXW_HWQUEUE hwq = (PAGXW_HWQUEUE)hHwQueue;
    PAGXW_ADAPTER adapter;
    PAGXW_CONTEXT context;
    ULONG waitedMs = 0u;
    KIRQL oldIrql;
    UINT i;

    if (hwq == NULL || hwq->Magic != AGXW_HWQUEUE_MAGIC ||
        hwq->Adapter == NULL) {
        return STATUS_INVALID_HANDLE;
    }
    adapter = hwq->Adapter;
    context = hwq->Context;
    hwq->Destroying = TRUE;
    KeSetEvent(&adapter->HwQueueWorkerWakeEvent, IO_NO_INCREMENT, FALSE);

    while (InterlockedCompareExchange(&hwq->InFlightCount, 0, 0) > 0 &&
           waitedMs < 2000u && KeGetCurrentIrql() == PASSIVE_LEVEL &&
           !adapter->Stopping && !adapter->PnpRetainedStop &&
           InterlockedCompareExchange(&adapter->AdapterWedged, 0, 0) == 0 &&
           InterlockedCompareExchange(&adapter->CompletionPoisoned, 0, 0) == 0) {
        LARGE_INTEGER delay;
        delay.QuadPart = -10000LL; /* 1 ms */
        (VOID)KeDelayExecutionThread(KernelMode, FALSE, &delay);
        waitedMs++;
    }

    for (;;) {
        PVOID freePrivs[16];
        UINT freeCount = 0u;
        UINT j;

        KeAcquireSpinLock(&adapter->HwQueueRingLock, &oldIrql);
        if (adapter->HwQueueRing != NULL && adapter->HwQueueRingCount != 0u) {
            UINT count = adapter->HwQueueRingCount;
            UINT head = adapter->HwQueueRingHead;
            UINT mask = AGXW_HWQ_RING_CAPACITY - 1u;
            UINT writePos = 0u;
            UINT scan;

            for (scan = 0u; scan < count; scan++) {
                UINT src = (head + scan) & mask;
                if (adapter->HwQueueRing[src].HwQueue == hwq &&
                    freeCount < RTL_NUMBER_OF(freePrivs)) {
                    if (adapter->HwQueueRing[src].HeapPriv != NULL) {
                        freePrivs[freeCount++] = adapter->HwQueueRing[src].HeapPriv;
                        adapter->HwQueueRing[src].HeapPriv = NULL;
                    }
                    adapter->HwQueueRing[src].HwQueue = NULL;
                    continue;
                }
                if (writePos != scan) {
                    UINT dst = (head + writePos) & mask;
                    adapter->HwQueueRing[dst] = adapter->HwQueueRing[src];
                    adapter->HwQueueRing[src].HeapPriv = NULL;
                    adapter->HwQueueRing[src].HwQueue = NULL;
                }
                writePos++;
            }
            adapter->HwQueueRingCount = writePos;
            adapter->HwQueueRingTail = (head + writePos) & mask;
        }
        KeReleaseSpinLock(&adapter->HwQueueRingLock, oldIrql);

        for (j = 0u; j < freeCount; j++) {
            ExFreePoolWithTag(freePrivs[j], AGXW_HWQ_PRIV_POOL_TAG);
        }
        if (freeCount < RTL_NUMBER_OF(freePrivs))
            break;
    }

    {
        UINT clearedTags = 0u;
        UINT j;

        KeAcquireSpinLock(&adapter->HwQueueTagLock, &oldIrql);
        for (i = 0u; i < AGXW_HWQ_FENCE_TAG_SLOTS; i++) {
            if (adapter->HwQueueFenceTags[i].Active &&
                adapter->HwQueueFenceTags[i].HwQueue == hwq) {
                adapter->HwQueueFenceTags[i].Active = FALSE;
                adapter->HwQueueFenceTags[i].HwQueue = NULL;
                clearedTags++;
            }
        }
        KeReleaseSpinLock(&adapter->HwQueueTagLock, oldIrql);

        if (context != NULL && context->Magic == AGXW_CONTEXT_MAGIC) {
            for (j = 0u; j < clearedTags; j++) {
                AgxwContextGpuActiveDec(context);
            }
        }
    }

    KeAcquireSpinLock(&hwq->PendingLock, &oldIrql);
    for (i = 0u; i < AGXW_HWQUEUE_MAX_PENDING_SIGNALS; i++) {
        if (hwq->PendingSignals[i].Active) {
            AgxwHwQueueWriteFenceMonotonic(
                hwq->PendingSignals[i].SignalCpuVa,
                hwq->PendingSignals[i].SignalValue);
            hwq->PendingSignals[i].Active = FALSE;
        }
    }
    KeReleaseSpinLock(&hwq->PendingLock, oldIrql);

    if (context != NULL && context->Magic == AGXW_CONTEXT_MAGIC)
        (VOID)InterlockedDecrement(&context->HwQueueCount);
    (VOID)InterlockedDecrement(&adapter->HwQueueActiveCount);
    (VOID)InterlockedExchange(&adapter->HwQueueDiagDirty, 1);

    hwq->Magic = 0u;
    hwq->Adapter = NULL;
    hwq->Context = NULL;
    ExFreePoolWithTag(hwq, AGXW_HWQUEUE_POOL_TAG);
    return STATUS_SUCCESS;
}

_Use_decl_annotations_
NTSTATUS AgxwSubmitCommandToHwQueue(
    CONST HANDLE hAdapter,
    CONST DXGKARG_SUBMITCOMMANDTOHWQUEUE *Args)
{
    return AgxwSubmitCommandToHwQueueImpl(hAdapter, Args);
}

_Use_decl_annotations_
NTSTATUS AgxwResetHwEngine(
    CONST HANDLE hAdapter,
    DXGKARG_RESETHWENGINE *Args)
{
    PAGXW_ADAPTER adapter = (PAGXW_ADAPTER)hAdapter;

    if (adapter == NULL || Args == NULL)
        return STATUS_INVALID_PARAMETER;
    if (Args->NodeOrdinal >= AGXW_NODE_COUNT)
        return STATUS_INVALID_PARAMETER;
    (VOID)InterlockedIncrement(&adapter->ResetHwEngineCount);
    AgxwHwQueueAbandonAllTags(adapter);
    (VOID)InterlockedExchange(&adapter->HwQueueDiagDirty, 1);
    return STATUS_SUCCESS;
}

_Use_decl_annotations_
NTSTATUS AgxwResumeHwEngine(
    CONST HANDLE hAdapter,
    DXGKARG_RESUMEHWENGINE *Args)
{
    PAGXW_ADAPTER adapter = (PAGXW_ADAPTER)hAdapter;

    if (adapter == NULL || Args == NULL)
        return STATUS_INVALID_PARAMETER;
    if (Args->NodeOrdinal >= AGXW_NODE_COUNT)
        return STATUS_INVALID_PARAMETER;
    (VOID)InterlockedIncrement(&adapter->ResumeHwEngineCount);
    (VOID)InterlockedExchange(&adapter->HwQueueDiagDirty, 1);
    return STATUS_SUCCESS;
}

_Use_decl_annotations_
NTSTATUS AgxwSetSchedulingLogBuffer(
    CONST HANDLE hAdapter,
    CONST DXGKARG_SETSCHEDULINGLOGBUFFER *Args)
{
    PAGXW_ADAPTER adapter = (PAGXW_ADAPTER)hAdapter;
    PAGXW_SCHEDULING_LOG_STATE log;
    KIRQL oldIrql;

    if (adapter == NULL || Args == NULL ||
        Args->NodeOrdinal >= AGXW_NODE_COUNT) {
        return STATUS_INVALID_PARAMETER;
    }
    log = &adapter->SchedulingLog[Args->NodeOrdinal];
    KeAcquireSpinLock(&log->Lock, &oldIrql);
    log->BufferCpuVa = Args->LogBufferCpuVa;
    log->BufferGpuVa = (UINT64)Args->LogBufferGpuVa;
    log->NumberOfEntries = Args->NumberOfEntries;
    log->InterruptEntry = Args->InterruptEntry;
    KeReleaseSpinLock(&log->Lock, oldIrql);

    (VOID)InterlockedIncrement(&adapter->SetSchedLogCount);
    (VOID)InterlockedExchange(&adapter->HwQueueDiagDirty, 1);
    return STATUS_SUCCESS;
}

_Use_decl_annotations_
NTSTATUS AgxwSetupPriorityBands(
    CONST HANDLE hAdapter,
    CONST DXGKARG_SETUPPRIORITYBANDS *Args)
{
    PAGXW_ADAPTER adapter = (PAGXW_ADAPTER)hAdapter;

    if (adapter == NULL || Args == NULL)
        return STATUS_INVALID_PARAMETER;
    adapter->PriorityBands = *Args;
    (VOID)InterlockedIncrement(&adapter->SetupPriorityBandsCount);
    (VOID)InterlockedExchange(&adapter->HwQueueDiagDirty, 1);
    return STATUS_SUCCESS;
}

_Use_decl_annotations_
NTSTATUS AgxwNotifyFocusPresent(CONST HANDLE hAdapter)
{
    PAGXW_ADAPTER adapter = (PAGXW_ADAPTER)hAdapter;

    if (adapter == NULL)
        return STATUS_INVALID_PARAMETER;
    (VOID)InterlockedIncrement(&adapter->NotifyFocusPresentCount);
    return STATUS_SUCCESS;
}

_Use_decl_annotations_
NTSTATUS AgxwSetContextSchedulingProperties(
    CONST HANDLE hAdapter,
    CONST DXGKARG_SETCONTEXTSCHEDULINGPROPERTIES *Args)
{
    PAGXW_ADAPTER adapter = (PAGXW_ADAPTER)hAdapter;
    PAGXW_CONTEXT context;

    if (adapter == NULL || Args == NULL || Args->hContext == NULL)
        return STATUS_INVALID_PARAMETER;
    context = (PAGXW_CONTEXT)Args->hContext;
    if (context->Magic != AGXW_CONTEXT_MAGIC || context->Adapter != adapter)
        return STATUS_INVALID_HANDLE;

    context->PriorityBand = Args->priorityBand;
    context->RealtimeBandPriorityLevel = Args->realtimeBandPriorityLevel;
    context->InProcessPriority = Args->inProcessPriority;
    context->Quantum = Args->quantum;
    context->GracePeriodSamePriority = Args->gracePeriodSamePriority;
    context->GracePeriodLowerPriority = Args->gracePeriodLowerPriority;
    return STATUS_SUCCESS;
}

_Use_decl_annotations_
NTSTATUS AgxwSuspendContext(
    CONST HANDLE hAdapter,
    CONST DXGKARG_SUSPENDCONTEXT *Args)
{
    PAGXW_ADAPTER adapter = (PAGXW_ADAPTER)hAdapter;
    PAGXW_CONTEXT context;
    KIRQL oldIrql;

    if (adapter == NULL || Args == NULL || Args->hContext == NULL)
        return STATUS_INVALID_PARAMETER;
    context = (PAGXW_CONTEXT)Args->hContext;
    if (context->Magic != AGXW_CONTEXT_MAGIC || context->Adapter != adapter)
        return STATUS_INVALID_HANDLE;

    KeAcquireSpinLock(&adapter->HwQueueRingLock, &oldIrql);
    context->Suspended = TRUE;
    (VOID)InterlockedExchange(&context->SuspendedFlag, 1);
    KeReleaseSpinLock(&adapter->HwQueueRingLock, oldIrql);

    (VOID)InterlockedIncrement(&adapter->SuspendContextCount);
    AgxwHwSchedLogContextState(
        adapter, context->NodeOrdinal, (HANDLE)context,
        DXGK_SCHEDULING_LOG_CONTEXT_STATE_IDLE);

    if (KeGetCurrentIrql() == PASSIVE_LEVEL &&
        InterlockedCompareExchange(&context->HwQueueGpuActiveCount, 0, 0) > 0) {
        ULONG i;
        LARGE_INTEGER delay;

        (VOID)InterlockedIncrement(&adapter->SuspendContextWaitCount);
        delay.QuadPart = -1000LL; /* 100 us */
        for (i = 0u; i < 20u; i++) {
            if (InterlockedCompareExchange(
                    &context->HwQueueGpuActiveCount, 0, 0) <= 0 ||
                adapter->Stopping || adapter->PnpRetainedStop ||
                InterlockedCompareExchange(&adapter->AdapterWedged, 0, 0) != 0 ||
                InterlockedCompareExchange(&adapter->CompletionPoisoned, 0, 0) != 0) {
                break;
            }
            (VOID)KeDelayExecutionThread(KernelMode, FALSE, &delay);
        }
        delay.QuadPart = -10000LL; /* 1 ms */
        for (i = 0u; i < 1500u; i++) {
            if (InterlockedCompareExchange(
                    &context->HwQueueGpuActiveCount, 0, 0) <= 0 ||
                adapter->Stopping || adapter->PnpRetainedStop ||
                InterlockedCompareExchange(&adapter->AdapterWedged, 0, 0) != 0 ||
                InterlockedCompareExchange(&adapter->CompletionPoisoned, 0, 0) != 0) {
                break;
            }
            (VOID)KeDelayExecutionThread(KernelMode, FALSE, &delay);
        }
        if (InterlockedCompareExchange(&context->HwQueueGpuActiveCount, 0, 0) > 0) {
            (VOID)InterlockedIncrement(&adapter->SuspendContextTimeoutCount);
        }
    }

    /* Returning STATUS_SUCCESS completes suspend synchronously in dxgmms2
     * (0x14003a708..0x14003a778); DXGK_INTERRUPT_SUSPEND_CONTEXT_COMPLETED
     * is only for STATUS_PENDING. */
    (VOID)InterlockedExchange(&adapter->HwQueueDiagDirty, 1);
    return STATUS_SUCCESS;
}

_Use_decl_annotations_
NTSTATUS AgxwResumeContext(
    CONST HANDLE hAdapter,
    CONST DXGKARG_RESUMECONTEXT *Args)
{
    PAGXW_ADAPTER adapter = (PAGXW_ADAPTER)hAdapter;
    PAGXW_CONTEXT context;
    KIRQL oldIrql;

    if (adapter == NULL || Args == NULL || Args->hContext == NULL)
        return STATUS_INVALID_PARAMETER;
    context = (PAGXW_CONTEXT)Args->hContext;
    if (context->Magic != AGXW_CONTEXT_MAGIC || context->Adapter != adapter)
        return STATUS_INVALID_HANDLE;

    KeAcquireSpinLock(&adapter->HwQueueRingLock, &oldIrql);
    context->Suspended = FALSE;
    (VOID)InterlockedExchange(&context->SuspendedFlag, 0);
    KeReleaseSpinLock(&adapter->HwQueueRingLock, oldIrql);
    KeSetEvent(&adapter->HwQueueWorkerWakeEvent, IO_NO_INCREMENT, FALSE);

    (VOID)InterlockedIncrement(&adapter->ResumeContextCount);
    AgxwHwSchedLogContextState(
        adapter, context->NodeOrdinal, (HANDLE)context,
        DXGK_SCHEDULING_LOG_CONTEXT_STATE_READY);
    return STATUS_SUCCESS;
}

_Use_decl_annotations_
NTSTATUS AgxwSignalMonitoredFence(
    CONST HANDLE hContext,
    DXGKARG_SIGNALMONITOREDFENCE *Args)
{
    PAGXW_CONTEXT context = (PAGXW_CONTEXT)hContext;
    PAGXW_ADAPTER adapter;
    PAGXW_HWQUEUE hwq = NULL;
    UINT nodeOrdinal = AGXW_NODE_3D;

    if (context == NULL || Args == NULL ||
        context->Magic != AGXW_CONTEXT_MAGIC ||
        context->Adapter == NULL) {
        return STATUS_INVALID_HANDLE;
    }
    adapter = context->Adapter;
    nodeOrdinal = context->NodeOrdinal;
    if (Args->hHwQueue != NULL) {
        hwq = (PAGXW_HWQUEUE)Args->hHwQueue;
        if (hwq->Magic != AGXW_HWQUEUE_MAGIC || hwq->Adapter != adapter)
            hwq = NULL;
    }

    (VOID)InterlockedIncrement(&adapter->SignalMonitoredFenceCount);
    if (hwq == NULL) {
        /* CPU-virtual paging/non-HwQueue fence: already finished synchronously. */
        AgxwHwQueueWriteFenceMonotonic(
            Args->MonitoredFenceCpuVa, Args->MonitoredFenceValue);
        AgxwHwQueueNotifyMonitoredFencePassive(adapter, nodeOrdinal);
    } else if ((Args->MonitoredFenceGpuVa != 0u &&
                Args->MonitoredFenceGpuVa == hwq->ProgressFenceGpuVa) ||
               Args->MonitoredFenceCpuVa == hwq->ReadOnlyProgressFenceCpuVa) {
        /* Kernel DMA-buffer builder called BEFORE SubmitCommandToHwQueue.
         * Cache writable CPU VA and leave pDmaBuffer intact so CDD/paging
         * runs and signals HwQueueProgressFenceCpuVa on completion. */
        if (Args->MonitoredFenceCpuVa != NULL)
            hwq->LastWritableFenceCpuVa = Args->MonitoredFenceCpuVa;
        (VOID)InterlockedExchange(&adapter->HwQueueDiagDirty, 1);
        return STATUS_SUCCESS;
    } else if (Args->MonitoredFenceCpuVa != NULL) {
        KIRQL oldIrql;
        BOOLEAN queued = FALSE;
        UINT i;

        KeAcquireSpinLock(&hwq->PendingLock, &oldIrql);
        for (i = 0u; i < AGXW_HWQUEUE_MAX_PENDING_SIGNALS; i++) {
            if (!hwq->PendingSignals[i].Active) {
                hwq->PendingSignals[i].AfterProgressFenceId =
                    hwq->LastSubmittedFenceId + 1u;
                hwq->PendingSignals[i].SignalValue = Args->MonitoredFenceValue;
                hwq->PendingSignals[i].SignalCpuVa = Args->MonitoredFenceCpuVa;
                hwq->PendingSignals[i].AttachToNextSubmit = TRUE;
                hwq->PendingSignals[i].Active = TRUE;
                queued = TRUE;
                break;
            }
        }
        KeReleaseSpinLock(&hwq->PendingLock, oldIrql);
        if (!queued) {
            AgxwHwQueueWriteFenceMonotonic(
                Args->MonitoredFenceCpuVa, Args->MonitoredFenceValue);
            (VOID)AgxwCompletionQueueDpc(adapter);
        }
    }
    (VOID)InterlockedExchange(&adapter->HwQueueDiagDirty, 1);
    return STATUS_SUCCESS;
}

_Use_decl_annotations_
NTSTATUS AgxwPresentToHwQueue(
    CONST HANDLE hHwQueue,
    DXGKARG_PRESENT *Args)
{
    PAGXW_HWQUEUE hwq = (PAGXW_HWQUEUE)hHwQueue;
    NTSTATUS status;

    if (hwq == NULL || Args == NULL || hwq->Magic != AGXW_HWQUEUE_MAGIC ||
        hwq->Adapter == NULL || hwq->Context == NULL) {
        return STATUS_INVALID_HANDLE;
    }
    (VOID)InterlockedIncrement(&hwq->Adapter->PresentToHwQueueCount);
    status = AgxwPresent((HANDLE)hwq->Context, Args);
    if (NT_SUCCESS(status))
        AgxwUnifiedNoteShown(hwq->Adapter);
    return status;
}

_Use_decl_annotations_
NTSTATUS AgxwCreatePeriodicFrameNotification(
    DXGKARG_CREATEPERIODICFRAMENOTIFICATION *Args)
{
    UNREFERENCED_PARAMETER(Args);
    return STATUS_NOT_SUPPORTED;
}

_Use_decl_annotations_
NTSTATUS AgxwDestroyPeriodicFrameNotification(
    CONST DXGKARG_DESTROYPERIODICFRAMENOTIFICATION *Args)
{
    UNREFERENCED_PARAMETER(Args);
    return STATUS_NOT_SUPPORTED;
}

#endif /* DXGKDDI_INTERFACE_VERSION_WDDM2_2 */
