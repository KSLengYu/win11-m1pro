/* SPDX-License-Identifier: MIT */
/*
 * WDDM 2 process identity and VidMm root-page-table publication.
 *
 * CreateProcess gives every dxgkrnl process an explicit nonpaged KMD object.
 * One physical adapter means exactly one PASID slot is accepted. Dxgkrnl may
 * omit pPasid when the platform does not expose a GPUVA IOMMU PASID; that
 * single implicit slot is represented by PASID 0. CreateDevice copies this
 * object into the portable VM's process_cookie, which lets
 * SetRootPageTable resolve hContext -> VM -> process without guessing from an
 * opaque handle.
 *
 * VidMm owns the root allocation. The driver only replaces the temporary
 * root used to create the ASID with VidMm's 16 KiB-aligned physical address.
 * The portable UAT transaction publishes the new TTBR before freeing the old
 * driver-owned root; failure preserves the old hardware binding. Because the
 * DDI has no return value, any failure is latched for later execution paths.
 * BuildPagingBuffer deliberately remains usable so a bad root notification
 * cannot wedge VidMm's paging thread forever.
 */

#include "AppleAgxWddm.h"
#include "agxw_agx3_boot.h"

#define AGXW_PROCESS_POOL_TAG 'PXGA'
#define AGXW_PROCESS_SUPPORTED_FLAGS 0x3u
#define AGXW_PROCESS_FLAG_SYSTEM 0x1u /* DXGK_CREATEPROCESSFLAGS.SystemProcess */

/* Security fix 1a (FAILURE-MODEL.md F1). The G14 backend reserves nothing
 * with dxgkrnl (DRIVERCAPS internal VA range 0/0, AppleAgxWddmCaps.c); its
 * carve-out is enforced by its own VA validator. G17 additionally reserves
 * the leaf-aligned part of the driver range per process with
 * DxgkCbReserveGpuVirtualAddressRange (AllowUserModeMapping = 0), so VidMm
 * never places a client mapping there. The 28 MiB head that shares the first
 * leaf with client pages is guarded by the paging path. PASSIVE, no lock. */
static VOID AgxwG17ReserveDriverRange(PAGXW_ADAPTER Adapter, PAGXW_PROCESS Process)
{
    DXGKARGCB_RESERVEGPUVIRTUALADDRESSRANGE args;
    const struct agxw_hardware_profile *profile = AgxwHardwareProfile(Adapter);
    const uint64_t leaf_coverage = (UINT64_C(1) << 13) * AGXW_WDDM_PAGE_SIZE;
    uint64_t base = 0, size = 0;
    uint64_t base2 = 0, size2 = 0;
    NTSTATUS status;

    /* VidMm's leaf covers 2^13 logical 4 KiB entries (AgxwProfileLevelDesc). */
    if (agxw_profile_driver_reservation(profile, leaf_coverage, &base, &size) != 0 ||
        Adapter->DxgkInterfaceSize <
            RTL_SIZEOF_THROUGH_FIELD(DXGKRNL_INTERFACE,
                                     DxgkCbReserveGpuVirtualAddressRange) ||
        Adapter->DxgkInterface.DxgkCbReserveGpuVirtualAddressRange == NULL) {
        Process->G17Reservation = AGXW_G17_RESERVATION_UNAVAILABLE;
        AgxwG17RenderJournal(Adapter, AGXW_G17_DDI_CREATE_PROCESS,
                             AGXW_G17_REASON_RESERVATION, STATUS_NOT_SUPPORTED,
                             0u, base);
        return;
    }
    /* Written before the call: a hang inside dxgkrnl leaves this entry. */
    AgxwG17RenderJournal(Adapter, AGXW_G17_DDI_CREATE_PROCESS,
                         AGXW_G17_REASON_RESERVATION, STATUS_PENDING, 0u, base);
    RtlZeroMemory(&args, sizeof(args));
    args.hDxgkProcess = Process->DxgkProcess;
    args.SizeInBytes = size;
    args.Alignment = (UINT)leaf_coverage;
    args.BaseAddress = base;
    args.Flags = 0u; /* AllowUserModeMapping = 0 */
    status = Adapter->DxgkInterface.DxgkCbReserveGpuVirtualAddressRange(
        Adapter->DxgkInterface.DeviceHandle, &args);
    Process->G17ReservationStatus = status;
    Process->G17ReservedBase = args.StartVirtualAddress;
    Process->G17Reservation =
        NT_SUCCESS(status) && args.StartVirtualAddress == base
            ? AGXW_G17_RESERVATION_OK
            : AGXW_G17_RESERVATION_FAILED;
    if (Process->G17Reservation == AGXW_G17_RESERVATION_OK &&
        agxw_profile_driver_reservation_secondary(profile, leaf_coverage,
                                                  &base2, &size2) == 0) {
        DXGKARGCB_RESERVEGPUVIRTUALADDRESSRANGE args2;
        NTSTATUS status2;

        RtlZeroMemory(&args2, sizeof(args2));
        args2.hDxgkProcess = Process->DxgkProcess;
        args2.SizeInBytes = size2;
        args2.Alignment = (UINT)leaf_coverage;
        args2.BaseAddress = base2;
        args2.Flags = 0u; /* AllowUserModeMapping = 0 */
        status2 = Adapter->DxgkInterface.DxgkCbReserveGpuVirtualAddressRange(
            Adapter->DxgkInterface.DeviceHandle, &args2);
        if (!NT_SUCCESS(status2) || args2.StartVirtualAddress != base2) {
            Process->G17ReservationStatus = status2;
            Process->G17ReservedBase = args2.StartVirtualAddress;
            Process->G17Reservation = AGXW_G17_RESERVATION_FAILED;
            status = status2;
            args.StartVirtualAddress = args2.StartVirtualAddress;
        }
    }
    AgxwG17RenderJournal(Adapter, AGXW_G17_DDI_CREATE_PROCESS,
                         Process->G17Reservation == AGXW_G17_RESERVATION_OK
                             ? AGXW_G17_REASON_OK
                             : AGXW_G17_REASON_RESERVATION,
                         status, 0u, args.StartVirtualAddress);
    AgxwG17RenderFlushJournal(Adapter);
}

_Static_assert(sizeof(D3DGPU_PHYSICAL_ADDRESS) == 16u,
               "D3DGPU_PHYSICAL_ADDRESS ABI drift");

static VOID AgxwProcessLock(PAGXW_ADAPTER Adapter)
{
    KeEnterCriticalRegion();
    ExAcquirePushLockExclusive(&Adapter->DeviceLock);
}

static VOID AgxwProcessUnlock(PAGXW_ADAPTER Adapter)
{
    ExReleasePushLockExclusive(&Adapter->DeviceLock);
    KeLeaveCriticalRegion();
}

static VOID AgxwTraceDestroyProcessResult(
    PAGXW_ADAPTER Adapter, UINT32 Detail, NTSTATUS Status)
{
    if (Adapter == NULL)
        return;
    (VOID)InterlockedExchange(
        &Adapter->ProcessDestroyLastDetail, (LONG)Detail);
    (VOID)InterlockedExchange(
        &Adapter->ProcessDestroyLastStatus, (LONG)Status);
    if (NT_SUCCESS(Status))
        (VOID)InterlockedIncrement(&Adapter->ProcessDestroySuccessCount);
    else
        (VOID)InterlockedIncrement(&Adapter->ProcessDestroyFailureCount);
}

static VOID AgxwTraceCreateProcess(
    _In_opt_ PAGXW_ADAPTER Adapter, UINT32 Detail, NTSTATUS Status,
    _In_opt_ const DXGKARG_CREATEPROCESS *Args)
{
    enum agxw_diagnostics_persistence_reason reason =
        NT_SUCCESS(Status) ? AGXW_DIAG_PERSIST_SUCCESS
                           : AGXW_DIAG_PERSIST_FAILURE;

    AgxwWriteAdmissionTrace(
        Adapter,
        AGXW_ADMISSION_CREATE_PROCESS, Detail, Status,
        Args != NULL ? Args->Flags.Value : UINT32_MAX,
        Args != NULL ? Args->NumPasid : UINT32_MAX,
        Args != NULL && Args->pPasid != NULL ? 1u : 0u,
        reason);
}

