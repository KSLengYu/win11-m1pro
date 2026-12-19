/* SPDX-License-Identifier: MIT */
/* Actual KMD transaction/lifecycle/ASC stop bodies. OS/DDI and firmware effects
 * are modeled; lower queue and DCP protocols retain their existing E2E proofs. */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "agxw_agx3_boot.h"
#include "agxw_lifecycle.h"
#include "agxw_kmd_wait.h"
typedef int32_t NTSTATUS; typedef int BOOLEAN; typedef uint32_t ULONG; typedef ULONG *PULONG;
typedef int32_t LONG; typedef int64_t LONGLONG; typedef void VOID; typedef unsigned char UCHAR;
typedef ULONG D3DDDI_VIDEO_PRESENT_TARGET_ID;
#define TRUE 1
#define FALSE 0
#define PASSIVE_LEVEL 0
#define KernelMode 0
#define STATUS_SUCCESS 0
#define STATUS_DEVICE_BUSY (-1)
#define STATUS_INVALID_DEVICE_STATE (-2)
#define STATUS_PNP_REBOOT_REQUIRED (-3)
#define STATUS_REVISION_MISMATCH (-4)
#define STATUS_DRIVER_INTERNAL_ERROR (-5)
#define STATUS_DEVICE_CONFIGURATION_ERROR (-6)
#define STATUS_NOT_SUPPORTED (-7)
#define STATUS_PENDING 1
#define NT_SUCCESS(s) ((s)>=0)
#define AGXW_START_MODE_FULL 2
#define AGXW_START_MODE_G17_RENDER 4
#define APPLE_DISPLAY_VIDPN_SOURCE_COUNT 1
#define APPLE_DISPLAY_CHILD_COUNT 1
#define APPLE_DISPLAY_VIDPN_TARGET_ID 0
#define AGXW_LIFECYCLE_RESTART_LIVE 1
#define AGXW_DIAG_PERSIST_LIFECYCLE 1
#define AGXW_ADMISSION_DISPLAY_START 1
#define AGXW_SUBMIT_DRAIN_POLL_MS 1
#define RTL_SIZEOF_THROUGH_FIELD(T,F) (sizeof(T))
#define RtlZeroMemory(p,n) memset(p,0,n)
#define RtlCopyMemory(p,q,n) memcpy(p,q,n)
#define KeMemoryBarrier() ((void)0)
#define KeGetCurrentIrql() 0
#define KeEnterCriticalRegion() ((void)0)
#define KeLeaveCriticalRegion() ((void)0)
#define ExAcquirePushLockExclusive(p) ((void)(p))
#define ExReleasePushLockExclusive(p) ((void)(p))
#define CPU_CONTROL 0x44u
#define CPU_RUN (1u<<4)
#define CPU_STOP_SECOND_CLEAR (1u<<5)
typedef struct {int64_t QuadPart;} LARGE_INTEGER;
typedef struct {ULONG Width,Height,Pitch;LARGE_INTEGER PhysicAddress;} DXGK_DISPLAY_INFORMATION,*PDXGK_DISPLAY_INFORMATION;
typedef struct {ULONG Size;void *DeviceHandle;} DXGKRNL_INTERFACE;
typedef struct {ULONG unused;} DXGK_START_INFO;
struct profile {struct {ULONG l0_bit;} uat;};
struct display {BOOLEAN Started; struct {ULONG stage;} StartTelemetry;};
typedef struct adapter {
 BOOLEAN J813UnifiedResourcesReady,DisplayInitialized,Started,Stopping,DisplayStarted;
 BOOLEAN HardwarePrepared,FirmwareBooted,G17PrimaryWriteContract,PnpRetainedStop,J813NoGpuProducer,J813UnifiedArmConsumed;
 void *G17Session,*G17PrimaryPool; int DeviceLock,StartMode,StartPolicy;
 struct profile profile; struct {ULONG reported_va_bits;} Probe;
 DXGKRNL_INTERFACE DxgkInterface; ULONG DxgkInterfaceSize; DXGK_START_INFO DxgkStartInfo;
 struct display Display;struct agxw_lifecycle_state Lifecycle;
 LONG SubmitStopping,SubmitInFlight,TdrDeferredAbandon,TdrDmaQuiesced,CompletionPoisoned;
 LONG MailboxPoisoned,PagingPoisoned,LifecycleRestartStage,LifecycleRestartStatus,J813UnifiedStopBusy;
 ULONG J813UnifiedStopStage;
 struct agxw_kmd_wait_record KmdWaits;
} AGXW_ADAPTER,*PAGXW_ADAPTER;
static LONG AgxwLiveRestartRefusedCount;
static LONG InterlockedExchange(LONG*p,LONG v){LONG o=*p;*p=v;return o;}
static LONG InterlockedIncrement(LONG*p){return ++*p;}
static LONG InterlockedCompareExchange(LONG*p,LONG v,LONG c){LONG o=*p;if(o==c)*p=v;return o;}
static struct agxw_g17_boot boot;
static char events[4096];static unsigned used,checks,failures;
static int fail_stage,marker,queue_busy,readback_busy,cpu_writes,display_stops,quiesces;
static uint32_t control[2],cpu_status[2];
static void event(const char*s){size_t n=strlen(s);assert(used+n+2<sizeof(events));memcpy(events+used,s,n);used+=(unsigned)n;events[used++]=' ';events[used]=0;}
static int effect(int n,const char*s){event(s);return fail_stage==n?STATUS_DEVICE_BUSY:STATUS_SUCCESS;}
static void check(int v,const char*s){checks++;if(!v){failures++;fprintf(stderr,"FAIL %s trace=%s\n",s,events);}}
static BOOLEAN AgxwIsUnifiedOwner(const AGXW_ADAPTER *a){return a&&a->J813UnifiedResourcesReady&&a->StartMode==2;}
static int AgxwSelectHardwareProfile(PAGXW_ADAPTER a){a->profile.uat.l0_bit=42;return effect(1,"profile");}
static struct profile *AgxwHardwareProfile(PAGXW_ADAPTER a){return &a->profile;}
static int agxw_start_policy_for_mode(int m,int*p){*p=m;return 0;}
/* unarmed: AgxwUnifiedArm absent; the real consumption returns NOT_ARMED and consumes nothing. */
static int unarmed;
static int AgxwG17ConsumeUnifiedArm(PAGXW_ADAPTER a){check(AgxwIsUnifiedOwner(a),"unified arm has exact owner");if(unarmed){event("unarmed");return STATUS_NOT_SUPPORTED;}return effect(2,"unified-arm");}
static int AgxwG17ConsumeRenderArm(PAGXW_ADAPTER a){(void)a;return effect(2,"render-arm");}
static int dcp_arm_deletes;
static void AgxwUnifiedDeleteDcpArms(PAGXW_ADAPTER a){(void)a;dcp_arm_deletes++;event("dcp-arms-deleted");}
static int AgxwClaimStartDeviceMarker(void){event("marker");int was=marker;marker=1;return was;}
static void AgxwLoadTunables(PAGXW_ADAPTER a){(void)a;}
static void agxw_probe_init(void*p,int m){(void)p;(void)m;}
static int AgxwG17InitializePrimaryPool(PAGXW_ADAPTER a){int s=effect(3,"pool");check(!a->Started&&a->G17PrimaryWriteContract,"pool precedes publication");if(!s)a->G17PrimaryPool=a;return s;}
static uint32_t rd(void*c,uint32_t w,uint32_t off){(void)c;unsigned r=w==AGXW_G17_WINDOW_GFX1?1:0;return off==0x44?control[r]:readback_busy?0:cpu_status[r];}
static void wr(void*c,uint32_t w,uint32_t off,uint32_t v){(void)c;check(off==0x44,"stop writes only CPU control");unsigned r=w==AGXW_G17_WINDOW_GFX1?1:0;control[r]=v;cpu_status[r]=0x22;cpu_writes++;event("asc-write");}
/* Stage B: the ASC readback (waits design 1h) is measured on ops.counter; each
 * modeled 1 ms sleep advances a 24 MHz model counter by its requested length. */
