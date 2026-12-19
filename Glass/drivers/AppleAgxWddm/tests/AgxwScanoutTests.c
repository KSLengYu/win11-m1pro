/* SPDX-License-Identifier: MIT */
/*
 * Host tests for the render side of the AppleDisplay scanout interface.
 *
 * The two properties under test both have SILENT failure modes -- a GUID
 * collision corrupts the stack at the first call, and misreading zeroed caps
 * means reusing a buffer that is still on the panel. Neither faults.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "agxw_scanout.h"

static int g_checks;

static void check(int cond, const char *what)
{
    g_checks++;
    if (!cond) {
        printf("agxw-scanout: FAIL: %s\n", what);
        exit(1);
    }
}

/* struct apple_display_scanout_caps_v3, built by offset. */
#define CAPS_BYTES 72u
static unsigned char g_caps[CAPS_BYTES];

static void caps_reset(void)
{
    memset(g_caps, 0, sizeof(g_caps));
}

static void caps_set(uint32_t off, uint32_t v)
{
    memcpy(g_caps + off, &v, sizeof(v));
}

#define OFF_COMPLETION_SOURCE 28u
#define OFF_RETIREMENT_MODEL 32u
#define OFF_MAX_IRQL 40u
#define OFF_MAX_OUTSTANDING 44u

static void test_guid_distinctness(void)
{
    /* Property 1. A collision would hand a v2 negotiator a v3 vtable whose
     * PresentScanout takes an extra out-parameter -- stack corruption, not a
     * clean version mismatch. */
    check(agxw_scanout_guids_distinct() == 0,
          "all three interface GUIDs are pairwise distinct");

    check(memcmp(&agxw_scanout_guid_v1, &agxw_scanout_guid_v2,
                 sizeof(struct agxw_guid)) != 0, "v1 != v2");
    check(memcmp(&agxw_scanout_guid_v2, &agxw_scanout_guid_v3,
                 sizeof(struct agxw_guid)) != 0, "v2 != v3");
    check(memcmp(&agxw_scanout_guid_v1, &agxw_scanout_guid_v3,
                 sizeof(struct agxw_guid)) != 0, "v1 != v3");

    /* Pin the published values, so a transcription slip fails here rather than
     * by silently negotiating the wrong interface. */
    check(agxw_scanout_guid_v3.data1 == 0xc1d7a25bu, "v3 GUID data1 pinned");
    check(agxw_scanout_guid_v3.data4[7] == 0xf6u, "v3 GUID tail pinned");
    check(sizeof(struct agxw_guid) == 16, "a GUID is 16 bytes");
}

static void test_zeroed_caps_are_conservative(void)
{
    struct agxw_scanout_policy p;

    /* Property 2, the central one: zeroed caps must read as NO capability. */
    caps_reset();
    check(agxw_scanout_policy_from_caps(g_caps, CAPS_BYTES, 0, &p) == 0,
          "zeroed caps interpret");
    check(p.has_present_completion == 0, "zeroed caps: no completion source");
    check(p.requires_quiesce_for_retirement == 1,
          "zeroed caps: quiesce retirement");
    check(p.may_double_buffer == 0, "zeroed caps: MUST NOT double-buffer");
    check(p.completion_may_be_dispatch_level == 1,
          "zeroed caps: assume DISPATCH_LEVEL (assuming PASSIVE and being "
          "wrong bugchecks; the converse costs nothing)");
    check(p.max_outstanding_presents == 1, "zeroed caps: one present in flight");

    /* A failed query must be conservative even if the buffer happens to hold
     * capable-looking bytes. */
    caps_reset();
    caps_set(OFF_COMPLETION_SOURCE, 1);
    caps_set(OFF_RETIREMENT_MODEL, AGXW_SCANOUT_RETIREMENT_COMPLETION_GENERATION);
    check(agxw_scanout_policy_from_caps(g_caps, CAPS_BYTES, -1, &p) == 0,
          "failed query interprets");
    check(p.may_double_buffer == 0,
          "a FAILED query is conservative regardless of buffer contents");

    /* A short reply must be conservative: the missing tail reads as zero. */
    check(agxw_scanout_policy_from_caps(g_caps, 8, 0, &p) == 0,
          "short reply interprets");
    check(p.may_double_buffer == 0, "a SHORT reply is conservative");

    check(agxw_scanout_policy_from_caps(NULL, CAPS_BYTES, 0, &p) == 0,
          "NULL caps interpret");
    check(p.may_double_buffer == 0, "NULL caps are conservative");
    check(agxw_scanout_policy_from_caps(g_caps, CAPS_BYTES, 0, NULL) == -1,
          "NULL out-param is rejected");
}

