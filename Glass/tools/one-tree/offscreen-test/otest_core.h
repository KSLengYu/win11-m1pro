/* SPDX-License-Identifier: MIT
 *
 * otest_core.h -- the portable core of the off-screen test program
 * (aurora-offscreen-test.exe): everything that decides, with no Win32 call,
 * so every logic row of FAILURE-MODES.md is a host test (otest_core_tests.c,
 * run by run-host-tests.sh). main.c gathers the inputs on Windows and acts.
 *
 * Plain C11 (stdatomic for the claim flag). No heap, no printf family: the
 * crash handler formats its result with otest_format() too.
 */
#ifndef OTEST_CORE_H
#define OTEST_CORE_H

#include <stdatomic.h>
#include <stddef.h>
#include <stdint.h>

/* The image: 64x64 R8G8B8A8; the draw covers the left half. */
#define OTEST_DIM 64u
#define OTEST_HALF 32u
#define OTEST_PIXELS (OTEST_DIM * OTEST_DIM)
#define OTEST_ROW_BYTES (OTEST_DIM * 4u)
#define OTEST_PITCH_MAX 65536u

/* Time (ms). The polled GPU wait ends at limit - clamp(limit / 10, 250, 5000). */
#define OTEST_TIMEOUT_DEFAULT_MS 60000u
#define OTEST_TIMEOUT_MIN_MS 1000u
#define OTEST_TIMEOUT_MAX_MS 600000u
#define OTEST_MARGIN_MIN_MS 250u
#define OTEST_MARGIN_MAX_MS 5000u
#define OTEST_WRITE_GRACE_MS 3000u

/* Sizes (bytes). */
#define OTEST_ARGC_MAX 5
#define OTEST_OUT_MAX 1024u
#define OTEST_MESSAGE_MAX 240u
#define OTEST_DLL_MAX 1024u
#define OTEST_RESULT_MAX 4096u
#define OTEST_ENVLIST_MAX 1024u

/* HRESULT values (winerror.h); main.c asserts them against the SDK's. */
#define OTEST_HR_S_OK 0x00000000u
#define OTEST_HR_DEVICE_REMOVED 0x887A0005u
#define OTEST_HR_DEVICE_HUNG 0x887A0006u
#define OTEST_HR_DEVICE_RESET 0x887A0007u
#define OTEST_HR_WAS_STILL_DRAWING 0x887A000Au
#define OTEST_HR_DRIVER_INTERNAL_ERROR 0x887A0020u

/* ---- outcomes: one exit code and one first word each (rows 18, 1, 6) ---- */
enum otest_outcome {
    OTEST_PASS = 0,
    OTEST_NO_DEVICE = 10,
    OTEST_SUBMIT_REFUSED = 20,             /* flushed, then removed/hung/reset/driver-internal-error */
    OTEST_MAP_ERROR = 21,                  /* flushed, alive, Map failed otherwise */
    OTEST_DEVICE_LOST_BEFORE_SUBMIT = 22,  /* a loss before the program's flush */
    OTEST_NO_COMPLETION = 23,              /* flushed, alive, still drawing at the wait's end */
    OTEST_DEVICE_LOST_OTHER = 24,          /* flushed, then a loss for none of the four reasons */
    OTEST_READBACK_DIFFERS = 30,
    OTEST_TIMEOUT = 40,
    OTEST_SETUP_ERROR = 50,
    OTEST_CRASH = 60
};

/* The first word, or NULL for a value that is not an outcome. */
const char *otest_outcome_word(enum otest_outcome o);
/* The exit code; OTEST_CRASH's for a value that is not an outcome. */
int otest_outcome_code(enum otest_outcome o);

/* ---- phases (in run order) ---- */
enum otest_phase {
    OTEST_PHASE_ARGS,
    OTEST_PHASE_OUTPUT,
    OTEST_PHASE_IMAGE,
    OTEST_PHASE_ENV,
    OTEST_PHASE_LOAD,
    OTEST_PHASE_COMPILE,
    OTEST_PHASE_ADAPTER,
    OTEST_PHASE_DEVICE,
    OTEST_PHASE_IDENTITY,
    OTEST_PHASE_RESOURCES,
    OTEST_PHASE_DRAW,
    OTEST_PHASE_FLUSH,
    OTEST_PHASE_WAIT,
    OTEST_PHASE_COMPARE,
    OTEST_PHASE_RESULT,
    OTEST_PHASE_COUNT
};

/* The phase's name, "unknown" outside the list. */
const char *otest_phase_name(int phase);

