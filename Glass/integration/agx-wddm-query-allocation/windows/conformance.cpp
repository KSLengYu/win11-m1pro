/* SPDX-License-Identifier: MIT */
#include <windows.h>
#include <d3dkmthk.h>
#include <cstddef>
#include <cstdint>
namespace mirror {
#include "g17tc_kmt.h"
}
#define SZ(m,w) static_assert(sizeof(mirror::m)==sizeof(w),#m " size")
#define OF(m,mf,w,wf) static_assert(offsetof(mirror::m,mf)==offsetof(w,wf),#m "." #mf)
SZ(kmt_luid,LUID);OF(kmt_luid,LowPart,LUID,LowPart);OF(kmt_luid,HighPart,LUID,HighPart);
SZ(kmt_openadapterfromluid,D3DKMT_OPENADAPTERFROMLUID);
OF(kmt_openadapterfromluid,AdapterLuid,D3DKMT_OPENADAPTERFROMLUID,AdapterLuid);OF(kmt_openadapterfromluid,hAdapter,D3DKMT_OPENADAPTERFROMLUID,hAdapter);
SZ(kmt_closeadapter,D3DKMT_CLOSEADAPTER);OF(kmt_closeadapter,hAdapter,D3DKMT_CLOSEADAPTER,hAdapter);
SZ(kmt_queryadapterinfo,D3DKMT_QUERYADAPTERINFO);
OF(kmt_queryadapterinfo,hAdapter,D3DKMT_QUERYADAPTERINFO,hAdapter);OF(kmt_queryadapterinfo,Type,D3DKMT_QUERYADAPTERINFO,Type);
OF(kmt_queryadapterinfo,pPrivateDriverData,D3DKMT_QUERYADAPTERINFO,pPrivateDriverData);OF(kmt_queryadapterinfo,PrivateDriverDataSize,D3DKMT_QUERYADAPTERINFO,PrivateDriverDataSize);
SZ(kmt_createdevice,D3DKMT_CREATEDEVICE);
OF(kmt_createdevice,u.hAdapter,D3DKMT_CREATEDEVICE,hAdapter);OF(kmt_createdevice,Flags,D3DKMT_CREATEDEVICE,Flags);OF(kmt_createdevice,hDevice,D3DKMT_CREATEDEVICE,hDevice);
OF(kmt_createdevice,pCommandBuffer,D3DKMT_CREATEDEVICE,pCommandBuffer);OF(kmt_createdevice,CommandBufferSize,D3DKMT_CREATEDEVICE,CommandBufferSize);
OF(kmt_createdevice,pAllocationList,D3DKMT_CREATEDEVICE,pAllocationList);OF(kmt_createdevice,AllocationListSize,D3DKMT_CREATEDEVICE,AllocationListSize);
OF(kmt_createdevice,pPatchLocationList,D3DKMT_CREATEDEVICE,pPatchLocationList);OF(kmt_createdevice,PatchLocationListSize,D3DKMT_CREATEDEVICE,PatchLocationListSize);
SZ(kmt_destroydevice,D3DKMT_DESTROYDEVICE);OF(kmt_destroydevice,hDevice,D3DKMT_DESTROYDEVICE,hDevice);
SZ(kmt_allocationinfo2,D3DDDI_ALLOCATIONINFO2);
OF(kmt_allocationinfo2,hAllocation,D3DDDI_ALLOCATIONINFO2,hAllocation);OF(kmt_allocationinfo2,u0.pSystemMem,D3DDDI_ALLOCATIONINFO2,pSystemMem);
OF(kmt_allocationinfo2,pPrivateDriverData,D3DDDI_ALLOCATIONINFO2,pPrivateDriverData);OF(kmt_allocationinfo2,PrivateDriverDataSize,D3DDDI_ALLOCATIONINFO2,PrivateDriverDataSize);
OF(kmt_allocationinfo2,VidPnSourceId,D3DDDI_ALLOCATIONINFO2,VidPnSourceId);OF(kmt_allocationinfo2,Flags,D3DDDI_ALLOCATIONINFO2,Flags);
OF(kmt_allocationinfo2,GpuVirtualAddress,D3DDDI_ALLOCATIONINFO2,GpuVirtualAddress);OF(kmt_allocationinfo2,u1.Priority,D3DDDI_ALLOCATIONINFO2,Priority);OF(kmt_allocationinfo2,Reserved,D3DDDI_ALLOCATIONINFO2,Reserved);
SZ(kmt_createallocation,D3DKMT_CREATEALLOCATION);
OF(kmt_createallocation,hDevice,D3DKMT_CREATEALLOCATION,hDevice);OF(kmt_createallocation,hResource,D3DKMT_CREATEALLOCATION,hResource);OF(kmt_createallocation,hGlobalShare,D3DKMT_CREATEALLOCATION,hGlobalShare);
OF(kmt_createallocation,pPrivateRuntimeData,D3DKMT_CREATEALLOCATION,pPrivateRuntimeData);OF(kmt_createallocation,PrivateRuntimeDataSize,D3DKMT_CREATEALLOCATION,PrivateRuntimeDataSize);
OF(kmt_createallocation,u0.pPrivateDriverData,D3DKMT_CREATEALLOCATION,pPrivateDriverData);OF(kmt_createallocation,PrivateDriverDataSize,D3DKMT_CREATEALLOCATION,PrivateDriverDataSize);
OF(kmt_createallocation,NumAllocations,D3DKMT_CREATEALLOCATION,NumAllocations);OF(kmt_createallocation,u1.pAllocationInfo2,D3DKMT_CREATEALLOCATION,pAllocationInfo2);
OF(kmt_createallocation,Flags,D3DKMT_CREATEALLOCATION,Flags);OF(kmt_createallocation,hPrivateRuntimeResourceHandle,D3DKMT_CREATEALLOCATION,hPrivateRuntimeResourceHandle);
SZ(kmt_destroyallocation2,D3DKMT_DESTROYALLOCATION2);
OF(kmt_destroyallocation2,hDevice,D3DKMT_DESTROYALLOCATION2,hDevice);OF(kmt_destroyallocation2,hResource,D3DKMT_DESTROYALLOCATION2,hResource);
OF(kmt_destroyallocation2,phAllocationList,D3DKMT_DESTROYALLOCATION2,phAllocationList);OF(kmt_destroyallocation2,AllocationCount,D3DKMT_DESTROYALLOCATION2,AllocationCount);OF(kmt_destroyallocation2,Flags,D3DKMT_DESTROYALLOCATION2,Flags);
SZ(kmt_escape,D3DKMT_ESCAPE);
OF(kmt_escape,hAdapter,D3DKMT_ESCAPE,hAdapter);OF(kmt_escape,hDevice,D3DKMT_ESCAPE,hDevice);OF(kmt_escape,Type,D3DKMT_ESCAPE,Type);OF(kmt_escape,Flags,D3DKMT_ESCAPE,Flags);
OF(kmt_escape,pPrivateDriverData,D3DKMT_ESCAPE,pPrivateDriverData);OF(kmt_escape,PrivateDriverDataSize,D3DKMT_ESCAPE,PrivateDriverDataSize);OF(kmt_escape,hContext,D3DKMT_ESCAPE,hContext);