static void test_capable_caps(void)
{
    struct agxw_scanout_policy p;

    caps_reset();
    caps_set(OFF_COMPLETION_SOURCE, 1); /* any non-NONE source */
    caps_set(OFF_RETIREMENT_MODEL, AGXW_SCANOUT_RETIREMENT_COMPLETION_GENERATION);
    caps_set(OFF_MAX_IRQL, 2);          /* DISPATCH_LEVEL */
    caps_set(OFF_MAX_OUTSTANDING, 3);
    check(agxw_scanout_policy_from_caps(g_caps, CAPS_BYTES, 0, &p) == 0,
          "capable caps interpret");
    check(p.has_present_completion == 1, "completion source detected");
    check(p.requires_quiesce_for_retirement == 0, "generation retirement");
    check(p.may_double_buffer == 1, "double buffering is permitted");
    check(p.max_outstanding_presents == 3, "outstanding presents carried");

    /* Both halves are required, and neither alone is sufficient. */
    caps_reset();
    caps_set(OFF_COMPLETION_SOURCE, 1);
    caps_set(OFF_RETIREMENT_MODEL, AGXW_SCANOUT_RETIREMENT_QUIESCE_BARRIER);
    check(agxw_scanout_policy_from_caps(g_caps, CAPS_BYTES, 0, &p) == 0, "interp");
    check(p.may_double_buffer == 0,
          "completions WITHOUT generation retirement cannot prove a buffer left "
          "the panel");

    caps_reset();
    caps_set(OFF_RETIREMENT_MODEL, AGXW_SCANOUT_RETIREMENT_COMPLETION_GENERATION);
    check(agxw_scanout_policy_from_caps(g_caps, CAPS_BYTES, 0, &p) == 0, "interp");
    check(p.may_double_buffer == 0,
          "generation retirement with NO completion source never advances");

    /* PASSIVE_LEVEL is the only thing that relaxes the IRQL assumption. */
    caps_reset();
    caps_set(OFF_COMPLETION_SOURCE, 1); /* an IRQL is only meaningful with one */
    caps_set(OFF_MAX_IRQL, 0);
    check(agxw_scanout_policy_from_caps(g_caps, CAPS_BYTES, 0, &p) == 0, "interp");
    check(p.completion_may_be_dispatch_level == 0,
          "an explicit PASSIVE_LEVEL, alongside a real completion source, is "
          "honoured");

    /* But PASSIVE with NO completion source is not a promise about anything --
     * a zero in a zeroed struct is not a positive statement. */
    caps_reset();
    caps_set(OFF_MAX_IRQL, 0);
    check(agxw_scanout_policy_from_caps(g_caps, CAPS_BYTES, 0, &p) == 0, "interp");
    check(p.completion_may_be_dispatch_level == 1,
          "PASSIVE_LEVEL without a completion source is not a promise");

    /* Zero outstanding presents is nonsensical; floor at one. */
    caps_reset();
    caps_set(OFF_MAX_OUTSTANDING, 0);
    check(agxw_scanout_policy_from_caps(g_caps, CAPS_BYTES, 0, &p) == 0, "interp");
    check(p.max_outstanding_presents == 1, "outstanding presents floors at 1");
}

static void test_negotiation_order(void)
{
    enum agxw_scanout_version order[3];
    uint32_t n = agxw_scanout_negotiation_order(order, 3);

    check(n == 3, "three versions to try");
    check(order[0] == AGXW_SCANOUT_V3, "most capable first");
    check(order[1] == AGXW_SCANOUT_V2, "then v2");
    check(order[2] == AGXW_SCANOUT_V1, "then v1");

    check(agxw_scanout_negotiation_order(order, 1) == 1, "capacity honoured");
    check(agxw_scanout_negotiation_order(NULL, 3) == 0, "NULL out rejected");
}

/* Producer S1 (I1.5, I1.9) and L2 (FAILURE-MODES-user-present-path-2.md Q1,
 * Q4, Q8, Q9): the flip worker's decisions for one READY flip. */
static int g_flip_failed;

