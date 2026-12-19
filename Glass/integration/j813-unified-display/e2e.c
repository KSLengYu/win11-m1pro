/* SPDX-License-Identifier: MIT */
/* Actual Mu publisher -> AML resources -> actual KMD admission -> embedded
 * backend setter. OS/ADT/registry effects only are modeled; no hardware. */
#include "shim.h"
#include "agxw_unified_noprod.h"
static uint32_t chip=0x8142,board=0x24;
static bool missing,ram_overlap;
static uint64_t base[6]={0x20000000000ULL,0x20000100000ULL,0x20000200000ULL,
                         0x20000300000ULL,0x20000400000ULL,0x20000600000ULL};
static uint64_t size[6]={0x4000,0x4000,0x44000,0x4000,0x134000,0x130000};
static const char *names[]={"gfx-handoff","gpu-region","gfx-shared-region","gfx-shared-l2-region","gfx-data","gfx1-data"};
bool PcdAppleG17GpuProbe=true,PcdAppleJ813DisplayDevice=true,PcdAppleJ813UnifiedDisplay=true; /* allow gate */
/* /chosen marker aura,windows-unified-display-v1: 0 absent, 1 exactly 4 bytes LE 1,
 * 2 wrong length (3 bytes), 3 wrong value (2). */
static int marker_mode=1;static unsigned marker_warnings,marker_reads;
static uint8_t marker_bytes[4];struct aura_dt_node{int chosen;};static struct aura_dt_node chosen_node={1};
dt_node_t *dt_get(const char*n){return !strcmp(n,"/chosen")?&chosen_node:NULL;}
void *dt_prop(dt_node_t*node,const char*k,size_t*n){
 if(node!=&chosen_node||strcmp(k,"aura,windows-unified-display-v1")||marker_mode==0)return NULL;
 marker_reads++;uint32_t v=marker_mode==3?2u:1u;memcpy(marker_bytes,&v,4);*n=marker_mode==2?3u:4u;return marker_bytes;}
void aura_debug(unsigned level,const char*fmt,...){
 if((level&DEBUG_WARN)&&!strncmp(fmt,"Aura display: unified marker",28))marker_warnings++;}
