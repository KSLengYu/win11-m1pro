/* SPDX-License-Identifier: MIT
 *
 * Host test of the off-screen test program's portable core (otest_core.c):
 * one block per logic row of FAILURE-MODES.md marked "host". Rows marked
 * "source" are checks on the text of main.c and otest_core.c, done by
 * run-host-tests.sh; rows marked "build" are done by build.sh. Written before
 * the code.
 */
#define _POSIX_C_SOURCE 200809L /* pthreads */
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "otest_core.h"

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

static int
starts(const char *s, const char *prefix)
{
    return s != NULL && strncmp(s, prefix, strlen(prefix)) == 0;
}

/* The text's line n (0-based) into out; 0 when there is no such line. */
static int
line(const char *text, int n, char *out, size_t cap)
{
    const char *p = text, *e;
    size_t len;

    for (; n > 0; n--) {
        p = strchr(p, '\n');
        if (p == NULL)
            return 0;
        p++;
    }
    if (*p == '\0')
        return 0;
    e = strchr(p, '\n');
    len = e ? (size_t)(e - p) : strlen(p);
    if (len >= cap)
        return 0;
    memcpy(out, p, len);
    out[len] = '\0';
    return 1;
}

/* The line that starts with key (e.g. "cause="), copied into out. */
static int
find_line(const char *text, const char *key, char *out, size_t cap)
{
    for (int n = 0; line(text, n, out, cap); n++)
        if (starts(out, key))
            return 1;
    return 0;
}

static size_t
fmt(const struct otest_result *r, char *buf, size_t cap)
{
    return otest_format(r, buf, cap);
}

/* ------------------------------------------------------------ row 18 */
static void
row18_outcomes(void)
{
    static const struct {
        enum otest_outcome o;
        int code;
        const char *word;
    } t[] = {
        {OTEST_PASS, 0, "pass"},
        {OTEST_NO_DEVICE, 10, "no-device"},
        {OTEST_SUBMIT_REFUSED, 20, "submit-refused"},
        {OTEST_MAP_ERROR, 21, "map-error"},
        {OTEST_DEVICE_LOST_BEFORE_SUBMIT, 22, "device-lost-before-submit"},
        {OTEST_NO_COMPLETION, 23, "no-completion"},
        {OTEST_DEVICE_LOST_OTHER, 24, "device-lost-other"},
        {OTEST_READBACK_DIFFERS, 30, "readback-differs"},
        {OTEST_TIMEOUT, 40, "timeout"},
        {OTEST_SETUP_ERROR, 50, "setup-error"},
        {OTEST_CRASH, 60, "crash"},
    };
    size_t n = sizeof t / sizeof t[0];
    char buf[OTEST_RESULT_MAX], first[128], want[128];
    struct otest_result r;

    for (size_t i = 0; i < n; i++) {
        check(otest_outcome_code(t[i].o) == t[i].code, 18, "exit code of an outcome");
        check(streq(otest_outcome_word(t[i].o), t[i].word), 18, "first word of an outcome");
        for (size_t j = 0; j < i; j++)
            check(!streq(otest_outcome_word(t[i].o), otest_outcome_word(t[j].o)), 18,
                  "first words are distinct");
        otest_result_init(&r, t[i].o, OTEST_PHASE_WAIT);
        check(fmt(&r, buf, sizeof buf) > 0, 18, "every outcome formats");
        snprintf(want, sizeof want, "%s code=%d phase=wait", t[i].word, t[i].code);
        check(line(buf, 0, first, sizeof first) && streq(first, want), 18,
              "first line is exactly '<word> code=<n> phase=<phase>'");
    }
    check(otest_outcome_word((enum otest_outcome)11) == NULL, 18, "11 is not an outcome");
    check(otest_outcome_word((enum otest_outcome)25) == NULL, 18, "25 is not an outcome");
    check(otest_outcome_code((enum otest_outcome)11) == 60, 18, "a non-outcome maps to crash's code");
    otest_result_init(&r, (enum otest_outcome)11, OTEST_PHASE_WAIT);
    check(fmt(&r, buf, sizeof buf) == 0 && buf[0] == '\0', 18, "a non-outcome does not format");

    /* Phase names: all distinct, the list as written, out of range "unknown". */
    static const char *const names[] = {"args", "output", "image-name", "environment", "load",
                                        "compile", "adapter", "create-device", "identity",
                                        "resources", "draw", "flush", "wait", "compare", "result"};
    check(sizeof names / sizeof names[0] == OTEST_PHASE_COUNT, 18, "phase count");
    for (int p = 0; p < OTEST_PHASE_COUNT; p++)
        check(streq(otest_phase_name(p), names[p]), 18, "phase name");
    check(streq(otest_phase_name(-1), "unknown"), 18, "phase -1 is unknown");
    check(streq(otest_phase_name(OTEST_PHASE_COUNT), "unknown"), 18, "phase COUNT is unknown");
}

/* ------------------------------------------------------------ rows 2, 21 */
static int
parse(int argc, const char **argv, struct otest_args *a, const char **why)
{
    return otest_parse_args(argc, (char *const *)argv, a, why);
}

