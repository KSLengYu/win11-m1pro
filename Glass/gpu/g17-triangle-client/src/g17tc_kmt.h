/* SPDX-License-Identifier: MIT */
#ifndef G17TC_KMT_H
#define G17TC_KMT_H
/*
 * The D3DKMT thunk ABI subset this client calls (gdi32.dll exports, structs
 * from the Windows SDK's d3dkmthk.h / d3dukmdt.h). llvm-mingw and the mingw-w64
 * headers ship no d3dkmthk.h, so these are mirrors.
 *
 * Layout authority: Honeykrisp's vendored agx_d3dkmt.h (gpu/honeykrisp-port/
 * patches/0014-winsys-d3dkmt.patch), which a conformance TU pins pairwise to
 * Windows SDK 10.0.26100. test/kmt_layout.c asserts every sizeof/offsetof
 * below against that header; the few structs it does not carry are asserted
 * against hand-derived 64-bit layouts here. 64-bit Windows only (D3DKMT_PTR
 * expands to a plain pointer, D3DKMT_ALIGN64 to nothing).
 */
#include <stddef.h>
#include <stdint.h>

typedef uint32_t kmt_handle;  /* D3DKMT_HANDLE */
typedef uint64_t kmt_gpuva;   /* D3DGPU_VIRTUAL_ADDRESS */
typedef uint64_t kmt_gpusize; /* D3DGPU_SIZE_T */
typedef int32_t kmt_status;   /* NTSTATUS */
typedef uint16_t kmt_wchar;   /* WCHAR */

#define KMT_SUCCESS(s) ((kmt_status)(s) >= 0)
#define KMT_STATUS_PENDING ((kmt_status)0x00000103)

struct kmt_luid {
    uint32_t LowPart;
    int32_t HighPart;
};

#define KMT_MAX_WRITTEN_PRIMARIES 16
#define KMT_MAX_BROADCAST_CONTEXT 64

/* ---- adapters ---- */
struct kmt_adapterinfo { /* D3DKMT_ADAPTERINFO */
    kmt_handle hAdapter;
    struct kmt_luid AdapterLuid;
    uint32_t NumOfSources;
    int32_t bPrecisePresentRegionsPreferred;
};

struct kmt_enumadapters2 { /* D3DKMT_ENUMADAPTERS2 */
    uint32_t NumAdapters;
    struct kmt_adapterinfo *pAdapters;
};

struct kmt_openadapterfromluid { /* D3DKMT_OPENADAPTERFROMLUID */
    struct kmt_luid AdapterLuid;
    kmt_handle hAdapter;
};

struct kmt_openadapterfromdevicename { /* D3DKMT_OPENADAPTERFROMDEVICENAME */
    const kmt_wchar *pDeviceName;
    kmt_handle hAdapter;
    struct kmt_luid AdapterLuid;
};

struct kmt_closeadapter { /* D3DKMT_CLOSEADAPTER */
    kmt_handle hAdapter;
};

/* KMTQUERYADAPTERINFOTYPE values used here. */
#define KMT_QAITYPE_UMDRIVERPRIVATE 0
#define KMT_QAITYPE_ADAPTERTYPE 15
#define KMT_QAITYPE_DRIVER_DESCRIPTION 65
#define KMT_QAITYPE_DRIVER_DESCRIPTION_RENDER 66

struct kmt_queryadapterinfo { /* D3DKMT_QUERYADAPTERINFO */
    kmt_handle hAdapter;
    int32_t Type;
    void *pPrivateDriverData;
    uint32_t PrivateDriverDataSize;
};

struct kmt_driver_description { /* D3DKMT_DRIVER_DESCRIPTION */
    kmt_wchar DriverDescription[4096];
};

/* D3DKMT_ESCAPETYPE value used here (--get-params). */
#define KMT_ESCAPE_DRIVERPRIVATE 0

struct kmt_escape { /* D3DKMT_ESCAPE */
    kmt_handle hAdapter;
    kmt_handle hDevice;
    int32_t Type;   /* D3DKMT_ESCAPETYPE */
    uint32_t Flags; /* D3DDDI_ESCAPEFLAGS */
    void *pPrivateDriverData;
    uint32_t PrivateDriverDataSize;
    kmt_handle hContext;
};

/* ---- device ---- */
struct kmt_createdevice { /* D3DKMT_CREATEDEVICE */
    union {
        kmt_handle hAdapter;
        void *pAdapter;
    } u;
    uint32_t Flags;
    kmt_handle hDevice;
    void *pCommandBuffer;
    uint32_t CommandBufferSize;
    void *pAllocationList;
    uint32_t AllocationListSize;
    void *pPatchLocationList;
    uint32_t PatchLocationListSize;
};