static int map(UINTN*n,EFI_GCD_MEMORY_SPACE_DESCRIPTOR**p){*n=1;*p=calloc(1,sizeof(**p));(*p)->GcdMemoryType=EfiGcdMemoryTypeSystemMemory;(*p)->BaseAddress=ram_overlap?base[0]:0x30000000000ULL;(*p)->Length=0x10000;return 0;}
static EFI_DXE_SERVICES ds={map};EFI_DXE_SERVICES *gDS=&ds;
const void *dt_get_prop(const char *node,const char *name,size_t*n){
 *n=4;if(!strcmp(name,"chip-id"))return &chip;if(!strcmp(name,"board-id"))return &board;
 if(!strcmp(name,"compatible")){if(missing)return NULL;return "test";}
 if(strcmp(node,"/arm-io/sgx"))return NULL;
 for(unsigned i=0;i<6;i++){char v[64];snprintf(v,sizeof(v),"%s-base",names[i]);if(!strcmp(v,name)){*n=8;return base+i;}snprintf(v,sizeof(v),"%s-size",names[i]);if(!strcmp(v,name)){*n=8;return size+i;}}
 return NULL;
}
int AsciiSPrint(char*out,size_t n,const char*fmt,...){char f[128];size_t i;for(i=0;fmt[i]&&i+1<sizeof(f);i++)f[i]=(fmt[i]=='a'&&i&&fmt[i-1]=='%')?'s':fmt[i];f[i]=0;va_list v;va_start(v,fmt);int r=vsnprintf(out,n,f,v);va_end(v);return r;}
static unsigned get_info,reg_writes,setter_calls;
static CM_RESOURCE_LIST resources;
static unsigned char record[1024];static size_t record_size;
int KeGetCurrentIrql(void){return 0;}int AppleDisplayDirectOwnerActive(void){return 0;}
void RtlInitUnicodeString(UNICODE_STRING*u,const WCHAR*s){u->Buffer=(WCHAR*)s;size_t n=0;while(s[n])n++;u->Length=n*2;u->MaximumLength=u->Length+2;}
int RtlEqualUnicodeString(const UNICODE_STRING*a,const UNICODE_STRING*b,BOOLEAN ci){(void)ci;return a->Length==b->Length&&!memcmp(a->Buffer,b->Buffer,a->Length);}
NTSTATUS IoGetDeviceProperty(void*p,int k,ULONG cap,void*out,ULONG*n){(void)p;assert(k==DevicePropertyHardwareID);const WCHAR ids[]=L"ACPI\\AURA8171\0";*n=sizeof(ids);assert(cap>=*n);memcpy(out,ids,*n);return 0;}
NTSTATUS IoOpenDeviceRegistryKey(void*p,int t,int a,HANDLE*k){(void)p;(void)t;(void)a;*k=(void*)1;return 0;}
/* Stage E: V1 and V2 are separate values; the arms are read-only here. */
static unsigned char record2[256];static size_t record2_size;static unsigned reg_writes2,reg_deletes;
/* RESOURCE-WALK-FAILURES.md DG1: the walk's own record. */
static struct {ULONG magic,version,bytes;struct agxw_unified_walk_report report;} walk_record;static unsigned walk_writes;
static uint32_t arm_unified,arm_dcp;static bool parameters_key;static struct agxw_unified_admission_v2 v2_out;
static bool named(const UNICODE_STRING*u,const WCHAR*s){UNICODE_STRING x;RtlInitUnicodeString(&x,s);return RtlEqualUnicodeString(u,&x,0);}
NTSTATUS ZwSetValueKey(HANDLE k,UNICODE_STRING*n,int t,int type,void*v,ULONG bytes){(void)k;(void)t;assert(type==REG_BINARY);
 if(named(n,L"AgxwUnifiedAdmissionV2")){assert(bytes<=sizeof(record2));memcpy(record2,v,bytes);record2_size=bytes;reg_writes2++;return 0;}
 if(named(n,L"AgxwResourceWalkV1")){assert(bytes==sizeof(walk_record));memcpy(&walk_record,v,bytes);walk_writes++;return 0;}
 assert(named(n,L"AgxwUnifiedAdmissionV1")&&bytes<=sizeof(record));memcpy(record,v,bytes);record_size=bytes;reg_writes++;return 0;}
BOOLEAN AgxwReadDriverKeyDword(void*p,PCWSTR name,ULONG*v){(void)p;UNICODE_STRING u;RtlInitUnicodeString(&u,name);assert(named(&u,L"AgxwUnifiedArm"));if(!arm_unified)return 0;*v=arm_unified;return 1;}
NTSTATUS ZwOpenKey(HANDLE*k,ULONG access,OBJECT_ATTRIBUTES*o){assert(access==KEY_QUERY_VALUE&&o->RootDirectory==(void*)1&&named(o->ObjectName,L"Parameters"));if(!parameters_key)return STATUS_OBJECT_NAME_NOT_FOUND;*k=(void*)2;return 0;}
NTSTATUS ZwQueryValueKey(HANDLE k,UNICODE_STRING*n,int c,void*out,ULONG cap,ULONG*bytes){assert(k==(void*)2&&c==KeyValuePartialInformation&&named(n,L"DcpSessionArm"));
 if(!arm_dcp)return STATUS_OBJECT_NAME_NOT_FOUND;PKEY_VALUE_PARTIAL_INFORMATION i=out;*bytes=(ULONG)(offsetof(KEY_VALUE_PARTIAL_INFORMATION,Data)+4);assert(cap>=*bytes);i->Type=REG_DWORD;i->DataLength=4;memcpy(i->Data,&arm_dcp,4);return 0;}
