/* SPDX-License-Identifier: MIT */
/*
 * Offline E2E for the 0.19.18.0 refusal evidence
 * (drivers/AppleAgxWddm/FAILURE-MODES-refusal-evidence.md).
 *
 * The production job core (agxw_agx3_job.c) runs on the production startup
 * core against the job suite's firmware model (integration/agx-wddm-g17-job,
 * reused through AGXW_G17_JOB_MODEL_ONLY). A device VM is opened from the
 * translated M5 triangle payload and generation 1 retires, so every later
 * submit runs item 75's real check against a real retained job.
 *
 * The miniport's glue (km/AppleAgxWddmUnifiedRender.c AgxwG17rPublish,
 * AgxwG17rNoteRefusal, AgxwG17rPersistRefusal) is mirrored by km_publish /
 * km_note / km_flush below, call for call, over the production refusal core
 * (agxw_g17_refusal_account) and the production DDI journal ring. Each "boot"
 * writes what the miniport would persist: journal.bin (AgxwDdiJournal),
 * registry.txt (AgxwRefusalRecord=b:, AgxwRefusalCount=d:) and
 * record.bin, plus expect.txt for run.py.
 *
 * usage: e2e <output-directory> [bundle.bin]
 */
#define AGXW_G17_JOB_MODEL_ONLY 1
#include "../agx-wddm-g17-job/replay.c"
#include "agxw_agx3_refusal.h"

#include <sys/stat.h>

#define CMD_HEADER 8u
#define CMD_MAX (CMD_HEADER + 4096u + 64u)

static const char *out_dir;
static int case_failures_at;
static const char *case_name = "setup";

static void begin(const char *name)
{
    case_name = name;
    case_failures_at = failures;
}

static void end(const char *row)
{
    printf("CASE %s %s | %s\n", failures == case_failures_at ? "PASS" : "FAIL", case_name, row);
}

/* ---- One boot of the miniport's refusal state ----------------------------------------- */

struct sim_boot
{
    char name[32];
    struct agxw_g17_ddi_journal journal;
    struct agxw_g17_refusal_ledger ledger;
    /* AGXW_G17R_STATE's interlocked flags */
    int record_pending, count_pending;
    uint32_t count_value, attempts;
    /* what reached the registry */
    int have_record, have_count;
    struct agxw_g17_refusal_record persisted;
    uint32_t persisted_count;
    uint32_t record_writes, count_writes, flushes;
    int keep_payload; /* AgxwPersistRefusedPayload read at render start */
    FILE *expect;
};

static struct sim_boot sb;
static uint64_t sim_time = 1000000u;

/* ---- K1: no kernel pointer persisted or journaled ------------------------------------- */
/* The harness's pointer space: every object the "kernel" side owns. The
 * miniport's Vm->Process stand-in is a real object here, so a glue or core
 * that copied it would be caught. */
static const uint8_t sim_process_object[64];
#define SIM_PROCESS_ORDINAL UINT64_C(3)
static const void *known_pointers[32];
static unsigned known_count;
static uint32_t pointer_hits;

static void know(const void *p)
{
    if (p != NULL && known_count < sizeof(known_pointers) / sizeof(known_pointers[0]))
        known_pointers[known_count++] = p;
}

/* Any 8-byte little-endian word equal to a known pointer, and (outside
 * client payload bytes) any 4-byte word equal to one's low half, at every
 * 4-byte aligned offset (every field of the record and the journal is). */
static uint32_t pointer_scan(const uint8_t *p, size_t n, size_t payload_from, size_t payload_to,
                             const char *what)
{
    uint32_t hits = 0;
    for (size_t o = 0; o + 4u <= n; o += 4u) /* every field is 4-byte aligned */
        for (unsigned k = 0; k < known_count; k++)
        {
            const uint64_t v = (uint64_t)(uintptr_t)known_pointers[k];
            const uint32_t lo = (uint32_t)v;
            const int in_payload = o >= payload_from && o < payload_to;
            if ((o + 8u <= n && !memcmp(p + o, &v, 8)) ||
                (!in_payload && lo >= 0x10000u && !memcmp(p + o, &lo, 4)))
            {
                printf("POINTER %s: offset 0x%zx holds known pointer %u (0x%llx)\n", what, o, k,
                       (unsigned long long)v);
                hits++;
            }
        }
    return hits;
}

/* AgxwG17rPersistRefusal + AgxwWriteG17RefusalEvidence (the registry always
 * succeeds offline, X3). */
static void km_flush(struct sim_boot *b)
{
    const int record = b->record_pending, count = b->count_pending;
    b->record_pending = b->count_pending = 0;
    if (!record && !count)
        return;
    if (record)
    {
        b->ledger.record.persist_attempts = b->attempts++;
        memcpy(&b->persisted, &b->ledger.record, sizeof(b->persisted));
        b->have_record = 1;
        b->record_writes++;
        b->flushes++;
    }
    b->persisted_count = b->count_value;
    b->have_count = 1;
    b->count_writes++;
}

