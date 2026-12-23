/* SPDX-License-Identifier: MIT
 *
 * Host test of the gears test program's portable core (gears_core.c, with
 * ../offscreen-test/otest_core.c linked): one block per logic row of
 * FAILURE-MODES.md marked "host". Rows marked "source" are checks on the text
 * of main.c, window.c and gears_core.c by run-host-tests.sh; rows marked
 * "build" are build.sh's. Written before the code.
 *
 *   gears_core_tests <path of umd/vendor/triton/tritonBlitShaders.h>
 */
#include <math.h> /* the test's own reference only; the core has none */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gears_core.h"

static unsigned g_checks, g_failed;

static void
check(int cond, int row, const char *what)
{
    g_checks++;
    if (!cond) {
        g_failed++;
        printf("FAIL row %d: %s\n", row, what);
    }
}

static int
streq(const char *a, const char *b)
{
    return a != NULL && b != NULL && strcmp(a, b) == 0;
}

/* ------------------------------------------------------------ rows 2, 18: arguments and mode */

static int
parse(const char *const *v, int n, struct gears_args *a, const char **why)
{
    return gears_parse_args(n, (char *const *)v, a, why);
}

static void
rows2_18_args(void)
{
    struct gears_args a;
    const char *why;

    {
        const char *v[] = {"aurora-gears-test.exe"};
        check(parse(v, 1, &a, &why) == 0 && a.mode == GEARS_EMPTY_MODE && why == NULL, 18,
              "no argument at all: the empty command line's window mode");
        check((GEARS_EMPTY_MODE == GEARS_MODE_WINDOW || GEARS_EMPTY_MODE == GEARS_MODE_GDI) &&
                  (GEARS_FLAG_MODE == GEARS_MODE_WINDOW || GEARS_FLAG_MODE == GEARS_MODE_GDI) &&
                  GEARS_EMPTY_MODE != GEARS_FLAG_MODE,
              18, "the two starts give the two window modes, one each");
    }
    {
        const char *v[] = {"x.exe", "--out", "C:\\r\\run1"};
        check(parse(v, 3, &a, &why) == 0 && a.mode == GEARS_MODE_OFFSCREEN && a.out_index == 2 &&
                  streq(a.out, "C:\\r\\run1") && a.frames == GEARS_FRAMES_DEFAULT &&
                  a.timeout_ms == OTEST_TIMEOUT_DEFAULT_MS && why == NULL,
              2, "--out alone: mode 1 with the defaults (96 frames, 60000 ms)");
    }
    {
        const char *v[] = {"x.exe", "--frames", "9", "--out", "o", "--timeout-ms", "600000"};
        check(parse(v, 7, &a, &why) == 0 && a.frames == 9 && a.timeout_ms == 600000 && a.out_index == 4, 2,
              "every option, any order, at the bounds");
    }
    {
        const char *v[] = {"x.exe", "--out", "o", "--frames", "1000"};
        check(parse(v, 5, &a, &why) == 0 && a.frames == 1000, 2, "--frames 1000 is the top");
    }
    static const char *const bad_frames[] = {"8", "1001", "0", "09", "+10", "-10", "1e2", "", "10 ", "4294967305",
                                             "12a"};
    for (size_t i = 0; i < sizeof bad_frames / sizeof bad_frames[0]; i++) {
        const char *v[] = {"x.exe", "--out", "o", "--frames", bad_frames[i]};
        int rc = parse(v, 5, &a, &why);
        char what[96];
        snprintf(what, sizeof what, "--frames '%s' refused, --out kept, default frames", bad_frames[i]);
        check(rc != 0 && why != NULL && a.out_index == 2 && a.frames == GEARS_FRAMES_DEFAULT &&
                  a.mode == GEARS_MODE_OFFSCREEN,
              2, what);
    }
    static const char *const bad_ms[] = {"999", "600001", "0", "01000", "+1000", "1000.0", ""};
    for (size_t i = 0; i < sizeof bad_ms / sizeof bad_ms[0]; i++) {
        const char *v[] = {"x.exe", "--out", "o", "--timeout-ms", bad_ms[i]};
        char what[96];
        snprintf(what, sizeof what, "--timeout-ms '%s' refused, the default kept", bad_ms[i]);
        check(parse(v, 5, &a, &why) != 0 && why != NULL && a.timeout_ms == OTEST_TIMEOUT_DEFAULT_MS, 2, what);
    }
    {
        const char *v[] = {"x.exe", "--frames", "20"};
        check(parse(v, 3, &a, &why) != 0 && a.out_index == 0 && why != NULL && a.mode == GEARS_MODE_OFFSCREEN, 2,
              "an argument without --out: mode 1, refused (--out is mandatory)");
    }
    {
        const char *v[] = {"x.exe", "--out", "a", "--out", "b"};
        check(parse(v, 5, &a, &why) != 0 && a.out_index == 0 && a.out == NULL, 2,
              "--out twice: refused, no result path");
    }
    {
        const char *v[] = {"x.exe", "--out"};
        check(parse(v, 2, &a, &why) != 0 && a.out_index == 0, 2, "--out without a value");
    }
    {
        const char *v[] = {"x.exe", "--out", "--frames", "20"};
        check(parse(v, 4, &a, &why) != 0 && a.out_index == 0, 2, "--out followed by an option");
    }
    {
        const char *v[] = {"x.exe", "--out", ""};
        check(parse(v, 3, &a, &why) != 0 && a.out_index == 0, 2, "--out empty");
    }
    {
        static char longv[GEARS_OUT_MAX + 2];
        memset(longv, 'a', GEARS_OUT_MAX + 1);
        longv[GEARS_OUT_MAX + 1] = '\0';
        const char *v[] = {"x.exe", "--out", longv};
        check(parse(v, 3, &a, &why) != 0 && a.out_index == 0, 2, "--out of 1025 bytes refused");
        longv[GEARS_OUT_MAX] = '\0';
        check(parse(v, 3, &a, &why) == 0 && a.out_index == 2, 2, "--out of 1024 bytes accepted");
    }
    {
        const char *v[] = {"x.exe", "--out", "o", "--frames", "20", "--frames", "30"};
        check(parse(v, 7, &a, &why) != 0 && a.out_index == 2, 2, "--frames twice refused, --out kept");
    }
    {
        const char *v[] = {"x.exe", "--out", "o", "--window"};
        check(parse(v, 4, &a, &why) != 0 && a.out_index == 2 && a.mode == GEARS_MODE_OFFSCREEN, 18,
              "--window is an unknown argument");
    }
    {
        const char *v[] = {"x.exe", "--out", "o", "--frames", "20", "--timeout-ms", "5000", "x"};
        check(parse(v, 8, &a, &why) != 0 && why != NULL, 2, "more than 7 argv entries refused");
    }
    {
        const char *v[] = {"x.exe", "--OUT", "o"};
        check(parse(v, 3, &a, &why) != 0 && a.out_index == 0, 2, "option names are exact (--OUT unknown)");
    }
    {
        check(gears_parse_args(0, NULL, &a, &why) != 0 && why != NULL && a.mode == GEARS_MODE_OFFSCREEN, 18,
              "argc 0 (no image name) is no window mode");
    }
    /* row 52: the other window mode is exactly the one flag */
    {
        const char *v[] = {"x.exe", GEARS_WINDOW_FLAG};
        check(parse(v, 2, &a, &why) == 0 && a.mode == GEARS_FLAG_MODE && why == NULL, 52,
              "exactly the flag: the flag's window mode");
        check(streq(GEARS_WINDOW_FLAG, "--gdi") && GEARS_EMPTY_MODE == GEARS_MODE_WINDOW &&
                  GEARS_FLAG_MODE == GEARS_MODE_GDI,
              52, "the mapping in force: empty is mode 2 (swap chain), --gdi is mode 3 (GDI)");
    }
    {
        const char *v[] = {"x.exe", GEARS_WINDOW_FLAG, "--out", "o"};
        check(parse(v, 4, &a, &why) != 0 && a.mode == GEARS_MODE_OFFSCREEN && a.out_index == 3, 52,
              "the flag with anything else is mode 1's unknown argument");
    }
    {
        const char *v[] = {"x.exe", "--out", "o", GEARS_WINDOW_FLAG};
        check(parse(v, 4, &a, &why) != 0 && a.mode == GEARS_MODE_OFFSCREEN, 52, "the flag after --out: refused");
    }
    {
        const char *v[] = {"x.exe", "--GDI"};
        check(parse(v, 2, &a, &why) != 0 && a.mode == GEARS_MODE_OFFSCREEN, 52, "--GDI is no flag (exact names)");
    }
    {
        const char *v[] = {"x.exe", GEARS_WINDOW_FLAG, GEARS_WINDOW_FLAG};
        check(parse(v, 3, &a, &why) != 0 && a.mode == GEARS_MODE_OFFSCREEN, 52, "the flag twice: refused");
    }
}

/* ------------------------------------------------------------ row 43: phases and shared outcomes */

static void
row43_phases(void)
{
    static const char *const want[GEARS_PHASE_COUNT] = {
        "args", "output", "image-name", "environment", "load", "shaders", "adapter", "create-device", "identity",
        "resources", "draw", "flush", "wait", "judge", "image", "result", "window-check", "window", "present",
        "blit"};

    for (int p = 0; p < GEARS_PHASE_COUNT; p++) {
        char what[64];
        snprintf(what, sizeof what, "phase %d is %s", p, want[p]);
        check(streq(gears_phase_name(p), want[p]), 43, what);
    }
    check(streq(gears_phase_name(-1), "unknown") && streq(gears_phase_name(GEARS_PHASE_COUNT), "unknown"), 42,
          "outside the list: unknown");
    /* the shared table: the program's words and codes are the off-screen test's */
    check(streq(otest_outcome_word(OTEST_READBACK_DIFFERS), "readback-differs") &&
              otest_outcome_code(OTEST_NO_COMPLETION) == 23,
          43, "outcomes come from otest_core.c");
}

/* ------------------------------------------------------------ row 18: mode 2's refusal */

static void
good_facts(struct gears_window_facts *f)
{
    memset(f, 0, sizeof *f);
    f->session_known = 1;
    f->session = 1;
    f->console_window = 1;
    f->stdin_console = f->stdout_console = f->stderr_console = 1;
    f->station_known = 1;
    strcpy(f->station, "WinSta0");
    f->station_visible = 1;
    f->desktop_known = 1;
    strcpy(f->desktop, "Default");
}

static void
row18_window_refusal(void)
{
    struct gears_window_facts f;

    good_facts(&f);
    check(gears_window_refusal(&f) == NULL, 18, "a double-click in an interactive session: go");
    good_facts(&f);
    f.session = 3;
    strcpy(f.station, "winsta0");
    strcpy(f.desktop, "DEFAULT");
    check(gears_window_refusal(&f) == NULL, 18, "another user session, names case-folded: go");

    static const struct {
        const char *reason;
    } reasons[] = {{"arguments"}, {"session-unknown"}, {"session-0"}, {"no-console-window"}, {"stdin-redirected"},
                   {"stdout-redirected"}, {"stderr-redirected"}, {"window-station-unknown"},
                   {"window-station-not-winsta0"}, {"window-station-invisible"}, {"desktop-unknown"},
                   {"desktop-not-default"}};
    for (size_t i = 0; i < sizeof reasons / sizeof reasons[0]; i++) {
        good_facts(&f);
        switch (i) {
        case 0: f.extra_args = 1; break;
        case 1: f.session_known = 0; break;
        case 2: f.session = 0; break;
        case 3: f.console_window = 0; break;
        case 4: f.stdin_console = 0; break;
        case 5: f.stdout_console = 0; break;
        case 6: f.stderr_console = 0; break;
        case 7: f.station_known = 0; break;
        case 8: strcpy(f.station, "Service-0x0-3e7$"); break;
        case 9: f.station_visible = 0; break;
        case 10: f.desktop_known = 0; break;
        case 11: strcpy(f.desktop, "Winlogon"); break;
        }
        char what[96];
        snprintf(what, sizeof what, "refused: %s", reasons[i].reason);
        check(streq(gears_window_refusal(&f), reasons[i].reason), 18, what);
    }
    /* the guest agent's own start: session 0, CreateNoWindow, redirected output */
    good_facts(&f);
    f.session = 0;
    f.console_window = 0;
    f.stdout_console = 0;
    check(streq(gears_window_refusal(&f), "session-0"), 18, "the agent's start is refused at the first fact");
    good_facts(&f);
    strcpy(f.station, "WinSta0x");
    check(streq(gears_window_refusal(&f), "window-station-not-winsta0"), 18, "WinSta0 is matched whole");
    good_facts(&f);
    strcpy(f.desktop, "Default2");
    check(streq(gears_window_refusal(&f), "desktop-not-default"), 18, "Default is matched whole");
    good_facts(&f);
    f.extra_args = -1;
    check(streq(gears_window_refusal(&f), "arguments"), 18, "a negative argument count is refused too");
    /* the first stage, before user32.dll is loaded */
    good_facts(&f);
    f.station_known = 0;
    f.desktop_known = 0;
    check(gears_window_refusal_first(&f) == NULL, 18, "first stage: good kernel32 facts go on without the user32 ones");
    for (size_t i = 0; i < 7; i++) {
        good_facts(&f);
        f.station_known = 0;
        switch (i) {
        case 0: f.extra_args = 1; break;
        case 1: f.session_known = 0; break;
        case 2: f.session = 0; break;
        case 3: f.console_window = 0; break;
        case 4: f.stdin_console = 0; break;
        case 5: f.stdout_console = 0; break;
        case 6: f.stderr_console = 0; break;
        }
        char what[96];
        snprintf(what, sizeof what, "first stage refuses: %s", reasons[i].reason);
        check(streq(gears_window_refusal_first(&f), reasons[i].reason), 18, what);
    }
}

/* ------------------------------------------------------------ row 32: the core's own math */

static void
row32_math(void)
{
    double worst_sin = 0, worst_cos = 0, worst_atan = 0, worst_sqrt = 0;

    for (int i = -20000; i <= 20000; i++) {
        double x = i * 0.00173 * GEARS_PI;
        double e1 = fabs(gm_sin(x) - sin(x)), e2 = fabs(gm_cos(x) - cos(x));
        if (e1 > worst_sin) worst_sin = e1;
        if (e2 > worst_cos) worst_cos = e2;
    }
    for (int i = -300; i <= 300; i++)
        for (int j = -300; j <= 300; j += 7) {
            double y = i * 0.37, x = j * 0.29;
            if (x == 0 && y == 0)
                continue;
            double e = fabs(gm_atan2(y, x) - atan2(y, x));
            if (e > worst_atan) worst_atan = e;
        }
    for (int i = 0; i <= 100000; i++) {
        double x = i * 0.01337;
        double e = fabs(gm_sqrt(x) - sqrt(x)) / (sqrt(x) > 1 ? sqrt(x) : 1);
        if (e > worst_sqrt) worst_sqrt = e;
    }
    check(worst_sin < 1e-12, 32, "gm_sin within 1e-12 of libm over +-110 rad");
    check(worst_cos < 1e-12, 32, "gm_cos within 1e-12 of libm over +-110 rad");
    check(worst_atan < 1e-12, 32, "gm_atan2 within 1e-12 of libm in all four quadrants");
    check(worst_sqrt < 1e-14, 32, "gm_sqrt within 1e-14 (relative) of libm");
    check(gm_atan2(0, -1) > 3.14159 && gm_atan2(-0.0, 1) == 0 && fabs(gm_atan2(1, 0) - GEARS_PI / 2) < 1e-15 &&
              fabs(gm_atan2(-1, 0) + GEARS_PI / 2) < 1e-15,
          32, "gm_atan2 on the axes");
    check(gm_sqrt(0) == 0 && gm_sqrt(1) == 1 && gm_sqrt(4) == 2, 32, "gm_sqrt exact squares");
}

/* ------------------------------------------------------------ rows 22-27: the shader containers */

/* Reference data: the two containers fxc 10.1 made for the D3D11 library's
 * blit (umd/vendor/triton/tritonBlitShaders.h, /Fh output: decimal bytes). */
struct blob {
    uint8_t b[4096];
    size_t n;
};

static int
load_fxc(const char *path, const char *name, struct blob *out)
{
    static char text[1 << 16];
    FILE *f = path ? fopen(path, "rb") : NULL;
    size_t len;
    char key[96];
    const char *p;

    out->n = 0;
    if (f == NULL)
        return 0;
    len = fread(text, 1, sizeof text - 1, f);
    fclose(f);
    text[len] = '\0';
    snprintf(key, sizeof key, "const BYTE %s[] =", name);
    p = strstr(text, key);
    if (p == NULL || (p = strchr(p, '{')) == NULL)
        return 0;
    for (p++; *p && *p != '}';) {
        if (*p >= '0' && *p <= '9') {
            unsigned v = 0;
            while (*p >= '0' && *p <= '9')
                v = v * 10u + (unsigned)(*p++ - '0');
            if (v > 255 || out->n >= sizeof out->b)
                return 0;
            out->b[out->n++] = (uint8_t)v;
        } else {
            p++;
        }
    }
    return out->n > 32;
}

static uint32_t
rd32(const uint8_t *b, size_t off)
{
    return (uint32_t)b[off] | ((uint32_t)b[off + 1] << 8) | ((uint32_t)b[off + 2] << 16) | ((uint32_t)b[off + 3] << 24);
}

static void
wr32(uint8_t *b, size_t off, uint32_t v)
{
    b[off] = (uint8_t)v;
    b[off + 1] = (uint8_t)(v >> 8);
    b[off + 2] = (uint8_t)(v >> 16);
    b[off + 3] = (uint8_t)(v >> 24);
}

/* The data of the chunk with this four-character code, or NULL. */
static const uint8_t *
chunk(const uint8_t *b, size_t n, const char *fourcc, uint32_t *size)
{
    uint32_t count;

    if (n < 32)
        return NULL;
    count = rd32(b, 28);
    for (uint32_t i = 0; i < count && 32 + 4 * i + 4 <= n; i++) {
        uint32_t off = rd32(b, 32 + 4 * i);
        if (off + 8 <= n && memcmp(b + off, fourcc, 4) == 0) {
            *size = rd32(b, off + 4);
            return off + 8 + *size <= n ? b + off + 8 : NULL;
        }
    }
    return NULL;
}

