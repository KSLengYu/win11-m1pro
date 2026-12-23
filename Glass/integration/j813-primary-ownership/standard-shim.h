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
typedef int MEMORY_CACHING_TYPE; typedef int D3DDDIFORMAT;
#define MmWriteCombined 2
#define MAXLONG INT32_MAX
#define _Use_decl_annotations_
#ifdef AGXW_SHIM_MM_MODEL
/* 0.20.3.0 U1b: copies are logged (destination, length) while piece_watch is set, so a case can show that each
 * snapshot copy piece stays inside one 16 KiB slot page. The copy itself is memcpy, as before. */
#define PIECE_LOG 8192u
static int piece_watch;static size_t piece_count;static struct {void*d;size_t n;} pieces[PIECE_LOG];
/* 0.20.3.0 U1a: barriers are logged in order with the copies while barrier_watch is set (KeMemoryBarrier = DMB SY,
 * _DataSynchronizationBarrier = DSB SY on ARM64), so a case can show which barrier follows the last slot store. */
static int barrier_watch,bar_n;static unsigned long ev_seq,last_copy_seq;static struct {char k;unsigned long seq;} bar[64];
static void model_barrier(char k){if(barrier_watch&&bar_n<64){bar[bar_n].k=k;bar[bar_n].seq=++ev_seq;bar_n++;}}
#define KeMemoryBarrier() model_barrier('M')
#define _DataSynchronizationBarrier() model_barrier('D')
/* 0.20.3.0 U1b pieces (reviewer part 40): a copy whose source starts inside a live source mapping must end inside it;
 * one that runs past the mapping's end is counted (copy_outside_map) and copies only what lies inside, so a case
 * names the fault instead of a read past the buffer ending the process. */
static unsigned long copy_outside_map;static size_t model_source_fit(const void*s,size_t n);
static void model_copy(void*d,const void*s,size_t n){if(piece_watch&&piece_count<PIECE_LOG){pieces[piece_count].d=d;pieces[piece_count].n=n;piece_count++;}if(barrier_watch)last_copy_seq=++ev_seq;size_t k=model_source_fit(s,n);if(k<n)copy_outside_map++;memcpy(d,s,k);}
#define RtlCopyMemory(d,s,n) model_copy(d,s,n)
#else
#define RtlCopyMemory(d,s,n) memcpy(d,s,n)
#endif
#define D3DDDIFMT_A8R8G8B8 21
#define D3DDDIFMT_X8R8G8B8 22
#define STATUS_REVISION_MISMATCH (-12)
#define STATUS_RETRY (-13)
#define STATUS_INVALID_BUFFER_SIZE (-14)
#define AGXW_CDD_PRESENT_MAX_RECTS 64
#define TRUE true
#define FALSE false
#define MAXULONG UINT32_MAX
#define MAXSIZE_T SIZE_MAX
#define PASSIVE_LEVEL 0
#define MmNonCached 0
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
#ifndef AGXW_SHIM_MM_MODEL
#define KeMemoryBarrier() ((void)0)
#define _DataSynchronizationBarrier() ((void)0)
#endif
static int irql,profile=AGXW_PROFILE_J813,chunk_calls,fail_chunk,bad_physical,chunk_live,meta_calls,fail_meta,meta_live,locked,bug_expected;
static jmp_buf bug;
static int KeGetCurrentIrql(void){return irql;}
static LONG InterlockedExchange(LONG*p,LONG v){LONG o=*p;*p=v;return o;}
static LONG InterlockedCompareExchange(LONG*p,LONG v,LONG c){LONG o=*p;if(o==c)*p=v;return o;}
static void *ExAllocatePool2(int f,size_t n,int tag){(void)f;(void)tag;if(++meta_calls==fail_meta)return NULL;void*p=calloc(1,n);if(p)meta_live++;return p;}
static void ExFreePoolWithTag(void*p,int tag){(void)tag;assert(p);meta_live--;free(p);}
static _Noreturn void KeBugCheckEx(int c,uintptr_t a,uintptr_t b,uintptr_t d,uintptr_t e){(void)c;(void)a;(void)b;(void)d;(void)e;if(bug_expected)longjmp(bug,1);abort();}
typedef struct {int64_t QuadPart;} PHYSICAL_ADDRESS;
/* Contiguous chunks (0.20.3.0 U1a expectation): the pool's chunks are MmNonCached and U1a's own slot chunks
 * MmWriteCombined; no other type is asked for, each chunk's type is recorded (chunk_cache, for the cases) and a chunk
 * is freed with the type it was allocated with. Bases are 4 KiB aligned (MmGetPhysicalAddress below). */
