/* SPDX-License-Identifier: MIT */
/* Host stand-in for <windows.h>, <winioctl.h> and <shellapi.h> when the
 * production CentauriWifiControl.c, including its Windows entry point, is
 * compiled for the host replay. It declares only what the status|scan|
 * disconnect utility uses. Console input, pipe input and BCrypt are
 * deliberately absent (and there is no <bcrypt.h> shim), so a utility that
 * reads a credential or derives a key fails to compile here. */
#ifndef CENTAURI_CONTROL_HOST_H
#define CENTAURI_CONTROL_HOST_H
#include <stdint.h>
#include <stddef.h>
#include <wchar.h>
#include <string.h>
typedef void VOID, *PVOID, *HANDLE, *HLOCAL;
typedef uint8_t UCHAR; typedef char CHAR; typedef uint16_t USHORT;
typedef uint32_t ULONG, DWORD; typedef int32_t LONG; typedef int BOOL;
typedef unsigned int UINT;
typedef wchar_t WCHAR, *LPWSTR; typedef const wchar_t *LPCWSTR;
typedef struct { uint32_t Data1; uint16_t Data2, Data3; uint8_t Data4[8]; } GUID, *LPGUID;
typedef ULONG *PULONG; typedef WCHAR *PWSTR; typedef void *HMODULE;
typedef intptr_t (*FARPROC)(void);
#define LOAD_LIBRARY_SEARCH_SYSTEM32 0x800
#define ARRAYSIZE(a) (sizeof(a)/sizeof((a)[0]))
#define ERROR_SUCCESS 0
#define ERROR_FILE_NOT_FOUND 2
#define ERROR_TOO_MANY_NAMES 68
#define TRUE 1
#define FALSE 0
#define WINAPI
#define __cdecl
#define STD_OUTPUT_HANDLE ((DWORD)-11)
#define GENERIC_READ 0x80000000u
#define GENERIC_WRITE 0x40000000u
#define OPEN_EXISTING 3
#define FILE_ATTRIBUTE_NORMAL 0x80
#define INVALID_HANDLE_VALUE ((HANDLE)(intptr_t)-1)
#define FILE_DEVICE_UNKNOWN 0x22
#define METHOD_BUFFERED 0
#define FILE_READ_ACCESS 1
#define FILE_WRITE_ACCESS 2
#define CTL_CODE(d,f,m,a) (((d)<<16)|((a)<<14)|((f)<<2)|(m))
#define ZeroMemory(p,n) memset(p,0,n)
HANDLE GetStdHandle(DWORD);
DWORD GetLastError(void);
BOOL WriteFile(HANDLE,const void *,DWORD,DWORD *,void *);
HANDLE CreateFileW(const WCHAR *,DWORD,DWORD,void *,DWORD,DWORD,HANDLE);
BOOL CloseHandle(HANDLE);
HMODULE LoadLibraryExW(const WCHAR *,HANDLE,DWORD);
FARPROC GetProcAddress(HMODULE,const char *);
BOOL FreeLibrary(HMODULE);
BOOL DeviceIoControl(HANDLE,DWORD,void *,DWORD,void *,DWORD,DWORD *,void *);
int lstrcmpA(const char *,const char *);
int lstrcmpW(const WCHAR *,const WCHAR *);
LPWSTR GetCommandLineW(void);
LPWSTR *CommandLineToArgvW(LPCWSTR,int *);
HLOCAL LocalFree(HLOCAL);
void ExitProcess(UINT);
#endif
