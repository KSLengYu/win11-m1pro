/* SPDX-License-Identifier: MIT */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <winternl.h>
#include <d3dkmthk.h>
#include <stddef.h>
#include "native_kmt.h"
static_assert(sizeof(NativeOpen)==sizeof(D3DKMT_OPENADAPTERFROMLUID),"Open size");
static_assert(offsetof(NativeOpen,hAdapter)==offsetof(D3DKMT_OPENADAPTERFROMLUID,hAdapter),"Open handle");
static_assert(sizeof(NativeClose)==sizeof(D3DKMT_CLOSEADAPTER),"Close size");
static_assert(sizeof(NativeUmd)==sizeof(D3DKMT_UMDFILENAMEINFO),"UMD size");
static_assert(offsetof(NativeUmd,UmdFileName)==offsetof(D3DKMT_UMDFILENAMEINFO,UmdFileName),"UMD name");
static_assert(sizeof(NativeQuery)==sizeof(D3DKMT_QUERYADAPTERINFO),"Query size");
static_assert(offsetof(NativeQuery,Type)==offsetof(D3DKMT_QUERYADAPTERINFO,Type),"Query type");
static_assert(offsetof(NativeQuery,pPrivateDriverData)==offsetof(D3DKMT_QUERYADAPTERINFO,pPrivateDriverData),"Query pointer");
static_assert(offsetof(NativeQuery,PrivateDriverDataSize)==offsetof(D3DKMT_QUERYADAPTERINFO,PrivateDriverDataSize),"Query size field");
static_assert(NATIVE_KMT_DX11==KMTUMDVERSION_DX11,"DX11 constant");
static_assert(NATIVE_KMT_UMD_FILENAME==KMTQAITYPE_UMDRIVERNAME,"Query constant");
