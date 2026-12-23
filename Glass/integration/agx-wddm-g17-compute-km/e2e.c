/* SPDX-License-Identifier: MIT */
/*
 * Offline E2E for the G17 compute wiring (driver 0.19.20.0,
 * drivers/AppleAgxWddm/FAILURE-MODES-g17-compute.md section N).
 *
 * The production job core (agxw_agx3_job.c, with agxw_agx3_compute.c) runs on
 * the production startup core against the job suite's firmware model
 * (integration/agx-wddm-g17-job/replay.c through AGXW_G17_JOB_MODEL_ONLY),
 * which now models queue 12: at every compute doorbell it reads the five
 * queue-12 objects through TTBAT[0] and requires them to equal its own
 * expectation byte for byte, reads the stream the descriptor names through
 * TTBAT[5] and runs the dispatch's effect on client memory; it consumes the
 * shared outer ring, so render's record arithmetic shifts with every compute.
 *
 * The miniport's routing (km/AppleAgxWddmUnifiedRender.c AgxwG17RenderSubmitLocked,
 * AgxwG17rPublish, AgxwG17rServiceSlotLocked's pending queue, the refusal
 * evidence and the TIB line) is mirrored call for call by km_* below, over
 * the production refusal core and DDI journal. Each sequence is one "boot"
 * and writes what the miniport would persist: journal.bin, registry.txt,
 * record.bin; plus present.rgba (the WSI-copy-like dispatch's output), the
 * fence report order and expect.txt for run.py.
 *
 * usage: e2e <output-directory> [bundle.bin [linux-output.rgba]]
 */
#define AGXW_G17_JOB_MODEL_ONLY 1
#include "../agx-wddm-g17-job/replay.c"
#include "agxw_agx3_refusal.h"

#include <sys/stat.h>

#define CMD_HEADER 8u
#define PAYLOAD_MAX 1024u /* AGXW_G17R_PAYLOAD_MAX */
#define CMD_MAX (CMD_HEADER + PAYLOAD_MAX + 64u)
#define KM_SUCCESS 0
#define KM_NOT_SUPPORTED ((int32_t)0xC00000BBu)     /* STATUS_NOT_SUPPORTED */
#define KM_INVALID_PARAMETER ((int32_t)0xC000000Du) /* STATUS_INVALID_PARAMETER */
#define KM_HARDWARE_ERROR ((int32_t)0xC0000186u)    /* STATUS_DEVICE_HARDWARE_ERROR */
#define KM_DEVICE_BUSY ((int32_t)0x80000011u)       /* STATUS_DEVICE_BUSY */
#define WHERE (1u | ((uint32_t)X_CTX << 8) | (0x77u << 16))
#define POLL_TICKS UINT64_C(48000) /* the miniport's 2 ms poll on the 24 MHz counter */

/* Client memory of the device VM (context 5), beside the bundle's pages. */
#define STREAM_VA UINT64_C(0x2000000000)  /* one RO page: the CDM streams Mesa wrote */
#define FILL_VA UINT64_C(0x2000100000)    /* one RW page: a fill's target */
#define PRESENT_VA UINT64_C(0x2000200000) /* 16 RW pages: the WSI-copy-like target */
#define DRIVER_RANGE_VA UINT64_C(0x1000650000) /* the job's compute storage */
#define P_FILL UINT64_C(0x10000400000)
#define P_FILL2 UINT64_C(0x10000400040)
#define P_COPY UINT64_C(0x10000400080)
#define BARRIER_STRONG UINT32_C(0x6000157c) /* flags 5 + memory flush (M5 strong tail) */
#define BARRIER_WEAK UINT32_C(0x60000160)
#define TERMINATE UINT32_C(0x40000000)

static const char *out_dir;
static uint8_t *stream_cpu, *fill_cpu, *present_cpu;
static uint64_t e2e_clock;
static const char *case_name = "setup";
static int case_failures_at;
static FILE *cases_file;

static void begin(const char *name)
{
    case_name = name;
    case_failures_at = failures;
}
static void end(const char *row)
{
    const int ok = failures == case_failures_at;
    printf("CASE %s %s | %s\n", ok ? "PASS" : "FAIL", case_name, row);
    if (cases_file != NULL)
        fprintf(cases_file, "%s %s | %s\n", ok ? "PASS" : "FAIL", case_name, row);
}

static uint64_t e2e_counter(void *c)
{
    (void)c;
    return e2e_clock;
}

/* ---- One boot of the miniport's state ------------------------------------------------- */

/* F_DROPPED (AGXW_VM_G17_FENCE_DROPPED): popped without a report (A8). */
enum { F_QUEUED = 1, F_PUBLISHED = 2, F_RETIRED = 3, F_FAULTED = 4, F_DROPPED = 5 };
#define KM_REPORTED 8192u
struct km_pending
{
    uint32_t fence, n;
    uint8_t cmd[CMD_MAX];
};
static struct
{
    char name[48];
    struct agxw_g17_ddi_journal journal;
    struct agxw_g17_refusal_ledger ledger;
    int have_record, record_pending;
    struct agxw_g17_refusal_record persisted;
    uint32_t count;
    /* AGXW_G17R_VM and the fence ring */
    int has_job, lost, inflight;
    uint32_t inflight_fence, newest_fence;
    struct km_pending pending[8];
    uint32_t head, pcount;
    uint32_t ring[64], state[64], ring_head, ring_count;
    uint32_t reported[KM_REPORTED], reported_state[KM_REPORTED], nreported;
    const struct agxw_g17_job *tib_job;
    uint32_t last_tib;
    uint32_t submits, retired;
    uint64_t ttb0, ttb1;
    /* 0.19.21.0 (N6): TimeoutPending (AgxwG17RenderTimeout), and the A9 stall
     * probe (AgxwG17rSyncOutstanding / AgxwG17rStallLocked), journaled only
     * in the boots that set stall_on. */
    int timeout_pending, stall_on, first_pass_journaled;
    /* 0.19.21.0 (O, F118): registry.txt also gets AgxwJobGenerations, the
     * bytes AgxwG17PersistJob writes (generation_count records from slot 0). */
    int persist_generations;
    uint32_t journaled_fence, stalls;
    struct agxw_g17_stall_probe stall;
    struct agxw_g17_stall_progress stall_progress[4];
    uint64_t stall_detail[4];
    /* what the cases expect the decoder to find; the last evidence accounted */
    uint32_t want_refusals, want_reason[64];
    struct agxw_g17_job_refusal last_evidence;
    FILE *expect;
} kb;

/* KeQueryInterruptTime (100 ns) from the 24 MHz E2E clock. */
static uint64_t km_now(void)
{
    return e2e_clock * 10u / 24u;
}
/* AgxwG17rSyncOutstanding: the probe follows the ring's head. */
static void km_sync(void)
{
    agxw_g17_stall_follow(&kb.stall, kb.ring_count != 0u, kb.ring_count ? kb.ring[kb.ring_head] : 0u, 1u, km_now());
}
static void ring_push(uint32_t fence, uint32_t state)
{
    const uint32_t at = (kb.ring_head + kb.ring_count++) % 64u;
    kb.ring[at] = fence, kb.state[at] = state;
    km_sync();
}
static void ring_set(uint32_t fence, uint32_t state)
{
    for (uint32_t i = 0; i < kb.ring_count; i++)
        if (kb.ring[(kb.ring_head + i) % 64u] == fence)
            kb.state[(kb.ring_head + i) % 64u] = state;
}
/* AgxwG17rNotifyHeads: only the ring's head, in submission order; a dropped
 * head is popped without a report. */
static void km_notify(void)
{
    while (kb.ring_count != 0u &&
           (kb.state[kb.ring_head] == F_RETIRED || kb.state[kb.ring_head] == F_FAULTED ||
            kb.state[kb.ring_head] == F_DROPPED))
    {
        if (kb.state[kb.ring_head] != F_DROPPED && kb.nreported < KM_REPORTED)
        {
            kb.reported[kb.nreported] = kb.ring[kb.ring_head];
            kb.reported_state[kb.nreported++] = kb.state[kb.ring_head];
        }
        kb.ring_head = (kb.ring_head + 1u) % 64u;
        kb.ring_count--;
        km_sync();
    }
}
/* AgxwG17rDropOutstanding: every QUEUED or PUBLISHED fence DROPPED (never
 * reported), every pending queue emptied. */
static void km_drop_outstanding(void)
{
    for (uint32_t i = 0; i < kb.ring_count; i++)
    {
        const uint32_t at = (kb.ring_head + i) % 64u;
        if (kb.state[at] == F_QUEUED || kb.state[at] == F_PUBLISHED)
            kb.state[at] = F_DROPPED;
    }
    kb.inflight = 0, kb.pcount = 0, kb.head = 0;
}

static void journal(uint16_t ddi, uint16_t reason, int32_t status, uint32_t where, uint64_t detail)
{
    agxw_g17_ddi_journal_record(&kb.journal, ddi, reason, status, where, detail);
    if (reason < 64u)
        kb.want_reason[reason]++;
}

/* AgxwG17rNoteEvidence + AgxwG17rPersistRefusal (the registry write succeeds offline). */
static void km_evidence(uint16_t ddi, const uint8_t *cmd, uint32_t n, uint32_t fence,
                        const struct agxw_g17_job_refusal *e)
{
    struct agxw_g17_refusal_origin o;
    struct agxw_g17_refusal_note note;
    if (e == NULL || e->status == 0)
        return;
    kb.last_evidence = *e;
    memset(&o, 0, sizeof(o));
    o.site = AGXW_G17_REFUSAL_SITE_SUBMIT;
    o.generation = kb.has_job ? job->generation : 0u;
    o.fence = fence, o.vm_slot = 1, o.ttbat_context = X_CTX, o.context_id = 0x77, o.ordinal = 1;
    o.process_ordinal = 3, o.owner_pid = 0x1234, o.interrupt_time = 1000000u + fence;
    agxw_g17_refusal_account(&kb.ledger, cmd, n > CMD_HEADER + PAYLOAD_MAX ? CMD_HEADER + PAYLOAD_MAX : n, e, &o,
                             &note);
    if (note.journal)
        journal(ddi, AGXW_G17_REASON_REFUSAL, note.status, note.where, note.detail);
    kb.count = note.count;
    if (note.captured)
    {
        memcpy(&kb.persisted, &kb.ledger.record, sizeof(kb.persisted));
        kb.have_record = 1;
    }
    kb.want_refusals++;
}

/* AgxwG17rNoteComputeRefusal. */
static void km_compute_evidence(const uint8_t *cmd, uint32_t n, uint32_t fence, uint32_t step, int32_t result,
                                int32_t status)
{
    struct agxw_g17_job_refusal e;
    const uint32_t payload = n > CMD_HEADER ? n - CMD_HEADER : 0u;
    memset(&e, 0, sizeof(e));
    agxw_g17_job_compute_evidence(kb.has_job ? job : NULL, cmd + CMD_HEADER,
                                  payload > PAYLOAD_MAX ? PAYLOAD_MAX : payload, step, result, status, &e);
    if (step == AGXW_G17_JOB_COMPUTE_STEP_FRAMING)
        e.command[3] = (uint64_t)(cmd[4] | (cmd[5] << 8)) | ((uint64_t)(cmd[6] | (cmd[7] << 8)) << 16) |
                       ((uint64_t)(cmd[2] | (cmd[3] << 8)) << 32);
    km_evidence(AGXW_G17_DDI_SUBMIT, cmd, n, fence, &e);
}

