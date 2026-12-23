/* SPDX-License-Identifier: MIT */
/* Actual job/mapper/boot cores; firmware completion and VDM output are modeled.
 * Resize fixtures specify geometry/capacity/placements independently. They do
 * not claim shader execution or correct large-surface raster output. */
#define AGXW_G17_TARGET_MODEL 1
#define AGXW_G17_COLD_ENTRY cold_regression_main
#include "../agx-wddm-g17-first-compute/e2e.c"

static uint64_t up(uint64_t x,uint64_t a){return (x+a-1)&~(a-1);}
static uint64_t capacity(uint64_t n){uint64_t v=PAGE;while(v<n)v*=2;return v;}
static uint32_t shape(uint8_t *cmd,uint32_t w,uint32_t h)
{
    uint32_t n=render_cmd(cmd,0);struct agxw_g17_uapi_cmd_render *r=(void *)(cmd+CMD_HEADER);
    r->base.width_px=w;r->base.height_px=h;return n;
}
static uint32_t census(void)
{
    const struct agxw_g17_job_object *list[64];uint32_t n=agxw_g17_job_collect_objects(job,list,64);
    check(n>=35 && n<=51 && agxw_g17_job_collect_objects(job,list,n-1)==0,"complete bounded census, never truncated");
    for(uint32_t i=0;i<n;i++){
        int ok=1;for(uint64_t at=0;at<list[i]->bytes;at+=PAGE){uint64_t pa,pte;
            ok &= agxw_kernel_uat_translate(job->vm,list[i]->va+at,&pa,&pte)==0 &&
                pa==list[i]->memory.physical+at && (pte&X_LEAF_RW)==X_LEAF_RW;}
        for(uint32_t g=0;g<list[i]->guards;g++){uint64_t pa,pte;ok &= agxw_kernel_uat_translate(job->vm,list[i]->va+list[i]->bytes+(uint64_t)g*PAGE,&pa,&pte)==NTASI_AGX_UAT_ERR_UNMAPPED;}
        check(ok,"census object %u every page exact PA/RW and unmapped guards",i);
    }return n;
}
static void prepare(uint8_t *cmd,uint32_t n,uint32_t w,uint32_t h)
{
    /* Independent target_memory layout arithmetic, one layer/32x32 utile. */
    uint64_t mt=up(((w+31u)/32u+3u)/4u,4)*up(((h+31u)/32u+3u)/4u,4);
    uint64_t hm=up(up(5*mt,4)*16,0x1000),need[2]={capacity(up(hm+0x200,PAGE)),capacity(up(8*mt*16,PAGE))};
    const struct agxw_g17_job_object *o[2]={&job->target,&job->tpc};
    uint64_t va[2],bytes[2],cursor=job->compact_next;uint32_t oldn=census(),grow=0;
    for(int i=0;i<2;i++){bytes[i]=o[i]->bytes;va[i]=o[i]->va;if(need[i]>bytes[i]){va[i]=up(cursor,0x8000);bytes[i]=need[i];cursor=va[i]+bytes[i]+2*PAGE;grow++;}}
    uint8_t owner[0x8000],uma[32],queues[0x20000],signals[0xc000];
    memcpy(owner,job->graph.cpu+0x1c000,sizeof(owner));xread(0,X_UMA_TABLE+32,uma,32);
    memcpy(queues,job->queues.cpu,sizeof(queues));memcpy(signals,job->signals.cpu,sizeof(signals));
    int alloc=jm.allocations,db=jm.doorbells;uint32_t gen=job->generation,cgen=job->compute_generation;
    int rc=agxw_g17_job_prepare_graphics(job,cmd+CMD_HEADER,n-CMD_HEADER);
    check(rc==0,"resize preparation accepts retired %ux%u",w,h);
    if(rc)return;
    uint8_t now[32];xread(0,X_UMA_TABLE+32,now,32);
    check(jm.doorbells==db && job->generation==gen && job->compute_generation==cgen &&
        !memcmp(owner,job->graph.cpu+0x1c000,sizeof(owner)) && !memcmp(uma,now,32) &&
        !memcmp(queues,job->queues.cpu,sizeof(queues)) && !memcmp(signals,job->signals.cpu,sizeof(signals)),
        "resize preparation preserves owners, queues, stamps and generation without publication");
    check(job->target.va==va[0] && job->tpc.va==va[1] && job->target.bytes==bytes[0] && job->tpc.bytes==bytes[1] &&
        job->compact_next==cursor && job->heapmeta_offset==hm,"owned geometric target/TPC capacity and placement");
    check(jm.allocations>=alloc+(int)grow && census()==oldn+grow,"each replacement keeps old mapping in complete census");
    jm.model_dimension=w;jm.model_height=h;jm.model_target_va=va[0];jm.model_tpc_va=va[1];jm.model_heapmeta_offset=hm;
}
static int fresh_owner_output;
static void draw(uint32_t w,uint32_t h,uint32_t fence)
{
    uint8_t cmd[CMD_MAX];uint32_t n=shape(cmd,w,h),gen=job->generation;
    if(gen)prepare(cmd,n,w,h);else{jm.model_dimension=w;jm.model_height=h;}
    jm.no_refill=gen>=1u && !fresh_owner_output;fresh_owner_output=0;
    check(km_submit(cmd,n,fence)==0 && km_run(20000)==0 && job->generation==gen+1 && !job->faulted,
          "render %ux%u completes genuine modeled queue/fence retirement",w,h);
}
static void initial(const char *name,uint8_t *cmd,uint32_t *n)
{
    cold_start(name,(struct jknobs){0},cmd,n);compute_ok("initial cold compute",cmd,*n,1,STREAM_VA,STREAM_VA+48);
    draw(256,256,2);
}
/* Actual AgxwG17rPublish body; only OS types, recording and the object-check
 * boundary are modeled. The core allocator, mapper, submission and retirement
 * are real. The complete object list must be refreshed before publication. */
