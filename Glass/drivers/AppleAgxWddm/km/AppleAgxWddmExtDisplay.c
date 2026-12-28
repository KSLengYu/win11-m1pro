/* SPDX-License-Identifier: MIT */
/*
 * AppleAgxWddmExtDisplay.c -- Isolated VidPN Source 1 / Target 1 scanout pipe
 * bridging AppleAgxWddm GPU primaries zero-copy to \Device\AppleDisplayExt.
 *
 * Keeps internal disp0 (Source 0 / Target 0) completely untouched: its own
 * priority-16 worker thread, flip queue, 16-KiB DART surface cache, snapshot
 * fallback pool, and high-res VSync timer phase-locked to real D589 completions.
 */

#include "AppleAgxWddm.h"
#include "AppleAgxWddmHdrLut.h"
#include "agxw_clock.h"
#include "agxw_vsync_schedule.h"

#if APPLE_DISPLAY_HAS_EXT_TARGET

#ifndef AGXW_ARM64_CNTPCT_EL0
#define AGXW_ARM64_CNTPCT_EL0 ARM64_SYSREG(3, 3, 14, 0, 1)
#endif

#define AGXW_EXT_MAX_PHYS_PAGES 2304u /* 36 MiB / 16 KiB */
#define AGXW_EXT_SNAPSHOT_DEFAULT_BYTES (16u * 1024u * 1024u) /* > 2560x1440x4 */
#define AGXW_EXT_POOL_TAG 'txEA'

extern VOID AppleDisplayWriteDiagValue(
    _In_ PAPPLE_DISPLAY_DEVICE Device,
    _In_z_ PCWSTR Name,
    _In_ ULONG Value,
    _In_ BOOLEAN Flush);

static VOID AgxwExtLockSurfaces(_Inout_ PAGXW_ADAPTER Adapter)
{
    (VOID)KeWaitForSingleObject(
        &Adapter->ExtPipe.SurfaceLock, Executive, KernelMode, FALSE, NULL);
}

static VOID AgxwExtUnlockSurfaces(_Inout_ PAGXW_ADAPTER Adapter)
{
    (VOID)KeReleaseMutex(&Adapter->ExtPipe.SurfaceLock, FALSE);
}

static VOID AgxwExtPublishDiag(
    _Inout_ PAGXW_ADAPTER Adapter,
    _In_ NTSTATUS St,
    _In_ BOOLEAN NeedsSnap,
    _In_ ULONG Format)
{
    LONG64 Attempts;
    LONG64 Flips;
    LONG64 Miss;
    LONG64 Hit;
    LONG LastSt = (LONG)St;
    LONG VrrPeriod;
    BOOLEAN ShouldLog;

    if (Adapter == NULL || KeGetCurrentIrql() != PASSIVE_LEVEL) {
        return;
    }
    Attempts = InterlockedCompareExchange64(&Adapter->ExtPipe.AttemptCount, 0, 0);
    VrrPeriod = InterlockedCompareExchange(&Adapter->ExtPipe.ActiveVrrPeriod100ns, 0, 0);
    ShouldLog = (Attempts <= 4) ||
                (!Adapter->ExtPipe.HasLoggedStatus) ||
                (Adapter->ExtPipe.LastLoggedStatus != LastSt) ||
                (Adapter->ExtPipe.LastLoggedVrrPeriod != VrrPeriod) ||
                ((Attempts & 0xFF) == 0);
    if (!ShouldLog) {
        return;
    }
    Adapter->ExtPipe.HasLoggedStatus = TRUE;
    Adapter->ExtPipe.LastLoggedStatus = LastSt;
    Adapter->ExtPipe.LastLoggedVrrPeriod = VrrPeriod;
    Flips = InterlockedCompareExchange64(&Adapter->ExtPipe.FlipCount, 0, 0);
    Miss = InterlockedCompareExchange64(&Adapter->ExtPipe.MapMissCount, 0, 0);
    Hit = InterlockedCompareExchange64(&Adapter->ExtPipe.MapHitCount, 0, 0);
    AppleDisplayWriteDiagValue(
        &Adapter->Display, L"AgxwExtActive",
        (ULONG)InterlockedCompareExchange(&Adapter->ExtPipe.Active, 0, 0), FALSE);
    AppleDisplayWriteDiagValue(
        &Adapter->Display, L"AgxwExtAttemptCount",
        (ULONG)(Attempts > (LONG64)MAXULONG ? MAXULONG : Attempts), FALSE);
    AppleDisplayWriteDiagValue(
        &Adapter->Display, L"AgxwExtFlipCount",
        (ULONG)(Flips > (LONG64)MAXULONG ? MAXULONG : Flips), FALSE);
    AppleDisplayWriteDiagValue(
        &Adapter->Display, L"AgxwExtLastStatus", (ULONG)LastSt, FALSE);
    AppleDisplayWriteDiagValue(
        &Adapter->Display, L"AgxwExtMapMissCount",
        (ULONG)(Miss > (LONG64)MAXULONG ? MAXULONG : Miss), FALSE);
    AppleDisplayWriteDiagValue(
        &Adapter->Display, L"AgxwExtMapHitCount",
        (ULONG)(Hit > (LONG64)MAXULONG ? MAXULONG : Hit), FALSE);
    AppleDisplayWriteDiagValue(
        &Adapter->Display, L"AgxwExtLastNeedsSnap", NeedsSnap ? 1u : 0u, FALSE);
    AppleDisplayWriteDiagValue(
        &Adapter->Display, L"AgxwExtLastFormat", Format, FALSE);
#if (DXGKDDI_INTERFACE_VERSION >= DXGKDDI_INTERFACE_VERSION_WDDM2_2)
    AppleDisplayWriteDiagValue(
        &Adapter->Display, L"AgxwSetTargetGammaCount",
        (ULONG)InterlockedCompareExchange(&Adapter->SetTargetGammaCount, 0, 0), FALSE);
    AppleDisplayWriteDiagValue(
        &Adapter->Display, L"AgxwSetTargetColorimetryCount",
        (ULONG)InterlockedCompareExchange(&Adapter->SetTargetColorimetryCount, 0, 0), FALSE);
#endif
#if (DXGKDDI_INTERFACE_VERSION >= DXGKDDI_INTERFACE_VERSION_WDDM2_7)
    AppleDisplayWriteDiagValue(
        &Adapter->Display, L"AgxwControlInterrupt3Count",
        (ULONG)InterlockedCompareExchange(&Adapter->ControlInterrupt3Count, 0, 0), FALSE);
#endif
    AppleDisplayWriteDiagValue(
        &Adapter->Display, L"AgxwHdrMetadataCount",
        (ULONG)InterlockedCompareExchange(&Adapter->HdrMetadataCount, 0, 0), FALSE);
    AppleDisplayWriteDiagValue(
        &Adapter->Display, L"AgxwActiveVrrPeriod100ns",
        (ULONG)VrrPeriod, FALSE);
    AppleDisplayWriteDiagValue(
        &Adapter->Display, L"AgxwMpoCheckLastReject",
        (ULONG)InterlockedCompareExchange(&Adapter->MpoCheckLastReject, 0, 0), FALSE);
}

typedef struct _AGXW_EXT_VSYNC_NOTIFY {
    PAGXW_ADAPTER Adapter;
    DXGKARGCB_NOTIFY_INTERRUPT_DATA Data;
    DXGK_MULTIPLANE_OVERLAY_VSYNC_INFO MpoInfo;
    DXGK_MULTIPLANE_OVERLAY_VSYNC_INFO2 MpoInfo2;
    BOOLEAN Notified;
} AGXW_EXT_VSYNC_NOTIFY, *PAGXW_EXT_VSYNC_NOTIFY;

static BOOLEAN AgxwExtNotifyVsyncSync(_In_ PVOID Context)
{
    PAGXW_EXT_VSYNC_NOTIFY N = (PAGXW_EXT_VSYNC_NOTIFY)Context;
    if (N == NULL || N->Adapter == NULL ||
        N->Adapter->DxgkInterface.DxgkCbNotifyInterrupt == NULL ||
        N->Adapter->DxgkInterface.DxgkCbQueueDpc == NULL) {
        return FALSE;
    }
    N->Adapter->DxgkInterface.DxgkCbNotifyInterrupt(
        N->Adapter->DxgkInterface.DeviceHandle, &N->Data);
    N->Notified = TRUE;
    return TRUE;
}

static VOID AgxwExtLatchPendingPresentId(
    _Inout_ PAGXW_ADAPTER Adapter,
    _In_ ULONG64 PresentId)
{
    LONG64 Incoming = (LONG64)PresentId;
    LONG64 Cur;

    if (Incoming <= 0) {
        return;
    }
    Cur = InterlockedCompareExchange64(&Adapter->ExtPipe.PendingMpo3PresentId, 0, 0);
    while (Incoming > Cur) {
        LONG64 Seen = InterlockedCompareExchange64(
            &Adapter->ExtPipe.PendingMpo3PresentId, Incoming, Cur);
        if (Seen == Cur) {
            break;
        }
        Cur = Seen;
    }
}

static volatile LONG64 g_AgxwExtVsyncLastNotifyQpc;