/* AgxwG17rNoteTib. */
static void km_tib(void)
{
    uint32_t tib, previous;
    if (job->inflight_generation == 0u)
        return;
    tib = (uint32_t)job->parameters.tib_blocks;
    previous = kb.tib_job == job ? kb.last_tib : 0xffffu;
    if (previous == tib)
        return;
    kb.tib_job = job, kb.last_tib = tib;
    journal(AGXW_G17_DDI_JOB_SUBMIT, AGXW_G17_REASON_TIB, 0, 1u | ((uint32_t)X_CTX << 8),
            ((uint64_t)job->inflight_generation << 32) | ((uint64_t)(previous & 0xffffu) << 16) | (tib & 0xffffu));
}

/* AgxwG17rPublish. */
static int32_t km_publish(const uint8_t *cmd, uint32_t n, uint32_t fence, int first)
{
    const int compute = cmd[0] == 1u;
    const uint32_t where = 1u | ((uint32_t)X_CTX << 8);
    int result = compute ? agxw_g17_job_submit_compute(job, cmd + CMD_HEADER, n - CMD_HEADER, fence)
                         : agxw_g17_job_submit(job, first ? NULL : cmd + CMD_HEADER,
                                               first ? 0u : n - CMD_HEADER, fence, NULL);
    if (result == 0)
    {
        kb.inflight = 1, kb.inflight_fence = fence;
        if (kb.submits++ == 0u)
        {
            kb.journaled_fence = fence; /* A9: its first service pass is journaled */
            journal(AGXW_G17_DDI_JOB_SUBMIT, AGXW_G17_REASON_OK, 0, where, ((uint64_t)job->generation << 32) | fence);
        }
        if (!compute)
            km_tib();
        return KM_SUCCESS;
    }
    if (job->faulted || boot->faulted)
    {
        kb.lost = 1;
        journal(AGXW_G17_DDI_JOB_SUBMIT, AGXW_G17_REASON_JOB_FAULTED, result, where,
                ((uint64_t)job->trace.failed_stage << 32) | fence);
        return KM_HARDWARE_ERROR;
    }
    journal(AGXW_G17_DDI_JOB_SUBMIT, compute ? AGXW_G17_REASON_COMPUTE_REFUSED : AGXW_G17_REASON_JOB_SUBMIT_REFUSED,
            result, where, ((uint64_t)job->generation << 32) | fence);
    km_evidence(AGXW_G17_DDI_JOB_SUBMIT, cmd, n, fence, &job->refusal);
    return compute && result == AGXW_G17_JOB_ERR_UNSUPPORTED ? KM_NOT_SUPPORTED : KM_INVALID_PARAMETER;
}

/* AgxwG17RenderSubmitLocked, from the header on (the VM is published, no shadow). */
static int32_t km_submit(const uint8_t *cmd, uint32_t n, uint32_t fence)
{
    uint16_t type, size, vdm, cdm;
    int first = 0, compute, r;
    int32_t s;
    if (kb.lost)
    {
        journal(AGXW_G17_DDI_SUBMIT, AGXW_G17_REASON_LOST, KM_HARDWARE_ERROR, WHERE, fence);
        return KM_HARDWARE_ERROR;
    }
    if (n < CMD_HEADER)
    {
        journal(AGXW_G17_DDI_SUBMIT, AGXW_G17_REASON_CMD_HEADER, KM_INVALID_PARAMETER, WHERE, n);
        return KM_INVALID_PARAMETER;
    }
    type = (uint16_t)(cmd[0] | (cmd[1] << 8)), size = (uint16_t)(cmd[2] | (cmd[3] << 8));
    vdm = (uint16_t)(cmd[4] | (cmd[5] << 8)), cdm = (uint16_t)(cmd[6] | (cmd[7] << 8));
    if (type != 0u && type != 1u)
    {
        journal(AGXW_G17_DDI_SUBMIT, AGXW_G17_REASON_CMD_TYPE, KM_NOT_SUPPORTED, WHERE, type | ((uint64_t)size << 16));
        return KM_NOT_SUPPORTED;
    }
    compute = type == 1u;
    if (agxw_g17_single_command_barriers(vdm, cdm) != 0 || size == 0u || size > PAYLOAD_MAX ||
        CMD_HEADER + size != n)
    {
        journal(AGXW_G17_DDI_SUBMIT, AGXW_G17_REASON_CMD_HEADER, KM_INVALID_PARAMETER, WHERE,
                size | ((uint64_t)vdm << 16) | ((uint64_t)cdm << 32) | ((uint64_t)n << 48));
        if (compute)
            km_compute_evidence(cmd, n, fence, AGXW_G17_JOB_COMPUTE_STEP_FRAMING, AGXW_G17_JOB_ERR_TRANSLATE,
                                agxw_g17_single_command_barriers(vdm, cdm) != 0
                                    ? AGXW_G17_TRANSLATE_BARRIER_FUTURE
                                    : AGXW_G17_JOB_COMPUTE_FRAMING_SIZE);
        return KM_INVALID_PARAMETER;
    }
    if (kb.ring_count >= 64u || kb.pcount >= 8u)
    {
        journal(AGXW_G17_DDI_SUBMIT, AGXW_G17_REASON_QUEUE_FULL, KM_DEVICE_BUSY, WHERE, kb.ring_count);
        return KM_DEVICE_BUSY;
    }
    if (fence <= kb.newest_fence)
    {
        journal(AGXW_G17_DDI_SUBMIT, AGXW_G17_REASON_FENCE_REFUSED, AGXW_G17_FENCE_REPEATED, WHERE,
                ((uint64_t)kb.newest_fence << 32) | fence);
        return KM_INVALID_PARAMETER;
    }
    if (!kb.has_job)
    {
        struct agxw_g17_job_vm vm = {&dev_mapper, X_CTX, kb.ttb0, kb.ttb1};
#ifdef AGXW_G17_LEGACY_RENDER_FIRST
        /* Only the historical 0.19.20.0 ring-cap replay: that source has no
         * cold-compute API and required render-first ownership. */
        if (compute)
            return KM_DEVICE_BUSY;
        r = agxw_g17_job_open(job, boot, &job_ops, jm.gfx, &vm, cmd + CMD_HEADER, size);
#else
        if (compute)
            (void)agxw_g17_boot_publish_context(boot, X_CTX, kb.ttb0, kb.ttb1);
        r = compute ? agxw_g17_job_open_compute(job, boot, &job_ops, jm.gfx, &vm, cmd + CMD_HEADER, size)
                    : agxw_g17_job_open(job, boot, &job_ops, jm.gfx, &vm, cmd + CMD_HEADER, size);
#endif
        if (r == 0 && !compute)
            r = agxw_g17_boot_publish_context(boot, X_CTX, kb.ttb0, kb.ttb1); /* the VM's owner */
        if (r != 0)
        {
            journal(AGXW_G17_DDI_JOB_OPEN, AGXW_G17_REASON_JOB_OPEN_FAILED, r, WHERE, job->trace.failed_stage);
            return KM_INVALID_PARAMETER;
        }
        kb.has_job = 1, first = 1;
        journal(AGXW_G17_DDI_JOB_OPEN, AGXW_G17_REASON_OK, 0, WHERE, job->trace.allocations);
    }
    if (compute)
    {
        r = agxw_g17_job_check_compute(job, cmd + CMD_HEADER, size);
        if (r != 0)
        {
            journal(AGXW_G17_DDI_SUBMIT, AGXW_G17_REASON_COMPUTE_REFUSED, r, WHERE,
                    ((uint64_t)job->generation << 32) | fence);
            km_evidence(AGXW_G17_DDI_SUBMIT, cmd, n, fence, &job->refusal);
            return r == AGXW_G17_JOB_ERR_UNSUPPORTED ? KM_NOT_SUPPORTED : KM_INVALID_PARAMETER;
        }
    }
    kb.newest_fence = fence;
    if (kb.inflight || kb.pcount != 0u)
    {
        struct km_pending *p = &kb.pending[(kb.head + kb.pcount) % 8u];
        p->fence = fence, p->n = n;
        memcpy(p->cmd, cmd, n);
        kb.pcount++;
        ring_push(fence, F_QUEUED);
        return KM_SUCCESS;
    }
    s = km_publish(cmd, n, fence, first);
    if (s != KM_SUCCESS)
        return s;
    ring_push(fence, F_PUBLISHED);
    return KM_SUCCESS;
}

/* AgxwG17rServiceSlotLocked. */
static int km_service(void)
{
    uint64_t tag = 0;
    int r;
    if (!kb.inflight)
        return 0;
    r = agxw_g17_job_service(job, &tag);
    agxw_g17_stall_serviced(&kb.stall, 1u, kb.inflight_fence, r);
    if (r == AGXW_G17_JOB_SERVICE_PENDING)
        return 0;
    kb.inflight = 0;
    if (r < 0)
    {
        journal(AGXW_G17_DDI_SERVICE, AGXW_G17_REASON_JOB_FAULTED, r, 1u | ((uint32_t)X_CTX << 8),
                ((uint64_t)job->trace.failed_stage << 32) | kb.inflight_fence);
        ring_set(kb.inflight_fence, F_FAULTED); /* reported; everything else dropped */
        km_drop_outstanding();
        kb.lost = 1;
        return r;
    }
    if (tag != kb.inflight_fence)
        journal(AGXW_G17_DDI_SERVICE, AGXW_G17_REASON_ARGUMENT, r, 1u | ((uint32_t)X_CTX << 8),
                (tag << 32) | kb.inflight_fence);
    ring_set(kb.inflight_fence, F_RETIRED);
    if (kb.retired++ == 0u)
        journal(AGXW_G17_DDI_SERVICE, AGXW_G17_REASON_OK, 0, 1u | ((uint32_t)X_CTX << 8),
                ((uint64_t)job->generation << 32) | kb.inflight_fence);
    while (kb.pcount != 0u && !kb.inflight)
    {
        struct km_pending *p = &kb.pending[kb.head];
        int32_t s;
        kb.head = (kb.head + 1u) % 8u;
        kb.pcount--;
        s = km_publish(p->cmd, p->n, p->fence, 0);
        if (s == KM_SUCCESS)
        {
            ring_set(p->fence, F_PUBLISHED);
            continue;
        }
        ring_set(p->fence, F_FAULTED); /* terminal, as in the miniport */
        km_drop_outstanding();
        kb.lost = 1;
        return AGXW_G17_JOB_ERR_STATE;
    }
    return 0;
}

