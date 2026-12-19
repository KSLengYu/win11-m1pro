/* SPDX-License-Identifier: MIT */
#include "provision-actual.h"
static unsigned checks;
#define CHECK(c,s) do{if(!(c)){fprintf(stderr,"FAIL %s\n",s);exit(1);}printf("PASS %s\n",s);checks++;}while(0)
#include "provision-flip.h"
#include "provision-copy.h"
static void reset(void){assert(!chunk_live&&!meta_live);memset(&adapter,0,sizeof(adapter));adapter.G17PrimaryWriteContract=true;chunk_calls=meta_calls=fail_chunk=fail_meta=bad_physical=0;irql=0;profile=AGXW_PROFILE_J813;}
static ALLOC owner(void){ALLOC a={0};a.Plan.primary=a.Plan.direct_scanout=a.Plan.shareable=1;return a;}
int main(void){
 for(int i=1;i<=32;i++){reset();fail_chunk=i;CHECK(AgxwG17InitializePrimaryPool(&adapter)!=0&&!adapter.G17PrimaryPool&&!chunk_live&&!meta_live,"every unpublished chunk failure unwinds all real allocations");}
 reset();bad_physical=17;CHECK(AgxwG17InitializePrimaryPool(&adapter)!=0&&!adapter.G17PrimaryPool&&!chunk_live&&!meta_live,"out-of-range actual physical address unwinds whole pool");
 reset();fail_meta=1;CHECK(AgxwG17InitializePrimaryPool(&adapter)!=0&&!adapter.G17PrimaryPool&&!chunk_calls&&!meta_live,"pool metadata failure leaves no chunks or ready pointer");fail_meta=0;adapter.Started=true;CHECK(AgxwG17InitializePrimaryPool(&adapter)!=0&&chunk_calls==0,"published adapter refuses provisioning");adapter.Started=false;profile=0;CHECK(AgxwG17InitializePrimaryPool(&adapter)!=0&&chunk_calls==0,"foreign profile refuses provisioning");profile=AGXW_PROFILE_J813;irql=2;CHECK(AgxwG17InitializePrimaryPool(&adapter)!=0&&chunk_calls==0,"nonpassive provisioning refuses");irql=0;adapter.G17PrimaryWriteContract=false;CHECK(AgxwG17InitializePrimaryPool(&adapter)!=0&&chunk_calls==0,"closed mode refuses provisioning");adapter.G17PrimaryWriteContract=true;
 CHECK(AgxwG17InitializePrimaryPool(&adapter)==0&&chunk_calls==32&&chunk_live==32,"preprovision complete128MiB noncached pool");AGXW_G17_PRIMARY_POOL*p=adapter.G17PrimaryPool;int savedmeta=meta_live;
 CHECK(AgxwG17InitializePrimaryPool(&adapter)!=0&&chunk_calls==32,"duplicate pool refuses without allocation");
 ALLOC a[8];
 for(int i=1;i<=5;i++){ALLOC a=owner();PAGXW_ALLOCATION_FALLBACK_RECORD r=NULL;fail_meta=meta_calls+i;CHECK(AgxwMemoryFallbackRecordsProvision(&adapter,1040,&a,false,true,1,&r)!=0&&!r&&p->Leased==0&&meta_live==savedmeta,"every surface metadata failure unwinds before publication");fail_meta=0;}
 PAGXW_ALLOCATION_FALLBACK_RECORD r[8]={0};
 for(int i=0;i<7;i++){a[i]=owner();CHECK(AgxwMemoryFallbackRecordsProvision(&adapter,1040,&a[i],false,true,1,&r[i])==0,"real standard panel record provisioning leases1040pages");for(unsigned k=0;k<1040;k++){assert(r[i][k].Allocation==&a[i]&&r[i][k].PageIndex==k&&r[i][k].Backing.CacheType==MmNonCached);uint64_t pa=r[i][k].Backing.PhysicalPages[0];assert(pa==p->Physical[i*1040+k]);for(unsigned j=0;j<4;j++)assert(r[i][k].Backing.Mdl->pfns[j]==(pa+j*4096)/4096);memset(r[i][k].Backing.CpuAddress,0xa5,16384);}}
 cpu_workflow(a,r);
 a[7]=owner();CHECK(AgxwMemoryFallbackRecordsProvision(&adapter,1040,&a[7],false,true,1,&r[7])!=0&&!r[7]&&p->Leased==7280&&chunk_calls==32,"eighth native panel refuses capacity without runtime physical allocation");
 a[0].SubmissionReferenceCount=1;bug_expected=1;if(!setjmp(bug)){AgxwMemoryFallbackRecordsDestroy(r[0],1040,1);assert(0);}bug_expected=0;CHECK(p->Leased==7280&&r[0][0].Backing.Mdl!=NULL&&r[0][1039].Backing.Mdl!=NULL,"GPU retained allocation refuses release before any metadata mutation");a[0].SubmissionReferenceCount=0;
 r[0][1039].DisplayReferenceCount=1;bug_expected=1;if(!setjmp(bug)){AgxwMemoryFallbackRecordsDestroy(r[0],1040,1);assert(0);}bug_expected=0;CHECK(p->Leased==7280&&r[0][0].Backing.Mdl!=NULL,"late DCP page lease refuses whole release before first page mutation");r[0][1039].DisplayReferenceCount=0;
 uint64_t pa=r[2][0].Backing.PhysicalPages[0];AgxwMemoryFallbackRecordsDestroy(r[2],1040,1);r[2]=NULL;CHECK(p->Leased==6240,"retired surface returns only its bounded lease");CHECK(AgxwMemoryFallbackRecordsProvision(&adapter,1040,&a[2],false,true,1,&r[2])==0&&r[2][0].Backing.PhysicalPages[0]==pa,"surface churn reuses released backing without new Mm allocation");bool zero=true;for(unsigned k=0;k<1040;k++)for(unsigned j=0;j<16384;j++)zero&=((unsigned char*)r[2][k].Backing.CpuAddress)[j]==0;CHECK(zero&&chunk_calls==32,"reused surface bytes zero before new owner publication");
 ALLOC bad=owner();bad.Plan.cpu_visible=1;CHECK(!AgxwG17PrimaryPlanValid(&bad.Plan),"CPU visible primary refused");bad=owner();bad.Plan.cached=1;CHECK(!AgxwG17PrimaryPlanValid(&bad.Plan),"cached primary refused");bad=owner();bad.Plan.adopt_content=1;CHECK(!AgxwG17PrimaryPlanValid(&bad.Plan),"adopted primary refused");
 for(int i=0;i<7;i++)AgxwMemoryFallbackRecordsDestroy(r[i],1040,1);CHECK(p->Leased==0&&meta_live==savedmeta&&chunk_live==32,"all retired owners released while physical session pool remains owned");
 /* Model shutdown only: production intentionally retains successful session. */
 for(int i=0;i<32;i++)MmFreeContiguousMemorySpecifyCache(p->Raw[i],AGXW_G17_PRIMARY_CHUNK_BYTES,MmNonCached);ExFreePoolWithTag(p,0);CHECK(!meta_live&&!chunk_live,"model disposes unpublished host allocation boundary after workflow");
 printf("WORKFLOW PASS checks=%u hardware=false\n",checks);return 0;
}
