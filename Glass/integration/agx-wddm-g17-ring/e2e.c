/* SPDX-License-Identifier: MIT */
/*
 * Offline E2E for the G17 generation ring (driver 0.19.21.0,
 * drivers/AppleAgxWddm/FAILURE-MODES-g17-compute.md section O).
 *
 * The production job core runs the way the compute-km E2E runs it: on the
 * production startup core, against the job suite's firmware model (queue 12
 * included, the pointer heads now wrapping at 0x500 as the KMD's ring does),
 * with the miniport's routing, refusal evidence, TIB lines, TDR and stall
 * probe mirrored by compute-km's km_* (that file is included whole; its
 * main is left out). Each boot goes past generation 64, the old cap, at
 * least once:
 *
 *   a  ring-long:    700 render generations (tib 0 and 4 alternating every
 *                    50) and about 470 computes (fill and WSI-copy shapes):
 *                    the record ring wraps 10 times, the outer ring about
 *                    7 times, the SKSM slots twice, the render and queue-12
 *                    pointer rings once; a tib-8 render refusal and a
 *                    92-byte compute refusal in the middle.
 *   b  ring-fault:   a recovery report at render generation 131.
 *   c  ring-tdr:     render generation 129 (the second reuse of slot 0)
 *                    hangs; dxgkrnl's TDR at 2 s.
 *   d  ring-handoff: device A draws 70 generations, is destroyed, the job is
 *                    scrubbed and rebound to device B, which draws 70 more.
 *   e  ring-cap:     a white-box fast-forward of the job and the model to
 *                    generation 0xfffffc, three generations to 0xffffff,
 *                    then the clean refusal.
 *
 * Each boot writes what the miniport persists (journal.bin, registry.txt
 * with AgxwJobGenerations, record.bin) plus generations.bin and
 * expect.txt (the window the decoder must find) for run.py.
 *
 * usage: e2e <output-directory> [bundle.bin [linux-output.rgba]]
 */
#define AGXW_G17_COMPUTE_KM_NO_MAIN 1
#include "../agx-wddm-g17-compute-km/e2e.c"

#define RING_SLOTS AGXW_G17_JOB_GENERATIONS
#define RING_RENDERS 700u
#define RING_TIB_PERIOD 50u

/* ---- Per-generation record checks (aggregated: one check per boot) ---------------------- */

static struct
{
    uint32_t checked, bad, first_bad, tib_lines, tib_bad, unchanged, changed;
    char why[200];
} rk;

static void ring_bad(uint32_t g, const char *why)
{
    if (rk.bad++ == 0u)
    {
        rk.first_bad = g;
        snprintf(rk.why, sizeof(rk.why), "%s", why);
    }
}

/* F113, F116, F124: generation g just retired (its tib `tib`): its record is
 * slot (g - 1) % 64, finished, its own; the count is min(g, 64); the record
 * of g - 64 is gone. */
static void ring_record(uint32_t g, uint32_t tib)
{
    const struct agxw_g17_job_generation *r = agxw_g17_job_generation_record(job, g);
    rk.checked++;
    if (r == NULL || r != &job->generations[(g - 1u) % RING_SLOTS])
        ring_bad(g, "no record in slot (g - 1) % 64");
    else if (r->generation != g || r->status != 0 || r->polls == 0u || r->draw_counter == 0u ||
             r->done_counter <= r->draw_counter)
        ring_bad(g, "record not this generation's finished one");
    else if (r->tib_blocks != tib)
        ring_bad(g, "record tib differs");
    else if (job->generation_count != (g < RING_SLOTS ? g : RING_SLOTS))
        ring_bad(g, "generation_count is not min(g, 64)");
    else if (g > RING_SLOTS && agxw_g17_job_generation_record(job, g - RING_SLOTS) != NULL)
        ring_bad(g, "the record of g - 64 is still there");
}

/* F119: the newest TIB line (later lines of the same render, such as its
 * first SERVICE / OK, may follow it) names g and its record's tib. */
