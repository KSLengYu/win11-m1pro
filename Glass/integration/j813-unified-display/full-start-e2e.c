/* SPDX-License-Identifier: MIT */
/* Stage E: the FULL unified start with no GPU producer (FULL-NO-PRODUCER-
 * FAILURES.md). Actual bodies: AgxwG17BackendStart (unified), the no-producer
 * gate AgxwUnifiedNoProducerRefuse, the admission core agxw_unified_admission.c and
 * the lifecycle. OS/DDI, registry arms, firmware and display effects modeled
 * (prefix derived from transaction-e2e.c). */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "agxw_agx3_boot.h"
#include "agxw_lifecycle.h"
#include "agxw_kmd_wait.h"
#include "agxw_unified_admission.h"
#include "agxw_unified_noprod.h"
struct agxw_submit_private; /* opaque here: the gate reads its bytes */
typedef int32_t NTSTATUS; typedef int BOOLEAN; typedef uint32_t ULONG; typedef ULONG *PULONG;
typedef int32_t LONG; typedef int64_t LONGLONG; typedef void VOID; typedef unsigned char UCHAR;
typedef ULONG D3DDDI_VIDEO_PRESENT_TARGET_ID; typedef uint16_t USHORT; typedef uint32_t UINT;
#define TRUE 1
#define FALSE 0
#define PASSIVE_LEVEL 0
#define KernelMode 0
#define STATUS_SUCCESS 0
#define STATUS_DEVICE_BUSY (-1)
#define STATUS_INVALID_DEVICE_STATE (-2)
#define STATUS_PNP_REBOOT_REQUIRED (-3)
#define STATUS_DEVICE_NOT_READY (-8)
#define STATUS_ACCESS_DENIED (-9)
#define STATUS_GRAPHICS_INVALID_FREQUENCY (-10)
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
 BOOLEAN HardwarePrepared,FirmwareBooted,G17PrimaryWriteContract,PnpRetainedStop;
 void *G17Session,*G17PrimaryPool; int DeviceLock,StartMode,StartPolicy;
 struct profile profile; struct {ULONG reported_va_bits;} Probe;
 DXGKRNL_INTERFACE DxgkInterface; ULONG DxgkInterfaceSize; DXGK_START_INFO DxgkStartInfo;
 struct display Display;struct agxw_lifecycle_state Lifecycle;
 LONG SubmitStopping,SubmitInFlight,TdrDeferredAbandon,TdrDmaQuiesced,CompletionPoisoned;
 LONG MailboxPoisoned,PagingPoisoned,LifecycleRestartStage,LifecycleRestartStatus,J813UnifiedStopBusy;
 ULONG J813UnifiedStopStage;
 struct agxw_kmd_wait_record KmdWaits;
 BOOLEAN J813NoGpuProducer; BOOLEAN J813UnifiedArmConsumed, J813UnifiedShown, J813UnifiedKept; LONG J813NoProducerRefused[AGXW_UNIFIED_NP_KINDS]; ULONG J813NoProducerReserved;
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
static BOOLEAN AgxwIsUnifiedOwner(PAGXW_ADAPTER a){return a&&a->J813UnifiedResourcesReady&&a->StartMode==2;}
static int AgxwSelectHardwareProfile(PAGXW_ADAPTER a){a->profile.uat.l0_bit=42;return effect(1,"profile");}
static struct profile *AgxwHardwareProfile(PAGXW_ADAPTER a){return &a->profile;}
static int agxw_start_policy_for_mode(int m,int*p){*p=m;return 0;}
/* Registry arms (FP23-FP25): driver key AgxwUnifiedArm, Parameters\DcpSessionArm and
 * Parameters\DcpProbeArm; 0 = absent. */
static uint32_t reg_unified,reg_session,reg_probe;
#define AGXW_G17_STATUS_NOT_ARMED STATUS_DEVICE_NOT_READY
#define AGXW_G17_STATUS_ARM_STUCK STATUS_ACCESS_DENIED
/* AgxwG17ConsumeStartArm's contract (G17.c): NOT_ARMED = nothing consumed;
 * ARM_STUCK = the delete was attempted and not proven; SUCCESS = deleted. */
