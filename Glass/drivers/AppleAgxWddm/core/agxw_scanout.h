/* SPDX-License-Identifier: MIT */
#ifndef AGXW_SCANOUT_H
#define AGXW_SCANOUT_H

/*
 * Consumption side of the AppleDisplay <-> render private interface
 * (drivers/AppleDisplay/AppleDisplayGpuInterface.h). This is the render half of
 * that ABI: the display side publishes it, we negotiate and interpret it.
 *
 * WHAT IS HERE: the negotiation order and the caps interpretation -- the parts
 * that are pure logic and therefore host-testable. The IRP_MN_QUERY_INTERFACE
 * plumbing that actually fetches the vtable lives in km/ and needs hardware.
 *
 * TWO SAFETY PROPERTIES ARE ENFORCED HERE BECAUSE THE FAILURE MODES ARE SILENT:
 *
 *   1. GUID DISTINCTNESS. Each interface version has its own GUID precisely so
 *      a v2 negotiator can never be handed a v3 vtable -- v3's PresentScanout
 *      takes an extra out-parameter, so a collision would be stack corruption
 *      at the first call rather than a clean version mismatch. We hold all
 *      three GUIDs, so we check all three pairs.
 *
 *   2. A ZEROED CAPS STRUCT MUST READ AS "NO CAPABILITY". If a query fails, or
 *      replies short, or a future field is left unwritten, the bytes we read
 *      are zero. Every capability in this interface is therefore encoded so
 *      that zero is the conservative answer: no completion source, quiesce-
 *      barrier retirement, no vsync. Interpreting zeroed caps as "capable"
 *      would mean reusing a buffer that is still on the panel.
 */

#include <stdint.h>

