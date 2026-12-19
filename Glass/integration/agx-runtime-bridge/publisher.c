/* SPDX-License-Identifier: MIT */
static unsigned checks, callback_count;
static void check(bool ok,const char *name){checks++;printf("%s %s\n",ok?"PASS":"FAIL",name);fflush(stdout);if(!ok)exit(1);}
static agx_kmt_status adapter_query(agxw_ddi_handle h,const struct agxw_ddi_queryadapterinfo *q){(void)h;(void)q;return 0;}
static AuroraGpuBridge acquire_bridge(void){AuroraGpuBridge b={.struct_size=sizeof(b),.abi_version=AURORA_GPU_BRIDGE_ABI_VERSION};check(AuroraGpuBridgeAcquireSingleActive(&b)==1,"unique provider acquired");return b;}
static atomic_bool callback_started, callback_release, revoke_done;
static atomic_bool callback_returned, bookkeeping_release, consumer_close_done;
static struct agxw_bridge_provider_core consumer;
static struct TRITON_DEVICE *retiring_device;
static agx_kmt_status blocking_callback(void *h){assert(host_lock_depth==0 && h==retiring_device->hRTDevice.handle);callback_count++;atomic_store(&callback_started,true);while(!atomic_load(&callback_release))Sleep(1);return 0;}
static agx_kmt_status whole_thunk(void){agx_kmt_status st=BRIDGE_INVOKE(0,&consumer,blocking_callback(consumer.hRTDevice));atomic_store(&callback_returned,true);while(!atomic_load(&bookkeeping_release))Sleep(1);return st;}
static void *call_worker(void *unused){(void)unused;agx_kmt_status st=CONSUMER_INVOKE(0,whole_thunk());assert(st==0);return NULL;}
static void *close_worker(void *unused){(void)unused;consumer_close(0);atomic_store(&consumer_close_done,true);return NULL;}
static void *revoke_worker(void *unused){(void)unused;tritonBridgeUnpublish(retiring_device);atomic_store(&revoke_done,true);return NULL;}
static void wait_flag(atomic_bool *p){for(unsigned i=0;i<5000 && !atomic_load(p);i++)Sleep(1);assert(atomic_load(p));}
static agx_kmt_status reentrant_teardown_callback(void) {
 struct agx_d3dkmt_winsys ws={.device=agxw_bridge_sentinel_for_slot(0)};
 agx_d3dkmt_bridge_wait_teardown(&ws);
 fprintf(stderr,"UNSAFE_FREE_REACHED\n");
 exit(99);
}
int main(int argc,char **argv){

 setenv("HONEYKRISP_RT_DEVICE","1",1);
 struct TRITON_ADAPTER a={.hRTAdapter={(void*)0x10101010},.query_adapter_info=adapter_query};
 struct TRITON_DEVICE d={.hRTDevice={(void*)0x20202020},.pAdapter=&a};
 check(tritonBridgeBeginHandoff(&d)==1,"reserve provider before nested backend factory");
 check(tritonBridgeBeginHandoff(&d)==0,"duplicate begin preserves original tenancy");
 AuroraGpuBridge current={.struct_size=sizeof(current),.abi_version=4};
 check(AuroraGpuBridgeAcquireCurrentThread(&current)==1 && current.hRTAdapter==a.hRTAdapter.handle && current.hRTDevice==d.hRTDevice.handle,"ABI4 handoff preserves distinct runtime adapter/device");
 AuroraGpuBridge bad=current;bad.abi_version=3;check(AuroraGpuBridgeAcquireCurrentThread(&bad)==0,"ABI3 refused");bad=current;bad.struct_size--;check(AuroraGpuBridgeAcquireCurrentThread(&bad)==0,"wrong ABI size refused");
 tritonBridgeCommit(&d);check(AuroraGpuBridgeCount()==1,"commit publishes one live provider");
 AuroraGpuBridge b=acquire_bridge();
 consumer=(struct agxw_bridge_provider_core){.in_use=true,.hRTDevice=b.hRTDevice,.hRTAdapter=b.hRTAdapter,.alive=(void*)b.alive,.alive_value=b.alive_value,.in_flight=(void*)b.in_flight};retiring_device=&d;g_registry.prov[0]=consumer;
 if(argc==2 && strcmp(argv[1],"reentrant-teardown")==0) {
  (void)CONSUMER_INVOKE(0,BRIDGE_INVOKE(0,&consumer,reentrant_teardown_callback()));
  return 99;
 }

 pthread_t caller,revoker,closer;assert(pthread_create(&caller,NULL,call_worker,NULL)==0);wait_flag(&callback_started);
 assert(pthread_create(&revoker,NULL,revoke_worker,NULL)==0);
 assert(pthread_create(&closer,NULL,close_worker,NULL)==0);
 for(unsigned i=0;i<5000 && InterlockedCompareExchange((volatile LONG*)b.alive,0,0)==(LONG)b.alive_value;i++)Sleep(1);
 Sleep(10);check(!atomic_load(&revoke_done),"unpublish cannot return while actual production callback lease is held");
 current=(AuroraGpuBridge){.struct_size=sizeof(current),.abi_version=4};check(AuroraGpuBridgeAcquireSingleActive(&current)==0,"retiring provider cannot be acquired while drain waits outside registry lock");
 check(!atomic_load(&consumer_close_done),"consumer close cannot free slot or module during callback");
 atomic_store(&callback_release,true);wait_flag(&callback_returned);pthread_join(revoker,NULL);
 check(atomic_load(&revoke_done) && !atomic_load(&consumer_close_done),"consumer drain also covers bookkeeping after publisher callback lease ends");
 atomic_store(&bookkeeping_release,true);pthread_join(caller,NULL);pthread_join(closer,NULL);
 check(atomic_load(&consumer_close_done),"consumer close finishes only after whole thunk returns");
 check(CONSUMER_INVOKE(0,blocking_callback(consumer.hRTDevice))==AGXW_STATUS_DEVICE_REMOVED,"closing consumer refuses subsequent thunk entry");
 check(atomic_load(&revoke_done) && AuroraGpuBridgeCount()==0,"drained provider is revoked and removed");
 unsigned before=callback_count;check(BRIDGE_INVOKE(0,&consumer,blocking_callback(consumer.hRTDevice))==AGXW_STATUS_DEVICE_REMOVED && callback_count==before,"stale consumer refuses callback after generation revoke");
 check(tritonBridgeBeginHandoff(&d)==1,"retired slot can be reused");tritonBridgeCommit(&d);AuroraGpuBridge next=acquire_bridge();check(next.alive_value!=b.alive_value,"reuse does not reset generation cell");check(BRIDGE_INVOKE(0,&consumer,blocking_callback(consumer.hRTDevice))==AGXW_STATUS_DEVICE_REMOVED,"old consumer cannot enter reused tenancy");tritonBridgeUnpublish(&d);
 host_tls_fail=true;check(tritonBridgeBeginHandoff(&d)==0 && AuroraGpuBridgeCount()==0,"TLS publication failure rolls reserved provider back");
 struct TRITON_DEVICE devices[33];memset(devices,0,sizeof(devices));for(unsigned i=0;i<33;i++){devices[i].pAdapter=&a;devices[i].hRTDevice.handle=(void*)(uintptr_t)(0x30000000+i);int ok=tritonBridgeBeginHandoff(&devices[i]);if(i<32){check(ok==1,"bounded publisher reservation succeeds");tritonBridgeCommit(&devices[i]);}else check(ok==0,"publisher exhaustion refuses owner overwrite");}
 current=(AuroraGpuBridge){.struct_size=sizeof(current),.abi_version=4};check(AuroraGpuBridgeAcquireSingleActive(&current)==0,"multiple live providers never guess an owner");for(unsigned i=0;i<32;i++)tritonBridgeUnpublish(&devices[i]);check(AuroraGpuBridgeCount()==0,"all publisher tenancies drained independently");
 check(tritonBridgeBeginHandoff(&d)==1,"resource lifecycle provider reserved");tritonBridgeCommit(&d);
 struct triton_bridge_resource_scope scope;
 check(tritonBridgeBeginResource(&scope,&d,(void*)0x40404040,0,0,0,0,0,0,0,0,0,0)==1,"runtime resource scope opens");
 AuroraGpuResourceBridge resource={.struct_size=sizeof(resource),.abi_version=2,.hRTDevice=d.hRTDevice.handle};check(AuroraGpuResourceBridgeAcquireCurrentThread(&resource)==1 && resource.hRTResource==(void*)0x40404040,"resource ownership handoff reaches same runtime device");
 AuroraGpuResourceBridgeResult result={.struct_size=sizeof(result),.abi_version=2,.hRTDevice=d.hRTDevice.handle,.hRTResource=resource.hRTResource,.hKMResource=12,.hAllocation=13,.allocation_size=65536};AuroraGpuResourceBridgeCompleteCurrentThread(&result);
 unsigned km=0,alloc=0,secondary=0;unsigned long long size=0;check(tritonBridgeEndResource(&scope,&km,&alloc,&secondary,&size)==1 && km==12 && alloc==13 && size==65536,"resource completion returns actual owned handles before scope ends");tritonBridgeUnpublish(&d);
 printf("publisher lifecycle checks=%u callbacks=%u hardware=false\n",checks,callback_count);return 0;
}