static void ring_tib_line(uint32_t g)
{
    const struct agxw_g17_ddi_entry *e = NULL;
    const struct agxw_g17_job_generation *r = agxw_g17_job_generation_record(job, g);
    for (uint32_t back = 1; back <= 8u && back <= kb.journal.total && e == NULL; back++)
    {
        const struct agxw_g17_ddi_entry *x =
            &kb.journal.entries[(kb.journal.total - back) % AGXW_G17_DDI_JOURNAL_ENTRIES];
        if (x->reason == AGXW_G17_REASON_TIB)
            e = x;
    }
    rk.tib_lines++;
    if (e == NULL || (uint32_t)(e->detail >> 32) != g || r == NULL || r->tib_blocks != (uint32_t)(e->detail & 0xffffu))
        rk.tib_bad++;
}

/* One render generation through the miniport mirror (render_ok), then its
 * record and, when the tib changed, its TIB line. `no_refill` -1 keeps
 * render_ok's rule; 0 is device B's first generation (its pages hold 0xa5). */
static int ring_render_with(uint8_t sample, int no_refill)
{
    static uint8_t cmd[CMD_MAX];
    const uint32_t g = job->generation + 1u, tib = sample == 8u ? 4u : 0u,
                   lines = kb.want_reason[AGXW_G17_REASON_TIB];
    int ok;
    if (no_refill < 0)
        ok = render_ok("ring render", sample, ++fence);
    else
    {
        const uint32_t n = render_cmd(cmd, sample);
        int32_t s;
        int r;
        jm.tib = tib, jm.no_refill = no_refill;
        s = km_submit(cmd, n, ++fence);
        r = km_run(400000);
        ok = s == KM_SUCCESS && r == 0 && job->generation == g && !kb.lost && m.violations == 0 &&
             kb.reported[kb.nreported - 1u] == fence;
        check(ok, "render generation %u (sample_size_B %u) retired and reported (fence %u; got s 0x%08x r %d)", g,
              sample, fence, (uint32_t)s, r);
    }
    if (!ok)
    {
        ring_bad(g, "render did not retire");
        return 0;
    }
    ring_record(g, tib);
    if (kb.want_reason[AGXW_G17_REASON_TIB] != lines)
        ring_tib_line(g);
    return 1;
}
static int ring_render(uint8_t sample)
{
    return ring_render_with(sample, -1);
}
static uint8_t ring_sample(uint32_t g)
{
    return (g / RING_TIB_PERIOD) % 2u ? 8u : 0u;
}

/* A compute between renders; F121: the last render's record is untouched. */
static int ring_compute(uint8_t *cmd, uint32_t n, uint64_t base, uint64_t end)
{
    const struct agxw_g17_job_generation *r = agxw_g17_job_generation_record(job, job->generation);
    struct agxw_g17_job_generation before;
    const uint32_t count = job->generation_count, cgen = job->compute_generation;
    if (r == NULL)
        return 0;
    before = *r;
    compute_ok("ring compute", cmd, n, ++fence, base, end);
    if (job->compute_generation != cgen + 1u || kb.lost)
    {
        ring_bad(job->generation, "compute did not retire");
        return 0;
    }
    if (memcmp(&before, r, sizeof(before)) != 0 || job->generation_count != count)
        rk.changed++, ring_bad(job->generation, "a compute changed the render's record");
    else
        rk.unchanged++;
    return 1;
}

static uint8_t window_before[RING_SLOTS * sizeof(struct agxw_g17_job_generation)];
static uint32_t count_before;
static void window_snapshot(void)
{
    memcpy(window_before, job->generations, sizeof(window_before));
    count_before = job->generation_count;
}
static int window_unchanged(void)
{
    return job->generation_count == count_before && !memcmp(window_before, job->generations, sizeof(window_before));
}

