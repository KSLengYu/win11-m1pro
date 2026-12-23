/* SPDX-License-Identifier: MIT */
/*
 * AuroraFurMarkVK -- Native ARM64 Vulkan 1.3 FurMark-Knot GPU & Thermal Stress Benchmark
 * for Apple Silicon on Windows:
 *   - Real-time procedural 3D volumetric furry torus-knot raymarcher (SPIR-V)
 *   - Native hardware D3D11/DXGI Vulkan WSI (IMMEDIATE / MAILBOX / FIFO) + --offscreen mode
 *   - Built-in Apple SMC temperature & wattage guard (TVD0, Tg04, Ts0P, Ts1P, PSTR)
 *   - Live CPU PEP & AppleAgxWddm GPU frequency / thermal throttle telemetry
 *   - Pixel output verification (proves real GPU shader rendering)
 */

#define WIN32_LEAN_AND_MEAN
#define VK_USE_PLATFORM_WIN32_KHR
#define VK_NO_PROTOTYPES
#include <windows.h>
#include <setupapi.h>
#include <winioctl.h>
#include <vulkan/vulkan.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "furmark_knot_spv.h"

/* ---- Hardware Telemetry (AppleSmcGpio + AppleCpuFreqPep + AppleAgxWddm) ---- */

static const GUID kSmcGuid = {
    0x7f3ea6f2u, 0x96a4u, 0x4c0fu,
    { 0xb6u, 0xa8u, 0x2au, 0x8au, 0x55u, 0xe0u, 0xbeu, 0x26u }
};

#define IOCTL_GPIO_CONTROLLER_SPECIFIC_FUNCTION_RAW 0x480008u
#define APPLE_SMCGPIO_DIAG_VERSION  3u
#define APPLE_SMCGPIO_DIAG_READ_KEY 2u
#define APPLE_SMCGPIO_DIAG_MAX_READ 32u

typedef struct _APPLE_SMCGPIO_DIAG_IN {
    UINT32 Version;
    UINT32 Function;
    UCHAR  Key[4];
    UINT32 Size;
    UINT32 FanIndex;
    UINT32 TargetRpmBits;
} APPLE_SMCGPIO_DIAG_IN;

typedef struct _APPLE_SMCGPIO_DIAG_OUT {
    UINT32 SessionUp;
    UINT32 Crashed;
    UINT64 ShmemAddress;
    UINT32 NotificationCount;
    UINT32 LastResultCode;
    UINT64 ConnectedMask;
    UINT32 Size;
    UCHAR  Data[APPLE_SMCGPIO_DIAG_MAX_READ];
    UINT32 KeySize;
    UCHAR  KeyTypeCode[4];
    UINT32 KeyFlags;
} APPLE_SMCGPIO_DIAG_OUT;

#include "../../include/AppleCpuFreqPepIoctl.h"

typedef struct _THERMAL_SNAP {
    int smc_ok;
    float die_c;     /* TVD0 */
    float gpu_c;     /* Tg04 */
    float pcore_c;   /* Tp00 */
    float skin_c;    /* max(Ts0P, Ts1P) */
    float power_w;   /* PSTR */
    int cpu_ok;
    unsigned cpu_e_mhz;
    unsigned cpu_p_mhz;
    unsigned cpu_therm_lvl;
    unsigned cpu_throttles;
    unsigned gpu_mhz;
    unsigned gpu_peak_mhz;
    unsigned gpu_kmd_temp_c;
    unsigned gpu_therm_lvl;
    unsigned gpu_effort;
    unsigned gpu_refusals;
} THERMAL_SNAP;

static HANDLE gSmcHandle = INVALID_HANDLE_VALUE;
static HANDLE gCpuHandle = INVALID_HANDLE_VALUE;
static HKEY   gGpuRegKey = NULL;

/* Live D3DKMT GPU clock/voltage/power/temp reader (zero registry lag) */
typedef uint32_t MY_D3DKMT_HANDLE;
typedef struct {
    MY_D3DKMT_HANDLE hAdapter;
    LUID AdapterLuid;
    ULONG NumOfSources;
    BOOL bPresentMoveRegionsPreferred;
} MY_D3DKMT_ADAPTERINFO;
typedef struct {
    ULONG NumAdapters;
    MY_D3DKMT_ADAPTERINFO *pAdapters;
} MY_D3DKMT_ENUMADAPTERS2;
typedef struct {
    MY_D3DKMT_HANDLE hAdapter;
    UINT Type;
    VOID *pPrivateDriverData;
    UINT PrivateDriverDataSize;
} MY_D3DKMT_QUERYADAPTERINFO;
typedef struct {
    UINT32 NodeOrdinal;
    UINT32 PhysicalAdapterIndex;
    UINT64 Frequency;
    UINT64 MaxFrequency;
    UINT64 MaxFrequencyOC;
    UINT32 Voltage;
    UINT32 VoltageMax;
    UINT32 VoltageMaxOC;
    UINT64 MaxTransitionLatency;
} MY_D3DKMT_NODE_PERFDATA;
typedef struct {
    UINT32 PhysicalAdapterIndex;
    UINT32 Pad;
    UINT64 MemoryFrequency;
    UINT64 MaxMemoryFrequency;
    UINT64 MaxMemoryFrequencyOC;
    UINT64 MemoryBandwidth;
    UINT64 PCIEBandwidth;
    UINT32 FanRPM;
    UINT32 Power;
    UINT32 Temperature;
    UCHAR  PowerStateOverride;
} MY_D3DKMT_ADAPTER_PERFDATA;
typedef LONG (WINAPI *PFN_KmtEnumAdapters2)(MY_D3DKMT_ENUMADAPTERS2 *);
typedef LONG (WINAPI *PFN_KmtQueryAdapterInfo)(MY_D3DKMT_QUERYADAPTERINFO *);

static HMODULE gGdi32 = NULL;
static PFN_KmtEnumAdapters2 pKmtEnumAdapters2 = NULL;
static PFN_KmtQueryAdapterInfo pKmtQueryAdapterInfo = NULL;
static MY_D3DKMT_HANDLE gKmtAdapter = 0;

static void EnsureKmtAdapter(void) {
    if (gKmtAdapter) return;
    if (!gGdi32) {
        gGdi32 = LoadLibraryA("gdi32.dll");
        if (gGdi32) {
            pKmtEnumAdapters2 = (PFN_KmtEnumAdapters2)GetProcAddress(gGdi32, "D3DKMTEnumAdapters2");
            pKmtQueryAdapterInfo = (PFN_KmtQueryAdapterInfo)GetProcAddress(gGdi32, "D3DKMTQueryAdapterInfo");
        }
    }
    if (!pKmtEnumAdapters2 || !pKmtQueryAdapterInfo) return;
    MY_D3DKMT_ADAPTERINFO arr[8];
    MY_D3DKMT_ENUMADAPTERS2 ea = { 8, arr };
    if (pKmtEnumAdapters2(&ea) == 0 && ea.NumAdapters > 0) {
        for (ULONG i = 0; i < ea.NumAdapters && i < 8; i++) {
            MY_D3DKMT_NODE_PERFDATA npd;
            ZeroMemory(&npd, sizeof(npd));
            MY_D3DKMT_QUERYADAPTERINFO qi = { arr[i].hAdapter, 61u /* KMTQAITYPE_NODEPERFDATA */, &npd, sizeof(npd) };
            if (pKmtQueryAdapterInfo(&qi) == 0 && (npd.MaxFrequency > 0 || npd.Frequency > 0)) {
                gKmtAdapter = arr[i].hAdapter;
                break;
            }
        }
        if (!gKmtAdapter) gKmtAdapter = arr[0].hAdapter;
    }
}