typedef int32_t NTSTATUS;typedef uint32_t ULONG,UINT;typedef uint64_t ULONGLONG;typedef int BOOLEAN;
#define TRUE 1
#define FALSE 0
#define STATUS_SUCCESS 0
#define STATUS_INVALID_PARAMETER KM_INVALID_PARAMETER
#define STATUS_INVALID_DEVICE_STATE KM_INVALID_PARAMETER
#define STATUS_DEVICE_HARDWARE_ERROR KM_HARDWARE_ERROR
#define STATUS_NOT_SUPPORTED KM_NOT_SUPPORTED
#define AGXW_G17R_OBJECTS AGXW_G17_JOB_MAX_USER_OBJECTS
#define AGXW_G17R_WHERE(a,b,c) ((a)|((b)<<8)|((c)<<16))
typedef struct {void *Adapter;struct agxw_g17_boot *Boot;} AGXW_G17R_STATE;
/* df52231 added the primary producer write set to AgxwG17rPublish. This
 * lifecycle has no primary producer: the set is always NULL, which the real
 * AgxwPrimaryWritesValidateLocked/PublishedLocked treat as the unchanged old
 * contract (AppleAgxWddmMemory.c). A non-NULL set would be a different
 * workflow (primary-ownership), so the model aborts on one. */
typedef struct _AGXW_PRIMARY_WRITE_SET AGXW_PRIMARY_WRITE_SET;
#define NT_SUCCESS(s) (((NTSTATUS)(s))>=0)
static NTSTATUS AgxwPrimaryWritesValidateLocked(void *a,AGXW_PRIMARY_WRITE_SET *s,BOOLEAN m){(void)a;(void)m;if(s)abort();return STATUS_SUCCESS;}
static void AgxwPrimaryWritesPublishedLocked(AGXW_PRIMARY_WRITE_SET *s){if(s)abort();}
typedef struct {int Redirected,Stale,JobBroken,Inflight;uint32_t Context,ObjectCount,InflightFence,Submits,JournaledFence;
 struct agxw_g17_job *Job;const struct agxw_g17_job_object *Objects[AGXW_G17R_OBJECTS];AGXW_PRIMARY_WRITE_SET *PrimaryWrites;} AGXW_G17R_VM;