/* expect.txt: the window the decoder must find. */
static void expect_window(uint32_t oldest, uint32_t newest, const char *unfinished, const char *failed)
{
    fprintf(kb.expect, "window=%u-%u\nunfinished=%s\nfailed=%s\nnewest_generation=%u\n", oldest, newest,
            unfinished, failed, job->generation);
}

static void ring_summary(const char *name, uint32_t want_checked)
{
    check(rk.bad == 0u && rk.checked == want_checked,
          "%s: %u render records checked when they retired: each in slot (g - 1) %% 64, its own generation, "
          "finished, its tib, generation_count min(g, 64), g - 64's record gone (F113, F116, F124; %u bad, first "
          "at generation %u: %s)",
          name, rk.checked, rk.bad, rk.first_bad, rk.bad ? rk.why : "-");
}

/* ---- Client streams ------------------------------------------------------------------------- */

static uint64_t s_fill, s_copy, s_two;
static uint8_t c_fill[CMD_MAX], c_copy[CMD_MAX], c_two[CMD_MAX];
static uint32_t n_fill, n_copy, n_two;

static void ring_streams(void)
{
    uint32_t w[24];
    s_fill = one_dispatch(0, P_FILL, BARRIER_STRONG);
    s_copy = one_dispatch(1, P_COPY, BARRIER_WEAK);
    launch(w, P_FILL), w[10] = BARRIER_WEAK;
    launch(w + 11, P_FILL), w[21] = BARRIER_STRONG, w[22] = TERMINATE;
    s_two = stream(7, w, 23);
    effect(P_FILL, 0, FILL_VA, 0, PAGE, 0x13579bdfu);
    effect(P_COPY, 1, PRESENT_VA, X_PIXELS, AGXW_G17_TRIANGLE_BYTES, 0);
    n_fill = compute_cmd(c_fill, s_fill, s_fill + 48u, 128u, 0xffffu, 0xffffu);
    n_copy = compute_cmd(c_copy, s_copy, s_copy + 48u, 128u, 0, 0);
    n_two = compute_cmd(c_two, s_two, s_two + 92u, 128u, 0xffffu, 0xffffu);
}
/* The mixed step: render g, then a compute unless g % 3 == 0 (fill and copy alternating). */
static int ring_step(void)
{
    const uint32_t g = job->generation + 1u;
    if (!ring_render(ring_sample(g)))
        return 0;
    if (g % 3u == 0u)
        return 1;
    return (job->compute_generation % 2u) ? ring_compute(c_copy, n_copy, s_copy, s_copy + 48u)
                                          : ring_compute(c_fill, n_fill, s_fill, s_fill + 48u);
}

/* ---- Boots ---------------------------------------------------------------------------------- */