static VOID AgxwExtDeliverVsync(
    _Inout_ PAGXW_ADAPTER Adapter,
    _In_ ULONG64 PresentId,
    _In_ LONGLONG PhysicalAddress,
    _In_ BOOLEAN ForceLegacyIfEnabled)
{
    AGXW_EXT_VSYNC_NOTIFY N;
    BOOLEAN Delivered = FALSE;
    BOOLEAN CallbackOk = FALSE;
    NTSTATUS St = STATUS_UNSUCCESSFUL;
    ULONG Try;

    if (Adapter == NULL || Adapter->Stopping || Adapter->PnpRetainedStop) {
        return;
    }

    if (PresentId != 0u) {
        if (InterlockedCompareExchange(&Adapter->ExtPipe.VsyncEnabled, 0, 0) == 0) {
            AgxwExtLatchPendingPresentId(Adapter, PresentId);
            return;
        }
        uint64_t CounterNs = 0u;
        if (agxw_clock_ticks_to_ns(
                (uint64_t)_ReadStatusReg(ARM64_CNTFRQ_EL0),
                (uint64_t)_ReadStatusReg(AGXW_ARM64_CNTPCT_EL0),
                &CounterNs) == AGXW_CLOCK_OK) {
            RtlZeroMemory(&N, sizeof(N));
            N.Adapter = Adapter;
            N.MpoInfo2.LayerIndex = 0u;
            N.MpoInfo2.PresentId = PresentId;
            N.Data.InterruptType = DXGK_INTERRUPT_CRTC_VSYNC_WITH_MULTIPLANE_OVERLAY2;
            N.Data.CrtcVsyncWithMultiPlaneOverlay2.VidPnTargetId =
                APPLE_DISPLAY_EXT_VIDPN_TARGET_ID;
            N.Data.CrtcVsyncWithMultiPlaneOverlay2.MultiPlaneOverlayVsyncInfoCount = 1u;
            N.Data.CrtcVsyncWithMultiPlaneOverlay2.pMultiPlaneOverlayVsyncInfo = &N.MpoInfo2;
            N.Data.CrtcVsyncWithMultiPlaneOverlay2.PhysicalAdapterMask = 1u;
            N.Data.Flags.ValidPhysicalAdapterMask = 1u;
            N.Data.CrtcVsyncWithMultiPlaneOverlay2.GpuFrequency =
                AGXW_GPU_TIMESTAMP_FREQUENCY_HZ;
            N.Data.CrtcVsyncWithMultiPlaneOverlay2.GpuClockCounter = CounterNs;
            for (Try = 0u; Try < 16u; Try++) {
                N.Notified = FALSE;
                CallbackOk = FALSE;
                St = AgxwSynchronizeDxgkInterrupt(
                    Adapter, AgxwExtNotifyVsyncSync, &N, AGXW_SYNC_DEFAULT_MSG, &CallbackOk);
                if (NT_SUCCESS(St) || St != STATUS_DEVICE_BUSY ||
                    Adapter->Stopping || !Adapter->Started) {
                    break;
                }
                KeStallExecutionProcessor(20u);
            }
            if (NT_SUCCESS(St) && CallbackOk && N.Notified) {
                (VOID)InterlockedExchange64(
                    &g_AgxwExtVsyncLastNotifyQpc, AgxwQpcAnyIrql());
                (VOID)AgxwCompletionQueueDpc(Adapter);
                (VOID)InterlockedIncrement64(&Adapter->ExtPipe.VsyncCount);
                Delivered = TRUE;
            }
        }
        if (!Delivered) {
            AgxwExtLatchPendingPresentId(Adapter, PresentId);
        }
        if (Delivered) {
            return;
        }
        UNREFERENCED_PARAMETER(ForceLegacyIfEnabled);
    }

    if (InterlockedCompareExchange(&Adapter->ExtPipe.VsyncEnabled, 0, 0) == 0) {
        return;
    }

    RtlZeroMemory(&N, sizeof(N));
    N.Adapter = Adapter;
    if (InterlockedCompareExchange(&Adapter->ExtPipe.VsyncLegacyEnabled, 0, 0) != 0) {
        N.Data.InterruptType = DXGK_INTERRUPT_CRTC_VSYNC;
        N.Data.CrtcVsync.VidPnTargetId = APPLE_DISPLAY_EXT_VIDPN_TARGET_ID;
        N.Data.CrtcVsync.PhysicalAddress.QuadPart = PhysicalAddress;
    } else if (InterlockedCompareExchange(&Adapter->ExtPipe.VsyncMpo2Enabled, 0, 0) != 0) {
        uint64_t CounterNs = 0u;
        if (agxw_clock_ticks_to_ns(
                (uint64_t)_ReadStatusReg(ARM64_CNTFRQ_EL0),
                (uint64_t)_ReadStatusReg(AGXW_ARM64_CNTPCT_EL0),
                &CounterNs) != AGXW_CLOCK_OK) {
            return;
        }
        N.Data.InterruptType = DXGK_INTERRUPT_CRTC_VSYNC_WITH_MULTIPLANE_OVERLAY2;
        N.Data.CrtcVsyncWithMultiPlaneOverlay2.VidPnTargetId =
            APPLE_DISPLAY_EXT_VIDPN_TARGET_ID;
        N.Data.CrtcVsyncWithMultiPlaneOverlay2.PhysicalAdapterMask = 1u;
        N.Data.CrtcVsyncWithMultiPlaneOverlay2.MultiPlaneOverlayVsyncInfoCount = 0u;
        N.Data.CrtcVsyncWithMultiPlaneOverlay2.pMultiPlaneOverlayVsyncInfo = NULL;
        N.Data.CrtcVsyncWithMultiPlaneOverlay2.GpuFrequency =
            AGXW_GPU_TIMESTAMP_FREQUENCY_HZ;
        N.Data.CrtcVsyncWithMultiPlaneOverlay2.GpuClockCounter = CounterNs;
        N.Data.Flags.ValidPhysicalAdapterMask = 1u;
    } else if (InterlockedCompareExchange(&Adapter->ExtPipe.VsyncMpoEnabled, 0, 0) != 0) {
        N.Data.InterruptType = DXGK_INTERRUPT_CRTC_VSYNC_WITH_MULTIPLANE_OVERLAY;
        N.Data.CrtcVsyncWithMultiPlaneOverlay.VidPnTargetId =
            APPLE_DISPLAY_EXT_VIDPN_TARGET_ID;
        N.Data.CrtcVsyncWithMultiPlaneOverlay.PhysicalAdapterMask = 1u;
        N.Data.Flags.ValidPhysicalAdapterMask = 1u;
        if (Adapter->ExtPipe.ActiveMpoState.Kind == AGXW_DISPLAY_MPO_BASE) {
            N.MpoInfo.LayerIndex = 0u;
            N.MpoInfo.Enabled = Adapter->ExtPipe.ActiveMpoState.Enabled;
            N.MpoInfo.PhysicalAddress.QuadPart =
                N.MpoInfo.Enabled ? PhysicalAddress : 0;
            N.MpoInfo.PlaneAttributes = Adapter->ExtPipe.ActiveMpoState.BaseAttributes;
            N.Data.CrtcVsyncWithMultiPlaneOverlay.MultiPlaneOverlayVsyncInfoCount = 1u;
            N.Data.CrtcVsyncWithMultiPlaneOverlay.pMultiPlaneOverlayVsyncInfo = &N.MpoInfo;
        }
    } else {
        return;
    }

    for (Try = 0u; Try < 16u; Try++) {
        N.Notified = FALSE;
        CallbackOk = FALSE;
        St = AgxwSynchronizeDxgkInterrupt(
            Adapter, AgxwExtNotifyVsyncSync, &N, AGXW_SYNC_DEFAULT_MSG, &CallbackOk);
        if (NT_SUCCESS(St) || St != STATUS_DEVICE_BUSY ||
            Adapter->Stopping || !Adapter->Started) {
            break;
        }
        KeStallExecutionProcessor(20u);
    }
    if (NT_SUCCESS(St) && CallbackOk && N.Notified) {
        (VOID)InterlockedExchange64(
            &g_AgxwExtVsyncLastNotifyQpc, AgxwQpcAnyIrql());
        (VOID)AgxwCompletionQueueDpc(Adapter);
        (VOID)InterlockedIncrement64(&Adapter->ExtPipe.VsyncCount);
    }
}

#define AGXW_EXT_VSYNC_MIN_DELAY_100NS 1000ll
#define AGXW_EXT_VSYNC_MAX_NUDGE_US 50ll

static KSPIN_LOCK g_AgxwExtVsyncScheduleLock;
static volatile LONG64 g_AgxwExtVsyncNextDueQpc;
static volatile LONG64 g_AgxwExtVsyncQpcFrequency;
static volatile LONG g_AgxwExtVsyncArmedPeriod100ns;

static LONG64 AgxwExtVsyncQpcFrequency(VOID)
{
    LONG64 freq = InterlockedCompareExchange64(&g_AgxwExtVsyncQpcFrequency, 0, 0);
    if (freq <= 0) {
        LARGE_INTEGER f;
        (VOID)KeQueryPerformanceCounter(&f);
        freq = f.QuadPart;
        if (freq > 0) {
            (VOID)InterlockedExchange64(&g_AgxwExtVsyncQpcFrequency, freq);
        }
    }
    return freq;
}

static LONGLONG AgxwExtVsyncPeriodQpc(LONG Period100ns, LONG64 Freq)
{
    return ((LONGLONG)Period100ns * Freq) / 10000000ll;
}

static VOID AgxwExtVsyncArmAtLocked(
    _Inout_ PAGXW_ADAPTER Adapter,
    LONGLONG DueQpc,
    LONGLONG NowQpc,
    LONG64 Freq)
{
    EXT_SET_PARAMETERS TimerParams;
    LONGLONG DelayQpc = DueQpc - NowQpc;
    LONGLONG Delay;

    if (Adapter->ExtPipe.VsyncTimer == NULL || Freq <= 0 ||
        InterlockedCompareExchange(&Adapter->ExtPipe.VsyncEnabled, 0, 0) == 0 ||
        InterlockedCompareExchange(&Adapter->ExtPipe.Stopping, 0, 0) != 0) {
        return;
    }
    if (DelayQpc > Freq) {
        DelayQpc = Freq;
        DueQpc = NowQpc + Freq;
    }
    Delay = DelayQpc > 0 ? (DelayQpc * 10000000ll) / Freq : 0;
    if (Delay < AGXW_EXT_VSYNC_MIN_DELAY_100NS) {
        Delay = AGXW_EXT_VSYNC_MIN_DELAY_100NS;
    }
    (VOID)InterlockedExchange64(&g_AgxwExtVsyncNextDueQpc, DueQpc);
    ExInitializeSetTimerParameters(&TimerParams);
    TimerParams.NoWakeTolerance = 0;
    (VOID)ExSetTimer(Adapter->ExtPipe.VsyncTimer, -Delay, 0, &TimerParams);
    if (InterlockedCompareExchange(&Adapter->ExtPipe.VsyncEnabled, 0, 0) == 0 ||
        InterlockedCompareExchange(&Adapter->ExtPipe.Stopping, 0, 0) != 0) {
        (VOID)ExCancelTimer(Adapter->ExtPipe.VsyncTimer, NULL);
    }
}

static VOID AgxwExtVsyncArmFromNow(_Inout_ PAGXW_ADAPTER Adapter, _In_ LONG Period100ns)
{
    const LONG64 Freq = AgxwExtVsyncQpcFrequency();
    KIRQL OldIrql;
    LONGLONG NowQpc;

    if (Period100ns <= 0 || Freq <= 0) {
        return;
    }
    KeAcquireSpinLock(&g_AgxwExtVsyncScheduleLock, &OldIrql);
    NowQpc = AgxwQpcAnyIrql();
    AgxwExtVsyncArmAtLocked(
        Adapter, NowQpc + AgxwExtVsyncPeriodQpc(Period100ns, Freq), NowQpc, Freq);
    KeReleaseSpinLock(&g_AgxwExtVsyncScheduleLock, OldIrql);
}

static VOID AgxwExtVsyncArmNextTick(_Inout_ PAGXW_ADAPTER Adapter, _In_ LONG Period100ns)
{
    const LONG64 Freq = AgxwExtVsyncQpcFrequency();
    const LONGLONG PeriodQpc =
        Period100ns > 0 ? AgxwExtVsyncPeriodQpc(Period100ns, Freq) : 0;
    KIRQL OldIrql;
    LONGLONG NowQpc;
    int64_t NextQpc = 0;

    if (PeriodQpc <= 0) {
        return;
    }
    KeAcquireSpinLock(&g_AgxwExtVsyncScheduleLock, &OldIrql);
    NowQpc = AgxwQpcAnyIrql();
    {
        LONGLONG StoredDue =
            InterlockedCompareExchange64(&g_AgxwExtVsyncNextDueQpc, 0, 0);
        if (agxw_vsync_callback_next_due(StoredDue, NowQpc, PeriodQpc, &NextQpc)) {
            if (StoredDue <= NowQpc && (NextQpc - NowQpc) < (PeriodQpc / 2)) {
                NextQpc += PeriodQpc;
            }
            AgxwExtVsyncArmAtLocked(Adapter, NextQpc, NowQpc, Freq);
        }
    }
    KeReleaseSpinLock(&g_AgxwExtVsyncScheduleLock, OldIrql);
}

/* Gently PLL-lock the absolute QPC VSync schedule toward a real hardware D589
 * edge, clamped to +/-50 us per frame so crystal drift tracks with zero jumps. */
static VOID AgxwExtVsyncNudgePhase(
    _Inout_ PAGXW_ADAPTER Adapter,
    _In_ LONGLONG HwQpc,
    _In_ LONG Period100ns)
{
    const LONG64 Freq = AgxwExtVsyncQpcFrequency();
    const LONGLONG PeriodQpc =
        Period100ns > 0 ? AgxwExtVsyncPeriodQpc(Period100ns, Freq) : 0;
    const LONGLONG MaxNudgeQpc = (Freq * AGXW_EXT_VSYNC_MAX_NUDGE_US) / 1000000ll;
    KIRQL OldIrql;
    LONGLONG StoredDue;
    LONGLONG Err;
    LONGLONG Rem;

    if (HwQpc <= 0 || PeriodQpc <= 0 || MaxNudgeQpc <= 0) {
        return;
    }
    KeAcquireSpinLock(&g_AgxwExtVsyncScheduleLock, &OldIrql);
    StoredDue = InterlockedCompareExchange64(&g_AgxwExtVsyncNextDueQpc, 0, 0);
    if (StoredDue > 0) {
        Err = HwQpc - StoredDue;
        Rem = Err % PeriodQpc;
        if (Rem > PeriodQpc / 2) {
            Rem -= PeriodQpc;
        } else if (Rem < -(PeriodQpc / 2)) {
            Rem += PeriodQpc;
        }
        if (Rem > MaxNudgeQpc) Rem = MaxNudgeQpc;
        if (Rem < -MaxNudgeQpc) Rem = -MaxNudgeQpc;
        (VOID)InterlockedExchange64(&g_AgxwExtVsyncNextDueQpc, StoredDue + Rem);
    }
    KeReleaseSpinLock(&g_AgxwExtVsyncScheduleLock, OldIrql);
    UNREFERENCED_PARAMETER(Adapter);
}

