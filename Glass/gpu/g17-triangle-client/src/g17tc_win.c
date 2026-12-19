/* SPDX-License-Identifier: MIT */
/*
 * g17-triangle-client: drive one J813 (Apple M5, G17) render job through the
 * real WDDM path of AppleAgxWddm -- D3DKMT adapter, device, paging queue,
 * GPU-VA reservations, allocations mapped at the bundle's exact VAs, one
 * context, one ADM1 DMA buffer, one monitored fence -- then read the 256x256
 * output back and judge it against the Linux hardware output.
 *
 * CRT-free: own entry point, kernel32 + shell32 imports only; gdi32 (D3DKMT)
 * and cfgmgr32 (PnP) are loaded at run time. Every step is one JSON line on
 * stdout and is repeated in receipt.json. See FAILURE-MODEL.md and README.md.
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shellapi.h>
#include <string.h>

#include "g17tc_core.h"
#include "g17tc_kmt.h"
#include "g17tc_params.h"
#include "g17tc_sha256.h"

#define G17TC_VERSION "1"

enum {
    EXIT_PASS = G17TC_EXIT_PASS,
    EXIT_USAGE = G17TC_EXIT_USAGE,
    EXIT_INPUT = G17TC_EXIT_INPUT,
    EXIT_ADAPTER = G17TC_EXIT_ADAPTER,
    EXIT_SETUP = G17TC_EXIT_SETUP,
    EXIT_MEMORY = G17TC_EXIT_MEMORY,
    EXIT_SUBMIT = G17TC_EXIT_SUBMIT,
    EXIT_TIMEOUT = G17TC_EXIT_TIMEOUT,
    EXIT_WAIT = G17TC_EXIT_WAIT,
    EXIT_OUTPUT = G17TC_EXIT_OUTPUT,
    EXIT_WRITE = G17TC_EXIT_WRITE,
    EXIT_SELFTEST = G17TC_EXIT_SELFTEST,
    EXIT_NOT_BIT_EXACT = G17TC_EXIT_NOT_BIT_EXACT
};

static const uint8_t k_bundle_sha256[32] = { /* agxw_g17_triangle_bundle_sha256 */
    0x91, 0x5c, 0x3c, 0x1e, 0x1b, 0xf7, 0xc6, 0x79, 0xbd, 0x95, 0xf5, 0x52, 0xa1, 0xa6, 0xa4, 0x1d,
    0x4e, 0xba, 0x86, 0x04, 0x8a, 0x3a, 0x74, 0x6a, 0x2d, 0x3a, 0x2e, 0xcb, 0xb1, 0xaa, 0x70, 0x8c};
static const uint8_t k_linux_rgba_sha256[32] = { /* agxw_g17_triangle_rgba_sha256 */
    0xce, 0x4e, 0x52, 0x7e, 0x10, 0x2b, 0x5e, 0x2f, 0x3f, 0x05, 0x85, 0xa6, 0xc0, 0x45, 0xbc, 0x3e,
    0xca, 0x14, 0xe5, 0xd2, 0x25, 0xda, 0x0a, 0x8f, 0x3d, 0xc2, 0x4b, 0x53, 0xf8, 0xc6, 0x0a, 0x13};

/* ------------------------------------------------------------ D3DKMT table */

#define KMT_FN(name, arg) typedef kmt_status(WINAPI *pfn_##name)(arg);
KMT_FN(EnumAdapters2, struct kmt_enumadapters2 *)
KMT_FN(OpenAdapterFromLuid, struct kmt_openadapterfromluid *)
KMT_FN(OpenAdapterFromDeviceName, struct kmt_openadapterfromdevicename *)
KMT_FN(CloseAdapter, const struct kmt_closeadapter *)
KMT_FN(QueryAdapterInfo, struct kmt_queryadapterinfo *)
KMT_FN(CreateDevice, struct kmt_createdevice *)
KMT_FN(DestroyDevice, const struct kmt_destroydevice *)
KMT_FN(CreatePagingQueue, struct kmt_createpagingqueue *)
KMT_FN(DestroyPagingQueue, struct kmt_destroypagingqueue *)
KMT_FN(CreateAllocation2, struct kmt_createallocation *)
KMT_FN(DestroyAllocation2, const struct kmt_destroyallocation2 *)
KMT_FN(Lock2, struct kmt_lock2 *)
KMT_FN(Unlock2, const struct kmt_unlock2 *)
KMT_FN(MakeResident, struct kmt_makeresident *)
KMT_FN(ReserveGpuVirtualAddress, struct kmt_reservegpuva *)
KMT_FN(MapGpuVirtualAddress, struct kmt_mapgpuva *)
KMT_FN(FreeGpuVirtualAddress, const struct kmt_freegpuva *)
KMT_FN(CreateContextVirtual, struct kmt_createcontextvirtual *)
KMT_FN(DestroyContext, const struct kmt_destroycontext *)
KMT_FN(SubmitCommand, const struct kmt_submitcommand *)
KMT_FN(CreateSynchronizationObject2, struct kmt_createsyncobj2 *)
KMT_FN(DestroySynchronizationObject, const struct kmt_destroysyncobj *)
KMT_FN(SignalSynchronizationObjectFromGpu, const struct kmt_signalsyncfromgpu *)
KMT_FN(WaitForSynchronizationObjectFromCpu, const struct kmt_waitsyncfromcpu *)
/* --get-params only; resolved on its own so the K table (and the other modes'
 * load_d3dkmt step) stay as they were. */
KMT_FN(Escape, const struct kmt_escape *)

static struct {
    pfn_EnumAdapters2 EnumAdapters2;
    pfn_OpenAdapterFromLuid OpenAdapterFromLuid;
    pfn_OpenAdapterFromDeviceName OpenAdapterFromDeviceName;
    pfn_CloseAdapter CloseAdapter;
    pfn_QueryAdapterInfo QueryAdapterInfo;
    pfn_CreateDevice CreateDevice;
    pfn_DestroyDevice DestroyDevice;
    pfn_CreatePagingQueue CreatePagingQueue;
    pfn_DestroyPagingQueue DestroyPagingQueue;
    pfn_CreateAllocation2 CreateAllocation2;
    pfn_DestroyAllocation2 DestroyAllocation2;
    pfn_Lock2 Lock2;
    pfn_Unlock2 Unlock2;
    pfn_MakeResident MakeResident;
    pfn_ReserveGpuVirtualAddress ReserveGpuVirtualAddress;
    pfn_MapGpuVirtualAddress MapGpuVirtualAddress;
    pfn_FreeGpuVirtualAddress FreeGpuVirtualAddress;
    pfn_CreateContextVirtual CreateContextVirtual;
    pfn_DestroyContext DestroyContext;
    pfn_SubmitCommand SubmitCommand;
    pfn_CreateSynchronizationObject2 CreateSynchronizationObject2;
    pfn_DestroySynchronizationObject DestroySynchronizationObject;
    pfn_SignalSynchronizationObjectFromGpu SignalSynchronizationObjectFromGpu;
    pfn_WaitForSynchronizationObjectFromCpu WaitForSynchronizationObjectFromCpu;
} K;

typedef DWORD(WINAPI *pfn_CM_Get_Device_Interface_List_SizeW)(PULONG, LPGUID, const WCHAR *, ULONG);
typedef DWORD(WINAPI *pfn_CM_Get_Device_Interface_ListW)(LPGUID, const WCHAR *, WCHAR *, ULONG, ULONG);

/* ------------------------------------------------------------------ state */

struct alloc_state {
    kmt_handle handle;
    uint8_t *cpu;
    uint64_t alloc_bytes;
    uint64_t map_va;
    uint64_t map_bytes;
    uint64_t protection;
    uint64_t driver_protection;
    uint64_t mapped_va;
    kmt_status create_status, lock_status, map_status;
    int verified;
};

static struct {
    HANDLE stdout_handle;
    LARGE_INTEGER qpc_freq, qpc_start;
    uint32_t seq;
    char run_id[48];
    /* options */
    WCHAR bundle_path[1024];
    WCHAR out_dir[1024];
    WCHAR pnp_id[256];
    char description[256];
    uint32_t timeout_ms;
    uint32_t map_mode;
    uint32_t submit_version;
    uint32_t repeat; /* 1 = the single-job run, byte-identical receipt */
    uint64_t dma_va;
    int ro_as_rw, no_exec, dry_run, list_only;
    int get_params;    /* --get-params: identity + GET_PARAMS only */
    int triangle_opts; /* an option only the triangle run uses was given */
    int out_given;
    /* inputs */
    uint8_t *bundle_data;
    size_t bundle_size;
    struct agxw_g17_bundle bundle;
    uint8_t bundle_sha[32];
    uint8_t expected_upload_sha[32];
    /* D3DKMT objects */
    HMODULE gdi32;
    struct kmt_luid luid;
    char adapter_description[512];
    struct agxw_adapter_identity identity;
    int pnp_matched, description_matched;
    kmt_handle adapter, device, paging_queue, paging_fence, context, fence;
    const volatile uint64_t *paging_fence_cpu, *fence_cpu;
    HANDLE event;
    uint32_t reservations_made;
    uint32_t allocations_made;
    struct alloc_state dma;
    uint8_t dma_bytes[G17TC_DMA_BYTES];
    uint8_t dma_sha[32];
    uint32_t private_bytes, private_ranges;
    struct g17tc_advisory advisory;
    /* results */
    uint8_t upload_sha[32];
    int upload_ok;
    uint32_t precheck_a5_bytes;
    kmt_status submit_status, signal_status, wait_status;
    const char *wait_result;
    uint64_t wait_ms;
    uint64_t signal_value;
    uint64_t fence_value_after;
    uint8_t *rgba;
    int have_rgba;
    struct g17tc_output_class output;
    struct agxw_g17_triangle_check oracle;
    uint8_t rgba_sha[32];
    int matches_linux;
    int timed_out;
    int exit_code;
    const char *failure;
    const char *teardown;
    const char *fail_image; /* "triangle-fail.rgba" once written */
} G;

static struct alloc_state g_seg[G17TC_MAX_SEGMENTS];
static struct g17tc_plan g_plan;
static struct g17tc_repeat g_repeat;
static uint64_t g_private_storage[(sizeof(struct agxw_submit_private_v5) +
                                   2u * AGXW_MAX_READ_RANGES_PER_SUBMIT *
                                       sizeof(struct agxw_submit_read_range)) /
                                  8u];
static char g_line[16384];
static char g_steps_buf[1u << 20];
static char g_receipt_buf[1u << 21];
static struct g17tc_json L, STEPS;

/* ------------------------------------------------------------ utilities */

static void barrier_full(void)
{
#if defined(__aarch64__)
    __asm__ __volatile__("dsb sy" ::: "memory");
#else
    __sync_synchronize();
#endif
}

static void *xalloc(size_t n)
{
    return HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, n);
}

static void write_stdout(const char *s, size_t n)
{
    DWORD w;
    while (n != 0) {
        DWORD chunk = n > 0x10000u ? 0x10000u : (DWORD)n;
        if (!WriteFile(G.stdout_handle, s, chunk, &w, NULL) || w == 0)
            return;
        s += w, n -= w;
    }
}

static uint64_t elapsed_ms(void)
{
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    if (G.qpc_freq.QuadPart <= 0)
        return 0;
    return (uint64_t)(now.QuadPart - G.qpc_start.QuadPart) * 1000u / (uint64_t)G.qpc_freq.QuadPart;
}

static void w2u(const WCHAR *w, char *out, size_t cap)
{
    int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, out, (int)cap, NULL, NULL);
    if (n <= 0)
        out[0] = 0;
    else
        out[cap - 1] = 0;
}

static int wcs_eq(const WCHAR *a, const WCHAR *b)
{
    while (*a && *a == *b)
        a++, b++;
    return *a == *b;
}

static size_t wcs_len(const WCHAR *s)
{
    size_t n = 0;
    while (s[n])
        n++;
    return n;
}

static int wcs_copy(WCHAR *dst, size_t cap, const WCHAR *src)
{
    size_t n = wcs_len(src);
    if (n + 1 > cap)
        return -1;
    memcpy(dst, src, (n + 1) * sizeof(WCHAR));
    return 0;
}

static int path_join(WCHAR *dst, size_t cap, const WCHAR *dir, const WCHAR *name)
{
    size_t a = wcs_len(dir), b = wcs_len(name);
    if (a + b + 2 > cap)
        return -1;
    memcpy(dst, dir, a * sizeof(WCHAR));
    if (a != 0 && dir[a - 1] != L'\\' && dir[a - 1] != L'/')
        dst[a++] = L'\\';
    memcpy(dst + a, name, (b + 1) * sizeof(WCHAR));
    return 0;
}

