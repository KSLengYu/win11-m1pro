/* SPDX-License-Identifier: MIT */
/*
 * Offline E2E for stage 1, tib_blocks per submit (driver 0.19.19.0,
 * drivers/AppleAgxWddm/FAILURE-MODES-stage1-tib.md).
 *
 * The production job core (agxw_agx3_job.c) runs on the production startup
 * core against this suite's firmware model (replay.c, reused through
 * AGXW_G17_JOB_MODEL_ONLY), through the WDDM calls (open on a device VM,
 * submit, service; split publication). At every draw doorbell the model
 * reads the graph through TTBAT[0] and requires fragment register 0x10051
 * and +0x1f38 to hold the generation's own tib_blocks, +0x1fac to be 0x300
 * under the forced +0x1fb0 = 8, and every other TA and fragment byte to equal
 * generation 1's; it keeps the bytes. Refusal evidence goes through the
 * production refusal core (agxw_g17_refusal_account), as the miniport's
 * AgxwG17rNoteRefusal does.
 *
 *   cube-first: open with the cube shape (sample_size_B 8: tib 4), then a
 *     triangle generation (tib 0), a cube generation (4), one without a
 *     command (repeats 4); refusals of tib 5, tib 8 and a width change; a
 *     triangle after them.
 *   handoff: triangle (0) -> cube (4) -> triangle (0) on VM A, scrub and
 *     rebind, cube (4) -> triangle (0) on VM B.
 *   open-refusal: an open whose first command has tib 8.
 *
 * Writes <out>/stage1/<sequence>-g<N>-<shape>.{ta,fragment}.bin and
 * <out>/stage1/manifest.txt: "<sequence> <generation> <shape> <tib>
 * <sha256 of TA (0x9c0) || fragment (0x2240)>" per generation.
 *
 * usage: stage1 <output-directory> [bundle.bin [linux-output.rgba]]
 */
#define AGXW_G17_JOB_MODEL_ONLY 1
#include "replay.c"
#include "agxw_agx3_refusal.h"

#include <sys/stat.h>

#define CMD_HEADER 8u
#define TA_BYTES 0x9c0u
#define FRAGMENT_BYTES 0x2240u

static char stage1_dir[1024];
static FILE *manifest;
static uint8_t *image;

/* The triangle payload with `sample_size_B` (0: the triangle, tib 0; 8: the
 * cube's BGRA8, tib 4; 10: tib 5; 16: a 16-byte format, tib 8). */
static void shape(struct agxw_g17_uapi_cmd_render *c, uint8_t sample_size)
{
    triangle_uapi(c);
    c->base.sample_size_B = sample_size;
}

/* One WDDM generation: submit, then service to retirement. */
static int generation(const struct agxw_g17_uapi_cmd_render *c, uint64_t tib, uint64_t tag, int refill)
{
    uint64_t got = 0;
    int r;
    jm.tib = tib;
    jm.no_refill = !refill;
    r = agxw_g17_job_submit(job, c, c != NULL ? sizeof(*c) : 0u, tag, NULL);
    if (r != 0)
        return r;
    while ((r = agxw_g17_job_service(job, &got)) == AGXW_G17_JOB_SERVICE_PENDING)
        agxw_g17_boot_sleep(boot, 1000);
    return r == AGXW_G17_JOB_SERVICE_RETIRED && got == tag ? 0 : (r != 0 ? r : -1);
}

