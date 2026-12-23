/* SPDX-License-Identifier: MIT */
#ifndef J813_NATIVE_RUNTIME_H
#define J813_NATIVE_RUNTIME_H
#define AURORA_GPU_BRIDGE_API
#include "../../umd/compat/aurora_gpu_bridge.h"
#include "native_kmt.h"
#include <wchar.h>

static AuroraGpuBridge j813_provider;
static PFN_AuroraGpuBridgeCount j813_count;
static PFN_AuroraGpuBridgeAcquireSingleActive j813_acquire;

static int j813_kmt_umd_name(void)
{
    char system[MAX_PATH * 2], path[MAX_PATH * 2], actual[MAX_PATH * 2];
    WCHAR expected[MAX_PATH * 2];
    UINT n=GetSystemDirectoryA(system,sizeof system);
    if (!n || n>=sizeof system || snprintf(path,sizeof path,"%s\\gdi32.dll",system)>=(int)sizeof path) return 0;
    HMODULE gdi=LoadLibraryExA(path,NULL,LOAD_LIBRARY_SEARCH_SYSTEM32);
    DWORD len=gdi?GetModuleFileNameA(gdi,actual,sizeof actual):0;
    if (!len || len>=sizeof actual || _stricmp(actual,path)) return 0;
    LONG (WINAPI *open_adapter)(NativeOpen *)=(void *)GetProcAddress(gdi,"D3DKMTOpenAdapterFromLuid");
    LONG (WINAPI *query_adapter)(NativeQuery *)=(void *)GetProcAddress(gdi,"D3DKMTQueryAdapterInfo");
    LONG (WINAPI *close_adapter)(NativeClose *)=(void *)GetProcAddress(gdi,"D3DKMTCloseAdapter");
    if (!open_adapter || !query_adapter || !close_adapter) return 0;
    NativeOpen a={j813_luid,0};
    LONG opened=open_adapter(&a);
    if (opened!=0 || !a.hAdapter) { printf("NATIVE_KMT_OPEN status=%08lx handle=%08x\n",(unsigned long)opened,a.hAdapter);return 0; }
    NativeUmd name={NATIVE_KMT_DX11,{0}};
    NativeQuery q={a.hAdapter,NATIVE_KMT_UMD_FILENAME,&name,sizeof name};
    LONG queried=query_adapter(&q);
    NativeClose c={a.hAdapter};
    LONG closed=close_adapter(&c);
    int converted=MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,j813_modules[6].path,-1,expected,sizeof expected/sizeof expected[0]);
    if (queried!=0 || closed!=0 || name.Version!=NATIVE_KMT_DX11 ||
        !wmemchr(name.UmdFileName,0,260) || !converted || _wcsicmp(name.UmdFileName,expected)) {
        printf("NATIVE_KMT_QUERY status=%08lx close=%08lx version=%u\n",(unsigned long)queried,(unsigned long)closed,name.Version); return 0;
    }
    printf("J813_KMT_UMD version=2 query=0 close=0 path=%s\n",j813_modules[6].path);
    /* GDI32 is process-owned here; the three KMT exports are never called again. */
    return 1;
}

static int j813_bridge_begin(void)
{
    HMODULE umd=j813_module_refs[6];
    if (!umd) return 0;
    j813_count=(PFN_AuroraGpuBridgeCount)(void *)GetProcAddress(umd,"AuroraGpuBridgeCount");
    j813_acquire=(PFN_AuroraGpuBridgeAcquireSingleActive)(void *)GetProcAddress(umd,"AuroraGpuBridgeAcquireSingleActive");
    memset(&j813_provider,0,sizeof j813_provider);
    j813_provider.struct_size=sizeof j813_provider;
    j813_provider.abi_version=AURORA_GPU_BRIDGE_ABI_VERSION;
    if (!j813_count || !j813_acquire || j813_count()!=1 || !j813_acquire(&j813_provider) ||
        j813_provider.struct_size!=sizeof j813_provider || j813_provider.abi_version!=4 ||
        !j813_provider.callbacks || !j813_provider.hRTDevice || !j813_provider.hRTAdapter ||
        !j813_provider.query_adapter_info || !j813_provider.alive || !j813_provider.in_flight ||
        *j813_provider.alive!=(LONG)j813_provider.alive_value || *j813_provider.in_flight<0) return 0;
    printf("J813_BRIDGE active=1 abi=4 device=%p adapter=%p callbacks=%p generation=%lu\n",
           j813_provider.hRTDevice,j813_provider.hRTAdapter,j813_provider.callbacks,j813_provider.alive_value);
    return 1;
}

static int j813_bridge_end(void)
{
    AuroraGpuBridge out={0};out.struct_size=sizeof out;out.abi_version=4;
    if (!j813_count || !j813_acquire || j813_count()!=0 || j813_acquire(&out)!=0 ||
        !j813_provider.alive || *j813_provider.alive==(LONG)j813_provider.alive_value ||
        !j813_provider.in_flight || *j813_provider.in_flight!=0) return 0;
    printf("J813_BRIDGE active=0 revoked=1 inflight=0\n");
    return 1;
}
#endif