static void*chunk_ptr[128];static size_t chunk_size[128];static int chunk_cache[128];
static void *MmAllocateContiguousMemorySpecifyCacheNode(size_t n,PHYSICAL_ADDRESS l,PHYSICAL_ADDRESS h,PHYSICAL_ADDRESS b,int cache,int node){(void)l;(void)h;(void)b;(void)node;assert((cache==MmNonCached||cache==MmWriteCombined)&&!locked);if(++chunk_calls==fail_chunk)return NULL;assert(chunk_calls<128);void*p=malloc(n);assert(p);chunk_ptr[chunk_calls]=p;chunk_size[chunk_calls]=n;chunk_cache[chunk_calls]=cache;chunk_live++;return p;}
static PHYSICAL_ADDRESS MmGetPhysicalAddress(void*p){for(int i=1;i<=chunk_calls;i++)if(chunk_ptr[i]==p)return(PHYSICAL_ADDRESS){bad_physical==i?((int64_t)1<<42):0x10000000ll+(int64_t)i*0x800000+4096};abort();}
static void MmFreeContiguousMemorySpecifyCache(void*p,size_t n,int cache){for(int i=1;i<=chunk_calls;i++)if(chunk_ptr[i]==p){assert(n==chunk_size[i]&&cache==chunk_cache[i]);chunk_ptr[i]=NULL;chunk_live--;free(p);return;}abort();}
/* For the cases: the live chunk holding physical address pa (0 when none), and the host bytes the DCP would read there. */
static int model_pa_chunk(uint64_t pa){for(int i=1;i<=chunk_calls;i++)if(chunk_ptr[i]){uint64_t b=(uint64_t)MmGetPhysicalAddress(chunk_ptr[i]).QuadPart;if(pa>=b&&pa<b+chunk_size[i])return i;}return 0;}
static unsigned char*model_pa_host(uint64_t pa){int i=model_pa_chunk(pa);return i?(unsigned char*)chunk_ptr[i]+(pa-(uint64_t)MmGetPhysicalAddress(chunk_ptr[i]).QuadPart):NULL;}
typedef struct {ULONG SizeOfBitMap;ULONG*Buffer;} RTL_BITMAP;
static void RtlInitializeBitMap(RTL_BITMAP*b,ULONG*p,ULONG n){b->SizeOfBitMap=n;b->Buffer=p;}
static bool bit(RTL_BITMAP*b,ULONG i){return(b->Buffer[i/32]>>(i%32))&1;}
static ULONG RtlFindClearBitsAndSet(RTL_BITMAP*b,ULONG n,ULONG hint){(void)hint;assert(locked);for(ULONG i=0;i+n<=b->SizeOfBitMap;i++){ULONG k=0;while(k<n&&!bit(b,i+k))k++;if(k==n){for(k=0;k<n;k++)b->Buffer[(i+k)/32]|=1u<<((i+k)%32);return i;}i+=k;}return MAXULONG;}
static bool RtlAreBitsSet(RTL_BITMAP*b,ULONG i,ULONG n){assert(locked);for(ULONG k=0;k<n;k++)if(!bit(b,i+k))return false;return true;}
static void RtlClearBits(RTL_BITMAP*b,ULONG i,ULONG n){assert(locked);for(ULONG k=0;k<n;k++)b->Buffer[(i+k)/32]&=~(1u<<((i+k)%32));}
/* The PFN vector starts at pfns and may run past it into the storage that follows the MDL (AGXW_CDD_ALIAS_MDL's
 * Pfns, as in Windows), so MmGetMdlPfnArray is plain pointer arithmetic (no array bound for UBSan to apply).
 * 0.20.3.0 U1b pieces (expectation commit): Size is the WDK's CSHORT, signed 16 bits (km/wdm.h:18604,
 * km/miniport.h:965), and MmInitializeMdl stores it as the WDK macro does, sizeof(MDL) + sizeof(PFN_NUMBER) x pages,
 * so a list of more than 4,089 pages reads negative there. sizeof(MDL) is the pinned WDK's arm64 48. */