/* What one retired generation must show; its descriptors go to the manifest. */
static void verify(const char *seq, uint32_t gen, const char *name, uint64_t tib, int r, uint64_t ttb0)
{
    const struct agxw_g17_job_generation *g =
        job->generation_count != 0u ? &job->generations[job->generation_count - 1u] : NULL;
    static uint8_t both[TA_BYTES + FRAGMENT_BYTES];
    uint8_t digest[32];
    char path[1200];
    FILE *f;
    int drawn = vm_read(ttb0, X_PIXELS, image, AGXW_G17_TRIANGLE_BYTES) == 0 &&
                !memcmp(image, jm.pixels, AGXW_G17_TRIANGLE_BYTES);
    check(r == 0 && job->generation == gen && g != NULL && g->generation == gen && g->status == 0 &&
              !job->faulted && !boot->faulted && drawn,
          "stage1 %s: generation %u (%s, tib %llu) retired, its image in the client's pages (got %d)", seq, gen,
          name, (unsigned long long)tib, r);
    check(gen <= X_TIB_GENERATIONS && jm.tib_ok[gen] && jm.tib_seen[gen][0] == tib && jm.tib_seen[gen][1] == tib,
          "stage1 %s: generation %u's draw doorbell: fragment 0x10051 = %llu, +0x1f38 = %llu (want %llu), "
          "+0x1fac 0x300 under +0x1fb0 8",
          seq, gen, (unsigned long long)jm.tib_seen[gen <= X_TIB_GENERATIONS ? gen : 0][0],
          (unsigned long long)jm.tib_seen[gen <= X_TIB_GENERATIONS ? gen : 0][1], (unsigned long long)tib);
    check(gen <= X_TIB_GENERATIONS && jm.rest_ok[gen] && m.violations == 0 && !jm.state_broken,
          "stage1 %s: generation %u: every other TA and fragment byte equals generation 1's (stamps masked); "
          "deflake page as the open made it; no model violation (%d)",
          seq, gen, m.violations);
    check(g != NULL && g->tib_blocks == tib && job->parameters.tib_blocks == tib,
          "stage1 %s: generation %u's record and the job's parameters say tib %llu (got %u)", seq, gen,
          (unsigned long long)tib, g != NULL ? g->tib_blocks : 0xffffffffu);
    if (gen > X_TIB_GENERATIONS)
        return;
    memcpy(both, jm.ta_at[gen], TA_BYTES);
    memcpy(both + TA_BYTES, jm.fragment_at[gen], FRAGMENT_BYTES);
    agxw_g17_sha256(both, sizeof(both), digest);
    snprintf(path, sizeof(path), "%s/%s-g%u-%s.ta.bin", stage1_dir, seq, gen, name);
    if ((f = fopen(path, "wb")) != NULL)
    {
        fwrite(jm.ta_at[gen], 1, TA_BYTES, f);
        fclose(f);
    }
    snprintf(path, sizeof(path), "%s/%s-g%u-%s.fragment.bin", stage1_dir, seq, gen, name);
    if ((f = fopen(path, "wb")) != NULL)
    {
        fwrite(jm.fragment_at[gen], 1, FRAGMENT_BYTES, f);
        fclose(f);
    }
    fprintf(manifest, "%s %u %s %llu ", seq, gen, name, (unsigned long long)tib);
    for (int i = 0; i < 32; i++)
        fprintf(manifest, "%02x", digest[i]);
    fputc('\n', manifest);
}

/* The miniport's account of a refusal (AgxwG17rNoteRefusal): the REFUSAL
 * line and the persisted record, from the job's evidence. */