/* DeviceLock must be held. Pointer equality is checked before dereference. */
static PAGXW_PROCESS AgxwProcessFindLocked(PAGXW_ADAPTER Adapter,
                                           HANDLE ProcessHandle)
{
    PAGXW_PROCESS process;

    if (Adapter == NULL || ProcessHandle == NULL) {
        return NULL;
    }
    for (process = Adapter->ProcessList; process != NULL;
         process = process->Next) {
        if ((HANDLE)process == ProcessHandle) {
            return process;
        }
    }
    return NULL;
}

static BOOLEAN AgxwProcessAdapterReady(const PAGXW_ADAPTER Adapter)
{
    /* dxgkrnl can create its system DXGPROCESS while StartDevice is still
     * finishing the combined adapter's display half.  At that point the AGX
     * transaction has published HardwarePrepared/FirmwareBooted, the kernel
     * UAT is live, and HardwareState.started authenticates the complete
     * hardware graph, but Started remains false until display/queue
     * publication completes.  Rejecting this allocationless identity object
     * aborts StartAdapter with STATUS_DEVICE_NOT_READY and Code 43.
     *
     * Keep device, context, allocation, and submission admission behind their
     * terminal Started gates.  CreateProcess only allocates the process
     * identity and its private paging-DMA twin; it cannot submit work.  A
     * failing StartDevice retracts HardwarePrepared/FirmwareBooted under the
     * Stopping gate before rollback, so this remains closed during teardown. */
    /* G17 render: the G17 firmware session stands in for the G14 hardware
     * graph (AgxwG17RenderStart); everything else is unchanged. */
    return Adapter != NULL && !Adapter->Stopping &&
           Adapter->HardwarePrepared && Adapter->FirmwareBooted &&
           (Adapter->HardwareState.started != 0u ||
            AgxwUsesAgx3Backend(Adapter)) &&
           Adapter->StartPolicy.create_devices != 0u && Adapter->Uat != NULL;
}

/* DeviceLock must be held by every caller. */
_Use_decl_annotations_
BOOLEAN AgxwProcessHandleValid(PAGXW_ADAPTER Adapter, HANDLE ProcessHandle)
{
    PAGXW_PROCESS process =
        AgxwProcessFindLocked(Adapter, ProcessHandle);

    return process != NULL && process->Magic == AGXW_PROCESS_MAGIC &&
           process->Adapter == Adapter;
}

/* DeviceLock must be held by every caller. */
_Use_decl_annotations_
BOOLEAN AgxwProcessDeviceCompatible(PAGXW_ADAPTER Adapter,
                                    HANDLE ProcessHandle, ULONG Pasid)
{
    PAGXW_PROCESS process =
        AgxwProcessFindLocked(Adapter, ProcessHandle);

    return process != NULL && process->Magic == AGXW_PROCESS_MAGIC &&
           process->Adapter == Adapter && process->NumPasid == 1u &&
           process->Pasid == Pasid;
}

/* DeviceLock must be held. This reference is what keeps a system-process KMD
 * object alive: system devices deliberately own no user VM slot, so the VM
 * table alone cannot provide their lifetime edge. */
_Use_decl_annotations_
BOOLEAN AgxwProcessDeviceReferenceLocked(
    PAGXW_ADAPTER Adapter, HANDLE ProcessHandle, ULONG Pasid,
    BOOLEAN *SystemProcessOwner)
{
    PAGXW_PROCESS process =
        AgxwProcessFindLocked(Adapter, ProcessHandle);

    if (SystemProcessOwner != NULL) {
        *SystemProcessOwner = FALSE;
    }
    if (process == NULL || process->Magic != AGXW_PROCESS_MAGIC ||
        process->Adapter != Adapter || process->NumPasid != 1u ||
        process->Pasid != Pasid || process->DeviceReferences == MAXULONG ||
        SystemProcessOwner == NULL) {
        return FALSE;
    }
    /* Dxgkrnl owns both ordinary render devices and scheduler SystemDevices
     * from the same system-process object. The two CreateDevice families use
     * different SystemDevice bits, so process identity plus PASID—not flag
     * parity—is the durable lifetime edge. */
    process->DeviceReferences++;
    *SystemProcessOwner = (process->Flags & 0x1u) != 0u ? TRUE : FALSE;
    return TRUE;
}

_Use_decl_annotations_
BOOLEAN AgxwProcessDeviceDereferenceLocked(
    PAGXW_ADAPTER Adapter, HANDLE ProcessHandle)
{
    PAGXW_PROCESS process =
        AgxwProcessFindLocked(Adapter, ProcessHandle);

    if (process == NULL || process->Magic != AGXW_PROCESS_MAGIC ||
        process->Adapter != Adapter || process->DeviceReferences == 0u) {
        return FALSE;
    }
    process->DeviceReferences--;
    return TRUE;
}

/* DeviceLock must be held. This is deliberately a per-process ownership edge,
 * not an adapter-global latch: unrelated processes can own equal-shaped
 * kernel DMA pools concurrently, and a stale/freed process must never inherit
 * another process's allocationless admission. */
_Use_decl_annotations_
BOOLEAN AgxwProcessPagingDmaContextReferenceLocked(
    PAGXW_ADAPTER Adapter, HANDLE ProcessHandle)
{
    PAGXW_PROCESS process =
        AgxwProcessFindLocked(Adapter, ProcessHandle);

    if (process == NULL || process->Magic != AGXW_PROCESS_MAGIC ||
        process->Adapter != Adapter ||
        process->PagingDmaContextReferences == MAXULONG) {
        return FALSE;
    }
    process->PagingDmaContextReferences++;
    return TRUE;
}

_Use_decl_annotations_
BOOLEAN AgxwProcessPagingDmaContextDereferenceLocked(
    PAGXW_ADAPTER Adapter, HANDLE ProcessHandle)
{
    PAGXW_PROCESS process =
        AgxwProcessFindLocked(Adapter, ProcessHandle);

    if (process == NULL || process->Magic != AGXW_PROCESS_MAGIC ||
        process->Adapter != Adapter ||
        process->PagingDmaContextReferences == 0u) {
        return FALSE;
    }
    process->PagingDmaContextReferences--;
    return TRUE;
}

_Use_decl_annotations_
BOOLEAN AgxwProcessOwnsPagingDmaContextLocked(
    PAGXW_ADAPTER Adapter, HANDLE ProcessHandle)
{
    PAGXW_PROCESS process =
        AgxwProcessFindLocked(Adapter, ProcessHandle);

    return process != NULL && process->Magic == AGXW_PROCESS_MAGIC &&
           process->Adapter == Adapter &&
           process->PagingDmaContextReferences != 0u;
}

_Use_decl_annotations_
BOOLEAN AgxwProcessPagingDmaTwinLocked(
    PAGXW_ADAPTER Adapter, HANDLE ProcessHandle,
    uint64_t *PhysicalAddress)
{
    PAGXW_PROCESS process =
        AgxwProcessFindLocked(Adapter, ProcessHandle);
    uint64_t physical;

    if (PhysicalAddress != NULL)
        *PhysicalAddress = 0u;
    if (process == NULL || process->Magic != AGXW_PROCESS_MAGIC ||
        process->Adapter != Adapter || PhysicalAddress == NULL ||
        process->PagingDmaTwinCpuAddress == NULL ||
        process->PagingDmaTwinPhysicalAddress.QuadPart <= 0) {
        return FALSE;
    }
    physical =
        (uint64_t)process->PagingDmaTwinPhysicalAddress.QuadPart;
    if ((physical & (AGXW_WDDM_LARGE_PAGE_SIZE - 1u)) != 0u) {
        return FALSE;
    }
    *PhysicalAddress = physical;
    return TRUE;
}