/* ---- arguments (rows 2, 21) ---- */
struct otest_args {
    int out_index;       /* argv index of the --out value, 0 when none */
    const char *out;     /* argv[out_index] or NULL */
    uint32_t timeout_ms; /* OTEST_TIMEOUT_DEFAULT_MS unless given */
};

/* 0 when the arguments are good. Otherwise nonzero and *why is a constant
 * reason; a->out/out_index are still set when --out itself was good, so the
 * caller can write the setup-error result there. */
int otest_parse_args(int argc, char *const argv[], struct otest_args *a, const char **why);

/* ---- environment (row 13) ---- */
/* Refused: every name that begins with VK_, MESA_, AGX_, ASAHI_, DXVK_ or
 * HONEYKRISP_ (ASCII case-insensitive). otest_env_exact holds the seven
 * earlier exact names, for the caller's own Windows lookups. */
extern const char *const otest_env_exact[];
extern const size_t otest_env_exact_count;

/* Length of the name part of an environment entry "NAME=VALUE" (a leading
 * '=' belongs to the name, as in "=C:=C:\\x"); the whole length when there
 * is no '='. */
size_t otest_env_name_len(const char *entry);
/* Nonzero when name[0..len) begins with a refused prefix. */
int otest_env_name_refused(const char *name, size_t len);
/* Nonzero when the entry's name is refused. */
int otest_env_entry_refused(const char *entry);

/* ---- names and paths (rows 10, 11, 12, 14) ---- */
/* The gate's rule: the base name after the last '\\' or '/' equals name,
 * ASCII letters without case, any other byte exactly. */
int otest_base_name_is(const char *path, const char *name);
/* Whole-path equality, ASCII letters without case, any other byte exactly. */
int otest_path_equal(const char *a, const char *b);
/* Nonzero when path is exactly
 * <system_dir>\DriverStore\FileRepository\<one folder>\AuroraD3D11Triton.dll. */
int otest_umd_path_ours(const char *path, const char *system_dir);
/* NULL when exactly one adapter is ours; else "no-adapter" or "ambiguous". */
const char *otest_adapter_verdict(unsigned ours);

/* ---- the pattern and the compare (rows 15, 16) ---- */
#define OTEST_CLEAR_R 16u
#define OTEST_CLEAR_G 32u
#define OTEST_CLEAR_B 48u

void otest_expected(uint32_t x, uint32_t y, uint8_t px[4]);

struct otest_cmp {
    uint32_t differ; /* pixels that differ */
    uint32_t x, y;   /* the first (row-major) when differ > 0 */
    uint8_t got[4], want[4];
};

enum otest_cmp_status {
    OTEST_CMP_DONE = 0,  /* compared; c->differ holds the count */
    OTEST_CMP_NO_DATA,   /* data is NULL */
    OTEST_CMP_BAD_PITCH  /* row_pitch < 256 or > OTEST_PITCH_MAX */
};

enum otest_cmp_status otest_compare(const uint8_t *data, uint32_t row_pitch, struct otest_cmp *c);

/* ---- completion (rows 7, 8, 9) ---- */
enum otest_poll {
    OTEST_POLL_DONE,          /* Map S_OK on a live device: compare */
    OTEST_POLL_AGAIN,         /* still drawing, inside the wait */
    OTEST_POLL_LOST,          /* removed, hung, reset, ...: 20 or 24 */
    OTEST_POLL_NO_COMPLETION, /* still drawing at the wait's end: 23 */
    OTEST_POLL_MAP_ERROR      /* another Map result: 21 */
};

/* map_hr: the Map call's HRESULT; removed_hr: GetDeviceRemovedReason after
 * it; elapsed_ms since the program's start; wait_deadline_ms from
 * otest_wait_deadline_ms(). */
enum otest_poll otest_classify_poll(uint32_t map_hr, uint32_t removed_hr, uint64_t elapsed_ms,
                                    uint64_t wait_deadline_ms);
/* Nonzero for DEVICE_REMOVED, HUNG, RESET, DRIVER_INTERNAL_ERROR. */
int otest_hr_lost(uint32_t hr);
/* The cause line for a lost device ("device-removed", "device-hung",
 * "device-reset", "driver-internal-error", "device-lost"), from the removed
 * reason first, then the call's HRESULT; NULL when neither says lost. */
const char *otest_lost_cause(uint32_t call_hr, uint32_t removed_hr);
/* Nonzero when the loss's reason (otest_lost_cause) is one of the four of
 * code 20: removed, hung, reset, driver-internal error. */