static void account(const char *what, const struct agxw_g17_uapi_cmd_render *c, uint32_t site, uint32_t mismatch,
                    uint64_t was, uint64_t now, uint32_t compared)
{
    static uint8_t cmd[CMD_HEADER + sizeof(struct agxw_g17_uapi_cmd_render)];
    static struct agxw_g17_refusal_ledger ledger;
    struct agxw_g17_refusal_origin o;
    struct agxw_g17_refusal_note note;
    const struct agxw_g17_refusal_record *rec = &ledger.record;
    const uint32_t bit = 1u << (mismatch - 1u);
    memset(cmd, 0, sizeof(cmd));
    cmd[2] = (uint8_t)sizeof(*c), cmd[3] = (uint8_t)(sizeof(*c) >> 8);
    cmd[4] = cmd[5] = cmd[6] = cmd[7] = 0xff;
    memcpy(cmd + CMD_HEADER, c, sizeof(*c));
    memset(&o, 0, sizeof(o));
    o.site = site, o.generation = job->generation, o.fence = 0x5100u, o.vm_slot = 1, o.ttbat_context = X_CTX;
    agxw_g17_refusal_ledger_init(&ledger);
    agxw_g17_refusal_account(&ledger, cmd, sizeof(cmd), &job->refusal, &o, &note);
    check(note.journal && note.captured && note.count == 1u && note.status == 0 &&
              ((note.where >> 4) & 7u) == mismatch && ((note.where >> 7) & 0x1fu) == bit &&
              (note.where & AGXW_G17_REFUSAL_WHERE_JOB_CHECK) == 0u &&
              (note.where & AGXW_G17_REFUSAL_WHERE_RANGE) == 0u &&
              ((note.where >> 16) & 0xfffu) == AGXW_G17_REFUSAL_WHERE_NO_FIELD &&
              (note.where & 0xfu) == AGXW_G17_TRANSLATE_STEP_DONE && note.detail == (was | (now << 32)),
          "stage1 %s: REFUSAL line: status 0, where 0x%x (step accepted, [6:4] = %u %s, mask 0x%x, no payload "
          "field), detail 0x%llx = retained %llu | command %llu << 32",
          what, note.where, mismatch, mismatch == 5u ? "tib_blocks" : mismatch == 1u ? "width" : "?", bit,
          (unsigned long long)note.detail, (unsigned long long)was, (unsigned long long)now);
    check(rec->magic == AGXW_G17_REFUSAL_MAGIC && rec->site == site && rec->job_status == AGXW_G17_JOB_ERR_TRANSLATE &&
              rec->translate_status == 0 && rec->job_check == 0u && rec->mismatch == mismatch &&
              rec->mismatch_mask == bit && rec->retained[mismatch - 1u] == was &&
              rec->command[mismatch - 1u] == now && rec->compared == compared &&
              rec->field == AGXW_G17_REFUSAL_NO_FIELD && rec->command_bytes == sizeof(cmd),
          "stage1 %s: the persisted record (AgxwRefusalRecord) names parameter %u with retained %llu and "
          "command %llu, compared %u", what, mismatch, (unsigned long long)was, (unsigned long long)now, compared);
}

/* A submit refused before any write, with the evidence and the line. */
static void refused(const char *what, const struct agxw_g17_uapi_cmd_render *c, uint32_t mismatch, uint64_t was,
                    uint64_t now, uint32_t compared)
{
    static uint8_t before[0x8000], after[sizeof(before)]; /* TA at +0, fragment at +0x4000 */
    const int doorbells = jm.doorbells;
    const uint32_t count = job->generation_count, gen = job->generation;
    const struct agxw_g17_job_generation last = job->generations[count - 1u];
    const struct agxw_g17_job_refusal *e = &job->refusal;
    int r, same;
    xread(0, X_JOB_HIGH, before, sizeof(before));
    r = agxw_g17_job_submit(job, c, sizeof(*c), 0x5100u, NULL);
    xread(0, X_JOB_HIGH, after, sizeof(after));
    same = !memcmp(before, after, sizeof(before));
    check(r == AGXW_G17_JOB_ERR_TRANSLATE && jm.doorbells == doorbells && job->generation_count == count &&
              job->generation == gen && !memcmp(&last, &job->generations[count - 1u], sizeof(last)) &&
              job->succeeded && job->inflight_generation == 0u && job->trace.failed_stage == 0u && same &&
              !job->faulted,
          "stage1 %s: refused ERR_TRANSLATE before any write: no doorbell; generation %u, its record, the TA and "
          "fragment bytes and the trace unchanged (got %d)", what, gen, r);
    check(e->status == AGXW_G17_JOB_ERR_TRANSLATE && e->translate_status == 0 && e->job_check == 0u &&
              e->mismatch == mismatch && e->mismatch_mask == (1u << (mismatch - 1u)) &&
              e->retained[mismatch - 1u] == was && e->command[mismatch - 1u] == now && e->compared == compared,
          "stage1 %s: job->refusal: translator accepted, mismatch %u, mask 0x%x, retained %llu, command %llu, "
          "compared %u (got %u/0x%x/%llu/%llu/%u)",
          what, mismatch, 1u << (mismatch - 1u), (unsigned long long)was, (unsigned long long)now, compared,
          e->mismatch, e->mismatch_mask, (unsigned long long)e->retained[mismatch - 1u],
          (unsigned long long)e->command[mismatch - 1u], e->compared);
    account(what, c, AGXW_G17_REFUSAL_SITE_SUBMIT, mismatch, was, now, compared);
}

