/* SPDX-License-Identifier: MIT */
#include "actual.h"
static unsigned checks;
#define CHECK(x,n) do{if(!(x)){fprintf(stderr,"FAIL %s line%d\n",n,__LINE__);exit(1);}printf("PASS %s\n",n);checks++;}while(0)
static ADAPTER adapter;
static AGXW_G17R_STATE state;
static struct agxw_g17_job job;
static AGXW_G17R_PENDING_SUBMIT pending[8];
static struct {bool faulted;} boot;
static void reset(void){
 memset(&adapter,0,sizeof(adapter));adapter.G17PrimaryWriteContract=true;
 memset(allocations,0,sizeof(allocations));memset(records,0,sizeof(records));memset(mappings,0,sizeof(mappings));mapping_count=0;
 memset(&state,0,sizeof(state));memset(&job,0,sizeof(job));memset(pending,0,sizeof(pending));memset(&boot,0,sizeof(boot));state.Adapter=&adapter;state.Boot=(void*)&boot;state.Vm[1].Job=&job;state.Vm[1].Pending=pending;
 model_submit=0;model_service=AGXW_G17_JOB_SERVICE_RETIRED;model_retired=true;model_tag=1;pool_fail=false;objects_intact=true;
}
static void allocation(unsigned n,unsigned pages,uint64_t va,unsigned offset){
 AGXW_ALLOCATION*a=&allocations[n];a->valid=a->DirectScanout=true;a->Plan.primary=a->Plan.direct_scanout=a->Plan.shareable=true;a->ShadowPageCount=pages;a->records=&records[offset];
 for(unsigned i=0;i<pages;i++){
  RECORD*r=&a->records[i];uint64_t pa=UINT64_C(0x100000000)+(offset+i)*16384;backing[offset+i]=pa;r->State=2;r->Allocation=a;r->PageIndex=i;r->Lookup.Allocation=a;r->Lookup.PageIndex=i;r->Lookup.PhysicalAddress=pa;r->Lookup.Generation=1;r->Backing.PhysicalPages=&backing[offset+i];r->Backing.CpuAddress=r;r->Backing.Mdl=r;r->Page.bound=1;r->Page.source_count=4;
  for(unsigned j=0;j<4;j++)r->Page.source_pa[j]=pa+j*4096;
  mappings[mapping_count].va=va+i*16384;mappings[mapping_count].pa=pa;mappings[mapping_count++].writable=true;
 }
}
static unsigned declaration(struct agx_primary_write_set *s,void *bytes){memset(bytes,0,4096);((struct agxw_submit_private*)bytes)->struct_size=sizeof(struct agxw_submit_private_v6);return serialize(s,bytes);}
static AGXW_PRIMARY_WRITE_SET *acquire(struct agx_primary_write_set*s){uint8_t bytes[4096];unsigned n=declaration(s,bytes);AGXW_PRIMARY_WRITE_SET*set=NULL;CHECK(AgxwPrimaryWritesAcquireLocked(&adapter,1,(void*)bytes,n,&set)==0,"recorded producer vector admitted");return set;}
static void submit(AGXW_PRIMARY_WRITE_SET*set,UINT fence){BOOLEAN lost;struct ntasi_kmd_uapi_cmd_header h={.cmd_type=NTASI_KMD_UAPI_CMD_COMPUTE};CHECK(AgxwG17rPublish(&state,&state.Vm[1],1,&h,NULL,0,fence,1,set,&lost)==0&&!lost,"actual miniport publication retains vector");}
int main(void){
 const uint64_t va=UINT64_C(0x2000000000);uint8_t bytes[4096];unsigned n;AGXW_PRIMARY_WRITE_SET*a,*b;
 struct hk_device dev={.dev={true}};struct hk_cmd_buffer cmd={.device=&dev};struct hk_cs cs={0};
 reset();allocation(0,1040,va,0);allocation(1,1040,va+0x2000000,1040);allocations[0].DisplayReferenceCount=1;records[0].DisplayReferenceCount=1;
 hk_sync_xfer_begin_dst(&cmd,va+0x2000000,va+0x2000000+1040*16384,false);hk_primary_note_compute(&cmd,&cs);hk_sync_xfer_end(&cmd);
 CHECK(cs.primary_writes.observed&&!cs.primary_writes.incomplete&&cs.primary_writes.count==1,"actual clear/copy recording captures destination");
 a=acquire(&cs.primary_writes);CHECK(allocations[0].SubmissionReferenceCount==0&&allocations[1].SubmissionReferenceCount==1040,"panel-sized back writer excludes scanned front");
 CHECK(!AgxwPrimaryDisplayReadyLocked(&adapter,&allocations[1]),"queued writer blocks DCP acquisition");
 submit(a,1);model_service=AGXW_G17_JOB_SERVICE_PENDING;CHECK(AgxwG17rServiceSlotLocked(&state,1)==0&&allocations[1].SubmissionReferenceCount==1040,"pending completion retains every backing generation");
 model_service=AGXW_G17_JOB_SERVICE_RETIRED;CHECK(AgxwG17rServiceSlotLocked(&state,1)==0&&allocations[1].SubmissionReferenceCount==0&&AgxwPrimaryDisplayReadyLocked(&adapter,&allocations[1]),"genuine tagged all-queue retire permits DCP");
 allocations[1].DisplayReferenceCount=1;for(unsigned i=0;i<1040;i++)allocations[1].records[i].DisplayReferenceCount=1;
 n=declaration(&cs.primary_writes,bytes);a=NULL;CHECK(AgxwPrimaryWritesAcquireLocked(&adapter,1,(void*)bytes,n,&a)==STATUS_DEVICE_BUSY&&!a,"DCP lease refuses new writer until scanout retirement");
 allocations[1].DisplayReferenceCount=0;for(unsigned i=0;i<1040;i++)allocations[1].records[i].DisplayReferenceCount=0;
 a=acquire(&cs.primary_writes);b=acquire(&cs.primary_writes);submit(a,2);pending[0].PrimaryWrites=b;pending[0].Fence=3;pending[0].Header.cmd_type=NTASI_KMD_UAPI_CMD_COMPUTE;state.Vm[1].PendingCount=1;model_tag=2;
 CHECK(AgxwG17rServiceSlotLocked(&state,1)==0&&state.Vm[1].Inflight&&allocations[1].SubmissionReferenceCount==1040&&!AgxwPrimaryDisplayReadyLocked(&adapter,&allocations[1]),"retiring first writer preserves second queued writer");model_tag=3;CHECK(AgxwG17rServiceSlotLocked(&state,1)==0&&allocations[1].SubmissionReferenceCount==0,"second write retires exactly once");
 reset();allocation(0,1,va,0);struct agx_primary_write_set one={0};agx_primary_write_add(&one,va,16384);a=acquire(&one);submit(a,1);model_service=0;CHECK(AgxwG17rServiceSlotLocked(&state,1)<0&&adapter.G17PrimaryWriteQuarantineCount==1&&allocations[0].SubmissionReferenceCount==1&&!AgxwPrimaryDisplayReadyLocked(&adapter,&allocations[0]),"IDLE is not successful primary retirement");
 reset();allocation(0,1,va,0);a=acquire(&one);submit(a,1);model_tag=2;CHECK(AgxwG17rServiceSlotLocked(&state,1)<0&&allocations[0].SubmissionReferenceCount==1,"wrong tag quarantines writer");
 reset();allocation(0,1,va,0);a=acquire(&one);submit(a,1);model_retired=false;CHECK(AgxwG17rServiceSlotLocked(&state,1)<0&&allocations[0].SubmissionReferenceCount==1,"incomplete queue12 or graphics retirement retains writer");
 reset();allocation(0,1,va,0);a=acquire(&one);submit(a,1);records[0].Lookup.Generation++;CHECK(AgxwG17rServiceSlotLocked(&state,1)<0&&allocations[0].GpuWriteCompletedCount==0&&allocations[0].SubmissionReferenceCount==1,"stale backing completion cannot publish or free");
 reset();allocation(0,1,va,0);a=acquire(&one);mappings[0].pa+=16384;CHECK(AgxwPrimaryWritesValidateLocked(&adapter,a,true)==STATUS_RETRY,"queued VA remap refuses before publication");AgxwPrimaryWritesCancelLocked(&adapter,&a);CHECK(!a&&allocations[0].SubmissionReferenceCount==0,"unpublished failure releases only its refs");
 reset();allocation(0,1,va,0);mappings[0].writable=false;n=declaration(&one,bytes);CHECK(AgxwPrimaryWritesAcquireLocked(&adapter,1,(void*)bytes,n,&a)==STATUS_ACCESS_DENIED&&!a,"read-only UAT mapping refused");
 reset();allocation(0,1,va,0);allocations[0].Plan.cached=true;CHECK(AgxwPrimaryWritesAcquireLocked(&adapter,1,(void*)bytes,n,&a)==STATUS_DEVICE_BUSY&&!a,"cached primary alias refused");
 reset();allocation(0,1,va,0);pool_fail=true;CHECK(AgxwPrimaryWritesAcquireLocked(&adapter,1,(void*)bytes,n,&a)==STATUS_INSUFFICIENT_RESOURCES&&!a&&allocations[0].SubmissionReferenceCount==0,"pool failure has no partial ownership");
 reset();adapter.G17PrimaryWriteContract=false;CHECK(AgxwPrimaryWritesAcquireLocked(&adapter,1,(void*)bytes,n,&a)==STATUS_NOT_SUPPORTED&&!a,"closed adapter refuses v6");adapter.G17PrimaryWriteContract=true;((struct agxw_submit_private*)bytes)->version=1;CHECK(AgxwPrimaryWritesAcquireLocked(&adapter,1,(void*)bytes,n,&a)!=0,"negotiated owner refuses old incomplete producer");
 memset(&cs,0,sizeof(cs));hk_primary_note_compute(&cmd,&cs);hk_sync_xfer_begin_dst(&cmd,va,va+16384,false);hk_primary_note_compute(&cmd,&cs);hk_sync_xfer_end(&cmd);CHECK(cs.primary_writes.incomplete,"unknown dispatch stays incomplete after known clear");
 memset(&cs,0,sizeof(cs));hk_sync_xfer_begin_dst(&cmd,va,va+16384,true);hk_primary_note_compute(&cmd,&cs);hk_sync_xfer_end(&cmd);CHECK(cs.primary_writes.incomplete,"BDA or ambiguous transfer refused");
 struct hk_image image={.plane_count=1,.planes={{.addr=va,.layout={16384}}}};struct hk_image_view view={.vk={&image.vk}};cmd.state.gfx.render.color_att_count=1;cmd.state.gfx.render.color_att[0].iview=&view;memset(&cs,0,sizeof(cs));hk_primary_note_render(&cmd,&cs);CHECK(cs.primary_writes.count==1&&!cs.primary_writes.incomplete,"actual render attachment capture declares primary");
 image.planes[0].addr=va+0x2000000;struct hk_cs next={0};hk_primary_note_render(&cmd,&next);CHECK(cs.primary_writes.ranges[0].address==va&&next.primary_writes.ranges[0].address==va+0x2000000,"changing render state preserves per-command old target");
 cmd.state.gfx.shaders_write_memory=true;hk_primary_note_render(&cmd,&next);CHECK(next.primary_writes.incomplete,"descriptor storage write render refused");cmd.state.gfx.shaders_write_memory=false;image.vk.create_flags=VK_IMAGE_CREATE_ALIAS_BIT;memset(&next,0,sizeof(next));hk_primary_note_render(&cmd,&next);CHECK(next.primary_writes.incomplete,"aliased render attachment refused");
 struct agx_primary_write_set huge={0};agx_primary_write_add(&huge,va,(AGXW_MAX_PRIMARY_WRITE_PAGES+1ull)*16384);n=declaration(&huge,bytes);CHECK(agxw_profile_submit_private_validate(agxw_profile_lookup(1),(void*)bytes,n)!=0,"oversized declaration refused before page walk");
 struct agx_primary_write_set merged={0};agx_primary_write_add(&merged,va+16384,16384);agx_primary_write_add(&merged,va,16384);CHECK(merged.count==1&&merged.ranges[0].size==32768,"adjacent destinations canonicalize without omission");merged.incomplete=true;agx_primary_write_merge(&one,&merged);CHECK(one.incomplete,"merged compute stream preserves incomplete provenance");
 reset();for(unsigned i=0;i<6;i++)allocation(i,1040,va+i*0x2000000,i*1040);struct agx_primary_write_set six={0};for(unsigned i=0;i<6;i++)agx_primary_write_add(&six,va+i*0x2000000,1040*16384);a=acquire(&six);CHECK(a->Count==6240,"six native panel surfaces fit bounded ownership ledger");AgxwPrimaryWritesCancelLocked(&adapter,&a);for(unsigned i=0;i<6;i++)CHECK(allocations[i].SubmissionReferenceCount==0,"panel unwind releases exact allocation");
 reset();allocation(0,1,va,0);allocation(1,1,va+16384,1);
 allocations[0].DisplayReferenceCount=records[0].DisplayReferenceCount=1;allocations[0].GpuWriteCompletedCount=17;
 struct agx_primary_write_set back={0};agx_primary_write_add(&back,va+16384,16384);
 memset(bytes,0,sizeof(bytes));struct agxw_submit_private_v6 *v6=(void*)bytes;v6->base.struct_size=sizeof(*v6);v6->read_range_count=1;struct agxw_submit_read_range *read=(void*)(v6+1);read[0]=(struct agxw_submit_read_range){va,16384};n=serialize(&back,bytes);
 CHECK(AgxwPrimaryWritesAcquireLocked(&adapter,1,(void*)bytes,n,&a)==0&&allocations[0].SubmissionReferenceCount==1&&allocations[0].PrimaryWriteReferenceCount==0&&allocations[1].PrimaryWriteReferenceCount==1,"primary read source retained while DCP reads it");
 CHECK(AgxwPrimaryDisplayReadyLocked(&adapter,&allocations[0])&&!AgxwPrimaryDisplayReadyLocked(&adapter,&allocations[1]),"read and write leases have distinct DCP exclusion");submit(a,1);CHECK(AgxwG17rServiceSlotLocked(&state,1)==0&&allocations[0].SubmissionReferenceCount==0&&allocations[0].GpuWriteCompletedCount==17&&allocations[1].GpuWriteCompletedCount==1,"completion releases reads without inventing write history");
 read[0].gpu_va=va+16384;CHECK(AgxwPrimaryWritesAcquireLocked(&adapter,1,(void*)bytes,n,&a)==0&&allocations[1].SubmissionReferenceCount==2&&allocations[1].PrimaryWriteReferenceCount==1,"same backing in both vectors retains both roles");AgxwPrimaryWritesCancelLocked(&adapter,&a);CHECK(allocations[1].SubmissionReferenceCount==0&&allocations[1].PrimaryWriteReferenceCount==0,"dual-role cancellation releases each reference once");
 reset();allocation(0,2,va,0);mapping_count=1;struct agx_primary_write_set two={0};agx_primary_write_add(&two,va,32768);n=declaration(&two,bytes);CHECK(AgxwPrimaryWritesAcquireLocked(&adapter,1,(void*)bytes,n,&a)!=0&&!a&&allocations[0].SubmissionReferenceCount==0&&allocations[0].PrimaryWriteReferenceCount==0,"later unmapped page unwinds earlier partial refs");
 reset();allocation(0,1,va,0);n=declaration(&back,bytes);((struct agxw_submit_private*)bytes)->flags|=0x100;CHECK(AgxwPrimaryWritesAcquireLocked(&adapter,1,(void*)bytes,n,&a)!=0&&!a,"unknown flags refuse before acquisition");n=declaration(&back,bytes);CHECK(AgxwPrimaryWritesAcquireLocked(&adapter,1,(void*)bytes,n-1,&a)!=0&&!a,"truncated vector refuses before acquisition");CHECK(agxw_profile_submit_private_validate(agxw_profile_lookup(0),(void*)bytes,n)!=0,"G14 profile cannot admit J813 v6");
 struct agx_primary_write_set exact={0};agx_primary_write_add(&exact,va,16384);a=acquire(&exact);AgxwPrimaryWritesPublishedLocked(a);AgxwPrimaryWritesCancelLocked(&adapter,&a);CHECK(!a&&adapter.G17PrimaryWriteQuarantineCount==1&&allocations[0].SubmissionReferenceCount==1,"published cancellation quarantines rather than freeing");
 printf("WORKFLOW PASS checks=%u hardware=false\n",checks);return 0;
}