/* AgxwG17rStallLocked (A9), after a service pass that did not lose the
 * adapter: the first pass after the journaled JOB_SUBMIT, then one STALL per
 * threshold with the job's progress. Journaled only where stall_on is set. */
static void km_stall(void)
{
    struct agxw_g17_stall_progress progress;
    uint32_t crossed, elapsed = 0, where;
    if (!kb.stall.armed || kb.stall.slot == 0u)
        return;
    crossed = agxw_g17_stall_pass(&kb.stall, km_now(), &elapsed);
    if (!kb.stall_on)
        return;
    where = 1u | ((uint32_t)X_CTX << 8) | ((kb.stall.fence & 0xffffu) << 16);
    if (!kb.first_pass_journaled && kb.submits != 0u && kb.journaled_fence == kb.stall.fence)
    {
        kb.first_pass_journaled = 1;
        agxw_g17_job_stall_progress(job, 0, &progress);
        journal(AGXW_G17_DDI_SERVICE, AGXW_G17_REASON_OK, agxw_g17_ddi_stall_status(&kb.stall, elapsed), where,
                agxw_g17_ddi_stall_detail(&progress));
    }
    if (crossed == 0u)
        return;
    agxw_g17_job_stall_progress(job, 1, &progress);
    journal(AGXW_G17_DDI_SERVICE, AGXW_G17_REASON_STALL, agxw_g17_ddi_stall_status(&kb.stall, elapsed), where,
            agxw_g17_ddi_stall_detail(&progress));
    if (kb.stalls < 4u)
        kb.stall_progress[kb.stalls] = progress, kb.stall_detail[kb.stalls] = agxw_g17_ddi_stall_detail(&progress);
    kb.stalls++;
}

/* AgxwG17RenderTimeout: ResetFromTimeout (restart 0) or RestartFromTimeout
 * (1). No lock; only the flag and the line; the next service pass acts. */
static void km_timeout(int restart)
{
    if (!restart && !kb.lost)
        kb.timeout_pending = 1;
    journal(restart ? AGXW_G17_DDI_RESTART : AGXW_G17_DDI_RESET, AGXW_G17_REASON_TIMEOUT, 0, 0,
            (uint64_t)kb.ring_count | ((uint64_t)kb.lost << 32));
}

/* AgxwG17rTakeTimeoutLocked (the TDR branch of AgxwG17rServiceLocked): no G17
 * recovery. Stop both firmware CPUs, keep everything, report nothing further.
 * Returns 1 when it consumed a pending TDR. */
static int km_take_timeout(void)
{
    if (!kb.timeout_pending)
        return 0;
    kb.timeout_pending = 0;
    if (boot->running && !boot->faulted)
        agxw_g17_boot_fault(boot, AGXW_G17_JOB_ERR_TIMEOUT, 0x544452u /* 'TDR' */);
    km_drop_outstanding();
    kb.lost = 1; /* AgxwG17rLose(St, NULL, ERR_TIMEOUT) */
    return 1;
}

/* AgxwG17rServiceLocked: the TDR first, then the slot, then the A9 probe. */
static int km_service_locked(void)
{
    int r = 0;
    if (km_take_timeout())
        return AGXW_G17_JOB_ERR_TIMEOUT;
    if (kb.lost)
        return 0;
    if (kb.inflight && (r = km_service()) < 0)
        return r;
    km_stall();
    return r;
}

/* AgxwG17RenderService: the locked pass, then the reports. */
static int km_poll(void)
{
    const int r = km_service_locked();
    km_notify();
    return r;
}

/* AgxwG17rWaitIdleLocked (DestroyDevice, fix 3): service this slot until it
 * is idle or the bound runs out, 1 ms per step. A pending TDR is consumed
 * first (AgxwG17rTakeTimeoutLocked, N6 F110). */
static int km_wait_idle(uint32_t ms)
{
    const uint64_t start = e2e_clock;
    for (;;)
    {
        if (!kb.inflight && kb.pcount == 0u)
            return 1;
        if (km_take_timeout() || kb.lost || !kb.has_job || km_service() < 0)
            return 0;
        if (!kb.inflight && kb.pcount == 0u)
            return 1;
        if (e2e_clock - start >= (uint64_t)ms * 24000u)
            return 0;
        e2e_clock += 24000u;
        agxw_g17_boot_sleep(boot, 1000);
    }
}

/* The 2 ms poll until nothing is in flight or queued (bounded). */
static int km_run(uint32_t max_polls)
{
    int r = 0;
    for (uint32_t i = 0; i < max_polls; i++)
    {
        r = km_poll();
        if (r < 0 || (!kb.inflight && kb.pcount == 0u))
            return r;
        e2e_clock += POLL_TICKS;
        agxw_g17_boot_sleep(boot, 1000);
    }
    return 1; /* still busy */
}

static void hexline(FILE *f, const char *name, char kind, const uint8_t *p, size_t n)
{
    fprintf(f, "%s=%c:", name, kind);
    for (size_t i = 0; i < n; i++)
        fprintf(f, "%02x", p[i]);
    fprintf(f, "\n");
}

/* ---- Client memory and commands ------------------------------------------------------- */

static int map_client(uint64_t va, uint32_t pages, int rw, uint8_t **cpu)
{
    static const struct ntasi_agx_uat_prot ro = {1, 2, 0, 0, 2, 0, 1}, wr = {1, 2, 1, 0, 2, 0, 1};
    static uint64_t list[16];
    struct agxw_g17_job_memory m;
    if (pages > 16u || job_allocate(&jm, AGXW_G17_JOB_MEM_BUNDLE, (uint64_t)pages * PAGE, &m) != 0)
        return -1;
    memset(m.cpu, 0, (size_t)pages * PAGE);
    for (uint32_t i = 0; i < pages; i++)
        list[i] = m.physical + (uint64_t)i * PAGE;
    *cpu = m.cpu;
    return agxw_kernel_uat_map_pages(&dev_mapper, va, list, pages, rw ? &wr : &ro, dev_journal, 64);
}

static void launch(uint32_t w[10], uint64_t pipeline)
{
    w[0] = 0x00000ff0u; /* template word 0 (Launch, Direct) */
    w[1] = (uint32_t)(((pipeline >> 38) & 0x3ffu) << 22) | 0x18u;
    w[2] = (uint32_t)(pipeline >> 6);
    w[3] = 0x40000000u | (uint32_t)((pipeline >> 40) & 0xffu);
    w[4] = 64u, w[5] = 1u, w[6] = 1u; /* global */
    w[7] = 64u, w[8] = 1u, w[9] = 1u; /* local */
}
/* Writes `n` words at stream slot `slot` (0x100 bytes each); returns the VA. */
static uint64_t stream(uint32_t slot, const uint32_t *w, uint32_t n)
{
    for (uint32_t i = 0; i < n; i++)
        memcpy(stream_cpu + slot * 0x100u + i * 4u, &w[i], 4);
    return STREAM_VA + slot * 0x100u;
}
static uint64_t one_dispatch(uint32_t slot, uint64_t pipeline, uint32_t barrier)
{
    uint32_t w[12];
    launch(w, pipeline);
    w[10] = barrier, w[11] = TERMINATE;
    return stream(slot, w, 12);
}

/* One drm_asahi COMPUTE command: header + the 128-byte payload Mesa sends. */
static uint32_t compute_cmd(uint8_t *cmd, uint64_t base, uint64_t end, uint32_t length, uint16_t vdm,
                            uint16_t cdm)
{
    memset(cmd, 0, CMD_MAX);
    cmd[0] = 1u;
    cmd[2] = (uint8_t)length, cmd[3] = (uint8_t)(length >> 8);
    cmd[4] = (uint8_t)vdm, cmd[5] = (uint8_t)(vdm >> 8), cmd[6] = (uint8_t)cdm, cmd[7] = (uint8_t)(cdm >> 8);
    memcpy(cmd + CMD_HEADER + 0x08, &base, 8);
    memcpy(cmd + CMD_HEADER + 0x10, &end, 8);
    return CMD_HEADER + length;
}
static uint32_t render_cmd(uint8_t *cmd, uint8_t sample_size)
{
    struct agxw_g17_uapi_cmd_render c;
    triangle_uapi(&c);
    c.base.sample_size_B = sample_size;
    memset(cmd, 0, CMD_MAX);
    cmd[2] = (uint8_t)sizeof(c), cmd[3] = (uint8_t)(sizeof(c) >> 8);
    cmd[4] = cmd[5] = cmd[6] = cmd[7] = 0xff;
    memcpy(cmd + CMD_HEADER, &c, sizeof(c));
    return CMD_HEADER + (uint32_t)sizeof(c);
}
static void effect(uint64_t pipeline, int copy, uint64_t dst, uint64_t src, uint64_t bytes, uint32_t value)
{
    struct xeffect *e = &jm.effects[jm.effect_count++];
    e->pipeline = pipeline, e->copy = copy, e->dst = dst, e->src = src, e->bytes = bytes, e->value = value;
}

/* ---- Boots -------------------------------------------------------------------------------- */

static void boot_begin(const char *name, struct jknobs k)
{
    char path[1200];
    uint8_t *unused;
    memset(&kb, 0, sizeof(kb));
    snprintf(kb.name, sizeof(kb.name), "%s", name);
    agxw_g17_ddi_journal_init(&kb.journal);
    agxw_g17_refusal_ledger_init(&kb.ledger);
    kb.last_tib = 0xffffu;
    journal(AGXW_G17_DDI_START, AGXW_G17_REASON_OK, 0, 0, 14u | (UINT64_C(16) << 16));
    check(start(&k, NULL) == 0 && boot->running && device_vm(&kb.ttb0, &kb.ttb1, 0, 0) == 0 &&
              map_client(STREAM_VA, 1, 0, &stream_cpu) == 0 && map_client(FILL_VA, 1, 1, &fill_cpu) == 0 &&
              map_client(PRESENT_VA, 16, 1, &present_cpu) == 0,
          "%s: startup RUNNING; the bundle's pages, a stream page (RO), a fill page and a 256 KiB present "
          "buffer (RW) mapped in the device VM",
          name);
    (void)unused;
    boot->ops.counter = e2e_counter; /* the 24 MHz counter, advanced by the 2 ms poll */
    e2e_clock = UINT64_C(24000000);
    snprintf(path, sizeof(path), "%s/%s", out_dir, name);
    mkdir(path, 0755);
    snprintf(path, sizeof(path), "%s/%s/expect.txt", out_dir, name);
    kb.expect = fopen(path, "w");
}

