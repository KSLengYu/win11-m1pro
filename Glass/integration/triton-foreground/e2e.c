/* SPDX-License-Identifier: MIT */
/* Actual selected DDI bodies + guard execute above this boundary.
 * Backend COM/Vulkan and outer construction/destruction are modeled explicitly. */
static unsigned checks;
static void check(bool ok,const char *why){if(!ok){fprintf(stderr,"FAIL %s\n",why);abort();}printf("PASS %s\n",why);checks++;}
static atomic_uint aborted,processed;
static _Thread_local bool callback_reentry;
static pthread_t foreground_thread;
static void *processing_worker(void *owner){TritonDdiScope s={0};assert(tritonDdiEnter(owner,&s));tritonDdiLeave(&s);return NULL;}
static void abort_create(const void *owner){Device *d=(Device*)owner;d->marker=0;atomic_fetch_add(&aborted,1);}
static void runtime_process(const void *owner){
    assert(pthread_equal(pthread_self(),foreground_thread));
    assert(!callback_reentry);callback_reentry=true;
    TritonDdiScope nested={0};assert(tritonDdiEnter(owner,&nested));nested.progress=true;
    tritonDdiLeave(&nested);
    pthread_t t;assert(!pthread_create(&t,NULL,processing_worker,(void*)owner));assert(!pthread_join(t,NULL));
    atomic_fetch_add(&processed,1);callback_reentry=false;
}
static bool construct(Device *d,Context *c,bool fail){
    TRITON_DDI_CREATE_SCOPE(d,abort_create,runtime_process,return false);
    memset(d,0,sizeof(*d));d->pCtx1=c;d->pDev1=d;d->marker=123;
    if(fail)return false;
    TRITON_DDI_CREATE_COMMIT();return true;
}
static atomic_uint destroyed;
static void destroy(Device *d){TRITON_DDI_DESTROY_SCOPE(d,return);d->marker=0;atomic_fetch_add(&destroyed,1);}
static void *construct_other(void *opaque){TritonDdiScope s={0};return (void*)(uintptr_t)tritonDdiEnter(opaque,&s);}
static void construction_lifecycle(void){
    Device d={0};Context c={0};foreground_thread=pthread_self();
    atomic_store(&init_fail,1);check(!construct(&d,&c,false)&&d.marker==0,"control init failure touches no private state");
    check(!construct(&d,&c,true)&&d.marker==0&&atomic_load(&aborted)==1,"construction failure invokes abort before guard disposal");
    check(construct(&d,&c,false),"successful construction commits admission");
    d.marker=987;check(!construct(&d,&c,false)&&d.marker==987,"duplicate construction refuses before private memset");
    destroy(&d);check(d.marker==0,"normal destruction runs synchronously");
    check(construct(&d,&c,false),"same private address reusable only after completed close");destroy(&d);
    TritonDdiScope starting={0};check(tritonDdiCreate(&d,&starting,abort_create,NULL),"private construction begins");
    pthread_t t;pthread_create(&t,NULL,construct_other,&d);void *result;pthread_join(t,&result);
    check(result==NULL,"unpublished construction refuses other thread admission");tritonDdiLeave(&starting);
    Device slots[65]={0};Context contexts[65]={0};
    for(unsigned i=0;i<64;i++)assert(construct(&slots[i],&contexts[i],false));
    check(!construct(&slots[64],&contexts[64],false),"bounded control capacity refuses without overwrite");
    for(unsigned i=0;i<64;i++)destroy(&slots[i]);
}
typedef struct ViewRun {Device *d;TRITON_RESOURCE *r;TRITON_RTVIEW views[80];} ViewRun;
static void *create_views(void *opaque){ViewRun *v=opaque;D3D10DDIARG_CREATERENDERTARGETVIEW a={.hDrvResource={v->r},.ResourceDimension=D3D10DDIRESOURCE_TEXTURE2D};for(unsigned i=0;i<80;i++)tritonCreateRenderTargetView((D3D10DDI_HDEVICE){v->d},&a,(D3D10DDI_HRENDERTARGETVIEW){&v->views[i]},(D3D10DDI_HRTRENDERTARGETVIEW){0});return NULL;}
static void *destroy_views(void *opaque){ViewRun *v=opaque;for(unsigned i=0;i<80;i++)tritonDestroyRenderTargetView((D3D10DDI_HDEVICE){v->d},(D3D10DDI_HRENDERTARGETVIEW){&v->views[i]});return NULL;}
static void *rotate_views(void *opaque){ViewRun *v=opaque;for(unsigned i=0;i<80;i++){TRITON_DDI_GUARD(v->d,return NULL);Backend *old=v->r->pResource;v->r->pResource=backend_create();assert(tritonResourceRecreateViews(v->d,v->r)==S_OK);backend_release(old);}return NULL;}
static void view_lifecycle(void){
    Device d={0};Context c={0};assert(construct(&d,&c,false));TRITON_RESOURCE r={.pResource=backend_create(),.ArraySize=1,.SampleDesc={1}};
    ViewRun a={.d=&d,.r=&r},b={.d=&d,.r=&r};pthread_t t,u,w;
    atomic_store(&backend_gate_enabled,true);pthread_create(&t,NULL,create_views,&a);while(!atomic_load(&backend_gate_entered))Sleep(1);pthread_create(&u,NULL,create_views,&b);
    ULONGLONG deadline=GetTickCount64()+5000;for(;;){bool queued=false;AcquireSRWLockExclusive(&registry_lock);for(unsigned i=0;i<64;i++)if(controls[i].owner==&d&&InterlockedCompareExchange(&controls[i].active,0,0)==2)queued=true;ReleaseSRWLockExclusive(&registry_lock);if(queued)break;assert(GetTickCount64()<deadline);Sleep(1);}
    check(atomic_load(&backend_gate_entries)==1,"second actual RTV create cannot enter backend while first callback is blocked");
    atomic_store(&backend_gate_release,true);pthread_join(t,NULL);pthread_join(u,NULL);atomic_store(&backend_gate_enabled,false);
    unsigned count=0;for(TRITON_VIEWLINK *p=r.pViewList;p;p=p->pNext){assert(*p->ppPrev==p);count++;}
    check(count==160,"concurrent actual RTV creation preserves all intrusive links");
    pthread_create(&w,NULL,rotate_views,&a);pthread_create(&t,NULL,destroy_views,&a);pthread_create(&u,NULL,destroy_views,&b);
    pthread_join(t,NULL);pthread_join(u,NULL);pthread_join(w,NULL);
    check(r.pViewList==NULL,"rotate/recreate versus concurrent actual destroys preserves list ownership");
    check(atomic_load(&backend_objects)==1,"all replaced and destroyed backend views released exactly once");
    create_views(&a);destroy_views(&a);check(!r.pViewList,"same private view addresses can be reused after destroy");
    backend_release(r.pResource);destroy(&d);
}
typedef struct ShaderRun {Device *d;TRITON_SHADER shaders[80];} ShaderRun;
static void *create_shaders(void *opaque){ShaderRun *s=opaque;UINT code[]={0,2};for(unsigned i=0;i<80;i++)tritonCreateVertexShader((D3D10DDI_HDEVICE){s->d},code,(D3D10DDI_HSHADER){&s->shaders[i]},(D3D10DDI_HRTSHADER){0},NULL);return NULL;}
static void shader_lifecycle(void){
    Device d={0};Context c={0};assert(construct(&d,&c,false));ShaderRun a={.d=&d},b={.d=&d};pthread_t t,u;
    pthread_create(&t,NULL,create_shaders,&a);pthread_create(&u,NULL,create_shaders,&b);pthread_join(t,NULL);pthread_join(u,NULL);
    bool cookies[161]={0};for(unsigned i=0;i<80;i++){assert(a.shaders[i].cookie<=160&&!cookies[a.shaders[i].cookie]);cookies[a.shaders[i].cookie]=true;assert(b.shaders[i].cookie<=160&&!cookies[b.shaders[i].cookie]);cookies[b.shaders[i].cookie]=true;}
    check(d.nextShaderCookie==160,"actual concurrent shader create assigns unique cookies");
    TRITON_ELEMENTLAYOUT layout={.pLayout=backend_create(),.pReconVS=backend_create(),.pElements=malloc(16),.NumElements=1};
    d.pCurrentVS=&a.shaders[0];d.pCurrentLayout=&layout;d.pBoundReconVS=layout.pReconVS;c.vs=layout.pReconVS;c.layout=layout.pLayout;
    tritonDestroyElementLayout((D3D10DDI_HDEVICE){&d},(D3D10DDI_HELEMENTLAYOUT){&layout});
    check(!d.pCurrentLayout&&!d.pBoundReconVS&&!c.layout&&c.vs==a.shaders[0].u.pVS,"actual layout destroy clears weak binding and restores native shader");
    d.pBoundReconVS=b.shaders[0].u.pVS;c.vs=d.pBoundReconVS;
    tritonDestroyShader((D3D10DDI_HDEVICE){&d},(D3D10DDI_HSHADER){&a.shaders[0]});
    check(!d.pCurrentVS&&!d.pBoundReconVS&&!c.vs,"actual current shader destroy clears all weak shader bindings");
    uint64_t old=a.shaders[0].cookie;UINT code[]={0,2};tritonCreateVertexShader((D3D10DDI_HDEVICE){&d},code,(D3D10DDI_HSHADER){&a.shaders[0]},(D3D10DDI_HRTSHADER){0},NULL);
    check(a.shaders[0].cookie>old&&!d.pCurrentVS,"reused shader private address has new cookie and is not implicitly bound");
    for(unsigned i=0;i<80;i++){tritonDestroyShader((D3D10DDI_HDEVICE){&d},(D3D10DDI_HSHADER){&a.shaders[i]});tritonDestroyShader((D3D10DDI_HDEVICE){&d},(D3D10DDI_HSHADER){&b.shaders[i]});}
    destroy(&d);
}
static atomic_bool held,release_held,close_started,close_finished,worker_done;
static void event_ownership(void){
    Device d={0};HANDLE events[TRITON_PRESENT_EVENT_POOL];
    for(unsigned i=0;i<TRITON_PRESENT_EVENT_POOL;i++)events[i]=tritonPresentTakeEventLocked(&d);
    check(!tritonPresentTakeEventLocked(&d)&&last_error==ERROR_NOT_ENOUGH_MEMORY,"checked-out events count toward capacity before a nested present can arm overflow");
    for(unsigned i=0;i<TRITON_PRESENT_EVENT_POOL;i++)tritonPresentReturnEventLocked(&d,events[i],TRUE);
    check(!tritonPresentTakeEventLocked(&d)&&d.presentEventCount==TRITON_PRESENT_EVENT_POOL,"full armed pool refuses extra allocation without dropping ownership");
    events[2]->signaled=true;HANDLE reused=tritonPresentTakeEventLocked(&d);check(reused==events[2]&&d.presentEventCount==TRITON_PRESENT_EVENT_POOL,"completed armed event is reused without changing total ownership");
    tritonPresentReturnEventLocked(&d,reused,FALSE);check(d.presentEventCount==d.presentEventPoolCount,"all checked-out events return before final device cleanup");
    for(unsigned i=0;i<d.presentEventPoolCount;i++)CloseHandle(d.presentEventPool[i]);
    check(!event_live&&event_created==event_closed,"bounded pool handles close once after modeled backend completion");
}
static Device waiting_device;
static void *holder(void *unused){(void)unused;TRITON_DDI_GUARD(&waiting_device,return NULL);atomic_store(&held,true);while(!atomic_load(&release_held))Sleep(1);return NULL;}
static void *queued(void *unused){(void)unused;TRITON_DDI_GUARD(&waiting_device,return NULL);waiting_device.marker++;return NULL;}
static void *closer(void *unused){(void)unused;atomic_store(&close_started,true);destroy(&waiting_device);atomic_store(&close_finished,true);return NULL;}
static void *backend_worker(void *unused){(void)unused;atomic_store(&worker_done,true);return NULL;}
static void admission_and_runtime(void){
    Context c={0};assert(construct(&waiting_device,&c,false));pthread_t t,u,v,w;
    pthread_create(&t,NULL,holder,NULL);while(!atomic_load(&held))Sleep(1);
    pthread_create(&u,NULL,queued,NULL);for(;;){bool ready=false;AcquireSRWLockExclusive(&registry_lock);for(unsigned i=0;i<64;i++)if(controls[i].owner==&waiting_device&&InterlockedCompareExchange(&controls[i].active,0,0)==2)ready=true;ReleaseSRWLockExclusive(&registry_lock);if(ready)break;Sleep(1);}
    pthread_create(&v,NULL,closer,NULL);for(;;){bool closed=false;AcquireSRWLockExclusive(&registry_lock);for(unsigned i=0;i<64;i++)if(controls[i].owner==&waiting_device&&controls[i].closing)closed=true;ReleaseSRWLockExclusive(&registry_lock);if(closed)break;Sleep(1);}
    check(!atomic_load(&close_finished),"close cannot return while active and queued foreground calls exist");
    TritonDdiScope rejected={0};check(!tritonDdiEnter(&waiting_device,&rejected),"closed admission rejects new calls before private access");
    pthread_create(&w,NULL,backend_worker,NULL);pthread_join(w,NULL);check(atomic_load(&worker_done),"modeled backend thread has no foreground serializer dependency (not a runtime callback proof)");
    atomic_store(&release_held,true);pthread_join(t,NULL);pthread_join(u,NULL);pthread_join(v,NULL);check(atomic_load(&close_finished),"queued call unwinds before synchronous final cleanup returns");
    Device d={0};assert(construct(&d,&c,false));foreground_thread=pthread_self();Sleep(2);
    {TRITON_DDI_GUARD(&d,abort());TRITON_DDI_PROGRESS();}
    check(atomic_load(&processed)==1,"amortized processing stays on caller while same-thread and joined other-thread child admission complete");destroy(&d);
}
int main(int argc,char **argv){
    if(argc>1&&!strcmp(argv[1],"invalid-reentry")){Device d={0};Context c={0};assert(construct(&d,&c,false));TRITON_DDI_GUARD(&d,abort());destroy(&d);fprintf(stderr,"UNSAFE returned from invalid destructive reentry\n");return 2;}
    construction_lifecycle();view_lifecycle();shader_lifecycle();event_ownership();admission_and_runtime();
    check(!atomic_load(&backend_objects),"all modeled backend references released before final return");
    check(atomic_load(&controls_created)==atomic_load(&controls_deleted),"every successful control initialization disposed exactly once");
    printf("CHECKS %u\n",checks);return 0;
}