static void boot_begin(const char *name, int keep_payload)
{
    char path[1200];
    memset(&sb, 0, sizeof(sb));
    snprintf(sb.name, sizeof(sb.name), "%s", name);
    agxw_g17_ddi_journal_init(&sb.journal);
    agxw_g17_refusal_ledger_init(&sb.ledger);
    sb.keep_payload = keep_payload;
    sb.count_pending = 1; /* P5: AgxwG17RenderInitialize */
    /* AgxwG17RenderInitialize's START line: bit 63 is the payload switch. */
    agxw_g17_ddi_journal_record(&sb.journal, AGXW_G17_DDI_START, AGXW_G17_REASON_OK, 0, 0,
                                14u | (UINT64_C(16) << 16) | (UINT64_C(1000) << 32) |
                                    (keep_payload ? AGXW_G17_DDI_START_REFUSED_PAYLOAD : 0u));
    km_flush(&sb);
    snprintf(path, sizeof(path), "%s/%s", out_dir, name);
    mkdir(path, 0755);
    snprintf(path, sizeof(path), "%s/%s/expect.txt", out_dir, name);
    sb.expect = fopen(path, "w");
}

static void hexline(FILE *f, const char *name, char kind, const uint8_t *p, size_t n)
{
    fprintf(f, "%s=%c:", name, kind);
    for (size_t i = 0; i < n; i++)
        fprintf(f, "%02x", p[i]);
    fprintf(f, "\n");
}

static void boot_end(void)
{
    char path[1200];
    FILE *f;
    snprintf(path, sizeof(path), "%s/%s/journal.bin", out_dir, sb.name);
    f = fopen(path, "wb");
    fwrite(&sb.journal, 1, sizeof(sb.journal), f);
    fclose(f);
    snprintf(path, sizeof(path), "%s/%s/registry.txt", out_dir, sb.name);
    f = fopen(path, "w");
    if (sb.have_record)
        hexline(f, "AgxwRefusalRecord", 'b', (const uint8_t *)&sb.persisted, sizeof(sb.persisted));
    if (sb.have_count)
    {
        uint8_t le4[4] = {(uint8_t)sb.persisted_count, (uint8_t)(sb.persisted_count >> 8),
                          (uint8_t)(sb.persisted_count >> 16), (uint8_t)(sb.persisted_count >> 24)};
        hexline(f, "AgxwRefusalCount", 'd', le4, 4);
    }
    fclose(f);
    if (sb.have_record)
    {
        snprintf(path, sizeof(path), "%s/%s/record.bin", out_dir, sb.name);
        f = fopen(path, "wb");
        fwrite(&sb.persisted, 1, sizeof(sb.persisted), f);
        fclose(f);
    }
    {
        uint32_t hits = pointer_scan((const uint8_t *)&sb.journal, sizeof(sb.journal), 0, 0, "journal");
        if (sb.have_record)
            hits += pointer_scan((const uint8_t *)&sb.persisted, sizeof(sb.persisted),
                                 offsetof(struct agxw_g17_refusal_record, bytes) + CMD_HEADER,
                                 sizeof(sb.persisted), "record");
        pointer_hits += hits;
        check(hits == 0u, "%s: no kernel pointer in the persisted record or the journal (K1, %u "
              "known pointers)", sb.name, known_count);
    }
    fprintf(sb.expect, "count=%u\nrecord=%d\nrecord_writes=%u\nkeep_payload=%d\n", sb.persisted_count,
            sb.have_record, sb.record_writes, sb.keep_payload);
    fclose(sb.expect);
}

/* AgxwG17rNoteRefusal (DeviceLock held in the miniport). */
static void km_note(struct sim_boot *b, struct agxw_g17_job *j, uint16_t ddi, uint32_t site,
                    const uint8_t *cmd, uint32_t n, uint32_t fence, uint32_t ordinal)
{
    struct agxw_g17_refusal_origin o;
    struct agxw_g17_refusal_note note;
    if (j->refusal.status == 0)
        return; /* C3 */
    memset(&o, 0, sizeof(o));
    o.site = site;
    o.generation = j->generation;
    o.fence = fence;
    o.vm_slot = 1;
    o.ttbat_context = X_CTX;
    o.context_id = 0x77;
    o.ordinal = ordinal;
    o.first_generation = 0;
    o.handoff = ordinal > 1u;
    /* AgxwProcessOrdinalLocked(Vm->Process): the ordinal, never the handle. */
    o.process_ordinal = SIM_PROCESS_ORDINAL;
    o.keep_payload = b->keep_payload ? 1u : 0u;
    o.owner_pid = 0x1234;
    o.interrupt_time = sim_time += 16667u;
    agxw_g17_refusal_account(&b->ledger, cmd, n, &j->refusal, &o, &note);
    if (note.journal)
        agxw_g17_ddi_journal_record(&b->journal, ddi, AGXW_G17_REASON_REFUSAL, note.status, note.where,
                                    note.detail);
    b->count_value = note.count;
    if (note.captured)
        b->record_pending = 1;
    b->count_pending = 1;
}