static void boot_end(void)
{
    char path[1200];
    FILE *f;
    snprintf(path, sizeof(path), "%s/%s/journal.bin", out_dir, kb.name);
    if ((f = fopen(path, "wb")) != NULL)
        fwrite(&kb.journal, 1, sizeof(kb.journal), f), fclose(f);
    snprintf(path, sizeof(path), "%s/%s/registry.txt", out_dir, kb.name);
    if ((f = fopen(path, "w")) != NULL)
    {
        uint8_t le4[4] = {(uint8_t)kb.count, (uint8_t)(kb.count >> 8), (uint8_t)(kb.count >> 16),
                          (uint8_t)(kb.count >> 24)};
        if (kb.have_record)
            hexline(f, "AgxwRefusalRecord", 'b', (const uint8_t *)&kb.persisted, sizeof(kb.persisted));
        hexline(f, "AgxwRefusalCount", 'd', le4, 4);
        if (kb.persist_generations && job->generation_count != 0u)
            hexline(f, "AgxwJobGenerations", 'b', (const uint8_t *)job->generations,
                    job->generation_count * sizeof(job->generations[0]));
        fclose(f);
    }
    if (kb.persist_generations && job->generation_count != 0u)
    {
        snprintf(path, sizeof(path), "%s/%s/generations.bin", out_dir, kb.name);
        if ((f = fopen(path, "wb")) != NULL)
            fwrite(job->generations, sizeof(job->generations[0]), job->generation_count, f), fclose(f);
    }
    if (kb.have_record)
    {
        snprintf(path, sizeof(path), "%s/%s/record.bin", out_dir, kb.name);
        if ((f = fopen(path, "wb")) != NULL)
            fwrite(&kb.persisted, 1, sizeof(kb.persisted), f), fclose(f);
    }
    fprintf(kb.expect, "refusals=%u\nrecord=%d\njournal_total=%u\n", kb.count, kb.have_record, kb.journal.total);
    for (uint32_t r = 0; r < 64u; r++)
        if (kb.want_reason[r])
            fprintf(kb.expect, "reason.%u=%u\n", r, kb.want_reason[r]);
    fprintf(kb.expect, "reported=");
    for (uint32_t i = 0; i < kb.nreported; i++)
        fprintf(kb.expect, "%s%u:%s", i ? "," : "", kb.reported[i],
                kb.reported_state[i] == F_RETIRED ? "retired" : "faulted");
    fprintf(kb.expect, "\n");
    fclose(kb.expect);
    jm.running = 0;
}

/* ---- Shared checks ----------------------------------------------------------------------- */

static uint8_t objects_before[XC_OBJECTS][XC_MAX];
static int objects_now_equal(void)
{
    static uint8_t now[XC_OBJECTS][XC_MAX];
    if (!job->compute_owner)
        return 1;
    for (int i = 0; i < XC_OBJECTS; i++)
        if (xread(0, xc_va[i], now[i], xc_bytes[i]) != 0 || memcmp(now[i], objects_before[i], xc_bytes[i]) != 0)
            return 0;
    return 1;
}
static void objects_snapshot(void)
{
    if (job->compute_owner)
        for (int i = 0; i < XC_OBJECTS; i++)
            xread(0, xc_va[i], objects_before[i], xc_bytes[i]);
}

/* A refusal at SubmitCommandVirtual: the status, nothing written or rung, the
 * evidence (job->refusal or the miniport's) and the session alive. */
static void refused_at_submit(const char *what, const uint8_t *cmd, uint32_t n, uint32_t fence, int32_t want_status,
                              uint32_t want_step, int32_t want_translate, int has_evidence)
{
    const int doorbells = jm.doorbells, cdoorbells = jm.compute_doorbells;
    const uint32_t outer = job->outer_head, gen = job->generation, cgen = job->compute_generation,
                   refusals = kb.count, failed = job->trace.failed_stage;
    const uint64_t signalled = boot->signalled[0];
    int32_t s;
    objects_snapshot();
    s = km_submit(cmd, n, fence);
    check(s == want_status && jm.doorbells == doorbells && jm.compute_doorbells == cdoorbells &&
              job->outer_head == outer && job->generation == gen && job->compute_generation == cgen &&
              job->trace.failed_stage == failed && !job->faulted && !boot->faulted && !kb.lost &&
              job->inflight_generation == 0u && boot->signalled[0] == signalled && objects_now_equal(),
          "%s: refused 0x%08x at the submit; no doorbell, outer head %u, generations %u/%u, the queue-12 objects "
          "and the stamp flags unchanged; session alive (got 0x%08x)",
          what, (uint32_t)want_status, outer, gen, cgen, (uint32_t)s);
    if (has_evidence)
    {
        const struct agxw_g17_refusal_record *rec = &kb.ledger.record;
        const struct agxw_g17_job_refusal *e = &kb.last_evidence;
        check(kb.count == refusals + 1u, "%s: the boot's refusal count %u -> %u (F77)", what, refusals, kb.count);
        check(e->job_check == AGXW_G17_JOB_CHECK_COMPUTE && e->detail.step == want_step &&
                  e->translate_status == want_translate &&
                  e->status == (want_status == KM_NOT_SUPPORTED ? AGXW_G17_JOB_ERR_UNSUPPORTED
                                                                : AGXW_G17_JOB_ERR_TRANSLATE),
              "%s: the evidence names step %u, status 0x%x, the job result of its class (got step %u, 0x%x, %d)",
              what, want_step, (uint32_t)want_translate, e->detail.step, (uint32_t)e->translate_status, e->status);
        if (refusals == 0u)
            check(kb.have_record && rec->job_check == AGXW_G17_JOB_CHECK_COMPUTE && rec->step == want_step &&
                      rec->translate_status == want_translate && rec->fence == fence &&
                      rec->command_bytes == n,
                  "%s: the boot's first refusal is the persisted record: job_check 6, step %u, status 0x%x, fence "
                  "%u, all %u command bytes hashed (got step %u status 0x%x)",
                  what, want_step, (uint32_t)want_translate, fence, n, rec->step, (uint32_t)rec->translate_status);
    }
}

static void expect_evidence(const char *what, uint32_t step, int32_t status, int result)
{
    const struct agxw_g17_job_refusal *e = &job->refusal;
    check(e->status == result && e->translate_status == status && e->detail.step == step &&
              e->job_check == AGXW_G17_JOB_CHECK_COMPUTE && e->compared == 0u && e->mismatch == 0u,
          "%s: job->refusal: result %d, step %u, status 0x%x, job_check 6 (got %d, %u, 0x%x, %u)", what, result, step,
          (uint32_t)status, e->status, e->detail.step, (uint32_t)e->translate_status, e->job_check);
}

/* A compute that must retire: the fence order, the doorbells and the model. */
static void compute_ok(const char *what, uint8_t *cmd, uint32_t n, uint32_t fence, uint64_t base, uint64_t end)
{
    const int install = !job->compute_installed;
    const uint32_t cgen = job->compute_generation, outer = job->outer_head;
    const int cdoorbells = jm.compute_doorbells, objects_ok = jm.compute_objects_ok;
    int32_t s;
    int r;
    jm.compute_base = base, jm.compute_end = end;
    s = km_submit(cmd, n, fence);
    r = km_run(20000);
    check(s == KM_SUCCESS && r == 0 && !kb.lost && job->compute_generation == cgen + 1u &&
              job->outer_head == (outer + (install ? 2u : 1u)) % 256u &&
              jm.compute_doorbells == cdoorbells + (install ? 2 : 1) &&
              jm.compute_objects_ok == objects_ok + 1 && kb.nreported != 0u &&
              kb.reported[kb.nreported - 1u] == fence && kb.reported_state[kb.nreported - 1u] == F_RETIRED &&
              job->trace.stage == AGXW_G17_JOB_STAGE_COMPUTE_DONE && m.violations == 0,
          "%s: compute generation %u retired and reported (fence %u): %s, outer head %u -> %u, the model's "
          "byte-for-byte object check and stream shape passed, no violation (got s 0x%08x r %d, %d violations)",
          what, cgen + 1u, fence, install ? "install then dispatch, two doorbells" : "one dispatch doorbell", outer,
          job->outer_head, (uint32_t)s, r, m.violations);
}

static int render_ok(const char *what, uint8_t sample, uint32_t fence)
{
    static uint8_t cmd[CMD_MAX];
    const uint32_t n = render_cmd(cmd, sample), gen = job->generation;
    int32_t s;
    /* The model's stage-1 expectations: the tib this shape encodes (the cube's
     * sample_size_B 8 is tib 4), and no 0xa5 refill on the WDDM path (item 77). */
    jm.tib = sample == 8u ? 4u : 0u;
    jm.no_refill = kb.has_job && gen >= 1u;
    s = km_submit(cmd, n, fence);
    int r = km_run(400000);
    const int ok = s == KM_SUCCESS && r == 0 && job->generation == gen + 1u && !kb.lost && m.violations == 0 &&
                   kb.reported[kb.nreported - 1u] == fence;
    check(ok, "%s: render generation %u (sample_size_B %u) retired and reported (fence %u; got s 0x%08x r %d)", what,
          gen + 1u, sample, fence, (uint32_t)s, r);
    return ok;
}

/* ---- Sequences ------------------------------------------------------------------------------- */

static uint32_t fence;

/* A: the WSI-copy-like and fill shapes after a render; compute before render;
 * compute, render, compute in fence order; barriers 0 and NONE; flush-only;
 * the TIB lines. */