/* DeviceLock must be held by every caller.  Unlike SubmitCommandVirtual's
 * system-worker PID, this value is captured when dxgkrnl creates the owning
 * DXGPROCESS and remains stable for the process object's lifetime. */
_Use_decl_annotations_
ULONG64 AgxwProcessOrdinalLocked(PAGXW_ADAPTER Adapter, HANDLE ProcessHandle)
{
    PAGXW_PROCESS process =
        AgxwProcessFindLocked(Adapter, ProcessHandle);

    if (process == NULL || process->Magic != AGXW_PROCESS_MAGIC ||
        process->Adapter != Adapter)
        return 0u;
    return process->DirectBindingGeneration;
}

HANDLE AgxwProcessOwnerPidLocked(PAGXW_ADAPTER Adapter, HANDLE ProcessHandle)
{
    PAGXW_PROCESS process =
        AgxwProcessFindLocked(Adapter, ProcessHandle);

    if (process == NULL || process->Magic != AGXW_PROCESS_MAGIC ||
        process->Adapter != Adapter)
        return NULL;
    return process->OwnerProcessId;
}

/* DeviceLock must be held. A WDDM GPU-VA root belongs to the process, not to
 * an individual D3DKMT device. Vulkan legitimately opens separate physical-
 * and logical-device thunks in one process, so later device ASIDs must adopt
 * this already-published root instead of waiting for a second SetRoot call
 * that dxgkrnl does not issue. */
_Use_decl_annotations_
BOOLEAN AgxwProcessRootSnapshotLocked(
    PAGXW_ADAPTER Adapter, HANDLE ProcessHandle, ULONG Pasid,
    uint64_t *RootPhysicalAddress, UINT *RootEntries)
{
    PAGXW_PROCESS process =
        AgxwProcessFindLocked(Adapter, ProcessHandle);
    UINT expected_entries = agxw_page_table_entry_count(2u);

    if (RootPhysicalAddress != NULL)
        *RootPhysicalAddress = 0u;
    if (RootEntries != NULL)
        *RootEntries = 0u;
    if (process == NULL || process->Magic != AGXW_PROCESS_MAGIC ||
        process->Adapter != Adapter || process->NumPasid != 1u ||
        process->Pasid != Pasid || RootPhysicalAddress == NULL ||
        RootEntries == NULL || expected_entries == 0u)
        return FALSE;
    if (process->RootPhysicalAddress == 0u)
        return process->RootEntries == 0u;
    if ((process->RootPhysicalAddress & (AGXW_PAGE_SIZE - 1u)) != 0u ||
        process->RootEntries != expected_entries)
        return FALSE;
    *RootPhysicalAddress = process->RootPhysicalAddress;
    *RootEntries = process->RootEntries;
    return TRUE;
}

/* DeviceLock must be held. Return the published page-table root of a live
 * process by handle alone.
 *
 * AgxwProcessRootSnapshotLocked additionally proves an expected PASID, which
 * every SetRootPageTable caller knows. The virtual paging path does not: it is
 * handed only hSystemContext, and 0.1.846 measured that the context is always
 * the rootless adapter-global one, which owns page tables but has no
 * VM-context/TTBAT slot. The root recorded by the very UPDATE_PAGE_TABLE
 * transactions that built those tables is the exact address authority for it,
 * so expose that root without inventing a PASID to match against. Structural
 * validation is unchanged.
 *
 * The returned root is not range-checked here because the only consumer walks
 * it through the authenticated paging reader, which admits a physical address
 * solely when it is a retained hardware page-table twin -- a strictly stronger
 * test than any address bound. */
_Use_decl_annotations_
BOOLEAN AgxwProcessPagingRootLocked(
    PAGXW_ADAPTER Adapter, HANDLE ProcessHandle,
    uint64_t *RootPhysicalAddress)
{
    PAGXW_PROCESS process;
    UINT expected_entries = agxw_page_table_entry_count(2u);

    if (RootPhysicalAddress != NULL)
        *RootPhysicalAddress = 0u;
    if (Adapter == NULL || ProcessHandle == NULL ||
        RootPhysicalAddress == NULL || expected_entries == 0u)
        return FALSE;
    process = AgxwProcessFindLocked(Adapter, ProcessHandle);
    if (process == NULL || process->Magic != AGXW_PROCESS_MAGIC ||
        process->Adapter != Adapter ||
        process->RootPhysicalAddress == 0u ||
        (process->RootPhysicalAddress & (AGXW_PAGE_SIZE - 1u)) != 0u ||
        process->RootEntries != expected_entries)
        return FALSE;
    *RootPhysicalAddress = process->RootPhysicalAddress;
    return TRUE;
}