/* AgxwG17rPublish for a submit after generation 1 (the command is the
 * client's), then the DDI's flush after DeviceLock is released. */
static int km_publish(struct sim_boot *b, struct agxw_g17_job *j, const uint8_t *cmd, uint32_t n,
                      uint32_t fence)
{
    const uint32_t where = 1u | (X_CTX << 8);
    int result = agxw_g17_job_submit(j, cmd + CMD_HEADER, n - CMD_HEADER, fence, NULL);
    if (result == 0)
    {
        if (b->journal.total == 0u)
            agxw_g17_ddi_journal_record(&b->journal, AGXW_G17_DDI_JOB_SUBMIT, AGXW_G17_REASON_OK, 0,
                                        where, ((uint64_t)j->generation << 32) | fence);
    }
    else if (j->faulted || boot->faulted)
        agxw_g17_ddi_journal_record(&b->journal, AGXW_G17_DDI_JOB_SUBMIT,
                                    AGXW_G17_REASON_JOB_FAULTED, result, where,
                                    ((uint64_t)j->trace.failed_stage << 32) | fence);
    else
    {
        agxw_g17_ddi_journal_record(&b->journal, AGXW_G17_DDI_JOB_SUBMIT,
                                    AGXW_G17_REASON_JOB_SUBMIT_REFUSED, result, where,
                                    ((uint64_t)j->generation << 32) | fence);
        km_note(b, j, AGXW_G17_DDI_JOB_SUBMIT, AGXW_G17_REFUSAL_SITE_SUBMIT, cmd, n, fence, 1);
    }
    km_flush(b);
    return result;
}

static int service_to_retirement(struct agxw_g17_job *j, uint64_t want)
{
    uint64_t tag = 0;
    int r;
    for (int i = 0; i < 400000; i++)
    {
        r = agxw_g17_job_service(j, &tag);
        if (r != AGXW_G17_JOB_SERVICE_PENDING)
            return r == AGXW_G17_JOB_SERVICE_RETIRED && tag == want ? 0 : -1;
        agxw_g17_boot_sleep(boot, 1000);
    }
    return -2;
}

/* ---- Commands ------------------------------------------------------------------------- */

static uint32_t make_cmd(uint8_t *out, const void *payload, uint32_t bytes)
{
    memset(out, 0, CMD_MAX);
    out[0] = 0, out[1] = 0;                                   /* cmd_type RENDER */
    out[2] = (uint8_t)bytes, out[3] = (uint8_t)(bytes >> 8);  /* size */
    out[4] = 0xff, out[5] = 0xff, out[6] = 0xff, out[7] = 0xff; /* barriers NONE */
    memcpy(out + CMD_HEADER, payload, bytes);
    return CMD_HEADER + bytes;
}

static uint32_t triangle_cmd(uint8_t *out)
{
    struct agxw_g17_uapi_cmd_render c;
    triangle_uapi(&c);
    return make_cmd(out, &c, sizeof(c));
}

/* What a refusal must leave untouched (C4): the trace, the generation
 * bookkeeping, the firmware's doorbells, the session. */
struct untouched
{
    struct agxw_g17_job_trace trace;
    uint32_t generation, generation_count, inflight;
    int doorbells;
    uint8_t succeeded, faulted;
};

static void snap(const struct agxw_g17_job *j, struct untouched *u)
{
    memset(u, 0, sizeof(*u));
    u->trace = j->trace;
    u->generation = j->generation, u->generation_count = j->generation_count;
    u->inflight = j->inflight_generation, u->doorbells = jm.doorbells;
    u->succeeded = j->succeeded, u->faulted = j->faulted;
}

static int same(const struct agxw_g17_job *j, const struct untouched *u)
{
    struct untouched now;
    snap(j, &now);
    return !memcmp(&now.trace, &u->trace, sizeof(now.trace)) && now.generation == u->generation &&
           now.generation_count == u->generation_count && now.inflight == u->inflight &&
           now.doorbells == u->doorbells && now.succeeded == u->succeeded && !now.faulted &&
           !boot->faulted && boot->running;
}

static uint32_t journal_reason_count(uint16_t reason)
{
    uint32_t n = 0;
    for (uint32_t s = sb.journal.total > 64u ? sb.journal.total - 64u : 0u; s < sb.journal.total; s++)
        if (sb.journal.entries[s % 64u].reason == reason)
            n++;
    return n;
}

static const struct agxw_g17_ddi_entry *last_entry(void)
{
    return sb.journal.total ? &sb.journal.entries[(sb.journal.total - 1u) % 64u] : NULL;
}

static void expect_line(const char *key, uint64_t v)
{
    fprintf(sb.expect, "%s=0x%llx\n", key, (unsigned long long)v);
}

