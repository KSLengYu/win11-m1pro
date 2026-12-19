/* SPDX-License-Identifier: MIT */
#define WIN32_LEAN_AND_MEAN
#define VK_USE_PLATFORM_WIN32_KHR
#define VK_NO_PROTOTYPES
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include <ctype.h>
#include "vkshared.h"
static const char *icd_pin="0d280580a3a15cdcf83a9a15911776753b4d833d41a8bc2db123148ddc582d1b";
static FILE *logfile;static const char *directory;
static PFN_vkGetInstanceProcAddr gipa;
static VkInstance instance;
static PFN_vkDestroyInstance destroy_instance;
static struct shared_api api;
static uint32_t expected[2];
static uint8_t first_device_uuid[VK_UUID_SIZE],first_driver_uuid[VK_UUID_SIZE];
static void logline(const char *fmt,...){va_list a;va_start(a,fmt);vprintf(fmt,a);va_end(a);fflush(stdout);
 if(logfile){va_start(a,fmt);vfprintf(logfile,fmt,a);va_end(a);fflush(logfile);}}
static int dump(unsigned phase,const void *data,size_t bytes){char path[2048];
 int n=snprintf(path,sizeof(path),"%s\\shared-phase%u.bin",directory,phase);if(n<0||(size_t)n>=sizeof(path))return 0;
 HANDLE f=CreateFileA(path,GENERIC_WRITE,0,NULL,CREATE_NEW,FILE_ATTRIBUTE_NORMAL,NULL);if(f==INVALID_HANDLE_VALUE)return 0;
 DWORD wrote=0;BOOL okay=WriteFile(f,data,(DWORD)bytes,&wrote,NULL);BOOL flushed=FlushFileBuffers(f),closed=CloseHandle(f);
 char hash[65];vksha256_hex(data,bytes,hash);logline("SHARED_DUMP phase=%u bytes=%u sha256=%s complete=%u\n",phase,(unsigned)bytes,hash,okay&&wrote==bytes&&flushed&&closed);
 return okay&&wrote==bytes&&flushed&&closed;}
static int close_nt(HANDLE h){return CloseHandle(h)!=0;}
static int filehash(const char *path,char out[65]){HANDLE f=CreateFileA(path,GENERIC_READ,FILE_SHARE_READ,NULL,OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,NULL);
 if(f==INVALID_HANDLE_VALUE)return 0;struct vksha256 s;vksha256_init(&s);unsigned char b[65536];DWORD n;BOOL okay;
 while((okay=ReadFile(f,b,sizeof(b),&n,NULL))&&n)vksha256_update(&s,b,n);BOOL closed=CloseHandle(f);if(!okay||!closed)return 0;vksha256_final_hex(&s,out);return 1;}
static int luid_parse(const char *s,uint32_t v[2]){if(!s||strlen(s)!=17||s[8]!=':')return 0;
 for(unsigned i=0;i<17;i++)if(i!=8&&!isxdigit((unsigned char)s[i]))return 0;
 unsigned hi=0,lo=0;if(sscanf(s,"%8x:%8x",&hi,&lo)!=2||!(hi|lo))return 0;v[0]=lo;v[1]=hi;return 1;}
static void finish_instance(unsigned phase){
 logline("SHARED_INSTANCE_DESTROY> phase=%u\n",phase);destroy_instance(instance,NULL);instance=NULL;destroy_instance=NULL;
 logline("SHARED_INSTANCE_DESTROY< phase=%u complete=1\n",phase);
}
static int begin_instance(unsigned phase,VkPhysicalDevice *out_pd,uint32_t *out_family){
 if(instance || !gipa)return 24;
 logline("SHARED_INSTANCE_CREATE> phase=%u\n",phase);
 PFN_vkCreateInstance create_instance=(PFN_vkCreateInstance)gipa(NULL,"vkCreateInstance");if(!create_instance)goto failed;
 VkApplicationInfo app={.sType=VK_STRUCTURE_TYPE_APPLICATION_INFO,.pApplicationName="j813-shared-aperture",.apiVersion=VK_API_VERSION_1_1};
 VkInstanceCreateInfo ii={.sType=VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,.pApplicationInfo=&app};
 if(create_instance(&ii,NULL,&instance)!=VK_SUCCESS){instance=NULL;goto failed;}
 destroy_instance=(PFN_vkDestroyInstance)gipa(instance,"vkDestroyInstance");if(!destroy_instance){return 24;}
#define GET(n) PFN_##n n=(PFN_##n)gipa(instance,#n);if(!n){logline("SHARED_FAIL stage=missing_%s\n",#n);goto failed;}
 GET(vkEnumeratePhysicalDevices);GET(vkGetPhysicalDeviceProperties2);GET(vkGetPhysicalDeviceQueueFamilyProperties);
 GET(vkEnumerateDeviceExtensionProperties);
 uint32_t count=0;if(vkEnumeratePhysicalDevices(instance,&count,NULL)!=VK_SUCCESS||count!=1)goto failed;
 VkPhysicalDevice pd=NULL;if(vkEnumeratePhysicalDevices(instance,&count,&pd)!=VK_SUCCESS||count!=1||!pd)goto failed;
 VkPhysicalDeviceIDProperties id={.sType=VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES};
 VkPhysicalDeviceProperties2 properties={.sType=VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2,.pNext=&id};
 vkGetPhysicalDeviceProperties2(pd,&properties);uint32_t got[2]={0};memcpy(got,id.deviceLUID,sizeof(got));
 int identity=shared_identity(&properties,&id,expected,phase,first_device_uuid,first_driver_uuid);
 char du[33],dr[33];for(unsigned n=0;n<VK_UUID_SIZE;n++){snprintf(du+2*n,3,"%02x",id.deviceUUID[n]);snprintf(dr+2*n,3,"%02x",id.driverUUID[n]);}
 logline("SHARED_IDENTITY phase=%u valid=%u node_mask=%u luid=%08x:%08x expected=%08x:%08x device_uuid=%s driver_uuid=%s result=%s\n",
  phase,id.deviceLUIDValid,id.deviceNodeMask,got[1],got[0],expected[1],expected[0],du,dr,identity?"PASS":"FAIL");if(!identity)goto failed;
 uint32_t numq=0;vkGetPhysicalDeviceQueueFamilyProperties(pd,&numq,NULL);if(!numq||numq>16)goto failed;
 VkQueueFamilyProperties queues[16]={0};vkGetPhysicalDeviceQueueFamilyProperties(pd,&numq,queues);if(!numq||numq>16)goto failed;uint32_t family=UINT32_MAX;
 for(uint32_t i=0;i<numq;i++)if(queues[i].queueCount&&(queues[i].queueFlags&VK_QUEUE_COMPUTE_BIT)){family=i;break;}
 if(family==UINT32_MAX)goto failed;
 uint32_t ne=0;if(vkEnumerateDeviceExtensionProperties(pd,NULL,&ne,NULL)!=VK_SUCCESS||!ne||ne>512)goto failed;
 VkExtensionProperties exts[512];uint32_t capacity=ne;if(vkEnumerateDeviceExtensionProperties(pd,NULL,&ne,exts)!=VK_SUCCESS||ne>capacity)goto failed;
 int external=0;for(uint32_t i=0;i<ne;i++)external|=!strcmp(exts[i].extensionName,VK_KHR_EXTERNAL_MEMORY_WIN32_EXTENSION_NAME);if(!external)goto failed;
#define BIND(n) api.n=(PFN_##n)gipa(instance,#n);
 SHARED_API(BIND)
#undef BIND

 *out_pd=pd;*out_family=family;logline("SHARED_INSTANCE_CREATE< phase=%u complete=1\n",phase);return 0;
failed:
 logline("SHARED_FAIL phase=%u stage=instance_setup\n",phase);
 if(instance){if(!destroy_instance)return 24;finish_instance(phase);}return 23;
#undef GET
}