#if defined(__cplusplus)
extern "C" {
#endif

/* Mirrors of the display side's enums. Kept as our own names so this header
 * has no build dependency on another driver's tree, and asserted equal to the
 * published values in tests/AgxwScanoutTests.c. */
enum agxw_scanout_completion_source {
    AGXW_SCANOUT_COMPLETION_NONE = 0
};

enum agxw_scanout_retirement_model {
    AGXW_SCANOUT_RETIREMENT_QUIESCE_BARRIER = 0,
    AGXW_SCANOUT_RETIREMENT_COMPLETION_GENERATION = 1
};

/* Interface versions, most capable first -- the order we negotiate in. */
enum agxw_scanout_version {
    AGXW_SCANOUT_V1 = 1,
    AGXW_SCANOUT_V2 = 2,
    AGXW_SCANOUT_V3 = 3
};

/* A 16-byte GUID, host-representable so the distinctness check needs no
 * Windows headers. */
struct agxw_guid {
    uint32_t data1;
    uint16_t data2;
    uint16_t data3;
    uint8_t data4[8];
};

/* The three published interface GUIDs, transcribed from
 * AppleDisplayGpuInterface.h. The transcription is checked against the
 * published initialisers in km/, which does include that header. */
extern const struct agxw_guid agxw_scanout_guid_v1;
extern const struct agxw_guid agxw_scanout_guid_v2;
extern const struct agxw_guid agxw_scanout_guid_v3;

/* Returns 0 if all three GUIDs are pairwise distinct, -1 otherwise.
 * Property 1 above. */
int agxw_scanout_guids_distinct(void);

/*
 * What the render side may actually do, derived from a caps reply. Every field
 * is false/conservative when the caps are zeroed.
 */
struct agxw_scanout_policy {
    /* Safe to double-buffer: retirement is observable without a panel power
     * cycle, so a displaced buffer can be reused. */
    uint8_t may_double_buffer;
    /* Retirement requires the D3 + RTKit quiesce barrier; a displaced surface
     * cannot be reused while the adapter is live. */
    uint8_t requires_quiesce_for_retirement;
    /* A present completion callback will be delivered. */
    uint8_t has_present_completion;
    /* Completion callbacks may run at DISPATCH_LEVEL, so our handler must be
     * written for it. Reported conservatively: TRUE unless the display side
     * positively says PASSIVE_LEVEL only. The display header warns this can
     * change from PASSIVE to DISPATCH without an interface version bump. */
    uint8_t completion_may_be_dispatch_level;
    /* Presents we may have outstanding at once. Always >= 1. */
    uint32_t max_outstanding_presents;
};

/*
 * Interpret a caps reply.
 *
 * `reply_bytes` is how many bytes the display side actually wrote; a short
 * reply is treated as though the missing tail were zero, which by property 2
 * yields the conservative policy. `query_status` is the NTSTATUS-like result of
 * the query: any non-zero (failure) value forces the fully conservative policy
 * regardless of buffer contents.
 *
 * Returns 0 on success (policy always written), -1 only for a NULL out-param.
 */
int agxw_scanout_policy_from_caps(const void *caps, uint32_t reply_bytes,
                                  int32_t query_status,
                                  struct agxw_scanout_policy *out_policy);

/*
 * The version negotiation order: most capable first. Writes up to `capacity`
 * entries and returns the count. Callers try each in turn and take the first
 * that succeeds.
 */
uint32_t agxw_scanout_negotiation_order(enum agxw_scanout_version *out,
                                        uint32_t capacity);

/*
 * The flip worker's decisions (producer S1 and L2;
 * FAILURE-MODES-user-present-path-2.md): what one READY flip does before and
 * after its refill, and the park clock. `standard_state` is
 * AgxwDisplayStandardPrimaryStateLocked's answer (0: not a standard primary).
 */
#define AGXW_DISPLAY_STANDARD_PRIMARY 0x1u
#define AGXW_DISPLAY_STANDARD_QUARANTINED 0x2u
#define AGXW_DISPLAY_STANDARD_CPU_WRITE_FAILED 0x4u
#define AGXW_DISPLAY_STANDARD_NEVER_WRITTEN 0x8u
#define AGXW_DISPLAY_STANDARD_WRITE_LIVE 0x10u

enum agxw_display_flip_action {
    AGXW_DISPLAY_FLIP_REFILL = 0,     /* go on to the refill (or, after it, the swap) */
    AGXW_DISPLAY_FLIP_PARK_WRITE = 1, /* park: a live write set names the primary */
    AGXW_DISPLAY_FLIP_PARK_SLOTS = 2, /* park: both snapshot slots unretired */
    AGXW_DISPLAY_FLIP_RETAIN = 3,     /* complete with retained content (*cause) */
    AGXW_DISPLAY_FLIP_DROP = 4        /* release without a completion (as before) */
};
enum agxw_display_cwrc_cause {
    AGXW_DISPLAY_CWRC_NONE = 0,
    AGXW_DISPLAY_CWRC_NEVER_WRITTEN = 1,    /* (a) producer mode only */
    AGXW_DISPLAY_CWRC_SIZE_MISMATCH = 2,    /* (b) a standard primary's view no longer matches */
    AGXW_DISPLAY_CWRC_EXPIRED = 3,          /* (c) the park's deadline */
    AGXW_DISPLAY_CWRC_QUARANTINED = 4,      /* (d) */
    AGXW_DISPLAY_CWRC_CPU_WRITE_FAILED = 5, /* (d) */
    AGXW_DISPLAY_CWRC_NOT_SCANNABLE = 6     /* L2: another allocation's view fails the check */
};
enum agxw_display_refill_outcome {
    AGXW_DISPLAY_REFILL_COPIED = 0,       /* the surface is ready */
    AGXW_DISPLAY_REFILL_VIEW_REFUSED = 1, /* the view check (size, format, length) */
    AGXW_DISPLAY_REFILL_SLOTS_BUSY = 2,   /* both snapshot slots unretired */
    AGXW_DISPLAY_REFILL_OTHER = 3         /* any other failure */
};
uint32_t agxw_display_flip_before_refill(uint32_t standard_state, int producer_mode,
                                         int park_expired, uint32_t *cause);
uint32_t agxw_display_flip_after_refill(uint32_t standard_state, uint32_t outcome,
                                        int park_expired, uint32_t *cause);

/* The park clock: one 250 ms deadline per flip generation, whatever the
 * cause. NEW: no park of this generation (*deadline_out = now + bound); WAIT:
 * re-arm for the remainder (*deadline_out unchanged); EXPIRED: at or past it. */
#define AGXW_DISPLAY_PARK_BOUND_100NS (250LL * 10000LL)
#define AGXW_DISPLAY_PARK_NEW 0u
#define AGXW_DISPLAY_PARK_WAIT 1u
#define AGXW_DISPLAY_PARK_EXPIRED 2u
uint32_t agxw_display_park_decide(uint32_t parked_cause, uint64_t parked_generation,
                                  int64_t parked_deadline, uint64_t generation, int64_t now,
                                  int64_t *deadline_out);

/* FAILURE-MODES-user-present-path-2.md part 3, R1: nonzero when a flip whose
 * decision is FLIP_RETAIN with `cause` may complete with the retained picture;
 * zero means the drop (today's behaviour). direct_surface_cached: a cached
 * surface other than a pool snapshot slot is in use. */
int agxw_display_retained_allowed(uint32_t cause, int direct_surface_cached);
/* R2 (part 4): nonzero when the worker's tail, after it cleared WorkQueued,
 * must queue another pass for the park this pass is holding: held_generation
 * is the generation this pass parked or re-parked (0: it parked nothing), and
 * the park state must name it (cause nonzero, parked_generation equal). Then
 * its timer fired during the pass (a wake the queue's compare-and-swap may
 * have lost) or its deadline passed. Never when the display is not live. */
int agxw_display_park_tail_requeue(int live, uint32_t parked_cause, uint64_t parked_generation,
                                   uint64_t held_generation, int64_t parked_deadline, int64_t now,
                                   int timer_fired);

/* Part 4: how a park ends when its flip leaves (the invariant: park state set
 * implies the parked flip is still queued READY). The end kinds are producer
 * S1's (moved from km/AppleAgxWddmDisplay.c), plus KEEP. */
enum agxw_display_park_end {
    AGXW_DISPLAY_PARK_END_COPIED = 0,  /* the flip was copied: the wake came */
    AGXW_DISPLAY_PARK_END_EXPIRED = 1, /* the deadline */
    AGXW_DISPLAY_PARK_END_LOSS = 2,    /* a quarantine or failed CPU write named the primary */
    AGXW_DISPLAY_PARK_END_OTHER = 3,
    AGXW_DISPLAY_PARK_END_KEEP = 4     /* the flip stays queued READY: the park stands */
};
enum agxw_display_flip_exit {
    AGXW_DISPLAY_FLIP_EXIT_HELD = 0,      /* the pass stopped on it; it stays READY */
    AGXW_DISPLAY_FLIP_EXIT_COPIED = 1,    /* refilled; on to the present */
    AGXW_DISPLAY_FLIP_EXIT_COMPLETED = 2, /* completed with the retained picture (cause) */
    AGXW_DISPLAY_FLIP_EXIT_DROPPED = 3,   /* left with no completion (cause, or none) */
    AGXW_DISPLAY_FLIP_EXIT_DONE = 4,      /* the worker's FlipDone: leaves READY by any path */
    AGXW_DISPLAY_FLIP_EXIT_RELEASED = 5   /* its slot released outside the worker (coalesce, stop) */
};
uint32_t agxw_display_park_end_for_exit(uint32_t exit_kind, uint32_t cause);

#if defined(__cplusplus)
}
#endif

#endif /* AGXW_SCANOUT_H */
