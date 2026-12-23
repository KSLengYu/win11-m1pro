/* SPDX-License-Identifier: MIT
 *
 * AuroraDxgi12: Lightweight forwarding DXGI proxy for vkd3d-proton on native
 * Windows ARM64 and x64.
 *
 * All non-factory exports forward directly via PE export forwarding to
 * win_dxgi.dll (a same-directory copy/hardlink of System32\dxgi.dll), so
 * System32\d3d11.dll and Honeykrisp's zero-copy D3D11/DXGI FLIP_DISCARD WSI
 * operate against the real Windows DXGI runtime in the exact same process.
 *
 * CreateDXGIFactory* wraps the real Microsoft IDXGIFactory7 and intercepts
 * CreateSwapChain* ONLY when pDevice exposes vkd3d-proton's
 * IID_IDXGIVkSwapChainFactory; all D3D11/native devices pass straight through.
 */

#define COBJMACROS
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <initguid.h>
#include <dxgi1_6.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* Minimal Vulkan Win32 types so we don't depend on external Vulkan headers. */
typedef uint32_t VkFlags;
typedef int32_t  VkResult;
typedef struct VkInstance_T *VkInstance;
typedef struct VkPhysicalDevice_T *VkPhysicalDevice;
typedef uint64_t VkSurfaceKHR;
typedef void (*PFN_vkVoidFunction)(void);

#define VK_SUCCESS 0
#define VK_ERROR_INITIALIZATION_FAILED (-3)
#define VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR 1000009000

typedef struct VkWin32SurfaceCreateInfoKHR {
    uint32_t    sType;
    const void *pNext;
    VkFlags     flags;
    HINSTANCE   hinstance;
    HWND        hwnd;
} VkWin32SurfaceCreateInfoKHR;

typedef PFN_vkVoidFunction (WINAPI *PFN_vkGetInstanceProcAddr)(VkInstance, const char *);
typedef VkResult (WINAPI *PFN_vkCreateWin32SurfaceKHR)(
    VkInstance, const VkWin32SurfaceCreateInfoKHR *, const void *, VkSurfaceKHR *);

/* vkd3d-proton swapchain factory interfaces (vkd3d_swapchain_factory.idl). */
typedef struct DXGI_VK_HDR_METADATA {
    DXGI_HDR_METADATA_TYPE Type;
    union {
        DXGI_HDR_METADATA_HDR10 HDR10;
    };
} DXGI_VK_HDR_METADATA;

typedef struct DXGI_VK_FRAME_STATISTICS {
    UINT64 PresentCount;
    UINT64 PresentQPCTime;
} DXGI_VK_FRAME_STATISTICS;

static const GUID IID_IDXGIVkSurfaceFactory =
    { 0x1e7895a1, 0x1bc3, 0x4f9c, { 0xa6, 0x70, 0x29, 0x0a, 0x4b, 0xc9, 0x58, 0x1a } };
static const GUID IID_IDXGIVkSwapChain1 =
    { 0x785326d4, 0xb77b, 0x4826, { 0xae, 0x70, 0x8d, 0x08, 0x30, 0x8e, 0xe6, 0xd1 } };
static const GUID IID_IDXGIVkSwapChainFactory =
    { 0xe7d6c3ca, 0x23a0, 0x4e08, { 0x9f, 0x2f, 0xea, 0x52, 0x31, 0xdf, 0x66, 0x33 } };

struct IDXGIVkSurfaceFactory : public IUnknown {
    virtual VkResult STDMETHODCALLTYPE CreateSurface(
        VkInstance instance, VkPhysicalDevice adapter, VkSurfaceKHR *pSurface) = 0;
};

struct IDXGIVkSwapChain : public IUnknown {
    virtual HRESULT STDMETHODCALLTYPE GetDesc(DXGI_SWAP_CHAIN_DESC1 *pDesc) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetAdapter(REFIID riid, void **ppvObject) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetDevice(REFIID riid, void **ppDevice) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetImage(UINT BufferId, REFIID riid, void **ppBuffer) = 0;
    virtual UINT STDMETHODCALLTYPE GetImageIndex() = 0;
    virtual UINT STDMETHODCALLTYPE GetFrameLatency() = 0;
    virtual HANDLE STDMETHODCALLTYPE GetFrameLatencyEvent() = 0;
    virtual HRESULT STDMETHODCALLTYPE ChangeProperties(
        const DXGI_SWAP_CHAIN_DESC1 *pDesc, const UINT *pNodeMasks, IUnknown *const *ppPresentQueues) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetPresentRegion(const RECT *pRegion) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetGammaControl(UINT NumControlPoints, const DXGI_RGB *pControlPoints) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetFrameLatency(UINT MaxLatency) = 0;
    virtual HRESULT STDMETHODCALLTYPE Present(
        UINT SyncInterval, UINT PresentFlags, const DXGI_PRESENT_PARAMETERS *pPresentParameters) = 0;
    virtual UINT STDMETHODCALLTYPE CheckColorSpaceSupport(DXGI_COLOR_SPACE_TYPE ColorSpace) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetColorSpace(DXGI_COLOR_SPACE_TYPE ColorSpace) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetHDRMetaData(const DXGI_VK_HDR_METADATA *pMetaData) = 0;
};

struct IDXGIVkSwapChain1 : public IDXGIVkSwapChain {
    virtual void STDMETHODCALLTYPE GetLastPresentCount(UINT64 *pLastPresentCount) = 0;
    virtual void STDMETHODCALLTYPE GetFrameStatistics(DXGI_VK_FRAME_STATISTICS *pFrameStatistics) = 0;
};

