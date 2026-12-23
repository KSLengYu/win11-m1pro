/* SPDX-License-Identifier: MIT */
/* Win32 substitutes for the production CentauriWifiControl.c, entered through
 * its real Windows entry point (CentauriWifiControlEntry). Usage:
 *   control-replay <scenario> [utility argument...]
 * The arguments become the wide command line. Every Win32 call's arguments are
 * asserted here; the retired connect (0xa12) and key-staging (0xa14) controls
 * and any control input buffer abort the run. At ExitProcess the utility's
 * output and one RESULT line are printed for centauri-control.py to compare. */
#include "centauri-control-host.h"
#include "../../drivers/AppleCentauriWifi/CentauriWifiIoctl.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
VOID WINAPI CentauriWifiControlEntry(VOID);
static const char *scenario;
static char output[16384]; static size_t output_size;
static unsigned opens,closes,loads,frees,lookups,cookies,argv_frees;
static const char *ioctls[8]; static unsigned ioctl_count;
static DWORD last_error;
static WCHAR command_line[]=L"CentauriWifiControl.exe";
static LPWSTR *wide_argv; static int wide_argc;
static int is(const char *s){return strcmp(scenario,s)==0;}
HANDLE GetStdHandle(DWORD id){assert(id==STD_OUTPUT_HANDLE);return (HANDLE)(uintptr_t)7;}
DWORD GetLastError(void){return last_error;}
BOOL WriteFile(HANDLE h,const void *data,DWORD size,DWORD *written,void *overlapped){
 assert(h==(HANDLE)(uintptr_t)7&&data&&size&&written&&!overlapped);
 if(is("output-failure"))return FALSE;
 if(is("partial-output")&&size>3)size=3;
 assert(output_size+size<sizeof(output));memcpy(output+output_size,data,size);output_size+=size;*written=size;return TRUE;
}
/* The control interface is found through cfgmgr32, loaded from System32. */
static const WCHAR interface_path[]=L"\\\\?\\AURORA#N1ALPHA#3&0&1#{a81a0d71-dbe7-44c1-a91a-f31abaf7c05b}";
static void want_guid(const GUID *guid){static const GUID want=CEN_WIFI_INTERFACE_GUID;assert(!memcmp(guid,&want,sizeof(want)));}
static DWORD WINAPI CmSize(PULONG length,LPGUID guid,PWSTR device,ULONG flags){
 want_guid(guid);assert(!device&&!flags);
 *length=is("no-interface")?1:(ULONG)(wcslen(interface_path)+1)*(is("two-interfaces")?2:1)+1;return 0;
}
static DWORD WINAPI CmList(LPGUID guid,PWSTR device,PWSTR buffer,ULONG capacity,ULONG flags){
 size_t n=wcslen(interface_path);want_guid(guid);assert(!device&&!flags&&buffer&&2*n+3<=capacity);lookups++;
 memset(buffer,0,capacity*sizeof(WCHAR));if(is("no-interface"))return 0;
 memcpy(buffer,interface_path,n*sizeof(WCHAR));if(is("two-interfaces"))memcpy(buffer+n+1,interface_path,n*sizeof(WCHAR));
 return 0;
}
HMODULE LoadLibraryExW(const WCHAR *name,HANDLE file,DWORD flags){
 assert(!wcscmp(name,L"cfgmgr32.dll")&&!file&&flags==LOAD_LIBRARY_SEARCH_SYSTEM32);loads++;return (HMODULE)3;
}
FARPROC GetProcAddress(HMODULE module,const char *name){
 assert(module==(HMODULE)3);
 if(!strcmp(name,"CM_Get_Device_Interface_List_SizeW"))return (FARPROC)(void (*)(void))CmSize;
 assert(!strcmp(name,"CM_Get_Device_Interface_ListW"));return (FARPROC)(void (*)(void))CmList;
}
BOOL FreeLibrary(HMODULE module){assert(module==(HMODULE)3);frees++;return TRUE;}
HANDLE CreateFileW(const WCHAR *name,DWORD access,DWORD sharing,void *sa,DWORD creation,DWORD attr,HANDLE templ){
 assert(!wcscmp(name,interface_path));assert(access==(GENERIC_READ|GENERIC_WRITE));
 assert(!sharing&&!sa&&creation==OPEN_EXISTING&&attr==FILE_ATTRIBUTE_NORMAL&&!templ);opens++;
 if(is("open-failure")){last_error=5;return INVALID_HANDLE_VALUE;}
 return (HANDLE)1;
}
BOOL CloseHandle(HANDLE h){assert(h==(HANDLE)1);closes++;return TRUE;}
int lstrcmpA(const char *a,const char *b){return strcmp(a,b);}
int lstrcmpW(const WCHAR *a,const WCHAR *b){return wcscmp(a,b);}
BOOL DeviceIoControl(HANDLE h,DWORD code,void *in,DWORD inlen,void *out,DWORD outlen,DWORD *returned,void *overlapped){
 DWORD function=(code>>2)&0xfff;
 assert(h==(HANDLE)1&&returned&&!overlapped);
 /* ABI 2 retired connect (0xa12) and key staging (0xa14); no remaining
  * control takes an input buffer. */
 assert(function!=0xa12&&function!=0xa14);
 assert(!in&&!inlen);
 assert(ioctl_count<ARRAYSIZE(ioctls));*returned=outlen;
 if(code==IOCTL_CEN_WIFI_SCAN){
  CEN_WIFI_SCAN_RESULT *s=out;assert(outlen==sizeof(*s));ioctls[ioctl_count++]="scan";
  memset(s,0,sizeof(*s));s->Version=is("wrong-abi")?1:CEN_WIFI_ABI;s->Count=is("bad-count")?65:1;
  s->Entries[0].SsidLength=is("bad-ssid")?33:7;memcpy(s->Entries[0].Ssid,"TestNet",7);
  memcpy(s->Entries[0].Bssid,"\x02\x11\x22\x33\x44\x55",6);s->Entries[0].Channel=6;
  s->Entries[0].Wpa2Ccmp=!is("open-network");s->Entries[0].Rssi=-42;
  if(is("short-reply"))*returned=1;return TRUE;
 }
 if(code==IOCTL_CEN_WIFI_STATUS){
  CEN_WIFI_STATUS *s=out;assert(outlen==sizeof(*s));ioctls[ioctl_count++]="status";
  memset(s,0,sizeof(*s));s->Version=is("status-wrong-abi")?1:CEN_WIFI_ABI;s->Ready=1;
  s->LastStatus=(LONG)0xc0000185u;s->TxSubmitted=3;s->TxCompleted=2;s->TxFailed=1;s->RxDelivered=4;s->RxDropped=5;
  return TRUE;
 }
 assert(code==IOCTL_CEN_WIFI_DISCONNECT&&!out&&!outlen);ioctls[ioctl_count++]="disconnect";
 if(is("driver-failure")){last_error=31;*returned=0;return FALSE;}
 return TRUE;
}
/* Windows entry point surface (the utility is built without CEN_CONTROL_TEST). */
void __security_init_cookie(void){cookies++;}
LPWSTR GetCommandLineW(void){return command_line;}
LPWSTR *CommandLineToArgvW(LPCWSTR line,int *argc){
 assert(line==command_line&&argc);*argc=wide_argc;return wide_argv;
}
HLOCAL LocalFree(HLOCAL memory){assert(memory==wide_argv&&!argv_frees);argv_frees++;return NULL;}
void ExitProcess(UINT code){
 assert(cookies==1&&argv_frees==1);
 assert(loads==frees&&lookups<=loads&&opens<=loads);
 assert(closes==opens-(unsigned)is("open-failure"));
 fwrite(output,1,output_size,stdout);
 printf("RESULT scenario=%s exit=%u loads=%u lookups=%u opens=%u closes=%u ioctls=",scenario,code,loads,lookups,opens,closes);
 for(unsigned i=0;i<ioctl_count;i++)printf("%s%s",i?",":"",ioctls[i]);
 printf("%s\n",ioctl_count?"":"none");
 for(int i=0;i<wide_argc;i++)free(wide_argv[i]);
 free(wide_argv);
 exit(0);
}
int main(int argc,char **argv){
 assert(argc>=2);scenario=argv[1];
 wide_argc=argc-1;wide_argv=calloc((size_t)wide_argc,sizeof(*wide_argv));assert(wide_argv);
 for(int i=0;i<wide_argc;i++){
  const char *text=i?argv[i+1]:"CentauriWifiControl.exe";size_t n=strlen(text);
  wide_argv[i]=calloc(n+1,sizeof(WCHAR));assert(wide_argv[i]);
  for(size_t j=0;j<n;j++)wide_argv[i][j]=(WCHAR)(unsigned char)text[j];
 }
 CentauriWifiControlEntry();
 fprintf(stderr,"CentauriWifiControlEntry returned without ExitProcess\n");
 return 1;
}