/* Nonzero when words[0..k) occur in the chunk's words. */
static int
has_words(const uint8_t *code, uint32_t size, const uint32_t *words, size_t k)
{
    for (uint32_t i = 0; i + k * 4 <= size; i += 4) {
        size_t j = 0;
        while (j < k && rd32(code, i + 4 * j) == words[j])
            j++;
        if (j == k)
            return 1;
    }
    return 0;
}

struct sig_elem {
    char name[32];
    uint32_t index, sysval, type, reg;
    uint8_t mask, rw;
};

static int
sig(const uint8_t *b, size_t n, const char *fourcc, struct sig_elem *e, int max)
{
    uint32_t size, count;
    const uint8_t *d = chunk(b, n, fourcc, &size);

    if (d == NULL || size < 8)
        return -1;
    count = rd32(d, 0);
    if (rd32(d, 4) != 8 || count > (uint32_t)max || 8 + 24 * count > size)
        return -1;
    for (uint32_t i = 0; i < count; i++) {
        const uint8_t *q = d + 8 + 24 * i;
        uint32_t no = rd32(q, 0);
        size_t k = 0;
        if (no >= size)
            return -1;
        while (no + k < size && d[no + k] != '\0' && k < sizeof e[i].name - 1) {
            e[i].name[k] = (char)d[no + k];
            k++;
        }
        e[i].name[k] = '\0';
        e[i].index = rd32(q, 4);
        e[i].sysval = rd32(q, 8);
        e[i].type = rd32(q, 12);
        e[i].reg = rd32(q, 16);
        e[i].mask = q[20];
        e[i].rw = q[21];
    }
    return (int)count;
}

/* ---- a small interpreter of the SM5 subset our shaders use (row 26) ----
 * Written from the token format (D3D12TokenizedProgramFormat.hpp), not from
 * the encoder in gears_core.c. Registers: v0..v3, r0..r3, o0..o3, cb0[0..15]. */
struct vm {
    float v[4][4], r[4][4], o[4][4];
    const float *cb; /* 16 float4 */
    const char *error;
};

/* Reads one source operand at code[*i]; returns 0 on an unknown form. */
static int
vm_src(struct vm *m, const uint32_t *code, size_t n, size_t *i, float out[4])
{
    uint32_t t = code[(*i)++];
    uint32_t ncomp = t & 3u, mode = (t >> 2) & 3u, type = (t >> 12) & 0xffu, dims = (t >> 20) & 3u;
    float val[4] = {0, 0, 0, 0};

    if (t & 0x80000000u || ((t >> 22) & 0x1ffu) != 0)
        return 0; /* extended operand or a non-immediate index: not used by us */
    if (type == 4u) { /* immediate32 */
        uint32_t k = ncomp == 1u ? 1u : 4u;
        if (dims != 0 || *i + k > n)
            return 0;
        for (uint32_t c = 0; c < 4; c++) {
            uint32_t w = code[*i + (k == 1u ? 0u : c)];
            memcpy(&val[c], &w, 4);
        }
        *i += k;
        memcpy(out, val, sizeof val);
        return 1;
    }
    if (ncomp != 2u)
        return 0;
    if (type == 8u) { /* cb0[k]: 2-D index */
        if (dims != 2u || *i + 2 > n || code[*i] != 0 || code[*i + 1] > 15u)
            return 0;
        memcpy(val, m->cb + 4u * code[*i + 1], sizeof val);
        *i += 2;
    } else if (type == 0u || type == 1u) {
        if (dims != 1u || *i + 1 > n || code[*i] > 3u)
            return 0;
        memcpy(val, type == 0u ? m->r[code[*i]] : m->v[code[*i]], sizeof val);
        *i += 1;
    } else {
        return 0;
    }
    if (mode == 1u) { /* swizzle */
        uint32_t s = (t >> 4) & 0xffu;
        for (int c = 0; c < 4; c++)
            out[c] = val[(s >> (2 * c)) & 3u];
    } else if (mode == 2u) { /* select one */
        uint32_t c1 = (t >> 4) & 3u;
        for (int c = 0; c < 4; c++)
            out[c] = val[c1];
    } else if (mode == 0u && ((t >> 4) & 0xfu) == 0xfu) { /* a full mask reads xyzw */
        memcpy(out, val, sizeof val);
    } else {
        return 0;
    }
    return 1;
}

static int
vm_dst(const uint32_t *code, size_t n, size_t *i, float **reg, uint32_t *mask, struct vm *m)
{
    uint32_t t = code[(*i)++], type = (t >> 12) & 0xffu;

    if ((t & 3u) != 2u || ((t >> 2) & 3u) != 0 || ((t >> 20) & 3u) != 1u || *i + 1 > n || code[*i] > 3u)
        return 0;
    *mask = (t >> 4) & 0xfu;
    if (type == 0u)
        *reg = m->r[code[*i]];
    else if (type == 2u)
        *reg = m->o[code[*i]];
    else
        return 0;
    (*i)++;
    return *mask != 0;
}

static float
sat(float x)
{
    return x < 0 ? 0 : x > 1 ? 1 : x;
}

/* Runs the program (the SHEX chunk's words); 1 when it reached ret. */
static int
vm_run(struct vm *m, const uint32_t *code, size_t n)
{
    size_t pc = 2;

    if (n < 2 || code[1] != n) {
        m->error = "length";
        return 0;
    }
    while (pc < n) {
        uint32_t op = code[pc] & 0x7ffu, len = (code[pc] >> 24) & 0x7fu, satbit = code[pc] & 0x2000u;
        size_t i = pc + 1, end = pc + len;
        float a[4], b[4], c[4], res[4], *dst = NULL;
        uint32_t mask = 0;

        if (len == 0 || end > n || (code[pc] & 0x80000000u)) {
            m->error = "instruction length";
            return 0;
        }
        switch (op) {
        case 0x6a: case 0x59: case 0x5f: case 0x62: case 0x65: case 0x67: case 0x68:
            pc = end; /* declarations */
            continue;
        case 0x3e:
            return end == n;
        case 0x36: /* mov */
            if (!vm_dst(code, n, &i, &dst, &mask, m) || !vm_src(m, code, n, &i, a)) break;
            memcpy(res, a, sizeof res);
            goto write;
        case 0x10: case 0x11: case 0x34: case 0x38: /* dp3 dp4 max mul */
            if (!vm_dst(code, n, &i, &dst, &mask, m) || !vm_src(m, code, n, &i, a) || !vm_src(m, code, n, &i, b)) break;
            if (op == 0x10 || op == 0x11) {
                float d = a[0] * b[0] + a[1] * b[1] + a[2] * b[2] + (op == 0x11 ? a[3] * b[3] : 0.0f);
                res[0] = res[1] = res[2] = res[3] = d;
            } else {
                for (int k = 0; k < 4; k++)
                    res[k] = op == 0x34 ? (a[k] > b[k] ? a[k] : b[k]) : a[k] * b[k];
            }
            goto write;
        case 0x32: /* mad */
            if (!vm_dst(code, n, &i, &dst, &mask, m) || !vm_src(m, code, n, &i, a) || !vm_src(m, code, n, &i, b) ||
                !vm_src(m, code, n, &i, c)) break;
            for (int k = 0; k < 4; k++)
                res[k] = a[k] * b[k] + c[k];
            goto write;
        default:
            m->error = "opcode outside the subset";
            return 0;
        }
        m->error = "operand";
        return 0;
    write:
        if (i != end) {
            m->error = "operand count";
            return 0;
        }
        for (int k = 0; k < 4; k++)
            if (mask & (1u << k))
                dst[k] = satbit ? sat(res[k]) : res[k];
        pc = end;
    }
    m->error = "no ret";
    return 0;
}

/* The words of a container's SHEX chunk into code[]; the count, 0 if none. */
static size_t
shex_words(const uint8_t *b, size_t n, uint32_t *code, size_t cap)
{
    uint32_t size;
    const uint8_t *d = chunk(b, n, "SHEX", &size);

    if (d == NULL || size % 4 || size / 4 > cap)
        return 0;
    for (uint32_t k = 0; k < size / 4; k++)
        code[k] = rd32(d, 4 * k);
    return size / 4;
}

static uint8_t g_vs[GEARS_DXBC_MAX], g_ps[GEARS_DXBC_MAX];
static size_t g_vs_n, g_ps_n;
static uint32_t g_vs_code[256], g_ps_code[256];
static size_t g_vs_words, g_ps_words;

static void
rows22_27_shaders(const char *fxc_path)
{
    struct blob vs, ps;
    uint8_t h[16];
    int have_vs = load_fxc(fxc_path, "g_tritonBlitVS", &vs), have_ps = load_fxc(fxc_path, "g_tritonBlitPS", &ps);

    check(have_vs && have_ps, 22, "the two fxc containers are read from tritonBlitShaders.h");
    if (have_vs && have_ps) {
        /* row 22: the hash */
        gears_dxbc_hash(vs.b, vs.n, h);
        check(memcmp(h, vs.b + 4, 16) == 0, 22, "our hash of fxc's vertex shader container equals fxc's");
        gears_dxbc_hash(ps.b, ps.n, h);
        check(memcmp(h, ps.b + 4, 16) == 0, 22, "our hash of fxc's pixel shader container equals fxc's");
        check((vs.n - 20) % 64 < 56 && (ps.n - 20) % 64 < 56 && gears_dxbc_tail_checked(vs.n) &&
                  gears_dxbc_tail_checked(ps.n) && !gears_dxbc_tail_checked(20 + 64 + 56) &&
                  !gears_dxbc_tail_checked(20 + 60),
              22, "both fxc containers take the short-tail ending; a 56..63 byte tail is not the checked one");
        /* row 23: the structural rules accept fxc's and refuse broken copies */
        check(gears_dxbc_check(vs.b, vs.n, GEARS_DXBC_VS) == NULL, 23, "fxc's vertex shader container keeps the rules");
        check(gears_dxbc_check(ps.b, ps.n, GEARS_DXBC_PS) == NULL, 23, "fxc's pixel shader container keeps the rules");
        check(gears_dxbc_check(vs.b, vs.n, GEARS_DXBC_PS) != NULL, 23, "a vertex shader is not a pixel shader");
        for (int k = 0; k < 8; k++) {
            struct blob bad = vs;
            const char *what = "";
            switch (k) {
            case 0: bad.b[0] = 'X'; what = "wrong magic refused"; break;
            case 1: wr32(bad.b, 20, 2); what = "version 2 refused"; break;
            case 2: wr32(bad.b, 24, (uint32_t)bad.n + 4); what = "total size larger than the bytes refused"; break;
            case 3: bad.n -= 4; what = "a truncated container refused"; break;
            case 4: wr32(bad.b, 32, (uint32_t)bad.n); what = "a chunk offset past the end refused"; break;
            case 5: wr32(bad.b, 36, rd32(bad.b, 32) + 4); what = "overlapping chunks refused"; break;
            case 6: bad.b[10] ^= 1u; what = "one hash bit flipped refused"; break;
            case 7: bad.b[bad.n - 1] ^= 0x40u; what = "one data bit flipped refused (hash)"; break;
            }
            check(gears_dxbc_check(bad.b, bad.n, GEARS_DXBC_VS) != NULL, 23, what);
        }
        /* row 24: the encoder, word for word against fxc's encoding of the same forms */
        uint32_t size_v, size_p;
        const uint8_t *cv = chunk(vs.b, vs.n, "SHEX", &size_v), *cp = chunk(ps.b, ps.n, "SHEX", &size_p);
        check(cv != NULL && cp != NULL, 24, "the fxc SHEX chunks are found");
        if (cv != NULL && cp != NULL) {
            const uint32_t gflags[] = {gears_tok_op(0x6a, 1, 1u << 11)};
            const uint32_t out_siv[] = {gears_tok_op(0x67, 4, 0), gears_tok_mask(2, 0xf, 1), 0, 1};
            const uint32_t out1[] = {gears_tok_op(0x65, 3, 0), gears_tok_mask(2, 0x3, 1), 1};
            const uint32_t temps[] = {gears_tok_op(0x68, 2, 0), 1};
            const uint32_t mov_swz[] = {gears_tok_op(0x36, 5, 0), gears_tok_mask(2, 0x3, 1), 1,
                                        gears_tok_swz(0, GEARS_SWZ(0, 1, 0, 0), 1), 0};
            const uint32_t mov_imm[] = {gears_tok_op(0x36, 8, 0), gears_tok_mask(2, 0xc, 1), 0, gears_tok_imm(4),
                                        0, 0, 0, 0x3f800000u};
            const uint32_t and_sel[] = {gears_tok_op(0x01, 7, 0), gears_tok_mask(0, 0x4, 1), 0,
                                        gears_tok_sel(1, 0, 1), 0, gears_tok_imm(1), 2};
            const uint32_t mad_imm[] = {gears_tok_op(0x32, 15, 0), gears_tok_mask(2, 0x3, 1), 0,
                                        gears_tok_swz(0, GEARS_SWZ(0, 1, 0, 0), 1), 0, gears_tok_imm(4),
                                        0x40000000u, 0xc0000000u, 0, 0, gears_tok_imm(4), 0xbf800000u, 0x3f800000u, 0, 0};
            const uint32_t ret[] = {gears_tok_op(0x3e, 1, 0)};
            const uint32_t dcl_cb[] = {gears_tok_op(0x59, 4, 0), gears_tok_swz(8, GEARS_SWZ(0, 1, 2, 3), 2), 0, 1};
            const uint32_t in_ps[] = {gears_tok_op(0x62, 3, 2u << 11), gears_tok_mask(1, 0x3, 1), 1};
            const uint32_t out_ps[] = {gears_tok_op(0x65, 3, 0), gears_tok_mask(2, 0xf, 1), 0};
            const uint32_t mad_cb[] = {gears_tok_op(0x32, 11, 0), gears_tok_mask(0, 0x3, 1), 0,
                                       gears_tok_swz(1, GEARS_SWZ(0, 1, 0, 0), 1), 1,
                                       gears_tok_swz(8, GEARS_SWZ(0, 1, 0, 0), 2), 0, 0,
                                       gears_tok_swz(8, GEARS_SWZ(2, 3, 2, 2), 2), 0, 0};
            const uint32_t vs_version[] = {0x00010050u}, ps_version[] = {0x00000050u};
#define WORDS(c, s, w) has_words((c), (s), (w), sizeof(w) / sizeof((w)[0]))
            check(WORDS(cv, size_v, vs_version) && WORDS(cp, size_p, ps_version), 24, "version tokens vs_5_0, ps_5_0");
            check(WORDS(cv, size_v, gflags) && WORDS(cp, size_p, gflags), 24, "dcl_globalFlags refactoringAllowed");
            check(WORDS(cv, size_v, out_siv), 24, "dcl_output_siv o0.xyzw, position");
            check(WORDS(cv, size_v, out1), 24, "dcl_output o1.xy");
            check(WORDS(cv, size_v, temps) && WORDS(cp, size_p, temps), 24, "dcl_temps 1");
            check(WORDS(cv, size_v, mov_swz), 24, "mov o1.xy, r0.xyxx (mask and swizzle)");
            check(WORDS(cv, size_v, mov_imm), 24, "mov o0.zw, l(0,0,0,1.0) (a four-value immediate)");
            check(WORDS(cv, size_v, and_sel), 24, "and r0.z, v0.x, l(2) (select-one and a one-value immediate)");
            check(WORDS(cv, size_v, mad_imm), 24, "mad o0.xy, r0.xyxx, l(..), l(..)");
            check(WORDS(cv, size_v, ret) && WORDS(cp, size_p, ret), 24, "ret");
            check(WORDS(cp, size_p, dcl_cb), 24, "dcl_constantbuffer CB0[1], immediateIndexed");
            check(WORDS(cp, size_p, in_ps), 24, "dcl_input_ps linear v1.xy");
            check(WORDS(cp, size_p, out_ps), 24, "dcl_output o0.xyzw");
            check(WORDS(cp, size_p, mad_cb), 24, "mad r0.xy, v1.xyxx, cb0[0].xyxx, cb0[0].zwzz");
#undef WORDS
        }
    }

    /* our two containers */
    g_vs_n = gears_dxbc_vs(g_vs, sizeof g_vs);
    g_ps_n = gears_dxbc_ps(g_ps, sizeof g_ps);
    check(g_vs_n >= 32 && g_ps_n >= 32, 23, "our containers are built");
    check(gears_dxbc_check(g_vs, g_vs_n, GEARS_DXBC_VS) == NULL, 23, "our vertex shader container keeps the rules");
    check(gears_dxbc_check(g_ps, g_ps_n, GEARS_DXBC_PS) == NULL, 23, "our pixel shader container keeps the rules");
    check(g_vs_n > 0 && gears_dxbc_tail_checked(g_vs_n) && g_ps_n > 0 && gears_dxbc_tail_checked(g_ps_n), 22,
          "our containers take the hash ending checked against fxc");
    {
        uint8_t again[GEARS_DXBC_MAX];
        size_t n2 = gears_dxbc_vs(again, sizeof again);
        check(n2 == g_vs_n && n2 > 0 && memcmp(again, g_vs, n2) == 0, 23, "the vertex shader container is the same every time");
        check(g_vs_n > 0 && gears_dxbc_vs(again, g_vs_n - 1) == 0 && gears_dxbc_ps(again, 16) == 0, 23,
              "a short buffer gives 0");
    }
    /* row 25: the signatures */
    {
        struct sig_elem in[4], out[4], pin[4], pout[4];
        int ni = sig(g_vs, g_vs_n, "ISGN", in, 4), no = sig(g_vs, g_vs_n, "OSGN", out, 4);
        int npi = sig(g_ps, g_ps_n, "ISGN", pin, 4), npo = sig(g_ps, g_ps_n, "OSGN", pout, 4);
        check(ni == 2 && streq(in[0].name, gears_sem_position) && in[0].reg == 0 && in[0].mask == 7 &&
                  in[0].rw == 7 && in[0].type == 3 && in[0].sysval == 0 && in[0].index == 0 &&
                  streq(in[1].name, gears_sem_normal) && in[1].reg == 1 && in[1].mask == 7 && in[1].rw == 7 &&
                  in[1].type == 3,
              25, "VS input: POSITION v0.xyz and NORMAL v1.xyz, float, used xyz");
        check(streq(gears_sem_position, "POSITION") && streq(gears_sem_normal, "NORMAL"), 25,
              "the input layout's names");
        check(no == 2 && streq(out[0].name, "SV_Position") && out[0].sysval == 1 && out[0].reg == 0 &&
                  out[0].mask == 0xf && out[0].rw == 0 && streq(out[1].name, "COLOR") && out[1].sysval == 0 &&
                  out[1].reg == 1 && out[1].mask == 0xf && out[1].rw == 0,
              25, "VS output: SV_Position o0 and COLOR o1, xyzw, all written");
        int same = npi == no && no == 2;
        for (int k = 0; same && k < 2; k++)
            same = streq(pin[k].name, out[k].name) && pin[k].reg == out[k].reg && pin[k].mask == out[k].mask &&
                   pin[k].sysval == out[k].sysval && pin[k].type == out[k].type;
        check(same && pin[0].rw == 0 && pin[1].rw == 0xf, 25,
              "PS input equals the VS output (names, registers, masks); COLOR used, SV_Position not");
        check(npo == 1 && streq(pout[0].name, "SV_Target") && pout[0].reg == 0 && pout[0].mask == 0xf &&
                  pout[0].type == 3 && pout[0].rw == 0,
              25, "PS output: SV_Target o0.xyzw float");
    }
    /* row 24: our programs walk to ret with known opcodes only */
    g_vs_words = shex_words(g_vs, g_vs_n, g_vs_code, 256);
    g_ps_words = shex_words(g_ps, g_ps_n, g_ps_code, 256);
    check(g_vs_words > 2 && g_vs_code[0] == 0x00010050u && g_vs_code[1] == g_vs_words, 24,
          "our VS program: vs_5_0, its length in the second word");
    check(g_ps_words > 2 && g_ps_code[0] == 0x00000050u && g_ps_code[1] == g_ps_words, 24,
          "our PS program: ps_5_0, its length in the second word");

    /* row 26: the programs, executed */
    {
        struct vm m;
        float cb[64];
        memset(cb, 0, sizeof cb);
        /* rows of a world->clip matrix, normal rows, base, light, terms */
        const float mvp[16] = {0.5f, 0, 0, 0.25f, 0, -0.25f, 0, 0.5f, 0, 0, 0.1f, 0.3f, 0, 0, 0, 1};
        memcpy(cb, mvp, sizeof mvp);
        const float nr[12] = {0, -1, 0, 0, 1, 0, 0, 0, 0, 0, 1, 0}; /* a quarter turn about z */
        memcpy(cb + 16, nr, sizeof nr);
        const float rest[12] = {0.8f, 0.4f, 2.0f, 1, 0.6f, 0, 0.8f, 0, 0.25f, 0.75f, 0, 0};
        memcpy(cb + 28, rest, sizeof rest);
        memset(&m, 0, sizeof m);
        m.cb = cb;
        m.v[0][0] = 2; m.v[0][1] = -4; m.v[0][2] = 3;
        m.v[1][0] = 1; m.v[1][1] = 0; m.v[1][2] = 0; /* turns into (0, 1, 0): n.l = 0 */
        int ran = g_vs_words > 0 && vm_run(&m, g_vs_code, g_vs_words);
        check(ran, 26, m.error ? m.error : "our vertex shader runs to ret");
        if (ran) {
            float k = 0.25f + 0.75f * 0.0f;
            check(fabsf(m.o[0][0] - (1.0f + 0.25f)) < 1e-6f && fabsf(m.o[0][1] - (1.0f + 0.5f)) < 1e-6f &&
                      fabsf(m.o[0][2] - (0.3f + 0.3f)) < 1e-6f && fabsf(m.o[0][3] - 1.0f) < 1e-6f,
                  26, "VS: clip = rows . (x, y, z, 1)");
            check(fabsf(m.o[1][0] - 0.8f * k) < 1e-6f && fabsf(m.o[1][1] - 0.4f * k) < 1e-6f &&
                      fabsf(m.o[1][2] - sat(2.0f * k)) < 1e-6f && m.o[1][3] == 1.0f,
                  26, "VS: a normal turned edge-on to the light gets the ambient term only, w = 1");
        }
        memset(&m, 0, sizeof m);
        m.cb = cb;
        m.v[1][0] = 0; m.v[1][1] = -1; m.v[1][2] = 0; /* turns into (1, 0, 0): n.l = 0.6 */
        ran = g_vs_words > 0 && vm_run(&m, g_vs_code, g_vs_words);
        if (ran) {
            float k = 0.25f + 0.75f * 0.6f;
            check(fabsf(m.o[1][0] - 0.8f * k) < 1e-6f && fabsf(m.o[1][1] - 0.4f * k) < 1e-6f &&
                      m.o[1][2] == 1.0f,
                  26, "VS: the normal rows turn the normal; diffuse adds; saturate clips at 1");
        } else {
            check(0, 26, "our vertex shader runs to ret (second vertex)");
        }
        memset(&m, 0, sizeof m);
        m.cb = cb;
        m.v[1][2] = -1; /* (0, 0, -1): n.l < 0, clamped to 0 */
        ran = g_vs_words > 0 && vm_run(&m, g_vs_code, g_vs_words);
        check(ran && fabsf(m.o[1][0] - 0.8f * 0.25f) < 1e-6f, 26, "VS: a normal facing away gets the ambient term only");
        memset(&m, 0, sizeof m);
        m.cb = cb;
        m.v[1][0] = 0.1f; m.v[1][1] = 0.2f; m.v[1][2] = 0.3f; m.v[1][3] = 0.4f;
        ran = g_ps_words > 0 && vm_run(&m, g_ps_code, g_ps_words);
        check(ran && m.o[0][0] == 0.1f && m.o[0][1] == 0.2f && m.o[0][2] == 0.3f && m.o[0][3] == 0.4f, 26,
              "PS: the colour passes through");
        /* the declared interpolation of COLOR is constant (flat shading) */
        const uint32_t flat[] = {0x03000862u, 0x001010f2u, 1};
        uint32_t size;
        const uint8_t *code = chunk(g_ps, g_ps_n, "SHEX", &size);
        check(code != NULL && has_words(code, size, flat, 3), 26, "PS: dcl_input_ps constant v1.xyzw");
    }

    /* row 27: a container refused on the machine ends 50 and names the shader */
    {
        static const char *const calls[3] = {"CreateVertexShader", "CreatePixelShader", "CreateInputLayout"};
        static const char *const names[3] = {"vertex shader", "pixel shader", "vertex shader"};
        uint8_t hash[16];
        char msg[GEARS_MESSAGE_MAX + 8];
        memset(hash, 0xa5, sizeof hash);
        for (int c = 0; c < 3; c++) {
            struct gears_result r;
            char what[96];
            gears_result_init(&r, OTEST_PASS, GEARS_PHASE_DRAW);
            gears_shader_rejected(&r, c, GEARS_SHADER_COMPILED, 0x80070057u /* E_INVALIDARG: the stand-in refusal */, 0,
                                  1, hash, msg, sizeof msg);
            snprintf(what, sizeof what, "%s refused on a live device: 50, shader-rejected, named", calls[c]);
            check(r.outcome == OTEST_SETUP_ERROR && r.phase == GEARS_PHASE_RESOURCES &&
                      streq(r.cause, "shader-rejected") && streq(r.call, calls[c]) && r.have_hr &&
                      r.hr == 0x80070057u && r.have_removed && r.removed == 0 && r.message == msg &&
                      strstr(msg, names[c]) != NULL && strstr(msg, "compiled DXBC") != NULL &&
                      strstr(msg, "a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5") != NULL,
                  27, what);
            gears_result_init(&r, OTEST_PASS, GEARS_PHASE_DRAW);
            gears_shader_rejected(&r, c, GEARS_SHADER_COMPILED, 0x887A0005u, 0x887A0005u, 1, hash, msg, sizeof msg);
            snprintf(what, sizeof what, "%s with the device removed: 22 (before any Flush)", calls[c]);
            check(r.outcome == OTEST_DEVICE_LOST_BEFORE_SUBMIT && streq(r.cause, "shader-rejected") &&
                      streq(r.call, calls[c]),
                  27, what);
        }
        {
            struct gears_result r;
            gears_result_init(&r, OTEST_PASS, GEARS_PHASE_DRAW);
            gears_shader_rejected(&r, GEARS_CALL_PS, GEARS_SHADER_COMPILED, 0, 0, 0, hash, msg, sizeof msg);
            check(r.outcome == OTEST_SETUP_ERROR && streq(r.call, "CreatePixelShader") &&
                      strstr(msg, "no object") != NULL,
                  27, "S_OK without an object is a refusal too");
            char tiny[8];
            gears_shader_rejected(&r, GEARS_CALL_VS, GEARS_SHADER_COMPILED, 0x80070057u, 0, 1, hash, tiny, sizeof tiny);
            check(memchr(tiny, '\0', sizeof tiny) != NULL, 27, "the message is cut to its buffer");
        }
        {
            struct gears_verdict v;
            memset(&v, 0, sizeof v);
            v.count[GC_BG] = GEARS_PIXELS;
            v.fails = (1u << GJ_HUB_A) | (1u << GJ_COVER_A);
            check(streq(gears_judge_cause(&v), "nothing-drawn"), 27, "a frame of only the clear colour: nothing-drawn");
            v.count[GC_BG] = GEARS_PIXELS - 5;
            v.count[GC_B] = 5;
            check(streq(gears_judge_cause(&v), "checks-failed"), 27, "a frame with any gear pixel: checks-failed");
            v.count[GC_B] = 0;
            v.count[GC_STRAY] = 5;
            check(streq(gears_judge_cause(&v), "nothing-drawn"), 27, "stray pixels are not a gear: nothing-drawn");
        }
    }
}