typedef struct {short Size;unsigned short MdlFlags;ULONG ByteCount;unsigned char *cpu;PFN_NUMBER pfns[4];} MDL,*PMDL;
_Static_assert(sizeof(MDL)==48,"the model's MDL is the WDK's arm64 size (48)");
static void MmInitializeMdl(PMDL p,void*v,size_t n){(void)v;assert(n&&n%PAGE_SIZE==0&&n<=UINT32_MAX);memset(p,0,sizeof(*p));p->Size=(short)(sizeof(MDL)+sizeof(PFN_NUMBER)*(n/PAGE_SIZE));p->ByteCount=(ULONG)n;}
#define MmGetMdlPfnArray(p) ((PPFN_NUMBER)((char*)(p)+offsetof(MDL,pfns)))
static size_t AgxwMemoryLeafMdlStride(void){return sizeof(MDL);}
typedef struct {PMDL Mdl;void*CpuAddress;uint64_t*PhysicalPages;size_t PageCount,Size;int CacheType;} AGXW_KERNEL_ALLOCATION,*PAGXW_KERNEL_ALLOCATION;
typedef struct {PMDL Mdl;int CacheType;} AGXW_ALLOCATION_SOURCE_ALIAS,*PAGXW_ALLOCATION_SOURCE_ALIAS;
struct ntasi_agx_bo_shadow_page {unsigned bound,source_count;uint64_t source_pa[4];};
struct _RECORD;struct _ADAPTER;
typedef struct _ALLOC {struct agxw_allocation_plan Plan;LONG SubmissionReferenceCount,DisplayReferenceCount,ReadMappingReferenceCount,DestroyPending,GpuWriteCompletedCount,PrimaryWriteReferenceCount;UINT Width,Height;D3DDDIFORMAT Format;unsigned char *source_bytes;uint64_t source_base;bool mapped,StandardGpuActive,DirectScanout,PrimaryCpuWriteActive,PrimaryCpuWriteFailed,PrimaryCpuWriteCompleted;void*ContentDonor;struct _ADAPTER*Adapter;SIZE_T ShadowPageCount;struct _RECORD*FallbackRecords;} ALLOC,AGXW_ALLOCATION,*PAGXW_ALLOCATION;
typedef struct _RECORD {struct ntasi_agx_bo_shadow_page Page;struct{PAGXW_ALLOCATION Allocation;SIZE_T PageIndex;struct _RECORD*Record;uint64_t Generation,PhysicalAddress;}Lookup;ULONG State;UCHAR BackingOwnership;PAGXW_ALLOCATION Allocation;SIZE_T PageIndex;AGXW_KERNEL_ALLOCATION Backing;AGXW_ALLOCATION_SOURCE_ALIAS Alias;LONG DisplayReferenceCount;BOOLEAN TransactionReserve;} AGXW_ALLOCATION_FALLBACK_RECORD,*PAGXW_ALLOCATION_FALLBACK_RECORD;
typedef struct {PAGXW_ALLOCATION Allocation;} AGXW_DISPLAY_ALLOCATION_VIEW,*PAGXW_DISPLAY_ALLOCATION_VIEW;
typedef struct {bool InUse;uint64_t Generation;SIZE_T OffsetInPages,NumberOfPages;LONG DisplayReferenceCount;} AMAP,*PAGXW_APERTURE_MAPPING;
typedef struct _ADAPTER {void *G17PrimaryWriteQuarantine;AMAP *ApertureMappings;ULONG ApertureMappingCapacity;LONG64 AllocationShadowCopyInBytes,AllocationShadowCopyOutBytes;LONG DisplayScanoutMode,DisplayFlipPoisoned,DisplayBltFlipNoSlotCount,DisplayBltFlipRefusedCount,DisplayBltFlipQueuedCount;LONG64 DisplayBltFlipPendingAddress,DisplayFlipGeneration;void*DisplayBltFlipPendingAllocation;LONG PagingFailureDetail;ULONG G17PrimaryWriteQuarantineCount;bool G17PrimaryWriteContract,Started,Stopping;void*G17PrimaryPool;LONG BackingPoolReady;ULONG BackingPoolPageCount;struct{ULONG kmd_noncached_first_page;}BackingPoolPartition;struct{uint64_t data_base;}BackingPoolHeader;PPFN_NUMBER AperturePagePfns;SIZE_T AperturePageCount;} ADAPTER,*PAGXW_ADAPTER;
static ADAPTER adapter;
static void AgxwMemoryLock(PAGXW_ADAPTER a){(void)a;assert(!locked);locked=1;}
/* 0.20.3.0 U1a: the pool's start parameters (driver-key DWORDs) and its AgxwSnapshotSlotV1 record, modelled at
 * the driver's own two helpers (outside the extracted pool block; their bodies call AgxwReadDriverKeyDword and
 * IoOpenDeviceRegistryKey / ZwSetValueKey / ZwFlushKey, compiled by g17-paging and native). A record write is
 * outside AgxwMemoryLock; each is captured with its flush flag. Absent unless a case sets slot_param_present. */
