/* SPDX-License-Identifier: MIT */
/* Modeled Windows allocation/PFN/locking boundary for actual pool+provision body. */
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stddef.h>
#include <setjmp.h>
#include "agxw_memory.h"
#include "agxw_dma_copy.h"
typedef void VOID,*PVOID;typedef unsigned char UCHAR,*PUCHAR;typedef bool BOOLEAN;
typedef uint32_t UINT,UINT32; typedef void *HANDLE; typedef uint64_t ULONG64; typedef int64_t LONG64;
typedef uint32_t ULONG;typedef int32_t LONG,NTSTATUS;typedef int64_t LONGLONG;typedef uintptr_t ULONG_PTR,PFN_NUMBER,*PPFN_NUMBER;typedef size_t SIZE_T;
typedef int MEMORY_CACHING_TYPE;
#define TRUE true
#define FALSE false
#define MAXULONG UINT32_MAX
#define MAXSIZE_T SIZE_MAX
#define PASSIVE_LEVEL 0
#define MmNonCached 0
#define MmWriteCombined 2 /* 0.20.3.0 U1a: named by the pool block (mode 1 never runs here) */
#define MmCached 1
#define MM_ANY_NODE_OK 0
#define POOL_FLAG_NON_PAGED 0
#define STATUS_SUCCESS 0
#define STATUS_INSUFFICIENT_RESOURCES (-1)
#define STATUS_INVALID_PARAMETER (-2)
#define STATUS_INVALID_DEVICE_STATE (-3)
#define STATUS_INVALID_ADDRESS (-4)
#define STATUS_DEVICE_NOT_READY (-5)
#define STATUS_INTEGER_OVERFLOW (-6)
#define STATUS_DEVICE_BUSY (-7)
#define STATUS_DEVICE_DATA_ERROR (-8)
#define STATUS_NOT_SUPPORTED (-10)
#define STATUS_BUFFER_TOO_SMALL (-16) /* 0.20.3.0 U1a: a reservation over the own chunks */
#define STATUS_INVALID_HANDLE (-11)
#define AGXW_VM_CONTEXT_COUNT 4
#define AGXW_G17_REGION_TTBS 1
#define AGXW_DISPLAY_SCANOUT_DIRECT_V3 3
#define NT_SUCCESS(x) ((x)>=0)
#define DRIVER_VERIFIER_DETECTED_VIOLATION 1
#define AGXW_ALLOCATION_SHADOW_META_TAG 1
#define AGXW_ALLOCATION_SHADOW_POOL_TAG 2
#define AGXW_BACKING_POOL_PAGE_ELASTIC UINT32_MAX
#define AGXW_SHADOW_BACKING_LIVE 1
#define AGXW_SHADOW_BACKING_INACTIVE 0
#define NTASI_AGX_BO_UAT_PAGE_SIZE 16384u
#define NTASI_AGX_BO_SHADOW_MAX_SUBPAGES 4u
#define PAGE_SIZE 4096u
#define PAGE_SHIFT 12
#define MDL_PAGES_LOCKED 1
#define ANYSIZE_ARRAY 1
#define FIELD_OFFSET(t,f) offsetof(t,f)
#define CONTAINING_RECORD(p,t,f) ((t*)((char*)(p)-offsetof(t,f)))
#define RtlZeroMemory(p,n) memset(p,0,n)
#define KeMemoryBarrier() ((void)0)
static int irql,profile=AGXW_PROFILE_J813,chunk_calls,fail_chunk,bad_physical,chunk_live,meta_calls,fail_meta,meta_live,locked,bug_expected;
static jmp_buf bug;
static int KeGetCurrentIrql(void){return irql;}
static LONG InterlockedExchange(LONG*p,LONG v){LONG o=*p;*p=v;return o;}
static LONG InterlockedCompareExchange(LONG*p,LONG v,LONG c){LONG o=*p;if(o==c)*p=v;return o;}
static void *ExAllocatePool2(int f,size_t n,int tag){(void)f;(void)tag;if(++meta_calls==fail_meta)return NULL;void*p=calloc(1,n);if(p)meta_live++;return p;}
static void ExFreePoolWithTag(void*p,int tag){(void)tag;assert(p);meta_live--;free(p);}
static _Noreturn void KeBugCheckEx(int c,uintptr_t a,uintptr_t b,uintptr_t d,uintptr_t e){(void)c;(void)a;(void)b;(void)d;(void)e;if(bug_expected)longjmp(bug,1);abort();}
typedef struct {int64_t QuadPart;} PHYSICAL_ADDRESS;
static void*chunk_ptr[64];static size_t chunk_size[64];
static void *MmAllocateContiguousMemorySpecifyCacheNode(size_t n,PHYSICAL_ADDRESS l,PHYSICAL_ADDRESS h,PHYSICAL_ADDRESS b,int cache,int node){(void)l;(void)h;(void)b;(void)node;assert(cache==MmNonCached&&!locked);if(++chunk_calls==fail_chunk)return NULL;void*p=malloc(n);assert(p);chunk_ptr[chunk_calls]=p;chunk_size[chunk_calls]=n;chunk_live++;return p;}
static PHYSICAL_ADDRESS MmGetPhysicalAddress(void*p){for(int i=1;i<=chunk_calls;i++)if(chunk_ptr[i]==p)return(PHYSICAL_ADDRESS){bad_physical==i?((int64_t)1<<42):0x10000000ll+(int64_t)i*0x800000+4096};abort();}
static void MmFreeContiguousMemorySpecifyCache(void*p,size_t n,int cache){assert(cache==MmNonCached);for(int i=1;i<=chunk_calls;i++)if(chunk_ptr[i]==p){assert(n==chunk_size[i]);chunk_ptr[i]=NULL;chunk_live--;free(p);return;}abort();}
typedef struct {ULONG SizeOfBitMap;ULONG*Buffer;} RTL_BITMAP;
static void RtlInitializeBitMap(RTL_BITMAP*b,ULONG*p,ULONG n){b->SizeOfBitMap=n;b->Buffer=p;}
static bool bit(RTL_BITMAP*b,ULONG i){return(b->Buffer[i/32]>>(i%32))&1;}
static ULONG RtlFindClearBitsAndSet(RTL_BITMAP*b,ULONG n,ULONG hint){(void)hint;assert(locked);for(ULONG i=0;i+n<=b->SizeOfBitMap;i++){ULONG k=0;while(k<n&&!bit(b,i+k))k++;if(k==n){for(k=0;k<n;k++)b->Buffer[(i+k)/32]|=1u<<((i+k)%32);return i;}i+=k;}return MAXULONG;}
static bool RtlAreBitsSet(RTL_BITMAP*b,ULONG i,ULONG n){assert(locked);for(ULONG k=0;k<n;k++)if(!bit(b,i+k))return false;return true;}
static void RtlClearBits(RTL_BITMAP*b,ULONG i,ULONG n){assert(locked);for(ULONG k=0;k<n;k++)b->Buffer[(i+k)/32]&=~(1u<<((i+k)%32));}
typedef struct {unsigned MdlFlags;PFN_NUMBER pfns[4];} MDL,*PMDL;
static void MmInitializeMdl(PMDL p,void*v,size_t n){(void)v;assert(n==16384);memset(p,0,sizeof(*p));}
#define MmGetMdlPfnArray(p) ((p)->pfns)
static size_t AgxwMemoryLeafMdlStride(void){return sizeof(MDL);}
typedef struct {PMDL Mdl;void*CpuAddress;uint64_t*PhysicalPages;size_t PageCount,Size;int CacheType;} AGXW_KERNEL_ALLOCATION,*PAGXW_KERNEL_ALLOCATION;
typedef struct {PMDL Mdl;} AGXW_ALLOCATION_SOURCE_ALIAS,*PAGXW_ALLOCATION_SOURCE_ALIAS;
struct ntasi_agx_bo_shadow_page {unsigned bound;uint64_t source_pa[4];};
struct _RECORD;struct _ADAPTER;
typedef struct _ALLOC {struct agxw_allocation_plan Plan;LONG SubmissionReferenceCount,DisplayReferenceCount,ReadMappingReferenceCount,DestroyPending,GpuWriteCompletedCount,PrimaryWriteReferenceCount;bool DirectScanout,PrimaryCpuWriteActive,PrimaryCpuWriteFailed,PrimaryCpuWriteCompleted;void*ContentDonor;struct _ADAPTER*Adapter;SIZE_T ShadowPageCount;struct _RECORD*FallbackRecords;bool StandardGpuActive;} ALLOC,AGXW_ALLOCATION,*PAGXW_ALLOCATION;
/* Snapshot 32ec3e8: the extracted block now also holds the paging hook
 * AgxwStandardBackingMutationReadyLocked, which run-standard.py owns. Its
 * handle lookup must never run in this workflow. */