/* ------------------------------------------------------------ rows 21, 28-31: the scene */

static struct gears_scene g_scene;   /* mode 1 */
static struct gears_scene g_scene2;  /* mode 2 */
static float g_mesh[GEARS_NGEAR][GEARS_MESH_MAX * GEARS_VERTEX_FLOATS];
static uint32_t g_mesh_n[GEARS_NGEAR];

/* Runs our vertex shader on one mesh vertex with a gear's constants. */
static int
vs_vertex(const float cb40[GEARS_CB_FLOATS], const float *vtx, float clip[4], float col[4])
{
    struct vm m;
    float cb[64];

    memset(cb, 0, sizeof cb);
    memcpy(cb, cb40, GEARS_CB_FLOATS * sizeof(float));
    memset(&m, 0, sizeof m);
    m.cb = cb;
    memcpy(m.v[0], vtx, 3 * sizeof(float));
    memcpy(m.v[1], vtx + 3, 3 * sizeof(float));
    if (g_vs_words == 0 || !vm_run(&m, g_vs_code, g_vs_words))
        return 0;
    memcpy(clip, m.o[0], 4 * sizeof(float));
    memcpy(col, m.o[1], 4 * sizeof(float));
    return 1;
}

/* World point of a gear-local mesh point at a driver angle. */
static void
to_world(const struct gears_scene *s, int g, double driver, double lx, double ly, double *x, double *y)
{
    double a = gears_gear_angle(s, g, driver);
    *x = s->g[g].cx + lx * cos(a) - ly * sin(a);
    *y = s->g[g].cy + lx * sin(a) + ly * cos(a);
}