#include <wchar.h>
static int slot_param_present,slot_param_reads,param_reads;static ULONG slot_param;
static BOOLEAN AgxwG17PoolParameter(PAGXW_ADAPTER a,const wchar_t*name,ULONG*v){(void)a;param_reads++;if(wcscmp(name,L"AgxwSnapshotSlotCache")==0){slot_param_reads++;if(slot_param_present){*v=slot_param;return TRUE;}}return FALSE;}
struct agxw_unified_snapshot_slot_v1;
#define SLOT_RECORD_BYTES 40
static int slot_writes,slot_flushes;static unsigned char slot_record[8][SLOT_RECORD_BYTES];static int slot_record_flush[8];
static void AgxwStandardSnapshotSlotRecordWrite(PAGXW_ADAPTER a,const struct agxw_unified_snapshot_slot_v1*r,BOOLEAN f){(void)a;assert(!locked&&r);if(slot_writes<8){memcpy(slot_record[slot_writes],r,SLOT_RECORD_BYTES);slot_record_flush[slot_writes]=f;}slot_writes++;if(f)slot_flushes++;}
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
typedef struct {struct model_boot*Boot;LONG Lost,TimeoutPending,Outstanding;AGXW_G17R_VM Vm[4];ULONG IdleServiceMs,IdlePolls;uint64_t LastIdlePoll;} AGXW_G17R_STATE;
static AGXW_G17R_STATE cpu_state;static struct model_boot cpu_boot;
static AGXW_G17R_STATE*AgxwG17rState(PAGXW_ADAPTER a){(void)a;return &cpu_state;}
static bool agxw_g17_job_retirement_proven(struct agxw_g17_job*j){return j->retired;}

