/* SPDX-License-Identifier: MIT
 *
 * aurora-gears-test.exe -- an original Direct3D 11 gears program of the J813
 * work: three meshed involute gears turning, flat-shaded with one light, a
 * depth buffer, feature level 11_0, through Microsoft's System32 runtime, our
 * AuroraD3D11Triton.dll, DXVK and our Vulkan driver.
 *
 *   aurora-gears-test.exe --out <folder> [--frames 9..1000] [--timeout-ms 1000..600000]
 *       mode 1, off-screen: N frames into a 256x256 target, each read back
 *       and judged; <folder> (which must not exist) gets result.txt,
 *       last-frame.bmp and, when a frame failed, first-bad-frame.bmp.
 *   aurora-gears-test.exe            (an empty command line: GEARS_EMPTY_MODE)
 *   aurora-gears-test.exe --gdi      (GEARS_WINDOW_FLAG: the other window mode)
 *       mode 2, a window with a swap chain, and mode 3, each frame read back
 *       and put into a window with GDI (window.c): only for the user's own
 *       click; refused in the guest agent's conditions.
 *
 * Exit codes and the result file: FAILURE-MODES.md and README.md (the
 * off-screen test's scheme). Every decision is made by the portable core
 * (gears_core.c, and ../offscreen-test/otest_core.c, host-tested); this file
 * gathers the inputs and acts. It never returns from wmain: once the result
 * is in place the process ends with TerminateProcess.
 */
#include "agxw_contract.h" /* first: the agreement's AGXW_AGREE_GEARS_IMAGE wins; the version marker */
#include "gears_win.h"

#include <d3dcompiler.h>
#include <signal.h>
#include <stdatomic.h>
#include <string.h>
#include <wchar.h>

__attribute__((used)) static const char k_marker[] = AGXW_PACKAGE_VERSION_MARKER;

_Static_assert((uint32_t)DXGI_ERROR_DEVICE_REMOVED == OTEST_HR_DEVICE_REMOVED, "HRESULT");
_Static_assert((uint32_t)DXGI_ERROR_DEVICE_HUNG == OTEST_HR_DEVICE_HUNG, "HRESULT");
_Static_assert((uint32_t)DXGI_ERROR_DEVICE_RESET == OTEST_HR_DEVICE_RESET, "HRESULT");
_Static_assert((uint32_t)DXGI_ERROR_WAS_STILL_DRAWING == OTEST_HR_WAS_STILL_DRAWING, "HRESULT");
_Static_assert((uint32_t)DXGI_ERROR_DRIVER_INTERNAL_ERROR == OTEST_HR_DRIVER_INTERNAL_ERROR, "HRESULT");

/* The SDK's D3DKMT structures for the three metadata calls (d3dkmthk.h is
 * not in mingw-w64); the off-screen test's mirrors. */
typedef struct { LUID AdapterLuid; UINT hAdapter; } kmt_open;
typedef struct { UINT hAdapter; } kmt_close;
typedef struct { UINT Version; WCHAR UmdFileName[MAX_PATH]; } kmt_umd;
typedef struct { UINT hAdapter; UINT Type; void *pPrivateDriverData; UINT PrivateDriverDataSize; } kmt_query;
#define KMTUMDVERSION_DX11 2u
#define KMTQAITYPE_UMDRIVERNAME 1u
_Static_assert(sizeof(kmt_open) == 12, "D3DKMT_OPENADAPTERFROMLUID");
_Static_assert(sizeof(kmt_umd) == 4 + 2 * MAX_PATH, "D3DKMT_UMDFILENAMEINFO");
_Static_assert(sizeof(kmt_query) == 24, "D3DKMT_QUERYADAPTERINFO (ARM64)");

typedef LONG(APIENTRY *pfn_kmt_open)(kmt_open *);
typedef LONG(APIENTRY *pfn_kmt_query)(kmt_query *);
typedef LONG(APIENTRY *pfn_kmt_close)(kmt_close *);
typedef HRESULT(WINAPI *pfn_create_factory1)(REFIID, void **);

/* The result folder's paths: the --out value plus the longest suffix. */
#define PATH_W (GEARS_OUT_MAX + 32u)
_Static_assert(sizeof "\\first-bad-frame.bmp.tmp" < 32u, "the longest name inside the folder fits");
#define SYS_W (MAX_PATH + 1u)

/* ---------------------------------------------------------------- state */

int gears_win_argc;

static struct otest_claim g_claim;
static atomic_int g_phase;
static atomic_ulong g_crash_tid;
static ULONGLONG g_start;
static uint32_t g_timeout_ms = OTEST_TIMEOUT_DEFAULT_MS;
static int g_interactive; /* mode 2 after its checks: a failure waits for Enter */
static int g_have_out;
static WCHAR g_dir[PATH_W], g_res[PATH_W], g_tmp[PATH_W], g_wdtmp[PATH_W];
static WCHAR g_img_last[PATH_W], g_img_last_tmp[PATH_W], g_img_bad[PATH_W], g_img_bad_tmp[PATH_W];
static char g_text[GEARS_RESULT_MAX];    /* the one claimant's text */
static char g_wd_text[GEARS_RESULT_MAX]; /* the watchdog's override text */
static char g_msg[GEARS_MESSAGE_MAX + 8];

/* Published for the watchdog and crash writers once set. */
static char g_dll[GEARS_DLL_MAX + 8];
static atomic_int g_have_dll;
static LUID g_luid;
static atomic_int g_have_luid;
static uint32_t g_session;
static atomic_int g_have_session;
static int g_vs_form, g_ps_form;
static uint8_t g_vs_hash[16], g_ps_hash[16];
static char g_shader_finding[GEARS_MESSAGE_MAX + 8];
static atomic_int g_have_shaders;
static uint32_t g_frames_asked;
static atomic_int g_have_run;
static struct gears_rec g_recs[GEARS_FRAMES_MAX];
static atomic_uint g_recs_done; /* records below it are complete */

static WCHAR g_sys[SYS_W];
static char g_sys8[3 * SYS_W];
static ID3D11Device *g_dev;
static int g_flushed; /* set on the line before the one Flush call */
static struct otest_namelist g_env;
static uint8_t g_vs_fallback[GEARS_DXBC_MAX], g_ps_fallback[GEARS_DXBC_MAX];
static ID3DBlob *g_vs_blob, *g_ps_blob;
static const uint8_t *g_vs_bytes, *g_ps_bytes;
static size_t g_vs_n, g_ps_n;
static float g_mesh[GEARS_NGEAR * GEARS_MESH_MAX * GEARS_VERTEX_FLOATS];

static void
phase(int p)
{
    atomic_store(&g_phase, p);
}

void
gears_win_phase(int p)
{
    phase(p);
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
    put_handle(STD_ERROR_HANDLE, "aurora-gears-test: ", strlen("aurora-gears-test: "));
    put_handle(STD_ERROR_HANDLE, s, strlen(s));
    put_handle(STD_ERROR_HANDLE, "\n", 1);
}