static int str_contains(const char *hay, const char *needle)
{
    size_t i, j;
    if (needle[0] == 0)
        return 0;
    for (i = 0; hay[i]; i++) {
        for (j = 0; needle[j] && hay[i + j] == needle[j]; j++)
            ;
        if (needle[j] == 0)
            return 1;
    }
    return 0;
}

_Static_assert(sizeof(WCHAR) == sizeof(uint16_t), "CommandLineToArgvW strings are UTF-16");

/* The parser lives in g17tc_core.c so the host test runs the same code. */
static int parse_u64(const WCHAR *s, uint64_t *out)
{
    return g17tc_parse_u64_w((const uint16_t *)s, out);
}

static void u64_to_dec(uint64_t v, char *out)
{
    char t[24];
    int n = 0, i = 0;
    do {
        t[n++] = (char)('0' + (int)(v % 10u));
        v /= 10u;
    } while (v);
    while (n)
        out[i++] = t[--n];
    out[i] = 0;
}

/* ---------------------------------------------------------------- logging */

static void step_begin(const char *step)
{
    g17tc_json_init(&L, g_line, sizeof(g_line));
    g17tc_json_obj_begin(&L, NULL);
    g17tc_json_u64(&L, "seq", ++G.seq);
    g17tc_json_u64(&L, "t_ms", elapsed_ms());
    g17tc_json_str(&L, "step", step);
}

static void step_call(const char *call, kmt_status st)
{
    g17tc_json_str(&L, "call", call);
    g17tc_json_hex32(&L, "ntstatus", (uint32_t)st);
    g17tc_json_bool(&L, "ok", KMT_SUCCESS(st));
}

static void step_end(void)
{
    g17tc_json_obj_end(&L);
    if (g17tc_json_finish(&L) != 0) {
        static const char trunc[] = "{\"step\":\"log_overflow\"}";
        write_stdout(trunc, sizeof(trunc) - 1);
        write_stdout("\n", 1);
        return;
    }
    write_stdout(g_line, L.len);
    write_stdout("\n", 1);
    g17tc_json_raw(&STEPS, NULL, g_line, L.len);
}

static int fail(int code, const char *why)
{
    if (G.exit_code == EXIT_PASS) {
        G.exit_code = code;
        G.failure = why;
    }
    step_begin("failure");
    g17tc_json_u64(&L, "exit_code", (uint64_t)code);
    g17tc_json_str(&L, "reason", why);
    step_end();
    return code;
}

static int wait_paging(uint64_t value, const char *what)
{
    struct kmt_waitsyncfromcpu w;
    kmt_status st;
    DWORD r;
    uint64_t t0 = elapsed_ms();

    step_begin("wait_paging_fence");
    g17tc_json_str(&L, "after", what);
    g17tc_json_u64(&L, "value", value);
    if (value == 0 || (G.paging_fence_cpu != NULL && *G.paging_fence_cpu >= value)) {
        g17tc_json_str(&L, "result", "already_signalled");
        step_end();
        return 0;
    }
    memset(&w, 0, sizeof(w));
    w.hDevice = G.device;
    w.ObjectCount = 1;
    w.ObjectHandleArray = &G.paging_fence;
    w.FenceValueArray = &value;
    w.hAsyncEvent = G.event;
    ResetEvent(G.event);
    st = K.WaitForSynchronizationObjectFromCpu(&w);
    step_call("D3DKMTWaitForSynchronizationObjectFromCpu", st);
    if (!KMT_SUCCESS(st)) {
        step_end();
        return fail(EXIT_WAIT, "paging fence wait call failed");
    }
    r = WaitForSingleObject(G.event, G.timeout_ms);
    g17tc_json_u64(&L, "elapsed_ms", elapsed_ms() - t0);
    if (G.paging_fence_cpu != NULL)
        g17tc_json_u64(&L, "cpu_value", *G.paging_fence_cpu);
    g17tc_json_str(&L, "result", r == WAIT_OBJECT_0 ? "signalled" : r == WAIT_TIMEOUT ? "timeout" : "error");
    step_end();
    if (r == WAIT_TIMEOUT) {
        G.timed_out = 1;
        return fail(EXIT_TIMEOUT, "paging fence did not signal within the bound");
    }
    if (r != WAIT_OBJECT_0)
        return fail(EXIT_WAIT, "paging fence wait failed");
    return 0;
}

/* ------------------------------------------------------------- arguments */

static void usage(void)
{
    static const char text[] =
        "usage: g17-triangle-client --bundle PATH [--out DIR] [--timeout-ms N]\n"
        "       [--map exact|block64] [--submit-version 5|1] [--dma-va HEX]\n"
        "       [--pnp ID] [--description TEXT] [--ro-as-rw] [--no-exec]\n"
        "       [--repeat N (1..64)] [--dry-run] [--list-adapters]\n"
        "       g17-triangle-client --get-params --out DIR [--pnp ID] [--description TEXT]\n"
        "exit: 0 pass, 1 usage, 2 input, 3 adapter, 4 setup, 5 memory/VA, 6 submit,\n"
        "      7 timeout, 8 wait error, 9 output wrong, 10 write, 11 selftest,\n"
        "      12 oracle pass but not bit-exact\n"
        "--get-params (read-only: adapter identity + one GET_PARAMS escape, no device;\n"
        "      writes DIR\\identity.bin, DIR\\params.bin, DIR\\receipt.json) exit:\n"
        "      0 both read and every winsys check passed, 1 usage, 3 adapter,\n"
        "      4 setup (gdi32 thunks, open adapter), 10 write, 11 selftest,\n"
        "      13 identity query failed or refused (magic, version, struct size,\n"
        "         contract version, params size), GET_PARAMS not issued,\n"
        "      14 GET_PARAMS escape call or reply status failed,\n"
        "      15 GET_PARAMS chip/generation/variant/revision != identity,\n"
        "      16 GET_PARAMS VM window not a well-formed layout\n";
    write_stdout(text, sizeof(text) - 1);
}

static int parse_args(void)
{
    int argc = 0, i;
    WCHAR **argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    uint64_t v;

    G.timeout_ms = 10000;
    G.map_mode = G17TC_MAP_EXACT;
    G.submit_version = AGXW_SUBMIT_PRIVATE_VERSION_V5;
    G.repeat = 1;
    G.dma_va = G17TC_DEFAULT_DMA_VA;
    wcs_copy(G.out_dir, 1024, L".");
    wcs_copy(G.pnp_id, 256, L"ACPI\\AURA8170\\0");
    memcpy(G.description, "Apple M5 GPU", 13);
    if (argv == NULL)
        return -1;
    for (i = 1; i < argc; i++) {
        const WCHAR *a = argv[i], *next = i + 1 < argc ? argv[i + 1] : NULL;
        if (wcs_eq(a, L"--bundle") && next) {
            if (wcs_copy(G.bundle_path, 1024, next))
                return -1;
            i++;
        } else if (wcs_eq(a, L"--out") && next) {
            if (wcs_copy(G.out_dir, 1024, next))
                return -1;
            G.out_given = 1;
            i++;
        } else if (wcs_eq(a, L"--timeout-ms") && next) {
            if (parse_u64(next, &v) || v == 0 || v > 120000)
                return -1;
            G.timeout_ms = (uint32_t)v;
            G.triangle_opts = 1;
            i++;
        } else if (wcs_eq(a, L"--map") && next) {
            if (wcs_eq(next, L"exact"))
                G.map_mode = G17TC_MAP_EXACT;
            else if (wcs_eq(next, L"block64"))
                G.map_mode = G17TC_MAP_BLOCK64;
            else
                return -1;
            G.triangle_opts = 1;
            i++;
        } else if (wcs_eq(a, L"--submit-version") && next) {
            if (parse_u64(next, &v) || (v != 1 && v != 5))
                return -1;
            G.submit_version = (uint32_t)v;
            G.triangle_opts = 1;
            i++;
        } else if (wcs_eq(a, L"--dma-va") && next) {
            if (parse_u64(next, &G.dma_va))
                return -1;
            G.triangle_opts = 1;
            i++;
        } else if (wcs_eq(a, L"--repeat") && next) {
            if (g17tc_parse_repeat((const uint16_t *)next, &G.repeat))
                return -1;
            G.triangle_opts = 1;
            i++;
        } else if (wcs_eq(a, L"--pnp") && next) {
            if (wcs_copy(G.pnp_id, 256, next))
                return -1;
            i++;
        } else if (wcs_eq(a, L"--description") && next) {
            w2u(next, G.description, sizeof(G.description));
            i++;
        } else if (wcs_eq(a, L"--ro-as-rw")) {
            G.ro_as_rw = 1;
            G.triangle_opts = 1;
        } else if (wcs_eq(a, L"--no-exec")) {
            G.no_exec = 1;
            G.triangle_opts = 1;
        } else if (wcs_eq(a, L"--dry-run")) {
            G.dry_run = 1;
        } else if (wcs_eq(a, L"--list-adapters")) {
            G.list_only = 1;
        } else if (wcs_eq(a, L"--get-params")) {
            G.get_params = 1;
        } else {
            return -1;
        }
    }
    LocalFree(argv);
    /* --get-params: an explicit --out, adapter selection options only. */
    if (G.get_params)
        return G.out_given && !G.list_only && !G.dry_run && !G.triangle_opts && G.bundle_path[0] == 0 ? 0 : -1;
    if (!G.list_only && G.bundle_path[0] == 0)
        return -1;
    return 0;
}

/* ----------------------------------------------------------------- files */

static int read_file(const WCHAR *path, uint8_t **data, size_t *size)
{
    HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING,
                           FILE_ATTRIBUTE_NORMAL, NULL);
    LARGE_INTEGER sz;
    size_t done = 0;
    if (h == INVALID_HANDLE_VALUE)
        return -1;
    if (!GetFileSizeEx(h, &sz) || sz.QuadPart <= 0 || sz.QuadPart > (64LL << 20)) {
        CloseHandle(h);
        return -2;
    }
    *size = (size_t)sz.QuadPart;
    *data = (uint8_t *)xalloc(*size);
    if (*data == NULL) {
        CloseHandle(h);
        return -3;
    }
    while (done < *size) {
        DWORD r = 0, want = (DWORD)((*size - done) > 0x100000u ? 0x100000u : (*size - done));
        if (!ReadFile(h, *data + done, want, &r, NULL) || r == 0) {
            CloseHandle(h);
            return -4;
        }
        done += r;
    }
    CloseHandle(h);
    return 0;
}