NTSTATUS ZwDeleteValueKey(HANDLE k,UNICODE_STRING*n){(void)k;(void)n;reg_deletes++;return 0;}
NTSTATUS ZwFlushKey(HANDLE k){(void)k;return 0;}void ZwClose(HANDLE k){(void)k;}
PPHYSICAL_MEMORY_RANGE MmGetPhysicalMemoryRanges(void){PPHYSICAL_MEMORY_RANGE p=calloc(2,sizeof(*p));p[0].BaseAddress.QuadPart=ram_overlap?base[0]:0x30000000000ULL;p[0].NumberOfBytes.QuadPart=0x10000;return p;}
void ExFreePool(void*p){free(p);}int AgxwReadStartMode(void*p){(void)p;return 2;}
static NTSTATUS info(void*h,DXGK_DEVICE_INFO*i){(void)h;get_info++;i->TranslatedResourceList=&resources;return 0;}
static PAPPLE_DISPLAY_DEVICE AppleDisplayDirectEmbeddedDevice;
static volatile LONG AppleDisplayDirectEmbeddedClaimed;
static struct asi_direct_range AppleDisplayDirectEmbeddedMemory[ASI_DIRECT_RESOURCE_COUNT];
#include "setter.inc"
#include "g17.inc"
static uint8_t *load(const char*p,size_t*n){FILE*f=fopen(p,"rb");assert(f);fseek(f,0,SEEK_END);*n=ftell(f);rewind(f);uint8_t*b=malloc(*n);assert(fread(b,1,*n,f)==*n);fclose(f);return b;}
static bool admitted(uint8_t*b,size_t n){return AppleG17GpuTableAdmitted((void*)b,n)&&AppleJ813DisplayTableAdmitted((void*)b,n);}
static void descriptors(uint8_t*b,size_t n){resources.Count=1;resources.List[0].PartialResourceList.Count=0;for(size_t i=36;i+46<=n;i++)if(b[i]==0x8a&&b[i+1]==0x2b&&b[i+2]==0&&b[i+3]==0){unsigned x=resources.List[0].PartialResourceList.Count++;assert(x<17);CM_PARTIAL_RESOURCE_DESCRIPTOR*d=&resources.List[0].PartialResourceList.PartialDescriptors[x];d->Type=CmResourceTypeMemory;memcpy(&d->u.Memory.Start.QuadPart,b+i+14,8);uint64_t len;memcpy(&len,b+i+38,8);assert(len<=UINT32_MAX);d->u.Memory.Length=len;d->Flags=((b[i+5]>>1)&3)==1?0x20:0;i+=45;}}
/* Boot 158's real lists (fixtures/boot158): raw CM_RESOURCE_LIST bytes, 32 entries,
 * each memory entry followed by a device-private one. Expected ranges: the
 * coordinator's reading of the machine, in declared order (start, length, flags). */
static const uint64_t real_start[16]={0x580000000,0x582600000,0x582e00000,0x103fff30000,0x103fffb8000,0x103fff38000,
 0x103fff34000,0x1000249c000,0x100025d0000,0x284000000,0x286240000,0x286300000,0x286340000,0x2863ac000,0x286800000,0x382700000};
static const uint64_t real_length[16]={0x1000000,0x88000,0x88000,0x4000,0x4000,0x80000,0x4000,0x134000,0x130000,
 0xb1c000,0x10000,0xc000,0x20000,0x4000,0x800000,0x114000};
static void load_list(const char*dir,const char*name){char p[1024];snprintf(p,sizeof(p),"%s/%s",dir,name);size_t n;uint8_t*b=load(p,&n);
 assert(n<=sizeof(resources));memset(&resources,0,sizeof(resources));memcpy(&resources,b,n);free(b);}
/* Rebuild the real list from a pattern: M = the next real memory entry, P = a real private entry. */
static void pattern_list(const char*dir,const char*pattern){load_list(dir,"aura8171-translated.bin");
 CM_PARTIAL_RESOURCE_LIST*l=&resources.List[0].PartialResourceList;CM_PARTIAL_RESOURCE_DESCRIPTOR mem[16],priv=l->PartialDescriptors[1];unsigned m=0;
 for(unsigned i=0;i<l->Count;i++)if(l->PartialDescriptors[i].Type==CmResourceTypeMemory){assert(m<16);mem[m++]=l->PartialDescriptors[i];}
 assert(m==16&&priv.Type==CmResourceTypeDevicePrivate);unsigned k=0;m=0;
 for(const char*q=pattern;*q;q++){assert(k<72);l->PartialDescriptors[k++]=*q=='M'?mem[m++%16]:priv;}l->Count=k;}