static void sequence_render_compute(void)
{
    static uint8_t cmd[CMD_MAX], cmd2[CMD_MAX], cmd3[CMD_MAX];
    struct jknobs k = {0};
    uint64_t fill = 0, copy = 0, fill2 = 0, flush = 0, sstt = 0;
    uint8_t digest[32], want[32];
    uint32_t n, n2, n3, before;
    int32_t s;

    boot_begin("boot-a-render-compute", k);
    fill = one_dispatch(0, P_FILL, BARRIER_STRONG);
    copy = one_dispatch(1, P_COPY, BARRIER_WEAK);
    fill2 = one_dispatch(2, P_FILL2, BARRIER_STRONG);
    {
        const uint32_t w[2] = {BARRIER_STRONG, TERMINATE}, x[2] = {0x60024102u, TERMINATE};
        flush = stream(3, w, 2);
        sstt = stream(4, x, 2);
    }
    effect(P_FILL, 0, FILL_VA, 0, PAGE, 0x11223344u);
    effect(P_FILL2, 0, FILL_VA, 0, PAGE, 0x55667788u);
    effect(P_COPY, 1, PRESENT_VA, X_PIXELS, AGXW_G17_TRIANGLE_BYTES, 0);

    begin("render_generation_1");
    render_ok("render gen 1 (triangle)", 0, ++fence);
    end("the job opens from the first render; generation 1 retires");

    begin("render_then_compute_fill");
    memset(fill_cpu, 0, PAGE);
    n = compute_cmd(cmd, fill, fill + 48u, 128u, 0xffffu, 0xffffu);
    compute_ok("fill", cmd, n, ++fence, fill, fill + 48u);
    {
        uint32_t v = 0;
        int all = 1;
        for (uint32_t o = 0; o < PAGE; o += 4u)
            memcpy(&v, fill_cpu + o, 4), all &= v == 0x11223344u;
        check(all && jm.effects_run == 1 && job->compute_installed && job->compute_owner &&
                  (boot->signalled[0] & 0x1c00u) == 0x1c00u,
              "fill: the dispatch's 16 KiB target holds 0x11223344 at retirement; queue 12 installed; stamp flags "
              "hold render's 0xc00 and compute's bit 12 (F97, F99)");
    }
    end("F68, F86-F99: render then the fill shape (48-byte one-dispatch stream, strong barrier)");

    begin("render_then_compute_wsi_copy");
    memset(present_cpu, 0, AGXW_G17_TRIANGLE_BYTES);
    n = compute_cmd(cmd, copy, copy + 48u, 128u, 0, 0);
    compute_ok("WSI copy", cmd, n, ++fence, copy, copy + 48u);
    agxw_g17_sha256(present_cpu, AGXW_G17_TRIANGLE_BYTES, digest);
    agxw_g17_sha256(jm.pixels, AGXW_G17_TRIANGLE_BYTES, want);
    check(!memcmp(digest, want, 32) && jm.effects_run == 2,
          "WSI copy: the present buffer is the rendered image, byte for byte (SHA-256 equal to the render "
          "target's)");
    {
        char path[1200];
        FILE *f;
        snprintf(path, sizeof(path), "%s/%s/present.rgba", out_dir, kb.name);
        if ((f = fopen(path, "wb")) != NULL)
            fwrite(present_cpu, 1, AGXW_G17_TRIANGLE_BYTES, f), fclose(f);
        snprintf(path, sizeof(path), "%s/%s/fill.bin", out_dir, kb.name);
        if ((f = fopen(path, "wb")) != NULL)
            fwrite(fill_cpu, 1, PAGE, f), fclose(f);
    }
    end("F68: render then the WSI-copy-like shape (weak barrier, barriers 0/0 in the header)");

    begin("compute_render_compute_order");
    {
        const uint32_t f1 = ++fence, f2 = ++fence, f3 = ++fence, cgen = job->compute_generation,
                       rgen = job->generation, reported = kb.nreported;
        const int shift = (int)jm.outer_shift;
        n = compute_cmd(cmd, fill2, fill2 + 48u, 128u, 0xffffu, 0xffffu);
        n2 = render_cmd(cmd2, 8); /* the cube: tib 4 */
        jm.tib = 4u, jm.no_refill = 1;
        n3 = compute_cmd(cmd3, copy, copy + 48u, 128u, 0xffffu, 0);
        jm.stream_base[(cgen + 1u) % 64u] = fill2, jm.stream_end[(cgen + 1u) % 64u] = fill2 + 48u;
        jm.stream_base[(cgen + 2u) % 64u] = copy, jm.stream_end[(cgen + 2u) % 64u] = copy + 48u;
        s = km_submit(cmd, n, f1);
        check(s == KM_SUCCESS && kb.inflight && km_submit(cmd2, n2, f2) == KM_SUCCESS &&
                  km_submit(cmd3, n3, f3) == KM_SUCCESS && kb.pcount == 2u,
              "order: compute %u publishes; render %u and compute %u queue behind it (F72-F74)", f1, f2, f3);
        for (int i = 0; i < 40000 && (kb.inflight || kb.pcount); i++)
        {
            if (km_service() < 0)
                break;
            km_notify();
            e2e_clock += POLL_TICKS;
            agxw_g17_boot_sleep(boot, 1000);
        }
        km_notify();
        check(!kb.lost && kb.nreported == reported + 3u && kb.reported[reported] == f1 &&
                  kb.reported[reported + 1u] == f2 && kb.reported[reported + 2u] == f3 &&
                  kb.reported_state[reported] == F_RETIRED && kb.reported_state[reported + 1u] == F_RETIRED &&
                  kb.reported_state[reported + 2u] == F_RETIRED && job->compute_generation == cgen + 2u &&
                  job->generation == rgen + 1u && (int)jm.outer_shift == shift + 2 && m.violations == 0 &&
                  job->parameters.tib_blocks == 4u,
              "order: fences %u, %u, %u retired and reported in submission order; compute generations %u, %u "
              "around render generation %u (cube, tib 4), whose doorbell found its records two compute records "
              "further on the shared ring (F95, F101-F103; %d violations)",
              f1, f2, f3, cgen + 1u, cgen + 2u, rgen + 1u, m.violations);
    }
    end("F72-F74, F95, F101-F103: compute, render, compute in fence order");

    begin("tib_journal_lines");
    before = kb.want_reason[AGXW_G17_REASON_TIB];
    render_ok("triangle after the cube", 0, ++fence);
    render_ok("triangle again", 0, ++fence);
    render_ok("cube", 8, ++fence);
    check(kb.want_reason[AGXW_G17_REASON_TIB] == before + 2u && kb.last_tib == 4u,
          "TIB lines: one for 4 -> 0 and one for 0 -> 4; none for a repeated tib (F107; %u lines in all)",
          kb.want_reason[AGXW_G17_REASON_TIB]);
    end("F107: the per-generation tib line (generation 1, 0 -> 4, 4 -> 0, 0 -> 4)");

    begin("barrier_zero");
    n = compute_cmd(cmd, fill, fill + 48u, 128u, 0, 0);
    compute_ok("barriers 0/0", cmd, n, ++fence, fill, fill + 48u);
    end("F70: header barriers vdm 0, cdm 0 admitted");

    begin("barrier_none");
    n = compute_cmd(cmd, fill, fill + 48u, 128u, 0xffffu, 0xffffu);
    compute_ok("barriers NONE/NONE", cmd, n, ++fence, fill, fill + 48u);
    end("F70: header barriers NONE admitted");

    begin("stream_flush_only_ok");
    before = (uint32_t)jm.effects_run;
    n = compute_cmd(cmd, flush, flush + 8u, 128u, 0xffffu, 0xffffu);
    compute_ok("flush-only", cmd, n, ++fence, flush, flush + 8u);
    n = compute_cmd(cmd, sstt, sstt + 8u, 128u, 0xffffu, 0xffffu);
    compute_ok("SSTT flush-invalidate", cmd, n, ++fence, sstt, sstt + 8u);
    check((uint32_t)jm.effects_run == before, "flush-only: no dispatch effect");
    end("N2: the 8-byte flush-only shapes (barrier or SSTT flush) admitted, as Linux admits them by length");
    boot_end();
}

