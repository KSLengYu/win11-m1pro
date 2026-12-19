/* SPDX-License-Identifier: MIT */
#include "actual.h"
static unsigned checks;
#define CHECK(c,s) do{if(!(c)){fprintf(stderr,"FAIL %s\n",s);exit(1);}printf("PASS %s\n",s);checks++;}while(0)
static ALLOC make(bool primary,unsigned id){ALLOC a={0};a.Adapter=&adapter;a.Width=2560;a.Height=1664;a.Format=D3DDDIFMT_A8R8G8B8;a.Plan.flags=AGXW_ALLOC_SHAREABLE|(primary?AGXW_ALLOC_PRIMARY:AGXW_ALLOC_WRITEBACK);a.Plan.cpu_visible=a.Plan.shareable=1;a.Plan.primary=primary;a.Plan.cached=!primary;a.Plan.allocation_size=17039360;a.ShadowPageCount=1040;a.source_base=0x80000000ull+(uint64_t)id*0x4000000;a.mapped=true;a.source_bytes=calloc(1,a.Plan.allocation_size);assert(a.source_bytes);model_register(a.source_base,a.Plan.allocation_size,a.source_bytes);return a;}
static void bind(ALLOC*a){for(SIZE_T i=0;i<a->ShadowPageCount;i++){PAGXW_ALLOCATION_FALLBACK_RECORD r=&a->FallbackRecords[i];r->State=2;r->Page.bound=1;r->Page.source_count=4;r->Alias.CacheType=MmWriteCombined;r->Alias.Mdl->cpu=a->source_bytes+i*16384;for(int j=0;j<4;j++){r->Page.source_pa[j]=a->source_base+i*16384+j*4096;r->Alias.Mdl->pfns[j]=r->Page.source_pa[j]/4096;}r->Lookup.Allocation=a;r->Lookup.Record=r;r->Lookup.PageIndex=i;r->Lookup.Generation=i+1;r->Lookup.PhysicalAddress=r->Backing.PhysicalPages[0];}}
static unsigned char snapshot_byte(AGXW_DISPLAY_PHYSICAL_REFERENCE*r,SIZE_T i){AGXW_G17_PRIMARY_POOL*p=adapter.G17PrimaryPool;AGXW_STANDARD_SNAPSHOT*s=r->Record;return ((unsigned char*)p->Cpu[s->First+i/16384])[i%16384];}
static void release(AGXW_DISPLAY_PHYSICAL_REFERENCE*r,SIZE_T n){AgxwDereferenceDisplayPhysicalPagesLocked(&adapter,r,n);}
int main(void){
 adapter.G17PrimaryWriteContract=true;cpu_boot.running=true;cpu_state.Boot=&cpu_boot;
 CHECK(AgxwG17InitializePrimaryPool(&adapter)==0,"actual bounded NC pool initialized before publication");
 ALLOC a[3],shadow=make(false,4),reverse=make(false,5);
 for(int i=0;i<3;i++){a[i]=make(true,i+1);CHECK(AgxwG17StandardPrimaryPlanValid(&a[i].Plan),"standard public PRIMARY SHAREABLE CPU role accepted without NO_CPU_MAP");CHECK(AgxwMemoryFallbackRecordsProvision(&adapter,1040,&a[i],false,true,1,&a[i].FallbackRecords)==0,"three panel GPU mirrors provision from same bounded pool");CHECK(AgxwStandardSnapshotsReserve(&adapter,1040)==0,"two adapter snapshots reserve once and reuse across owners");bind(&a[i]);}
 AGXW_G17_PRIMARY_POOL*p=adapter.G17PrimaryPool;CHECK(p->Leased==5200&&chunk_calls==32,"triple primary plus two shared snapshots consume five panels not nine");
 CHECK(AgxwStandardSnapshotsReserve(&adapter,1041)!=0&&p->Leased==5200,"larger live snapshot mode refuses without resizing pool");
 RECT rect={0,0,2560,1664};AGXW_DISPLAY_ALLOCATION_VIEW view={0};
 memset(shadow.source_bytes,0x34,shadow.Plan.allocation_size);locked=1;
 CHECK(AgxwStandardCddLocked(&adapter,&shadow,&a[0],&rect,1,&rect,&rect,0,false,&view)==0&&view.Allocation==&a[0]&&!memcmp(shadow.source_bytes,a[0].source_bytes,shadow.Plan.allocation_size),"actual shadow to primary copies full CPU-visible surface and returns display lease");a[0].DisplayReferenceCount--;view.Allocation=NULL;
 AGXW_DISPLAY_PHYSICAL_REFERENCE *r1=calloc(1040,sizeof(*r1)),*r2=calloc(1040,sizeof(*r2)),*r3=calloc(1040,sizeof(*r3));SIZE_T n=0;
 CHECK(AgxwStandardSnapshotAcquireLocked(&adapter,&a[0],a[0].Plan.allocation_size,r1,1040,&n)==0&&n==1040,"first standard snapshot acquires exact retained owner pages");
 AGXW_DISPLAY_PHYSICAL_REFERENCE stale=r1[0];memset(shadow.source_bytes,0,shadow.Plan.allocation_size);
 CHECK(AgxwStandardCddLocked(&adapter,&shadow,&a[0],&rect,1,&rect,&rect,0,false,&view)==0&&a[0].source_bytes[0]==0&&snapshot_byte(r1,17039359)==0x34,"zero CPU overwrite leaves held DCP snapshot byte exact");a[0].DisplayReferenceCount--;view.Allocation=NULL;
 CHECK(AgxwStandardSnapshotAcquireLocked(&adapter,&a[0],a[0].Plan.allocation_size,r2,1040,&n)==0&&r2[0].Record!=r1[0].Record&&snapshot_byte(r2,17039359)==0,"same allocation's second present uses other immutable generation");
 CHECK(AgxwStandardSnapshotAcquireLocked(&adapter,&a[1],a[1].Plan.allocation_size,r3,1040,&n)!=0&&snapshot_byte(r1,0)==0x34,"two held frames refuse third without touching current pixels");
 release(r1,1040);CHECK(a[0].DisplayReferenceCount==1,"genuine predecessor unmap releases only predecessor owner lease");
 memset(a[1].source_bytes,0x71,a[1].Plan.allocation_size);
 CHECK(AgxwStandardSnapshotAcquireLocked(&adapter,&a[1],a[1].Plan.allocation_size,r3,1040,&n)==0&&snapshot_byte(r3,17039359)==0x71,"third present reuses retired slot for a different exact primary owner");
 LONG refs=((AGXW_STANDARD_SNAPSHOT*)r3[0].Record)->References;release(&stale,1);CHECK(stale.Retained&&((AGXW_STANDARD_SNAPSHOT*)r3[0].Record)->References==refs,"old generation release cannot decrement recycled owner");
 AGXW_DISPLAY_PHYSICAL_REFERENCE duplicate=r3[0];release(r3,1);release(&duplicate,1);CHECK(duplicate.Retained&&((AGXW_STANDARD_SNAPSHOT*)r3[1].Record)->References==refs-1,"duplicate page release cannot consume another page lease");release(r3+1,1039);release(r2,1040);
 CHECK(a[0].DisplayReferenceCount==0&&a[1].DisplayReferenceCount==0,"all immutable snapshot owners close exactly once");
 AGXW_PRIMARY_WRITE_SET*set=ExAllocatePool2(0,sizeof(*set),1);set->Count=set->Capacity=1;set->Pages[0].Reference.Allocation=&a[0];set->Pages[0].Reference.PageIndex=0;set->Pages[0].PhysicalAddress=a[0].FallbackRecords[0].Backing.PhysicalPages[0];set->Pages[0].VirtualAddress=set->Pages[0].PhysicalAddress;set->Pages[0].Write=true;a[0].SubmissionReferenceCount=a[0].PrimaryWriteReferenceCount=1;
 memset(a[0].source_bytes,0x45,a[0].Plan.allocation_size);
 CHECK(AgxwPrimaryWritesValidateLocked(&adapter,set,true)==0&&((unsigned char*)a[0].FallbackRecords[1039].Backing.CpuAddress)[16383]==0x45,"actual v6 publication copies exact live CPU source into GPU mirror");AgxwPrimaryWritesPublishedLocked(set);
 CHECK(a[0].StandardGpuActive&&AgxwStandardBackingMutationReadyLocked(&adapter,&a[0])!=0,"published GPU ownership blocks source aperture replacement");
 CHECK(AgxwStandardCddLocked(&adapter,&a[0],&reverse,&rect,1,&rect,&rect,0,false,&view)!=0,"primary to shadow waits for GPU ownership closure");
 for(SIZE_T i=0;i<1040;i++)memset(a[0].FallbackRecords[i].Backing.CpuAddress,0x96,16384);
 CHECK(AgxwPrimaryWritesCompleteLocked(&adapter,&set)==0&&set==NULL&&!a[0].StandardGpuActive&&a[0].source_bytes[17039359]==0x96,"genuine modeled retirement enters actual v6 copyout before releasing ownership");
 CHECK(AgxwStandardCddLocked(&adapter,&a[0],&reverse,&rect,1,&rect,&rect,0,false,&view)==0&&!view.Allocation&&reverse.source_bytes[17039359]==0x96,"reverse primary to shadow sees GPU result and returns no display flip lease");
 a[0].mapped=false;CHECK(AgxwStandardNativeReadyLocked(&adapter,&a[0])!=0&&AgxwStandardSnapshotAcquireLocked(&adapter,&a[0],a[0].Plan.allocation_size,r1,1040,&n)!=0,"unmapped CPU source refuses GPU and snapshot reads");a[0].mapped=true;
 RECT bad={0,0,2561,1664};CHECK(AgxwStandardCddLocked(&adapter,&shadow,&a[0],&bad,1,&rect,&rect,0,false,&view)!=0&&a[0].source_bytes[0]==0x96,"bad later geometry refuses before writes");
 fail_copy=1;CHECK(AgxwStandardCddLocked(&adapter,&shadow,&a[0],&rect,1,&rect,&rect,0,false,&view)!=0&&a[0].PrimaryCpuWriteFailed&&!a[0].PrimaryCpuWriteActive,"partial CPU copy poisons allocation without claiming complete frame");fail_copy=0;CHECK(AgxwStandardSnapshotAcquireLocked(&adapter,&a[0],a[0].Plan.allocation_size,r1,1040,&n)!=0,"poisoned content cannot become a DCP snapshot");
 locked=0;for(int i=0;i<3;i++){AgxwMemoryFallbackRecordsDestroy(a[i].FallbackRecords,1040,1);free(a[i].source_bytes);}free(shadow.source_bytes);free(reverse.source_bytes);free(r1);free(r2);free(r3);CHECK(p->Leased==2080,"retired primary destruction retains only adapter snapshot capacity");
 for(int i=0;i<32;i++)MmFreeContiguousMemorySpecifyCache(p->Raw[i],AGXW_G17_PRIMARY_CHUNK_BYTES,MmNonCached);ExFreePoolWithTag(p,0);CHECK(!meta_live&&!chunk_live,"modeled session teardown releases all host allocations");printf("WORKFLOW PASS checks=%u hardware=false\n",checks);return 0;
}