static NTSTATUS AgxwG17ConsumeStartArm(PAGXW_ADAPTER a,const wchar_t*name,ULONG expected){(void)a;(void)name;event("unified-arm");if(reg_unified!=expected)return AGXW_G17_STATUS_NOT_ARMED;reg_unified=0;return fail_stage==2?AGXW_G17_STATUS_ARM_STUCK:STATUS_SUCCESS;}
static void AgxwUnifiedDeleteDcpArms(PAGXW_ADAPTER a){(void)a;event("dcp-arms-deleted");reg_session=reg_probe=0;}
/* M1 ruling 6: the image and PDO pin taken at the unified arm's consumption (modelled). */
static unsigned pins;
static void AgxwUnifiedPinImageUntilReboot(PAGXW_ADAPTER a){(void)a;pins++;event("pin");}
static int AgxwG17ConsumeRenderArm(PAGXW_ADAPTER a){(void)a;return effect(2,"render-arm");}
static int AgxwClaimStartDeviceMarker(void){event("marker");return marker;}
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
static int AppleDisplayLibraryStartDevice(struct display*d,DXGK_START_INFO*s,DXGKRNL_INTERFACE*i,PULONG sources,PULONG children){(void)s;(void)i;reg_session=reg_probe=0;/* the display core consumes its arms first */int r=effect(6,"dcp-start");if(!r){d->Started=1;*sources=fail_stage==7?0:1;*children=1;}return r;}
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
/* The DDI journal (existing layout): the gate's recorded reason. */
static unsigned journal_count;static USHORT journal_reason;static LONG journal_status;static ULONG journal_where;
#include <wchar.h>
static void AgxwG17RenderJournal(PAGXW_ADAPTER a,USHORT d,USHORT r,LONG s,ULONG w,ULONGLONG x){(void)a;(void)d;(void)x;journal_count++;journal_reason=r;journal_status=s;journal_where=w;}
#include "full-start-kmd.inc"

#define DCP_ARM UINT32_C(0x44313348) /* 'D13H', one of the display core's accepted session arms */
static void reset(AGXW_ADAPTER*a){memset(a,0,sizeof(*a));a->J813UnifiedResourcesReady=a->DisplayInitialized=1;agxw_lifecycle_init(&a->Lifecycle);events[0]=0;used=0;pins=0;fail_stage=marker=0;
 reg_unified=AGXW_UNIFIED_ARM;reg_session=DCP_ARM;reg_probe=DCP_ARM;journal_count=0;
 /* What the preflight's admission sets for an armed H1 (FP8: its only writer). */
 a->J813NoGpuProducer=1;}