static uint32_t AgxwG17rCollectObjects(void *a,struct agxw_g17_job *j,const struct agxw_g17_job_object **o,uint32_t c){(void)a;return agxw_g17_job_collect_objects(j,o,c);}
static int AgxwG17rObjectsIntactLocked(AGXW_G17R_STATE *s,AGXW_G17R_VM *v,ULONG slot,ULONG ddi,ULONG flags)
{(void)s;(void)slot;(void)ddi;(void)flags;const struct agxw_g17_job_object *o[AGXW_G17R_OBJECTS];uint32_t n=agxw_g17_job_collect_objects(v->Job,o,AGXW_G17R_OBJECTS);
 if(!n||n!=v->ObjectCount)return 0;for(uint32_t i=0;i<n;i++)if(o[i]!=v->Objects[i])return 0;return 1;}
#define AgxwG17rRecord(...) ((void)0)
#define AgxwG17rNoteTib(...) ((void)0)
#define AgxwG17rNoteRefusal(...) ((void)0)
#include "publish.inc"
static void actual_publication(void)
{
 uint8_t c[CMD_MAX],r[CMD_MAX];uint32_t n;begin("actual_KMD_publish_refresh");initial("resize-KMD",c,&n);
 AGXW_G17R_STATE st={0,boot};AGXW_G17R_VM v={0};v.Job=job;v.Context=X_CTX;v.Submits=1;v.ObjectCount=AgxwG17rCollectObjects(NULL,job,v.Objects,AGXW_G17R_OBJECTS);
 uint32_t rn=shape(r,2048,1536);struct ntasi_kmd_uapi_cmd_header header={0};BOOLEAN lost=0;
 jm.model_dimension=2048;jm.model_height=1536;jm.model_target_va=up(job->compact_next,0x8000);jm.model_tpc_va=up(jm.model_target_va+0x8000+2*PAGE,0x8000);jm.model_heapmeta_offset=0x4000;jm.no_refill=1;
 int rc=AgxwG17rPublish(&st,&v,1,&header,r+CMD_HEADER,rn-CMD_HEADER,3,1,NULL,&lost);
 check(rc==0 && !lost && v.Inflight && v.ObjectCount==37 && job->generation==1,"actual KMD prepares growth and refreshes all37 mappings before submit");
 uint64_t tag=0;int status=0;for(int i=0;i<1000;i++){status=agxw_g17_job_service(job,&tag);if(status!=AGXW_G17_JOB_SERVICE_PENDING)break;agxw_g17_boot_sleep(boot,1000);}
 check(status==AGXW_G17_JOB_SERVICE_RETIRED && tag==3 && job->generation==2 && !m.violations,"actual KMD path publishes then retires resized draw");
 owner_evidence("actual-KMD-resized");boot_end();
 initial("resize-KMD-partial",c,&n);memset(&v,0,sizeof(v));v.Job=job;v.Context=X_CTX;v.Submits=1;v.ObjectCount=AgxwG17rCollectObjects(NULL,job,v.Objects,AGXW_G17R_OBJECTS);
 uint64_t oldTarget=job->target.memory.physical,oldTpc=job->tpc.memory.physical;int db=jm.doorbells;jm.k.alloc_fail_at=jm.allocations+2;
 rc=AgxwG17rPublish(&st,&v,1,&header,r+CMD_HEADER,rn-CMD_HEADER,3,1,NULL,&lost);
 struct agxw_g17_job_vm same={job->vm,X_CTX,kb.ttb0,kb.ttb1};
 check(rc==STATUS_DEVICE_HARDWARE_ERROR && lost && !v.Inflight && job->faulted && v.ObjectCount==35 && jm.doorbells==db,
       "actual KMD partial-growth failure marks lost without publishing cached35 as current");
 check(job->retired_target_count==2 && job->retired_targets[0].memory.physical==oldTarget && job->retired_targets[1].memory.physical==oldTpc && job->target.memory.cpu!=NULL,
       "failed job owns old targets plus successful partial replacement");
 check(!agxw_g17_job_handoff_ready(job) && agxw_g17_job_scrub(job)==AGXW_G17_JOB_ERR_STATE && agxw_g17_job_rebind(job,&same)==AGXW_G17_JOB_ERR_STATE,
       "terminal partial-growth cannot scrub or rebind through stale KMD census");
 owner_evidence("actual-KMD-partial-retained");boot_end();end("actual production publication function, actual core/mapper, modeled OS logging and firmware");
}
static void sequence(void)
{
    uint8_t cmd[CMD_MAX];uint32_t n;begin("resize_grow_shrink_compute_handoff");initial("resize-sequence",cmd,&n);
    draw(64,64,3);draw(2048,1536,4);compute_ok("compute between resizes",cmd,n,5,STREAM_VA,STREAM_VA+48);
    draw(256,256,6);int count=jm.allocations;uint64_t cursor=job->compact_next;
    draw(2048,1536,7);draw(64,64,8);check(jm.allocations==count && job->compact_next==cursor,"repeated shrink/grow within capacity allocates nothing");
    const struct agxw_g17_job_object *list[64];uint32_t cnt=agxw_g17_job_collect_objects(job,list,64);
    check(cnt>35,"growth retained mappings are observable");
    for(uint32_t i=35;i<cnt;i++)memset(list[i]->memory.cpu,0x5a,(size_t)list[i]->bytes);
    uint64_t b0,b1;check(device_vm_on(&dev_mapper_b,&b0,&b1,0,0)==0,"new client VM");
    struct agxw_g17_job_vm b={&dev_mapper_b,X_CTX,b0,b1};
    check(agxw_g17_job_scrub(job)!=0,"published owner cannot scrub");
    check(agxw_g17_boot_redirect_context(boot,X_CTX,kb.ttb1,kb.ttb1)==0 && agxw_g17_job_scrub(job)==0,"retired unpublished owner scrub");
    int zero=1;for(uint32_t i=35;i<cnt;i++)for(uint64_t k=0;k<list[i]->bytes;k++)zero &= list[i]->memory.cpu[k]==0;
    check(zero,"retained prior target backing is scrubbed before cross-owner reuse");
    check(agxw_g17_boot_replace_context(boot,X_CTX,b0,b1)==0 && agxw_g17_job_rebind(job,&b)==0,"all resized/retired mappings rebound into actual new VM");
    kb.ttb0=b0;kb.ttb1=b1;check(census()==cnt,"post-handoff complete census");
    fresh_owner_output=1;draw(256,256,9);owner_evidence("resized-handoff");boot_end();end("actual core/mapper lifecycle; modeled firmware/raster effects only");
}
static void guards(void)
{
    uint8_t cmd[CMD_MAX],r[CMD_MAX];uint32_t n;begin("retirement_and_admission_refusals");initial("resize-guards",cmd,&n);
    uint32_t rn=shape(r,2048,1536);uint64_t old=ld64(m.ttbs,X_CTX*16);int a=jm.allocations,d=jm.doorbells;
    st64(m.ttbs,X_CTX*16,old^0x4000);check(agxw_g17_job_prepare_graphics(job,r+CMD_HEADER,rn-CMD_HEADER)!=0 && jm.allocations==a,"wrong TTBAT refuses resize");st64(m.ttbs,X_CTX*16,old);
    uint64_t sites[]={AGXW_G17_COMPUTE_GRAPH+AGXW_G17_COMPUTE_POINTERS,AGXW_G17_COMPUTE_SIGNALS+0x40,X_SIGNALS+0x4000+40,X_QUEUE_HIGH+0x4000};
    for(unsigned i=0;i<sizeof(sites)/sizeof(sites[0]);i++){uint32_t v=k32(sites[i]);kput32(sites[i],v+1);int rc=agxw_g17_job_prepare_graphics(job,r+CMD_HEADER,rn-CMD_HEADER);kput32(sites[i],v);
        check(rc!=0 && jm.allocations==a && jm.doorbells==d && !job->faulted,"unfinished retirement condition%u refuses resize without mutation",i);}
    rn=shape(r,0,768);check(agxw_g17_job_prepare_graphics(job,r+CMD_HEADER,rn-CMD_HEADER)!=0 && jm.allocations==a && !job->faulted,"malformed shape refused without poisoning owner");
    rn=shape(r,16384,16384);struct agxw_g17_uapi_cmd_render *over=(void *)(r+CMD_HEADER);over->base.utile_width_px=over->base.utile_height_px=16;
    check(agxw_g17_job_prepare_graphics(job,r+CMD_HEADER,rn-CMD_HEADER)!=0 && jm.allocations==a && !job->faulted,"over-journal target capacity refused before mutation");
    rn=shape(r,2048,1536);uint64_t cursor=job->compact_next;job->compact_next=UINT64_C(0x1100000000)-PAGE;
    check(agxw_g17_job_prepare_graphics(job,r+CMD_HEADER,rn-CMD_HEADER)!=0 && jm.allocations==a && !job->faulted,"arena plan refusal before target mutation");job->compact_next=cursor;
    draw(2048,1536,3);owner_evidence("guard-recovery");boot_end();end("real queue/stamp/VM/malformed/arena guard refusal and subsequent successful resize");
}
static void faults(void)
{
    begin("growth_partial_failure_retention");
    for(int mode=0;mode<4;mode++){uint8_t cmd[CMD_MAX],r[CMD_MAX];uint32_t n;char name[40];snprintf(name,sizeof(name),"resize-fault-%d",mode);initial(name,cmd,&n);
        int a=jm.allocations,d=jm.doorbells;uint32_t rn=shape(r,2048,1536);
        if(mode<2)jm.k.alloc_fail_at=a+mode+1;else{map_target=(int)(job->trace.user_mappings+job->trace.kernel_mappings)+mode-1;map_fired=0;dev_mapper.ops.write64=fail_mapping;}
        int rc=agxw_g17_job_prepare_graphics(job,r+CMD_HEADER,rn-CMD_HEADER);
        check(rc!=0 && job->faulted && jm.doorbells==d && job->generation==1 && !agxw_g17_job_handoff_ready(job),"partial growth failure%u retained terminal, no fence or handoff",mode);
        check(mode<2 || map_fired,"actual replacement mapping fault callback fired");owner_evidence("failed-retained");boot_end();
    }
    uint8_t cmd[CMD_MAX],r[CMD_MAX];uint32_t n;initial("resize-retained-leaf",cmd,&n);draw(2048,1536,3);
    struct ntasi_agx_uat_path_snapshot journal[1];uint64_t va=job->retired_targets[0].va;
    check(agxw_kernel_uat_unmap_pages(job->vm,va,1,journal,1)==0,"actual mapper removes one retained target leaf");
    int db=jm.doorbells,a=jm.allocations;uint32_t rn=shape(r,64,64);
    check(agxw_g17_job_prepare_graphics(job,r+CMD_HEADER,rn-CMD_HEADER)!=0 && job->faulted && jm.allocations==a && jm.doorbells==db,
          "lost retained leaf faults before target reuse or publication");
    owner_evidence("lost-retained-leaf");boot_end();end("allocation/map failure retains backing; lost old leaf prevents target reuse");
}
int main(int argc,char **argv)
{
    if(argc<4)return 2;out_dir=argv[1];setvbuf(stdout,NULL,_IOLBF,0);
    job=calloc(1,sizeof(*job));job2=calloc(1,sizeof(*job2));boot=calloc(1,sizeof(*boot));jm.gfx=calloc(1,0x134000);jm.gfx_shadow=calloc(1,0x134000);
    size_t bs,rs;uint8_t *bd=slurp(argv[2],&bs),*rgba=slurp(argv[3],&rs);if(!bd||!rgba||rs!=AGXW_G17_TRIANGLE_BYTES||agxw_g17_bundle_parse(bd,bs,&bundle))return 2;
    agxw_g17_sha256(bd,bs,expectation.bundle_sha256);agxw_g17_sha256(rgba,rs,expectation.output_sha256);jm.pixels=rgba;jm.bundle=&bundle;
    char path[1200];snprintf(path,sizeof(path),"%s/cases.txt",out_dir);cases_file=fopen(path,"w");sequence();guards();faults();actual_publication();fclose(cases_file);
    printf("RESULT %s %d checks %d failures\n",failures?"FAIL":"PASS",checks,failures);return failures?1:0;
}
