/* SPDX-License-Identifier: MIT */
/* Host model of the WDK boundary, not a replacement Windows implementation. */
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include "agxw_memory.h"
typedef int32_t NTSTATUS, LONG;
typedef uint32_t ULONG, UINT, UINT32, D3DKMT_HANDLE;
typedef size_t SIZE_T;
typedef void *HANDLE;
typedef bool BOOLEAN;
#define TRUE true
#define FALSE false
#define STATUS_SUCCESS 0
#define STATUS_INVALID_PARAMETER (-1)
#define STATUS_INVALID_HANDLE (-2)
#define STATUS_NO_MEMORY (-3)
#define STATUS_GRAPHICS_DRIVER_MISMATCH (-4)
#define STATUS_DEVICE_NOT_READY (-5)
#define STATUS_BUFFER_TOO_SMALL (-6)
#define STATUS_DEVICE_HARDWARE_ERROR (-7)
#define STATUS_DEVICE_CONFIGURATION_ERROR (-8)
#define STATUS_INTEGER_OVERFLOW (-9)
#define NT_SUCCESS(s) ((s) >= 0)
#define PASSIVE_LEVEL 0
#define MAXULONG UINT32_MAX
#define POOL_FLAG_NON_PAGED 0
#define AGXW_OPEN_ALLOCATION_POOL_TAG 1
#define AGXW_DEVICE_MAGIC 0x44565847u
#define AGXW_ALLOCATION_MAGIC 0x414c5847u
#define AGXW_OPEN_ALLOCATION_MAGIC 0x4f415847u
#define RtlZeroMemory(p,n) memset((p),0,(n))
#define RtlCopyMemory(d,s,n) memcpy((d),(s),(n))
#define NT_ASSERT assert
#define KeMemoryBarrier() ((void)0)
#define RTL_SIZEOF_THROUGH_FIELD(T,f) (offsetof(T,f)+sizeof(((T*)0)->f))
static int irql, lock_depth, refs, acquired, released;
static int KeGetCurrentIrql(void) { return irql; }
static void *ExAllocatePool2(int flags, size_t n, int tag) {
    (void)flags; (void)tag; return calloc(1,n);
}
static void ExFreePoolWithTag(void *p, int tag) { (void)tag; free(p); }
typedef struct { D3DKMT_HANDLE hObject; int Type;
    union { struct { unsigned DeviceSpecific:1; unsigned Reserved:31; }; uint32_t Value; } Flags;
} DXGKARGCB_GETHANDLEDATA;
typedef void *DXGKARG_RELEASE_HANDLE;
typedef struct { DXGKARG_RELEASE_HANDLE ReleaseHandle; int Type; } DXGKARGCB_RELEASEHANDLEDATA;
#define DXGK_HANDLE_ALLOCATION 1
typedef struct {
    void *(*DxgkCbAcquireHandleData)(const DXGKARGCB_GETHANDLEDATA *, DXGKARG_RELEASE_HANDLE *);
    void (*DxgkCbReleaseHandleData)(DXGKARGCB_RELEASEHANDLEDATA);
} DXGKRNL_INTERFACE;
typedef struct _AGXW_ADAPTER {
    DXGKRNL_INTERFACE DxgkInterface;
    size_t DxgkInterfaceSize;
    bool ready, g17;
    struct { uint32_t params_blob_size; } Identity;
    bool G17ParamsValid, MeasuredParamsValid;
    char G17Params[AGXW_PARAMS_GLOBAL_G17_SIZE], MeasuredParams[AGXW_PARAMS_GLOBAL_SIZE];
    LONG BackingPoolReady, BackingPoolElasticPages, BackingPoolLeasedPages;
    void *BackingPoolBitmapBuffer;
    uint32_t BackingPoolPageCount;
    struct { uint32_t kmd_cached_first_page,kmd_cached_page_count,
        kmd_noncached_first_page,kmd_noncached_page_count; } BackingPoolPartition;
} AGXW_ADAPTER, *PAGXW_ADAPTER;
typedef struct _AGXW_DEVICE {
    ULONG Magic; PAGXW_ADAPTER Adapter; HANDLE KmdProcess;
    ULONG OpenAllocationCount;
} AGXW_DEVICE, *PAGXW_DEVICE;
typedef struct _AGXW_ALLOCATION {
    ULONG Magic; PAGXW_ADAPTER Adapter; struct agxw_allocation_plan Plan;
    ULONG OpenCount; LONG DestroyPending; BOOLEAN Describable; UINT Width;
} AGXW_ALLOCATION;
typedef struct _AGXW_OPEN_ALLOCATION {
    ULONG Magic; PAGXW_ADAPTER Adapter; PAGXW_DEVICE Device;
    AGXW_ALLOCATION *Allocation; D3DKMT_HANDLE RuntimeAllocation; BOOLEAN ReadOnly;
} AGXW_OPEN_ALLOCATION;
typedef struct { D3DKMT_HANDLE hAllocation; HANDLE hDeviceSpecificAllocation; } DXGK_OPENALLOCATIONINFO;
typedef struct {
    UINT NumAllocations; DXGK_OPENALLOCATIONINFO *pOpenAllocation;
    union { struct { unsigned Create:1; unsigned ReadOnly:1; }; uint32_t Value; } Flags;
    UINT SubresourceIndex, Pitch; uint64_t SubresourceOffset;
} DXGKARG_OPENALLOCATION;
typedef struct { UINT NumAllocations; const HANDLE *pOpenHandleList; } DXGKARG_CLOSEALLOCATION;
typedef struct {
    HANDLE hDevice; struct { uint32_t Value; } Flags;
    void *pPrivateDriverData; UINT PrivateDriverDataSize;
    HANDLE hContext; /* WDDM2.0; hKmdProcessHandle is only present at >=2.2. */
} DXGKARG_ESCAPE;
static BOOLEAN AgxwMemoryAdapterReady(PAGXW_ADAPTER a) { return a && a->ready; }
static BOOLEAN AgxwAllocationValid(const AGXW_ALLOCATION *a, PAGXW_ADAPTER d) {
    return a && a->Magic==AGXW_ALLOCATION_MAGIC && a->Adapter==d;
}
static void AgxwMemoryLock(PAGXW_ADAPTER a) { (void)a; assert(lock_depth++==0); }
static void AgxwMemoryUnlock(PAGXW_ADAPTER a) { (void)a; assert(--lock_depth==0); }
static BOOLEAN AgxwUsesAgx3Backend(PAGXW_ADAPTER a) { return a->g17; }
static LONG InterlockedCompareExchange(LONG *p, LONG n, LONG old) {
    LONG v=*p; if(v==old)*p=n; return v;
}
/* Unused property-op dependencies: real dispatcher/validator are compiled. */
#define AGXW_BACKING_POOL_V1_PAGE_COUNT 65536u
#define AGXW_BACKING_POOL_V1_PAGE_SIZE 16384u
#define AGXW_BACKING_POOL_ELASTIC_MAX_PAGES 65536u
#define AGXW_BACKING_POOL_OK 0
struct agxw_backing_pool_zone_stats { uint32_t free_pages, largest_free_run; };
static int agxw_backing_pool_zone_stats(const uint32_t *p,uint32_t n,uint32_t f,uint32_t c,
    struct agxw_backing_pool_zone_stats *s) { (void)p;(void)n;(void)f;(void)c;(void)s;return -1; }
struct ntasi_kmd_uapi_get_time { uint64_t flags, gpu_timestamp; };
#define ARM64_SYSREG(a,b,c,d,e) 1
#define ARM64_CNTFRQ_EL0 0
#define NTASI_AGX_T6020_COUNTER_HZ 24000000u
#define NTASI_AGX_TIME_OK 0
#define _ReadStatusReg(x) ((uint64_t)NTASI_AGX_T6020_COUNTER_HZ + (uint64_t)(x))
static int ntasi_agx_t6020_ticks_to_ns(uint64_t t,uint64_t *n) { *n=t;return 0; }
