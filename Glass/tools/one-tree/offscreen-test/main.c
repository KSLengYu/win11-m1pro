/* SPDX-License-Identifier: MIT
 *
 * aurora-offscreen-test.exe -- the off-screen test program of the J813
 * combined driver package (step 3, RULINGS-20261121.md). A small form of the
 * boot 140/153 probe (integration/j813-native-triton/probe.c), graphics only.
 *
 * One run: choose the adapter whose KMT DX11 user-mode driver is our
 * AuroraD3D11Triton.dll in the DriverStore, create a D3D11 device (FL 11.0)
 * on it through Microsoft's System32 runtime, clear a 64x64 R8G8B8A8 target,
 * draw the probe's pattern into its left half, copy it to a staging texture,
 * flush, poll Map with DO_NOT_WAIT, compare every pixel, write the result
 * file, end the process. Console subsystem; nothing is shown on screen.
 *
 *   aurora-offscreen-test.exe --out <file> [--timeout-ms 1000..600000]
 *
 * Exit codes and the result file's first word: FAILURE-MODES.md (code 20
 * means exactly: our flush was issued, then the device reported removed,
 * hung, reset or driver-internal error). Every
 * decision is made by the portable core (otest_core.c, host-tested); this
 * file gathers the inputs and acts. It never returns from wmain: once the
 * result is in place the process ends with TerminateProcess.
 */
#define WIN32_LEAN_AND_MEAN
#define COBJMACROS
#include <windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <dxgi.h>
#include <signal.h>
#include <stdatomic.h>
#include <string.h>
#include <wchar.h>

#include "agxw_contract.h" /* agxw_agreement.h: the test image name, the version marker */
#include "otest_core.h"

__attribute__((used)) static const char k_marker[] = AGXW_PACKAGE_VERSION_MARKER;

_Static_assert((uint32_t)DXGI_ERROR_DEVICE_REMOVED == OTEST_HR_DEVICE_REMOVED, "HRESULT");
_Static_assert((uint32_t)DXGI_ERROR_DEVICE_HUNG == OTEST_HR_DEVICE_HUNG, "HRESULT");
_Static_assert((uint32_t)DXGI_ERROR_DEVICE_RESET == OTEST_HR_DEVICE_RESET, "HRESULT");
_Static_assert((uint32_t)DXGI_ERROR_WAS_STILL_DRAWING == OTEST_HR_WAS_STILL_DRAWING, "HRESULT");
_Static_assert((uint32_t)DXGI_ERROR_DRIVER_INTERNAL_ERROR == OTEST_HR_DRIVER_INTERNAL_ERROR, "HRESULT");

/* The SDK's D3DKMT structures for the three metadata calls (d3dkmthk.h is
 * not in mingw-w64); the same mirrors as integration/j813-native-triton/
 * native_kmt.h. */
typedef struct { LUID AdapterLuid; UINT hAdapter; } otest_kmt_open;
typedef struct { UINT hAdapter; } otest_kmt_close;
typedef struct { UINT Version; WCHAR UmdFileName[MAX_PATH]; } otest_kmt_umd;
typedef struct { UINT hAdapter; UINT Type; void *pPrivateDriverData; UINT PrivateDriverDataSize; } otest_kmt_query;
#define OTEST_KMTUMDVERSION_DX11 2u
#define OTEST_KMTQAITYPE_UMDRIVERNAME 1u
_Static_assert(sizeof(otest_kmt_open) == 12, "D3DKMT_OPENADAPTERFROMLUID");
_Static_assert(sizeof(otest_kmt_umd) == 4 + 2 * MAX_PATH, "D3DKMT_UMDFILENAMEINFO");
_Static_assert(sizeof(otest_kmt_query) == 24, "D3DKMT_QUERYADAPTERINFO (ARM64)");

typedef LONG(APIENTRY *pfn_kmt_open)(otest_kmt_open *);
typedef LONG(APIENTRY *pfn_kmt_query)(otest_kmt_query *);
typedef LONG(APIENTRY *pfn_kmt_close)(otest_kmt_close *);
typedef HRESULT(WINAPI *pfn_create_factory1)(REFIID, void **);

/* The probe's graphics workload: a full-screen triangle from SV_VertexID,
 * colour from SV_Position (exact integers at pixel centres). */
static const char k_hlsl[] =
    "struct VSOut { float4 pos : SV_POSITION; };\n"
    "VSOut vs_main(uint vid : SV_VertexID) {\n"
    "  VSOut o;\n"
    "  float2 p = float2(float((vid << 1) & 2), float(vid & 2));\n"
    "  o.pos = float4(p * float2(2.0, -2.0) + float2(-1.0, 1.0), 0.0, 1.0);\n"
    "  return o;\n"
    "}\n"
    "float4 ps_main(float4 pos : SV_POSITION) : SV_TARGET {\n"
    "  uint x = (uint)pos.x;\n"
    "  uint y = (uint)pos.y;\n"
    "  return float4(float(x * 4) / 255.0, float(y * 4) / 255.0,\n"
    "                64.0 / 255.0, 1.0);\n"
    "}\n";

#define OTEST_PATH_W (OTEST_OUT_MAX + 16u)
#define OTEST_SYS_W (MAX_PATH + 1u)

/* ---------------------------------------------------------------- state */

static struct otest_claim g_claim;
static atomic_int g_phase;
static atomic_ulong g_crash_tid;
static ULONGLONG g_start;
static uint32_t g_timeout_ms = OTEST_TIMEOUT_DEFAULT_MS;
static int g_have_out;
static WCHAR g_out[OTEST_PATH_W], g_tmp[OTEST_PATH_W], g_wdtmp[OTEST_PATH_W];
static char g_result[OTEST_RESULT_MAX];    /* the one claimant's text */
static char g_wd_result[OTEST_RESULT_MAX]; /* the watchdog's override text */
static char g_msg[OTEST_MESSAGE_MAX + 8];