static void
rows28_31_scene(void)
{
    struct gears_scene *s = &g_scene;
    const double pitch_b = 2 * GEARS_PI / 18;

    gears_scene_init(s, GEARS_MODE_OFFSCREEN, 0, 0);
    check(s->w == GEARS_W && s->h == GEARS_H && s->mode == GEARS_MODE_OFFSCREEN, 28, "mode 1: 256x256");
    check(s->g[GEARS_A].teeth == 30 && s->g[GEARS_B].teeth == 18 && s->g[GEARS_C].teeth == 24, 28,
          "teeth: A 30, B 18 (the driver), C 24");
    {
        double dab = hypot(s->g[0].cx - s->g[1].cx, s->g[0].cy - s->g[1].cy);
        double dbc = hypot(s->g[2].cx - s->g[1].cx, s->g[2].cy - s->g[1].cy);
        double dac = hypot(s->g[0].cx - s->g[2].cx, s->g[0].cy - s->g[2].cy);
        check(fabs(dab - 24) < 1e-9 && fabs(dbc - 21) < 1e-9 && fabs(dac - 20) < 1e-9, 28,
              "centre distances: A-B 24 and B-C 21 (sums of pitch radii), A-C 20");
        check(fabs(s->g[0].rp - 15) < 1e-12 && fabs(s->g[1].rp - 9) < 1e-12 && fabs(s->g[2].rp - 12) < 1e-12 &&
                  fabs(s->g[1].rb - 9 * cos(20 * GEARS_PI / 180)) < 1e-9 && fabs(s->g[1].ra - 10) < 1e-12 &&
                  fabs(s->g[1].rf - 7.75) < 1e-12,
              28, "involute sizes: pitch, base (20 degrees), tip (+1) and root (-1.25) radii");
        check(s->g[GEARS_A].z_back == -3 && s->g[GEARS_A].z_front == -1 && s->g[GEARS_C].z_back == -0.5 &&
                  s->g[GEARS_C].z_front == 1.5 && s->g[GEARS_B].z_back == -3 && s->g[GEARS_B].z_front == 1.5,
              28, "depth bands: A [-3,-1], C [-0.5,1.5], B [-3,1.5]");
    }

    /* row 29: one pitch maps every gear onto itself */
    {
        int ok = 1;
        for (uint32_t k = 0; k < 24; k++) {
            double d0 = gears_driver_angle(k), d8 = gears_driver_angle(k + GEARS_STEPS);
            if (fabs(d8 - d0 - pitch_b) > 1e-12 || fabs(d0 - k * pitch_b / GEARS_STEPS) > 1e-12)
                ok = 0;
            for (int g = 0; g < 3; g++) {
                double turn = gears_gear_angle(s, g, d8) - gears_gear_angle(s, g, d0);
                double want = g == GEARS_B ? pitch_b : -s->g[g].pitch;
                if (fabs(turn - want) > 1e-12)
                    ok = 0;
            }
        }
        check(ok, 29, "8 frames turn B one pitch forward, A and C one of their pitches back");
        uint32_t same = 0, moved = GEARS_NONE;
        for (uint32_t k = 0; k < GEARS_STEPS; k++) {
            uint32_t d = gears_expected_differ(s, k, k + GEARS_STEPS), m = gears_expected_differ(s, k, k + 1);
            if (d > same) same = d;
            if (m < moved) moved = m;
        }
        check(same <= 2, 29, "the analytic image at k+8 equals the one at k (at most 2 edge pixels)");
        check(moved != GEARS_NONE && moved > 500, 29, "the analytic image changes by more than 500 pixels a frame");
        check(gears_still_floor(s, 1) == gears_expected_differ(s, 0, 1) / 4 && gears_still_floor(s, 1) > 100, 37,
              "the still floor is a quarter of the analytic change");
    }

    /* row 28: no interpenetration at the same depth, at 32 angles over one pitch */
    {
        uint32_t overlap_ab = 0, overlap_bc = 0, wrong_phase = 0;
        for (int step = 0; step < 32; step++) {
            double d = step * pitch_b / 32;
            for (int pair = 0; pair < 2; pair++) {
                int other = pair == 0 ? GEARS_A : GEARS_C;
                double ux = s->g[other].cx - s->g[1].cx, uy = s->g[other].cy - s->g[1].cy, len = hypot(ux, uy);
                double px = s->g[1].cx + ux / len * s->g[1].rp, py = s->g[1].cy + uy / len * s->g[1].rp;
                for (int i = -60; i <= 60; i++)
                    for (int j = -60; j <= 60; j++) {
                        double x = px + i * 0.025, y = py + j * 0.025;
                        if (gears_inside(s, GEARS_B, d, x, y) && gears_inside(s, other, d, x, y))
                            *(pair == 0 ? &overlap_ab : &overlap_bc) += 1;
                    }
            }
        }
        /* the test can fail: A half a pitch out of phase interpenetrates B */
        double ux = s->g[0].cx - s->g[1].cx, uy = s->g[0].cy - s->g[1].cy, len = hypot(ux, uy);
        double px = s->g[1].cx + ux / len * s->g[1].rp, py = s->g[1].cy + uy / len * s->g[1].rp;
        double shifted = (s->g[0].pitch / 2) / s->g[0].ratio;
        for (int i = -60; i <= 60; i++)
            for (int j = -60; j <= 60; j++)
                if (gears_inside(s, GEARS_B, 0, px + i * 0.025, py + j * 0.025) &&
                    gears_inside(s, GEARS_A, shifted, px + i * 0.025, py + j * 0.025))
                    wrong_phase++;
        check(overlap_ab == 0, 28, "A and B never share a point near their contact");
        check(overlap_bc == 0, 28, "B and C never share a point near their contact");
        check(wrong_phase > 500, 28, "A half a pitch out of phase does interpenetrate B (the check can fail)");
        uint32_t any_pixel = 0;
        for (uint32_t k = 0; k < GEARS_STEPS; k++)
            for (uint32_t y = 0; y < GEARS_H; y++)
                for (uint32_t x = 0; x < GEARS_W; x++) {
                    double wx, wy, d = gears_driver_angle(k);
                    gears_pixel_centre(s, x, y, &wx, &wy);
                    if (gears_inside(s, GEARS_B, d, wx, wy) &&
                        (gears_inside(s, GEARS_A, d, wx, wy) || gears_inside(s, GEARS_C, d, wx, wy)))
                        any_pixel++;
                }
        check(any_pixel == 0, 28, "no pixel centre of 8 frames is in B and in A or C");
    }

    /* row 30: the fixed points */
    {
        int hubs = 1, depth = 1, bg = 1;
        for (uint32_t k = 0; k < 2 * GEARS_STEPS; k++) {
            double d = gears_driver_angle(k);
            for (int g = 0; g < 3; g++)
                for (int dy = -2; dy <= 2; dy++)
                    for (int dx = -2; dx <= 2; dx++)
                        if (gears_expected_class(s, d, s->hub_px[g][0] + dx, s->hub_px[g][1] + dy) != GC_A + g)
                            hubs = 0;
            for (uint32_t i = 0; i < s->n_depth; i++) {
                double wx, wy;
                gears_pixel_centre(s, s->depth_pt[i][0], s->depth_pt[i][1], &wx, &wy);
                if (gears_expected_class(s, d, s->depth_pt[i][0], s->depth_pt[i][1]) != GC_C ||
                    !gears_inside(s, GEARS_A, d, wx, wy))
                    depth = 0;
            }
            for (uint32_t i = 0; i < s->n_bg; i++)
                if (gears_expected_class(s, d, s->bg_pt[i][0], s->bg_pt[i][1]) != GC_BG)
                    bg = 0;
        }
        check(hubs, 30, "every hub block (5x5) shows its own gear at 16 frames");
        check(depth && s->n_depth >= 16, 30, "16 or more depth points, each inside A and C, C showing, at 16 frames");
        check(bg && s->n_bg >= 32, 30, "32 or more background points, clear at 16 frames");
        int corners = 0;
        for (uint32_t i = 0; i < s->n_bg; i++)
            if ((s->bg_pt[i][0] <= 4 || s->bg_pt[i][0] >= GEARS_W - 5) &&
                (s->bg_pt[i][1] <= 4 || s->bg_pt[i][1] >= GEARS_H - 5))
                corners++;
        check(corners == 4, 30, "the four corners are background points");
        int rings = 1;
        for (int g = 0; g < 3; g++)
            if (!(s->ring_r[g] > s->g[g].rb && s->ring_r[g] < s->g[g].ra) || s->ring_periods[g] < s->g[g].teeth / 3)
                rings = 0;
        check(rings, 37, "each ring lies on the involute part of the teeth and keeps a third of its periods or more");
    }

    /* row 31: the mesh */
    {
        int counts = 1, front = 1, back = 1, walls = 1, area = 1;
        for (int g = 0; g < 3; g++) {
            uint32_t want = gears_mesh_vertices(s, g);
            g_mesh_n[g] = gears_mesh(s, g, g_mesh[g], GEARS_MESH_MAX);
            if (want == 0 || g_mesh_n[g] != want || want > GEARS_MESH_MAX || want % 3 ||
                gears_mesh(s, g, g_mesh[g], want - 1) != 0)
                counts = 0;
            g_mesh_n[g] = gears_mesh(s, g, g_mesh[g], GEARS_MESH_MAX);
            const struct gears_gear *gr = &s->g[g];
            uint32_t fan = 0;
            double fan_area = 0, back_area = 0;
            for (uint32_t t = 0; t + 3 <= g_mesh_n[g]; t += 3) {
                const float *v = g_mesh[g] + t * GEARS_VERTEX_FLOATS;
                const float *v1 = v + GEARS_VERTEX_FLOATS, *v2 = v1 + GEARS_VERTEX_FLOATS;
                double sa = 0.5 * ((v1[0] - v[0]) * (v2[1] - v[1]) - (v2[0] - v[0]) * (v1[1] - v[1]));
                int is_front = v[5] > 0.5f, is_back = v[5] < -0.5f;
                for (int k = 0; k < 3; k++) {
                    const float *q = v + k * GEARS_VERTEX_FLOATS;
                    double nl = sqrt((double)q[3] * q[3] + (double)q[4] * q[4] + (double)q[5] * q[5]);
                    if (fabs(nl - 1) > 1e-6)
                        walls = 0;
                    if (q[3] != v[3] || q[4] != v[4] || q[5] != v[5])
                        walls = 0; /* one normal per face */
                }
                if (is_front) {
                    fan++;
                    fan_area += sa;
                    if (sa < -1e-4 || v[2] != (float)gr->z_front || v1[2] != (float)gr->z_front || v2[2] != (float)gr->z_front ||
                        v[3] != 0 || v[4] != 0 || v[5] != 1)
                        front = 0;
                    if (t / 3 >= fan)
                        front = 0; /* fronts come first */
                } else if (is_back) {
                    back_area += sa;
                    if (sa > 1e-4 || v[2] != (float)gr->z_back || v[5] != -1)
                        back = 0;
                } else {
                    /* a wall: horizontal normal, outward: just outside the mid-point is outside the gear */
                    double mx = (v[0] + v1[0] + v2[0]) / 3, my = (v[1] + v1[1] + v2[1]) / 3, wx, wy, ix, iy;
                    if (fabs(v[5]) > 1e-6)
                        walls = 0;
                    to_world(s, g, 0, mx + 0.02 * v[3], my + 0.02 * v[4], &wx, &wy);
                    to_world(s, g, 0, mx - 0.02 * v[3], my - 0.02 * v[4], &ix, &iy);
                    if (gears_inside(s, g, 0, wx, wy) || !gears_inside(s, g, 0, ix, iy))
                        walls = 0;
                }
            }
            /* the backs are the last triangles, as many as the fronts */
            for (uint32_t i = 0, ntri = g_mesh_n[g] / 3; i < ntri; i++) {
                int is_back = g_mesh[g][(3 * i) * GEARS_VERTEX_FLOATS + 5] < -0.5f;
                if (is_back != (i >= ntri - fan))
                    back = 0;
            }
            if (fabs(fan_area - gr->area) > 1e-6 * gr->area || fabs(-back_area - gr->area) > 1e-6 * gr->area ||
                gr->area <= 0)
                area = 0;
        }
        check(counts, 31, "vertex counts: a multiple of 3, within GEARS_MESH_MAX, a short buffer gives 0");
        check(front, 31, "front fan first: normal (0,0,1), at z_front, counter-clockwise (the radial slivers: no area)");
        check(back, 31, "back fan last: normal (0,0,-1), at z_back, clockwise (the radial slivers: no area)");
        check(walls, 31, "walls: unit horizontal normals pointing out of the gear; one normal per face");
        check(area, 31, "the front fan's area and the back fan's equal the outline's");
    }

    /* row 26/28: the constants, through our own vertex shader */
    {
        int hubs = 1, depth = 1, order = 1, normals = 1, lit = 1;
        float cb[GEARS_CB_FLOATS], clip[4], col[4];
        for (uint32_t k = 0; k < GEARS_STEPS; k++) {
            double d = gears_driver_angle(k);
            float zf[3];
            for (int g = 0; g < 3; g++) {
                const float centre[6] = {0, 0, (float)s->g[g].z_front, 0, 0, 1};
                const float rear[6] = {0, 0, (float)s->g[g].z_back, 0, 0, -1};
                gears_constants(s, g, d, cb);
                if (!vs_vertex(cb, centre, clip, col)) {
                    hubs = 0;
                    continue;
                }
                double px = (clip[0] / clip[3] + 1) * 0.5 * GEARS_W, py = (1 - clip[1] / clip[3]) * 0.5 * GEARS_H;
                if (fabs(px - (s->hub_px[g][0] + 0.5)) > 0.5 || fabs(py - (s->hub_px[g][1] + 0.5)) > 0.5)
                    hubs = 0;
                zf[g] = clip[2] / clip[3];
                if (!(zf[g] > 0 && zf[g] < 1))
                    depth = 0;
                for (int c = 0; c < 4; c++)
                    if (fabsf(col[c] * 255.0f - s->cls[GC_A + g][c]) > 0.6f)
                        lit = 0;
                vs_vertex(cb, rear, clip, col);
                if (!(clip[2] / clip[3] > zf[g] && clip[2] / clip[3] < 1))
                    depth = 0;
                /* normal rows: a rotation by the gear's angle */
                double a = gears_gear_angle(s, g, d);
                if (fabs(cb[16] - cos(a)) > 1e-6 || fabs(cb[17] + sin(a)) > 1e-6 || fabs(cb[20] - sin(a)) > 1e-6 ||
                    fabs(cb[21] - cos(a)) > 1e-6 || cb[26] != 1 || cb[18] != 0 || cb[22] != 0 || cb[24] != 0 ||
                    cb[25] != 0)
                    normals = 0;
            }
            if (!(zf[GEARS_C] < zf[GEARS_A] && zf[GEARS_B] < zf[GEARS_A]))
                order = 0;
        }
        check(hubs, 28, "the VS puts each gear's centre on its hub pixel (within half a pixel)");
        check(depth, 28, "front and back depths inside (0,1), the back behind the front");
        check(order, 36, "C's and B's front faces are nearer than A's");
        check(normals, 28, "normal rows rotate by the gear's angle about z");
        check(lit, 39, "the VS lights a front face to the scene's class colour (within half a step)");
        check(s->cls[GC_BG][0] == 24 && s->cls[GC_BG][1] == 28 && s->cls[GC_BG][2] == 36 && s->cls[GC_BG][3] == 255,
              34, "the clear colour is (24, 28, 36, 255)");
        int apart = 1;
        for (int i = 0; i < 4; i++)
            for (int j = i + 1; j < 4; j++) {
                int far = 0;
                for (int c = 0; c < 3; c++)
                    if (abs(s->cls[i][c] - s->cls[j][c]) > 4 * GEARS_CLASS_TOL)
                        far = 1;
                if (!far)
                    apart = 0;
            }
        check(apart, 33, "the four class colours are more than four tolerances apart");
        uint8_t px[4];
        memcpy(px, s->cls[GC_C], 4);
        int cls_ok = gears_class_of(s, px) == GC_C;
        px[0] = (uint8_t)(px[0] + 3);
        cls_ok = cls_ok && gears_class_of(s, px) == GC_C;
        px[0] = (uint8_t)(px[0] + 1);
        cls_ok = cls_ok && gears_class_of(s, px) == GC_STRAY;
        memcpy(px, s->cls[GC_BG], 4);
        px[3] = 251;
        cls_ok = cls_ok && gears_class_of(s, px) == GC_STRAY;
        check(cls_ok, 40, "classes: exact and within 3 match; 4 off is stray; alpha counts");
        check(fabs(s->light[0] * s->light[0] + s->light[1] * s->light[1] + s->light[2] * s->light[2] - 1) < 1e-12 &&
                  s->ambient == 0.25 && s->diffuse == 0.75,
              39, "one unit light; ambient 0.25, diffuse 0.75");
    }

    /* row 21: mode 2's camera keeps every vertex in the window and in depth */
    {
        struct gears_scene *w = &g_scene2;
        int inside = 1, ran = 1;
        float cb[GEARS_CB_FLOATS], clip[4], col[4];
        gears_scene_init(w, GEARS_MODE_WINDOW, GEARS_WIN_W, GEARS_WIN_H);
        for (int g = 0; g < 3; g++) {
            gears_constants(w, g, 0.3, cb);
            for (uint32_t i = 0; i < g_mesh_n[g]; i++) {
                if (!vs_vertex(cb, g_mesh[g] + i * GEARS_VERTEX_FLOATS, clip, col)) {
                    ran = 0;
                    break;
                }
                if (!(clip[3] > 0) || fabsf(clip[0]) >= clip[3] * 0.95f || fabsf(clip[1]) >= clip[3] * 0.95f ||
                    !(clip[2] > 0) || !(clip[2] < clip[3]))
                    inside = 0;
            }
        }
        check(w->w == GEARS_WIN_W && w->h == GEARS_WIN_H && ran && g_mesh_n[0] > 0, 21,
              "mode 2's scene: the window's size; the VS runs on every vertex");
        check(inside, 21, "mode 2: every vertex inside 95% of the window, in front, inside the depth range");
        check(fabs(w->proj[12]) + fabs(w->proj[13]) + fabs(w->proj[14]) > 0.5, 21,
              "mode 2 is a perspective (clip w depends on the position)");
    }
}

/* ------------------------------------------------------------ rows 33-42: the judge, on made frames
 *
 * A made frame is drawn the way the chain is asked to draw it: our meshes,
 * our constants, our vertex shader (interpreted above), then D3D11's
 * rasterization rules: pixel centres, vertices snapped to 1/256 pixel, a
 * consistent tie rule on shared edges, the colour of the first vertex (flat),
 * depth test LESS, no culling, gears drawn B, C, A. Faults are switched in to
 * make each red case. */

struct mk {
    int skip[GEARS_NGEAR];
    int no_depth;
    int frozen;          /* every frame at frame 0's angles */
    int late;            /* frame k shows frame k-1 */
    int a_wrong_way;     /* gear A turns the other way */
    double c_ratio;      /* gear C's driver scaled (1: right) */
    double geom_scale;   /* clip x, y scaled about the centre (1: right) */
    double colour_scale; /* the lit colour scaled (1: right) */
    int clear_r;         /* the clear colour's red byte (0: the scene's) */
};

static const struct mk k_right = {{0, 0, 0}, 0, 0, 0, 0, 1.0, 1.0, 1.0, 0};

static float g_depth[GEARS_PIXELS];

static void
raster(uint8_t *px, uint32_t pitch, const float sx[3], const float sy[3], const float sz[3], const uint8_t rgba[4],
       int depth_test)
{
    float x0 = sx[0], y0 = sy[0], x1 = sx[1], y1 = sy[1], x2 = sx[2], y2 = sy[2], z0 = sz[0], z1 = sz[1], z2 = sz[2];
    double area = (double)(x1 - x0) * (y2 - y0) - (double)(x2 - x0) * (y1 - y0);

    if (area == 0)
        return; /* edge-on (the walls in mode 1) */
    if (area < 0) { /* one orientation for the edge functions */
        float t;
        t = x1; x1 = x2; x2 = t;
        t = y1; y1 = y2; y2 = t;
        t = z1; z1 = z2; z2 = t;
        area = -area;
    }
    int bx0 = (int)floor(fmin(x0, fmin(x1, x2))), bx1 = (int)ceil(fmax(x0, fmax(x1, x2)));
    int by0 = (int)floor(fmin(y0, fmin(y1, y2))), by1 = (int)ceil(fmax(y0, fmax(y1, y2)));
    if (bx0 < 0) bx0 = 0;
    if (by0 < 0) by0 = 0;
    if (bx1 > (int)GEARS_W) bx1 = (int)GEARS_W;
    if (by1 > (int)GEARS_H) by1 = (int)GEARS_H;
    const double ex[3] = {x1 - x0, x2 - x1, x0 - x2}, ey[3] = {y1 - y0, y2 - y1, y0 - y2};
    const double ax[3] = {x0, x1, x2}, ay[3] = {y0, y1, y2};
    for (int y = by0; y < by1; y++)
        for (int x = bx0; x < bx1; x++) {
            double cx = x + 0.5, cy = y + 0.5, e[3];
            int in = 1;
            for (int k = 0; k < 3 && in; k++) {
                e[k] = ex[k] * (cy - ay[k]) - ey[k] * (cx - ax[k]);
                /* a centre on an edge goes to one of the two triangles that share it */
                if (e[k] < 0 || (e[k] == 0 && !(ey[k] < 0 || (ey[k] == 0 && ex[k] > 0))))
                    in = 0;
            }
            if (!in)
                continue;
            /* e[1] weighs v0, e[2] weighs v1, e[0] weighs v2 */
            float z = (float)((e[1] * z0 + e[2] * z1 + e[0] * z2) / area);
            size_t at = (size_t)y * GEARS_W + (size_t)x;
            if (depth_test && !(z < g_depth[at]))
                continue;
            g_depth[at] = z;
            memcpy(px + (size_t)y * pitch + (size_t)x * 4, rgba, 4);
        }
}

static float
snap(float v)
{
    return (float)(floor(v * 256.0 + 0.5) / 256.0);
}

static void
make_frame(const struct gears_scene *s, uint32_t k, const struct mk *o, uint8_t *px, uint32_t pitch)
{
    static const int order[3] = {GEARS_B, GEARS_C, GEARS_A};
    double d = gears_driver_angle(k);

    if (o->frozen)
        d = 0;
    if (o->late)
        d -= gears_driver_angle(1);
    for (uint32_t y = 0; y < GEARS_H; y++)
        for (uint32_t x = 0; x < GEARS_W; x++) {
            uint8_t *p = px + (size_t)y * pitch + (size_t)x * 4;
            memcpy(p, s->cls[GC_BG], 4);
            if (o->clear_r)
                p[0] = (uint8_t)o->clear_r;
        }
    for (size_t i = 0; i < GEARS_PIXELS; i++)
        g_depth[i] = 1.0f;
    for (int oi = 0; oi < 3; oi++) {
        int g = order[oi];
        float cb[GEARS_CB_FLOATS];
        double dg = d;
        if (o->skip[g])
            continue;
        if (g == GEARS_A && o->a_wrong_way)
            dg = -d;
        if (g == GEARS_C)
            dg = d * o->c_ratio;
        gears_constants(s, g, dg, cb);
        for (uint32_t t = 0; t + 3 <= g_mesh_n[g]; t += 3) {
            float sx[3], sy[3], sz[3], clip[4], col[4];
            uint8_t rgba[4];
            for (int v = 0; v < 3; v++) {
                if (!vs_vertex(cb, g_mesh[g] + (t + v) * GEARS_VERTEX_FLOATS, clip, col))
                    return;
                float cx = clip[0] / clip[3] * (float)o->geom_scale, cy = clip[1] / clip[3] * (float)o->geom_scale;
                sx[v] = snap((cx + 1) * 0.5f * GEARS_W);
                sy[v] = snap((1 - cy) * 0.5f * GEARS_H);
                sz[v] = clip[2] / clip[3];
                if (v == 0) /* flat: the first vertex's colour */
                    for (int c = 0; c < 4; c++) {
                        float f = c < 3 ? col[c] * (float)o->colour_scale : col[c];
                        f = f < 0 ? 0 : f > 1 ? 1 : f;
                        rgba[c] = (uint8_t)(f * 255.0f + 0.5f);
                    }
            }
            raster(px, pitch, sx, sy, sz, rgba, !o->no_depth);
        }
    }
}

#define FRAME_BYTES (GEARS_ROW_BYTES * GEARS_H)
static uint8_t g_frames[3 * GEARS_STEPS + 1][FRAME_BYTES];
static uint8_t g_bad[FRAME_BYTES], g_bad2[FRAME_BYTES];

static uint32_t
judge(uint32_t k, const uint8_t *px, uint32_t pitch, struct gears_verdict *v)
{
    enum gears_judge_status st = gears_judge_frame(&g_scene, k, px, pitch, v);

    return st == GEARS_JUDGED ? v->fails : 0xFFFFFFFFu;
}

static int
has(uint32_t fails, int check)
{
    return fails != 0xFFFFFFFFu && (fails & (1u << check)) != 0;
}

static void
fails_text(uint32_t fails, char *out, size_t cap)
{
    size_t n = 0;

    out[0] = '\0';
    for (int c = 0; c < GJ_COUNT; c++)
        if (fails & (1u << c)) {
            const char *nm = gears_check_name(c);
            n += (size_t)snprintf(out + n, n < cap ? cap - n : 0, "%s%s", n ? "," : "", nm ? nm : "?");
        }
}

static void
red(const char *what, int row, uint32_t fails, int want_check)
{
    char text[256], line[400];

    fails_text(fails == 0xFFFFFFFFu ? 0 : fails, text, sizeof text);
    snprintf(line, sizeof line, "red: %s fails %s (got: %s)", what,
             want_check >= 0 ? (gears_check_name(want_check) ? gears_check_name(want_check) : "?") : "something",
             text[0] ? text : "-");
    if (getenv("GEARS_TESTS_VERBOSE"))
        printf("  %s\n", line);
    check(want_check >= 0 ? has(fails, want_check) : (fails != 0 && fails != 0xFFFFFFFFu), row, line);
}

