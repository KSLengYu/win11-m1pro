/* SPDX-License-Identifier: MIT */
#ifndef J813_NATIVE_KMT_H
#define J813_NATIVE_KMT_H
/* Exact ARM64 SDK mirrors, verified by conformance.cpp; metadata operations only. */
typedef struct { LUID AdapterLuid; UINT hAdapter; } NativeOpen;
typedef struct { UINT hAdapter; } NativeClose;
typedef struct { UINT Version; WCHAR UmdFileName[260]; } NativeUmd;
typedef struct { UINT hAdapter; UINT Type; void *pPrivateDriverData; UINT PrivateDriverDataSize; } NativeQuery;
#define NATIVE_KMT_DX11 2u
#define NATIVE_KMT_UMD_FILENAME 1u
#endif
