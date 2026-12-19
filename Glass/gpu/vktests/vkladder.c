/* SPDX-License-Identifier: MIT */
/*
 * vkladder -- the compute readback ladder: one rung per run, one dispatch per
 * submit, each rung's result classified as PASS, WRONG (it ran; the bytes are
 * not the expected ones), REFUSED (the submit or its fence failed), TIMEOUT or
 * UNSUPPORTED. One source for Windows (vulkan-1.dll) and Linux AArch64
 * (libvulkan.so.1).
 *
 * Rungs (Honeykrisp on G17G runs every one of them as compute):
 *   const    a compute shader writes 0xC0FFEE00+i into a host-visible
 *            storage buffer; read back through the mapping. No copy at all.
 *   copybuf  vkCmdCopyBuffer host-visible -> host-visible (Honeykrisp:
 *            libagx_copy_uint4, one dispatch for 16-byte aligned sizes).
 *   img2buf  a render-pass clear fills a 256x256 OPTIMAL BGRA8 image, then in
 *            its own submit vkCmdCopyImageToBuffer reads it. On G17G this is a
 *            texel fetch: it needs the sampler heap, which the stock M5 kernel
 *            refuses on compute.
 *   copyimg  the same clear into an UNCOMPRESSED (STORAGE usage) RGBA8 OPTIMAL
 *            image, then vkCmdCopyImage into a LINEAR host-visible image read
 *            row by row. Honeykrisp's raw tiled copier: compute, no sampler.
 *
 * The stock e50ba38 kernel admits compute only after a render has run, so
 * const/copybuf first submit a clear-only render (--no-prime skips it). Every
 * destination is poisoned with 0xDEADBEEF first: an all-poison WRONG means
 * the work never landed. Output, one line to grep:
 *   LADDER step=const result=PASS stage=work vkresult=VK_SUCCESS correct=65536
 *          wrong=0 poison=0 fnv32=... sha256=...
 * Exit codes: 0 PASS, 1 WRONG, 2 REFUSED, 3 TIMEOUT, 4 UNSUPPORTED, 5 setup.
 */
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include "vkplat_posix.h"
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "vkmini.h"
#ifdef _WIN32
#include "vkfault.h"
#endif
#include "vksha256.h"
#include "vkcompute_const_comp.h"   /* vkcompute_const_spv[]: dst[i] = 0xC0FFEE00 + i */

#ifndef VK_ERROR_OUT_OF_DEVICE_MEMORY
#define VK_ERROR_OUT_OF_DEVICE_MEMORY (-2)
#endif
#ifndef VK_ERROR_MEMORY_MAP_FAILED
#define VK_ERROR_MEMORY_MAP_FAILED (-5)
#endif
#ifndef VK_ERROR_FORMAT_NOT_SUPPORTED
#define VK_ERROR_FORMAT_NOT_SUPPORTED (-11)
#endif
#ifndef VK_ERROR_UNKNOWN
#define VK_ERROR_UNKNOWN (-13)
#endif

#define W 256u
#define H 256u
#define N (W * H)
#define POISON 0xDEADBEEFu
#define FENCE_NS 10000000000ULL

static PFN_vkGetInstanceProcAddr gipa;
static VkInstance inst;
static VkDevice dev;
static VkPhysicalDeviceMemoryProperties memprops;