static void
rows33_42_judge(void)
{
    struct gears_scene *s = &g_scene;
    struct gears_verdict v;
    uint32_t worst_cover[4] = {0}, worst_stray = 0, worst_period = 0, least_still_margin = 0xFFFFFFFFu, fails_any = 0;
    int32_t worst_ring = 0;
    uint32_t q_lo = 0xFFFFFFFFu, q_hi = 0, other_hi = 0;

    /* names */
    {
        int ok = 1;
        for (int c = 0; c < GJ_COUNT; c++) {
            if (gears_check_name(c) == NULL)
                ok = 0;
            for (int d = 0; d < c; d++)
                if (streq(gears_check_name(c), gears_check_name(d)))
                    ok = 0;
        }
        check(ok && gears_check_name(GJ_COUNT) == NULL && gears_check_name(-1) == NULL &&
                  streq(gears_check_name(GJ_HUB_B), "hub-b") && streq(gears_check_name(GJ_PERIOD), "period"),
              47, "15 distinct check names; none outside");
    }

    /* row 33: right frames pass, with each tolerance at least twice the largest deviation */
    uint32_t holes = 0;
    for (uint32_t k = 0; k <= 3 * GEARS_STEPS; k++) {
        make_frame(s, k, &k_right, g_frames[k], GEARS_ROW_BYTES);
        /* row 31: no crack in a face: inside a root circle (1.5 px in) never the clear colour */
        for (uint32_t y = 0; y < GEARS_H; y++)
            for (uint32_t x = 0; x < GEARS_W; x++) {
                double wx, wy;
                gears_pixel_centre(s, x, y, &wx, &wy);
                for (int g = 0; g < 3; g++)
                    if (hypot(wx - s->g[g].cx, wy - s->g[g].cy) < s->g[g].rf - 1.5 / s->scale &&
                        gears_class_of(s, g_frames[k] + y * GEARS_ROW_BYTES + x * 4) == GC_BG)
                        holes++;
            }
        fails_any |= judge(k, g_frames[k], GEARS_ROW_BYTES, &v);
        for (int c = 0; c < 4; c++) {
            uint32_t dev = v.count[c] > v.want[c] ? v.count[c] - v.want[c] : v.want[c] - v.count[c];
            if (dev > worst_cover[c]) worst_cover[c] = dev;
        }
        if (v.count[GC_STRAY] > worst_stray) worst_stray = v.count[GC_STRAY];
        for (int g = 0; g < 3; g++) {
            int32_t e = v.ring_pm[g] < 0 ? -v.ring_pm[g] : v.ring_pm[g];
            if (e > worst_ring) worst_ring = e;
            if (v.ring_q_pm[g] < q_lo) q_lo = v.ring_q_pm[g];
            if (v.ring_q_pm[g] > q_hi) q_hi = v.ring_q_pm[g];
            if (v.ring_other[g] > other_hi) other_hi = v.ring_other[g];
        }
        if (k >= GEARS_STEPS) {
            uint32_t d = gears_frame_differ(s, g_frames[k], GEARS_ROW_BYTES, g_frames[k - GEARS_STEPS], GEARS_ROW_BYTES);
            if (d > worst_period) worst_period = d;
        }
        if (k >= 1) {
            uint32_t d = gears_frame_differ(s, g_frames[k], GEARS_ROW_BYTES, g_frames[k - 1], GEARS_ROW_BYTES);
            uint32_t floor_k = gears_still_floor(s, k);
            uint32_t margin = floor_k ? d / floor_k : 0;
            if (margin < least_still_margin) least_still_margin = margin;
        }
    }
    printf("right frames: coverage deviation %u/%u %u/%u %u/%u %u/%u (bg, A, B, C: worst/tolerance), "
           "ring error %d/%d, q %u..%u, ring other %u, stray %u/%u, period %u/%u, still margin x%u\n",
           worst_cover[0], s->tol_cover[0], worst_cover[1], s->tol_cover[1], worst_cover[2], s->tol_cover[2],
           worst_cover[3], s->tol_cover[3], worst_ring, GEARS_RING_ERR_MAX_PM, q_lo, q_hi, other_hi, worst_stray,
           GEARS_STRAY_MAX, worst_period, s->period_limit, least_still_margin);
    {
        char what[200];
        snprintf(what, sizeof what, "no crack: no clear pixel inside a root circle in 25 frames (got %u)", holes);
        check(holes == 0, 31, what);
        snprintf(what, sizeof what, "25 right frames pass every per-frame check (got %#x)", fails_any);
        check(fails_any == 0, 33, what);
        snprintf(what, sizeof what, "coverage deviations %u %u %u %u within half the tolerances %u %u %u %u",
                 worst_cover[0], worst_cover[1], worst_cover[2], worst_cover[3], s->tol_cover[0], s->tol_cover[1],
                 s->tol_cover[2], s->tol_cover[3]);
        int cover_ok = 1;
        for (int c = 0; c < 4; c++)
            if (2 * worst_cover[c] > s->tol_cover[c])
                cover_ok = 0;
        check(cover_ok, 33, what);
        snprintf(what, sizeof what, "ring error %d per mille within half of %d; q %u..%u inside 900..1110; other %u <= 4",
                 worst_ring, GEARS_RING_ERR_MAX_PM, q_lo, q_hi, other_hi);
        check(2 * worst_ring <= GEARS_RING_ERR_MAX_PM && q_lo >= 900 && q_hi <= 1110 && other_hi <= 4, 33, what);
        snprintf(what, sizeof what, "stray %u within half of %u", worst_stray, GEARS_STRAY_MAX);
        check(2 * worst_stray <= GEARS_STRAY_MAX, 33, what);
        snprintf(what, sizeof what, "period differences %u within half the limit %u", worst_period, s->period_limit);
        check(2 * worst_period <= s->period_limit, 33, what);
        snprintf(what, sizeof what, "consecutive frames change by %u or more times the still floor (want 2)",
                 least_still_margin);
        check(least_still_margin >= 2 && least_still_margin != 0xFFFFFFFFu, 33, what);
    }

    /* row 34: the background */
    {
        struct mk o = k_right;
        o.clear_r = 40;
        make_frame(s, 3, &o, g_bad, GEARS_ROW_BYTES);
        red("another clear colour", 34, judge(3, g_bad, GEARS_ROW_BYTES, &v), GJ_BG);
        memcpy(g_bad, g_frames[3], FRAME_BYTES);
        for (size_t i = 0; i < GEARS_PIXELS; i++) {
            uint8_t t = g_bad[4 * i];
            g_bad[4 * i] = g_bad[4 * i + 2];
            g_bad[4 * i + 2] = t;
        }
        uint32_t f = judge(3, g_bad, GEARS_ROW_BYTES, &v);
        red("R and B swapped", 34, f, GJ_BG);
        red("R and B swapped", 34, f, GJ_HUB_A);
    }
    /* row 35: a missing gear */
    for (int g = 0; g < 3; g++) {
        struct mk o = k_right;
        char what[64];
        o.skip[g] = 1;
        make_frame(s, 5, &o, g_bad, GEARS_ROW_BYTES);
        uint32_t f = judge(5, g_bad, GEARS_ROW_BYTES, &v);
        snprintf(what, sizeof what, "gear %c left out", "ABC"[g]);
        red(what, 35, f, GJ_COVER_A + g);
        red(what, 35, f, GJ_HUB_A + g);
    }
    /* row 36: the depth order */
    {
        struct mk o = k_right;
        o.no_depth = 1;
        make_frame(s, 2, &o, g_bad, GEARS_ROW_BYTES);
        uint32_t f = judge(2, g_bad, GEARS_ROW_BYTES, &v);
        red("depth test off", 36, f, GJ_DEPTH);
        red("depth test off (backs drawn last)", 36, f, GJ_HUB_B);
    }
    /* row 37: a frozen rotation */
    {
        struct mk o = k_right;
        o.frozen = 1;
        make_frame(s, 3, &o, g_bad, GEARS_ROW_BYTES);
        make_frame(s, 2, &o, g_bad2, GEARS_ROW_BYTES);
        uint32_t f = judge(3, g_bad, GEARS_ROW_BYTES, &v);
        red("every frame at frame 0's angles (frame 3)", 37, f, GJ_RING_A);
        red("every frame at frame 0's angles (frame 3)", 37, f, GJ_RING_B);
        red("every frame at frame 0's angles (frame 3)", 37, f, GJ_RING_C);
        uint32_t still = gears_frame_differ(s, g_bad, GEARS_ROW_BYTES, g_bad2, GEARS_ROW_BYTES);
        check(still < gears_still_floor(s, 3), 37, "red: frozen frames 2 and 3 fall under the still floor");
        o = k_right;
        o.late = 1;
        make_frame(s, 6, &o, g_bad, GEARS_ROW_BYTES);
        f = judge(6, g_bad, GEARS_ROW_BYTES, &v);
        red("frame 6 read back one frame late", 37, f, GJ_RING_B);
    }
    /* row 38: a wrong rotation */
    {
        struct mk o = k_right;
        o.a_wrong_way = 1;
        make_frame(s, 1, &o, g_bad, GEARS_ROW_BYTES);
        red("gear A turning the wrong way (frame 1)", 38, judge(1, g_bad, GEARS_ROW_BYTES, &v), GJ_RING_A);
        o = k_right;
        o.c_ratio = 1.1;
        make_frame(s, 4, &o, g_bad, GEARS_ROW_BYTES);
        red("gear C at 1.1 times its ratio (frame 4)", 38, judge(4, g_bad, GEARS_ROW_BYTES, &v), GJ_RING_C);
        /* garbage that only the period check sees: 100 pixels of A's colour in a background corner */
        memcpy(g_bad, g_frames[2 + GEARS_STEPS], FRAME_BYTES);
        for (uint32_t y = 5; y < 15; y++)
            for (uint32_t x = 5; x < 15; x++)
                memcpy(g_bad + y * GEARS_ROW_BYTES + x * 4, s->cls[GC_A], 4);
        uint32_t f = judge(2 + GEARS_STEPS, g_bad, GEARS_ROW_BYTES, &v);
        check(f == 0, 38, "red setup: the garbage passes every per-frame check");
        uint32_t d = gears_frame_differ(s, g_bad, GEARS_ROW_BYTES, g_frames[2], GEARS_ROW_BYTES);
        char what[120];
        snprintf(what, sizeof what, "red: the period check sees it (%u > %u)", d, s->period_limit);
        check(d > s->period_limit, 38, what);
    }
    /* row 39: the light */
    {
        struct mk o = k_right;
        o.colour_scale = 0.85;
        make_frame(s, 7, &o, g_bad, GEARS_ROW_BYTES);
        uint32_t f = judge(7, g_bad, GEARS_ROW_BYTES, &v);
        red("the lit colour 15 percent darker", 39, f, GJ_HUB_A);
        red("the lit colour 15 percent darker", 39, f, GJ_HUB_C);
    }
    /* row 40: stray pixels */
    {
        static const uint8_t magenta[4] = {250, 0, 250, 255};
        memcpy(g_bad, g_frames[4], FRAME_BYTES);
        for (uint32_t i = 0; i < 20; i++)
            memcpy(g_bad + (8 + 3 * i) * GEARS_ROW_BYTES + 60 * 4, magenta, 4); /* a column in the open */
        red("20 stray pixels", 40, judge(4, g_bad, GEARS_ROW_BYTES, &v), GJ_STRAY);
        memcpy(g_bad, g_frames[4], FRAME_BYTES);
        for (uint32_t i = 0; i < 12; i++)
            memcpy(g_bad + (8 + 3 * i) * GEARS_ROW_BYTES + 60 * 4, magenta, 4);
        check(judge(4, g_bad, GEARS_ROW_BYTES, &v) == 0, 40, "12 stray pixels are inside the tolerance (16)");
    }
    /* row 41: scale and position */
    {
        struct mk o = k_right;
        o.geom_scale = 1.03;
        make_frame(s, 1, &o, g_bad, GEARS_ROW_BYTES);
        red("the scene 3 percent larger", 41, judge(1, g_bad, GEARS_ROW_BYTES, &v), GJ_COVER_B);
        memset(g_bad, 0, FRAME_BYTES);
        for (uint32_t y = 0; y < GEARS_H; y++)
            for (uint32_t x = 0; x < GEARS_W; x++)
                memcpy(g_bad + y * GEARS_ROW_BYTES + x * 4,
                       x >= 4 ? g_frames[1] + y * GEARS_ROW_BYTES + (x - 4) * 4 : s->cls[GC_BG], 4);
        red("the frame shifted 4 pixels right", 41, judge(1, g_bad, GEARS_ROW_BYTES, &v), -1);
    }
    /* row 42: the mapping */
    {
        static uint8_t padded[1280 * GEARS_H];
        check(gears_judge_frame(s, 0, NULL, GEARS_ROW_BYTES, &v) == GEARS_NO_DATA, 42, "no data: GEARS_NO_DATA");
        check(gears_judge_frame(s, 0, g_frames[0], GEARS_ROW_BYTES - 4, &v) == GEARS_BAD_PITCH &&
                  gears_judge_frame(s, 0, g_frames[0], GEARS_PITCH_MAX + 4, &v) == GEARS_BAD_PITCH,
              42, "a pitch below 1024 or above 65536: GEARS_BAD_PITCH");
        memset(padded, 0x77, sizeof padded);
        for (uint32_t y = 0; y < GEARS_H; y++)
            memcpy(padded + y * 1280u, g_frames[0] + y * GEARS_ROW_BYTES, GEARS_ROW_BYTES);
        check(judge(0, padded, 1280, &v) == 0, 42, "a padded pitch (1280) is read row by row and passes");
        check(gears_frame_differ(s, padded, 1280, g_frames[0], GEARS_ROW_BYTES) == 0, 42,
              "frame_differ reads each frame at its own pitch");
    }
    /* row 27: a frame of only the clear colour is nothing-drawn */
    {
        struct mk o = k_right;
        o.skip[0] = o.skip[1] = o.skip[2] = 1;
        make_frame(s, 0, &o, g_bad, GEARS_ROW_BYTES);
        uint32_t f = judge(0, g_bad, GEARS_ROW_BYTES, &v);
        check(f != 0 && f != 0xFFFFFFFFu && streq(gears_judge_cause(&v), "nothing-drawn"), 27,
              "red: no gear drawn: the judge fails it and the cause is nothing-drawn");
    }
}

/* ------------------------------------------------------------ rows 47, 48: checksum and image */

static void
rows47_48_crc_bmp(void)
{
    static uint8_t padded[1280 * GEARS_H], bmp[GEARS_ROW_BYTES * GEARS_H + 64];
    const uint8_t digits[] = "123456789";

    check(gears_crc32_bytes(digits, 9) == 0xCBF43926u, 47, "CRC-32 check value of \"123456789\" is 0xcbf43926");
    check(gears_crc32_bytes(digits, 0) == 0, 47, "CRC-32 of nothing is 0");
    memset(padded, 0x5a, sizeof padded);
    for (uint32_t y = 0; y < GEARS_H; y++)
        memcpy(padded + y * 1280u, g_frames[0] + y * GEARS_ROW_BYTES, GEARS_ROW_BYTES);
    uint32_t c0 = gears_crc32(g_frames[0], GEARS_W, GEARS_H, GEARS_ROW_BYTES);
    check(c0 == gears_crc32_bytes(g_frames[0], FRAME_BYTES), 47, "a frame's CRC is the CRC of its packed rows");
    check(gears_crc32(padded, GEARS_W, GEARS_H, 1280) == c0, 47, "the row padding is not in the CRC");
    padded[1280u * 100u + 17u] ^= 1u;
    check(gears_crc32(padded, GEARS_W, GEARS_H, 1280) != c0, 47, "one changed bit changes the CRC");

    /* a 3x2 image: row padding (9 bytes -> 12), bottom-up, BGR */
    const uint8_t img[2][16] = {{10, 20, 30, 255, 11, 21, 31, 255, 12, 22, 32, 255, 0xEE, 0xEE, 0xEE, 0xEE},
                                {40, 50, 60, 255, 41, 51, 61, 255, 42, 52, 62, 255, 0xEE, 0xEE, 0xEE, 0xEE}};
    uint8_t small[128];
    size_t n = gears_bmp_encode(&img[0][0], 3, 2, 16, small, sizeof small);
    check(gears_bmp_size(3, 2) == 54 + 2 * 12 && n == 78, 48, "3x2: 54 header bytes and two 12-byte rows");
    check(n == 78 && small[0] == 'B' && small[1] == 'M' && rd32(small, 2) == 78 && rd32(small, 6) == 0 &&
              rd32(small, 10) == 54 && rd32(small, 14) == 40 && rd32(small, 18) == 3 && rd32(small, 22) == 2 &&
              (small[26] | small[27] << 8) == 1 && (small[28] | small[29] << 8) == 24 && rd32(small, 30) == 0 &&
              rd32(small, 34) == 24 && rd32(small, 38) == 2835 && rd32(small, 42) == 2835 && rd32(small, 46) == 0 &&
              rd32(small, 50) == 0,
          48, "the headers: BM, size, offset 54, 40-byte info, 3 x +2, 1 plane, 24 bits, BI_RGB, 72 dpi");
    const uint8_t first_row[12] = {60, 50, 40, 61, 51, 41, 62, 52, 42, 0, 0, 0};
    const uint8_t second_row[12] = {30, 20, 10, 31, 21, 11, 32, 22, 12, 0, 0, 0};
    check(n == 78 && memcmp(small + 54, first_row, 12) == 0 && memcmp(small + 66, second_row, 12) == 0, 48,
          "bottom row first, B G R, padding zero, the source's own padding not copied");
    check(gears_bmp_encode(&img[0][0], 3, 2, 16, small, 77) == 0 && gears_bmp_encode(&img[0][0], 0, 2, 16, small, 128) == 0 &&
              gears_bmp_encode(&img[0][0], 3, 2, 8, small, 128) == 0,
          48, "a short buffer, a zero size or a pitch below the row: 0");
    n = gears_bmp_encode(g_frames[0], GEARS_W, GEARS_H, GEARS_ROW_BYTES, bmp, sizeof bmp);
    check(n == 54 + GEARS_W * 3 * GEARS_H && n == gears_bmp_size(GEARS_W, GEARS_H), 48, "256x256: 196662 bytes");
    if (getenv("GEARS_TESTS_BMP") != NULL) { /* opt-in: a made frame (frame 0) to look at */
        FILE *f = fopen(getenv("GEARS_TESTS_BMP"), "wb");
        if (f != NULL) {
            fwrite(bmp, 1, n, f);
            fclose(f);
        }
    }
    check(n > 0 && bmp[54] == g_frames[0][(GEARS_H - 1) * GEARS_ROW_BYTES + 2] &&
              bmp[54 + 2] == g_frames[0][(GEARS_H - 1) * GEARS_ROW_BYTES] &&
              bmp[n - 3] == g_frames[0][(GEARS_W - 1) * 4 + 2],
          48, "256x256: first stored byte is the bottom-left pixel's blue, last is the top-right's red");
}