/* A refused submit: the result, the evidence the job kept, untouched state,
 * and what the glue journaled. */
static void refused(const char *what, const uint8_t *cmd, uint32_t n, uint32_t fence,
                    int32_t want_translate, uint32_t want_step)
{
    struct untouched u;
    uint32_t refusals0 = journal_reason_count(AGXW_G17_REASON_JOB_SUBMIT_REFUSED);
    int r;
    snap(job, &u);
    r = km_publish(&sb, job, cmd, n, fence);
    check(r == AGXW_G17_JOB_ERR_TRANSLATE, "%s: refused ERR_TRANSLATE (got %d)", what, r);
    check(job->refusal.status == AGXW_G17_JOB_ERR_TRANSLATE &&
              job->refusal.translate_status == want_translate && job->refusal.detail.step == want_step,
          "%s: evidence status %d translate %d (want %d) step %u (want %u)", what, job->refusal.status,
          job->refusal.translate_status, want_translate, job->refusal.detail.step, want_step);
    check(same(job, &u), "%s: no trace (trace, generations, doorbells, session unchanged, item 75)",
          what);
    check(journal_reason_count(AGXW_G17_REASON_JOB_SUBMIT_REFUSED) == refusals0 + 1u,
          "%s: one JOB_SUBMIT_REFUSED line", what);
}

/* ---- Cases ----------------------------------------------------------------------------- */

static uint8_t cmd[CMD_MAX], first_record[sizeof(struct agxw_g17_refusal_record)];
static uint32_t fence = 0x100;

static void accepted(const char *what)
{
    uint32_t n = triangle_cmd(cmd), lines0 = journal_reason_count(AGXW_G17_REASON_REFUSAL);
    uint32_t count0 = sb.persisted_count, writes0 = sb.record_writes;
    int r = km_publish(&sb, job, cmd, n, ++fence);
    check(r == 0 && job->refusal.status == 0 && job->refusal.translate_status == 0 &&
              /* 5b271c9: submit no longer compares shapes (job.c:2186). */
              job->refusal.detail.step == AGXW_G17_TRANSLATE_STEP_DONE && job->refusal.compared == 0 &&
              job->refusal.mismatch_mask == 0,
          "%s: accepted; the check ran (step accepted, compared) and found nothing (got %d)", what, r);
    check(journal_reason_count(AGXW_G17_REASON_REFUSAL) == lines0 && sb.persisted_count == count0 &&
              sb.record_writes == writes0,
          "%s: no REFUSAL line, count and record unchanged", what);
    check(service_to_retirement(job, fence) == 0, "%s: the generation retires", what);
}

static void open_device_job(void)
{
    struct jknobs k = {0};
    struct agxw_g17_job_vm vm;
    uint64_t ttb0 = 0, ttb1 = 0;
    struct agxw_g17_uapi_cmd_render c;
    int r;
    triangle_uapi(&c);
    check(start(&k, NULL) == 0 && boot->running && device_vm(&ttb0, &ttb1, 0, 0) == 0,
          "setup: startup reached RUNNING; client pages mapped in a 42/42 device VM");
    vm.mapper = &dev_mapper, vm.context = X_CTX, vm.ttb0 = ttb0, vm.ttb1 = ttb1;
    r = agxw_g17_job_open(job, boot, &job_ops, jm.gfx, &vm, &c, sizeof(c));
    if (r == 0)
        r = agxw_g17_boot_publish_context(boot, X_CTX, ttb0, ttb1);
    check(r == 0 && job->published && job->external_vm && job->refusal.status == 0,
          "setup: device-VM open from the translated payload (open's check accepted, got %d)", r);
    jm.no_refill = 0; /* generation 1: the output pages still hold the bundle's 0xa5 */
    r = agxw_g17_job_submit(job, &c, sizeof(c), fence, NULL);
    check(r == 0 && service_to_retirement(job, fence) == 0 && job->generation == 1u,
          "setup: generation 1 retired; the job is retained with 256x256, 1 layer, 32x32 utiles");
    jm.no_refill = 1; /* item 77: later WDDM generations are not refilled */
}

