/* SPDX-License-Identifier: MIT */
/* Reuse the complete owning DCP/DART fixture; no duplicated protocol model. */
#define main original_session_main
#include "AppleDisplayDirectSessionCoreTests.c"
#undef main

/* Actual platform orchestration over the same real core/session fixture.
 * Kernel mutex/IRQL/thread stop are modeled; a false stop is observable. */
typedef void VOID;
typedef void *PVOID;
typedef int NTSTATUS;
typedef int BOOLEAN;
#define RtlZeroMemory(p,n) memset(p,0,n)
#define MAXULONG UINT32_MAX
#define J813S_PAGE 16384u
#define AGXW_DISPLAY_NATIVE_PAGE_SIZE 16384u
#define AGXW_DISPLAY_MAX_OUTSTANDING_PRESENTS 1u
#define STATUS_INVALID_PARAMETER -3
#define STATUS_DEVICE_NOT_READY -4
typedef unsigned long ULONG;
typedef struct {
    struct asi_direct_external External;
    struct asi_direct_owner Owner;
    struct asi_direct_session *Session;
    int Lock,CallbackLock,Dirty,ExternalOwned,Stopped,Quiescing;
    APPLE_DISPLAY_PRESENT_COMPLETION_CALLBACK ExternalCallback;
    PVOID ExternalCallbackContext;
    unsigned stops;
} J813S_RUN,*PDIRECT_SESSION_RUN;
static PDIRECT_SESSION_RUN J813sOwner;
#define PASSIVE_LEVEL 0
#define STATUS_SUCCESS 0
#define STATUS_INVALID_DEVICE_STATE -1
#define STATUS_DEVICE_BUSY -2
#define NT_SUCCESS(x) ((x)>=0)
#define TRUE 1
#define FALSE 0
#define Executive 0
#define KernelMode 0
static int KeGetCurrentIrql(void) {return PASSIVE_LEVEL;}
static int KeWaitForSingleObject(int *lock,int a,int b,int c,void *d)
{(void)a;(void)b;(void)c;(void)d;CHECK(!*lock);*lock=1;return 0;}
static int KeReleaseMutex(int *lock,int wait)
{(void)wait;CHECK(*lock);*lock=0;return 0;}
static int InterlockedExchange(int *p,int v) {int old=*p;*p=v;return old;}
static void AppleDisplayDirectOwnerStop(void)
{
    CHECK(J813sOwner->External.restore_complete && !J813sOwner->External.active);
    J813sOwner->stops++;J813sOwner->Stopped=1;
}
#include "quiesce-platform.inc"
#include "scanout-consumer.inc"