static uint64_t vticks;
/* COUNTER-RATE-FAILURES.md: the counter's rate in ticks per microsecond, 1000 (the J813's
 * 1 GHz) unless J813_MODEL_TICKS_PER_US says otherwise (the runner also runs 24). */
static uint32_t model_tpu(void){static uint32_t v;if(!v){const char*e=getenv("J813_MODEL_TICKS_PER_US");v=e?(uint32_t)strtoul(e,NULL,10):1000u;if(!v)v=1000u;}return v;}
static void sl(void*c,uint32_t us){(void)c;vticks+=(uint64_t)us*model_tpu();}
static uint64_t ctr(void*c){(void)c;return vticks;}
static int AgxwG17BootSession(PAGXW_ADAPTER a,DXGKRNL_INTERFACE*d){(void)d;int s=effect(4,"gpu-boot");if(!s){a->G17Session=&boot;boot.attempted=boot.running=1;boot.ticks_per_us=model_tpu();boot.ops.read32=rd;boot.ops.write32=wr;boot.ops.sleep_us=sl;boot.ops.counter=ctr;for(unsigned r=0;r<2;r++){boot.roles[r].cpu_started=1;boot.roles[r].window=r?AGXW_G17_WINDOW_GFX1:AGXW_G17_WINDOW_GFX;control[r]=0x30;}}return s;}
static void AgxwG17PublishParams(PAGXW_ADAPTER a){(void)a;event("params");}
static int AgxwG17RenderInitialize(PAGXW_ADAPTER a){(void)a;return effect(5,"queues");}
static void AgxwLifecycleRecordStartFailure(PAGXW_ADAPTER a,NTSTATUS s){agxw_lifecycle_start_failed(&a->Lifecycle,s,a->G17Session||a->G17PrimaryPool||a->Display.Started);}
static void AgxwMailboxOpen(PAGXW_ADAPTER a){(void)a;event("mailbox");}
static int AppleDisplayLibraryStartDevice(struct display*d,DXGK_START_INFO*s,DXGKRNL_INTERFACE*i,PULONG sources,PULONG children){(void)s;(void)i;int r=effect(6,"dcp-start");if(!r){d->Started=1;*sources=fail_stage==7?0:1;*children=1;}return r;}
static void AgxwWriteAdmissionTrace(PAGXW_ADAPTER a,int b,ULONG c,int d,ULONG e,ULONG f,ULONG g,int h){(void)a;(void)b;(void)c;(void)d;(void)e;(void)f;(void)g;(void)h;}
static int AgxwStartDisplayFlip(PAGXW_ADAPTER a){check(!a->Started,"caps precede publication");return effect(8,"caps");}
static int AgxwCompletionArmPoll(PAGXW_ADAPTER a){check(a->Started,"poll only published adapter");event("poll");return 1;}
static void AgxwG17SessionStartPrewarm(PAGXW_ADAPTER a){check(a->Started,"prewarm only published adapter");event("prewarm");}
static int AgxwCloseAndDrainSubmissions(PAGXW_ADAPTER a){a->SubmitStopping=1;return effect(9,"close-submit");}
/* Stage B 3a: a busy queue is now polled for 10 s of model time; the event is
 * logged once per stop attempt, not once per poll. */
