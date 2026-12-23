/* SPDX-License-Identifier: MIT */
/* Actual vkshared.h API workflow. Effects below are a strict Vulkan/NT-owner
 * model, not Windows, shader execution, firmware or cache-coherence proof. */
#define VK_NO_PROTOTYPES
#define VK_USE_64_BIT_PTR_DEFINES 0
#include <vulkan/vulkan_core.h>
#include <stdint.h>
#include <stdlib.h>
#include <stdio.h>
#include <stdarg.h>
#include <string.h>
#include <sanitizer/asan_interface.h>
typedef void *HANDLE,*HINSTANCE,*HWND,*HMONITOR;typedef const uint16_t *LPCWSTR;typedef uint32_t DWORD;typedef struct {uint32_t length;void*descriptor;int inherit;} SECURITY_ATTRIBUTES;
#include <vulkan/vulkan_win32.h>
#include "vkshared.h"
struct backing {unsigned char *data;unsigned refs;};
static struct {
 unsigned calls,fail_at,creates,destroys,submits,waits,violation,buf_index,mem_index;
 unsigned buffer_live[2],memory_live[2],mapped[2],pool,fence,command,copy,acquire,release,host_read,submitted,retired;
 VkDevice device;struct backing backing[4],*memory[2],*shared;unsigned next_backing,nt,closed,instance,instance_creates,instance_destroys;
 uint8_t device_uuid[VK_UUID_SIZE],driver_uuid[VK_UUID_SIZE];
 int effect,dump_fail,caps,import_size_fault,close_fail,identity_fault,begin_unknown,input_corrupt;
} m;
static unsigned checks,failures;static const char *output;static int quiet;
static void check(int ok,const char *s){checks++;failures+=!ok;printf("%s %s\n",ok?"PASS":"FAIL",s);}
static void lg(const char *fmt,...){if(quiet)return;va_list a;va_start(a,fmt);vprintf(fmt,a);va_end(a);}
static int fail(void){return ++m.calls==m.fail_at;}
static void valid(VkDevice d){if(!m.instance||!d||d!=m.device)m.violation++;}
static unsigned ix(uint64_t h){if(h<1||h>2){m.violation++;return 0;}return (unsigned)h-1;}
static void release_backing(struct backing *b){if(!b||!b->refs){m.violation++;return;}if(!--b->refs){free(b->data);b->data=NULL;}}
static void reset(unsigned n){for(unsigned i=0;i<4;i++)free(m.backing[i].data);memset(&m,0,sizeof(m));m.fail_at=n;m.caps=6;}
static void VKAPI_CALL props(VkPhysicalDevice p,VkPhysicalDeviceMemoryProperties*out){(void)p;memset(out,0,sizeof(*out));out->memoryTypeCount=1;out->memoryTypes[0].propertyFlags=VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT|VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;}
static void VKAPI_CALL external(VkPhysicalDevice p,const VkPhysicalDeviceExternalBufferInfo*i,VkExternalBufferProperties*out){(void)p;if(i->handleType!=2||i->usage!=3)m.violation++;out->externalMemoryProperties.externalMemoryFeatures=m.caps;out->externalMemoryProperties.compatibleHandleTypes=2;}
static VkResult VKAPI_CALL create_device(VkPhysicalDevice p,const VkDeviceCreateInfo*i,const VkAllocationCallbacks*a,VkDevice*out){(void)p;(void)a;if(fail()){*out=(void*)999;return VK_ERROR_INITIALIZATION_FAILED;}
 if(m.device||m.creates!=m.destroys||i->enabledExtensionCount!=1||strcmp(i->ppEnabledExtensionNames[0],VK_KHR_EXTERNAL_MEMORY_WIN32_EXTENSION_NAME))m.violation++;
 if(m.creates && (!m.nt||m.closed||m.destroys!=1||m.instance_destroys!=1))m.violation++;
 m.creates++;m.device=(void*)(uintptr_t)(0x100+m.creates);*out=m.device;m.buf_index=m.mem_index=m.copy=m.acquire=m.release=m.host_read=m.submitted=m.retired=0;return 0;}