struct kmt_destroydevice { /* D3DKMT_DESTROYDEVICE */
    kmt_handle hDevice;
};

/* ---- allocations ---- */
struct kmt_allocationinfo2 { /* D3DDDI_ALLOCATIONINFO2 */
    kmt_handle hAllocation;
    union {
        void *hSection;
        const void *pSystemMem;
    } u0;
    void *pPrivateDriverData;
    uint32_t PrivateDriverDataSize;
    uint32_t VidPnSourceId;
    uint32_t Flags;
    kmt_gpuva GpuVirtualAddress;
    union {
        uint32_t Priority;
        uint64_t Unused;
    } u1;
    uint64_t Reserved[5];
};

struct kmt_createallocation { /* D3DKMT_CREATEALLOCATION */
    kmt_handle hDevice;
    kmt_handle hResource;
    kmt_handle hGlobalShare;
    const void *pPrivateRuntimeData;
    uint32_t PrivateRuntimeDataSize;
    union {
        void *pStandardAllocation;
        const void *pPrivateDriverData;
    } u0;
    uint32_t PrivateDriverDataSize;
    uint32_t NumAllocations;
    union {
        void *pAllocationInfo;
        struct kmt_allocationinfo2 *pAllocationInfo2;
    } u1;
    uint32_t Flags;
    void *hPrivateRuntimeResourceHandle;
};

struct kmt_destroyallocation2 { /* D3DKMT_DESTROYALLOCATION2 */
    kmt_handle hDevice;
    kmt_handle hResource;
    const kmt_handle *phAllocationList;
    uint32_t AllocationCount;
    uint32_t Flags;
};

struct kmt_lock2 { /* D3DKMT_LOCK2 */
    kmt_handle hDevice;
    kmt_handle hAllocation;
    uint32_t Flags;
    void *pData;
};

struct kmt_unlock2 { /* D3DKMT_UNLOCK2 */
    kmt_handle hDevice;
    kmt_handle hAllocation;
};

struct kmt_makeresident { /* D3DDDI_MAKERESIDENT */
    kmt_handle hPagingQueue;
    uint32_t NumAllocations;
    const kmt_handle *AllocationList;
    const uint32_t *PriorityList;
    uint32_t Flags;
    uint64_t PagingFenceValue;
    uint64_t NumBytesToTrim;
};

/* ---- paging queue and GPU VA ---- */
struct kmt_createpagingqueue { /* D3DKMT_CREATEPAGINGQUEUE */
    kmt_handle hDevice;
    int32_t Priority;
    kmt_handle hPagingQueue;
    kmt_handle hSyncObject;
    void *FenceValueCPUVirtualAddress;
    uint32_t PhysicalAdapterIndex;
};

struct kmt_destroypagingqueue { /* D3DDDI_DESTROYPAGINGQUEUE */
    kmt_handle hPagingQueue;
};

/* D3DDDIGPUVIRTUALADDRESS_PROTECTION_TYPE bits */
#define KMT_GPUVA_PROT_WRITE (UINT64_C(1) << 0)
#define KMT_GPUVA_PROT_EXECUTE (UINT64_C(1) << 1)
#define KMT_GPUVA_RESERVE_NO_ACCESS 0

struct kmt_reservegpuva { /* D3DDDI_RESERVEGPUVIRTUALADDRESS */
    union {
        kmt_handle hPagingQueue;
        kmt_handle hAdapter;
    } u0;
    kmt_gpuva BaseAddress;
    kmt_gpuva MinimumAddress;
    kmt_gpuva MaximumAddress;
    kmt_gpusize Size;
    union {
        int32_t ReservationType;
        uint32_t Reserved0;
    } u1;
    union {
        uint64_t DriverProtection;
        uint64_t Reserved1;
    } u2;
    kmt_gpuva VirtualAddress;
    union {
        uint64_t PagingFenceValue;
        uint64_t Reserved2;
    } u3;
};

struct kmt_mapgpuva { /* D3DDDI_MAPGPUVIRTUALADDRESS */
    kmt_handle hPagingQueue;
    kmt_gpuva BaseAddress;
    kmt_gpuva MinimumAddress;
    kmt_gpuva MaximumAddress;
    kmt_handle hAllocation;
    kmt_gpusize OffsetInPages; /* 4 KiB units */
    kmt_gpusize SizeInPages;   /* 4 KiB units */
    uint64_t Protection;       /* D3DDDIGPUVIRTUALADDRESS_PROTECTION_TYPE */
    uint64_t DriverProtection;
    uint32_t Reserved0;
    uint64_t Reserved1;
    kmt_gpuva VirtualAddress;
    uint64_t PagingFenceValue;
};