/* ------------------------------------------------------------ rows 43-47: the result text */

static char g_text[GEARS_RESULT_MAX];
static struct gears_rec g_recs[GEARS_FRAMES_MAX];

/* The line that starts with key, into out. */
static int
line_with(const char *text, const char *key, char *out, size_t cap)
{
    const char *p = text;

    while (p && *p) {
        const char *e = strchr(p, '\n');
        size_t len = e ? (size_t)(e - p) : strlen(p);
        if (strncmp(p, key, strlen(key)) == 0 && len < cap) {
            memcpy(out, p, len);
            out[len] = '\0';
            return 1;
        }
        p = e ? e + 1 : NULL;
    }
    return 0;
}

static void
full_result(struct gears_result *r)
{
    gears_result_init(r, OTEST_READBACK_DIFFERS, GEARS_PHASE_RESULT);
    r->cause = "checks-failed";
    r->env_names = "VK_X DXVK_Y";
    r->env_count = 2;
    r->call = "Map";
    r->have_hr = 1;
    r->hr = 0x887A000Au;
    r->have_removed = 1;
    r->removed = 0;
    r->have_luid = 1;
    r->luid_high = 0;
    r->luid_low = 0xabcd;
    r->dll = "C:\\Windows\\System32\\DriverStore\\FileRepository\\x\\AuroraD3D11Triton.dll";
    r->have_session = 1;
    r->session = 1;
    r->have_run = 1;
    r->frames_asked = 96;
    r->frames_done = 2;
    r->have_shaders = 1;
    r->vs_form = GEARS_SHADER_COMPILED;
    r->ps_form = GEARS_SHADER_FALLBACK;
    memset(r->vs_hash, 0x12, 16);
    memset(r->ps_hash, 0xef, 16);
    r->shader_finding = "fallback(ps): D3DCompile failed (hr=0x80004005)";
    g_recs[0] = (struct gears_rec){0, 0x1a2b3c4du, 1234, 0, {37437, 13278, 5281, 9540, 0}, {2, -1, 0}, GEARS_NONE,
                                   GEARS_NONE};
    g_recs[1] = (struct gears_rec){1, 0xdeadbeefu, 99, (1u << GJ_HUB_A) | (1u << GJ_STILL),
                                   {37000, 13000, 5000, 9000, 3}, {-125, 7, 30}, GEARS_NONE, 12};
    r->recs = g_recs;
    r->nrecs = 2;
    r->have_period = 1;
    r->period_pairs = 0;
    r->period_worst = 0;
    r->period_limit = 84;
    r->still_pairs = 1;
    r->still_failed = 1;
    r->have_first_fail = 1;
    r->first_fail_frame = 1;
    r->first_fail_checks = (1u << GJ_HUB_A) | (1u << GJ_STILL);
    r->have_last_image = 1;
    r->last_image_frame = 1;
    r->have_bad_image = 1;
    r->bad_image_frame = 1;
    r->have_exception = 1;
    r->exception_code = 0xc0000005u;
    r->exception_address = 0x1234;
    r->have_wait = 1;
    r->wait_ms = 77;
    r->timeout_ms = 60000;
    r->elapsed_ms = 4567;
    r->marker = "AGXW-PACKAGE-VERSION 0.21.0.0 J813 one tree";
    r->message = "a message";
}

static void
rows43_46_result(void)
{
    struct gears_result r;
    char l[1400];
    size_t n;

    /* row 43: the first line of every outcome */
    static const enum otest_outcome all[] = {OTEST_PASS, OTEST_NO_DEVICE, OTEST_SUBMIT_REFUSED, OTEST_MAP_ERROR,
                                             OTEST_DEVICE_LOST_BEFORE_SUBMIT, OTEST_NO_COMPLETION,
                                             OTEST_DEVICE_LOST_OTHER, OTEST_READBACK_DIFFERS, OTEST_TIMEOUT,
                                             OTEST_SETUP_ERROR, OTEST_CRASH};
    for (size_t i = 0; i < sizeof all / sizeof all[0]; i++) {
        char want[96], what[128];
        gears_result_init(&r, all[i], GEARS_PHASE_WAIT);
        n = gears_format(&r, g_text, sizeof g_text);
        snprintf(want, sizeof want, "%s code=%d phase=wait\n", otest_outcome_word(all[i]), otest_outcome_code(all[i]));
        snprintf(what, sizeof what, "first line: %s", want);
        what[strlen(what) - 1] = '\0';
        check(n > 0 && strncmp(g_text, want, strlen(want)) == 0, 43, what);
    }
    gears_result_init(&r, (enum otest_outcome)7, GEARS_PHASE_WAIT);
    check(gears_format(&r, g_text, sizeof g_text) == 0 && g_text[0] == '\0', 43, "not an outcome: nothing");
    gears_result_init(&r, OTEST_PASS, GEARS_PHASE_RESULT);
    r.timeout_ms = 60000;
    n = gears_format(&r, g_text, sizeof g_text);
    check(n > 0 && streq(g_text, "pass code=0 phase=result\ntimeout-ms=60000 elapsed-ms=0\n"), 43,
          "a bare pass: two lines, LF ends");

    /* row 44: the fixed order and forms of a full result */
    full_result(&r);
    n = gears_format(&r, g_text, sizeof g_text);
    static const char *const order[] = {"readback-differs code=30 phase=result", "cause=", "refused-env-count=",
                                        "refused-env=", "call=", "removed=", "luid=", "dll=", "session=", "run=",
                                        "shaders=", "shader-finding=", "frame=0 ", "frame=1 ", "period=", "first-fail=",
                                        "image=last-frame.bmp", "image=first-bad-frame.bmp", "exception=",
                                        "wait-ms=", "timeout-ms=", "marker=", "message="};
    {
        const char *p = g_text;
        int in_order = n > 0;
        for (size_t i = 0; i < sizeof order / sizeof order[0] && in_order; i++) {
            if (strncmp(p, order[i], strlen(order[i])) != 0)
                in_order = 0;
            p = strchr(p, '\n');
            p = p ? p + 1 : "";
        }
        check(in_order && *p == '\0', 44, "a full result's lines, each once, in the fixed order");
    }
    check(line_with(g_text, "cause=", l, sizeof l) && streq(l, "cause=checks-failed"), 44, "cause line");
    check(line_with(g_text, "refused-env-count=", l, sizeof l) && streq(l, "refused-env-count=2") &&
              line_with(g_text, "refused-env=", l, sizeof l) && streq(l, "refused-env=VK_X DXVK_Y"),
          44, "the refused names in the off-screen test's form");
    check(line_with(g_text, "call=", l, sizeof l) && streq(l, "call=Map hr=0x887a000a"), 44, "call and hr");
    check(line_with(g_text, "removed=", l, sizeof l) && streq(l, "removed=0x00000000"), 44, "removed");
    check(line_with(g_text, "luid=", l, sizeof l) && streq(l, "luid=00000000:0000abcd"), 44, "luid, the off-screen test's form");
    check(line_with(g_text, "session=", l, sizeof l) && streq(l, "session=1"), 44, "session");
    check(line_with(g_text, "run=", l, sizeof l) && streq(l, "run=offscreen frames=96 done=2 steps-per-pitch=8 size=256x256"),
          44, "run line");
    check(line_with(g_text, "shaders=", l, sizeof l) &&
              streq(l, "shaders=mixed vs-form=compiled vs=12121212121212121212121212121212 "
                       "ps-form=fallback ps=efefefefefefefefefefefefefefefef"),
          44, "shaders line: summary, each shader's form and container hash");
    check(line_with(g_text, "shader-finding=", l, sizeof l) &&
              streq(l, "shader-finding=fallback(ps): D3DCompile failed (hr=0x80004005)"),
          44, "shader-finding line");
    check(line_with(g_text, "frame=0 ", l, sizeof l) &&
              streq(l, "frame=0 crc=0x1a2b3c4d us=1234 cover=37437,13278,5281,9540,0 ring=2,-1,0 period=- still=- fails=-"),
          47, "frame line (cover: bg, a, b, c, stray; ring: a, b, c)");
    check(line_with(g_text, "frame=1 ", l, sizeof l) &&
              streq(l, "frame=1 crc=0xdeadbeef us=99 cover=37000,13000,5000,9000,3 ring=-125,7,30 period=- still=12 "
                       "fails=hub-a,still"),
          47, "frame line with failures, by name");
    check(line_with(g_text, "period=", l, sizeof l) && streq(l, "period=0 worst=0 limit=84 still=1 still-failed=1"), 44,
          "period line, with the limit");
    check(line_with(g_text, "first-fail=", l, sizeof l) && streq(l, "first-fail=1 checks=hub-a,still"), 44,
          "first-fail line");
    check(line_with(g_text, "image=last", l, sizeof l) && streq(l, "image=last-frame.bmp frame=1") &&
              line_with(g_text, "image=first", l, sizeof l) && streq(l, "image=first-bad-frame.bmp frame=1"),
          44, "image lines");
    check(line_with(g_text, "exception=", l, sizeof l) && streq(l, "exception=0xc0000005 address=0x0000000000001234"), 44,
          "exception line, the off-screen test's form");
    check(line_with(g_text, "timeout-ms=", l, sizeof l) && streq(l, "timeout-ms=60000 elapsed-ms=4567"), 44,
          "timeout and elapsed");
    check(line_with(g_text, "marker=", l, sizeof l) && streq(l, "marker=AGXW-PACKAGE-VERSION 0.21.0.0 J813 one tree"),
          44, "marker");

    /* row 45: damaged values */
    full_result(&r);
    r.dll = "C:\\a\nb\tc\x7f.dll";
    {
        static char longmsg[600];
        memset(longmsg, 'm', sizeof longmsg - 1);
        longmsg[sizeof longmsg - 1] = '\0';
        r.message = longmsg;
        r.shader_finding = "fallback(vs): bad\nline\t2";
        n = gears_format(&r, g_text, sizeof g_text);
        check(line_with(g_text, "dll=", l, sizeof l) && streq(l, "dll=C:\\a?b?c?.dll"), 45, "control characters become ?");
        check(line_with(g_text, "shader-finding=", l, sizeof l) && streq(l, "shader-finding=fallback(vs): bad?line?2"),
              45, "control characters in shader-finding become ?");
        check(line_with(g_text, "message=", l, sizeof l) && strlen(l) == 8 + 240 + 3 && streq(l + 8 + 240, "..."), 45,
              "the message is cut at 240 bytes with ...");
        r.shader_finding = longmsg;
        n = gears_format(&r, g_text, sizeof g_text);
        check(line_with(g_text, "shader-finding=", l, sizeof l) && strlen(l) == 15 + 240 + 3 &&
                  streq(l + 15 + 240, "..."),
              45, "shader-finding is cut at 240 bytes with ...");
        static char longdll[1500];
        memset(longdll, 'd', sizeof longdll - 1);
        longdll[sizeof longdll - 1] = '\0';
        r.dll = longdll;
        n = gears_format(&r, g_text, sizeof g_text);
        check(line_with(g_text, "dll=", l, sizeof l) && strlen(l) == 4 + 1024 + 3, 45, "the dll path is cut at 1024 bytes");
    }

    /* row 46: 1000 frame lines at their longest fit with room to spare */
    full_result(&r);
    for (uint32_t i = 0; i < GEARS_FRAMES_MAX; i++)
        g_recs[i] = (struct gears_rec){999, 0xffffffffu, 0xffffffffu, (1u << GJ_COUNT) - 1u,
                                       {65536, 65536, 65536, 65536, 65536}, {-500, -500, -500}, 0xfffffffeu,
                                       0xfffffffeu};
    r.recs = g_recs;
    r.nrecs = GEARS_FRAMES_MAX;
    r.frames_asked = r.frames_done = GEARS_FRAMES_MAX;
    {
        static char longdll[1100], longmsg[300];
        memset(longdll, 'd', sizeof longdll - 1);
        memset(longmsg, 'm', sizeof longmsg - 1);
        r.dll = longdll;
        r.message = longmsg;
        r.shader_finding = longmsg;
        r.env_names = "VK_A VK_B VK_C VK_D VK_E VK_F VK_G VK_H";
        n = gears_format(&r, g_text, sizeof g_text);
        char what[120];
        snprintf(what, sizeof what, "1000 longest frame lines and every field at its largest: %zu bytes, 8192 to spare", n);
        check(n > 0 && n + 8192 <= GEARS_RESULT_MAX && !line_with(g_text, "frames-cut=", l, sizeof l), 46, what);
        /* too small for the frame lines: they are left out and counted */
        n = gears_format(&r, g_text, 8000);
        check(n > 0 && n < 8000 && line_with(g_text, "frames-cut=", l, sizeof l) && streq(l, "frames-cut=1000") &&
                  !line_with(g_text, "frame=", l, sizeof l) && line_with(g_text, "message=", l, sizeof l),
              46, "too small for the frame lines: frames-cut=1000, the rest kept");
        memset(g_text, 'Z', 200);
        check(gears_format(&r, g_text, 100) == 0 && g_text[0] == '\0' && g_text[100] == 'Z', 46,
              "too small even without them: 0, empty, nothing past the buffer");
        check(gears_format(&r, g_text, 0) == 0, 46, "a zero buffer: 0");
    }
    gears_result_init(&r, OTEST_PASS, GEARS_PHASE_RESULT);
    n = gears_format(&r, g_text, sizeof g_text);
    {
        char exact[128];
        check(n > 0 && n < sizeof exact && gears_format(&r, exact, n + 1) == n && exact[n] == '\0', 46,
              "exactly enough room");
        check(gears_format(&r, exact, n) == 0, 46, "one byte short: nothing");
    }
}

/* ------------------------------------------------------------ rows 53-55: mode 3 */

static void
rows53_55_gdi(void)
{
    /* row 53: the DIB */
    {
        uint8_t hdr[48];
        memset(hdr, 0xcc, sizeof hdr);
        size_t n = gears_dib_header(640, 480, hdr, sizeof hdr);
        check(n == 40 && rd32(hdr, 0) == 40 && rd32(hdr, 4) == 640 && (int32_t)rd32(hdr, 8) == -480 &&
                  (hdr[12] | hdr[13] << 8) == 1 && (hdr[14] | hdr[15] << 8) == 32 && rd32(hdr, 16) == 0 &&
                  rd32(hdr, 20) == 640u * 480u * 4u && rd32(hdr, 24) == 0 && rd32(hdr, 28) == 0 &&
                  rd32(hdr, 32) == 0 && rd32(hdr, 36) == 0 && hdr[40] == 0xcc,
              53, "header: 40 bytes, 640 x -480 (top-down), 1 plane, 32 bits, BI_RGB, its image size; nothing past it");
        check(gears_dib_header(640, 480, hdr, 39) == 0 && gears_dib_header(0, 480, hdr, 48) == 0 &&
                  gears_dib_header(640, 0, hdr, 48) == 0,
              53, "header: a short buffer or a zero size gives 0");
        const uint8_t img[2][16] = {{10, 20, 30, 40, 11, 21, 31, 41, 12, 22, 32, 42, 0xEE, 0xEE, 0xEE, 0xEE},
                                    {50, 60, 70, 80, 51, 61, 71, 81, 52, 62, 72, 82, 0xEE, 0xEE, 0xEE, 0xEE}};
        const uint8_t want[24] = {30, 20, 10, 0, 31, 21, 11, 0, 32, 22, 12, 0,
                                  70, 60, 50, 0, 71, 61, 51, 0, 72, 62, 52, 0};
        uint8_t out[32];
        memset(out, 0xcc, sizeof out);
        n = gears_dib_convert(&img[0][0], 3, 2, 16, out, sizeof out);
        check(n == 24 && memcmp(out, want, 24) == 0 && out[24] == 0xcc, 53,
              "pixels: top row first, B G R 0, the source pitch skipped, nothing past the end");
        check(gears_dib_convert(&img[0][0], 3, 2, 16, out, 23) == 0 && gears_dib_convert(&img[0][0], 3, 2, 8, out, 32) == 0,
              53, "pixels: a short buffer or a pitch below 4 * w gives 0");
    }
    /* row 54: the pacing */
    {
        const uint32_t P = GEARS_FRAME_PERIOD_US;
        uint64_t due = 1000000;
        check(gears_pace(1000000 - 5000, &due, P) == 5000 && due == 1000000, 54, "early: wait the rest, the due time kept");
        check(gears_pace(1000000, &due, P) == 0 && due == 1000000 + P, 54, "on time: draw; the next is a period on");
        due = 1000000;
        check(gears_pace(1000000 + P / 2, &due, P) == 0 && due == 1000000 + P, 54,
              "a little late: draw; the next stays on the grid");
        due = 1000000;
        check(gears_pace(1000000 + 5 * P, &due, P) == 0 && due == 1000000 + 6 * P, 54,
              "late by five periods: draw once; the next a period after now (no burst)");
        due = 1000000;
        check(gears_pace(1000000 - 3 * (uint64_t)P, &due, P) == 0 && due == 1000000 - 3 * (uint64_t)P + P, 54,
              "a clock behind by more than a period counts as due; the grid restarts from now");
        due = 1000000;
        check(gears_pace(1000000 - P, &due, P) == P && due == 1000000, 54, "exactly a period early: wait a period");
        int burst = 0;
        due = 0;
        for (uint64_t now = 0; now < 1000000; now += 1000) /* a loop polled every millisecond for 1 s */
            if (gears_pace(now, &due, P) == 0)
                burst++;
        check(burst >= 59 && burst <= 61, 54, "polled every millisecond for a second: 60 frames, give or take one");
        check(fabs(gears_window_driver(400000) - 2 * GEARS_PI / 18) < 1e-12 && gears_window_driver(0) == 0, 54,
              "the window angle: one pitch of B every 0.4 s");
    }
    /* row 55: how a window loop ends */
    {
        const uint32_t LOST = 0x887A0005u, HUNG = 0x887A0006u, INVALID = 0x80070057u, STILL = 0x887A000Au;
        check(gears_window_outcome(GEARS_END_QUIT, 0, 0, 1, OTEST_POLL_DONE) == OTEST_PASS, 55, "Esc or close: 0");
        check(gears_window_outcome(GEARS_END_STALL, 0, 0, 1, OTEST_POLL_DONE) == OTEST_TIMEOUT, 55, "a stall: 40");
        check(gears_window_outcome(GEARS_END_BLIT, 0, 0, 1, OTEST_POLL_DONE) == OTEST_SETUP_ERROR, 55, "a failed blit: 50");
        check(gears_window_outcome(GEARS_END_POLL, LOST, LOST, 1, OTEST_POLL_LOST) == OTEST_SUBMIT_REFUSED, 55,
              "read-back: removed after the Flush: 20");
        check(gears_window_outcome(GEARS_END_POLL, STILL, 0, 1, OTEST_POLL_NO_COMPLETION) == OTEST_NO_COMPLETION, 55,
              "read-back: still drawing at the frame's deadline: 23");
        check(gears_window_outcome(GEARS_END_POLL, INVALID, 0, 1, OTEST_POLL_MAP_ERROR) == OTEST_MAP_ERROR, 55,
              "read-back: another Map error: 21");
        check(gears_window_outcome(GEARS_END_POLL, 0x887A0001u, 0x80004005u, 1, OTEST_POLL_LOST) ==
                  OTEST_DEVICE_LOST_OTHER,
              55, "read-back: lost for another reason: 24");
        check(gears_window_outcome(GEARS_END_DEVICE_CALL, HUNG, HUNG, 0, OTEST_POLL_DONE) ==
                  OTEST_DEVICE_LOST_BEFORE_SUBMIT,
              55, "a device call lost before the first submit: 22");
        check(gears_window_outcome(GEARS_END_DEVICE_CALL, HUNG, HUNG, 1, OTEST_POLL_DONE) == OTEST_SUBMIT_REFUSED, 55,
              "a device call lost after a submit (Present, Flush): 20");
        check(gears_window_outcome(GEARS_END_DEVICE_CALL, INVALID, 0, 1, OTEST_POLL_DONE) == OTEST_SETUP_ERROR, 55,
              "a device call failing on a live device: 50");
        check(gears_window_outcome((enum gears_window_end)99, 0, 0, 1, OTEST_POLL_DONE) == OTEST_CRASH, 55,
              "an end outside the list: 60, never 0");
        check(gears_window_outcome(GEARS_END_POLL, 0, 0, 1, OTEST_POLL_DONE) == OTEST_CRASH &&
                  gears_window_outcome(GEARS_END_POLL, STILL, 0, 1, OTEST_POLL_AGAIN) == OTEST_CRASH,
              55, "a read-back that did not end is no end: 60, never 0");
    }
}

