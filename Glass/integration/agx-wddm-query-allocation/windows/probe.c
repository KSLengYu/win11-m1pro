/* SPDX-License-Identifier: MIT */
#include "probe.h"
#include <string.h>
#include <inttypes.h>
static int identity_valid(const struct agxw_adapter_identity *i) {
    return i->magic==AGXW_ADAPTER_IDENTITY_MAGIC &&
        i->version==AGXW_ADAPTER_IDENTITY_VERSION && i->struct_size==sizeof(*i) &&
        i->chip_id==0x8142 && i->gpu_generation==17 && i->gpu_variant==0x47 &&
        i->contract_version==AGXW_CONTRACT_VERSION && i->params_blob_size==616;
}
static void progress(const struct qp_api *k,const char *s) { if(k->progress)k->progress(s); }
static int query_case(const struct qp_api *k,struct qp_result *r,const char *name,
                     kmt_handle device,kmt_handle allocation,int expected) {
    struct { struct agxw_escape_header h;struct agxw_allocation_info i; } b={0};
    struct kmt_escape e={0};
    struct qp_case *c=&r->cases[r->case_count++];
    c->name=name;c->expected_success=expected;c->device=device;
    b.h.magic=AGXW_ESCAPE_MAGIC;b.h.version=AGXW_ESCAPE_VERSION;
    b.h.op=AGXW_ESC_QUERY_ALLOCATION;b.h.payload_size=sizeof(b.i);
    b.i.version=AGXW_ALLOCATION_INFO_VERSION;b.i.struct_size=sizeof(b.i);b.i.allocation=allocation;
    e.hAdapter=r->adapter;e.hDevice=device;e.Type=KMT_ESCAPE_DRIVERPRIVATE;
    e.pPrivateDriverData=&b;e.PrivateDriverDataSize=sizeof(b);
    progress(k,name);c->call.attempted=1;c->call.status=k->Escape(&e);
    c->header=b.h;c->info=b.i;
    int envelope=b.h.magic==AGXW_ESCAPE_MAGIC && b.h.version==AGXW_ESCAPE_VERSION &&
        b.h.op==AGXW_ESC_QUERY_ALLOCATION && b.h.payload_size==sizeof(b.i) && b.h.reserved==0 &&
        b.i.version==AGXW_ALLOCATION_INFO_VERSION && b.i.struct_size==sizeof(b.i) && b.i.allocation==allocation;
    c->passed=envelope && (expected ? c->call.status==0 && b.h.status==0 &&
        b.i.flags==QP_FLAGS && b.i.requested_size==QP_BYTES && b.i.allocation_size==QP_ALLOCATED :
        (c->call.status==QP_INVALID_PARAMETER || c->call.status==QP_INVALID_HANDLE) &&
        (b.h.status==0 || b.h.status==-22) && b.i.flags==0 && b.i.requested_size==0 && b.i.allocation_size==0);
    if(!c->passed)r->failure=name;
    return c->passed;
}
int qp_run(const struct qp_api *k,struct kmt_luid luid,struct qp_result *r) {
    int own_adapter=0,own_a=0,own_b=0,own_alloc=0;
    struct kmt_openadapterfromluid open={0};struct kmt_queryadapterinfo qi={0};
    struct kmt_createdevice cd={0};struct kmt_allocationinfo2 ai={0};
    struct kmt_createallocation ca={0};
    struct agxw_alloc_private ap={.version=AGXW_ALLOC_PRIVATE_VERSION,.struct_size=sizeof(ap),
        .size=QP_BYTES,.flags=QP_FLAGS,.align_log2=AGXW_PAGE_BITS};
    memset(r,0,sizeof(*r));r->luid=luid;r->failure="setup";
    open.AdapterLuid=luid;progress(k,"open_adapter");r->open_adapter.attempted=1;
    r->open_adapter.status=k->OpenAdapterFromLuid(&open);r->adapter=open.hAdapter;
    if(r->open_adapter.status!=0 || !r->adapter) { r->ownership_uncertain=r->adapter!=0;goto cleanup; }
    own_adapter=1;
    qi.hAdapter=r->adapter;qi.Type=KMT_QAITYPE_UMDRIVERPRIVATE;
    qi.pPrivateDriverData=&r->identity;qi.PrivateDriverDataSize=sizeof(r->identity);
    progress(k,"query_identity");r->query_identity.attempted=1;
    r->query_identity.status=k->QueryAdapterInfo(&qi);
    r->identity_ok=r->query_identity.status==0 && identity_valid(&r->identity);
    if(!r->identity_ok){r->failure="identity";goto cleanup;}
    cd.u.hAdapter=r->adapter;progress(k,"create_device_a");r->create_a.attempted=1;
    r->create_a.status=k->CreateDevice(&cd);r->device_a=cd.hDevice;
    if(r->create_a.status!=0 || !r->device_a){r->ownership_uncertain=r->device_a!=0;goto cleanup;}own_a=1;
    memset(&cd,0,sizeof(cd));cd.u.hAdapter=r->adapter;
    progress(k,"create_device_b");r->create_b.attempted=1;r->create_b.status=k->CreateDevice(&cd);r->device_b=cd.hDevice;
    if(r->create_b.status!=0 || !r->device_b){r->ownership_uncertain=r->device_b!=0;goto cleanup;}own_b=1;
    if(r->device_a==r->device_b){r->ownership_uncertain=1;r->failure="duplicate_device";own_b=0;goto cleanup;}
    ai.pPrivateDriverData=&ap;ai.PrivateDriverDataSize=sizeof(ap);
    ca.hDevice=r->device_a;ca.NumAllocations=1;ca.u1.pAllocationInfo2=&ai;
    progress(k,"create_allocation");r->create_allocation.attempted=1;
    r->create_allocation.status=k->CreateAllocation2(&ca);r->allocation=ai.hAllocation;
    if(r->create_allocation.status!=0 || !r->allocation){r->ownership_uncertain=r->allocation!=0;goto cleanup;}own_alloc=1;
    if(r->allocation==UINT32_MAX){r->failure="reserved_test_handle_collision";goto cleanup;}
    if(!query_case(k,r,"owned",r->device_a,r->allocation,1) ||
       !query_case(k,r,"invalid_zero",r->device_a,0,0) ||
       !query_case(k,r,"invalid_allones",r->device_a,UINT32_MAX,0) ||
       !query_case(k,r,"foreign_device",r->device_b,r->allocation,0) ||
       !query_case(k,r,"owned_after_refusals",r->device_a,r->allocation,1))goto cleanup;
    {
        struct kmt_destroyallocation2 d={.hDevice=r->device_a,.phAllocationList=&r->allocation,.AllocationCount=1};
        progress(k,"destroy_allocation_before_stale");r->destroy_allocation.attempted=1;
        r->destroy_allocation.status=k->DestroyAllocation2(&d);
        if(r->destroy_allocation.status!=0){r->failure="destroy_allocation";goto cleanup;}
        own_alloc=0;
    }
    if(!query_case(k,r,"stale",r->device_a,r->allocation,0))goto cleanup;
    r->passed=1;r->failure="none";
cleanup:
    if(own_alloc && !r->destroy_allocation.attempted){
        struct kmt_destroyallocation2 d={.hDevice=r->device_a,.phAllocationList=&r->allocation,.AllocationCount=1};
        progress(k,"cleanup_allocation");r->destroy_allocation.attempted=1;r->destroy_allocation.status=k->DestroyAllocation2(&d);
    }
    if(own_b){struct kmt_destroydevice d={r->device_b};progress(k,"cleanup_device_b");r->destroy_b.attempted=1;r->destroy_b.status=k->DestroyDevice(&d);}
    if(own_a){struct kmt_destroydevice d={r->device_a};progress(k,"cleanup_device_a");r->destroy_a.attempted=1;r->destroy_a.status=k->DestroyDevice(&d);}
    if(own_adapter){struct kmt_closeadapter d={r->adapter};progress(k,"cleanup_adapter");r->close_adapter.attempted=1;r->close_adapter.status=k->CloseAdapter(&d);}
    r->cleanup_complete=!r->ownership_uncertain &&
        (!r->destroy_allocation.attempted || r->destroy_allocation.status==0) &&
        (!r->destroy_b.attempted || r->destroy_b.status==0) &&
        (!r->destroy_a.attempted || r->destroy_a.status==0) &&
        (!r->close_adapter.attempted || r->close_adapter.status==0);
    if(!r->cleanup_complete){r->passed=0;r->failure="cleanup_or_ownership";}
    return r->passed ? 0:1;
}
static void call_json(FILE *f,const char *name,const struct qp_call *c,int comma) {
    fprintf(f,"%s\"%s\":{\"attempted\":%s,\"status\":%" PRId32 "}",comma?",":"",name,c->attempted?"true":"false",c->status);
}
void qp_json(FILE *f,const struct qp_result *r,const char *run_id) {
    fprintf(f,"{\"schema\":1,\"mode\":\"execute\",\"run_id\":\"%s\",\"completed\":true,\"pass\":%s,\"failure\":\"%s\",\"cleanup_complete\":%s,\"ownership_uncertain\":%s,\"luid\":\"%08" PRIx32 ":%08" PRIx32 "\",",run_id,r->passed?"true":"false",r->failure,r->cleanup_complete?"true":"false",r->ownership_uncertain?"true":"false",(uint32_t)r->luid.HighPart,r->luid.LowPart);
    const struct agxw_adapter_identity *i=&r->identity;
    fprintf(f,"\"identity_ok\":%s,\"identity\":{\"magic\":%u,\"version\":%u,\"struct_size\":%u,\"chip_id\":%u,\"gpu_generation\":%u,\"gpu_variant\":%u,\"contract_version\":%u,\"params_blob_size\":%u},",r->identity_ok?"true":"false",i->magic,i->version,i->struct_size,i->chip_id,i->gpu_generation,i->gpu_variant,i->contract_version,i->params_blob_size);
    fprintf(f,"\"handles\":{\"adapter\":%u,\"device_a\":%u,\"device_b\":%u,\"allocation\":%u},\"calls\":{",r->adapter,r->device_a,r->device_b,r->allocation);
    call_json(f,"open_adapter",&r->open_adapter,0);call_json(f,"query_identity",&r->query_identity,1);
    call_json(f,"create_a",&r->create_a,1);call_json(f,"create_b",&r->create_b,1);call_json(f,"create_allocation",&r->create_allocation,1);
    call_json(f,"destroy_allocation",&r->destroy_allocation,1);call_json(f,"destroy_b",&r->destroy_b,1);call_json(f,"destroy_a",&r->destroy_a,1);call_json(f,"close_adapter",&r->close_adapter,1);
    fprintf(f,"},\"cases\":[");
    for(unsigned j=0;j<r->case_count;j++){
        const struct qp_case *c=&r->cases[j];
        fprintf(f,"%s{\"name\":\"%s\",\"device\":%u,\"expected_success\":%s,\"pass\":%s,\"ntstatus\":%" PRId32 ",\"escape_status\":%" PRId32 ",\"header\":{\"magic\":%u,\"version\":%u,\"op\":%u,\"payload_size\":%u,\"reserved\":%u},\"info\":{\"version\":%u,\"struct_size\":%u,\"allocation\":%u,\"flags\":%u,\"requested_size\":%" PRIu64 ",\"allocation_size\":%" PRIu64 "}}",j?",":"",c->name,c->device,c->expected_success?"true":"false",c->passed?"true":"false",c->call.status,c->header.status,c->header.magic,c->header.version,c->header.op,c->header.payload_size,c->header.reserved,c->info.version,c->info.struct_size,c->info.allocation,c->info.flags,c->info.requested_size,c->info.allocation_size);
    }
    fprintf(f,"]}\n");fflush(f);
}
