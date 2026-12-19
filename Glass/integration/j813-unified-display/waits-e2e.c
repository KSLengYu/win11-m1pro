/* SPDX-License-Identifier: MIT */
/* Stage B, waits design group 3: the KMD's stop and teardown drains measured
 * in time. The actual bodies are extracted by waits-run.py into waits-kmd.inc:
 * the wait wrappers (AppleAgxWddm.h), AgxwCloseAndDrainSubmissions (3b),
 * AgxwG17SessionPrewarmQuiesce (3c), AgxwCompletionWaitHardwarePollWorker and
 * AgxwCompletionWaitSchedulerDpc (3d), AgxwDisplayDrainZero (3e, used by the
 * five flip drains). The interrupt clock, the sleep and the adapter are
 * modeled. 3a is covered by transaction-e2e; 3f's call site by a source check
 * in waits-run.py.
 *
 * Per wait: (E) the condition clears after three steps: success, measured
 * three steps, no expiry; (F) it never clears at the nominal step: the old
 * failure result at the deadline; (T) steps at a fiftieth and three times
 * their length: still the deadline, and at a fiftieth more steps than the
 * old count; frozen clock: only the backstop (100 x the deadline's steps)
 * ends it. Output: one JSON line per case into the directory given. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "agxw_kmd_wait.h"

typedef int32_t NTSTATUS;
typedef int32_t LONG;
typedef int64_t LONGLONG;
typedef uint32_t ULONG;
typedef uint64_t ULONGLONG;
typedef unsigned char BOOLEAN;
typedef void VOID;
typedef struct { LONGLONG QuadPart; } LARGE_INTEGER;
#define TRUE 1
#define FALSE 0
#define FORCEINLINE static inline
#define KernelMode 0
#define PASSIVE_LEVEL 0
#define STATUS_SUCCESS 0
#define STATUS_DEVICE_BUSY ((NTSTATUS)0x80000011)
#define STATUS_INVALID_PARAMETER ((NTSTATUS)0xC000000D)
#define STATUS_INVALID_DEVICE_STATE ((NTSTATUS)0xC0000184)
#define NT_SUCCESS(s) ((s) >= 0)
#define AGXW_LIFECYCLE_STOP_FAILED_CLOSED 7u

static LONG InterlockedExchange(volatile LONG *p, LONG v) { LONG o = *p; *p = v; return o; }
static LONG InterlockedCompareExchange(volatile LONG *p, LONG v, LONG c)
{
    LONG o = *p;
    if (o == c)
        *p = v;
    return o;
}
#define KeMemoryBarrier() ((void)0)
#define KeEnterCriticalRegion() ((void)0)
#define KeLeaveCriticalRegion() ((void)0)
#define ExAcquirePushLockShared(p) ((void)(p))
#define ExReleasePushLockShared(p) ((void)(p))
static int irql;
#define KeGetCurrentIrql() irql

/* ---- Model clock --------------------------------------------------------------------------- */
static uint64_t clock100, num = 1, den = 1, sleeps, release_after;
static int frozen;
static void (*release)(void);
static ULONGLONG KeQueryInterruptTime(void) { return frozen ? UINT64_C(777) : clock100; }
static NTSTATUS KeDelayExecutionThread(int mode, BOOLEAN alert, LARGE_INTEGER *d)
{
    (void)mode, (void)alert;
    sleeps++;
    clock100 += (uint64_t)(-d->QuadPart) * num / den;
    if (release_after != 0 && sleeps == release_after && release != NULL)
        release();
    return STATUS_SUCCESS;
}