/* Open on the harness's device VM; the owner publishes TTBAT[5]. */
static int open_on(struct agxw_kernel_uat_mapper *mapper, uint64_t ttb0, uint64_t ttb1,
                   const struct agxw_g17_uapi_cmd_render *c)
{
    struct agxw_g17_job_vm vm;
    int r;
    vm.mapper = mapper, vm.context = X_CTX, vm.ttb0 = ttb0, vm.ttb1 = ttb1;
    r = agxw_g17_job_open(job, boot, &job_ops, jm.gfx, &vm, c, sizeof(*c));
    return r == 0 ? agxw_g17_boot_publish_context(boot, X_CTX, ttb0, ttb1) : r;
}

static void cube_first(void)
{
    struct jknobs k = {.split = 1};
    struct agxw_g17_uapi_cmd_render cube, triangle, tib5, tib8, msaa2, wide;
    static struct agxw_g17_job_request plan[AGXW_G17_JOB_PLAN_MAX];
    uint64_t ttb0 = 0, ttb1 = 0;
    uint32_t n;
    int r, same;
    shape(&cube, 8), shape(&triangle, 0), shape(&tib5, 10), shape(&tib8, 16);
    /* Translator-accepted 2-sample layout (translate.c:487-489); its
     * tib_blocks is samples << 16 (translate.c:716-719), over the cap. */
    shape(&msaa2, 8), msaa2.base.samples = 2u, msaa2.base.ppp_multisamplectl = 0x44ccu;
    shape(&wide, 8), wide.base.width_px = 128u;
    job_ops.split_delay_us = 100;
    check(start(&k, NULL) == 0 && boot->running && device_vm(&ttb0, &ttb1, 0, 0) == 0,
          "stage1 cube-first: startup reached RUNNING, client pages mapped in a device VM");
    /* 1. The job opens with the cube (the boot's first process is the cube). */
    jm.tib = 4u, jm.record = 1, jm.recorded = 0;
    r = open_on(&dev_mapper, ttb0, ttb1, &cube);
    jm.record = 0;
    check(r == 0 && job->published && job->parameters.tib_blocks == 4u && job->parameters.width == 256u &&
              m.violations == 0,
          "stage1 cube-first: open with the cube shape (sample_size_B 8): accepted, tib_blocks 4; the model's "
          "install check expects tib 4 in the fragment it reads (got %d)", r);
    /* Failure mode 10: tib is no input of the prewarm plan. */
    n = agxw_g17_job_memory_plan(256u, 256u, 1u, 32u, 32u, plan, AGXW_G17_JOB_PLAN_MAX);
    same = n != 0u && n == jm.recorded && n == job->trace.allocations;
    for (uint32_t i = 0; same && i < n; i++)
        same = plan[i].purpose == jm.log[i].purpose && plan[i].bytes == jm.log[i].bytes;
    check(same, "stage1 cube-first: the cube open's %u allocations equal agxw_g17_job_memory_plan(256, 256, 1, "
                "32, 32): the WDDM prewarm pool is hit as for the triangle", n);
    r = generation(&cube, 4u, 0x5101u, 1);
    verify("cube-first", 1u, "cube", 4u, r, ttb0);
    /* 2. A triangle generation (tib 0): 0.19.18.0 refused this. */
    r = generation(&triangle, 0u, 0x5102u, 0);
    verify("cube-first", 2u, "triangle", 0u, r, ttb0);
    /* 3. The cube again (tib 4). */
    r = generation(&cube, 4u, 0x5103u, 0);
    verify("cube-first", 3u, "cube", 4u, r, ttb0);
    /* 4. No command: the template repeats generation 3's encoding. */
    r = generation(NULL, 4u, 0x5104u, 0);
    verify("cube-first", 4u, "cube", 4u, r, ttb0);
    /* 5. Refusals at a retired generation (failure modes 1, 3, 4, 5). */
    refused("cube-first tib 5 (sample_size_B 10)", &tib5, AGXW_G17_JOB_MISMATCH_TIB_BLOCKS, 4u, 5u, 0u);
    refused("cube-first tib 8 (sample_size_B 16)", &tib8, AGXW_G17_JOB_MISMATCH_TIB_BLOCKS, 4u, 8u, 0u);
    /* 0.47.12.0: 2x/4x MSAA (admitted at sample_size_B == 8, matching +0x1fb0 = 8)
     * encodes tib_blocks = samples << 16 and is accepted by check_command(compare=0). */
    {
        struct agxw_g17_uapi_cmd_render msaa4;
        struct agxw_g17_job_refusal cm2, cm4;
        shape(&msaa4, 8), msaa4.base.samples = 4u, msaa4.base.utile_height_px = 16u,
            msaa4.base.ppp_multisamplectl = UINT64_C(0xeaa26e26);
        int rm2 = agxw_g17_job_check_command(job, &msaa2, sizeof(msaa2), 0, NULL, NULL, &cm2);
        int rm4 = agxw_g17_job_check_command(job, &msaa4, sizeof(msaa4), 0, NULL, NULL, &cm4);
        check(rm2 == 0 && cm2.status == 0 && rm4 == 0 && cm4.status == 0,
              "stage1 cube-first 2x/4x MSAA (tib samples << 16): accepted (got %d/%d)", rm2, rm4);
    }
    check(job->refusal.mismatch_mask == (1u << (AGXW_G17_JOB_MISMATCH_TIB_BLOCKS - 1u)) &&
              job->refusal.compared == 0u && job->refusal.command[0] == 0u, /* job.c:747-750: filled only when compared */
          "stage1 cube-first tib8 refusal: only tib_blocks flagged; shapes are not compared or recorded since 5b271c9 "
          "(width retained %llu, command %llu)",
          (unsigned long long)job->refusal.retained[0], (unsigned long long)job->refusal.command[0]);
    {
        /* The public compare (agxw_g17_job_check_command, used by the offline
         * refusal replay tool) still compares width..utile_config and never
         * tib_blocks (failure modes 1 and 4); submit stopped asking for it. */
        struct agxw_g17_job_refusal cw, ct;
        int rw = agxw_g17_job_check_command(job, &wide, sizeof(wide), 1, NULL, NULL, &cw);
        int rt = agxw_g17_job_check_command(job, &triangle, sizeof(triangle), 1, NULL, NULL, &ct);
        check(rw == AGXW_G17_JOB_ERR_TRANSLATE && cw.compared == 1u &&
                  cw.mismatch == AGXW_G17_JOB_MISMATCH_WIDTH && cw.mismatch_mask == 1u &&
                  cw.retained[0] == 256u && cw.command[0] == 128u && cw.retained[4] == 4u && cw.command[4] == 4u &&
                  rt == 0 && ct.compared == 1u && ct.mismatch_mask == 0u && ct.retained[4] == 4u &&
                  ct.command[4] == 0u,
              "stage1 cube-first compare API: width 256 -> 128 flagged alone; tib 4 -> 0 not compared "
              "(got %d/%u/0x%x, %d/0x%x)", rw, cw.mismatch, cw.mismatch_mask, rt, ct.mismatch_mask);
    }
    /* 6. The session continues: a triangle after the refusals. */
    r = generation(&triangle, 0u, 0x5105u, 0);
    verify("cube-first", 5u, "triangle", 0u, r, ttb0);
    jm.running = 0;
    job_ops.split_delay_us = 0;
}