static void VKAPI_CALL destroy_device(VkDevice d,const VkAllocationCallbacks*a){(void)a;valid(d);if(m.pool||m.fence||m.command||m.buffer_live[0]||m.buffer_live[1]||m.memory_live[0]||m.memory_live[1]||(m.submitted&&!m.retired))m.violation++;m.device=NULL;m.destroys++;}
static VkResult VKAPI_CALL idle(VkDevice d){valid(d);if(!m.retired)m.violation++;return fail()?VK_ERROR_DEVICE_LOST:0;}
static void VKAPI_CALL queue(VkDevice d,uint32_t f,uint32_t i,VkQueue*q){valid(d);if(f||i)m.violation++;*q=(void*)4;}
static VkResult VKAPI_CALL create_buffer(VkDevice d,const VkBufferCreateInfo*i,const VkAllocationCallbacks*a,VkBuffer*out){(void)a;valid(d);if(fail()){*out=999;return -1;}unsigned n=m.buf_index++;if(n>1||i->size!=SHARED_BYTES){m.violation++;return -1;}
 int shared=m.creates==1?n==1:n==0;const VkExternalMemoryBufferCreateInfo*ex=i->pNext;if(shared?(!ex||ex->handleTypes!=2||i->usage!=3):(ex!=NULL))m.violation++;m.buffer_live[n]=1;*out=n+1;return 0;}
static void VKAPI_CALL requirements(VkDevice d,VkBuffer b,VkMemoryRequirements*r){valid(d);(void)ix(b);*r=(VkMemoryRequirements){.size=SHARED_BYTES+(m.import_size_fault&&m.creates==2&&b==1?65536:0),.alignment=65536,.memoryTypeBits=1};}
static VkResult VKAPI_CALL alloc(VkDevice d,const VkMemoryAllocateInfo*i,const VkAllocationCallbacks*a,VkDeviceMemory*out){(void)a;valid(d);if(fail()){*out=999;return -1;}unsigned n=m.mem_index++;if(n>1){m.violation++;return -1;}int shared=m.creates==1?n==1:n==0;
 if(i->allocationSize!=SHARED_BYTES||i->memoryTypeIndex)m.violation++;
 if(shared){const VkBaseInStructure*ext=i->pNext;const VkMemoryDedicatedAllocateInfo*di=ext?(const void*)ext->pNext:NULL;
  if(!di||di->sType!=VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO||di->buffer!=n+1||di->image)m.violation++;}
 struct backing *b=NULL;if(shared&&m.creates==2){const VkImportMemoryWin32HandleInfoKHR*im=i->pNext;
  if(!im||im->sType!=VK_STRUCTURE_TYPE_IMPORT_MEMORY_WIN32_HANDLE_INFO_KHR||im->handleType!=2||im->handle!=(void*)0x45||!m.nt||m.destroys!=1)m.violation++;
  b=m.shared;if(!b||!b->data){m.violation++;return -1;}b->refs++;
 }else{b=&m.backing[m.next_backing++];b->data=malloc(SHARED_BYTES);b->refs=1;
  if(shared){const VkExportMemoryAllocateInfo*ex=i->pNext;if(!ex||ex->handleTypes!=2)m.violation++;m.shared=b;}
  else if(i->pNext)m.violation++;}
 m.memory[n]=b;m.memory_live[n]=1;*out=n+1;return 0;}
