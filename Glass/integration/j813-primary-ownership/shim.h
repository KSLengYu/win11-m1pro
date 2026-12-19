/* SPDX-License-Identifier: MIT */
#pragma once
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vulkan/vulkan_core.h>
#include "agxw_contract.h"
#include "agxw_profile.h"
#include "agx_primary_write.h"
#define static_assert _Static_assert
#define TRUE true
#define FALSE false
#define VOID void
typedef bool BOOLEAN;
typedef int32_t LONG, NTSTATUS;
typedef uint32_t ULONG, UINT, USHORT;
typedef uint64_t ULONGLONG;
typedef size_t SIZE_T;
#define STATUS_SUCCESS 0
#define STATUS_NOT_FOUND (-1)
#define STATUS_INVALID_PARAMETER (-2)
#define STATUS_INVALID_DEVICE_STATE (-3)
#define STATUS_INTEGER_OVERFLOW (-4)
#define STATUS_RETRY (-5)
#define STATUS_DEVICE_BUSY (-6)
#define STATUS_NOT_SUPPORTED (-7)
#define STATUS_REVISION_MISMATCH (-8)
#define STATUS_INSUFFICIENT_RESOURCES (-9)
#define STATUS_DEVICE_HARDWARE_ERROR (-10)
#define STATUS_ACCESS_DENIED (-11)
#define NT_SUCCESS(s) ((s)>=0)
#define PASSIVE_LEVEL 0
#define KeGetCurrentIrql() 0
#define POOL_FLAG_NON_PAGED 0
#define FIELD_OFFSET(t,f) offsetof(t,f)
#define RtlZeroMemory(p,n) memset(p,0,n)
#define RtlCopyMemory(p,q,n) memcpy(p,q,n)
#define RtlCompareMemory(p,q,n) (memcmp(p,q,n)==0?(n):0)
#define KeMemoryBarrier() ((void)0)
#define NTASI_AGX_BO_UAT_PAGE_SIZE 16384u
#define NTASI_AGX_BO_SHADOW_MAX_SUBPAGES 4u
#define InterlockedIncrement(p) (++*(p))
#define InterlockedDecrement(p) (--*(p))
static LONG InterlockedCompareExchange(LONG *p,LONG a,LONG b){LONG v=*p;if(v==b)*p=a;return v;}
static LONG InterlockedExchange(LONG *p,LONG a){LONG v=*p;*p=a;return v;}
static bool pool_fail;
static void *ExAllocatePool2(int flags,size_t n,int tag){return pool_fail?NULL:calloc(1,n);}
static void ExFreePoolWithTag(void *p,int tag){free(p);}
struct ntasi_agx_bo_shadow_page {uint32_t bound,source_count;uint64_t source_pa[4];};
#define MmNonCached 0
#define MmWriteCombined 2
typedef struct _KERNEL {uint64_t *PhysicalPages;void *CpuAddress,*Mdl;int CacheType;} KERNEL,*PAGXW_KERNEL_ALLOCATION;
typedef struct {void *Mdl;int CacheType;} AGXW_ALLOCATION_SOURCE_ALIAS;
typedef struct _ALLOCATION AGXW_ALLOCATION,*PAGXW_ALLOCATION;
typedef struct _RECORD {
 unsigned State;PAGXW_ALLOCATION Allocation;SIZE_T PageIndex;
 struct {PAGXW_ALLOCATION Allocation;SIZE_T PageIndex;uint64_t PhysicalAddress,Generation;} Lookup;
 KERNEL Backing;AGXW_ALLOCATION_SOURCE_ALIAS Alias;struct ntasi_agx_bo_shadow_page Page;LONG DisplayReferenceCount;
} RECORD,*PAGXW_ALLOCATION_FALLBACK_RECORD;
struct _ALLOCATION {
 bool PrimaryCpuWriteActive,PrimaryCpuWriteFailed,PrimaryCpuWriteCompleted;
 bool valid,DirectScanout;struct {bool primary,direct_scanout,shareable,cpu_visible,cached;}Plan;
 PAGXW_ALLOCATION ContentDonor;LONG SubmissionReferenceCount,PrimaryWriteReferenceCount,DisplayReferenceCount,GpuWriteCompletedCount;
 SIZE_T ShadowPageCount;RECORD *records;
 /* Standard CPU-visible primaries (snapshot 32ec3e8) are owned by
  * run-standard.py. Here no allocation is standard, and every standard-only
  * helper aborts if reached, so this workflow cannot claim that coverage. */
 bool standard,StandardGpuActive;RECORD *FallbackRecords;
};
typedef struct _ADAPTER {bool G17PrimaryWriteContract;void *G17PrimaryWriteQuarantine;ULONG G17PrimaryWriteQuarantineCount;} ADAPTER,*PAGXW_ADAPTER;
static bool AgxwStandardPrimary(PAGXW_ALLOCATION a){return a!=NULL&&a->standard;}
static bool AgxwMemorySourceAliasMatches(const AGXW_ALLOCATION_SOURCE_ALIAS*a,const uint64_t*p){(void)a;(void)p;abort();}
static bool AgxwAllocationSourcePagesMapped(PAGXW_ADAPTER d,PAGXW_ALLOCATION a,const uint64_t*p){(void)d;(void)a;(void)p;abort();}
static NTSTATUS AgxwMemoryCopyShadowBytesToSourcePageLocked(PAGXW_ADAPTER d,PAGXW_ALLOCATION a,SIZE_T i){(void)d;(void)a;(void)i;abort();}
static NTSTATUS AgxwMemoryCopySourceIntoShadowLocked(PAGXW_ADAPTER d,const AGXW_ALLOCATION_SOURCE_ALIAS*a,const uint64_t*p,PAGXW_KERNEL_ALLOCATION k){(void)d;(void)a;(void)p;(void)k;abort();}
typedef struct _AGXW_SUBMISSION_SHADOW_REFERENCE {
 PAGXW_ALLOCATION Allocation;SIZE_T PageIndex;uint64_t PhysicalAddress,Generation,SourcePa[4];
 uint8_t GpuWriteOwned,Finalized,DiagnosticSampled,DiagnosticByteOr,GpuDirtyPreexisting;
} AGXW_SUBMISSION_SHADOW_REFERENCE,*PAGXW_SUBMISSION_SHADOW_REFERENCE;
typedef struct _AGXW_PRIMARY_WRITE_SET AGXW_PRIMARY_WRITE_SET;
struct agxw_submit_resolution_cache;struct agxw_submit_va_resolution;struct agxw_submit_resolution_token;
static AGXW_ALLOCATION allocations[8];static RECORD records[8192];static uint64_t backing[8192];
static struct {uint64_t va,pa;bool writable;} mappings[17000];static unsigned mapping_count;
static const struct agxw_hardware_profile *AgxwHardwareProfile(PAGXW_ADAPTER a){return agxw_profile_lookup(AGXW_PROFILE_J813);}
static bool AgxwAllocationValid(PAGXW_ALLOCATION a,PAGXW_ADAPTER d){return a&&a->valid;}
static RECORD *AgxwMemoryFallbackAtLocked(PAGXW_ALLOCATION a,SIZE_T i){return i<a->ShadowPageCount?&a->records[i]:NULL;}
static NTSTATUS AgxwFindAllocationShadowPhysicalLocked(PAGXW_ADAPTER d,uint64_t pa,PAGXW_ALLOCATION *a,SIZE_T *index){
 for(unsigned n=0;n<8;n++)if(allocations[n].valid)for(unsigned i=0;i<allocations[n].ShadowPageCount;i++)if(allocations[n].records[i].Lookup.PhysicalAddress==pa){*a=&allocations[n];*index=i;return 0;}return STATUS_NOT_FOUND;
}
static NTSTATUS AgxwLookupAllocationShadowPhysicalCachedLocked(PAGXW_ADAPTER d,uint64_t pa,void*c,const void*r,const void*t,PAGXW_ALLOCATION*a,SIZE_T*i){return AgxwFindAllocationShadowPhysicalLocked(d,pa,a,i);}
static NTSTATUS AgxwMemoryPagingVirtualWalkLocked(PAGXW_ADAPTER d,uint32_t vm,uint64_t va,uint8_t rights,void*cache,uint64_t *pa){
 if(vm!=1)return STATUS_INVALID_PARAMETER;for(unsigned i=0;i<mapping_count;i++)if(mappings[i].va==va){if((rights&NTASI_AGX_UAT_PERM_W)&&!mappings[i].writable)return STATUS_ACCESS_DENIED;*pa=mappings[i].pa;return 0;}return STATUS_NOT_FOUND;
}
/* Mesa state is input recording state. All ownership/canonicalization bodies
 * below are extracted unchanged; Vulkan/firmware effects remain modeled. */
