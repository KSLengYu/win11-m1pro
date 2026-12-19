/* SPDX-License-Identifier: MIT */
/* Actual miniport bodies are included before this lifecycle replay. */
static AGXW_ALLOCATION allocation;
static struct { uint32_t handle, process; AGXW_OPEN_ALLOCATION *open; } table[4];
static uint32_t calling_process=1;
static bool no_token, null_with_token;
static void *acquire(const DXGKARGCB_GETHANDLEDATA *q, DXGKARG_RELEASE_HANDLE *token) {
    assert(lock_depth==0 && q->Type==DXGK_HANDLE_ALLOCATION);
    *token=NULL;
    for (unsigned i=0;i<4;i++) if(table[i].handle==q->hObject && table[i].process==calling_process) {
        if(q->Flags.DeviceSpecific && !table[i].open) return NULL;
        if(!no_token) { *token=&table[i]; refs++; acquired++; }
        return null_with_token ? NULL : q->Flags.DeviceSpecific ? (void*)table[i].open : &allocation;
    }
    return NULL;
}
static void release(DXGKARGCB_RELEASEHANDLEDATA q) {
    assert(lock_depth==0 && q.Type==DXGK_HANDLE_ALLOCATION && q.ReleaseHandle && refs>0);
    refs--; released++;
}
static unsigned checks;
static void check(bool ok,const char *what) {
    checks++; printf("%s %s\n",ok?"PASS":"FAIL",what); if(!ok) exit(1);
    assert(refs==0 && lock_depth==0 && acquired==released);
}
static NTSTATUS open_on(AGXW_DEVICE *d,unsigned slot,bool create) {
    DXGK_OPENALLOCATIONINFO info={.hAllocation=table[slot].handle};
    DXGKARG_OPENALLOCATION arg={.NumAllocations=1,.pOpenAllocation=&info};
    arg.Flags.Create=create;
    NTSTATUS st=AgxwOpenAllocationImpl(d,&arg);
    if(NT_SUCCESS(st))table[slot].open=info.hDeviceSpecificAllocation;
    return st;
}
static void close_on(AGXW_DEVICE *d,unsigned slot) {
    HANDLE h=table[slot].open;
    DXGKARG_CLOSEALLOCATION arg={.NumAllocations=1,.pOpenHandleList=&h};
    NTSTATUS st=AgxwCloseAllocationSingle(d,&arg);
    table[slot].open=NULL;
    check(st==0,"close published device-specific allocation");
}
struct request { struct agxw_escape_header hdr; struct agxw_allocation_info info; };
static struct request make_request(uint32_t h) {
    return (struct request){.hdr={.magic=AGXW_ESCAPE_MAGIC,.version=AGXW_ESCAPE_VERSION,
       .op=AGXW_ESC_QUERY_ALLOCATION,.payload_size=sizeof(struct agxw_allocation_info)},
       .info={.version=AGXW_ALLOCATION_INFO_VERSION,.struct_size=sizeof(struct agxw_allocation_info),.allocation=h}};
}
static NTSTATUS query(AGXW_ADAPTER *a,AGXW_DEVICE *d,struct request *q) {
    DXGKARG_ESCAPE e={.hDevice=d,.pPrivateDriverData=q,.PrivateDriverDataSize=sizeof(*q)};
    return AgxwEscape(a,&e);
}
int main(void) {
    AGXW_ADAPTER a={.DxgkInterface={acquire,release},.DxgkInterfaceSize=sizeof(DXGKRNL_INTERFACE),.ready=true};
    AGXW_ADAPTER other=a;
    AGXW_DEVICE d={.Magic=AGXW_DEVICE_MAGIC,.Adapter=&a,.KmdProcess=(void*)1};
    AGXW_DEVICE second={.Magic=AGXW_DEVICE_MAGIC,.Adapter=&a,.KmdProcess=(void*)2};
    struct agxw_alloc_private blob={.version=AGXW_ALLOC_PRIVATE_VERSION,.struct_size=sizeof(blob),
        .size=65537,.flags=AGXW_ALLOC_SHAREABLE|AGXW_ALLOC_WRITEBACK};
    allocation.Magic=AGXW_ALLOCATION_MAGIC; allocation.Adapter=&a;
    check(agxw_create_allocation_plan(NULL,0,1,1,&blob,sizeof(blob),&allocation.Plan)==0,"production create planner establishes geometry");
    struct agxw_allocation_plan g17=allocation.Plan;
    check(agxw_allocation_plan_restrict_aperture(&g17)==AGXW_MEMORY_OK &&
          g17.require_direct_aperture && g17.sparse_shadow && !g17.native_local,
          "G17 .24 shared non-primary requires direct aperture mapping");
    table[0].handle=0x1234; table[0].process=1;
    table[1].handle=0x5678; table[1].process=1;
    table[2].handle=0x9abc; table[2].process=2;
    check(open_on(&d,0,true)==0,"creator opens allocation through production DDI");
    struct request q=make_request(table[0].handle);
    check(query(&a,&d,&q)==0 && q.hdr.status==0 && q.info.flags==blob.flags &&
          q.info.requested_size==65537 && q.info.allocation_size==131072 && q.info.allocation==0x1234,
          "query returns trusted immutable plan and echoed local handle");
    check(open_on(&second,1,false)==0,"shared allocation opens on second device");
    q=make_request(table[1].handle);
    check(query(&a,&second,&q)==0 && q.info.allocation_size==131072,"second device queries its own shared open");
    q=make_request(table[0].handle);
    check(query(&a,&second,&q)<0 && q.info.allocation_size==0,"foreign-device local handle rejected");
    calling_process=2; q=make_request(table[0].handle);
    check(query(&a,&second,&q)<0,"foreign-process handle rejected by callback");
    check(open_on(&second,2,false)==0,"cross-process share has its own resolved open");
    q=make_request(table[2].handle);
    check(query(&a,&second,&q)==0 && q.info.requested_size==65537,"cross-process opened share queries trusted geometry");
    close_on(&second,2); calling_process=1;
    for(unsigned fault=0;fault<23;fault++) {
        q=make_request(table[0].handle);
        DXGKARG_ESCAPE e={.hDevice=&d,.pPrivateDriverData=&q,.PrivateDriverDataSize=sizeof(q)};
        AGXW_OPEN_ALLOCATION saved=*table[0].open; AGXW_ALLOCATION saved_alloc=allocation;
        AGXW_DEVICE saved_device=d; size_t iface_size=a.DxgkInterfaceSize;
        switch(fault) {
        case 0:q.hdr.op=3;break;
        case 1:q.hdr.magic=0;break;
        case 2:q.hdr.version++;break;
        case 3:q.hdr.reserved=1;break;
        case 4:e.PrivateDriverDataSize--;break;
        case 5:q.hdr.payload_size--;break;
        case 6:q.info.version++;break;
        case 7:q.info.struct_size--;break;
        case 8:q.info.allocation=0;break;
        case 9:q.info.flags=1; q.info.requested_size=42;q.info.allocation_size=999;break;
        case 10:e.hDevice=NULL;break;
        case 11:d.Adapter=&other;break;
        case 12:irql=2;break;
        case 13:e.Flags.Value=1;break;
        case 14:e.hContext=(void*)1;break;
        case 15:d.Magic=0;break;
        case 16:a.DxgkInterfaceSize=0;break;
        case 17:a.DxgkInterface.DxgkCbAcquireHandleData=NULL;break;
        case 18:a.DxgkInterface.DxgkCbReleaseHandleData=NULL;break;
        case 19:a.ready=false;break;
        case 20:q.info.allocation=UINT32_MAX;break;
        case 21:no_token=true;break;
        case 22:null_with_token=true;break;
        }
        char label[96]; snprintf(label,sizeof(label),"request/callback fault %u rejected without reference leak",fault);
        check(AgxwEscape(&a,&e)<0,label);
        *table[0].open=saved;allocation=saved_alloc;d=saved_device;irql=0;
        a.DxgkInterfaceSize=iface_size;a.DxgkInterface=(DXGKRNL_INTERFACE){acquire,release};a.ready=true;
        no_token=false;null_with_token=false;
    }
    for(unsigned fault=0;fault<12;fault++) {
        AGXW_OPEN_ALLOCATION saved=*table[0].open; AGXW_ALLOCATION saved_alloc=allocation;
        ULONG saved_count=d.OpenAllocationCount;
        switch(fault) {
        case 0:table[0].open->Magic=0;break;
        case 1:table[0].open->Adapter=&other;break;
        case 2:table[0].open->RuntimeAllocation++;break;
        case 3:table[0].open->Allocation=NULL;break;
        case 4:allocation.Magic=0;break;
        case 5:allocation.OpenCount=0;break;
        case 6:d.OpenAllocationCount=0;break;
        case 7:allocation.DestroyPending=1;break;
        case 8:allocation.Plan.requested_size=0;break;
        case 9:allocation.Plan.allocation_size=65536;break;
        case 10:allocation.Plan.allocation_size++;break;
        case 11:allocation.Plan.flags|=0x80000000u;break;
        }
        q=make_request(table[0].handle);char label[96];
        snprintf(label,sizeof(label),"open/lifetime/geometry fault %u rejected with zero output",fault);
        check(query(&a,&d,&q)<0 && q.info.flags==0 && q.info.requested_size==0 && q.info.allocation_size==0,label);
        *table[0].open=saved;allocation=saved_alloc;d.OpenAllocationCount=saved_count;
    }
    allocation.Plan.vm_private=1;
    check(open_on(&second,2,false)<0,"VM-private cross-device open remains rejected");
    allocation.Plan.vm_private=0;
    close_on(&second,1);close_on(&d,0);
    q=make_request(table[0].handle);
    check(query(&a,&d,&q)<0,"closed handle no longer resolves a device-specific open");
    check(allocation.OpenCount==0 && d.OpenAllocationCount==0 && second.OpenAllocationCount==0,"lifecycle ends without open counts or callback references");
    /* The actual G17-supported shape, distinct from the mature shared path. */
    blob.flags=AGXW_ALLOC_VM_PRIVATE|AGXW_ALLOC_WRITEBACK;
    check(agxw_create_allocation_plan(NULL,0,0,1,&blob,sizeof(blob),&allocation.Plan)==0 &&
          agxw_allocation_plan_restrict_aperture(&allocation.Plan)==0,
          "production G17 aperture planner accepts ordinary private BO");
    a.g17=true;
    check(open_on(&d,0,true)==0,"G17 private allocation creator open");
    q=make_request(table[0].handle);
    check(query(&a,&d,&q)==0 && q.info.flags==blob.flags && q.info.requested_size==65537 &&
          q.info.allocation_size==131072,"G17 private query returns exact flags and rounded geometry");
    close_on(&d,0);
    q=make_request(table[0].handle);
    check(query(&a,&d,&q)<0,"G17 private closed handle refused");
    printf("RESULT checks=%u acquires=%d releases=%d\n",checks,acquired,released);
    return 0;
}