/* Write through "<name>.tmp" then rename over <name>. */
static int write_file_atomic(const WCHAR *name, const void *data, size_t size, DWORD *err)
{
    /* static: keeps the frame under the 4 KiB stack-probe threshold */
    static WCHAR path[1100], tmp[1100];
    const uint8_t *p = (const uint8_t *)data;
    HANDLE h;
    *err = 0;
    if (path_join(path, 1100, G.out_dir, name) || path_join(tmp, 1096, G.out_dir, name))
        return -1;
    {
        size_t n = wcs_len(tmp);
        memcpy(tmp + n, L".tmp", 5 * sizeof(WCHAR));
    }
    h = CreateFileW(tmp, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        *err = GetLastError();
        return -1;
    }
    while (size != 0) {
        DWORD w = 0, chunk = size > 0x100000u ? 0x100000u : (DWORD)size;
        if (!WriteFile(h, p, chunk, &w, NULL) || w == 0) {
            *err = GetLastError();
            CloseHandle(h);
            return -1;
        }
        p += w, size -= w;
    }
    CloseHandle(h);
    if (!MoveFileExW(tmp, path, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        *err = GetLastError();
        return -1;
    }
    return 0;
}

static void remove_outputs(const WCHAR *const *names, int count)
{
    int i;
    step_begin("remove_stale_outputs");
    g17tc_json_arr_begin(&L, "files");
    for (i = 0; i < count; i++) {
        static WCHAR path[1100];
        static char u[1200];
        DWORD err = 0;
        int ok;
        if (path_join(path, 1100, G.out_dir, names[i]))
            continue;
        ok = DeleteFileW(path);
        if (!ok)
            err = GetLastError();
        w2u(path, u, sizeof(u));
        g17tc_json_obj_begin(&L, NULL);
        g17tc_json_str(&L, "path", u);
        g17tc_json_str(&L, "result", ok ? "deleted" : err == ERROR_FILE_NOT_FOUND ? "absent" : "error");
        g17tc_json_u64(&L, "win32_error", ok ? 0 : err);
        g17tc_json_obj_end(&L);
    }
    g17tc_json_arr_end(&L);
    step_end();
}

static void remove_stale_outputs(void)
{
    static const WCHAR *const names[3] = {L"receipt.json", L"triangle.rgba", L"triangle-fail.rgba"};
    /* triangle-fail.rgba only exists in repeat mode; --repeat 1 keeps the
     * single-run step byte-identical. */
    remove_outputs(names, G.repeat > 1 ? 3 : 2);
}

/* --------------------------------------------------------- D3DKMT loading */

static int load_d3dkmt(void)
{
    static const char *const names[] = {
        "D3DKMTEnumAdapters2", "D3DKMTOpenAdapterFromLuid", "D3DKMTOpenAdapterFromDeviceName",
        "D3DKMTCloseAdapter", "D3DKMTQueryAdapterInfo", "D3DKMTCreateDevice", "D3DKMTDestroyDevice",
        "D3DKMTCreatePagingQueue", "D3DKMTDestroyPagingQueue", "D3DKMTCreateAllocation2",
        "D3DKMTDestroyAllocation2", "D3DKMTLock2", "D3DKMTUnlock2", "D3DKMTMakeResident",
        "D3DKMTReserveGpuVirtualAddress", "D3DKMTMapGpuVirtualAddress", "D3DKMTFreeGpuVirtualAddress",
        "D3DKMTCreateContextVirtual", "D3DKMTDestroyContext", "D3DKMTSubmitCommand",
        "D3DKMTCreateSynchronizationObject2", "D3DKMTDestroySynchronizationObject",
        "D3DKMTSignalSynchronizationObjectFromGpu", "D3DKMTWaitForSynchronizationObjectFromCpu"};
    void **slot = (void **)(void *)&K;
    unsigned i, missing = 0;

    _Static_assert(sizeof(K) == sizeof(names) / sizeof(names[0]) * sizeof(void *), "D3DKMT table");
    step_begin("load_d3dkmt");
    G.gdi32 = LoadLibraryW(L"gdi32.dll");
    g17tc_json_bool(&L, "gdi32", G.gdi32 != NULL);
    g17tc_json_arr_begin(&L, "missing");
    for (i = 0; G.gdi32 != NULL && i < sizeof(names) / sizeof(names[0]); i++) {
        FARPROC f = GetProcAddress(G.gdi32, names[i]);
        slot[i] = (void *)f;
        if (f == NULL) {
            g17tc_json_str(&L, NULL, names[i]);
            missing++;
        }
    }
    g17tc_json_arr_end(&L);
    step_end();
    if (G.gdi32 == NULL || missing != 0)
        return fail(EXIT_SETUP, "gdi32.dll D3DKMT thunks unavailable");
    return 0;
}

/* ------------------------------------------------------ adapter discovery */

static const GUID k_guid_display_adapter = /* GUID_DEVINTERFACE_DISPLAY_ADAPTER */
    {0x5b45201d, 0xf2f2, 0x4f3b, {0x85, 0xbb, 0x30, 0xff, 0x1f, 0x95, 0x35, 0x99}};
static const GUID k_guid_display_arrival = /* GUID_DISPLAY_DEVICE_ARRIVAL */
    {0x1ca05180, 0xa699, 0x450a, {0x9a, 0x0c, 0xde, 0x4f, 0xbe, 0x3d, 0xdd, 0x89}};

static uint32_t pnp_luids(struct kmt_luid *out, uint32_t cap)
{
    const GUID *guids[2] = {&k_guid_display_adapter, &k_guid_display_arrival};
    static const char *const guid_names[2] = {"GUID_DEVINTERFACE_DISPLAY_ADAPTER",
                                              "GUID_DISPLAY_DEVICE_ARRIVAL"};
    HMODULE cm = LoadLibraryW(L"cfgmgr32.dll");
    pfn_CM_Get_Device_Interface_List_SizeW size_fn = NULL;
    pfn_CM_Get_Device_Interface_ListW list_fn = NULL;
    char pnp[512];
    uint32_t n = 0;
    int g;

    w2u(G.pnp_id, pnp, sizeof(pnp));
    if (cm != NULL) {
        size_fn = (pfn_CM_Get_Device_Interface_List_SizeW)(void *)GetProcAddress(
            cm, "CM_Get_Device_Interface_List_SizeW");
        list_fn = (pfn_CM_Get_Device_Interface_ListW)(void *)GetProcAddress(cm, "CM_Get_Device_Interface_ListW");
    }
    for (g = 0; g < 2; g++) {
        ULONG len = 0;
        DWORD cr;
        WCHAR *buf;
        step_begin("pnp_lookup");
        g17tc_json_str(&L, "pnp_instance", pnp);
        g17tc_json_str(&L, "interface_class", guid_names[g]);
        if (size_fn == NULL || list_fn == NULL) {
            g17tc_json_str(&L, "result", "cfgmgr32_unavailable");
            step_end();
            break;
        }
        cr = size_fn(&len, (LPGUID)guids[g], G.pnp_id, 0);
        g17tc_json_hex32(&L, "configret_size", cr);
        if (cr != 0 || len <= 1) {
            g17tc_json_str(&L, "result", "no_interface");
            step_end();
            continue;
        }
        buf = (WCHAR *)xalloc((size_t)len * sizeof(WCHAR) + 4);
        cr = buf ? list_fn((LPGUID)guids[g], G.pnp_id, buf, len, 0) : 0xffffffffu;
        g17tc_json_hex32(&L, "configret_list", cr);
        g17tc_json_arr_begin(&L, "interfaces");
        for (WCHAR *p = buf; cr == 0 && p && *p; p += wcs_len(p) + 1) {
            struct kmt_openadapterfromdevicename od;
            char path[1024];
            kmt_status st;
            memset(&od, 0, sizeof(od));
            od.pDeviceName = (const kmt_wchar *)p;
            st = K.OpenAdapterFromDeviceName(&od);
            w2u(p, path, sizeof(path));
            g17tc_json_obj_begin(&L, NULL);
            g17tc_json_str(&L, "path", path);
            g17tc_json_str(&L, "call", "D3DKMTOpenAdapterFromDeviceName");
            g17tc_json_hex32(&L, "ntstatus", (uint32_t)st);
            if (KMT_SUCCESS(st)) {
                struct kmt_closeadapter ca = {od.hAdapter};
                uint32_t k;
                g17tc_json_hex32(&L, "luid_high", (uint32_t)od.AdapterLuid.HighPart);
                g17tc_json_hex32(&L, "luid_low", od.AdapterLuid.LowPart);
                g17tc_json_hex32(&L, "close_ntstatus", (uint32_t)K.CloseAdapter(&ca));
                for (k = 0; k < n; k++)
                    if (out[k].LowPart == od.AdapterLuid.LowPart && out[k].HighPart == od.AdapterLuid.HighPart)
                        break;
                if (k == n && n < cap)
                    out[n++] = od.AdapterLuid;
            }
            g17tc_json_obj_end(&L);
        }
        g17tc_json_arr_end(&L);
        step_end();
        if (buf)
            HeapFree(GetProcessHeap(), 0, buf);
        if (n != 0)
            break;
    }
    return n;
}

static int discover_adapter(void)
{
    struct kmt_luid pnp[4];
    uint32_t pnp_count = pnp_luids(pnp, 4), i, candidates = 0, chosen = 0;
    struct kmt_enumadapters2 e;
    struct kmt_adapterinfo *list;
    struct kmt_driver_description *desc = (struct kmt_driver_description *)xalloc(sizeof(*desc));
    kmt_status st;

    memset(&e, 0, sizeof(e));
    step_begin("enum_adapters_count");
    st = K.EnumAdapters2(&e);
    step_call("D3DKMTEnumAdapters2", st);
    g17tc_json_u64(&L, "num_adapters", e.NumAdapters);
    step_end();
    if (!KMT_SUCCESS(st) || e.NumAdapters == 0 || e.NumAdapters > 64 || desc == NULL)
        return fail(EXIT_ADAPTER, "D3DKMTEnumAdapters2 returned no adapters");
    list = (struct kmt_adapterinfo *)xalloc(e.NumAdapters * sizeof(*list));
    if (list == NULL)
        return fail(EXIT_ADAPTER, "out of memory");
    e.pAdapters = list;
    step_begin("enum_adapters");
    st = K.EnumAdapters2(&e);
    step_call("D3DKMTEnumAdapters2", st);
    g17tc_json_u64(&L, "num_adapters", e.NumAdapters);
    step_end();
    if (!KMT_SUCCESS(st))
        return fail(EXIT_ADAPTER, "D3DKMTEnumAdapters2 failed");

    for (i = 0; i < e.NumAdapters; i++) {
        struct agxw_adapter_identity id;
        struct kmt_queryadapterinfo q;
        uint32_t type = 0, k;
        char text[512];
        int is_agxw, by_pnp = 0, by_desc = 0;
        kmt_status st_id, st_type, st_desc;

        step_begin("adapter");
        g17tc_json_u64(&L, "index", i);
        g17tc_json_hex32(&L, "luid_high", (uint32_t)list[i].AdapterLuid.HighPart);
        g17tc_json_hex32(&L, "luid_low", list[i].AdapterLuid.LowPart);
        g17tc_json_u64(&L, "num_sources", list[i].NumOfSources);

        memset(&id, 0, sizeof(id));
        memset(&q, 0, sizeof(q));
        q.hAdapter = list[i].hAdapter;
        q.Type = KMT_QAITYPE_UMDRIVERPRIVATE;
        q.pPrivateDriverData = &id;
        q.PrivateDriverDataSize = sizeof(id);
        st_id = K.QueryAdapterInfo(&q);
        g17tc_json_hex32(&L, "identity_ntstatus", (uint32_t)st_id);
        is_agxw = KMT_SUCCESS(st_id) && id.magic == AGXW_ADAPTER_IDENTITY_MAGIC &&
                  id.version == AGXW_ADAPTER_IDENTITY_VERSION && id.struct_size == sizeof(id);
        g17tc_json_bool(&L, "agxw_identity", is_agxw);
        if (KMT_SUCCESS(st_id)) {
            g17tc_json_hex32(&L, "identity_magic", id.magic);
            g17tc_json_hex32(&L, "chip_id", id.chip_id);
            g17tc_json_u64(&L, "gpu_generation", id.gpu_generation);
            g17tc_json_u64(&L, "contract_version", id.contract_version);
            g17tc_json_u64(&L, "submit_private_max_version", id.submit_private_max_version);
        }

        q.Type = KMT_QAITYPE_ADAPTERTYPE;
        q.pPrivateDriverData = &type;
        q.PrivateDriverDataSize = sizeof(type);
        st_type = K.QueryAdapterInfo(&q);
        g17tc_json_hex32(&L, "adapter_type_ntstatus", (uint32_t)st_type);
        g17tc_json_hex32(&L, "adapter_type", type);

        memset(desc, 0, sizeof(*desc));
        q.Type = KMT_QAITYPE_DRIVER_DESCRIPTION;
        q.pPrivateDriverData = desc;
        q.PrivateDriverDataSize = sizeof(*desc);
        st_desc = K.QueryAdapterInfo(&q);
        if (!KMT_SUCCESS(st_desc)) {
            q.Type = KMT_QAITYPE_DRIVER_DESCRIPTION_RENDER;
            memset(desc, 0, sizeof(*desc));
            st_desc = K.QueryAdapterInfo(&q);
        }
        g17tc_json_hex32(&L, "description_ntstatus", (uint32_t)st_desc);
        text[0] = 0;
        if (KMT_SUCCESS(st_desc)) {
            desc->DriverDescription[4095] = 0;
            w2u((const WCHAR *)desc->DriverDescription, text, sizeof(text));
            by_desc = str_contains(text, G.description);
        }
        g17tc_json_str(&L, "description", text);
        for (k = 0; k < pnp_count; k++)
            if (pnp[k].LowPart == list[i].AdapterLuid.LowPart && pnp[k].HighPart == list[i].AdapterLuid.HighPart)
                by_pnp = 1;
        g17tc_json_bool(&L, "pnp_match", by_pnp);
        g17tc_json_bool(&L, "description_match", by_desc);
        g17tc_json_bool(&L, "candidate", is_agxw && (by_pnp || by_desc));
        step_end();
        if (is_agxw && (by_pnp || by_desc)) {
            candidates++;
            chosen = i;
            G.identity = id;
            G.pnp_matched = by_pnp;
            G.description_matched = by_desc;
            memcpy(G.adapter_description, text, sizeof(text));
        }
    }

    step_begin("close_enumerated_adapters");
    g17tc_json_arr_begin(&L, "ntstatus");
    for (i = 0; i < e.NumAdapters; i++) {
        struct kmt_closeadapter ca = {list[i].hAdapter};
        g17tc_json_hex32(&L, NULL, (uint32_t)K.CloseAdapter(&ca));
    }
    g17tc_json_arr_end(&L);
    step_end();

    step_begin("select_adapter");
    g17tc_json_u64(&L, "candidates", candidates);
    g17tc_json_u64(&L, "pnp_luids", pnp_count);
    if (candidates == 1) {
        G.luid = list[chosen].AdapterLuid;
        g17tc_json_u64(&L, "index", chosen);
        g17tc_json_str(&L, "description", G.adapter_description);
    }
    step_end();
    if (candidates != 1)
        return fail(EXIT_ADAPTER, candidates == 0 ? "no AGXW adapter matched the PnP instance or description"
                                                  : "more than one AGXW adapter matched; refusing to guess");
    /* --get-params submits nothing. */
    if (!G.get_params && G.identity.submit_private_max_version < G.submit_version)
        return fail(EXIT_ADAPTER, "adapter does not accept the requested submit private version");
    return 0;
}

static int open_adapter(void)
{
    struct kmt_openadapterfromluid o;
    kmt_status st;
    memset(&o, 0, sizeof(o));
    o.AdapterLuid = G.luid;
    st = K.OpenAdapterFromLuid(&o);
    step_begin("open_adapter");
    step_call("D3DKMTOpenAdapterFromLuid", st);
    g17tc_json_hex32(&L, "hAdapter", o.hAdapter);
    step_end();
    if (!KMT_SUCCESS(st))
        return fail(EXIT_SETUP, "D3DKMTOpenAdapterFromLuid failed");
    G.adapter = o.hAdapter;
    return 0;
}

/* ------------------------------------------------------------ device setup */

static int create_device(void)
{
    struct kmt_createdevice cd;
    struct kmt_createpagingqueue pq;
    kmt_status st;

    memset(&cd, 0, sizeof(cd));
    cd.u.hAdapter = G.adapter;
    st = K.CreateDevice(&cd);
    step_begin("create_device");
    step_call("D3DKMTCreateDevice", st);
    g17tc_json_hex32(&L, "hDevice", cd.hDevice);
    step_end();
    if (!KMT_SUCCESS(st))
        return fail(EXIT_SETUP, "D3DKMTCreateDevice failed");
    G.device = cd.hDevice;

    memset(&pq, 0, sizeof(pq));
    pq.hDevice = G.device;
    pq.Priority = 0; /* D3DDDI_PAGINGQUEUE_PRIORITY_NORMAL */
    st = K.CreatePagingQueue(&pq);
    step_begin("create_paging_queue");
    step_call("D3DKMTCreatePagingQueue", st);
    g17tc_json_hex32(&L, "hPagingQueue", pq.hPagingQueue);
    g17tc_json_hex32(&L, "hSyncObject", pq.hSyncObject);
    step_end();
    if (!KMT_SUCCESS(st))
        return fail(EXIT_SETUP, "D3DKMTCreatePagingQueue failed");
    G.paging_queue = pq.hPagingQueue;
    G.paging_fence = pq.hSyncObject;
    G.paging_fence_cpu = (const volatile uint64_t *)pq.FenceValueCPUVirtualAddress;

    G.event = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (G.event == NULL)
        return fail(EXIT_SETUP, "CreateEventW failed");
    return 0;
}

static int reserve_one(uint64_t base, uint64_t size, uint64_t *fence)
{
    struct kmt_reservegpuva r;
    kmt_status st;
    memset(&r, 0, sizeof(r));
    r.u0.hPagingQueue = G.paging_queue;
    r.BaseAddress = base;
    r.MinimumAddress = base;
    r.MaximumAddress = base + size;
    r.Size = size;
    r.u1.ReservationType = KMT_GPUVA_RESERVE_NO_ACCESS;
    st = K.ReserveGpuVirtualAddress(&r);
    step_begin("reserve_gpu_va");
    step_call("D3DKMTReserveGpuVirtualAddress", st);
    g17tc_json_hex(&L, "base", base);
    g17tc_json_hex(&L, "size", size);
    g17tc_json_hex(&L, "virtual_address", r.VirtualAddress);
    g17tc_json_bool(&L, "va_honoured", r.VirtualAddress == base);
    g17tc_json_u64(&L, "paging_fence", r.u3.PagingFenceValue);
    step_end();
    if (!KMT_SUCCESS(st))
        return fail(EXIT_MEMORY, "D3DKMTReserveGpuVirtualAddress failed");
    G.reservations_made++;
    if (r.VirtualAddress != base)
        return fail(EXIT_MEMORY, "VA reservation not honoured at the requested base");
    if (r.u3.PagingFenceValue > *fence)
        *fence = r.u3.PagingFenceValue;
    return 0;
}

static int create_allocation(struct alloc_state *a, uint64_t bytes, const char *what, uint32_t index)
{
    struct agxw_alloc_private priv;
    struct kmt_allocationinfo2 info;
    struct kmt_createallocation c;
    g17tc_alloc_private(bytes, &priv);
    memset(&info, 0, sizeof(info));
    info.pPrivateDriverData = &priv;
    info.PrivateDriverDataSize = sizeof(priv);
    memset(&c, 0, sizeof(c));
    c.hDevice = G.device;
    c.NumAllocations = 1;
    c.u1.pAllocationInfo2 = &info;
    a->alloc_bytes = bytes;
    a->create_status = K.CreateAllocation2(&c);
    step_begin("create_allocation");
    step_call("D3DKMTCreateAllocation2", a->create_status);
    g17tc_json_str(&L, "what", what);
    g17tc_json_u64(&L, "index", index);
    g17tc_json_hex(&L, "bytes", bytes);
    g17tc_json_u64(&L, "align_log2", priv.align_log2);
    g17tc_json_hex32(&L, "private_flags", priv.flags);
    g17tc_json_hex32(&L, "hAllocation", info.hAllocation);
    step_end();
    if (!KMT_SUCCESS(a->create_status))
        return fail(EXIT_MEMORY, "D3DKMTCreateAllocation2 failed");
    a->handle = info.hAllocation;
    G.allocations_made++;
    return 0;
}

static int lock_allocation(struct alloc_state *a, uint32_t index)
{
    struct kmt_lock2 l;
    memset(&l, 0, sizeof(l));
    l.hDevice = G.device;
    l.hAllocation = a->handle;
    a->lock_status = K.Lock2(&l);
    step_begin("lock_allocation");
    step_call("D3DKMTLock2", a->lock_status);
    g17tc_json_u64(&L, "index", index);
    g17tc_json_bool(&L, "pointer", l.pData != NULL);
    step_end();
    if (!KMT_SUCCESS(a->lock_status) || l.pData == NULL)
        return fail(EXIT_MEMORY, "D3DKMTLock2 failed");
    a->cpu = (uint8_t *)l.pData;
    return 0;
}

static int map_allocation(struct alloc_state *a, uint32_t index, uint64_t *fence)
{
    struct kmt_mapgpuva m;
    memset(&m, 0, sizeof(m));
    m.hPagingQueue = G.paging_queue;
    m.BaseAddress = a->map_va;
    m.MinimumAddress = a->map_va;
    m.MaximumAddress = a->map_va + a->map_bytes;
    m.hAllocation = a->handle;
    m.OffsetInPages = 0;
    m.SizeInPages = a->map_bytes / G17TC_WDDM_4K;
    m.Protection = a->protection;
    m.DriverProtection = a->driver_protection;
    a->map_status = K.MapGpuVirtualAddress(&m);
    a->mapped_va = m.VirtualAddress;
    step_begin("map_gpu_va");
    step_call("D3DKMTMapGpuVirtualAddress", a->map_status);
    g17tc_json_u64(&L, "index", index);
    g17tc_json_hex(&L, "base", a->map_va);
    g17tc_json_hex(&L, "size", a->map_bytes);
    g17tc_json_u64(&L, "size_in_4k_pages", m.SizeInPages);
    g17tc_json_hex(&L, "protection", a->protection);
    g17tc_json_hex(&L, "driver_protection", a->driver_protection);
    g17tc_json_hex(&L, "virtual_address", m.VirtualAddress);
    g17tc_json_bool(&L, "va_honoured", m.VirtualAddress == a->map_va);
    g17tc_json_u64(&L, "paging_fence", m.PagingFenceValue);
    step_end();
    if (!KMT_SUCCESS(a->map_status))
        return fail(EXIT_MEMORY, "D3DKMTMapGpuVirtualAddress failed");
    if (m.VirtualAddress != a->map_va)
        return fail(EXIT_MEMORY, "GPU VA mapping not honoured at the requested base");
    if (m.PagingFenceValue > *fence)
        *fence = m.PagingFenceValue;
    return 0;
}

/* ----------------------------------------------------- memory: the bundle */

static int setup_memory(void)
{
    struct g17tc_plan *p = &g_plan;
    uint64_t fence = 0;
    uint32_t i, k;
    kmt_handle *handles;

    /* 1. Reservations: merged 64 KiB envelopes, then the DMA buffer. */
    for (i = 0; i < p->reservation_count; i++)
        if (reserve_one(p->reservation[i].base, p->reservation[i].size, &fence))
            return G.exit_code;
    if (reserve_one(p->dma_va, G17TC_WDDM_GRANULE, &fence))
        return G.exit_code;
    if (wait_paging(fence, "reservations"))
        return G.exit_code;

    /* 2. Allocations. */
    for (i = 0; i < p->segment_count; i++) {
        struct alloc_state *a = &g_seg[i];
        a->map_va = p->segment[i].va;
        a->map_bytes = p->segment[i].map_bytes;
        g17tc_segment_protection(&p->segment[i], G.ro_as_rw, G.no_exec, &a->protection,
                                 &a->driver_protection);
        if (create_allocation(a, p->segment[i].alloc_bytes, "bundle_segment", i))
            return G.exit_code;
    }
    G.dma.map_va = p->dma_va;
    G.dma.map_bytes = G17TC_WDDM_GRANULE;
    /* GPU read-only: only the KMD reads it, through the UAT. */
    G.dma.protection = G.ro_as_rw ? KMT_GPUVA_PROT_WRITE : 0;
    if (create_allocation(&G.dma, G17TC_WDDM_GRANULE, "dma_buffer", 0))
        return G.exit_code;

    /* 3. Residency. */
    handles = (kmt_handle *)xalloc((p->segment_count + 1u) * sizeof(*handles));
    if (handles == NULL)
        return fail(EXIT_MEMORY, "out of memory");
    for (i = 0; i < p->segment_count; i++)
        handles[i] = g_seg[i].handle;
    handles[p->segment_count] = G.dma.handle;
    {
        struct kmt_makeresident mr;
        kmt_status st;
        memset(&mr, 0, sizeof(mr));
        mr.hPagingQueue = G.paging_queue;
        mr.NumAllocations = p->segment_count + 1u;
        mr.AllocationList = handles;
        st = K.MakeResident(&mr);
        step_begin("make_resident");
        step_call("D3DKMTMakeResident", st);
        g17tc_json_u64(&L, "allocations", mr.NumAllocations);
        g17tc_json_u64(&L, "paging_fence", mr.PagingFenceValue);
        g17tc_json_u64(&L, "bytes_to_trim", mr.NumBytesToTrim);
        step_end();
        if (!KMT_SUCCESS(st))
            return fail(EXIT_MEMORY, "D3DKMTMakeResident failed");
        if (wait_paging(mr.PagingFenceValue, "make_resident"))
            return G.exit_code;
    }

    /* 4. CPU fill: zero each allocation, copy its bundle pages. */
    for (i = 0; i < p->segment_count; i++) {
        const struct g17tc_segment *s = &p->segment[i];
        struct alloc_state *a = &g_seg[i];
        if (lock_allocation(a, i))
            return G.exit_code;
        memset(a->cpu, 0, (size_t)a->alloc_bytes);
        for (k = 0; k < s->page_count; k++) {
            uint64_t va;
            const uint8_t *page;
            agxw_g17_bundle_page(&G.bundle, s->first_page + k, &va, NULL, &page);
            memcpy(a->cpu + (va - s->va), page, (size_t)G17TC_PAGE);
        }
    }
    if (lock_allocation(&G.dma, p->segment_count))
        return G.exit_code;
    memset(G.dma.cpu, 0, (size_t)G17TC_WDDM_GRANULE);
    memcpy(G.dma.cpu, G.dma_bytes, G17TC_DMA_BYTES);
    FlushProcessWriteBuffers();
    barrier_full();

    /* 5. Verify every byte through the mappings, after all fills (catches
     * aliasing as well as lost stores), and hash the uploaded pages. */
    {
        struct g17tc_sha256 sh;
        uint32_t bad_segments = 0, page_index = 0;
        g17tc_sha256_init(&sh);
        for (i = 0; i < p->segment_count; i++) {
            const struct g17tc_segment *s = &p->segment[i];
            struct alloc_state *a = &g_seg[i];
            uint64_t off = 0;
            int ok = 1;
            for (k = 0; k < s->page_count; k++, page_index++) {
                uint64_t va;
                uint32_t flags;
                const uint8_t *page;
                agxw_g17_bundle_page(&G.bundle, s->first_page + k, &va, &flags, &page);
                /* zero gap before this page */
                for (; off < va - s->va; off++)
                    if (a->cpu[off] != 0)
                        ok = 0;
                if (memcmp(a->cpu + off, page, (size_t)G17TC_PAGE) != 0)
                    ok = 0;
                g17tc_digest_page(&sh, va, flags, a->cpu + off);
                off += G17TC_PAGE;
            }
            for (; off < a->alloc_bytes; off++)
                if (a->cpu[off] != 0)
                    ok = 0;
            a->verified = ok;
            bad_segments += (uint32_t)!ok;
        }
        g17tc_sha256_final(&sh, G.upload_sha);
        G.dma.verified = memcmp(G.dma.cpu, G.dma_bytes, G17TC_DMA_BYTES) == 0;
        G.upload_ok = bad_segments == 0 && G.dma.verified && page_index == G.bundle.page_count &&
                      memcmp(G.upload_sha, G.expected_upload_sha, 32) == 0;
        step_begin("verify_upload");
        g17tc_json_u64(&L, "segments", p->segment_count);
        g17tc_json_u64(&L, "bad_segments", bad_segments);
        g17tc_json_u64(&L, "pages", page_index);
        g17tc_json_bool(&L, "dma_buffer_verified", G.dma.verified);
        g17tc_json_digest(&L, "uploaded_pages_sha256", G.upload_sha);
        g17tc_json_digest(&L, "expected_uploaded_pages_sha256", G.expected_upload_sha);
        g17tc_json_bool(&L, "ok", G.upload_ok);
        step_end();
        if (!G.upload_ok)
            return fail(EXIT_MEMORY, "upload verification failed (partial upload or aliasing)");
    }

    /* 6. Output pre-check: this run's output pages hold 0xa5 before the draw. */
    {
        uint32_t a5 = 0;
        for (i = 0; i < G17TC_OUTPUT_PAGES; i++) {
            const uint8_t *src = g_seg[p->output[i].segment].cpu + p->output[i].offset;
            for (k = 0; k < G17TC_PAGE; k++)
                a5 += (uint32_t)(src[k] == 0xa5u);
        }
        G.precheck_a5_bytes = a5;
        step_begin("output_precheck");
        g17tc_json_u64(&L, "bytes_a5", a5);
        g17tc_json_u64(&L, "bytes", AGXW_G17_TRIANGLE_BYTES);
        g17tc_json_bool(&L, "ok", a5 == AGXW_G17_TRIANGLE_BYTES);
        step_end();
        if (a5 != AGXW_G17_TRIANGLE_BYTES)
            return fail(EXIT_MEMORY, "output pages do not hold 0xa5 before submission");
    }

    /* 7. GPU VA mappings at the bundle's exact VAs. */
    fence = 0;
    for (i = 0; i < p->segment_count; i++)
        if (map_allocation(&g_seg[i], i, &fence))
            return G.exit_code;
    if (map_allocation(&G.dma, p->segment_count, &fence))
        return G.exit_code;
    return wait_paging(fence, "map_gpu_va");
}

/* ------------------------------------------------- context, submit, wait */

static int create_context_and_fence(void)
{
    struct agxw_context_private cp;
    struct kmt_createcontextvirtual cc;
    struct kmt_createsyncobj2 so;
    kmt_status st;

    g17tc_context_private(g_plan.usc_base, &cp);
    memset(&cc, 0, sizeof(cc));
    cc.hDevice = G.device;
    cc.NodeOrdinal = AGXW_NODE_3D;
    cc.EngineAffinity = 1;
    cc.Flags = 0;
    cc.pPrivateDriverData = &cp;
    cc.PrivateDriverDataSize = sizeof(cp);
    st = K.CreateContextVirtual(&cc);
    step_begin("create_context");
    step_call("D3DKMTCreateContextVirtual", st);
    g17tc_json_hex32(&L, "hContext", cc.hContext);
    g17tc_json_u64(&L, "priority", cp.priority);
    g17tc_json_hex(&L, "usc_exec_base", cp.usc_exec_base);
    g17tc_json_u64(&L, "private_bytes", sizeof(cp));
    step_end();
    if (!KMT_SUCCESS(st))
        return fail(EXIT_SETUP, "D3DKMTCreateContextVirtual failed");
    G.context = cc.hContext;

    memset(&so, 0, sizeof(so));
    so.hDevice = G.device;
    so.Info.Type = KMT_SYNC_MONITORED_FENCE;
    so.Info.u.MonitoredFence.InitialFenceValue = 0;
    st = K.CreateSynchronizationObject2(&so);
    step_begin("create_fence");
    step_call("D3DKMTCreateSynchronizationObject2", st);
    g17tc_json_hex32(&L, "hSyncObject", so.hSyncObject);
    g17tc_json_bool(&L, "cpu_value_visible", so.Info.u.MonitoredFence.FenceValueCPUVirtualAddress != NULL);
    step_end();
    if (!KMT_SUCCESS(st))
        return fail(EXIT_SETUP, "D3DKMTCreateSynchronizationObject2 failed");
    G.fence = so.hSyncObject;
    G.fence_cpu = (const volatile uint64_t *)so.Info.u.MonitoredFence.FenceValueCPUVirtualAddress;
    return 0;
}

/* Submit the one DMA buffer, queue the GPU signal of `value` on the fence and
 * wait for it (bounded). The SubmitCommand arguments and the private data are
 * the same bytes every time; only the fence value changes.
 * g == NULL: the single-job run (value 1), steps and failures exactly as
 * before --repeat. g != NULL: one repeat generation (value = generation);
 * the outcome goes to *g for g17tc_gen_judge and nothing here calls fail(). */
static int submit_and_wait(uint64_t value, struct g17tc_gen *g)
{
    struct kmt_submitcommand sc;
    struct kmt_signalsyncfromgpu sg;
    struct kmt_waitsyncfromcpu w;
    DWORD r;
    uint64_t t0;

    G.signal_value = value;
    FlushProcessWriteBuffers();
    barrier_full();
    memset(&sc, 0, sizeof(sc));
    sc.Commands = g_plan.dma_va;
    sc.CommandLength = (uint32_t)G17TC_DMA_BYTES;
    sc.Flags = 0;
    sc.BroadcastContextCount = 1;
    sc.BroadcastContext[0] = G.context;
    sc.pPrivateDriverData = g_private_storage;
    sc.PrivateDriverDataSize = G.private_bytes;
    G.submit_status = K.SubmitCommand(&sc);
    step_begin("submit");
    step_call("D3DKMTSubmitCommand", G.submit_status);
    if (g)
        g17tc_json_u64(&L, "gen", g->gen);
    g17tc_json_hex(&L, "commands", sc.Commands);
    g17tc_json_u64(&L, "command_length", sc.CommandLength);
    g17tc_json_u64(&L, "private_version", G.submit_version);
    g17tc_json_u64(&L, "private_bytes", G.private_bytes);
    g17tc_json_digest(&L, "dma_sha256", G.dma_sha);
    step_end();
    if (!KMT_SUCCESS(G.submit_status))
        return g ? -1 : fail(EXIT_SUBMIT, "D3DKMTSubmitCommand failed");

    memset(&sg, 0, sizeof(sg));
    sg.hContext = G.context;
    sg.ObjectCount = 1;
    sg.ObjectHandleArray = &G.fence;
    sg.u.MonitoredFenceValueArray = &value;
    G.signal_status = K.SignalSynchronizationObjectFromGpu(&sg);
    step_begin("signal_fence_from_gpu");
    step_call("D3DKMTSignalSynchronizationObjectFromGpu", G.signal_status);
    if (g)
        g17tc_json_u64(&L, "gen", g->gen);
    g17tc_json_u64(&L, "value", value);
    step_end();
    if (!KMT_SUCCESS(G.signal_status))
        return g ? -1 : fail(EXIT_SUBMIT, "D3DKMTSignalSynchronizationObjectFromGpu failed; not waiting");
    if (g)
        g->submitted = 1;

    memset(&w, 0, sizeof(w));
    w.hDevice = G.device;
    w.ObjectCount = 1;
    w.ObjectHandleArray = &G.fence;
    w.FenceValueArray = &value;
    w.hAsyncEvent = G.event;
    ResetEvent(G.event);
    t0 = elapsed_ms();
    G.wait_status = K.WaitForSynchronizationObjectFromCpu(&w);
    if (!KMT_SUCCESS(G.wait_status)) {
        G.wait_result = "error";
        step_begin("wait_fence");
        step_call("D3DKMTWaitForSynchronizationObjectFromCpu", G.wait_status);
        if (g) {
            g->wait = G17TC_WAIT_ERROR;
            g->fence_after = G.fence_value_after = G.fence_cpu != NULL ? *G.fence_cpu : 0;
            g17tc_json_u64(&L, "gen", g->gen);
            g17tc_json_u64(&L, "fence_cpu_value", g->fence_after);
        }
        step_end();
        return g ? -1 : fail(EXIT_WAIT, "D3DKMTWaitForSynchronizationObjectFromCpu failed");
    }
    r = WaitForSingleObject(G.event, G.timeout_ms);
    G.wait_ms = elapsed_ms() - t0;
    G.fence_value_after = G.fence_cpu != NULL ? *G.fence_cpu : 0;
    G.wait_result = r == WAIT_OBJECT_0 ? (G.fence_cpu == NULL || G.fence_value_after >= value ? "signalled"
                                                                                            : "signalled_value_low")
                    : r == WAIT_TIMEOUT ? "timeout"
                                        : "error";
    step_begin("wait_fence");
    step_call("D3DKMTWaitForSynchronizationObjectFromCpu", G.wait_status);
    if (g) {
        g17tc_json_u64(&L, "gen", g->gen);
        g17tc_json_u64(&L, "value", value);
    }
    g17tc_json_u64(&L, "timeout_ms", G.timeout_ms);
    g17tc_json_u64(&L, "elapsed_ms", G.wait_ms);
    g17tc_json_u64(&L, "fence_cpu_value", G.fence_value_after);
    g17tc_json_str(&L, "result", G.wait_result);
    step_end();
    if (g) {
        G.timed_out = r == WAIT_TIMEOUT;
        g->wait = r == WAIT_OBJECT_0 ? G17TC_WAIT_SIGNALLED : r == WAIT_TIMEOUT ? G17TC_WAIT_TIMEOUT : G17TC_WAIT_ERROR;
        g->wait_ms = G.wait_ms;
        g->fence_after = G.fence_value_after;
        return 0;
    }
    if (r == WAIT_TIMEOUT) {
        G.timed_out = 1;
        return fail(EXIT_TIMEOUT, "completion fence did not signal within the bound");
    }
    if (r != WAIT_OBJECT_0 || (G.fence_cpu != NULL && G.fence_value_after < value))
        return fail(EXIT_WAIT, "completion wait failed or fence value below the signalled value");
    return 0;
}

/* Copy the 16 output pages out and judge them into G (no step). */
static int capture_output(void)
{
    uint32_t i;
    G.have_rgba = 0;
    if (G.rgba == NULL)
        G.rgba = (uint8_t *)xalloc(AGXW_G17_TRIANGLE_BYTES);
    if (G.rgba == NULL)
        return 0;
    barrier_full();
    for (i = 0; i < G17TC_OUTPUT_PAGES; i++) {
        const struct g17tc_output_page *o = &g_plan.output[i];
        if (g_seg[o->segment].cpu == NULL)
            return 0;
        memcpy(G.rgba + (size_t)i * G17TC_PAGE, g_seg[o->segment].cpu + o->offset, (size_t)G17TC_PAGE);
    }
    G.have_rgba = 1;
    g17tc_classify_output(G.rgba, &G.output);
    agxw_g17_triangle_check(G.rgba, &G.oracle);
    g17tc_sha256(G.rgba, AGXW_G17_TRIANGLE_BYTES, G.rgba_sha);
    G.matches_linux = memcmp(G.rgba_sha, k_linux_rgba_sha256, 32) == 0;
    return 1;
}

static void read_back(int after_timeout)
{
    if (!capture_output())
        return;
    step_begin(after_timeout ? "output_after_timeout" : "read_back");
    g17tc_json_str(&L, "classification", G.output.name);
    g17tc_json_u64(&L, "bytes_a5", G.output.bytes_a5);
    g17tc_json_u64(&L, "pixels_a5", G.output.pixels_a5);
    g17tc_json_u64(&L, "foreground", G.oracle.foreground);
    g17tc_json_u64(&L, "background", G.oracle.background);
    g17tc_json_u64(&L, "unexpected", G.oracle.unexpected);
    g17tc_json_u64(&L, "wrong", G.oracle.wrong);
    g17tc_json_bool(&L, "oracle_passed", (int)G.oracle.passed);
    g17tc_json_digest(&L, "sha256", G.rgba_sha);
    g17tc_json_bool(&L, "matches_linux", G.matches_linux);
    step_end();
}

/* ----------------------------------------------------------------- repeat */

/* Generation steps 1-2: 0xa5 over the 16 output pages through the Lock2
 * pointers held since setup_memory() -- the upload's own write path; every
 * allocation stays locked, mapped and resident (one MakeResident, never
 * evicted) for the whole run -- then the host release the first submit also
 * gets (FlushProcessWriteBuffers + dsb sy), then the 0xa5 bytes counted back
 * through the same mapping the read-back uses. The v5 private data, sent
 * unchanged with every submit, names every mapped run (output pages
 * included) as a clean range with HOST_WRITES_RELEASED, so the KMD's
 * CPU-to-GPU handoff covers the refill on each generation; submit_and_wait()
 * releases host writes once more right before D3DKMTSubmitCommand. */
static uint32_t refill_output(void)
{
    uint32_t i, k, a5 = 0;
    for (i = 0; i < G17TC_OUTPUT_PAGES; i++) {
        const struct g17tc_output_page *o = &g_plan.output[i];
        if (g_seg[o->segment].cpu == NULL)
            return 0;
        memset(g_seg[o->segment].cpu + o->offset, 0xa5, (size_t)G17TC_PAGE);
    }
    FlushProcessWriteBuffers();
    barrier_full();
    for (i = 0; i < G17TC_OUTPUT_PAGES; i++) {
        const volatile uint8_t *src = g_seg[g_plan.output[i].segment].cpu + g_plan.output[i].offset;
        for (k = 0; k < G17TC_PAGE; k++)
            a5 += (uint32_t)(src[k] == 0xa5u);
    }
    return a5;
}

/* N generations of the same job on this device, context, allocations and
 * maps. Generation g signals and waits for fence value g (the fence was
 * created at 0), so no wait can be satisfied by an earlier generation. The
 * top-level receipt fields describe the last generation; the loop stops at
 * the first failing one (g17tc_repeat_next). */
static int run_repeat(void)
{
    struct g17tc_gen *g;
    while ((g = g17tc_repeat_next(&g_repeat)) != NULL) {
        uint32_t v;
        G.have_rgba = 0;
        G.submit_status = G.signal_status = G.wait_status = 0;
        G.wait_result = "not_reached";
        G.wait_ms = 0;
        G.fence_value_after = 0;
        G.signal_value = g->signal_value;

        g->refill_bytes_a5 = refill_output();
        g->fence_visible = G.fence_cpu != NULL;
        g->fence_before = g->fence_visible ? *G.fence_cpu : 0;
        if (g17tc_gen_presubmit_verdict(g) == G17TC_GEN_PASS) {
            submit_and_wait(g->signal_value, g);
            /* after a timeout the pixels are diagnostic only, as in the single run */
            if ((g->wait == G17TC_WAIT_SIGNALLED || g->wait == G17TC_WAIT_TIMEOUT) && capture_output()) {
                g->have_image = 1;
                g->output = G.output;
                g->oracle = G.oracle;
                memcpy(g->sha256, G.rgba_sha, 32);
                g->matches_linux = (uint32_t)G.matches_linux;
            }
        }
        v = g17tc_repeat_commit(&g_repeat);
        step_begin("repeat_gen");
        g17tc_gen_json(&L, g);
        step_end();
        if (v != G17TC_GEN_PASS)
            return fail(g17tc_gen_exit_code(v), g17tc_gen_reason(v));
    }
    if (!g17tc_repeat_passed(&g_repeat))
        return fail(EXIT_OUTPUT, "repeat: fewer generations passed than requested");
    return EXIT_PASS;
}

/* ---------------------------------------------------------------- receipt */

static void receipt_build(struct g17tc_json *R)
{
    const struct g17tc_plan *p = &g_plan;
    char text[1200];
    uint32_t i;

    g17tc_json_init(R, g_receipt_buf, sizeof(g_receipt_buf));
    g17tc_json_obj_begin(R, NULL);
    g17tc_json_str(R, "tool", "g17-triangle-client");
    g17tc_json_str(R, "tool_version", G17TC_VERSION);
    g17tc_json_str(R, "run_id", G.run_id);
    g17tc_json_str(R, "result", G.dry_run && G.exit_code == EXIT_PASS ? "dry_run"
                                : G.exit_code == EXIT_PASS              ? "pass"
                                                                        : "fail");
    g17tc_json_u64(R, "exit_code", (uint64_t)G.exit_code);
    g17tc_json_str(R, "failure", G.failure);
    g17tc_json_str(R, "teardown", G.teardown);

    g17tc_json_obj_begin(R, "options");
    g17tc_json_str(R, "map_mode", G.map_mode == G17TC_MAP_EXACT ? "exact" : "block64");
    g17tc_json_u64(R, "submit_private_version", G.submit_version);
    g17tc_json_u64(R, "timeout_ms", G.timeout_ms);
    g17tc_json_hex(R, "dma_va", G.dma_va);
    g17tc_json_bool(R, "ro_as_rw", G.ro_as_rw);
    g17tc_json_bool(R, "no_exec", G.no_exec);
    g17tc_json_bool(R, "dry_run", G.dry_run);
    w2u(G.pnp_id, text, sizeof(text));
    g17tc_json_str(R, "pnp_instance", text);
    g17tc_json_str(R, "description_match", G.description);
    g17tc_json_obj_end(R);

    g17tc_json_obj_begin(R, "inputs");
    w2u(G.bundle_path, text, sizeof(text));
    g17tc_json_str(R, "bundle_path", text);
    g17tc_json_u64(R, "bundle_bytes", G.bundle_size);
    g17tc_json_digest(R, "bundle_sha256", G.bundle_sha);
    g17tc_json_hex(R, "bundle_fnv1a64", G.bundle.fnv);
    g17tc_json_u64(R, "pages", G.bundle.page_count);
    g17tc_json_u64(R, "ro_pages", G.bundle.read_only);
    g17tc_json_u64(R, "rw_pages", G.bundle.read_write);
    g17tc_json_u64(R, "output_pages", G.bundle.output_pages);
    g17tc_json_obj_end(R);

    g17tc_json_obj_begin(R, "adapter");
    g17tc_json_hex32(R, "luid_high", (uint32_t)G.luid.HighPart);
    g17tc_json_hex32(R, "luid_low", G.luid.LowPart);
    g17tc_json_str(R, "description", G.adapter_description);
    g17tc_json_bool(R, "pnp_match", G.pnp_matched);
    g17tc_json_bool(R, "description_match", G.description_matched);
    g17tc_json_hex32(R, "identity_magic", G.identity.magic);
    g17tc_json_hex32(R, "chip_id", G.identity.chip_id);
    g17tc_json_u64(R, "gpu_generation", G.identity.gpu_generation);
    g17tc_json_u64(R, "contract_version", G.identity.contract_version);
    g17tc_json_u64(R, "submit_private_max_version", G.identity.submit_private_max_version);
    g17tc_json_obj_end(R);

    g17tc_json_obj_begin(R, "plan");
    g17tc_json_u64(R, "runs", p->run_count);
    g17tc_json_u64(R, "segments", p->segment_count);
    g17tc_json_u64(R, "reservations", p->reservation_count);
    g17tc_json_hex(R, "data_bytes", p->data_bytes);
    g17tc_json_hex(R, "gap_bytes", p->gap_bytes);
    g17tc_json_hex(R, "usc_exec_base", p->usc_base);
    g17tc_json_arr_begin(R, "reservation_list");
    for (i = 0; i < p->reservation_count; i++) {
        g17tc_json_obj_begin(R, NULL);
        g17tc_json_hex(R, "base", p->reservation[i].base);
        g17tc_json_hex(R, "size", p->reservation[i].size);
        g17tc_json_obj_end(R);
    }
    g17tc_json_arr_end(R);
    g17tc_json_obj_end(R);

    g17tc_json_arr_begin(R, "allocations");
    for (i = 0; i <= p->segment_count; i++) {
        const struct alloc_state *a = i < p->segment_count ? &g_seg[i] : &G.dma;
        g17tc_json_obj_begin(R, NULL);
        g17tc_json_u64(R, "index", i);
        g17tc_json_str(R, "what", i < p->segment_count ? "bundle_segment" : "dma_buffer");
        if (i < p->segment_count) {
            const struct g17tc_segment *s = &p->segment[i];
            g17tc_json_hex(R, "va", s->va);
            g17tc_json_hex(R, "map_bytes", s->map_bytes);
            g17tc_json_hex(R, "alloc_bytes", s->alloc_bytes);
            g17tc_json_str(R, "flags", s->flags == AGXW_G17_BUNDLE_RO ? "RO" : "RW");
            g17tc_json_bool(R, "usc_window", (int)s->exec);
            g17tc_json_u64(R, "first_page", s->first_page);
            g17tc_json_u64(R, "page_count", s->page_count);
        } else {
            g17tc_json_hex(R, "va", G.dma.map_va);
            g17tc_json_hex(R, "map_bytes", G17TC_WDDM_GRANULE);
            g17tc_json_hex(R, "alloc_bytes", G17TC_WDDM_GRANULE);
            g17tc_json_str(R, "flags", "RO");
        }
        g17tc_json_hex(R, "protection", a->protection);
        g17tc_json_hex(R, "driver_protection", a->driver_protection);
        g17tc_json_hex32(R, "hAllocation", a->handle);
        g17tc_json_hex32(R, "create_ntstatus", (uint32_t)a->create_status);
        g17tc_json_hex32(R, "lock_ntstatus", (uint32_t)a->lock_status);
        g17tc_json_hex32(R, "map_ntstatus", (uint32_t)a->map_status);
        g17tc_json_hex(R, "mapped_va", a->mapped_va);
        g17tc_json_bool(R, "va_honoured", a->mapped_va != 0 && a->mapped_va == a->map_va);
        g17tc_json_bool(R, "upload_verified", a->verified);
        g17tc_json_obj_end(R);
    }
    g17tc_json_arr_end(R);

    g17tc_json_obj_begin(R, "kmd_validators_today");
    g17tc_json_str(R, "note", "advisory: in-tree validators as compiled today; they never block the run");
    g17tc_json_bool(R, "context_private_accepted", G.advisory.context_private == 0);
    g17tc_json_bool(R, "submit_private_accepted", G.advisory.submit_private == 0);
    g17tc_json_u64(R, "va_protection_refusals", G.advisory.va_protection_fail);
    g17tc_json_u64(R, "segments_outside_j813_profile_user_range", G.advisory.segments_not_j813_user);
    g17tc_json_u64(R, "segments_outside_39bit_user_window", G.advisory.segments_not_g14_user);
    g17tc_json_bool(R, "dma_buffer_in_j813_user_range", G.advisory.dma_j813_user);
    g17tc_json_obj_end(R);

    g17tc_json_obj_begin(R, "submit");
    g17tc_json_hex(R, "dma_va", g_plan.dma_va);
    g17tc_json_u64(R, "command_length", G17TC_DMA_BYTES);
    g17tc_json_u64(R, "cmdbuf_bytes", G17TC_CMDBUF_BYTES);
    g17tc_json_u64(R, "render_payload_bytes", sizeof(struct agxw_g17_uapi_cmd_render));
    g17tc_json_digest(R, "dma_sha256", G.dma_sha);
    g17tc_json_u64(R, "private_version", G.submit_version);
    g17tc_json_u64(R, "private_bytes", G.private_bytes);
    g17tc_json_u64(R, "read_ranges", G.private_ranges);
    g17tc_json_hex32(R, "submit_ntstatus", (uint32_t)G.submit_status);
    g17tc_json_hex32(R, "signal_ntstatus", (uint32_t)G.signal_status);
    g17tc_json_obj_end(R);

    g17tc_json_obj_begin(R, "fence");
    g17tc_json_hex32(R, "hSyncObject", G.fence);
    g17tc_json_u64(R, "signal_value", G.signal_value);
    g17tc_json_u64(R, "cpu_value_after_wait", G.fence_value_after);
    g17tc_json_obj_end(R);

    g17tc_json_obj_begin(R, "wait");
    g17tc_json_str(R, "result", G.wait_result);
    g17tc_json_hex32(R, "ntstatus", (uint32_t)G.wait_status);
    g17tc_json_u64(R, "elapsed_ms", G.wait_ms);
    g17tc_json_u64(R, "timeout_ms", G.timeout_ms);
    g17tc_json_obj_end(R);

    g17tc_json_obj_begin(R, "upload");
    g17tc_json_bool(R, "verified", G.upload_ok);
    g17tc_json_digest(R, "uploaded_pages_sha256", G.upload_sha);
    g17tc_json_u64(R, "output_precheck_bytes_a5", G.precheck_a5_bytes);
    g17tc_json_obj_end(R);

    if (G.have_rgba) {
        g17tc_json_obj_begin(R, G.timed_out ? "output_after_timeout" : "output");
        g17tc_json_str(R, "classification", G.output.name);
        g17tc_json_u64(R, "bytes_a5", G.output.bytes_a5);
        g17tc_json_u64(R, "pixels_a5", G.output.pixels_a5);
        g17tc_json_str(R, "image", "triangle.rgba");
        g17tc_json_obj_end(R);
        g17tc_json_obj_begin(R, "oracle");
        g17tc_json_u64(R, "foreground", G.oracle.foreground);
        g17tc_json_u64(R, "background", G.oracle.background);
        g17tc_json_u64(R, "unexpected", G.oracle.unexpected);
        g17tc_json_u64(R, "wrong", G.oracle.wrong);
        g17tc_json_bool(R, "passed", (int)G.oracle.passed);
        g17tc_json_str(R, "expected", "18432/47104/0/0");
        g17tc_json_obj_end(R);
        g17tc_json_digest(R, "sha256", G.rgba_sha);
    } else {
        g17tc_json_null(R, "output");
        g17tc_json_null(R, "oracle");
        g17tc_json_null(R, "sha256");
    }
    g17tc_json_digest(R, "linux_sha256", k_linux_rgba_sha256);
    g17tc_json_bool(R, "matches_linux", G.have_rgba && !G.timed_out && G.matches_linux);
    if (G.repeat > 1)
        g17tc_repeat_json(R, "repeat", &g_repeat, G.fail_image);

    g17tc_json_raw(R, "steps", g_steps_buf, STEPS.len);
    {
        static const char close_arr[] = "]";
        /* STEPS holds an open array; close it in the receipt copy only. */
        if (R->len + 2 <= R->cap) {
            memcpy(R->buf + R->len, close_arr, 1);
            R->len += 1;
        } else {
            R->overflow = 1;
        }
    }
    g17tc_json_obj_end(R);
    g17tc_json_finish(R);
}

static int write_receipt(void)
{
    struct g17tc_json R;
    DWORD err;
    receipt_build(&R);
    if (R.overflow) {
        step_begin("write_receipt");
        g17tc_json_str(&L, "result", "overflow");
        step_end();
        return -1;
    }
    if (write_file_atomic(L"receipt.json", g_receipt_buf, R.len, &err)) {
        step_begin("write_receipt");
        g17tc_json_str(&L, "result", "error");
        g17tc_json_u64(&L, "win32_error", err);
        step_end();
        return -1;
    }
    return 0;
}

/* --------------------------------------------------------------- teardown */

static void teardown(void)
{
    uint32_t i;
    kmt_status st;

    step_begin("teardown");
    if (G.context) {
        struct kmt_destroycontext d = {G.context};
        g17tc_json_hex32(&L, "destroy_context", (uint32_t)K.DestroyContext(&d));
    }
    if (G.fence) {
        struct kmt_destroysyncobj d = {G.fence};
        g17tc_json_hex32(&L, "destroy_fence", (uint32_t)K.DestroySynchronizationObject(&d));
    }
    g17tc_json_arr_begin(&L, "unlock");
    for (i = 0; i <= g_plan.segment_count; i++) {
        struct alloc_state *a = i < g_plan.segment_count ? &g_seg[i] : &G.dma;
        if (a->cpu != NULL) {
            struct kmt_unlock2 u = {G.device, a->handle};
            g17tc_json_hex32(&L, NULL, (uint32_t)K.Unlock2(&u));
            a->cpu = NULL;
        }
    }
    g17tc_json_arr_end(&L);
    g17tc_json_arr_begin(&L, "free_gpu_va");
    for (i = 0; i < G.reservations_made; i++) {
        struct kmt_freegpuva f;
        memset(&f, 0, sizeof(f));
        f.hAdapter = G.adapter;
        if (i < g_plan.reservation_count) {
            f.BaseAddress = g_plan.reservation[i].base;
            f.Size = g_plan.reservation[i].size;
        } else {
            f.BaseAddress = g_plan.dma_va;
            f.Size = G17TC_WDDM_GRANULE;
        }
        g17tc_json_hex32(&L, NULL, (uint32_t)K.FreeGpuVirtualAddress(&f));
    }
    g17tc_json_arr_end(&L);
    g17tc_json_arr_begin(&L, "destroy_allocation");
    for (i = 0; i <= g_plan.segment_count; i++) {
        struct alloc_state *a = i < g_plan.segment_count ? &g_seg[i] : &G.dma;
        if (a->handle) {
            struct kmt_destroyallocation2 d;
            memset(&d, 0, sizeof(d));
            d.hDevice = G.device;
            d.phAllocationList = &a->handle;
            d.AllocationCount = 1;
            g17tc_json_hex32(&L, NULL, (uint32_t)K.DestroyAllocation2(&d));
        }
    }
    g17tc_json_arr_end(&L);
    if (G.paging_queue) {
        struct kmt_destroypagingqueue d = {G.paging_queue};
        g17tc_json_hex32(&L, "destroy_paging_queue", (uint32_t)K.DestroyPagingQueue(&d));
    }
    if (G.device) {
        struct kmt_destroydevice d = {G.device};
        g17tc_json_hex32(&L, "destroy_device", (uint32_t)K.DestroyDevice(&d));
    }
    if (G.adapter) {
        struct kmt_closeadapter c = {G.adapter};
        st = K.CloseAdapter(&c);
        g17tc_json_hex32(&L, "close_adapter", (uint32_t)st);
    }
    step_end();
    if (G.event)
        CloseHandle(G.event);
}

/* ------------------------------------------------------------ --get-params */

/* After the usual adapter selection (discover_adapter, open_adapter) only the
 * reads the Honeykrisp D3DKMT winsys makes before CreateDevice: the identity
 * query and one GET_PARAMS escape on the adapter (g17tc_params.c), then
 * CloseAdapter. No device, allocation or submit. FAILURE-MODEL.md section 22. */

static pfn_Escape K_Escape;
static struct g17tc_gp g_gp;
static struct {
    uint32_t selected, identity_written, params_written, closed;
    kmt_status close_status;
} GP;

/* Forwarders: g17tc_get_params fills every argument field (the host test's
 * mock KMD checks them); these only call gdi32 and log the step. */
static kmt_status gp_query_adapter_info(void *ctx, struct kmt_queryadapterinfo *q)
{
    kmt_status st;
    (void)ctx;
    st = K.QueryAdapterInfo(q);
    step_begin("query_identity");
    step_call("D3DKMTQueryAdapterInfo", st);
    g17tc_json_str(&L, "type", "KMTQAITYPE_UMDRIVERPRIVATE");
    g17tc_json_hex32(&L, "hAdapter", q->hAdapter);
    g17tc_json_u64(&L, "bytes", q->PrivateDriverDataSize);
    step_end();
    return st;
}

static kmt_status gp_escape(void *ctx, const struct kmt_escape *e)
{
    kmt_status st;
    (void)ctx;
    st = K_Escape(e);
    step_begin("get_params_escape");
    step_call("D3DKMTEscape", st);
    g17tc_json_str(&L, "op", "AGXW_ESC_GET_PARAMS");
    g17tc_json_hex32(&L, "hAdapter", e->hAdapter);
    g17tc_json_hex32(&L, "hDevice", e->hDevice);
    g17tc_json_u64(&L, "bytes", e->PrivateDriverDataSize);
    step_end();
    return st;
}

static int run_get_params(void)
{
    struct g17tc_gp_ops ops = {NULL, 0, gp_query_adapter_info, gp_escape};
    uint32_t i, not_reached = 0;
    int st = g17tc_sha256_selftest();

    step_begin("sha256_selftest");
    g17tc_json_bool(&L, "ok", st == 0);
    g17tc_json_u64(&L, "failed_vector", (uint64_t)st);
    step_end();
    if (st != 0)
        return fail(EXIT_SELFTEST, "SHA-256 known-answer self test failed");
    if (load_d3dkmt())
        return G.exit_code;
    K_Escape = (pfn_Escape)(void *)GetProcAddress(G.gdi32, "D3DKMTEscape");
    step_begin("load_d3dkmt_escape");
    g17tc_json_bool(&L, "D3DKMTEscape", K_Escape != NULL);
    step_end();
    if (K_Escape == NULL)
        return fail(EXIT_SETUP, "gdi32.dll D3DKMTEscape unavailable");
    if (discover_adapter())
        return G.exit_code;
    GP.selected = 1;
    if (open_adapter())
        return G.exit_code;

    ops.adapter = G.adapter;
    g17tc_get_params(&ops, &g_gp);

    step_begin("get_params_checks");
    g17tc_json_arr_begin(&L, "failed");
    for (i = 0; i < G17TC_GP_CHECKS; i++) {
        if (g_gp.check[i] == G17TC_GP_FAIL)
            g17tc_json_str(&L, NULL, g17tc_gp_check_name(i));
        not_reached += g_gp.check[i] == G17TC_GP_NOT_REACHED;
    }
    g17tc_json_arr_end(&L);
    g17tc_json_u64(&L, "not_reached", not_reached);
    if (g_gp.identity_valid)
        g17tc_json_digest(&L, "identity_sha256", g_gp.identity_sha256);
    if (g_gp.params_valid) {
        g17tc_json_digest(&L, "params_sha256", g_gp.params_sha256);
        g17tc_json_bool(&L, "kmd_params_rebuild_matches", (int)g_gp.rebuild.matches);
    }
    g17tc_json_u64(&L, "exit_code", (uint64_t)g_gp.exit_code);
    step_end();
    if (g_gp.exit_code != EXIT_PASS)
        return fail(g_gp.exit_code, g_gp.failure);
    return EXIT_PASS;
}

static void gp_write(const WCHAR *name, const char *uname, const void *data, size_t size, uint32_t *written)
{
    DWORD err = 0;
    int ok = write_file_atomic(name, data, size, &err) == 0;
    step_begin("write_file");
    g17tc_json_str(&L, "file", uname);
    g17tc_json_u64(&L, "bytes", size);
    g17tc_json_bool(&L, "ok", ok);
    if (!ok)
        g17tc_json_u64(&L, "win32_error", err);
    step_end();
    *written = (uint32_t)ok;
    if (!ok)
        fail(EXIT_WRITE, "cannot write an output file");
}

static int gp_write_receipt(void)
{
    struct g17tc_json R;
    struct g17tc_gp_env env;
    char pnp[512];
    DWORD err;

    memset(&env, 0, sizeof(env));
    w2u(G.pnp_id, pnp, sizeof(pnp));
    env.tool_version = G17TC_VERSION;
    env.run_id = G.run_id;
    env.pnp_instance = pnp;
    env.description_match = G.description;
    env.adapter_description = G.adapter_description;
    env.luid_low = G.luid.LowPart;
    env.luid_high = G.luid.HighPart;
    env.adapter_selected = GP.selected;
    env.pnp_matched = (uint32_t)G.pnp_matched;
    env.description_matched = (uint32_t)G.description_matched;
    env.hadapter = G.adapter;
    env.exit_code = G.exit_code;
    env.failure = G.failure;
    env.identity_written = GP.identity_written;
    env.params_written = GP.params_written;
    env.closed = GP.closed;
    env.close_ntstatus = GP.close_status;
    env.steps = g_steps_buf;
    env.steps_len = STEPS.len;
    if (g17tc_gp_receipt(&R, g_receipt_buf, sizeof(g_receipt_buf), &g_gp, &env) != 0) {
        step_begin("write_receipt");
        g17tc_json_str(&L, "result", "overflow");
        step_end();
        return -1;
    }
    if (write_file_atomic(L"receipt.json", g_receipt_buf, R.len, &err)) {
        step_begin("write_receipt");
        g17tc_json_str(&L, "result", "error");
        g17tc_json_u64(&L, "win32_error", err);
        step_end();
        return -1;
    }
    return 0;
}

static void gp_main(void)
{
    static const WCHAR *const names[3] = {L"receipt.json", L"identity.bin", L"params.bin"};
    int code;

    remove_outputs(names, 3);
    code = run_get_params();
    if (code != EXIT_PASS && G.exit_code == EXIT_PASS)
        G.exit_code = code;
    if (g_gp.identity_valid)
        gp_write(L"identity.bin", "identity.bin", g_gp.identity_bytes, sizeof(g_gp.identity_bytes),
                 &GP.identity_written);
    if (g_gp.params_valid)
        gp_write(L"params.bin", "params.bin", g_gp.params_bytes, sizeof(g_gp.params_bytes), &GP.params_written);
    if (G.adapter != 0) {
        struct kmt_closeadapter c = {G.adapter};
        GP.close_status = K.CloseAdapter(&c);
        GP.closed = 1;
        step_begin("close_adapter");
        step_call("D3DKMTCloseAdapter", GP.close_status);
        step_end();
    }
    if (gp_write_receipt() != 0 && G.exit_code == EXIT_PASS)
        G.exit_code = EXIT_WRITE;
    step_begin("exit");
    g17tc_json_u64(&L, "exit_code", (uint64_t)G.exit_code);
    g17tc_json_str(&L, "result", G.exit_code == EXIT_PASS ? "pass" : "fail");
    step_end();
    ExitProcess((UINT)G.exit_code);
}

/* ------------------------------------------------------------------- main */

static int prepare_inputs(void)
{
    struct g17tc_sha256 sh;
    char path[1200];
    int r, st;
    uint32_t i;

    st = g17tc_sha256_selftest();
    step_begin("sha256_selftest");
    g17tc_json_bool(&L, "ok", st == 0);
    g17tc_json_u64(&L, "failed_vector", (uint64_t)st);
    step_end();
    if (st != 0)
        return fail(EXIT_SELFTEST, "SHA-256 known-answer self test failed");

    w2u(G.bundle_path, path, sizeof(path));
    r = read_file(G.bundle_path, &G.bundle_data, &G.bundle_size);
    step_begin("read_bundle");
    g17tc_json_str(&L, "path", path);
    g17tc_json_i64(&L, "result", r);
    g17tc_json_u64(&L, "bytes", G.bundle_size);
    if (r != 0)
        g17tc_json_u64(&L, "win32_error", GetLastError());
    step_end();
    if (r != 0)
        return fail(EXIT_INPUT, "cannot read the bundle");

    r = agxw_g17_bundle_parse(G.bundle_data, G.bundle_size, &G.bundle);
    g17tc_sha256(G.bundle_data, G.bundle_size, G.bundle_sha);
    step_begin("parse_bundle");
    g17tc_json_i64(&L, "result", r);
    g17tc_json_u64(&L, "pages", G.bundle.page_count);
    g17tc_json_u64(&L, "ro_pages", G.bundle.read_only);
    g17tc_json_u64(&L, "rw_pages", G.bundle.read_write);
    g17tc_json_u64(&L, "output_pages", G.bundle.output_pages);
    g17tc_json_hex(&L, "pixel_va", G.bundle.pixel_va);
    g17tc_json_digest(&L, "sha256", G.bundle_sha);
    g17tc_json_bool(&L, "sha256_matches_known_answer", memcmp(G.bundle_sha, k_bundle_sha256, 32) == 0);
    step_end();
    if (r != AGXW_G17_BUNDLE_OK)
        return fail(EXIT_INPUT, "bundle failed validation");
    if (memcmp(G.bundle_sha, k_bundle_sha256, 32) != 0)
        return fail(EXIT_INPUT, "bundle SHA-256 is not the J813 triangle bundle");

    g17tc_sha256_init(&sh);
    for (i = 0; i < G.bundle.page_count; i++) {
        uint64_t va;
        uint32_t flags;
        const uint8_t *page;
        agxw_g17_bundle_page(&G.bundle, i, &va, &flags, &page);
        g17tc_digest_page(&sh, va, flags, page);
    }
    g17tc_sha256_final(&sh, G.expected_upload_sha);

    r = g17tc_plan_build(&G.bundle, G.map_mode, G17TC_USC_BASE, G.dma_va, &g_plan);
    step_begin("plan");
    g17tc_json_str(&L, "result", g17tc_plan_result_name(r));
    g17tc_json_str(&L, "map_mode", G.map_mode == G17TC_MAP_EXACT ? "exact" : "block64");
    g17tc_json_u64(&L, "runs", g_plan.run_count);
    g17tc_json_u64(&L, "segments", g_plan.segment_count);
    g17tc_json_u64(&L, "reservations", g_plan.reservation_count);
    g17tc_json_hex(&L, "gap_bytes", g_plan.gap_bytes);
    g17tc_json_hex(&L, "dma_va", g_plan.dma_va);
    step_end();
    if (r != G17TC_PLAN_OK)
        return fail(EXIT_INPUT, "allocation plan refused");

    if (g17tc_encode_dma(G.dma_bytes, sizeof(G.dma_bytes)) != G17TC_DMA_BYTES)
        return fail(EXIT_INPUT, "DMA encoding failed");
    g17tc_sha256(G.dma_bytes, G17TC_DMA_BYTES, G.dma_sha);
    G.private_bytes = (uint32_t)g17tc_encode_private(&g_plan, G.submit_version, (uint8_t *)g_private_storage,
                                                     sizeof(g_private_storage), &G.private_ranges);
    g17tc_advisory_eval(&g_plan, (const uint8_t *)g_private_storage, G.private_bytes, G.ro_as_rw, G.no_exec,
                        &G.advisory);
    step_begin("encode_submit");
    g17tc_json_u64(&L, "dma_bytes", G17TC_DMA_BYTES);
    g17tc_json_digest(&L, "dma_sha256", G.dma_sha);
    g17tc_json_u64(&L, "private_version", G.submit_version);
    g17tc_json_u64(&L, "private_bytes", G.private_bytes);
    g17tc_json_u64(&L, "read_ranges", G.private_ranges);
    step_end();
    step_begin("kmd_validators_today");
    g17tc_json_bool(&L, "context_private_accepted", G.advisory.context_private == 0);
    g17tc_json_bool(&L, "submit_private_accepted", G.advisory.submit_private == 0);
    g17tc_json_u64(&L, "va_protection_refusals", G.advisory.va_protection_fail);
    g17tc_json_u64(&L, "segments_outside_j813_profile_user_range", G.advisory.segments_not_j813_user);
    g17tc_json_u64(&L, "segments_outside_39bit_user_window", G.advisory.segments_not_g14_user);
    g17tc_json_bool(&L, "dma_buffer_in_j813_user_range", G.advisory.dma_j813_user);
    step_end();
    if (G.private_bytes == 0)
        return fail(EXIT_INPUT, "submit private data encoding refused");
    return 0;
}

static int run(void)
{
    if (prepare_inputs())
        return G.exit_code;
    if (G.dry_run)
        return EXIT_PASS;
    if (load_d3dkmt() || discover_adapter() || open_adapter() || create_device() || setup_memory() ||
        create_context_and_fence())
        return G.exit_code;
    if (G.repeat > 1)
        return run_repeat();
    if (submit_and_wait(1, NULL))
        return G.exit_code;
    read_back(0);
    if (!G.have_rgba)
        return fail(EXIT_OUTPUT, "read-back failed");
    if (G.output.bytes_a5 == AGXW_G17_TRIANGLE_BYTES)
        return fail(EXIT_OUTPUT, "completion signalled but output untouched (all 0xa5)");
    if (G.output.pixels_a5 != 0)
        return fail(EXIT_OUTPUT, "output partially written (some pixels still a5a5a5a5)");
    if (!G.oracle.passed)
        return fail(EXIT_OUTPUT, "output fails the triangle oracle");
    if (!G.matches_linux)
        return fail(EXIT_NOT_BIT_EXACT, "oracle passed but SHA-256 differs from the Linux output");
    return EXIT_PASS;
}

void g17tc_entry(void)
{
    char dec[24];
    int code;
    size_t n;

    G.stdout_handle = GetStdHandle(STD_OUTPUT_HANDLE);
    QueryPerformanceFrequency(&G.qpc_freq);
    QueryPerformanceCounter(&G.qpc_start);
    memcpy(G.run_id, "pid", 3);
    u64_to_dec(GetCurrentProcessId(), dec);
    n = 3 + g17tc_strlen(dec);
    memcpy(G.run_id + 3, dec, g17tc_strlen(dec));
    G.run_id[n++] = '-';
    G.run_id[n++] = 'q';
    u64_to_dec((uint64_t)G.qpc_start.QuadPart, dec);
    memcpy(G.run_id + n, dec, g17tc_strlen(dec) + 1);
    G.wait_result = "not_reached";
    G.teardown = "not_started";
    G.signal_value = 1;
    g17tc_json_init(&STEPS, g_steps_buf, sizeof(g_steps_buf));
    g17tc_json_arr_begin(&STEPS, NULL);

    if (parse_args() != 0) {
        usage();
        ExitProcess(EXIT_USAGE);
    }
    g17tc_repeat_init(&g_repeat, G.repeat);
    step_begin("start");
    g17tc_json_str(&L, "tool", "g17-triangle-client");
    g17tc_json_str(&L, "run_id", G.run_id);
    g17tc_json_bool(&L, "dry_run", G.dry_run);
    g17tc_json_bool(&L, "list_adapters", G.list_only);
    if (G.repeat > 1)
        g17tc_json_u64(&L, "repeat", G.repeat);
    if (G.get_params)
        g17tc_json_bool(&L, "get_params", 1);
    step_end();

    if (G.get_params)
        gp_main(); /* does not return */
    if (G.list_only) {
        code = load_d3dkmt() ? G.exit_code : discover_adapter() ? G.exit_code : EXIT_PASS;
        ExitProcess((UINT)code);
    }
    remove_stale_outputs();
    code = run();
    if (code != EXIT_PASS && G.exit_code == EXIT_PASS)
        G.exit_code = code;
    if (G.timed_out && G.rgba == NULL && g_plan.segment_count != 0)
        read_back(1);
    if (G.have_rgba) {
        DWORD err;
        step_begin("write_image");
        g17tc_json_str(&L, "file", "triangle.rgba");
        g17tc_json_bool(&L, "ok", write_file_atomic(L"triangle.rgba", G.rgba, AGXW_G17_TRIANGLE_BYTES, &err) == 0);
        step_end();
        /* The loop stops at the first failure, so the first failing
         * generation is the last one and G.rgba holds its pixels. */
        if (G.repeat > 1 && g_repeat.first_failed != 0 && g_repeat.first_failed == g_repeat.completed &&
            g_repeat.gen[g_repeat.first_failed - 1].have_image) {
            int ok = write_file_atomic(L"triangle-fail.rgba", G.rgba, AGXW_G17_TRIANGLE_BYTES, &err) == 0;
            step_begin("write_image");
            g17tc_json_str(&L, "file", "triangle-fail.rgba");
            g17tc_json_u64(&L, "gen", g_repeat.first_failed);
            g17tc_json_bool(&L, "ok", ok);
            step_end();
            if (ok)
                G.fail_image = "triangle-fail.rgba";
        }
    }
    /* The receipt is on disk before any teardown call that could block. */
    G.teardown = G.timed_out ? "skipped_after_timeout" : G.dry_run ? "not_needed" : "pending";
    if (write_receipt() != 0 && G.exit_code == EXIT_PASS)
        G.exit_code = EXIT_WRITE;
    if (!G.timed_out && !G.dry_run && G.adapter != 0) {
        teardown();
        G.teardown = "complete";
        if (write_receipt() != 0 && G.exit_code == EXIT_PASS)
            G.exit_code = EXIT_WRITE;
    }
    step_begin("exit");
    g17tc_json_u64(&L, "exit_code", (uint64_t)G.exit_code);
    g17tc_json_str(&L, "result", G.exit_code == EXIT_PASS ? (G.dry_run ? "dry_run" : "pass") : "fail");
    step_end();
    ExitProcess((UINT)G.exit_code);
}