/* B: every compute refusal, synchronous, with evidence; the session continues. */
static void sequence_refusals(void)
{
    static uint8_t cmd[CMD_MAX], rcmd[CMD_MAX];
    struct jknobs k = {0};
    uint64_t fill, link, indirect_link, unknown, returns, noterm, indirect, two;
    uint32_t w[24], n;
    int32_t s;

    boot_begin("boot-b-refusals", k);
    fill = one_dispatch(0, P_FILL, BARRIER_STRONG);
    effect(P_FILL, 0, FILL_VA, 0, PAGE, 0x0badf00du);
    launch(w, P_FILL), w[10] = 0x20000020u /* STREAM_LINK, target hi 0x20 */, w[11] = TERMINATE;
    link = stream(1, w, 12);
    /* An indirect launch (mode bit 28) whose 24-byte record leaves room for a link. */
    launch(w, P_FILL), w[0] |= 0x10000000u, w[4] = 0, w[5] = 0x40000;
    w[6] = BARRIER_WEAK, w[7] = 0x20000020u, w[8] = 0x1000u, w[9] = 0xa0000000u, w[10] = BARRIER_WEAK;
    w[11] = TERMINATE;
    indirect_link = stream(2, w, 12);
    launch(w, P_FILL), w[10] = 0x80000000u /* block type 4 */, w[11] = TERMINATE;
    unknown = stream(3, w, 12);
    launch(w, P_FILL), w[10] = 0x68000160u /* barrier with Returns */, w[11] = TERMINATE;
    returns = stream(4, w, 12);
    launch(w, P_FILL), w[10] = BARRIER_WEAK, w[11] = 0;
    noterm = stream(5, w, 12);
    launch(w, P_FILL), w[0] |= 0x10000000u, w[4] = 0, w[5] = 0x40000, w[6] = BARRIER_WEAK, w[7] = TERMINATE;
    indirect = stream(6, w, 8);
    launch(w, P_FILL), w[10] = BARRIER_WEAK;
    launch(w + 11, P_FILL), w[21] = BARRIER_STRONG, w[22] = TERMINATE;
    two = stream(7, w, 23);

    render_ok("render gen 1", 0, ++fence);
    begin("refusals_after_install");
    n = compute_cmd(cmd, fill, fill + 48u, 128u, 0xffffu, 0xffffu);
    compute_ok("fill (installs queue 12)", cmd, n, ++fence, fill, fill + 48u);
    end("queue 12 installed before the refusals, so they can be shown to write nothing");

    begin("stream_92_refused");
    n = compute_cmd(cmd, two, two + 92u, 128u, 0xffffu, 0xffffu);
    refused_at_submit("92-byte stream (two dispatches)", cmd, n, ++fence, KM_NOT_SUPPORTED,
                      AGXW_G17_JOB_COMPUTE_STEP_ADMIT, AGXW_G17_COMPUTE_STREAM_REFUSED, 1);
    expect_evidence("92-byte stream", AGXW_G17_JOB_COMPUTE_STEP_ADMIT, AGXW_G17_COMPUTE_STREAM_REFUSED,
                    AGXW_G17_JOB_ERR_UNSUPPORTED);
    end("F12, F75: a 92-byte stream refused ENOTSUPP at the submit");

    begin("stream_92_refused_while_render_inflight");
    {
        const uint32_t rf = ++fence, gen = job->generation;
        n = render_cmd(rcmd, 0);
        jm.tib = 0u, jm.no_refill = 1;
        s = km_submit(rcmd, n, rf);
        n = compute_cmd(cmd, two, two + 92u, 128u, 0xffffu, 0xffffu);
        check(s == KM_SUCCESS && kb.inflight && km_submit(cmd, n, ++fence) == KM_NOT_SUPPORTED && kb.pcount == 0u,
              "92-byte stream while render %u is in flight: refused at the submit, never queued (F75)", rf);
        check(km_run(400000) == 0 && !kb.lost && job->generation == gen + 1u &&
                  kb.reported[kb.nreported - 1u] == rf,
              "the render retires; the adapter is not lost");
    }
    end("F75: the refusal never reaches the service path");

    begin("stream_link_word_refused");
    n = compute_cmd(cmd, link, link + 48u, 128u, 0xffffu, 0xffffu);
    refused_at_submit("link word in the barrier slot", cmd, n, ++fence, KM_NOT_SUPPORTED,
                      AGXW_G17_JOB_COMPUTE_STEP_WORDS, AGXW_G17_JOB_COMPUTE_WORDS_BAD | 10, 1);
    expect_evidence("link word", AGXW_G17_JOB_COMPUTE_STEP_WORDS, AGXW_G17_JOB_COMPUTE_WORDS_BAD | 10,
                    AGXW_G17_JOB_ERR_UNSUPPORTED);
    check(job->refusal.command[3] == 40u && job->refusal.command[4] == 0x20000020u,
          "link word: the evidence names byte 40 and the word 0x20000020");
    end("F80: a STREAM_LINK in a 48-byte window refused (tightening over Linux)");

    begin("stream_indirect_then_link_refused");
    n = compute_cmd(cmd, indirect_link, indirect_link + 48u, 128u, 0xffffu, 0xffffu);
    refused_at_submit("indirect launch then a link", cmd, n, ++fence, KM_NOT_SUPPORTED,
                      AGXW_G17_JOB_COMPUTE_STEP_WORDS, AGXW_G17_JOB_COMPUTE_WORDS_BAD | 0, 1);
    end("F80, F82: an indirect launch whose tail hides a link refused at word 0 (mode)");

    begin("stream_unknown_opcode_refused");
    n = compute_cmd(cmd, unknown, unknown + 48u, 128u, 0xffffu, 0xffffu);
    refused_at_submit("block type 4", cmd, n, ++fence, KM_NOT_SUPPORTED, AGXW_G17_JOB_COMPUTE_STEP_WORDS,
                      AGXW_G17_JOB_COMPUTE_WORDS_BAD | 10, 1);
    n = compute_cmd(cmd, returns, returns + 48u, 128u, 0xffffu, 0xffffu);
    refused_at_submit("barrier with Returns", cmd, n, ++fence, KM_NOT_SUPPORTED, AGXW_G17_JOB_COMPUTE_STEP_WORDS,
                      AGXW_G17_JOB_COMPUTE_WORDS_BAD | 10, 1);
    end("F81: unknown opcode and a barrier with Returns refused");

    begin("stream_no_terminator_refused");
    n = compute_cmd(cmd, noterm, noterm + 48u, 128u, 0xffffu, 0xffffu);
    refused_at_submit("no terminator", cmd, n, ++fence, KM_NOT_SUPPORTED, AGXW_G17_JOB_COMPUTE_STEP_WORDS,
                      AGXW_G17_JOB_COMPUTE_WORDS_BAD | 11, 1);
    end("F81: no 0x40000000 at end - 4 refused");

    begin("stream_indirect_refused");
    n = compute_cmd(cmd, indirect, indirect + 32u, 128u, 0xffffu, 0xffffu);
    refused_at_submit("32-byte indirect launch", cmd, n, ++fence, KM_NOT_SUPPORTED,
                      AGXW_G17_JOB_COMPUTE_STEP_WORDS, AGXW_G17_JOB_COMPUTE_WORDS_SHAPE, 1);
    end("F82: the indirect shapes Linux admits by length refused (documented)");

    begin("stream_in_driver_range_refused");
    n = compute_cmd(cmd, DRIVER_RANGE_VA, DRIVER_RANGE_VA + 48u, 128u, 0xffffu, 0xffffu);
    refused_at_submit("stream in the driver range", cmd, n, ++fence, KM_INVALID_PARAMETER,
                      AGXW_G17_JOB_COMPUTE_STEP_TRANSLATE, AGXW_G17_TRANSLATE_ADDRESS_RANGE, 1);
    check(job->refusal.detail.range_refused == 1u && job->refusal.detail.range_address == DRIVER_RANGE_VA &&
              job->refusal.detail.range_size == 48u && job->refusal.detail.range_access == AGXW_G17_GPU_READ &&
              job->refusal.detail.covers_calls == 1u,
          "driver range: the evidence names the refused covers() range (0x1000650000 + 48, read)");
    end("F86: translate_covers keeps the stream out of the driver arena");

    begin("stream_unreadable_refused");
    jm.k.read_fail = 1;
    n = compute_cmd(cmd, fill, fill + 48u, 128u, 0xffffu, 0xffffu);
    refused_at_submit("stream unreadable", cmd, n, ++fence, KM_INVALID_PARAMETER, AGXW_G17_JOB_COMPUTE_STEP_WORDS,
                      AGXW_G17_JOB_COMPUTE_WORDS_UNREADABLE, 1);
    jm.k.read_fail = 0;
    end("F83: unreadable stream words refused EINVAL class");

    begin("profile_prior_parse_refused");
    n = compute_cmd(cmd, fill, fill + 48u, 128u, 0xffffu, 0xffffu);
    cmd[CMD_HEADER + 2] = 0x01; /* flags bit 16: USES_MATRIX */
    refused_at_submit("USES_MATRIX", cmd, n, ++fence, KM_NOT_SUPPORTED, AGXW_G17_JOB_COMPUTE_STEP_ADMIT,
                      AGXW_G17_COMPUTE_PROFILE_REFUSED, 1);
    n = compute_cmd(cmd, fill, fill + 48u, 152u, 0xffffu, 0xffffu);
    cmd[CMD_HEADER + 0x88] = 1; /* prior_vdm */
    refused_at_submit("exact prior", cmd, n, ++fence, KM_NOT_SUPPORTED, AGXW_G17_JOB_COMPUTE_STEP_PRIOR,
                      AGXW_G17_TRANSLATE_PRIOR_REFUSED, 1);
    n = compute_cmd(cmd, fill, fill + 48u, 200u, 0xffffu, 0xffffu);
    cmd[CMD_HEADER + 0x98] = 14; /* native ray query: aux allocation */
    refused_at_submit("native ray query (200 bytes)", cmd, n, ++fence, KM_INVALID_PARAMETER,
                      AGXW_G17_JOB_COMPUTE_STEP_PARSE, AGXW_G17_TRANSLATE_PAYLOAD_TAIL, 1);
    end("F11, F8, F5: profile and prior ENOTSUPP, a payload tail EINVAL");

    begin("barrier_refused");
    n = compute_cmd(cmd, fill, fill + 48u, 128u, 1, 0xffffu);
    refused_at_submit("vdm barrier 1", cmd, n, ++fence, KM_INVALID_PARAMETER, AGXW_G17_JOB_COMPUTE_STEP_FRAMING,
                      AGXW_G17_TRANSLATE_BARRIER_FUTURE, 1);
    n = compute_cmd(cmd, fill, fill + 48u, 128u, 0xffffu, 1);
    refused_at_submit("cdm barrier 1", cmd, n, ++fence, KM_INVALID_PARAMETER, AGXW_G17_JOB_COMPUTE_STEP_FRAMING,
                      AGXW_G17_TRANSLATE_BARRIER_FUTURE, 1);
    n = compute_cmd(cmd, fill, fill + 48u, 128u, 0, 0xfffeu);
    refused_at_submit("cdm barrier 0xfffe", cmd, n, ++fence, KM_INVALID_PARAMETER,
                      AGXW_G17_JOB_COMPUTE_STEP_FRAMING, AGXW_G17_TRANSLATE_BARRIER_FUTURE, 1);
    end("F70: barriers above the count so far (1, 0xfffe) refused, as m5/command.rs:514-522");

    begin("framing_size_refused");
    n = compute_cmd(cmd, fill, fill + 48u, 128u, 0xffffu, 0xffffu);
    refused_at_submit("size not CmdbufSize - 8", cmd, n + 4u, ++fence, KM_INVALID_PARAMETER,
                      AGXW_G17_JOB_COMPUTE_STEP_FRAMING, AGXW_G17_JOB_COMPUTE_FRAMING_SIZE, 1);
    end("F69: the render framing, unchanged, for compute");

    begin("type_attachments_refused");
    n = compute_cmd(cmd, fill, fill + 48u, 128u, 0xffffu, 0xffffu);
    cmd[0] = 2u; /* SET_VERTEX_ATTACHMENTS */
    refused_at_submit("type 2", cmd, n, ++fence, KM_NOT_SUPPORTED, 0, 0, 0);
    end("F1, F68: types other than RENDER/COMPUTE keep CMD_TYPE");

    begin("session_continues_after_refusals");
    n = compute_cmd(cmd, fill, fill + 48u, 128u, 0xffffu, 0xffffu);
    compute_ok("fill after the refusals", cmd, n, ++fence, fill, fill + 48u);
    end("every refusal wrote nothing: the next compute is generation 2");

    begin("every_refusal_journaled");
    check(kb.count == 17u && kb.want_reason[AGXW_G17_REASON_COMPUTE_REFUSED] == 13u &&
              kb.want_reason[AGXW_G17_REASON_CMD_HEADER] == 4u && kb.want_reason[AGXW_G17_REASON_CMD_TYPE] == 1u &&
              kb.want_reason[AGXW_G17_REASON_REFUSAL] == 9u,
          "boot-b: 17 compute refusals with evidence (13 COMPUTE_REFUSED, 4 CMD_HEADER, plus CMD_TYPE without), "
          "REFUSAL lines for the first 8 and the 16th (got %u, %u, %u, %u, %u)",
          kb.count, kb.want_reason[AGXW_G17_REASON_COMPUTE_REFUSED], kb.want_reason[AGXW_G17_REASON_CMD_HEADER],
          kb.want_reason[AGXW_G17_REASON_CMD_TYPE], kb.want_reason[AGXW_G17_REASON_REFUSAL]);
    end("F77: every refusal has its line; the ledger counts each, the REFUSAL rule (first 8, powers of two)");
    boot_end();
}