static void flip_case(const char *name, int ok)
{
    printf("agxw-scanout: flip case %s: %s\n", ok ? "PASS" : "FAIL", name);
    if (!ok)
        g_flip_failed++;
}

static void test_flip_decisions(void)
{
    const uint32_t p = AGXW_DISPLAY_STANDARD_PRIMARY;
    const int64_t bound = AGXW_DISPLAY_PARK_BOUND_100NS;
    uint32_t cause = 99u;
    int64_t deadline = 0;

    flip_case("a quarantined primary completes with retained content at once",
              agxw_display_flip_before_refill(p | AGXW_DISPLAY_STANDARD_QUARANTINED, 0, 0,
                                              &cause) == AGXW_DISPLAY_FLIP_RETAIN &&
                  cause == AGXW_DISPLAY_CWRC_QUARANTINED);
    flip_case("a failed CPU write completes with retained content at once",
              agxw_display_flip_before_refill(p | AGXW_DISPLAY_STANDARD_CPU_WRITE_FAILED, 0, 0,
                                              &cause) == AGXW_DISPLAY_FLIP_RETAIN &&
                  cause == AGXW_DISPLAY_CWRC_CPU_WRITE_FAILED);
    flip_case("a quarantine wins over a live write set",
              agxw_display_flip_before_refill(p | AGXW_DISPLAY_STANDARD_QUARANTINED |
                                                  AGXW_DISPLAY_STANDARD_WRITE_LIVE,
                                              0, 0, &cause) == AGXW_DISPLAY_FLIP_RETAIN &&
                  cause == AGXW_DISPLAY_CWRC_QUARANTINED);
    flip_case("never written, outside producer mode: inert, the refill",
              agxw_display_flip_before_refill(p | AGXW_DISPLAY_STANDARD_NEVER_WRITTEN, 0, 0,
                                              &cause) == AGXW_DISPLAY_FLIP_REFILL);
    flip_case("never written, in producer mode: retained",
              agxw_display_flip_before_refill(p | AGXW_DISPLAY_STANDARD_NEVER_WRITTEN, 1, 0,
                                              &cause) == AGXW_DISPLAY_FLIP_RETAIN &&
                  cause == AGXW_DISPLAY_CWRC_NEVER_WRITTEN);
    flip_case("a live write set parks the flip",
              agxw_display_flip_before_refill(p | AGXW_DISPLAY_STANDARD_WRITE_LIVE, 0, 0,
                                              &cause) == AGXW_DISPLAY_FLIP_PARK_WRITE);
    flip_case("a live write set past the park's deadline: retained (expired)",
              agxw_display_flip_before_refill(p | AGXW_DISPLAY_STANDARD_WRITE_LIVE, 0, 1,
                                              &cause) == AGXW_DISPLAY_FLIP_RETAIN &&
                  cause == AGXW_DISPLAY_CWRC_EXPIRED);
    flip_case("a plain standard primary goes to the refill",
              agxw_display_flip_before_refill(p, 0, 0, &cause) == AGXW_DISPLAY_FLIP_REFILL);
    flip_case("another allocation goes to the refill as before",
              agxw_display_flip_before_refill(0u, 0, 0, &cause) == AGXW_DISPLAY_FLIP_REFILL);

    flip_case("copied: on to the swap",
              agxw_display_flip_after_refill(p, AGXW_DISPLAY_REFILL_COPIED, 0, &cause) ==
                  AGXW_DISPLAY_FLIP_REFILL);
    flip_case("a standard primary's view refused (a mode set): retained (size)",
              agxw_display_flip_after_refill(p, AGXW_DISPLAY_REFILL_VIEW_REFUSED, 0, &cause) ==
                      AGXW_DISPLAY_FLIP_RETAIN &&
                  cause == AGXW_DISPLAY_CWRC_SIZE_MISMATCH);
    flip_case("both snapshot slots unretired: park",
              agxw_display_flip_after_refill(p, AGXW_DISPLAY_REFILL_SLOTS_BUSY, 0, &cause) ==
                  AGXW_DISPLAY_FLIP_PARK_SLOTS);
    flip_case("slots still busy past the deadline: retained (expired)",
              agxw_display_flip_after_refill(p, AGXW_DISPLAY_REFILL_SLOTS_BUSY, 1, &cause) ==
                      AGXW_DISPLAY_FLIP_RETAIN &&
                  cause == AGXW_DISPLAY_CWRC_EXPIRED);
    flip_case("a standard primary's other refill failure: dropped as before",
              agxw_display_flip_after_refill(p, AGXW_DISPLAY_REFILL_OTHER, 0, &cause) ==
                  AGXW_DISPLAY_FLIP_DROP);
    flip_case("L2: another allocation's view refused: retained (not scannable)",
              agxw_display_flip_after_refill(0u, AGXW_DISPLAY_REFILL_VIEW_REFUSED, 0, &cause) ==
                      AGXW_DISPLAY_FLIP_RETAIN &&
                  cause == AGXW_DISPLAY_CWRC_NOT_SCANNABLE);
    flip_case("another allocation's other failure: dropped as before",
              agxw_display_flip_after_refill(0u, AGXW_DISPLAY_REFILL_OTHER, 0, &cause) ==
                  AGXW_DISPLAY_FLIP_DROP);

    flip_case("the first park of a generation: a 250 ms deadline",
              agxw_display_park_decide(0u, 0u, 0, 7u, 1000, &deadline) == AGXW_DISPLAY_PARK_NEW &&
                  deadline == 1000 + bound);
    flip_case("an early wake: re-armed for the same deadline",
              agxw_display_park_decide(1u, 7u, 1000 + bound, 7u, 1000 + bound / 2, &deadline) ==
                      AGXW_DISPLAY_PARK_WAIT &&
                  deadline == 1000 + bound);
    flip_case("at the deadline: expired",
              agxw_display_park_decide(1u, 7u, 1000 + bound, 7u, 1000 + bound, &deadline) ==
                  AGXW_DISPLAY_PARK_EXPIRED);
    flip_case("a newer flip generation: a new park and deadline",
              agxw_display_park_decide(1u, 7u, 1000 + bound, 8u, 1000 + bound + 5, &deadline) ==
                      AGXW_DISPLAY_PARK_NEW &&
                  deadline == 1000 + bound + 5 + bound);
    flip_case("a cancelled park (no cause): a new park",
              agxw_display_park_decide(0u, 7u, 1000 + bound, 7u, 2000, &deadline) ==
                      AGXW_DISPLAY_PARK_NEW &&
                  deadline == 2000 + bound);

    /* Part 3 R1: every cause held back while a non-snapshot surface is cached. */
    {
        static const struct {
            uint32_t cause;
            const char *name;
        } causes[] = {
            {AGXW_DISPLAY_CWRC_NEVER_WRITTEN, "never written"},
            {AGXW_DISPLAY_CWRC_SIZE_MISMATCH, "size mismatch"},
            {AGXW_DISPLAY_CWRC_EXPIRED, "expired park"},
            {AGXW_DISPLAY_CWRC_QUARANTINED, "quarantined"},
            {AGXW_DISPLAY_CWRC_CPU_WRITE_FAILED, "failed CPU write"},
            {AGXW_DISPLAY_CWRC_NOT_SCANNABLE, "L2 not scannable"},
        };
        char name[160];
        unsigned i;

        for (i = 0; i < sizeof(causes) / sizeof(causes[0]); i++) {
            snprintf(name, sizeof(name),
                     "R1: %s, only snapshot slots cached: completes retained", causes[i].name);
            flip_case(name, agxw_display_retained_allowed(causes[i].cause, 0) != 0);
            snprintf(name, sizeof(name),
                     "R1: %s, a direct surface cached: dropped", causes[i].name);
            flip_case(name, agxw_display_retained_allowed(causes[i].cause, 1) == 0);
        }
        flip_case("R1: no cause: never a retained completion",
                  agxw_display_retained_allowed(AGXW_DISPLAY_CWRC_NONE, 0) == 0 &&
                      agxw_display_retained_allowed(AGXW_DISPLAY_CWRC_NONE, 1) == 0);
    }

    /* Part 3 R2: the tail requeues a park whose wake may have been lost (the
     * park this pass holds: generation 7 parked, held 7). */
    flip_case("R2: the timer fired while the pass ran: requeue",
              agxw_display_park_tail_requeue(1, 1u, 7u, 7u, 1000 + bound, 1000 + bound / 2, 1) != 0);
    flip_case("R2: the deadline passed (no timer seen): requeue",
              agxw_display_park_tail_requeue(1, 2u, 7u, 7u, 1000 + bound, 1000 + bound + 1, 0) != 0);
    flip_case("R2: exactly at the deadline: requeue",
              agxw_display_park_tail_requeue(1, 1u, 7u, 7u, 1000 + bound, 1000 + bound, 0) != 0);
    flip_case("R2: a park neither fired nor due: no requeue (the timer wakes it)",
              agxw_display_park_tail_requeue(1, 1u, 7u, 7u, 1000 + bound, 1000 + bound - 1, 0) == 0);
    flip_case("R2: no park: no requeue, even with a stale timer state or deadline",
              agxw_display_park_tail_requeue(1, 0u, 0u, 7u, 0, 1000 + bound, 1) == 0);
    flip_case("R2: not live (stop, keep, Remove): no requeue, even when due",
              agxw_display_park_tail_requeue(0, 1u, 7u, 7u, 1000 + bound, 1000 + bound + 1, 1) == 0);
    /* Part 4: only the park this pass is holding. */
    flip_case("part 4: a pass that parked nothing (a direct GPU-write hold): no requeue on a stale park",
              agxw_display_park_tail_requeue(1, 1u, 7u, 0u, 1000 + bound, 1000 + bound + 1, 1) == 0);
    flip_case("part 4: a pass that parked generation 9 while the state names 7: no requeue",
              agxw_display_park_tail_requeue(1, 1u, 7u, 9u, 1000 + bound, 1000 + bound + 1, 1) == 0);

    /* Part 4: a park ends when its flip leaves, at every exit kind. */
    flip_case("part 4: a held flip keeps its park",
              agxw_display_park_end_for_exit(AGXW_DISPLAY_FLIP_EXIT_HELD, AGXW_DISPLAY_CWRC_NONE) ==
                  AGXW_DISPLAY_PARK_END_KEEP);
    flip_case("part 4: copied: ends, woken",
              agxw_display_park_end_for_exit(AGXW_DISPLAY_FLIP_EXIT_COPIED, AGXW_DISPLAY_CWRC_NONE) ==
                  AGXW_DISPLAY_PARK_END_COPIED);
    flip_case("part 4: completed at the deadline: ends, expired",
              agxw_display_park_end_for_exit(AGXW_DISPLAY_FLIP_EXIT_COMPLETED,
                                             AGXW_DISPLAY_CWRC_EXPIRED) ==
                  AGXW_DISPLAY_PARK_END_EXPIRED);
    flip_case("part 4: completed, quarantined: ends, loss",
              agxw_display_park_end_for_exit(AGXW_DISPLAY_FLIP_EXIT_COMPLETED,
                                             AGXW_DISPLAY_CWRC_QUARANTINED) ==
                  AGXW_DISPLAY_PARK_END_LOSS);
    flip_case("part 4: an R1 drop at the deadline: ends, expired",
              agxw_display_park_end_for_exit(AGXW_DISPLAY_FLIP_EXIT_DROPPED,
                                             AGXW_DISPLAY_CWRC_EXPIRED) ==
                  AGXW_DISPLAY_PARK_END_EXPIRED);
    flip_case("part 4: dropped by a refill failure (no cause): ends",
              agxw_display_park_end_for_exit(AGXW_DISPLAY_FLIP_EXIT_DROPPED, AGXW_DISPLAY_CWRC_NONE) ==
                  AGXW_DISPLAY_PARK_END_OTHER);
    flip_case("part 4: FlipDone (scan-out unavailable, a failed present, a deferral): ends",
              agxw_display_park_end_for_exit(AGXW_DISPLAY_FLIP_EXIT_DONE, AGXW_DISPLAY_CWRC_NONE) ==
                  AGXW_DISPLAY_PARK_END_OTHER);
    flip_case("part 4: released by the coalesce or a stop: ends",
              agxw_display_park_end_for_exit(AGXW_DISPLAY_FLIP_EXIT_RELEASED, AGXW_DISPLAY_CWRC_NONE) ==
                  AGXW_DISPLAY_PARK_END_OTHER);
    flip_case("part 4: an unknown exit kind ends the park rather than keep it",
              agxw_display_park_end_for_exit(99u, AGXW_DISPLAY_CWRC_NONE) ==
                  AGXW_DISPLAY_PARK_END_OTHER);
    check(g_flip_failed == 0, "flip worker decision cases");
}

int main(void)
{
    test_guid_distinctness();
    test_zeroed_caps_are_conservative();
    test_capable_caps();
    test_negotiation_order();
    test_flip_decisions();
    printf("agxw-scanout: OK (%d checks)\n", g_checks);
    return 0;
}
