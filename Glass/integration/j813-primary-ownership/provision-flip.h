/* SPDX-License-Identifier: MIT */
/* Actual blt flip queue; Windows slot/ref/service effects are modeled here.
 * This workflow makes no D590/physical scanout retirement claim. */
typedef struct model_flip_slot {AGXW_DISPLAY_ALLOCATION_VIEW View;PHYSICAL_ADDRESS PrimaryAddress;
 ULONG64 Generation;LONG Ready;} AGXW_DISPLAY_FLIP_SLOT,*PAGXW_DISPLAY_FLIP_SLOT;
typedef struct {unsigned unused;} AGXW_DISPLAY_MPO_STATE,*PAGXW_DISPLAY_MPO_STATE;
static AGXW_DISPLAY_FLIP_SLOT flip_slot;
static bool flip_busy,flip_ref_allowed=true;
static unsigned flip_services;
static PAGXW_DISPLAY_FLIP_SLOT AgxwDisplayReserveFlipSlot(PAGXW_ADAPTER a){if(flip_busy)return NULL;flip_busy=true;a->DisplayFlipSlots=&flip_slot;return &flip_slot;}
/* The modelled adapter is the J813 unified owner exactly when it holds the primary-write contract. */
static BOOLEAN AgxwIsUnifiedOwner(PAGXW_ADAPTER a){return a->G17PrimaryWriteContract;}
static void AgxwDisplayReleaseFlipSlot(PAGXW_DISPLAY_FLIP_SLOT s){assert(s==&flip_slot);flip_busy=false;}
static PAGXW_DISPLAY_MPO_STATE AgxwDisplayMpoStateForSlot(PAGXW_ADAPTER a,PAGXW_DISPLAY_FLIP_SLOT s){(void)a;(void)s;return NULL;}
static bool AgxwCompletionQueueServiceDpc(PAGXW_ADAPTER a){(void)a;flip_services++;return true;}
static BOOLEAN AgxwReferenceDisplayAllocation(PAGXW_ADAPTER a,HANDLE h,PAGXW_DISPLAY_ALLOCATION_VIEW v){
 PAGXW_ALLOCATION p=h;
 if(!flip_ref_allowed||!p||p->DestroyPending||!AgxwPrimaryDisplayReadyLocked(a,p))return false;
 p->DisplayReferenceCount++;v->Allocation=p;return true;
}
#include "flip-actual.h"
static void flip_workflow(ALLOC*a,AGXW_DISPLAY_ALLOCATION_VIEW*temporary){
 assert(locked&&temporary->Allocation==a&&a->DisplayReferenceCount==1);
 CHECK(AgxwPrimaryCpuBeginLocked(&adapter,a)==STATUS_DEVICE_BUSY,"atomic CPU completion retains a read lease before writer admission reopens");
 AgxwMemoryUnlock(&adapter);adapter.DisplayScanoutMode=AGXW_DISPLAY_SCANOUT_DIRECT_V3;
 flip_busy=true;void*pending=(void*)0x123;adapter.DisplayBltFlipPendingAllocation=pending;
 CHECK(AgxwDisplayQueueFlipForBlt(&adapter,a,(PHYSICAL_ADDRESS){0})==STATUS_DEVICE_BUSY&&adapter.DisplayBltFlipPendingAllocation==pending&&a->DisplayReferenceCount==1,"full primary flip queue refuses without unowned pending handle or successful publication");
 flip_busy=false;flip_ref_allowed=false;
 CHECK(AgxwDisplayQueueFlipForBlt(&adapter,a,(PHYSICAL_ADDRESS){0})==STATUS_DEVICE_BUSY&&!flip_busy&&a->DisplayReferenceCount==1,"failed queue reference refuses and releases reserved slot");
 flip_ref_allowed=true;
 CHECK(AgxwDisplayQueueFlipForBlt(&adapter,a,(PHYSICAL_ADDRESS){0})==0&&flip_slot.Ready&&flip_slot.View.Allocation==a&&a->DisplayReferenceCount==2&&flip_services==1,"actual flip queue retains second reference before caller drops temporary lease");
 a->DisplayReferenceCount--;temporary->Allocation=NULL;
 AgxwMemoryLock(&adapter);CHECK(AgxwPrimaryCpuBeginLocked(&adapter,a)==STATUS_DEVICE_BUSY,"queued display reference excludes CPU writer after caller handoff");
 /* Physical DCP is not run here. Only after the external model supplies its
    terminal is the queued reference dropped, as in the separate v3 workflow. */
 a->DisplayReferenceCount--;memset(&flip_slot,0,sizeof(flip_slot));flip_busy=false;
 CHECK(a->DisplayReferenceCount==0,"modeled DCP terminal releases only queue-owned reference");
}