static void handoff(void)
{
    struct jknobs k = {.split = 1};
    struct agxw_g17_uapi_cmd_render cube, triangle;
    struct agxw_g17_job_vm vmb;
    uint64_t a0 = 0, a1 = 0, b0 = 0, b1 = 0;
    int r;
    shape(&cube, 8), shape(&triangle, 0);
    job_ops.split_delay_us = 100;
    check(start(&k, NULL) == 0 && boot->running && device_vm(&a0, &a1, 0, 0) == 0 &&
              device_vm_on(&dev_mapper_b, &b0, &b1, 0, 0) == 0,
          "stage1 handoff: startup reached RUNNING; client pages mapped in VM A and in VM B");
    jm.tib = 0u;
    r = open_on(&dev_mapper, a0, a1, &triangle);
    check(r == 0 && job->parameters.tib_blocks == 0u, "stage1 handoff: VM A opens with the triangle, tib 0 (got %d)",
          r);
    r = generation(&triangle, 0u, 0x5201u, 1);
    verify("handoff", 1u, "triangle", 0u, r, a0);
    r = generation(&cube, 4u, 0x5202u, 0);
    verify("handoff", 2u, "cube", 4u, r, a0);
    r = generation(&triangle, 0u, 0x5203u, 0);
    verify("handoff", 3u, "triangle", 0u, r, a0);
    /* DestroyDevice A, the scrub, B published in the job's slot, the rebind. */
    r = agxw_g17_boot_redirect_context(boot, X_CTX, a1, a1);
    if (r == 0)
        r = agxw_g17_job_scrub(job);
    if (r == 0)
        r = agxw_g17_boot_replace_context(boot, X_CTX, b0, b1);
    vmb.mapper = &dev_mapper_b, vmb.context = X_CTX, vmb.ttb0 = b0, vmb.ttb1 = b1;
    if (r == 0)
        r = agxw_g17_job_rebind(job, &vmb);
    check(r == 0 && job->handoffs == 1u && job->scrubs == 1u && job->needs_command && job->vm == &dev_mapper_b &&
              region_is(0, X_JOB_HIGH, 0x8000, 0),
          "stage1 handoff: A scrubbed (descriptors zero), B rebound on slot 5; B's first generation needs a "
          "command (got %d)", r);
    check(agxw_g17_job_submit(job, NULL, 0, 0x5204u, NULL) == AGXW_G17_JOB_ERR_STATE,
          "stage1 handoff: B's first generation without a command is refused STATE");
    r = generation(&cube, 4u, 0x5204u, 1);
    verify("handoff", 4u, "cube", 4u, r, b0);
    r = generation(&triangle, 0u, 0x5205u, 0);
    verify("handoff", 5u, "triangle", 0u, r, b0);
    jm.running = 0;
    job_ops.split_delay_us = 0;
}