/* C: the job core's own gates, called directly (the miniport cannot reach them). */
static void sequence_gates(void)
{
    static uint8_t cmd[CMD_MAX];
    struct jknobs k = {0};
    struct agxw_g17_job_vm vm;
    uint64_t fill;
    uint32_t n, allocations;
    int r;

    boot_begin("boot-c-gates", k);
    fill = one_dispatch(0, P_FILL, BARRIER_STRONG);
    effect(P_FILL, 0, FILL_VA, 0, PAGE, 0x77777777u);
    n = compute_cmd(cmd, fill, fill + 48u, 128u, 0xffffu, 0xffffu);
    check(n == CMD_HEADER + 128u, "the compute command is the header and Mesa's 128-byte payload");

    begin("session_gate_generation_0");
    {
        static uint8_t rcmd[CMD_MAX];
        render_cmd(rcmd, 0);
        vm.mapper = &dev_mapper, vm.context = X_CTX, vm.ttb0 = kb.ttb0, vm.ttb1 = kb.ttb1;
        r = agxw_g17_job_open(job, boot, &job_ops, jm.gfx, &vm, rcmd + CMD_HEADER, sizeof(struct agxw_g17_uapi_cmd_render));
        if (r == 0)
            r = agxw_g17_boot_publish_context(boot, X_CTX, kb.ttb0, kb.ttb1);
        kb.has_job = r == 0;
        r = agxw_g17_job_submit_compute(job, cmd + CMD_HEADER, 128u, 0x700u);
        check(r == AGXW_G17_JOB_ERR_BUSY && jm.compute_doorbells == 0 && !job->compute_owner &&
                  job->inflight_generation == 0u && !job->faulted,
              "a compute on installed graphics queues before the first render retired: ERR_BUSY, "
              "nothing built (got %d)", r);
        /* The miniport's first submit publishes generation 1 from the open's command. */
        r = agxw_g17_job_submit(job, NULL, 0, ++fence, NULL);
        kb.inflight = r == 0, kb.inflight_fence = fence;
        ring_push(fence, F_PUBLISHED);
        check(r == 0 && km_run(400000) == 0 && job->generation == 1u, "generation 1 then retires");
    }
    end("F87: the session gate (no retired render)");

    begin("install_registration_busy");
    gfx_put64(0xdb430 + 12u * 0x28u, 1);
    allocations = job->trace.allocations;
    r = agxw_g17_job_submit_compute(job, cmd + CMD_HEADER, 128u, 0x701u);
    check(r == AGXW_G17_JOB_ERR_BUSY && job->trace.allocations == allocations && !job->compute_owner &&
              unmapped(0, AGXW_G17_COMPUTE_DESC) && jm.compute_doorbells == 0,
          "queue 12's registration already taken: ERR_BUSY before any allocation or mapping (got %d)", r);
    expect_evidence("registration busy", AGXW_G17_JOB_COMPUTE_STEP_SESSION,
                    AGXW_G17_JOB_COMPUTE_INSTALL | AGXW_G17_COMPUTE_EBUSY, AGXW_G17_JOB_ERR_BUSY);
    gfx_put64(0xdb430 + 12u * 0x28u, 0);
    end("F89: install_check before the allocations");

    begin("install_allocation_refused_then_ok");
    jm.k.alloc_fail_at = jm.allocations + 3;
    allocations = job->trace.allocations;
    r = agxw_g17_job_submit_compute(job, cmd + CMD_HEADER, 128u, 0x702u);
    check(r == AGXW_G17_JOB_ERR_ALLOCATION && job->trace.failed_stage == 0u && !job->compute_owner &&
              unmapped(0, AGXW_G17_COMPUTE_DESC) && job->compute_descriptor.cpu != NULL &&
              job->compute_entry.cpu != NULL && job->compute_signals.cpu == NULL && !job->faulted,
          "the third queue-12 allocation refused: ERR_ALLOCATION, nothing mapped, no failure left in the trace, "
          "the first two kept (got %d)", r);
    jm.k.alloc_fail_at = 0;
    jm.compute_base = fill, jm.compute_end = fill + 48u;
    r = agxw_g17_job_submit_compute(job, cmd + CMD_HEADER, 128u, ++fence);
    kb.inflight = r == 0, kb.inflight_fence = fence;
    ring_push(fence, F_PUBLISHED);
    check(r == 0 && km_run(20000) == 0 && job->compute_generation == 1u &&
              job->trace.allocations == allocations + 2u + 3u && m.violations == 0,
          "the next attempt allocates the three missing objects and the compute retires (got %d)", r);
    end("F90: allocation refusals before mapping; the session continues");

    begin("compute_busy_while_render_unretired");
    {
        const uint32_t a = outer_word(0);
        kput32(PRIVATE_VA + 0x240, (a + 7u) % 256u); /* a consumer not at the head: graphics not retired */
        r = agxw_g17_job_submit_compute(job, cmd + CMD_HEADER, 128u, 0x703u);
        kput32(PRIVATE_VA + 0x240, a);
        check(r == AGXW_G17_JOB_ERR_BUSY && job->inflight_generation == 0u && job->refusal.status == 0 &&
                  !job->faulted,
              "the render's records not all consumed: ERR_BUSY, nothing written, no evidence (got %d)", r);
    }
    end("F88: the retired-graphics gate");

    begin("compute_inflight_blocks_render");
    jm.compute_base = fill, jm.compute_end = fill + 48u;
    r = agxw_g17_job_submit_compute(job, cmd + CMD_HEADER, 128u, ++fence);
    {
        static uint8_t rcmd[CMD_MAX];
        render_cmd(rcmd, 0);
        check(r == 0 && agxw_g17_job_submit(job, rcmd + CMD_HEADER, sizeof(struct agxw_g17_uapi_cmd_render), 0x704u,
                                            NULL) == AGXW_G17_JOB_ERR_STATE &&
                  agxw_g17_job_submit_compute(job, cmd + CMD_HEADER, 128u, 0x705u) == AGXW_G17_JOB_ERR_STATE &&
                  !agxw_g17_job_handoff_ready(job),
              "a compute in flight: a render, a second compute and a hand-off are all refused (F74, F104)");
    }
    kb.inflight = r == 0, kb.inflight_fence = fence;
    ring_push(fence, F_PUBLISHED);
    check(km_run(20000) == 0 && job->compute_generation == 2u && agxw_g17_job_handoff_ready(job),
          "it retires; the job is hand-off ready again");
    end("F74, F104: one generation in flight across render and compute");
    boot_end();
}

/* D-G: device lost (each its own boot: the session is terminal). */
static void sequence_lost(const char *name, struct jknobs k, int compute_before, uint64_t counter_off,
                          int want_result, uint32_t want_stage, uint32_t budget_ms)
{
    static uint8_t cmd[CMD_MAX];
    uint64_t fill, t0;
    uint32_t n, f;
    int32_t s;
    int r;
    struct agxw_g17_stall_progress progress;

    boot_begin(name, (struct jknobs){0});
    fill = one_dispatch(0, P_FILL, BARRIER_STRONG);
    effect(P_FILL, 0, FILL_VA, 0, PAGE, 0x12345678u);
    render_ok("render gen 1", 0, ++fence);
    n = compute_cmd(cmd, fill, fill + 48u, 128u, 0xffffu, 0xffffu);
    for (int i = 0; i < compute_before; i++)
        compute_ok("compute before the failure", cmd, n, ++fence, fill, fill + 48u);
    jm.k = k;
    if (counter_off)
        boot->ops.counter = NULL;
    jm.compute_base = fill, jm.compute_end = fill + 48u;
    f = ++fence;
    t0 = e2e_clock;
    s = km_submit(cmd, n, f);
    memset(&progress, 0, sizeof(progress));
    r = 0;
    for (uint32_t i = 0; i < 2000000u && (kb.inflight || kb.pcount); i++)
    {
        const int x = km_service();
        km_notify();
        if (x < 0)
        {
            r = x;
            break;
        }
        if (i == 100u)
            agxw_g17_job_stall_progress(job, 0, &progress);
        e2e_clock += POLL_TICKS;
        agxw_g17_boot_sleep(boot, 1000);
    }
    km_notify();
    {
        const uint64_t elapsed_ms = (e2e_clock - t0) / 24000u;
        const int timed = want_result != AGXW_G17_JOB_ERR_TIMEOUT || counter_off ||
                          (elapsed_ms >= budget_ms && elapsed_ms <= budget_ms + 400u);
        check(s == KM_SUCCESS && r == want_result && job->faulted && boot->faulted && kb.lost &&
                  job->trace.status == want_result && job->trace.failed_stage == want_stage &&
                  kb.nreported != 0u && kb.reported[kb.nreported - 1u] == f &&
                  kb.reported_state[kb.nreported - 1u] == F_FAULTED && timed,
              "%s: device lost: %d at stage %u, the session faulted (both CPUs asked to stop), the fence reported "
              "faulted; %llu ms after the submit (budget %u ms) (got r %d, stage %u, status %d)",
              name, want_result, want_stage, (unsigned long long)elapsed_ms, budget_ms, r, job->trace.failed_stage,
              job->trace.status);
        check(progress.phase == AGXW_G17_JOB_PHASE_COMPUTE_INSTALL || progress.phase == AGXW_G17_JOB_PHASE_COMPUTE ||
                  want_result != AGXW_G17_JOB_ERR_TIMEOUT,
              "%s: the stall progress names the compute phase (%u) while it waits (F105)", name, progress.phase);
        check(km_submit(cmd, n, ++fence) == KM_HARDWARE_ERROR,
              "%s: every later submit is refused (adapter lost)", name);
    }
    boot_end();
}

/* I-K (N6, F108-F112): dxgkrnl's TDR (TdrDelay 2 s, inside the 10 s dispatch
 * budget) while a compute is outstanding, with a render and a second compute
 * queued behind it. TDR_DISPATCH: the dispatch hangs past 2 s, then the
 * firmware finishes it after the reset. TDR_INSTALL: the install never
 * completes and the reset comes 500 ms after its doorbell (its packet's TDR
 * clock started behind a long render). TDR_WINDOW: the dispatch finishes
 * right after the reset and DestroyDevice's wait runs before the next poll. */