/* Published for the watchdog and crash writers once set. */
static char g_dll[OTEST_DLL_MAX + 8];
static atomic_int g_have_dll;
static LUID g_luid;
static atomic_int g_have_luid;

static WCHAR g_sys[OTEST_SYS_W];
static char g_sys8[3 * OTEST_SYS_W];
static ID3D11Device *g_dev;
static int g_flushed; /* set on the line before the one Flush call */
static struct otest_namelist g_env;

static void
phase(int p)
{
    atomic_store(&g_phase, p);
}

static uint64_t
elapsed_ms(void)
{
    return (uint64_t)(GetTickCount64() - g_start);
}

static void
put_handle(DWORD which, const char *s, size_t n)
{
    HANDLE h = GetStdHandle(which);
    DWORD w;

    if (h != NULL && h != INVALID_HANDLE_VALUE && n != 0)
        WriteFile(h, s, (DWORD)n, &w, NULL);
}

static void
err(const char *s)
{
    put_handle(STD_ERROR_HANDLE, "aurora-offscreen-test: ", strlen("aurora-offscreen-test: "));
    put_handle(STD_ERROR_HANDLE, s, strlen(s));
    put_handle(STD_ERROR_HANDLE, "\n", 1);
}

__attribute__((noreturn)) static void
park(void)
{
    for (;;)
        Sleep(INFINITE);
}

static int
to_utf8(const WCHAR *w, char *out, size_t cap)
{
    int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, out, (int)cap, NULL, NULL);

    if (n <= 0) {
        if (cap)
            out[0] = '\0';
        return 0;
    }
    return 1;
}

static void
msg_copy(const char *s, size_t n)
{
    if (n > sizeof g_msg - 1u)
        n = sizeof g_msg - 1u;
    memcpy(g_msg, s, n);
    g_msg[n] = '\0';
}

/* Appends to g_msg (no printf family: the same rule as the core). */
static void
msg_add(const char *s)
{
    size_t have = strlen(g_msg), n = strlen(s);

    if (have + n > sizeof g_msg - 1u)
        n = sizeof g_msg - 1u - have;
    memcpy(g_msg + have, s, n);
    g_msg[have + n] = '\0';
}

static void
msg_add_u32(uint32_t v)
{
    char d[11];
    int n = 0;

    d[10] = '\0';
    do {
        d[9 - n++] = (char)('0' + v % 10u);
        v /= 10u;
    } while (v != 0 && n < 10);
    msg_add(d + 10 - n);
}