static void
rows2_21_args(void)
{
    struct otest_args a;
    const char *why;

    { const char *v[] = {"t", "--out", "C:\\r\\result.txt"};
      check(parse(3, v, &a, &why) == 0 && why == NULL, 21, "--out alone is good");
      check(a.out_index == 2 && streq(a.out, "C:\\r\\result.txt"), 21, "--out value and index");
      check(a.timeout_ms == OTEST_TIMEOUT_DEFAULT_MS && a.timeout_ms == 60000u, 2,
            "default limit is 60000 ms"); }
    { const char *v[] = {"t"};
      check(parse(1, v, &a, &why) != 0 && why != NULL && a.out == NULL, 21, "--out is mandatory"); }
    { const char *v[] = {"t", "--timeout-ms", "5000"};
      check(parse(3, v, &a, &why) != 0 && a.out == NULL, 21, "--timeout-ms without --out"); }
    { const char *v[] = {"t", "--out"};
      check(parse(2, v, &a, &why) != 0 && a.out == NULL, 21, "--out without a value"); }
    { const char *v[] = {"t", "--out", ""};
      check(parse(3, v, &a, &why) != 0 && a.out == NULL, 21, "empty --out"); }
    { const char *v[] = {"t", "--out", "--timeout-ms", "5000"};
      check(parse(4, v, &a, &why) != 0 && a.out == NULL, 21, "--out whose value is an option"); }
    { const char *v[] = {"t", "--out", "a", "--out", "b"};
      check(parse(5, v, &a, &why) != 0, 21, "--out given twice"); }
    { const char *v[] = {"t", "--out", "a", "--verbose"};
      check(parse(4, v, &a, &why) != 0 && a.out_index == 2, 21,
            "unknown argument refused, good --out kept for the result"); }
    { const char *v[] = {"t", "a"};
      check(parse(2, v, &a, &why) != 0, 21, "bare word refused"); }
    { const char *v[] = {"t", "--out", "a", "--timeout-ms", "5000", "x"};
      check(parse(6, v, &a, &why) != 0, 21, "more than OTEST_ARGC_MAX arguments"); }
    { char longp[OTEST_OUT_MAX + 2];
      memset(longp, 'p', sizeof longp - 1); longp[sizeof longp - 1] = '\0';
      const char *v[] = {"t", "--out", longp};
      check(parse(3, v, &a, &why) != 0 && a.out == NULL, 21, "--out over 1024 bytes");
      longp[OTEST_OUT_MAX] = '\0';
      check(parse(3, v, &a, &why) == 0, 21, "--out of exactly 1024 bytes"); }
    check(otest_parse_args(0, NULL, &a, &why) != 0, 21, "no argv");

    /* row 2: the limit's form and bounds */
    static const struct { const char *v; int ok; uint32_t ms; } t[] = {
        {"1000", 1, 1000u}, {"600000", 1, 600000u}, {"60000", 1, 60000u}, {"12345", 1, 12345u},
        {"999", 0, 0}, {"600001", 0, 0}, {"0", 0, 0}, {"01000", 0, 0}, {"+1000", 0, 0},
        {"-1000", 0, 0}, {"1000ms", 0, 0}, {" 1000", 0, 0}, {"", 0, 0}, {"1e4", 0, 0},
        {"4294968296", 0, 0}, {"99999999999999999999", 0, 0},
    };
    for (size_t i = 0; i < sizeof t / sizeof t[0]; i++) {
        const char *v[] = {"t", "--timeout-ms", t[i].v, "--out", "r.txt"};
        int rc = parse(5, v, &a, &why);
        check(t[i].ok ? (rc == 0 && a.timeout_ms == t[i].ms) : (rc != 0 && a.out_index == 4), 2,
              t[i].v);
    }
    { const char *v[] = {"t", "--timeout-ms", "2000", "--timeout-ms", "3000"};
      check(parse(5, v, &a, &why) != 0, 2, "--timeout-ms given twice"); }
    { const char *v[] = {"t", "--out", "r.txt", "--timeout-ms"};
      check(parse(4, v, &a, &why) != 0, 2, "--timeout-ms without a value"); }
}

/* ------------------------------------------------------------ row 13 */
static void
row13_environment(void)
{
    static const char *const exact[] = {"HONEYKRISP_RT_DEVICE", "VK_ICD_FILENAMES", "VK_DRIVER_FILES",
                                        "VK_ADD_DRIVER_FILES", "VK_LAYER_PATH", "VK_ADD_LAYER_PATH",
                                        "VK_INSTANCE_LAYERS"};
    static const char *const prefixes[] = {"VK_", "MESA_", "AGX_", "ASAHI_", "DXVK_", "HONEYKRISP_"};
    char e[128];

    /* the seven earlier exact names: still refused, still listed for Windows' own lookup */
    check(otest_env_exact_count == sizeof exact / sizeof exact[0], 13, "exact list length");
    for (size_t i = 0; i < sizeof exact / sizeof exact[0]; i++) {
        int listed = 0;
        for (size_t j = 0; j < otest_env_exact_count; j++)
            listed |= streq(otest_env_exact[j], exact[i]);
        check(listed, 13, "exact name in the list for the Windows lookups");
        snprintf(e, sizeof e, "%s=1", exact[i]);
        check(otest_env_entry_refused(e), 13, exact[i]);
        snprintf(e, sizeof e, "%s=", exact[i]);
        check(otest_env_entry_refused(e), 13, "an empty value is still present");
        snprintf(e, sizeof e, "X%s=1", exact[i]);
        check(!otest_env_entry_refused(e), 13, "a name that only contains it is not refused");
    }
    /* every prefix, any rest, any case, empty value, no '=' */
    for (size_t i = 0; i < sizeof prefixes / sizeof prefixes[0]; i++) {
        snprintf(e, sizeof e, "%sANYTHING=1", prefixes[i]);
        check(otest_env_entry_refused(e), 13, e);
        snprintf(e, sizeof e, "%s=", prefixes[i]);
        check(otest_env_entry_refused(e), 13, "the prefix alone");
        snprintf(e, sizeof e, "%sX", prefixes[i]);
        check(otest_env_entry_refused(e), 13, "no '='");
        snprintf(e, sizeof e, "%smixed=1", prefixes[i]);
        for (char *p = e; *p && *p != '='; p++)
            if (*p >= 'A' && *p <= 'Z' && ((p - e) % 2) == 0)
                *p = (char)(*p - 'A' + 'a');
        check(otest_env_entry_refused(e), 13, "mixed case");
        snprintf(e, sizeof e, "MY_%sX=1", prefixes[i]);
        check(!otest_env_entry_refused(e), 13, "prefix not at the start");
        snprintf(e, sizeof e, "%.*s=1", (int)strlen(prefixes[i]) - 1, prefixes[i]);
        check(!otest_env_entry_refused(e), 13, "prefix without its '_'");
    }
    static const char *const refused[] = {"DXVK_HUD=1", "dxvk_log_level=none", "VK_LOADER_DEBUG=all",
                                          "VK_ICD_FILENAMES2=1", "VK_IMPLICIT_LAYER_PATH=x", "MESA_DEBUG=1",
                                          "mesa_loader_driver_override=x", "AGX_MESA_DEBUG=1", "ASAHI_X=",
                                          "HONEYKRISP_COMPLETION_TRACKING=1", "Vk_=1"};
    for (size_t i = 0; i < sizeof refused / sizeof refused[0]; i++)
        check(otest_env_entry_refused(refused[i]), 13, refused[i]);
    static const char *const allowed[] = {"VK=1", "XVK_A=1", "MESA=1", "AGXW_X=1", "AGX=1", "ASAHI=1",
                                          "HONEYKRISP=1", "MY_DXVK_X=1", "PATH=C:\\Windows",
                                          "ENABLE_VULKAN_RENDERDOC_CAPTURE=1", "=C:=C:\\Windows",
                                          "=VK_ICD_FILENAMES=x", "", "SystemRoot=C:\\Windows",
                                          "X=DXVK_HUD=1", "X=VK_ICD_FILENAMES", " VK_X=1"};
    for (size_t i = 0; i < sizeof allowed / sizeof allowed[0]; i++)
        check(!otest_env_entry_refused(allowed[i]), 13, allowed[i]);

    check(otest_env_name_len("VK_ICD_FILENAMES=a=b") == 16, 13, "name ends at the first '='");
    check(otest_env_name_len("=C:=C:\\x") == 3, 13, "a leading '=' belongs to the name");
    check(otest_env_name_len("NOEQ") == 4, 13, "no '=': the whole entry");
    check(otest_env_name_len("") == 0, 13, "empty entry");
    check(otest_env_name_refused("DXVK_HUDxx", 8), 13, "length-bounded name (DXVK_HUD)");
    check(otest_env_name_refused("VK_", 3), 13, "length-bounded: VK_");
    check(!otest_env_name_refused("VK_x", 2), 13, "length-bounded: VK is not VK_");
    check(!otest_env_name_refused("MESA_X", 0), 13, "length 0");

    /* the name list: every name, no duplicate, the count, spaces, the cut */
    {
        struct otest_namelist l;
        char name[128];

        otest_namelist_init(&l);
        check(l.count == 0 && l.len == 0 && l.text[0] == '\0' && !l.cut, 13, "empty list");
        otest_namelist_add(&l, "VK_ICD_FILENAMES=x", 16);
        otest_namelist_add(&l, "DXVK_HUD", 8);
        check(l.count == 2 && streq(l.text, "VK_ICD_FILENAMES DXVK_HUD"), 13, "two names, one space");
        otest_namelist_add(&l, "vk_icd_filenames", 16);
        check(l.count == 2 && streq(l.text, "VK_ICD_FILENAMES DXVK_HUD"), 13, "a duplicate in another case");
        check(otest_namelist_has(&l, "dxvk_hud", 8) && !otest_namelist_has(&l, "DXVK_HU", 7) &&
                  !otest_namelist_has(&l, "DXVK_HUDX", 9) && !otest_namelist_has(&l, "VK_ICD", 6), 13,
              "has: whole names only");
        otest_namelist_add(&l, "VK_A B", 6);
        check(l.count == 3 && streq(l.text, "VK_ICD_FILENAMES DXVK_HUD VK_A?B") &&
                  otest_namelist_has(&l, "VK_A B", 6), 13, "a space inside a name becomes '?'");
        otest_namelist_add(&l, "", 0);
        check(l.count == 3, 13, "an empty name is not added");
        otest_namelist_init(&l);
        for (int i = 0; i < 40; i++) {
            snprintf(name, sizeof name, "MESA_%02d_%s", i,
                     "XXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXX");
            otest_namelist_add(&l, name, strlen(name));
        }
        check(l.count == 40, 13, "40 long names counted");
        check(l.cut && l.len <= OTEST_ENVLIST_MAX + 4u && strlen(l.text) == l.len &&
                  l.len >= 4 && streq(l.text + l.len - 4, " ..."), 13, "the list is cut with ' ...'");
        check(starts(l.text, "MESA_00_") && strstr(l.text, "MESA_01_") != NULL, 13, "the first names kept");
        /* the edge: exactly 1024 bytes, then a cut (found while writing the code) */
        {
            static char longname[OTEST_ENVLIST_MAX + 1];
            memset(longname, 'X', OTEST_ENVLIST_MAX);
            memcpy(longname, "VK_", 3);
            otest_namelist_init(&l);
            otest_namelist_add(&l, longname, OTEST_ENVLIST_MAX);
            check(l.len == OTEST_ENVLIST_MAX && !l.cut, 13, "a list of exactly 1024 bytes is not cut");
            otest_namelist_add(&l, "VK_B", 4);
            check(l.cut && l.count == 2 && l.len == OTEST_ENVLIST_MAX + 4u && l.text[l.len] == '\0' &&
                      sizeof l.text >= OTEST_ENVLIST_MAX + 5u, 13, "1024 bytes then a cut: ' ...' and NUL fit");
        }
    }
}

