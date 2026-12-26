/* SPDX-License-Identifier: MIT
 *
 * The CreateDevice gate's decision, as a pure function (no Win32 call), so
 * every row of FAILURE-MODES-test-admission.md is a host test
 * (umd/tests/tritonFdGateTests.c, run by umd/tests/run-fdgate-tests.sh).
 * tritonFirstDraw.c gathers the inputs (the two driver-key DWORDs and the
 * process image path), takes the dwm latch on ADMIT_DWM only, and runs the
 * shared tail below with its real environment callbacks.
 */
#include "tritonFdGate.h"

struct triton_fd_dword
tritonFdDwordRead(long status, uint32_t type, uint32_t size, uint32_t value)
{
    struct triton_fd_dword d = {0, 0u};

    if (status == 0 && type == TRITON_FD_REG_DWORD && size == 4u) {
        d.present = 1;
        d.value = value;
    }
    return d;
}

static uint16_t
fold(uint16_t c)
{
    return c >= 'A' && c <= 'Z' ? (uint16_t)(c + ('a' - 'A')) : c;
}

/* Nonzero when the base name of image[0..len) (after the last '\\' or '/')
 * equals the ASCII name, ASCII letters compared without case; any other
 * unit compares exactly, so no non-ASCII look-alike matches. */
int
tritonFdBaseNameIs(const uint16_t *image, size_t len, const char *name)
{
    size_t start = 0, i, n;

    if (image == NULL || name == NULL)
        return 0;
    for (i = 0; i < len; i++) {
        if (image[i] == 0)
            return 0; /* an embedded NUL is not a path */
        if (image[i] == '\\' || image[i] == '/')
            start = i + 1;
    }
    for (n = 0; name[n] != '\0'; n++)
        ;
    if (n == 0 || len - start != n)
        return 0;
    for (i = 0; i < n; i++)
        if (fold(image[start + i]) != fold((uint16_t)(unsigned char)name[i]))
            return 0;
    return 1;
}

static int
tritonFdHasValidBaseName(const uint16_t *image, size_t len)
{
    size_t start = 0, i;

    if (image == NULL || len == 0)
        return 0;
    for (i = 0; i < len; i++) {
        if (image[i] == 0)
            return 0; /* an embedded NUL is not a path */
        if (image[i] == '\\' || image[i] == '/')
            start = i + 1;
    }
    return len > start;
}

static int
tritonFdSwitchOn(struct triton_fd_dword d)
{
    return d.present && d.value == AGXW_AGREE_SWITCH_ON;
}

/* Nonzero when the base name of image[0..len) matches any trimmed pure-basename
 * entry in semicolon-separated UTF-16 list[0..list_len). */
int
tritonFdBaseNameInList(const uint16_t *image, size_t len,
                       const uint16_t *list, size_t list_len)
{
    size_t start = 0, base_len, i, seg_start;

    if (image == NULL || len == 0 || list == NULL || list_len == 0)
        return 0;
    for (i = 0; i < len; i++) {
        if (image[i] == 0)
            return 0;
        if (image[i] == '\\' || image[i] == '/')
            start = i + 1;
    }
    base_len = len - start;
    if (base_len == 0)
        return 0;
    for (i = 0; i < list_len; i++) {
        if (list[i] == 0)
            return 0;
    }
    seg_start = 0;
    while (seg_start <= list_len) {
        size_t seg_end = seg_start, a, b, bad = 0;
        while (seg_end < list_len && list[seg_end] != ';')
            seg_end++;
        a = seg_start;
        b = seg_end;
        while (a < b && (list[a] == ' ' || list[a] == '\t'))
            a++;
        while (b > a && (list[b - 1] == ' ' || list[b - 1] == '\t'))
            b--;
        if (b > a) {
            for (i = a; i < b; i++) {
                if (list[i] == '\\' || list[i] == '/') {
                    bad = 1;
                    break;
                }
            }
            if (!bad && (b - a) == base_len) {
                int eq = 1;
                for (i = 0; i < base_len; i++) {
                    if (fold(list[a + i]) != fold(image[start + i])) {
                        eq = 0;
                        break;
                    }
                }
                if (eq)
                    return 1;
            }
        }
        seg_start = seg_end + 1;
    }
    return 0;
}

enum triton_fd_verdict
tritonFdGateDecide(const struct triton_fd_gate_in *in)
{
    if (in == NULL || !in->key_open || in->image == NULL || in->image_len == 0)
        return TRITON_FD_REFUSE;
    /* The test programs (the off-screen test and the gears, row 17): their
     * own switch and their fixed names, no latch. Their
     * verdict is never ADMIT_DWM, so a test run never takes dwm's one device
     * of the boot. */
    if (tritonFdBaseNameIs(in->image, in->image_len, AGXW_AGREE_TEST_IMAGE) ||
        tritonFdBaseNameIs(in->image, in->image_len, AGXW_AGREE_GEARS_IMAGE)) {
        if (tritonFdSwitchOn(in->test))
            return TRITON_FD_ADMIT_TEST;
        if (tritonFdSwitchOn(in->all))
            return TRITON_FD_ADMIT_ALL;
        return tritonFdBaseNameInList(in->image, in->image_len,
                                      in->allow_list, in->allow_list_len)
                   ? TRITON_FD_ADMIT_ALLOWLIST
                   : TRITON_FD_REFUSE;
    }
    if (tritonFdBaseNameIs(in->image, in->image_len, "dwm.exe"))
        return tritonFdSwitchOn(in->umd) ? TRITON_FD_ADMIT_DWM
                                         : TRITON_FD_REFUSE;
    /* General desktop/application processes under AgxwFirstDrawAll or explicit
     * AgxwFirstDrawAllowList (no latch, never dwm.exe). Reject malformed or
     * empty-basename paths. */
    if (tritonFdHasValidBaseName(in->image, in->image_len)) {
        if (tritonFdSwitchOn(in->all))
            return TRITON_FD_ADMIT_ALL;
        if (tritonFdBaseNameInList(in->image, in->image_len,
                                   in->allow_list, in->allow_list_len))
            return TRITON_FD_ADMIT_ALLOWLIST;
    }
    /* Every other process, whatever its environment holds. */
    return TRITON_FD_REFUSE;
}

enum triton_fd_env
tritonFdEnvApply(const struct triton_fd_env_ops *ops, int set_before)
{
    if (ops == NULL || ops->reads_one == NULL || ops->set_one == NULL ||
        ops->clear == NULL)
        return TRITON_FD_ENV_FAILED;
    /* A later device of the same process: this DLL wrote it and both views
     * still read "1"; nothing to write. */
    if (set_before && ops->reads_one(ops->ctx))
        return TRITON_FD_ENV_KEPT;
    ops->set_one(ops->ctx);
    if (ops->reads_one(ops->ctx))
        return TRITON_FD_ENV_SET;
    /* Either view did not take it: leave neither (fail closed). */
    ops->clear(ops->ctx);
    return TRITON_FD_ENV_FAILED;
}