static void boot_a(void)
{
    struct agxw_g17_uapi_cmd_render c;
    uint32_t n;
    const struct agxw_g17_ddi_entry *e;

    boot_begin("boot-a", 1);
    begin("refused_translator");
    triangle_uapi(&c);
    c.base.isp_scissor_base = UINT64_C(0x2000000000); /* 8-aligned, user range, not mapped */
    n = make_cmd(cmd, &c, sizeof(c));
    refused("refused_translator", cmd, n, ++fence, AGXW_G17_TRANSLATE_ADDRESS_RANGE,
            AGXW_G17_TRANSLATE_STEP_COMMAND);
    check(job->refusal.detail.range_refused == 1 &&
              job->refusal.detail.range_address == UINT64_C(0x2000000000) &&
              job->refusal.detail.range_size == 8u && job->refusal.detail.range_access == AGXW_G17_GPU_READ &&
              job->refusal.detail.covers_calls == 2u,
          "refused_translator: the translator detail names the refused covers() query "
          "(0x2000000000 + 8, read), the second call after vdm_ctrl_stream_base's (got %u)",
          job->refusal.detail.covers_calls);
    check(sb.have_record && sb.persisted.field == 0x30u && sb.persisted.value == UINT64_C(0x2000000000) &&
              sb.persisted.site == AGXW_G17_REFUSAL_SITE_SUBMIT && sb.persisted.command_bytes == n &&
              sb.persisted.captured_bytes == n && sb.persisted.flags == AGXW_G17_REFUSAL_PAYLOAD &&
              sb.persisted.process_ordinal == SIM_PROCESS_ORDINAL &&
              !memcmp(sb.persisted.bytes, cmd, n) && sb.persisted.retained[0] == 256u &&
              sb.persisted.compared == 0u && sb.persisted.generation == 1u &&
              sb.persisted.fence == fence && sb.persisted_count == 1u,
          "refused_translator: the record holds the bytes received, field 0x30 (isp_scissor_base), "
          "generation 1, the retained 256 width; count 1");
    {
        uint8_t digest[32];
        agxw_g17_sha256(cmd, n, digest);
        check(!memcmp(digest, sb.persisted.sha256, 32), "refused_translator: record SHA-256 of all bytes");
    }
    e = last_entry();
    check(e != NULL && e->reason == AGXW_G17_REASON_REFUSAL && e->ddi == AGXW_G17_DDI_JOB_SUBMIT &&
              e->status == AGXW_G17_TRANSLATE_ADDRESS_RANGE && (e->where & 0xfu) == 5u &&
              (e->where & AGXW_G17_REFUSAL_WHERE_RANGE) && (e->where & AGXW_G17_REFUSAL_WHERE_PERSISTED) &&
              ((e->where >> 16) & 0xfffu) == 0x30u && (e->where >> 28) == 1u &&
              (e->detail & UINT64_C(0xffffffffffff)) == UINT64_C(0x2000000000) &&
              ((e->detail >> 48) & 0x3fffu) == 8u,
          "refused_translator: REFUSAL line after JOB_SUBMIT_REFUSED: ADDRESS_RANGE, step command, "
          "field 0x30, range 0x2000000000+8, persisted, count 1");
    expect_line("translate_status", AGXW_G17_TRANSLATE_ADDRESS_RANGE);
    expect_line("field", 0x30);
    expect_line("range_address", UINT64_C(0x2000000000));
    end("translator status (ADDRESS_RANGE, scissor on an unmapped page) | persisted, no trace");

    begin("state_refusal_no_evidence");
    {
        uint32_t lines0, count0;
        int r;
        n = triangle_cmd(cmd);
        r = km_publish(&sb, job, cmd, n, ++fence);
        lines0 = journal_reason_count(AGXW_G17_REASON_REFUSAL), count0 = sb.persisted_count;
        check(r == 0, "state_refusal_no_evidence: a triangle is in flight");
        r = km_publish(&sb, job, cmd, n, fence + 1u);
        check(r == AGXW_G17_JOB_ERR_STATE && job->refusal.status == 0 &&
                  journal_reason_count(AGXW_G17_REASON_REFUSAL) == lines0 && sb.persisted_count == count0,
              "state_refusal_no_evidence: a submit while one is in flight is refused ERR_STATE (got %d) "
              "with no evidence, no REFUSAL line, count unchanged (C3)", r);
        check(service_to_retirement(job, fence) == 0, "state_refusal_no_evidence: in-flight retires");
        fence++;
    }
    end("a state refusal (ERR_STATE) | no evidence, counter unchanged");
    boot_end();
}

