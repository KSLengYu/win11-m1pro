/* SPDX-License-Identifier: MIT */
static void check(bool ok,const char *s){assert(ok);std::printf("PASS %s\n",s);checks++;}
static void one_failure(Fault f,unsigned id){owner_id=id;fault=f;runtime_dead[id]=false;unsigned before=signals[id];HANDLE completion=nullptr;FakeDevice *d=nullptr,*c=nullptr;HRESULT hr=npt_d3d11_create_device_internal(nullptr,1,nullptr,0,nullptr,0,0,&d,nullptr,&c,&completion);assert(hr<0&&!d&&!c);npt_d3d11_wait_backend_completion(&completion);check(signals[id]==before+1&&!completion&&!physical[id]&&!logical[id],"failed creation completes once after physical/logical cleanup");runtime_dead[id]=true;}
struct Created {FakeDevice *d=nullptr,*c=nullptr;HANDLE completion=nullptr;};
static void create(Created &v,unsigned id){owner_id=id;fault=None;runtime_dead[id]=false;assert(npt_d3d11_create_device_internal(nullptr,1,nullptr,0,nullptr,0,0,&v.d,nullptr,&v.c,&v.completion)==S_OK);}
int main(){
 for(Fault f:{Duplicate,CompletionAllocation,InstanceWrap,FactoryConstructor,FactoryQuery,Enumeration,DeviceWrap,DeviceConstructor,DeviceQuery})one_failure(f,1);
 Created a,b;std::thread ta([&]{create(a,2);}),tb([&]{create(b,3);});ta.join();tb.join();
 check(a.d->instance!=b.d->instance,"concurrent runtime devices receive distinct physical-instance owners");
 a.c->Release();a.d->Release();npt_d3d11_wait_backend_completion(&a.completion);runtime_dead[2]=true;
 check(physical[3]==1&&logical[3]==1&&!signals[3],"first device completion cannot destroy or revoke second provider");
 auto late=b.d->fn;b.c->Release();b.d->Release();
 check(physical[3]==1&&logical[3]==1&&!signals[3],"late DeviceFn reference keeps VkDevice and VkInstance completion pending");
 std::atomic<bool> returned=false;unsigned waits=waiters;
 std::thread waiter([&]{npt_d3d11_wait_backend_completion(&b.completion);returned=true;runtime_dead[3]=true;});
 while(waiters==waits)std::this_thread::yield();check(!returned,"UMD cannot return while late callback-capable wrapper remains");
 late=nullptr;waiter.join();check(returned&&!physical[3]&&!logical[3]&&!callbacks[3],"actual loader destructor callbacks finish before runtime memory invalidation");
 check(!handles,"all original and duplicated completion handles close exactly once");
 std::printf("CHECKS %u\n",unsigned(checks));
}