struct IDXGIVkSwapChain2 : public IDXGIVkSwapChain1 {
    virtual void STDMETHODCALLTYPE SetTargetFrameRate(double FrameRate) = 0;
};

struct IDXGIVkSwapChainFactory : public IUnknown {
    virtual HRESULT STDMETHODCALLTYPE CreateSwapChain(
        IDXGIVkSurfaceFactory *pSurfaceFactory,
        const DXGI_SWAP_CHAIN_DESC1 *pDesc,
        IDXGIVkSwapChain **ppSwapChain) = 0;
};

/* Global module handle + real win_dxgi.dll loader */
static HMODULE g_self = nullptr;
static INIT_ONCE g_init_once = INIT_ONCE_STATIC_INIT;
static HMODULE g_real_dxgi = nullptr;

typedef HRESULT (WINAPI *PFN_CreateDXGIFactory)(REFIID, void **);
typedef HRESULT (WINAPI *PFN_CreateDXGIFactory1)(REFIID, void **);
typedef HRESULT (WINAPI *PFN_CreateDXGIFactory2)(UINT, REFIID, void **);

static PFN_CreateDXGIFactory  g_pfnCreateDXGIFactory  = nullptr;
static PFN_CreateDXGIFactory1 g_pfnCreateDXGIFactory1 = nullptr;
static PFN_CreateDXGIFactory2 g_pfnCreateDXGIFactory2 = nullptr;

static BOOL CALLBACK init_real_dxgi(PINIT_ONCE, PVOID, PVOID *) {
    WCHAR path[MAX_PATH];
    DWORD len = GetModuleFileNameW(g_self, path, MAX_PATH);
    if (len > 0 && len < MAX_PATH) {
        WCHAR *slash = wcsrchr(path, L'\\');
        if (slash && (size_t)(slash - path) + 16 < MAX_PATH) {
            wcscpy(slash + 1, L"win_dxgi.dll");
            g_real_dxgi = LoadLibraryW(path);
        }
    }
    if (!g_real_dxgi)
        g_real_dxgi = LoadLibraryW(L"win_dxgi.dll");
    if (g_real_dxgi) {
        g_pfnCreateDXGIFactory = (PFN_CreateDXGIFactory)GetProcAddress(g_real_dxgi, "CreateDXGIFactory");
        g_pfnCreateDXGIFactory1 = (PFN_CreateDXGIFactory1)GetProcAddress(g_real_dxgi, "CreateDXGIFactory1");
        g_pfnCreateDXGIFactory2 = (PFN_CreateDXGIFactory2)GetProcAddress(g_real_dxgi, "CreateDXGIFactory2");
    }
    return TRUE;
}

static bool ensure_real_dxgi() {
    InitOnceExecuteOnce(&g_init_once, init_real_dxgi, nullptr, nullptr);
    return g_real_dxgi != nullptr;
}

/* =========================================================================
 * AuroraVkSurfaceFactory: bridges HWND -> vkCreateWin32SurfaceKHR
 * ========================================================================= */
class AuroraVkSurfaceFactory final : public IDXGIVkSurfaceFactory {
    LONG m_ref = 1;
    HWND m_hwnd;
public:
    explicit AuroraVkSurfaceFactory(HWND hwnd) : m_hwnd(hwnd) {}

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppv) override {
        if (!ppv) return E_POINTER;
        if (IsEqualGUID(riid, IID_IUnknown) || IsEqualGUID(riid, IID_IDXGIVkSurfaceFactory)) {
            *ppv = static_cast<IDXGIVkSurfaceFactory *>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return (ULONG)InterlockedIncrement(&m_ref); }
    ULONG STDMETHODCALLTYPE Release() override {
        ULONG r = (ULONG)InterlockedDecrement(&m_ref);
        if (r == 0) delete this;
        return r;
    }

    VkResult STDMETHODCALLTYPE CreateSurface(
        VkInstance instance, VkPhysicalDevice, VkSurfaceKHR *pSurface) override {
        if (!pSurface || !m_hwnd) return VK_ERROR_INITIALIZATION_FAILED;
        HMODULE vk = GetModuleHandleW(L"vulkan-1.dll");
        if (!vk) vk = LoadLibraryW(L"vulkan-1.dll");
        if (!vk) return VK_ERROR_INITIALIZATION_FAILED;
        auto get_proc = (PFN_vkGetInstanceProcAddr)GetProcAddress(vk, "vkGetInstanceProcAddr");
        if (!get_proc) return VK_ERROR_INITIALIZATION_FAILED;
        auto create_win32 = (PFN_vkCreateWin32SurfaceKHR)get_proc(instance, "vkCreateWin32SurfaceKHR");
        if (!create_win32) return VK_ERROR_INITIALIZATION_FAILED;

        VkWin32SurfaceCreateInfoKHR sci = {};
        sci.sType = VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR;
        sci.hinstance = (HINSTANCE)GetWindowLongPtrW(m_hwnd, GWLP_HINSTANCE);
        if (!sci.hinstance) sci.hinstance = GetModuleHandleW(nullptr);
        sci.hwnd = m_hwnd;
        return create_win32(instance, &sci, nullptr, pSurface);
    }
};

/* =========================================================================
 * AuroraDxgiSwapChain: wraps vkd3d-proton IDXGIVkSwapChain -> IDXGISwapChain4
 * ========================================================================= */