static void boot_b(void)
{
    struct agxw_g17_uapi_cmd_render c;
    uint32_t n, lines;
    const struct agxw_g17_ddi_entry *e;

    boot_begin("boot-b", 1);
    /* 5b271c9 (FAILURE-MODES-target-rebuild.md:9-15) made a changed width or
     * height a target rebuild, not a refusal; submit passes compare=0.
     * 0.47.12.0 admits 2x/4x MSAA at sample_size_B == 8, so single-sample
     * sample_size_B == 16 (tib_blocks == 8 > 4) exercises the tib_blocks cap. */
    begin("refused_mismatch");
    triangle_uapi(&c);
    c.base.sample_size_B = 16u;
    n = make_cmd(cmd, &c, sizeof(c));
    const uint64_t tib_before = job->parameters.tib_blocks;
    refused("refused_mismatch", cmd, n, ++fence, 0, AGXW_G17_TRANSLATE_STEP_DONE);
    const uint64_t tib_was = job->refusal.retained[AGXW_G17_JOB_MISMATCH_TIB_BLOCKS - 1u];
    const uint64_t tib_now = job->refusal.command[AGXW_G17_JOB_MISMATCH_TIB_BLOCKS - 1u];
    check(job->refusal.compared == 0u && job->refusal.mismatch == AGXW_G17_JOB_MISMATCH_TIB_BLOCKS &&
              job->refusal.mismatch_mask == (1u << (AGXW_G17_JOB_MISMATCH_TIB_BLOCKS - 1u)) &&
              tib_was <= AGXW_G17_JOB_TIB_BLOCKS_MAX &&
              tib_was == tib_before && tib_now == 8u && tib_now > AGXW_G17_JOB_TIB_BLOCKS_MAX,
          "refused_mismatch: tib_blocks over the cap (retained %llu, command %llu)",
          (unsigned long long)tib_was, (unsigned long long)tib_now);
    check(sb.have_record && sb.persisted.mismatch == AGXW_G17_JOB_MISMATCH_TIB_BLOCKS &&
              sb.persisted.field == AGXW_G17_REFUSAL_NO_FIELD &&
              sb.persisted.translate_status == 0 && sb.persisted.step == AGXW_G17_TRANSLATE_STEP_DONE &&
              sb.persisted_count == 1u,
          "refused_mismatch: persisted (mismatch tib_blocks, no field, translator accepted)");
    e = last_entry();
    check(e != NULL && e->reason == AGXW_G17_REASON_REFUSAL && e->status == 0 &&
              ((e->where >> 4) & 7u) == AGXW_G17_JOB_MISMATCH_TIB_BLOCKS &&
              ((e->where >> 7) & 0x1fu) == (1u << (AGXW_G17_JOB_MISMATCH_TIB_BLOCKS - 1u)) &&
              ((e->where >> 16) & 0xfffu) == 0xfffu && e->detail == (tib_was | (tib_now << 32)),
          "refused_mismatch: REFUSAL line: mismatch tib_blocks, retained and command (where 0x%x detail 0x%llx)",
          e ? (unsigned)e->where : 0u, e ? (unsigned long long)e->detail : 0ull);
    {
        /* L1: nothing past the bytes received. */
        int zero = 1;
        for (size_t i = n; i < sizeof(sb.persisted.bytes); i++)
            zero &= sb.persisted.bytes[i] == 0u;
        check(zero, "refused_mismatch: the record past the %u bytes received is zero", n);
    }
    memcpy(first_record, &sb.persisted, sizeof(first_record));
    expect_line("mismatch", AGXW_G17_JOB_MISMATCH_TIB_BLOCKS);
    expect_line("retained", tib_was);
    expect_line("command", tib_now);
    end("parameter mismatch (tib_blocks over the cap, 2 samples) | persisted, both values");

    begin("second_refusal");
    triangle_uapi(&c);
    c.base.sampler_heap = UINT64_C(0x10000180000), c.base.sampler_count = 1u;
    n = make_cmd(cmd, &c, sizeof(c));
    refused("second_refusal", cmd, n, ++fence, AGXW_G17_TRANSLATE_REFERENCE_REFUSED,
            AGXW_G17_TRANSLATE_STEP_ADMIT);
    e = last_entry();
    check(!memcmp(first_record, &sb.persisted, sizeof(first_record)) && sb.record_writes == 1u &&
              sb.persisted_count == 2u,
          "second_refusal: the record is still the first refusal's, written once; count 2");
    check(e != NULL && e->reason == AGXW_G17_REASON_REFUSAL &&
              e->status == AGXW_G17_TRANSLATE_REFERENCE_REFUSED && (e->where & 0xfu) == 3u &&
              !(e->where & AGXW_G17_REFUSAL_WHERE_PERSISTED) && ((e->where >> 16) & 0xfffu) == 0x88u &&
              e->detail == UINT64_C(0x10000180000) && (e->where >> 28) == 2u,
          "second_refusal: REFUSAL line: REFERENCE_REFUSED at admit, field 0x88 (sampler_heap), not "
          "persisted, count 2");
    end("a second refusal (REFERENCE_REFUSED) | counter only");

    begin("storm");
    for (uint32_t i = 0; i < 40u; i++)
    {
        triangle_uapi(&c);
        if (i & 1u)
            c.base.utile_width_px = 64u, c.base.utile_height_px = 64u; /* a translator refusal; a height change is a rebuild since 5b271c9 */
        else
            c.base.vertex_helper.binary = 1u; /* HELPER_PROGRAM, at the command step */
        n = make_cmd(cmd, &c, sizeof(c));
        (void)km_publish(&sb, job, cmd, n, ++fence);
    }
    lines = journal_reason_count(AGXW_G17_REASON_REFUSAL);
    check(sb.persisted_count == 42u && sb.ledger.count == 42u && sb.record_writes == 1u &&
              !memcmp(first_record, &sb.persisted, sizeof(first_record)),
          "storm: 42 refusals counted, the record written once and unchanged");
    check(lines == 10u, "storm: REFUSAL lines for counts 1-8, 16 and 32 only (got %u)", lines);
    check(journal_reason_count(AGXW_G17_REASON_JOB_SUBMIT_REFUSED) == 42u,
          "storm: every refusal keeps its JOB_SUBMIT_REFUSED line (unchanged behaviour)");
    expect_line("refusal_lines", lines);
    end("refusal storm (40 more) | first kept, counter 42, lines rate-limited");

    begin("accepted_after_refusals");
    accepted("accepted_after_refusals");
    check(!memcmp(first_record, &sb.persisted, sizeof(first_record)),
          "accepted_after_refusals: record unchanged");
    end("accepted payload after refusals | no evidence written");
    boot_end();
}

