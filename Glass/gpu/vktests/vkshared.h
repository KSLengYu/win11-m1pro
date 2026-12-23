/* SPDX-License-Identifier: MIT
 * Actual Vulkan external-memory producer/consumer lifecycle. The model calls
 * this same body. No captured CDM, raw PFNs, CPU imported-memory copies or draw. */
#ifndef VKSHARED_H
#define VKSHARED_H
#include <vulkan/vulkan.h>
#include <stdint.h>
#include <string.h>
#include "vksha256.h"
#define SHARED_WORDS 65536u
#define SHARED_BYTES (SHARED_WORDS*4u)
#define SHARED_POISON 0xdeadbeefu
#define SHARED_API(X) \
 X(vkGetPhysicalDeviceMemoryProperties) X(vkGetPhysicalDeviceExternalBufferProperties) \
 X(vkCreateDevice) X(vkDestroyDevice) X(vkDeviceWaitIdle) X(vkGetDeviceQueue) \
 X(vkCreateBuffer) X(vkDestroyBuffer) X(vkGetBufferMemoryRequirements) \
 X(vkAllocateMemory) X(vkFreeMemory) X(vkBindBufferMemory) X(vkMapMemory) X(vkUnmapMemory) \
 X(vkGetMemoryWin32HandleKHR) X(vkCreateCommandPool) X(vkDestroyCommandPool) \
 X(vkAllocateCommandBuffers) X(vkBeginCommandBuffer) X(vkEndCommandBuffer) \
 X(vkCmdPipelineBarrier) X(vkCmdCopyBuffer) X(vkCreateFence) X(vkDestroyFence) \
 X(vkQueueSubmit) X(vkWaitForFences)