#define AGXW_PAGING_DETAIL_SHADOW_WRITER_ACTIVE 1
#define STATUS_NOT_FOUND (-9)
typedef struct {PAGXW_ALLOCATION Allocation;PAGXW_ALLOCATION_FALLBACK_RECORD OldRecord;bool WasBound,OldDirty;SIZE_T PageIndex;} AGXW_LEAF_TRANSACTION_PAGE;
static PAGXW_ALLOCATION lookup_owner;
static NTSTATUS AgxwFindAllocationShadowPhysicalLocked(PAGXW_ADAPTER a,uint64_t pa,PAGXW_ALLOCATION*out,SIZE_T*page){(void)a;if(lookup_owner)for(SIZE_T i=0;i<lookup_owner->ShadowPageCount;i++)if(lookup_owner->FallbackRecords[i].Backing.PhysicalPages[0]==pa){*out=lookup_owner;*page=i;return 0;}return STATUS_NOT_FOUND;}
static bool AgxwAllocationSourcePagesMapped(PAGXW_ADAPTER a,PAGXW_ALLOCATION b,const uint64_t*p){(void)a;(void)b;(void)p;return b->mapped && p[0]>=b->source_base && p[3]<b->source_base+b->Plan.allocation_size;}
static bool AgxwMemorySourceAliasMatches(const AGXW_ALLOCATION_SOURCE_ALIAS *a,const uint64_t*p){return a->Mdl && a->Mdl->cpu && a->Mdl->pfns[0]*PAGE_SIZE==p[0];}

static BOOLEAN AgxwReferenceDisplayAllocation(PAGXW_ADAPTER,HANDLE,PAGXW_DISPLAY_ALLOCATION_VIEW);
static LONG InterlockedIncrement(LONG*p){return ++*p;}
static LONG64 InterlockedIncrement64(LONG64*p){return ++*p;}
static LONG64 InterlockedExchange64(LONG64*p,LONG64 v){LONG64 o=*p;*p=v;return o;}
static void*InterlockedExchangePointer(void*volatile*p,void*v){void*o=*p;*p=v;return o;}

static LONG InterlockedDecrement(LONG *p){return --*p;}
static LONG64 InterlockedExchangeAdd64(LONG64*p,LONG64 n){LONG64 o=*p;*p+=n;return o;}
static PAGXW_ALLOCATION AgxwAllocationFromDriverHandle(HANDLE h,PAGXW_ADAPTER a){PAGXW_ALLOCATION p=h;return p&&p->Adapter==a?p:NULL;}
static bool AgxwAllocationValid(PAGXW_ALLOCATION p,PAGXW_ADAPTER a){return p&&p->Adapter==a;}
static BOOLEAN AgxwReferenceDisplayAllocation(PAGXW_ADAPTER a,HANDLE h,PAGXW_DISPLAY_ALLOCATION_VIEW v){assert(locked);PAGXW_ALLOCATION p=h;if(!AgxwAllocationValid(p,a)||p->DestroyPending)return false;p->DisplayReferenceCount++;v->Allocation=p;return true;}
static int fail_map, map_calls, fail_copy;
static void KeFlushIoBuffers(PMDL m,bool r,bool d){(void)r;(void)d;assert(m);}
static void*AgxwMemorySourceAliasMapLocked(PAGXW_ADAPTER a,const AGXW_ALLOCATION_SOURCE_ALIAS*x,unsigned n){(void)a;(void)n;assert(locked);if(++map_calls==fail_map)return NULL;return x->Mdl->cpu;}
static void AgxwMemorySourceAliasUnmapLocked(PAGXW_ADAPTER a,const AGXW_ALLOCATION_SOURCE_ALIAS*x,void*p,unsigned n){(void)a;(void)x;(void)p;(void)n;assert(locked);}
static PAGXW_ALLOCATION_FALLBACK_RECORD AgxwMemoryFallbackAtLocked(PAGXW_ALLOCATION a,SIZE_T i){return i<a->ShadowPageCount?&a->FallbackRecords[i]:NULL;}
typedef struct {LONG left,top,right,bottom;} RECT;
static NTSTATUS AgxwCddAllocationReadyLocked(PAGXW_ADAPTER a,PAGXW_ALLOCATION p,bool primary,uint64_t*o,NTSTATUS*r,void*d){(void)d;(void)primary;assert(locked);*r=-3;if(!AgxwAllocationValid(p,a)||!p->mapped)return -3;*o=p->source_base;*r=0;return 0;}
#ifndef AGXW_SHIM_MM_MODEL
/* Workflows that keep the modelled source maps (standard-scanout, no-producer): a span and a whole frame are the
 * allocation's own bytes. The whole-frame mapper (0.20.3.0 U1b) is modelled the same way, with the real one's
 * signature; it is unused until U1b's code calls it. Since the U1b pieces expectation commit the whole-frame mapper
 * maps a piece that starts base - source_base bytes into the allocation, and the refill's up-front page check
 * (AgxwCddWholePagesValidLocked, the real one runs in the standard workflow) is modelled as passing. */