/* ---- Modeled adapter (only what the extracted bodies read) -------------------------------- */
struct agxw_g17_prewarm { LONG stop, busy; };
struct agxw_g17_platform { struct agxw_g17_prewarm prewarm; };
typedef struct adapter {
    struct { ULONG phase; } Lifecycle;
    int DeviceLock;
    LONG SubmitStopping, SubmitInFlight, SubmitDrainRemaining;
    LONG HardwareCompletionPollWorkQueued, HardwareCompletionPollWorkActive,
        HardwareCompletionPollWorkFollowup;
    LONG SchedulerDpcActive, SchedulerDpcRequestGeneration, SchedulerDpcAckGeneration;
    LONG DisplayFlipPublicationGate;
    struct agxw_kmd_wait_record KmdWaits;
    struct agxw_g17_platform platform;
} AGXW_ADAPTER, *PAGXW_ADAPTER;
static AGXW_ADAPTER A;
static struct agxw_g17_platform *AgxwG17SessionPlatform(PAGXW_ADAPTER a) { return &a->platform; }
static BOOLEAN AgxwSubmitFenceDependencyAbort(PAGXW_ADAPTER a) { (void)a; return TRUE; }
/* The driver's record lives in the G17 session's boot trace; modeled here. */
static struct agxw_kmd_wait_record *AgxwKmdWaitRecord(PAGXW_ADAPTER a) { return &a->KmdWaits; }

#include "waits-kmd.inc"

/* ---- Cases --------------------------------------------------------------------------------- */
static unsigned checks, failures;
static void check(int ok, const char *what)
{
    checks++;
    if (!ok)
    {
        failures++;
        fprintf(stderr, "FAIL %s\n", what);
    }
}

enum which { W_SUBMIT, W_PREWARM, W_POLL, W_DPC, W_FLIP, W_COUNT };
static const struct
{
    const char *name;
    uint32_t cls, deadline_ms, step_ms, old_count;
} W[W_COUNT] = {
    {"3b submission drain", AGXW_KMD_WAIT_SUBMIT_DRAIN, AGXW_KMD_SUBMIT_DRAIN_MS, 5, 400},
    {"3c prewarm quiesce", AGXW_KMD_WAIT_PREWARM, AGXW_KMD_PREWARM_QUIESCE_MS, 1, 10000},
    {"3d completion poll worker", AGXW_KMD_WAIT_POLL_WORKER, AGXW_KMD_COMPLETION_QUIESCE_MS, 1, 2000},
    {"3d scheduler DPC", AGXW_KMD_WAIT_SCHEDULER_DPC, AGXW_KMD_COMPLETION_QUIESCE_MS, 1, 2000},
    {"3e flip drain", AGXW_KMD_WAIT_FLIP_DRAIN, AGXW_KMD_FLIP_DRAIN_MS, 1, 200},
};
static enum which current;
static void hold(void)
{
    switch (current)
    {
    case W_SUBMIT: A.SubmitInFlight = 1; break;
    case W_PREWARM: A.platform.prewarm.busy = 1; break;
    case W_POLL: A.HardwareCompletionPollWorkQueued = 1; break;
    case W_DPC: A.SchedulerDpcActive = 1; break;
    case W_FLIP: A.DisplayFlipPublicationGate = 3; break; /* two producers counted */
    default: break;
    }
}
static void clear(void)
{
    A.SubmitInFlight = 0;
    A.platform.prewarm.busy = 0;
    A.HardwareCompletionPollWorkQueued = 0;
    A.SchedulerDpcActive = 0;
    A.DisplayFlipPublicationGate &= ~0xffff;
}
/* 1 = the drain succeeded, 0 = it failed closed (the old failure result). */
static int run_wait(void)
{
    switch (current)
    {
    case W_SUBMIT: return AgxwCloseAndDrainSubmissions(&A) == STATUS_SUCCESS;
    case W_PREWARM: return AgxwG17SessionPrewarmQuiesce(&A) == TRUE;
    case W_POLL: return AgxwCompletionWaitHardwarePollWorker(&A) == TRUE;
    case W_DPC: return AgxwCompletionWaitSchedulerDpc(&A) == TRUE;
    case W_FLIP: return AgxwDisplayDrainZero(&A, &A.DisplayFlipPublicationGate, 0xffff) == TRUE;
    default: return -1;
    }
}

struct result { int ok; uint64_t steps; uint32_t max_us, timeout_us, waits, timeouts, backstops; };
static struct result one(enum which w, uint64_t n, uint64_t d, int freeze, uint64_t release_at)
{
    struct result r;
    memset(&A, 0, sizeof(A));
    clock100 = 1000000u, sleeps = 0, num = n, den = d, frozen = freeze;
    current = w;
    hold();
    release = clear, release_after = release_at;
    r.ok = run_wait();
    r.steps = sleeps;
    r.max_us = A.KmdWaits.max_us[W[w].cls];
    r.timeout_us = A.KmdWaits.timeout_us[W[w].cls];
    r.waits = A.KmdWaits.waits[W[w].cls];
    r.timeouts = A.KmdWaits.timeouts[W[w].cls];
    r.backstops = A.KmdWaits.backstops[W[w].cls];
    release_after = 0, frozen = 0, num = den = 1;
    return r;
}