/* a: well past every ring, with a render and a compute refusal in the middle. */
static void sequence_long(void)
{
    static uint8_t bad[CMD_MAX];
    uint32_t outer_records = 0, wanted_tib_lines = 0, last_tib = 0xffffu;
    int refused_render = 0, refused_compute = 0;

    boot_begin("boot-a-ring-long", (struct jknobs){0});
    kb.persist_generations = 1;
    memset(&rk, 0, sizeof(rk));
    ring_streams();
    begin("ring_long_mixed");
    while (job->generation < RING_RENDERS && !kb.lost && failures == case_failures_at)
    {
        const uint32_t g = job->generation + 1u, tib = ring_sample(g) == 8u ? 4u : 0u;
        if (g == 200u && !refused_render)
        {
            /* F120: a tib-8 render (sample_size_B 16) refused after three wraps. */
            const uint32_t n = render_cmd(bad, 16), doorbells = (uint32_t)jm.doorbells;
            int32_t s;
            window_snapshot();
            s = km_submit(bad, n, ++fence);
            check(s == KM_INVALID_PARAMETER && window_unchanged() && (uint32_t)jm.doorbells == doorbells &&
                      !kb.lost && !job->faulted && job->generation == 199u && kb.have_record &&
                      kb.persisted.generation == 199u &&
                      kb.persisted.mismatch == AGXW_G17_JOB_MISMATCH_TIB_BLOCKS &&
                      kb.persisted.command[AGXW_G17_JOB_MISMATCH_TIB_BLOCKS - 1u] == 8u,
                  "ring: a tib-8 render after generation 199 refused STATUS_INVALID_PARAMETER: no doorbell, the record "
                  "ring and generation_count byte-identical, the persisted refusal record names generation 199 and "
                  "tib 8 (F120; got 0x%08x, record generation %u)",
                  (uint32_t)s, kb.persisted.generation);
            refused_render = 1;
        }
        if (g == 300u && !refused_compute)
        {
            /* F120: the compute evidence after several outer-ring wraps. */
            int32_t s;
            const struct agxw_g17_job_refusal *e = &kb.last_evidence;
            window_snapshot();
            s = km_submit(c_two, n_two, ++fence);
            check(s == KM_NOT_SUPPORTED && window_unchanged() && e->job_check == AGXW_G17_JOB_CHECK_COMPUTE &&
                      e->retained[0] == 299u && e->retained[1] == job->compute_generation &&
                      e->retained[2] == job->outer_head && e->retained[3] == 1u && job->compute_generation > 64u,
                  "ring: a 92-byte compute after render generation 299 and compute generation %u refused "
                  "STATUS_NOT_SUPPORTED; its evidence names render generation 299, compute generation %u, outer "
                  "head %u (generation numbers and the ring position, never a slot), the record ring unchanged "
                  "(F120; got 0x%08x, retained %llu/%llu/%llu)",
                  job->compute_generation, job->compute_generation, job->outer_head, (uint32_t)s,
                  (unsigned long long)e->retained[0], (unsigned long long)e->retained[1],
                  (unsigned long long)e->retained[2]);
            refused_compute = 1;
        }
        if (tib != last_tib)
            wanted_tib_lines++, last_tib = tib;
        if (!ring_step())
            break;
    }
    outer_records = 2u + 2u * job->generation + job->compute_generation + 1u;
    ring_summary("ring-long", RING_RENDERS);
    check(job->generation == RING_RENDERS && job->compute_generation >= 427u && job->generation_count == RING_SLOTS &&
              !kb.lost && !job->faulted && m.violations == 0 && refused_render && refused_compute,
          "ring-long: %u render and %u compute generations on one job: the record ring wrapped %u times, the outer "
          "ring (%u records) %u times, render and queue 12 past SKSM slot reuse (256) and the pointer-ring wrap "
          "(427); no fault, no model violation (F113, F114)",
          job->generation, job->compute_generation, job->generation / RING_SLOTS, outer_records,
          outer_records / 256u);
    check(rk.unchanged + rk.changed == job->compute_generation && rk.changed == 0u,
          "ring-long: every one of %u computes left the render record before it byte-identical (F121)",
          job->compute_generation);
    check(rk.tib_lines == wanted_tib_lines && rk.tib_bad == 0u &&
              kb.want_reason[AGXW_G17_REASON_TIB] == wanted_tib_lines,
          "ring-long: %u TIB lines, one per tib change, each naming its generation and that generation's record "
          "tib (F119; %u bad)",
          rk.tib_lines, rk.tib_bad);
    expect_window(RING_RENDERS - RING_SLOTS + 1u, RING_RENDERS, "none", "none");
    fprintf(kb.expect, "tib_lines=%u\n", wanted_tib_lines);
    end("F113, F114, F116, F119, F120, F121, F124: 700 renders and 467 computes, refusals in the middle");
    boot_end();
}