static HANDLE OpenFirstDeviceInterfaceA(const GUID *guid, DWORD access) {
    HDEVINFO info = SetupDiGetClassDevsA(guid, NULL, NULL, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (info == INVALID_HANDLE_VALUE) return INVALID_HANDLE_VALUE;
    SP_DEVICE_INTERFACE_DATA ifData;
    ZeroMemory(&ifData, sizeof(ifData));
    ifData.cbSize = sizeof(ifData);
    HANDLE h = INVALID_HANDLE_VALUE;
    if (SetupDiEnumDeviceInterfaces(info, NULL, guid, 0, &ifData)) {
        DWORD req = 0;
        SetupDiGetDeviceInterfaceDetailA(info, &ifData, NULL, 0, &req, NULL);
        if (req > sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_A)) {
            PSP_DEVICE_INTERFACE_DETAIL_DATA_A det =
                (PSP_DEVICE_INTERFACE_DETAIL_DATA_A)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, req);
            if (det) {
                det->cbSize = sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_A);
                if (SetupDiGetDeviceInterfaceDetailA(info, &ifData, det, req, NULL, NULL)) {
                    h = CreateFileA(det->DevicePath, access,
                                    FILE_SHARE_READ | FILE_SHARE_WRITE,
                                    NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
                }
                HeapFree(GetProcessHeap(), 0, det);
            }
        }
    }
    SetupDiDestroyDeviceInfoList(info);
    return h;
}

static int SmcReadFloat(const char key[4], float *outVal) {
    if (gSmcHandle == INVALID_HANDLE_VALUE)
        gSmcHandle = OpenFirstDeviceInterfaceA(&kSmcGuid, GENERIC_READ | GENERIC_WRITE);
    if (gSmcHandle == INVALID_HANDLE_VALUE)
        return 0;
    APPLE_SMCGPIO_DIAG_IN inb;
    APPLE_SMCGPIO_DIAG_OUT outb;
    ZeroMemory(&inb, sizeof(inb));
    ZeroMemory(&outb, sizeof(outb));
    inb.Version = APPLE_SMCGPIO_DIAG_VERSION;
    inb.Function = APPLE_SMCGPIO_DIAG_READ_KEY;
    memcpy(inb.Key, key, 4);
    inb.Size = 4u;
    DWORD ret = 0;
    if (!DeviceIoControl(gSmcHandle, IOCTL_GPIO_CONTROLLER_SPECIFIC_FUNCTION_RAW,
                         &inb, sizeof(inb), &outb, sizeof(outb), &ret, NULL)) {
        CloseHandle(gSmcHandle);
        gSmcHandle = INVALID_HANDLE_VALUE;
        return 0;
    }
    if (outb.Size < 4u) return 0;
    float v = 0.0f;
    memcpy(&v, outb.Data, 4);
    if (!isfinite(v)) return 0;
    *outVal = v;
    return 1;
}

static unsigned ReadRegDword(HKEY hKey, const char *name) {
    DWORD val = 0, sz = sizeof(val), type = 0;
    if (!hKey) return 0;
    if (RegQueryValueExA(hKey, name, NULL, &type, (LPBYTE)&val, &sz) == ERROR_SUCCESS &&
        type == REG_DWORD)
        return (unsigned)val;
    return 0;
}

static void PollThermal(THERMAL_SNAP *s) {
    ZeroMemory(s, sizeof(*s));
    float v = 0.0f;
    if (SmcReadFloat("TVD0", &v) && v > 5.0f && v < 130.0f) { s->die_c = v; s->smc_ok = 1; }
    if (SmcReadFloat("Tg04", &v) && v > 5.0f && v < 130.0f) { s->gpu_c = v; s->smc_ok = 1; }
    if (SmcReadFloat("Tp00", &v) && v > 5.0f && v < 130.0f) { s->pcore_c = v; s->smc_ok = 1; }
    float sL = 0.0f, sR = 0.0f;
    if (SmcReadFloat("Ts0P", &v) && v > 5.0f && v < 100.0f) sL = v;
    if (SmcReadFloat("Ts1P", &v) && v > 5.0f && v < 100.0f) sR = v;
    s->skin_c = (sL > sR) ? sL : sR;
    if (SmcReadFloat("PSTR", &v) && v >= 0.0f && v < 200.0f) s->power_w = v;

    if (gCpuHandle == INVALID_HANDLE_VALUE) {
        gCpuHandle = CreateFileA("\\\\.\\AuroraCpuFreq", GENERIC_READ,
                                 FILE_SHARE_READ | FILE_SHARE_WRITE,
                                 NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    }
    if (gCpuHandle != INVALID_HANDLE_VALUE) {
        APPLE_CPUFREQ_PEP_STATUS st;
        ZeroMemory(&st, sizeof(st));
        DWORD ret = 0;
        if (DeviceIoControl(gCpuHandle, IOCTL_APPLE_CPUFREQ_PEP_STATUS,
                            NULL, 0, &st, sizeof(st), &ret, NULL) && ret >= sizeof(st)) {
            ULONG maxPMhz = (st.Domains >= 2u) ? st.Domain[1].CurrentMhz : 0u;
            for (ULONG d = 2u; d < st.Domains && d < APPLE_CPUFREQ_MAX_DOMAINS; d++) {
                if (st.Domain[d].CurrentMhz > maxPMhz)
                    maxPMhz = st.Domain[d].CurrentMhz;
            }
            s->cpu_ok = 1;
            s->cpu_e_mhz = st.Domain[0].CurrentMhz;
            s->cpu_p_mhz = maxPMhz;
            s->cpu_therm_lvl = st.ThermalLevel;
            s->cpu_throttles = st.ThermalThrottleEvents;
            if (!s->smc_ok && st.DieDeciC > 50 && st.DieDeciC < 1300) {
                s->die_c = st.DieDeciC / 10.0f;
                s->skin_c = st.SkinDeciC / 10.0f;
                s->smc_ok = 1;
            }
        }
    }

    EnsureKmtAdapter();
    if (gKmtAdapter && pKmtQueryAdapterInfo) {
        MY_D3DKMT_NODE_PERFDATA npd;
        ZeroMemory(&npd, sizeof(npd));
        MY_D3DKMT_QUERYADAPTERINFO q1 = { gKmtAdapter, 61u /* KMTQAITYPE_NODEPERFDATA */, &npd, sizeof(npd) };
        if (pKmtQueryAdapterInfo(&q1) == 0) {
            s->gpu_mhz = (unsigned)(npd.Frequency / 1000000ULL);
            s->gpu_peak_mhz = (unsigned)(npd.MaxFrequency / 1000000ULL);
        }
        MY_D3DKMT_ADAPTER_PERFDATA apd;
        ZeroMemory(&apd, sizeof(apd));
        MY_D3DKMT_QUERYADAPTERINFO q2 = { gKmtAdapter, 62u /* KMTQAITYPE_ADAPTERPERFDATA */, &apd, sizeof(apd) };
        if (pKmtQueryAdapterInfo(&q2) == 0) {
            if (apd.Temperature > 50 && apd.Temperature < 1300) {
                s->gpu_kmd_temp_c = apd.Temperature / 10u;
                if (s->gpu_c <= 0.0f) s->gpu_c = apd.Temperature / 10.0f;
            }
        }
    }

    if (!gGpuRegKey) {
        RegOpenKeyExA(HKEY_LOCAL_MACHINE,
                      "SYSTEM\\CurrentControlSet\\Control\\Class\\{4d36e968-e325-11ce-bfc1-08002be10318}\\0000",
                      0, KEY_READ, &gGpuRegKey);
    }
    if (gGpuRegKey) {
        if (s->gpu_mhz == 0) s->gpu_mhz = ReadRegDword(gGpuRegKey, "AgxwFreqMhz");
        s->gpu_therm_lvl = ReadRegDword(gGpuRegKey, "AgxwThermLevel");
        s->gpu_effort = ReadRegDword(gGpuRegKey, "AgxwEffort");
        s->gpu_refusals = ReadRegDword(gGpuRegKey, "AgxwRefusalCount");
        unsigned dc = ReadRegDword(gGpuRegKey, "AgxwGpuTempDeciC");
        if (s->gpu_c <= 0.0f && dc > 50 && dc < 1300)
            s->gpu_c = dc / 10.0f;
    }
}

/* ---- Vulkan Function Pointers ---- */

static PFN_vkGetInstanceProcAddr g_gipa = NULL;
#define DECL_INST(fn) static PFN_##fn p_##fn = NULL
#define LOAD_INST(inst, fn) p_##fn = (PFN_##fn)g_gipa(inst, #fn)
#define DECL_DEV(fn) static PFN_##fn p_##fn = NULL
#define LOAD_DEV(dev, gdpa, fn) p_##fn = (PFN_##fn)gdpa(dev, #fn)

DECL_INST(vkCreateInstance);
DECL_INST(vkDestroyInstance);
DECL_INST(vkEnumeratePhysicalDevices);
DECL_INST(vkGetPhysicalDeviceProperties);
DECL_INST(vkGetPhysicalDeviceMemoryProperties);
DECL_INST(vkGetPhysicalDeviceQueueFamilyProperties);
DECL_INST(vkCreateWin32SurfaceKHR);
DECL_INST(vkDestroySurfaceKHR);
DECL_INST(vkGetPhysicalDeviceSurfaceSupportKHR);
DECL_INST(vkGetPhysicalDeviceSurfaceCapabilitiesKHR);
DECL_INST(vkGetPhysicalDeviceSurfaceFormatsKHR);
DECL_INST(vkGetPhysicalDeviceSurfacePresentModesKHR);
DECL_INST(vkCreateDevice);
DECL_INST(vkGetDeviceProcAddr);

DECL_DEV(vkDestroyDevice);
DECL_DEV(vkDeviceWaitIdle);
DECL_DEV(vkGetDeviceQueue);
DECL_DEV(vkCreateSwapchainKHR);
DECL_DEV(vkDestroySwapchainKHR);
DECL_DEV(vkGetSwapchainImagesKHR);
DECL_DEV(vkAcquireNextImageKHR);
DECL_DEV(vkQueuePresentKHR);
DECL_DEV(vkCreateImage);
DECL_DEV(vkDestroyImage);
DECL_DEV(vkGetImageMemoryRequirements);
DECL_DEV(vkBindImageMemory);
DECL_DEV(vkCreateImageView);
DECL_DEV(vkDestroyImageView);
DECL_DEV(vkCreateBuffer);
DECL_DEV(vkDestroyBuffer);
DECL_DEV(vkGetBufferMemoryRequirements);
DECL_DEV(vkBindBufferMemory);
DECL_DEV(vkAllocateMemory);
DECL_DEV(vkFreeMemory);
DECL_DEV(vkMapMemory);
DECL_DEV(vkUnmapMemory);
DECL_DEV(vkCreateShaderModule);
DECL_DEV(vkDestroyShaderModule);
DECL_DEV(vkCreateRenderPass);
DECL_DEV(vkDestroyRenderPass);
DECL_DEV(vkCreateFramebuffer);
DECL_DEV(vkDestroyFramebuffer);
DECL_DEV(vkCreatePipelineLayout);
DECL_DEV(vkDestroyPipelineLayout);
DECL_DEV(vkCreateGraphicsPipelines);
DECL_DEV(vkDestroyPipeline);
DECL_DEV(vkCreateCommandPool);
DECL_DEV(vkDestroyCommandPool);
DECL_DEV(vkAllocateCommandBuffers);
DECL_DEV(vkResetCommandBuffer);
DECL_DEV(vkBeginCommandBuffer);
DECL_DEV(vkEndCommandBuffer);
DECL_DEV(vkCmdBeginRenderPass);
DECL_DEV(vkCmdEndRenderPass);
DECL_DEV(vkCmdBindPipeline);
DECL_DEV(vkCmdSetViewport);
DECL_DEV(vkCmdSetScissor);
DECL_DEV(vkCmdPushConstants);
DECL_DEV(vkCmdDraw);
DECL_DEV(vkCmdPipelineBarrier);
DECL_DEV(vkCmdCopyImageToBuffer);
DECL_DEV(vkCreateSemaphore);
DECL_DEV(vkDestroySemaphore);
DECL_DEV(vkCreateFence);
DECL_DEV(vkDestroyFence);
DECL_DEV(vkWaitForFences);
DECL_DEV(vkResetFences);
DECL_DEV(vkQueueSubmit);

static volatile int gQuit = 0;
static volatile int gResized = 0;

static LRESULT CALLBACK WndProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    switch (m) {
    case WM_CLOSE:
    case WM_DESTROY:
        gQuit = 1;
        PostQuitMessage(0);
        return 0;
    case WM_KEYDOWN:
        if (w == VK_ESCAPE) { gQuit = 1; return 0; }
        break;
    case WM_SIZE:
        gResized = 1;
        return 0;
    }
    return DefWindowProcA(h, m, w, l);
}

