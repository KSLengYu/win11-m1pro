/* SPDX-License-Identifier: MIT
 *
 * window.c -- the two window modes of aurora-gears-test.exe. Both are for the
 * user's own click only; no sheet, script or program of ours starts them.
 *
 *   mode 2: a window with a DXGI swap chain (flip model), for the step after
 *           dwm composes on our driver.
 *   mode 3: each frame drawn off-screen as mode 1 draws, read back through
 *           the staging copy, turned into a top-down DIB and put into the
 *           window with StretchDIBits: no swap chain, no shared resource, no
 *           present binding (route C1: our GPU render-only beside Microsoft's
 *           display driver).
 *
 * Before anything is loaded or shown, both refuse the guest agent's
 * conditions (gears_window_refusal_first, then gears_window_refusal: session
 * 0, a console without a window, redirected handles, a window station other
 * than a visible WinSta0, a desktop other than Default). user32.dll is loaded
 * by full System32 path only after the first stage passed. Nothing here
 * starts a process, touches another session, desktop or process, sends
 * input or keeps the machine awake. The window ends with TerminateProcess:
 * Esc or the close box is 0, anything else the shared codes (row 55).
 */
#include "gears_win.h"

#include <stdatomic.h>
#include <string.h>
#include <wchar.h>

/* user32.dll and one gdi32.dll function, by GetProcAddress (the import
 * table stays kernel32 and the CRT, as the off-screen test's). */
static struct {
    HWINSTA(WINAPI *GetProcessWindowStation)(void);
    HDESK(WINAPI *GetThreadDesktop)(DWORD);
    BOOL(WINAPI *GetUserObjectInformationW)(HANDLE, int, PVOID, DWORD, LPDWORD);
    ATOM(WINAPI *RegisterClassExW)(const WNDCLASSEXW *);
    HWND(WINAPI *CreateWindowExW)(DWORD, LPCWSTR, LPCWSTR, DWORD, int, int, int, int, HWND, HMENU, HINSTANCE, LPVOID);
    LRESULT(WINAPI *DefWindowProcW)(HWND, UINT, WPARAM, LPARAM);
    BOOL(WINAPI *PeekMessageW)(LPMSG, HWND, UINT, UINT, UINT);
    BOOL(WINAPI *TranslateMessage)(const MSG *);
    LRESULT(WINAPI *DispatchMessageW)(const MSG *);
    void(WINAPI *PostQuitMessage)(int);
    BOOL(WINAPI *ShowWindow)(HWND, int);
    BOOL(WINAPI *AdjustWindowRect)(LPRECT, DWORD, BOOL);
    HCURSOR(WINAPI *LoadCursorW)(HINSTANCE, LPCWSTR);
    BOOL(WINAPI *SetWindowTextW)(HWND, LPCWSTR);
    DWORD(WINAPI *MsgWaitForMultipleObjects)(DWORD, const HANDLE *, BOOL, DWORD, DWORD);
    HDC(WINAPI *GetDC)(HWND);
    int(WINAPI *ReleaseDC)(HWND, HDC);
    BOOL(WINAPI *IsIconic)(HWND);
    int(WINAPI *StretchDIBits)(HDC, int, int, int, int, int, int, int, int, const void *, const BITMAPINFO *, UINT,
                               DWORD);
} u;

static atomic_uint g_frames;   /* frames shown */
static struct gears_scene g_scene;
static LARGE_INTEGER g_freq, g_t0;

static uint64_t
now_us(void)
{
    LARGE_INTEGER t;

    QueryPerformanceCounter(&t);
    return g_freq.QuadPart > 0 ? (uint64_t)((t.QuadPart - g_t0.QuadPart) * 1000000 / g_freq.QuadPart) : 0;
}

static int
is_console(DWORD which)
{
    HANDLE h = GetStdHandle(which);

    return h != NULL && h != INVALID_HANDLE_VALUE && GetFileType(h) == FILE_TYPE_CHAR;
}

