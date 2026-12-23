/* SPDX-License-Identifier: MIT */
/* Host model of Windows synchronization and the backend COM boundary.
 * The guard and selected DDI bodies are included verbatim by run.py. */
#define _XOPEN_SOURCE 700
#include <assert.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sched.h>
typedef int32_t LONG;
typedef uint64_t ULONGLONG;
typedef pthread_mutex_t SRWLOCK;
typedef pthread_mutex_t CRITICAL_SECTION;
#define SRWLOCK_INIT PTHREAD_MUTEX_INITIALIZER
static _Thread_local unsigned registry_depth;
static atomic_int init_fail, controls_created, controls_deleted;
static void AcquireSRWLockExclusive(SRWLOCK *p){assert(!pthread_mutex_lock(p));++registry_depth;}
static void ReleaseSRWLockExclusive(SRWLOCK *p){--registry_depth;assert(!pthread_mutex_unlock(p));}
static bool InitializeCriticalSectionEx(CRITICAL_SECTION *p,unsigned x,unsigned y){(void)x;(void)y;if(atomic_exchange(&init_fail,0))return false;pthread_mutexattr_t a;assert(!pthread_mutexattr_init(&a));assert(!pthread_mutexattr_settype(&a,PTHREAD_MUTEX_RECURSIVE));assert(!pthread_mutex_init(p,&a));pthread_mutexattr_destroy(&a);atomic_fetch_add(&controls_created,1);return true;}
static void EnterCriticalSection(CRITICAL_SECTION *p){assert(!registry_depth);assert(!pthread_mutex_lock(p));}
static void LeaveCriticalSection(CRITICAL_SECTION *p){assert(!pthread_mutex_unlock(p));}
static void DeleteCriticalSection(CRITICAL_SECTION *p){assert(!pthread_mutex_destroy(p));atomic_fetch_add(&controls_deleted,1);}
static LONG InterlockedIncrement(volatile LONG *p){return __atomic_add_fetch(p,1,__ATOMIC_SEQ_CST);}
static LONG InterlockedDecrement(volatile LONG *p){return __atomic_sub_fetch(p,1,__ATOMIC_SEQ_CST);}
static LONG InterlockedCompareExchange(volatile LONG *p,LONG v,LONG old){__atomic_compare_exchange_n(p,&old,v,false,__ATOMIC_SEQ_CST,__ATOMIC_SEQ_CST);return old;}
static void Sleep(unsigned ms){assert(!registry_depth);struct timespec t={ms/1000,(long)(ms%1000)*1000000};nanosleep(&t,NULL);}
static ULONGLONG GetTickCount64(void){struct timespec t;clock_gettime(CLOCK_MONOTONIC,&t);return (uint64_t)t.tv_sec*1000+t.tv_nsec/1000000;}
#define APIENTRY
#define VOID void
#define TRUE 1
#define FALSE 0
#define TR_LOG(...) ((void)0)
#define S_OK 0
#define E_INVALIDARG (-1)
#define E_OUTOFMEMORY (-2)
#define FAILED(x) ((x)<0)
typedef unsigned UINT;
typedef struct HostEvent {bool signaled;} *HANDLE;
#define TRITON_PRESENT_EVENT_POOL 8u
#define WAIT_OBJECT_0 0u
#define WAIT_TIMEOUT 258u
#define ERROR_NOT_ENOUGH_MEMORY 8u
static unsigned event_live,event_created,event_closed,last_error;
static void SetLastError(unsigned n){last_error=n;}
static HANDLE CreateEventW(void *a,bool manual,bool initial,void *name){(void)a;(void)manual;(void)name;HANDLE p=malloc(sizeof(*p));assert(p);p->signaled=initial;event_live++;event_created++;return p;}
static unsigned WaitForSingleObject(HANDLE p,unsigned timeout){assert(!timeout);return p->signaled?WAIT_OBJECT_0:WAIT_TIMEOUT;}
static bool CloseHandle(HANDLE p){assert(p);free(p);event_live--;event_closed++;return true;}
typedef unsigned char BYTE;
typedef int BOOL,HRESULT;
typedef size_t SIZE_T;
typedef struct {void *pDrvPrivate;} D3D10DDI_HDEVICE,D3D10DDI_HSHADER,D3D10DDI_HRTSHADER,D3D10DDI_HELEMENTLAYOUT,D3D10DDI_HRENDERTARGETVIEW,D3D10DDI_HRTRENDERTARGETVIEW;
typedef struct Backend {unsigned generation;} Backend;
typedef Backend ID3D11VertexShader;
static atomic_uint backend_objects,backend_generation;
static atomic_bool backend_gate_enabled,backend_gate_entered,backend_gate_release;
static atomic_uint backend_gate_entries;
static Backend *backend_create(void){if(atomic_load(&backend_gate_enabled)){unsigned n=atomic_fetch_add(&backend_gate_entries,1);assert(!n||atomic_load(&backend_gate_release));if(!n){atomic_store(&backend_gate_entered,true);while(!atomic_load(&backend_gate_release))Sleep(1);}}Backend *p=malloc(sizeof(*p));assert(p);p->generation=atomic_fetch_add(&backend_generation,1)+1;atomic_fetch_add(&backend_objects,1);sched_yield();return p;}
static void backend_release(Backend *p){assert(p&&p->generation);p->generation=0;free(p);atomic_fetch_sub(&backend_objects,1);sched_yield();}
#define ID3D11DeviceChild_Release backend_release
#define ID3D11InputLayout_Release backend_release
#define ID3D11VertexShader_Release backend_release
#define ID3D11RenderTargetView_Release backend_release
#define ID3D11ShaderResourceView_Release backend_release
#define ID3D11DepthStencilView_Release backend_release
#define ID3D11UnorderedAccessView_Release backend_release
#define GetProcessHeap() NULL
#define HeapFree(heap,flags,p) free(p)
typedef struct Context {Backend *vs,*layout;} Context;
static void ID3D11DeviceContext1_VSSetShader(Context *c,Backend *b,void *unused,UINT n){(void)unused;(void)n;c->vs=b;}
static void ID3D11DeviceContext1_IASetInputLayout(Context *c,Backend *b){c->layout=b;}
typedef enum {TRITON_SHADER_VS,TRITON_SHADER_HS,TRITON_SHADER_DS,TRITON_SHADER_CS} TRITON_SHADER_KIND;
typedef struct Shader {TRITON_SHADER_KIND kind;void *pBytecode;size_t cbBytecode;union {Backend *pVS,*pDeviceChild;}u;uint64_t cookie;} TRITON_SHADER,*PTRITON_SHADER;
typedef struct Layout {Backend *pLayout,*pReconVS;void *pElements;UINT NumElements;uint64_t LayoutVsCookie;} TRITON_ELEMENTLAYOUT,*PTRITON_ELEMENTLAYOUT;
typedef enum {TRITON_VIEW_RTV,TRITON_VIEW_SRV,TRITON_VIEW_DSV,TRITON_VIEW_UAV} TRITON_VIEW_KIND;
typedef struct Link {TRITON_VIEW_KIND kind;struct Link *pNext,**ppPrev;} TRITON_VIEWLINK;
typedef struct Resource {Backend *pResource;TRITON_VIEWLINK *pViewList;UINT ArraySize;struct {UINT Count;} SampleDesc;} TRITON_RESOURCE,*PTRITON_RESOURCE;
#define VIEW_TYPE(type,field) typedef struct {TRITON_VIEWLINK link;PTRITON_RESOURCE pResource;Backend *field;} type,*P##type;
VIEW_TYPE(TRITON_RTVIEW,pRTV)
VIEW_TYPE(TRITON_SRVIEW,pSRV)
VIEW_TYPE(TRITON_DSVIEW,pDSV)
VIEW_TYPE(TRITON_UAVIEW,pUAV)
typedef struct Device {void *pDev1;Context *pCtx1;PTRITON_SHADER pCurrentVS;PTRITON_ELEMENTLAYOUT pCurrentLayout;Backend *pBoundReconVS;uint64_t nextShaderCookie;HRESULT error;unsigned marker;HANDLE presentEventPool[TRITON_PRESENT_EVENT_POOL];UINT presentEventPoolCount,presentEventCount;bool presentEventPoolArmed[TRITON_PRESENT_EVENT_POOL];} Device,*PTRITON_DEVICE;
#define CONTAINING_RECORD(p,t,f) ((t*)((char*)(p)-offsetof(t,f)))
typedef struct Fields {UINT FirstElement,NumElements,MipSlice,FirstArraySlice,ArraySize,FirstWSlice,WSize,FirstW;} Fields;
typedef struct Desc {UINT Format,ViewDimension;Fields Buffer,Texture1DArray,Texture1D,Texture2DMSArray,Texture2DArray,Texture2D,Texture3D;} D3D11_RENDER_TARGET_VIEW_DESC,D3D11_SHADER_RESOURCE_VIEW_DESC,D3D11_DEPTH_STENCIL_VIEW_DESC,D3D11_UNORDERED_ACCESS_VIEW_DESC;
typedef struct {D3D10DDI_HDEVICE hDrvResource;UINT Format,ResourceDimension;Fields Buffer,Tex1D,Tex2D,Tex3D,TexCube;} D3D10DDIARG_CREATERENDERTARGETVIEW;
enum {D3D10DDIRESOURCE_BUFFER,D3D10DDIRESOURCE_TEXTURE1D,D3D10DDIRESOURCE_TEXTURE2D,D3D10DDIRESOURCE_TEXTURE3D,D3D10DDIRESOURCE_TEXTURECUBE};
enum {D3D11_RTV_DIMENSION_BUFFER,D3D11_RTV_DIMENSION_TEXTURE1DARRAY,D3D11_RTV_DIMENSION_TEXTURE1D,D3D11_RTV_DIMENSION_TEXTURE2DMSARRAY,D3D11_RTV_DIMENSION_TEXTURE2DMS,D3D11_RTV_DIMENSION_TEXTURE2DARRAY,D3D11_RTV_DIMENSION_TEXTURE2D,D3D11_RTV_DIMENSION_TEXTURE3D};
static void get_desc(Backend *p,void *d){assert(p&&p->generation);memset(d,0,sizeof(D3D11_RENDER_TARGET_VIEW_DESC));}
#define ID3D11RenderTargetView_GetDesc get_desc
#define ID3D11ShaderResourceView_GetDesc get_desc
#define ID3D11DepthStencilView_GetDesc get_desc
#define ID3D11UnorderedAccessView_GetDesc get_desc
static HRESULT create_view(void *d,Backend *resource,const void *desc,Backend **out){(void)d;(void)desc;assert(resource&&resource->generation);*out=backend_create();return S_OK;}
#define ID3D11Device1_CreateRenderTargetView create_view
#define ID3D11Device1_CreateShaderResourceView create_view
#define ID3D11Device1_CreateDepthStencilView create_view
#define ID3D11Device1_CreateUnorderedAccessView create_view
static void tritonSetError(Device *p,HRESULT hr){if(p)p->error=hr;}
typedef struct {const void *pIn,*pOut,*pPatch;UINT cIn,cOut,cPatch;} TritonStageSigs;
static size_t tritonShaderTokenBytes(const UINT *p){return p[1]*sizeof(UINT);}
static void tritonUnpackSigs(const void *p,bool tess,TritonStageSigs *s){(void)p;(void)tess;memset(s,0,sizeof(*s));}
static size_t tritonSigStride(Device *p){(void)p;return 20;}
static void *tritonBuildDxbc(const UINT *p,size_t n,const void *a,UINT b,const void *c,UINT d,const void *e,UINT f,size_t stride,size_t *out){(void)a;(void)b;(void)c;(void)d;(void)e;(void)f;(void)stride;void *r=malloc(n);memcpy(r,p,n);*out=n;return r;}
static HRESULT tritonShaderCreateNative(Device *p,TRITON_SHADER_KIND kind,void *data,size_t size,Backend **out){(void)p;(void)kind;(void)data;(void)size;*out=backend_create();return S_OK;}