#define DECL(n) static PFN_##n pfn_##n
DECL(vkCreateInstance); DECL(vkEnumeratePhysicalDevices); DECL(vkGetPhysicalDeviceProperties);
DECL(vkGetPhysicalDeviceQueueFamilyProperties); DECL(vkGetPhysicalDeviceMemoryProperties);
DECL(vkGetPhysicalDeviceFormatProperties); DECL(vkCreateDevice); DECL(vkGetDeviceQueue);
DECL(vkCreateBuffer); DECL(vkGetBufferMemoryRequirements); DECL(vkAllocateMemory);
DECL(vkBindBufferMemory); DECL(vkMapMemory); DECL(vkUnmapMemory);
DECL(vkInvalidateMappedMemoryRanges);
DECL(vkCreateImage); DECL(vkGetImageMemoryRequirements); DECL(vkBindImageMemory);
DECL(vkCreateImageView); DECL(vkGetImageSubresourceLayout);
DECL(vkCreateRenderPass); DECL(vkCreateFramebuffer);
DECL(vkCreateShaderModule); DECL(vkCreateDescriptorSetLayout); DECL(vkCreatePipelineLayout);
DECL(vkCreateComputePipelines); DECL(vkCreateDescriptorPool); DECL(vkAllocateDescriptorSets);
DECL(vkUpdateDescriptorSets);
DECL(vkCreateCommandPool); DECL(vkAllocateCommandBuffers); DECL(vkBeginCommandBuffer);
DECL(vkEndCommandBuffer); DECL(vkCmdBeginRenderPass); DECL(vkCmdEndRenderPass);
DECL(vkCmdBindPipeline); DECL(vkCmdBindDescriptorSets); DECL(vkCmdPushConstants);
DECL(vkCmdDispatch); DECL(vkCmdCopyBuffer); DECL(vkCmdCopyImageToBuffer); DECL(vkCmdCopyImage);
DECL(vkCmdPipelineBarrier); DECL(vkCreateFence); DECL(vkResetFences); DECL(vkWaitForFences);
DECL(vkQueueSubmit);
#undef DECL
#define GET(n) do { pfn_##n = (PFN_##n)(void *)gipa(inst, #n); \
    if (!pfn_##n) { printf("FAIL: entry point missing: %s\n", #n); return 5; } } while (0)

static const char *g_step = "?";
static VkQueue g_queue;
static VkCommandPool g_pool;
static VkFence g_fence;

static int verdict(const char *result, const char *stage, VkResult r, int code)
{
    printf("LADDER step=%s result=%s stage=%s vkresult=%s\n", g_step, result, stage, vkres(r));
    return code;
}

static uint32_t memtype(uint32_t bits, uint32_t want)
{
    for (uint32_t i = 0; i < memprops.memoryTypeCount; i++)
        if ((bits & (1u << i)) && (memprops.memoryTypes[i].propertyFlags & want) == want)
            return i;
    return 0xFFFFFFFFu;
}

static int alloc_bind(VkMemoryRequirements *mr, uint32_t want, VkDeviceMemory *mem)
{
    uint32_t t = memtype(mr->memoryTypeBits, want);
    if (t == 0xFFFFFFFFu) return 0;
    VkMemoryAllocateInfo mai;
    memset(&mai, 0, sizeof mai);
    mai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    mai.allocationSize = mr->size;
    mai.memoryTypeIndex = t;
    return pfn_vkAllocateMemory(dev, &mai, NULL, mem) == VK_SUCCESS;
}

/* Host-visible, coherent buffer, poisoned. */
static int make_buffer(VkDeviceSize size, uint32_t usage, VkBuffer *buf, VkDeviceMemory *mem, uint32_t **map)
{
    VkBufferCreateInfo bci;
    memset(&bci, 0, sizeof bci);
    bci.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    bci.size = size;
    bci.usage = usage;
    if (pfn_vkCreateBuffer(dev, &bci, NULL, buf) != VK_SUCCESS) return 0;
    VkMemoryRequirements mr;
    pfn_vkGetBufferMemoryRequirements(dev, *buf, &mr);
    if (!alloc_bind(&mr, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, mem))
        return 0;
    if (pfn_vkBindBufferMemory(dev, *buf, *mem, 0) != VK_SUCCESS) return 0;
    if (pfn_vkMapMemory(dev, *mem, 0, VK_WHOLE_SIZE, 0, (void **)map) != VK_SUCCESS) return 0;
    for (VkDeviceSize i = 0; i < size / 4; i++) (*map)[i] = POISON;
    return 1;
}

static VkCommandBuffer begin(void)
{
    VkCommandBufferAllocateInfo cbai;
    memset(&cbai, 0, sizeof cbai);
    cbai.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    cbai.commandPool = g_pool;
    cbai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cbai.commandBufferCount = 1;
    VkCommandBuffer cb = NULL;
    if (pfn_vkAllocateCommandBuffers(dev, &cbai, &cb) != VK_SUCCESS) return NULL;
    VkCommandBufferBeginInfo bi;
    memset(&bi, 0, sizeof bi);
    bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    if (pfn_vkBeginCommandBuffer(cb, &bi) != VK_SUCCESS) return NULL;
    return cb;
}

/* Submit one command buffer and wait: 0 ok, else the verdict exit code. */
static int submit(VkCommandBuffer cb, const char *stage)
{
    VkResult r = pfn_vkEndCommandBuffer(cb);
    if (r != VK_SUCCESS) return verdict("REFUSED", stage, r, 2);
    VkSubmitInfo si;
    memset(&si, 0, sizeof si);
    si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    si.commandBufferCount = 1;
    si.pCommandBuffers = &cb;
    pfn_vkResetFences(dev, 1, &g_fence);
    r = pfn_vkQueueSubmit(g_queue, 1, &si, g_fence);
    if (r != VK_SUCCESS) return verdict("REFUSED", stage, r, 2);
    r = pfn_vkWaitForFences(dev, 1, &g_fence, 1, FENCE_NS);
    if (r == VK_TIMEOUT) return verdict("TIMEOUT", stage, r, 3);
    if (r != VK_SUCCESS) return verdict("REFUSED", stage, r, 2);
    printf("submit %s: completed\n", stage);
    return 0;
}

static void image_barrier(VkCommandBuffer cb, VkImage img, uint32_t old_layout, uint32_t new_layout,
                          uint32_t src_access, uint32_t dst_access, uint32_t src_stage, uint32_t dst_stage)
{
    VkImageMemoryBarrier b;
    memset(&b, 0, sizeof b);
    b.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    b.srcAccessMask = src_access;
    b.dstAccessMask = dst_access;
    b.oldLayout = old_layout;
    b.newLayout = new_layout;
    b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = img;
    b.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    b.subresourceRange.levelCount = 1;
    b.subresourceRange.layerCount = 1;
    pfn_vkCmdPipelineBarrier(cb, src_stage, dst_stage, 0, 0, NULL, 0, NULL, 1, &b);
}

/* A WxH OPTIMAL image, cleared by a render pass to `clear` (UNORM bytes
 * 0x40,0x80,0xC0,0xFF in R,G,B,A), left in TRANSFER_SRC_OPTIMAL. This one
 * render submit is also what primes the M5 kernel for compute. */
static int render_clear(uint32_t format, uint32_t usage, VkImage *out_img)
{
    VkImageCreateInfo ici;
    memset(&ici, 0, sizeof ici);
    ici.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    ici.imageType = VK_IMAGE_TYPE_2D;
    ici.format = format;
    ici.extent.width = W; ici.extent.height = H; ici.extent.depth = 1;
    ici.mipLevels = 1; ici.arrayLayers = 1;
    ici.samples = VK_SAMPLE_COUNT_1_BIT;
    ici.tiling = VK_IMAGE_TILING_OPTIMAL;
    ici.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | usage;
    VkImage img = 0;
    VkResult r = pfn_vkCreateImage(dev, &ici, NULL, &img);
    if (r != VK_SUCCESS) return verdict("UNSUPPORTED", "render-image", r, 4);
    VkMemoryRequirements mr;
    pfn_vkGetImageMemoryRequirements(dev, img, &mr);
    VkDeviceMemory mem = 0;
    if (!alloc_bind(&mr, 0, &mem) || pfn_vkBindImageMemory(dev, img, mem, 0) != VK_SUCCESS)
        return verdict("UNSUPPORTED", "render-memory", VK_ERROR_OUT_OF_DEVICE_MEMORY, 4);
    VkImageViewCreateInfo ivci;
    memset(&ivci, 0, sizeof ivci);
    ivci.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    ivci.image = img;
    ivci.viewType = VK_IMAGE_VIEW_TYPE_2D;
    ivci.format = format;
    ivci.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    ivci.subresourceRange.levelCount = 1;
    ivci.subresourceRange.layerCount = 1;
    VkImageView view = 0;
    if (pfn_vkCreateImageView(dev, &ivci, NULL, &view) != VK_SUCCESS)
        return verdict("UNSUPPORTED", "render-view", VK_ERROR_UNKNOWN, 4);
    VkAttachmentDescription att;
    memset(&att, 0, sizeof att);
    att.format = format;
    att.samples = VK_SAMPLE_COUNT_1_BIT;
    att.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    att.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    att.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    att.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    att.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    att.finalLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    VkAttachmentReference ref = { 0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL };
    VkSubpassDescription sub;
    memset(&sub, 0, sizeof sub);
    sub.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    sub.colorAttachmentCount = 1;
    sub.pColorAttachments = &ref;
    VkRenderPassCreateInfo rpci;
    memset(&rpci, 0, sizeof rpci);
    rpci.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
    rpci.attachmentCount = 1;
    rpci.pAttachments = &att;
    rpci.subpassCount = 1;
    rpci.pSubpasses = &sub;
    VkRenderPass rp = 0;
    if (pfn_vkCreateRenderPass(dev, &rpci, NULL, &rp) != VK_SUCCESS)
        return verdict("UNSUPPORTED", "render-pass", VK_ERROR_UNKNOWN, 4);
    VkFramebufferCreateInfo fbci;
    memset(&fbci, 0, sizeof fbci);
    fbci.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
    fbci.renderPass = rp;
    fbci.attachmentCount = 1;
    fbci.pAttachments = &view;
    fbci.width = W; fbci.height = H; fbci.layers = 1;
    VkFramebuffer fb = 0;
    if (pfn_vkCreateFramebuffer(dev, &fbci, NULL, &fb) != VK_SUCCESS)
        return verdict("UNSUPPORTED", "render-framebuffer", VK_ERROR_UNKNOWN, 4);
    VkCommandBuffer cb = begin();
    if (!cb) return verdict("REFUSED", "render-record", VK_ERROR_UNKNOWN, 2);
    VkClearValue clear;
    memset(&clear, 0, sizeof clear);
    clear.color.float32[0] = 64.0f / 255.0f;
    clear.color.float32[1] = 128.0f / 255.0f;
    clear.color.float32[2] = 192.0f / 255.0f;
    clear.color.float32[3] = 1.0f;
    VkRenderPassBeginInfo rpbi;
    memset(&rpbi, 0, sizeof rpbi);
    rpbi.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
    rpbi.renderPass = rp;
    rpbi.framebuffer = fb;
    rpbi.renderArea.extent.width = W;
    rpbi.renderArea.extent.height = H;
    rpbi.clearValueCount = 1;
    rpbi.pClearValues = &clear;
    pfn_vkCmdBeginRenderPass(cb, &rpbi, VK_SUBPASS_CONTENTS_INLINE);
    pfn_vkCmdEndRenderPass(cb);
    int rc = submit(cb, "render");
    if (rc) return rc;
    *out_img = img;
    return 0;
}

/* Count, hash and judge `n` words against expected(i). */
static int judge(const uint32_t *got, size_t n, uint32_t (*expected)(size_t), const char *dump)
{
    size_t correct = 0, wrong = 0, poison = 0, first = (size_t)-1;
    uint32_t fnv = 2166136261u;
    for (size_t i = 0; i < n; i++) {
        uint32_t v = got[i];
        if (v == expected(i)) correct++;
        else { if (first == (size_t)-1) first = i; wrong++; }
        if (v == POISON) poison++;
        for (int b = 0; b < 4; b++) { fnv ^= (v >> (8 * b)) & 0xFF; fnv *= 16777619u; }
    }
    char hex[65];
    vksha256_hex(got, n * 4, hex);
    if (wrong)
        printf("first wrong word %llu: got 0x%08x want 0x%08x\n", (unsigned long long)first,
               got[first], expected(first));
    printf("LADDER step=%s result=%s stage=work vkresult=VK_SUCCESS correct=%llu wrong=%llu "
           "poison=%llu fnv32=%08x sha256=%s\n", g_step, wrong ? "WRONG" : "PASS",
           (unsigned long long)correct, (unsigned long long)wrong, (unsigned long long)poison, fnv, hex);
    if (dump) {
        FILE *f = fopen(dump, "wb");
        if (!f || fwrite(got, 4, n, f) != n || fclose(f)) printf("dump %s: WRITE_FAILED\n", dump);
        else printf("dump %s: %llu bytes\n", dump, (unsigned long long)n * 4);
    }
    return wrong ? 1 : 0;
}

static uint32_t want_const(size_t i) { return 0xC0FFEE00u + (uint32_t)i; }
static uint32_t want_copy(size_t i) { return ((uint32_t)i * 2654435761u) ^ 0xA5A5A5A5u; }
/* Little-endian words of the clear colour: BGRA8 bytes C0 80 40 FF, RGBA8 bytes 40 80 C0 FF. */
static uint32_t want_bgra(size_t i) { (void)i; return 0xFF4080C0u; }
static uint32_t want_rgba(size_t i) { (void)i; return 0xFFC08040u; }

static int step_const(const char *dump)
{
    VkBuffer src, dst;
    VkDeviceMemory sm, dm;
    uint32_t *sp, *dp;
    if (!make_buffer(256, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, &src, &sm, &sp) ||
        !make_buffer((VkDeviceSize)N * 4, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, &dst, &dm, &dp))
        return verdict("UNSUPPORTED", "buffers", VK_ERROR_OUT_OF_DEVICE_MEMORY, 4);
    VkShaderModuleCreateInfo smci;
    memset(&smci, 0, sizeof smci);
    smci.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
    smci.codeSize = sizeof vkcompute_const_spv;
    smci.pCode = vkcompute_const_spv;
    VkShaderModule sm2 = 0;
    if (pfn_vkCreateShaderModule(dev, &smci, NULL, &sm2) != VK_SUCCESS)
        return verdict("UNSUPPORTED", "shader", VK_ERROR_UNKNOWN, 4);
    VkDescriptorSetLayoutBinding b[2];
    memset(b, 0, sizeof b);
    for (int i = 0; i < 2; i++) {
        b[i].binding = (uint32_t)i;
        b[i].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        b[i].descriptorCount = 1;
        b[i].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
    }
    VkDescriptorSetLayoutCreateInfo dslci;
    memset(&dslci, 0, sizeof dslci);
    dslci.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    dslci.bindingCount = 2;
    dslci.pBindings = b;
    VkDescriptorSetLayout dsl = 0;
    VkPushConstantRange pcr = { VK_SHADER_STAGE_COMPUTE_BIT, 0, 4 };
    VkPipelineLayoutCreateInfo plci;
    memset(&plci, 0, sizeof plci);
    plci.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    plci.setLayoutCount = 1;
    plci.pSetLayouts = &dsl;
    plci.pushConstantRangeCount = 1;
    plci.pPushConstantRanges = &pcr;
    VkPipelineLayout pl = 0;
    if (pfn_vkCreateDescriptorSetLayout(dev, &dslci, NULL, &dsl) != VK_SUCCESS ||
        pfn_vkCreatePipelineLayout(dev, &plci, NULL, &pl) != VK_SUCCESS)
        return verdict("UNSUPPORTED", "layout", VK_ERROR_UNKNOWN, 4);
    VkComputePipelineCreateInfo cpci;
    memset(&cpci, 0, sizeof cpci);
    cpci.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
    cpci.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    cpci.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    cpci.stage.module = sm2;
    cpci.stage.pName = "main";
    cpci.layout = pl;
    cpci.basePipelineIndex = -1;
    VkPipeline pipe = 0;
    if (pfn_vkCreateComputePipelines(dev, 0, 1, &cpci, NULL, &pipe) != VK_SUCCESS)
        return verdict("UNSUPPORTED", "pipeline", VK_ERROR_UNKNOWN, 4);
    VkDescriptorPoolSize dps = { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 2 };
    VkDescriptorPoolCreateInfo dpci;
    memset(&dpci, 0, sizeof dpci);
    dpci.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    dpci.maxSets = 1;
    dpci.poolSizeCount = 1;
    dpci.pPoolSizes = &dps;
    VkDescriptorPool dpool = 0;
    VkDescriptorSetAllocateInfo dsai;
    memset(&dsai, 0, sizeof dsai);
    dsai.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
    dsai.descriptorSetCount = 1;
    dsai.pSetLayouts = &dsl;
    VkDescriptorSet set = 0;
    if (pfn_vkCreateDescriptorPool(dev, &dpci, NULL, &dpool) != VK_SUCCESS)
        return verdict("UNSUPPORTED", "descriptors", VK_ERROR_UNKNOWN, 4);
    dsai.descriptorPool = dpool;
    if (pfn_vkAllocateDescriptorSets(dev, &dsai, &set) != VK_SUCCESS)
        return verdict("UNSUPPORTED", "descriptors", VK_ERROR_UNKNOWN, 4);
    VkDescriptorBufferInfo dbi[2] = { { src, 0, VK_WHOLE_SIZE }, { dst, 0, VK_WHOLE_SIZE } };
    VkWriteDescriptorSet wds[2];
    memset(wds, 0, sizeof wds);
    for (int i = 0; i < 2; i++) {
        wds[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        wds[i].dstSet = set;
        wds[i].dstBinding = (uint32_t)i;
        wds[i].descriptorCount = 1;
        wds[i].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        wds[i].pBufferInfo = &dbi[i];
    }
    pfn_vkUpdateDescriptorSets(dev, 2, wds, 0, NULL);
    VkCommandBuffer cb = begin();
    if (!cb) return verdict("REFUSED", "record", VK_ERROR_UNKNOWN, 2);
    uint32_t n = N;
    pfn_vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, pipe);
    pfn_vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, pl, 0, 1, &set, 0, NULL);
    pfn_vkCmdPushConstants(cb, pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, 4, &n);
    pfn_vkCmdDispatch(cb, N / 64, 1, 1);
    int rc = submit(cb, "work");
    if (rc) return rc;
    return judge(dp, N, want_const, dump);
}