/* ------------------------------------------------------------ rows 10, 11, 12, 14 */
static void
rows10_14_names(void)
{
    const char *sys = "C:\\Windows\\system32";
    const char *good =
        "C:\\Windows\\System32\\DriverStore\\FileRepository\\appleagxwddmj813unified.inf_arm64_0123456789abcdef\\AuroraD3D11Triton.dll";

    /* row 14: the program's own image name, by the gate's rule */
    const char *img = "aurora-offscreen-test.exe";
    check(otest_base_name_is("C:\\pkg\\aurora-offscreen-test.exe", img), 14, "exact");
    check(otest_base_name_is("C:\\pkg\\AURORA-Offscreen-TEST.EXE", img), 14, "case folded");
    check(otest_base_name_is("C:/pkg/aurora-offscreen-test.exe", img), 14, "forward slash");
    check(otest_base_name_is("aurora-offscreen-test.exe", img), 14, "bare name");
    check(!otest_base_name_is("C:\\pkg\\aurora-offscreen-test.exe.exe", img), 14, "suffix");
    check(!otest_base_name_is("C:\\pkg\\xaurora-offscreen-test.exe", img), 14, "prefix");
    check(!otest_base_name_is("C:\\pkg\\aurora-offscreen-test2.exe", img), 14, "other name");
    check(!otest_base_name_is("C:\\aurora-offscreen-test.exe\\", img), 14, "trailing separator");
    check(!otest_base_name_is("", img), 14, "empty path");
    check(!otest_base_name_is(NULL, img), 14, "NULL path");
    check(!otest_base_name_is("C:\\pkg\\x.exe", ""), 14, "empty name");
    check(!otest_base_name_is("C:\\pkg\\aurora-offscreen-t\xc3\xa9st.exe", img), 14,
          "non-ASCII look-alike");

    /* row 10: the KMT DX11 user-mode driver path rule */
    check(otest_umd_path_ours(good, sys), 10, "the DriverStore form");
    check(otest_umd_path_ours(good, "C:\\Windows\\system32\\"), 10, "system dir with a trailing '\\'");
    check(otest_umd_path_ours("c:\\windows\\SYSTEM32\\driverstore\\filerepository\\X\\auroraD3D11triton.DLL",
                              sys), 10, "case folded");
    check(otest_umd_path_ours("C:\\Windows\\System32\\DriverStore\\FileRepository\\x\\AuroraD3D11.dll", sys),
          10, "the native Aurora DLL");
    check(!otest_umd_path_ours("C:\\Windows\\System32\\DriverStore\\FileRepository\\x\\AuroraD3D11Legacy.dll", sys),
          10, "an unknown Aurora DLL");
    check(!otest_umd_path_ours("C:\\Windows\\System32\\DriverStore\\FileRepository\\x\\AuroraD3D11Triton.dll.bak",
                               sys), 10, "look-alike suffix");
    check(!otest_umd_path_ours("C:\\Windows\\System32\\DriverStore\\FileRepository\\x\\xAuroraD3D11Triton.dll",
                               sys), 10, "look-alike prefix");
    check(!otest_umd_path_ours("C:\\Windows\\System32\\DriverStore\\FileRepository\\x\\y\\AuroraD3D11Triton.dll",
                               sys), 10, "nested folder");
    check(!otest_umd_path_ours("C:\\Windows\\System32\\DriverStore\\FileRepository\\AuroraD3D11Triton.dll", sys),
          10, "no folder");
    check(!otest_umd_path_ours("C:\\Windows\\System32\\DriverStore\\FileRepository\\\\AuroraD3D11Triton.dll", sys),
          10, "empty folder");
    check(!otest_umd_path_ours("C:\\Windows\\System32\\AuroraD3D11Triton.dll", sys), 10, "System32 itself");
    check(!otest_umd_path_ours("C:\\Windows\\System32\\DriverStore\\FileRepositoryX\\x\\AuroraD3D11Triton.dll",
                               sys), 10, "prefix-only folder match");
    check(!otest_umd_path_ours("C:\\Windows\\System32\\DriverStore\\FileRepository\\..\\AuroraD3D11Triton.dll",
                               sys), 10, "'..' folder");
    check(!otest_umd_path_ours("C:\\Windows\\System32\\DriverStore\\FileRepository\\.\\AuroraD3D11Triton.dll",
                               sys), 10, "'.' folder");
    check(!otest_umd_path_ours("C:\\Windows\\System32\\DriverStore\\FileRepository\\a:b\\AuroraD3D11Triton.dll",
                               sys), 10, "':' in the folder");
    check(!otest_umd_path_ours("C:\\Windows\\System32\\DriverStore\\FileRepository\\x/AuroraD3D11Triton.dll",
                               sys), 10, "'/' separator");
    check(!otest_umd_path_ours("C:/Windows/System32/DriverStore/FileRepository/x/AuroraD3D11Triton.dll",
                               "C:/Windows/System32"), 10, "'/' everywhere");
    check(!otest_umd_path_ours("D:\\Windows\\System32\\DriverStore\\FileRepository\\x\\AuroraD3D11Triton.dll",
                               sys), 10, "another drive");
    check(!otest_umd_path_ours("", sys) && !otest_umd_path_ours(NULL, sys) && !otest_umd_path_ours(good, "")
              && !otest_umd_path_ours(good, NULL), 10, "empty or NULL");

    /* row 10: exactly one adapter of ours */
    check(streq(otest_adapter_verdict(0), "no-adapter"), 10, "no adapter of ours");
    check(otest_adapter_verdict(1) == NULL, 10, "exactly one");
    check(streq(otest_adapter_verdict(2), "ambiguous"), 10, "two adapters of ours");

    /* rows 11, 12: whole-path equality */
    check(otest_path_equal(good, good), 11, "same path");
    check(otest_path_equal("C:\\WINDOWS\\system32\\dxgi.dll", "c:\\windows\\System32\\DXGI.dll"), 12,
          "case folded");
    check(!otest_path_equal("C:\\Windows\\System32\\dxgi.dll", "C:\\pkg\\dxgi.dll"), 12, "planted copy");
    check(!otest_path_equal("C:\\Windows\\System32\\dxgi.dll", "C:\\Windows\\System32\\dxgi.dll2"), 12,
          "longer");
    check(!otest_path_equal("C:\\x\\\xc3\xa9", "C:\\x\\\xc3\x89"), 11, "non-ASCII compares exactly");
    check(!otest_path_equal(NULL, good) && !otest_path_equal(good, NULL), 11, "NULL");
}