/* b: a GPU fault past the first wraps. */
static void sequence_fault(void)
{
    static uint8_t cmd[CMD_MAX];
    uint32_t n;
    int32_t s;
    int r;
    const struct agxw_g17_job_generation *f;

    boot_begin("boot-b-ring-fault", (struct jknobs){0});
    kb.persist_generations = 1;
    memset(&rk, 0, sizeof(rk));
    ring_streams();
    begin("ring_fault_after_wrap");
    while (job->generation < 130u && !kb.lost && failures == case_failures_at)
        if (!ring_step())
            break;
    ring_summary("ring-fault", 130u);
    jm.k.recovery_next = 1; /* the firmware's recovery report at the next draw */
    n = render_cmd(cmd, ring_sample(131u));
    jm.tib = ring_sample(131u) == 8u ? 4u : 0u, jm.no_refill = 1;
    s = km_submit(cmd, n, ++fence);
    r = km_run(400000);
    f = agxw_g17_job_generation_record(job, 131u);
    check(s == KM_SUCCESS && r == AGXW_G17_JOB_ERR_FIRMWARE && kb.lost && job->faulted && boot->faulted &&
              kb.reported[kb.nreported - 1u] == fence && kb.reported_state[kb.nreported - 1u] == F_FAULTED &&
              f == &job->generations[2] && f->status == AGXW_G17_JOB_ERR_FIRMWARE && f->done_counter != 0u &&
              job->generation == 130u && job->generation_count == RING_SLOTS &&
              agxw_g17_job_generation_record(job, 67u) == NULL &&
              agxw_g17_job_generation_record(job, 68u) == &job->generations[3],
          "ring-fault: a recovery report during generation 131 loses the device; slot 2 holds 131 with ERR_FIRMWARE, "
          "slot 3 holds 68, generation 67's record gone, the fence reported faulted (F125; got r %d)",
          r);
    expect_window(68u, 131u, "none", "131");
    end("F125: a fault in generation 131 lands in its own slot");
    boot_end();
}

/* c: a TDR during the generation that reuses slot 0 the second time. */
static void sequence_tdr_wrap(void)
{
    static uint8_t cmd[CMD_MAX];
    const struct agxw_g17_job_generation *g;
    uint64_t t0;
    uint32_t n, reported;
    int32_t s;
    int r = 0, doorbells;

    boot_begin("boot-c-ring-tdr", (struct jknobs){0});
    kb.persist_generations = 1;
    kb.stall_on = 1;
    memset(&rk, 0, sizeof(rk));
    ring_streams();
    begin("ring_tdr_across_wrap");
    while (job->generation < 128u && !kb.lost && failures == case_failures_at)
        if (!ring_step())
            break;
    ring_summary("ring-tdr", 128u);
    jm.k.no_report = 1; /* generation 129 never reports: it hangs */
    n = render_cmd(cmd, ring_sample(129u));
    jm.tib = ring_sample(129u) == 8u ? 4u : 0u, jm.no_refill = 1;
    s = km_submit(cmd, n, ++fence);
    t0 = e2e_clock;
    while (r >= 0 && e2e_clock - t0 < (uint64_t)TDR_DELAY_MS * 24000u)
    {
        r = km_poll();
        e2e_clock += POLL_TICKS;
        agxw_g17_boot_sleep(boot, 1000);
    }
    reported = kb.nreported, doorbells = jm.doorbells;
    check(s == KM_SUCCESS && r == 0 && !kb.lost && kb.inflight && job->inflight_generation == 129u &&
              kb.stalls == 2u && ((kb.stall_detail[1] >> 9) & 3u) == AGXW_G17_JOB_PHASE_DRAW,
          "ring-tdr: generation 129 is still running at TdrDelay; two STALL lines name a draw (got r %d, %u lines)", r,
          kb.stalls);
    km_timeout(0);
    km_timeout(1);
    for (int i = 0; i < 10; i++)
    {
        (void)km_poll();
        e2e_clock += POLL_TICKS;
        agxw_g17_boot_sleep(boot, 1000);
    }
    g = agxw_g17_job_generation_record(job, 129u);
    check(kb.lost && boot->faulted && boot->trace.detail == 0x544452u && !job->faulted && kb.nreported == reported &&
              jm.doorbells == doorbells,
          "ring-tdr: the reset loses the adapter ('TDR'); nothing reported or published after it (N6)");
    check(g == &job->generations[0] && g->generation == 129u && g->status == 0 && g->done_counter == 0u &&
              g->polls >= 900u && g->draw_counter != 0u && agxw_g17_job_generation_record(job, 65u) == NULL &&
              agxw_g17_job_generation_record(job, 66u) == &job->generations[1] &&
              job->generation_count == RING_SLOTS && job->generation == 128u,
          "ring-tdr: slot 0 holds generation 129 as begun: status 0, no done counter, %u polls of its own; nothing "
          "of generation 65, its previous occupant; slot 1 holds 66 (F117, F126)",
          g ? g->polls : 0u);
    expect_window(66u, 129u, "129", "none");
    end("F117, F126: a TDR across the wrap; the in-flight record stays unfinished");
    boot_end();
}