static void boot_c(void)
{
    boot_begin("boot-c", 1);
    begin("accepted");
    accepted("accepted");
    check(!sb.have_record && sb.have_count && sb.persisted_count == 0u && sb.ledger.count == 0u &&
              journal_reason_count(AGXW_G17_REASON_REFUSAL) == 0u,
          "accepted: a boot with no refusal persists count 0 and no record (P5)");
    end("accepted payload | no evidence written, count 0");
    boot_end();
}

static void boot_d(void)
{
    static uint8_t payload[4096];
    struct agxw_g17_uapi_cmd_render c;
    const struct agxw_g17_ddi_entry *e;
    uint8_t digest[32];
    uint32_t n;

    boot_begin("boot-d", 1);
    begin("over_cap");
    triangle_uapi(&c);
    memset(payload, 0, sizeof(payload));
    memcpy(payload, &c, sizeof(c));
    payload[4095] = 0x5a; /* beyond the record's 4096 command bytes */
    n = make_cmd(cmd, payload, sizeof(payload));
    refused("over_cap", cmd, n, ++fence, AGXW_G17_TRANSLATE_PAYLOAD_TAIL, AGXW_G17_TRANSLATE_STEP_PARSE);
    agxw_g17_sha256(cmd, n, digest);
    check(sb.have_record && n == 4104u && sb.persisted.command_bytes == 4104u &&
              sb.persisted.captured_bytes == AGXW_G17_REFUSAL_BYTES &&
              (sb.persisted.flags & AGXW_G17_REFUSAL_TRUNCATED) && !memcmp(digest, sb.persisted.sha256, 32) &&
              !memcmp(sb.persisted.bytes, cmd, AGXW_G17_REFUSAL_BYTES),
          "over_cap: 4104 bytes received, 4096 kept, truncated, SHA-256 of all 4104");
    check(sb.persisted.field == 4095u && sb.persisted.value == (UINT64_C(0x5a) << 56),
          "over_cap: field 4095 (the tail byte past the cap), named from the bytes received");
    e = last_entry();
    check(e != NULL && e->reason == AGXW_G17_REASON_REFUSAL && (e->where & AGXW_G17_REFUSAL_WHERE_TRUNCATED) &&
              ((e->where >> 16) & 0xfffu) == 0xffeu,
          "over_cap: REFUSAL line truncated, field saturated at 0xffe");
    end("payload over the cap (4104 bytes) | truncated record, full-length SHA-256");
    boot_end();
}

static void boot_e(void)
{
    struct jknobs k = {0};
    struct agxw_g17_job_vm vm;
    struct agxw_g17_uapi_cmd_render c;
    uint64_t ttb0 = 0, ttb1 = 0;
    const struct agxw_g17_ddi_entry *e;
    uint32_t n;
    int r;

    boot_begin("boot-e", 1);
    begin("open_refused");
    triangle_uapi(&c);
    c.prior_vdm = 3u; /* G17 implements no exact-prior ordinals */
    n = make_cmd(cmd, &c, sizeof(c));
    check(start(&k, NULL) == 0 && boot->running && device_vm(&ttb0, &ttb1, 0, 0) == 0,
          "open_refused: a fresh boot, client pages mapped");
    vm.mapper = &dev_mapper, vm.context = X_CTX, vm.ttb0 = ttb0, vm.ttb1 = ttb1;
    memset(job2, 0, sizeof(*job2));
    r = agxw_g17_job_open(job2, boot, &job_ops, jm.gfx, &vm, cmd + CMD_HEADER, n - CMD_HEADER);
    check(r == AGXW_G17_JOB_ERR_TRANSLATE && job2->refusal.status == AGXW_G17_JOB_ERR_TRANSLATE &&
              job2->refusal.translate_status == AGXW_G17_TRANSLATE_PRIOR_REFUSED &&
              job2->refusal.detail.step == AGXW_G17_TRANSLATE_STEP_PRIOR && job2->refusal.compared == 0u &&
              job2->trace.failed_stage == AGXW_G17_JOB_STAGE_TRANSLATE && !job2->published,
          "open_refused: open refused ERR_TRANSLATE at TRANSLATE (got %d), evidence PRIOR_REFUSED, "
          "the open's trace keeps its failure as before", r);
    agxw_g17_ddi_journal_record(&sb.journal, AGXW_G17_DDI_JOB_OPEN, AGXW_G17_REASON_JOB_OPEN_FAILED, r,
                                1u | (X_CTX << 8),
                                ((uint64_t)job2->trace.failed_stage << 56) |
                                    ((uint64_t)(job2->trace.detail & 0xffffffu) << 32));
    km_note(&sb, job2, AGXW_G17_DDI_JOB_OPEN, AGXW_G17_REFUSAL_SITE_OPEN, cmd, n, ++fence, 0);
    km_flush(&sb);
    e = last_entry();
    check(sb.have_record && sb.persisted.site == AGXW_G17_REFUSAL_SITE_OPEN && sb.persisted.field == 0x140u &&
              sb.persisted.value == 3u && sb.persisted.generation == 0u && sb.persisted_count == 1u,
          "open_refused: record site JOB_OPEN, field 0x140 (prior_vdm) = 3");
    check(e != NULL && e->ddi == AGXW_G17_DDI_JOB_OPEN && e->reason == AGXW_G17_REASON_REFUSAL &&
              e->status == AGXW_G17_TRANSLATE_PRIOR_REFUSED && (e->where & 0xfu) == 2u,
          "open_refused: JOB_OPEN / REFUSAL line after JOB_OPEN_FAILED");
    jm.running = 0;
    end("open-time refusal (prior_vdm) | persisted as site JOB_OPEN");
    boot_end();
}