/* ------------------------------------------------------------ rows 61-65: the shader route */

struct syn_sig {
    uint32_t stream;
    const char *name;
    uint32_t index, sysval, type, reg;
    uint8_t mask, rw;
};

/* Builds a structurally valid DXBC container with optional dummy RDEF/STAT
 * chunks (like fxc) and custom ISGN/ISG1 entries, hashed by gears_dxbc_hash. */
static size_t
build_syn_dxbc(uint8_t *out, size_t cap, uint32_t prog_type, int use_isg1, int omit_isgn, int with_rdef_stat,
               size_t extra_rdef_pad, const struct syn_sig *elems, uint32_t nelems)
{
    uint32_t nchunks = 0, offs[4], pos;
    uint8_t isgn[512];
    size_t isgn_len = 0;

    if (!omit_isgn) {
        uint32_t stride = use_isg1 ? 32u : 24u;
        uint32_t names_at = 8u + stride * nelems;
        uint32_t sz = names_at;
        for (uint32_t i = 0; i < nelems; i++)
            sz += (uint32_t)strlen(elems[i].name) + 1u;
        sz = (sz + 3u) & ~3u;
        if (sz > sizeof isgn)
            return 0;
        memset(isgn, 0xab, sz);
        wr32(isgn, 0, nelems);
        wr32(isgn, 4, 8);
        for (uint32_t i = 0, at = names_at; i < nelems; i++) {
            uint8_t *e = isgn + 8u + i * stride;
            uint32_t base = use_isg1 ? 4u : 0u;
            memset(e, 0, stride);
            if (use_isg1)
                wr32(e, 0, elems[i].stream);
            wr32(e, base + 0, at);
            wr32(e, base + 4, elems[i].index);
            wr32(e, base + 8, elems[i].sysval);
            wr32(e, base + 12, elems[i].type);
            wr32(e, base + 16, elems[i].reg);
            e[base + 20] = elems[i].mask;
            e[base + 21] = elems[i].rw;
            size_t nl = strlen(elems[i].name) + 1u;
            memcpy(isgn + at, elems[i].name, nl);
            at += (uint32_t)nl;
        }
        isgn_len = sz;
    }

    if (with_rdef_stat) nchunks++;
    if (!omit_isgn) nchunks++;
    nchunks++; /* SHEX */
    if (with_rdef_stat) nchunks++;

    pos = 32u + 4u * nchunks;
    uint32_t ci = 0;
    size_t rdef_sz = 32u + ((extra_rdef_pad + 3u) & ~(size_t)3u);
    size_t shex_sz = 12u; /* version, length=3, ret */
    size_t stat_sz = 148u;
    size_t total = pos + (with_rdef_stat ? (8u + rdef_sz) : 0u) + (!omit_isgn ? (8u + isgn_len) : 0u) +
                   (8u + shex_sz) + (with_rdef_stat ? (8u + stat_sz) : 0u);
    if (total > cap)
        return 0;
    memset(out, 0, total);
    memcpy(out, "DXBC", 4);
    wr32(out, 20, 1);
    wr32(out, 24, (uint32_t)total);
    wr32(out, 28, nchunks);
    if (with_rdef_stat) {
        offs[ci++] = pos;
        memcpy(out + pos, "RDEF", 4);
        wr32(out + pos, 4, (uint32_t)rdef_sz);
        pos += 8u + (uint32_t)rdef_sz;
    }
    if (!omit_isgn) {
        offs[ci++] = pos;
        memcpy(out + pos, use_isg1 ? "ISG1" : "ISGN", 4);
        wr32(out + pos, 4, (uint32_t)isgn_len);
        memcpy(out + pos + 8u, isgn, isgn_len);
        pos += 8u + (uint32_t)isgn_len;
    }
    offs[ci++] = pos;
    memcpy(out + pos, "SHEX", 4);
    wr32(out + pos, 4, (uint32_t)shex_sz);
    wr32(out + pos + 8u, 0, (prog_type << 16) | 0x50u);
    wr32(out + pos + 8u, 4, 3);
    wr32(out + pos + 8u, 8, gears_tok_op(0x3e, 1, 0)); /* ret */
    pos += 8u + (uint32_t)shex_sz;
    if (with_rdef_stat) {
        offs[ci++] = pos;
        memcpy(out + pos, "STAT", 4);
        wr32(out + pos, 4, (uint32_t)stat_sz);
        pos += 8u + (uint32_t)stat_sz;
    }
    for (uint32_t i = 0; i < nchunks; i++)
        wr32(out, 32u + 4u * i, offs[i]);
    gears_dxbc_hash(out, total, out + 4);
    return total;
}