static int step_copybuf(const char *dump)
{
    VkBuffer src, dst;
    VkDeviceMemory sm, dm;
    uint32_t *sp, *dp;
    if (!make_buffer((VkDeviceSize)N * 4, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, &src, &sm, &sp) ||
        !make_buffer((VkDeviceSize)N * 4, VK_BUFFER_USAGE_TRANSFER_DST_BIT, &dst, &dm, &dp))
        return verdict("UNSUPPORTED", "buffers", VK_ERROR_OUT_OF_DEVICE_MEMORY, 4);
    for (size_t i = 0; i < N; i++) sp[i] = want_copy(i);
    printf("note: Honeykrisp records vkCmdCopyBuffer as compute (libagx_copy_uint4, one dispatch "
           "for this 16-byte aligned %u-byte copy)\n", N * 4);
    VkCommandBuffer cb = begin();
    if (!cb) return verdict("REFUSED", "record", VK_ERROR_UNKNOWN, 2);
    VkBufferCopy region = { 0, 0, (VkDeviceSize)N * 4 };
    pfn_vkCmdCopyBuffer(cb, src, dst, 1, &region);
    int rc = submit(cb, "work");
    if (rc) return rc;
    return judge(dp, N, want_copy, dump);
}

static int step_img2buf(const char *dump)
{
    VkImage img = 0;
    int rc = render_clear(VK_FORMAT_B8G8R8A8_UNORM, VK_IMAGE_USAGE_TRANSFER_SRC_BIT, &img);
    if (rc) return rc;
    VkBuffer dst;
    VkDeviceMemory dm;
    uint32_t *dp;
    if (!make_buffer((VkDeviceSize)N * 4, VK_BUFFER_USAGE_TRANSFER_DST_BIT, &dst, &dm, &dp))
        return verdict("UNSUPPORTED", "buffers", VK_ERROR_OUT_OF_DEVICE_MEMORY, 4);
    VkCommandBuffer cb = begin();
    if (!cb) return verdict("REFUSED", "record", VK_ERROR_UNKNOWN, 2);
    VkBufferImageCopy bic;
    memset(&bic, 0, sizeof bic);
    bic.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    bic.imageSubresource.layerCount = 1;
    bic.imageExtent.width = W; bic.imageExtent.height = H; bic.imageExtent.depth = 1;
    pfn_vkCmdCopyImageToBuffer(cb, img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, dst, 1, &bic);
    rc = submit(cb, "work");
    if (rc) return rc;
    return judge(dp, N, want_bgra, dump);
}