static void open_refusal(void)
{
    struct jknobs k = {.split = 1};
    struct agxw_g17_uapi_cmd_render tib8, cube;
    uint64_t ttb0 = 0, ttb1 = 0;
    int r;
    shape(&tib8, 16), shape(&cube, 8);
    job_ops.split_delay_us = 100;
    check(start(&k, NULL) == 0 && boot->running && device_vm(&ttb0, &ttb1, 0, 0) == 0,
          "stage1 open-refusal: startup reached RUNNING, client pages mapped in a device VM");
    jm.tib = 8u;
    r = open_on(&dev_mapper, ttb0, ttb1, &tib8);
    check(r == AGXW_G17_JOB_ERR_TRANSLATE && job->trace.allocations == 0u && jm.doorbells == 0 &&
              !job->published && job->trace.failed_stage == AGXW_G17_JOB_STAGE_TRANSLATE &&
              job->trace.detail == 6u && ld64(m.ttbs, X_CTX * 16) == 0,
          "stage1 open-refusal: an open whose first command has tib 8 is refused ERR_TRANSLATE at TRANSLATE "
          "(detail 6) before any allocation, doorbell or TTBAT write (got %d, %u allocations)", r,
          job->trace.allocations);
    check(job->refusal.status == AGXW_G17_JOB_ERR_TRANSLATE && job->refusal.translate_status == 0 &&
              job->refusal.mismatch == AGXW_G17_JOB_MISMATCH_TIB_BLOCKS && job->refusal.mismatch_mask == 0x10u &&
              job->refusal.retained[4] == 0u && job->refusal.command[4] == 8u && job->refusal.compared == 0u,
          "stage1 open-refusal: job->refusal names tib_blocks: retained 0 (no job yet), command 8");
    account("open-refusal", &tib8, AGXW_G17_REFUSAL_SITE_OPEN, AGXW_G17_JOB_MISMATCH_TIB_BLOCKS, 0u, 8u, 0u);
    memset(job, 0, sizeof(*job));
    jm.tib = 4u;
    r = open_on(&dev_mapper, ttb0, ttb1, &cube);
    check(r == 0 && job->published && m.violations == 0,
          "stage1 open-refusal: the slot stays free: the cube opens next on the same VM (got %d)", r);
    jm.running = 0;
    job_ops.split_delay_us = 0;
}