void
gears_win_say(const char *line)
{
    put_handle(STD_OUTPUT_HANDLE, "aurora-gears-test: ", strlen("aurora-gears-test: "));
    put_handle(STD_OUTPUT_HANDLE, line, strlen(line));
    put_handle(STD_OUTPUT_HANDLE, "\n", 1);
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

static void
msg_add_hash(const uint8_t h[16])
{
    static const char hex[] = "0123456789abcdef";
    char s[33];

    for (int i = 0; i < 16; i++) {
        s[2 * i] = hex[h[i] >> 4];
        s[2 * i + 1] = hex[h[i] & 15u];
    }
    s[32] = '\0';
    msg_add(s);
}

/* <name>.tmp written, flushed, renamed into place. */
static int
write_file(const WCHAR *tmp, const WCHAR *final_path, const void *data, size_t n)
{
    HANDLE h = CreateFileW(tmp, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    DWORD w = 0;
    BOOL ok;

    if (h == INVALID_HANDLE_VALUE)
        return 0;
    ok = WriteFile(h, data, (DWORD)n, &w, NULL) && w == (DWORD)n && FlushFileBuffers(h);
    CloseHandle(h);
    if (!ok)
        return 0;
    return MoveFileExW(tmp, final_path, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0;
}

/* The fields every writer adds: identity lines, the records so far. */
static void
fill_common(struct gears_result *r)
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
    if (atomic_load(&g_have_session)) {
        r->have_session = 1;
        r->session = g_session;
    }
    if (atomic_load(&g_have_run)) {
        r->have_run = 1;
        r->frames_asked = g_frames_asked;
        r->recs = g_recs;
        r->nrecs = atomic_load(&g_recs_done);
        r->frames_done = r->nrecs;
    }
    if (atomic_load(&g_have_shaders)) {
        r->have_shaders = 1;
        r->vs_form = g_vs_form;
        r->ps_form = g_ps_form;
        memcpy(r->vs_hash, g_vs_hash, 16);
        memcpy(r->ps_hash, g_ps_hash, 16);
        if (r->shader_finding == NULL && g_shader_finding[0] != '\0')
            r->shader_finding = g_shader_finding;
    }
}

/* Format into buf; when it does not fit, again without the free text. */
static size_t
format(struct gears_result *r, char *buf, size_t cap)
{
    size_t n = gears_format(r, buf, cap);

    if (n == 0) {
        r->message = NULL;
        r->dll = NULL;
        n = gears_format(r, buf, cap);
    }
    return n;
}

/* Mode 2 after its checks: keep a failure on screen until Enter, at most 60 s. */
static void
hold(void)
{
    HANDLE in = GetStdHandle(STD_INPUT_HANDLE);
    ULONGLONG end = GetTickCount64() + GEARS_WINDOW_HOLD_MS;

    if (!g_interactive || in == NULL || in == INVALID_HANDLE_VALUE)
        return;
    gears_win_say("press Enter to close (it closes by itself in 60 s)");
    FlushConsoleInputBuffer(in);
    for (;;) {
        ULONGLONG now = GetTickCount64();
        INPUT_RECORD rec;
        DWORD got = 0;
        if (now >= end || WaitForSingleObject(in, (DWORD)(end - now)) != WAIT_OBJECT_0)
            return;
        if (!ReadConsoleInputW(in, &rec, 1, &got))
            return;
        if (got == 1 && rec.EventType == KEY_EVENT && rec.Event.KeyEvent.bKeyDown &&
            rec.Event.KeyEvent.wVirtualKeyCode == VK_RETURN)
            return;
    }
}

/* The main path's end: claim, write, end the process. Never returns. */
__attribute__((noreturn)) static void
finish(struct gears_result *r)
{
    int code = otest_outcome_code(r->outcome);
    size_t n;

    if (!otest_claim_take(&g_claim, OTEST_OWNER_MAIN))
        park(); /* the watchdog or the crash writer ends the process */
    phase(GEARS_PHASE_RESULT);
    fill_common(r);
    n = format(r, g_text, sizeof g_text);
    if (g_have_out && (n == 0 || !write_file(g_tmp, g_res, g_text, n)))
        err("could not write result.txt");
    otest_claim_written(&g_claim, code);
    put_handle(STD_OUTPUT_HANDLE, g_text, n);
    if (code != 0)
        hold();
    TerminateProcess(GetCurrentProcess(), (UINT)code);
    park();
}

__attribute__((noreturn)) static void
fail(enum otest_outcome o, int ph, const char *cause, const char *call, int have_hr, HRESULT hr, const char *message)
{
    struct gears_result r;

    gears_result_init(&r, o, ph);
    r.cause = cause;
    r.call = call;
    r.have_hr = have_hr;
    r.hr = (uint32_t)hr;
    r.message = message;
    finish(&r);
}

void
gears_win_fail(enum otest_outcome o, int ph, const char *cause, const char *call, int have_hr, HRESULT hr,
               const char *message)
{
    fail(o, ph, cause, call, have_hr, hr, message);
}

/* A failing device call after the device exists: the removed reason and the
 * flush flag decide (22 before the flush; 20 or 24 after it; 50 alive). */
__attribute__((noreturn)) static void
fail_dev(int ph, const char *call, HRESULT hr)
{
    struct gears_result r;
    HRESULT removed = g_dev ? ID3D11Device_GetDeviceRemovedReason(g_dev) : S_OK;
    const char *cause = otest_lost_cause((uint32_t)hr, (uint32_t)removed);

    gears_result_init(&r, otest_classify_failure((uint32_t)hr, (uint32_t)removed, g_flushed), ph);
    r.cause = cause ? cause : "call-failed";
    r.call = call;
    r.have_hr = 1;
    r.hr = (uint32_t)hr;
    r.have_removed = 1;
    r.removed = (uint32_t)removed;
    finish(&r);
}

/* The end of a window mode (row 55): quit ends at once with 0; the others
 * are printed and held like every failure there. */
void
gears_win_end(enum gears_window_end end, int ph, const char *call, HRESULT hr)
{
    struct gears_result r;
    HRESULT removed = g_dev ? ID3D11Device_GetDeviceRemovedReason(g_dev) : S_OK;
    enum otest_outcome o = gears_window_outcome(end, (uint32_t)hr, (uint32_t)removed, g_flushed, OTEST_POLL_DONE);
    const char *lost = otest_lost_cause((uint32_t)hr, (uint32_t)removed);

    if (end == GEARS_END_QUIT)
        TerminateProcess(GetCurrentProcess(), (UINT)otest_outcome_code(o)); /* no teardown */
    gears_result_init(&r, o, ph);
    r.cause = end == GEARS_END_BLIT ? "blit-failed" : end == GEARS_END_STALL ? "stall" : lost ? lost : "call-failed";
    r.call = call;
    r.have_hr = call != NULL;
    r.hr = (uint32_t)hr;
    r.have_removed = 1;
    r.removed = (uint32_t)removed;
    finish(&r);
}

void
gears_win_submitted(void)
{
    g_flushed = 1; /* a Present submits: mode 2's later losses are 20 or 24 */
}

void
gears_win_interactive(void)
{
    g_interactive = 1;
}

/* A refused shader creation (rows 27, 63-65): 50, or 22 when the device is lost. */
__attribute__((noreturn)) static void
shader_fail(int call, HRESULT hr, int got_object)
{
    struct gears_result r;
    HRESULT removed = g_dev ? ID3D11Device_GetDeviceRemovedReason(g_dev) : S_OK;
    int form = call == GEARS_CALL_PS ? g_ps_form : g_vs_form;

    gears_result_init(&r, OTEST_SETUP_ERROR, GEARS_PHASE_RESOURCES);
    gears_shader_rejected(&r, call, form, (uint32_t)hr, (uint32_t)removed, got_object,
                          call == GEARS_CALL_PS ? g_ps_hash : g_vs_hash, g_msg, sizeof g_msg);
    finish(&r);
}

/* The device is not identifiable as ours: no-device; a loss seen here
 * (before the flush) is 22 with its reason. */
__attribute__((noreturn)) static void
fail_identity(const char *cause, const char *call, HRESULT hr)
{
    struct gears_result r;
    HRESULT removed = g_dev ? ID3D11Device_GetDeviceRemovedReason(g_dev) : S_OK;
    const char *lost = otest_lost_cause((uint32_t)hr, (uint32_t)removed);

    gears_result_init(&r, lost ? OTEST_DEVICE_LOST_BEFORE_SUBMIT : OTEST_NO_DEVICE, GEARS_PHASE_IDENTITY);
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
    struct gears_result r;
    size_t n;

    if (!otest_claim_take(&g_claim, OTEST_OWNER_CRASH)) {
        if (otest_claim_owner(&g_claim) == OTEST_OWNER_CRASH && atomic_load(&g_crash_tid) == GetCurrentThreadId())
            TerminateProcess(GetCurrentProcess(), (UINT)OTEST_CRASH); /* inside the crash writer */
        park();
    }
    atomic_store(&g_crash_tid, GetCurrentThreadId());
    gears_result_init(&r, OTEST_CRASH, atomic_load(&g_phase));
    r.have_exception = 1;
    r.exception_code = code;
    r.exception_address = address;
    r.message = message;
    fill_common(&r);
    n = format(&r, g_text, sizeof g_text);
    if (g_have_out && n != 0)
        write_file(g_tmp, g_res, g_text, n);
    otest_claim_written(&g_claim, OTEST_CRASH);
    put_handle(STD_ERROR_HANDLE, g_text, n);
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

/* ---------------------------------------------------------------- watchdogs */

static void
write_timeout(char *buf, const WCHAR *tmp, int stuck_owner, const char *message)
{
    struct gears_result r;
    size_t n;

    gears_result_init(&r, OTEST_TIMEOUT, atomic_load(&g_phase));
    r.message = stuck_owner ? (stuck_owner == OTEST_OWNER_MAIN ? "the main writer did not finish within the grace"
                                                               : "the crash writer did not finish within the grace")
                            : message;
    fill_common(&r);
    n = format(&r, buf, GEARS_RESULT_MAX);
    if (g_have_out && n != 0)
        write_file(tmp, g_res, buf, n);
    put_handle(STD_ERROR_HANDLE, buf, n);
}

/* Mode 1's watchdog: the off-screen test's, by the shared decisions. */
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
            write_timeout(g_text, g_tmp, 0, "no result within the limit");
            otest_claim_written(&g_claim, OTEST_TIMEOUT);
            TerminateProcess(GetCurrentProcess(), (UINT)OTEST_TIMEOUT);
            break;
        case OTEST_WD_EXIT_OWNER_CODE:
            TerminateProcess(GetCurrentProcess(), (UINT)otest_claim_code(&g_claim));
            break;
        case OTEST_WD_OVERRIDE:
            write_timeout(g_wd_text, g_wdtmp, otest_claim_owner(&g_claim), NULL);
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
        fail(OTEST_SETUP_ERROR, GEARS_PHASE_ARGS, "no-watchdog", "CreateThread", 1,
             HRESULT_FROM_WIN32(GetLastError()), NULL);
    CloseHandle(t);
}

void
gears_win_stalled(const char *message)
{
    if (!otest_claim_take(&g_claim, OTEST_OWNER_WATCHDOG))
        return; /* another writer is ending the process */
    write_timeout(g_text, NULL, 0, message);
    otest_claim_written(&g_claim, OTEST_TIMEOUT);
    TerminateProcess(GetCurrentProcess(), (UINT)OTEST_TIMEOUT);
}

/* ---------------------------------------------------------------- setup */

static void
join(WCHAR *dst, const WCHAR *dir, const char *name, const WCHAR *suffix)
{
    size_t n = wcslen(dir), k = 0;

    memcpy(dst, dir, n * sizeof(WCHAR));
    dst[n++] = L'\\';
    for (; name[k] != '\0'; k++)
        dst[n + k] = (WCHAR)(unsigned char)name[k]; /* ASCII names */
    n += k;
    k = wcslen(suffix);
    memcpy(dst + n, suffix, (k + 1u) * sizeof(WCHAR));
}

static void
set_paths(const WCHAR *out)
{
    size_t n = wcslen(out);

    memcpy(g_dir, out, (n + 1u) * sizeof(WCHAR));
    join(g_res, g_dir, gears_result_name, L"");
    join(g_tmp, g_dir, gears_result_name, L".tmp");
    join(g_wdtmp, g_dir, gears_result_name, L".wd.tmp");
    join(g_img_last, g_dir, gears_last_image_name, L"");
    join(g_img_last_tmp, g_dir, gears_last_image_name, L".tmp");
    join(g_img_bad, g_dir, gears_bad_image_name, L"");
    join(g_img_bad_tmp, g_dir, gears_bad_image_name, L".tmp");
    g_have_out = 1;
}

/* Create-only: the run's own folder must not exist; nothing is ever written
 * into a folder that existed before. Failing here there is no file to
 * write: stderr and 50. */
static void
prepare_output(void)
{
    if (!CreateDirectoryW(g_dir, NULL)) {
        DWORD e = GetLastError();
        g_have_out = 0;
        err(e == ERROR_ALREADY_EXISTS ? "the result folder already exists (it must be new)"
                                      : "cannot create the result folder (its parent missing or not writable)");
        fail(OTEST_SETUP_ERROR, GEARS_PHASE_OUTPUT, "output", "CreateDirectoryW", 1, HRESULT_FROM_WIN32(e), NULL);
    }
}

static void
read_session(void)
{
    DWORD s = 0;

    if (ProcessIdToSessionId(GetCurrentProcessId(), &s)) {
        g_session = (uint32_t)s;
        atomic_store(&g_have_session, 1);
    }
}

static void
check_image_name(void)
{
    static WCHAR image[PATH_W];
    static char image8[3 * PATH_W];
    DWORD n = GetModuleFileNameW(NULL, image, PATH_W);

    if (n == 0 || n >= PATH_W || !to_utf8(image, image8, sizeof image8))
        fail(OTEST_SETUP_ERROR, GEARS_PHASE_IMAGE_NAME, "image-name", "GetModuleFileNameW", 1,
             HRESULT_FROM_WIN32(GetLastError()), NULL);
    if (!otest_base_name_is(image8, AGXW_AGREE_GEARS_IMAGE)) {
        msg_copy(image8, strlen(image8));
        fail(OTEST_SETUP_ERROR, GEARS_PHASE_IMAGE_NAME, "image-name", NULL, 0, S_OK, g_msg);
    }
}

/* The off-screen test's refusal, by its own functions: every name present at
 * start that begins with a refused prefix, all of them into the result.
 * Called once, before the device: the DLL sets its own variable inside the
 * process afterwards. Values never read. */
static void
check_environment(void)
{
    WCHAR *block = GetEnvironmentStringsW();
    char name[300];
    struct gears_result r;

    otest_namelist_init(&g_env);
    if (block == NULL)
        fail(OTEST_SETUP_ERROR, GEARS_PHASE_ENV, "environment", "GetEnvironmentStringsW", 1,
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
    gears_result_init(&r, OTEST_SETUP_ERROR, GEARS_PHASE_ENV);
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
                                         L"dxvk_d3d11.dll", L"dxvk_dxgi.dll", L"vulkan-1.dll", L"vulkan_asahi.dll"};

    for (size_t i = 0; i < sizeof names / sizeof names[0]; i++)
        if (GetModuleHandleW(names[i]) != NULL) {
            to_utf8(names[i], g_msg, sizeof g_msg);
            fail(OTEST_SETUP_ERROR, GEARS_PHASE_LOAD, "preloaded", NULL, 0, S_OK, g_msg);
        }
}

static HMODULE g_gdi32, g_dxgi, g_d3d11, g_compiler;
static pfn_kmt_open g_kmt_open;
static pfn_kmt_query g_kmt_query;
static pfn_kmt_close g_kmt_close;
static pfn_create_factory1 g_create_factory1;
static PFN_D3D11_CREATE_DEVICE g_create_device;
static pD3DCompile g_compile;
static enum gears_compiler_status g_compiler_status = GEARS_COMPILER_DLL_ABSENT;
static HRESULT g_compiler_hr = S_OK;

/* <System32>\name by full path; the loaded module's own path checked.
 * When required == 0 (d3dcompiler_47.dll), a NULL load records *err_out and
 * returns NULL for the shader fallback; a wrong module path always fails 50. */
static HMODULE
load_one_opt(const WCHAR *name, int required, HRESULT *err_out)
{
    static WCHAR path[2 * SYS_W], got[2 * SYS_W];
    static char path8[6 * SYS_W], got8[6 * SYS_W];
    size_t s, n = wcslen(name);
    HMODULE h;
    DWORD len;

    if (err_out != NULL)
        *err_out = S_OK;
    if (g_sys[0] == L'\0') {
        UINT k = GetSystemDirectoryW(g_sys, SYS_W);
        if (k == 0 || k >= SYS_W || !to_utf8(g_sys, g_sys8, sizeof g_sys8))
            fail(OTEST_SETUP_ERROR, GEARS_PHASE_LOAD, "load-failed", "GetSystemDirectoryW", 1,
                 HRESULT_FROM_WIN32(GetLastError()), NULL);
    }
    s = wcslen(g_sys);
    if (s + 1u + n + 1u > 2u * SYS_W)
        fail(OTEST_SETUP_ERROR, GEARS_PHASE_LOAD, "load-failed", NULL, 0, S_OK, "System32 path too long");
    memcpy(path, g_sys, s * sizeof(WCHAR));
    path[s] = L'\\';
    memcpy(path + s + 1u, name, (n + 1u) * sizeof(WCHAR));
    to_utf8(path, path8, sizeof path8);
    h = LoadLibraryExW(path, NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (h == NULL) {
        HRESULT hr = HRESULT_FROM_WIN32(GetLastError());
        if (!required) {
            if (err_out != NULL)
                *err_out = hr;
            return NULL;
        }
        fail(OTEST_SETUP_ERROR, GEARS_PHASE_LOAD, "load-failed", "LoadLibraryExW", 1, hr, path8);
    }
    len = GetModuleFileNameW(h, got, 2u * SYS_W);
    if (len == 0 || len >= 2u * SYS_W || !to_utf8(got, got8, sizeof got8) || !otest_path_equal(path8, got8))
        fail(OTEST_SETUP_ERROR, GEARS_PHASE_LOAD, "module-path", NULL, 0, S_OK, got8);
    return h;
}

static HMODULE
load_one(const WCHAR *name)
{
    return load_one_opt(name, 1, NULL);
}

HMODULE
gears_win_load(const WCHAR *name)
{
    return load_one(name);
}

static FARPROC
export_of(HMODULE h, const char *name)
{
    FARPROC f = GetProcAddress(h, name);

    if (f == NULL)
        fail(OTEST_SETUP_ERROR, GEARS_PHASE_LOAD, "missing-export", NULL, 0, S_OK, name);
    return f;
}

FARPROC
gears_win_export(HMODULE h, const char *name)
{
    return export_of(h, name);
}

static void
load_system(void)
{
    g_gdi32 = load_one(L"gdi32.dll");
    g_dxgi = load_one(L"dxgi.dll");
    g_d3d11 = load_one(L"d3d11.dll");
    g_kmt_open = (pfn_kmt_open)(void *)export_of(g_gdi32, "D3DKMTOpenAdapterFromLuid");
    g_kmt_query = (pfn_kmt_query)(void *)export_of(g_gdi32, "D3DKMTQueryAdapterInfo");
    g_kmt_close = (pfn_kmt_close)(void *)export_of(g_gdi32, "D3DKMTCloseAdapter");
    g_create_factory1 = (pfn_create_factory1)(void *)export_of(g_dxgi, "CreateDXGIFactory1");
    g_create_device = (PFN_D3D11_CREATE_DEVICE)(void *)export_of(g_d3d11, "D3D11CreateDevice");
    /* Optional compiler DLL (row 61): absent or missing D3DCompile falls back to hand-assembled SM5. */
    g_compiler = load_one_opt(L"d3dcompiler_47.dll", 0, &g_compiler_hr);
    if (g_compiler == NULL) {
        g_compiler_status = GEARS_COMPILER_DLL_ABSENT;
        g_compile = NULL;
    } else {
        g_compile = (pD3DCompile)(void *)GetProcAddress(g_compiler, "D3DCompile");
        g_compiler_status = g_compile != NULL ? GEARS_COMPILER_OK : GEARS_COMPILER_MISSING_EXPORT;
    }
}

static void
try_compile(const char *entry, const char *profile, ID3DBlob **blob_out, HRESULT *hr_out, char *err_buf,
            size_t err_cap)
{
    ID3DBlob *code = NULL, *errors = NULL;
    HRESULT hr;

    *blob_out = NULL;
    *hr_out = S_OK;
    if (err_cap)
        err_buf[0] = '\0';
    if (g_compiler_status != GEARS_COMPILER_OK || g_compile == NULL)
        return;
    hr = g_compile(gears_hlsl, strlen(gears_hlsl), "aurora-gears-test.hlsl", NULL, NULL, entry, profile, 0, 0, &code,
                   &errors);
    *hr_out = hr;
    if (errors != NULL) {
        const char *p = (const char *)ID3D10Blob_GetBufferPointer(errors);
        size_t n = ID3D10Blob_GetBufferSize(errors);
        if (p != NULL && err_cap > 1u) {
            size_t copy = n < err_cap - 1u ? n : err_cap - 1u;
            size_t i;
            for (i = 0; i < copy && p[i] != '\0'; i++)
                err_buf[i] = p[i];
            err_buf[i] = '\0';
        }
        ID3D10Blob_Release(errors);
    }
    if (SUCCEEDED(hr) && code != NULL)
        *blob_out = code;
    else if (code != NULL)
        ID3D10Blob_Release(code);
}

/* First form: embedded HLSL compiled by System32 d3dcompiler_47.dll; fallback:
 * hand-assembled SM5 containers only when the DLL is absent or compile fails
 * (rows 22-26, 61-65). */
static void
build_shaders(void)
{
    static char vs_err[GEARS_MESSAGE_MAX + 8], ps_err[GEARS_MESSAGE_MAX + 8];
    struct gears_shader_in vi, pi;
    struct gears_shader_choice vc, pc;
    HRESULT vs_hr = S_OK, ps_hr = S_OK;
    size_t vs_fb_n, ps_fb_n;

    try_compile(gears_hlsl_vs_entry, gears_hlsl_vs_profile, &g_vs_blob, &vs_hr, vs_err, sizeof vs_err);
    try_compile(gears_hlsl_ps_entry, gears_hlsl_ps_profile, &g_ps_blob, &ps_hr, ps_err, sizeof ps_err);
    vs_fb_n = gears_dxbc_vs(g_vs_fallback, sizeof g_vs_fallback);
    ps_fb_n = gears_dxbc_ps(g_ps_fallback, sizeof g_ps_fallback);

    memset(&vi, 0, sizeof vi);
    vi.program_type = GEARS_DXBC_VS;
    vi.compiler = g_compiler_status;
    vi.compiler_hr = (uint32_t)g_compiler_hr;
    vi.compile_hr = (uint32_t)vs_hr;
    vi.compiled = g_vs_blob != NULL ? (const uint8_t *)ID3D10Blob_GetBufferPointer(g_vs_blob) : NULL;
    vi.compiled_len = g_vs_blob != NULL ? ID3D10Blob_GetBufferSize(g_vs_blob) : 0;
    vi.compile_err = vs_err[0] ? vs_err : NULL;
    vi.fallback = g_vs_fallback;
    vi.fallback_len = vs_fb_n;

    memset(&pi, 0, sizeof pi);
    pi.program_type = GEARS_DXBC_PS;
    pi.compiler = g_compiler_status;
    pi.compiler_hr = (uint32_t)g_compiler_hr;
    pi.compile_hr = (uint32_t)ps_hr;
    pi.compiled = g_ps_blob != NULL ? (const uint8_t *)ID3D10Blob_GetBufferPointer(g_ps_blob) : NULL;
    pi.compiled_len = g_ps_blob != NULL ? ID3D10Blob_GetBufferSize(g_ps_blob) : 0;
    pi.compile_err = ps_err[0] ? ps_err : NULL;
    pi.fallback = g_ps_fallback;
    pi.fallback_len = ps_fb_n;

    if (gears_shader_choose(&vi, &vc) != GEARS_CHOOSE_OK) {
        if (vc.status == GEARS_CHOOSE_LAYOUT_ERROR) {
            g_msg[0] = '\0';
            msg_add("compiled vertex shader (hash ");
            if (vc.have_hash)
                msg_add_hash(vc.hash);
            msg_add(") input signature does not match input layout: ");
            msg_add(vc.detail ? vc.detail : "mismatch");
            fail(OTEST_SETUP_ERROR, GEARS_PHASE_SHADERS, vc.cause, NULL, 0, S_OK, g_msg);
        }
        if (vc.status == GEARS_CHOOSE_BOTH_FAILED)
            fail(OTEST_SETUP_ERROR, GEARS_PHASE_SHADERS, vc.cause, NULL, 0, S_OK, vc.detail);
        fail(OTEST_SETUP_ERROR, GEARS_PHASE_SHADERS, "shader-container", NULL, 0, S_OK, vc.detail);
    }
    if (gears_shader_choose(&pi, &pc) != GEARS_CHOOSE_OK)
        fail(OTEST_SETUP_ERROR, GEARS_PHASE_SHADERS, pc.cause ? pc.cause : "shader-container", NULL, 0, S_OK,
             pc.detail);

    g_vs_bytes = vc.bytes;
    g_vs_n = vc.len;
    g_ps_bytes = pc.bytes;
    g_ps_n = pc.len;
    g_vs_form = vc.form;
    g_ps_form = pc.form;
    memcpy(g_vs_hash, vc.hash, 16);
    memcpy(g_ps_hash, pc.hash, 16);
    gears_shader_finding_format(&vc, &pc, &vi, &pi, g_shader_finding, sizeof g_shader_finding);
    atomic_store(&g_have_shaders, 1);
    if (g_interactive && g_shader_finding[0] != '\0')
        gears_win_say(g_shader_finding);
}

/* The KMT DX11 user-mode driver path of the adapter with this LUID, UTF-8. */
static int
kmt_umd_path(LUID luid, char *out8, size_t cap)
{
    kmt_open o;
    kmt_umd name;
    kmt_query q;
    kmt_close c;
    LONG status;

    memset(&o, 0, sizeof o);
    o.AdapterLuid = luid;
    if (g_kmt_open(&o) != 0 || o.hAdapter == 0)
        return 0;
    memset(&name, 0, sizeof name);
    name.Version = KMTUMDVERSION_DX11;
    memset(&q, 0, sizeof q);
    q.hAdapter = o.hAdapter;
    q.Type = KMTQAITYPE_UMDRIVERNAME;
    q.pPrivateDriverData = &name;
    q.PrivateDriverDataSize = sizeof name;
    status = g_kmt_query(&q);
    c.hAdapter = o.hAdapter;
    g_kmt_close(&c);
    if (status != 0 || name.Version != KMTUMDVERSION_DX11 || wmemchr(name.UmdFileName, L'\0', MAX_PATH) == NULL)
        return 0;
    return to_utf8(name.UmdFileName, out8, cap);
}

/* The one adapter whose KMT DX11 user-mode driver is ours (the off-screen
 * test's rule, by its functions). */
static IDXGIAdapter1 *
choose_adapter(void)
{
    static char umd8[3 * MAX_PATH + 8];
    IDXGIFactory1 *factory = NULL;
    IDXGIAdapter1 *chosen = NULL;
    unsigned ours = 0, seen = 0, software = 0, kmt_failed = 0;
    HRESULT hr = g_create_factory1(&IID_IDXGIFactory1, (void **)&factory);

    if (FAILED(hr) || factory == NULL)
        fail(OTEST_NO_DEVICE, GEARS_PHASE_ADAPTER, "factory", "CreateDXGIFactory1", 1, hr, NULL);
    for (UINT i = 0; i < 16u; i++) {
        IDXGIAdapter1 *a = NULL;
        DXGI_ADAPTER_DESC1 d;

        hr = IDXGIFactory1_EnumAdapters1(factory, i, &a);
        if (hr == DXGI_ERROR_NOT_FOUND)
            break;
        if (hr != S_OK || a == NULL)
            fail(OTEST_NO_DEVICE, GEARS_PHASE_ADAPTER, "enum-failed", "EnumAdapters1", 1, hr, NULL);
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
        fail(OTEST_NO_DEVICE, GEARS_PHASE_ADAPTER, otest_adapter_verdict(ours), NULL, 0, S_OK, g_msg);
    }
    atomic_store(&g_have_luid, 1);
    atomic_store(&g_have_dll, 1);
    return chosen;
}

/* The chosen adapter, our DLL from the kernel's path (the off-screen test's checks). */
static void
check_identity(ID3D11Device *dev)
{
    static WCHAR loaded[2 * MAX_PATH];
    static char loaded8[6 * MAX_PATH];
    IDXGIDevice *dxgi_dev = NULL;
    IDXGIAdapter *actual = NULL;
    DXGI_ADAPTER_DESC desc;
    HMODULE umd;
    HRESULT hr;
    DWORD n;

    g_msg[0] = '\0';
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
    if (n == 0 || n >= 2 * MAX_PATH || !to_utf8(loaded, loaded8, sizeof loaded8) || !otest_path_equal(loaded8, g_dll)) {
        msg_copy(loaded8, strlen(loaded8));
        fail_identity("dll-path-differs", NULL, S_OK);
    }
}

/* What both modes draw with: the shaders, the input layout, the meshes, a
 * constant buffer a gear, no culling, depth test LESS. */
static void
create_shared(struct gears_chain *c, const struct gears_scene *s)
{
    ID3D11Device *dev = c->dev;
    const D3D11_INPUT_ELEMENT_DESC el[2] = {
        {gears_sem_position, 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0},
        {gears_sem_normal, 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 12, D3D11_INPUT_PER_VERTEX_DATA, 0},
    };
    D3D11_BUFFER_DESC bd;
    D3D11_SUBRESOURCE_DATA init;
    D3D11_RASTERIZER_DESC rd;
    D3D11_DEPTH_STENCIL_DESC dd;
    UINT total = 0;
    HRESULT hr;

    /* GEARS-DEVICE-SECTION-BEGIN (to the end of wmain's frames): every failing
     * device call goes to fail_dev() or shader_fail(). */
    phase(GEARS_PHASE_RESOURCES);
    hr = ID3D11Device_CreateVertexShader(dev, g_vs_bytes, g_vs_n, NULL, &c->vs);
    if (FAILED(hr) || c->vs == NULL) shader_fail(GEARS_CALL_VS, hr, c->vs != NULL);
    hr = ID3D11Device_CreatePixelShader(dev, g_ps_bytes, g_ps_n, NULL, &c->ps);
    if (FAILED(hr) || c->ps == NULL) shader_fail(GEARS_CALL_PS, hr, c->ps != NULL);
    hr = ID3D11Device_CreateInputLayout(dev, el, 2, g_vs_bytes, g_vs_n, &c->layout);
    if (FAILED(hr) || c->layout == NULL) shader_fail(GEARS_CALL_LAYOUT, hr, c->layout != NULL);
    for (int g = 0; g < GEARS_NGEAR; g++) {
        c->first[g] = total;
        c->count[g] = gears_mesh(s, g, g_mesh + (size_t)total * GEARS_VERTEX_FLOATS, GEARS_MESH_MAX);
        if (c->count[g] == 0)
            fail(OTEST_SETUP_ERROR, GEARS_PHASE_RESOURCES, "mesh", NULL, 0, S_OK, "a gear's mesh does not fit");
        total += c->count[g];
    }
    memset(&bd, 0, sizeof bd);
    bd.ByteWidth = total * GEARS_VERTEX_FLOATS * (UINT)sizeof(float);
    bd.Usage = D3D11_USAGE_IMMUTABLE;
    bd.BindFlags = D3D11_BIND_VERTEX_BUFFER;
    memset(&init, 0, sizeof init);
    init.pSysMem = g_mesh;
    hr = ID3D11Device_CreateBuffer(dev, &bd, &init, &c->vb);
    if (FAILED(hr)) fail_dev(GEARS_PHASE_RESOURCES, "CreateBuffer(vertices)", hr);
    memset(&bd, 0, sizeof bd);
    bd.ByteWidth = GEARS_CB_FLOATS * (UINT)sizeof(float);
    bd.Usage = D3D11_USAGE_DEFAULT;
    bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    for (int g = 0; g < GEARS_NGEAR; g++) {
        hr = ID3D11Device_CreateBuffer(dev, &bd, NULL, &c->cb[g]);
        if (FAILED(hr)) fail_dev(GEARS_PHASE_RESOURCES, "CreateBuffer(constants)", hr);
    }
    memset(&rd, 0, sizeof rd);
    rd.FillMode = D3D11_FILL_SOLID;
    rd.CullMode = D3D11_CULL_NONE; /* no winding convention to get wrong; depth hides the backs */
    rd.DepthClipEnable = TRUE;
    hr = ID3D11Device_CreateRasterizerState(dev, &rd, &c->rs);
    if (FAILED(hr)) fail_dev(GEARS_PHASE_RESOURCES, "CreateRasterizerState", hr);
    memset(&dd, 0, sizeof dd);
    dd.DepthEnable = TRUE;
    dd.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL;
    dd.DepthFunc = D3D11_COMPARISON_LESS;
    hr = ID3D11Device_CreateDepthStencilState(dev, &dd, &c->ds);
    if (FAILED(hr)) fail_dev(GEARS_PHASE_RESOURCES, "CreateDepthStencilState", hr);
}

/* The image name .. the device's identity, then the shared resources. */
static void
setup_chain(struct gears_chain *c, const struct gears_scene *s)
{
    D3D_FEATURE_LEVEL want = D3D_FEATURE_LEVEL_11_0, got = (D3D_FEATURE_LEVEL)0;
    HRESULT hr;

    phase(GEARS_PHASE_IMAGE_NAME);
    check_image_name();
    phase(GEARS_PHASE_ENV);
    check_environment();
    phase(GEARS_PHASE_LOAD);
    check_not_preloaded();
    load_system();
    phase(GEARS_PHASE_SHADERS);
    build_shaders();
    phase(GEARS_PHASE_ADAPTER);
    c->adapter = choose_adapter();
    phase(GEARS_PHASE_DEVICE);
    hr = g_create_device((IDXGIAdapter *)c->adapter, D3D_DRIVER_TYPE_UNKNOWN, NULL, 0, &want, 1, D3D11_SDK_VERSION,
                         &c->dev, &got, &c->ctx);
    if (hr != S_OK)
        fail(OTEST_NO_DEVICE, GEARS_PHASE_DEVICE, "create-failed", "D3D11CreateDevice", 1, hr, NULL);
    if (c->dev == NULL || c->ctx == NULL || got != D3D_FEATURE_LEVEL_11_0)
        fail(OTEST_NO_DEVICE, GEARS_PHASE_DEVICE, "feature-level", NULL, 0, S_OK, NULL);
    g_dev = c->dev;
    install_crash_handlers(); /* in case a DLL of the chain replaced them */
    phase(GEARS_PHASE_IDENTITY);
    check_identity(c->dev);
    create_shared(c, s);
}

void
gears_win_chain(struct gears_chain *c, const struct gears_scene *s)
{
    setup_chain(c, s);
}

void
gears_win_draw(struct gears_chain *c, const struct gears_scene *s, double driver, ID3D11RenderTargetView *rtv,
               ID3D11DepthStencilView *dsv, UINT w, UINT h)
{
    static const int order[GEARS_NGEAR] = {GEARS_B, GEARS_C, GEARS_A}; /* A last: without depth it would cover C */
    const float clear[4] = {s->cls[GC_BG][0] / 255.0f, s->cls[GC_BG][1] / 255.0f, s->cls[GC_BG][2] / 255.0f, 1.0f};
    const UINT stride = GEARS_VERTEX_FLOATS * (UINT)sizeof(float), offset = 0;
    D3D11_VIEWPORT vp;
    ID3D11DeviceContext *ctx = c->ctx;

    ID3D11DeviceContext_ClearRenderTargetView(ctx, rtv, clear);
    ID3D11DeviceContext_ClearDepthStencilView(ctx, dsv, D3D11_CLEAR_DEPTH, 1.0f, 0);
    ID3D11DeviceContext_OMSetRenderTargets(ctx, 1, &rtv, dsv);
    ID3D11DeviceContext_OMSetDepthStencilState(ctx, c->ds, 0);
    ID3D11DeviceContext_RSSetState(ctx, c->rs);
    memset(&vp, 0, sizeof vp);
    vp.Width = (float)w;
    vp.Height = (float)h;
    vp.MaxDepth = 1.0f;
    ID3D11DeviceContext_RSSetViewports(ctx, 1, &vp);
    ID3D11DeviceContext_IASetInputLayout(ctx, c->layout);
    ID3D11DeviceContext_IASetVertexBuffers(ctx, 0, 1, &c->vb, &stride, &offset);
    ID3D11DeviceContext_IASetPrimitiveTopology(ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ID3D11DeviceContext_VSSetShader(ctx, c->vs, NULL, 0);
    ID3D11DeviceContext_PSSetShader(ctx, c->ps, NULL, 0);
    for (int i = 0; i < GEARS_NGEAR; i++) {
        int g = order[i];
        float cb[GEARS_CB_FLOATS];
        gears_constants(s, g, driver, cb);
        ID3D11DeviceContext_UpdateSubresource(ctx, (ID3D11Resource *)c->cb[g], 0, NULL, cb, 0, 0);
        ID3D11DeviceContext_VSSetConstantBuffers(ctx, 0, 1, &c->cb[g]);
        ID3D11DeviceContext_Draw(ctx, c->count[g], c->first[g]);
    }
}

/* ---------------------------------------------------------------- one frame through the chain */

static uint64_t g_wait_total; /* ms spent in the polled waits */

/* An off-screen target, its depth buffer and its staging copy: private
 * resources (MiscFlags 0, no present binding: row 57). */
static void
make_target(struct gears_chain *c, struct gears_target *t, UINT w, UINT h)
{
    D3D11_TEXTURE2D_DESC td;
    HRESULT hr;

    memset(t, 0, sizeof *t);
    t->w = w;
    t->h = h;
    memset(&td, 0, sizeof td);
    td.Width = w;
    td.Height = h;
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_RENDER_TARGET;
    hr = ID3D11Device_CreateTexture2D(c->dev, &td, NULL, &t->tex);
    if (FAILED(hr)) fail_dev(GEARS_PHASE_RESOURCES, "CreateTexture2D(target)", hr);
    hr = ID3D11Device_CreateRenderTargetView(c->dev, (ID3D11Resource *)t->tex, NULL, &t->rtv);
    if (FAILED(hr)) fail_dev(GEARS_PHASE_RESOURCES, "CreateRenderTargetView", hr);
    td.Format = DXGI_FORMAT_D32_FLOAT;
    td.BindFlags = D3D11_BIND_DEPTH_STENCIL;
    hr = ID3D11Device_CreateTexture2D(c->dev, &td, NULL, &t->depth);
    if (FAILED(hr)) fail_dev(GEARS_PHASE_RESOURCES, "CreateTexture2D(depth)", hr);
    hr = ID3D11Device_CreateDepthStencilView(c->dev, (ID3D11Resource *)t->depth, NULL, &t->dsv);
    if (FAILED(hr)) fail_dev(GEARS_PHASE_RESOURCES, "CreateDepthStencilView", hr);
    td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    td.Usage = D3D11_USAGE_STAGING;
    td.BindFlags = 0;
    td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    hr = ID3D11Device_CreateTexture2D(c->dev, &td, NULL, &t->stage);
    if (FAILED(hr)) fail_dev(GEARS_PHASE_RESOURCES, "CreateTexture2D(staging)", hr);
    hr = ID3D11Device_GetDeviceRemovedReason(c->dev);
    if (FAILED(hr)) fail_dev(GEARS_PHASE_RESOURCES, "GetDeviceRemovedReason", hr);
}

/* One frame: draw into the target, copy it to the staging texture, flush,
 * poll Map (DO_NOT_WAIT) up to the deadline. Returns with the staging copy
 * mapped; every other end finishes with the shared codes (rows 7-9). */
static void
frame_through(struct gears_chain *c, struct gears_target *t, const struct gears_scene *s, double driver,
              uint64_t deadline, uint32_t frame, D3D11_MAPPED_SUBRESOURCE *map, HRESULT *removed_out)
{
    struct gears_result r;
    enum otest_poll poll;
    uint64_t wait_start;
    HRESULT hr, removed;

    phase(GEARS_PHASE_DRAW);
    gears_win_draw(c, s, driver, t->rtv, t->dsv, t->w, t->h);
    ID3D11DeviceContext_CopyResource(c->ctx, (ID3D11Resource *)t->stage, (ID3D11Resource *)t->tex);
    hr = ID3D11Device_GetDeviceRemovedReason(c->dev);
    if (FAILED(hr)) fail_dev(GEARS_PHASE_DRAW, "GetDeviceRemovedReason", hr);
    phase(GEARS_PHASE_FLUSH);
    g_flushed = 1;
    ID3D11DeviceContext_Flush(c->ctx);
    hr = ID3D11Device_GetDeviceRemovedReason(c->dev);
    if (FAILED(hr)) fail_dev(GEARS_PHASE_FLUSH, "GetDeviceRemovedReason", hr);
    phase(GEARS_PHASE_WAIT);
    wait_start = elapsed_ms();
    for (;;) {
        memset(map, 0, sizeof *map);
        hr = ID3D11DeviceContext_Map(c->ctx, (ID3D11Resource *)t->stage, 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, map);
        removed = ID3D11Device_GetDeviceRemovedReason(c->dev);
        poll = otest_classify_poll((uint32_t)hr, (uint32_t)removed, elapsed_ms(), deadline);
        if (poll != OTEST_POLL_AGAIN)
            break;
        Sleep(1);
    }
    g_wait_total += elapsed_ms() - wait_start;
    if (poll != OTEST_POLL_DONE) {
        if (SUCCEEDED(hr))
            ID3D11DeviceContext_Unmap(c->ctx, (ID3D11Resource *)t->stage, 0);
        /* 20 or 24 (lost, with its reason), 23 no completion, 21 map error */
        gears_result_init(&r, otest_wait_outcome(poll, (uint32_t)hr, (uint32_t)removed), GEARS_PHASE_WAIT);
        r.cause = poll == OTEST_POLL_LOST ? otest_lost_cause((uint32_t)hr, (uint32_t)removed) : NULL;
        r.call = "Map";
        r.have_hr = 1;
        r.hr = (uint32_t)hr;
        r.have_removed = 1;
        r.removed = (uint32_t)removed;
        r.have_wait = 1;
        r.wait_ms = g_wait_total;
        g_msg[0] = '\0';
        msg_add("at frame ");
        msg_add_u32(frame);
        if (poll == OTEST_POLL_NO_COMPLETION)
            msg_add(": no Map completion within the wait limit while the device is alive");
        r.message = g_msg;
        finish(&r);
    }
    *removed_out = removed;
}

void
gears_win_target(struct gears_chain *c, struct gears_target *t, UINT w, UINT h)
{
    make_target(c, t, w, h);
}

/* Mode 3: one frame read back into the DIB's pixels (row 53). */
void
gears_win_frame_dib(struct gears_chain *c, struct gears_target *t, const struct gears_scene *s, double driver,
                    uint8_t *dib, size_t cap)
{
    static uint32_t frame;
    D3D11_MAPPED_SUBRESOURCE map;
    HRESULT removed;
    size_t n = 0;

    frame_through(c, t, s, driver, elapsed_ms() + GEARS_GDI_FRAME_WAIT_MS, frame++, &map, &removed);
    if (map.pData != NULL)
        n = gears_dib_convert((const uint8_t *)map.pData, t->w, t->h, map.RowPitch, dib, cap);
    ID3D11DeviceContext_Unmap(c->ctx, (ID3D11Resource *)t->stage, 0);
    if (n == 0)
        fail(OTEST_READBACK_DIFFERS, GEARS_PHASE_WAIT, map.pData == NULL ? "no-data" : "row-pitch", NULL, 0, S_OK,
             "the mapping cannot hold the frame");
}

/* ---------------------------------------------------------------- mode 1's frames */

static struct gears_scene g_scene;
static uint8_t g_store[GEARS_STEPS + 1u][GEARS_ROW_BYTES * GEARS_H]; /* frames k-8 .. k, packed */
static uint8_t g_bad_frame[GEARS_ROW_BYTES * GEARS_H];
static uint8_t g_bmp[54u + 3u * GEARS_W * GEARS_H];
_Static_assert(sizeof g_bmp >= 54u + ((3u * GEARS_W + 3u) & ~3u) * GEARS_H, "the image fits");

/* A record is complete before its count is published (row 49). */
static void
publish_record(uint32_t k, const struct gears_rec *rec)
{
    g_recs[k] = *rec;
    atomic_store(&g_recs_done, k + 1u);
}

static uint64_t
qpc_us(LARGE_INTEGER from, LARGE_INTEGER to, LARGE_INTEGER freq)
{
    return freq.QuadPart > 0 ? (uint64_t)((to.QuadPart - from.QuadPart) * 1000000 / freq.QuadPart) : 0;
}

/* ---------------------------------------------------------------- main */

static char g_argbuf[GEARS_ARGC_MAX][4096];
static char *g_argv8[GEARS_ARGC_MAX + 1];

int
wmain(int argc, wchar_t **wargv)
{
    struct gears_args a;
    const char *why = NULL;
    struct gears_chain c;
    struct gears_target t;
    D3D11_MAPPED_SUBRESOURCE map;
    struct gears_result r;
    struct gears_verdict v, first_bad_verdict;
    struct gears_rec rec;
    enum gears_judge_status js;
    uint64_t deadline;
    uint32_t floors[GEARS_STEPS] = {0}, have_floor = 0, failed_frames = 0, bad_frame = 0;
    uint32_t period_pairs = 0, period_worst = 0, still_pairs = 0, still_failed = 0;
    int have_bad = 0;
    LARGE_INTEGER freq, t0, t1;
    HRESULT removed = S_OK;

    g_start = GetTickCount64();
    otest_claim_init(&g_claim);
    atomic_init(&g_phase, GEARS_PHASE_ARGS);
    atomic_init(&g_crash_tid, 0);
    atomic_init(&g_have_dll, 0);
    atomic_init(&g_have_luid, 0);
    atomic_init(&g_have_session, 0);
    atomic_init(&g_have_shaders, 0);
    atomic_init(&g_have_run, 0);
    atomic_init(&g_recs_done, 0);
    install_crash_handlers();
    read_session();

    /* ---- args: UTF-8 copies for the core; the wide --out for the files ---- */
    phase(GEARS_PHASE_ARGS);
    gears_win_argc = argc;
    for (int i = 0; i < argc && i < GEARS_ARGC_MAX; i++) {
        if (!to_utf8(wargv[i], g_argbuf[i], sizeof g_argbuf[i])) {
            err("an argument is longer than 4095 bytes");
            fail(OTEST_SETUP_ERROR, GEARS_PHASE_ARGS, "arguments", NULL, 0, S_OK, NULL);
        }
        g_argv8[i] = g_argbuf[i];
    }
    if (gears_parse_args(argc, g_argv8, &a, &why) == 0 && (a.mode == GEARS_MODE_WINDOW || a.mode == GEARS_MODE_GDI))
        gears_run_window(a.mode); /* modes 2 and 3: window.c, never returns; refused in the agent's conditions */
    if (why != NULL || a.out_index == 0) {
        err(why ? why : "bad arguments");
        err("usage: " AGXW_AGREE_GEARS_IMAGE " --out <new folder> [--frames 9..1000] [--timeout-ms 1000..600000]");
    }
    if (a.out_index != 0)
        set_paths(wargv[a.out_index]);
    g_timeout_ms = a.timeout_ms; /* the default when the arguments are bad */
    g_frames_asked = a.frames;

    /* ---- the watchdog first: before any file is written or DLL loaded ---- */
    start_watchdog();
    if (why != NULL)
        fail(OTEST_SETUP_ERROR, GEARS_PHASE_ARGS, "arguments", NULL, 0, S_OK, why);
    phase(GEARS_PHASE_OUTPUT);
    prepare_output();

    gears_scene_init(&g_scene, GEARS_MODE_OFFSCREEN, GEARS_W, GEARS_H);
    memset(&c, 0, sizeof c);
    memset(&first_bad_verdict, 0, sizeof first_bad_verdict);
    setup_chain(&c, &g_scene);
    atomic_store(&g_have_run, 1);
    make_target(&c, &t, GEARS_W, GEARS_H);

    QueryPerformanceFrequency(&freq);
    deadline = otest_wait_deadline_ms(g_timeout_ms);
    for (uint32_t k = 0; k < g_frames_asked; k++) {
        uint8_t *cur = g_store[k % (GEARS_STEPS + 1u)];

        if (elapsed_ms() >= deadline) {
            gears_result_init(&r, OTEST_NO_COMPLETION, GEARS_PHASE_DRAW);
            r.cause = "frames-not-done";
            r.message = "the frames did not all complete within the wait limit while the device is alive";
            finish(&r);
        }
        /* ---- one frame: draw, copy, flush, poll Map ---- */
        QueryPerformanceCounter(&t0);
        frame_through(&c, &t, &g_scene, gears_driver_angle(k), deadline, k, &map, &removed);
        QueryPerformanceCounter(&t1);

        /* ---- the judge (gears_core.c), then the frame kept for the cross-frame checks ---- */
        phase(GEARS_PHASE_JUDGE);
        js = gears_judge_frame(&g_scene, k, (const uint8_t *)map.pData, map.RowPitch, &v);
        if (js != GEARS_JUDGED) {
            ID3D11DeviceContext_Unmap(c.ctx, (ID3D11Resource *)t.stage, 0);
            gears_result_init(&r, OTEST_READBACK_DIFFERS, GEARS_PHASE_JUDGE);
            r.cause = js == GEARS_NO_DATA ? "no-data" : "row-pitch";
            g_msg[0] = '\0';
            msg_add("at frame ");
            msg_add_u32(k);
            msg_add(", row pitch ");
            msg_add_u32(map.RowPitch);
            r.message = g_msg;
            r.have_removed = 1;
            r.removed = (uint32_t)removed;
            finish(&r);
        }
        memset(&rec, 0, sizeof rec);
        rec.frame = k;
        rec.crc = gears_crc32((const uint8_t *)map.pData, GEARS_W, GEARS_H, map.RowPitch);
        for (uint32_t y = 0; y < GEARS_H; y++)
            memcpy(cur + y * GEARS_ROW_BYTES, (const uint8_t *)map.pData + (size_t)y * map.RowPitch, GEARS_ROW_BYTES);
        ID3D11DeviceContext_Unmap(c.ctx, (ID3D11Resource *)t.stage, 0);
        rec.us = (uint32_t)qpc_us(t0, t1, freq);
        rec.fails = v.fails;
        memcpy(rec.count, v.count, sizeof rec.count);
        memcpy(rec.ring_pm, v.ring_pm, sizeof rec.ring_pm);
        rec.period_differ = GEARS_NONE;
        rec.still_differ = GEARS_NONE;
        if (k >= 1) { /* consecutive frames must differ: a quarter of the analytic change at least */
            uint32_t slot = k % GEARS_STEPS;
            if (!(have_floor & (1u << slot))) {
                floors[slot] = gears_still_floor(&g_scene, k);
                have_floor |= 1u << slot;
            }
            rec.still_differ = gears_frame_differ(&g_scene, cur, GEARS_ROW_BYTES,
                                                  g_store[(k - 1u) % (GEARS_STEPS + 1u)], GEARS_ROW_BYTES);
            still_pairs++;
            if (rec.still_differ < floors[slot]) {
                rec.fails |= 1u << GJ_STILL;
                still_failed++;
            }
        }
        if (k >= GEARS_STEPS) { /* one tooth pitch later: the same frame */
            rec.period_differ = gears_frame_differ(&g_scene, cur, GEARS_ROW_BYTES,
                                                   g_store[(k - GEARS_STEPS) % (GEARS_STEPS + 1u)], GEARS_ROW_BYTES);
            period_pairs++;
            if (rec.period_differ > period_worst)
                period_worst = rec.period_differ;
            if (rec.period_differ > g_scene.period_limit)
                rec.fails |= 1u << GJ_PERIOD;
        }
        if (rec.fails != 0) {
            failed_frames++;
            if (!have_bad) {
                have_bad = 1;
                bad_frame = k;
                first_bad_verdict = v;
                memcpy(g_bad_frame, cur, sizeof g_bad_frame);
            }
        }
        publish_record(k, &rec);
    }
    /* GEARS-DEVICE-SECTION-END */

    /* ---- the result: images first (named only once in place), then the text ---- */
    gears_result_init(&r, failed_frames ? OTEST_READBACK_DIFFERS : OTEST_PASS, GEARS_PHASE_RESULT);
    r.have_removed = 1;
    r.removed = (uint32_t)removed;
    r.have_wait = 1;
    r.wait_ms = g_wait_total;
    r.have_period = 1;
    r.period_pairs = period_pairs;
    r.period_worst = period_worst;
    r.period_limit = g_scene.period_limit;
    r.still_pairs = still_pairs;
    r.still_failed = still_failed;
    if (have_bad) {
        r.cause = gears_judge_cause(&first_bad_verdict);
        r.have_first_fail = 1;
        r.first_fail_frame = bad_frame;
        r.first_fail_checks = g_recs[bad_frame].fails;
    }
    phase(GEARS_PHASE_IMAGE);
    g_msg[0] = '\0';
    {
        uint32_t last = g_frames_asked - 1u;
        size_t n = gears_bmp_encode(g_store[last % (GEARS_STEPS + 1u)], GEARS_W, GEARS_H, GEARS_ROW_BYTES, g_bmp,
                                    sizeof g_bmp);
        if (n != 0 && write_file(g_img_last_tmp, g_img_last, g_bmp, n)) {
            r.have_last_image = 1;
            r.last_image_frame = last;
        } else {
            msg_add("could not write last-frame.bmp; ");
        }
        if (have_bad) {
            n = gears_bmp_encode(g_bad_frame, GEARS_W, GEARS_H, GEARS_ROW_BYTES, g_bmp, sizeof g_bmp);
            if (n != 0 && write_file(g_img_bad_tmp, g_img_bad, g_bmp, n)) {
                r.have_bad_image = 1;
                r.bad_image_frame = bad_frame;
            } else {
                msg_add("could not write first-bad-frame.bmp");
            }
        }
    }
    if (g_msg[0] != '\0')
        r.message = g_msg;
    finish(&r);
}