static uint32_t FindMemType(const VkPhysicalDeviceMemoryProperties *mp,
                            uint32_t bits, VkMemoryPropertyFlags req) {
    for (uint32_t i = 0; i < mp->memoryTypeCount; i++) {
        if ((bits & (1u << i)) && ((mp->memoryTypes[i].propertyFlags & req) == req))
            return i;
    }
    for (uint32_t i = 0; i < mp->memoryTypeCount; i++) {
        if (bits & (1u << i)) return i;
    }
    return 0;
}

typedef struct _PUSH_DATA {
    float time;
    float width;
    float height;
    float quality;
} PUSH_DATA;

#define MAX_IMAGES 8
#define MAX_FIF    2

typedef struct _VK_CTX {
    VkInstance inst;
    VkPhysicalDevice pd;
    VkPhysicalDeviceMemoryProperties mp;
    VkDevice dev;
    VkQueue queue;
    uint32_t qFamily;
    VkSurfaceKHR surf;
    VkSwapchainKHR sc;
    VkFormat fmt;
    VkExtent2D extent;
    VkPresentModeKHR presentMode;
    uint32_t imgCount;
    VkImage imgs[MAX_IMAGES];
    VkDeviceMemory offMem[MAX_IMAGES];
    VkImageView views[MAX_IMAGES];
    VkFramebuffer fbs[MAX_IMAGES];
    VkRenderPass rp;
    VkPipelineLayout pipeLayout;
    VkPipeline pipe;
    VkCommandPool pool;
    VkCommandBuffer cbs[MAX_FIF];
    VkSemaphore semAcq[MAX_FIF];
    VkSemaphore semRen[MAX_FIF];
    VkFence fences[MAX_FIF];
    int offscreen;
    int canCopySrc;
} VK_CTX;

static void DestroySwapchainResources(VK_CTX *v) {
    for (uint32_t i = 0; i < v->imgCount; i++) {
        if (v->fbs[i]) { p_vkDestroyFramebuffer(v->dev, v->fbs[i], NULL); v->fbs[i] = VK_NULL_HANDLE; }
        if (v->views[i]) { p_vkDestroyImageView(v->dev, v->views[i], NULL); v->views[i] = VK_NULL_HANDLE; }
        if (v->offscreen) {
            if (v->imgs[i]) { p_vkDestroyImage(v->dev, v->imgs[i], NULL); v->imgs[i] = VK_NULL_HANDLE; }
            if (v->offMem[i]) { p_vkFreeMemory(v->dev, v->offMem[i], NULL); v->offMem[i] = VK_NULL_HANDLE; }
        }
    }
    v->imgCount = 0;
}