static int step_copyimg(VkPhysicalDevice pd, const char *dump)
{
    const uint32_t fmt = VK_FORMAT_R8G8B8A8_UNORM;
    VkFormatProperties fp;
    memset(&fp, 0, sizeof fp);
    pfn_vkGetPhysicalDeviceFormatProperties(pd, fmt, &fp);
    if (!(fp.optimalTilingFeatures & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT) ||
        !(fp.optimalTilingFeatures & VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT))
        return verdict("UNSUPPORTED", "source-format", VK_ERROR_FORMAT_NOT_SUPPORTED, 4);
    /* STORAGE usage makes hk_can_compress() refuse compression: the raw
     * tiled copier only accepts uncompressed layouts. */
    VkImage src = 0;
    int rc = render_clear(fmt, VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_STORAGE_BIT, &src);
    if (rc) return rc;

    VkImageCreateInfo ici;
    memset(&ici, 0, sizeof ici);
    ici.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    ici.imageType = VK_IMAGE_TYPE_2D;
    ici.format = fmt;
    ici.extent.width = W; ici.extent.height = H; ici.extent.depth = 1;
    ici.mipLevels = 1; ici.arrayLayers = 1;
    ici.samples = VK_SAMPLE_COUNT_1_BIT;
    ici.tiling = VK_IMAGE_TILING_LINEAR;
    ici.usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    ici.initialLayout = VK_IMAGE_LAYOUT_PREINITIALIZED;
    VkImage dst = 0;
    VkResult r = pfn_vkCreateImage(dev, &ici, NULL, &dst);
    if (r != VK_SUCCESS) return verdict("UNSUPPORTED", "linear-image", r, 4);
    VkMemoryRequirements mr;
    pfn_vkGetImageMemoryRequirements(dev, dst, &mr);
    VkDeviceMemory dm = 0;
    if (!alloc_bind(&mr, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, &dm) ||
        pfn_vkBindImageMemory(dev, dst, dm, 0) != VK_SUCCESS)
        return verdict("UNSUPPORTED", "linear-memory", VK_ERROR_OUT_OF_DEVICE_MEMORY, 4);
    VkImageSubresource isr = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0 };
    VkSubresourceLayout sl;
    memset(&sl, 0, sizeof sl);
    pfn_vkGetImageSubresourceLayout(dev, dst, &isr, &sl);
    uint8_t *base = NULL;
    if (pfn_vkMapMemory(dev, dm, 0, VK_WHOLE_SIZE, 0, (void **)&base) != VK_SUCCESS)
        return verdict("UNSUPPORTED", "linear-map", VK_ERROR_MEMORY_MAP_FAILED, 4);
    printf("linear destination: offset=%llu rowPitch=%llu size=%llu\n", (unsigned long long)sl.offset,
           (unsigned long long)sl.rowPitch, (unsigned long long)sl.size);
    for (uint32_t y = 0; y < H; y++)
        for (uint32_t x = 0; x < W; x++) {
            uint32_t v = POISON;
            memcpy(base + sl.offset + sl.rowPitch * y + (size_t)x * 4, &v, 4);
        }

    VkCommandBuffer cb = begin();
    if (!cb) return verdict("REFUSED", "record", VK_ERROR_UNKNOWN, 2);
    image_barrier(cb, dst, VK_IMAGE_LAYOUT_PREINITIALIZED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                  VK_ACCESS_HOST_WRITE_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
                  VK_PIPELINE_STAGE_HOST_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
    VkImageCopy ic;
    memset(&ic, 0, sizeof ic);
    ic.srcSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    ic.srcSubresource.layerCount = 1;
    ic.dstSubresource = ic.srcSubresource;
    ic.extent.width = W; ic.extent.height = H; ic.extent.depth = 1;
    pfn_vkCmdCopyImage(cb, src, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                       dst, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &ic);
    image_barrier(cb, dst, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_GENERAL,
                  VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_HOST_READ_BIT,
                  VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT);
    rc = submit(cb, "work");
    if (rc) return rc;
    uint32_t *tight = (uint32_t *)malloc((size_t)N * 4);
    if (!tight) return 5;
    for (uint32_t y = 0; y < H; y++)
        memcpy(tight + (size_t)y * W, base + sl.offset + sl.rowPitch * y, (size_t)W * 4);
    rc = judge(tight, N, want_rgba, dump);
    free(tight);
    return rc;
}