/* The name of a window station or desktop, ASCII, into out[64]. */
static int
object_name(HANDLE h, char out[64])
{
    WCHAR w[64];
    DWORD need = 0;
    size_t i;

    if (h == NULL || !u.GetUserObjectInformationW(h, UOI_NAME, w, sizeof w, &need) || wmemchr(w, L'\0', 64) == NULL)
        return 0;
    for (i = 0; w[i] != L'\0' && i < 63; i++)
        out[i] = w[i] < 0x80 ? (char)w[i] : '?';
    out[i] = '\0';
    return 1;
}

static void
refuse(const char *why)
{
    gears_win_fail(OTEST_SETUP_ERROR, GEARS_PHASE_WINDOW_CHECK, "window-refused", NULL, 0, S_OK, why);
}

/* Row 18: the agent's conditions refused before user32.dll is loaded, the
 * window station and desktop before anything is made or shown. */
static void
window_checks(int mode)
{
    struct gears_window_facts f;
    HMODULE user32, gdi32;
    DWORD session = 0;
    const char *why;
    USEROBJECTFLAGS flags;
    DWORD need = 0;

    gears_win_phase(GEARS_PHASE_WINDOW_CHECK);
    memset(&f, 0, sizeof f);
    f.extra_args = gears_win_argc - 1 - (mode == GEARS_FLAG_MODE ? 1 : 0);
    f.session_known = ProcessIdToSessionId(GetCurrentProcessId(), &session) != 0;
    f.session = (uint32_t)session;
    f.console_window = GetConsoleWindow() != NULL;
    f.stdin_console = is_console(STD_INPUT_HANDLE);
    f.stdout_console = is_console(STD_OUTPUT_HANDLE);
    f.stderr_console = is_console(STD_ERROR_HANDLE);
    why = gears_window_refusal_first(&f);
    if (why != NULL)
        refuse(why);

    user32 = gears_win_load(L"user32.dll");
    gdi32 = gears_win_load(L"gdi32.dll");
#define GET(m, name) (u.name = (__typeof__(u.name))(void *)gears_win_export((m), #name))
    GET(user32, GetProcessWindowStation);
    GET(user32, GetThreadDesktop);
    GET(user32, GetUserObjectInformationW);
    GET(user32, RegisterClassExW);
    GET(user32, CreateWindowExW);
    GET(user32, DefWindowProcW);
    GET(user32, PeekMessageW);
    GET(user32, TranslateMessage);
    GET(user32, DispatchMessageW);
    GET(user32, PostQuitMessage);
    GET(user32, ShowWindow);
    GET(user32, AdjustWindowRect);
    GET(user32, LoadCursorW);
    GET(user32, SetWindowTextW);
    GET(user32, MsgWaitForMultipleObjects);
    GET(user32, GetDC);
    GET(user32, ReleaseDC);
    GET(user32, IsIconic);
    GET(gdi32, StretchDIBits);
#undef GET
    {
        HWINSTA station = u.GetProcessWindowStation();
        f.station_known = object_name(station, f.station);
        memset(&flags, 0, sizeof flags);
        f.station_visible = station != NULL && u.GetUserObjectInformationW(station, UOI_FLAGS, &flags, sizeof flags, &need) &&
                            (flags.dwFlags & WSF_VISIBLE) != 0;
        f.desktop_known = object_name(u.GetThreadDesktop(GetCurrentThreadId()), f.desktop);
    }
    why = gears_window_refusal(&f);
    if (why != NULL)
        refuse(why);
}

static LRESULT CALLBACK
window_proc(HWND w, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_CLOSE:
    case WM_DESTROY:
        u.PostQuitMessage(0);
        return 0;
    case WM_KEYDOWN:
        if (wp == VK_ESCAPE) {
            u.PostQuitMessage(0);
            return 0;
        }
        break;
    }
    return u.DefWindowProcW(w, msg, wp, lp);
}