int main(int argc, char **argv)
{
    char path[1200];
    size_t bundle_size = 0, rgba_size = 0;
    uint8_t *bundle_data, *rgba;
    FILE *f;

    if (argc < 2)
        return 2;
    setvbuf(stdout, NULL, _IOLBF, 0);
    job = calloc(1, sizeof(*job));
    job2 = calloc(1, sizeof(*job2));
    boot = calloc(1, sizeof(*boot));
    image = malloc(AGXW_G17_TRIANGLE_BYTES);
    jm.gfx = calloc(1, 0x134000);
    jm.gfx_shadow = calloc(1, 0x134000);
    bundle_data = argc > 2 ? slurp(argv[2], &bundle_size) : NULL;
    if (bundle_data == NULL)
    {
        bundle_data = synthetic_bundle(&bundle_size);
        snprintf(path, sizeof(path), "%s/synthetic-bundle.bin", argv[1]);
        if ((f = fopen(path, "wb")) != NULL)
        {
            fwrite(bundle_data, 1, bundle_size, f);
            fclose(f);
        }
    }
    rgba = argc > 3 ? slurp(argv[3], &rgba_size) : NULL;
    if (rgba == NULL || rgba_size != AGXW_G17_TRIANGLE_BYTES)
        rgba = synthetic_pixels();
    check(agxw_g17_bundle_parse(bundle_data, bundle_size, &bundle) == 0, "stage1 setup: bundle accepted");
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
    snprintf(stage1_dir, sizeof(stage1_dir), "%s/stage1", argv[1]);
    mkdir(stage1_dir, 0755);
    snprintf(path, sizeof(path), "%s/manifest.txt", stage1_dir);
    manifest = fopen(path, "w");
    if (job == NULL || job2 == NULL || boot == NULL || image == NULL || jm.gfx == NULL || jm.gfx_shadow == NULL ||
        manifest == NULL)
        return 2;
    cube_first();
    handoff();
    open_refusal();
    fclose(manifest);
    printf("RESULT %s %d\n", failures ? "FAIL" : "PASS", checks);
    return failures ? 1 : 0;
}