enum { TDR_DISPATCH, TDR_INSTALL, TDR_WINDOW };
#define TDR_DELAY_MS 2000u
static void sequence_tdr(const char *name, int kind)
{
    static uint8_t cmd[CMD_MAX], rcmd[CMD_MAX];
    uint64_t fill, t0;
    uint32_t n, rn, fa, fr, fb, reported, cgen, rgen, ring_at_reset, until_ms;
    int32_t sa, sr, sb;
    int r = 0, idle = -1, lost_before_reset, doorbells, cdoorbells;

    boot_begin(name, (struct jknobs){0});
    kb.stall_on = 1;
    fill = one_dispatch(0, P_FILL, BARRIER_STRONG);
    effect(P_FILL, 0, FILL_VA, 0, PAGE, 0x0f1e2d3cu);
    render_ok("render gen 1", 0, ++fence);
    n = compute_cmd(cmd, fill, fill + 48u, 128u, 0xffffu, 0xffffu);
    if (kind != TDR_INSTALL)
        compute_ok("compute generation 1 (installs queue 12)", cmd, n, ++fence, fill, fill + 48u);
    jm.k.compute_never = kind != TDR_INSTALL;
    jm.k.compute_install_never = kind == TDR_INSTALL;
    jm.compute_base = fill, jm.compute_end = fill + 48u;
    rn = render_cmd(rcmd, 0);
    jm.tib = 0u, jm.no_refill = 1;
    fa = ++fence, fr = ++fence, fb = ++fence;
    cgen = job->compute_generation, rgen = job->generation;
    sa = km_submit(cmd, n, fa);
    sr = km_submit(rcmd, rn, fr);
    sb = km_submit(cmd, n, fb);
    check(sa == KM_SUCCESS && sr == KM_SUCCESS && sb == KM_SUCCESS && kb.inflight && kb.inflight_fence == fa &&
              kb.pcount == 2u,
          "%s: compute %u published, render %u and compute %u queued behind it", name, fa, fr, fb);
    t0 = e2e_clock;
    until_ms = kind == TDR_INSTALL ? 500u : TDR_DELAY_MS;
    while (r >= 0 && e2e_clock - t0 < (uint64_t)until_ms * 24000u)
    {
        r = km_poll();
        e2e_clock += POLL_TICKS;
        agxw_g17_boot_sleep(boot, 1000);
    }
    lost_before_reset = kb.lost;
    check(r == 0 && !kb.lost && !job->faulted && !boot->faulted && kb.inflight && kb.inflight_fence == fa &&
              kb.pcount == 2u && job->inflight_generation == cgen + 1u &&
              job->inflight_phase == (kind == TDR_INSTALL ? AGXW_G17_JOB_PHASE_COMPUTE_INSTALL
                                                          : AGXW_G17_JOB_PHASE_COMPUTE),
          "%s: %u ms after its doorbell the compute is still running (phase %u), inside the job core's %u ms "
          "budget: nothing faulted or lost yet (got r %d, lost %d, phase %u)",
          name, until_ms, kind == TDR_INSTALL ? 3u : 4u,
          kind == TDR_INSTALL ? AGXW_G17_JOB_COMPUTE_INSTALL_MS : AGXW_G17_JOB_COMPUTE_DISPATCH_MS, r, kb.lost,
          job->inflight_phase);
    if (kind != TDR_INSTALL)
    {
        /* F112: both A9 lines before TdrDelay, compute-shaped. */
        const uint64_t d0 = kb.stall_detail[0], d1 = kb.stall_detail[1];
        check(kb.stalls == 2u && ((d0 >> 11) & 0x1fu) == AGXW_G17_JOB_STAGE_COMPUTE_POLL &&
                  ((d0 >> 9) & 3u) == 3u && ((d1 >> 11) & 0x1fu) == AGXW_G17_JOB_STAGE_COMPUTE_POLL &&
                  ((d1 >> 9) & 3u) == 3u && ((d0 >> 8) & 1u) == 0u &&
                  kb.stall_progress[0].generation == cgen + 1u &&
                  kb.stall_progress[0].phase == AGXW_G17_JOB_PHASE_COMPUTE &&
                  kb.stall_progress[1].expected_stamp == (cgen + 1u) * 0x100u &&
                  kb.stall_progress[0].inner_head == agxw_g17_graphics_pointer_head(rgen),
              "%s: two STALL lines (700, 1500 ms) before the TDR name the compute: stage COMPUTE_POLL, phase 3, "
              "compute generation %u, render heads of generation %u (F112; got %u lines)",
              name, cgen + 1u, rgen, kb.stalls);
    }
    reported = kb.nreported, doorbells = jm.doorbells, cdoorbells = jm.compute_doorbells;
    ring_at_reset = kb.ring_count;
    km_timeout(0); /* DxgkDdiResetFromTimeout */
    km_timeout(1); /* DxgkDdiRestartFromTimeout */
    if (kind != TDR_INSTALL)
        fw_compute_complete(); /* the firmware finishes the slow dispatch after the reset */
    if (kind == TDR_WINDOW)
        idle = km_wait_idle(1000u); /* DestroyDevice before the next poll (AGXW_G17R_DESTROY_WAIT_MS) */
    for (int i = 0; i < 50; i++)
    {
        (void)km_poll();
        e2e_clock += POLL_TICKS;
        agxw_g17_boot_sleep(boot, 1000);
    }
    check(!lost_before_reset && ring_at_reset == 3u && kb.lost && boot->faulted && !kb.timeout_pending &&
              boot->trace.detail == 0x544452u && boot->trace.status == AGXW_G17_JOB_ERR_TIMEOUT &&
              boot->trace.cpu_stop_requested_mask == 3u,
          "%s: the reset loses the adapter: the boot faulted with detail 'TDR', both CPUs asked to stop, "
          "RESET named 3 outstanding fences (F108; got lost %d, detail 0x%llx, stop mask %u)",
          name, kb.lost, (unsigned long long)boot->trace.detail, boot->trace.cpu_stop_requested_mask);
    check(kb.nreported == reported && jm.doorbells == doorbells && jm.compute_doorbells == cdoorbells &&
              kb.ring_count == 0u && !kb.inflight && kb.pcount == 0u,
          "%s: after the reset no fence is reported (%u before, %u now: the compute's, render %u's and compute "
          "%u's are dropped) and nothing is published: render doorbells %d -> %d, compute %d -> %d (F108-F110)",
          name, reported, kb.nreported, fr, fb, doorbells, jm.doorbells, cdoorbells, jm.compute_doorbells);
    if (kind == TDR_WINDOW)
        check(idle == 0, "%s: DestroyDevice's wait between the reset and the next poll consumes the TDR: not idle, "
                         "nothing serviced (F110; got idle %d)", name, idle);
    check(!job->faulted && job->inflight_generation == cgen + 1u && job->compute_generation == cgen &&
              job->generation == rgen,
          "%s: the job core was not called after the reset: compute generation %u still in flight, render "
          "generation %u the last retired, the job not faulted (F108)", name, cgen + 1u, rgen);
    {
        static uint8_t again[CMD_MAX];
        const uint32_t again_n = render_cmd(again, 0);
        check(km_submit(again, again_n, ++fence) == KM_HARDWARE_ERROR &&
                  km_submit(cmd, n, ++fence) == KM_HARDWARE_ERROR && jm.doorbells == doorbells,
              "%s: every later render and compute submit is refused LOST", name);
    }
    {
        /* F109: the job core alone, on a faulted boot: nothing is admitted,
         * and a stray service of the finished dispatch faults, never retires. */
        uint64_t tag = 0;
        const int sc = agxw_g17_job_submit_compute(job, cmd + CMD_HEADER, 128u, 0x7ff0u);
        const int sv = agxw_g17_job_service(job, &tag);
        check(sc == AGXW_G17_JOB_ERR_STATE && sv < 0 && sv != AGXW_G17_JOB_SERVICE_RETIRED &&
                  job->compute_generation == cgen && tag == 0u && jm.compute_doorbells == cdoorbells,
              "%s: on the faulted boot the job core refuses a compute (ERR_STATE) and a stray service %s "
              "faults instead of retiring compute generation %u (F109; got submit %d, service %d)",
              name, kind == TDR_INSTALL ? "of the install" : "of the dispatch the firmware finished", cgen + 1u, sc,
              sv);
    }
    boot_end();
}

#ifndef AGXW_G17_COMPUTE_KM_NO_MAIN /* integration/agx-wddm-g17-ring includes this file */
int main(int argc, char **argv)
{
    char path[1200];
    size_t bundle_size = 0, rgba_size = 0;
    uint8_t *bundle_data, *rgba;
    FILE *f;

    if (argc < 2)
        return 2;
    out_dir = argv[1];
    setvbuf(stdout, NULL, _IOLBF, 0);
    job = calloc(1, sizeof(*job));
    job2 = calloc(1, sizeof(*job2));
    boot = calloc(1, sizeof(*boot));
    jm.gfx = calloc(1, 0x134000);
    jm.gfx_shadow = calloc(1, 0x134000);
    bundle_data = argc > 2 ? slurp(argv[2], &bundle_size) : NULL;
    if (bundle_data == NULL)
    {
        bundle_data = synthetic_bundle(&bundle_size);
        snprintf(path, sizeof(path), "%s/synthetic-bundle.bin", out_dir);
        if ((f = fopen(path, "wb")) != NULL)
            fwrite(bundle_data, 1, bundle_size, f), fclose(f);
    }
    rgba = argc > 3 ? slurp(argv[3], &rgba_size) : NULL;
    if (rgba == NULL || rgba_size != AGXW_G17_TRIANGLE_BYTES)
        rgba = synthetic_pixels();
    if (job == NULL || job2 == NULL || boot == NULL || jm.gfx == NULL || jm.gfx_shadow == NULL ||
        agxw_g17_bundle_parse(bundle_data, bundle_size, &bundle) != 0)
        return 2;
    agxw_g17_sha256(bundle_data, bundle_size, expectation.bundle_sha256);
    agxw_g17_sha256(rgba, AGXW_G17_TRIANGLE_BYTES, expectation.output_sha256);
    jm.pixels = rgba;
    jm.bundle = &bundle;
    for (uint32_t i = 0; i < bundle.page_count; i++)
    {
        uint64_t va;
        const uint8_t *data;
        if (agxw_g17_bundle_page(&bundle, i, &va, NULL, &data) == 0 && va == UINT64_C(0x1000068000))
            jm.captured_deflake = data;
    }
    snprintf(path, sizeof(path), "%s/cases.txt", out_dir);
    cases_file = fopen(path, "w");

    sequence_render_compute();
    sequence_refusals();
    sequence_gates();
    begin("compute_timeout_device_lost");
    sequence_lost("boot-d-dispatch-timeout", (struct jknobs){.compute_never = 1}, 1, 0, AGXW_G17_JOB_ERR_TIMEOUT,
                  AGXW_G17_JOB_STAGE_COMPUTE_POLL, AGXW_G17_JOB_COMPUTE_DISPATCH_MS);
    end("F100: a dispatch that never completes faults at 10 s: device lost");
    begin("compute_install_timeout_device_lost");
    sequence_lost("boot-e-install-timeout", (struct jknobs){.compute_install_never = 1}, 0, 0,
                  AGXW_G17_JOB_ERR_TIMEOUT, AGXW_G17_JOB_STAGE_COMPUTE_INSTALL_POLL, AGXW_G17_JOB_COMPUTE_INSTALL_MS);
    end("F100: an install that never completes faults at 1 s: device lost");
    begin("compute_install_timeout_without_counter");
    sequence_lost("boot-f-install-timeout-polls", (struct jknobs){.compute_install_never = 1}, 0, 1,
                  AGXW_G17_JOB_ERR_TIMEOUT, AGXW_G17_JOB_STAGE_COMPUTE_INSTALL_POLL, AGXW_G17_JOB_COMPUTE_INSTALL_MS);
    check(job->compute_polls == AGXW_G17_JOB_COMPUTE_INSTALL_MS + 1u,
          "without a counter the install budget is 1000 service calls (got %u)", job->compute_polls);
    end("F100: the 1 ms-per-call fallback");
    begin("compute_recovery_device_lost");
    sequence_lost("boot-g-recovery", (struct jknobs){.compute_recovery = 1}, 1, 0, AGXW_G17_JOB_ERR_FIRMWARE,
                  AGXW_G17_JOB_STAGE_COMPUTE_POLL, 0);
    end("F100: a recovery report during a dispatch: device lost, never retried");
    begin("stale_bit12_does_not_retire");
    sequence_lost("boot-h-stale-bit12", (struct jknobs){.compute_no_report = 1}, 1, 0, AGXW_G17_JOB_ERR_TIMEOUT,
                  AGXW_G17_JOB_STAGE_COMPUTE_POLL, AGXW_G17_JOB_COMPUTE_DISPATCH_MS);
    check(jm.compute_ran == 2 && (boot->signalled[0] & 0x1000u) == 0u,
          "stale bit 12: the second dispatch completed in the objects (counters, stamp, scheduler) but sent no "
          "report; bit 12 from the first was cleared before it, so it never retired (F97)");
    end("F97: bit 12 cleared before every dispatch");
    begin("tdr_during_compute_dispatch");
    sequence_tdr("boot-i-tdr-dispatch", TDR_DISPATCH);
    end("F108, F109, F112: a TDR at 2 s during a dispatch, which the firmware finishes after the reset");
    begin("tdr_during_compute_install");
    sequence_tdr("boot-j-tdr-install", TDR_INSTALL);
    end("F111: a TDR during the queue-12 install");
    begin("tdr_then_destroy_before_poll");
    sequence_tdr("boot-k-tdr-window", TDR_WINDOW);
    end("F110: DestroyDevice's wait runs between the reset and the next poll");

    if (cases_file != NULL)
        fclose(cases_file);
    printf("RESULT %s %d\n", failures ? "FAIL" : "PASS", checks);
    return failures ? 1 : 0;
}
#endif