/* The window's messages; Esc or the close box ends the process at once. */
static void
pump(void)
{
    MSG m;

    while (u.PeekMessageW(&m, NULL, 0, 0, PM_REMOVE)) {
        if (m.message == WM_QUIT)
            gears_win_end(GEARS_END_QUIT, GEARS_PHASE_WINDOW, NULL, S_OK);
        u.TranslateMessage(&m);
        u.DispatchMessageW(&m);
    }
}

/* Waits for the next frame's time, the window's messages answered meanwhile
 * (row 54); returns the time of the frame to draw. */
static uint64_t
pace(uint64_t *next_due)
{
    for (;;) {
        uint64_t now, wait;
        pump();
        now = now_us();
        wait = gears_pace(now, next_due, GEARS_FRAME_PERIOD_US);
        if (wait == 0)
            return now;
        u.MsgWaitForMultipleObjects(0, NULL, FALSE, (DWORD)((wait + 999u) / 1000u), QS_ALLINPUT);
    }
}

/* "aurora-gears-test (mode N): F fps" in the title, once a second. */
static void
title(HWND w, int mode, uint32_t fps)
{
    WCHAR t[64] = L"aurora-gears-test (mode ";
    size_t n = wcslen(t);
    WCHAR d[12];
    int k = 0;

    t[n++] = (WCHAR)(L'0' + mode);
    memcpy(t + n, L"): ", 3 * sizeof(WCHAR));
    n += 3;
    do {
        d[k++] = (WCHAR)(L'0' + fps % 10u);
        fps /= 10u;
    } while (fps != 0 && k < 10);
    while (k > 0)
        t[n++] = d[--k];
    memcpy(t + n, L" fps", 5 * sizeof(WCHAR));
    u.SetWindowTextW(w, t);
}

/* The stall watchdog (row 20): no frame for 10 s (60 s before the first) ends
 * the process with 40 and a line on the console. */
static DWORD WINAPI
stall_main(void *arg)
{
    unsigned last = 0;
    ULONGLONG since = GetTickCount64();

    (void)arg;
    for (;;) {
        unsigned now = atomic_load(&g_frames);
        ULONGLONG limit = now == 0 ? OTEST_TIMEOUT_DEFAULT_MS : GEARS_WINDOW_STALL_MS;
        Sleep(500);
        if (now != last) {
            last = now;
            since = GetTickCount64();
        } else if (GetTickCount64() - since >= limit) {
            gears_win_stalled(now == 0 ? "no first frame within 60 s" : "no frame for 10 s");
            return 0; /* another writer is ending the process */
        }
    }
}