_Use_decl_annotations_
NTSTATUS AgxwCreateProcess(CONST HANDLE hAdapter,
                           DXGKARG_CREATEPROCESS *pArgs)
{
    PAGXW_ADAPTER adapter = (PAGXW_ADAPTER)hAdapter;
    PAGXW_PROCESS process;
    PAGXW_PROCESS current;
    NTSTATUS paging_twin_status;

    AgxwTraceCreateProcess(adapter, 0u, STATUS_PENDING, pArgs);

    if (pArgs != NULL) {
        pArgs->hKmdProcess = NULL;
    }
    if (adapter == NULL || pArgs == NULL || pArgs->hDxgkProcess == NULL ||
        pArgs->NumPasid != 1u) {
        AgxwTraceCreateProcess(adapter, 1u, STATUS_INVALID_PARAMETER, pArgs);
        return STATUS_INVALID_PARAMETER;
    }
    if (KeGetCurrentIrql() != PASSIVE_LEVEL) {
        AgxwTraceCreateProcess(adapter, 2u, STATUS_INVALID_DEVICE_STATE,
                               pArgs);
        return STATUS_INVALID_DEVICE_STATE;
    }
    /* This WDDM 2.0 implementation supports ordinary, system, and GDI
     * processes. VM/container semantics arrived in later WDDM revisions and
     * cannot safely be treated as ordinary process ownership. */
    if ((pArgs->Flags.Value & ~AGXW_PROCESS_SUPPORTED_FLAGS) != 0u) {
        AgxwTraceCreateProcess(adapter, 3u, STATUS_NOT_SUPPORTED, pArgs);
        return STATUS_NOT_SUPPORTED;
    }
    if (!AgxwProcessAdapterReady(adapter)) {
        AgxwTraceCreateProcess(adapter, 4u, STATUS_DEVICE_NOT_READY, pArgs);
        return STATUS_DEVICE_NOT_READY;
    }

    process = (PAGXW_PROCESS)ExAllocatePool2(
        POOL_FLAG_NON_PAGED, sizeof(*process), AGXW_PROCESS_POOL_TAG);
    if (process == NULL) {
        AgxwTraceCreateProcess(adapter, 5u, STATUS_INSUFFICIENT_RESOURCES,
                               pArgs);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    RtlZeroMemory(process, sizeof(*process));
    process->Magic = AGXW_PROCESS_MAGIC;
    process->Adapter = adapter;
    process->DxgkProcess = pArgs->hDxgkProcess;
    process->OwnerProcessId = PsGetCurrentProcessId();
    process->Flags = pArgs->Flags.Value;
    process->NumPasid = pArgs->NumPasid;
    /* A GPU-MMU adapter without platform GPUVA-IOMMU support still has one
     * physical adapter, but dxgkrnl intentionally supplies no PASID array.
     * Its subsequent system-device CreateDevice uses Pasid 0, so preserve a
     * single coherent identity instead of rejecting system-process creation. */
    process->Pasid = pArgs->pPasid != NULL ? pArgs->pPasid[0] : 0u;
    paging_twin_status = AgxwAllocatePagingDmaTwin(
        &process->PagingDmaTwinCpuAddress,
        &process->PagingDmaTwinPhysicalAddress);
    if (!NT_SUCCESS(paging_twin_status)) {
        process->Magic = 0u;
        process->Adapter = NULL;
        ExFreePoolWithTag(process, AGXW_PROCESS_POOL_TAG);
        AgxwTraceCreateProcess(adapter, 6u, paging_twin_status, pArgs);
        return paging_twin_status;
    }

    AgxwProcessLock(adapter);
    if (!AgxwProcessAdapterReady(adapter)) {
        AgxwProcessUnlock(adapter);
        AgxwFreePagingDmaTwin(
            &process->PagingDmaTwinCpuAddress,
            &process->PagingDmaTwinPhysicalAddress);
        ExFreePoolWithTag(process, AGXW_PROCESS_POOL_TAG);
        AgxwTraceCreateProcess(adapter, 7u, STATUS_DEVICE_NOT_READY, pArgs);
        return STATUS_DEVICE_NOT_READY;
    }
    /* Dxgkrnl creates this object once per DXGPROCESS. Refuse duplicate
     * identity instead of introducing two process cookies for one VA space. */
    for (current = adapter->ProcessList; current != NULL;
         current = current->Next) {
        if (current->DxgkProcess == pArgs->hDxgkProcess) {
            AgxwProcessUnlock(adapter);
            AgxwFreePagingDmaTwin(
                &process->PagingDmaTwinCpuAddress,
                &process->PagingDmaTwinPhysicalAddress);
            ExFreePoolWithTag(process, AGXW_PROCESS_POOL_TAG);
            AgxwTraceCreateProcess(adapter, 8u,
                                   STATUS_OBJECT_NAME_COLLISION, pArgs);
            return STATUS_OBJECT_NAME_COLLISION;
        }
    }
    adapter->DirectBindingProcessGeneration++;
    if (adapter->DirectBindingProcessGeneration == 0u)
        adapter->DirectBindingProcessGeneration++;
    process->DirectBindingGeneration =
        adapter->DirectBindingProcessGeneration;
    process->DirectBindingMutationGeneration = 1u;
    process->Next = adapter->ProcessList;
    adapter->ProcessList = process;
    AgxwProcessUnlock(adapter);

    /* G17 render: tell dxgkrnl the driver range is not this process's. */
    if (AgxwUsesAgx3Backend(adapter) &&
        (pArgs->Flags.Value & AGXW_PROCESS_FLAG_SYSTEM) == 0u)
        AgxwG17ReserveDriverRange(adapter, process);

    pArgs->hKmdProcess = process;
    AgxwTraceCreateProcess(adapter, 0x80000000u, STATUS_SUCCESS, pArgs);
    return STATUS_SUCCESS;
}

/* DeviceLock held. */
_Use_decl_annotations_
LONG AgxwG17RenderProcessReservationLocked(PAGXW_ADAPTER Adapter, HANDLE Process)
{
    PAGXW_PROCESS process;

    if (!AgxwUsesAgx3Backend(Adapter) || Process == NULL)
        return AGXW_G17_RESERVATION_NONE;
    process = AgxwProcessFindLocked(Adapter, Process);
    if (process == NULL || process->Magic != AGXW_PROCESS_MAGIC ||
        process->Adapter != Adapter)
        return AGXW_G17_RESERVATION_NONE;
    return process->G17Reservation;
}

/* DeviceLock held. Page tables of every non-system process are guarded on a
 * G17 adapter: the system (paging) process maps VidMm's scratch VAs, which
 * may fall anywhere, and never hosts a driver object. */
_Use_decl_annotations_
BOOLEAN AgxwG17RenderGuardedProcessLocked(PAGXW_ADAPTER Adapter, HANDLE Process)
{
    PAGXW_PROCESS process;

    if (!AgxwUsesAgx3Backend(Adapter) || Process == NULL)
        return FALSE;
    process = AgxwProcessFindLocked(Adapter, Process);
    return process != NULL && process->Magic == AGXW_PROCESS_MAGIC &&
           process->Adapter == Adapter &&
           (process->Flags & AGXW_PROCESS_FLAG_SYSTEM) == 0u;
}

/* DeviceLock held. 0.19.17.0 never-fail paging: the process's VA space now
 * has a hole VidMm does not know about, so every G17 submit of its devices is
 * refused from here on (AgxwG17RenderBindsDroppedLocked). Never cleared. */
_Use_decl_annotations_
LONG AgxwProcessNoteDroppedUpdateLocked(PAGXW_ADAPTER Adapter, HANDLE Process, uint64_t Va,
                                        ULONG Detail, ULONG Operation, ULONG Level,
                                        ULONG Flags)
{
    PAGXW_PROCESS process = AgxwProcessFindLocked(Adapter, Process);

    if (process == NULL || process->Magic != AGXW_PROCESS_MAGIC ||
        process->Adapter != Adapter)
        return 0;
    if (process->G17DroppedUpdates == 0) {
        process->G17FirstDropVa = Va;
        process->G17FirstDropDetail = Detail;
        process->G17FirstDropOperation = Operation;
        process->G17FirstDropLevel = Level;
        process->G17FirstDropFlags = Flags;
    }
    if (process->G17DroppedUpdates != MAXLONG)
        process->G17DroppedUpdates++;
    return process->G17DroppedUpdates;
}

/* DeviceLock held. FALSE when Process is unknown or has no drops. */
_Use_decl_annotations_
BOOLEAN AgxwProcessDroppedUpdatesLocked(PAGXW_ADAPTER Adapter, HANDLE Process, LONG *Count,
                                        uint64_t *FirstVa, ULONG *Detail, ULONG *Operation,
                                        ULONG *Level, ULONG *Flags)
{
    PAGXW_PROCESS process;

    *Count = 0;
    *FirstVa = 0u;
    *Detail = 0u;
    *Operation = 0u;
    *Level = 0u;
    *Flags = 0u;
    if (Process == NULL)
        return FALSE;
    process = AgxwProcessFindLocked(Adapter, Process);
    if (process == NULL || process->Magic != AGXW_PROCESS_MAGIC ||
        process->Adapter != Adapter || process->G17DroppedUpdates == 0)
        return FALSE;
    /* Boot 2 (M3): the submit's mark check is this function's only caller
     * (G17Render.c, AgxwG17RenderBindsDroppedLocked); a refusal while the
     * walked mark stands is counted. */
    if (process->WalkedChangeMarked)
        (VOID)InterlockedIncrement(&Adapter->PagingWalkedMarkRefusals);
    *Count = process->G17DroppedUpdates;
    *FirstVa = process->G17FirstDropVa;
    *Detail = process->G17FirstDropDetail;
    *Operation = process->G17FirstDropOperation;
    *Level = process->G17FirstDropLevel;
    *Flags = process->G17FirstDropFlags;
    return TRUE;
}

_Use_decl_annotations_
NTSTATUS AgxwDestroyProcess(CONST HANDLE hAdapter, CONST HANDLE hKmdProcess)
{
    PAGXW_ADAPTER adapter = (PAGXW_ADAPTER)hAdapter;
    PAGXW_PROCESS process;
    PAGXW_PROCESS *link;
    uint32_t index;

    if (adapter == NULL || hKmdProcess == NULL) {
        return STATUS_INVALID_PARAMETER;
    }
    if (KeGetCurrentIrql() != PASSIVE_LEVEL) {
        return STATUS_INVALID_DEVICE_STATE;
    }

    (VOID)InterlockedIncrement(&adapter->ProcessDestroyEntryCount);

    AgxwProcessLock(adapter);
    process = AgxwProcessFindLocked(adapter, hKmdProcess);
    if (process == NULL || process->Magic != AGXW_PROCESS_MAGIC ||
        process->Adapter != adapter) {
        AgxwProcessUnlock(adapter);
        AgxwTraceDestroyProcessResult(
            adapter, 1u, STATUS_INVALID_HANDLE);
        return STATUS_INVALID_HANDLE;
    }
    if (process->DeviceReferences != 0u ||
        process->PagingDmaContextReferences != 0u) {
        AgxwProcessUnlock(adapter);
        AgxwTraceDestroyProcessResult(
            adapter, 2u, STATUS_DEVICE_BUSY);
        return STATUS_DEVICE_BUSY;
    }
    /* WDDM destroys devices before their process object. Retaining the object
     * on an ordering violation keeps every VmTable process_cookie valid. */
    for (index = 0u; index < AGXW_VM_MAX_USER_CONTEXTS; index++) {
        const struct agxw_vm_slot *slot = &adapter->VmTable.slots[index];

        if (slot->state != AGXW_VM_SLOT_FREE &&
            slot->description.process_cookie ==
                (uint64_t)(ULONG_PTR)process) {
            AgxwProcessUnlock(adapter);
            AgxwTraceDestroyProcessResult(
                adapter, 3u, STATUS_DEVICE_BUSY);
            return STATUS_DEVICE_BUSY;
        }
    }
    link = &adapter->ProcessList;
    while (*link != NULL && *link != process) {
        link = &(*link)->Next;
    }
    if (*link == NULL) {
        AgxwProcessUnlock(adapter);
        AgxwTraceDestroyProcessResult(
            adapter, 4u, STATUS_DRIVER_INTERNAL_ERROR);
        return STATUS_DRIVER_INTERNAL_ERROR;
    }
    AgxwDirectBindingRemoveProcessLocked(adapter, process);
    *link = process->Next;
    AgxwReleasePageTableShadowsForProcessLocked(adapter, hKmdProcess);
    AgxwG17RenderDestroyProcessLocked(adapter, hKmdProcess);
    process->Next = NULL;
    process->Magic = 0u;
    process->Adapter = NULL;
    AgxwProcessUnlock(adapter);

    AgxwFreePagingDmaTwin(
        &process->PagingDmaTwinCpuAddress,
        &process->PagingDmaTwinPhysicalAddress);
    ExFreePoolWithTag(process, AGXW_PROCESS_POOL_TAG);
    AgxwTraceDestroyProcessResult(adapter, 0u, STATUS_SUCCESS);
    return STATUS_SUCCESS;
}

_Use_decl_annotations_
SIZE_T AgxwGetRootPageTableSize(
    CONST HANDLE hAdapter, DXGKARG_GETROOTPAGETABLESIZE *pArgs)
{
    PAGXW_ADAPTER adapter = (PAGXW_ADAPTER)hAdapter;
    UINT root_entries = agxw_page_table_entry_count(2u);

    /* PageTableLevelCount is three, so VidMm must not call this DDI. Return a
     * contract-correct defensive answer: the root decodes eight entries but
     * its segment allocation is one full 16 KiB GPU page. */
    if (adapter == NULL || pArgs == NULL ||
        KeGetCurrentIrql() != PASSIVE_LEVEL ||
        pArgs->PhysicalAdapterIndex != 0u || root_entries == 0u ||
        pArgs->NumberOfPte > root_entries) {
        return 0u;
    }
    pArgs->NumberOfPte = root_entries;
    return (SIZE_T)AGXW_PAGE_SIZE;
}

static BOOLEAN AgxwRootAddressValid(
    const D3DGPU_PHYSICAL_ADDRESS *Address)
{
    return Address != NULL && Address->Padding == 0u &&
           agxw_root_page_table_address_validate(
               Address->SegmentId, Address->SegmentOffset) == 0;
}

static VOID AgxwPoisonPaging(PAGXW_ADAPTER Adapter)
{
    if (Adapter != NULL) {
        (VOID)InterlockedExchange(&Adapter->PagingPoisoned, 1);
    }
}

static VOID AgxwSetRootTrace64(
    volatile LONG *Low, volatile LONG *High, uint64_t Value)
{
    (VOID)InterlockedExchange(Low, (LONG)(uint32_t)Value);
    (VOID)InterlockedExchange(High, (LONG)(uint32_t)(Value >> 32));
}

static VOID AgxwSetRootTraceEntry(
    PAGXW_ADAPTER Adapter,
    const DXGKARG_SETROOTPAGETABLE *Args)
{
    uint64_t context = Args != NULL
                           ? AGXW_DIAG_NO_POINTER(Args->hContext) : 0u;
    uint64_t offset = Args != NULL
                          ? Args->Address.SegmentOffset : 0u;

    if (Adapter == NULL)
        return;
    (VOID)InterlockedIncrement(&Adapter->SetRootCalls);
    AgxwSetRootTrace64(
        &Adapter->SetRootContextLow, &Adapter->SetRootContextHigh,
        context);
    (VOID)InterlockedExchange(
        &Adapter->SetRootSegmentId,
        Args != NULL ? (LONG)Args->Address.SegmentId : -1);
    AgxwSetRootTrace64(
        &Adapter->SetRootOffsetLow, &Adapter->SetRootOffsetHigh,
        offset);
    (VOID)InterlockedExchange(
        &Adapter->SetRootNumEntries,
        Args != NULL ? (LONG)Args->NumEntries : -1);
    (VOID)InterlockedExchange(&Adapter->SetRootVmId, 0);
    AgxwSetRootTrace64(
        &Adapter->SetRootProcessLow, &Adapter->SetRootProcessHigh, 0u);
    AgxwSetRootTrace64(
        &Adapter->SetRootDesiredLow, &Adapter->SetRootDesiredHigh, 0u);
    AgxwSetRootTrace64(
        &Adapter->SetRootCurrentLow, &Adapter->SetRootCurrentHigh, 0u);
    AgxwSetRootTrace64(
        &Adapter->SetRootResolvedLow, &Adapter->SetRootResolvedHigh, 0u);
    (VOID)InterlockedExchange(&Adapter->SetRootHistoricalMatch, 0);
    (VOID)InterlockedExchange(
        &Adapter->SetRootBackendResult, AGXW_UAT_BACKEND_ERR_NOT_FOUND);
    (VOID)InterlockedExchange(
        &Adapter->SetRootPlatformStatus, (LONG)STATUS_PENDING);
    (VOID)InterlockedExchange(
        &Adapter->SetRootMapperStatus, (LONG)STATUS_PENDING);
    (VOID)InterlockedExchange(
        &Adapter->SetRootContextKind, AGXW_SET_ROOT_CONTEXT_NONE);
    AgxwSetRootTrace64(
        &Adapter->SetRootDeviceLow, &Adapter->SetRootDeviceHigh, 0u);
    (VOID)InterlockedExchange(&Adapter->SetRootDeviceFlags, 0);
    (VOID)InterlockedExchange(
        &Adapter->SetRootLastDetail, AGXW_SET_ROOT_DETAIL_NONE);
    KeMemoryBarrier();
    (VOID)InterlockedExchange(
        &Adapter->SetRootLastStage, AGXW_SET_ROOT_STAGE_ENTRY);
}

static VOID AgxwSetRootTraceTerminal(
    PAGXW_ADAPTER Adapter, UINT Stage, UINT Detail,
    BOOLEAN Success, BOOLEAN CausalFailure)
{
    if (Adapter == NULL)
        return;
    if (Success)
        (VOID)InterlockedIncrement(&Adapter->SetRootSuccesses);
    else if (CausalFailure)
        (VOID)InterlockedIncrement(&Adapter->SetRootFailures);
    (VOID)InterlockedExchange(&Adapter->SetRootLastDetail, (LONG)Detail);
    KeMemoryBarrier();
    (VOID)InterlockedExchange(&Adapter->SetRootLastStage, (LONG)Stage);
}

/* Poisons the adapter: only for a SetRoot whose failure is the adapter's own
 * state, or names no process to charge (REFUSALS-FATAL bug 4). A failure
 * about one process's root marks that process instead (the entry count, the
 * backend's NOT_READY and taken slot, rule B's no-twin and mismatch), and an
 * empty desired root is bound to an empty twin. */
static VOID AgxwSetRootFail(
    PAGXW_ADAPTER Adapter, UINT Stage, UINT Detail)
{
    AgxwSetRootTraceTerminal(
        Adapter, Stage, Detail, FALSE, TRUE);
    AgxwPoisonPaging(Adapter);
}

_Use_decl_annotations_
VOID AgxwSetRootPageTable(
    CONST HANDLE hAdapter,
    CONST DXGKARG_SETROOTPAGETABLE *pSetPageTable)
{
    PAGXW_ADAPTER adapter = (PAGXW_ADAPTER)hAdapter;
    PAGXW_DEVICE device = NULL;
    PAGXW_PROCESS process;
    struct agxw_vm_slot slot;
    struct agxw_uat_context context;
    uint32_t vm_id;
    uint64_t desired_root;
    uint64_t current_root;
    uint64_t resolved_root = 0u;
    uint64_t published_root = 0u;
    BOOLEAN empty_twin = FALSE;
    BOOLEAN recorded_root = FALSE;
    BOOLEAN desired_empty = FALSE;
    LONG marks;
    UINT history_detail = AGXW_SET_ROOT_DETAIL_HISTORY_ABSENT;
    UINT context_detail = AGXW_SET_ROOT_DETAIL_CONTEXT_RESOLVE;
    UINT context_kind = AGXW_SET_ROOT_CONTEXT_NONE;
    UINT device_flags = 0u;
    BOOLEAN context_valid;
    BOOLEAN historical = FALSE;
    NTSTATUS mapper_status = STATUS_SUCCESS;
    UINT root_entries = agxw_page_table_entry_count(2u);
    const BOOLEAN g17 = AgxwUsesAgx3Backend(adapter);
    int32_t platform_status = 0;
    int32_t rollback_platform_status = 0;
    int rollback_result = AGXW_UAT_BACKEND_OK;
    int result;

    if (adapter == NULL)
        return;
    AgxwSetRootTraceEntry(adapter, pSetPageTable);
    if (!AgxwProcessAdapterReady(adapter)) {
        AgxwSetRootTraceTerminal(
            adapter, AGXW_SET_ROOT_STAGE_ENTRY_NOT_READY,
            AGXW_SET_ROOT_DETAIL_ADAPTER_NOT_READY, FALSE, FALSE);
        return;
    }
    if (pSetPageTable == NULL) {
        AgxwSetRootFail(
            adapter, AGXW_SET_ROOT_STAGE_ARGUMENT,
            AGXW_SET_ROOT_DETAIL_NULL_ARGUMENT);
        return;
    }
    if (KeGetCurrentIrql() != PASSIVE_LEVEL) {
        AgxwSetRootFail(
            adapter, AGXW_SET_ROOT_STAGE_ARGUMENT,
            AGXW_SET_ROOT_DETAIL_IRQL);
        return;
    }
    if (pSetPageTable->hContext == NULL) {
        AgxwSetRootFail(
            adapter, AGXW_SET_ROOT_STAGE_ARGUMENT,
            AGXW_SET_ROOT_DETAIL_NULL_CONTEXT);
        return;
    }
    AgxwProcessLock(adapter);
    if (!AgxwProcessAdapterReady(adapter)) {
        AgxwProcessUnlock(adapter);
        AgxwSetRootTraceTerminal(
            adapter, AGXW_SET_ROOT_STAGE_ENTRY_NOT_READY,
            AGXW_SET_ROOT_DETAIL_ADAPTER_NOT_READY, FALSE, FALSE);
        return;
    }
    /* SetRootPageTable is issued for ordinary user contexts and for the
     * lightweight GDI/System companions that do not own a ContextTable slot.
     * Resolve the complete wrapper family while DeviceLock excludes context
     * teardown.  The lightweight shapes inherit only their owning device VM;
     * the resolver still proves the live VM/process/PASID identity. */
    context_valid = AgxwResolveSetRootContextLocked(
        pSetPageTable->hContext, adapter, &vm_id, &context_kind,
        &device, &context_detail);
    if (device != NULL) {
        device_flags =
            (device->SystemDevice
                 ? AGXW_SET_ROOT_DEVICE_FLAG_SYSTEM_DEVICE : 0u) |
            (device->GdiDevice
                 ? AGXW_SET_ROOT_DEVICE_FLAG_GDI_DEVICE : 0u);
    }
    if (context_kind == AGXW_SET_ROOT_CONTEXT_SYSTEM_COMPANION ||
        context_kind == AGXW_SET_ROOT_CONTEXT_SYSTEM_ROOTLESS)
        device_flags |= AGXW_SET_ROOT_DEVICE_FLAG_SYSTEM_CONTEXT;
    if (context_kind == AGXW_SET_ROOT_CONTEXT_INTERNAL ||
        context_kind == AGXW_SET_ROOT_CONTEXT_GDI_INTERNAL)
        device_flags |= AGXW_SET_ROOT_DEVICE_FLAG_INTERNAL_CONTEXT;
    if (context_kind == AGXW_SET_ROOT_CONTEXT_GDI_INTERNAL)
        device_flags |= AGXW_SET_ROOT_DEVICE_FLAG_GDI_CONTEXT;
    (VOID)InterlockedExchange(
        &adapter->SetRootContextKind, (LONG)context_kind);
    AgxwSetRootTrace64(
        &adapter->SetRootDeviceLow, &adapter->SetRootDeviceHigh,
        AGXW_DIAG_NO_POINTER(device));
    (VOID)InterlockedExchange(
        &adapter->SetRootDeviceFlags, (LONG)device_flags);
    if (!context_valid) {
        AgxwProcessUnlock(adapter);
        if (!AgxwProcessAdapterReady(adapter)) {
            AgxwSetRootTraceTerminal(
                adapter, AGXW_SET_ROOT_STAGE_ENTRY_NOT_READY,
                AGXW_SET_ROOT_DETAIL_ADAPTER_NOT_READY, FALSE, FALSE);
        } else {
            AgxwSetRootFail(
                adapter, AGXW_SET_ROOT_STAGE_CONTEXT, context_detail);
        }
        return;
    }

    /* The adapter-global SystemDevice has no user VM/UAT root.  A defensive
     * SetRoot callback for its SystemContext is therefore a lawful no-op, not
     * evidence of paging corruption and never a reason to guess a user VM. */
    if (context_kind == AGXW_SET_ROOT_CONTEXT_SYSTEM_ROOTLESS) {
        AgxwProcessUnlock(adapter);
        AgxwSetRootTraceTerminal(
            adapter, AGXW_SET_ROOT_STAGE_SUCCESS,
            AGXW_SET_ROOT_DETAIL_SUCCESS_ROOTLESS_SYSTEM, TRUE, FALSE);
        return;
    }
    /* The driver's own root geometry: no entry count means every root is
     * undecodable, the adapter's state. VidMm's NumEntries is checked once
     * the process is known (bug 4). */
    if (root_entries == 0u) {
        AgxwProcessUnlock(adapter);
        AgxwSetRootFail(
            adapter, AGXW_SET_ROOT_STAGE_ARGUMENT,
            AGXW_SET_ROOT_DETAIL_ENTRY_COUNT);
        return;
    }
    if (!AgxwRootAddressValid(&pSetPageTable->Address)) {
        AgxwProcessUnlock(adapter);
        AgxwSetRootFail(
            adapter, AGXW_SET_ROOT_STAGE_ARGUMENT,
            AGXW_SET_ROOT_DETAIL_ADDRESS);
        return;
    }
    (VOID)InterlockedExchange(&adapter->SetRootVmId, (LONG)vm_id);
    if (agxw_vm_lookup(&adapter->VmTable, vm_id, &slot) != AGXW_VM_OK) {
        AgxwProcessUnlock(adapter);
        AgxwSetRootFail(
            adapter, AGXW_SET_ROOT_STAGE_VM,
            AGXW_SET_ROOT_DETAIL_VM_LOOKUP);
        return;
    }
    process = AgxwProcessFindLocked(
        adapter, (HANDLE)(ULONG_PTR)slot.description.process_cookie);
    if (process == NULL) {
        AgxwProcessUnlock(adapter);
        AgxwSetRootFail(
            adapter, AGXW_SET_ROOT_STAGE_PROCESS,
            AGXW_SET_ROOT_DETAIL_PROCESS_LOOKUP);
        return;
    }
    AgxwSetRootTrace64(
        &adapter->SetRootProcessLow, &adapter->SetRootProcessHigh,
        AGXW_DIAG_NO_POINTER(process));
    if (process->Magic != AGXW_PROCESS_MAGIC ||
        process->Adapter != adapter || process->NumPasid != 1u ||
        process->Pasid != slot.description.pasid) {
        AgxwProcessUnlock(adapter);
        AgxwSetRootFail(
            adapter, AGXW_SET_ROOT_STAGE_PROCESS,
            AGXW_SET_ROOT_DETAIL_PROCESS_IDENTITY);
        return;
    }
    /* REFUSALS-FATAL bug 4: a root larger than this root's own names entries
     * it cannot decode, about this process's root alone. Nothing is
     * published; the process is marked, so its devices' submits are refused
     * (a per-device error); the adapter is not poisoned. A smaller one is
     * honoured below, before the publication. */
    if (pSetPageTable->NumEntries > root_entries) {
        marks = AgxwProcessNoteDroppedUpdateLocked(
            adapter, (HANDLE)process, 0u, AGXW_SET_ROOT_MARK_ENTRY_COUNT,
            AGXW_RULE_B_OPERATION_SET_ROOT, 2u, 0u);
        (VOID)InterlockedIncrement(&adapter->PagingDroppedUpdates);
        (VOID)InterlockedOr(
            &adapter->PagingEvidencePending,
            AGXW_PAGING_EVIDENCE_DROP_COUNTER);
        AgxwG17RenderNoteSetRootLocked(
            adapter, AGXW_SET_ROOT_MARK_ENTRY_COUNT, STATUS_INVALID_PARAMETER,
            marks, pSetPageTable->NumEntries);
        AgxwProcessUnlock(adapter);
        AgxwG17RenderFlushJournal(adapter);
        AgxwSetRootTraceTerminal(
            adapter, AGXW_SET_ROOT_STAGE_ARGUMENT,
            AGXW_SET_ROOT_DETAIL_ENTRY_COUNT, FALSE, TRUE);
        return;
    }
    /* G17 render has no G14 UAT backend context: TTBAT is published through
     * the G17 boot session below. */
    RtlZeroMemory(&context, sizeof(context));
    if (!g17 &&
        agxw_uat_backend_context_lookup(
            &adapter->UserUat, vm_id, &context) !=
            AGXW_UAT_BACKEND_OK) {
        AgxwProcessUnlock(adapter);
        AgxwSetRootFail(
            adapter, AGXW_SET_ROOT_STAGE_VM,
            AGXW_SET_ROOT_DETAIL_BACKEND_LOOKUP);
        return;
    }
    desired_root = process->RootPhysicalAddress;
    current_root = context.root.physical_address;
    AgxwSetRootTrace64(
        &adapter->SetRootDesiredLow, &adapter->SetRootDesiredHigh,
        desired_root);
    AgxwSetRootTrace64(
        &adapter->SetRootCurrentLow, &adapter->SetRootCurrentHigh,
        current_root);
    /* REFUSALS-FATAL bug 4: an empty desired root is a SetRoot before the
     * process's first level-2 publish (VidMm creates the context before it
     * fills the root), not a broken adapter. The root is resolved like any
     * other: the process's own root twin if one is recorded for that page
     * already, else a fresh empty twin bound for it (AgxwRootWithoutTwinLocked
     * below), which the GPU walks and faults on, and which VidMm's first
     * level-2 UPDATE then fills. RootEntries is still 0 then, so the
     * geometry of the recorded root is checked only when there is one. */
    desired_empty = desired_root == 0u;
    if (!desired_empty &&
        ((desired_root & (AGXW_PAGE_SIZE - 1u)) != 0u ||
         (desired_root >> 48) != 0u ||
         process->RootEntries != root_entries)) {
        AgxwProcessUnlock(adapter);
        AgxwSetRootFail(
            adapter, AGXW_SET_ROOT_STAGE_DESIRED_MATCH,
            AGXW_SET_ROOT_DETAIL_DESIRED_GEOMETRY);
        return;
    }
    /* Rule B: only a root twin of exactly this process answers (ROOT). */
    if (!AgxwResolveGpuPhysicalAddressLocked(
            adapter, &pSetPageTable->Address, (SIZE_T)AGXW_PAGE_SIZE,
            (HANDLE)process, AGXW_RESOLVE_ROOT, &resolved_root)) {
        /* An empty desired root has no history to match. */
        if (!desired_empty &&
            AgxwResolveHistoricalPageTableRootLocked(
                adapter, &pSetPageTable->Address, (HANDLE)process,
                desired_root, &resolved_root, &history_detail)) {
            historical = TRUE;
            (VOID)InterlockedExchange(
                &adapter->SetRootHistoricalMatch, 1);
        } else if (AgxwRootWithoutTwinLocked(
                       adapter, &pSetPageTable->Address, (HANDLE)process,
                       AGXW_RULE_B_OPERATION_SET_ROOT, &resolved_root)) {
            /* Rule B: the root had no twin of this process. A fresh empty
             * twin, taken for it and recorded as its root, is published
             * below in place of the desired root: the GPU walks an empty
             * table and faults, and VidMm's own UPDATE of that table later
             * fills this very twin. */
            empty_twin = TRUE;
        } else {
            /* Rule B: no own twin can be had (reserve exhausted, or the page
             * already has a twin that is not this process's root). The
             * process is marked, so its devices' submits are refused (a
             * per-device error); nothing is published, no table changed,
             * the adapter not poisoned. */
            AgxwProcessUnlock(adapter);
            AgxwSetRootTraceTerminal(
                adapter, AGXW_SET_ROOT_STAGE_RESOLVE_HISTORY,
                AGXW_SET_ROOT_DETAIL_NO_TWIN_PROCESS_ERROR, FALSE, TRUE);
            return;
        }
    }
    AgxwSetRootTrace64(
        &adapter->SetRootResolvedLow, &adapter->SetRootResolvedHigh,
        resolved_root);
    if (resolved_root == 0u ||
        (resolved_root & (AGXW_PAGE_SIZE - 1u)) != 0u ||
        (resolved_root >> 48) != 0u) {
        AgxwProcessUnlock(adapter);
        AgxwSetRootFail(
            adapter, AGXW_SET_ROOT_STAGE_DESIRED_MATCH,
            AGXW_SET_ROOT_DETAIL_RESOLVED_INVALID);
        return;
    }
    /* Rule B: a root twin other than the desired root is published only
     * when it is recorded as exactly this process's root: the empty twin an
     * earlier context or FLUSH_TLB bound for it, or a root it had before.
     * Anything else fails closed: nothing published, this process's devices
     * in error, never the adapter. */
    if (!empty_twin && resolved_root != desired_root) {
        if (!AgxwRecordedRootTwinLocked(
                adapter, resolved_root, (HANDLE)process)) {
            (VOID)AgxwProcessNoteDroppedUpdateLocked(
                adapter, (HANDLE)process, 0u,
                AGXW_RULE_B_DETAIL_ROOT_NO_TWIN,
                AGXW_RULE_B_OPERATION_SET_ROOT, 2u, 0u);
            (VOID)InterlockedIncrement(&adapter->PagingDroppedUpdates);
            AgxwProcessUnlock(adapter);
            AgxwSetRootTraceTerminal(
                adapter, AGXW_SET_ROOT_STAGE_DESIRED_MATCH,
                AGXW_SET_ROOT_DETAIL_RESOLVED_MISMATCH, FALSE, TRUE);
            return;
        }
        recorded_root = TRUE;
    }
    published_root =
        (empty_twin || recorded_root) ? resolved_root : desired_root;
    /* The coordinator's ruling on bug 4's open point 3: a smaller root is
     * honoured. Microsoft has the GPU fault on any top-level index at or
     * above NumEntries (0: every index, an empty root), so those entries are
     * written invalid in the twin about to be published, destructively: a
     * root that grows again is a new table from VidMm with its own first
     * UPDATE. Counted, with the entries that were valid when forced (a
     * finding). If the twin cannot be written (not this process's root, a
     * transaction open), the count cannot be honoured: nothing is published
     * and the process is marked as for a larger one. Whether the GPU's
     * translation cache keeps a forced entry is boot 2's (beside M3). */
    if (pSetPageTable->NumEntries < root_entries) {
        ULONG valid_before = 0u;

        if (!AgxwRootTwinInvalidateFromLocked(
                adapter, published_root, (HANDLE)process,
                pSetPageTable->NumEntries, &valid_before)) {
            marks = AgxwProcessNoteDroppedUpdateLocked(
                adapter, (HANDLE)process, 0u, AGXW_SET_ROOT_MARK_ENTRY_COUNT,
                AGXW_RULE_B_OPERATION_SET_ROOT, 2u, 0u);
            (VOID)InterlockedIncrement(&adapter->PagingDroppedUpdates);
            (VOID)InterlockedOr(
                &adapter->PagingEvidencePending,
                AGXW_PAGING_EVIDENCE_DROP_COUNTER);
            AgxwG17RenderNoteSetRootLocked(
                adapter, AGXW_SET_ROOT_MARK_ENTRY_COUNT,
                STATUS_INVALID_DEVICE_STATE, marks, pSetPageTable->NumEntries);
            AgxwProcessUnlock(adapter);
            AgxwG17RenderFlushJournal(adapter);
            AgxwSetRootTraceTerminal(
                adapter, AGXW_SET_ROOT_STAGE_ARGUMENT,
                AGXW_SET_ROOT_DETAIL_ENTRY_COUNT, FALSE, TRUE);
            return;
        }
        AgxwBumpUatMutationGenerationLocked(adapter);
        AgxwG17RenderNoteSetRootLocked(
            adapter, AGXW_SET_ROOT_ENTRY_COUNT_HONOURED, STATUS_SUCCESS,
            (LONG)valid_before, pSetPageTable->NumEntries);
        /* Item 50 / Q11a: if shrinking NumEntries cleared live entries from a
         * root currently published in TTBAT, flush its ASID with native
         * TLBI ASIDE1OS even when published_root == vm->Root (where
         * AgxwG17RenderSetRootLocked short-circuits as unchanged). */
        if (g17 && valid_before != 0u &&
            InterlockedCompareExchange(&adapter->G17GpuOff, 0, 0) == 0) {
            uint32_t published_ctx = 0u;
            if (AgxwG17RenderProcessPublishedLocked(
                    adapter, (HANDLE)process, &published_ctx))
                AgxwG17RenderFlushAsidLocked(adapter, published_ctx);
        }
    }
    if (g17) {
        NTSTATUS g17_status =
            AgxwG17RenderSetRootLocked(adapter, vm_id, published_root);
        if (NT_SUCCESS(g17_status))
            AgxwBumpUatMutationGenerationLocked(adapter);
        /* REFUSALS-FATAL bug 4: the backend's two answers about this VM's
         * slot alone (AppleAgxWddm.h) cost this process its device: nothing
         * was published, TTBAT is as it was, the process is marked, the
         * adapter not poisoned. Any other failure is the adapter's. */
        ULONG mark = g17_status == AGXW_G17_SET_ROOT_NOT_READY
                         ? AGXW_SET_ROOT_MARK_NOT_READY
                     : g17_status == AGXW_G17_SET_ROOT_SLOT_TAKEN
                         ? AGXW_SET_ROOT_MARK_PUBLISH_FAILED
                         : 0u;

        (VOID)InterlockedExchange(
            &adapter->SetRootPlatformStatus, (LONG)g17_status);
        if (mark != 0u) {
            marks = AgxwProcessNoteDroppedUpdateLocked(
                adapter, (HANDLE)process, 0u, mark,
                AGXW_RULE_B_OPERATION_SET_ROOT, 2u, 0u);
            (VOID)InterlockedIncrement(&adapter->PagingDroppedUpdates);
            (VOID)InterlockedOr(
                &adapter->PagingEvidencePending,
                AGXW_PAGING_EVIDENCE_DROP_COUNTER);
            AgxwG17RenderNoteSetRootLocked(
                adapter, mark, (LONG)g17_status, marks, published_root);
        } else if (NT_SUCCESS(g17_status) && desired_empty) {
            AgxwG17RenderNoteSetRootLocked(
                adapter, AGXW_SET_ROOT_DESIRED_EMPTY_BOUND, STATUS_SUCCESS, 0,
                published_root);
        }
        AgxwProcessUnlock(adapter);
        AgxwG17RenderFlushJournal(adapter);
        if (mark != 0u) {
            AgxwSetRootTraceTerminal(
                adapter, AGXW_SET_ROOT_STAGE_BACKEND,
                AGXW_SET_ROOT_DETAIL_BACKEND_SET, FALSE, TRUE);
            return;
        }
        if (!NT_SUCCESS(g17_status)) {
            AgxwSetRootFail(
                adapter, AGXW_SET_ROOT_STAGE_BACKEND,
                AGXW_SET_ROOT_DETAIL_BACKEND_SET);
            return;
        }
        AgxwSetRootTraceTerminal(
            adapter, AGXW_SET_ROOT_STAGE_SUCCESS,
            empty_twin      ? AGXW_SET_ROOT_DETAIL_SUCCESS_EMPTY_TWIN
            : recorded_root ? AGXW_SET_ROOT_DETAIL_SUCCESS_RECORDED_ROOT
            : historical    ? AGXW_SET_ROOT_DETAIL_SUCCESS_HISTORY
                            : AGXW_SET_ROOT_DETAIL_SUCCESS_LIVE,
            TRUE, FALSE);
        return;
    }

    result = agxw_uat_backend_context_set_root(
        &adapter->UserUat, vm_id, published_root,
        &platform_status);
    (VOID)InterlockedExchange(
        &adapter->SetRootBackendResult, (LONG)result);
    (VOID)InterlockedExchange(
        &adapter->SetRootPlatformStatus, (LONG)platform_status);
    if (result == AGXW_UAT_BACKEND_OK) {
        mapper_status = AgxwConfigureUserUatVmLocked(adapter, vm_id);
        /* A replacement process root is migrated one ASID at a time. The
         * mapper/queue transaction is rollback-safe, so restore this ASID's
         * previous borrowed root if that transaction fails. Never attempt to
         * restore the temporary driver-owned root from first publication:
         * context_set_root has already freed that allocation by contract. */
        if (!NT_SUCCESS(mapper_status) &&
            current_root != published_root && context.root_owned == 0u) {
            rollback_result = agxw_uat_backend_context_set_root(
                &adapter->UserUat, vm_id, current_root,
                &rollback_platform_status);
            if (rollback_result != AGXW_UAT_BACKEND_OK) {
                mapper_status = !NT_SUCCESS(
                                    (NTSTATUS)rollback_platform_status)
                                    ? (NTSTATUS)rollback_platform_status
                                    : STATUS_DEVICE_HARDWARE_ERROR;
            }
        }
    }
    (VOID)InterlockedExchange(
        &adapter->SetRootMapperStatus, (LONG)mapper_status);
    AgxwProcessUnlock(adapter);

    if (result != AGXW_UAT_BACKEND_OK) {
        AgxwSetRootFail(
            adapter, AGXW_SET_ROOT_STAGE_BACKEND,
            AGXW_SET_ROOT_DETAIL_BACKEND_SET);
        return;
    }
    if (!NT_SUCCESS(mapper_status)) {
        AgxwSetRootFail(
            adapter, AGXW_SET_ROOT_STAGE_MAPPER,
            AGXW_SET_ROOT_DETAIL_MAPPER_CONFIGURE);
        return;
    }
    AgxwSetRootTraceTerminal(
        adapter, AGXW_SET_ROOT_STAGE_SUCCESS,
        empty_twin      ? AGXW_SET_ROOT_DETAIL_SUCCESS_EMPTY_TWIN
        : recorded_root ? AGXW_SET_ROOT_DETAIL_SUCCESS_RECORDED_ROOT
        : historical    ? AGXW_SET_ROOT_DETAIL_SUCCESS_HISTORY
                        : AGXW_SET_ROOT_DETAIL_SUCCESS_LIVE,
        TRUE, FALSE);
}