static VOID AgxwExtVsyncTimerCallback(_In_ PEX_TIMER Timer, _In_opt_ PVOID Context)
{
    PAGXW_ADAPTER Adapter = (PAGXW_ADAPTER)Context;
    LONG Period;
    UNREFERENCED_PARAMETER(Timer);

    if (Adapter == NULL ||
        !ExAcquireRundownProtection(&Adapter->ExtPipe.VsyncRundown)) {
        return;
    }
    Period = InterlockedCompareExchange(&Adapter->ExtPipe.ActiveVrrPeriod100ns, 0, 0);
    if (Period <= 0) {
        Period = InterlockedCompareExchange(&Adapter->ExtPipe.Period100ns, 0, 0);
    }
    if (InterlockedCompareExchange(&Adapter->ExtPipe.Stopping, 0, 0) == 0 &&
        InterlockedCompareExchange(&Adapter->ExtPipe.VsyncEnabled, 0, 0) != 0) {
        if (Period > 0) {
            AgxwExtVsyncArmNextTick(Adapter, Period);
        }
        KeSetEvent(&Adapter->ExtPipe.VsyncEvent, IO_NO_INCREMENT, FALSE);
    }
    ExReleaseRundownProtection(&Adapter->ExtPipe.VsyncRundown);
}

static VOID AgxwExtFlipKickDpc(
    _In_ PKDPC Dpc, _In_opt_ PVOID Context,
    _In_opt_ PVOID Arg1, _In_opt_ PVOID Arg2)
{
    PAGXW_ADAPTER Adapter = (PAGXW_ADAPTER)Context;
    UNREFERENCED_PARAMETER(Dpc);
    UNREFERENCED_PARAMETER(Arg1);
    UNREFERENCED_PARAMETER(Arg2);
    if (Adapter != NULL) {
        KeSetEvent(&Adapter->ExtPipe.FlipEvent, IO_NO_INCREMENT, FALSE);
    }
}

static VOID AgxwExtReleaseSurfaceSlotLocked(
    _Inout_ PAGXW_ADAPTER Adapter,
    _Inout_ PAGXW_EXT_SURFACE Surf,
    _In_opt_ PAPPLE_DISPEXT_KERNEL_INTERFACE_V1 ExtIf)
{
    if (!Surf->InUse) {
        return;
    }
    if (Surf->ExtHandle != NULL && ExtIf != NULL && ExtIf->UnmapSurface != NULL) {
        (VOID)ExtIf->UnmapSurface(ExtIf->Context, Surf->ExtHandle);
    }
    if (Surf->PhysicalReferences != NULL && Surf->ReferenceCount > 0u) {
        KeEnterCriticalRegion();
        ExAcquirePushLockExclusive(&Adapter->DeviceLock);
        AgxwDereferenceDisplayPhysicalPagesLocked(
            Adapter, Surf->PhysicalReferences, Surf->ReferenceCount);
        ExReleasePushLockExclusive(&Adapter->DeviceLock);
        KeLeaveCriticalRegion();
    }
    Surf->InUse = FALSE;
    Surf->Allocation = NULL;
    Surf->PrimaryAddress.QuadPart = 0;
    Surf->ExtHandle = NULL;
    Surf->Iova = 0u;
    Surf->ReferenceCount = 0u;
    Surf->FallbackBacked = FALSE;
}

static VOID AgxwExtFreeSnapshotSlot(
    _Inout_ PAGXW_EXT_SNAPSHOT Snap,
    _In_opt_ PAPPLE_DISPEXT_KERNEL_INTERFACE_V1 ExtIf)
{
    if (Snap->ExtHandle != NULL && ExtIf != NULL && ExtIf->UnmapSurface != NULL) {
        (VOID)ExtIf->UnmapSurface(ExtIf->Context, Snap->ExtHandle);
        Snap->ExtHandle = NULL;
    }
    if (Snap->RawBase != NULL) {
        MmFreeContiguousMemorySpecifyCache(Snap->RawBase, Snap->AllocBytes, MmWriteCombined);
        Snap->RawBase = NULL;
        Snap->AlignedBase = NULL;
        Snap->AllocBytes = 0u;
        Snap->UsableBytes = 0u;
    }
    if (Snap->PhysPages != NULL) {
        ExFreePoolWithTag(Snap->PhysPages, AGXW_EXT_POOL_TAG);
        Snap->PhysPages = NULL;
        Snap->PageCount = 0u;
    }
}

static BOOLEAN AgxwExtEvictOneLruLocked(
    _Inout_ PAGXW_ADAPTER Adapter,
    _In_ PAPPLE_DISPEXT_KERNEL_INTERFACE_V1 ExtIf)
{
    PAGXW_EXT_SURFACE Oldest = NULL;
    ULONG i;

    for (i = 0u; i < AGXW_EXT_SURFACE_COUNT; i++) {
        PAGXW_EXT_SURFACE S = &Adapter->ExtPipe.Surfaces[i];
        if (!S->InUse || S->ExtHandle == Adapter->ExtPipe.CurrentExtHandle) {
            continue;
        }
        if (Oldest == NULL || S->LastUseGen < Oldest->LastUseGen) {
            Oldest = S;
        }
    }
    if (Oldest != NULL) {
        AgxwExtReleaseSurfaceSlotLocked(Adapter, Oldest, ExtIf);
        return TRUE;
    }
    for (i = 0u; i < 2u; i++) {
        PAGXW_EXT_SNAPSHOT Snap = &Adapter->ExtPipe.Snapshots[i];
        if (Snap->ExtHandle != NULL &&
            Snap->ExtHandle != Adapter->ExtPipe.CurrentExtHandle) {
            if (ExtIf != NULL && ExtIf->UnmapSurface != NULL) {
                (VOID)ExtIf->UnmapSurface(ExtIf->Context, Snap->ExtHandle);
            }
            Snap->ExtHandle = NULL;
            Snap->Iova = 0u;
            return TRUE;
        }
    }
    return FALSE;
}

static NTSTATUS AgxwExtMapSurfaceWithEvictLocked(
    _Inout_ PAGXW_ADAPTER Adapter,
    _In_ PAPPLE_DISPEXT_KERNEL_INTERFACE_V1 ExtIf,
    _In_ const uint64_t *PhysPages,
    _In_ uint32_t PageCount,
    _In_ uint32_t Width,
    _In_ uint32_t Height,
    _In_ uint32_t Stride,
    _In_ uint32_t ExtFmt,
    _Out_ PVOID *OutHandle,
    _Out_ uint64_t *OutIova)
{
    NTSTATUS St;
    for (;;) {
        St = ExtIf->MapSurface(
            ExtIf->Context, PhysPages, PageCount, Width, Height, Stride,
            ExtFmt, OutHandle, OutIova);
        if (NT_SUCCESS(St) ||
            (St != STATUS_INSUFFICIENT_RESOURCES && St != STATUS_DEVICE_BUSY)) {
            return St;
        }
        if (!AgxwExtEvictOneLruLocked(Adapter, ExtIf)) {
            return St;
        }
    }
}

