/* SPDX-License-Identifier: MIT */
/* Complete production DDIs; handle table below is the explicit Dxgkrnl model. */
struct share { HANDLE allocation, resource; };
static struct { UINT runtime; HANDLE allocation, open, process; } handles[8];
static HANDLE current_process;
static ULONG acquired, released, held;
static BOOLEAN fail_acquire;
static PVOID APIENTRY cb_acquire(IN_CONST_PDXGKARGCB_GETHANDLEDATA q,
                                PDXGKARG_RELEASE_HANDLE token)
{
    *token = NULL;
    check(kx_pushlocks_held == 0, "AcquireHandleData outside memory lock");
    if (fail_acquire || q->Type != DXGK_HANDLE_ALLOCATION) return NULL;
    for (UINT i=0;i<8;i++) if (handles[i].runtime==q->hObject &&
        handles[i].process==current_process && handles[i].allocation) {
        if (q->Flags.DeviceSpecific && !handles[i].open) return NULL;
        *token=(DXGKARG_RELEASE_HANDLE)&handles[i]; acquired++; held++;
        return q->Flags.DeviceSpecific ? handles[i].open : handles[i].allocation;
    }
    return NULL;
}
static VOID APIENTRY cb_release(IN_CONST_DXGKARGCB_RELEASEHANDLEDATA q)
{
    check(kx_pushlocks_held==0 && held && q.ReleaseHandle &&
          q.Type==DXGK_HANDLE_ALLOCATION, "release exact handle-data lease outside lock");
    held--; released++;
}
static NTSTATUS make_share(UINT flags, BOOLEAN resource, struct share *out)
{
    struct agxw_alloc_private p={0}; DXGK_ALLOCATIONINFO info={0};
    DXGKARG_CREATEALLOCATION a={0};
    p.version=AGXW_ALLOC_PRIVATE_VERSION; p.struct_size=sizeof(p);
    p.size=0x10000; p.align_log2=16; p.flags=flags;
    info.pPrivateDriverData=&p; info.PrivateDriverDataSize=sizeof(p);
    a.NumAllocations=1; a.pAllocationInfo=&info; a.Flags.Resource=resource;
    NTSTATUS s=AgxwCreateAllocation(adapter,&a); kx_pump();
    out->allocation=info.hAllocation; out->resource=a.hResource;
    return s;
}
static NTSTATUS open_share(struct client *c, struct share *a, UINT slot,
                           BOOLEAN create, BOOLEAN ro)
{
    DXGK_OPENALLOCATIONINFO info={0}; DXGKARG_OPENALLOCATION q={0};
    handles[slot].runtime=0x800u+slot; handles[slot].allocation=a->allocation;
    handles[slot].process=c->process; current_process=c->process;
    info.hAllocation=handles[slot].runtime; q.NumAllocations=1;
    q.pOpenAllocation=&info; q.Flags.Create=create; q.Flags.ReadOnly=ro;
    NTSTATUS s=AgxwOpenAllocation(c->device,&q);
    if (NT_SUCCESS(s)) handles[slot].open=info.hDeviceSpecificAllocation;
    check(!held && acquired==released,"open lease balanced"); return s;
}
static NTSTATUS query_share(struct client *c, UINT slot, struct agxw_allocation_info *out)
{
    struct agxw_allocation_info q={0}; q.version=AGXW_ALLOCATION_INFO_VERSION;
    q.struct_size=sizeof(q); q.allocation=handles[slot].runtime;
    current_process=c->process;
    NTSTATUS s=AgxwQueryAllocationInfo(adapter,c->device,&q,out);
    check(!held && acquired==released,"query lease balanced"); return s;
}
static void close_share(struct client *c, UINT slot)
{
    HANDLE h=handles[slot].open; DXGKARG_CLOSEALLOCATION q={0};
    q.NumAllocations=1; q.pOpenHandleList=&h;
    check(AgxwCloseAllocation(c->device,&q)==STATUS_SUCCESS,"close exact device open");
    handles[slot].open=NULL; handles[slot].allocation=NULL;
}
static NTSTATUS destroy_share(struct share *a)
{
    DXGKARG_DESTROYALLOCATION q={0};q.NumAllocations=1;q.pAllocationList=&a->allocation;
    q.hResource=a->resource;q.Flags.DestroyResource=a->resource!=NULL;
    NTSTATUS s=AgxwDestroyAllocation(adapter,&q);kx_pump();return s;
}
static void update_init(struct upd *u, struct client *c, struct share *a,
                        UINT64 *leaf,uint64_t va)
{
    RtlZeroMemory(u,sizeof(*u));u->process=c->process;u->allocation=a->allocation;
    u->table=leaf;u->va=va;u->count=16;
}
static int binding(struct client *c,uint64_t va,uint64_t pa,HANDLE allocation)
{
    struct agxw_direct_binding_key key={0};uint64_t got=0,gen=0,agen=0;
    enum agxw_direct_cache_class cls;uintptr_t owner=0;
    key.process_cookie=(uintptr_t)c->process;
    key.process_generation=((PAGXW_PROCESS)c->process)->DirectBindingGeneration;
    key.gpu_va=va;
    int s=agxw_direct_binding_registry_lookup_key(adapter->DirectBindingRegistry,&key,
                                               &got,&cls,&gen,&owner,&agen);
    return s==AGXW_DIRECT_BINDING_OK && got==pa && owner==(uintptr_t)allocation;
}
static void run_shared_cases(void)
{
    struct share wc={0},wb={0},bad={0};struct agxw_allocation_info qi;
    struct client a=new_client(),b=new_client();UINT64 *la=new_leaf(),*lb=new_leaf();
    struct upd ua,ub;const uint64_t va=UINT64_C(0x300000000),vb=UINT64_C(0x304000000);
    uint64_t pa=(uint64_t)(ULONG_PTR)kx_alloc_pages(0x20000);LONG leases,live;
    adapter->DxgkInterface.DxgkCbAcquireHandleData=cb_acquire;
    adapter->DxgkInterface.DxgkCbReleaseHandleData=cb_release;

    begin_case("shared_create");
    check(make_share(AGXW_ALLOC_SHAREABLE,TRUE,&wc)==0 && wc.allocation && wc.resource,
          "actual WC shared resource creation");
    check(make_share(AGXW_ALLOC_SHAREABLE|AGXW_ALLOC_WRITEBACK,TRUE,&wb)==0 && wb.resource,
          "actual WB shared resource creation");
    AgxwG17RenderShadowCounters(adapter,&leases,&live);
    check(leases==0 && live==0,"creation uses no absent G14 pool or G17 shadow lease");
    end_case("WC and WB shared resource","direct aperture policy");

    begin_case("creation_guards");
    ULONG count=adapter->AllocationCount;
    check(make_share(AGXW_ALLOC_SHAREABLE,FALSE,&bad)!=0,"sharing without resource refused");
    check(make_share(AGXW_ALLOC_SHAREABLE|AGXW_ALLOC_VM_PRIVATE,TRUE,&bad)!=0,"VM-private export refused");
    check(make_share(AGXW_ALLOC_SHAREABLE|AGXW_ALLOC_PRIMARY,TRUE,&bad)!=0,"primary remains refused");
    check(make_share(AGXW_ALLOC_SHAREABLE|AGXW_ALLOC_DIRECT_SCANOUT,TRUE,&bad)!=0,"scanout remains refused");
    check(adapter->AllocationCount==count,"failed creations publish nothing");
    end_case("private/primary/scanout/resource guard","no allocation publication");

    begin_case("two_process_opens");
    check(open_share(&a,&wc,0,TRUE,FALSE)==0,"creator production open");
    check(open_share(&b,&wc,1,FALSE,TRUE)==0,"second process readonly production open");
    check(handles[0].open!=handles[1].open,"distinct device-scoped objects");
    check(query_share(&a,0,&qi)==0 && qi.allocation_size==0x10000 &&
          qi.flags==AGXW_ALLOC_SHAREABLE,"creator immutable metadata");
    check(query_share(&b,1,&qi)==0 && qi.allocation_size==0x10000,"consumer metadata resolves same backing size");
    end_case("ordinary acquire/open/query","balanced kernel reference callbacks");

    begin_case("wrong_handle_scope");
    check(query_share(&b,0,&qi)!=0 && qi.allocation_size==0,"foreign process handle refused");
    current_process=a.process; fail_acquire=TRUE;
    check(open_share(&a,&wc,2,FALSE,FALSE)!=0 && !handles[2].open,"failed acquisition publishes no open");
    fail_acquire=FALSE;
    check(((PAGXW_DEVICE)a.device)->OpenAllocationCount==1 &&
          ((PAGXW_DEVICE)b.device)->OpenAllocationCount==1,"failed scope leaves counts unchanged");
    end_case("failed and foreign acquire","no partial handle or metadata disclosure");

    begin_case("same_bytes_two_vms");
    for (UINT i=0;i<0x10000/4;i++) ((UINT32*)(ULONG_PTR)pa)[i]=0x81000000u|i;
    update_init(&ua,&a,&wc,la,va);update_init(&ub,&b,&wc,lb,vb);
    ptes_linear(16,pa,0);check(upt(&ua)==0,"producer direct map");
    ptes_linear(16,pa,1);check(upt(&ub)==0,"consumer direct readonly map");
    for (UINT i=0;i<4;i++) {
        check(la[i]==expect_pte(pa+i*0x4000,0) && twin_of(la)[i]==la[i],"producer canonical and hardware PFN");
        check(lb[i]==expect_pte(pa+i*0x4000,1) && twin_of(lb)[i]==lb[i],"consumer canonical and hardware same PFN");
        check(pte_is_readonly(lb[i]),"actual UAT readonly permission");
        check(binding(&a,va+i*0x4000,pa+i*0x4000,wc.allocation) &&
              binding(&b,vb+i*0x4000,pa+i*0x4000,wc.allocation),"both provenance keys name same allocation and actual page");
    }
    AgxwG17RenderShadowCounters(adapter,&leases,&live);check(!leases&&!live,"no private shared shadow");
    end_case("production PTE transaction aliases actual RAM","model contains no GPU writes");

    begin_case("creator_close_consumer_survives");
    close_share(&a,0);
    check(query_share(&b,1,&qi)==0 && qi.allocation_size==0x10000,"consumer valid after creator close");
    check(((PAGXW_DEVICE)a.device)->OpenAllocationCount==0,"creator count drained");
    for (UINT i=0;i<0x10000/4;i++) check(((UINT32*)(ULONG_PTR)pa)[i]==(0x81000000u|i),"same source bytes retained");
    end_case("creator close preserves consumer","NT owner manager is an explicit physical gate");

    begin_case("fragmented_late_leaf_atomic");
    UINT64 saved[4];for(UINT i=0;i<4;i++)saved[i]=lb[i];
    ULONG drops=adapter->PagingDroppedUpdates;ptes_linear(16,pa+0x10000,1);
    ptes[15].PageAddress+=4;check(upt(&ub)==0,"never-fail wrapper returns success on quarantined update");
    check(adapter->PagingDroppedUpdates==drops+1 && adapter->PagingFailureDetail==197,
          "specific shared-direct failure remains visible");
    for(UINT i=0;i<4;i++)check(lb[i]==0 && twin_of(lb)[i]==0 &&
        !binding(&b,vb+i*0x4000,pa+i*0x4000,wc.allocation) &&
        la[i]==expect_pte(pa+i*0x4000,0),"public refusal invalidates whole span; other VM unchanged");
    AgxwG17RenderShadowCounters(adapter,&leases,&live);check(!leases&&!live,"refusal cannot lease shadow");
    uint32_t since=journal_total();
    check(!NT_SUCCESS(submit(b.context)),"quarantined consumer submit refused");
    const struct agxw_g17_ddi_entry *entry=journal_find(AGXW_G17_DDI_SUBMIT,REASON_BINDS_DROPPED,since);
    check(entry && ((entry->detail>>42)&0xffu)==197 && entry->status==1,
          "submit carries exact first shared refusal and drop count");
    since=journal_total();(void)submit(a.context);
    check(!journal_find(AGXW_G17_DDI_SUBMIT,REASON_BINDS_DROPPED,since),
          "other process is not quarantined");
    end_case("late invalid group preflight","no successful prefix; complete public quarantine");

    begin_case("repeat_fragmented_refusal");
    drops=adapter->PagingDroppedUpdates;
    for(UINT i=0;i<8;i++)check(upt(&ub)==0,"bounded repeated paging callback");
    check(adapter->PagingDroppedUpdates==drops+8,"each refused update counted");
    AgxwG17RenderShadowCounters(adapter,&leases,&live);check(!leases&&!live,"repeat refusal leaks no fallback lease");
    end_case("repeat fragment refusal","persistent failure, no hidden fallback");

    begin_case("mixed_permissions_atomic");
    ptes_linear(16,pa,1);ptes[15].ReadOnly=0;drops=adapter->PagingDroppedUpdates;
    check(upt(&ub)==0 && adapter->PagingDroppedUpdates==drops+1,"mixed group refused");
    for(UINT i=0;i<4;i++)check(lb[i]==0 && twin_of(lb)[i]==0,"rejected readonly leaves invalidated, never widened");
    ptes_linear(16,pa,1);ub.protection=AGXW_VAPROT_WRITE_ONLY;
    drops=adapter->PagingDroppedUpdates;
    check(upt(&ub)==0 && adapter->PagingDroppedUpdates==drops+1,"write-only readonly conflict refused");ub.protection=0;
    end_case("real VidMm permission flow","no synthetic open-flag permission bypass");

    begin_case("unmap_evict_rebind");
    ptes_clear();check(upt(&ub)==0,"consumer unmap");
    for(UINT i=0;i<4;i++)check(lb[i]==0 && twin_of(lb)[i]==0,"canonical and hardware unmapped");
    ptes_linear(16,pa+0x10000,1);check(upt(&ub)==0,"representable rebind");
    for(UINT i=0;i<4;i++)check(binding(&b,vb+i*0x4000,pa+0x10000+i*0x4000,wc.allocation),"registry replaced with current physical mapping");
    end_case("unmap and representable migration","old PFN removed");

    begin_case("creator_device_destroy_consumer_survives");
    ptes_clear();check(upt(&ua)==0,"creator unmap before process teardown");
    check(AgxwDestroyContext(a.context)==0,"creator real context destruction");
    check(AgxwDestroyDevice(a.device)==0,"creator real device destruction");
    check(AgxwDestroyProcess(adapter,a.process)==0,"creator real process destruction");
    check(query_share(&b,1,&qi)==0 && qi.allocation_size==0x10000,
          "consumer open survives actual creator process teardown");
    end_case("creator context device process teardown","consumer allocation identity retained");

    begin_case("pending_destroy_last_close");
    ptes_clear();check(upt(&ub)==0,"consumer unmap before last allocation destroy");
    count=adapter->AllocationCount;LONG pending=adapter->DestroyAllocationPendingCount;
    check(destroy_share(&wc)==0 && adapter->AllocationCount==count &&
          adapter->DestroyAllocationPendingCount==pending+1,"real destroy defers while consumer open remains");
    close_share(&b,1);AgxwReapPendingDestroyAllocations(adapter);
    check(adapter->AllocationCount==count-1 && adapter->DestroyAllocationPendingCount==pending,"last close permits exact one reap");
    count=adapter->AllocationCount;AgxwReapPendingDestroyAllocations(adapter);
    check(adapter->AllocationCount==count,"repeat reap performs no second release");
    end_case("pending destruction and final close","actual production ownership counters");

    begin_case("writeback_lifecycle");
    check(open_share(&b,&wb,3,TRUE,FALSE)==0,"WB ordinary open");
    update_init(&ub,&b,&wb,lb,vb);ptes_linear(16,pa,0);check(upt(&ub)==0,"WB direct map");
    AgxwG17RenderShadowCounters(adapter,&leases,&live);check(!leases&&!live,"WB no shadow copy");
    ptes_clear();check(upt(&ub)==0,"WB unmap");close_share(&b,3);
    count=adapter->AllocationCount;check(destroy_share(&wb)==0 && adapter->AllocationCount==count-1,"WB final destruction");
    check(!held && acquired==released,"all acquired runtime references released");
    check(AgxwDestroyContext(b.context)==0 && AgxwDestroyDevice(b.device)==0 &&
          AgxwDestroyProcess(adapter,b.process)==0,"consumer context device process fully destroyed");
    end_case("WB class through actual DDI lifecycle","cache coherency requires physical byte oracle");
}