int otest_lost_listed(uint32_t call_hr, uint32_t removed_hr);
/* A device call that failed (or a removed reason that failed) after the
 * device exists; flushed: the program has issued its flush. Lost and not
 * flushed: 22; lost and flushed: 20 for a listed reason, else 24; alive: 50. */
enum otest_outcome otest_classify_failure(uint32_t call_hr, uint32_t removed_hr, int flushed);
/* The outcome of the polled wait (always after the flush): LOST 20 or 24,
 * NO_COMPLETION 23, MAP_ERROR 21; DONE and AGAIN are not an end yet and
 * return OTEST_PASS (the compare decides). */
enum otest_outcome otest_wait_outcome(enum otest_poll p, uint32_t map_hr, uint32_t removed_hr);
/* The end of the polled wait, in ms since the start. */
uint64_t otest_wait_deadline_ms(uint32_t timeout_ms);

/* ---- the one writer (rows 3, 4) ---- */
enum otest_owner {
    OTEST_OWNER_NONE = 0,
    OTEST_OWNER_MAIN = 1,
    OTEST_OWNER_WATCHDOG = 2,
    OTEST_OWNER_CRASH = 3
};

struct otest_claim {
    atomic_int owner;   /* enum otest_owner */
    atomic_int written; /* 1 once the owner's file is in place */
    atomic_int code;    /* the owner's exit code, set before written */
};

void otest_claim_init(struct otest_claim *c);
/* 1 when who (MAIN, WATCHDOG or CRASH) is now the one writer; 0 otherwise. */
int otest_claim_take(struct otest_claim *c, int who);
int otest_claim_owner(struct otest_claim *c);
/* The owner's file is in place and the process ends with code. */
void otest_claim_written(struct otest_claim *c, int code);
int otest_claim_is_written(struct otest_claim *c);
int otest_claim_code(struct otest_claim *c);
const char *otest_owner_name(int who);

enum otest_wd_action {
    OTEST_WD_WRITE_TIMEOUT,   /* the watchdog won: write timeout, end with 40 */
    OTEST_WD_WAIT,            /* another owner is writing: look again */
    OTEST_WD_EXIT_OWNER_CODE, /* the owner's file is in place: end with its code */
    OTEST_WD_OVERRIDE         /* the owner is stuck past the grace: write timeout via .wd.tmp, end with 40 */
};

enum otest_wd_action otest_watchdog_step(int won, int owner_written, uint64_t ms_past_deadline);

/* ---- the refused names, all of them (row 13) ---- */
struct otest_namelist {
    char text[OTEST_ENVLIST_MAX + 5]; /* names separated by one space, " ..." when cut, NUL */
    size_t len;
    unsigned count; /* every distinct name added, listed or cut */
    int cut;
};

void otest_namelist_init(struct otest_namelist *l);
/* Nonzero when name[0..len) is already in the list (ASCII case-insensitive). */
int otest_namelist_has(const struct otest_namelist *l, const char *name, size_t len);
/* Adds name[0..len) unless already there; a space inside it becomes '?'. */
void otest_namelist_add(struct otest_namelist *l, const char *name, size_t len);

/* ---- the result text (rows 17, 18) ---- */
struct otest_result {
    enum otest_outcome outcome;
    int phase;
    const char *cause;   /* NULL: no line */
    const char *call;    /* the failing call, NULL: none */
    int have_hr;
    uint32_t hr;
    int have_removed;
    uint32_t removed;
    int have_luid;
    uint32_t luid_high, luid_low;
    const char *dll;     /* NULL: no line; cut at OTEST_DLL_MAX */
    int have_cmp;
    struct otest_cmp cmp;
    int have_exception;
    uint32_t exception_code;
    uint64_t exception_address;
    int have_wait;
    uint64_t wait_ms;
    uint32_t timeout_ms;
    uint64_t elapsed_ms;
    const char *marker;  /* NULL: no line */
    const char *env_names; /* refused environment names, NULL: no lines */
    unsigned env_count;
    const char *message; /* NULL: no line; cut at OTEST_MESSAGE_MAX */
};

void otest_result_init(struct otest_result *r, enum otest_outcome o, int phase);
/* Writes the text and a NUL into buf; returns its length without the NUL,
 * or 0 (and an empty buf) when it does not fit or r->outcome is not an
 * outcome. Control characters in values become '?'; a cut value ends "...". */
size_t otest_format(const struct otest_result *r, char *buf, size_t cap);

#endif /* OTEST_CORE_H */