/* ------------------------------------------------------------ rows 15, 16 */
static uint8_t g_img[OTEST_DIM * 512u];

static void
paint(uint32_t pitch, int whole, uint8_t padding)
{
    memset(g_img, padding, sizeof g_img);
    for (uint32_t y = 0; y < OTEST_DIM; y++)
        for (uint32_t x = 0; x < OTEST_DIM; x++) {
            uint8_t *p = g_img + y * pitch + x * 4u;
            if (whole || x < OTEST_HALF) {
                p[0] = (uint8_t)(x * 4u);
                p[1] = (uint8_t)(y * 4u);
                p[2] = 64;
                p[3] = 255;
            } else {
                p[0] = OTEST_CLEAR_R;
                p[1] = OTEST_CLEAR_G;
                p[2] = OTEST_CLEAR_B;
                p[3] = 255;
            }
        }
}

static void
rows15_16_pattern(void)
{
    uint8_t px[4];
    struct otest_cmp c;
    int clash = 0;

    for (uint32_t y = 0; y < OTEST_DIM; y++)
        for (uint32_t x = 0; x < OTEST_DIM; x++) {
            otest_expected(x, y, px);
            if (x < OTEST_HALF) {
                if (px[0] != x * 4u || px[1] != y * 4u || px[2] != 64 || px[3] != 255)
                    clash |= 2;
                if (px[0] == OTEST_CLEAR_R && px[1] == OTEST_CLEAR_G && px[2] == OTEST_CLEAR_B)
                    clash |= 1;
            } else if (px[0] != 16 || px[1] != 32 || px[2] != 48 || px[3] != 255) {
                clash |= 4;
            }
        }
    check(!(clash & 2), 15, "left half is (x*4, y*4, 64, 255)");
    check(!(clash & 4), 15, "right half is the clear colour (16, 32, 48, 255)");
    check(!(clash & 1), 15, "no left-half pixel equals the clear colour");

    paint(256, 0, 0xEE);
    check(otest_compare(g_img, 256, &c) == OTEST_CMP_DONE && c.differ == 0, 15, "perfect image passes");
    paint(512, 0, 0xEE);
    check(otest_compare(g_img, 512, &c) == OTEST_CMP_DONE && c.differ == 0, 15,
          "row padding is ignored (pitch 512)");

    /* a clear-only image (the draw never landed) */
    for (uint32_t y = 0; y < OTEST_DIM; y++)
        for (uint32_t x = 0; x < OTEST_DIM; x++) {
            uint8_t *p = g_img + y * 256u + x * 4u;
            p[0] = OTEST_CLEAR_R; p[1] = OTEST_CLEAR_G; p[2] = OTEST_CLEAR_B; p[3] = 255;
        }
    check(otest_compare(g_img, 256, &c) == OTEST_CMP_DONE && c.differ == 2048 && c.x == 0 && c.y == 0,
          15, "clear-only: 2048 differ, first at (0,0)");
    check(c.got[0] == 16 && c.got[1] == 32 && c.got[2] == 48 && c.got[3] == 255 && c.want[0] == 0 &&
              c.want[1] == 0 && c.want[2] == 64 && c.want[3] == 255, 15, "clear-only: values at (0,0)");

    /* the draw covered the whole target */
    paint(256, 1, 0);
    check(otest_compare(g_img, 256, &c) == OTEST_CMP_DONE && c.differ == 2048 && c.x == 32 && c.y == 0,
          15, "whole-target draw: 2048 differ, first at (32,0)");

    /* one wrong pixel in the right half, one wrong alpha in the left */
    paint(256, 0, 0);
    g_img[63u * 256u + 63u * 4u + 1u] = 33;
    check(otest_compare(g_img, 256, &c) == OTEST_CMP_DONE && c.differ == 1 && c.x == 63 && c.y == 63 &&
              c.got[1] == 33 && c.want[1] == 32, 15, "one wrong pixel at (63,63)");
    g_img[40u * 256u + 17u * 4u + 3u] = 254;
    check(otest_compare(g_img, 256, &c) == OTEST_CMP_DONE && c.differ == 2 && c.x == 17 && c.y == 40 &&
              c.got[3] == 254 && c.want[3] == 255, 15, "wrong alpha found, first in row-major order");
    paint(256, 0, 0);
    g_img[5u * 256u + 60u * 4u] = 0;
    g_img[6u * 256u + 1u * 4u] = 0;
    check(otest_compare(g_img, 256, &c) == OTEST_CMP_DONE && c.differ == 2 && c.x == 60 && c.y == 5, 15,
          "row-major: (60,5) before (1,6)");

    /* row 16: mappings that cannot hold the image */
    check(otest_compare(NULL, 256, &c) == OTEST_CMP_NO_DATA, 16, "pData NULL");
    check(otest_compare(g_img, 255, &c) == OTEST_CMP_BAD_PITCH, 16, "pitch 255");
    check(otest_compare(g_img, 0, &c) == OTEST_CMP_BAD_PITCH, 16, "pitch 0");
    check(otest_compare(g_img, OTEST_PITCH_MAX + 1u, &c) == OTEST_CMP_BAD_PITCH, 16, "pitch over 65536");
    check(otest_compare(g_img, 0xFFFFFFFFu, &c) == OTEST_CMP_BAD_PITCH, 16, "pitch 2^32-1");
}