typedef struct {MDL Mdl;} AGXW_CDD_ALIAS_MDL,*PAGXW_CDD_ALIAS_MDL;
typedef struct {unsigned char*Bytes;SIZE_T ByteCount;PMDL Mdl;} AGXW_CDD_MAPPED_SPAN,*PAGXW_CDD_MAPPED_SPAN;
static NTSTATUS AgxwCddMapSpanLocked(PAGXW_ADAPTER a,const AGXW_ALLOCATION*p,uint64_t base,uint64_t off,SIZE_T n,PAGXW_CDD_ALIAS_MDL m,PAGXW_CDD_MAPPED_SPAN v){(void)a;assert(locked&&base==p->source_base&&p->mapped&&off+n<=p->Plan.allocation_size);if(++map_calls==fail_map)return -1;if(n>65536)n=65536;v->Bytes=p->source_bytes+off;v->ByteCount=n;v->Mdl=&m->Mdl;return 0;}
static void AgxwCddUnmapSpan(PAGXW_CDD_ALIAS_MDL m,PAGXW_CDD_MAPPED_SPAN v){(void)m;(void)v;assert(locked);}
static NTSTATUS AgxwCddWholePagesValidLocked(PAGXW_ADAPTER a,uint64_t base,SIZE_T n){(void)a;(void)base;assert(locked&&n);return 0;}
/* Reviewer part 37 item 1: whole_refuse makes every whole-frame map return no mapping (a NULL map), as the real
 * mapper reports it; the copy then falls back to the modelled spans. */
static int whole_refuse;
static NTSTATUS AgxwCddMapWholeLocked(PAGXW_ADAPTER a,const AGXW_ALLOCATION*p,uint64_t base,SIZE_T n,PMDL m,SIZE_T cap,PAGXW_CDD_MAPPED_SPAN v){(void)a;(void)cap;assert(locked&&base>=p->source_base&&p->mapped&&base-p->source_base+n<=p->Plan.allocation_size&&m);if(whole_refuse)return STATUS_INSUFFICIENT_RESOURCES;v->Bytes=p->source_bytes+(base-p->source_base);v->ByteCount=n;v->Mdl=m;return 0;}
#else
/* Mm-level model (0.20.3.0 U1b expectation commit): run-standard.py extracts the real AgxwCddMapSpanLocked and
 * AgxwCddUnmapSpan (and the whole-frame mapper once it exists) with their types, and they run on this.
 * - Aperture page k holds PFN model_pfn(k), a permutation, so the PFNs of one frame are discontiguous; pages no
 *   allocation covers hold AGXW_APERTURE_INVALID_PFN.
 * - A PFN's bytes are those of the allocation (registered by the e2e's make()) whose aperture range holds its page;
 *   bytes outside every allocation read 0xEE.
 * - A map is a copy-in of those bytes into a host buffer, so a wrong PFN or page order shows as wrong bytes. It
 *   records its mode, cache type, BugCheckOnFailure, priority and page count; mm_refuse_above models system-PTE
 *   pressure (a map of more pages returns NULL).
 * - U1b pieces (expectation commit): every map asked for is logged in order (its first aperture page, pages, the
 *   MDL's Size as stored, made or refused, and its arguments); mm_refuse_nth refuses the n-th map asked for (1-based,
 *   0 = none), so a case can refuse one piece of a refill and not the other. */
