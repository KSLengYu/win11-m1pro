/* SPDX-License-Identifier: MIT */
static atomic_bool submit_entered,release_submit,cpu_entered,signal_cpu;
static atomic_uint callback_active,callback_max,submit_calls,destroy_calls;
static volatile LONG alive=1,flights;
static unsigned owner;
static agx_kmt_handle token;
static void check(bool ok,const char *s){if(!ok){fprintf(stderr,"FAIL %s\n",s);abort();}printf("PASS %s\n",s);}
static void callback_begin(void){unsigned n=atomic_fetch_add(&callback_active,1)+1;unsigned max=atomic_load(&callback_max);while(n>max&&!atomic_compare_exchange_weak(&callback_max,&max,n)){};assert(n==1);assert(host_lock_depth==0);}
static agx_kmt_status submit_cb(void *dev,const struct agxw_ddi_submitcommand *a){assert(dev==&owner&&a->BroadcastContext[0]==(void*)0x1234);callback_begin();atomic_fetch_add(&submit_calls,1);atomic_store(&submit_entered,true);while(!atomic_load(&release_submit))Sleep(1);atomic_store(&signal_cpu,true);atomic_fetch_sub(&callback_active,1);return 0;}
static agx_kmt_status destroy_cb(void *dev,const struct agxw_ddi_destroycontext *a){assert(dev==&owner&&a->hContext==(void*)0x1234);callback_begin();atomic_fetch_add(&destroy_calls,1);atomic_fetch_sub(&callback_active,1);return 0;}
static agx_kmt_status cpu_cb(void *dev,const struct agxw_ddi_waitsyncfromcpu *a){(void)a;assert(dev==&owner);atomic_store(&cpu_entered,true);while(!atomic_load(&signal_cpu))Sleep(1);return 0;}
static struct agx_kmt_submitcommand submission(void){struct agx_kmt_submitcommand a={0};a.BroadcastContextCount=1;a.BroadcastContext[0]=token;return a;}
static void *submit_worker(void *unused){(void)unused;struct agx_kmt_submitcommand a=submission();assert(bt_sc_0(&a)==0);return NULL;}
static void *destroy_worker(void *unused){(void)unused;struct agx_kmt_destroycontext a={.hContext=token};assert(bt_dc_0(&a)==0);return NULL;}
static void *foreground_wait(void *unused){(void)unused;TRITON_DDI_GUARD(&owner,abort());struct agx_kmt_waitsyncfromcpu a={0};assert(bt_wcpu_0(&a)==0);return NULL;}
static void wait_local_calls(LONG n){uint64_t deadline=GetTickCount64()+5000;while(InterlockedCompareExchange(&g_local_calls[0],0,0)<n){assert(GetTickCount64()<deadline);Sleep(1);}}
int main(void){
 struct agxw_ddi_devicecallbacks cb={0};cb.pfnSubmitCommandCb=submit_cb;cb.pfnDestroyContextCb=destroy_cb;cb.pfnWaitForSynchronizationObjectFromCpuCb=cpu_cb;
 assert(agxw_bridge_provider_alloc(&g_registry,&cb,&owner)==0);struct agxw_bridge_provider_core *p=&g_registry.prov[0];p->alive=&alive;p->alive_value=1;p->in_flight=&flights;
 assert(InitializeCriticalSectionEx(&g_context_gate[0],0,0));assert(!pthread_mutex_init(&g_ctx_lock[0],NULL));assert(!pthread_mutex_init(&g_diag_lock[0],NULL));token=agxw_bridge_ctx_alloc(p,(void*)0x1234);assert(token);
 pthread_t a,b;pthread_create(&a,NULL,submit_worker,NULL);while(!atomic_load(&submit_entered))Sleep(1);pthread_create(&b,NULL,submit_worker,NULL);wait_local_calls(2);while(atomic_load(&gate_attempts)<2)Sleep(1);
 check(atomic_load(&submit_calls)==1,"second actual submit is admitted but cannot overlap same HCONTEXT callback");
 atomic_store(&release_submit,true);pthread_join(a,NULL);pthread_join(b,NULL);check(atomic_load(&submit_calls)==2&&atomic_load(&callback_max)==1,"both actual submits complete serially");
 atomic_store(&release_submit,false);atomic_store(&submit_entered,false);pthread_create(&a,NULL,submit_worker,NULL);while(!atomic_load(&submit_entered))Sleep(1);pthread_create(&b,NULL,destroy_worker,NULL);wait_local_calls(2);
 check(!atomic_load(&destroy_calls),"context destruction waits for complete admitted submission");atomic_store(&release_submit,true);pthread_join(a,NULL);pthread_join(b,NULL);
 struct agx_kmt_submitcommand after=submission();check(bt_sc_0(&after)==AGXW_STATUS_INVALID_PARAMETER,"submission after destroy refuses token before runtime callback");
 check(atomic_load(&destroy_calls)==1&&!agxw_bridge_ctx_lookup(p,token),"destroy retires translated token once inside operation gate");
 token=agxw_bridge_ctx_alloc(p,(void*)0x1234);assert(token);TritonDdiScope construction={0};assert(tritonDdiCreate(&owner,&construction,NULL,NULL));construction.committed=true;tritonDdiLeave(&construction);
 atomic_store(&signal_cpu,false);pthread_create(&a,NULL,foreground_wait,NULL);while(!atomic_load(&cpu_entered))Sleep(1);pthread_create(&b,NULL,submit_worker,NULL);pthread_join(b,NULL);pthread_join(a,NULL);
 check(atomic_load(&signal_cpu),"actual background Submit callback completes foreground-held actual CPU wait without taking foreground or CPU-wait context lock");
 void *closed=tritonDdiCloseBegin(&owner);tritonDdiCloseEnd(closed);
 struct agx_kmt_destroycontext last={.hContext=token};assert(bt_dc_0(&last)==0);
 check(!flights&&!g_local_calls[0]&&!g_local_depth[0],"runtime and whole-thunk leases drain after callback bookkeeping");
 consumer_close(0);DeleteCriticalSection(&g_context_gate[0]);agxw_bridge_provider_free(&g_registry,0);
 check(!g_registry.prov[0].in_use,"context/provider storage disposed only after admitted calls end");return 0;
}