/* Mode 2: a flip-model swap chain on the window. */
__attribute__((noreturn)) static void
run_swapchain(struct gears_chain *c, HWND w, UINT width, UINT height)
{
    IDXGIFactory2 *factory = NULL;
    IDXGISwapChain1 *chain = NULL;
    ID3D11Texture2D *back = NULL, *depth = NULL;
    ID3D11RenderTargetView *rtv = NULL;
    ID3D11DepthStencilView *dsv = NULL;
    DXGI_SWAP_CHAIN_DESC1 sd;
    D3D11_TEXTURE2D_DESC td;
    uint64_t next_due = 0, second = 0;
    unsigned shown = 0;
    HRESULT hr;

    /* GEARS-DEVICE-SECTION-BEGIN: every failing device call goes to gears_win_end(), which classifies it. */
    hr = IDXGIAdapter1_GetParent(c->adapter, &IID_IDXGIFactory2, (void **)&factory);
    if (FAILED(hr)) gears_win_end(GEARS_END_DEVICE_CALL, GEARS_PHASE_WINDOW, "GetParent(IDXGIFactory2)", hr);
    memset(&sd, 0, sizeof sd);
    sd.Width = width;
    sd.Height = height;
    sd.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    sd.SampleDesc.Count = 1;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.BufferCount = 2;
    sd.Scaling = DXGI_SCALING_STRETCH;
    sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    hr = IDXGIFactory2_CreateSwapChainForHwnd(factory, (IUnknown *)c->dev, w, &sd, NULL, NULL, &chain);
    if (FAILED(hr)) gears_win_end(GEARS_END_DEVICE_CALL, GEARS_PHASE_WINDOW, "CreateSwapChainForHwnd", hr);
    hr = IDXGISwapChain1_GetBuffer(chain, 0, &IID_ID3D11Texture2D, (void **)&back);
    if (FAILED(hr)) gears_win_end(GEARS_END_DEVICE_CALL, GEARS_PHASE_WINDOW, "GetBuffer", hr);
    hr = ID3D11Device_CreateRenderTargetView(c->dev, (ID3D11Resource *)back, NULL, &rtv);
    if (FAILED(hr)) gears_win_end(GEARS_END_DEVICE_CALL, GEARS_PHASE_WINDOW, "CreateRenderTargetView", hr);
    memset(&td, 0, sizeof td);
    td.Width = width;
    td.Height = height;
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = DXGI_FORMAT_D32_FLOAT;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_DEPTH_STENCIL;
    hr = ID3D11Device_CreateTexture2D(c->dev, &td, NULL, &depth);
    if (FAILED(hr)) gears_win_end(GEARS_END_DEVICE_CALL, GEARS_PHASE_WINDOW, "CreateTexture2D(depth)", hr);
    hr = ID3D11Device_CreateDepthStencilView(c->dev, (ID3D11Resource *)depth, NULL, &dsv);
    if (FAILED(hr)) gears_win_end(GEARS_END_DEVICE_CALL, GEARS_PHASE_WINDOW, "CreateDepthStencilView", hr);
    for (;;) {
        uint64_t t = pace(&next_due);
        gears_win_phase(GEARS_PHASE_DRAW);
        gears_win_draw(c, &g_scene, gears_window_driver(t), rtv, dsv, width, height);
        gears_win_phase(GEARS_PHASE_PRESENT);
        gears_win_submitted();
        hr = IDXGISwapChain1_Present(chain, 1, 0);
        if (FAILED(hr)) gears_win_end(GEARS_END_DEVICE_CALL, GEARS_PHASE_PRESENT, "Present", hr);
        atomic_fetch_add(&g_frames, 1u);
        shown++;
        if (t - second >= 1000000u) {
            title(w, GEARS_MODE_WINDOW, shown);
            shown = 0;
            second = t;
        }
    }
    /* GEARS-DEVICE-SECTION-END */
}

/* Mode 3: each frame read back and put into the window with GDI (rows 53-58). */
__attribute__((noreturn)) static void
run_gdi(struct gears_chain *c, HWND w, UINT width, UINT height)
{
    static uint8_t dib[GEARS_GDI_W * GEARS_GDI_H * 4u];
    struct gears_target target;
    BITMAPINFO bi;
    uint64_t next_due = 0, second = 0;
    unsigned shown = 0;

    _Static_assert(sizeof bi.bmiHeader == 40, "BITMAPINFOHEADER is the core's 40 bytes");
    memset(&bi, 0, sizeof bi);
    if (gears_dib_header(width, height, (uint8_t *)&bi.bmiHeader, sizeof bi.bmiHeader) != 40)
        gears_win_fail(OTEST_SETUP_ERROR, GEARS_PHASE_WINDOW, "dib", NULL, 0, S_OK, "the DIB header");
    gears_win_target(c, &target, width, height); /* private resources only (row 57) */
    for (;;) {
        uint64_t t = pace(&next_due);
        gears_win_frame_dib(c, &target, &g_scene, gears_window_driver(t), dib, sizeof dib);
        gears_win_phase(GEARS_PHASE_BLIT);
        if (!u.IsIconic(w)) { /* no blit to a minimized window (row 58) */
            HDC dc = u.GetDC(w);
            int lines = dc != NULL ? u.StretchDIBits(dc, 0, 0, (int)width, (int)height, 0, 0, (int)width, (int)height,
                                                     dib, &bi, DIB_RGB_COLORS, SRCCOPY)
                                   : 0;
            DWORD e = GetLastError();
            if (dc != NULL)
                u.ReleaseDC(w, dc);
            if (lines == 0)
                gears_win_end(GEARS_END_BLIT, GEARS_PHASE_BLIT, dc != NULL ? "StretchDIBits" : "GetDC",
                              HRESULT_FROM_WIN32(e));
        }
        atomic_fetch_add(&g_frames, 1u);
        shown++;
        if (t - second >= 1000000u) {
            title(w, GEARS_MODE_GDI, shown);
            shown = 0;
            second = t;
        }
    }
}