/* <file>.tmp written, flushed, renamed into place. */
static int
write_file(const WCHAR *tmp, const WCHAR *final_path, const char *text, size_t n)
{
    HANDLE h = CreateFileW(tmp, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    DWORD w = 0;
    BOOL ok;

    if (h == INVALID_HANDLE_VALUE)
        return 0;
    ok = WriteFile(h, text, (DWORD)n, &w, NULL) && w == (DWORD)n && FlushFileBuffers(h);
    CloseHandle(h);
    if (!ok)
        return 0;
    return MoveFileExW(tmp, final_path, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0;
}

static void
fill_common(struct otest_result *r)
{
    r->timeout_ms = g_timeout_ms;
    r->elapsed_ms = elapsed_ms();
    r->marker = k_marker;
    if (!r->have_luid && atomic_load(&g_have_luid)) {
        r->have_luid = 1;
        r->luid_high = (uint32_t)g_luid.HighPart;
        r->luid_low = (uint32_t)g_luid.LowPart;
    }
    if (r->dll == NULL && atomic_load(&g_have_dll))
        r->dll = g_dll;
}

/* Format into buf; when it does not fit, again without the free text. */
static size_t
format(struct otest_result *r, char *buf, size_t cap)
{
    size_t n = otest_format(r, buf, cap);

    if (n == 0) {
        r->message = NULL;
        r->dll = NULL;
        n = otest_format(r, buf, cap);
    }
    return n;
}

/* The main path's end: claim, write, end the process. Never returns. */
__attribute__((noreturn)) static void
finish(struct otest_result *r)
{
    int code = otest_outcome_code(r->outcome);
    size_t n;

    if (!otest_claim_take(&g_claim, OTEST_OWNER_MAIN))
        park(); /* the watchdog or the crash writer ends the process */
    phase(OTEST_PHASE_RESULT);
    fill_common(r);
    n = format(r, g_result, sizeof g_result);
    if (!g_have_out)
        err("no result file (--out missing or unusable)");
    else if (n == 0 || !write_file(g_tmp, g_out, g_result, n))
        err("could not write the result file");
    otest_claim_written(&g_claim, code);
    put_handle(STD_OUTPUT_HANDLE, g_result, n);
    TerminateProcess(GetCurrentProcess(), (UINT)code);
    park();
}

__attribute__((noreturn)) static void
fail(enum otest_outcome o, int ph, const char *cause, const char *call, int have_hr, HRESULT hr,
     const char *message)
{
    struct otest_result r;

    otest_result_init(&r, o, ph);
    r.cause = cause;
    r.call = call;
    r.have_hr = have_hr;
    r.hr = (uint32_t)hr;
    r.message = message;
    finish(&r);
}

/* A failing device call after the device exists: the removed reason and the
 * flush flag decide (22 before the flush; 20 or 24 after it; 50 alive). */
__attribute__((noreturn)) static void
fail_dev(int ph, const char *call, HRESULT hr)
{
    struct otest_result r;
    HRESULT removed = g_dev ? ID3D11Device_GetDeviceRemovedReason(g_dev) : S_OK;
    const char *cause = otest_lost_cause((uint32_t)hr, (uint32_t)removed);

    otest_result_init(&r, otest_classify_failure((uint32_t)hr, (uint32_t)removed, g_flushed), ph);
    r.cause = cause ? cause : "call-failed";
    r.call = call;
    r.have_hr = 1;
    r.hr = (uint32_t)hr;
    r.have_removed = 1;
    r.removed = (uint32_t)removed;
    finish(&r);
}

/* The device is not identifiable as ours: no-device, with the removed
 * reason; a loss seen here (before the flush) is 22 with its reason. */
__attribute__((noreturn)) static void
fail_identity(const char *cause, const char *call, HRESULT hr)
{
    struct otest_result r;
    HRESULT removed = g_dev ? ID3D11Device_GetDeviceRemovedReason(g_dev) : S_OK;
    const char *lost = otest_lost_cause((uint32_t)hr, (uint32_t)removed);

    otest_result_init(&r, lost ? OTEST_DEVICE_LOST_BEFORE_SUBMIT : OTEST_NO_DEVICE, OTEST_PHASE_IDENTITY);
    r.cause = lost ? lost : cause;
    r.call = call;
    r.have_hr = call != NULL;
    r.hr = (uint32_t)hr;
    r.have_removed = 1;
    r.removed = (uint32_t)removed;
    r.message = g_msg[0] ? g_msg : NULL;
    finish(&r);
}

/* ---------------------------------------------------------------- crash */

__attribute__((noreturn)) static void
crash_out(uint32_t code, uint64_t address, const char *message)
{
    struct otest_result r;
    size_t n;

    if (!otest_claim_take(&g_claim, OTEST_OWNER_CRASH)) {
        if (otest_claim_owner(&g_claim) == OTEST_OWNER_CRASH &&
            atomic_load(&g_crash_tid) == GetCurrentThreadId())
            TerminateProcess(GetCurrentProcess(), (UINT)OTEST_CRASH); /* inside the crash writer */
        park();
    }
    atomic_store(&g_crash_tid, GetCurrentThreadId());
    otest_result_init(&r, OTEST_CRASH, atomic_load(&g_phase));
    r.have_exception = 1;
    r.exception_code = code;
    r.exception_address = address;
    r.message = message;
    fill_common(&r);
    n = format(&r, g_result, sizeof g_result);
    if (g_have_out && n != 0)
        write_file(g_tmp, g_out, g_result, n);
    otest_claim_written(&g_claim, OTEST_CRASH);
    put_handle(STD_ERROR_HANDLE, g_result, n);
    TerminateProcess(GetCurrentProcess(), (UINT)OTEST_CRASH);
    park();
}

static LONG WINAPI
on_crash(EXCEPTION_POINTERS *e)
{
    uint32_t code = 0;
    uint64_t address = 0;

    if (e != NULL && e->ExceptionRecord != NULL) {
        code = (uint32_t)e->ExceptionRecord->ExceptionCode;
        address = (uint64_t)(uintptr_t)e->ExceptionRecord->ExceptionAddress;
    }
    crash_out(code, address, NULL);
}

static void
on_abort(int sig)
{
    (void)sig;
    crash_out(0x40000015u /* STATUS_FATAL_APP_EXIT */, 0, "abort");
}

static void
install_crash_handlers(void)
{
    SetUnhandledExceptionFilter(on_crash);
    signal(SIGABRT, on_abort);
}

/* ---------------------------------------------------------------- watchdog */

static void
write_timeout(const WCHAR *tmp, int stuck_owner)
{
    struct otest_result r;
    size_t n;

    otest_result_init(&r, OTEST_TIMEOUT, atomic_load(&g_phase));
    r.message = stuck_owner ? (stuck_owner == OTEST_OWNER_MAIN
                                   ? "the main writer did not finish within the grace"
                                   : "the crash writer did not finish within the grace")
                            : "no result within the limit";
    fill_common(&r);
    n = format(&r, g_wd_result, sizeof g_wd_result);
    if (g_have_out && n != 0)
        write_file(tmp, g_out, g_wd_result, n);
    put_handle(STD_ERROR_HANDLE, g_wd_result, n);
}

static DWORD WINAPI
watchdog_main(void *arg)
{
    ULONGLONG deadline = g_start + g_timeout_ms;
    int won;

    (void)arg;
    for (;;) {
        ULONGLONG now = GetTickCount64();
        if (now >= deadline)
            break;
        Sleep(deadline - now > 1000u ? 1000u : (DWORD)(deadline - now));
    }
    won = otest_claim_take(&g_claim, OTEST_OWNER_WATCHDOG);
    for (;;) {
        uint64_t past = (uint64_t)(GetTickCount64() - deadline);

        switch (otest_watchdog_step(won, otest_claim_is_written(&g_claim), past)) {
        case OTEST_WD_WRITE_TIMEOUT:
            write_timeout(g_tmp, 0);
            otest_claim_written(&g_claim, OTEST_TIMEOUT);
            TerminateProcess(GetCurrentProcess(), (UINT)OTEST_TIMEOUT);
            break;
        case OTEST_WD_EXIT_OWNER_CODE:
            TerminateProcess(GetCurrentProcess(), (UINT)otest_claim_code(&g_claim));
            break;
        case OTEST_WD_OVERRIDE:
            write_timeout(g_wdtmp, otest_claim_owner(&g_claim));
            TerminateProcess(GetCurrentProcess(), (UINT)OTEST_TIMEOUT);
            break;
        case OTEST_WD_WAIT:
            break;
        }
        Sleep(50);
    }
}

static void
start_watchdog(void)
{
    HANDLE t = CreateThread(NULL, 256 * 1024, watchdog_main, NULL, 0, NULL); /* the watchdog */

    if (t == NULL)
        fail(OTEST_SETUP_ERROR, OTEST_PHASE_ARGS, "no-watchdog", "CreateThread", 1,
             HRESULT_FROM_WIN32(GetLastError()), NULL);
    CloseHandle(t);
}

/* ---------------------------------------------------------------- setup */

/* The result path is ours: stale results removed, the folder writable.
 * Failing here there is no file to write: stderr and 50. */
static void
prepare_output(void)
{
    DWORD e;
    HANDLE h;

    if (!DeleteFileW(g_out) && (e = GetLastError()) != ERROR_FILE_NOT_FOUND && e != ERROR_PATH_NOT_FOUND) {
        g_have_out = 0;
        err("cannot remove the earlier result file");
        fail(OTEST_SETUP_ERROR, OTEST_PHASE_OUTPUT, "output", "DeleteFileW", 1, HRESULT_FROM_WIN32(e), NULL);
    }
    DeleteFileW(g_tmp);
    DeleteFileW(g_wdtmp);
    h = CreateFileW(g_tmp, GENERIC_WRITE, 0, NULL, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        e = GetLastError();
        g_have_out = 0;
        err("cannot create the result file's .tmp (folder missing or not writable)");
        fail(OTEST_SETUP_ERROR, OTEST_PHASE_OUTPUT, "output", "CreateFileW", 1, HRESULT_FROM_WIN32(e), NULL);
    }
    CloseHandle(h);
    DeleteFileW(g_tmp);
}

static void
check_image_name(void)
{
    static WCHAR image[OTEST_PATH_W];
    static char image8[3 * OTEST_PATH_W];
    DWORD n = GetModuleFileNameW(NULL, image, OTEST_PATH_W);

    if (n == 0 || n >= OTEST_PATH_W || !to_utf8(image, image8, sizeof image8))
        fail(OTEST_SETUP_ERROR, OTEST_PHASE_IMAGE, "image-name", "GetModuleFileNameW", 1,
             HRESULT_FROM_WIN32(GetLastError()), NULL);
    if (!otest_base_name_is(image8, AGXW_AGREE_TEST_IMAGE)) {
        msg_copy(image8, strlen(image8));
        fail(OTEST_SETUP_ERROR, OTEST_PHASE_IMAGE, "image-name", NULL, 0, S_OK, g_msg);
    }
}

/* Every name present at start that begins with a refused prefix, all of
 * them into the result. Called once, before the device: the DLL sets
 * HONEYKRISP_RT_DEVICE inside the process afterwards. Values never read. */
static void
check_environment(void)
{
    WCHAR *block = GetEnvironmentStringsW();
    char name[300];
    struct otest_result r;

    otest_namelist_init(&g_env);
    if (block == NULL)
        fail(OTEST_SETUP_ERROR, OTEST_PHASE_ENV, "environment", "GetEnvironmentStringsW", 1,
             HRESULT_FROM_WIN32(GetLastError()), NULL);
    for (const WCHAR *p = block; *p != L'\0'; p += wcslen(p) + 1u) {
        size_t i;

        for (i = 0; p[i] != L'\0' && i < sizeof name - 1u; i++)
            name[i] = p[i] < 0x80 ? (char)p[i] : '?';
        name[i] = '\0';
        if (otest_env_entry_refused(name))
            otest_namelist_add(&g_env, name, otest_env_name_len(name));
    }
    FreeEnvironmentStringsW(block);
    /* Windows' own lookup, as DXVK and the Vulkan loader use it. */
    for (size_t k = 0; k < otest_env_exact_count; k++) {
        WCHAR wname[64], value[2];
        size_t i;
        DWORD n;

        for (i = 0; otest_env_exact[k][i] != '\0' && i < 63u; i++)
            wname[i] = (WCHAR)otest_env_exact[k][i];
        wname[i] = L'\0';
        SetLastError(ERROR_SUCCESS);
        n = GetEnvironmentVariableW(wname, value, 2);
        if (n != 0 || GetLastError() != ERROR_ENVVAR_NOT_FOUND)
            otest_namelist_add(&g_env, otest_env_exact[k], strlen(otest_env_exact[k]));
    }
    if (g_env.count == 0)
        return;
    otest_result_init(&r, OTEST_SETUP_ERROR, OTEST_PHASE_ENV);
    r.cause = "environment";
    r.env_names = g_env.text;
    r.env_count = g_env.count;
    finish(&r);
}

static void
check_not_preloaded(void)
{
    static const WCHAR *const names[] = {L"d3d11.dll", L"dxgi.dll", L"d3dcompiler_47.dll",
                                         L"AuroraD3D11.dll", L"AuroraD3D11Triton.dll",
                                         L"dxvk_d3d11.dll", L"dxvk_dxgi.dll",
                                         L"vulkan-1.dll", L"vulkan_asahi.dll"};

    for (size_t i = 0; i < sizeof names / sizeof names[0]; i++)
        if (GetModuleHandleW(names[i]) != NULL) {
            to_utf8(names[i], g_msg, sizeof g_msg);
            fail(OTEST_SETUP_ERROR, OTEST_PHASE_LOAD, "preloaded", NULL, 0, S_OK, g_msg);
        }
}

static HMODULE g_gdi32, g_dxgi, g_d3d11, g_compiler;
static pfn_kmt_open g_kmt_open;
static pfn_kmt_query g_kmt_query;
static pfn_kmt_close g_kmt_close;
static pfn_create_factory1 g_create_factory1;
static PFN_D3D11_CREATE_DEVICE g_create_device;
static pD3DCompile g_compile;

/* <System32>\name by full path; the loaded module's own path checked. */
static HMODULE
load_one(const WCHAR *name)
{
    static WCHAR path[2 * OTEST_SYS_W], got[2 * OTEST_SYS_W];
    static char path8[6 * OTEST_SYS_W], got8[6 * OTEST_SYS_W];
    size_t s = wcslen(g_sys), n = wcslen(name);
    HMODULE h;
    DWORD len;

    if (s + 1u + n + 1u > 2u * OTEST_SYS_W)
        fail(OTEST_SETUP_ERROR, OTEST_PHASE_LOAD, "load-failed", NULL, 0, S_OK, "System32 path too long");
    memcpy(path, g_sys, s * sizeof(WCHAR));
    path[s] = L'\\';
    memcpy(path + s + 1u, name, (n + 1u) * sizeof(WCHAR));
    to_utf8(path, path8, sizeof path8);
    h = LoadLibraryExW(path, NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (h == NULL)
        fail(OTEST_SETUP_ERROR, OTEST_PHASE_LOAD, "load-failed", "LoadLibraryExW", 1,
             HRESULT_FROM_WIN32(GetLastError()), path8);
    len = GetModuleFileNameW(h, got, 2u * OTEST_SYS_W);
    if (len == 0 || len >= 2u * OTEST_SYS_W || !to_utf8(got, got8, sizeof got8) ||
        !otest_path_equal(path8, got8))
        fail(OTEST_SETUP_ERROR, OTEST_PHASE_LOAD, "module-path", NULL, 0, S_OK, got8);
    return h;
}

static FARPROC
export_of(HMODULE h, const char *name)
{
    FARPROC f = GetProcAddress(h, name);

    if (f == NULL)
        fail(OTEST_SETUP_ERROR, OTEST_PHASE_LOAD, "missing-export", NULL, 0, S_OK, name);
    return f;
}

static void
load_system(void)
{
    UINT n = GetSystemDirectoryW(g_sys, OTEST_SYS_W);

    if (n == 0 || n >= OTEST_SYS_W || !to_utf8(g_sys, g_sys8, sizeof g_sys8))
        fail(OTEST_SETUP_ERROR, OTEST_PHASE_LOAD, "load-failed", "GetSystemDirectoryW", 1,
             HRESULT_FROM_WIN32(GetLastError()), NULL);
    g_gdi32 = load_one(L"gdi32.dll");
    g_dxgi = load_one(L"dxgi.dll");
    g_d3d11 = load_one(L"d3d11.dll");
    g_compiler = load_one(L"d3dcompiler_47.dll");
    g_kmt_open = (pfn_kmt_open)(void *)export_of(g_gdi32, "D3DKMTOpenAdapterFromLuid");
    g_kmt_query = (pfn_kmt_query)(void *)export_of(g_gdi32, "D3DKMTQueryAdapterInfo");
    g_kmt_close = (pfn_kmt_close)(void *)export_of(g_gdi32, "D3DKMTCloseAdapter");
    g_create_factory1 = (pfn_create_factory1)(void *)export_of(g_dxgi, "CreateDXGIFactory1");
    g_create_device = (PFN_D3D11_CREATE_DEVICE)(void *)export_of(g_d3d11, "D3D11CreateDevice");
    g_compile = (pD3DCompile)(void *)export_of(g_compiler, "D3DCompile");
}

static ID3DBlob *
compile(const char *entry, const char *profile)
{
    ID3DBlob *code = NULL, *errors = NULL;
    HRESULT hr = g_compile(k_hlsl, sizeof k_hlsl - 1u, "aurora-offscreen-test.hlsl", NULL, NULL, entry,
                           profile, 0, 0, &code, &errors);

    if (FAILED(hr) || code == NULL) {
        g_msg[0] = '\0';
        if (errors != NULL)
            msg_copy((const char *)ID3D10Blob_GetBufferPointer(errors), ID3D10Blob_GetBufferSize(errors));
        fail(OTEST_SETUP_ERROR, OTEST_PHASE_COMPILE, "compile",
             profile[0] == 'v' ? "D3DCompile(vs_main)" : "D3DCompile(ps_main)", 1, hr, g_msg[0] ? g_msg : NULL);
    }
    if (errors != NULL)
        ID3D10Blob_Release(errors);
    return code;
}

/* The KMT DX11 user-mode driver path of the adapter with this LUID, UTF-8. */
static int
kmt_umd_path(LUID luid, char *out8, size_t cap)
{
    otest_kmt_open o;
    otest_kmt_umd name;
    otest_kmt_query q;
    otest_kmt_close c;
    LONG status;

    memset(&o, 0, sizeof o);
    o.AdapterLuid = luid;
    if (g_kmt_open(&o) != 0 || o.hAdapter == 0)
        return 0;
    memset(&name, 0, sizeof name);
    name.Version = OTEST_KMTUMDVERSION_DX11;
    memset(&q, 0, sizeof q);
    q.hAdapter = o.hAdapter;
    q.Type = OTEST_KMTQAITYPE_UMDRIVERNAME;
    q.pPrivateDriverData = &name;
    q.PrivateDriverDataSize = sizeof name;
    status = g_kmt_query(&q);
    c.hAdapter = o.hAdapter;
    g_kmt_close(&c);
    if (status != 0 || name.Version != OTEST_KMTUMDVERSION_DX11 ||
        wmemchr(name.UmdFileName, L'\0', MAX_PATH) == NULL)
        return 0;
    return to_utf8(name.UmdFileName, out8, cap);
}

/* The one adapter whose KMT DX11 user-mode driver is ours. */
static IDXGIAdapter1 *
choose_adapter(void)
{
    static char umd8[3 * MAX_PATH + 8];
    IDXGIFactory1 *factory = NULL;
    IDXGIAdapter1 *chosen = NULL;
    unsigned ours = 0, seen = 0, software = 0, kmt_failed = 0;
    HRESULT hr = g_create_factory1(&IID_IDXGIFactory1, (void **)&factory);

    if (FAILED(hr) || factory == NULL)
        fail(OTEST_NO_DEVICE, OTEST_PHASE_ADAPTER, "factory", "CreateDXGIFactory1", 1, hr, NULL);
    for (UINT i = 0; i < 16u; i++) {
        IDXGIAdapter1 *a = NULL;
        DXGI_ADAPTER_DESC1 d;

        hr = IDXGIFactory1_EnumAdapters1(factory, i, &a);
        if (hr == DXGI_ERROR_NOT_FOUND)
            break;
        if (hr != S_OK || a == NULL)
            fail(OTEST_NO_DEVICE, OTEST_PHASE_ADAPTER, "enum-failed", "EnumAdapters1", 1, hr, NULL);
        seen++;
        memset(&d, 0, sizeof d);
        if (IDXGIAdapter1_GetDesc1(a, &d) != S_OK || (d.Flags & DXGI_ADAPTER_FLAG_SOFTWARE)) {
            software++;
            IDXGIAdapter1_Release(a);
            continue;
        }
        if (!kmt_umd_path(d.AdapterLuid, umd8, sizeof umd8)) {
            kmt_failed++;
            IDXGIAdapter1_Release(a);
            continue;
        }
        if (!otest_umd_path_ours(umd8, g_sys8)) {
            IDXGIAdapter1_Release(a);
            continue;
        }
        if (++ours == 1u) {
            _Static_assert(sizeof umd8 <= sizeof g_dll, "the KMT path fits g_dll");
            chosen = a;
            g_luid = d.AdapterLuid;
            memcpy(g_dll, umd8, strlen(umd8) + 1u);
        } else {
            IDXGIAdapter1_Release(a);
        }
    }
    if (otest_adapter_verdict(ours) != NULL) {
        g_msg[0] = '\0';
        msg_add("adapters=");
        msg_add_u32(seen);
        msg_add(" software-or-unreadable=");
        msg_add_u32(software);
        msg_add(" kmt-unreadable=");
        msg_add_u32(kmt_failed);
        msg_add(" ours=");
        msg_add_u32(ours);
        fail(OTEST_NO_DEVICE, OTEST_PHASE_ADAPTER, otest_adapter_verdict(ours), NULL, 0, S_OK, g_msg);
    }
    atomic_store(&g_have_luid, 1);
    atomic_store(&g_have_dll, 1);
    return chosen;
}

/* ---------------------------------------------------------------- main */

static char g_argbuf[OTEST_ARGC_MAX][4096];
static char *g_argv8[OTEST_ARGC_MAX + 1];

int
wmain(int argc, wchar_t **wargv)
{
    struct otest_args a;
    const char *why = NULL;
    IDXGIAdapter1 *adapter;
    ID3D11DeviceContext *ctx = NULL;
    ID3D11Device *dev = NULL;
    D3D_FEATURE_LEVEL want = D3D_FEATURE_LEVEL_11_0, got = (D3D_FEATURE_LEVEL)0;
    ID3DBlob *vs_blob, *ps_blob;
    ID3D11VertexShader *vs = NULL;
    ID3D11PixelShader *ps = NULL;
    ID3D11Texture2D *target = NULL, *stage = NULL;
    ID3D11RenderTargetView *rtv = NULL;
    D3D11_TEXTURE2D_DESC td;
    D3D11_VIEWPORT vp;
    D3D11_MAPPED_SUBRESOURCE map;
    const float clear[4] = {OTEST_CLEAR_R / 255.0f, OTEST_CLEAR_G / 255.0f, OTEST_CLEAR_B / 255.0f, 1.0f};
    struct otest_result r;
    struct otest_cmp cmp;
    enum otest_poll poll;
    enum otest_cmp_status cs;
    uint64_t deadline, wait_start;
    HRESULT hr, removed;

    g_start = GetTickCount64();
    otest_claim_init(&g_claim);
    atomic_init(&g_phase, OTEST_PHASE_ARGS);
    atomic_init(&g_crash_tid, 0);
    atomic_init(&g_have_dll, 0);
    atomic_init(&g_have_luid, 0);
    install_crash_handlers();

    /* ---- args: UTF-8 copies for the core; the wide --out for the files ---- */
    phase(OTEST_PHASE_ARGS);
    for (int i = 0; i < argc && i < OTEST_ARGC_MAX; i++) {
        if (!to_utf8(wargv[i], g_argbuf[i], sizeof g_argbuf[i])) {
            err("an argument is longer than 4095 bytes");
            fail(OTEST_SETUP_ERROR, OTEST_PHASE_ARGS, "arguments", NULL, 0, S_OK, NULL);
        }
        g_argv8[i] = g_argbuf[i];
    }
    if (otest_parse_args(argc, g_argv8, &a, &why) != 0 || a.out_index == 0) {
        err(why ? why : "bad arguments");
        err("usage: aurora-offscreen-test.exe --out <file> [--timeout-ms 1000..600000]");
    }
    if (a.out_index != 0) {
        size_t n = wcslen(wargv[a.out_index]);

        memcpy(g_out, wargv[a.out_index], (n + 1u) * sizeof(WCHAR));
        memcpy(g_tmp, g_out, n * sizeof(WCHAR));
        memcpy(g_tmp + n, L".tmp", 5u * sizeof(WCHAR));
        memcpy(g_wdtmp, g_out, n * sizeof(WCHAR));
        memcpy(g_wdtmp + n, L".wd.tmp", 8u * sizeof(WCHAR));
        g_have_out = 1;
    }
    g_timeout_ms = a.timeout_ms; /* the default when the arguments are bad */

    /* ---- the watchdog first: before any file is written or DLL loaded ---- */
    start_watchdog();
    if (why != NULL)
        fail(OTEST_SETUP_ERROR, OTEST_PHASE_ARGS, "arguments", NULL, 0, S_OK, why);

    phase(OTEST_PHASE_OUTPUT);
    prepare_output();
    phase(OTEST_PHASE_IMAGE);
    check_image_name();
    phase(OTEST_PHASE_ENV);
    check_environment();
    phase(OTEST_PHASE_LOAD);
    check_not_preloaded();
    load_system();

    /* ---- the shaders, before the device ---- */
    phase(OTEST_PHASE_COMPILE);
    vs_blob = compile("vs_main", "vs_5_0");
    ps_blob = compile("ps_main", "ps_5_0");

    phase(OTEST_PHASE_ADAPTER);
    adapter = choose_adapter();

    phase(OTEST_PHASE_DEVICE);
    hr = g_create_device((IDXGIAdapter *)adapter, D3D_DRIVER_TYPE_UNKNOWN, NULL, 0, &want, 1, D3D11_SDK_VERSION,
                         &dev, &got, &ctx);
    if (hr != S_OK)
        fail(OTEST_NO_DEVICE, OTEST_PHASE_DEVICE, "create-failed", "D3D11CreateDevice", 1, hr, NULL);
    if (dev == NULL || ctx == NULL || got != D3D_FEATURE_LEVEL_11_0)
        fail(OTEST_NO_DEVICE, OTEST_PHASE_DEVICE, "feature-level", NULL, 0, S_OK, NULL);
    g_dev = dev;
    install_crash_handlers(); /* in case a DLL of the chain replaced them */

    /* ---- identity: the chosen adapter, our DLL from the kernel's path ---- */
    phase(OTEST_PHASE_IDENTITY);
    g_msg[0] = '\0';
    {
        static WCHAR loaded[2 * MAX_PATH];
        static char loaded8[6 * MAX_PATH];
        IDXGIDevice *dxgi_dev = NULL;
        IDXGIAdapter *actual = NULL;
        DXGI_ADAPTER_DESC desc;
        HMODULE umd;
        DWORD n;

        hr = ID3D11Device_QueryInterface(dev, &IID_IDXGIDevice, (void **)&dxgi_dev);
        if (hr != S_OK || dxgi_dev == NULL)
            fail_identity("luid-unreadable", "QueryInterface(IDXGIDevice)", hr);
        hr = IDXGIDevice_GetAdapter(dxgi_dev, &actual);
        if (hr != S_OK || actual == NULL)
            fail_identity("luid-unreadable", "GetAdapter", hr);
        memset(&desc, 0, sizeof desc);
        hr = IDXGIAdapter_GetDesc(actual, &desc);
        if (hr != S_OK)
            fail_identity("luid-unreadable", "GetDesc", hr);
        if (desc.AdapterLuid.HighPart != g_luid.HighPart || desc.AdapterLuid.LowPart != g_luid.LowPart)
            fail_identity("luid-mismatch", NULL, S_OK);
        umd = GetModuleHandleW(L"AuroraD3D11.dll");
        if (umd != NULL) {
            static const WCHAR *const forbidden[] = {
                L"AuroraD3D11Triton.dll", L"dxvk_d3d11.dll", L"dxvk_dxgi.dll",
                L"vulkan-1.dll", L"vulkan_asahi.dll"};
            for (size_t i = 0; i < sizeof forbidden / sizeof forbidden[0]; i++) {
                if (GetModuleHandleW(forbidden[i]) != NULL) {
                    to_utf8(forbidden[i], g_msg, sizeof g_msg);
                    fail_identity("translation-layer-loaded", g_msg, S_OK);
                }
            }
        } else {
            umd = GetModuleHandleW(L"AuroraD3D11Triton.dll");
        }
        if (umd == NULL)
            fail_identity("dll-not-loaded", NULL, S_OK);
        n = GetModuleFileNameW(umd, loaded, 2 * MAX_PATH);
        if (n == 0 || n >= 2 * MAX_PATH || !to_utf8(loaded, loaded8, sizeof loaded8) ||
            !otest_path_equal(loaded8, g_dll)) {
            msg_copy(loaded8, strlen(loaded8));
            fail_identity("dll-path-differs", NULL, S_OK);
        }
    }

    /* OTEST-DEVICE-SECTION-BEGIN: every failing device call goes to fail_dev(). */
    phase(OTEST_PHASE_RESOURCES);
    hr = ID3D11Device_CreateVertexShader(dev, ID3D10Blob_GetBufferPointer(vs_blob),
                                         ID3D10Blob_GetBufferSize(vs_blob), NULL, &vs);
    if (FAILED(hr)) fail_dev(OTEST_PHASE_RESOURCES, "CreateVertexShader", hr);
    hr = ID3D11Device_CreatePixelShader(dev, ID3D10Blob_GetBufferPointer(ps_blob),
                                        ID3D10Blob_GetBufferSize(ps_blob), NULL, &ps);
    if (FAILED(hr)) fail_dev(OTEST_PHASE_RESOURCES, "CreatePixelShader", hr);
    memset(&td, 0, sizeof td);
    td.Width = OTEST_DIM;
    td.Height = OTEST_DIM;
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_RENDER_TARGET;
    hr = ID3D11Device_CreateTexture2D(dev, &td, NULL, &target);
    if (FAILED(hr)) fail_dev(OTEST_PHASE_RESOURCES, "CreateTexture2D(target)", hr);
    td.Usage = D3D11_USAGE_STAGING;
    td.BindFlags = 0;
    td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    hr = ID3D11Device_CreateTexture2D(dev, &td, NULL, &stage);
    if (FAILED(hr)) fail_dev(OTEST_PHASE_RESOURCES, "CreateTexture2D(staging)", hr);
    hr = ID3D11Device_CreateRenderTargetView(dev, (ID3D11Resource *)target, NULL, &rtv);
    if (FAILED(hr)) fail_dev(OTEST_PHASE_RESOURCES, "CreateRenderTargetView", hr);
    hr = ID3D11Device_GetDeviceRemovedReason(dev);
    if (FAILED(hr)) fail_dev(OTEST_PHASE_RESOURCES, "GetDeviceRemovedReason", hr);

    /* ---- the draw: clear all, pattern into the left half, copy ---- */
    phase(OTEST_PHASE_DRAW);
    ID3D11DeviceContext_ClearRenderTargetView(ctx, rtv, clear);
    ID3D11DeviceContext_OMSetRenderTargets(ctx, 1, &rtv, NULL);
    memset(&vp, 0, sizeof vp);
    vp.Width = (float)OTEST_HALF;
    vp.Height = (float)OTEST_DIM;
    vp.MaxDepth = 1.0f;
    ID3D11DeviceContext_RSSetViewports(ctx, 1, &vp);
    ID3D11DeviceContext_IASetPrimitiveTopology(ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ID3D11DeviceContext_IASetInputLayout(ctx, NULL);
    ID3D11DeviceContext_VSSetShader(ctx, vs, NULL, 0);
    ID3D11DeviceContext_PSSetShader(ctx, ps, NULL, 0);
    ID3D11DeviceContext_Draw(ctx, 3, 0);
    ID3D11DeviceContext_CopyResource(ctx, (ID3D11Resource *)stage, (ID3D11Resource *)target);
    hr = ID3D11Device_GetDeviceRemovedReason(dev);
    if (FAILED(hr)) fail_dev(OTEST_PHASE_DRAW, "GetDeviceRemovedReason", hr);

    phase(OTEST_PHASE_FLUSH);
    g_flushed = 1;
    ID3D11DeviceContext_Flush(ctx);
    hr = ID3D11Device_GetDeviceRemovedReason(dev);
    if (FAILED(hr)) fail_dev(OTEST_PHASE_FLUSH, "GetDeviceRemovedReason", hr);

    /* ---- the polled wait: never a blocking Map ---- */
    phase(OTEST_PHASE_WAIT);
    deadline = otest_wait_deadline_ms(g_timeout_ms);
    wait_start = elapsed_ms();
    for (;;) {
        memset(&map, 0, sizeof map);
        hr = ID3D11DeviceContext_Map(ctx, (ID3D11Resource *)stage, 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &map);
        removed = ID3D11Device_GetDeviceRemovedReason(dev);
        poll = otest_classify_poll((uint32_t)hr, (uint32_t)removed, elapsed_ms(), deadline);
        if (poll != OTEST_POLL_AGAIN)
            break;
        Sleep(2);
    }
    if (poll != OTEST_POLL_DONE) {
        if (SUCCEEDED(hr))
            ID3D11DeviceContext_Unmap(ctx, (ID3D11Resource *)stage, 0);
        /* 20 or 24 (lost, with its reason), 23 no completion, 21 map error */
        otest_result_init(&r, otest_wait_outcome(poll, (uint32_t)hr, (uint32_t)removed), OTEST_PHASE_WAIT);
        r.cause = poll == OTEST_POLL_LOST ? otest_lost_cause((uint32_t)hr, (uint32_t)removed) : NULL;
        r.call = "Map";
        r.have_hr = 1;
        r.hr = (uint32_t)hr;
        r.have_removed = 1;
        r.removed = (uint32_t)removed;
        r.have_wait = 1;
        r.wait_ms = elapsed_ms() - wait_start;
        if (poll == OTEST_POLL_NO_COMPLETION)
            r.message = "no Map completion within the wait limit while the device is alive";
        finish(&r);
    }

    /* ---- every pixel ---- */
    phase(OTEST_PHASE_COMPARE);
    otest_result_init(&r, OTEST_PASS, OTEST_PHASE_COMPARE);
    r.have_wait = 1;
    r.wait_ms = elapsed_ms() - wait_start;
    r.have_removed = 1;
    r.removed = (uint32_t)removed;
    cs = otest_compare((const uint8_t *)map.pData, map.RowPitch, &cmp);
    ID3D11DeviceContext_Unmap(ctx, (ID3D11Resource *)stage, 0);
    if (cs == OTEST_CMP_NO_DATA) {
        r.outcome = OTEST_READBACK_DIFFERS;
        r.cause = "no-data";
    } else if (cs == OTEST_CMP_BAD_PITCH) {
        r.outcome = OTEST_READBACK_DIFFERS;
        r.cause = "row-pitch";
        g_msg[0] = '\0';
        msg_add("row pitch ");
        msg_add_u32(map.RowPitch);
        msg_add(" outside 256..65536");
        r.message = g_msg;
    } else {
        r.have_cmp = 1;
        r.cmp = cmp;
        if (cmp.differ != 0)
            r.outcome = OTEST_READBACK_DIFFERS;
    }
    /* OTEST-DEVICE-SECTION-END */
    finish(&r);
}