#define HK_MAX_RTS 8
#define HK_DRM_MAX_FRAGMENT_ATTACHMENTS 20
#define ARRAY_SIZE(a) (sizeof(a)/sizeof((a)[0]))
#define MIN2(a,b) ((a)<(b)?(a):(b))
#define MAX2(a,b) ((a)>(b)?(a):(b))
#define container_of(p,t,m) ((t*)((char*)(p)-offsetof(t,m)))
struct hk_image_plane {uint64_t addr;struct {uint64_t size_B;}layout;};
struct hk_image {struct {VkImageCreateFlags create_flags;}vk;uint8_t plane_count;struct hk_image_plane planes[3];};
struct hk_image_view {struct {void *image;}vk;struct {uint8_t image_plane;}planes[3];};
struct hk_attachment {struct hk_image_view *iview,*resolve_iview;};
struct hk_rendering_state {unsigned color_att_count;bool g17p_direct_color_resolve;struct hk_attachment color_att[8],depth_att,stencil_att;};
struct hk_drm_attachment_set {struct {uint64_t pointer,size;}list[20];unsigned count;bool complete;};
static void hk_drm_attachment_set_init(struct hk_drm_attachment_set*s){memset(s,0,sizeof(*s));s->complete=true;}
static void hk_drm_attachment_set_add(struct hk_drm_attachment_set*s,uint64_t a,uint64_t n){if(s->count==20){s->complete=false;return;}s->list[s->count].pointer=a;s->list[s->count++].size=n;}
static uint8_t hk_image_aspects_to_plane(struct hk_image *i,VkImageAspectFlags a){return 0;}
struct hk_device {struct {bool primary_write_contract;}dev;};
static bool agx_native_graphics(const void *d){return false;}
struct hk_sync_xfer_dst {uint64_t lo,hi;bool valid,device_address;};
struct hk_cs {struct agx_primary_write_set primary_writes;bool m5_shader_writes_memory;};
struct hk_cmd_buffer {struct hk_device *device;struct {unsigned xfer_depth;struct hk_sync_xfer_dst xfer_dst;}sync;struct {struct {struct hk_rendering_state render;bool shaders_write_memory,xfb_enabled;}gfx;}state;};
static struct hk_device *hk_cmd_buffer_device(struct hk_cmd_buffer*c){return c->device;}
/* Miniport job/firmware effects: only known modeled retirement inputs can
 * release refs. The real service/publication/drop bodies consume them. */
