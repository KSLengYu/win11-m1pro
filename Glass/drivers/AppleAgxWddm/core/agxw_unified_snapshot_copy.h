/* SPDX-License-Identifier: MIT */
#ifndef AGXW_UNIFIED_SNAPSHOT_COPY_H
#define AGXW_UNIFIED_SNAPSHOT_COPY_H
/*
 * Fix (b) visibility (SNAPSHOT-FLIP-FAILURES.md SF17): the per-present
 * snapshot refill's cost, so a slow present rate can be split into "waiting
 * for DeviceLock" and "copying". Registry value AgxwSnapshotCopyV1
 * (REG_BINARY, device driver key), written by the flip worker at most once
 * a second while presents happen. Decoder:
 * integration/j813-unified-display/decode-snapshot-copy-v1.py. Counts and
 * microseconds only. WDK-free.
 */
#include <stdint.h>

#if defined(__cplusplus)
extern "C" {
#endif

#define AGXW_UNIFIED_SNAPSHOT_COPY_MAGIC UINT32_C(0x5333314a) /* 'J13S' */
#define AGXW_UNIFIED_SNAPSHOT_COPY_VERSION 1u
#define AGXW_UNIFIED_SNAPSHOT_COPY_FLUSH_100NS UINT64_C(10000000) /* 1 s */

struct agxw_unified_snapshot_copy_v1 {
    uint32_t magic;
    uint32_t version;
    uint32_t bytes;
    uint32_t flushes;            /* registry writes, this one included */
    uint64_t copies;             /* refills copied in full (then presented) */
    uint64_t copy_total_us;      /* DeviceLock held: CPU-ready checks, span maps, copy */
    uint64_t lock_waits;         /* refills that took DeviceLock */
    uint64_t lock_wait_total_us; /* waiting to acquire DeviceLock */
    uint32_t copy_max_us;
    uint32_t copy_last_us;
    uint32_t lock_wait_max_us;
    uint32_t failures;           /* refills refused or failed under the lock */
    uint32_t held;               /* presents held: both slots busy, nothing copied */
    uint32_t copy_bytes;         /* bytes per copy (stride x height) */
    uint32_t reserved[2];
};

static inline uint32_t agxw_unified_snapshot_copy_clamp(uint64_t v)
{
    return v > UINT32_MAX ? UINT32_MAX : (uint32_t)v;
}

/* One refill attempt. held: both slots busy (nothing else counted). */
static inline void agxw_unified_snapshot_copy_add(struct agxw_unified_snapshot_copy_v1 *r, int held,
                                               int copied, uint64_t lock_wait_us,
                                               uint64_t copy_us, uint64_t bytes)
{
    if (r->magic == 0u) {
        r->magic = AGXW_UNIFIED_SNAPSHOT_COPY_MAGIC;
        r->version = AGXW_UNIFIED_SNAPSHOT_COPY_VERSION;
        r->bytes = (uint32_t)sizeof(*r);
    }
    if (held) {
        r->held++;
        return;
    }
    r->lock_waits++;
    r->lock_wait_total_us += lock_wait_us;
    if (agxw_unified_snapshot_copy_clamp(lock_wait_us) > r->lock_wait_max_us)
        r->lock_wait_max_us = agxw_unified_snapshot_copy_clamp(lock_wait_us);
    if (!copied) {
        r->failures++;
        return;
    }
    r->copies++;
    r->copy_total_us += copy_us;
    r->copy_last_us = agxw_unified_snapshot_copy_clamp(copy_us);
    if (r->copy_last_us > r->copy_max_us)
        r->copy_max_us = r->copy_last_us;
    r->copy_bytes = agxw_unified_snapshot_copy_clamp(bytes);
}

/*
 * Producer S1 (D3; PRODUCER-S1-FAILURES.md): AgxwSnapshotCopyV2 (REG_BINARY, device driver key), a NEW value
 * beside V1, which keeps its bytes. V1 whole (as last written), then the standard primary's park and
 * completion-with-retained-content counters. Written with V1 and on a park or completion event, at most once a
 * second after the first write. Counts only. WDK-free.
 */
#define AGXW_UNIFIED_SNAPSHOT_COPY_V2_MAGIC UINT32_C(0x5433314a) /* 'J13T' */
#define AGXW_UNIFIED_SNAPSHOT_COPY_V2_VERSION 2u

struct agxw_unified_snapshot_copy_v2 {
    uint32_t magic;
    uint32_t version;
    uint32_t bytes;
    uint32_t flushes;                     /* V2 registry writes, this one included */
    struct agxw_unified_snapshot_copy_v1 v1; /* the V1 record as last written */
    uint64_t parked_gpu_write;            /* parks begun: a live write set names the primary */
    uint64_t parked_slots_busy;           /* parks begun: both snapshot slots unretired */
    uint64_t park_woken_by_sink;          /* GPU_WRITE parks ended by a copy (the set finished) */
    uint64_t park_woken_by_d590;          /* SLOTS_BUSY parks ended by a copy (a slot retired) */
    uint64_t park_expired;                /* parks ended at their 250 ms deadline */
    uint64_t park_released_by_loss;       /* GPU_WRITE parks ended by a quarantine (loss or TDR) */
    uint64_t wake_suppressed_not_live;    /* sink or park-timer wakes refused: display not live */
    uint64_t worker_stopping_breaks;      /* worker passes stopped: display not live */
    uint64_t cwrc_never_written;          /* completed with retained content: (a) never written, producer mode */
    uint64_t cwrc_size_mismatch;          /* (b) the view no longer matches the scanout */
    uint64_t cwrc_expired;                /* (c) a park reached its deadline */
    uint64_t cwrc_quarantined;            /* (d) the primary is quarantined */
    uint64_t cwrc_cpu_write_failed;       /* (d) the primary's CPU write failed */
    uint64_t copies_with_gpu_outstanding; /* refills copied while the G17 Outstanding count was > 0 */
    uint64_t busy_gpu;                    /* refills a standard primary's readiness refused BUSY (0 by design) */
    uint64_t cwrc_not_scannable;          /* L2 (first-draw round 2): another allocation's view refused */
    uint64_t l2_held_direct_cached;       /* L2 not completed (today's drop): a non-snapshot surface is cached */
    uint64_t cwrc_direct_cached;          /* S1 causes DROPPED (no completion) while a non-snapshot surface is cached
                                           * (part 3 R1; before 1b335ce: completed) */
};

#if defined(__cplusplus)
}
#endif
#endif