int main(int argc,char **argv){
 const char *icd=NULL,*hasharg=NULL,*luid=NULL;
 for(int i=1;i<argc;i++){if(i+1>=argc){fprintf(stderr,"FAIL: missing value\n");return 1;}
  if(!strcmp(argv[i],"--icd"))icd=argv[++i];else if(!strcmp(argv[i],"--icd-sha256"))hasharg=argv[++i];
  else if(!strcmp(argv[i],"--adapter-luid"))luid=argv[++i];else if(!strcmp(argv[i],"--output-dir"))directory=argv[++i];
  else{fprintf(stderr,"FAIL: unknown option\n");return 1;}}
 if(!icd||!hasharg||strcmp(hasharg,icd_pin)||!luid_parse(luid,expected)||!directory||strlen(directory)>1500){fprintf(stderr,"FAIL: exact ICD, LUID and fresh output directory required\n");return 1;}
 /* Exclusive output directory is the run identity; never replace an older run. */
 if(!CreateDirectoryA(directory,NULL)){fprintf(stderr,"FAIL: output directory already exists or cannot be created\n");return 1;}
 char lp[2048];snprintf(lp,sizeof(lp),"%s\\client.log",directory);logfile=fopen(lp,"wb");if(!logfile)return 1;
 int rc=23;HMODULE module=NULL;
 char full[4096],loaded[4096],digest[65];DWORD len=GetFullPathNameA(icd,sizeof(full),full,NULL);
 if(!len||len>=sizeof(full)||!filehash(full,digest)||strcmp(digest,icd_pin)){logline("SHARED_FAIL stage=icd_file_pin\n");goto out;}
 logline("SHARED_ICD file_sha256=%s\n",digest);
 module=LoadLibraryExA(full,NULL,LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR|LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
 if(!module){logline("SHARED_FAIL stage=icd_load error=%lu\n",GetLastError());goto out;}
 len=GetModuleFileNameA(module,loaded,sizeof(loaded));if(!len||len>=sizeof(loaded)||!filehash(loaded,digest)||strcmp(digest,icd_pin))goto out;
 logline("SHARED_ICD module_sha256=%s loader_present=%u\n",digest,GetModuleHandleA("vulkan-1.dll")!=NULL);
 if(GetModuleHandleA("vulkan-1.dll"))goto out;
 typedef VkResult (VKAPI_PTR *negotiate_fn)(uint32_t*);
 negotiate_fn negotiate=(negotiate_fn)(void*)GetProcAddress(module,"vk_icdNegotiateLoaderICDInterfaceVersion");
 gipa=(PFN_vkGetInstanceProcAddr)(void*)GetProcAddress(module,"vk_icdGetInstanceProcAddr");
 uint32_t version=7;if(!negotiate||!gipa||negotiate(&version)!=VK_SUCCESS||version<3||version>7)goto out;
 api=(struct shared_api){.log=logline,.dump=dump,.close_handle=close_nt,.begin_instance=begin_instance,.end_instance=finish_instance};
 rc=shared_run(&api);
out:
 if(instance)rc=24;
 if(rc!=24&&module)FreeLibrary(module);
 logline("SHARED_EXIT code=%d cleanup_complete=%u hardware_qualified=0\n",rc,rc!=24);
 if(logfile){int okay=fclose(logfile)==0;logfile=NULL;if(!okay&&rc==0)rc=23;}
 return rc;
}