static PAGXW_ALLOCATION AgxwAllocationFromDriverHandle(HANDLE h,struct _ADAPTER*a){(void)h;(void)a;abort();}
typedef struct _RECORD {struct ntasi_agx_bo_shadow_page Page;struct{PAGXW_ALLOCATION Allocation;SIZE_T PageIndex;struct _RECORD*Record;uint64_t Generation,PhysicalAddress;}Lookup;ULONG State;UCHAR BackingOwnership;PAGXW_ALLOCATION Allocation;SIZE_T PageIndex;AGXW_KERNEL_ALLOCATION Backing;AGXW_ALLOCATION_SOURCE_ALIAS Alias;LONG DisplayReferenceCount;BOOLEAN TransactionReserve;} AGXW_ALLOCATION_FALLBACK_RECORD,*PAGXW_ALLOCATION_FALLBACK_RECORD;
typedef struct {PAGXW_ALLOCATION Allocation;} AGXW_DISPLAY_ALLOCATION_VIEW,*PAGXW_DISPLAY_ALLOCATION_VIEW;
typedef struct _ADAPTER {LONG DisplayScanoutMode,DisplayFlipPoisoned,DisplayBltFlipNoSlotCount,DisplayBltFlipRefusedCount,DisplayBltFlipQueuedCount;LONG64 DisplayBltFlipPendingAddress,DisplayFlipGeneration;void*DisplayBltFlipPendingAllocation;LONG PagingFailureDetail;ULONG G17PrimaryWriteQuarantineCount;bool G17PrimaryWriteContract,Started,Stopping;void*G17PrimaryPool;LONG BackingPoolReady;ULONG BackingPoolPageCount;struct{ULONG kmd_noncached_first_page;}BackingPoolPartition;struct{uint64_t data_base;}BackingPoolHeader;/* Ruling 8 (6cfe62c): QueueFlipForBlt clears its slot's recorded flags on the unified owner. */struct model_flip_slot *DisplayFlipSlots;ULONG DisplayFlipSlotSetAddressFlags[1];} ADAPTER,*PAGXW_ADAPTER;
/* 0.20.3.0 U1a: no start parameter here (mode 0, the released slots), and the AgxwSnapshotSlotV1 record is not kept. */
#include <wchar.h>
static BOOLEAN AgxwG17PoolParameter(PAGXW_ADAPTER a,const wchar_t*name,ULONG*v){(void)a;(void)name;(void)v;return FALSE;}
struct agxw_unified_snapshot_slot_v1;
static void AgxwStandardSnapshotSlotRecordWrite(PAGXW_ADAPTER a,const struct agxw_unified_snapshot_slot_v1*r,BOOLEAN f){(void)a;(void)r;(void)f;}
static ADAPTER adapter;
static void AgxwMemoryLock(PAGXW_ADAPTER a){(void)a;assert(!locked);locked=1;}
static void AgxwMemoryUnlock(PAGXW_ADAPTER a){(void)a;assert(locked);locked=0;}
static const struct agxw_hardware_profile*AgxwHardwareProfile(PAGXW_ADAPTER a){(void)a;return agxw_profile_lookup(profile);}
static bool AgxwUsesAgx3Backend(PAGXW_ADAPTER a){(void)a;return true;}
static void AgxwMemorySourceAliasRelease(AGXW_ALLOCATION_SOURCE_ALIAS*a){(void)a;}
static NTSTATUS AgxwBackingPoolLease(PAGXW_ADAPTER a,ULONG n,int c,bool spill,ULONG*f,void**cpu){(void)a;(void)n;(void)c;(void)spill;(void)f;(void)cpu;abort();}
static void AgxwBackingPoolRelease(PAGXW_ADAPTER a,ULONG f,ULONG n,int c){(void)a;(void)f;(void)n;(void)c;abort();}
static bool AgxwBackingPoolElasticReleaseLocked(PAGXW_ADAPTER a,void*p,size_t n){(void)a;(void)p;(void)n;abort();}