struct kmt_freegpuva { /* D3DKMT_FREEGPUVIRTUALADDRESS */
    kmt_handle hAdapter;
    kmt_gpuva BaseAddress;
    kmt_gpusize Size;
};

/* ---- contexts, submission ---- */
struct kmt_createcontextvirtual { /* D3DKMT_CREATECONTEXTVIRTUAL */
    kmt_handle hDevice;
    uint32_t NodeOrdinal;
    uint32_t EngineAffinity;
    uint32_t Flags;
    void *pPrivateDriverData;
    uint32_t PrivateDriverDataSize;
    int32_t ClientHint;
    kmt_handle hContext;
};

struct kmt_destroycontext { /* D3DKMT_DESTROYCONTEXT */
    kmt_handle hContext;
};

struct kmt_submitcommand { /* D3DKMT_SUBMITCOMMAND */
    kmt_gpuva Commands;
    uint32_t CommandLength;
    uint32_t Flags;
    uint64_t PresentHistoryToken;
    uint32_t BroadcastContextCount;
    kmt_handle BroadcastContext[KMT_MAX_BROADCAST_CONTEXT];
    void *pPrivateDriverData;
    uint32_t PrivateDriverDataSize;
    uint32_t NumPrimaries;
    kmt_handle WrittenPrimaries[KMT_MAX_WRITTEN_PRIMARIES];
    uint32_t NumHistoryBuffers;
    kmt_handle *HistoryBufferArray;
};

/* ---- monitored fences ---- */
#define KMT_SYNC_MONITORED_FENCE 5

struct kmt_syncobjinfo2 { /* D3DDDI_SYNCHRONIZATIONOBJECTINFO2 */
    int32_t Type;
    uint32_t Flags;
    union {
        struct {
            uint64_t InitialFenceValue;
            void *FenceValueCPUVirtualAddress;
            kmt_gpuva FenceValueGPUVirtualAddress;
            uint32_t EngineAffinity;
            uint32_t Padding;
        } MonitoredFence;
        struct {
            uint64_t Reserved[8];
        } Reserved;
    } u;
    kmt_handle SharedHandle;
};

struct kmt_createsyncobj2 { /* D3DKMT_CREATESYNCHRONIZATIONOBJECT2 */
    kmt_handle hDevice;
    struct kmt_syncobjinfo2 Info;
    kmt_handle hSyncObject;
};

struct kmt_destroysyncobj { /* D3DKMT_DESTROYSYNCHRONIZATIONOBJECT */
    kmt_handle hSyncObject;
};

struct kmt_waitsyncfromcpu { /* D3DKMT_WAITFORSYNCHRONIZATIONOBJECTFROMCPU */
    kmt_handle hDevice;
    uint32_t ObjectCount;
    const kmt_handle *ObjectHandleArray;
    const uint64_t *FenceValueArray;
    void *hAsyncEvent;
    uint32_t Flags;
};

struct kmt_signalsyncfromgpu { /* D3DKMT_SIGNALSYNCHRONIZATIONOBJECTFROMGPU */
    kmt_handle hContext;
    uint32_t ObjectCount;
    const kmt_handle *ObjectHandleArray;
    union {
        const uint64_t *MonitoredFenceValueArray;
        uint64_t Reserved[8];
    } u;
};

/* Layouts the Honeykrisp header does not carry (hand-derived, LLP64). */
_Static_assert(sizeof(struct kmt_openadapterfromdevicename) == 24, "OPENADAPTERFROMDEVICENAME");
_Static_assert(offsetof(struct kmt_openadapterfromdevicename, hAdapter) == 8, "ofdn.hAdapter");
_Static_assert(offsetof(struct kmt_openadapterfromdevicename, AdapterLuid) == 12, "ofdn.luid");
_Static_assert(sizeof(struct kmt_driver_description) == 8192, "DRIVER_DESCRIPTION");
/* Spot checks that also hold without the Honeykrisp header present. */
_Static_assert(sizeof(struct kmt_submitcommand) == 384, "SUBMITCOMMAND");
_Static_assert(offsetof(struct kmt_submitcommand, pPrivateDriverData) == 288, "submit.priv");
_Static_assert(sizeof(struct kmt_mapgpuva) == 104, "MAPGPUVIRTUALADDRESS");
_Static_assert(sizeof(struct kmt_reservegpuva) == 72, "RESERVEGPUVIRTUALADDRESS");
_Static_assert(sizeof(struct kmt_createsyncobj2) == 96, "CREATESYNCHRONIZATIONOBJECT2");
_Static_assert(sizeof(struct kmt_escape) == 32, "ESCAPE");
_Static_assert(offsetof(struct kmt_escape, pPrivateDriverData) == 16, "escape.priv");

#endif