/* d: a hand-off after the old cap. */
static void sequence_handoff(void)
{
    struct agxw_g17_job_vm vmb;
    uint64_t b0 = 0, b1 = 0;
    int r, ready;

    boot_begin("boot-d-ring-handoff", (struct jknobs){0});
    kb.persist_generations = 1;
    memset(&rk, 0, sizeof(rk));
    ring_streams();
    begin("ring_handoff_after_wrap");
    check(device_vm_on(&dev_mapper_b, &b0, &b1, 0, 0) == 0, "ring-handoff: device B's VM holds the client pages");
    while (job->generation < 70u && !kb.lost && failures == case_failures_at)
        if (!ring_step())
            break;
    /* DestroyDevice A: TTBAT[5] names A's empty root, the retired job is scrubbed. */
    r = agxw_g17_boot_redirect_context(boot, X_CTX, kb.ttb1, kb.ttb1);
    ready = agxw_g17_job_handoff_ready(job);
    if (r == 0)
        r = agxw_g17_job_scrub(job);
    if (r == 0)
        r = agxw_g17_boot_replace_context(boot, X_CTX, b0, b1);
    vmb.mapper = &dev_mapper_b, vmb.context = X_CTX, vmb.ttb0 = b0, vmb.ttb1 = b1;
    if (r == 0)
        r = agxw_g17_job_rebind(job, &vmb);
    check(ready == 1 && r == 0 && job->handoffs == 1 && job->needs_command && job->generation == 70u &&
              job->generation_count == RING_SLOTS && agxw_g17_job_generation_record(job, 70u) != NULL,
          "ring-handoff: after 70 generations the retired job is hand-off ready, scrubbed and rebound to device B; "
          "the records stay (F127; got ready %d, r %d)",
          ready, r);
    /* Device B: its first generation finds its own pages at 0xa5. */
    if (r == 0 && ring_render_with(ring_sample(71u), 0))
        while (job->generation < 140u && !kb.lost && failures == case_failures_at)
            if (!ring_render(ring_sample(job->generation + 1u)))
                break;
    ring_summary("ring-handoff", 140u);
    check(job->generation == 140u && job->handoffs == 1 && !kb.lost && m.violations == 0 &&
              agxw_g17_job_generation_record(job, 76u) == NULL &&
              agxw_g17_job_generation_record(job, 77u) == &job->generations[12],
          "ring-handoff: device B continued the numbering and the slots to generation 140 (slot 12 holds 77, 76 "
          "gone; F127)");
    expect_window(77u, 140u, "none", "none");
    end("F127: a hand-off after the old cap; device B continues the ring");
    boot_end();
}

/* e: the 24-bit limit (F123), by a white-box fast-forward. After generation 3
 * the job and the model are moved to a retired generation G = 0xfffffc as
 * if every generation in between had run: the job's last generation and
 * record count, the firmware's inner pointers, host producers and stamps,
 * the model's doorbell count and its outer-ring offset (the ring position
 * stays where generation 3 left it). */