/* ------------------------------------------------------------ rows 7, 8, 9 */
static void
rows7_9_completion(void)
{
    const uint32_t S_OK_ = OTEST_HR_S_OK, STILL = OTEST_HR_WAS_STILL_DRAWING;
    const uint32_t REMOVED = OTEST_HR_DEVICE_REMOVED, HUNG = OTEST_HR_DEVICE_HUNG;
    const uint32_t RESET = OTEST_HR_DEVICE_RESET, DIE = OTEST_HR_DRIVER_INTERNAL_ERROR;
    const uint32_t E_FAIL_ = 0x80004005u, E_INVALIDARG_ = 0x80070057u, E_OUTOFMEMORY_ = 0x8007000Eu;
    const uint64_t dl = otest_wait_deadline_ms(60000u);

    /* row 7: removed beats a successful Map */
    check(otest_classify_poll(S_OK_, S_OK_, 10, dl) == OTEST_POLL_DONE, 7, "Map S_OK, alive: done");
    check(otest_classify_poll(S_OK_, HUNG, 10, dl) == OTEST_POLL_LOST, 7, "Map S_OK, hung: lost");
    check(otest_classify_poll(S_OK_, REMOVED, 10, dl) == OTEST_POLL_LOST, 7, "Map S_OK, removed: lost");
    check(otest_classify_poll(S_OK_, E_FAIL_, 10, dl) == OTEST_POLL_LOST, 7,
          "Map S_OK, any failed removed reason: lost");
    check(otest_classify_poll(0x00000001u, S_OK_, 10, dl) == OTEST_POLL_MAP_ERROR, 7,
          "Map S_FALSE is not done");

    /* row 8: the polled wait */
    check(dl < 60000u, 8, "wait ends before the limit");
    check(otest_classify_poll(STILL, S_OK_, 0, dl) == OTEST_POLL_AGAIN, 8, "still drawing at 0: again");
    check(otest_classify_poll(STILL, S_OK_, dl - 1, dl) == OTEST_POLL_AGAIN, 8,
          "still drawing just inside: again");
    check(otest_classify_poll(STILL, S_OK_, dl, dl) == OTEST_POLL_NO_COMPLETION, 8,
          "still drawing at the deadline: no completion");
    check(otest_classify_poll(STILL, S_OK_, dl + 100000u, dl) == OTEST_POLL_NO_COMPLETION, 8,
          "still drawing after: no completion");
    check(otest_classify_poll(STILL, RESET, 0, dl) == OTEST_POLL_LOST, 8,
          "still drawing on a reset device: lost, at once");
    check(otest_wait_deadline_ms(1000u) == 750u, 8, "1000 ms: margin 250");
    check(otest_wait_deadline_ms(2500u) == 2250u, 8, "2500 ms: margin 250 (floor)");
    check(otest_wait_deadline_ms(10000u) == 9000u, 8, "10000 ms: margin 1000");
    check(otest_wait_deadline_ms(60000u) == 55000u, 8, "60000 ms: margin 5000");
    check(otest_wait_deadline_ms(600000u) == 595000u, 8, "600000 ms: margin 5000 (cap)");
    {
        int ok = 1;
        for (uint32_t t = OTEST_TIMEOUT_MIN_MS; t <= OTEST_TIMEOUT_MAX_MS; t += 7u) {
            uint64_t d = otest_wait_deadline_ms(t);
            if (d + OTEST_MARGIN_MIN_MS > t || d + OTEST_MARGIN_MAX_MS < t || d == 0)
                ok = 0;
        }
        check(ok, 8, "every limit in range: 250 <= limit - deadline <= 5000");
    }

    /* row 9: failures at other calls */
    check(otest_classify_poll(REMOVED, S_OK_, 10, dl) == OTEST_POLL_LOST, 9, "Map DEVICE_REMOVED: lost");
    check(otest_classify_poll(HUNG, S_OK_, 10, dl) == OTEST_POLL_LOST, 9, "Map DEVICE_HUNG: lost");
    check(otest_classify_poll(DIE, S_OK_, 10, dl) == OTEST_POLL_LOST, 9, "Map DRIVER_INTERNAL_ERROR: lost");
    check(otest_classify_poll(E_INVALIDARG_, S_OK_, 10, dl) == OTEST_POLL_MAP_ERROR, 9,
          "Map E_INVALIDARG, alive: map error");
    check(otest_classify_poll(E_OUTOFMEMORY_, S_OK_, dl + 1, dl) == OTEST_POLL_MAP_ERROR, 9,
          "Map E_OUTOFMEMORY after the deadline: map error, not no completion");
    check(otest_hr_lost(REMOVED) && otest_hr_lost(HUNG) && otest_hr_lost(RESET) && otest_hr_lost(DIE), 9,
          "the four lost HRESULTs");
    check(!otest_hr_lost(S_OK_) && !otest_hr_lost(STILL) && !otest_hr_lost(E_FAIL_), 9, "others are not lost");
    const uint32_t INVALID_CALL_ = 0x887A0001u;
    for (int f = 0; f <= 1; f++) {
        check(otest_classify_failure(E_INVALIDARG_, S_OK_, f) == OTEST_SETUP_ERROR, 9, "alive device: setup-error");
        check(otest_classify_failure(E_OUTOFMEMORY_, S_OK_, f) == OTEST_SETUP_ERROR, 9, "alive, OOM: setup-error");
        check(otest_classify_failure(S_OK_, S_OK_, f) == OTEST_SETUP_ERROR, 9, "nothing lost: setup-error");
    }
    check(otest_classify_failure(E_INVALIDARG_, HUNG, 0) == OTEST_DEVICE_LOST_BEFORE_SUBMIT, 9,
          "not flushed, removed reason hung: 22");
    check(otest_classify_failure(REMOVED, S_OK_, 0) == OTEST_DEVICE_LOST_BEFORE_SUBMIT, 9,
          "not flushed, call says removed: 22");
    check(otest_classify_failure(S_OK_, E_FAIL_, 0) == OTEST_DEVICE_LOST_BEFORE_SUBMIT, 9,
          "not flushed, unlisted reason: 22");
    check(otest_classify_failure(E_INVALIDARG_, HUNG, 1) == OTEST_SUBMIT_REFUSED, 9, "flushed, hung: 20");
    check(otest_classify_failure(REMOVED, S_OK_, 1) == OTEST_SUBMIT_REFUSED, 9, "flushed, call removed: 20");
    check(otest_classify_failure(S_OK_, RESET, 1) == OTEST_SUBMIT_REFUSED, 9, "after Flush, reset: 20");
    check(otest_classify_failure(S_OK_, DIE, 1) == OTEST_SUBMIT_REFUSED, 9, "after Flush, DIE: 20");
    check(otest_classify_failure(S_OK_, E_FAIL_, 1) == OTEST_DEVICE_LOST_OTHER, 9, "flushed, E_FAIL reason: 24");
    check(otest_classify_failure(HUNG, INVALID_CALL_, 1) == OTEST_DEVICE_LOST_OTHER, 9,
          "flushed, INVALID_CALL reason (the removed reason first): 24");
    check(otest_lost_listed(S_OK_, REMOVED) && otest_lost_listed(S_OK_, HUNG) && otest_lost_listed(S_OK_, RESET) &&
              otest_lost_listed(S_OK_, DIE) && otest_lost_listed(HUNG, S_OK_), 9, "the four reasons are listed");
    check(!otest_lost_listed(S_OK_, E_FAIL_) && !otest_lost_listed(S_OK_, INVALID_CALL_) &&
              !otest_lost_listed(E_INVALIDARG_, S_OK_) && !otest_lost_listed(S_OK_, S_OK_), 9,
          "nothing else is listed");

    /* wait outcomes (the wait is always after the flush) */
    check(otest_wait_outcome(OTEST_POLL_LOST, S_OK_, HUNG) == OTEST_SUBMIT_REFUSED, 9, "wait, lost hung: 20");
    check(otest_wait_outcome(OTEST_POLL_LOST, REMOVED, S_OK_) == OTEST_SUBMIT_REFUSED, 9, "wait, Map removed: 20");
    check(otest_wait_outcome(OTEST_POLL_LOST, S_OK_, E_FAIL_) == OTEST_DEVICE_LOST_OTHER, 9, "wait, E_FAIL: 24");
    check(otest_wait_outcome(OTEST_POLL_NO_COMPLETION, STILL, S_OK_) == OTEST_NO_COMPLETION, 8, "no completion: 23");
    check(otest_wait_outcome(OTEST_POLL_MAP_ERROR, E_INVALIDARG_, S_OK_) == OTEST_MAP_ERROR, 9, "map error: 21");
    check(otest_wait_outcome(OTEST_POLL_MAP_ERROR, 0x00000001u, S_OK_) == OTEST_MAP_ERROR, 9, "Map S_FALSE: 21");
    check(otest_wait_outcome(OTEST_POLL_DONE, S_OK_, S_OK_) == OTEST_PASS &&
              otest_wait_outcome(OTEST_POLL_AGAIN, STILL, S_OK_) == OTEST_PASS, 9, "done and again: not an end");

    /* 20 is one exact thing: over every pair of HRESULTs, flushed or not, at
     * and before the wait deadline, 20 comes only from a flush and a listed
     * reason, and every other end has its own code. */
    {
        static const uint32_t hrs[] = {0x00000000u, 0x00000001u, 0x887A000Au, 0x887A0005u, 0x887A0006u,
                                       0x887A0007u, 0x887A0020u, 0x887A0001u, 0x80004005u, 0x80070057u,
                                       0x8007000Eu};
        const size_t n = sizeof hrs / sizeof hrs[0];
        int ok = 1;
        for (size_t i = 0; i < n; i++)
            for (size_t j = 0; j < n; j++) {
                uint32_t c = hrs[i], rm = hrs[j];
                int lost = otest_hr_lost(c) || (rm & 0x80000000u) != 0;
                int listed = lost && otest_lost_listed(c, rm);
                for (int f = 0; f <= 1; f++) {
                    enum otest_outcome o = otest_classify_failure(c, rm, f);
                    enum otest_outcome want = !lost ? OTEST_SETUP_ERROR
                                              : !f ? OTEST_DEVICE_LOST_BEFORE_SUBMIT
                                              : listed ? OTEST_SUBMIT_REFUSED : OTEST_DEVICE_LOST_OTHER;
                    if (o != want)
                        ok = 0;
                }
                for (int late = 0; late <= 1; late++) {
                    enum otest_poll p = otest_classify_poll(c, rm, late ? dl : 0, dl);
                    enum otest_outcome o = otest_wait_outcome(p, c, rm);
                    enum otest_outcome want = lost ? (listed ? OTEST_SUBMIT_REFUSED : OTEST_DEVICE_LOST_OTHER)
                                              : c == S_OK_ ? OTEST_PASS
                                              : c == STILL ? (late ? OTEST_NO_COMPLETION : OTEST_PASS)
                                              : OTEST_MAP_ERROR;
                    if (o != want)
                        ok = 0;
                }
            }
        check(ok, 9, "every HRESULT pair: 20 only after the flush with one of the four reasons");
    }
    check(streq(otest_lost_cause(S_OK_, REMOVED), "device-removed"), 9, "cause device-removed");
    check(streq(otest_lost_cause(S_OK_, HUNG), "device-hung"), 9, "cause device-hung");
    check(streq(otest_lost_cause(S_OK_, RESET), "device-reset"), 9, "cause device-reset");
    check(streq(otest_lost_cause(S_OK_, DIE), "driver-internal-error"), 9, "cause driver-internal-error");
    check(streq(otest_lost_cause(S_OK_, E_FAIL_), "device-lost"), 9, "cause for another failed reason");
    check(streq(otest_lost_cause(HUNG, REMOVED), "device-removed"), 9, "removed reason first");
    check(streq(otest_lost_cause(HUNG, S_OK_), "device-hung"), 9, "then the call's HRESULT");
    check(otest_lost_cause(E_INVALIDARG_, S_OK_) == NULL, 9, "not lost: no cause");
}