static NTSTATUS AgxwExtEnsureSnapshotSlot(
    _Inout_ PAGXW_ADAPTER Adapter,
    _Inout_ PAGXW_EXT_SNAPSHOT Snap,
    _In_ SIZE_T RequiredBytes,
    _In_ PAPPLE_DISPEXT_KERNEL_INTERFACE_V1 ExtIf,
    _In_ uint32_t Width, _In_ uint32_t Height, _In_ uint32_t Stride,
    _In_ uint32_t ExtFmt)
{
    SIZE_T Rounded = (RequiredBytes + 0x3FFFu) & ~(SIZE_T)0x3FFFu;
    PHYSICAL_ADDRESS Low, High, Zero;
    uint32_t Pages, i;
    uint64_t BasePa;
    NTSTATUS St;

    if (Rounded < AGXW_EXT_SNAPSHOT_DEFAULT_BYTES) {
        Rounded = AGXW_EXT_SNAPSHOT_DEFAULT_BYTES;
    }
    if (Snap->AlignedBase != NULL && Snap->UsableBytes >= Rounded &&
        Snap->ExtHandle != NULL) {
        return STATUS_SUCCESS;
    }
    if (Snap->AlignedBase != NULL && Snap->UsableBytes >= Rounded &&
        Snap->PhysPages != NULL && Snap->PageCount >= (uint32_t)(Rounded >> 14) &&
        Snap->ExtHandle == NULL) {
        St = AgxwExtMapSurfaceWithEvictLocked(
            Adapter, ExtIf, Snap->PhysPages, Snap->PageCount, Width, Height,
            Stride, ExtFmt, &Snap->ExtHandle, &Snap->Iova);
        if (!NT_SUCCESS(St)) {
            Snap->ExtHandle = NULL;
            Snap->Iova = 0u;
        }
        return St;
    }
    AgxwExtFreeSnapshotSlot(Snap, ExtIf);

    Low.QuadPart = 0;
    High.QuadPart = 0xFFFFFFFFFFFFFFFFLL;
    Zero.QuadPart = 0;
    Snap->AllocBytes = Rounded + 0x4000u;
    Snap->RawBase = MmAllocateContiguousMemorySpecifyCache(
        Snap->AllocBytes, Low, High, Zero, MmWriteCombined);
    if (Snap->RawBase == NULL) {
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    Snap->AlignedBase = (PUCHAR)(((ULONG_PTR)Snap->RawBase + 0x3FFFu) & ~(ULONG_PTR)0x3FFFu);
    Snap->UsableBytes = Rounded;
    Pages = (uint32_t)(Rounded >> 14);
    Snap->PhysPages = (uint64_t *)ExAllocatePool2(
        POOL_FLAG_NON_PAGED, (SIZE_T)Pages * sizeof(uint64_t), AGXW_EXT_POOL_TAG);
    if (Snap->PhysPages == NULL) {
        AgxwExtFreeSnapshotSlot(Snap, ExtIf);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    BasePa = (uint64_t)MmGetPhysicalAddress(Snap->AlignedBase).QuadPart;
    for (i = 0u; i < Pages; i++) {
        Snap->PhysPages[i] = BasePa + ((uint64_t)i << 14);
    }
    Snap->PageCount = Pages;
    St = AgxwExtMapSurfaceWithEvictLocked(
        Adapter, ExtIf, Snap->PhysPages, Pages, Width, Height, Stride,
        ExtFmt, &Snap->ExtHandle, &Snap->Iova);
    if (!NT_SUCCESS(St)) {
        Snap->ExtHandle = NULL;
        AgxwExtFreeSnapshotSlot(Snap, ExtIf);
        return St;
    }
    return STATUS_SUCCESS;
}

static VOID AgxwExtProcessFlipSlot(
    _Inout_ PAGXW_ADAPTER Adapter,
    _In_ PAGXW_EXT_FLIP_SLOT Slot)
{
    AGXW_DISPLAY_ALLOCATION_VIEW View = Slot->View;
    PHYSICAL_ADDRESS PrimaryAddress = Slot->PrimaryAddress;
    ULONG64 Generation = Slot->Generation;
    AGXW_DISPLAY_MPO_STATE Mpo = Slot->MpoState;
    UINT Duration = Slot->Duration;
    APPLE_DISPEXT_KERNEL_INTERFACE_V1 ExtIf;
    uint32_t Stride;
    uint64_t Length;
    uint32_t ExtFmt;
    BOOLEAN HdrActive;
    BOOLEAN NeedsSnap = FALSE;
    PVOID ExtHandle = NULL;
    PAGXW_EXT_SURFACE ActiveSurfSlot = NULL;
    PAGXW_EXT_SNAPSHOT ActiveSnapSlot = NULL;
    uint64_t FlipQpc = 0u;
    uint32_t SwapId = 0u;
    BOOLEAN HasExtIf = FALSE;
    BOOLEAN MpoNotified = FALSE;
    NTSTATUS St = STATUS_SUCCESS;

    if (View.Allocation == NULL || (Mpo.Kind != AGXW_DISPLAY_MPO_NONE && !Mpo.Enabled)) {
        Adapter->ExtPipe.ActiveMpoState = Mpo;
        (VOID)InterlockedExchangePointer(&Adapter->ExtPipe.DisplayedAllocation, NULL);
        if (Mpo.Kind == AGXW_DISPLAY_MPO3 && Mpo.PresentId != 0u) {
            AgxwExtDeliverVsync(Adapter, Mpo.PresentId, 0, FALSE);
        }
        if (View.Allocation != NULL) {
            AgxwDereferenceDisplayAllocation(Adapter, View.Allocation);
        }
        return;
    }

    if (InterlockedCompareExchangePointer(
            &Adapter->DisplayRevokeAllocation, NULL, NULL) == View.Allocation) {
        St = STATUS_SUCCESS;
        goto Done;
    }

    if (InterlockedCompareExchange(&Adapter->ExtPipe.Active, 0, 0) == 0) {
        St = STATUS_DEVICE_NOT_CONNECTED;
        goto Done;
    }

    if (!AppleDisplayLibraryGetExtInterface(&Adapter->Display, &ExtIf)) {
        St = STATUS_DEVICE_NOT_READY;
        goto Done;
    }
    HasExtIf = TRUE;
    (VOID)InterlockedIncrement64(&Adapter->ExtPipe.AttemptCount);
    {
        BOOLEAN eVrr = FALSE;
        uint32_t eVrrMin = 0u, eVrrMax = 0u;
        AppleDisplayLibraryGetExtVrr(&Adapter->Display, &eVrr, &eVrrMin, &eVrrMax);
        if (eVrr && eVrrMax > eVrrMin && eVrrMin > 0u &&
            Duration != 0u && Duration != (UINT)-1) {
            UINT minPeriod = 10000000u / eVrrMax;
            UINT maxPeriod = 10000000u / eVrrMin;
            UINT clamped = Duration;
            if (clamped < minPeriod) clamped = minPeriod;
            if (clamped > maxPeriod) clamped = maxPeriod;
            (VOID)InterlockedExchange(&Adapter->ExtPipe.ActiveVrrPeriod100ns, (LONG)clamped);
        } else {
            (VOID)InterlockedExchange(&Adapter->ExtPipe.ActiveVrrPeriod100ns, 0);
        }
    }

    /* Bounded wait for in-flight GPU writes on this primary (max 20 ms). */
    {
        ULONGLONG Deadline = KeQueryInterruptTime() + (20ULL * 10000ULL);
        for (;;) {
            BOOLEAN Busy;
            KeEnterCriticalRegion();
            ExAcquirePushLockShared(&Adapter->DeviceLock);
            Busy = AgxwDisplayAllocationGpuWritePendingLocked(Adapter, View.Allocation);
            ExReleasePushLockShared(&Adapter->DeviceLock);
            KeLeaveCriticalRegion();
            if (!Busy || KeQueryInterruptTime() >= Deadline ||
                InterlockedCompareExchange(&Adapter->ExtPipe.Stopping, 0, 0) != 0) {
                break;
            }
            KeStallExecutionProcessor(50u);
        }
    }

    {
        BOOLEAN IsFp16 = (View.Format == D3DDDIFMT_A16B16G16R16F);
        BOOLEAN IsAbgr10 = (View.Format == D3DDDIFMT_A2B10G10R10);
        uint32_t SrcBpp = IsFp16 ? 8u : 4u;
        uint32_t DstStride = IsFp16 ? (View.Width * 4u) : 0u;
        uint64_t DstLength;

        Stride = AgxwDisplayAllocationStride(Adapter, View.Allocation);
        if (Stride == 0u) {
            Stride = View.Width * SrcBpp;
        }
        Length = (uint64_t)Stride * (uint64_t)View.Height;
        if (View.Width == 0u || View.Height == 0u || Length == 0u || Length > View.Size) {
            St = STATUS_INVALID_PARAMETER;
            goto Done;
        }
        if (!IsFp16) {
            DstStride = Stride;
            DstLength = Length;
        } else {
            DstLength = (uint64_t)DstStride * (uint64_t)View.Height;
        }
        ExtFmt = (View.Format == D3DDDIFMT_A2R10G10B10 || IsAbgr10 || IsFp16)
                     ? APPLE_DISPEXT_FMT_X2R10G10B10
                     : APPLE_DISPEXT_FMT_BGRA8888;
        HdrActive = (View.Format == D3DDDIFMT_A2R10G10B10 || IsAbgr10 || IsFp16 ||
                     Mpo.ColorSpaceTag == 1u || Mpo.ColorSpaceTag == 2u);
        NeedsSnap = AgxwDisplayAllocationNeedsSnapshot(Adapter, View.Allocation) ||
                    (View.Format == D3DDDIFMT_A8B8G8R8) || IsAbgr10 || IsFp16;

        AgxwExtLockSurfaces(Adapter);
        if (NeedsSnap) {
            uint32_t Idx = (Adapter->ExtPipe.SnapshotToggle++) & 1u;
            PAGXW_EXT_SNAPSHOT Snap = &Adapter->ExtPipe.Snapshots[Idx];
            BOOLEAN Copied = FALSE;
            St = AgxwExtEnsureSnapshotSlot(Adapter, Snap, (SIZE_T)DstLength, &ExtIf, View.Width, View.Height, DstStride, ExtFmt);
            if (NT_SUCCESS(St)) {
                if (IsFp16) {
                    const uint32_t ChunkRows = 8u;
                    SIZE_T ChunkBytes = (SIZE_T)Stride * ChunkRows;
                    PUCHAR RowBuf = (PUCHAR)ExAllocatePool2(
                        POOL_FLAG_NON_PAGED, ChunkBytes, AGXW_EXT_POOL_TAG);
                    if (RowBuf != NULL) {
                        uint32_t y;
                        Copied = TRUE;
                        for (y = 0u; y < View.Height && Copied; y += ChunkRows) {
                            uint32_t Rows = View.Height - y;
                            SIZE_T ReadBytes;
                            uint32_t ry, x;
                            if (Rows > ChunkRows) Rows = ChunkRows;
                            ReadBytes = (SIZE_T)Stride * Rows;
                            KeEnterCriticalRegion();
                            ExAcquirePushLockExclusive(&Adapter->DeviceLock);
                            Copied = AgxwCopyApertureAllocationToBufferLocked(
                                Adapter, View.Allocation, (SIZE_T)((uint64_t)y * (uint64_t)Stride),
                                RowBuf, ReadBytes);
                            ExReleasePushLockExclusive(&Adapter->DeviceLock);
                            KeLeaveCriticalRegion();
                            if (!Copied) break;
                            for (ry = 0u; ry < Rows; ry++) {
                                const uint16_t *Src = (const uint16_t *)(RowBuf + (SIZE_T)ry * Stride);
                                uint32_t *Dst = (uint32_t *)(Snap->AlignedBase + (SIZE_T)(y + ry) * DstStride);
                                for (x = 0u; x < View.Width; x++) {
                                    uint32_t r10 = AgxwFp16ToPq10(Src[x * 4u + 0u]);
                                    uint32_t g10 = AgxwFp16ToPq10(Src[x * 4u + 1u]);
                                    uint32_t b10 = AgxwFp16ToPq10(Src[x * 4u + 2u]);
                                    Dst[x] = 0xC0000000u | (r10 << 20) | (g10 << 10) | b10;
                                }
                            }
                        }
                        ExFreePoolWithTag(RowBuf, AGXW_EXT_POOL_TAG);
                    }
                    Stride = DstStride;
                } else {
                    ULONG SwizzleMode = IsAbgr10
                                            ? 2u
                                            : ((View.Format == D3DDDIFMT_A8B8G8R8) ? 1u : 0u);
                    KeEnterCriticalRegion();
                    ExAcquirePushLockExclusive(&Adapter->DeviceLock);
                    Copied = AgxwCopyDisplayAllocationSwizzledLocked(
                        Adapter, View.Allocation,
                        Snap->AlignedBase, (SIZE_T)Length, SwizzleMode);
                    ExReleasePushLockExclusive(&Adapter->DeviceLock);
                    KeLeaveCriticalRegion();
                }
                if (Copied) {
#if defined(_M_ARM64)
                    _DataSynchronizationBarrier();
#else
                    KeMemoryBarrier();
#endif
                    ExtHandle = Snap->ExtHandle;
                    ActiveSnapSlot = Snap;
                } else {
                    St = STATUS_DEVICE_BUSY;
                }
            }
        } else {
        PAGXW_EXT_SURFACE Found = NULL;
        ULONG i;
        for (i = 0u; i < AGXW_EXT_SURFACE_COUNT; i++) {
            PAGXW_EXT_SURFACE S = &Adapter->ExtPipe.Surfaces[i];
            if (S->InUse && S->Allocation == View.Allocation &&
                S->PrimaryAddress.QuadPart == PrimaryAddress.QuadPart &&
                S->Width == View.Width && S->Height == View.Height &&
                S->Stride == Stride && S->Format == View.Format) {
                Found = S;
                break;
            }
        }
        if (Found != NULL) {
            Found->LastUseGen = Generation;
            if (Found->FallbackBacked) {
                (VOID)AgxwResyncDisplayFallbackBacking(Adapter, Found->Allocation);
            }
            ExtHandle = Found->ExtHandle;
            ActiveSurfSlot = Found;
            (VOID)InterlockedIncrement64(&Adapter->ExtPipe.MapHitCount);
        } else {
            PAGXW_EXT_SURFACE Target = NULL;
            SIZE_T RefCount = 0u;
            for (i = 0u; i < AGXW_EXT_SURFACE_COUNT; i++) {
                if (!Adapter->ExtPipe.Surfaces[i].InUse) {
                    Target = &Adapter->ExtPipe.Surfaces[i];
                    break;
                }
            }
            if (Target == NULL) {
                for (i = 0u; i < AGXW_EXT_SURFACE_COUNT; i++) {
                    PAGXW_EXT_SURFACE S = &Adapter->ExtPipe.Surfaces[i];
                    if (S->ExtHandle == Adapter->ExtPipe.CurrentExtHandle) {
                        continue;
                    }
                    if (Target == NULL || S->LastUseGen < Target->LastUseGen) {
                        Target = S;
                    }
                }
                if (Target != NULL) {
                    AgxwExtReleaseSurfaceSlotLocked(Adapter, Target, &ExtIf);
                }
            }
            if (Target == NULL) {
                St = STATUS_DEVICE_BUSY;
            } else {
                if (Target->PhysicalReferences == NULL) {
                    Target->PhysicalReferences = (PAGXW_DISPLAY_PHYSICAL_REFERENCE)ExAllocatePool2(
                        POOL_FLAG_NON_PAGED,
                        (SIZE_T)AGXW_EXT_MAX_PHYS_PAGES * sizeof(*Target->PhysicalReferences),
                        AGXW_EXT_POOL_TAG);
                    Target->PhysicalPages = (uint64_t *)ExAllocatePool2(
                        POOL_FLAG_NON_PAGED,
                        (SIZE_T)AGXW_EXT_MAX_PHYS_PAGES * sizeof(uint64_t),
                        AGXW_EXT_POOL_TAG);
                    Target->ReferenceCapacity = AGXW_EXT_MAX_PHYS_PAGES;
                }
                if (Target->PhysicalReferences == NULL || Target->PhysicalPages == NULL) {
                    St = STATUS_INSUFFICIENT_RESOURCES;
                } else {
                    KeEnterCriticalRegion();
                    ExAcquirePushLockExclusive(&Adapter->DeviceLock);
                    St = AgxwReferenceDisplayPhysicalPagesLocked(
                        Adapter, View.Allocation, (uint64_t)PrimaryAddress.QuadPart,
                        (SIZE_T)Length, Target->PhysicalReferences,
                        Target->ReferenceCapacity, &RefCount);
                    if (St == STATUS_NOT_FOUND && PrimaryAddress.QuadPart != 0) {
                        St = AgxwReferenceDisplayPhysicalPagesLocked(
                            Adapter, View.Allocation, 0u,
                            (SIZE_T)Length, Target->PhysicalReferences,
                            Target->ReferenceCapacity, &RefCount);
                    }
                    ExReleasePushLockExclusive(&Adapter->DeviceLock);
                    KeLeaveCriticalRegion();
                    if (NT_SUCCESS(St) && RefCount > 0u) {
                        BOOLEAN Fallback = FALSE;
                        SIZE_T k;
                        for (k = 0u; k < RefCount; k++) {
                            Target->PhysicalPages[k] = Target->PhysicalReferences[k].PhysicalAddress;
                            if (Target->PhysicalReferences[k].Fallback == AGXW_DISPLAY_REFERENCE_FALLBACK) {
                                Fallback = TRUE;
                            }
                        }
                        St = AgxwExtMapSurfaceWithEvictLocked(
                            Adapter, &ExtIf, Target->PhysicalPages, (uint32_t)RefCount,
                            View.Width, View.Height, Stride, ExtFmt,
                            &Target->ExtHandle, &Target->Iova);
                        if (NT_SUCCESS(St)) {
                            Target->InUse = TRUE;
                            Target->FallbackBacked = Fallback;
                            Target->Allocation = View.Allocation;
                            Target->PrimaryAddress = PrimaryAddress;
                            Target->Width = View.Width;
                            Target->Height = View.Height;
                            Target->Stride = Stride;
                            Target->Format = View.Format;
                            Target->ReferenceCount = RefCount;
                            Target->LastUseGen = Generation;
                            ExtHandle = Target->ExtHandle;
                            ActiveSurfSlot = Target;
                            (VOID)InterlockedIncrement64(&Adapter->ExtPipe.MapMissCount);
                        } else {
                            KeEnterCriticalRegion();
                            ExAcquirePushLockExclusive(&Adapter->DeviceLock);
                            AgxwDereferenceDisplayPhysicalPagesLocked(
                                Adapter, Target->PhysicalReferences, RefCount);
                            ExReleasePushLockExclusive(&Adapter->DeviceLock);
                            KeLeaveCriticalRegion();
                            Target->ExtHandle = NULL;
                        }
                    }
                }
            }
        }
    }
    if (NT_SUCCESS(St) && ExtHandle != NULL) {
        LONGLONG PresentT0 = AgxwQpcAnyIrql();
        (VOID)InterlockedExchange(&Adapter->ExtPipe.InPresent, 1);
        St = ExtIf.PresentSurface(
            ExtIf.Context, ExtHandle, View.Width, View.Height, Stride,
            ExtFmt, HdrActive, &FlipQpc, &SwapId);
        (VOID)InterlockedExchange(&Adapter->ExtPipe.InPresent, 0);
        LONGLONG PresentT1 = AgxwQpcAnyIrql();
        if (NT_SUCCESS(St)) {
            Adapter->ExtPipe.CurrentExtHandle = ExtHandle;
            Adapter->ExtPipe.ActiveMpoState = Mpo;
        } else if (St == STATUS_INVALID_HANDLE) {
            if (Adapter->ExtPipe.CurrentExtHandle == ExtHandle) {
                Adapter->ExtPipe.CurrentExtHandle = NULL;
            }
            if (ActiveSurfSlot != NULL) {
                AgxwExtReleaseSurfaceSlotLocked(Adapter, ActiveSurfSlot, NULL);
            } else if (ActiveSnapSlot != NULL) {
                ActiveSnapSlot->ExtHandle = NULL;
                ActiveSnapSlot->Iova = 0u;
            }
        }
        AgxwExtUnlockSurfaces(Adapter);
        if (NT_SUCCESS(St)) {
            LONG Period = InterlockedCompareExchange(&Adapter->ExtPipe.ActiveVrrPeriod100ns, 0, 0);
            if (Period <= 0) {
                Period = InterlockedCompareExchange(&Adapter->ExtPipe.Period100ns, 0, 0);
            }
            LONGLONG EffectivePa;
            const LONG64 Freq = AgxwExtVsyncQpcFrequency();
            (VOID)InterlockedExchangePointer(&Adapter->ExtPipe.DisplayedAllocation, View.Allocation);
            if (PrimaryAddress.QuadPart != 0) {
                (VOID)InterlockedExchange64(&Adapter->ExtPipe.DisplayedAddress, PrimaryAddress.QuadPart);
            }
            EffectivePa = (PrimaryAddress.QuadPart != 0)
                              ? PrimaryAddress.QuadPart
                              : InterlockedCompareExchange64(&Adapter->ExtPipe.DisplayedAddress, 0, 0);
            (VOID)InterlockedExchange64(&Adapter->ExtPipe.LastHwQpc, (LONG64)FlipQpc);
            (VOID)InterlockedIncrement64(&Adapter->ExtPipe.FlipCount);
            if (Slot->FlipImmediate ||
                InterlockedCompareExchange(&Adapter->ExtPipe.Active, 0, 0) == 0) {
                BOOLEAN ExtActive =
                    (InterlockedCompareExchange(&Adapter->ExtPipe.Active, 0, 0) != 0);
                LONG64 LastNotify =
                    InterlockedCompareExchange64(&g_AgxwExtVsyncLastNotifyQpc, 0, 0);
                LONGLONG NowQpc = AgxwQpcAnyIrql();
                LONGLONG PeriodQpc =
                    (Period > 0 && Freq > 0) ? AgxwExtVsyncPeriodQpc(Period, Freq) : 0;
                BOOLEAN TooSoon =
                    (ExtActive && LastNotify > 0 && NowQpc > LastNotify &&
                     PeriodQpc > 0 && (NowQpc - LastNotify) < (PeriodQpc / 2));

                if (Mpo.Kind == AGXW_DISPLAY_MPO3 && Mpo.PresentId != 0u) {
                    if (ExtActive && TooSoon &&
                        InterlockedCompareExchange(&Adapter->ExtPipe.VsyncEnabled, 0, 0) != 0) {
                        AgxwExtLatchPendingPresentId(Adapter, Mpo.PresentId);
                    } else {
                        AgxwExtDeliverVsync(Adapter, Mpo.PresentId, EffectivePa, FALSE);
                    }
                    MpoNotified = TRUE;
                } else if (!TooSoon) {
                    AgxwExtDeliverVsync(Adapter, 0u, EffectivePa, FALSE);
                }
            } else {
                if (Mpo.Kind == AGXW_DISPLAY_MPO3 && Mpo.PresentId != 0u) {
                    AgxwExtLatchPendingPresentId(Adapter, Mpo.PresentId);
                    MpoNotified = TRUE;
                    if (InterlockedCompareExchange(&Adapter->ExtPipe.Active, 0, 0) == 0) {
                        (VOID)KeSetEvent(&Adapter->ExtPipe.VsyncEvent, IO_NO_INCREMENT, FALSE);
                    }
                }
                if (Period > 0 && FlipQpc != 0u && Freq > 0 &&
                    PresentT1 > PresentT0 &&
                    (PresentT1 - PresentT0) >= (Freq / 1000ll)) {
                    AgxwExtVsyncNudgePhase(Adapter, (LONGLONG)FlipQpc, Period);
                }
            }
        }
        goto Done;
    }
    AgxwExtUnlockSurfaces(Adapter);
    }

Done:
    if (!MpoNotified && Mpo.Kind == AGXW_DISPLAY_MPO3 && Mpo.PresentId != 0u) {
        /* Never strand a DWM MPO3 PresentId on a failed or early-exit flip.
         * While the external pipe is active and VSync is running, coalesce onto
         * the next VSync tick instead of firing an out-of-phase <1 ms spike. */
        if (InterlockedCompareExchange(&Adapter->ExtPipe.Active, 0, 0) != 0 &&
            InterlockedCompareExchange(&Adapter->ExtPipe.VsyncEnabled, 0, 0) != 0 &&
            InterlockedCompareExchange(&Adapter->ExtPipe.RemovalRequested, 0, 0) == 0) {
            AgxwExtLatchPendingPresentId(Adapter, Mpo.PresentId);
        } else {
            LONGLONG EffectivePa = (PrimaryAddress.QuadPart != 0)
                                       ? PrimaryAddress.QuadPart
                                       : InterlockedCompareExchange64(&Adapter->ExtPipe.DisplayedAddress, 0, 0);
            AgxwExtDeliverVsync(Adapter, Mpo.PresentId, EffectivePa, TRUE);
        }
    }
    (VOID)InterlockedExchange(&Adapter->ExtPipe.LastPresentStatus, (LONG)St);
    AgxwExtPublishDiag(Adapter, St, NeedsSnap, (ULONG)View.Format);
    if (HasExtIf) {
        ExtIf.Dereference(ExtIf.Context);
    }
    AgxwDereferenceDisplayAllocation(Adapter, View.Allocation);
}

VOID AgxwExtDisplayRequestRemoval(_Inout_ PAGXW_ADAPTER Adapter)
{
    if (Adapter == NULL || !Adapter->ExtPipe.Started) {
        return;
    }
    (VOID)KeClearEvent(&Adapter->ExtPipe.RemovalDoneEvent);
    KeMemoryBarrier();
    (VOID)InterlockedExchange(&Adapter->ExtPipe.RemovalRequested, 1);
    (VOID)KeSetEvent(&Adapter->ExtPipe.FlipEvent, IO_NO_INCREMENT, FALSE);
}

static VOID AgxwExtServiceRemoval(_Inout_ PAGXW_ADAPTER Adapter)
{
    HANDLE RevokeAlloc;
    BOOLEAN RangeRevoke;
    APPLE_DISPEXT_KERNEL_INTERFACE_V1 ExtIf;
    BOOLEAN HasIf;
    ULONG i;

    if (InterlockedCompareExchange(&Adapter->ExtPipe.RemovalRequested, 0, 0) == 0) {
        return;
    }
    RevokeAlloc = InterlockedCompareExchangePointer(
        &Adapter->DisplayRevokeAllocation, NULL, NULL);
    RangeRevoke =
        (InterlockedCompareExchange(&Adapter->DisplayRevokeActive, 0, 0) != 0);
    if (RevokeAlloc != NULL) {
        (VOID)InterlockedCompareExchangePointer(
            &Adapter->ExtPipe.PendingBltAllocation, NULL, RevokeAlloc);
        for (i = 0u; i < AGXW_EXT_FLIP_SLOT_COUNT; i++) {
            PAGXW_EXT_FLIP_SLOT Slot = &Adapter->ExtPipe.FlipSlots[i];
            if (InterlockedCompareExchange(&Slot->Ready, 0, 0) != 0 &&
                Slot->View.Allocation == RevokeAlloc &&
                InterlockedCompareExchange(&Slot->Ready, 0, 1) == 1) {
                HANDLE Alloc = Slot->View.Allocation;
                AGXW_DISPLAY_MPO_STATE Mpo = Slot->MpoState;
                InterlockedExchange(&Slot->Busy, 0);
                if (Mpo.Kind == AGXW_DISPLAY_MPO3 && Mpo.PresentId != 0u) {
                    AgxwExtDeliverVsync(
                        Adapter, Mpo.PresentId,
                        InterlockedCompareExchange64(&Adapter->ExtPipe.DisplayedAddress, 0, 0),
                        TRUE);
                }
                if (Alloc != NULL) {
                    AgxwDereferenceDisplayAllocation(Adapter, Alloc);
                }
            }
        }
    }
    HasIf = AppleDisplayLibraryGetExtInterface(&Adapter->Display, &ExtIf);
    AgxwExtLockSurfaces(Adapter);
    for (i = 0u; i < AGXW_EXT_SURFACE_COUNT; i++) {
        PAGXW_EXT_SURFACE S = &Adapter->ExtPipe.Surfaces[i];
        BOOLEAN Matched = FALSE;
        SIZE_T rIdx;
        if (!S->InUse) {
            continue;
        }
        if (RevokeAlloc != NULL && S->Allocation == RevokeAlloc) {
            Matched = TRUE;
        } else if (RangeRevoke && S->PhysicalReferences != NULL) {
            for (rIdx = 0u; rIdx < S->ReferenceCount; rIdx++) {
                const AGXW_DISPLAY_PHYSICAL_REFERENCE *r = &S->PhysicalReferences[rIdx];
                if (r->Retained != 0u &&
                    r->Fallback == AGXW_DISPLAY_REFERENCE_APERTURE &&
                    r->AperturePage < Adapter->DisplayRevokeFirstPage + Adapter->DisplayRevokePages &&
                    Adapter->DisplayRevokeFirstPage < r->AperturePage + 4u) {
                    Matched = TRUE;
                    break;
                }
            }
        }
        if (Matched) {
            if (S->ExtHandle == Adapter->ExtPipe.CurrentExtHandle) {
                Adapter->ExtPipe.CurrentExtHandle = NULL;
            }
            (VOID)InterlockedCompareExchangePointer(
                &Adapter->ExtPipe.DisplayedAllocation, NULL, S->Allocation);
            AgxwExtReleaseSurfaceSlotLocked(Adapter, S, HasIf ? &ExtIf : NULL);
        }
    }
    AgxwExtUnlockSurfaces(Adapter);
    if (HasIf) {
        ExtIf.Dereference(ExtIf.Context);
    }
    (VOID)InterlockedExchange(&Adapter->ExtPipe.RemovalRequested, 0);
    KeMemoryBarrier();
    (VOID)KeSetEvent(&Adapter->ExtPipe.RemovalDoneEvent, IO_NO_INCREMENT, FALSE);
    (VOID)KeSetEvent(&Adapter->DisplayApertureRemovalEvent, IO_NO_INCREMENT, FALSE);
}

static VOID AgxwExtVsyncWorkerThreadMain(_In_ PVOID StartContext)
{
    PAGXW_ADAPTER Adapter = (PAGXW_ADAPTER)StartContext;
    PVOID Events[2];
    GROUP_AFFINITY PrevAffinity;
    BOOLEAN PinnedPerf;

    PinnedPerf = AgxwPinCurrentThreadToPerfCores(&PrevAffinity);
    (VOID)KeSetPriorityThread(KeGetCurrentThread(), LOW_REALTIME_PRIORITY + 8);
    Events[0] = &Adapter->ExtPipe.StopEvent;
    Events[1] = &Adapter->ExtPipe.VsyncEvent;

    for (;;) {
        NTSTATUS WaitSt = KeWaitForMultipleObjects(
            2, Events, WaitAny, Executive, KernelMode, FALSE, NULL, NULL);
        if (WaitSt == STATUS_WAIT_0 ||
            InterlockedCompareExchange(&Adapter->ExtPipe.Stopping, 0, 0) != 0) {
            break;
        }
        if (WaitSt == STATUS_WAIT_1) {
            LONG64 PendingPid = InterlockedExchange64(
                &Adapter->ExtPipe.PendingMpo3PresentId, 0);
            if (PendingPid <= 0) {
                LONG Period = InterlockedCompareExchange(&Adapter->ExtPipe.ActiveVrrPeriod100ns, 0, 0);
                LONG64 Freq = AgxwExtVsyncQpcFrequency();
                LONG64 LastNotify = InterlockedCompareExchange64(&g_AgxwExtVsyncLastNotifyQpc, 0, 0);
                LONGLONG NowQpc = AgxwQpcAnyIrql();
                LONGLONG PeriodQpc;
                if (Period <= 0) {
                    Period = InterlockedCompareExchange(&Adapter->ExtPipe.Period100ns, 0, 0);
                }
                PeriodQpc = (Period > 0 && Freq > 0) ? AgxwExtVsyncPeriodQpc(Period, Freq) : 0;
                if (LastNotify > 0 && NowQpc > LastNotify && PeriodQpc > 0 &&
                    (NowQpc - LastNotify) < ((PeriodQpc * 3) / 4)) {
                    continue;
                }
            }
            AgxwExtDeliverVsync(
                Adapter,
                (PendingPid > 0) ? (ULONG64)PendingPid : 0u,
                InterlockedCompareExchange64(&Adapter->ExtPipe.DisplayedAddress, 0, 0),
                TRUE);
        }
    }
    if (PinnedPerf) {
        KeRevertToUserGroupAffinityThread(&PrevAffinity);
    }
    PsTerminateSystemThread(STATUS_SUCCESS);
}

static VOID AgxwExtWorkerThreadMain(_In_ PVOID StartContext)
{
    PAGXW_ADAPTER Adapter = (PAGXW_ADAPTER)StartContext;
    PVOID Events[2];
    GROUP_AFFINITY PrevAffinity;
    BOOLEAN PinnedPerf;

    PinnedPerf = AgxwPinCurrentThreadToPerfCores(&PrevAffinity);
    (VOID)KeSetPriorityThread(KeGetCurrentThread(), LOW_REALTIME_PRIORITY + 8);
    Events[0] = &Adapter->ExtPipe.StopEvent;
    Events[1] = &Adapter->ExtPipe.FlipEvent;

    for (;;) {
        NTSTATUS WaitSt = KeWaitForMultipleObjects(
            2, Events, WaitAny, Executive, KernelMode, FALSE, NULL, NULL);
        if (WaitSt == STATUS_WAIT_0 ||
            InterlockedCompareExchange(&Adapter->ExtPipe.Stopping, 0, 0) != 0) {
            break;
        }
        if (WaitSt == STATUS_WAIT_1) {
            if (InterlockedExchange(&Adapter->ExtPipe.NeedInvalidateHandles, 0) != 0) {
                APPLE_DISPEXT_KERNEL_INTERFACE_V1 ExtIf;
                BOOLEAN HasIf = AppleDisplayLibraryGetExtInterface(&Adapter->Display, &ExtIf);
                ULONG j;
                AgxwExtLockSurfaces(Adapter);
                Adapter->ExtPipe.CurrentExtHandle = NULL;
                for (j = 0u; j < AGXW_EXT_SURFACE_COUNT; j++) {
                    AgxwExtReleaseSurfaceSlotLocked(
                        Adapter, &Adapter->ExtPipe.Surfaces[j], HasIf ? &ExtIf : NULL);
                }
                for (j = 0u; j < 2u; j++) {
                    Adapter->ExtPipe.Snapshots[j].ExtHandle = NULL;
                    Adapter->ExtPipe.Snapshots[j].Iova = 0u;
                }
                AgxwExtUnlockSurfaces(Adapter);
                if (HasIf) {
                    ExtIf.Dereference(ExtIf.Context);
                }
            }
            for (;;) {
                ULONG Best = AGXW_EXT_FLIP_SLOT_COUNT;
                ULONG64 BestGen = ~0ULL;
                ULONG i;
                AgxwExtServiceRemoval(Adapter);
                for (i = 0u; i < AGXW_EXT_FLIP_SLOT_COUNT; i++) {
                    if (InterlockedCompareExchange(&Adapter->ExtPipe.FlipSlots[i].Ready, 0, 0) != 0 &&
                        Adapter->ExtPipe.FlipSlots[i].Generation < BestGen) {
                        BestGen = Adapter->ExtPipe.FlipSlots[i].Generation;
                        Best = i;
                    }
                }
                if (Best < AGXW_EXT_FLIP_SLOT_COUNT) {
                    AGXW_EXT_FLIP_SLOT Local = Adapter->ExtPipe.FlipSlots[Best];
                    InterlockedExchange(&Adapter->ExtPipe.FlipSlots[Best].Ready, 0);
                    InterlockedExchange(&Adapter->ExtPipe.FlipSlots[Best].Busy, 0);
                    AgxwExtProcessFlipSlot(Adapter, &Local);
                    continue;
                }
                {
                    HANDLE BltAlloc = (HANDLE)InterlockedExchangePointer(
                        &Adapter->ExtPipe.PendingBltAllocation, NULL);
                    PHYSICAL_ADDRESS BltAddr;
                    AGXW_EXT_FLIP_SLOT Local;
                    if (BltAlloc == NULL) {
                        LONG64 DroppedPid = InterlockedExchange64(
                            &Adapter->ExtPipe.DroppedMpoPresentId, 0);
                        if (DroppedPid > 0) {
                            if (InterlockedCompareExchange(&Adapter->ExtPipe.Active, 0, 0) != 0 &&
                                InterlockedCompareExchange(&Adapter->ExtPipe.VsyncEnabled, 0, 0) != 0 &&
                                InterlockedCompareExchange(&Adapter->ExtPipe.RemovalRequested, 0, 0) == 0) {
                                AgxwExtLatchPendingPresentId(Adapter, (ULONG64)DroppedPid);
                            } else {
                                AgxwExtDeliverVsync(
                                    Adapter, (ULONG64)DroppedPid,
                                    InterlockedCompareExchange64(
                                        &Adapter->ExtPipe.DisplayedAddress, 0, 0),
                                    FALSE);
                            }
                            continue;
                        }
                        AgxwExtServiceRemoval(Adapter);
                        break;
                    }
                    BltAddr.QuadPart = InterlockedCompareExchange64(
                        &Adapter->ExtPipe.PendingBltAddress, 0, 0);
                    RtlZeroMemory(&Local, sizeof(Local));
                    if (AgxwReferenceDisplayAllocation(Adapter, BltAlloc, &Local.View)) {
                        Local.PrimaryAddress = BltAddr;
                        Local.Generation = (ULONG64)InterlockedIncrement64(
                            &Adapter->ExtPipe.FlipGen);
                        AgxwExtProcessFlipSlot(Adapter, &Local);
                    }
                }
            }
        }
    }
    if (PinnedPerf) {
        KeRevertToUserGroupAffinityThread(&PrevAffinity);
    }
    PsTerminateSystemThread(STATUS_SUCCESS);
}

static VOID AgxwExtOnStateChanged(
    _In_opt_ PVOID Context,
    _In_ BOOLEAN Connected,
    _In_ BOOLEAN Committed)
{
    PAGXW_ADAPTER Adapter = (PAGXW_ADAPTER)Context;
    UINT W = 0u, H = 0u, Period100ns = 0u;
    BOOLEAN Active = (Connected && Committed);

    if (Adapter == NULL) {
        return;
    }
    AppleDisplayLibraryGetExtActiveMode(
        &Adapter->Display, &W, &H, &Period100ns, NULL, NULL, NULL);
    if (Period100ns == 0u) {
        Period100ns = 50000u; /* 200 Hz default until commit sets exact period */
    }
    {
        LONG PrevPeriod = InterlockedExchange(&Adapter->ExtPipe.Period100ns, (LONG)Period100ns);
        InterlockedExchange(&Adapter->ExtPipe.Active, Active ? 1 : 0);
        if (!Active) {
            Adapter->ExtPipe.CurrentExtHandle = NULL;
            (VOID)InterlockedExchangePointer(&Adapter->ExtPipe.DisplayedAllocation, NULL);
            (VOID)InterlockedExchangePointer(&Adapter->ExtPipe.PendingBltAllocation, NULL);
            if (InterlockedCompareExchange64(&Adapter->ExtPipe.PendingMpo3PresentId, 0, 0) > 0) {
                (VOID)KeSetEvent(&Adapter->ExtPipe.VsyncEvent, IO_NO_INCREMENT, FALSE);
            }
            AgxwExtDisplaySyncVsyncTimer(Adapter);
            if (!Connected) {
                InterlockedExchange(&Adapter->ExtPipe.NeedInvalidateHandles, 1);
                KeSetEvent(&Adapter->ExtPipe.FlipEvent, IO_NO_INCREMENT, FALSE);
            }
        } else {
            if (PrevPeriod != (LONG)Period100ns) {
                (VOID)InterlockedExchange64(&g_AgxwExtVsyncNextDueQpc, 0);
                (VOID)InterlockedExchange(&g_AgxwExtVsyncArmedPeriod100ns, 0);
            }
            AgxwExtDisplaySyncVsyncTimer(Adapter);
        }
    }
}

VOID AgxwExtDisplaySyncVsyncTimer(_Inout_ PAGXW_ADAPTER Adapter)
{
    LONG Period;
    if (Adapter == NULL || !Adapter->ExtPipe.Started ||
        Adapter->ExtPipe.VsyncTimer == NULL) {
        return;
    }
    if (InterlockedCompareExchange(&Adapter->ExtPipe.VsyncEnabled, 0, 0) != 0 &&
        InterlockedCompareExchange(&Adapter->ExtPipe.Stopping, 0, 0) == 0) {
        Period = InterlockedCompareExchange(&Adapter->ExtPipe.ActiveVrrPeriod100ns, 0, 0);
        if (Period <= 0) {
            Period = InterlockedCompareExchange(&Adapter->ExtPipe.Period100ns, 0, 0);
        }
        if (Period <= 0) Period = 50000;
        if (InterlockedCompareExchange64(&g_AgxwExtVsyncNextDueQpc, 0, 0) == 0 ||
            InterlockedCompareExchange(&g_AgxwExtVsyncArmedPeriod100ns, 0, 0) != Period) {
            (VOID)InterlockedExchange(&g_AgxwExtVsyncArmedPeriod100ns, Period);
            AgxwExtVsyncArmFromNow(Adapter, Period);
        }
    } else {
        (VOID)ExCancelTimer(Adapter->ExtPipe.VsyncTimer, NULL);
        (VOID)InterlockedExchange64(&g_AgxwExtVsyncNextDueQpc, 0);
        (VOID)InterlockedExchange(&g_AgxwExtVsyncArmedPeriod100ns, 0);
    }
}

NTSTATUS AgxwExtControlVsync(
    _Inout_ PAGXW_ADAPTER Adapter,
    _In_ DXGK_INTERRUPT_TYPE InterruptType,
    _In_ BOOLEAN EnableInterrupt)
{
    if (Adapter == NULL) {
        return STATUS_INVALID_PARAMETER;
    }
    if (InterruptType != DXGK_INTERRUPT_CRTC_VSYNC &&
        InterruptType != DXGK_INTERRUPT_CRTC_VSYNC_WITH_MULTIPLANE_OVERLAY &&
        InterruptType != DXGK_INTERRUPT_CRTC_VSYNC_WITH_MULTIPLANE_OVERLAY2) {
        return STATUS_NOT_IMPLEMENTED;
    }
    if (EnableInterrupt) {
        if (InterlockedCompareExchange(&Adapter->TunableSuppressVsync, 0, 0) != 0) {
            (VOID)InterlockedExchange(&Adapter->ExtPipe.VsyncEnabled, 0);
            (VOID)InterlockedExchange(&Adapter->ExtPipe.VsyncLegacyEnabled, 0);
            (VOID)InterlockedExchange(&Adapter->ExtPipe.VsyncMpoEnabled, 0);
            (VOID)InterlockedExchange(&Adapter->ExtPipe.VsyncMpo2Enabled, 0);
            if (Adapter->ExtPipe.VsyncTimer != NULL) {
                (VOID)ExCancelTimer(Adapter->ExtPipe.VsyncTimer, NULL);
            }
            (VOID)InterlockedExchange64(&g_AgxwExtVsyncNextDueQpc, 0);
            (VOID)InterlockedExchange(&g_AgxwExtVsyncArmedPeriod100ns, 0);
            return STATUS_SUCCESS;
        }
        if (InterruptType == DXGK_INTERRUPT_CRTC_VSYNC) {
            (VOID)InterlockedExchange(&Adapter->ExtPipe.VsyncLegacyEnabled, 1);
        } else if (InterruptType == DXGK_INTERRUPT_CRTC_VSYNC_WITH_MULTIPLANE_OVERLAY) {
            (VOID)InterlockedExchange(&Adapter->ExtPipe.VsyncMpoEnabled, 1);
        } else {
            (VOID)InterlockedExchange(&Adapter->ExtPipe.VsyncMpo2Enabled, 1);
        }
        (VOID)InterlockedExchange(&Adapter->ExtPipe.VsyncEnabled, 1);
    } else {
        LONG anyEnabled;
        if (InterruptType == DXGK_INTERRUPT_CRTC_VSYNC) {
            (VOID)InterlockedExchange(&Adapter->ExtPipe.VsyncLegacyEnabled, 0);
        } else if (InterruptType == DXGK_INTERRUPT_CRTC_VSYNC_WITH_MULTIPLANE_OVERLAY) {
            (VOID)InterlockedExchange(&Adapter->ExtPipe.VsyncMpoEnabled, 0);
        } else {
            (VOID)InterlockedExchange(&Adapter->ExtPipe.VsyncMpo2Enabled, 0);
        }
        anyEnabled =
            InterlockedCompareExchange(&Adapter->ExtPipe.VsyncLegacyEnabled, 0, 0) |
            InterlockedCompareExchange(&Adapter->ExtPipe.VsyncMpoEnabled, 0, 0) |
            InterlockedCompareExchange(&Adapter->ExtPipe.VsyncMpo2Enabled, 0, 0);
        (VOID)InterlockedExchange(&Adapter->ExtPipe.VsyncEnabled, anyEnabled != 0 ? 1 : 0);
    }
    AgxwExtDisplaySyncVsyncTimer(Adapter);
    return STATUS_SUCCESS;
}

NTSTATUS AgxwExtSetVidPnSourceAddress(
    _Inout_ PAGXW_ADAPTER Adapter,
    _In_ const DXGKARG_SETVIDPNSOURCEADDRESS *Args,
    _In_opt_ const AGXW_DISPLAY_MPO_STATE *MpoState)
{
    PAGXW_EXT_FLIP_SLOT Slot = NULL;
    AGXW_DISPLAY_ALLOCATION_VIEW View;
    ULONG i;
    LONG64 Gen;

    if (Adapter == NULL || Args == NULL) {
        return STATUS_INVALID_PARAMETER;
    }
    if (!Adapter->ExtPipe.Started ||
        InterlockedCompareExchange(&Adapter->ExtPipe.Stopping, 0, 0) != 0) {
        return STATUS_SUCCESS;
    }
    for (i = 0u; i < AGXW_EXT_FLIP_SLOT_COUNT; i++) {
        if (InterlockedCompareExchange(&Adapter->ExtPipe.FlipSlots[i].Busy, 1, 0) == 0) {
            Slot = &Adapter->ExtPipe.FlipSlots[i];
            break;
        }
    }
    if (Slot == NULL) {
        if (MpoState != NULL && MpoState->Kind == AGXW_DISPLAY_MPO3 &&
            MpoState->PresentId != 0u) {
            LONG64 Incoming = (LONG64)MpoState->PresentId;
            LONG64 Cur = InterlockedCompareExchange64(
                &Adapter->ExtPipe.DroppedMpoPresentId, 0, 0);
            while (Incoming > Cur) {
                LONG64 Seen = InterlockedCompareExchange64(
                    &Adapter->ExtPipe.DroppedMpoPresentId, Incoming, Cur);
                if (Seen == Cur) break;
                Cur = Seen;
            }
            (VOID)KeInsertQueueDpc(&Adapter->ExtPipe.FlipKickDpc, NULL, NULL);
        }
        return STATUS_SUCCESS;
    }
    RtlZeroMemory(&View, sizeof(View));
    if (Args->hAllocation != NULL &&
        !AgxwReferenceDisplayAllocation(Adapter, Args->hAllocation, &View)) {
        InterlockedExchange(&Slot->Busy, 0);
        return STATUS_INVALID_PARAMETER;
    }
    if (View.Allocation != NULL &&
        InterlockedCompareExchangePointer(
            &Adapter->DisplayRevokeAllocation, NULL, NULL) == View.Allocation) {
        AgxwDereferenceDisplayAllocation(Adapter, View.Allocation);
        InterlockedExchange(&Slot->Busy, 0);
        if (MpoState != NULL && MpoState->Kind == AGXW_DISPLAY_MPO3 &&
            MpoState->PresentId != 0u) {
            LONG64 Incoming = (LONG64)MpoState->PresentId;
            LONG64 Cur = InterlockedCompareExchange64(
                &Adapter->ExtPipe.DroppedMpoPresentId, 0, 0);
            while (Incoming > Cur) {
                LONG64 Seen = InterlockedCompareExchange64(
                    &Adapter->ExtPipe.DroppedMpoPresentId, Incoming, Cur);
                if (Seen == Cur) break;
                Cur = Seen;
            }
            (VOID)KeInsertQueueDpc(&Adapter->ExtPipe.FlipKickDpc, NULL, NULL);
        }
        return STATUS_SUCCESS;
    }
    if (View.Allocation != NULL) {
        (VOID)InterlockedExchangePointer(
            &Adapter->ExtPipe.DisplayedAllocation, View.Allocation);
    }
    Gen = InterlockedIncrement64(&Adapter->ExtPipe.FlipGen);
    Slot->View = View;
    Slot->PrimaryAddress = Args->PrimaryAddress;
    Slot->Generation = (ULONG64)Gen;
    Slot->FlipImmediate = Args->Flags.FlipImmediate ? TRUE : FALSE;
    Slot->Duration = Args->Duration;
    if (MpoState != NULL) {
        Slot->MpoState = *MpoState;
    } else {
        RtlZeroMemory(&Slot->MpoState, sizeof(Slot->MpoState));
    }
    KeMemoryBarrier();
    InterlockedExchange(&Slot->Ready, 1);
    (VOID)KeInsertQueueDpc(&Adapter->ExtPipe.FlipKickDpc, NULL, NULL);
    return STATUS_SUCCESS;
}

NTSTATUS AgxwExtQueueFlipForBlt(
    _Inout_ PAGXW_ADAPTER Adapter,
    _In_ HANDLE Allocation,
    _In_ PHYSICAL_ADDRESS PrimaryAddress)
{
    if (Adapter == NULL || Allocation == NULL) {
        return STATUS_INVALID_PARAMETER;
    }
    if (!Adapter->ExtPipe.Started ||
        InterlockedCompareExchange(&Adapter->ExtPipe.Active, 0, 0) == 0 ||
        InterlockedCompareExchange(&Adapter->ExtPipe.Stopping, 0, 0) != 0) {
        return STATUS_SUCCESS;
    }
    (VOID)InterlockedExchange64(&Adapter->ExtPipe.PendingBltAddress, PrimaryAddress.QuadPart);
    (VOID)InterlockedExchangePointer(&Adapter->ExtPipe.PendingBltAllocation, Allocation);
    (VOID)InterlockedIncrement64(&Adapter->ExtPipe.BltFlipCount);
    (VOID)KeInsertQueueDpc(&Adapter->ExtPipe.FlipKickDpc, NULL, NULL);
    return STATUS_SUCCESS;
}

VOID AgxwExtDisplayEvictAllocation(
    _Inout_ PAGXW_ADAPTER Adapter,
    _In_ HANDLE Allocation)
{
    APPLE_DISPEXT_KERNEL_INTERFACE_V1 ExtIf;
    BOOLEAN HasIf = FALSE;
    ULONG i;

    if (Adapter == NULL || Allocation == NULL || !Adapter->ExtPipe.Started ||
        KeGetCurrentIrql() != PASSIVE_LEVEL) {
        return;
    }
    (VOID)InterlockedCompareExchangePointer(
        &Adapter->ExtPipe.DisplayedAllocation, NULL, Allocation);
    (VOID)InterlockedCompareExchangePointer(
        &Adapter->ExtPipe.PendingBltAllocation, NULL, Allocation);
    HasIf = AppleDisplayLibraryGetExtInterface(&Adapter->Display, &ExtIf);
    AgxwExtLockSurfaces(Adapter);
    for (i = 0u; i < AGXW_EXT_SURFACE_COUNT; i++) {
        PAGXW_EXT_SURFACE S = &Adapter->ExtPipe.Surfaces[i];
        if (S->InUse && S->Allocation == Allocation) {
            if (S->ExtHandle == Adapter->ExtPipe.CurrentExtHandle) {
                Adapter->ExtPipe.CurrentExtHandle = NULL;
            }
            AgxwExtReleaseSurfaceSlotLocked(Adapter, S, HasIf ? &ExtIf : NULL);
        }
    }
    AgxwExtUnlockSurfaces(Adapter);
    if (HasIf) {
        ExtIf.Dereference(ExtIf.Context);
    }
}

NTSTATUS AgxwExtDisplayStart(_Inout_ PAGXW_ADAPTER Adapter)
{
    HANDLE ThreadHandle = NULL;
    NTSTATUS St;

    if (Adapter == NULL) {
        return STATUS_INVALID_PARAMETER;
    }
    if (Adapter->ExtPipe.Started) {
        return STATUS_SUCCESS;
    }
    RtlZeroMemory(&Adapter->ExtPipe, sizeof(Adapter->ExtPipe));
    KeInitializeMutex(&Adapter->ExtPipe.SurfaceLock, 0);
    KeInitializeEvent(&Adapter->ExtPipe.RemovalDoneEvent, NotificationEvent, TRUE);
    KeInitializeEvent(&Adapter->ExtPipe.StopEvent, NotificationEvent, FALSE);
    KeInitializeEvent(&Adapter->ExtPipe.FlipEvent, SynchronizationEvent, FALSE);
    KeInitializeEvent(&Adapter->ExtPipe.VsyncEvent, SynchronizationEvent, FALSE);
    KeInitializeDpc(&Adapter->ExtPipe.FlipKickDpc, AgxwExtFlipKickDpc, Adapter);
    KeInitializeSpinLock(&g_AgxwExtVsyncScheduleLock);
    (VOID)InterlockedExchange64(&g_AgxwExtVsyncNextDueQpc, 0);
    (VOID)InterlockedExchange(&g_AgxwExtVsyncArmedPeriod100ns, 0);
    ExInitializeRundownProtection(&Adapter->ExtPipe.VsyncRundown);
    InterlockedExchange(&Adapter->ExtPipe.Period100ns, 50000);
    Adapter->ExtPipe.VsyncTimer = ExAllocateTimer(
        AgxwExtVsyncTimerCallback, Adapter, EX_TIMER_HIGH_RESOLUTION);

    St = PsCreateSystemThread(
        &ThreadHandle, THREAD_ALL_ACCESS, NULL, NULL, NULL,
        AgxwExtWorkerThreadMain, Adapter);
    if (!NT_SUCCESS(St)) {
        if (Adapter->ExtPipe.VsyncTimer != NULL) {
            (VOID)ExDeleteTimer(Adapter->ExtPipe.VsyncTimer, TRUE, TRUE, NULL);
            Adapter->ExtPipe.VsyncTimer = NULL;
        }
        return St;
    }
    St = ObReferenceObjectByHandle(
        ThreadHandle, THREAD_ALL_ACCESS, *PsThreadType, KernelMode,
        (PVOID *)&Adapter->ExtPipe.WorkerThread, NULL);
    ZwClose(ThreadHandle);
    if (!NT_SUCCESS(St)) {
        Adapter->ExtPipe.WorkerThread = NULL;
        return St;
    }
    {
        HANDLE VsyncHandle = NULL;
        NTSTATUS Vst = PsCreateSystemThread(
            &VsyncHandle, THREAD_ALL_ACCESS, NULL, NULL, NULL,
            AgxwExtVsyncWorkerThreadMain, Adapter);
        if (!NT_SUCCESS(Vst)) {
            InterlockedExchange(&Adapter->ExtPipe.Stopping, 1);
            KeSetEvent(&Adapter->ExtPipe.StopEvent, IO_NO_INCREMENT, FALSE);
            (VOID)KeWaitForSingleObject(
                Adapter->ExtPipe.WorkerThread, Executive, KernelMode, FALSE, NULL);
            ObDereferenceObject(Adapter->ExtPipe.WorkerThread);
            Adapter->ExtPipe.WorkerThread = NULL;
            if (Adapter->ExtPipe.VsyncTimer != NULL) {
                (VOID)ExDeleteTimer(Adapter->ExtPipe.VsyncTimer, TRUE, TRUE, NULL);
                Adapter->ExtPipe.VsyncTimer = NULL;
            }
            return Vst;
        }
        Vst = ObReferenceObjectByHandle(
            VsyncHandle, THREAD_ALL_ACCESS, *PsThreadType, KernelMode,
            (PVOID *)&Adapter->ExtPipe.VsyncWorkerThread, NULL);
        ZwClose(VsyncHandle);
        if (!NT_SUCCESS(Vst)) {
            Adapter->ExtPipe.VsyncWorkerThread = NULL;
            InterlockedExchange(&Adapter->ExtPipe.Stopping, 1);
            KeSetEvent(&Adapter->ExtPipe.StopEvent, IO_NO_INCREMENT, FALSE);
            (VOID)KeWaitForSingleObject(
                Adapter->ExtPipe.WorkerThread, Executive, KernelMode, FALSE, NULL);
            ObDereferenceObject(Adapter->ExtPipe.WorkerThread);
            Adapter->ExtPipe.WorkerThread = NULL;
            if (Adapter->ExtPipe.VsyncTimer != NULL) {
                (VOID)ExDeleteTimer(Adapter->ExtPipe.VsyncTimer, TRUE, TRUE, NULL);
                Adapter->ExtPipe.VsyncTimer = NULL;
            }
            return Vst;
        }
    }
    Adapter->ExtPipe.Started = TRUE;
    AppleDisplayLibraryRegisterExtStateCallback(
        &Adapter->Display, AgxwExtOnStateChanged, Adapter);
    {
        BOOLEAN eConn = FALSE, eComm = FALSE;
        AppleDisplayLibraryGetExtActiveMode(
            &Adapter->Display, NULL, NULL, NULL, NULL, &eConn, &eComm);
        if (eConn || eComm) {
            AgxwExtOnStateChanged(Adapter, eConn, eComm);
        }
    }
    return STATUS_SUCCESS;
}

VOID AgxwExtDisplayQuiesce(_Inout_ PAGXW_ADAPTER Adapter)
{
    APPLE_DISPEXT_KERNEL_INTERFACE_V1 ExtIf;
    BOOLEAN HasIf;
    ULONG i;

    if (Adapter == NULL || !Adapter->ExtPipe.Started) {
        return;
    }
    AppleDisplayLibraryRegisterExtStateCallback(&Adapter->Display, NULL, NULL);
    InterlockedExchange(&Adapter->ExtPipe.Active, 0);
    InterlockedExchange(&Adapter->ExtPipe.Stopping, 1);
    InterlockedExchange(&Adapter->ExtPipe.VsyncEnabled, 0);
    InterlockedExchange(&Adapter->ExtPipe.VsyncLegacyEnabled, 0);
    InterlockedExchange(&Adapter->ExtPipe.VsyncMpoEnabled, 0);
    InterlockedExchange(&Adapter->ExtPipe.VsyncMpo2Enabled, 0);
    InterlockedExchange(&Adapter->ExtPipe.ActiveVrrPeriod100ns, 0);
    (VOID)InterlockedExchangePointer(&Adapter->ExtPipe.DisplayedAllocation, NULL);
    (VOID)InterlockedExchangePointer(&Adapter->ExtPipe.PendingBltAllocation, NULL);
    (VOID)InterlockedExchange64(&Adapter->ExtPipe.DroppedMpoPresentId, 0);
    (VOID)InterlockedExchange64(&Adapter->ExtPipe.PendingMpo3PresentId, 0);
    (VOID)InterlockedExchange(&Adapter->ExtPipe.RemovalRequested, 0);
    (VOID)KeSetEvent(&Adapter->ExtPipe.RemovalDoneEvent, IO_NO_INCREMENT, FALSE);
    if (Adapter->ExtPipe.VsyncTimer != NULL) {
        (VOID)ExCancelTimer(Adapter->ExtPipe.VsyncTimer, NULL);
    }
    (VOID)InterlockedExchange64(&g_AgxwExtVsyncNextDueQpc, 0);
    (VOID)InterlockedExchange(&g_AgxwExtVsyncArmedPeriod100ns, 0);
    KeSetEvent(&Adapter->ExtPipe.StopEvent, IO_NO_INCREMENT, FALSE);
    if (Adapter->ExtPipe.VsyncWorkerThread != NULL) {
        (VOID)KeWaitForSingleObject(
            Adapter->ExtPipe.VsyncWorkerThread, Executive, KernelMode, FALSE, NULL);
        ObDereferenceObject(Adapter->ExtPipe.VsyncWorkerThread);
        Adapter->ExtPipe.VsyncWorkerThread = NULL;
    }
    if (Adapter->ExtPipe.WorkerThread != NULL) {
        (VOID)KeWaitForSingleObject(
            Adapter->ExtPipe.WorkerThread, Executive, KernelMode, FALSE, NULL);
        ObDereferenceObject(Adapter->ExtPipe.WorkerThread);
        Adapter->ExtPipe.WorkerThread = NULL;
    }
    HasIf = AppleDisplayLibraryGetExtInterface(&Adapter->Display, &ExtIf);
    AgxwExtLockSurfaces(Adapter);
    for (i = 0u; i < AGXW_EXT_SURFACE_COUNT; i++) {
        AgxwExtReleaseSurfaceSlotLocked(
            Adapter, &Adapter->ExtPipe.Surfaces[i], HasIf ? &ExtIf : NULL);
    }
    for (i = 0u; i < 2u; i++) {
        AgxwExtFreeSnapshotSlot(&Adapter->ExtPipe.Snapshots[i], HasIf ? &ExtIf : NULL);
    }
    AgxwExtUnlockSurfaces(Adapter);
    if (HasIf) {
        ExtIf.Dereference(ExtIf.Context);
    }
    for (i = 0u; i < AGXW_EXT_FLIP_SLOT_COUNT; i++) {
        if (InterlockedExchange(&Adapter->ExtPipe.FlipSlots[i].Busy, 0) != 0 &&
            Adapter->ExtPipe.FlipSlots[i].View.Allocation != NULL) {
            AgxwDereferenceDisplayAllocation(
                Adapter, Adapter->ExtPipe.FlipSlots[i].View.Allocation);
            Adapter->ExtPipe.FlipSlots[i].View.Allocation = NULL;
        }
        InterlockedExchange(&Adapter->ExtPipe.FlipSlots[i].Ready, 0);
    }
    Adapter->ExtPipe.Started = FALSE;
}

VOID AgxwExtDisplayFinalize(_Inout_ PAGXW_ADAPTER Adapter)
{
    ULONG i;
    if (Adapter == NULL) {
        return;
    }
    AgxwExtDisplayQuiesce(Adapter);
    if (Adapter->ExtPipe.VsyncTimer != NULL) {
        (VOID)ExDeleteTimer(Adapter->ExtPipe.VsyncTimer, TRUE, TRUE, NULL);
        Adapter->ExtPipe.VsyncTimer = NULL;
    }
    if (InterlockedExchange(&Adapter->ExtPipe.VsyncRundownDone, 1) == 0) {
        ExWaitForRundownProtectionRelease(&Adapter->ExtPipe.VsyncRundown);
    }
    for (i = 0u; i < AGXW_EXT_SURFACE_COUNT; i++) {
        if (Adapter->ExtPipe.Surfaces[i].PhysicalReferences != NULL) {
            ExFreePoolWithTag(Adapter->ExtPipe.Surfaces[i].PhysicalReferences, AGXW_EXT_POOL_TAG);
            Adapter->ExtPipe.Surfaces[i].PhysicalReferences = NULL;
        }
        if (Adapter->ExtPipe.Surfaces[i].PhysicalPages != NULL) {
            ExFreePoolWithTag(Adapter->ExtPipe.Surfaces[i].PhysicalPages, AGXW_EXT_POOL_TAG);
            Adapter->ExtPipe.Surfaces[i].PhysicalPages = NULL;
        }
    }
}

#endif /* APPLE_DISPLAY_HAS_EXT_TARGET */