class AuroraDxgiSwapChain final : public IDXGISwapChain4 {
    LONG m_ref = 1;
    IDXGIFactory *m_factory = nullptr;
    IDXGIVkSwapChain *m_vk = nullptr;
    IDXGIVkSwapChain1 *m_vk1 = nullptr;
    HWND m_hwnd = nullptr;
    DXGI_SWAP_CHAIN_DESC1 m_desc1 = {};
    DXGI_SWAP_CHAIN_FULLSCREEN_DESC m_fs_desc = {};
    DXGI_RGBA m_bg_color = { 0.0f, 0.0f, 0.0f, 1.0f };
    DXGI_MODE_ROTATION m_rotation = DXGI_MODE_ROTATION_IDENTITY;
    UINT m_src_w = 0, m_src_h = 0;
    DXGI_MATRIX_3X2_F m_matrix = { 1, 0, 0, 1, 0, 0 };
    BOOL m_fullscreen = FALSE;
    LONG_PTR m_saved_style = 0;
    RECT m_saved_rect = {};

    void fill_size_if_zero(UINT &w, UINT &h) const {
        if (w == 0 || h == 0) {
            RECT rc = {};
            if (m_hwnd && GetClientRect(m_hwnd, &rc)) {
                if (w == 0) w = (UINT)(rc.right > rc.left ? (rc.right - rc.left) : 1);
                if (h == 0) h = (UINT)(rc.bottom > rc.top ? (rc.bottom - rc.top) : 1);
            }
            if (w == 0) w = 1;
            if (h == 0) h = 1;
        }
    }

public:
    AuroraDxgiSwapChain(IDXGIFactory *factory, IDXGIVkSwapChain *vk, HWND hwnd,
                        const DXGI_SWAP_CHAIN_DESC1 *desc1,
                        const DXGI_SWAP_CHAIN_FULLSCREEN_DESC *fs)
        : m_factory(factory), m_vk(vk), m_hwnd(hwnd) {
        if (m_factory) m_factory->AddRef();
        if (m_vk) {
            m_vk->AddRef();
            m_vk->QueryInterface(IID_IDXGIVkSwapChain1, (void **)&m_vk1);
        }
        if (desc1) m_desc1 = *desc1;
        if (fs) {
            m_fs_desc = *fs;
            m_fullscreen = !fs->Windowed;
        } else {
            m_fs_desc.Windowed = TRUE;
            m_fs_desc.RefreshRate = { 60, 1 };
        }
        m_src_w = m_desc1.Width;
        m_src_h = m_desc1.Height;
    }

