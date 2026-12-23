/* SPDX-License-Identifier: MIT */
#ifndef AGXW_KMD_WAIT_H
#define AGXW_KMD_WAIT_H
/*
 * Stage B, waits design group 3: the KMD's stop and teardown drains measured
 * in time instead of counted sleeps. WDK-free: the caller passes the
 * interrupt clock (KeQueryInterruptTime, 100 ns units) and sleeps between
 * steps itself. Every deadline here is 4 s or more, so the clock tick
 * (at most 15.6 ms) cannot make a deadline fire early or late by more than
 * a tick (waits design failure 1).
 *
 * A wait's deadline is checked only after its condition test failed in the
 * same iteration (failure 6); the iteration backstop, 100 times the steps the
 * deadline needs at the nominal step, ends a wait whose clock does not
 * advance (failure 4). Durations in microseconds and counts only.
 */
#include <stdint.h>

#if defined(__cplusplus)
extern "C" {
#endif

enum agxw_kmd_wait_class {
    AGXW_KMD_WAIT_STOP_RETIRE = 0,     /* 3a unified stop, all-queue retirement: 10 s, 5 ms steps */
    AGXW_KMD_WAIT_SUBMIT_DRAIN = 1,    /* 3b in-flight submit DDIs: 10 s, 5 ms steps */
    AGXW_KMD_WAIT_PREWARM = 2,         /* 3c prewarm worker's current block: 120 s, 1 ms */
    AGXW_KMD_WAIT_POLL_WORKER = 3,     /* 3d hardware completion poll worker: 50 s, 1 ms */
    AGXW_KMD_WAIT_SCHEDULER_DPC = 4,   /* 3d scheduler DPC rundown: 50 s, 1 ms */
    AGXW_KMD_WAIT_FLIP_DRAIN = 5,      /* 3e flip publication/work/slot drains: 5 s, 1 ms */
    AGXW_KMD_WAIT_CONTEXT_DESTROY = 6, /* 3f DestroyContext retry: 4 s, 1 ms */
    AGXW_KMD_WAIT_CLASSES = 7,
    AGXW_KMD_WAIT_SLOTS = 8
};

#define AGXW_KMD_STOP_RETIRE_MS 10000u
#define AGXW_KMD_SUBMIT_DRAIN_MS 10000u
#define AGXW_KMD_PREWARM_QUIESCE_MS 120000u
#define AGXW_KMD_COMPLETION_QUIESCE_MS 50000u
#define AGXW_KMD_FLIP_DRAIN_MS 5000u
#define AGXW_KMD_CONTEXT_DESTROY_MS 4000u

struct agxw_kmd_wait_record {
    uint32_t max_us[AGXW_KMD_WAIT_SLOTS];     /* longest wait that ended with its condition */
    uint32_t timeout_us[AGXW_KMD_WAIT_SLOTS]; /* elapsed at the last expiry, 0 = none */
    uint32_t waits[AGXW_KMD_WAIT_SLOTS];
    uint32_t timeouts[AGXW_KMD_WAIT_SLOTS];
    uint32_t backstops[AGXW_KMD_WAIT_SLOTS];
};

struct agxw_kmd_wait {
    uint64_t start_100ns;
    uint64_t steps;
    uint64_t deadline_100ns;
    uint64_t backstop;
    uint32_t cls;
    uint32_t reserved;
};

static inline void agxw_kmd_wait_begin(struct agxw_kmd_wait *w, uint32_t cls, uint32_t deadline_ms,
                                       uint32_t step_ms, uint64_t now_100ns)
{
    w->start_100ns = now_100ns;
    w->steps = 0;
    w->deadline_100ns = (uint64_t)deadline_ms * 10000u;
    w->backstop = UINT64_C(100) * (deadline_ms / (step_ms ? step_ms : 1u));
    w->cls = cls < AGXW_KMD_WAIT_SLOTS ? cls : AGXW_KMD_WAIT_SLOTS - 1u;
    w->reserved = 0;
}

static inline uint32_t agxw_kmd_wait_elapsed_us(const struct agxw_kmd_wait *w, uint64_t now_100ns)
{
    uint64_t us;
    if (now_100ns <= w->start_100ns)
        return 0; /* a clock that went backwards counts as no time */
    us = (now_100ns - w->start_100ns) / 10u;
    return us > UINT32_MAX ? UINT32_MAX : (uint32_t)us;
}

/* Called after the condition test failed. 0: sleep one step and test again;
 * 1: the deadline passed; 2: the iteration backstop. Counts the step. */
static inline int agxw_kmd_wait_expired(struct agxw_kmd_wait *w, uint64_t now_100ns)
{
    if (now_100ns > w->start_100ns && now_100ns - w->start_100ns >= w->deadline_100ns)
        return 1;
    return ++w->steps > w->backstop ? 2 : 0;
}

static inline void agxw_kmd_wait_done(struct agxw_kmd_wait_record *r, const struct agxw_kmd_wait *w,
                                      uint64_t now_100ns)
{
    uint32_t us;
    if (r == 0)
        return;
    us = agxw_kmd_wait_elapsed_us(w, now_100ns);
    if (us > r->max_us[w->cls])
        r->max_us[w->cls] = us;
    if (r->waits[w->cls] != UINT32_MAX)
        r->waits[w->cls]++;
}

static inline void agxw_kmd_wait_expire(struct agxw_kmd_wait_record *r, const struct agxw_kmd_wait *w,
                                        uint64_t now_100ns, int why)
{
    if (r == 0)
        return;
    r->timeout_us[w->cls] = agxw_kmd_wait_elapsed_us(w, now_100ns);
    if (r->timeouts[w->cls] != UINT32_MAX)
        r->timeouts[w->cls]++;
    if (why == 2 && r->backstops[w->cls] != UINT32_MAX)
        r->backstops[w->cls]++;
}

#if defined(__cplusplus)
}
#endif
#endif