int main(int argc, char **argv)
{
    char line[512];
    FILE *out;
    if (argc != 2)
        return 2;
    snprintf(line, sizeof(line), "%s/cases.jsonl", argv[1]);
    out = fopen(line, "w");
    if (out == NULL)
        return 2;
    for (int w = 0; w < W_COUNT; w++)
    {
        const uint32_t deadline_us = W[w].deadline_ms * 1000u, step_us = W[w].step_ms * 1000u;
        static const uint64_t scale[3][2] = {{1, 50}, {1, 1}, {3, 1}};
        struct result r;
        char what[256];

        r = one((enum which)w, 1, 1, 0, 3);
        snprintf(what, sizeof(what), "%s (E): clears after 3 steps: success, measured %u us, no expiry",
                 W[w].name, r.max_us);
        check(r.ok == 1 && r.steps == 3 && r.waits == 1 && r.max_us == 3u * step_us && r.timeouts == 0, what);
        fprintf(out, "{\"wait\":\"%s\",\"case\":\"E\",\"ok\":%d,\"steps\":%llu,\"max_us\":%u}\n", W[w].name,
                r.ok, (unsigned long long)r.steps, r.max_us);
        for (int s = 0; s < 3; s++)
        {
            const uint64_t n = scale[s][0], d = scale[s][1];
            const uint64_t step = (uint64_t)step_us * n / d;
            r = one((enum which)w, n, d, 0, 0);
            snprintf(what, sizeof(what),
                     "%s (%s x%llu/%llu): never clears: fails closed at %u us (deadline %u us), %llu steps "
                     "(old count %u)",
                     W[w].name, n == d ? "F" : "T", (unsigned long long)n, (unsigned long long)d,
                     r.timeout_us, deadline_us, (unsigned long long)r.steps, W[w].old_count);
            check(r.ok == 0 && r.timeouts == 1 && r.backstops == 0 && r.waits == 0 &&
                      r.timeout_us >= deadline_us && r.timeout_us <= deadline_us + step + 1u &&
                      (d != 50 || r.steps > W[w].old_count),
                  what);
            fprintf(out,
                    "{\"wait\":\"%s\",\"case\":\"%s\",\"scale\":\"%llu/%llu\",\"ok\":%d,\"steps\":%llu,"
                    "\"timeout_us\":%u}\n",
                    W[w].name, n == d ? "F" : "T", (unsigned long long)n, (unsigned long long)d, r.ok,
                    (unsigned long long)r.steps, r.timeout_us);
        }
        r = one((enum which)w, 1, 1, 1, 0);
        snprintf(what, sizeof(what), "%s (frozen clock): only the backstop ends it, after %llu steps",
                 W[w].name, (unsigned long long)r.steps);
        check(r.ok == 0 && r.backstops == 1 && r.timeouts == 1 &&
                  r.steps >= 100u * (W[w].deadline_ms / W[w].step_ms) &&
                  r.steps <= 100u * (W[w].deadline_ms / W[w].step_ms) + 1u,
              what);
        fprintf(out, "{\"wait\":\"%s\",\"case\":\"frozen\",\"ok\":%d,\"steps\":%llu}\n", W[w].name, r.ok,
                (unsigned long long)r.steps);
    }
    /* IRQL guard kept: a wait entered above PASSIVE gives up at once, no sleep. */
    memset(&A, 0, sizeof(A));
    current = W_POLL;
    hold();
    irql = 2;
    sleeps = 0;
    check(AgxwCompletionWaitHardwarePollWorker(&A) == FALSE && sleeps == 0,
          "3d above PASSIVE: no sleep, fails closed at once");
    irql = 0;
    fclose(out);
    printf("{\"result\":\"%s\",\"checks\":%u,\"failures\":%u}\n", failures ? "FAIL" : "PASS", checks, failures);
    return failures != 0;
}