int main(int argc, char **argv)
{
    const char *step = NULL, *dump = NULL;
    int prime = 1;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--step") && i + 1 < argc) step = argv[++i];
        else if (!strcmp(argv[i], "--dump") && i + 1 < argc) dump = argv[++i];
        else if (!strcmp(argv[i], "--no-prime")) prime = 0;
        else {
            printf("usage: vkladder --step const|copybuf|img2buf|copyimg [--no-prime] [--dump PATH]\n");
            return 5;
        }
    }
    if (!step || (strcmp(step, "const") && strcmp(step, "copybuf") &&
                  strcmp(step, "img2buf") && strcmp(step, "copyimg"))) {
        printf("usage: vkladder --step const|copybuf|img2buf|copyimg [--no-prime] [--dump PATH]\n");
        return 5;
    }
    g_step = step;
    setvbuf(stdout, NULL, _IONBF, 0);
    vkfault_install();
    printf("vkladder step=%s (256x256, one dispatch per submit)\n", step);

#ifdef _WIN32
    HMODULE vk = LoadLibraryA("vulkan-1.dll");
    if (!vk) { printf("FAIL: LoadLibraryA(vulkan-1.dll) err=%lu\n", GetLastError()); return 5; }
    gipa = (PFN_vkGetInstanceProcAddr)(void *)GetProcAddress(vk, "vkGetInstanceProcAddr");