static int quiesce(struct asi_direct_external *b, struct asi_direct_owner *o)
{
    int status;
    external_published_id=&b->restore_id;
    status=asi_direct_external_quiesce(b,&session,o);
    external_published_id=NULL;
    return status;
}
static void run_quiesce(const char *dir, unsigned fault)
{
    static const struct scenario sc={0x80,1,1,1,-1,1,0,0,0};
    static struct asi_direct_gate gate;
    static J813S_RUN run;
#define o run.Owner
#define b run.External
    struct apple_display_present_completion e;
    uint64_t token=0,dva=0,refused=0;
    uint32_t id=0,retired=0;
    char name[80];
    start_for_5d(&sc); serve(100000);
    memset(&run,0,sizeof(run));run.Session=&session;J813sOwner=&run;
    memset(&gate,0,sizeof(gate));memset(ext_expected,0,sizeof(ext_expected));
    gate.arm=ASI_DIRECT_GATE_ARM_I;
    CHECK(asi_direct_owner_init(&o,&session,&gate,&boot_scanout)==0);
    CHECK(asi_direct_owner_attach_surfaces(&o,&session,&gate,SHADOW_PA,BACK_PA,
              (uint64_t)FB_STRIDE*FB_H,FB_W,FB_H,FB_STRIDE)==0);
    /* Actual provider -> actual KMD capability admission before any map or
     * callback publication. The period remains deliberately unknown. */
    struct apple_display_scanout_caps_v3 caps, changed;
    CHECK(AppleDisplayDirectScanoutCaps(&caps)==0);
    CHECK(AgxwDisplayCapsMatchBackend(&caps,TRUE,16666700));
    CHECK(!AgxwDisplayCapsMatchBackend(&caps,FALSE,16666700));
    changed=caps;changed.supports_vsync=1;
    CHECK(!AgxwDisplayCapsMatchBackend(&changed,TRUE,16666700));
    changed=caps;changed.frame_period_ns=16666667;
    CHECK(!AgxwDisplayCapsMatchBackend(&changed,TRUE,16666700));
    changed=caps;changed.completion_source=APPLE_DISPLAY_COMPLETION_DCPEP_D589;
    CHECK(!AgxwDisplayCapsMatchBackend(&changed,TRUE,16666700));
    changed=caps;changed.retirement_model=APPLE_DISPLAY_RETIREMENT_QUIESCE_BARRIER;
    CHECK(!AgxwDisplayCapsMatchBackend(&changed,TRUE,16666700));
    changed=caps;changed.width=0x40000000u;
    CHECK(!AgxwDisplayCapsMatchBackend(&changed,TRUE,16666700));
    changed=caps;changed.max_outstanding_presents=2;
    CHECK(!AgxwDisplayCapsMatchBackend(&changed,TRUE,16666700));
    changed=caps;changed.completion_source=APPLE_DISPLAY_COMPLETION_DCPEP_D589;
    changed.frame_period_ns=16666667;
    CHECK(AgxwDisplayCapsMatchBackend(&changed,FALSE,16666700));
    changed.frame_period_ns=8333333;
    CHECK(!AgxwDisplayCapsMatchBackend(&changed,FALSE,16666700));
    /* Complete an actual DOD flip onto back1 before external acquisition. */
    struct asi_direct_rect damage={0,0,FB_W,FB_H},copy;
    uint32_t index=0;int valid=0;
    CHECK(asi_direct_owner_flip_begin(&o,&session,&damage,&index,&copy,&valid)==0);
    CHECK(asi_direct_owner_flip_commit(&o,&session,1)==0);
    serve(20000);
    CHECK(asi_direct_owner_flip_settle(&o,&session)==0 && o.flip.front==1);
    asi_direct_external_init(&b);
    CHECK(asi_direct_external_acquire(&b,&session,&o)==0);
    CHECK(b.inherited.iova==o.flip.buffer[1].iova);
    ext_expected[0].bytes=page_alloc((size_t)EXT_PAGES*PAGE);
    ext_expected[0].seed=0xa5000000u;
    for(uint32_t n=0;n<EXT_PAGES;n++) {
        uint64_t pa=UINT64_C(0x10a00000000)+(uint64_t)(EXT_PAGES-n)*PAGE*2u;
        uint32_t *words=(uint32_t *)(void *)(ext_expected[0].bytes+(size_t)n*PAGE);
        ext_expected[0].pages[n]=pa;map_page(pa,(uint8_t *)(void *)words);
        for(uint32_t w=0;w<PAGE/4u;w++)words[w]=ext_word(ext_expected[0].seed,n,w);
    }
    CHECK(asi_direct_external_map(&b,ext_expected[0].pages,EXT_PAGES,FB_W,FB_H,
          FB_STRIDE,APPLE_DISPLAY_FMT_BGRA8888,&token,&dva)==0);
    ext_expected[0].dva=dva;
    CHECK(external_submit(&b,token,o.saved_nits,&id)==0);
    serve(20000);CHECK(asi_direct_external_event(&b,&e) && b.current==token);
    sim.sc.vblank_us=100000u;
    if(fault==3u)sim.sc.reject_submit=1;
    CHECK(quiesce(&b,&o)!=0 && b.restore_issued && !b.restore_complete);
    unsigned submits=sim.submits_seen;
    CHECK(asi_direct_external_map(&b,ext_expected[0].pages,EXT_PAGES,FB_W,FB_H,
          FB_STRIDE,APPLE_DISPLAY_FMT_BGRA8888,&refused,&dva)!=0 && !refused);
    CHECK(external_submit(&b,token,o.saved_nits,&id)!=0);
    CHECK(asi_direct_external_unmap(&b,token)!=0);
    CHECK(quiesce(&b,&o)!=0 && sim.submits_seen==submits);
    CHECK(AppleDisplayDirectOwnerTryStop()==STATUS_DEVICE_BUSY && !run.stops && !run.Stopped);
    if(fault==1u || fault==2u) {
        struct async_cb *wrong=&async_q[async_head%ASYNC_MAX];
        CHECK(memcmp(wrong->tag,"D590",4)==0);
        if(fault==1u)put32(wrong->in,b.restore_id+100u);
        else memcpy(wrong->tag,"D593",5);
    }
    serve(120000);
    if(fault==1u || fault==2u || fault==3u) {
        (void)asi_direct_external_event(&b,&e);
        CHECK(quiesce(&b,&o)!=0 && !b.restore_complete);
        CHECK(asi_direct_external_unmap(&b,token)!=0 && b.current==token);
        CHECK(o.flip.enabled && sim.submits_seen==submits);
        goto done;
    }
    CHECK(asi_direct_external_event(&b,&e) && e.swap_id==b.restore_id &&
          e.status==APPLE_DISPLAY_PRESENT_COMPLETED && b.current==0);
    CHECK(sim.submit_shows==0); /* actual A408 now names POST, not back1 */
    CHECK(quiesce(&b,&o)==0); /* barrier lets KMD reach its token-unmap loop */
    CHECK(AppleDisplayDirectOwnerTryStop()==STATUS_DEVICE_BUSY && !run.stops && !run.Stopped);
    CHECK(asi_direct_external_retired(&b,token,&retired)==0 && retired);
    if(fault==4u)sim.range_stuck_at=sim.range_calls+1u;
    int unmapped=asi_direct_external_unmap(&b,token);
    if(fault==4u) {
        CHECK(unmapped!=0 && AppleDisplayDirectOwnerTryStop()!=0 && b.surfaces[0].token==token);
        goto done;
    }
    CHECK(unmapped==0 && quiesce(&b,&o)==0 && b.restore_complete);
    CHECK(AppleDisplayDirectOwnerTryStop()==0 && run.stops==1 && run.Stopped);
    CHECK(!b.active && session.scanout_opaque==NULL && !o.flip.enabled &&
          o.surface.iova==o.flip.buffer[0].iova && o.surface_physical==SHADOW_PA);
    CHECK(quiesce(&b,&o)==0 && sim.submits_seen==submits);
done:
    check_iboot_untouched();CHECK(sim.violations==0 && session.whole_sid0==0);
    snprintf(name,sizeof(name),"j813-quiesce-%u",fault);write_transcript(dir,name,&session);
    char path[1024];snprintf(path,sizeof(path),"%s/%s.result.json",dir,name);
    FILE *f=fopen(path,"w");CHECK(f!=NULL);
    fprintf(f,"{\"case\":%u,\"restore_id\":%u,\"completed\":%u,\"pending\":%u,\"current\":%llu,\"closed\":%u,\"hardware_qualified\":false}\n",fault,b.restore_id,b.restore_complete,b.pending,(unsigned long long)b.current,b.closed);fclose(f);
    for(uint32_t n=0;n<EXT_PAGES;n++)unmap_page(ext_expected[0].pages[n]);
    free(ext_expected[0].bytes);memset(ext_expected,0,sizeof(ext_expected));
#undef b
#undef o
}
static void run_empty_pending(const char *dir)
{
    static const struct scenario sc={0x80,1,1,1,-1,1,0,0,0};
    static struct asi_direct_gate gate;
    static J813S_RUN run;
    uint32_t old_id=0;
    start_for_5d(&sc);serve(100000);memset(&gate,0,sizeof(gate));
    memset(&run,0,sizeof(run));run.Session=&session;J813sOwner=&run;
    gate.arm=ASI_DIRECT_GATE_ARM_H;
    CHECK(asi_direct_owner_init(&run.Owner,&session,&gate,&boot_scanout)==0);
    CHECK(asi_direct_owner_attach_surface(&run.Owner,&session,&gate,SHADOW_PA,
          FB_W,FB_H,FB_STRIDE)==0);
    asi_direct_external_init(&run.External);
    CHECK(asi_direct_external_acquire(&run.External,&session,&run.Owner)==0);
    sim.sc.vblank_us=100000u;
    CHECK(external_submit(&run.External,0,run.Owner.saved_nits,&old_id)==0);
    CHECK(AppleDisplayDirectOwnerTryStop()!=0 && !run.External.restore_issued && !run.stops);
    serve(120000);
    external_published_id=&run.External.restore_id;
    CHECK(AppleDisplayDirectOwnerTryStop()!=0 && run.External.restore_issued &&
          run.External.restore_id>old_id && !run.stops);
    external_published_id=NULL;
    serve(120000);
    CHECK(AppleDisplayDirectOwnerTryStop()==0 && run.stops==1 &&
          run.External.restore_complete && !run.External.active);
    CHECK(asi_direct_external_acquire(&run.External,&session,&run.Owner)!=0);
    write_transcript(dir,"j813-quiesce-empty-pending",&session);
    char path[1024];snprintf(path,sizeof(path),"%s/j813-quiesce-5.result.json",dir);
    FILE *f=fopen(path,"w");CHECK(f!=NULL);
    fprintf(f,"{\"case\":5,\"prior_id\":%u,\"restore_id\":%u,\"completed\":true,\"hardware_qualified\":false}\n",old_id,run.External.restore_id);fclose(f);
}
int main(int argc,char **argv)
{
    CHECK(argc==2);
    for(unsigned i=0;i<5u;i++)run_quiesce(argv[1],i);
    run_empty_pending(argv[1]);
    /* Run the prior complete session/backend workflow through the same image. */
    return original_session_main(argc,argv);
}
