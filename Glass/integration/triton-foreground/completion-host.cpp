/* SPDX-License-Identifier: MIT */
/* Modeled Win32, COM and Vulkan boundary. Actual completion owner, loader
 * constructors/destructors, private exports and UMD wait are appended by runner. */
#include <atomic>
#include <cassert>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <utility>
#include <vector>
#include "src/util/rc/util_rc.h"
#include "src/util/rc/util_rc_ptr.h"
using UINT=unsigned;using DWORD=unsigned;using BOOL=int;using HRESULT=int;using HMODULE=void*;using REFIID=unsigned;using D3D_FEATURE_LEVEL=unsigned;using D3D_DRIVER_TYPE=unsigned;
#define TRUE 1
#define FALSE 0
#define WINAPI
#define __stdcall
#define DLLEXPORT
#define S_OK 0
#define E_FAIL (-1)
#define E_INVALIDARG (-2)
#define E_OUTOFMEMORY (-3)
#define DXGI_ERROR_UNSUPPORTED (-4)
#define HRESULT_FROM_WIN32(x) (-5)
#define D3D_DRIVER_TYPE_HARDWARE 1
#define DUPLICATE_SAME_ACCESS 2
#define WAIT_OBJECT_0 0
#define WAIT_TIMEOUT 258
#define WAIT_FAILED UINT32_MAX
#define TR_LOG(...) std::fprintf(stderr,__VA_ARGS__)
static thread_local unsigned owner_id;
enum Fault {None,Duplicate,CompletionAllocation,InstanceWrap,FactoryConstructor,FactoryQuery,Enumeration,DeviceWrap,DeviceConstructor,DeviceQuery};
static thread_local Fault fault;
static thread_local bool fail_next_allocation;
void* operator new(std::size_t n){if(std::exchange(fail_next_allocation,false))throw std::bad_alloc();if(void *p=std::malloc(n))return p;throw std::bad_alloc();}
void operator delete(void *p) noexcept {std::free(p);}
void operator delete(void *p,std::size_t) noexcept {std::free(p);}
static std::atomic<unsigned> physical[8],logical[8],callbacks[8],signals[8],handles,waiters,checks;
static std::atomic<bool> runtime_dead[8];
struct Event {std::mutex mutex;std::condition_variable cv;bool signaled=false;unsigned owner=owner_id;};
struct EventHandle {std::shared_ptr<Event> event;};using HANDLE=EventHandle*;
static HANDLE GetCurrentProcess(){return nullptr;}
static DWORD GetLastError(){return 123;}
static HANDLE CreateEventA(void*,BOOL manual,BOOL initial,void*){assert(manual&&!initial);auto h=new EventHandle{std::make_shared<Event>()};handles++;return h;}
static BOOL DuplicateHandle(HANDLE,HANDLE h,HANDLE,HANDLE *copy,DWORD,BOOL,DWORD){if(fault==Duplicate)return FALSE;*copy=new EventHandle{h->event};handles++;if(fault==CompletionAllocation)fail_next_allocation=true;return TRUE;}
static BOOL CloseHandle(HANDLE h){assert(h);delete h;handles--;return TRUE;}
static BOOL SetEvent(HANDLE h){auto e=h->event;assert(!physical[e->owner]&&!logical[e->owner]&&!callbacks[e->owner]);assert(!runtime_dead[e->owner]);{std::lock_guard lock(e->mutex);assert(!e->signaled);e->signaled=true;signals[e->owner]++;}e->cv.notify_all();return TRUE;}
static DWORD WaitForSingleObject(HANDLE h,DWORD ms){waiters++;std::unique_lock lock(h->event->mutex);return h->event->cv.wait_for(lock,std::chrono::milliseconds(ms),[&]{return h->event->signaled;})?WAIT_OBJECT_0:WAIT_TIMEOUT;}
static void Sleep(DWORD ms){std::this_thread::sleep_for(std::chrono::milliseconds(ms));}
using INIT_ONCE=int;static INIT_ONCE g_backendOnce;
static void AuroraLoadBackendOnce(){}
static void InitOnceExecuteOnce(INIT_ONCE*,void(*)(),void*,void*){}
struct IDXGIAdapter {};
struct FakeDevice;using ID3D11Device=FakeDevice;using ID3D11DeviceContext=FakeDevice;
template<class T>static void InitReturnPtr(T **p){if(p)*p=nullptr;}
namespace dxvk {
struct Logger {static void err(const char *s){std::fprintf(stderr,"%s\n",s);}};
template<class T>struct Com {T *p=nullptr;Com()=default;Com(T *v):p(v){}~Com(){if(p)p->Release();}T*operator->(){return p;}T** operator&(){return &p;}T*ptr(){return p;}};
}
struct VulkanInstance {unsigned owner;};struct VulkanDevice {unsigned owner;};using VkInstance=VulkanInstance*;using VkDevice=VulkanDevice*;
using PFN_vkVoidFunction=void(*)();using PFN_vkGetInstanceProcAddr=PFN_vkVoidFunction(*)(VkInstance,const char*);using PFN_vkGetDeviceProcAddr=PFN_vkVoidFunction(*)(VkDevice,const char*);
using PFN_vkDestroyInstance=void(*)(VkInstance,void*);using PFN_vkDestroyDevice=void(*)(VkDevice,void*);
static void destroy_instance(VkInstance v,void*){assert(!runtime_dead[v->owner]&&!logical[v->owner]);callbacks[v->owner]++;physical[v->owner]--;callbacks[v->owner]--;delete v;}
static void destroy_device(VkDevice v,void*){assert(!runtime_dead[v->owner]);callbacks[v->owner]++;logical[v->owner]--;callbacks[v->owner]--;delete v;}
static PFN_vkVoidFunction device_proc(VkDevice,const char*){return reinterpret_cast<PFN_vkVoidFunction>(destroy_device);}
namespace dxvk::vk {
struct LibraryLoader:RcObject {virtual ~LibraryLoader()=default;PFN_vkVoidFunction sym(VkInstance,const char *name)const;PFN_vkGetInstanceProcAddr getLoaderProc()const{return nullptr;}};
}
static PFN_vkVoidFunction find_proc(const char *n){if(std::string(n)=="vkDestroyInstance")return reinterpret_cast<PFN_vkVoidFunction>(destroy_instance);if(std::string(n)=="vkDestroyDevice")return reinterpret_cast<PFN_vkVoidFunction>(destroy_device);return reinterpret_cast<PFN_vkVoidFunction>(device_proc);}
PFN_vkVoidFunction dxvk::vk::LibraryLoader::sym(VkInstance,const char*n)const{return find_proc(n);}