static VkResult VKAPI_CALL bind(VkDevice d,VkBuffer b,VkDeviceMemory mem,VkDeviceSize o){valid(d);if(b!=mem||o)m.violation++;return fail()?-1:0;}
static VkResult VKAPI_CALL map(VkDevice d,VkDeviceMemory h,VkDeviceSize o,VkDeviceSize n,VkMemoryMapFlags f,void**out){valid(d);if(fail()){*out=(void*)999;return -1;}unsigned i=ix(h);if(o||n!=SHARED_BYTES||f||(m.creates==2&&i==0))m.violation++;m.mapped[i]=1;*out=m.memory[i]->data;if(m.input_corrupt&&m.creates==1&&i==1)m.memory[0]->data[0]^=1;return 0;}
static void VKAPI_CALL unmap(VkDevice d,VkDeviceMemory h){valid(d);unsigned i=ix(h);if(!m.mapped[i])m.violation++;m.mapped[i]=0;}
static void VKAPI_CALL destroy_buffer(VkDevice d,VkBuffer h,const VkAllocationCallbacks*a){valid(d);(void)a;unsigned i=ix(h);if(!m.buffer_live[i]||m.command)m.violation++;m.buffer_live[i]=0;}
static void VKAPI_CALL free_mem(VkDevice d,VkDeviceMemory h,const VkAllocationCallbacks*a){valid(d);(void)a;unsigned i=ix(h);if(!m.memory_live[i]||m.buffer_live[i]||m.mapped[i])m.violation++;m.memory_live[i]=0;release_backing(m.memory[i]);m.memory[i]=NULL;}
static VkResult VKAPI_CALL export_mem(VkDevice d,const VkMemoryGetWin32HandleInfoKHR*i,HANDLE*out){valid(d);if(fail()){*out=(void*)999;return -1;}if(i->handleType!=2||i->memory!=2||m.creates!=1||m.nt||!m.shared)m.violation++;m.shared->refs++;m.nt=1;*out=(void*)0x45;return 0;}
static int close_nt(HANDLE h){if(m.close_fail)return 0;if(h!=(void*)0x45||!m.nt||m.closed)m.violation++;m.closed++;m.nt=0;release_backing(m.shared);return 1;}
static VkResult VKAPI_CALL pool_create(VkDevice d,const VkCommandPoolCreateInfo*i,const VkAllocationCallbacks*a,VkCommandPool*out){valid(d);(void)a;if(fail()){*out=999;return -1;}if(i->queueFamilyIndex)m.violation++;m.pool=1;*out=10;return 0;}
static VkResult VKAPI_CALL cmd_alloc(VkDevice d,const VkCommandBufferAllocateInfo*i,VkCommandBuffer*out){valid(d);if(fail()){*out=(void*)999;return -1;}if(i->commandPool!=10||i->commandBufferCount!=1||i->level)m.violation++;m.command=1;*out=(void*)11;return 0;}
static VkResult VKAPI_CALL begin(VkCommandBuffer c,const VkCommandBufferBeginInfo*i){(void)c;(void)i;return fail()?-1:0;}
static VkResult VKAPI_CALL end(VkCommandBuffer c){(void)c;return fail()?-1:0;}
static void VKAPI_CALL barrier(VkCommandBuffer c,VkPipelineStageFlags s,VkPipelineStageFlags d,VkDependencyFlags f,uint32_t mc,const VkMemoryBarrier*mb,uint32_t bc,const VkBufferMemoryBarrier*b,uint32_t ic,const VkImageMemoryBarrier*ib){(void)c;(void)s;(void)d;(void)mb;(void)ib;if(f||mc||ic||!bc)m.violation++;
 for(unsigned i=0;i<bc;i++){if(b[i].size!=SHARED_BYTES)m.violation++;
  if(b[i].srcQueueFamilyIndex==VK_QUEUE_FAMILY_EXTERNAL){if(m.creates!=2||b[i].dstQueueFamilyIndex||b[i].buffer!=1||b[i].srcAccessMask||b[i].dstAccessMask!=VK_ACCESS_TRANSFER_READ_BIT)m.violation++;m.acquire++;}
  if(b[i].dstQueueFamilyIndex==VK_QUEUE_FAMILY_EXTERNAL){if(m.creates!=1||b[i].srcQueueFamilyIndex||b[i].buffer!=2||b[i].srcAccessMask!=VK_ACCESS_TRANSFER_WRITE_BIT||b[i].dstAccessMask)m.violation++;m.release++;}
  if(b[i].buffer==2&&b[i].srcAccessMask==VK_ACCESS_TRANSFER_WRITE_BIT&&b[i].dstAccessMask==VK_ACCESS_HOST_READ_BIT)m.host_read++;
 }}
static void VKAPI_CALL copy(VkCommandBuffer c,VkBuffer s,VkBuffer d,uint32_t n,const VkBufferCopy*r){(void)c;if(s!=1||d!=2||n!=1||r->size!=SHARED_BYTES||r->srcOffset||r->dstOffset||m.copy)m.violation++;m.copy++;}
static VkResult VKAPI_CALL fence_create(VkDevice d,const VkFenceCreateInfo*i,const VkAllocationCallbacks*a,VkFence*out){valid(d);(void)i;(void)a;if(fail()){*out=999;return -1;}m.fence=1;*out=12;return 0;}
static VkResult VKAPI_CALL submit(VkQueue q,uint32_t n,const VkSubmitInfo*i,VkFence f){(void)q;if(n!=1||i->commandBufferCount!=1||f!=12||m.copy!=1||m.host_read!=(m.creates==2)||(m.creates==1?m.release!=1:m.acquire!=1))m.violation++;m.submitted=1;m.submits++;return fail()?VK_ERROR_DEVICE_LOST:0;}
static VkResult VKAPI_CALL wait_fence(VkDevice d,uint32_t n,const VkFence*f,VkBool32 all,uint64_t timeout){valid(d);if(n!=1||*f!=12||!all||timeout!=10000000000ULL||!m.submitted)m.violation++;m.waits++;if(fail())return VK_TIMEOUT;
 if(m.creates==2)__asan_unpoison_memory_region(m.memory[0]->data,SHARED_BYTES);
 if(m.effect!=1 && !(m.effect==3&&m.creates==1) && !(m.effect==4&&m.creates==2))memcpy(m.memory[1]->data,m.memory[0]->data,SHARED_BYTES);
 if(m.effect==2&&m.creates==2)m.memory[1]->data[103]^=1;
 if(m.creates==1)__asan_poison_memory_region(m.memory[1]->data,SHARED_BYTES);
 m.retired=1;return 0;}