#define AGXW_G17R_PENDING 8
#define AGXW_G17R_SLOTS 4
#define AGXW_G17R_OBJECTS 51
#define AGXW_G17R_WHERE(a,b,c) (a)
#define AGXW_G17_VM_CHECK_REASSERT_ON_MISMATCH 1
#define AGXW_G17_DDI_JOB_SUBMIT 1
#define AGXW_G17_DDI_SERVICE 2
#define AGXW_G17_REASON_ROOT_STALE 1
#define AGXW_G17_REASON_JOB_OPEN_FAILED 2
#define AGXW_G17_REASON_OK 3
#define AGXW_G17_REASON_JOB_FAULTED 4
#define AGXW_G17_REASON_COMPUTE_REFUSED 5
#define AGXW_G17_REASON_JOB_SUBMIT_REFUSED 6
#define AGXW_G17_REASON_ARGUMENT 7
#define AGXW_G17_REFUSAL_SITE_SUBMIT 1
#define AGXW_G17_JOB_ERR_UNSUPPORTED (-15)
#define AGXW_G17_JOB_ERR_FIRMWARE (-16)
#define AGXW_G17_JOB_ERR_STATE (-17)
#define AGXW_G17_JOB_SERVICE_PENDING 1
#define AGXW_G17_JOB_SERVICE_RETIRED 2
#define AGXW_VM_G17_ALL_SLOTS 0
#define AGXW_VM_G17_FENCE_FAULTED 1
#define AGXW_VM_G17_FENCE_RETIRED 2
#define AGXW_VM_G17_FENCE_PUBLISHED 3
#define NTASI_KMD_UAPI_CMD_COMPUTE 1
struct ntasi_kmd_uapi_cmd_header {uint32_t cmd_type;};
struct agxw_g17_job {bool graphics_ready,faulted;uint32_t retired_target_count,generation;struct {uint32_t failed_stage;}trace;};
typedef struct {UINT Fence;uint32_t Bytes;AGXW_PRIMARY_WRITE_SET *PrimaryWrites;struct ntasi_kmd_uapi_cmd_header Header;ULONG ContextId;uint8_t Payload[1024];} AGXW_G17R_PENDING_SUBMIT;
typedef struct {bool Redirected,Stale,JobBroken,Inflight;UINT InflightFence,Submits,JournaledFence,Retired,Context;uint32_t ObjectCount,PendingCount,PendingHead;void *Objects;struct agxw_g17_job *Job;AGXW_PRIMARY_WRITE_SET *PrimaryWrites;AGXW_G17R_PENDING_SUBMIT *Pending;} AGXW_G17R_VM;
struct agxw_vm_g17_fence {int state;};
typedef struct {PAGXW_ADAPTER Adapter;AGXW_G17R_VM Vm[4];struct {bool faulted;}*Boot;int Fences,Stall;LONG Lost,JournalDirty;} AGXW_G17R_STATE;
static int model_submit,model_service;static uint64_t model_tag;static bool model_retired,objects_intact=true;
static struct agxw_vm_g17_fence model_fence;
static int agxw_vm_g17_fence_drop(void*f,int s){return 0;}
static void AgxwG17rSchedulePersist(AGXW_G17R_STATE*s,struct agxw_g17_job*j,LONG r){}
static void AgxwG17rRecord(AGXW_G17R_STATE*s,int a,int b,int c,ULONG d,uint64_t e){}
static bool AgxwG17rObjectsIntactLocked(AGXW_G17R_STATE*s,AGXW_G17R_VM*v,ULONG slot,int ddi,int flags){return objects_intact;}
static int agxw_g17_job_prepare_graphics(struct agxw_g17_job*j,const void*p,uint32_t n){return 0;}
static unsigned AgxwG17rCollectObjects(PAGXW_ADAPTER a,struct agxw_g17_job*j,void*o,unsigned n){return 1;}
static int agxw_g17_job_submit_compute(struct agxw_g17_job*j,const void*p,uint32_t n,UINT f){return model_submit;}
static int agxw_g17_job_submit(struct agxw_g17_job*j,const void*p,uint32_t n,UINT f,void*x){return model_submit;}
static void AgxwG17rNoteTib(AGXW_G17R_STATE*s,AGXW_G17R_VM*v,ULONG slot){}
static void AgxwG17rNoteRefusal(AGXW_G17R_STATE*s,AGXW_G17R_VM*v,ULONG slot,int a,int b,const void*h,const void*p,uint32_t n,UINT f,ULONG c){}
static int agxw_g17_job_service(struct agxw_g17_job*j,uint64_t*t){*t=model_tag;return model_service;}
static bool agxw_g17_job_retirement_proven(struct agxw_g17_job*j){return model_retired;}
static void agxw_g17_stall_serviced(void*s,ULONG v,UINT f,int r){}
static struct agxw_vm_g17_fence *agxw_vm_g17_fence_find(void*f,UINT n,ULONG s){return &model_fence;}
