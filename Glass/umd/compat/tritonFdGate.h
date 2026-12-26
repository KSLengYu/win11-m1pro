/* SPDX-License-Identifier: MIT
 *
 * The CreateDevice gate's decision (pure; see tritonFdGate.c). Inputs come
 * from the device's driver key and the process image path; the process
 * environment is NOT an input: no process admits itself.
 *
 *   AgxwFirstDrawUmd  = 'J13F'  admits dwm.exe; then the per-boot latch
 *                               (tritonFirstDraw.c) decides.
 *   AgxwFirstDrawTest = 'J13F'  admits the image AGXW_AGREE_TEST_IMAGE or AGXW_AGREE_GEARS_IMAGE; no
 *                               latch, never dwm's latch.
 *   AgxwFirstDrawAll  = 'J13F'  admits any non-dwm.exe process with a valid
 *                               image base name; no latch, never dwm's latch.
 *                               dwm.exe still requires AgxwFirstDrawUmd.
 *   AgxwFirstDrawAllowList      REG_SZ semicolon-separated ASCII image base
 *                               names (e.g. "WUDFHost.exe;obs64.exe"); no
 *                               latch, never dwm.exe.
 *
 * All admissions then run one shared tail, tritonFdEnvApply(): the process
 * gets HONEYKRISP_RT_DEVICE=1 in both environment views (Mesa reads it to
 * choose its bridge) before the backend loads.
 * Failure modes, one host check each: FAILURE-MODES-test-admission.md.
 * No Windows header here: umd/tests/tritonFdGateTests.c builds it natively.
 */
#ifndef TRITON_FD_GATE_H
#define TRITON_FD_GATE_H

#include <stddef.h>
#include <stdint.h>
#include "agxw_contract.h" /* agxw_agreement.h, section 5 */

#define TRITON_FD_REG_DWORD 4u /* winnt.h REG_DWORD */

/* One driver-key DWORD as read: present only when the read succeeded with
 * type REG_DWORD and four bytes. */
struct triton_fd_dword {
    int present;
    uint32_t value;
};

struct triton_fd_gate_in {
    int key_open;                 /* the device's driver key was opened */
    struct triton_fd_dword umd;   /* AgxwFirstDrawUmd */
    struct triton_fd_dword test;  /* AgxwFirstDrawTest */
    struct triton_fd_dword all;   /* AgxwFirstDrawAll */
    const uint16_t *allow_list;   /* AgxwFirstDrawAllowList (UTF-16, no NUL) */
    size_t allow_list_len;        /* in UTF-16 units */
    const uint16_t *image;        /* the process image path (UTF-16) */
    size_t image_len;             /* in UTF-16 units, no terminator */
};

enum triton_fd_verdict {
    TRITON_FD_REFUSE = 0,
    TRITON_FD_ADMIT_DWM = 1,       /* then the per-boot latch decides */
    TRITON_FD_ADMIT_TEST = 2,      /* the test program; no latch */
    TRITON_FD_ADMIT_ALL = 3,       /* any non-dwm process; no latch */
    TRITON_FD_ADMIT_ALLOWLIST = 4  /* named non-dwm process; no latch */
};

/* The input from one RegGetValueW(..., RRF_RT_REG_DWORD, &type, &value,
 * &size): status, the type and size it reported, the value it wrote. */
struct triton_fd_dword tritonFdDwordRead(long status, uint32_t type,
                                         uint32_t size, uint32_t value);
int tritonFdBaseNameIs(const uint16_t *image, size_t len, const char *name);
int tritonFdBaseNameInList(const uint16_t *image, size_t len,
                           const uint16_t *list, size_t list_len);
enum triton_fd_verdict tritonFdGateDecide(const struct triton_fd_gate_in *in);

/* The shared admit tail, over the process's two environment views (the
 * Win32 block and the UCRT table), by callbacks so the host test can fake
 * them. */
struct triton_fd_env_ops {
    void *ctx;
    int (*reads_one)(void *ctx); /* both views read exactly "1" */
    void (*set_one)(void *ctx);  /* write "1" into both views */
    void (*clear)(void *ctx);    /* remove it from both views */
};

enum triton_fd_env {
    TRITON_FD_ENV_FAILED = 0, /* did not read back; both views cleared */
    TRITON_FD_ENV_SET = 1,    /* written now and read back */
    TRITON_FD_ENV_KEPT = 2    /* this DLL wrote it before; still reads "1" */
};

/* set_before: this DLL's own earlier SET in this process (not whatever the
 * environment holds). Writes at most once per call. */
enum triton_fd_env tritonFdEnvApply(const struct triton_fd_env_ops *ops,
                                    int set_before);

#endif