/* L2: without AgxwPersistRefusedPayload the record keeps no command bytes. */
static void boot_f(void)
{
    struct agxw_g17_uapi_cmd_render c;
    const struct agxw_g17_ddi_entry *e;
    uint8_t digest[32];
    uint32_t n;
    int zero = 1;

    boot_begin("boot-f", 0);
    begin("payload_off");
    triangle_uapi(&c);
    c.base.isp_scissor_base = UINT64_C(0x2000000000);
    n = make_cmd(cmd, &c, sizeof(c));
    refused("payload_off", cmd, n, ++fence, AGXW_G17_TRANSLATE_ADDRESS_RANGE,
            AGXW_G17_TRANSLATE_STEP_COMMAND);
    agxw_g17_sha256(cmd, n, digest);
    for (size_t i = 0; i < sizeof(sb.persisted.bytes); i++)
        zero &= sb.persisted.bytes[i] == 0u;
    check(sb.have_record && sb.persisted.flags == 0u && sb.persisted.captured_bytes == 0u &&
              sb.persisted.command_bytes == n && zero && !memcmp(digest, sb.persisted.sha256, 32),
          "payload_off: switch absent: no command bytes kept (captured 0, bytes zero), the length "
          "and SHA-256 of the %u bytes received are", n);
    check(sb.persisted.translate_status == AGXW_G17_TRANSLATE_ADDRESS_RANGE && sb.persisted.field == 0x30u &&
              sb.persisted.value == UINT64_C(0x2000000000) && sb.persisted.range_refused == 1u &&
              sb.persisted.retained[0] == 256u,
          "payload_off: status, detail and the retained parameters are kept");
    e = &sb.journal.entries[0];
    check(e->ddi == AGXW_G17_DDI_START && (e->detail & AGXW_G17_DDI_START_REFUSED_PAYLOAD) == 0u,
          "payload_off: the START line says the switch was off");
    end("payload switch absent (AgxwPersistRefusedPayload) | no payload bytes; status, detail, sizes, hash");
    boot_end();
}

int main(int argc, char **argv)
{
    size_t bundle_size = 0;
    uint8_t *bundle_data, *rgba;
    char path[1200];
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
        f = fopen(path, "wb");
        fwrite(bundle_data, 1, bundle_size, f);
        fclose(f);
    }
    rgba = synthetic_pixels();
    check(agxw_g17_bundle_parse(bundle_data, bundle_size, &bundle) == 0, "setup: bundle accepted");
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

    know(job), know(job2), know(boot), know(jm.gfx), know(jm.gfx_shadow), know(&sb);
    know(&sb.ledger), know(cmd), know(sim_process_object), know(bundle_data), know(rgba);
    know(&dev_mapper), know(&bundle), know(out_dir), know(&bundle_size);
    open_device_job();
    boot_a();
    boot_b();
    boot_c();
    boot_d();
    boot_f(); /* before boot_e: that one starts a fresh boot model */
    boot_e();
    begin("no_kernel_pointer");
    check(pointer_hits == 0u, "no_kernel_pointer: %u known harness pointers, none in any persisted "
          "record or journal of the six boots", known_count);
    end("every persisted record and journal scanned for the harness's pointers | none (K1)");
    check(m.violations == 0, "the firmware model saw no ordering violation (%d)", m.violations);
    printf("RESULT %s %d\n", failures ? "FAIL" : "PASS", checks);
    return failures ? 1 : 0;
}
