/* SPDX-License-Identifier: MIT */
/* Included after the actual KMD bodies and the inherited lifecycle fixture. */
static AGXW_ADAPTER *runtime_adapter;
static AGXW_DEVICE *runtime_device;
static unsigned callback_calls, raw_calls;
static const uintptr_t RT_ADAPTER = 0x10001000, RT_DEVICE = 0x20002000;
static agx_kmt_status runtime_escape(agxw_ddi_handle adapter,
                                    const struct agxw_ddi_escape *e) {
    assert((uintptr_t)adapter == RT_ADAPTER);
    assert((uintptr_t)e->hDevice == RT_DEVICE && e->hContext == NULL && e->Flags == 0);
    callback_calls++;
    DXGKARG_ESCAPE k = {.hDevice=runtime_device,.pPrivateDriverData=e->pPrivateDriverData,
                        .PrivateDriverDataSize=e->PrivateDriverDataSize};
    return AgxwEscape(runtime_adapter,&k);
}
static agx_kmt_status raw_escape(const struct agx_kmt_escape *e) {
    assert(e->hAdapter == 0xa1 && e->hDevice == 0 && e->hContext == 0);
    raw_calls++; return 0;
}
static struct agxw_bridge_registry registry;
static NTSTATUS query(AGXW_ADAPTER *a,AGXW_DEVICE *d,struct request *q) {
    runtime_adapter=a;runtime_device=d;
    int slot=agxw_bridge_provider_alloc(&registry,(void*)0x30003000,(void*)RT_DEVICE);
    assert(slot>=0);
    struct agxw_bridge_provider_core *p=agxw_bridge_provider_get(&registry,slot);
    p->hRTAdapter=(void*)RT_ADAPTER;
    struct agx_kmt_escape e={.hAdapter=0xa1,.hDevice=agxw_bridge_sentinel_for_slot(slot),
        .pPrivateDriverData=q,.PrivateDriverDataSize=sizeof(*q)};
    NTSTATUS status=agxw_bridge_escape_dispatch(p,0xa1,raw_escape,runtime_escape,&e);
    agxw_bridge_provider_free(&registry,slot);
    return status;
}
static void bridge_negatives(AGXW_ADAPTER *a,AGXW_DEVICE *d) {
    runtime_adapter=a;runtime_device=d;
    int slot=agxw_bridge_provider_alloc(&registry,(void*)0x30003000,(void*)RT_DEVICE);
    struct agxw_bridge_provider_core *p=agxw_bridge_provider_get(&registry,slot);
    p->hRTAdapter=(void*)RT_ADAPTER;
    for(unsigned fault=0;fault<13;fault++) {
        struct request q=make_request(table[0].handle);
        struct agx_kmt_escape e={.hAdapter=0xa1,.hDevice=agxw_bridge_sentinel_for_slot(slot),
            .pPrivateDriverData=&q,.PrivateDriverDataSize=sizeof(q)};
        unsigned before=callback_calls, raw_before=raw_calls;
        pfn_agxw_escape cb=runtime_escape;
        switch(fault) {
        case 0:e.hAdapter=0xb2;break;
        case 1:e.hDevice=agxw_bridge_sentinel_for_slot(slot+1);break;
        case 2:e.hDevice=0x1234;break;
        case 3:e.hContext=0xc0001234;break;
        case 4:e.Flags=1;break;
        case 5:e.Type=1;break;
        case 6:q.hdr.magic=0;break;
        case 7:q.hdr.op=3;break;
        case 8:e.PrivateDriverDataSize--;break;
        case 9:e.PrivateDriverDataSize++;break;
        case 10:cb=NULL;break;
        case 11:p->hRTAdapter=NULL;break;
        case 12:e.hDevice=0;e.hContext=0xc0001234;break;
        }
        check(agxw_bridge_escape_dispatch(p,0xa1,raw_escape,cb,&e)<0 &&
              callback_calls==before && raw_calls==raw_before,
              "bridge refuses malformed/foreign device scope before transport");
        p->hRTAdapter=(void*)RT_ADAPTER;
    }
    struct agx_kmt_escape raw={.hAdapter=0xa1};
    check(agxw_bridge_escape_dispatch(p,0xa1,raw_escape,runtime_escape,&raw)==0 && raw_calls==1,
          "adapter-only escape preserves original raw adapter path");
    struct request q=make_request(table[0].handle);
    check(query(a,d,&q)==0,"production bridge routes query into real miniport allocation lifecycle");
    struct agx_d3dkmt_allocation_info metadata;
    _Static_assert(sizeof(metadata)==sizeof(q.info),"KMD/Mesa query ABI");
    memcpy(&metadata,&q.info,sizeof(metadata));
    uint64_t size=0;
    check(agx_d3dkmt_borrowed_import_size(65537,&metadata,table[0].handle,&size)==0 && size==81920,
          "real Mesa borrowed-import admission accepts KMD trusted geometry");
    check(agx_d3dkmt_borrowed_import_size(131073,&metadata,table[0].handle,&size)!=0,
          "real Mesa borrowed-import admission rejects oversized claim");
    check(agx_d3dkmt_borrowed_import_size(65537,&metadata,table[1].handle,&size)!=0,
          "real Mesa borrowed-import admission rejects wrong echoed handle");
    agxw_bridge_provider_free(&registry,slot);
    for(unsigned i=0;i<AGXW_BRIDGE_MAX_DEVICES;i++)
        check(agxw_bridge_provider_alloc(&registry,(void*)1,(void*)RT_DEVICE)==(int)i,
              "bounded provider owner registry retains independent slot");
    check(agxw_bridge_provider_alloc(&registry,(void*)1,(void*)RT_DEVICE)<0,
          "provider slot exhaustion refuses rather than overwrites owner");
    for(unsigned i=0;i<AGXW_BRIDGE_MAX_DEVICES;i++)agxw_bridge_provider_free(&registry,i);
}
