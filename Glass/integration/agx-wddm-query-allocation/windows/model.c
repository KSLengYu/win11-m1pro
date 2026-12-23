/* SPDX-License-Identifier: MIT */
/* Included after exact production Memory/Escape bodies by build.py. */
#include "probe.h"
static AGXW_ADAPTER adapter;
static AGXW_DEVICE devices[2];
static AGXW_ALLOCATION alloc;
static AGXW_OPEN_ALLOCATION *opened;
static int opened_adapter, live_devices[2], live_alloc, call_number, fault, corrupt;
static int check_call(void){return ++call_number==fault;}
static void *acquire(const DXGKARGCB_GETHANDLEDATA *q,DXGKARG_RELEASE_HANDLE *token){
    *token=NULL;assert(lock_depth==0&&q->Type==DXGK_HANDLE_ALLOCATION);
    if(!live_alloc||q->hObject!=0x300)return NULL;
    if(q->Flags.DeviceSpecific&&!opened)return NULL;
    *token=&alloc;refs++;acquired++;return q->Flags.DeviceSpecific?(void*)opened:&alloc;
}
static void release(DXGKARGCB_RELEASEHANDLEDATA p){assert(p.ReleaseHandle==&alloc&&refs>0&&lock_depth==0);refs--;released++;}
static kmt_status open_adapter(struct kmt_openadapterfromluid *p){if(check_call())return -99;p->hAdapter=0x100;opened_adapter=1;return 0;}
static kmt_status close_adapter(const struct kmt_closeadapter *p){int fail=check_call();assert(p->hAdapter==0x100);opened_adapter=0;return fail?-99:0;}
static kmt_status identity(const struct kmt_queryadapterinfo *p){
    if(check_call())return -99;
    assert(p->hAdapter==0x100&&p->Type==0&&p->PrivateDriverDataSize==sizeof(struct agxw_adapter_identity));
    *(struct agxw_adapter_identity*)p->pPrivateDriverData=(struct agxw_adapter_identity){.magic=AGXW_ADAPTER_IDENTITY_MAGIC,.version=1,.struct_size=48,.chip_id=corrupt==1?0x6020:0x8142,.gpu_generation=17,.gpu_variant=0x47,.contract_version=AGXW_CONTRACT_VERSION,.params_blob_size=616};return 0;
}
static kmt_status create_device(struct kmt_createdevice *p){
    if(check_call())return -99;assert(opened_adapter&&p->u.hAdapter==0x100&&p->Flags==0);
    if(live_devices[0]&&corrupt==7){p->hDevice=0x999;return -99;}
    if(live_devices[0]&&corrupt==8){p->hDevice=0x200;return 0;}
    if(live_devices[0]&&corrupt==12){p->hDevice=0x999;return 0x103;}
    unsigned i=live_devices[0]?1:0;assert(!live_devices[i]);devices[i]=(AGXW_DEVICE){.Magic=AGXW_DEVICE_MAGIC,.Adapter=&adapter};live_devices[i]=1;p->hDevice=0x200+i;return 0;
}
static kmt_status destroy_device(const struct kmt_destroydevice *p){
    int fail=check_call();unsigned i=p->hDevice-0x200;assert(i<2&&live_devices[i]);
    if(i==0&&live_alloc){HANDLE h=opened;DXGKARG_CLOSEALLOCATION c={1,&h};assert(AgxwCloseAllocationSingle(&devices[0],&c)==0);opened=NULL;live_alloc=0;}
    live_devices[i]=0;return fail?-99:0;
}
static kmt_status create_allocation(struct kmt_createallocation *p){
    if(check_call())return -99;
    if(corrupt==9){p->u1.pAllocationInfo2->hAllocation=0x399;return -99;}
    assert(p->hDevice==0x200&&live_devices[0]&&p->NumAllocations==1&&p->Flags==0&&p->hResource==0&&p->PrivateDriverDataSize==0);
    struct kmt_allocationinfo2 *info=p->u1.pAllocationInfo2;
    assert(info->PrivateDriverDataSize==32&&info->Flags==0&&!info->u0.pSystemMem);
    alloc=(AGXW_ALLOCATION){.Magic=AGXW_ALLOCATION_MAGIC,.Adapter=&adapter};
    assert(agxw_create_allocation_plan(NULL,0,0,1,info->pPrivateDriverData,32,&alloc.Plan)==0);
    assert(agxw_allocation_plan_restrict_aperture(&alloc.Plan)==0);
    live_alloc=1;DXGK_OPENALLOCATIONINFO oi={.hAllocation=0x300};
    DXGKARG_OPENALLOCATION oa={.NumAllocations=1,.pOpenAllocation=&oi};oa.Flags.Create=1;
    assert(AgxwOpenAllocationImpl(&devices[0],&oa)==0);opened=oi.hDeviceSpecificAllocation;info->hAllocation=0x300;return 0;
}
static kmt_status destroy_allocation(const struct kmt_destroyallocation2 *p){
    if(check_call())return -99;assert(p->hDevice==0x200&&p->AllocationCount==1&&*p->phAllocationList==0x300&&live_alloc);
    HANDLE h=opened;DXGKARG_CLOSEALLOCATION c={1,&h};assert(AgxwCloseAllocationSingle(&devices[0],&c)==0);opened=NULL;live_alloc=0;return 0;
}
static kmt_status escape(const struct kmt_escape *p){
    if(check_call())return -99;assert(p->hAdapter==0x100&&p->hDevice>=0x200&&p->hDevice<=0x201&&p->Flags==0&&p->Type==0&&p->hContext==0);
    DXGKARG_ESCAPE e={.hDevice=&devices[p->hDevice-0x200],.pPrivateDriverData=p->pPrivateDriverData,.PrivateDriverDataSize=p->PrivateDriverDataSize};
    NTSTATUS st=AgxwEscape(&adapter,&e);
    struct agxw_escape_header *h=e.pPrivateDriverData;struct agxw_allocation_info *i=(void*)(h+1);
    if(corrupt==2&&st==0)i->allocation_size++;
    if(corrupt==3&&p->hDevice==0x201){st=0;h->status=0;}
    if(corrupt==4&&st<0)i->flags=1;
    if(corrupt==5&&st==0)h->status=-1;
    if(corrupt==6&&st==0)i->allocation++;
    if(corrupt==10&&st<0)h->status=-5;
    if(corrupt==11&&st==0)st=0x103;
    return st==STATUS_INVALID_PARAMETER?QP_INVALID_PARAMETER:st==STATUS_INVALID_HANDLE?QP_INVALID_HANDLE:st;
}
int main(int argc,char **argv){
    if(argc!=4)return 2;fault=atoi(argv[1]);corrupt=atoi(argv[2]);
    adapter=(AGXW_ADAPTER){.ready=true,.g17=true,.DxgkInterfaceSize=sizeof(DXGKRNL_INTERFACE),.DxgkInterface={acquire,release}};
    struct qp_api k={open_adapter,close_adapter,identity,create_device,destroy_device,create_allocation,destroy_allocation,escape,NULL};
    struct qp_result r;int rc=qp_run(&k,(struct kmt_luid){0x12345678,0},&r);
    assert(!opened_adapter&&!live_devices[0]&&!live_devices[1]&&!live_alloc&&refs==0&&acquired==released&&lock_depth==0);
    FILE *f=fopen(argv[3],"w");assert(f);qp_json(f,&r,"offline-proof");fclose(f);
    return rc;
}