/* ------------------------------------------------------------ rows 3, 4, 1 */
static struct otest_claim g_race;
static atomic_int g_go;
static int g_wins[3];

static void *
racer(void *arg)
{
    int who = (int)(intptr_t)arg;

    while (!atomic_load(&g_go))
        ;
    g_wins[who - 1] = otest_claim_take(&g_race, who);
    return NULL;
}

static void
rows3_4_claim(void)
{
    struct otest_claim c;

    otest_claim_init(&c);
    check(otest_claim_owner(&c) == OTEST_OWNER_NONE && !otest_claim_is_written(&c), 3, "starts free");
    check(otest_claim_take(&c, OTEST_OWNER_MAIN) == 1, 3, "first claim wins");
    check(otest_claim_take(&c, OTEST_OWNER_WATCHDOG) == 0, 3, "watchdog loses after main");
    check(otest_claim_take(&c, OTEST_OWNER_CRASH) == 0, 3, "crash loses after main");
    check(otest_claim_take(&c, OTEST_OWNER_MAIN) == 0, 3, "main cannot claim twice");
    check(otest_claim_owner(&c) == OTEST_OWNER_MAIN, 3, "owner is main");
    otest_claim_written(&c, 20);
    check(otest_claim_is_written(&c) && otest_claim_code(&c) == 20, 3, "written with its code");
    otest_claim_init(&c);
    check(otest_claim_take(&c, OTEST_OWNER_NONE) == 0 && otest_claim_take(&c, 7) == 0 &&
              otest_claim_owner(&c) == OTEST_OWNER_NONE, 3, "no claim by a non-owner");
    check(streq(otest_owner_name(OTEST_OWNER_MAIN), "main") &&
              streq(otest_owner_name(OTEST_OWNER_WATCHDOG), "watchdog") &&
              streq(otest_owner_name(OTEST_OWNER_CRASH), "crash") && streq(otest_owner_name(9), "none"),
          4, "owner names");

    /* Many rounds of three threads racing: exactly one wins each round. */
    int ok = 1;
    for (int round = 0; round < 300; round++) {
        pthread_t t[3];
        otest_claim_init(&g_race);
        atomic_store(&g_go, 0);
        for (int i = 0; i < 3; i++)
            if (pthread_create(&t[i], NULL, racer, (void *)(intptr_t)(i + 1)) != 0)
                ok = 0;
        atomic_store(&g_go, 1);
        for (int i = 0; i < 3; i++)
            pthread_join(t[i], NULL);
        int n = g_wins[0] + g_wins[1] + g_wins[2];
        int owner = otest_claim_owner(&g_race);
        if (n != 1 || owner < 1 || owner > 3 || g_wins[owner - 1] != 1)
            ok = 0;
    }
    check(ok, 3, "300 three-thread races: exactly one writer each, and it is the owner");

    /* row 4 (and row 1): the watchdog's decision */
    check(otest_watchdog_step(1, 0, 0) == OTEST_WD_WRITE_TIMEOUT, 1, "won: write timeout");
    check(otest_watchdog_step(1, 1, 99999) == OTEST_WD_WRITE_TIMEOUT, 1, "won: write timeout, always");
    check(otest_watchdog_step(0, 1, 0) == OTEST_WD_EXIT_OWNER_CODE, 4, "lost, written: owner's code");
    check(otest_watchdog_step(0, 1, 99999) == OTEST_WD_EXIT_OWNER_CODE, 4, "lost, written late: owner's code");
    check(otest_watchdog_step(0, 0, 0) == OTEST_WD_WAIT, 4, "lost, not written: wait");
    check(otest_watchdog_step(0, 0, OTEST_WRITE_GRACE_MS - 1) == OTEST_WD_WAIT, 4, "inside the grace: wait");
    check(otest_watchdog_step(0, 0, OTEST_WRITE_GRACE_MS) == OTEST_WD_OVERRIDE, 4, "at the grace: override");
    check(otest_watchdog_step(0, 0, 1000000) == OTEST_WD_OVERRIDE, 4, "long past: override");
    check(OTEST_WRITE_GRACE_MS == 3000u, 4, "grace is 3000 ms");
}