static void sequence_cap(void)
{
    static uint8_t cmd[CMD_MAX];
    const uint32_t G = 0xfffffcu;
    uint32_t n, doorbells, last;
    int32_t s;
    struct agxw_g17_job_generation slot63;

    boot_begin("boot-e-ring-cap", (struct jknobs){0});
    memset(&rk, 0, sizeof(rk));
    begin("ring_generation_cap");
    for (uint32_t g = 1; g <= 3u; g++)
        ring_render(0);
    last = job->generation;
    job->generation = G;
    job->generation_count = RING_SLOTS;
    for (int s2 = 0; s2 < 2; s2++)
    {
        const uint64_t q = X_QUEUE_HIGH + (s2 ? 0xc000u : 0x4000u);
        kput32(q, x_head(G));
        kput32(q + 0x30u, x_head(G));
        kput32(q + 0x40u, x_head(G));
    }
    kput32(X_SIGNALS + 0x4000u + 40u, G * 0x100u);
    kput32(X_SIGNALS + 0x4000u + 44u, G * 0x100u);
    jm.generation = G;
    jm.doorbells = (int)(G + 1u);
    jm.outer_shift += 2u * (last - G);
    check(agxw_g17_job_handoff_ready(job) == 1,
          "ring-cap: after the fast-forward the job is retired at generation 0x%x by every retirement condition", G);
    rk.checked = 0, rk.tib_lines = 0;
    for (uint32_t g = G + 1u; g <= 0xffffffu && failures == case_failures_at; g++)
        ring_render(g == G + 1u ? 8u : 0u); /* the first one changes tib: a TIB line at 0xfffffd */
    check(rk.bad == 0u && rk.checked == 3u && job->generation == 0xffffffu &&
              agxw_g17_job_generation_record(job, 0xffffffu) == &job->generations[62] && m.violations == 0,
          "ring-cap: generations 0xfffffd..0xffffff retired, each record checked; generation 0xffffff in slot 62 "
          "(F123; %u checked, %u bad: %s)",
          rk.checked, rk.bad, rk.bad ? rk.why : "-");
    check(k32(X_SIGNALS + 0x4000u + 40u) == 0xffffff00u && k32(X_SIGNALS + 0x4000u + 44u) == 0xffffff00u,
          "ring-cap: both stamps 0xffffff00, generation 0xffffff's, in 32 bits (F123; got 0x%x, 0x%x)",
          k32(X_SIGNALS + 0x4000u + 40u), k32(X_SIGNALS + 0x4000u + 44u));
    check(rk.tib_lines == 2u && rk.tib_bad == 0u,
          "ring-cap: TIB lines name 0xfffffd (0 -> 4) and 0xfffffe (4 -> 0) in their 32-bit generation field "
          "(F119; got %u lines, %u bad)",
          rk.tib_lines, rk.tib_bad);
    slot63 = job->generations[63];
    doorbells = (uint32_t)jm.doorbells;
    n = render_cmd(cmd, 0);
    jm.tib = 0, jm.no_refill = 1;
    s = km_submit(cmd, n, ++fence);
    check(s == KM_INVALID_PARAMETER && (uint32_t)jm.doorbells == doorbells && !kb.lost && !job->faulted &&
              !boot->faulted && job->generation == 0xffffffu && job->inflight_generation == 0u &&
              !memcmp(&slot63, &job->generations[63], sizeof(slot63)) && agxw_g17_job_handoff_ready(job) == 0,
          "ring-cap: the next render is refused at the submit (JOB_SUBMIT_REFUSED, STATUS_INVALID_PARAMETER): no "
          "doorbell, nothing in flight, no record, generation 0xffffff kept, the session not faulted; no hand-off "
          "at the cap (F123; got 0x%08x)",
          (uint32_t)s);
    end("F123: the 24-bit generation limit is a clean refusal");
    boot_end();
}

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

    sequence_long();
    sequence_fault();
    sequence_tdr_wrap();
    sequence_handoff();
    sequence_cap();

    if (cases_file != NULL)
        fclose(cases_file);
    printf("RESULT %s %d\n", failures ? "FAIL" : "PASS", checks);
    return failures ? 1 : 0;
}