void
gears_run_window(int mode)
{
    static struct gears_chain c;
    WNDCLASSEXW wc;
    RECT rect;
    HWND w;
    HANDLE stall;
    UINT width = mode == GEARS_MODE_GDI ? GEARS_GDI_W : GEARS_WIN_W;
    UINT height = mode == GEARS_MODE_GDI ? GEARS_GDI_H : GEARS_WIN_H;
    const DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;

    window_checks(mode);
    gears_win_interactive();
    gears_win_say(mode == GEARS_MODE_GDI ? "mode 3: drawn off-screen, read back, shown with GDI. Esc or close to quit."
                                         : "mode 2: a swap chain on the window. Esc or close to quit.");
    QueryPerformanceFrequency(&g_freq);
    QueryPerformanceCounter(&g_t0);
    stall = CreateThread(NULL, 64 * 1024, stall_main, NULL, 0, NULL);
    if (stall == NULL)
        gears_win_fail(OTEST_SETUP_ERROR, GEARS_PHASE_WINDOW, "no-watchdog", "CreateThread", 1,
                       HRESULT_FROM_WIN32(GetLastError()), NULL);
    CloseHandle(stall);

    gears_scene_init(&g_scene, GEARS_MODE_WINDOW, width, height);
    gears_win_chain(&c, &g_scene);

    gears_win_phase(GEARS_PHASE_WINDOW);
    memset(&wc, 0, sizeof wc);
    wc.cbSize = sizeof wc;
    wc.lpfnWndProc = window_proc;
    wc.hInstance = GetModuleHandleW(NULL);
    wc.hCursor = u.LoadCursorW(NULL, (LPCWSTR)IDC_ARROW);
    wc.lpszClassName = L"aurora-gears-test";
    if (u.RegisterClassExW(&wc) == 0)
        gears_win_fail(OTEST_SETUP_ERROR, GEARS_PHASE_WINDOW, "window", "RegisterClassExW", 1,
                       HRESULT_FROM_WIN32(GetLastError()), NULL);
    rect.left = rect.top = 0;
    rect.right = (LONG)width;
    rect.bottom = (LONG)height;
    u.AdjustWindowRect(&rect, style, FALSE);
    w = u.CreateWindowExW(0, wc.lpszClassName, L"aurora-gears-test", style, CW_USEDEFAULT, CW_USEDEFAULT,
                          rect.right - rect.left, rect.bottom - rect.top, NULL, NULL, wc.hInstance, NULL);
    if (w == NULL)
        gears_win_fail(OTEST_SETUP_ERROR, GEARS_PHASE_WINDOW, "window", "CreateWindowExW", 1,
                       HRESULT_FROM_WIN32(GetLastError()), NULL);
    u.ShowWindow(w, SW_SHOWNORMAL);
    if (mode == GEARS_MODE_GDI)
        run_gdi(&c, w, width, height);
    run_swapchain(&c, w, width, height);
}