int main(int argc,char**argv){assert(argc==6);size_t n[3];uint8_t*t[3];for(int i=0;i<3;i++)t[i]=load(argv[i+1],n+i);const char*c=argv[4];const char*fx=argv[5];
 /* Boot 158 cases: admitted ones and refused ones. */
 const bool fixture_good=!strcmp(c,"real-translated")||!strcmp(c,"real-raw")||!strcmp(c,"real-bootconfig")||
  !strcmp(c,"private-first")||!strcmp(c,"private-pair")||!strcmp(c,"private-last");
 const bool fixture_bad=!strcmp(c,"memory-15")||!strcmp(c,"memory-17")||!strcmp(c,"non-memory")||!strcmp(c,"memory-large")||
  !strcmp(c,"partial-65");
 marker_mode=!strcmp(c,"legacy")?0:!strcmp(c,"marker-length")?2:!strcmp(c,"marker-value")?3:1;
 const bool legacy=marker_mode!=1;
 if(!strcmp(c,"missing-dcp"))missing=true;if(!strcmp(c,"wrong-chip"))chip++;
 if(!strcmp(c,"reserved-ram"))ram_overlap=true;if(!strcmp(c,"reserved-overlap"))base[1]=base[0];
 if(!strcmp(c,"reserved-wrap"))base[0]=UINT64_MAX-0x3fff;
 if(!strcmp(c,"data-size"))size[4]+=0x4000;
 /* Stage E arms (read, never consumed, by the preflight). */
 const bool armed=!strncmp(c,"armed",5);
 if(armed){arm_unified=!strcmp(c,"armed-unknown")?1u:AGXW_UNIFIED_ARM;parameters_key=strcmp(c,"armed-no-parameters")!=0;
  arm_dcp=!strcmp(c,"armed-no-dcp")?0u:!strcmp(c,"armed-bad-dcp")?0x44313341u:0x44313342u;}
 bool a[3];for(int i=0;i<3;i++)a[i]=admitted(t[i],n[i]);
 bool malformed=!strcmp(c,"missing-dcp")||!strcmp(c,"wrong-chip")||!strcmp(c,"reserved-ram")||!strcmp(c,"reserved-overlap")||!strcmp(c,"reserved-wrap")||!strcmp(c,"data-size");
 /* Selection is latched: every table admission above read the marker once. */
 assert(marker_reads==(marker_mode==0?0u:1u));
 assert(marker_warnings==(marker_mode>=2?1u:0u));
 if(legacy){assert(a[0]&&a[1]&&!a[2]);}
 else if(malformed){assert(!a[0]&&!a[1]&&!a[2]);}
 else {assert(!a[0]&&!a[1]&&a[2]);descriptors(t[2],n[2]);assert(resources.List[0].PartialResourceList.Count==16);
 CM_PARTIAL_RESOURCE_DESCRIPTOR*d=resources.List[0].PartialResourceList.PartialDescriptors;
 bool bad=strcmp(c,"unified")&&strcmp(c,"duplicate-owner")&&!armed&&!fixture_good;
 if(fixture_good||fixture_bad){
  if(!strcmp(c,"real-translated"))load_list(fx,"aura8171-translated.bin");
  else if(!strcmp(c,"real-raw"))load_list(fx,"aura8171-raw.bin");
  else if(!strcmp(c,"real-bootconfig"))load_list(fx,"aura8171-bootconfig.bin");
  else if(!strcmp(c,"private-first"))pattern_list(fx,"PMMMMMMMMMMMMMMMM");
  else if(!strcmp(c,"private-pair"))pattern_list(fx,"MPPMMMMMMMMMMMMMMM");
  else if(!strcmp(c,"private-last"))pattern_list(fx,"MMMMMMMMMMMMMMMMP");
  else if(!strcmp(c,"memory-15"))pattern_list(fx,"MPMPMPMPMPMPMPMPMPMPMPMPMPMPMP");
  else if(!strcmp(c,"memory-17"))pattern_list(fx,"MPMPMPMPMPMPMPMPMPMPMPMPMPMPMPMPMP");
  else if(!strcmp(c,"partial-65"))pattern_list(fx,"MPMPMPMPMPMPMPMPMPMPMPMPMPMPMPMPPPPPPPPPPPPPPPPPPPPPPPPPPPPPPPPPP");
  else{load_list(fx,"aura8171-translated.bin");CM_PARTIAL_RESOURCE_DESCRIPTOR*x=resources.List[0].PartialResourceList.PartialDescriptors;
   if(!strcmp(c,"non-memory")){x[1].Type=CmResourceTypeInterrupt;}else{x[2].Type=CmResourceTypeMemoryLarge;}}
  assert(resources.Count==1);}
 if(!strcmp(c,"driver-extra"))resources.List[0].PartialResourceList.Count++;
 if(!strcmp(c,"driver-irq"))d[10].Type=2;
 if(!strcmp(c,"driver-flags"))d[3].Flags=0;
 if(!strcmp(c,"driver-dcp"))d[10].u.Memory.Start.QuadPart+=0x4000;
 if(!strcmp(c,"driver-reorder")){CM_PARTIAL_RESOURCE_DESCRIPTOR tmp=d[9];d[9]=d[10];d[10]=tmp;}
 if(!strcmp(c,"driver-ram"))ram_overlap=true;
 if(!strcmp(c,"driver-overlap"))d[4].u.Memory.Start=d[3].u.Memory.Start;
 AGXW_ADAPTER adapter={.PhysicalDeviceObject=(void*)1};DXGKRNL_INTERFACE dx={sizeof(dx),NULL,info};BOOLEAN handled=false;
 int r=AgxwUnifiedPreflight(&adapter,&dx,&handled);assert(handled&&get_info==1&&reg_writes==1&&record_size>24);
 /* V2 beside V1: one write each; the preflight never deletes an arm (FP24). */
 struct agxw_unified_admission_v2 v2;assert(reg_writes2==1&&record2_size==sizeof(v2)&&reg_deletes==0);memcpy(&v2,record2,sizeof(v2));v2_out=v2;
 assert(v2.magic==AGXW_UNIFIED_ADMISSION_V2_MAGIC&&v2.version==2u&&v2.bytes==sizeof(v2)&&v2.blocked_before==7u&&v2.status==((LONG*)record)[4]);
 assert(v2.unified_arm_seen==(bad?0u:arm_unified)&&v2.dcp_session_arm_seen==(bad||!parameters_key?0u:arm_dcp));
 /* With the no-producer gate linked, the two arms admit the full start with
    no GPU producer: success, J813NoGpuProducer set, every blocker admitted
    with its reason and the gate's version. Any other arm state refuses with
    all three blocked and leaves J813NoGpuProducer clear. */
 const bool full_arms=armed&&arm_unified==AGXW_UNIFIED_ARM&&parameters_key&&arm_dcp==0x44313342u;
 assert(adapter.J813NoGpuProducer==full_arms&&v2.mode==(full_arms?AGXW_UNIFIED_MODE_FULL_NO_PRODUCER:AGXW_UNIFIED_MODE_NONE));
 if(bad)assert(v2.refusal==AGXW_UNIFIED_REFUSE_RESOURCES&&v2.blocked_after==7u&&((ULONG*)record)[3]==7);
 else if(full_arms)assert(v2.refusal==0u&&v2.blocked_after==0u&&((ULONG*)record)[3]==0u&&v2.gpu_gate_version==AGXW_UNIFIED_NP_GATE_VERSION&&
  v2.reason[0]==AGXW_UNIFIED_REASON_PRIMARY_STANDARD_CPU&&v2.reason[1]==AGXW_UNIFIED_REASON_GPU_NO_PRODUCER&&v2.reason[2]==AGXW_UNIFIED_REASON_CADENCE_NOMINAL_LIMIT);
 else assert(v2.blocked_after==7u&&((ULONG*)record)[3]==7&&v2.reason[0]==AGXW_UNIFIED_REASON_NOT_IN_MODE&&v2.reason[1]==AGXW_UNIFIED_REASON_NOT_IN_MODE&&v2.reason[2]==AGXW_UNIFIED_REASON_NOT_IN_MODE&&
  v2.gpu_gate_version==0u&&v2.refusal==(!armed?AGXW_UNIFIED_REFUSE_NOT_ARMED:arm_unified!=AGXW_UNIFIED_ARM?AGXW_UNIFIED_REFUSE_UNKNOWN_MODE:AGXW_UNIFIED_REFUSE_DCP_ARM));
 /* RW1, RW2, RW10: the real list admits the 16 ranges in declared order, and the unarmed
    start reaches NOT_ARMED with the no-arm V1 and V2 images. */
 if(fixture_good){
  for(unsigned i=0;i<9;i++)assert(adapter.J813UnifiedResources.gpu[i].start==real_start[i]&&adapter.J813UnifiedResources.gpu[i].length==real_length[i]&&
   adapter.J813UnifiedResources.gpu[i].flags==(i>=3&&i<9?0x20u:0u));
  for(unsigned i=0;i<7;i++)assert(adapter.J813UnifiedResources.display[i].start==real_start[9+i]&&adapter.J813UnifiedResources.display[i].length==real_length[9+i]);
  assert(r==STATUS_NOT_SUPPORTED&&v2.bytes==60u&&v2.status==0&&v2.mode==AGXW_UNIFIED_MODE_NONE&&v2.blocked_before==7u&&v2.blocked_after==7u&&
   v2.refusal==AGXW_UNIFIED_REFUSE_NOT_ARMED&&v2.reason[0]==1u&&v2.reason[1]==1u&&v2.reason[2]==1u&&v2.resource_count==16u&&v2.gpu_gate_version==0u&&
   v2.unified_arm_seen==0u&&v2.dcp_session_arm_seen==0u);
  assert(((ULONG*)record)[3]==7u&&((LONG*)record)[4]==0&&((ULONG*)record)[5]==16u);
  /* End to end: the actual setter took the seven display ranges (its normalized copy). */
  assert(adapter.Display.EmbeddedResourceInventoryReady&&AppleDisplayDirectEmbeddedDevice==&adapter.Display);
  for(unsigned i=0;i<7;i++)assert(AppleDisplayDirectEmbeddedMemory[i].start==real_start[9+i]&&AppleDisplayDirectEmbeddedMemory[i].length==real_length[9+i]);}
 if(fixture_bad)assert(bad&&v2.refusal==AGXW_UNIFIED_REFUSE_RESOURCES&&v2.resource_count<=16u);
 /* DG1, DG2: the walk record carries the code and the raw figures. */
 if(fixture_good||fixture_bad){const struct agxw_unified_walk_report*w=&walk_record.report;
  assert(walk_writes==1&&walk_record.magic==0x5733314au&&walk_record.version==1u&&walk_record.bytes==44u&&w->full_lists==1u);
  if(fixture_good)assert(w->code==AGXW_UNIFIED_WALK_OK&&w->memory==16u&&w->other==0u&&w->first_bad_index==UINT32_MAX&&
   w->partials==resources.List[0].PartialResourceList.Count&&w->private_entries==w->partials-16u);
  if(!strcmp(c,"real-translated"))assert(w->partials==32u&&w->private_entries==16u);
  if(!strcmp(c,"memory-15"))assert(w->code==AGXW_UNIFIED_WALK_TOO_FEW&&w->memory==15u&&w->partials==30u);
  if(!strcmp(c,"memory-17"))assert(w->code==AGXW_UNIFIED_WALK_TOO_MANY&&w->memory==17u&&w->first_bad_index==32u);
  if(!strcmp(c,"non-memory"))assert(w->code==AGXW_UNIFIED_WALK_OTHER_TYPE&&w->first_bad_index==1u&&w->first_bad_type==2u);
  if(!strcmp(c,"memory-large"))assert(w->code==AGXW_UNIFIED_WALK_OTHER_TYPE&&w->first_bad_index==2u&&w->first_bad_type==7u);
  if(!strcmp(c,"partial-65"))assert(w->code==AGXW_UNIFIED_WALK_CAP&&w->partials==65u&&w->memory==0u);}
 if(bad){assert(r==STATUS_DEVICE_CONFIGURATION_ERROR&&!adapter.Display.EmbeddedResourceInventoryReady&&AppleDisplayDirectEmbeddedDevice==NULL);}
 else {assert(r==(full_arms?STATUS_SUCCESS:STATUS_NOT_SUPPORTED)&&adapter.Display.EmbeddedResourceInventoryReady&&AppleDisplayDirectEmbeddedDevice==&adapter.Display&&((LONG*)record)[4]==0);
 assert(adapter.J813UnifiedResourcesReady);
 if(!strcmp(c,"unified")){
  static const struct agxw_hardware_profile j813={.id=AGXW_PROFILE_J813},g14={.id=AGXW_PROFILE_G14};
  struct agxw_g17_platform cached={0};unsigned queries=get_info;
  adapter.StartMode=AGXW_START_MODE_FULL;adapter.HardwareProfile=&j813;
  assert(AgxwIsUnifiedOwner(&adapter)&&!AgxwUsesAgx3Backend(&adapter));
  /* Corrupt the live callback result after admission: startup must use the
     immutable snapshot and must not invoke that callback again. */
  uint64_t live=d[0].u.Memory.Start.QuadPart;d[0].u.Memory.Start.QuadPart=1;
  assert(AgxwG17AdmitUnifiedResources(&cached,&adapter)==0&&get_info==queries);
  assert(cached.resources.count==9&&cached.resources.base[0]==live);
  for(unsigned i=0;i<AGXW_G17_REGIONS;i++)assert(cached.config.regions[i].physical==adapter.J813UnifiedResources.gpu[i+3].start);
  struct agxw_g17_platform legacy={0};assert(AgxwG17AdmitResources(&legacy,&dx,sizeof(dx))==STATUS_DEVICE_CONFIGURATION_ERROR);
  d[0].u.Memory.Start.QuadPart=live;resources.List[0].PartialResourceList.Count=9;
  assert(AgxwG17AdmitResources(&legacy,&dx,sizeof(dx))==0);
  assert(!memcmp(cached.resources.base,legacy.resources.base,sizeof(cached.resources.base)));
  resources.List[0].PartialResourceList.Count=16;
  adapter.G17Session=(void*)1;assert(AgxwUsesAgx3Backend(&adapter)&&!AgxwIsG17Render(&adapter));
  assert(AgxwG17AdmitUnifiedResources(&cached,&adapter)==STATUS_INVALID_DEVICE_STATE);
  adapter.G17Session=NULL;adapter.Started=true;assert(AgxwG17AdmitUnifiedResources(&cached,&adapter)==STATUS_INVALID_DEVICE_STATE);adapter.Started=false;
  adapter.HardwareProfile=&g14;assert(!AgxwIsUnifiedOwner(&adapter)&&AgxwG17AdmitUnifiedResources(&cached,&adapter)==STATUS_INVALID_DEVICE_STATE);adapter.HardwareProfile=&j813;
  adapter.J813UnifiedResourcesReady=false;adapter.G17Session=(void*)1;assert(!AgxwUsesAgx3Backend(&adapter));
  adapter.StartMode=AGXW_START_MODE_G17_RENDER;assert(AgxwUsesAgx3Backend(&adapter)&&AgxwIsG17Render(&adapter));
  adapter.StartMode=AGXW_START_MODE_FULL;adapter.G17Session=NULL;adapter.J813UnifiedResourcesReady=true;
  adapter.J813UnifiedResources.gpu[0].start=1;assert(AgxwG17AdmitUnifiedResources(&cached,&adapter)==STATUS_DEVICE_CONFIGURATION_ERROR);adapter.J813UnifiedResources.gpu[0].start=live;
  queries=get_info;assert(AgxwUnifiedPreflight(&adapter,&dx,&handled)==STATUS_INVALID_DEVICE_STATE&&get_info==queries);
 }

 if(!strcmp(c,"duplicate-owner")){AGXW_ADAPTER other={.PhysicalDeviceObject=(void*)2};r=AgxwUnifiedPreflight(&other,&dx,&handled);assert(r==STATUS_INVALID_DEVICE_STATE&&!other.Display.EmbeddedResourceInventoryReady&&AppleDisplayDirectEmbeddedDevice==&adapter.Display);}}
 }
 if(walk_writes){printf("{\"walk_hex\":\"");for(size_t i=0;i<sizeof(walk_record);i++)printf("%02x",((const unsigned char*)&walk_record)[i]);printf("\"}\n");}
 printf("{\"case\":\"%s\",\"result\":\"PASS\",\"v2\":{\"refusal\":%u,\"blocked_after\":%u,\"reasons\":[%u,%u,%u]},\"marker\":%d,\"marker_warnings\":%u,\"published\":[%d,%d,%d],\"dxgk_queries\":%u,\"adapter_started\":false,\"hardware\":false}\n",c,v2_out.refusal,v2_out.blocked_after,v2_out.reason[0],v2_out.reason[1],v2_out.reason[2],marker_mode,marker_warnings,a[0],a[1],a[2],get_info);
 for(int i=0;i<3;i++)free(t[i]);return 0;}