static int start(AGXW_ADAPTER*a,ULONG*ns,ULONG*nc){DXGKRNL_INTERFACE i={sizeof(i),a};DXGK_START_INFO s={0};*ns=*nc=99;return AgxwG17BackendStart(a,&s,&i,ns,nc,1);}
static void save(const char*dir,const char*name,int status){char p[1024];snprintf(p,sizeof(p),"%s/%s.json",dir,name);FILE*f=fopen(p,"w");assert(f);fprintf(f,"{\"case\":\"%s\",\"status\":%d,\"trace\":\"%s\",\"arms_left\":[%u,%u,%u],\"checks\":%u,\"failures\":%u}\n",name,status,events,reg_unified!=0,reg_session!=0,reg_probe!=0,checks,failures);fclose(f);}
int main(int argc,char**argv){assert(argc==2);AGXW_ADAPTER a;ULONG ns,nc;int r;char name[64];struct agxw_unified_arms in;struct agxw_unified_admission adm;
 /* ---- Admission: one decision per blocker (FP1-FP6). ---- */
 memset(&in,0,sizeof(in));check(agxw_unified_admit(&in,&adm)==AGXW_UNIFIED_MODE_NONE&&adm.refusal==AGXW_UNIFIED_REFUSE_NOT_ARMED&&adm.blocked_before==7u&&adm.blocked_after==7u,"unarmed: mode none, blocked 7 -> 7 (refused as today)");
 in.unified_arm=0x4a313344u;in.dcp_session_arm=DCP_ARM;check(agxw_unified_admit(&in,&adm)==AGXW_UNIFIED_MODE_NONE&&adm.refusal==AGXW_UNIFIED_REFUSE_UNKNOWN_MODE&&adm.blocked_after==7u,"another value in the unified arm: unknown mode, refused");
 in.unified_arm=AGXW_UNIFIED_ARM;in.dcp_session_arm=0;check(agxw_unified_admit(&in,&adm)==AGXW_UNIFIED_MODE_NONE&&adm.refusal==AGXW_UNIFIED_REFUSE_DCP_ARM&&adm.blocked_after==7u,"J13U without the DCP session arm: refused before any arm is consumed");
 in.dcp_session_arm=0x12345678u;check(agxw_unified_admit(&in,&adm)==AGXW_UNIFIED_MODE_NONE&&adm.refusal==AGXW_UNIFIED_REFUSE_DCP_ARM,"a DCP session arm the display core would not accept: refused");
 in.dcp_session_arm=DCP_ARM;check(agxw_unified_admit(&in,&adm)==AGXW_UNIFIED_MODE_FULL_NO_PRODUCER&&adm.blocked_before==7u&&adm.blocked_after==0u&&adm.refusal==0u,"armed: full-no-producer, blocked 7 -> 0");
 check(adm.reason[0]==AGXW_UNIFIED_REASON_PRIMARY_STANDARD_CPU&&adm.reason[1]==AGXW_UNIFIED_REASON_GPU_NO_PRODUCER&&adm.gpu_gate_version==AGXW_UNIFIED_NP_GATE_VERSION&&adm.reason[2]==AGXW_UNIFIED_REASON_CADENCE_NOMINAL_LIMIT,"one recorded reason per blocker: standard CPU primary, no GPU producer, nominal cadence as an accepted limit");
 {uint32_t reason=0;check(agxw_unified_admit_primary(AGXW_UNIFIED_MODE_NONE,&reason)==0&&agxw_unified_admit_gpu_lease(AGXW_UNIFIED_MODE_NONE,&reason,&(uint32_t){1})==0&&agxw_unified_admit_cadence(AGXW_UNIFIED_MODE_NONE,&reason)==0,"no blocker is admitted outside the full-no-producer mode");}
 {struct agxw_unified_admission_v2 v2;agxw_unified_admission_v2_fill(&adm,0,16u,&in,&v2);check(v2.magic==AGXW_UNIFIED_ADMISSION_V2_MAGIC&&v2.version==2u&&v2.bytes==sizeof(v2)&&v2.mode==AGXW_UNIFIED_MODE_FULL_NO_PRODUCER&&v2.blocked_before==7u&&v2.blocked_after==0u&&v2.reason[2]==AGXW_UNIFIED_REASON_CADENCE_NOMINAL_LIMIT&&v2.unified_arm_seen==AGXW_UNIFIED_ARM&&v2.dcp_session_arm_seen==DCP_ARM&&v2.gpu_gate_version==AGXW_UNIFIED_NP_GATE_VERSION,"V2 record: mode, masks before and after, one reason per blocker, the arm values read (not consumed)");{char p[1024];snprintf(p,sizeof(p),"%s/admission-v2.bin",argv[1]);FILE*f=fopen(p,"wb");assert(f&&sizeof(v2)==60u);fwrite(&v2,sizeof(v2),1,f);fclose(f);}}
 /* ---- Cadence (FP20-FP21). ---- */
 check(agxw_unified_cadence_matches(166667u,60000u)&&agxw_unified_cadence_matches(166666u,60000u)&&agxw_unified_cadence_matches(83333u,120000u)&&agxw_unified_cadence_matches(166834u,59940u),"nominal interval equals the mode refresh (60, 120, 59.94 Hz, one 100 ns step of rounding)");
 check(!agxw_unified_cadence_matches(166669u,60000u)&&!agxw_unified_cadence_matches(83333u,60000u)&&!agxw_unified_cadence_matches(0u,60000u)&&!agxw_unified_cadence_matches(166667u,0u),"a nominal interval that is not the mode's refresh is refused");
 /* ---- Start: armed H1 (FP14, FP18, FP23). ---- */
 reset(&a);r=start(&a,&ns,&nc);check(r==0&&ns==1&&nc==1&&a.Started,"full start publishes 1 source and 1 child");
 check(strstr(events,"profile unified-arm pin marker pool gpu-boot params queues mailbox dcp-start caps poll")!=NULL&&!strstr(events,"prewarm"),"order: arm (pinned at consumption), marker, pool, GPU firmware, render init, mailbox, display, caps, poll; no prewarm in the no-producer state");
 check(!reg_unified&&!reg_session&&!reg_probe,"pass: all three one-shot arms gone");check(pins==1&&a.J813UnifiedArmConsumed,"the consumed arm pins the image once (ruling 6)");save(argv[1],"start",r);
 /* ---- The gate: every kind refused with a recorded reason (FP15). ---- */
 {uint8_t render[8]={0},compute[8]={1,0},other[8]={7,0},priv[32]={0};NTSTATUS g;
  priv[0]=6;priv[28]=1;/* v6 with one primary-write range */
  g=AgxwUnifiedNoProducerRefuse(&a,render,8u,NULL,0u,1u);check(g==STATUS_NOT_SUPPORTED&&a.J813NoProducerRefused[AGXW_UNIFIED_NP_RENDER]==1&&journal_count==1&&journal_reason==AGXW_G17_REASON_NO_PRODUCER&&(journal_where&AGXW_UNIFIED_NP_WHERE_STATE_SET),"render submit refused, counted, journaled with NO_PRODUCER and the recorded state");
  g=AgxwUnifiedNoProducerRefuse(&a,compute,8u,NULL,0u,2u);check(g==STATUS_NOT_SUPPORTED&&a.J813NoProducerRefused[AGXW_UNIFIED_NP_COMPUTE]==1&&journal_count==2,"compute submit refused, counted, journaled");
  g=AgxwUnifiedNoProducerRefuse(&a,render,8u,(const struct agxw_submit_private*)(const void*)priv,32u,3u);check(g==STATUS_NOT_SUPPORTED&&a.J813NoProducerRefused[AGXW_UNIFIED_NP_GPU_WRITE]==1&&a.J813NoProducerRefused[AGXW_UNIFIED_NP_RENDER]==2&&(journal_where&0x100u),"v6 primary-write declaration refused and counted as a GPU-write declaration");
  g=AgxwUnifiedNoProducerRefuse(&a,other,8u,NULL,0u,4u);check(g==STATUS_NOT_SUPPORTED&&a.J813NoProducerRefused[AGXW_UNIFIED_NP_OTHER]==1,"any other command refused");
  g=AgxwUnifiedNoProducerRefuse(&a,NULL,0u,NULL,0u,5u);check(g==STATUS_NOT_SUPPORTED&&a.J813NoProducerRefused[AGXW_UNIFIED_NP_OTHER]==2,"an empty command refused");
  /* Fail safe: the owner decides, not the flag; a FALSE flag never opens the gate. */
  a.J813NoGpuProducer=0;g=AgxwUnifiedNoProducerRefuse(&a,render,8u,NULL,0u,6u);check(g==STATUS_NOT_SUPPORTED&&journal_count==6&&!(journal_where&AGXW_UNIFIED_NP_WHERE_STATE_SET),"unified owner with the state flag clear: still refused, journaled without the state bit");
  a.J813NoGpuProducer=1;a.StartMode=AGXW_START_MODE_G17_RENDER;g=AgxwUnifiedNoProducerRefuse(&a,render,8u,NULL,0u,7u);check(g==STATUS_SUCCESS&&journal_count==6,"not the unified owner: the gate passes work on unchanged (render-only adapters)");a.StartMode=AGXW_START_MODE_FULL;}
 /* ---- Refusals before the arm: nothing consumed (FP3, FP24). ---- */
 reset(&a);fail_stage=1;r=start(&a,&ns,&nc);check(r!=0&&reg_unified&&reg_session&&reg_probe&&!strstr(events,"unified-arm"),"failure before the arm consumes nothing");save(argv[1],"before-arm",r);
 reset(&a);reg_unified=0;r=start(&a,&ns,&nc);check(r!=0&&reg_session&&reg_probe&&!strstr(events,"marker")&&!strstr(events,"pool")&&!pins,"unarmed start: refused at the arm, DCP arms intact, no marker, pool or pin");save(argv[1],"unarmed",r);
 reset(&a);a.J813NoGpuProducer=0;r=start(&a,&ns,&nc);check(r!=0&&reg_unified&&reg_session&&!strstr(events,"profile"),"no admitted mode: the unified start refuses before anything");save(argv[1],"not-admitted",r);
 /* ---- Every failure after the arm leaves no arm set (FP23). ---- */
 {const int stages[]={2,3,4,5,6,7,8};const char*names[]={"arm-consumed","pool","gpu-boot","render-init","display","sources","caps"};
  for(unsigned k=0;k<sizeof(stages)/sizeof(stages[0]);k++){reset(&a);fail_stage=stages[k];r=start(&a,&ns,&nc);
   check(r!=0&&!a.Started&&ns==0&&nc==0,"a failed start never publishes");
   check(!reg_unified&&!reg_session&&!reg_probe,"a failure after the unified arm leaves none of the three arms set");
   check(!strstr(events,"prewarm"),"no prewarm on any path");
   snprintf(name,sizeof(name),"failure-%s",names[k]);save(argv[1],name,r);}}
 reset(&a);marker=1;r=start(&a,&ns,&nc);check(r!=0&&!reg_unified&&!reg_session&&!reg_probe&&!strstr(events,"pool"),"marker already claimed: refused after the arm, every arm gone, no pool");save(argv[1],"marker",r);
 printf("{\"result\":\"%s\",\"checks\":%u,\"failures\":%u}\n",failures?"FAIL":"PASS",checks,failures);return failures!=0;}
