/* SPDX-License-Identifier: MIT */
/* Host boundary model for the create-path primary-kind case (run-create.py).
 * The real tritonCreateAliasedTexture2D, tritonIsDirectScanoutCandidate, tritonAllocateDirectScanout
 * and tritonDxgiToD3dFormat bodies and the file's own declarations are injected by run-create.py.
 * Windows, COM, DXVK, Vulkan and the GPU are not executed; their effects are modeled in create-model.h. */
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "agxw_contract.h"
#define APIENTRY
#define WINAPI
#define STDMETHODCALLTYPE
#define TR_LOG(...) ((void)0)
typedef int32_t HRESULT; typedef unsigned UINT,ULONG,DWORD; typedef int BOOL,DXGI_FORMAT,D3D11_USAGE,D3D11_TEXTURE_LAYOUT,D3DDDIFORMAT;
typedef size_t SIZE_T; typedef void *HANDLE;
typedef struct {uint32_t a;uint16_t b,c;uint8_t d[8];} GUID; typedef const GUID *REFIID;
#define TRUE 1
#define FALSE 0
#define S_OK 0
#define E_FAIL ((HRESULT)0x80004005)
#define E_INVALIDARG ((HRESULT)0x80070057)
#define E_NOINTERFACE ((HRESULT)0x80004002)
#define E_OUTOFMEMORY ((HRESULT)0x8007000e)
#define E_NOTIMPL ((HRESULT)0x80004001)
#define DXGI_ERROR_UNSUPPORTED ((HRESULT)0x887a0004)
#define FAILED(x) ((HRESULT)(x)<0)
#define SUCCEEDED(x) ((HRESULT)(x)>=0)
/* DXGI_FORMAT and D3DDDIFORMAT values as in dxgiformat.h and d3dukmdt.h. */
#define DXGI_FORMAT_UNKNOWN 0
#define DXGI_FORMAT_R10G10B10A2_UNORM 24
#define DXGI_FORMAT_R8G8B8A8_UNORM 28
#define DXGI_FORMAT_R8G8B8A8_UNORM_SRGB 29
#define DXGI_FORMAT_B8G8R8A8_UNORM 87
#define DXGI_FORMAT_B8G8R8X8_UNORM 88
#define DXGI_FORMAT_B8G8R8A8_UNORM_SRGB 91
#define DXGI_FORMAT_B8G8R8X8_UNORM_SRGB 93
#define D3DDDIFMT_A8R8G8B8 21
#define D3DDDIFMT_X8R8G8B8 22
#define D3DDDIFMT_A8B8G8R8 32
/* Usage, bind, misc and CPU-access values as in d3d11.h and d3d10umddi.h. */
#define D3D11_USAGE_DEFAULT 0
#define D3D11_USAGE_STAGING 3
#define D3D11_CPU_ACCESS_READ 0x20000
#define D3D11_BIND_SHADER_RESOURCE 0x8
#define D3D11_BIND_RENDER_TARGET 0x20
#define D3D10_DDI_BIND_SHADER_RESOURCE 0x8
#define D3D10_DDI_BIND_RENDER_TARGET 0x20
#define D3D10_DDI_BIND_PRESENT 0x80
#define D3D11_RESOURCE_MISC_SHARED 0x2
#define D3D11_RESOURCE_MISC_SHARED_KEYEDMUTEX 0x100
#define D3D11_RESOURCE_MISC_SHARED_NTHANDLE 0x800
#define D3D11_TEXTURE_LAYOUT_UNDEFINED 0
#define TRITON_D3D11_MISC_LINEAR_EXPORT 0x40000000u
#define D3D10DDIRESOURCE_TEXTURE2D 3
/* d3d10umddi.h:375-389 */
#define D3D10_DDI_RESOURCE_MISC_SHARED 0x2
#define D3D10_DDI_RESOURCE_MISC_REMOTE 0x400
#define D3D11_1DDI_RESOURCE_MISC_RESTRICTED_CONTENT 0x800
#define D3D11_1DDI_RESOURCE_MISC_RESTRICT_SHARED_RESOURCE_DRIVER 0x1000
/* dxgiddi.h */
#define DXGI_DDI_PRIMARY_OPTIONAL 0x1
#define DXGI_DDI_PRIMARY_NONPREROTATED 0x2
#define DXGI_DDI_PRIMARY_STEREO 0x4
#define DXGI_DDI_PRIMARY_DRIVER_FLAG_NO_SCANOUT 0x1
#define DXGI_DDI_MODE_SCANLINE_ORDER_PROGRESSIVE 1
#define DXGI_DDI_MODE_SCALING_CENTERED 2
#define DXGI_DDI_MODE_ROTATION_UNSPECIFIED 0
#define DXGI_DDI_MODE_ROTATION_IDENTITY 1
#define DXGI_DDI_MODE_ROTATION_ROTATE90 2
#define D3DDDI_ID_UNINITIALIZED ((UINT)~0u)
typedef uint32_t D3DKMT_HANDLE;
typedef struct {UINT Count,Quality;} DXGI_SAMPLE_DESC;
typedef struct {UINT Numerator,Denominator;} DXGI_DDI_RATIONAL;
typedef struct {UINT Width,Height;DXGI_FORMAT Format;DXGI_DDI_RATIONAL RefreshRate;UINT ScanlineOrdering,Rotation,Scaling;} DXGI_DDI_MODE_DESC;
typedef struct {UINT Flags;UINT VidPnSourceId;DXGI_DDI_MODE_DESC ModeDesc;UINT DriverFlags;} DXGI_DDI_PRIMARY_DESC;
typedef struct {UINT TexelWidth,TexelHeight,TexelDepth,PhysicalWidth,PhysicalHeight,PhysicalDepth;} D3D10DDI_MIPINFO;
typedef struct {const D3D10DDI_MIPINFO *pMipInfoList;const void *pInitialDataUP;UINT ResourceDimension,Usage,BindFlags,MapFlags,MiscFlags;DXGI_FORMAT Format;DXGI_SAMPLE_DESC SampleDesc;UINT MipLevels,ArraySize;DXGI_DDI_PRIMARY_DESC *pPrimaryDesc;UINT ByteStride;} D3D11DDIARG_CREATERESOURCE;
typedef struct {UINT Width,Height,MipLevels,ArraySize;DXGI_FORMAT Format;DXGI_SAMPLE_DESC SampleDesc;D3D11_USAGE Usage;UINT BindFlags,CPUAccessFlags,MiscFlags;D3D11_TEXTURE_LAYOUT TextureLayout;} D3D11_TEXTURE2D_DESC1;
typedef D3D11_TEXTURE2D_DESC1 D3D11_TEXTURE2D_DESC;
typedef struct {void *handle;} D3D10DDI_HRTRESOURCE;
typedef struct {UINT hAllocation;void *pPrivateDriverData;UINT PrivateDriverDataSize;struct{UINT Primary;}Flags;UINT VidPnSourceId;} D3DDDI_ALLOCATIONINFO2;
typedef struct {void *pPrivateDriverData;UINT PrivateDriverDataSize;HANDLE hResource;UINT NumAllocations;D3DDDI_ALLOCATIONINFO2 *pAllocationInfo2;UINT hKMResource;} D3DDDICB_ALLOCATE;
typedef struct {HANDLE hResource;} D3DDDICB_DEALLOCATE;
typedef struct {unsigned refs;UINT width,height,misc;BOOL linear;} ID3D11Texture2D;typedef ID3D11Texture2D ID3D11Resource;
typedef struct {unsigned refs;} ID3D11Device1;
typedef struct TRITON_DEVICE {ID3D11Device1 *pDev1;D3D10DDI_HRTRESOURCE hRTDevice;struct{HRESULT(*pfnAllocateCb)(HANDLE,D3DDDICB_ALLOCATE*);HRESULT(*pfnDeallocateCb)(HANDLE,D3DDDICB_DEALLOCATE*);}KTCallbacks;HRESULT error;} TRITON_DEVICE,*PTRITON_DEVICE;
typedef struct {ID3D11Resource *pResource;ID3D11Texture2D *pPresentStaging;SIZE_T PresentAllocationSize,ScanoutRowPitch;BOOL IsLinearScanout,UsesCpuPresentCopy,DeallocateByRuntimeResource,IsShared,OwnsKmResource,IsPresentable;UINT hKMResource,hKMAllocation,Width,Height,Depth,MipLevels,ArraySize,BindFlags,MiscFlags,MapFlags,Usage,ByteStride;DXGI_FORMAT Format;DXGI_SAMPLE_DESC SampleDesc;D3D10DDI_HRTRESOURCE hAllocationRTResource,hRTResource;} TRITON_RESOURCE,*PTRITON_RESOURCE;
struct triton_bridge_resource_scope {int unused;};
#define CTL_CODE(t,f,m,a) 0u
/* Ruling 2026-11-17 (design rev2 S4 K16.3): bit 10, AGXW_ALLOC_LINEAR_TIGHT, declares a measured linear standard primary. */
#define CASE_LINEAR_TIGHT (1u << 10)
_Static_assert(CASE_LINEAR_TIGHT == AGXW_ALLOC_LINEAR_TIGHT, "the case's bit is the contract's");
static unsigned checks;
static void check(bool q,const char *s){if(!q){fprintf(stderr,"FAIL %s\n",s);printf("FAIL %s\n",s);exit(3);}checks++;printf("PASS %s\n",s);}