#include "aperture-consts.h" /* AGXW_APERTURE_INVALID_PFN (AppleAgxWddm.h) and AGXW_PHYSICAL_ADDRESS_LIMIT (M), extracted */
#define KernelMode 0
#define NormalPagePriority 16u          /* WDM MM_PAGE_PRIORITY */
#define MdlMappingNoExecute 0x40000000u /* WDM */
#define MODEL_PFN_BASE 0x100000u
#define MODEL_APERTURE_PAGES 0xA0000u   /* 2.5 GiB of 4 KiB aperture pages: every e2e allocation's range */
static PFN_NUMBER model_pfn(size_t k){return (PFN_NUMBER)(MODEL_PFN_BASE+(k^5u));}
static struct {uint64_t base;size_t size;const unsigned char*bytes;} model_owner[16];static int model_owners;
static void model_register(uint64_t base,size_t size,const unsigned char*bytes){
 assert(model_owners<16&&size&&base+size<=(uint64_t)MODEL_APERTURE_PAGES*PAGE_SIZE);
 if(!adapter.AperturePagePfns){adapter.AperturePagePfns=malloc(MODEL_APERTURE_PAGES*sizeof(PFN_NUMBER));assert(adapter.AperturePagePfns);
  for(size_t k=0;k<MODEL_APERTURE_PAGES;k++)adapter.AperturePagePfns[k]=AGXW_APERTURE_INVALID_PFN;adapter.AperturePageCount=MODEL_APERTURE_PAGES;}
 model_owner[model_owners].base=base;model_owner[model_owners].size=size;model_owner[model_owners].bytes=bytes;model_owners++;
 for(uint64_t k=base/PAGE_SIZE;k<(base+size+PAGE_SIZE-1)/PAGE_SIZE;k++)adapter.AperturePagePfns[k]=model_pfn((size_t)k);}
static void model_page(PFN_NUMBER pfn,unsigned char*out){
 assert(pfn>=MODEL_PFN_BASE);uint64_t at=(uint64_t)((pfn-MODEL_PFN_BASE)^5u)*PAGE_SIZE;memset(out,0xEE,PAGE_SIZE);
 for(int i=0;i<model_owners;i++){uint64_t b=model_owner[i].base,e=b+model_owner[i].size,lo=at>b?at:b,hi=at+PAGE_SIZE<e?at+PAGE_SIZE:e;
  if(lo<hi)memcpy(out+(lo-at),model_owner[i].bytes+(lo-b),(size_t)(hi-lo));}}
static int mm_maps,mm_unmaps,mm_live,mm_refused,mm_refuse_above,mm_last_mode=-1,mm_last_cache=-1;static unsigned mm_last_bug=~0u,mm_last_prio;static size_t mm_max_pages;
static struct {void*p;PMDL m;} mm_map[16];
#define MM_LOG 1024 /* a refused piece's 256 span maps and more fit */
static int mm_calls,mm_refuse_nth,mm_logged;
static struct {size_t first,pages;short size;bool made;int mode,cache;unsigned bug,prio;} mm_log[MM_LOG];
static void*MmMapLockedPagesSpecifyCache(PMDL m,int mode,int cache,void*base,unsigned bug,unsigned prio){
 assert(m&&!base&&(m->MdlFlags&MDL_PAGES_LOCKED)&&m->ByteCount);
 size_t n=m->ByteCount/PAGE_SIZE;PPFN_NUMBER f=MmGetMdlPfnArray(m);int s=0,l=mm_logged<MM_LOG?mm_logged++:-1;
 mm_last_mode=mode;mm_last_cache=cache;mm_last_bug=bug;mm_last_prio=prio;mm_calls++;
 if(l>=0){mm_log[l].first=(size_t)((f[0]-MODEL_PFN_BASE)^5u);mm_log[l].pages=n;mm_log[l].size=m->Size;mm_log[l].made=false;
  mm_log[l].mode=mode;mm_log[l].cache=cache;mm_log[l].bug=bug;mm_log[l].prio=prio;}
 if((mm_refuse_above&&n>(size_t)mm_refuse_above)||mm_calls==mm_refuse_nth){mm_refused++;return NULL;}
 if(n>mm_max_pages)mm_max_pages=n; /* the largest map MADE; a refused one is counted in mm_refused only */
 while(s<16&&mm_map[s].p)s++;assert(s<16);
 unsigned char*b=malloc(n*PAGE_SIZE);assert(b);for(size_t i=0;i<n;i++)model_page(f[i],b+i*PAGE_SIZE);
 if(l>=0)mm_log[l].made=true;
 mm_map[s].p=b;mm_map[s].m=m;mm_maps++;mm_live++;return b;}