static int CreateSwapchainOrOffscreen(VK_CTX *v, uint32_t reqW, uint32_t reqH, int wantMode) {
    if (v->offscreen) {
        v->extent.width = reqW;
        v->extent.height = reqH;
        v->fmt = VK_FORMAT_B8G8R8A8_UNORM;
        v->imgCount = 2;
        v->canCopySrc = 1;
        for (uint32_t i = 0; i < v->imgCount; i++) {
            VkImageCreateInfo ici = { VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };
            ici.imageType = VK_IMAGE_TYPE_2D;
            ici.format = v->fmt;
            ici.extent.width = reqW;
            ici.extent.height = reqH;
            ici.extent.depth = 1;
            ici.mipLevels = 1;
            ici.arrayLayers = 1;
            ici.samples = VK_SAMPLE_COUNT_1_BIT;
            ici.tiling = VK_IMAGE_TILING_OPTIMAL;
            ici.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
            ici.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
            ici.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
            if (p_vkCreateImage(v->dev, &ici, NULL, &v->imgs[i]) != VK_SUCCESS) return 0;
            VkMemoryRequirements mr = {0};
            p_vkGetImageMemoryRequirements(v->dev, v->imgs[i], &mr);
            VkMemoryAllocateInfo mai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
            mai.allocationSize = mr.size;
            mai.memoryTypeIndex = FindMemType(&v->mp, mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
            if (p_vkAllocateMemory(v->dev, &mai, NULL, &v->offMem[i]) != VK_SUCCESS) return 0;
            if (p_vkBindImageMemory(v->dev, v->imgs[i], v->offMem[i], 0) != VK_SUCCESS) return 0;
        }
    } else {
        VkSurfaceCapabilitiesKHR caps = {0};
        if (p_vkGetPhysicalDeviceSurfaceCapabilitiesKHR(v->pd, v->surf, &caps) != VK_SUCCESS) return 0;
        VkExtent2D ext = caps.currentExtent;
        if (ext.width == 0xFFFFFFFFu || ext.width == 0 || ext.height == 0) {
            ext.width = reqW;
            ext.height = reqH;
        }
        v->extent = ext;

        uint32_t fmtCnt = 16; VkSurfaceFormatKHR fmts[16];
        p_vkGetPhysicalDeviceSurfaceFormatsKHR(v->pd, v->surf, &fmtCnt, fmts);
        VkSurfaceFormatKHR sf = fmts[0];
        for (uint32_t i = 0; i < fmtCnt; i++) {
            if (fmts[i].format == VK_FORMAT_B8G8R8A8_UNORM) { sf = fmts[i]; break; }
        }
        v->fmt = sf.format;

        uint32_t pmCnt = 8; VkPresentModeKHR pms[8];
        p_vkGetPhysicalDeviceSurfacePresentModesKHR(v->pd, v->surf, &pmCnt, pms);
        VkPresentModeKHR pm = VK_PRESENT_MODE_FIFO_KHR;
        VkPresentModeKHR target = (wantMode == 1) ? VK_PRESENT_MODE_FIFO_KHR
                                : (wantMode == 2) ? VK_PRESENT_MODE_MAILBOX_KHR
                                                  : VK_PRESENT_MODE_IMMEDIATE_KHR;
        for (uint32_t i = 0; i < pmCnt; i++) {
            if (pms[i] == target) { pm = target; break; }
        }
        if (pm != target && wantMode == 0) {
            for (uint32_t i = 0; i < pmCnt; i++) {
                if (pms[i] == VK_PRESENT_MODE_MAILBOX_KHR) { pm = pms[i]; break; }
            }
        }
        v->presentMode = pm;

        uint32_t minImg = (pm == VK_PRESENT_MODE_MAILBOX_KHR) ? 3u : 3u;
        if (minImg < caps.minImageCount) minImg = caps.minImageCount;
        if (caps.maxImageCount > 0 && minImg > caps.maxImageCount) minImg = caps.maxImageCount;

        VkImageUsageFlags usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
        v->canCopySrc = (caps.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_SRC_BIT) ? 1 : 0;
        if (v->canCopySrc) usage |= VK_IMAGE_USAGE_TRANSFER_SRC_BIT;

        VkSwapchainKHR oldSc = v->sc;
        VkSwapchainCreateInfoKHR sci = { VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR };
        sci.surface = v->surf;
        sci.minImageCount = minImg;
        sci.imageFormat = sf.format;
        sci.imageColorSpace = sf.colorSpace;
        sci.imageExtent = ext;
        sci.imageArrayLayers = 1;
        sci.imageUsage = usage;
        sci.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
        sci.preTransform = caps.currentTransform;
        sci.compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
        sci.presentMode = pm;
        sci.clipped = VK_TRUE;
        sci.oldSwapchain = oldSc;

        VkSwapchainKHR newSc = VK_NULL_HANDLE;
        VkResult r = p_vkCreateSwapchainKHR(v->dev, &sci, NULL, &newSc);
        if (oldSc) p_vkDestroySwapchainKHR(v->dev, oldSc, NULL);
        if (r != VK_SUCCESS) { printf("FAIL vkCreateSwapchainKHR r=%d\n", r); return 0; }
        v->sc = newSc;

        uint32_t ic = MAX_IMAGES;
        p_vkGetSwapchainImagesKHR(v->dev, v->sc, &ic, v->imgs);
        v->imgCount = ic;
    }

    if (!v->rp) {
        VkAttachmentDescription att = {0};
        att.format = v->fmt;
        att.samples = VK_SAMPLE_COUNT_1_BIT;
        att.loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        att.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        att.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        att.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
        att.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        att.finalLayout = v->offscreen ? VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL
                                       : VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
        VkAttachmentReference ref = { 0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL };
        VkSubpassDescription sub = {0};
        sub.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
        sub.colorAttachmentCount = 1;
        sub.pColorAttachments = &ref;
        VkSubpassDependency dep = {0};
        dep.srcSubpass = VK_SUBPASS_EXTERNAL;
        dep.dstSubpass = 0;
        dep.srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
        dep.dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
        dep.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
        VkRenderPassCreateInfo rpci = { VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO };
        rpci.attachmentCount = 1;
        rpci.pAttachments = &att;
        rpci.subpassCount = 1;
        rpci.pSubpasses = &sub;
        rpci.dependencyCount = 1;
        rpci.pDependencies = &dep;
        if (p_vkCreateRenderPass(v->dev, &rpci, NULL, &v->rp) != VK_SUCCESS) return 0;
    }

    for (uint32_t i = 0; i < v->imgCount; i++) {
        VkImageViewCreateInfo ivci = { VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO };
        ivci.image = v->imgs[i];
        ivci.viewType = VK_IMAGE_VIEW_TYPE_2D;
        ivci.format = v->fmt;
        ivci.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        ivci.subresourceRange.levelCount = 1;
        ivci.subresourceRange.layerCount = 1;
        if (p_vkCreateImageView(v->dev, &ivci, NULL, &v->views[i]) != VK_SUCCESS) return 0;

        VkFramebufferCreateInfo fbci = { VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO };
        fbci.renderPass = v->rp;
        fbci.attachmentCount = 1;
        fbci.pAttachments = &v->views[i];
        fbci.width = v->extent.width;
        fbci.height = v->extent.height;
        fbci.layers = 1;
        if (p_vkCreateFramebuffer(v->dev, &fbci, NULL, &v->fbs[i]) != VK_SUCCESS) return 0;
    }
    return 1;
}

static int VerifyRenderedPixels(VK_CTX *v, VkImage img, VkImageLayout curLayout) {
    if (!v->canCopySrc || v->extent.width < 16 || v->extent.height < 16) return 1;
    const uint32_t pw = 8, ph = 8;
    const VkDeviceSize bufSize = pw * ph * 4;
    VkBuffer buf = VK_NULL_HANDLE;
    VkDeviceMemory mem = VK_NULL_HANDLE;
    VkBufferCreateInfo bci = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
    bci.size = bufSize;
    bci.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    bci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    if (p_vkCreateBuffer(v->dev, &bci, NULL, &buf) != VK_SUCCESS) return 0;
    VkMemoryRequirements mr = {0};
    p_vkGetBufferMemoryRequirements(v->dev, buf, &mr);
    VkMemoryAllocateInfo mai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
    mai.allocationSize = mr.size;
    mai.memoryTypeIndex = FindMemType(&v->mp, mr.memoryTypeBits,
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    if (p_vkAllocateMemory(v->dev, &mai, NULL, &mem) != VK_SUCCESS) {
        p_vkDestroyBuffer(v->dev, buf, NULL);
        return 0;
    }
    p_vkBindBufferMemory(v->dev, buf, mem, 0);

    VkCommandBuffer cb = v->cbs[0];
    p_vkDeviceWaitIdle(v->dev);
    p_vkResetCommandBuffer(cb, 0);
    VkCommandBufferBeginInfo bi = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, NULL, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT };
    p_vkBeginCommandBuffer(cb, &bi);
    if (curLayout != VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL) {
        VkImageMemoryBarrier b = { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER };
        b.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
        b.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
        b.oldLayout = curLayout;
        b.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        b.image = img;
        b.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        b.subresourceRange.levelCount = 1;
        b.subresourceRange.layerCount = 1;
        p_vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                               0, 0, NULL, 0, NULL, 1, &b);
    }
    VkBufferImageCopy reg = {0};
    reg.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    reg.imageSubresource.layerCount = 1;
    reg.imageOffset.x = (int32_t)(v->extent.width / 2 - pw / 2);
    reg.imageOffset.y = (int32_t)(v->extent.height / 2 - ph / 2);
    reg.imageExtent.width = pw;
    reg.imageExtent.height = ph;
    reg.imageExtent.depth = 1;
    p_vkCmdCopyImageToBuffer(cb, img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, buf, 1, &reg);
    p_vkEndCommandBuffer(cb);

    VkSubmitInfo si = { VK_STRUCTURE_TYPE_SUBMIT_INFO };
    si.commandBufferCount = 1;
    si.pCommandBuffers = &cb;
    p_vkQueueSubmit(v->queue, 1, &si, VK_NULL_HANDLE);
    p_vkDeviceWaitIdle(v->dev);

    void *ptr = NULL;
    int pass = 0;
    if (p_vkMapMemory(v->dev, mem, 0, bufSize, 0, &ptr) == VK_SUCCESS && ptr) {
        const uint32_t *px = (const uint32_t *)ptr;
        uint32_t p0 = px[0], pMid = px[(ph / 2) * pw + (pw / 2)];
        uint64_t sumR = 0, sumG = 0, sumB = 0;
        for (uint32_t i = 0; i < pw * ph; i++) {
            /* B8G8R8A8_UNORM: byte0=B, byte1=G, byte2=R */
            uint32_t c = px[i];
            sumB += (c & 0xFFu);
            sumG += ((c >> 8) & 0xFFu);
            sumR += ((c >> 16) & 0xFFu);
        }
        unsigned avgR = (unsigned)(sumR / (pw * ph));
        unsigned avgG = (unsigned)(sumG / (pw * ph));
        unsigned avgB = (unsigned)(sumB / (pw * ph));
        pass = (avgR > 30u || avgG > 15u);
        printf("PIXEL_VERIFY: center=0x%08x p0=0x%08x avgRGB=(%u,%u,%u) %s\n",
               pMid, p0, avgR, avgG, avgB, pass ? "PASS" : "FAIL_DARK");
        p_vkUnmapMemory(v->dev, mem);
    }
    p_vkFreeMemory(v->dev, mem, NULL);
    p_vkDestroyBuffer(v->dev, buf, NULL);
    return pass;
}