static int queue_proofs;
static BOOLEAN AgxwG17RenderCpuAccessReadyLocked(PAGXW_ADAPTER a){if(!queue_busy||queue_proofs++==0){check(a->SubmitStopping,"queue proof after producer close");event("queue-proof");}return !queue_busy;}
/* Stage B 3a: the stop retirement wait is measured on a modeled interrupt clock
 * (100 ns); each modeled sleep advances it by its requested interval. */
static uint64_t clock100,persists;
typedef uint64_t ULONGLONG;
#define FORCEINLINE static inline
static ULONGLONG KeQueryInterruptTime(void){return clock100;}
static void KeDelayExecutionThread(int mode,int alert,LARGE_INTEGER*d){(void)mode;(void)alert;clock100+=(uint64_t)(-d->QuadPart);}
static void AgxwG17PersistKmdWaits(PAGXW_ADAPTER a){(void)a;persists++;}
static struct agxw_kmd_wait_record *AgxwKmdWaitRecord(PAGXW_ADAPTER a){return &a->KmdWaits;}
static int AgxwQuiesceDisplayFlip(PAGXW_ADAPTER a){check(a->Stopping,"display closes after GPU admission");quiesces++;return effect(10,"post-barrier-unmap");}
static int AgxwG17SessionPrewarmQuiesce(PAGXW_ADAPTER a){(void)a;return effect(11,"prewarm-drain")==0;}
static int AgxwCompletionCloseDeferredForPnpSleep(PAGXW_ADAPTER a){(void)a;return effect(12,"workers-drain")==0;}
static struct agxw_g17_boot *AgxwG17SessionBoot(PAGXW_ADAPTER a){return a->G17Session;}
#include "transaction-boot.inc"
#include "transaction-platform.inc"
static int AppleDisplayLibraryStopDevice(struct display*d){display_stops++;check(boot.retained_stop==2,"display stop after ASC readback");int s=effect(13,"display-stop");if(!s)d->Started=0;return s;}
static int AppleDisplayLibraryStopDeviceAndReleasePostDisplayOwnership(struct display*d,ULONG t,PDXGK_DISPLAY_INFORMATION p){(void)t;int s=AppleDisplayLibraryStopDevice(d);if(!s){p->Width=2560;p->Height=1664;p->Pitch=10240;p->PhysicAddress.QuadPart=0x100000;}return s;}
#include "transaction-kmd.inc"
/* M4: the route (model of AppleAgxWddm.h's AgxwUsesAgx3Backend), the G17 timeout handler
 * (modelled: the real one is source-checked to touch no ASC or firmware), and the sentinel
 * that stands for the G14 recovery (AgxwTryFullGpuRestart -> AgxwRestartAscCpuRetained). */