struct shared_api {
#define FIELD(n) PFN_##n n;
 SHARED_API(FIELD)
#undef FIELD
 int (*begin_instance)(unsigned,VkPhysicalDevice*,uint32_t*);
 void (*end_instance)(unsigned);
 void (*log)(const char*,...);
 int (*dump)(unsigned phase,const void *data,size_t bytes);
 int (*close_handle)(HANDLE);
};
static uint32_t shared_word(uint32_t i){return 0x89100000u|i;}
/* Standard Vulkan identity proof for each independently created instance. */
static int shared_identity(const VkPhysicalDeviceProperties2 *p,const VkPhysicalDeviceIDProperties *id,
                           const uint32_t expected[2],unsigned phase,uint8_t device_uuid[VK_UUID_SIZE],uint8_t driver_uuid[VK_UUID_SIZE])
{
 uint32_t got[2]={0};unsigned any_device=0,any_driver=0;memcpy(got,id->deviceLUID,sizeof(got));
 for(unsigned i=0;i<VK_UUID_SIZE;i++){any_device|=id->deviceUUID[i];any_driver|=id->driverUUID[i];}
 if((phase!=1&&phase!=2)||id->deviceLUIDValid!=VK_TRUE||id->deviceNodeMask!=1||got[0]!=expected[0]||got[1]!=expected[1]||
    p->properties.vendorID!=0x10005||p->properties.deviceID!=0x8142||
    memcmp(p->properties.deviceName,"Apple M5 (G17G C0)",sizeof "Apple M5 (G17G C0)")||!any_device||!any_driver)return 0;
 if(phase==2)return !memcmp(id->deviceUUID,device_uuid,VK_UUID_SIZE)&&!memcmp(id->driverUUID,driver_uuid,VK_UUID_SIZE);
 memcpy(device_uuid,id->deviceUUID,VK_UUID_SIZE);memcpy(driver_uuid,id->driverUUID,VK_UUID_SIZE);return 1;
}
/*0 success,23 clean failure,24 unknown GPU/instance/NT ownership retained.*/
static int shared_run(const struct shared_api *a)
{
 VkPhysicalDeviceMemoryProperties props={0}; HANDLE exported=NULL;
 VkDeviceSize exported_size=0;uint32_t exported_type=UINT32_MAX;
 VkDevice dev=VK_NULL_HANDLE;VkQueue queue=VK_NULL_HANDLE;
 VkBuffer buf[2]={0};VkDeviceMemory mem[2]={0};uint32_t *map[2]={0};
 VkCommandPool pool=VK_NULL_HANDLE;VkCommandBuffer cmd=VK_NULL_HANDLE;VkFence fence=VK_NULL_HANDLE;
 VkResult result=VK_SUCCESS;unsigned phase=0;int submitted=0,retired=0,rc=23;
 const char *stage="arguments";int instance_started=0;
 VkPhysicalDevice pd=VK_NULL_HANDLE;uint32_t family=UINT32_MAX;
 if(!a || !a->begin_instance || !a->end_instance || !a->log || !a->dump || !a->close_handle)return 23;
#define CALL(n,args) do{stage=#n;a->log("SHARED_CALL> phase=%u %s\n",phase,#n);result=a->n args;a->log("SHARED_CALL< phase=%u %s result=%d\n",phase,#n,result);if(result!=VK_SUCCESS)goto out;}while(0)
#define CREATE(n,args,owner) do{stage=#n;a->log("SHARED_CALL> phase=%u %s\n",phase,#n);result=a->n args;a->log("SHARED_CALL< phase=%u %s result=%d\n",phase,#n,result);if(result!=VK_SUCCESS){owner=0;goto out;}if(!(owner)){stage="null_success_handle";goto out;}}while(0)
 for(phase=1;phase<=2;phase++) {
  submitted=retired=0;stage="instance_begin";
  int instance_result=a->begin_instance(phase,&pd,&family);
  if(instance_result==24){a->log("SHARED_FAIL phase=%u stage=instance_begin retained=1 cleanup_complete=0\n",phase);return 24;}
  if(instance_result!=0)goto out;
  instance_started=1;
  if(!pd || family==UINT32_MAX)goto out;
#define REQUIRE(n) if(!a->n){stage="missing_" #n;goto out;}
  SHARED_API(REQUIRE)
#undef REQUIRE
 a->vkGetPhysicalDeviceMemoryProperties(pd,&props);
 if(!props.memoryTypeCount || props.memoryTypeCount>32)goto out;
 VkPhysicalDeviceExternalBufferInfo ei={.sType=VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_BUFFER_INFO,
   .usage=VK_BUFFER_USAGE_TRANSFER_SRC_BIT|VK_BUFFER_USAGE_TRANSFER_DST_BIT,
   .handleType=VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_BIT};
 VkExternalBufferProperties ep={.sType=VK_STRUCTURE_TYPE_EXTERNAL_BUFFER_PROPERTIES};
 a->vkGetPhysicalDeviceExternalBufferProperties(pd,&ei,&ep);
 uint32_t features=ep.externalMemoryProperties.externalMemoryFeatures;
 a->log("SHARED_CAPS phase=%u features=0x%x compatible=0x%x handle_type=2 bytes=%u\n",phase,features,
        ep.externalMemoryProperties.compatibleHandleTypes,SHARED_BYTES);
 stage="external_memory_capabilities";
 if((features&(VK_EXTERNAL_MEMORY_FEATURE_EXPORTABLE_BIT|VK_EXTERNAL_MEMORY_FEATURE_IMPORTABLE_BIT))!=
     (VK_EXTERNAL_MEMORY_FEATURE_EXPORTABLE_BIT|VK_EXTERNAL_MEMORY_FEATURE_IMPORTABLE_BIT) ||
    !(ep.externalMemoryProperties.compatibleHandleTypes&VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_BIT))goto out;

  float priority=1;const char *extensions[]={VK_KHR_EXTERNAL_MEMORY_WIN32_EXTENSION_NAME};
  VkDeviceQueueCreateInfo qi={.sType=VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,.queueFamilyIndex=family,
    .queueCount=1,.pQueuePriorities=&priority};
  VkDeviceCreateInfo di={.sType=VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,.queueCreateInfoCount=1,
    .pQueueCreateInfos=&qi,.enabledExtensionCount=1,.ppEnabledExtensionNames=extensions};
  a->log("SHARED_DEVICE_CREATE> phase=%u producer_destroyed=%u nt_owner=%u\n",phase,phase==2,exported!=NULL);
  CREATE(vkCreateDevice,(pd,&di,NULL,&dev),dev);
  a->vkGetDeviceQueue(dev,family,0,&queue);stage="queue";if(!queue)goto out;
  a->log("SHARED_DEVICE_CREATE< phase=%u complete=1\n",phase);
  for(unsigned b=0;b<2;b++) {
   int shared=(phase==1 ? b==1 : b==0);
   VkExternalMemoryBufferCreateInfo ex={.sType=VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO,
     .handleTypes=VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_BIT};
   VkBufferCreateInfo bi={.sType=VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,.pNext=shared?&ex:NULL,
     .size=SHARED_BYTES,.usage=shared?ei.usage:(b?VK_BUFFER_USAGE_TRANSFER_DST_BIT:VK_BUFFER_USAGE_TRANSFER_SRC_BIT)};
   CREATE(vkCreateBuffer,(dev,&bi,NULL,&buf[b]),buf[b]);
   VkMemoryRequirements mr={0};a->vkGetBufferMemoryRequirements(dev,buf[b],&mr);
   stage="memory_requirements";if(mr.size<SHARED_BYTES || !mr.alignment)goto out;
   uint32_t t=UINT32_MAX;
   if(shared && phase==2) {
    t=exported_type;
    if(t>=props.memoryTypeCount || !(mr.memoryTypeBits&(1u<<t)) || mr.size>exported_size || !exported)goto out;
   }else for(uint32_t i=0;i<props.memoryTypeCount;i++)if((mr.memoryTypeBits&(1u<<i)) &&
       (props.memoryTypes[i].propertyFlags&(VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT|VK_MEMORY_PROPERTY_HOST_COHERENT_BIT))==
        (VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT|VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)){t=i;break;}
   if(t==UINT32_MAX)goto out;
   VkMemoryDedicatedAllocateInfo dedicated={.sType=VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO,.buffer=buf[b]};
   VkExportMemoryAllocateInfo export_info={.sType=VK_STRUCTURE_TYPE_EXPORT_MEMORY_ALLOCATE_INFO,
     .pNext=&dedicated,.handleTypes=VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_BIT};
   VkImportMemoryWin32HandleInfoKHR import_info={.sType=VK_STRUCTURE_TYPE_IMPORT_MEMORY_WIN32_HANDLE_INFO_KHR,
     .pNext=&dedicated,.handleType=VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_BIT,.handle=exported};
   VkMemoryAllocateInfo mi={.sType=VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
     .pNext=shared?(phase==1?(const void*)&export_info:(const void*)&import_info):NULL,
     .allocationSize=shared&&phase==2?exported_size:mr.size,.memoryTypeIndex=t};
   CREATE(vkAllocateMemory,(dev,&mi,NULL,&mem[b]),mem[b]);
   CALL(vkBindBufferMemory,(dev,buf[b],mem[b],0));
   if(shared&&phase==1){exported_size=mi.allocationSize;exported_type=t;}
   if(!(shared&&phase==2)) {
    CREATE(vkMapMemory,(dev,mem[b],0,SHARED_BYTES,0,(void**)&map[b]),map[b]);
    for(uint32_t i=0;i<SHARED_WORDS;i++)map[b][i]=b?SHARED_POISON:shared_word(i);
   }
  }
  stage="mapping_ownership";
  if(phase==2 && map[0])goto out;
  if(phase==1) {
   uintptr_t x=(uintptr_t)map[0],y=(uintptr_t)map[1];
   if(x==y || (x<y?y-x:x-y)<SHARED_BYTES)goto out;
   for(uint32_t i=0;i<SHARED_WORDS;i++)if(map[0][i]!=shared_word(i)||map[1][i]!=SHARED_POISON)goto out;
   VkMemoryGetWin32HandleInfoKHR get={.sType=VK_STRUCTURE_TYPE_MEMORY_GET_WIN32_HANDLE_INFO_KHR,
     .memory=mem[1],.handleType=VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_BIT};
   CREATE(vkGetMemoryWin32HandleKHR,(dev,&get,&exported),exported);
   a->log("SHARED_EXPORT handle_type=2 owning_nt=1 allocation_size=%llu memory_type=%u\n",
          (unsigned long long)exported_size,exported_type);
  }
  char input[65],poison[65];
  if(phase==1)vksha256_hex(map[0],SHARED_BYTES,input);else strcpy(input,"imported_gpu_source_never_cpu_mapped");
  vksha256_hex(map[1],SHARED_BYTES,poison);
  a->log("SHARED_INPUT phase=%u source=%s poison_sha256=%s imported_cpu_map=0\n",phase,input,poison);
  VkCommandPoolCreateInfo pi={.sType=VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,.queueFamilyIndex=family};
  CREATE(vkCreateCommandPool,(dev,&pi,NULL,&pool),pool);
  VkCommandBufferAllocateInfo cai={.sType=VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
    .commandPool=pool,.level=VK_COMMAND_BUFFER_LEVEL_PRIMARY,.commandBufferCount=1};
  CREATE(vkAllocateCommandBuffers,(dev,&cai,&cmd),cmd);
  VkCommandBufferBeginInfo begin={.sType=VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,.flags=VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
  CALL(vkBeginCommandBuffer,(cmd,&begin));
  VkBufferMemoryBarrier barriers[2]={0};
  for(unsigned b=0;b<2;b++)barriers[b]=(VkBufferMemoryBarrier){.sType=VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER,
    .srcAccessMask=VK_ACCESS_HOST_WRITE_BIT,.dstAccessMask=b?VK_ACCESS_TRANSFER_WRITE_BIT:VK_ACCESS_TRANSFER_READ_BIT,
    .srcQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED,.dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED,.buffer=buf[b],.size=SHARED_BYTES};
  if(phase==2){barriers[0].srcAccessMask=0;barriers[0].srcQueueFamilyIndex=VK_QUEUE_FAMILY_EXTERNAL;barriers[0].dstQueueFamilyIndex=family;}
  a->vkCmdPipelineBarrier(cmd,VK_PIPELINE_STAGE_HOST_BIT|VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT,
                         0,0,NULL,2,barriers,0,NULL);
  a->log("SHARED_BARRIER phase=%u acquire_external=%u source_cpu_write=%u\n",phase,phase==2,phase==1);
  VkBufferCopy copy={.size=SHARED_BYTES};a->vkCmdCopyBuffer(cmd,buf[0],buf[1],1,&copy);
  a->log("SHARED_COPY phase=%u bytes=%u gpu=1\n",phase,SHARED_BYTES);
  barriers[1].srcAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT;barriers[1].dstAccessMask=VK_ACCESS_HOST_READ_BIT;
  if(phase==2)a->vkCmdPipelineBarrier(cmd,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_HOST_BIT,0,0,NULL,1,&barriers[1],0,NULL);
  if(phase==1) {
   barriers[1].dstAccessMask=0;barriers[1].srcQueueFamilyIndex=family;barriers[1].dstQueueFamilyIndex=VK_QUEUE_FAMILY_EXTERNAL;
   a->vkCmdPipelineBarrier(cmd,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,0,0,NULL,1,&barriers[1],0,NULL);
   a->log("SHARED_BARRIER phase=1 release_external=1\n");
  }
  CALL(vkEndCommandBuffer,(cmd));
  VkFenceCreateInfo fi={.sType=VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};CREATE(vkCreateFence,(dev,&fi,NULL,&fence),fence);
  VkSubmitInfo si={.sType=VK_STRUCTURE_TYPE_SUBMIT_INFO,.commandBufferCount=1,.pCommandBuffers=&cmd};
  submitted=1;CALL(vkQueueSubmit,(queue,1,&si,fence));
  CALL(vkWaitForFences,(dev,1,&fence,VK_TRUE,10000000000ULL));retired=1;
  if(phase==1) {
   /* Shared output belongs to EXTERNAL after release. Only the private source
    * is host-readable here; full end-to-end bytes are checked after acquire. */
   uint32_t source_wrong=0;
   for(uint32_t i=0;i<SHARED_WORDS;i++)source_wrong+=map[0][i]!=shared_word(i);
   a->log("SHARED_RELEASE_RETIRED phase=1 source_wrong=%u output_not_host_read=1\n",source_wrong);
   stage="private_source_oracle";if(source_wrong)goto out;
  }else {
   uint32_t wrong=0,poison_words=0;
   for(uint32_t i=0;i<SHARED_WORDS;i++){wrong+=map[1][i]!=shared_word(i);poison_words+=map[1][i]==SHARED_POISON;}
   char digest[65];vksha256_hex(map[1],SHARED_BYTES,digest);
   a->log("SHARED_OUTPUT phase=2 words=%u wrong=%u poison=%u source_wrong=0 sha256=%s\n",
          SHARED_WORDS,wrong,poison_words,digest);
   stage="output_dump";if(!a->dump(phase,map[1],SHARED_BYTES))goto out;
   stage="byte_oracle";if(wrong)goto out;
  }
  CALL(vkDeviceWaitIdle,(dev));
  a->vkDestroyFence(dev,fence,NULL);fence=0;a->vkDestroyCommandPool(dev,pool,NULL);pool=0;cmd=NULL;
  for(int b=1;b>=0;b--){if(map[b]){a->vkUnmapMemory(dev,mem[b]);map[b]=NULL;}a->vkDestroyBuffer(dev,buf[b],NULL);buf[b]=0;
    a->vkFreeMemory(dev,mem[b],NULL);mem[b]=0;}
  a->log("SHARED_DEVICE_DESTROY> phase=%u nt_owner=1\n",phase);
  a->vkDestroyDevice(dev,NULL);dev=NULL;queue=NULL;
  a->log("SHARED_DEVICE_DESTROY< phase=%u complete=1\n",phase);
  a->end_instance(phase);instance_started=0;pd=VK_NULL_HANDLE;
 }
 rc=0;
out:
 if(submitted&&!retired){a->log("SHARED_FAIL phase=%u stage=%s result=%d retained=1 cleanup_complete=0\n",phase,stage,result);return 24;}
 if(dev){
  if(fence)a->vkDestroyFence(dev,fence,NULL);if(pool)a->vkDestroyCommandPool(dev,pool,NULL);
  for(int b=1;b>=0;b--){if(map[b])a->vkUnmapMemory(dev,mem[b]);if(buf[b])a->vkDestroyBuffer(dev,buf[b],NULL);if(mem[b])a->vkFreeMemory(dev,mem[b],NULL);}
  a->vkDestroyDevice(dev,NULL);
 }
 if(instance_started){a->end_instance(phase);instance_started=0;}
 if(exported){if(!a->close_handle(exported)){a->log("SHARED_FAIL stage=close_nt_handle cleanup_complete=0\n");return 24;}
  a->log("SHARED_NT_CLOSE complete=1\n");}
 a->log("SHARED_RESULT=%s phase=%u stage=%s result=%d cleanup_complete=1 gpu_copies=%u\n",rc?"FAIL":"PASS",phase,stage,result,rc?0:2);
#undef CREATE
#undef CALL
 return rc;
}
#endif