static void VKAPI_CALL fence_destroy(VkDevice d,VkFence f,const VkAllocationCallbacks*a){valid(d);(void)a;if(f!=12||!m.fence||(m.submitted&&!m.retired))m.violation++;m.fence=0;}
static void VKAPI_CALL pool_destroy(VkDevice d,VkCommandPool p,const VkAllocationCallbacks*a){valid(d);(void)a;if(p!=10||!m.pool||(m.submitted&&!m.retired))m.violation++;m.pool=m.command=0;}
static int dump(unsigned phase,const void *data,size_t n){if(m.dump_fail)return 0;if(phase!=2||m.creates!=2||!m.acquire||!m.retired||n!=SHARED_BYTES)m.violation++;
 if(!quiet){char path[2048];snprintf(path,sizeof(path),"%s/shared-phase%u.bin",output,phase);FILE*f=fopen(path,"wb");if(!f)return 0;int ok=fwrite(data,1,n,f)==n;ok&=fclose(f)==0;char hash[65];vksha256_hex(data,n,hash);lg("SHARED_DUMP phase=%u bytes=%zu sha256=%s complete=%u\n",phase,n,hash,ok);return ok;}return 1;}
static int begin_instance(unsigned phase,VkPhysicalDevice *pd,uint32_t *family){
 if(fail())return 23;
 if(m.instance||m.device||m.instance_creates!=m.instance_destroys||(phase==2&&!m.nt))m.violation++;
 m.instance=phase;m.instance_creates++;
 if(m.begin_unknown==(int)phase)return 24;
 lg("SHARED_INSTANCE_CREATE> phase=%u\n",phase);
 VkPhysicalDeviceProperties2 p={.sType=VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};
 VkPhysicalDeviceIDProperties id={.sType=VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES,.deviceLUIDValid=1,.deviceNodeMask=1};
 p.properties.vendorID=0x10005;p.properties.deviceID=0x8142;strcpy(p.properties.deviceName,"Apple M5 (G17G C0)");
 uint32_t expected[2]={0x12345678,0x01234567};memcpy(id.deviceLUID,expected,sizeof(expected));memset(id.deviceUUID,0x11,16);memset(id.driverUUID,0x22,16);
 if(phase==2)switch(m.identity_fault){case 1:id.deviceUUID[0]^=1;break;case 2:id.driverUUID[0]^=1;break;case 3:id.deviceLUID[0]^=1;break;case 4:id.deviceLUIDValid=0;break;case 5:id.deviceNodeMask=3;break;case 6:p.properties.vendorID++;break;case 7:p.properties.deviceID++;break;case 8:p.properties.deviceName[0]='X';break;case 9:memset(id.deviceUUID,0,16);break;case 10:memset(id.driverUUID,0,16);break;case 11:id.deviceLUIDValid=2;break;}
 if(!shared_identity(&p,&id,expected,phase,m.device_uuid,m.driver_uuid)){m.instance=0;m.instance_destroys++;return 23;}
 lg("SHARED_IDENTITY phase=%u valid=1 node_mask=1 luid=01234567:12345678 expected=01234567:12345678 device_uuid=11111111111111111111111111111111 driver_uuid=22222222222222222222222222222222 result=PASS\n",phase);
 *pd=(void*)(uintptr_t)(0x20+phase);*family=0;lg("SHARED_INSTANCE_CREATE< phase=%u complete=1\n",phase);return 0;
}
static void end_instance(unsigned phase){
 if(m.device||m.instance!=phase||m.instance_creates!=m.instance_destroys+1)m.violation++;
 lg("SHARED_INSTANCE_DESTROY> phase=%u\n",phase);m.instance=0;m.instance_destroys++;
 lg("SHARED_INSTANCE_DESTROY< phase=%u complete=1\n",phase);
}
#define BIND(n,f) .n=f
static struct shared_api api={
 BIND(vkGetPhysicalDeviceMemoryProperties,props),BIND(vkGetPhysicalDeviceExternalBufferProperties,external),BIND(vkCreateDevice,create_device),BIND(vkDestroyDevice,destroy_device),BIND(vkDeviceWaitIdle,idle),BIND(vkGetDeviceQueue,queue),BIND(vkCreateBuffer,create_buffer),BIND(vkDestroyBuffer,destroy_buffer),BIND(vkGetBufferMemoryRequirements,requirements),BIND(vkAllocateMemory,alloc),BIND(vkFreeMemory,free_mem),BIND(vkBindBufferMemory,bind),BIND(vkMapMemory,map),BIND(vkUnmapMemory,unmap),BIND(vkGetMemoryWin32HandleKHR,export_mem),BIND(vkCreateCommandPool,pool_create),BIND(vkDestroyCommandPool,pool_destroy),BIND(vkAllocateCommandBuffers,cmd_alloc),BIND(vkBeginCommandBuffer,begin),BIND(vkEndCommandBuffer,end),BIND(vkCmdPipelineBarrier,barrier),BIND(vkCmdCopyBuffer,copy),BIND(vkCreateFence,fence_create),BIND(vkDestroyFence,fence_destroy),BIND(vkQueueSubmit,submit),BIND(vkWaitForFences,wait_fence),.log=lg,.dump=dump,.close_handle=close_nt,.begin_instance=begin_instance,.end_instance=end_instance};