    ~AuroraDxgiSwapChain() {
        if (m_vk1) m_vk1->Release();
        if (m_vk) m_vk->Release();
        if (m_factory) m_factory->Release();
    }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppv) override {
        if (!ppv) return E_POINTER;
        if (IsEqualGUID(riid, IID_IUnknown) ||
            IsEqualGUID(riid, IID_IDXGIObject) ||
            IsEqualGUID(riid, IID_IDXGIDeviceSubObject) ||
            IsEqualGUID(riid, IID_IDXGISwapChain) ||
            IsEqualGUID(riid, IID_IDXGISwapChain1) ||
            IsEqualGUID(riid, IID_IDXGISwapChain2) ||
            IsEqualGUID(riid, IID_IDXGISwapChain3) ||
            IsEqualGUID(riid, IID_IDXGISwapChain4)) {
            *ppv = static_cast<IDXGISwapChain4 *>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return (ULONG)InterlockedIncrement(&m_ref); }
    ULONG STDMETHODCALLTYPE Release() override {
        ULONG r = (ULONG)InterlockedDecrement(&m_ref);
        if (r == 0) delete this;
        return r;
    }

    /* IDXGIObject */
    HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID, UINT, const void *) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE SetPrivateDataInterface(REFGUID, const IUnknown *) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID, UINT *, void *) override { return DXGI_ERROR_NOT_FOUND; }
    HRESULT STDMETHODCALLTYPE GetParent(REFIID riid, void **ppParent) override {
        return m_factory ? m_factory->QueryInterface(riid, ppParent) : E_NOINTERFACE;
    }

    /* IDXGIDeviceSubObject */
    HRESULT STDMETHODCALLTYPE GetDevice(REFIID riid, void **ppDevice) override {
        return m_vk->GetDevice(riid, ppDevice);
    }

    /* IDXGISwapChain */
    HRESULT STDMETHODCALLTYPE Present(UINT SyncInterval, UINT Flags) override {
        return m_vk->Present(SyncInterval, Flags, nullptr);
    }
    HRESULT STDMETHODCALLTYPE GetBuffer(UINT Buffer, REFIID riid, void **ppSurface) override {
        return m_vk->GetImage(Buffer, riid, ppSurface);
    }
    HRESULT STDMETHODCALLTYPE SetFullscreenState(BOOL Fullscreen, IDXGIOutput *) override {
        if (Fullscreen == m_fullscreen) return S_OK;
        if (m_hwnd) {
            if (Fullscreen) {
                m_saved_style = GetWindowLongPtrW(m_hwnd, GWL_STYLE);
                GetWindowRect(m_hwnd, &m_saved_rect);
                HMONITOR mon = MonitorFromWindow(m_hwnd, MONITOR_DEFAULTTOPRIMARY);
                MONITORINFO mi = {};
                mi.cbSize = sizeof(mi);
                if (GetMonitorInfoW(mon, &mi)) {
                    SetWindowLongPtrW(m_hwnd, GWL_STYLE,
                        (m_saved_style & ~(WS_CAPTION | WS_THICKFRAME)) | WS_POPUP);
                    SetWindowPos(m_hwnd, HWND_TOP,
                        mi.rcMonitor.left, mi.rcMonitor.top,
                        mi.rcMonitor.right - mi.rcMonitor.left,
                        mi.rcMonitor.bottom - mi.rcMonitor.top,
                        SWP_FRAMECHANGED | SWP_NOACTIVATE);
                }
            } else if (m_saved_style != 0) {
                SetWindowLongPtrW(m_hwnd, GWL_STYLE, m_saved_style);
                SetWindowPos(m_hwnd, HWND_NOTOPMOST,
                    m_saved_rect.left, m_saved_rect.top,
                    m_saved_rect.right - m_saved_rect.left,
                    m_saved_rect.bottom - m_saved_rect.top,
                    SWP_FRAMECHANGED | SWP_NOACTIVATE);
            }
        }
        m_fullscreen = Fullscreen;
        m_fs_desc.Windowed = !Fullscreen;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetFullscreenState(BOOL *pFullscreen, IDXGIOutput **ppTarget) override {
        if (pFullscreen) *pFullscreen = m_fullscreen;
        if (ppTarget) {
            *ppTarget = nullptr;
            if (m_fullscreen) GetContainingOutput(ppTarget);
        }
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetDesc(DXGI_SWAP_CHAIN_DESC *pDesc) override {
        if (!pDesc) return E_INVALIDARG;
        DXGI_SWAP_CHAIN_DESC1 d1 = m_desc1;
        m_vk->GetDesc(&d1);
        memset(pDesc, 0, sizeof(*pDesc));
        pDesc->BufferDesc.Width = d1.Width;
        pDesc->BufferDesc.Height = d1.Height;
        pDesc->BufferDesc.RefreshRate = m_fs_desc.RefreshRate;
        pDesc->BufferDesc.Format = d1.Format;
        pDesc->BufferDesc.ScanlineOrdering = m_fs_desc.ScanlineOrdering;
        pDesc->BufferDesc.Scaling = m_fs_desc.Scaling;
        pDesc->SampleDesc = d1.SampleDesc;
        pDesc->BufferUsage = d1.BufferUsage;
        pDesc->BufferCount = d1.BufferCount;
        pDesc->OutputWindow = m_hwnd;
        pDesc->Windowed = !m_fullscreen;
        pDesc->SwapEffect = d1.SwapEffect;
        pDesc->Flags = d1.Flags;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE ResizeBuffers(
        UINT BufferCount, UINT Width, UINT Height, DXGI_FORMAT NewFormat, UINT SwapChainFlags) override {
        return ResizeBuffers1(BufferCount, Width, Height, NewFormat, SwapChainFlags, nullptr, nullptr);
    }
    HRESULT STDMETHODCALLTYPE ResizeTarget(const DXGI_MODE_DESC *pTarget) override {
        if (!pTarget) return E_INVALIDARG;
        if (m_hwnd && !m_fullscreen && pTarget->Width > 0 && pTarget->Height > 0) {
            RECT rc = { 0, 0, (LONG)pTarget->Width, (LONG)pTarget->Height };
            DWORD style = (DWORD)GetWindowLongPtrW(m_hwnd, GWL_STYLE);
            DWORD exstyle = (DWORD)GetWindowLongPtrW(m_hwnd, GWL_EXSTYLE);
            AdjustWindowRectEx(&rc, style, FALSE, exstyle);
            SetWindowPos(m_hwnd, nullptr, 0, 0, rc.right - rc.left, rc.bottom - rc.top,
                         SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
        }
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetContainingOutput(IDXGIOutput **ppOutput) override {
        if (!ppOutput) return E_INVALIDARG;
        *ppOutput = nullptr;
        if (!m_factory) return DXGI_ERROR_NOT_FOUND;
        IDXGIAdapter *ad = nullptr;
        if (FAILED(m_factory->EnumAdapters(0, &ad)) || !ad) return DXGI_ERROR_NOT_FOUND;
        HMONITOR target = m_hwnd ? MonitorFromWindow(m_hwnd, MONITOR_DEFAULTTOPRIMARY) : nullptr;
        IDXGIOutput *first = nullptr;
        for (UINT i = 0; ; ++i) {
            IDXGIOutput *out = nullptr;
            if (FAILED(ad->EnumOutputs(i, &out)) || !out) break;
            if (!first) { first = out; first->AddRef(); }
            DXGI_OUTPUT_DESC od = {};
            if (SUCCEEDED(out->GetDesc(&od)) && target && od.Monitor == target) {
                *ppOutput = out;
                if (first) first->Release();
                ad->Release();
                return S_OK;
            }
            out->Release();
        }
        ad->Release();
        if (first) { *ppOutput = first; return S_OK; }
        return DXGI_ERROR_NOT_FOUND;
    }
    HRESULT STDMETHODCALLTYPE GetFrameStatistics(DXGI_FRAME_STATISTICS *pStats) override {
        if (!pStats) return E_INVALIDARG;
        memset(pStats, 0, sizeof(*pStats));
        if (m_vk1) {
            DXGI_VK_FRAME_STATISTICS fs = {};
            m_vk1->GetFrameStatistics(&fs);
            pStats->PresentCount = (UINT)fs.PresentCount;
            pStats->PresentRefreshCount = (UINT)fs.PresentCount;
            pStats->SyncRefreshCount = (UINT)fs.PresentCount;
            pStats->SyncQPCTime.QuadPart = (LONGLONG)fs.PresentQPCTime;
        }
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetLastPresentCount(UINT *pLastPresentCount) override {
        if (!pLastPresentCount) return E_INVALIDARG;
        UINT64 cnt = 0;
        if (m_vk1) m_vk1->GetLastPresentCount(&cnt);
        *pLastPresentCount = (UINT)cnt;
        return S_OK;
    }

    /* IDXGISwapChain1 */
    HRESULT STDMETHODCALLTYPE GetDesc1(DXGI_SWAP_CHAIN_DESC1 *pDesc) override {
        if (!pDesc) return E_INVALIDARG;
        HRESULT hr = m_vk->GetDesc(pDesc);
        if (FAILED(hr)) *pDesc = m_desc1;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetFullscreenDesc(DXGI_SWAP_CHAIN_FULLSCREEN_DESC *pDesc) override {
        if (!pDesc) return E_INVALIDARG;
        *pDesc = m_fs_desc;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetHwnd(HWND *pHwnd) override {
        if (!pHwnd) return E_INVALIDARG;
        *pHwnd = m_hwnd;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetCoreWindow(REFIID, void **) override { return DXGI_ERROR_INVALID_CALL; }
    HRESULT STDMETHODCALLTYPE Present1(
        UINT SyncInterval, UINT PresentFlags, const DXGI_PRESENT_PARAMETERS *pParams) override {
        return m_vk->Present(SyncInterval, PresentFlags, pParams);
    }
    BOOL STDMETHODCALLTYPE IsTemporaryMonoSupported() override { return FALSE; }
    HRESULT STDMETHODCALLTYPE GetRestrictToOutput(IDXGIOutput **ppOut) override {
        if (ppOut) *ppOut = nullptr;
        return DXGI_ERROR_NOT_FOUND;
    }
    HRESULT STDMETHODCALLTYPE SetBackgroundColor(const DXGI_RGBA *pColor) override {
        if (!pColor) return E_INVALIDARG;
        m_bg_color = *pColor;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetBackgroundColor(DXGI_RGBA *pColor) override {
        if (!pColor) return E_INVALIDARG;
        *pColor = m_bg_color;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE SetRotation(DXGI_MODE_ROTATION r) override { m_rotation = r; return S_OK; }
    HRESULT STDMETHODCALLTYPE GetRotation(DXGI_MODE_ROTATION *r) override {
        if (!r) return E_INVALIDARG;
        *r = m_rotation;
        return S_OK;
    }

    /* IDXGISwapChain2 */
    HRESULT STDMETHODCALLTYPE SetSourceSize(UINT w, UINT h) override {
        m_src_w = w; m_src_h = h;
        RECT rc = { 0, 0, (LONG)w, (LONG)h };
        return m_vk->SetPresentRegion(&rc);
    }
    HRESULT STDMETHODCALLTYPE GetSourceSize(UINT *w, UINT *h) override {
        if (w) *w = m_src_w;
        if (h) *h = m_src_h;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE SetMaximumFrameLatency(UINT MaxLatency) override {
        return m_vk->SetFrameLatency(MaxLatency);
    }
    HRESULT STDMETHODCALLTYPE GetMaximumFrameLatency(UINT *pMaxLatency) override {
        if (!pMaxLatency) return E_INVALIDARG;
        *pMaxLatency = m_vk->GetFrameLatency();
        return S_OK;
    }
    HANDLE STDMETHODCALLTYPE GetFrameLatencyWaitableObject() override {
        return m_vk->GetFrameLatencyEvent();
    }
    HRESULT STDMETHODCALLTYPE SetMatrixTransform(const DXGI_MATRIX_3X2_F *pM) override {
        if (!pM) return E_INVALIDARG;
        m_matrix = *pM;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetMatrixTransform(DXGI_MATRIX_3X2_F *pM) override {
        if (!pM) return E_INVALIDARG;
        *pM = m_matrix;
        return S_OK;
    }

    /* IDXGISwapChain3 */
    UINT STDMETHODCALLTYPE GetCurrentBackBufferIndex() override { return m_vk->GetImageIndex(); }
    HRESULT STDMETHODCALLTYPE CheckColorSpaceSupport(DXGI_COLOR_SPACE_TYPE cs, UINT *pSupport) override {
        if (!pSupport) return E_INVALIDARG;
        *pSupport = m_vk->CheckColorSpaceSupport(cs);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE SetColorSpace1(DXGI_COLOR_SPACE_TYPE cs) override {
        return m_vk->SetColorSpace(cs);
    }
    HRESULT STDMETHODCALLTYPE ResizeBuffers1(
        UINT BufferCount, UINT Width, UINT Height, DXGI_FORMAT Format,
        UINT SwapChainFlags, const UINT *pNodeMask, IUnknown *const *ppPresentQueue) override {
        DXGI_SWAP_CHAIN_DESC1 d = m_desc1;
        m_vk->GetDesc(&d);
        if (BufferCount != 0) d.BufferCount = BufferCount;
        if (Format != DXGI_FORMAT_UNKNOWN) d.Format = Format;
        d.Width = Width;
        d.Height = Height;
        fill_size_if_zero(d.Width, d.Height);
        d.Flags = SwapChainFlags;
        HRESULT hr = m_vk->ChangeProperties(&d, pNodeMask, ppPresentQueue);
        if (SUCCEEDED(hr)) {
            m_desc1 = d;
            m_src_w = d.Width;
            m_src_h = d.Height;
        }
        return hr;
    }

    /* IDXGISwapChain4 */
    HRESULT STDMETHODCALLTYPE SetHDRMetaData(DXGI_HDR_METADATA_TYPE Type, UINT Size, void *pMetaData) override {
        DXGI_VK_HDR_METADATA m = {};
        m.Type = Type;
        if (Type == DXGI_HDR_METADATA_TYPE_HDR10 && pMetaData && Size >= sizeof(DXGI_HDR_METADATA_HDR10))
            memcpy(&m.HDR10, pMetaData, sizeof(DXGI_HDR_METADATA_HDR10));
        return m_vk->SetHDRMetaData(&m);
    }
};

/* =========================================================================
 * AuroraDxgiFactory: wraps real Microsoft IDXGIFactory7
 * ========================================================================= */
class AuroraDxgiFactory final : public IDXGIFactory7 {
    LONG m_ref = 1;
    IDXGIFactory  *m_f0 = nullptr;
    IDXGIFactory1 *m_f1 = nullptr;
    IDXGIFactory2 *m_f2 = nullptr;
    IDXGIFactory3 *m_f3 = nullptr;
    IDXGIFactory4 *m_f4 = nullptr;
    IDXGIFactory5 *m_f5 = nullptr;
    IDXGIFactory6 *m_f6 = nullptr;
    IDXGIFactory7 *m_f7 = nullptr;

    HRESULT try_vk_swapchain(
        IUnknown *pDevice, HWND hWnd, const DXGI_SWAP_CHAIN_DESC1 *pDesc,
        const DXGI_SWAP_CHAIN_FULLSCREEN_DESC *pFsDesc, IDXGISwapChain1 **ppOut, bool *handled) {
        *handled = false;
        if (!pDevice || !pDesc || !ppOut) return E_INVALIDARG;
        IDXGIVkSwapChainFactory *vkf = nullptr;
        if (FAILED(pDevice->QueryInterface(IID_IDXGIVkSwapChainFactory, (void **)&vkf)) || !vkf)
            return S_OK;

        *handled = true;
        DXGI_SWAP_CHAIN_DESC1 d = *pDesc;
        if (d.Width == 0 || d.Height == 0) {
            RECT rc = {};
            if (hWnd && GetClientRect(hWnd, &rc)) {
                if (d.Width == 0)  d.Width  = (UINT)(rc.right > rc.left ? (rc.right - rc.left) : 1);
                if (d.Height == 0) d.Height = (UINT)(rc.bottom > rc.top ? (rc.bottom - rc.top) : 1);
            }
            if (d.Width == 0)  d.Width  = 1;
            if (d.Height == 0) d.Height = 1;
        }
        auto *sf = new AuroraVkSurfaceFactory(hWnd);
        IDXGIVkSwapChain *vksc = nullptr;
        HRESULT hr = vkf->CreateSwapChain(sf, &d, &vksc);
        sf->Release();
        vkf->Release();
        if (FAILED(hr) || !vksc) {
            *ppOut = nullptr;
            return FAILED(hr) ? hr : E_FAIL;
        }
        auto *sc = new AuroraDxgiSwapChain(static_cast<IDXGIFactory *>(this), vksc, hWnd, &d, pFsDesc);
        vksc->Release();
        if (pFsDesc && !pFsDesc->Windowed)
            sc->SetFullscreenState(TRUE, nullptr);
        *ppOut = static_cast<IDXGISwapChain1 *>(sc);
        return S_OK;
    }

public:
    explicit AuroraDxgiFactory(IUnknown *inner) {
        inner->QueryInterface(IID_IDXGIFactory,  (void **)&m_f0);
        inner->QueryInterface(IID_IDXGIFactory1, (void **)&m_f1);
        inner->QueryInterface(IID_IDXGIFactory2, (void **)&m_f2);
        inner->QueryInterface(IID_IDXGIFactory3, (void **)&m_f3);
        inner->QueryInterface(IID_IDXGIFactory4, (void **)&m_f4);
        inner->QueryInterface(IID_IDXGIFactory5, (void **)&m_f5);
        inner->QueryInterface(IID_IDXGIFactory6, (void **)&m_f6);
        inner->QueryInterface(IID_IDXGIFactory7, (void **)&m_f7);
    }

    ~AuroraDxgiFactory() {
        if (m_f7) m_f7->Release();
        if (m_f6) m_f6->Release();
        if (m_f5) m_f5->Release();
        if (m_f4) m_f4->Release();
        if (m_f3) m_f3->Release();
        if (m_f2) m_f2->Release();
        if (m_f1) m_f1->Release();
        if (m_f0) m_f0->Release();
    }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppv) override {
        if (!ppv) return E_POINTER;
        if (IsEqualGUID(riid, IID_IUnknown) || IsEqualGUID(riid, IID_IDXGIObject) ||
            IsEqualGUID(riid, IID_IDXGIFactory) ||
            (m_f1 && IsEqualGUID(riid, IID_IDXGIFactory1)) ||
            (m_f2 && IsEqualGUID(riid, IID_IDXGIFactory2)) ||
            (m_f3 && IsEqualGUID(riid, IID_IDXGIFactory3)) ||
            (m_f4 && IsEqualGUID(riid, IID_IDXGIFactory4)) ||
            (m_f5 && IsEqualGUID(riid, IID_IDXGIFactory5)) ||
            (m_f6 && IsEqualGUID(riid, IID_IDXGIFactory6)) ||
            (m_f7 && IsEqualGUID(riid, IID_IDXGIFactory7))) {
            *ppv = static_cast<IDXGIFactory7 *>(this);
            AddRef();
            return S_OK;
        }
        return m_f0 ? m_f0->QueryInterface(riid, ppv) : E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return (ULONG)InterlockedIncrement(&m_ref); }
    ULONG STDMETHODCALLTYPE Release() override {
        ULONG r = (ULONG)InterlockedDecrement(&m_ref);
        if (r == 0) delete this;
        return r;
    }

    /* IDXGIObject */
    HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID n, UINT s, const void *d) override { return m_f0->SetPrivateData(n, s, d); }
    HRESULT STDMETHODCALLTYPE SetPrivateDataInterface(REFGUID n, const IUnknown *u) override { return m_f0->SetPrivateDataInterface(n, u); }
    HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID n, UINT *s, void *d) override { return m_f0->GetPrivateData(n, s, d); }
    HRESULT STDMETHODCALLTYPE GetParent(REFIID r, void **p) override { return m_f0->GetParent(r, p); }

    /* IDXGIFactory */
    HRESULT STDMETHODCALLTYPE EnumAdapters(UINT a, IDXGIAdapter **pp) override { return m_f0->EnumAdapters(a, pp); }
    HRESULT STDMETHODCALLTYPE MakeWindowAssociation(HWND w, UINT f) override { return m_f0->MakeWindowAssociation(w, f); }
    HRESULT STDMETHODCALLTYPE GetWindowAssociation(HWND *w) override { return m_f0->GetWindowAssociation(w); }
    HRESULT STDMETHODCALLTYPE CreateSwapChain(IUnknown *dev, DXGI_SWAP_CHAIN_DESC *desc, IDXGISwapChain **pp) override {
        if (dev && desc && pp) {
            DXGI_SWAP_CHAIN_DESC1 d1 = {};
            d1.Width = desc->BufferDesc.Width;
            d1.Height = desc->BufferDesc.Height;
            d1.Format = desc->BufferDesc.Format;
            d1.SampleDesc = desc->SampleDesc;
            d1.BufferUsage = desc->BufferUsage;
            d1.BufferCount = desc->BufferCount;
            d1.Scaling = DXGI_SCALING_STRETCH;
            d1.SwapEffect = desc->SwapEffect;
            d1.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
            d1.Flags = desc->Flags;
            DXGI_SWAP_CHAIN_FULLSCREEN_DESC fs = {};
            fs.RefreshRate = desc->BufferDesc.RefreshRate;
            fs.ScanlineOrdering = desc->BufferDesc.ScanlineOrdering;
            fs.Scaling = desc->BufferDesc.Scaling;
            fs.Windowed = desc->Windowed;
            IDXGISwapChain1 *sc1 = nullptr;
            bool handled = false;
            HRESULT hr = try_vk_swapchain(dev, desc->OutputWindow, &d1, &fs, &sc1, &handled);
            if (handled) {
                *pp = sc1;
                return hr;
            }
        }
        return m_f0->CreateSwapChain(dev, desc, pp);
    }
    HRESULT STDMETHODCALLTYPE CreateSoftwareAdapter(HMODULE m, IDXGIAdapter **pp) override { return m_f0->CreateSoftwareAdapter(m, pp); }

    /* IDXGIFactory1 */
    HRESULT STDMETHODCALLTYPE EnumAdapters1(UINT a, IDXGIAdapter1 **pp) override { return m_f1->EnumAdapters1(a, pp); }
    BOOL STDMETHODCALLTYPE IsCurrent() override { return m_f1->IsCurrent(); }

    /* IDXGIFactory2 */
    BOOL STDMETHODCALLTYPE IsWindowedStereoEnabled() override { return m_f2->IsWindowedStereoEnabled(); }
    HRESULT STDMETHODCALLTYPE CreateSwapChainForHwnd(
        IUnknown *dev, HWND hwnd, const DXGI_SWAP_CHAIN_DESC1 *desc,
        const DXGI_SWAP_CHAIN_FULLSCREEN_DESC *fs, IDXGIOutput *out, IDXGISwapChain1 **pp) override {
        bool handled = false;
        HRESULT hr = try_vk_swapchain(dev, hwnd, desc, fs, pp, &handled);
        if (handled) return hr;
        return m_f2->CreateSwapChainForHwnd(dev, hwnd, desc, fs, out, pp);
    }
    HRESULT STDMETHODCALLTYPE CreateSwapChainForCoreWindow(
        IUnknown *dev, IUnknown *win, const DXGI_SWAP_CHAIN_DESC1 *desc,
        IDXGIOutput *out, IDXGISwapChain1 **pp) override {
        return m_f2->CreateSwapChainForCoreWindow(dev, win, desc, out, pp);
    }
    HRESULT STDMETHODCALLTYPE GetSharedResourceAdapterLuid(HANDLE r, LUID *l) override { return m_f2->GetSharedResourceAdapterLuid(r, l); }
    HRESULT STDMETHODCALLTYPE RegisterStereoStatusWindow(HWND w, UINT m, DWORD *c) override { return m_f2->RegisterStereoStatusWindow(w, m, c); }
    HRESULT STDMETHODCALLTYPE RegisterStereoStatusEvent(HANDLE e, DWORD *c) override { return m_f2->RegisterStereoStatusEvent(e, c); }
    void STDMETHODCALLTYPE UnregisterStereoStatus(DWORD c) override { m_f2->UnregisterStereoStatus(c); }
    HRESULT STDMETHODCALLTYPE RegisterOcclusionStatusWindow(HWND w, UINT m, DWORD *c) override { return m_f2->RegisterOcclusionStatusWindow(w, m, c); }
    HRESULT STDMETHODCALLTYPE RegisterOcclusionStatusEvent(HANDLE e, DWORD *c) override { return m_f2->RegisterOcclusionStatusEvent(e, c); }
    void STDMETHODCALLTYPE UnregisterOcclusionStatus(DWORD c) override { m_f2->UnregisterOcclusionStatus(c); }
    HRESULT STDMETHODCALLTYPE CreateSwapChainForComposition(
        IUnknown *dev, const DXGI_SWAP_CHAIN_DESC1 *desc, IDXGIOutput *out, IDXGISwapChain1 **pp) override {
        return m_f2->CreateSwapChainForComposition(dev, desc, out, pp);
    }

    /* IDXGIFactory3 */
    UINT STDMETHODCALLTYPE GetCreationFlags() override { return m_f3->GetCreationFlags(); }

    /* IDXGIFactory4 */
    HRESULT STDMETHODCALLTYPE EnumAdapterByLuid(LUID l, REFIID r, void **pp) override { return m_f4->EnumAdapterByLuid(l, r, pp); }
    HRESULT STDMETHODCALLTYPE EnumWarpAdapter(REFIID r, void **pp) override { return m_f4->EnumWarpAdapter(r, pp); }

    /* IDXGIFactory5 */
    HRESULT STDMETHODCALLTYPE CheckFeatureSupport(DXGI_FEATURE f, void *d, UINT s) override { return m_f5->CheckFeatureSupport(f, d, s); }

    /* IDXGIFactory6 */
    HRESULT STDMETHODCALLTYPE EnumAdapterByGpuPreference(UINT a, DXGI_GPU_PREFERENCE p, REFIID r, void **pp) override {
        return m_f6->EnumAdapterByGpuPreference(a, p, r, pp);
    }

    /* IDXGIFactory7 */
    HRESULT STDMETHODCALLTYPE RegisterAdaptersChangedEvent(HANDLE e, DWORD *c) override { return m_f7->RegisterAdaptersChangedEvent(e, c); }
    HRESULT STDMETHODCALLTYPE UnregisterAdaptersChangedEvent(DWORD c) override { return m_f7->UnregisterAdaptersChangedEvent(c); }
};

static HRESULT wrap_factory(HRESULT hr, IUnknown *inner, REFIID riid, void **ppFactory) {
    if (FAILED(hr) || !inner) {
        if (ppFactory) *ppFactory = nullptr;
        return hr;
    }
    auto *wrapped = new AuroraDxgiFactory(inner);
    inner->Release();
    HRESULT qhr = wrapped->QueryInterface(riid, ppFactory);
    wrapped->Release();
    return qhr;
}

extern "C" {

BOOL WINAPI DllMain(HINSTANCE hinst, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        g_self = hinst;
        DisableThreadLibraryCalls(hinst);
        /* Default to FL 12_1 and one_time_submit for vkd3d-proton on Honeykrisp
         * unless the caller explicitly configured them, so FL 12_0/12_1 apps
         * launch out of the box and multi-frame huge Ioto arenas reclaim cleanly. */
        if (GetEnvironmentVariableA("VKD3D_FEATURE_LEVEL", nullptr, 0) == 0 &&
            GetLastError() == ERROR_ENVVAR_NOT_FOUND) {
            SetEnvironmentVariableA("VKD3D_FEATURE_LEVEL", "12_1");
        }
        if (GetEnvironmentVariableA("VKD3D_CONFIG", nullptr, 0) == 0 &&
            GetLastError() == ERROR_ENVVAR_NOT_FOUND) {
            SetEnvironmentVariableA("VKD3D_CONFIG", "one_time_submit");
        }
    }
    return TRUE;
}

HRESULT WINAPI CreateDXGIFactory(REFIID riid, void **ppFactory) {
    if (!ensure_real_dxgi() || !g_pfnCreateDXGIFactory) return E_FAIL;
    IUnknown *inner = nullptr;
    HRESULT hr = g_pfnCreateDXGIFactory(riid, (void **)&inner);
    return wrap_factory(hr, inner, riid, ppFactory);
}

HRESULT WINAPI CreateDXGIFactory1(REFIID riid, void **ppFactory) {
    if (!ensure_real_dxgi() || !g_pfnCreateDXGIFactory1) return E_FAIL;
    IUnknown *inner = nullptr;
    HRESULT hr = g_pfnCreateDXGIFactory1(riid, (void **)&inner);
    return wrap_factory(hr, inner, riid, ppFactory);
}

HRESULT WINAPI CreateDXGIFactory2(UINT Flags, REFIID riid, void **ppFactory) {
    if (!ensure_real_dxgi() || !g_pfnCreateDXGIFactory2) return E_FAIL;
    IUnknown *inner = nullptr;
    HRESULT hr = g_pfnCreateDXGIFactory2(Flags, riid, (void **)&inner);
    return wrap_factory(hr, inner, riid, ppFactory);
}

} /* extern "C" */