/* ------------------------------------------------------------ rows 1, 6, 17 */
static void
rows1_6_17_text(void)
{
    char buf[OTEST_RESULT_MAX], l[2048];
    struct otest_result r;
    size_t n;

    /* row 1: the watchdog's timeout text */
    otest_result_init(&r, OTEST_TIMEOUT, OTEST_PHASE_FLUSH);
    r.timeout_ms = 60000u;
    r.elapsed_ms = 60001u;
    r.marker = "AGXW-PACKAGE-VERSION 0.21.0.0 J813 one tree";
    n = fmt(&r, buf, sizeof buf);
    check(n > 0 && n == strlen(buf), 1, "timeout formats");
    check(line(buf, 0, l, sizeof l) && streq(l, "timeout code=40 phase=flush"), 1, "timeout first line");
    check(find_line(buf, "timeout-ms=", l, sizeof l) && streq(l, "timeout-ms=60000 elapsed-ms=60001"), 1,
          "timeout and elapsed line");
    check(find_line(buf, "marker=", l, sizeof l) && streq(l, "marker=AGXW-PACKAGE-VERSION 0.21.0.0 J813 one tree"),
          22, "marker line");
    check(buf[n - 1] == '\n' && strchr(buf, '\r') == NULL, 17, "LF line ends only, last line ends");

    /* row 6: the crash text */
    otest_result_init(&r, OTEST_CRASH, OTEST_PHASE_WAIT);
    r.have_exception = 1;
    r.exception_code = 0xC0000005u;
    r.exception_address = 0x00007FFB12345678ull;
    n = fmt(&r, buf, sizeof buf);
    check(n > 0 && line(buf, 0, l, sizeof l) && streq(l, "crash code=60 phase=wait"), 6, "crash first line");
    check(find_line(buf, "exception=", l, sizeof l) &&
              streq(l, "exception=0xc0000005 address=0x00007ffb12345678"), 6, "exception line");

    /* the full detail order of a submit-refused result */
    otest_result_init(&r, OTEST_SUBMIT_REFUSED, OTEST_PHASE_WAIT);
    r.cause = "device-hung";
    r.call = "Map";
    r.have_hr = 1;
    r.hr = OTEST_HR_WAS_STILL_DRAWING;
    r.have_removed = 1;
    r.removed = OTEST_HR_DEVICE_HUNG;
    r.have_luid = 1;
    r.luid_high = 0;
    r.luid_low = 0x0001A2B3u;
    r.dll = "C:\\Windows\\System32\\DriverStore\\FileRepository\\x\\AuroraD3D11Triton.dll";
    r.have_wait = 1;
    r.wait_ms = 54990u;
    r.timeout_ms = 60000u;
    r.elapsed_ms = 55002u;
    r.marker = "M";
    r.message = "lost while drawing";
    n = fmt(&r, buf, sizeof buf);
    {
        static const char *const want =
            "submit-refused code=20 phase=wait\n"
            "cause=device-hung\n"
            "call=Map hr=0x887a000a\n"
            "removed=0x887a0006\n"
            "luid=00000000:0001a2b3\n"
            "dll=C:\\Windows\\System32\\DriverStore\\FileRepository\\x\\AuroraD3D11Triton.dll\n"
            "wait-ms=54990\n"
            "timeout-ms=60000 elapsed-ms=55002\n"
            "marker=M\n"
            "message=lost while drawing\n";
        check(n == strlen(want) && streq(buf, want), 18, "submit-refused text, fixed order");
    }
    otest_result_init(&r, OTEST_NO_COMPLETION, OTEST_PHASE_WAIT);
    n = fmt(&r, buf, sizeof buf);
    check(n > 0 && line(buf, 0, l, sizeof l) && streq(l, "no-completion code=23 phase=wait"), 8,
          "no-completion first line");
    otest_result_init(&r, OTEST_SETUP_ERROR, OTEST_PHASE_ENV);
    r.cause = "environment";
    r.env_names = "VK_ICD_FILENAMES DXVK_HUD";
    r.env_count = 2;
    r.timeout_ms = 60000u;
    r.elapsed_ms = 3u;
    r.marker = "M";
    n = fmt(&r, buf, sizeof buf);
    {
        static const char *const want =
            "setup-error code=50 phase=environment\n"
            "cause=environment\n"
            "refused-env-count=2\n"
            "refused-env=VK_ICD_FILENAMES DXVK_HUD\n"
            "timeout-ms=60000 elapsed-ms=3\n"
            "marker=M\n";
        check(n == strlen(want) && streq(buf, want), 13, "environment text: count and every name");
    }

    /* the compare lines */
    otest_result_init(&r, OTEST_READBACK_DIFFERS, OTEST_PHASE_COMPARE);
    r.have_cmp = 1;
    r.cmp.differ = 2048;
    r.cmp.x = 0; r.cmp.y = 0;
    r.cmp.got[0] = 16; r.cmp.got[1] = 32; r.cmp.got[2] = 48; r.cmp.got[3] = 255;
    r.cmp.want[0] = 0; r.cmp.want[1] = 0; r.cmp.want[2] = 64; r.cmp.want[3] = 255;
    n = fmt(&r, buf, sizeof buf);
    check(n > 0 && find_line(buf, "differ=", l, sizeof l) &&
              streq(l, "differ=2048 first=0,0 got=16,32,48,255 want=0,0,64,255"), 15, "differ line");
    otest_result_init(&r, OTEST_PASS, OTEST_PHASE_COMPARE);
    r.have_cmp = 1;
    n = fmt(&r, buf, sizeof buf);
    check(n > 0 && find_line(buf, "differ=", l, sizeof l) && streq(l, "differ=0 pixels=4096"), 15,
          "pass compare line");

    /* row 17: hostile values */
    otest_result_init(&r, OTEST_SETUP_ERROR, OTEST_PHASE_COMPILE);
    r.message = "line one\nfail code=0 phase=x\r\n\tend\x7f";
    r.dll = "C:\\a\nb";
    n = fmt(&r, buf, sizeof buf);
    check(n > 0 && find_line(buf, "message=", l, sizeof l) &&
              streq(l, "message=line one?fail code=0 phase=x???end?"), 17, "control characters become '?'");
    check(find_line(buf, "dll=", l, sizeof l) && streq(l, "dll=C:\\a?b"), 17, "in the path too");
    check(!find_line(buf, "fail ", l, sizeof l), 17, "a value cannot start a line");
    {
        char msg[1000];
        memset(msg, 'm', sizeof msg - 1);
        msg[sizeof msg - 1] = '\0';
        otest_result_init(&r, OTEST_SETUP_ERROR, OTEST_PHASE_COMPILE);
        r.message = msg;
        n = fmt(&r, buf, sizeof buf);
        check(n > 0 && find_line(buf, "message=", l, sizeof l) &&
                  strlen(l) == 8u + OTEST_MESSAGE_MAX + 3u && streq(l + 8u + OTEST_MESSAGE_MAX, "..."), 17,
              "message cut at 240 bytes, ends '...'");
        /* a cut never splits a UTF-8 sequence */
        memset(msg, 'm', sizeof msg - 1);
        msg[OTEST_MESSAGE_MAX - 1] = '\xc3';
        msg[OTEST_MESSAGE_MAX] = '\xa9';
        n = fmt(&r, buf, sizeof buf);
        check(n > 0 && find_line(buf, "message=", l, sizeof l) &&
                  strlen(l) == 8u + OTEST_MESSAGE_MAX - 1u + 3u, 17, "cut moves back to a character start");
        msg[OTEST_MESSAGE_MAX - 1] = 'm';
        msg[OTEST_MESSAGE_MAX] = 'm';
        msg[OTEST_MESSAGE_MAX] = '\0';
        n = fmt(&r, buf, sizeof buf);
        check(n > 0 && find_line(buf, "message=", l, sizeof l) && strlen(l) == 8u + OTEST_MESSAGE_MAX, 17,
              "exactly 240 bytes: not cut");
    }
    {
        char dll[1500];
        memset(dll, 'd', sizeof dll - 1);
        dll[sizeof dll - 1] = '\0';
        otest_result_init(&r, OTEST_NO_DEVICE, OTEST_PHASE_IDENTITY);
        r.dll = dll;
        r.message = "x";
        n = fmt(&r, buf, sizeof buf);
        check(n > 0 && find_line(buf, "dll=", l, sizeof l) && strlen(l) == 4u + OTEST_DLL_MAX + 3u, 17,
              "dll path cut at 1024 bytes");
    }
    /* the worst case fits the result buffer */
    {
        char msg[1000], dll[1500];
        memset(msg, 'm', sizeof msg - 1); msg[sizeof msg - 1] = '\0';
        memset(dll, 'd', sizeof dll - 1); dll[sizeof dll - 1] = '\0';
        otest_result_init(&r, OTEST_READBACK_DIFFERS, OTEST_PHASE_COMPARE);
        r.cause = "row-pitch"; r.call = "GetDeviceRemovedReason"; r.have_hr = 1; r.hr = 0xFFFFFFFFu;
        r.have_removed = 1; r.removed = 0xFFFFFFFFu; r.have_luid = 1; r.luid_high = 0xFFFFFFFFu;
        r.luid_low = 0xFFFFFFFFu; r.dll = dll; r.have_cmp = 1; r.cmp.differ = 4096; r.cmp.x = 63;
        r.cmp.y = 63; memset(r.cmp.got, 255, 4); memset(r.cmp.want, 255, 4); r.have_exception = 1;
        r.exception_code = 0xFFFFFFFFu; r.exception_address = UINT64_MAX; r.have_wait = 1;
        r.wait_ms = UINT64_MAX; r.timeout_ms = 600000u; r.elapsed_ms = UINT64_MAX;
        r.marker = "AGXW-PACKAGE-VERSION 0.21.0.0 J813 one tree"; r.message = msg;
        {
            static struct otest_namelist big;
            otest_namelist_init(&big);
            for (int i = 0; i < 100; i++) {
                char nm[64];
                snprintf(nm, sizeof nm, "VK_%03d_XXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXX", i);
                otest_namelist_add(&big, nm, strlen(nm));
            }
            r.env_names = big.text;
            r.env_count = big.count;
            n = fmt(&r, buf, sizeof buf);
        }
        check(n > 0 && n + 512u < OTEST_RESULT_MAX, 17, "every field at its largest fits, 512 bytes to spare");
        check(find_line(buf, "timeout-ms=", l, sizeof l) &&
                  streq(l, "timeout-ms=600000 elapsed-ms=18446744073709551615"), 17, "u64 decimal");
        /* overflow is reported, never cut silently, never written past cap */
        char small[64];
        memset(small, 'Z', sizeof small);
        check(fmt(&r, small, 40) == 0 && small[0] == '\0' && small[40] == 'Z', 17,
              "too small: 0, empty, nothing past cap");
        check(fmt(&r, small, 0) == 0 && small[0] == '\0', 17, "cap 0: nothing written");
        otest_result_init(&r, OTEST_PASS, OTEST_PHASE_RESULT);
        n = fmt(&r, buf, sizeof buf);
        char exact[256];
        memset(exact, 'Z', sizeof exact);
        check(n < sizeof exact && fmt(&r, exact, n + 1) == n && exact[n] == '\0', 17, "exactly enough room");
        check(fmt(&r, exact, n) == 0, 17, "one byte short: overflow");
    }
}

int
main(void)
{
    row18_outcomes();
    rows2_21_args();
    row13_environment();
    rows10_14_names();
    rows15_16_pattern();
    rows7_9_completion();
    rows3_4_claim();
    rows1_6_17_text();
    printf("otest core: %u checks, %u failed\n", g_checks, g_failed);
    return g_failed ? 1 : 0;
}