int main(int argc,char**argv){if(argc!=2)return 2;output=argv[1];reset(0);int rc=shared_run(&api);unsigned calls=m.calls;
 check(rc==0&&!m.violation&&m.creates==2&&m.destroys==2&&m.submits==2&&m.waits==2&&m.closed==1&&!m.nt&&m.shared->data==NULL&&m.instance_creates==2&&m.instance_destroys==2&&!m.instance,"actual producer export destroy consumer import GPU-copy lifecycle");quiet=1;
 for(unsigned i=1;i<=calls;i++){reset(i);rc=shared_run(&api);check(rc!=0&&!m.violation,"each actual fallible API refuses without ownership violation");if(rc==24)check(m.device&&m.submitted&&!m.retired,"unknown completion visibly retains active device");else check(!m.device&&!m.nt&&!m.instance&&m.instance_creates==m.instance_destroys,"known pre-submit or retired failure cleans all ownership");}
 for(unsigned caps=0;caps<6;caps++){reset(0);m.caps=caps;rc=shared_run(&api);check(rc!=0&&!m.creates,"non bidirectional external support refused before device");}
 reset(0);m.caps=7;rc=shared_run(&api);check(rc==0&&!m.violation&&!m.nt,"dedicated-only export import requires exact matching buffer allocation chain");
 reset(0);m.import_size_fault=1;rc=shared_run(&api);check(rc!=0&&!m.violation&&!m.nt&&!m.device,"import requirements cannot exceed original payload");
 for(unsigned effect=1;effect<=4;effect++){reset(0);m.effect=effect;rc=shared_run(&api);check(rc!=0&&!m.violation&&!m.nt&&!m.device,"poison or corrupt GPU copy cannot pass");}
 reset(0);m.input_corrupt=1;rc=shared_run(&api);check(rc!=0&&!m.submits&&!m.violation&&!m.nt&&!m.device,"corrupt private source refused before first submit");
 reset(0);m.dump_fail=1;rc=shared_run(&api);check(rc!=0&&!m.violation&&!m.nt&&!m.device,"missing artifact cannot pass");
 for(unsigned f=1;f<=11;f++){reset(0);m.identity_fault=f;rc=shared_run(&api);check(rc!=0&&!m.violation&&!m.instance&&!m.device&&!m.nt&&m.creates==1,"second-instance UUID/LUID/adapter refusal closes retained NT owner without consumer work");}
 reset(0);m.begin_unknown=2;rc=shared_run(&api);check(rc==24&&!m.violation&&m.instance==2&&!m.device&&m.nt,"unknown consumer instance cleanup preserves its module and retained NT owner");
 reset(0);m.close_fail=1;rc=shared_run(&api);check(rc==24 && !m.violation && m.nt && !m.device,"failed NT close retains uncertain ownership and never claims cleanup");
 reset(0);printf("RESULT %s %u checks %u failures\n",failures?"FAIL":"PASS",checks,failures);return failures?1:0;}