#define AGXW_G17R_SLOTS 4
struct agxw_g17_job {bool retired;};
typedef struct {bool Inflight,JobBroken,Published;uint32_t Context;unsigned PendingCount;void*PrimaryWrites;struct agxw_g17_job*Job;} AGXW_G17R_VM;
struct model_boot {bool running,faulted;struct{struct{void*cpu;uint64_t physical;}regions[6];}config;};
typedef struct {struct model_boot*Boot;LONG Lost,TimeoutPending;AGXW_G17R_VM Vm[4];} AGXW_G17R_STATE;
static AGXW_G17R_STATE cpu_state;static struct model_boot cpu_boot;
static AGXW_G17R_STATE*AgxwG17rState(PAGXW_ADAPTER a){(void)a;return &cpu_state;}
static bool agxw_g17_job_retirement_proven(struct agxw_g17_job*j){return j->retired;}

#define AGXW_PAGING_DETAIL_SHADOW_WRITER_ACTIVE 1
#define STATUS_NOT_FOUND (-9)
typedef struct {PAGXW_ALLOCATION Allocation;PAGXW_ALLOCATION_FALLBACK_RECORD OldRecord;bool WasBound,OldDirty;SIZE_T PageIndex;} AGXW_LEAF_TRANSACTION_PAGE;
static PAGXW_ALLOCATION lookup_owner;
static NTSTATUS AgxwFindAllocationShadowPhysicalLocked(PAGXW_ADAPTER a,uint64_t pa,PAGXW_ALLOCATION*out,SIZE_T*page){(void)a;if(lookup_owner)for(SIZE_T i=0;i<lookup_owner->ShadowPageCount;i++)if(lookup_owner->FallbackRecords[i].Backing.PhysicalPages[0]==pa){*out=lookup_owner;*page=i;return 0;}return STATUS_NOT_FOUND;}
static bool AgxwAllocationSourcePagesMapped(PAGXW_ADAPTER a,PAGXW_ALLOCATION b,const uint64_t*p){(void)a;(void)b;(void)p;return true;}
static bool AgxwMemorySourceAliasMatches(PAGXW_ALLOCATION_SOURCE_ALIAS a,const uint64_t*p){(void)a;(void)p;return true;}

static BOOLEAN AgxwReferenceDisplayAllocation(PAGXW_ADAPTER,HANDLE,PAGXW_DISPLAY_ALLOCATION_VIEW);
static LONG InterlockedIncrement(LONG*p){return ++*p;}
static LONG64 InterlockedIncrement64(LONG64*p){return ++*p;}
static LONG64 InterlockedExchange64(LONG64*p,LONG64 v){LONG64 o=*p;*p=v;return o;}
static void*InterlockedExchangePointer(void*volatile*p,void*v){void*o=*p;*p=v;return o;}