#else
    char path[MAX_PATH] = {0};
    void *vk = vkplat_open_loader(path, sizeof path);
    if (!vk) { printf("FAIL: dlopen(libvulkan.so.1): %s\n", dlerror()); return 5; }
    printf("loader: %s\n", path);
    gipa = (PFN_vkGetInstanceProcAddr)dlsym(vk, "vkGetInstanceProcAddr");
#endif
    if (!gipa) { printf("FAIL: no vkGetInstanceProcAddr\n"); return 5; }
    GET(vkCreateInstance);
    VkApplicationInfo app;
    memset(&app, 0, sizeof app);
    app.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    app.pApplicationName = "vkladder";
    app.apiVersion = VK_API_VERSION_1_0;
    VkInstanceCreateInfo ici;
    memset(&ici, 0, sizeof ici);
    ici.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    ici.pApplicationInfo = &app;
    VkResult r = pfn_vkCreateInstance(&ici, NULL, &inst);
    if (r != VK_SUCCESS) { printf("FAIL: vkCreateInstance -> %s\n", vkres(r)); return 5; }
    GET(vkEnumeratePhysicalDevices); GET(vkGetPhysicalDeviceProperties);
    GET(vkGetPhysicalDeviceQueueFamilyProperties); GET(vkGetPhysicalDeviceMemoryProperties);
    GET(vkGetPhysicalDeviceFormatProperties); GET(vkCreateDevice);
    uint32_t n = 1;
    VkPhysicalDevice pd = NULL;
    r = pfn_vkEnumeratePhysicalDevices(inst, &n, &pd);
    if ((r != VK_SUCCESS && r != VK_INCOMPLETE) || !pd) { printf("FAIL: no physical device\n"); return 5; }
    VkPhysicalDeviceProperties_local props;
    memset(&props, 0, sizeof props);
    pfn_vkGetPhysicalDeviceProperties(pd, &props);
    printf("device: %s\n", props.deviceName);
    pfn_vkGetPhysicalDeviceMemoryProperties(pd, &memprops);
    uint32_t qn = 0;
    pfn_vkGetPhysicalDeviceQueueFamilyProperties(pd, &qn, NULL);
    if (qn > 16) qn = 16;
    VkQueueFamilyProperties qf[16];
    memset(qf, 0, sizeof qf);
    pfn_vkGetPhysicalDeviceQueueFamilyProperties(pd, &qn, qf);
    uint32_t qfi = 0xFFFFFFFFu;
    for (uint32_t i = 0; i < qn && qfi == 0xFFFFFFFFu; i++)
        if ((qf[i].queueFlags & (VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT)) ==
            (VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT))
            qfi = i;
    if (qfi == 0xFFFFFFFFu) { printf("FAIL: no graphics+compute queue family\n"); return 5; }
    float prio = 1.0f;
    VkDeviceQueueCreateInfo dqci;
    memset(&dqci, 0, sizeof dqci);
    dqci.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
    dqci.queueFamilyIndex = qfi;
    dqci.queueCount = 1;
    dqci.pQueuePriorities = &prio;
    VkDeviceCreateInfo dci;
    memset(&dci, 0, sizeof dci);
    dci.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
    dci.queueCreateInfoCount = 1;
    dci.pQueueCreateInfos = &dqci;
    r = pfn_vkCreateDevice(pd, &dci, NULL, &dev);
    if (r != VK_SUCCESS) { printf("FAIL: vkCreateDevice -> %s\n", vkres(r)); return 5; }
    GET(vkGetDeviceQueue); GET(vkCreateBuffer); GET(vkGetBufferMemoryRequirements);
    GET(vkAllocateMemory); GET(vkBindBufferMemory); GET(vkMapMemory); GET(vkUnmapMemory);
    GET(vkInvalidateMappedMemoryRanges); GET(vkCreateImage); GET(vkGetImageMemoryRequirements);
    GET(vkBindImageMemory); GET(vkCreateImageView); GET(vkGetImageSubresourceLayout);
    GET(vkCreateRenderPass); GET(vkCreateFramebuffer); GET(vkCreateShaderModule);
    GET(vkCreateDescriptorSetLayout); GET(vkCreatePipelineLayout); GET(vkCreateComputePipelines);
    GET(vkCreateDescriptorPool); GET(vkAllocateDescriptorSets); GET(vkUpdateDescriptorSets);
    GET(vkCreateCommandPool); GET(vkAllocateCommandBuffers); GET(vkBeginCommandBuffer);
    GET(vkEndCommandBuffer); GET(vkCmdBeginRenderPass); GET(vkCmdEndRenderPass);
    GET(vkCmdBindPipeline); GET(vkCmdBindDescriptorSets); GET(vkCmdPushConstants);
    GET(vkCmdDispatch); GET(vkCmdCopyBuffer); GET(vkCmdCopyImageToBuffer); GET(vkCmdCopyImage);
    GET(vkCmdPipelineBarrier); GET(vkCreateFence); GET(vkResetFences); GET(vkWaitForFences);
    GET(vkQueueSubmit);
    pfn_vkGetDeviceQueue(dev, qfi, 0, &g_queue);
    VkCommandPoolCreateInfo cpci;
    memset(&cpci, 0, sizeof cpci);
    cpci.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    cpci.queueFamilyIndex = qfi;
    VkFenceCreateInfo fci;
    memset(&fci, 0, sizeof fci);
    fci.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
    if (pfn_vkCreateCommandPool(dev, &cpci, NULL, &g_pool) != VK_SUCCESS ||
        pfn_vkCreateFence(dev, &fci, NULL, &g_fence) != VK_SUCCESS) {
        printf("FAIL: command pool / fence\n");
        return 5;
    }

    int rc;
    if (!strcmp(step, "const") || !strcmp(step, "copybuf")) {
        if (prime) {
            VkImage scratch = 0;
            rc = render_clear(VK_FORMAT_B8G8R8A8_UNORM, 0, &scratch);
            if (rc) { printf("prime render failed; the work submit was not attempted\n"); return rc; }
        }
        rc = !strcmp(step, "const") ? step_const(dump) : step_copybuf(dump);
    } else if (!strcmp(step, "img2buf")) {
        rc = step_img2buf(dump);
    } else {
        rc = step_copyimg(pd, dump);
    }
    printf("vkladder exit %d\n", rc);
    return rc;
}