#define AGXW_START_MODE_G17_RENDER 4
typedef void *HANDLE;
enum agxw_tdr_reset_disposition {AGXW_TDR_RESET_PHYSICAL_STOP};
enum agxw_tdr_restart_disposition {AGXW_TDR_RESTART_RETRY_HALT};
static unsigned g14_reached,g17_timeouts;
#ifndef STATUS_INVALID_PARAMETER
#define STATUS_INVALID_PARAMETER (-8)
#endif
static BOOLEAN AgxwUsesAgx3Backend(const AGXW_ADAPTER*a){return a&&a->G17Session&&(a->StartMode==AGXW_START_MODE_G17_RENDER||AgxwIsUnifiedOwner(a));}
static NTSTATUS AgxwG17RenderTimeout(PAGXW_ADAPTER a,BOOLEAN restart){(void)a;(void)restart;g17_timeouts++;event("g17-timeout");return STATUS_SUCCESS;}
static NTSTATUS AgxwG14RecoveryReached(PAGXW_ADAPTER a,const char*ddi){(void)a;(void)ddi;g14_reached++;event("G14-ASC-RESTART");return STATUS_DEVICE_BUSY;}
#include "transaction-tdr.inc"
static void reset(AGXW_ADAPTER*a){memset(a,0,sizeof(*a));memset(&boot,0,sizeof(boot));vticks=0;clock100=1000000u;persists=0;queue_proofs=0;a->J813UnifiedResourcesReady=a->DisplayInitialized=a->J813NoGpuProducer=1;dcp_arm_deletes=0;agxw_lifecycle_init(&a->Lifecycle);events[0]=0;used=0;fail_stage=marker=unarmed=queue_busy=readback_busy=cpu_writes=display_stops=quiesces=0;}
static int start(AGXW_ADAPTER*a,int unified){DXGKRNL_INTERFACE i={sizeof(i),a};DXGK_START_INFO s={0};ULONG ns=99,nc=99;int r=AgxwG17BackendStart(a,&s,&i,&ns,&nc,unified);check(r==0?(ns==(unsigned)unified&&nc==(unsigned)unified):(ns==0&&nc==0),"only complete start publishes source counts");return r;}
static void save(const char*dir,const char*name,int status){char p[1024];snprintf(p,sizeof(p),"%s/%s.json",dir,name);FILE*f=fopen(p,"w");assert(f);fprintf(f,"{\"case\":\"%s\",\"status\":%d,\"trace\":\"%s\",\"checks\":%u,\"failures\":%u}\n",name,status,events,checks,failures);fclose(f);}
int main(int argc,char**argv){assert(argc==2);AGXW_ADAPTER a;int r;char name[64];
 reset(&a);check(start(&a,1)==0,"complete unified start");check(strstr(events,"pool gpu-boot params queues mailbox dcp-start caps poll")!=NULL&&!strstr(events,"prewarm")&&dcp_arm_deletes==0,"owning start order: no prewarm in the no-producer start (FP18), no DCP arm deleted on success");DXGK_DISPLAY_INFORMATION info={0};r=AgxwStopUnified(&a,1,0,&info);check(r==0&&info.Width==2560&&info.Height==1664&&info.Pitch==10240,"actual POST description on success");check(a.KmdWaits.waits[AGXW_KMD_WAIT_STOP_RETIRE]==1&&a.KmdWaits.timeouts[AGXW_KMD_WAIT_STOP_RETIRE]==0&&a.KmdWaits.max_us[AGXW_KMD_WAIT_STOP_RETIRE]==0u&&persists==1,"retirement already proven: the wait is counted at 0 us, no expiry, persisted once (stage B 3a)");check(a.PnpRetainedStop&&!a.Started&&a.Stopping&&a.G17PrimaryPool&&a.G17Session&&boot.retained_stop==2,"retained ownership after successful stop");check(a.Lifecycle.stop_boundary==AGXW_LIFECYCLE_BOUNDARY_DISPLAY_QUIESCED,"no DMA reclamation boundary");check(cpu_writes==4&&quiesces==1,"exact one stop sequence and POST transaction");check(agxw_lifecycle_begin_start(&a.Lifecycle)!=0,"retained one-boot owner refuses restart");int before=cpu_writes;check(AgxwStopUnified(&a,0,0,NULL)==0&&cpu_writes==before,"idempotent retained stop");save(argv[1],"unified-complete",r);
 for(int f=1;f<=8;f++){reset(&a);fail_stage=f;r=start(&a,1);check(r!=0&&!a.Started,"partial startup never publishes");check(dcp_arm_deletes==(f>=3?1:0),"FP23/FP24: DCP arms deleted once after the unified arm was consumed, kept on a refusal before it");if(f>=4)check(a.G17PrimaryPool!=NULL,"firmware-era pool retained");snprintf(name,sizeof(name),"start-failure-%d",f);save(argv[1],name,r);}
 reset(&a);marker=1;check(start(&a,1)!=0&&!a.G17PrimaryPool&&!a.G17Session,"used once-per-boot marker precedes hardware");check(dcp_arm_deletes==1,"FP23: marker refusal after the unified arm deletes the DCP arms");save(argv[1],"duplicate-marker",-1);
 /* BackendStart level only: an arm-absent start claims no marker and
    consumes nothing, and an armed start after it (same marker state) runs.
    This does NOT model boot 157's sequence: the real unarmed refusal is in
    the preflight, before BackendStart; Remove releasing the embedded
    inventory and a new device context are not modelled here. The evidence
    for that sequence is the power workflow (integration/j813-unified-power). */
 reset(&a);unarmed=1;r=start(&a,1);check(r!=0&&!marker&&!a.G17PrimaryPool&&!a.G17Session&&!a.Started&&dcp_arm_deletes==0&&!strstr(events,"marker"),"arm-absent start at BackendStart: no marker, no pool, no DCP arm deleted");
 unarmed=0;events[0]=0;used=0;r=start(&a,1);check(r==0&&a.Started&&marker==1&&strstr(events,"unified-arm marker pool")!=NULL,"armed start after an arm-absent start (BackendStart level) claims the marker once and starts");save(argv[1],"arm-absent-then-armed-backend",r);
 /* M4: both TDR DDIs on the unified owner, in every state, take the G17 handler: success,
    no ASC write, never the G14 recovery. Each state but the first two needs the guard. */
 {static const struct {const char*name;int session,mode,armed,res,poisoned;} st[]={
   {"live",1,2,1,1,0},{"poisoned-after-d3",1,2,1,1,1},{"no-session-failed-start-kept",0,2,1,1,0},
   {"no-session-poisoned",0,2,1,1,1},{"owner-predicate-false-arm-consumed",0,0,1,0,0},{"resources-only",0,0,0,1,0}};
  for(unsigned i=0;i<sizeof(st)/sizeof(st[0]);i++){char msg[200];reset(&a);a.G17Session=st[i].session?(void*)&boot:NULL;a.StartMode=st[i].mode;
   a.J813UnifiedArmConsumed=st[i].armed;a.J813UnifiedResourcesReady=st[i].res;a.CompletionPoisoned=a.MailboxPoisoned=a.PagingPoisoned=st[i].poisoned;
   g14_reached=g17_timeouts=0;r=AgxwResetFromTimeout((HANDLE)&a);int r2=AgxwRestartFromTimeout((HANDLE)&a);
   snprintf(msg,sizeof(msg),"M4 TDR %s: reset and restart report success through the G17 handler, no ASC write, no G14 recovery",st[i].name);
   check(r==0&&r2==0&&g17_timeouts==2&&g14_reached==0&&cpu_writes==0&&!strstr(events,"G14"),msg);snprintf(name,sizeof(name),"tdr-%s",st[i].name);save(argv[1],name,r2);}
  /* Contrast: an adapter with none of the unified facts reaches the sentinel, so the sentinel is live. */
  reset(&a);a.J813UnifiedResourcesReady=0;a.StartMode=0;g14_reached=0;(void)AgxwResetFromTimeout((HANDLE)&a);
  check(g14_reached==1,"contrast: an adapter with no unified fact takes the G14 path (the sentinel is reachable)");}
 reset(&a);check(start(&a,0)==0&&!a.G17PrimaryPool&&!a.DisplayStarted&&!strstr(events,"dcp-start"),"legacy G17R remains headless");check(dcp_arm_deletes==0&&strstr(events,"prewarm")!=NULL,"legacy G17R keeps its prewarm and never touches DCP arms");save(argv[1],"legacy-render-only",0);
 for(int f=9;f<=13;f++){reset(&a);check(start(&a,1)==0,"failure sweep starts live");fail_stage=f;r=AgxwStopUnified(&a,0,0,NULL);check(r!=0&&a.G17Session&&a.G17PrimaryPool&&!a.PnpRetainedStop,"stop failure retains owners without success");check(f==13||cpu_writes==0,"no ASC stop before drain proof");fail_stage=0;check(AgxwStopUnified(&a,0,0,NULL)==0,"same transaction retry completes");snprintf(name,sizeof(name),"stop-failure-%d",f);save(argv[1],name,r);}
 reset(&a);check(start(&a,1)==0,"pending queue starts live");queue_busy=1;r=AgxwStopUnified(&a,0,0,NULL);check(r!=0&&!cpu_writes&&!quiesces&&!a.Stopping&&a.SubmitStopping,"pending queue keeps service alive and display owned");check(a.KmdWaits.timeouts[AGXW_KMD_WAIT_STOP_RETIRE]==1&&a.KmdWaits.backstops[AGXW_KMD_WAIT_STOP_RETIRE]==0&&a.KmdWaits.timeout_us[AGXW_KMD_WAIT_STOP_RETIRE]>=10000000u&&a.KmdWaits.timeout_us[AGXW_KMD_WAIT_STOP_RETIRE]<=10001000u&&persists==1,"pending queue: the retirement wait expires at 10 s of interrupt time, recorded and persisted once (stage B 3a)");queue_busy=0;check(AgxwStopUnified(&a,0,0,NULL)==0,"retirement permits later stop");save(argv[1],"pending-queue",r);
 reset(&a);check(start(&a,1)==0,"readback case starts live");readback_busy=1;r=AgxwStopUnified(&a,0,0,NULL);check(r!=0&&boot.retained_stop==1&&!boot.running&&!boot.faulted&&!display_stops,"bad ASC readback retains without invented fault or display release");check(boot.trace.waits.timeouts[AGXW_G17_WAIT_RETAINED]==1&&boot.trace.waits.backstops[AGXW_G17_WAIT_RETAINED]==0&&boot.trace.waits.timeout_us[AGXW_G17_WAIT_RETAINED]>=2500000u&&boot.trace.waits.timeout_us[AGXW_G17_WAIT_RETAINED]<=2502000u,"ASC readback expires at 2.5 s of counter time, recorded once (stage B 1h)");before=cpu_writes;readback_busy=0;check(AgxwStopUnified(&a,0,0,NULL)==0&&cpu_writes==before&&quiesces==1,"retry reads same stop without new swap or stop writes");check(boot.trace.waits.waits[AGXW_G17_WAIT_RETAINED]==1&&boot.trace.waits.timeouts[AGXW_G17_WAIT_RETAINED]==1,"retry restarts its own deadline and records the completed readback (stage B 1h)");save(argv[1],"asc-readback",r);
 reset(&a);check(start(&a,1)==0,"busy case starts live");a.J813UnifiedStopBusy=1;before=(int)used;check(AgxwStopUnified(&a,0,0,NULL)!=0&&(int)used==before,"concurrent stop cannot mutate transaction");save(argv[1],"concurrent-stop",-1);
 printf("{\"result\":\"%s\",\"checks\":%u,\"failures\":%u}\n",failures?"FAIL":"PASS",checks,failures);return failures!=0;}
