/* SPDX-License-Identifier: MIT */
/* Explicit runtime/backend effects: no Windows, Vulkan dispatch or GPU is executed. */
#define AIL_PAGESIZE 16384u
#define simple_mtx_lock(x) ((void)(x))
#define simple_mtx_unlock(x) ((void)(x))
#define p_atomic_set(p,x) (*(p)=(x))
#define d3dkmt_log_flushed(...) ((void)0)
struct agx_d3dkmt_winsys {int lock;agx_kmt_handle device;struct agx_d3dkmt_handle_pool pool;struct{agx_kmt_status(*DestroyAllocation2)(const struct agx_kmt_destroyallocation2*);agx_kmt_status(*Lock2)(struct agx_kmt_lock2*);}fns;};
struct agx_device {struct agx_d3dkmt_winsys *hdev;};
struct agx_bo {struct agx_device *dev;size_t size;uint32_t handle,uapi_handle;void *_map;size_t _map_size;const char *label;int refcnt;};
static struct agx_d3dkmt_winsys ws;static struct agx_device dev={&ws};
static struct agxw_alloc_private owner_private;static unsigned allocation_live,raw_destroy,lock_calls,import_calls,fallback_calls,measure_calls,texture_releases;
static bool bridge=true;static int fault;static unsigned char canonical[2560*1664*4];static struct agx_bo bos[32];
static struct agx_d3dkmt_winsys *agx_d3dkmt_ws(struct agx_device*d){return d->hdev;}
static void agx_d3dkmt_fail(agx_kmt_status s){(void)s;errno=EINVAL;}
static int d3dkmt_query_allocation(struct agx_d3dkmt_winsys*w,agx_kmt_handle a,struct agx_d3dkmt_allocation_info*i){assert(w==&ws);if(!allocation_live||a!=0x123)return -1;*i=(struct agx_d3dkmt_allocation_info){.version=AGX_D3DKMT_ALLOCATION_INFO_VERSION,.struct_size=sizeof(*i),.allocation=a,.requested_size=owner_private.size,.allocation_size=owner_private.size,.flags=owner_private.flags};return 0;}
static bool d3dkmt_make_resident(struct agx_d3dkmt_winsys*w,agx_kmt_handle a){assert(w==&ws);return allocation_live&&a==0x123;}
static struct agx_bo *d3dkmt_adopt_allocation(struct agx_device*d,size_t size,size_t align,enum agx_bo_flags flags,const struct agx_d3dkmt_allocation_record*r){(void)align;(void)flags;unsigned h=agx_d3dkmt_pool_alloc_record(&d->hdev->pool,r);assert(h&&h<32&&r->allocation==0x123);struct agx_bo*b=&bos[h];assert(b->handle==0);*b=(struct agx_bo){.dev=d,.size=size,.handle=h,.uapi_handle=r->allocation};return b;}
static agx_kmt_status lock_effect(struct agx_kmt_lock2*a){lock_calls++;assert(allocation_live&&a->hAllocation==0x123);a->pData=canonical;return 0;}
static agx_kmt_status destroy_effect(const struct agx_kmt_destroyallocation2*a){(void)a;raw_destroy++;return 0;}
static BOOL tritonBridgeRuntimeDeviceRequested(void){return bridge;}
static HRESULT allocate_effect(HANDLE h,D3DDDICB_ALLOCATE*a){assert(h==(void*)0x11&&a->hResource==(void*)0x22&&a->NumAllocations==1);owner_private=*(struct agxw_alloc_private*)a->pAllocationInfo2->pPrivateDriverData;assert(agxw_alloc_private_validate(&owner_private,sizeof(owner_private))==0);assert(a->pAllocationInfo2->Flags.Primary==1);a->pAllocationInfo2->hAllocation=0x123;a->hKMResource=0x456;allocation_live++;return S_OK;}
static HRESULT deallocate_effect(HANDLE h,D3DDDICB_DEALLOCATE*a){assert(h==(void*)0x11&&a->hResource==(void*)0x22);assert(allocation_live);allocation_live--;return S_OK;}
static void tritonDeallocateRuntimeResource(PTRITON_DEVICE d,HANDLE h,UINT a){(void)a;D3DDDICB_DEALLOCATE x={h};d->KTCallbacks.pfnDeallocateCb(d->hRTDevice.handle,&x);}
static BOOL tritonMeasureTextureObject(PTRITON_DEVICE d,ID3D11Texture2D*t,uint64_t*size,TRITON_VK_SUBRESOURCE_LAYOUT*l){(void)d;measure_calls++;assert(t&&t->bo&&t->bo->uapi_handle==0x123);if(fault==4)return FALSE;*size=sizeof(canonical);*l=(TRITON_VK_SUBRESOURCE_LAYOUT){.size=sizeof(canonical),.rowPitch=10240};if(fault==1)l->rowPitch+=128;if(fault==2)l->offset=16;if(fault==3)*size=owner_private.size+65536;return TRUE;}
static HRESULT tritonOpenNtShareTexture(PTRITON_DEVICE d,const D3D11_TEXTURE2D_DESC*x,UINT h,ID3D11Resource**r){(void)d;(void)x;(void)h;(void)r;fallback_calls++;return E_FAIL;}
static BOOL tritonShareKmObject(UINT h,HANDLE*r){(void)h;(void)r;fallback_calls++;return FALSE;}
static HRESULT tritonOpenAliasedTexture(PTRITON_DEVICE d,HANDLE h,const TRITON_SHARED_TEXTURE_METADATA*m,ID3D11Resource**r){(void)d;(void)h;(void)m;(void)r;fallback_calls++;return E_FAIL;}
