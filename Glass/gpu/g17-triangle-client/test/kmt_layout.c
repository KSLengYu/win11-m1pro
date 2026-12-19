/* SPDX-License-Identifier: MIT */
/*
 * Compile-time ABI check of src/g17tc_kmt.h against Honeykrisp's vendored
 * agx_d3dkmt.h (extracted at build time from
 * gpu/honeykrisp-port/patches/0014-winsys-d3dkmt.patch), whose layouts a
 * conformance TU pins to the Windows SDK. Host LP64 and Windows LLP64 agree
 * for every struct here (no `long`). A mismatch is a build failure.
 */
#include <stddef.h>
#include <stdint.h>

#include "g17tc_kmt.h"
#include "uapi_e50ba38.h"

#ifndef G17TC_NO_HK_HEADER
#include "agx_d3dkmt.h"

enum { first_check = __COUNTER__ };
#define SAME_SIZE(m, h) \
    _Static_assert(sizeof(struct m) == sizeof(struct h) + 0 * __COUNTER__, "sizeof " #m)
#define SAME_OFF(m, mf, h, hf) \
    _Static_assert(offsetof(struct m, mf) == offsetof(struct h, hf) + 0 * __COUNTER__, #m "." #mf)
#define SAME_VAL(a, b) _Static_assert((a) == (b) + 0 * __COUNTER__, #a)

SAME_SIZE(kmt_luid, agx_kmt_luid);
SAME_SIZE(kmt_adapterinfo, agx_kmt_adapterinfo);
SAME_OFF(kmt_adapterinfo, AdapterLuid, agx_kmt_adapterinfo, AdapterLuid);
SAME_OFF(kmt_adapterinfo, NumOfSources, agx_kmt_adapterinfo, NumOfSources);
SAME_SIZE(kmt_enumadapters2, agx_kmt_enumadapters2);
SAME_OFF(kmt_enumadapters2, pAdapters, agx_kmt_enumadapters2, pAdapters);
SAME_SIZE(kmt_openadapterfromluid, agx_kmt_openadapterfromluid);
SAME_OFF(kmt_openadapterfromluid, hAdapter, agx_kmt_openadapterfromluid, hAdapter);
SAME_SIZE(kmt_closeadapter, agx_kmt_closeadapter);
SAME_SIZE(kmt_queryadapterinfo, agx_kmt_queryadapterinfo);
SAME_OFF(kmt_queryadapterinfo, Type, agx_kmt_queryadapterinfo, Type);
SAME_OFF(kmt_queryadapterinfo, pPrivateDriverData, agx_kmt_queryadapterinfo, pPrivateDriverData);
SAME_OFF(kmt_queryadapterinfo, PrivateDriverDataSize, agx_kmt_queryadapterinfo, PrivateDriverDataSize);
SAME_VAL(KMT_QAITYPE_UMDRIVERPRIVATE, AGX_KMT_QAITYPE_UMDRIVERPRIVATE);
SAME_VAL(KMT_QAITYPE_ADAPTERTYPE, AGX_KMT_QAITYPE_ADAPTERTYPE);
SAME_SIZE(kmt_escape, agx_kmt_escape);
SAME_OFF(kmt_escape, hAdapter, agx_kmt_escape, hAdapter);
SAME_OFF(kmt_escape, hDevice, agx_kmt_escape, hDevice);
SAME_OFF(kmt_escape, Type, agx_kmt_escape, Type);
SAME_OFF(kmt_escape, Flags, agx_kmt_escape, Flags);
SAME_OFF(kmt_escape, pPrivateDriverData, agx_kmt_escape, pPrivateDriverData);
SAME_OFF(kmt_escape, PrivateDriverDataSize, agx_kmt_escape, PrivateDriverDataSize);
SAME_OFF(kmt_escape, hContext, agx_kmt_escape, hContext);

SAME_SIZE(kmt_createdevice, agx_kmt_createdevice);
SAME_OFF(kmt_createdevice, u.hAdapter, agx_kmt_createdevice, hAdapter);
SAME_OFF(kmt_createdevice, Flags, agx_kmt_createdevice, Flags);
SAME_OFF(kmt_createdevice, hDevice, agx_kmt_createdevice, hDevice);
SAME_OFF(kmt_createdevice, PatchLocationListSize, agx_kmt_createdevice, PatchLocationListSize);
SAME_SIZE(kmt_destroydevice, agx_kmt_destroydevice);

SAME_SIZE(kmt_allocationinfo2, agx_kmt_allocationinfo2);
SAME_OFF(kmt_allocationinfo2, u0.pSystemMem, agx_kmt_allocationinfo2, pSystemMem);
SAME_OFF(kmt_allocationinfo2, pPrivateDriverData, agx_kmt_allocationinfo2, pPrivateDriverData);
SAME_OFF(kmt_allocationinfo2, PrivateDriverDataSize, agx_kmt_allocationinfo2, PrivateDriverDataSize);
SAME_OFF(kmt_allocationinfo2, VidPnSourceId, agx_kmt_allocationinfo2, VidPnSourceId);
SAME_OFF(kmt_allocationinfo2, Flags, agx_kmt_allocationinfo2, Flags);
SAME_OFF(kmt_allocationinfo2, GpuVirtualAddress, agx_kmt_allocationinfo2, GpuVirtualAddress);
SAME_OFF(kmt_allocationinfo2, u1.Priority, agx_kmt_allocationinfo2, Priority);
SAME_OFF(kmt_allocationinfo2, Reserved, agx_kmt_allocationinfo2, Reserved);
SAME_SIZE(kmt_createallocation, agx_kmt_createallocation);
SAME_OFF(kmt_createallocation, hResource, agx_kmt_createallocation, hResource);
SAME_OFF(kmt_createallocation, pPrivateRuntimeData, agx_kmt_createallocation, pPrivateRuntimeData);
SAME_OFF(kmt_createallocation, u0.pPrivateDriverData, agx_kmt_createallocation, pPrivateDriverData);
SAME_OFF(kmt_createallocation, PrivateDriverDataSize, agx_kmt_createallocation, PrivateDriverDataSize);
SAME_OFF(kmt_createallocation, NumAllocations, agx_kmt_createallocation, NumAllocations);
SAME_OFF(kmt_createallocation, u1.pAllocationInfo2, agx_kmt_createallocation, pAllocationInfo2);
SAME_OFF(kmt_createallocation, Flags, agx_kmt_createallocation, Flags);
SAME_OFF(kmt_createallocation, hPrivateRuntimeResourceHandle, agx_kmt_createallocation,
         hPrivateRuntimeResourceHandle);
SAME_SIZE(kmt_destroyallocation2, agx_kmt_destroyallocation2);
SAME_OFF(kmt_destroyallocation2, phAllocationList, agx_kmt_destroyallocation2, phAllocationList);
SAME_OFF(kmt_destroyallocation2, AllocationCount, agx_kmt_destroyallocation2, AllocationCount);
SAME_OFF(kmt_destroyallocation2, Flags, agx_kmt_destroyallocation2, Flags);
SAME_SIZE(kmt_lock2, agx_kmt_lock2);
SAME_OFF(kmt_lock2, Flags, agx_kmt_lock2, Flags);
SAME_OFF(kmt_lock2, pData, agx_kmt_lock2, pData);
SAME_SIZE(kmt_unlock2, agx_kmt_unlock2);
SAME_SIZE(kmt_makeresident, agx_kmt_makeresident);
SAME_OFF(kmt_makeresident, AllocationList, agx_kmt_makeresident, AllocationList);
SAME_OFF(kmt_makeresident, PriorityList, agx_kmt_makeresident, PriorityList);
SAME_OFF(kmt_makeresident, Flags, agx_kmt_makeresident, Flags);
SAME_OFF(kmt_makeresident, PagingFenceValue, agx_kmt_makeresident, PagingFenceValue);
SAME_OFF(kmt_makeresident, NumBytesToTrim, agx_kmt_makeresident, NumBytesToTrim);

SAME_SIZE(kmt_createpagingqueue, agx_kmt_createpagingqueue);
SAME_OFF(kmt_createpagingqueue, Priority, agx_kmt_createpagingqueue, Priority);
SAME_OFF(kmt_createpagingqueue, hPagingQueue, agx_kmt_createpagingqueue, hPagingQueue);
SAME_OFF(kmt_createpagingqueue, hSyncObject, agx_kmt_createpagingqueue, hSyncObject);
SAME_OFF(kmt_createpagingqueue, FenceValueCPUVirtualAddress, agx_kmt_createpagingqueue,
         FenceValueCPUVirtualAddress);
SAME_OFF(kmt_createpagingqueue, PhysicalAdapterIndex, agx_kmt_createpagingqueue, PhysicalAdapterIndex);
SAME_SIZE(kmt_destroypagingqueue, agx_kmt_destroypagingqueue);
SAME_VAL(KMT_GPUVA_PROT_WRITE, AGX_KMT_GPUVA_PROT_WRITE);
SAME_VAL(KMT_GPUVA_PROT_EXECUTE, AGX_KMT_GPUVA_PROT_EXECUTE);
SAME_VAL(KMT_GPUVA_RESERVE_NO_ACCESS, AGX_KMT_GPUVA_RESERVE_NO_ACCESS);

SAME_SIZE(kmt_reservegpuva, agx_kmt_reservegpuva);
SAME_OFF(kmt_reservegpuva, BaseAddress, agx_kmt_reservegpuva, BaseAddress);
SAME_OFF(kmt_reservegpuva, MinimumAddress, agx_kmt_reservegpuva, MinimumAddress);
SAME_OFF(kmt_reservegpuva, MaximumAddress, agx_kmt_reservegpuva, MaximumAddress);
SAME_OFF(kmt_reservegpuva, Size, agx_kmt_reservegpuva, Size);
SAME_OFF(kmt_reservegpuva, u1.ReservationType, agx_kmt_reservegpuva, ReservationType);
SAME_OFF(kmt_reservegpuva, u2.DriverProtection, agx_kmt_reservegpuva, DriverProtection);
SAME_OFF(kmt_reservegpuva, VirtualAddress, agx_kmt_reservegpuva, VirtualAddress);
SAME_OFF(kmt_reservegpuva, u3.PagingFenceValue, agx_kmt_reservegpuva, PagingFenceValue);
SAME_SIZE(kmt_mapgpuva, agx_kmt_mapgpuva);
SAME_OFF(kmt_mapgpuva, BaseAddress, agx_kmt_mapgpuva, BaseAddress);
SAME_OFF(kmt_mapgpuva, MinimumAddress, agx_kmt_mapgpuva, MinimumAddress);
SAME_OFF(kmt_mapgpuva, MaximumAddress, agx_kmt_mapgpuva, MaximumAddress);
SAME_OFF(kmt_mapgpuva, hAllocation, agx_kmt_mapgpuva, hAllocation);
SAME_OFF(kmt_mapgpuva, OffsetInPages, agx_kmt_mapgpuva, OffsetInPages);
SAME_OFF(kmt_mapgpuva, SizeInPages, agx_kmt_mapgpuva, SizeInPages);
SAME_OFF(kmt_mapgpuva, Protection, agx_kmt_mapgpuva, Protection);
SAME_OFF(kmt_mapgpuva, DriverProtection, agx_kmt_mapgpuva, DriverProtection);
SAME_OFF(kmt_mapgpuva, Reserved0, agx_kmt_mapgpuva, Reserved0);
SAME_OFF(kmt_mapgpuva, Reserved1, agx_kmt_mapgpuva, Reserved1);
SAME_OFF(kmt_mapgpuva, VirtualAddress, agx_kmt_mapgpuva, VirtualAddress);
SAME_OFF(kmt_mapgpuva, PagingFenceValue, agx_kmt_mapgpuva, PagingFenceValue);
SAME_SIZE(kmt_freegpuva, agx_kmt_freegpuva);
SAME_OFF(kmt_freegpuva, BaseAddress, agx_kmt_freegpuva, BaseAddress);
SAME_OFF(kmt_freegpuva, Size, agx_kmt_freegpuva, Size);

SAME_SIZE(kmt_createcontextvirtual, agx_kmt_createcontextvirtual);
SAME_OFF(kmt_createcontextvirtual, NodeOrdinal, agx_kmt_createcontextvirtual, NodeOrdinal);
SAME_OFF(kmt_createcontextvirtual, EngineAffinity, agx_kmt_createcontextvirtual, EngineAffinity);
SAME_OFF(kmt_createcontextvirtual, Flags, agx_kmt_createcontextvirtual, Flags);
SAME_OFF(kmt_createcontextvirtual, pPrivateDriverData, agx_kmt_createcontextvirtual, pPrivateDriverData);
SAME_OFF(kmt_createcontextvirtual, PrivateDriverDataSize, agx_kmt_createcontextvirtual,
         PrivateDriverDataSize);
SAME_OFF(kmt_createcontextvirtual, ClientHint, agx_kmt_createcontextvirtual, ClientHint);
SAME_OFF(kmt_createcontextvirtual, hContext, agx_kmt_createcontextvirtual, hContext);
SAME_SIZE(kmt_destroycontext, agx_kmt_destroycontext);
SAME_SIZE(kmt_submitcommand, agx_kmt_submitcommand);
SAME_OFF(kmt_submitcommand, CommandLength, agx_kmt_submitcommand, CommandLength);
SAME_OFF(kmt_submitcommand, Flags, agx_kmt_submitcommand, Flags);
SAME_OFF(kmt_submitcommand, PresentHistoryToken, agx_kmt_submitcommand, PresentHistoryToken);
SAME_OFF(kmt_submitcommand, BroadcastContextCount, agx_kmt_submitcommand, BroadcastContextCount);
SAME_OFF(kmt_submitcommand, BroadcastContext, agx_kmt_submitcommand, BroadcastContext);
SAME_OFF(kmt_submitcommand, pPrivateDriverData, agx_kmt_submitcommand, pPrivateDriverData);
SAME_OFF(kmt_submitcommand, PrivateDriverDataSize, agx_kmt_submitcommand, PrivateDriverDataSize);
SAME_OFF(kmt_submitcommand, NumPrimaries, agx_kmt_submitcommand, NumPrimaries);
SAME_OFF(kmt_submitcommand, WrittenPrimaries, agx_kmt_submitcommand, WrittenPrimaries);
SAME_OFF(kmt_submitcommand, NumHistoryBuffers, agx_kmt_submitcommand, NumHistoryBuffers);
SAME_OFF(kmt_submitcommand, HistoryBufferArray, agx_kmt_submitcommand, HistoryBufferArray);

SAME_VAL(KMT_SYNC_MONITORED_FENCE, AGX_KMT_SYNC_MONITORED_FENCE);
SAME_SIZE(kmt_syncobjinfo2, agx_kmt_syncobjinfo2);
SAME_OFF(kmt_syncobjinfo2, Flags, agx_kmt_syncobjinfo2, Flags);
SAME_OFF(kmt_syncobjinfo2, u.MonitoredFence.InitialFenceValue, agx_kmt_syncobjinfo2,
         MonitoredFence.InitialFenceValue);
SAME_OFF(kmt_syncobjinfo2, u.MonitoredFence.FenceValueCPUVirtualAddress, agx_kmt_syncobjinfo2,
         MonitoredFence.FenceValueCPUVirtualAddress);
SAME_OFF(kmt_syncobjinfo2, u.MonitoredFence.FenceValueGPUVirtualAddress, agx_kmt_syncobjinfo2,
         MonitoredFence.FenceValueGPUVirtualAddress);
SAME_OFF(kmt_syncobjinfo2, u.MonitoredFence.EngineAffinity, agx_kmt_syncobjinfo2,
         MonitoredFence.EngineAffinity);
SAME_OFF(kmt_syncobjinfo2, SharedHandle, agx_kmt_syncobjinfo2, SharedHandle);
SAME_SIZE(kmt_createsyncobj2, agx_kmt_createsyncobj2);
SAME_OFF(kmt_createsyncobj2, Info, agx_kmt_createsyncobj2, Info);
SAME_OFF(kmt_createsyncobj2, hSyncObject, agx_kmt_createsyncobj2, hSyncObject);
SAME_SIZE(kmt_destroysyncobj, agx_kmt_destroysyncobj);
SAME_SIZE(kmt_waitsyncfromcpu, agx_kmt_waitsyncfromcpu);
SAME_OFF(kmt_waitsyncfromcpu, ObjectCount, agx_kmt_waitsyncfromcpu, ObjectCount);
SAME_OFF(kmt_waitsyncfromcpu, ObjectHandleArray, agx_kmt_waitsyncfromcpu, ObjectHandleArray);
SAME_OFF(kmt_waitsyncfromcpu, FenceValueArray, agx_kmt_waitsyncfromcpu, FenceValueArray);
SAME_OFF(kmt_waitsyncfromcpu, hAsyncEvent, agx_kmt_waitsyncfromcpu, hAsyncEvent);
SAME_OFF(kmt_waitsyncfromcpu, Flags, agx_kmt_waitsyncfromcpu, Flags);
SAME_SIZE(kmt_signalsyncfromgpu, agx_kmt_signalsyncfromgpu);
SAME_OFF(kmt_signalsyncfromgpu, ObjectCount, agx_kmt_signalsyncfromgpu, ObjectCount);
SAME_OFF(kmt_signalsyncfromgpu, ObjectHandleArray, agx_kmt_signalsyncfromgpu, ObjectHandleArray);
SAME_OFF(kmt_signalsyncfromgpu, u.MonitoredFenceValueArray, agx_kmt_signalsyncfromgpu,
         MonitoredFenceValueArray);

enum { last_check = __COUNTER__ };

int g17tc_kmt_layout_checks(void)
{
    return last_check - first_check - 1;
}

#else

int g17tc_kmt_layout_checks(void)
{
    return -1;
}

#endif