static size_t model_source_fit(const void*s,size_t n){const unsigned char*c=s;for(int i=0;i<16;i++){const unsigned char*b=mm_map[i].p;if(b&&c>=b&&c<b+mm_map[i].m->ByteCount){size_t room=(size_t)(b+mm_map[i].m->ByteCount-c);return n<room?n:room;}}return n;}
static void MmUnmapLockedPages(void*p,PMDL m){for(int s=0;s<16;s++)if(mm_map[s].p==p){assert(mm_map[s].m==m);free(p);mm_map[s].p=NULL;mm_unmaps++;mm_live--;return;}abort();}
static void MmUnmapIoSpace(void*p,size_t n){(void)p;(void)n;abort();}
#endif
static NTSTATUS AgxwCddCopyLinearApertureLocked(PAGXW_ADAPTER a,const AGXW_ALLOCATION*s,uint64_t sb,const AGXW_ALLOCATION*d,uint64_t db,SIZE_T n){(void)a;assert(locked&&sb==s->source_base&&db==d->source_base&&n<=s->Plan.allocation_size&&n<=d->Plan.allocation_size);memcpy(d->source_bytes,s->source_bytes,fail_copy?n/2:n);return fail_copy?-8:0;}
static NTSTATUS AgxwCddCopyRowLocked(PAGXW_ADAPTER a,const AGXW_ALLOCATION*s,uint64_t sb,uint64_t so,const AGXW_ALLOCATION*d,uint64_t db,uint64_t doff,SIZE_T n){(void)a;assert(locked&&sb==s->source_base&&db==d->source_base&&so+n<=s->Plan.allocation_size&&doff+n<=d->Plan.allocation_size);memcpy(d->source_bytes+doff,s->source_bytes+so,n);return 0;}
static NTSTATUS AgxwCddFillRowLocked(PAGXW_ADAPTER a,const AGXW_ALLOCATION*d,uint64_t db,uint64_t off,SIZE_T pixels,UINT color){(void)a;assert(locked&&db==d->source_base&&off+pixels*4<=d->Plan.allocation_size);for(SIZE_T i=0;i<pixels;i++)((UINT32*)(d->source_bytes+off))[i]=color;return 0;}
typedef struct {uint64_t PhysicalAddress;PAGXW_ALLOCATION Allocation;uint64_t Generation;SIZE_T AperturePage;PVOID Record;uint8_t Fallback,Retained;} AGXW_DISPLAY_PHYSICAL_REFERENCE,*PAGXW_DISPLAY_PHYSICAL_REFERENCE;
typedef struct {PAGXW_ALLOCATION Allocation;SIZE_T PageIndex;} AGXW_SUBMISSION_SHADOW_REFERENCE;
static NTSTATUS AgxwValidateAllocationShadowReferenceForSubmissionLocked(PAGXW_ADAPTER a,const AGXW_SUBMISSION_SHADOW_REFERENCE*r){return AgxwAllocationValid(r->Allocation,a)&&r->Allocation->mapped?0:-3;}
static void AgxwDereferenceAllocationShadowForSubmissionLocked(PAGXW_ADAPTER a,AGXW_SUBMISSION_SHADOW_REFERENCE*r){(void)a;if(r->Allocation){r->Allocation->SubmissionReferenceCount--;r->Allocation=NULL;}}
static NTSTATUS AgxwMemoryPagingVirtualWalkLocked(PAGXW_ADAPTER a,uint32_t vm,uint64_t va,unsigned perm,void*x,uint64_t*out){(void)a;(void)vm;(void)perm;(void)x;*out=va;return 0;}