static void
rows61_65_shader_route(const char *fxc_path)
{
    static uint8_t comp_vs[2048], comp_ps[2048], bad_vs[2048];
    static const struct syn_sig good_in[2] = {
        {0, "POSITION", 0, 0, 3, 0, 0x7, 0x7},
        {0, "NORMAL", 0, 0, 3, 1, 0x7, 0x7},
    };
    static const struct syn_sig ps_in[2] = {
        {0, "SV_Position", 0, 1, 3, 0, 0xf, 0x0},
        {0, "COLOR", 0, 0, 3, 1, 0xf, 0xf},
    };
    size_t comp_vs_n, comp_ps_n, bad_n;
    char finding[GEARS_MESSAGE_MAX + 8], msg[GEARS_MESSAGE_MAX + 8], l[1400];
    struct gears_shader_in vi, pi;
    struct gears_shader_choice vc, pc;
    struct gears_result r;

    /* Embedded HLSL and entry/profile constants (rows 61, 62, 64) */
    check(streq(gears_hlsl_vs_entry, "vs_main") && streq(gears_hlsl_ps_entry, "ps_main") &&
              streq(gears_hlsl_vs_profile, "vs_5_0") && streq(gears_hlsl_ps_profile, "ps_5_0"),
          62, "HLSL entry points and SM 5.0 profiles");
    check(strstr(gears_hlsl, "cbuffer Gear : register(b0)") != NULL &&
              strstr(gears_hlsl, "float4 mvp[4]") != NULL && strstr(gears_hlsl, "float4 nrm[3]") != NULL &&
              strstr(gears_hlsl, "float4 base") != NULL && strstr(gears_hlsl, "float4 light") != NULL &&
              strstr(gears_hlsl, "float4 terms") != NULL && strstr(gears_hlsl, "POSITION") != NULL &&
              strstr(gears_hlsl, "NORMAL") != NULL && strstr(gears_hlsl, "SV_Position") != NULL &&
              strstr(gears_hlsl, "COLOR") != NULL && strstr(gears_hlsl, "nointerpolation") != NULL &&
              strstr(gears_hlsl, "SV_Target") != NULL && strstr(gears_hlsl, "vs_main") != NULL &&
              strstr(gears_hlsl, "ps_main") != NULL,
          64, "embedded HLSL declares cbuffer Gear(b0), POSITION/NORMAL, SV_Position/nointerpolation COLOR, SV_Target");

    /* Form names and summaries */
    check(streq(gears_shader_form_name(GEARS_SHADER_COMPILED), "compiled") &&
              streq(gears_shader_form_name(GEARS_SHADER_FALLBACK), "fallback") &&
              streq(gears_shader_form_name(GEARS_SHADER_NONE), "none") &&
              streq(gears_shader_form_name(99), "none"),
          61, "shader form names");
    check(streq(gears_shaders_summary(GEARS_SHADER_COMPILED, GEARS_SHADER_COMPILED), "compiled") &&
              streq(gears_shaders_summary(GEARS_SHADER_FALLBACK, GEARS_SHADER_FALLBACK), "fallback") &&
              streq(gears_shaders_summary(GEARS_SHADER_COMPILED, GEARS_SHADER_FALLBACK), "mixed") &&
              streq(gears_shaders_summary(GEARS_SHADER_FALLBACK, GEARS_SHADER_COMPILED), "mixed") &&
              streq(gears_shaders_summary(GEARS_SHADER_COMPILED, GEARS_SHADER_NONE), "partial") &&
              streq(gears_shaders_summary(GEARS_SHADER_NONE, GEARS_SHADER_NONE), "none"),
          62, "shaders summary words");

    /* Build compiled-style containers (> 1024 bytes, with RDEF and STAT like fxc) */
    comp_vs_n = build_syn_dxbc(comp_vs, sizeof comp_vs, GEARS_DXBC_VS, 0, 0, 1, 900, good_in, 2);
    comp_ps_n = build_syn_dxbc(comp_ps, sizeof comp_ps, GEARS_DXBC_PS, 0, 0, 1, 800, ps_in, 2);
    check(comp_vs_n > GEARS_DXBC_MAX && comp_ps_n > GEARS_DXBC_MAX &&
              gears_dxbc_check(comp_vs, comp_vs_n, GEARS_DXBC_VS) == NULL &&
              gears_dxbc_check(comp_ps, comp_ps_n, GEARS_DXBC_PS) == NULL,
          62, "compiled-style VS and PS (> 1024 bytes, with RDEF/STAT) pass gears_dxbc_check");

    /* Row 64: gears_dxbc_check_vs_layout positive and red cases */
    check(gears_dxbc_check_vs_layout(g_vs, g_vs_n) == NULL, 64, "assembled VS layout matches POSITION + NORMAL");
    check(gears_dxbc_check_vs_layout(comp_vs, comp_vs_n) == NULL, 64, "compiled-style VS layout matches");
    {
        const struct syn_sig rev_ci[2] = {
            {0, "normal", 0, 0, 3, 1, 0x7, 0x7},
            {0, "Position", 0, 0, 3, 0, 0x7, 0x7},
        };
        bad_n = build_syn_dxbc(bad_vs, sizeof bad_vs, GEARS_DXBC_VS, 0, 0, 1, 0, rev_ci, 2);
        check(bad_n > 0 && gears_dxbc_check_vs_layout(bad_vs, bad_n) == NULL, 64,
              "layout accepts reversed order and ASCII case-folded semantics");
        bad_n = build_syn_dxbc(bad_vs, sizeof bad_vs, GEARS_DXBC_VS, 1, 0, 1, 0, good_in, 2);
        check(bad_n > 0 && gears_dxbc_check_vs_layout(bad_vs, bad_n) == NULL, 64, "layout accepts ISG1 (stream 0)");
    }
    check(gears_dxbc_check_vs_layout(NULL, 0) != NULL && gears_dxbc_check_vs_layout(comp_vs, 20) != NULL, 64,
          "red: NULL or truncated container rejected by layout check");
    {
        /* Missing ISGN */
        bad_n = build_syn_dxbc(bad_vs, sizeof bad_vs, GEARS_DXBC_VS, 0, 1, 1, 0, NULL, 0);
        check(bad_n > 0 && gears_dxbc_check_vs_layout(bad_vs, bad_n) != NULL, 64, "red: missing ISGN rejected");
        /* Missing NORMAL */
        bad_n = build_syn_dxbc(bad_vs, sizeof bad_vs, GEARS_DXBC_VS, 0, 0, 1, 0, good_in, 1);
        check(bad_n > 0 && gears_dxbc_check_vs_layout(bad_vs, bad_n) != NULL, 64, "red: missing NORMAL rejected");
        /* Extra TEXCOORD */
        const struct syn_sig extra[3] = {
            {0, "POSITION", 0, 0, 3, 0, 0x7, 0x7},
            {0, "NORMAL", 0, 0, 3, 1, 0x7, 0x7},
            {0, "TEXCOORD", 0, 0, 3, 2, 0x3, 0x3},
        };
        bad_n = build_syn_dxbc(bad_vs, sizeof bad_vs, GEARS_DXBC_VS, 0, 0, 1, 0, extra, 3);
        check(bad_n > 0 && gears_dxbc_check_vs_layout(bad_vs, bad_n) != NULL, 64, "red: extra TEXCOORD rejected");
        /* Wrong semantic name */
        const struct syn_sig wrong_name[2] = {
            {0, "POSITION", 0, 0, 3, 0, 0x7, 0x7},
            {0, "COLOR", 0, 0, 3, 1, 0x7, 0x7},
        };
        bad_n = build_syn_dxbc(bad_vs, sizeof bad_vs, GEARS_DXBC_VS, 0, 0, 1, 0, wrong_name, 2);
        check(bad_n > 0 && gears_dxbc_check_vs_layout(bad_vs, bad_n) != NULL, 64, "red: COLOR instead of NORMAL rejected");
        /* Duplicate POSITION */
        const struct syn_sig dup[2] = {
            {0, "POSITION", 0, 0, 3, 0, 0x7, 0x7},
            {0, "POSITION", 0, 0, 3, 1, 0x7, 0x7},
        };
        bad_n = build_syn_dxbc(bad_vs, sizeof bad_vs, GEARS_DXBC_VS, 0, 0, 1, 0, dup, 2);
        check(bad_n > 0 && gears_dxbc_check_vs_layout(bad_vs, bad_n) != NULL, 64, "red: duplicate POSITION rejected");
        /* Wrong semantic index */
        const struct syn_sig bad_idx[2] = {
            {0, "POSITION", 1, 0, 3, 0, 0x7, 0x7},
            {0, "NORMAL", 0, 0, 3, 1, 0x7, 0x7},
        };
        bad_n = build_syn_dxbc(bad_vs, sizeof bad_vs, GEARS_DXBC_VS, 0, 0, 1, 0, bad_idx, 2);
        check(bad_n > 0 && gears_dxbc_check_vs_layout(bad_vs, bad_n) != NULL, 64, "red: POSITION1 rejected");
        /* Wrong component type (uint3 instead of float3) */
        const struct syn_sig bad_type[2] = {
            {0, "POSITION", 0, 0, 1, 0, 0x7, 0x7},
            {0, "NORMAL", 0, 0, 3, 1, 0x7, 0x7},
        };
        bad_n = build_syn_dxbc(bad_vs, sizeof bad_vs, GEARS_DXBC_VS, 0, 0, 1, 0, bad_type, 2);
        check(bad_n > 0 && gears_dxbc_check_vs_layout(bad_vs, bad_n) != NULL, 64, "red: uint3 POSITION rejected");
        /* Wrong component mask (float4 instead of float3) */
        const struct syn_sig bad_mask[2] = {
            {0, "POSITION", 0, 0, 3, 0, 0xf, 0xf},
            {0, "NORMAL", 0, 0, 3, 1, 0x7, 0x7},
        };
        bad_n = build_syn_dxbc(bad_vs, sizeof bad_vs, GEARS_DXBC_VS, 0, 0, 1, 0, bad_mask, 2);
        check(bad_n > 0 && gears_dxbc_check_vs_layout(bad_vs, bad_n) != NULL, 64, "red: float4 POSITION rejected");
        /* Unused NORMAL (rw == 0) */
        const struct syn_sig unused_nrm[2] = {
            {0, "POSITION", 0, 0, 3, 0, 0x7, 0x7},
            {0, "NORMAL", 0, 0, 3, 1, 0x7, 0x0},
        };
        bad_n = build_syn_dxbc(bad_vs, sizeof bad_vs, GEARS_DXBC_VS, 0, 0, 1, 0, unused_nrm, 2);
        check(bad_n > 0 && gears_dxbc_check_vs_layout(bad_vs, bad_n) != NULL, 64, "red: unused NORMAL rejected");
        /* ISG1 non-zero stream */
        const struct syn_sig bad_stream[2] = {
            {1, "POSITION", 0, 0, 3, 0, 0x7, 0x7},
            {0, "NORMAL", 0, 0, 3, 1, 0x7, 0x7},
        };
        bad_n = build_syn_dxbc(bad_vs, sizeof bad_vs, GEARS_DXBC_VS, 1, 0, 1, 0, bad_stream, 2);
        check(bad_n > 0 && gears_dxbc_check_vs_layout(bad_vs, bad_n) != NULL, 64, "red: ISG1 stream != 0 rejected");
        /* Real fxc container from tritonBlitShaders.h (SV_VertexID) must be rejected */
        struct blob fxc_vs;
        if (load_fxc(fxc_path, "g_tritonBlitVS", &fxc_vs))
            check(gears_dxbc_check_vs_layout(fxc_vs.b, fxc_vs.n) != NULL, 64,
                  "red: fxc blit VS (SV_VertexID) rejected by gears layout check");
    }

    /* Happy path: both compiled, no finding */
    memset(&vi, 0, sizeof vi);
    vi.program_type = GEARS_DXBC_VS;
    vi.compiler = GEARS_COMPILER_OK;
    vi.compiled = comp_vs;
    vi.compiled_len = comp_vs_n;
    vi.fallback = g_vs;
    vi.fallback_len = g_vs_n;
    memset(&pi, 0, sizeof pi);
    pi.program_type = GEARS_DXBC_PS;
    pi.compiler = GEARS_COMPILER_OK;
    pi.compiled = comp_ps;
    pi.compiled_len = comp_ps_n;
    pi.fallback = g_ps;
    pi.fallback_len = g_ps_n;
    check(gears_shader_choose(&vi, &vc) == GEARS_CHOOSE_OK && vc.form == GEARS_SHADER_COMPILED &&
              vc.bytes == comp_vs && vc.len == comp_vs_n && vc.have_hash && memcmp(vc.hash, comp_vs + 4, 16) == 0 &&
              vc.detail == NULL,
          61, "first form: compiled VS chosen when DLL present and compile succeeded");
    check(gears_shader_choose(&pi, &pc) == GEARS_CHOOSE_OK && pc.form == GEARS_SHADER_COMPILED &&
              pc.bytes == comp_ps && pc.len == comp_ps_n && pc.have_hash && memcmp(pc.hash, comp_ps + 4, 16) == 0 &&
              pc.detail == NULL,
          61, "first form: compiled PS chosen when DLL present and compile succeeded");
    check(gears_shader_finding_format(&vc, &pc, &vi, &pi, finding, sizeof finding) == 0 && finding[0] == '\0', 61,
          "no shader-finding when both shaders compiled");
    gears_result_init(&r, OTEST_PASS, GEARS_PHASE_RESULT);
    r.have_shaders = 1;
    r.vs_form = vc.form;
    r.ps_form = pc.form;
    memcpy(r.vs_hash, vc.hash, 16);
    memcpy(r.ps_hash, pc.hash, 16);
    check(gears_format(&r, g_text, sizeof g_text) > 0 && line_with(g_text, "shaders=", l, sizeof l) &&
              strstr(l, "shaders=compiled vs-form=compiled vs=") == l && strstr(l, " ps-form=compiled ps=") != NULL &&
              !line_with(g_text, "shader-finding=", l, sizeof l),
          61, "compiled pass result names compiled for both shaders and omits shader-finding");

    /* Row 61: Case 1 — DLL absent, and missing D3DCompile export */
    {
        struct gears_shader_in vi1 = vi, pi1 = pi;
        vi1.compiler = pi1.compiler = GEARS_COMPILER_DLL_ABSENT;
        vi1.compiler_hr = pi1.compiler_hr = 0x8007007eu; /* ERROR_MOD_NOT_FOUND */
        vi1.compiled = pi1.compiled = NULL;
        vi1.compiled_len = pi1.compiled_len = 0;
        check(gears_shader_choose(&vi1, &vc) == GEARS_CHOOSE_OK && vc.form == GEARS_SHADER_FALLBACK &&
                  vc.bytes == g_vs && vc.len == g_vs_n && memcmp(vc.hash, g_vs + 4, 16) == 0 && vc.detail != NULL,
              61, "DLL absent: VS falls back to hand-assembled SM5 container");
        check(gears_shader_choose(&pi1, &pc) == GEARS_CHOOSE_OK && pc.form == GEARS_SHADER_FALLBACK &&
                  pc.bytes == g_ps && pc.len == g_ps_n && memcmp(pc.hash, g_ps + 4, 16) == 0 && pc.detail != NULL,
              61, "DLL absent: PS falls back to hand-assembled SM5 container");
        size_t fn = gears_shader_finding_format(&vc, &pc, &vi1, &pi1, finding, sizeof finding);
        check(fn > 0 && strstr(finding, "fallback(vs,ps)") != NULL && strstr(finding, "d3dcompiler_47.dll") != NULL &&
                  strstr(finding, "0x8007007e") != NULL,
              61, "DLL absent: shader-finding records both-shader fallback, DLL name and HRESULT");
        gears_result_init(&r, OTEST_PASS, GEARS_PHASE_RESULT);
        r.have_shaders = 1;
        r.vs_form = vc.form;
        r.ps_form = pc.form;
        memcpy(r.vs_hash, vc.hash, 16);
        memcpy(r.ps_hash, pc.hash, 16);
        r.shader_finding = finding;
        check(gears_format(&r, g_text, sizeof g_text) > 0 && strncmp(g_text, "pass code=0 ", 12) == 0 &&
                  line_with(g_text, "shaders=", l, sizeof l) && strstr(l, "shaders=fallback vs-form=fallback ") == l &&
                  strstr(l, " ps-form=fallback ") != NULL && line_with(g_text, "shader-finding=", l, sizeof l),
              61, "DLL absent: fallback run is still pass (code 0) with fallback forms and shader-finding");

        vi1.compiler = pi1.compiler = GEARS_COMPILER_MISSING_EXPORT;
        vi1.compiler_hr = pi1.compiler_hr = 0;
        check(gears_shader_choose(&vi1, &vc) == GEARS_CHOOSE_OK && vc.form == GEARS_SHADER_FALLBACK &&
                  gears_shader_choose(&pi1, &pc) == GEARS_CHOOSE_OK && pc.form == GEARS_SHADER_FALLBACK,
              61, "missing D3DCompile export: falls back for both shaders");
        fn = gears_shader_finding_format(&vc, &pc, &vi1, &pi1, finding, sizeof finding);
        check(fn > 0 && strstr(finding, "D3DCompile") != NULL, 61, "missing export finding names D3DCompile");
    }

    /* Row 62: Case 2 — compile error (VS only, PS only, both, NULL blob, corrupt blob) */
    {
        struct gears_shader_in vi2 = vi, pi2 = pi;
        vi2.compile_hr = 0x80004005u;
        vi2.compiled = NULL;
        vi2.compiled_len = 0;
        vi2.compile_err = "gears.hlsl(10,1): error X3000\nline 2";
        check(gears_shader_choose(&vi2, &vc) == GEARS_CHOOSE_OK && vc.form == GEARS_SHADER_FALLBACK &&
                  gears_shader_choose(&pi2, &pc) == GEARS_CHOOSE_OK && pc.form == GEARS_SHADER_COMPILED,
              62, "VS compile error, PS compiles: mixed (VS fallback, PS compiled)");
        size_t fn = gears_shader_finding_format(&vc, &pc, &vi2, &pi2, finding, sizeof finding);
        check(fn > 0 && strstr(finding, "fallback(vs)") != NULL && strstr(finding, "0x80004005") != NULL &&
                  strstr(finding, "X3000") != NULL && strchr(finding, '\n') == NULL,
              62, "VS compile error finding names fallback(vs), HRESULT, sanitized error");
        gears_result_init(&r, OTEST_PASS, GEARS_PHASE_RESULT);
        r.have_shaders = 1;
        r.vs_form = vc.form;
        r.ps_form = pc.form;
        memcpy(r.vs_hash, vc.hash, 16);
        memcpy(r.ps_hash, pc.hash, 16);
        r.shader_finding = finding;
        check(gears_format(&r, g_text, sizeof g_text) > 0 && line_with(g_text, "shaders=", l, sizeof l) &&
                  strstr(l, "shaders=mixed vs-form=fallback ") == l && strstr(l, " ps-form=compiled ") != NULL,
              62, "mixed result names vs-form=fallback and ps-form=compiled");

        /* PS-only compile failure */
        vi2 = vi;
        pi2 = pi;
        pi2.compile_hr = 0x80004005u;
        pi2.compiled = NULL;
        pi2.compiled_len = 0;
        check(gears_shader_choose(&vi2, &vc) == GEARS_CHOOSE_OK && vc.form == GEARS_SHADER_COMPILED &&
                  gears_shader_choose(&pi2, &pc) == GEARS_CHOOSE_OK && pc.form == GEARS_SHADER_FALLBACK,
              62, "PS compile error, VS compiles: mixed (VS compiled, PS fallback)");
        fn = gears_shader_finding_format(&vc, &pc, &vi2, &pi2, finding, sizeof finding);
        check(fn > 0 && strstr(finding, "fallback(ps)") != NULL && strstr(finding, "0x80004005") != NULL, 62,
              "PS compile error finding names fallback(ps) and HRESULT");

        /* S_OK with NULL blob falls back */
        vi2 = vi;
        vi2.compile_hr = 0;
        vi2.compiled = NULL;
        vi2.compiled_len = 0;
        check(gears_shader_choose(&vi2, &vc) == GEARS_CHOOSE_OK && vc.form == GEARS_SHADER_FALLBACK, 62,
              "D3DCompile S_OK with NULL blob falls back");

        /* Corrupt compiled container (flipped bit) falls back */
        memcpy(bad_vs, comp_vs, comp_vs_n);
        bad_vs[comp_vs_n - 1] ^= 0x80u;
        vi2 = vi;
        vi2.compiled = bad_vs;
        vi2.compiled_len = comp_vs_n;
        check(gears_shader_choose(&vi2, &vc) == GEARS_CHOOSE_OK && vc.form == GEARS_SHADER_FALLBACK, 62,
              "corrupt compiled DXBC container falls back");

        /* Finding truncation into a small buffer */
        char tiny[20];
        memset(tiny, 'Q', sizeof tiny);
        fn = gears_shader_finding_format(&vc, &pc, &vi2, &pi2, tiny, sizeof tiny);
        check(fn > 0 && fn < sizeof tiny && tiny[fn] == '\0', 62, "short finding buffer is NUL-terminated without overflow");
        check(gears_shader_finding_format(&vc, &pc, &vi2, &pi2, tiny, 0) == 0, 62, "zero finding cap returns 0");
    }

    /* Row 63: Case 3 — compiled shader refused on device (no fallback; 50 live, 22 lost) */
    {
        uint8_t h[16];
        memcpy(h, comp_vs + 4, 16);
        gears_result_init(&r, OTEST_PASS, GEARS_PHASE_DRAW);
        gears_shader_rejected(&r, GEARS_CALL_VS, GEARS_SHADER_COMPILED, 0x80070057u, 0, 1, h, msg, sizeof msg);
        check(r.outcome == OTEST_SETUP_ERROR && r.phase == GEARS_PHASE_RESOURCES &&
                  streq(r.cause, "shader-rejected") && streq(r.call, "CreateVertexShader") &&
                  strstr(msg, "compiled DXBC") != NULL && strstr(msg, "fallback") == NULL,
              63, "compiled VS refused live: 50, names compiled DXBC (no fallback)");
        gears_result_init(&r, OTEST_PASS, GEARS_PHASE_DRAW);
        gears_shader_rejected(&r, GEARS_CALL_PS, GEARS_SHADER_COMPILED, 0x80070057u, 0, 1, h, msg, sizeof msg);
        check(r.outcome == OTEST_SETUP_ERROR && streq(r.call, "CreatePixelShader") &&
                  strstr(msg, "compiled DXBC") != NULL && strstr(msg, "fallback") == NULL,
              63, "compiled PS refused live: 50, names compiled DXBC (no fallback)");
        gears_result_init(&r, OTEST_PASS, GEARS_PHASE_DRAW);
        gears_shader_rejected(&r, GEARS_CALL_VS, GEARS_SHADER_COMPILED, 0x887A0005u, 0x887A0005u, 1, h, msg,
                              sizeof msg);
        check(r.outcome == OTEST_DEVICE_LOST_BEFORE_SUBMIT, 63, "compiled VS refused on lost device: 22");
    }

    /* Row 64: Case 4 — compiled VS layout mismatch does NOT fall back */
    {
        const struct syn_sig bad_in[2] = {
            {0, "POSITION", 0, 0, 3, 0, 0x7, 0x7},
            {0, "TEXCOORD", 0, 0, 3, 1, 0x7, 0x7},
        };
        bad_n = build_syn_dxbc(bad_vs, sizeof bad_vs, GEARS_DXBC_VS, 0, 0, 1, 0, bad_in, 2);
        struct gears_shader_in vi4 = vi;
        vi4.compiled = bad_vs;
        vi4.compiled_len = bad_n;
        check(bad_n > 0 && gears_dxbc_check(bad_vs, bad_n, GEARS_DXBC_VS) == NULL, 64,
              "red setup: mismatched-layout VS is otherwise valid DXBC");
        check(gears_shader_choose(&vi4, &vc) == GEARS_CHOOSE_LAYOUT_ERROR && vc.form == GEARS_SHADER_COMPILED &&
                  streq(vc.cause, "shader-layout") && vc.detail != NULL && vc.have_hash &&
                  memcmp(vc.hash, bad_vs + 4, 16) == 0,
              64, "compiled VS layout mismatch returns GEARS_CHOOSE_LAYOUT_ERROR (50, no fallback)");
        gears_result_init(&r, OTEST_PASS, GEARS_PHASE_DRAW);
        gears_shader_rejected(&r, GEARS_CALL_LAYOUT, GEARS_SHADER_COMPILED, 0x80070057u, 0, 1, vc.hash, msg,
                              sizeof msg);
        check(r.outcome == OTEST_SETUP_ERROR && streq(r.call, "CreateInputLayout") &&
                  strstr(msg, "input layout") != NULL && strstr(msg, "compiled DXBC") != NULL,
              64, "CreateInputLayout refusal on compiled VS: 50, names compiled DXBC");
    }

    /* Row 65: Case 5 — fallback container refused (both forms failed: exit 50) */
    {
        /* Fallback self-check fails (empty or corrupt fallback when DLL absent) */
        struct gears_shader_in vi5 = vi;
        vi5.compiler = GEARS_COMPILER_DLL_ABSENT;
        vi5.compiled = NULL;
        vi5.compiled_len = 0;
        vi5.fallback = NULL;
        vi5.fallback_len = 0;
        check(gears_shader_choose(&vi5, &vc) == GEARS_CHOOSE_BOTH_FAILED && vc.form == GEARS_SHADER_NONE &&
                  streq(vc.cause, "shader-container") && vc.detail != NULL,
              65, "DLL absent + empty fallback -> GEARS_CHOOSE_BOTH_FAILED (50)");

        memcpy(bad_vs, g_vs, g_vs_n);
        bad_vs[g_vs_n - 1] ^= 1u;
        vi5.fallback = bad_vs;
        vi5.fallback_len = g_vs_n;
        check(gears_shader_choose(&vi5, &vc) == GEARS_CHOOSE_BOTH_FAILED && vc.form == GEARS_SHADER_NONE &&
                  streq(vc.cause, "shader-container"),
              65, "DLL absent + corrupt fallback -> GEARS_CHOOSE_BOTH_FAILED (50)");

        /* Device refuses fallback container on live device -> 50 naming both forms failed; lost -> 22 */
        for (int c = 0; c < 3; c++) {
            gears_result_init(&r, OTEST_PASS, GEARS_PHASE_DRAW);
            gears_shader_rejected(&r, c, GEARS_SHADER_FALLBACK, 0x80070057u, 0, 1, g_vs + 4, msg, sizeof msg);
            check(r.outcome == OTEST_SETUP_ERROR && r.phase == GEARS_PHASE_RESOURCES &&
                      streq(r.cause, "shader-rejected") && strstr(msg, "fallback DXBC") != NULL &&
                      strstr(msg, "both forms failed") != NULL,
                  65, "fallback refused on live device: 50, names fallback DXBC and both forms failed");
            gears_result_init(&r, OTEST_PASS, GEARS_PHASE_DRAW);
            gears_shader_rejected(&r, c, GEARS_SHADER_FALLBACK, 0x887A0005u, 0x887A0005u, 1, g_vs + 4, msg,
                                  sizeof msg);
            check(r.outcome == OTEST_DEVICE_LOST_BEFORE_SUBMIT, 65, "fallback refused on lost device: 22");
        }
        /* S_OK without object on fallback -> 50 naming both forms failed */
        gears_result_init(&r, OTEST_PASS, GEARS_PHASE_DRAW);
        gears_shader_rejected(&r, GEARS_CALL_VS, GEARS_SHADER_FALLBACK, 0, 0, 0, g_vs + 4, msg, sizeof msg);
        check(r.outcome == OTEST_SETUP_ERROR && strstr(msg, "no object") != NULL &&
                  strstr(msg, "both forms failed") != NULL,
              65, "fallback S_OK without object: 50, names no object and both forms failed");
        /* Full formatted result of both-forms-failed shows code=50, shaders=fallback, shader-finding, message */
        r.have_shaders = 1;
        r.vs_form = GEARS_SHADER_FALLBACK;
        r.ps_form = GEARS_SHADER_FALLBACK;
        memcpy(r.vs_hash, g_vs + 4, 16);
        memcpy(r.ps_hash, g_ps + 4, 16);
        r.shader_finding = "fallback(vs,ps): d3dcompiler_47.dll absent (hr=0x8007007e)";
        check(gears_format(&r, g_text, sizeof g_text) > 0 && strncmp(g_text, "setup-error code=50 phase=resources\n", 36) == 0 &&
                  line_with(g_text, "shaders=", l, sizeof l) && strstr(l, "shaders=fallback ") == l &&
                  line_with(g_text, "shader-finding=", l, sizeof l) &&
                  line_with(g_text, "message=", l, sizeof l) && strstr(l, "both forms failed") != NULL,
              65, "both-forms-failed result carries code=50, shaders=fallback, shader-finding and message");
    }
}

/* ------------------------------------------------------------ main */

int
main(int argc, char **argv)
{
    rows2_18_args();
    row43_phases();
    row18_window_refusal();
    row32_math();
    rows22_27_shaders(argc > 1 ? argv[1] : NULL);
    rows28_31_scene();
    rows33_42_judge();
    rows47_48_crc_bmp();
    rows43_46_result();
    rows53_55_gdi();
    rows61_65_shader_route(argc > 1 ? argv[1] : NULL);
    printf("gears core: %u checks, %u failed\n", g_checks, g_failed);
    return g_failed ? 1 : 0;
}