int main(int argc, char **argv) {
    uint32_t width = 1024, height = 600;
    double durationSec = 15.0;
    float quality = 1.0f;
    const char *qualName = "normal";
    int offscreen = 0;
    int wantMode = 0; /* 0=IMMEDIATE, 1=FIFO, 2=MAILBOX */
    int smcGuard = 1;
    int coolWait = 0;

    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--width") && i + 1 < argc) width = (uint32_t)atoi(argv[++i]);
        else if (!strcmp(argv[i], "--height") && i + 1 < argc) height = (uint32_t)atoi(argv[++i]);
        else if (!strcmp(argv[i], "--duration") && i + 1 < argc) durationSec = atof(argv[++i]);
        else if (!strcmp(argv[i], "--offscreen")) offscreen = 1;
        else if (!strcmp(argv[i], "--vsync")) wantMode = 1;
        else if (!strcmp(argv[i], "--mailbox")) wantMode = 2;
        else if (!strcmp(argv[i], "--no-smc-guard")) smcGuard = 0;
        else if (!strcmp(argv[i], "--cool-wait")) coolWait = 1;
        else if (!strcmp(argv[i], "--quality") && i + 1 < argc) {
            qualName = argv[++i];
            if (!strcmp(qualName, "high")) quality = 2.0f;
            else if (!strcmp(qualName, "extreme")) quality = 3.0f;
            else quality = 1.0f;
        }
    }

    /* Pre-flight fanless MacBook Air thermal guard check */
    THERMAL_SNAP th0;
    PollThermal(&th0);
    if (coolWait && smcGuard && th0.smc_ok) {
        for (int w = 0; w < 25 && (th0.die_c >= 82.0f || th0.gpu_c >= 80.0f); w++) {
            Sleep(1000);
            PollThermal(&th0);
        }
    }
    printf("PREFLIGHT_THERMAL: smc=%d die=%.1fC gpu=%.1fC skin=%.1fC pwr=%.1fW cpuE=%uMHz cpuP=%uMHz gpuClk=%uMHz therm=%u\n",
           th0.smc_ok, th0.die_c, th0.gpu_c, th0.skin_c, th0.power_w,
           th0.cpu_e_mhz, th0.cpu_p_mhz, th0.gpu_mhz, th0.gpu_therm_lvl);
    fflush(stdout);
    if (smcGuard && !th0.smc_ok) {
        printf("ABORT: SMC thermal sensing unavailable (refusing unguarded FurMark run on fanless MacBook Air)\n");
        return 2;
    }
    if (smcGuard && (th0.die_c >= 88.0f || th0.gpu_c >= 88.0f)) {
        printf("ABORT: Starting die/gpu temp too high (die=%.1fC gpu=%.1fC >= 88C)\n", th0.die_c, th0.gpu_c);
        return 3;
    }

    HMODULE vkLib = LoadLibraryA("vulkan-1.dll");
    if (!vkLib) { printf("FAIL LoadLibrary vulkan-1.dll err=%lu\n", GetLastError()); return 1; }
    g_gipa = (PFN_vkGetInstanceProcAddr)GetProcAddress(vkLib, "vkGetInstanceProcAddr");
    if (!g_gipa) { printf("FAIL vkGetInstanceProcAddr\n"); return 1; }
    LOAD_INST(NULL, vkCreateInstance);

    VK_CTX v;
    ZeroMemory(&v, sizeof(v));
    v.offscreen = offscreen;

    const char *instExts[] = { "VK_KHR_surface", "VK_KHR_win32_surface" };
    VkApplicationInfo ai = { VK_STRUCTURE_TYPE_APPLICATION_INFO, NULL, "AuroraFurMarkVK", 1, "AuroraSilicon", 1, VK_API_VERSION_1_3 };
    VkInstanceCreateInfo ici = { VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, NULL, 0, &ai, 0, NULL,
                                 offscreen ? 0u : 2u, offscreen ? NULL : instExts };
    if (p_vkCreateInstance(&ici, NULL, &v.inst) != VK_SUCCESS) {
        printf("FAIL vkCreateInstance\n");
        return 1;
    }

    LOAD_INST(v.inst, vkDestroyInstance);
    LOAD_INST(v.inst, vkEnumeratePhysicalDevices);
    LOAD_INST(v.inst, vkGetPhysicalDeviceProperties);
    LOAD_INST(v.inst, vkGetPhysicalDeviceMemoryProperties);
    LOAD_INST(v.inst, vkGetPhysicalDeviceQueueFamilyProperties);
    LOAD_INST(v.inst, vkCreateWin32SurfaceKHR);
    LOAD_INST(v.inst, vkDestroySurfaceKHR);
    LOAD_INST(v.inst, vkGetPhysicalDeviceSurfaceSupportKHR);
    LOAD_INST(v.inst, vkGetPhysicalDeviceSurfaceCapabilitiesKHR);
    LOAD_INST(v.inst, vkGetPhysicalDeviceSurfaceFormatsKHR);
    LOAD_INST(v.inst, vkGetPhysicalDeviceSurfacePresentModesKHR);
    LOAD_INST(v.inst, vkCreateDevice);
    LOAD_INST(v.inst, vkGetDeviceProcAddr);

    uint32_t pdCnt = 8; VkPhysicalDevice pds[8];
    p_vkEnumeratePhysicalDevices(v.inst, &pdCnt, pds);
    if (pdCnt == 0) { printf("FAIL no Vulkan physical devices\n"); return 1; }
    v.pd = pds[0];
    VkPhysicalDeviceProperties props = {0};
    p_vkGetPhysicalDeviceProperties(v.pd, &props);
    p_vkGetPhysicalDeviceMemoryProperties(v.pd, &v.mp);
    printf("DEVICE: \"%s\" Vulkan %u.%u.%u mode=%s %ux%u quality=%s duration=%.0fs\n",
           props.deviceName, VK_VERSION_MAJOR(props.apiVersion),
           VK_VERSION_MINOR(props.apiVersion), VK_VERSION_PATCH(props.apiVersion),
           offscreen ? "OFFSCREEN" : "WINDOWED_DXGI", width, height, qualName, durationSec);
    fflush(stdout);

    HWND hwnd = NULL;
    if (!offscreen) {
        WNDCLASSA wc = {0};
        wc.lpfnWndProc = WndProc;
        wc.hInstance = GetModuleHandleA(NULL);
        wc.lpszClassName = "AuroraFurMarkVKWnd";
        wc.hCursor = LoadCursorA(NULL, IDC_ARROW);
        RegisterClassA(&wc);
        RECT rc = { 0, 0, (LONG)width, (LONG)height };
        AdjustWindowRect(&rc, WS_OVERLAPPEDWINDOW, FALSE);
        hwnd = CreateWindowExA(0, "AuroraFurMarkVKWnd", "Aurora FurMark Knot (VK) - Starting...",
                               WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT,
                               rc.right - rc.left, rc.bottom - rc.top, NULL, NULL, wc.hInstance, NULL);
        ShowWindow(hwnd, SW_SHOWNOACTIVATE);
        UpdateWindow(hwnd);
        VkWin32SurfaceCreateInfoKHR wsci = { VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR, NULL, 0, wc.hInstance, hwnd };
        if (p_vkCreateWin32SurfaceKHR(v.inst, &wsci, NULL, &v.surf) != VK_SUCCESS) {
            printf("FAIL vkCreateWin32SurfaceKHR\n");
            return 1;
        }
    }

    uint32_t qfCnt = 16; VkQueueFamilyProperties qfs[16];
    p_vkGetPhysicalDeviceQueueFamilyProperties(v.pd, &qfCnt, qfs);
    v.qFamily = 0;
    for (uint32_t i = 0; i < qfCnt; i++) {
        VkBool32 sup = VK_TRUE;
        if (!offscreen) p_vkGetPhysicalDeviceSurfaceSupportKHR(v.pd, i, v.surf, &sup);
        if ((qfs[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) && sup) { v.qFamily = i; break; }
    }

    float prio = 1.0f;
    VkDeviceQueueCreateInfo qci = { VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, NULL, 0, v.qFamily, 1, &prio };
    const char *devExts[] = { "VK_KHR_swapchain" };
    VkDeviceCreateInfo dci = { VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, NULL, 0, 1, &qci, 0, NULL,
                               offscreen ? 0u : 1u, offscreen ? NULL : devExts, NULL };
    if (p_vkCreateDevice(v.pd, &dci, NULL, &v.dev) != VK_SUCCESS) {
        printf("FAIL vkCreateDevice\n");
        return 1;
    }

    LOAD_DEV(v.dev, p_vkGetDeviceProcAddr, vkDestroyDevice);
    LOAD_DEV(v.dev, p_vkGetDeviceProcAddr, vkDeviceWaitIdle);
    LOAD_DEV(v.dev, p_vkGetDeviceProcAddr, vkGetDeviceQueue);
    LOAD_DEV(v.dev, p_vkGetDeviceProcAddr, vkCreateSwapchainKHR);
    LOAD_DEV(v.dev, p_vkGetDeviceProcAddr, vkDestroySwapchainKHR);
    LOAD_DEV(v.dev, p_vkGetDeviceProcAddr, vkGetSwapchainImagesKHR);
    LOAD_DEV(v.dev, p_vkGetDeviceProcAddr, vkAcquireNextImageKHR);
    LOAD_DEV(v.dev, p_vkGetDeviceProcAddr, vkQueuePresentKHR);
    LOAD_DEV(v.dev, p_vkGetDeviceProcAddr, vkCreateImage);
    LOAD_DEV(v.dev, p_vkGetDeviceProcAddr, vkDestroyImage);
    LOAD_DEV(v.dev, p_vkGetDeviceProcAddr, vkGetImageMemoryRequirements);
    LOAD_DEV(v.dev, p_vkGetDeviceProcAddr, vkBindImageMemory);
    LOAD_DEV(v.dev, p_vkGetDeviceProcAddr, vkCreateImageView);
    LOAD_DEV(v.dev, p_vkGetDeviceProcAddr, vkDestroyImageView);
    LOAD_DEV(v.dev, p_vkGetDeviceProcAddr, vkCreateBuffer);
    LOAD_DEV(v.dev, p_vkGetDeviceProcAddr, vkDestroyBuffer);
    LOAD_DEV(v.dev, p_vkGetDeviceProcAddr, vkGetBufferMemoryRequirements);
    LOAD_DEV(v.dev, p_vkGetDeviceProcAddr, vkBindBufferMemory);
    LOAD_DEV(v.dev, p_vkGetDeviceProcAddr, vkAllocateMemory);
    LOAD_DEV(v.dev, p_vkGetDeviceProcAddr, vkFreeMemory);
    LOAD_DEV(v.dev, p_vkGetDeviceProcAddr, vkMapMemory);
    LOAD_DEV(v.dev, p_vkGetDeviceProcAddr, vkUnmapMemory);
    LOAD_DEV(v.dev, p_vkGetDeviceProcAddr, vkCreateShaderModule);
    LOAD_DEV(v.dev, p_vkGetDeviceProcAddr, vkDestroyShaderModule);
    LOAD_DEV(v.dev, p_vkGetDeviceProcAddr, vkCreateRenderPass);
    LOAD_DEV(v.dev, p_vkGetDeviceProcAddr, vkDestroyRenderPass);
    LOAD_DEV(v.dev, p_vkGetDeviceProcAddr, vkCreateFramebuffer);
    LOAD_DEV(v.dev, p_vkGetDeviceProcAddr, vkDestroyFramebuffer);
    LOAD_DEV(v.dev, p_vkGetDeviceProcAddr, vkCreatePipelineLayout);
    LOAD_DEV(v.dev, p_vkGetDeviceProcAddr, vkDestroyPipelineLayout);
    LOAD_DEV(v.dev, p_vkGetDeviceProcAddr, vkCreateGraphicsPipelines);
    LOAD_DEV(v.dev, p_vkGetDeviceProcAddr, vkDestroyPipeline);
    LOAD_DEV(v.dev, p_vkGetDeviceProcAddr, vkCreateCommandPool);
    LOAD_DEV(v.dev, p_vkGetDeviceProcAddr, vkDestroyCommandPool);
    LOAD_DEV(v.dev, p_vkGetDeviceProcAddr, vkAllocateCommandBuffers);
    LOAD_DEV(v.dev, p_vkGetDeviceProcAddr, vkResetCommandBuffer);
    LOAD_DEV(v.dev, p_vkGetDeviceProcAddr, vkBeginCommandBuffer);
    LOAD_DEV(v.dev, p_vkGetDeviceProcAddr, vkEndCommandBuffer);
    LOAD_DEV(v.dev, p_vkGetDeviceProcAddr, vkCmdBeginRenderPass);
    LOAD_DEV(v.dev, p_vkGetDeviceProcAddr, vkCmdEndRenderPass);
    LOAD_DEV(v.dev, p_vkGetDeviceProcAddr, vkCmdBindPipeline);
    LOAD_DEV(v.dev, p_vkGetDeviceProcAddr, vkCmdSetViewport);
    LOAD_DEV(v.dev, p_vkGetDeviceProcAddr, vkCmdSetScissor);
    LOAD_DEV(v.dev, p_vkGetDeviceProcAddr, vkCmdPushConstants);
    LOAD_DEV(v.dev, p_vkGetDeviceProcAddr, vkCmdDraw);
    LOAD_DEV(v.dev, p_vkGetDeviceProcAddr, vkCmdPipelineBarrier);
    LOAD_DEV(v.dev, p_vkGetDeviceProcAddr, vkCmdCopyImageToBuffer);
    LOAD_DEV(v.dev, p_vkGetDeviceProcAddr, vkCreateSemaphore);
    LOAD_DEV(v.dev, p_vkGetDeviceProcAddr, vkDestroySemaphore);
    LOAD_DEV(v.dev, p_vkGetDeviceProcAddr, vkCreateFence);
    LOAD_DEV(v.dev, p_vkGetDeviceProcAddr, vkDestroyFence);
    LOAD_DEV(v.dev, p_vkGetDeviceProcAddr, vkWaitForFences);
    LOAD_DEV(v.dev, p_vkGetDeviceProcAddr, vkResetFences);
    LOAD_DEV(v.dev, p_vkGetDeviceProcAddr, vkQueueSubmit);

    p_vkGetDeviceQueue(v.dev, v.qFamily, 0, &v.queue);

    if (!CreateSwapchainOrOffscreen(&v, width, height, wantMode)) {
        printf("FAIL CreateSwapchainOrOffscreen\n");
        return 1;
    }
    if (!offscreen) {
        const char *pmStr = (v.presentMode == VK_PRESENT_MODE_IMMEDIATE_KHR) ? "IMMEDIATE"
                          : (v.presentMode == VK_PRESENT_MODE_MAILBOX_KHR)   ? "MAILBOX" : "FIFO";
        printf("WSI: swapchain=%ux%u images=%u fmt=%u presentMode=%s\n",
               v.extent.width, v.extent.height, v.imgCount, v.fmt, pmStr);
        fflush(stdout);
    }

    /* Build FurMark-Knot Graphics Pipeline */
    VkShaderModuleCreateInfo vsCi = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0, sizeof(kFurMarkVertSpv), kFurMarkVertSpv };
    VkShaderModuleCreateInfo fsCi = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0, sizeof(kFurMarkFragSpv), kFurMarkFragSpv };
    VkShaderModule vsMod = VK_NULL_HANDLE, fsMod = VK_NULL_HANDLE;
    if (p_vkCreateShaderModule(v.dev, &vsCi, NULL, &vsMod) != VK_SUCCESS ||
        p_vkCreateShaderModule(v.dev, &fsCi, NULL, &fsMod) != VK_SUCCESS) {
        printf("FAIL vkCreateShaderModule\n");
        return 1;
    }

    VkPushConstantRange pcr = { VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(PUSH_DATA) };
    VkPipelineLayoutCreateInfo plci = { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
    plci.pushConstantRangeCount = 1;
    plci.pPushConstantRanges = &pcr;
    if (p_vkCreatePipelineLayout(v.dev, &plci, NULL, &v.pipeLayout) != VK_SUCCESS) return 1;

    VkPipelineShaderStageCreateInfo stages[2] = {
        { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, NULL, 0, VK_SHADER_STAGE_VERTEX_BIT, vsMod, "main", NULL },
        { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, NULL, 0, VK_SHADER_STAGE_FRAGMENT_BIT, fsMod, "main", NULL },
    };
    VkPipelineVertexInputStateCreateInfo vi = { VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO };
    VkPipelineInputAssemblyStateCreateInfo ia = { VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, NULL, 0, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, VK_FALSE };
    VkPipelineViewportStateCreateInfo vp = { VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, NULL, 0, 1, NULL, 1, NULL };
    VkPipelineRasterizationStateCreateInfo rs = { VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO };
    rs.polygonMode = VK_POLYGON_MODE_FILL;
    rs.cullMode = VK_CULL_MODE_NONE;
    rs.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
    rs.lineWidth = 1.0f;
    VkPipelineMultisampleStateCreateInfo ms = { VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO };
    ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    VkPipelineColorBlendAttachmentState cba = {0};
    cba.colorWriteMask = 0xFu;
    VkPipelineColorBlendStateCreateInfo cbState = { VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO };
    cbState.attachmentCount = 1;
    cbState.pAttachments = &cba;
    VkDynamicState dynStates[2] = { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR };
    VkPipelineDynamicStateCreateInfo dyn = { VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO, NULL, 0, 2, dynStates };

    VkGraphicsPipelineCreateInfo gpci = { VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO };
    gpci.stageCount = 2;
    gpci.pStages = stages;
    gpci.pVertexInputState = &vi;
    gpci.pInputAssemblyState = &ia;
    gpci.pViewportState = &vp;
    gpci.pRasterizationState = &rs;
    gpci.pMultisampleState = &ms;
    gpci.pColorBlendState = &cbState;
    gpci.pDynamicState = &dyn;
    gpci.layout = v.pipeLayout;
    gpci.renderPass = v.rp;
    if (p_vkCreateGraphicsPipelines(v.dev, VK_NULL_HANDLE, 1, &gpci, NULL, &v.pipe) != VK_SUCCESS) {
        printf("FAIL vkCreateGraphicsPipelines\n");
        return 1;
    }
    p_vkDestroyShaderModule(v.dev, vsMod, NULL);
    p_vkDestroyShaderModule(v.dev, fsMod, NULL);

    VkCommandPoolCreateInfo cpci = { VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, NULL, VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, v.qFamily };
    p_vkCreateCommandPool(v.dev, &cpci, NULL, &v.pool);
    VkCommandBufferAllocateInfo cbai = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, NULL, v.pool, VK_COMMAND_BUFFER_LEVEL_PRIMARY, MAX_FIF };
    p_vkAllocateCommandBuffers(v.dev, &cbai, v.cbs);
    for (int i = 0; i < MAX_FIF; i++) {
        VkSemaphoreCreateInfo sci = { VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO };
        VkFenceCreateInfo fci = { VK_STRUCTURE_TYPE_FENCE_CREATE_INFO, NULL, VK_FENCE_CREATE_SIGNALED_BIT };
        p_vkCreateSemaphore(v.dev, &sci, NULL, &v.semAcq[i]);
        p_vkCreateSemaphore(v.dev, &sci, NULL, &v.semRen[i]);
        p_vkCreateFence(v.dev, &fci, NULL, &v.fences[i]);
    }

    LARGE_INTEGER freq, tStart, tLastLog, tFramePrev, tNow;
    QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&tStart);
    tLastLog = tStart;
    tFramePrev = tStart;

    uint64_t totalFrames = 0, secFrames = 0;
    double minMs = 1e9, maxMs = 0.0;
    float peakDieC = th0.die_c, peakGpuC = th0.gpu_c, peakSkinC = th0.skin_c, peakPwrW = th0.power_w;
    unsigned peakGpuMhz = th0.gpu_mhz;
    int thermAborted = 0, thermPaced = 0;
    uint32_t lastIdx = 0;

    while (!gQuit) {
        if (!offscreen) {
            MSG msg;
            while (PeekMessageA(&msg, NULL, 0, 0, PM_REMOVE)) {
                if (msg.message == WM_QUIT) gQuit = 1;
                TranslateMessage(&msg);
                DispatchMessageA(&msg);
            }
            if (gQuit) break;
        }

        QueryPerformanceCounter(&tNow);
        double elapsed = (double)(tNow.QuadPart - tStart.QuadPart) / (double)freq.QuadPart;
        if (durationSec > 0.0 && elapsed >= durationSec) break;

        uint32_t fif = (uint32_t)(totalFrames % MAX_FIF);
        p_vkWaitForFences(v.dev, 1, &v.fences[fif], VK_TRUE, UINT64_MAX);

        uint32_t imgIdx = (uint32_t)(totalFrames % v.imgCount);
        if (!offscreen) {
            VkResult ar = p_vkAcquireNextImageKHR(v.dev, v.sc, UINT64_MAX, v.semAcq[fif], VK_NULL_HANDLE, &imgIdx);
            if (ar == VK_ERROR_OUT_OF_DATE_KHR || gResized) {
                gResized = 0;
                p_vkDeviceWaitIdle(v.dev);
                DestroySwapchainResources(&v);
                if (!CreateSwapchainOrOffscreen(&v, width, height, wantMode)) break;
                continue;
            } else if (ar != VK_SUCCESS && ar != VK_SUBOPTIMAL_KHR) {
                printf("FAIL vkAcquireNextImageKHR r=%d\n", ar);
                break;
            }
        }
        lastIdx = imgIdx;

        p_vkResetFences(v.dev, 1, &v.fences[fif]);
        VkCommandBuffer cb = v.cbs[fif];
        p_vkResetCommandBuffer(cb, 0);
        VkCommandBufferBeginInfo bi = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, NULL, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT };
        p_vkBeginCommandBuffer(cb, &bi);

        VkRenderPassBeginInfo rpbi = { VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO };
        rpbi.renderPass = v.rp;
        rpbi.framebuffer = v.fbs[imgIdx];
        rpbi.renderArea.extent = v.extent;
        p_vkCmdBeginRenderPass(cb, &rpbi, VK_SUBPASS_CONTENTS_INLINE);
        p_vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, v.pipe);
        VkViewport vpRect = { 0.0f, 0.0f, (float)v.extent.width, (float)v.extent.height, 0.0f, 1.0f };
        VkRect2D scRect = { {0, 0}, v.extent };
        p_vkCmdSetViewport(cb, 0, 1, &vpRect);
        p_vkCmdSetScissor(cb, 0, 1, &scRect);
        PUSH_DATA pd = { (float)elapsed, (float)v.extent.width, (float)v.extent.height, quality };
        p_vkCmdPushConstants(cb, v.pipeLayout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(pd), &pd);
        p_vkCmdDraw(cb, 3, 1, 0, 0);
        p_vkCmdEndRenderPass(cb);
        p_vkEndCommandBuffer(cb);

        VkPipelineStageFlags waitStage = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
        VkSubmitInfo si = { VK_STRUCTURE_TYPE_SUBMIT_INFO };
        si.commandBufferCount = 1;
        si.pCommandBuffers = &cb;
        if (!offscreen) {
            si.waitSemaphoreCount = 1;
            si.pWaitSemaphores = &v.semAcq[fif];
            si.pWaitDstStageMask = &waitStage;
            si.signalSemaphoreCount = 1;
            si.pSignalSemaphores = &v.semRen[fif];
        }
        VkResult sr = p_vkQueueSubmit(v.queue, 1, &si, v.fences[fif]);
        if (sr != VK_SUCCESS) { printf("FAIL vkQueueSubmit r=%d\n", sr); break; }

        if (!offscreen) {
            VkPresentInfoKHR pi = { VK_STRUCTURE_TYPE_PRESENT_INFO_KHR };
            pi.waitSemaphoreCount = 1;
            pi.pWaitSemaphores = &v.semRen[fif];
            pi.swapchainCount = 1;
            pi.pSwapchains = &v.sc;
            pi.pImageIndices = &imgIdx;
            VkResult pr = p_vkQueuePresentKHR(v.queue, &pi);
            if (pr == VK_ERROR_OUT_OF_DATE_KHR) {
                p_vkDeviceWaitIdle(v.dev);
                DestroySwapchainResources(&v);
                if (!CreateSwapchainOrOffscreen(&v, width, height, wantMode)) break;
            } else if (pr != VK_SUCCESS && pr != VK_SUBOPTIMAL_KHR) {
                printf("FAIL vkQueuePresentKHR r=%d\n", pr);
                break;
            }
        }

        QueryPerformanceCounter(&tNow);
        double dtMs = (double)(tNow.QuadPart - tFramePrev.QuadPart) * 1000.0 / (double)freq.QuadPart;
        tFramePrev = tNow;
        if (totalFrames > 0) {
            if (dtMs < minMs) minMs = dtMs;
            if (dtMs > maxMs) maxMs = dtMs;
        }
        totalFrames++;
        secFrames++;

        if (thermPaced) Sleep(4);

        double logDt = (double)(tNow.QuadPart - tLastLog.QuadPart) / (double)freq.QuadPart;
        if (logDt >= 1.0) {
            double curFps = secFrames / logDt;
            THERMAL_SNAP th;
            PollThermal(&th);
            if (th.die_c > peakDieC) peakDieC = th.die_c;
            if (th.gpu_c > peakGpuC) peakGpuC = th.gpu_c;
            if (th.skin_c > peakSkinC) peakSkinC = th.skin_c;
            if (th.power_w > peakPwrW) peakPwrW = th.power_w;
            if (th.gpu_mhz > peakGpuMhz) peakGpuMhz = th.gpu_mhz;

            printf("[t=%4.1fs] fps=%6.1f ms=%5.2f gpu=%4uMHz gpuC=%4.1f dieC=%4.1f skinC=%4.1f pwr=%4.1fW cpuE=%4u cpuP=%4u gTherm=%u cTherm=%u ref=%u\n",
                   elapsed, curFps, (curFps > 0.0) ? (1000.0 / curFps) : 0.0,
                   th.gpu_mhz, th.gpu_c, th.die_c, th.skin_c, th.power_w,
                   th.cpu_e_mhz, th.cpu_p_mhz, th.gpu_therm_lvl, th.cpu_therm_lvl, th.gpu_refusals);
            fflush(stdout);

            if (hwnd) {
                char title[256];
                snprintf(title, sizeof(title),
                         "Aurora FurMark Knot (VK) | %ux%u | %.1f FPS (%.2f ms) | M5 GPU: %u MHz | GPU %.1fC Die %.1fC Skin %.1fC | %.1fW",
                         v.extent.width, v.extent.height, curFps,
                         (curFps > 0.0) ? (1000.0 / curFps) : 0.0,
                         th.gpu_mhz, th.gpu_c, th.die_c, th.skin_c, th.power_w);
                SetWindowTextA(hwnd, title);
            }

            if (smcGuard) {
                if (th.die_c >= 97.0f || th.gpu_c >= 97.0f) {
                    printf("[THERM-ABORT] Emergency safe stop at die=%.1fC gpu=%.1fC!\n", th.die_c, th.gpu_c);
                    thermAborted = 1;
                    break;
                } else if (th.die_c >= 93.0f || th.gpu_c >= 93.0f || th.skin_c >= 53.0f) {
                    if (!thermPaced) printf("[THERM-PACE] Engaging gentle frame pacing at die=%.1fC gpu=%.1fC skin=%.1fC\n", th.die_c, th.gpu_c, th.skin_c);
                    thermPaced = 1;
                } else if (thermPaced && th.die_c < 88.0f && th.gpu_c < 88.0f && th.skin_c < 50.0f) {
                    thermPaced = 0;
                }
            }
            secFrames = 0;
            tLastLog = tNow;
        }
    }

    p_vkDeviceWaitIdle(v.dev);
    QueryPerformanceCounter(&tNow);
    double totalSec = (double)(tNow.QuadPart - tStart.QuadPart) / (double)freq.QuadPart;
    double avgFps = (totalSec > 0.0) ? ((double)totalFrames / totalSec) : 0.0;
    int pxOk = VerifyRenderedPixels(&v, v.imgs[lastIdx],
        offscreen ? VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL : VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);

    THERMAL_SNAP thEnd;
    PollThermal(&thEnd);
    printf("SUMMARY: frames=%llu time=%.2fs avg_fps=%.1f avg_ms=%.2f min_ms=%.2f max_ms=%.2f peak_gpu=%uMHz peak_die=%.1fC peak_gpuC=%.1fC peak_skin=%.1fC peak_pwr=%.1fW ref=%u px=%s therm_abort=%d\n",
           (unsigned long long)totalFrames, totalSec, avgFps,
           (avgFps > 0.0) ? (1000.0 / avgFps) : 0.0,
           (minMs < 1e8) ? minMs : 0.0, maxMs,
           peakGpuMhz, peakDieC, peakGpuC, peakSkinC, peakPwrW,
           thEnd.gpu_refusals, pxOk ? "PASS" : "FAIL", thermAborted);
    fflush(stdout);

    for (int i = 0; i < MAX_FIF; i++) {
        p_vkDestroyFence(v.dev, v.fences[i], NULL);
        p_vkDestroySemaphore(v.dev, v.semRen[i], NULL);
        p_vkDestroySemaphore(v.dev, v.semAcq[i], NULL);
    }
    p_vkDestroyCommandPool(v.dev, v.pool, NULL);
    p_vkDestroyPipeline(v.dev, v.pipe, NULL);
    p_vkDestroyPipelineLayout(v.dev, v.pipeLayout, NULL);
    DestroySwapchainResources(&v);
    if (v.sc) p_vkDestroySwapchainKHR(v.dev, v.sc, NULL);
    if (v.rp) p_vkDestroyRenderPass(v.dev, v.rp, NULL);
    p_vkDestroyDevice(v.dev, NULL);
    if (v.surf) p_vkDestroySurfaceKHR(v.inst, v.surf, NULL);
    if (hwnd) DestroyWindow(hwnd);
    p_vkDestroyInstance(v.inst, NULL);
    if (gSmcHandle != INVALID_HANDLE_VALUE) CloseHandle(gSmcHandle);
    if (gCpuHandle != INVALID_HANDLE_VALUE) CloseHandle(gCpuHandle);
    if (gGpuRegKey) RegCloseKey(gGpuRegKey);
    return (totalFrames > 0 && pxOk && !thermAborted) ? 0 : 1;
}
