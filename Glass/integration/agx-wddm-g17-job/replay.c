/* SPDX-License-Identifier: MIT */
/*
 * Offline E2E replay of the production J813 G17 first-job runtime
 * (drivers/AppleAgxWddm/core/agxw_agx3_job.c) on top of the production startup
 * core, against the startup model (integration/agx-wddm-g17-boot/replay.c,
 * reused) extended with a 25G76 job firmware model.
 *
 * The firmware model knows only the spec and the J813 2026-09-12 hardware log.
 * It walks TTBAT[0], TTBAT[1] and TTBAT[5] itself to read what the firmware
 * would read (descriptors, queue states, SKSM entries, kicks, user pages),
 * checks it against independently derived values, enforces the Linux
 * ordering (FAILURE-MODEL.md), simulates install and draw completion the way
 * the log shows, writes the output pixels through the user-VM walk, and
 * injects one fault per case.
 *
 * usage: replay <output-directory> [bundle.bin [linux-output.rgba]]
 * The private bundle is read from its path and never copied. Without it a
 * synthetic bundle (no captured data) is generated and written to the output
 * directory for hashing.
 */
#define AGXW_G17_BOOT_MODEL_ONLY 1
#include "../agx-wddm-g17-boot/replay.c"
#include "agxw_agx3_job.h"
#include "agxw_agx3_sksm.h"

/* ---- Expected values (spec sections 2.2-2.6, 5.1; J813 log 2026-09-12) --------------- */
#define X_CTX 5
#define X_JOB_HIGH UINT64_C(0xfffffc20c1000000)
#define X_JOB_LOW UINT64_C(0x7000300000)
#define X_SIGNALS UINT64_C(0xfffffc20c1080000)
#define X_PAGE_LIST_HIGH UINT64_C(0xfffffc20c1040000)
#define X_METRICS_HIGH UINT64_C(0xfffffc20c1060000)
#define X_QUEUE_HIGH UINT64_C(0xfffffc20c0000000)
#define X_JOB_LIST UINT64_C(0xfffffc20c0020000)
#define X_CONTROL (X_QUEUE_HIGH + 0x18000)
#define X_ENTRY_HIGH UINT64_C(0xfffffc2000390000)
#define X_ENTRY_LOW UINT64_C(0x70005f0000)
#define X_PB_TABLE UINT64_C(0xfffffc20015e0000)
#define X_UMA_TABLE UINT64_C(0xfffffc20015e8000)
#define X_RING (SHARED_VA + 0x19dc0)
#define X_DOORBELL UINT64_C(0x008300000000000a)
#define X_UNSOLICITED UINT64_C(0x0042000000000000)
#define X_PIXELS UINT64_C(0x10000058000)
#define X_LEAF_RW UINT64_C(0x00C0000000000C8B)
#define X_LEAF_RO UINT64_C(0x0080000000000C8B)
#define X_LEAF_PRIV UINT64_C(0x00C0000000000443)
#define X_LEAF_SHARED UINT64_C(0x00C000000000044B)
#define X_USC_DIR UINT64_C(0x1100000000)
#define X_FREELIST UINT64_C(0x1100408000)
#ifndef AGXW_G17_COLD_MODEL
#define AGXW_G17_COLD_MODEL 0
#endif
#ifndef AGXW_G17_TARGET_MODEL
#define AGXW_G17_TARGET_MODEL 0
#endif
#define X_COLD_SHIFT (AGXW_G17_COLD_MODEL ? UINT64_C(0x30000) : 0)
#define X_PAGE_LIST (UINT64_C(0x1000598000) + X_COLD_SHIFT)
#define X_METRICS (UINT64_C(0x10005c0000) + X_COLD_SHIFT)
#define X_SCENE (UINT64_C(0x10005d0000) + X_COLD_SHIFT)
#define X_DISCARD (UINT64_C(0x10005e0000) + X_COLD_SHIFT)
#define X_TARGET (UINT64_C(0x10005f0000) + X_COLD_SHIFT)
#define X_TPC (UINT64_C(0x1000600000) + X_COLD_SHIFT)
#define X_DEFLAKE (UINT64_C(0x1000610000) + X_COLD_SHIFT)
#define X_TA_STATUS (UINT64_C(0x1000620000) + X_COLD_SHIFT)
#define X_FRAGMENT_STATUS (UINT64_C(0x1000630000) + X_COLD_SHIFT)
#define X_AUX (UINT64_C(0x1000640000) + X_COLD_SHIFT)
static const uint64_t x_pb_blocks[3] = {(UINT64_C(0x1000400000) + X_COLD_SHIFT), (UINT64_C(0x1000488000) + X_COLD_SHIFT),
                                        (UINT64_C(0x1000510000) + X_COLD_SHIFT)};
/* Allocator rule [COMPUTED], not logged: first USC block, compute storage. */
#define X_USC_BLOCK0 UINT64_C(0x1100410000)
#define X_USC_BLOCK_STRIDE UINT64_C(0x208000)
#define X_COMPUTE (AGXW_G17_COLD_MODEL ? UINT64_C(0x1000400000) : UINT64_C(0x1000650000))
static const uint64_t x_logged_slots[2][5] = {
    {1, UINT64_C(0xfffffc2000390000), UINT64_C(0x70005f0000), UINT64_C(0x400000000), 0},
    {1, UINT64_C(0xfffffc20003b0000), UINT64_C(0x7000610000), UINT64_C(0x400000000), 1}};
static const uint64_t x_event_payload[5] = {0xc00, 0, UINT64_C(0x534b54524b430000),
                                            UINT64_C(0x534b54524b434154),
                                            UINT64_C(0x534b54524b434154)};

/* ---- Job firmware model state ------------------------------------------------------------ */
struct jknobs
{
    int install_never, install_no_registration, install_bad_control, install_wrong_pointer,
        registration_preexisting, outer_nonzero, progress_changed, recovery_install,
        crash_install, fifo_full_install, ttbat_busy_before, ttbat_busy_after_install,
        recovery_draw, crash_draw, corrupt_cursor_draw, no_c00, no_report, stale_c00,
        wrong_stamps, linked_stuck, list_not_empty, fragment_stuck, wrong_pixels, off_by_one,
        table_fail, pb_slot_busy, alloc_fail_at, many_traces, recovery_next,
        /* Items 64-70: split publication; the TA never retires; recovery while waiting. */
        split, split_ta_never, split_recovery_wait,
        /* 0.19.20.0 (queue 12): the install never completes; a dispatch never
         * completes; one completes without its type-1 report (no bit 12); a
         * recovery report at a dispatch; the platform cannot read client
         * memory (the job's read_physical fails). */
        compute_install_never, compute_never, compute_no_report, compute_recovery, read_fail;
};
/* 0.19.20.0: what a dispatch does to client memory, keyed by its program VA
 * (the model runs no shader): fill `bytes` at `dst` with `value`, or copy
 * `bytes` from `src` to `dst`, through TTBAT[ctx]. */
struct xeffect
{
    uint64_t pipeline, dst, src, bytes;
    uint32_t value;
    int copy;
};
#define X_EFFECTS 8
#define X_TIB_GENERATIONS 8u /* stage 1: draw doorbells whose descriptors are kept */
static struct
{
    struct jknobs k;
    int verbose, running, doorbells, installed, draw_doorbell, completed;
    int install_countdown, draw_countdown, short_sleeps, sleeps, allocations, table_allocs;
    int lower_tlbi_seen, ttbat_tlbi_seen, ttbat_tlbi_installed;
    uint32_t ttbat_tlbi_ptr[2], ttbat_tlbi_producer;
    int a5_at_draw;
    /* Split publication: 1 between a TA doorbell and its fragment doorbell. */
    int split_phase, ta_countdown, ta_done, split_ta_doorbells;
    uint64_t stalled_us, ta_done_stalled_us; /* busy-wait time, and its value when the TA retired */
    int no_refill; /* item 77: a WDDM submit (no expectation) must not refill the output */
    /* Stage B (T): the model clock's step cost changes at this sleep (0: never). */
    int cost_switch_at;
    uint64_t cost_switch_num, cost_switch_den;
    /* Generation N: the draw generation in flight, generation 1's graph at its doorbell. */
    uint32_t generation;
    int gen1_saved;
    uint8_t gen1_graph[0x8000];
    uint8_t *gfx, *gfx_shadow;
    const uint8_t *pixels, *captured_deflake;
    const struct agxw_g17_bundle *bundle;
    /* Item 86: every ops->allocate request while `record` is set, in order. */
    int record;
    uint32_t recorded;
    struct agxw_g17_job_request log[AGXW_G17_JOB_PLAN_MAX + 16];
    /* Item 91: the driver state a generation-N doorbell found unusable (the
     * draw then faults); platform barriers, and what the objects held through
     * `barrier_root` at the last one while `barrier_scan` is set. */
    int state_broken;
    int barriers, barrier_scan, barrier_owner_open;
    uint64_t barrier_root, barrier_mismatch;
    /* Item 92: renders the allocator model ran, invalid entries a render took
     * from the USC directory or the PB page list, and the first generation
     * that took one. */
    uint32_t renders;
    uint64_t render_bad, bad_units, bad_pages;
    uint32_t first_bad_generation;
    /* Stage 1 (drivers/AppleAgxWddm/FAILURE-MODES-stage1-tib.md): the
     * tib_blocks the next generation's descriptors must encode (the open's
     * expected encoding uses it too), what each draw doorbell found at the
     * tib sites and elsewhere, and the TA and fragment bytes it read. */
    uint64_t tib;
    uint64_t tib_seen[X_TIB_GENERATIONS + 1][2]; /* 0x10051, +0x1f38 */
    int tib_ok[X_TIB_GENERATIONS + 1], rest_ok[X_TIB_GENERATIONS + 1];
    uint8_t ta_at[X_TIB_GENERATIONS + 1][0x9c0];
    uint8_t fragment_at[X_TIB_GENERATIONS + 1][0x2240];
    /* 0.19.20.0 (FAILURE-MODES-g17-compute.md N): queue 12. Doorbells naming
     * queue 12, outer records it consumed (render's record arithmetic shifts
     * by them), the dispatch in flight, the stream the test says the next one
     * names, and the dispatch effects. */
    int compute_doorbells, compute_installed, compute_install_countdown, compute_countdown;
    int compute_ran, compute_shape_ok, compute_objects_ok, compute_reads;
    uint32_t compute_generation, outer_shift;
    uint32_t model_dimension, model_height, cold_usc_units, cold_uma_cursor;
    uint64_t model_target_va, model_tpc_va, model_heapmeta_offset; /* cold-model expectations, not hardware evidence */
    uint64_t compute_base, compute_end, compute_pipeline;
    uint64_t stream_base[64], stream_end[64]; /* per compute generation (% 64); 0: compute_base/end */
    struct xeffect effects[X_EFFECTS];
    int effect_count, effects_run;
} jm;

static void expect(int ok, const char *fmt, ...)
{
    char text[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(text, sizeof(text), fmt, ap);
    va_end(ap);
    if (jm.verbose)
        check(ok, "model: %s", text);
    else if (!ok)
        violation("%s", text);
}

/* The firmware's own translation: TTBAT[ctx] half chosen by the VA. */
static int xwalk(int ctx, uint64_t va, uint64_t *pa, uint64_t *pte)
{
    uint64_t t = ld64(m.ttbs, (size_t)ctx * 16 + (va >= VA_UPPER ? 8 : 0));
    if ((t & 1) == 0)
        return -9;
    return walk(t & PA_MASK, va, pa, pte);
}
static int xread(int ctx, uint64_t va, void *buf, size_t n)
{
    uint8_t *out = buf;
    while (n)
    {
        uint64_t pa, pte;
        size_t chunk = (size_t)(PAGE - (va & (PAGE - 1)));
        uint8_t *cpu;
        if (chunk > n)
            chunk = n;
        if (xwalk(ctx, va, &pa, &pte) || !(cpu = pa_cpu(pa)))
            return -1;
        memcpy(out, cpu, chunk);
        out += chunk, va += chunk, n -= chunk;
    }
    return 0;
}
static int xwrite(int ctx, uint64_t va, const void *buf, size_t n)
{
    const uint8_t *in = buf;
    while (n)
    {
        uint64_t pa, pte;
        size_t chunk = (size_t)(PAGE - (va & (PAGE - 1)));
        uint8_t *cpu;
        if (chunk > n)
            chunk = n;
        if (xwalk(ctx, va, &pa, &pte) || !(cpu = pa_cpu(pa)))
            return -1;
        memcpy(cpu, in, chunk);
        in += chunk, va += chunk, n -= chunk;
    }
    return 0;
}
static uint32_t k32(uint64_t va)
{
    uint32_t v = 0xdeadbeef;
    xread(0, va, &v, 4);
    return v;
}
static uint64_t k64(uint64_t va)
{
    uint64_t v = UINT64_C(0xdeadbeefdeadbeef);
    xread(0, va, &v, 8);
    return v;
}
static void kput32(uint64_t va, uint32_t v)
{
    if (xwrite(0, va, &v, 4))
        violation("firmware write %llx unmapped", (unsigned long long)va);
}
static void kput64(uint64_t va, uint64_t v)
{
    if (xwrite(0, va, &v, 8))
        violation("firmware write %llx unmapped", (unsigned long long)va);
}
static int leaves(int ctx, uint64_t va, uint32_t pages, uint64_t flags)
{
    for (uint32_t i = 0; i < pages; i++)
    {
        uint64_t pa, pte;
        if (xwalk(ctx, va + (uint64_t)i * PAGE, &pa, &pte) || (pte & ~PA_MASK) != flags)
            return 0;
    }
    return 1;
}
static int same_pa(int ca, uint64_t a, int cb, uint64_t b, uint32_t pages)
{
    for (uint32_t i = 0; i < pages; i++)
    {
        uint64_t pa, pb, pte;
        if (xwalk(ca, a + (uint64_t)i * PAGE, &pa, &pte) ||
            xwalk(cb, b + (uint64_t)i * PAGE, &pb, &pte) || pa != pb)
            return 0;
    }
    return 1;
}
static int unmapped(int ctx, uint64_t va)
{
    uint64_t pa, pte;
    return xwalk(ctx, va, &pa, &pte) != 0;
}
static int region_equals(int ctx, uint64_t va, const uint8_t *want, size_t n)
{
    uint8_t *got = malloc(n);
    int ok = got && xread(ctx, va, got, n) == 0 && memcmp(got, want, n) == 0;
    free(got);
    return ok;
}
static int region_is(int ctx, uint64_t va, size_t n, uint8_t value)
{
    uint8_t *got = malloc(n);
    int ok = got && xread(ctx, va, got, n) == 0;
    for (size_t i = 0; ok && i < n; i++)
        ok = got[i] == value;
    free(got);
    return ok;
}

static uint32_t outer_word(int i)
{
    return k32(PRIVATE_VA + 0x240 + (uint64_t)i * 0x10);
}
static uint32_t pointer_word(int s, uint32_t off)
{
    return k32(X_QUEUE_HIGH + (s ? 0xc000 : 0x4000) + off);
}

/* ---- Independent expected encodings ------------------------------------------------------ */

/* triangle_parameters + translate (5.1 UAPI) + drm.rs adjustments + from_memory
 * overrides, written as final values with the LOGGED placements. */
static void x_parameters(struct agxw_g17_render_parameters *p, struct agxw_g17_render_controls *c)
{
    agxw_g17_source_rsrc8(p);
    p->width = jm.model_dimension ? jm.model_dimension : 256, p->height = jm.model_height ? jm.model_height : p->width, p->layers = 1, p->utile_width = 32, p->utile_height = 32;
    p->context_base = UINT64_C(0x1000000000);
    p->encoder = UINT64_C(0x1000018000);
    p->utile_config = 0xa000, p->multisample_control = 0x88, p->ppp_control = 0x202;
    p->tib_blocks = jm.tib, p->tile_config = 0x10280, p->process_empty_tiles = 1;
    p->depth_dimensions = p->depth_buffer = p->depth_aux_buffer = p->depth_stride = 0;
    p->depth_aux_stride = p->stencil_buffer = p->stencil_aux_buffer = 0;
    p->stencil_stride = p->stencil_aux_stride = p->depth_flags = p->partial_depth_flags = 0;
    p->occlusion_query_base = 0, p->sampler_array = 0, p->sampler_count = 0;
    p->scissor_array = UINT64_C(0x10000180000), p->depth_bias_array = UINT64_C(0x100002d8000);
    p->merge_upper_x_bits = p->merge_upper_y_bits = 0x3bddb3d9;
    p->depth_clear_value_bits = 0x3f800000, p->stencil_clear_value = 0;
    p->load_pipeline_bind = UINT64_C(0xffff800000000040), p->load_pipeline = UINT64_C(0x10000170200);
    p->store_pipeline_bind = 0, p->store_pipeline = UINT64_C(0x10000170400);
    p->partial_load_pipeline_bind = UINT64_C(0xffff800000000040);
    p->partial_load_pipeline = UINT64_C(0x10000170000);
    p->partial_store_pipeline_bind = 0, p->partial_store_pipeline = UINT64_C(0x10000170400);
    p->aux_fb_flags = 0x10c000, p->aux_fb_page_count = 0x100000;
    p->lifecycle = UINT64_C(0x4089f4c0508e74d), p->fragment_lifecycle = UINT64_C(0x4089f4c0508e74c);
    p->absolute_pointers = 0;
    p->tilemap = jm.model_target_va ? jm.model_target_va : X_TARGET;
    p->heapmeta = p->tilemap + (jm.model_heapmeta_offset ? jm.model_heapmeta_offset : 0x1000);
    p->tpc = jm.model_tpc_va ? jm.model_tpc_va : X_TPC;
    p->deflake_3 = X_DEFLAKE, p->deflake_2 = X_DEFLAKE + 0x40, p->deflake_1 = X_DEFLAKE + 0x340;
    p->ta_status = X_TA_STATUS, p->fragment_status = X_FRAGMENT_STATUS, p->aux_fb = X_AUX;
    p->cycle = X_SCENE - UINT64_C(0x1000000000) + 0x40;
    p->record_index = (X_METRICS + 0x40 - UINT64_C(0x1000000000)) | 1;
    p->ta_hardware_buffer_id = 0, p->usc_flist_hardware_buffer_id = 1;
    p->ta_timestamp_start = p->fragment_timestamp_start = X_JOB_HIGH + 0x38000;
    p->ta_timestamp_end = p->fragment_timestamp_end = X_JOB_HIGH + 0x38008;
    memset(c, 0, sizeof(*c));
    c->ta = (struct agxw_g17_stage_controls){0x4054b, UINT64_C(0x200000001), 0xc6, 0x300};
    c->fragment = (struct agxw_g17_stage_controls){0x104054b, UINT64_C(0x200000001), 0xce, 0x300};
    c->ta_tile_control = 0x10c08860, c->ta_dispatch_control = 0x700;
    c->fragment_raster_control = UINT64_C(0x200000ff0200);
    c->fragment_tile_flags = UINT64_C(0x200003717f), c->partial_tile_flags = 0x200000;
    c->store_pipeline_2 = c->partial_store_pipeline_2 = UINT64_C(0x10000170400);
}

/* TA (0x9c0) at +0 and fragment (0x2240) at +0x4000 of an 0x8000 buffer. */
static int x_descriptors(uint8_t *d)
{
    struct agxw_g17_render_parameters p;
    struct agxw_g17_render_controls c;
    struct agxw_g17_descriptor_objects o = {X_JOB_HIGH + 0x8000, X_JOB_HIGH + 0xc000,
                                            X_JOB_HIGH + 0x30080, X_JOB_HIGH + 0x32800};
    struct agxw_g17_descriptor_metadata md = {X_CTX, 0, 0, 0, 1};
    struct agxw_g17_usc_state ta = {X_JOB_HIGH + 0x1c000, 0x7d4000, 0x2600000, X_JOB_HIGH + 0x24000};
    struct agxw_g17_usc_state fr = {X_JOB_HIGH + 0x1c000, 0x934000, 0x2600000, X_JOB_HIGH + 0x24040};
    uint8_t *f = d + 0x4000;
    x_parameters(&p, &c);
    memset(d, 0, 0x8000);
    if (agxw_g17_build_ta_descriptor_base(&p, &c, &o, &md, X_JOB_LOW, d, 0x9c0) ||
        (md.submit_sequence = 0,
         agxw_g17_build_fragment_descriptor_base(&p, &c, &o, &md, X_JOB_LOW + 0x4000, f, 0x2240)) ||
        agxw_g17_apply_usc_submission_state(d, 0x4000, f, 0x4000, &ta, &fr))
        return -1;
    /* graphics_job.rs encode_descriptors overrides (spec 2.4). */
    st32(d, 0x79c, 11), st64(d, 0x7a0, 0x100), st64(d, 0x7a8, 1), d[0x7b0] = d[0x7b1] = 1;
    st64(d, 0x8a6, X_SIGNALS + 0x4000 + 40), st64(d, 0x8ae, X_SIGNALS + 0x8000 + 40);
    st32(d, 0x8b6, 0x100), st32(d, 0x8ba, 10), st64(d, 0x8c6, (UINT64_C(1) << 40) | 1);
    d[0x789] = 8, d[0x85f] = 7, st32(d, 0x892, 0), d[0x932] = 0;
    st64(f, 0x2140, X_SIGNALS + 0x4000 + 44), st64(f, 0x2148, X_SIGNALS + 0x8000 + 44);
    st32(f, 0x2150, 0x100), st32(f, 0x2154, 11), st32(f, 0x215c, 0);
    st64(f, 0x2160, (UINT64_C(1) << 40) | 1), st32(f, 0x1fb0, 8), f[0x21cc] = 0, f[0x222d] = 0;
    return 0;
}

static int x_entry(int s, struct agxw_g17_sksm_prepared *out)
{
    struct agxw_g17_sksm_queue q = {(uint8_t)(10 + s), 2, 1, 0, 0, 0};
    struct agxw_g17_sksm_dependency dep = {10, 1, 1};
    struct agxw_g17_sksm_operands o;
    uint64_t low = X_JOB_LOW + (s ? 0x4000 : 0);
    memset(&o, 0, sizeof(o));
    o.barriers = s ? &dep : NULL, o.barrier_count = s ? 1 : 0, o.implicit_dependency_type = 1;
    o.payload[0] = X_JOB_HIGH + (s ? 0x4000 : 0), o.payload[1] = X_QUEUE_HIGH + (10 + s) * 0xc0;
    o.qos_byte_32 = 3, o.qos_class_40 = s ? 24 : 12, o.qos_word_48 = 0xffff;
    if (!s)
        o.rce[0] = (struct agxw_g17_sksm_rce){low + 0x60, 79};
    else
    {
        o.rce[0] = (struct agxw_g17_sksm_rce){low + 0xa0, 87};
        o.rce[1] = (struct agxw_g17_sksm_rce){low + 0x7c0, 18};
        o.rce[2] = (struct agxw_g17_sksm_rce){low + 0xee0, 25};
        o.rce[3] = (struct agxw_g17_sksm_rce){low + 0x1600, 12};
    }
    o.auxiliary = UINT64_C(0x3fffffffffffff);
    return agxw_g17_prepare_sksm_entry(&q, &o, out);
}

static int x_configs(int s, uint8_t install[0x86], uint8_t runtime[0x86], uint8_t kick[21])
{
    struct agxw_g17_channel_config c = {0};
    struct agxw_g17_parameter_buffer_event pb = {X_JOB_HIGH + 0xc000, 1, 0, 11};
    uint64_t zero = 0;
    c.ring_low = X_ENTRY_LOW + (uint64_t)s * 0x20000, c.ring_high = X_ENTRY_HIGH + (uint64_t)s * 0x20000;
    c.queue_id = (uint8_t)(10 + s), c.priority = 2, c.install_queue = 1, c.gpu_context = X_CTX;
    c.channel_control = X_CONTROL, c.update_scheduler = 1, c.channel_stamp_index = (uint32_t)s;
    if (agxw_g17_encode_channel_config_for(&c, (uint32_t)s, 2, NULL, NULL, install))
        return -1;
    c.install_queue = 0, c.has_event = 1;
    c.event = (struct agxw_g17_channel_event){X_JOB_HIGH + 0x1c000, 1, 1};
    c.update_scheduler = 0, c.update_context = 1, c.owner_context = 1;
    if (agxw_g17_encode_channel_config_for(&c, (uint32_t)s, 2, &zero, s ? NULL : &pb, runtime))
        return -1;
    return agxw_g17_encode_sksm_add_kicks_for(s ? AGXW_G17_DATA_MASTER_FRAGMENT
                                                : AGXW_G17_DATA_MASTER_TILING,
                                              (uint8_t)(10 + s), 2, 1, 1, kick);
}

/* ---- Firmware: install ------------------------------------------------------------------- */

static int lower_aliases_mapped(void)
{
    return leaves(0, X_JOB_LOW, 16, X_LEAF_RW) && leaves(0, X_ENTRY_LOW, 16, X_LEAF_RW);
}

static void fw_check_install(void)
{
    static const uint32_t ptr[2] = {0x4000, 0xc000}, items[2] = {0x8000, 0x10000},
                          cfg[2] = {0xa800, 0x12800};
    uint8_t want[0x8000], got[0x2240];
    expect(AGXW_G17_COLD_MODEL || (ld64(m.ttbs, X_CTX * 16) == 0 && ld64(m.ttbs, X_CTX * 16 + 8) == 0),
           "install doorbell: TTBAT[5] still empty (published only after install)");
    expect(pointer_word(0, 0x40) == 1 && pointer_word(1, 0x40) == 1,
           "install doorbell: both host producers +0x40 == 1 (draw not yet published)");
    expect(outer_word(2) == (jm.outer_shift + 2u) % 256u && outer_word(0) == jm.outer_shift % 256u && outer_word(1) == jm.outer_shift % 256u,
           "install doorbell: CL_2 producer 2, consumers 0");
    for (int s = 0; s < 2; s++)
    {
        uint8_t r[24], w[24] = {0};
        st64(w, 8, X_QUEUE_HIGH + (uint64_t)(10 + s) * 0xc0), st32(w, 16, 2);
        w[20] = 1, w[22] = (uint8_t)(10 + s), w[23] = 1;
        expect(xread(0, X_RING + (uint64_t)((jm.outer_shift + (uint32_t)s) % 256u) * 24, r, 24) == 0 && !memcmp(r, w, 24),
               "install record %d: queue state %llx, 2, inner head 1, qid %d, 1", s,
               (unsigned long long)(X_QUEUE_HIGH + (uint64_t)(10 + s) * 0xc0), 10 + s);
    }
    expect(lower_aliases_mapped() && m.tlbi && jm.lower_tlbi_seen,
           "lower aliases (job graph, both SKSM rings) GPU_SHARED_RW non-global, TLBI after mapping");
    expect(same_pa(0, X_JOB_HIGH, 0, X_JOB_LOW, 16) && same_pa(0, X_JOB_HIGH, 1, X_JOB_LOW, 16) &&
               same_pa(0, X_ENTRY_HIGH, 0, X_ENTRY_LOW, 16) &&
               same_pa(0, X_ENTRY_HIGH, 1, X_ENTRY_LOW, 16),
           "HIGH and LOW (contexts 0 and 1) translate to the same pages");
    expect(leaves(0, X_JOB_HIGH, 16, X_LEAF_SHARED) && leaves(0, X_SIGNALS, 3, X_LEAF_SHARED) &&
               leaves(0, X_QUEUE_HIGH, 8, X_LEAF_SHARED) && leaves(0, X_JOB_LIST, 1, X_LEAF_SHARED) &&
               leaves(0, X_ENTRY_HIGH, 16, X_LEAF_SHARED) &&
               leaves(0, X_PAGE_LIST_HIGH, 7, X_LEAF_SHARED) &&
               leaves(0, X_METRICS_HIGH, 1, X_LEAF_SHARED),
           "kernel objects global: FW_SHARED_RW ...044B (SLC-coherent across Host WC, ASC, and KSM)");
    for (int s = 0; s < 2; s++)
    {
        uint8_t qs[0xc0], inst[0x86], run[0x86], kick[21], b[0xc0];
        struct agxw_g17_channel_state_reset_values v = {
            X_QUEUE_HIGH + ptr[s], X_QUEUE_HIGH + items[s], X_JOB_LIST, 0, X_CONTROL};
        uint64_t item[4] = {X_QUEUE_HIGH + cfg[s], X_JOB_HIGH + (s ? 0x4000 : 0),
                            X_QUEUE_HIGH + cfg[s] + 0x100, X_QUEUE_HIGH + cfg[s] + 0x200};
        int zero_items = 1;
        agxw_g17_encode_channel_state_reset(&v, qs);
        st32(qs, 0x28, 2), st32(qs, 0x2c, 2), st32(qs, 0x40, 2), qs[0x36] = qs[0x37] = 0xff;
        expect(region_equals(0, X_QUEUE_HIGH + (uint64_t)(10 + s) * 0xc0, qs, 0xc0),
               "queue %d state: 25G76 reset + 0x28/0x2c/0x40 = 2, 0x36..0x38 = 0xff", 10 + s);
        expect(k64(X_QUEUE_HIGH + (uint64_t)(10 + s) * 0xc0 + 0x10) == X_JOB_LIST,
               "queue %d state +0x10 names the one shared job list", 10 + s);
        expect(pointer_word(s, 0) == 0 && pointer_word(s, 0x30) == 0 &&
                   pointer_word(s, 0x50) == 0xffffffffu && pointer_word(s, 0x60) == 0x500,
               "queue %d pointers: consumers 0, +0x50 0xffffffff, +0x60 0x500", 10 + s);
        for (int i = 0; i < 4; i++)
            zero_items &= k64(X_QUEUE_HIGH + items[s] + (uint64_t)i * 8) == item[i];
        for (int i = 4; i < 0x500 && zero_items; i++)
            zero_items &= k64(X_QUEUE_HIGH + items[s] + (uint64_t)i * 8) == 0;
        expect(zero_items, "queue %d items [CONFIG, descriptor, CONFIG+0x100, CONFIG+0x200], rest zero",
               10 + s);
        expect(x_configs(s, inst, run, kick) == 0 &&
                   region_equals(0, X_QUEUE_HIGH + cfg[s], inst, 0x86) &&
                   region_equals(0, X_QUEUE_HIGH + cfg[s] + 0x100, run, 0x86) &&
                   region_equals(0, X_QUEUE_HIGH + cfg[s] + 0x200, kick, 21),
               "queue %d install config, runtime config and tag-14 kick byte-exact", 10 + s);
        xread(0, X_QUEUE_HIGH + cfg[s], b, 0x86);
        expect(ld32(b, 0) == 15 && (b[0x18] | b[0x19] << 8) == 10 + s && ld32(b, 0x32) == X_CTX &&
                   ld32(b, 0x1a) == 1,
               "queue %d install config: tag 15, queue id, gpu context 5, install 1", 10 + s);
        xread(0, X_QUEUE_HIGH + cfg[s] + 0x200, b, 21);
        expect(ld32(b, 0) == 14 && (b[4] | b[5] << 8) == 10 + s && (b[6] | b[7] << 8) == 1 &&
                   b[8] == 2 && ld64(b, 9) == 1 && ld32(b, 17) == (uint32_t)s,
               "queue %d kick: tag 14, count 1, priority 2, first stamp 1, data master %d", 10 + s, s);
    }
    {
        uint8_t c[0x40];
        xread(0, X_CONTROL, c, sizeof(c));
        expect(c[0] == 0xff && c[1] == 0xff && c[5] == 1 && c[0x26] == 2 && c[0x33] == 0xff &&
                   ld32(c, 0) == 0xffff && ld64(c, 0x12) == 0,
               "shared control bytes 0xff,0xff,+5 1,+0x26 2,+0x33 0xff");
        expect(k64(X_JOB_LIST) == 0 && k64(X_JOB_LIST + 8) == X_JOB_LIST,
               "job list [0, self]");
    }
    for (int s = 0; s < 2; s++)
    {
        struct agxw_g17_sksm_prepared e;
        uint64_t high = X_ENTRY_HIGH + (uint64_t)s * 0x20000, low = X_ENTRY_LOW + (uint64_t)s * 0x20000;
        expect(x_entry(s, &e) == 0 && e.offset == 0x200 && region_equals(0, high + 0x200, e.bytes, 0x200) &&
                   region_equals(1, low + 0x200, e.bytes, 0x200),
               "SKSM ring %d entry for stamp 1 at +0x200 byte-exact via HIGH and LOW", 10 + s);
        expect(k64(high + 0x200) == (s ? UINT64_C(0x10002c0000000004) : UINT64_C(0x1000280000000004)) &&
                   k64(high + 0x210) == X_JOB_HIGH + (s ? 0x4000 : 0) &&
                   k64(high + 0x218) == X_QUEUE_HIGH + (uint64_t)(10 + s) * 0xc0,
               "SKSM ring %d header %s, descriptor and queue-state pointers", 10 + s,
               s ? "0x10002c0000000004" : "0x1000280000000004");
        expect(region_is(0, high, 0x200, 0) && region_is(0, high + 0x400, 0x20000 - 0x400, 0),
               "SKSM ring %d: every other slot zero (first use)", 10 + s);
    }
    {
        uint8_t t[0x20];
        static const uint32_t pb[4] = {0x00059800 + (uint32_t)(X_COLD_SHIFT >> 4), 0x30, 0, 0};
        xread(0, X_PB_TABLE, t, 16);
        expect(!memcmp(t, pb, 16), "PB descriptor slot 0 = [0x59800, 0x30, 0, 0]");
        xread(0, X_UMA_TABLE + 0x20, t, 32);
        expect(ld64(t, 0) == (X_USC_DIR >> 7) && ld64(t, 8) == ((UINT64_C(0x2600) << 32) | jm.cold_uma_cursor) &&
                   ld64(t, 16) == ((UINT64_C(0x80000) << 32) | 0x2600) && ld64(t, 24) == 0,
               "UMA descriptor slot 1 = [dir>>7, 0x2600<<32, 0x80000<<32|0x2600, 0]");
    }
    expect(x_descriptors(want) == 0 && xread(0, X_JOB_HIGH, got, 0x9c0) == 0 &&
               !memcmp(got, want, 0x9c0),
           "TA descriptor (0x9c0) byte-exact against the logged-placement encoding");
    expect(xread(0, X_JOB_HIGH + 0x4000, got, 0x2240) == 0 && !memcmp(got, want + 0x4000, 0x2240),
           "fragment descriptor (0x2240) byte-exact against the logged-placement encoding");
    expect(k32(X_JOB_HIGH + 0xc) == X_CTX && k64(X_JOB_HIGH + 0x10) == X_JOB_HIGH + 0x8000 &&
               k64(X_JOB_HIGH + 0x760) == X_JOB_LOW + 0x60 &&
               k32(X_JOB_HIGH + 0x768) == ((82u * 12u) << 16 | 82u) &&
               k64(X_JOB_HIGH + 0x7a0) == 0x100 && k32(X_JOB_HIGH + 0x8b6) == 0x100 &&
               k32(X_JOB_HIGH + 0x8ba) == 10 && k64(X_JOB_HIGH + 0x93d) == 0x7d4000 &&
               k64(X_JOB_HIGH + 0x788) == 0x800,
           "TA fields: context 5, scheduler, LOW+0x60, 82 registers, stamp 0x100, queue 10, USC 0x7d4000");
    expect(k32(X_JOB_HIGH + 0x4000 + 0xc) == X_CTX && k64(X_JOB_HIGH + 0x4000 + 0x7a0) == X_JOB_LOW + 0x40a0 &&
               k64(X_JOB_HIGH + 0x4000 + 0xec0) == X_JOB_LOW + 0x47c0 &&
               k64(X_JOB_HIGH + 0x4000 + 0x15e0) == X_JOB_LOW + 0x4ee0 &&
               k64(X_JOB_HIGH + 0x4000 + 0x1d00) == X_JOB_LOW + 0x5600 &&
               k32(X_JOB_HIGH + 0x4000 + 0x2150) == 0x100 && k32(X_JOB_HIGH + 0x4000 + 0x2154) == 11 &&
               k64(X_JOB_HIGH + 0x4000 + 0x21d7) == 0x934000,
           "fragment fields: context 5, four LOW program pointers, stamp 0x100, queue 11, USC 0x934000");
    {
        int found = 0;
        for (int i = 0; i < 82; i++)
            if (k32(X_JOB_HIGH + 0x60 + (uint64_t)i * 12) == 0x1c880 &&
                k64(X_JOB_HIGH + 0x64 + (uint64_t)i * 12) == 0x18000)
                found = 1;
        expect(found, "TA register 0x1c880 = vdm_base - 0x10_0000_0000 = 0x18000");
    }
    expect(k64(X_JOB_HIGH + 0x8000) == X_SIGNALS && k32(X_JOB_HIGH + 0x8010) == 0x50 &&
               k32(X_SIGNALS) == 2 && k32(X_JOB_HIGH + 0x8000 + 0xc) == 0 &&
               k32(X_JOB_HIGH + 0x8000 + 0x94) == 0,
           "scheduler [signals, +0x10 0x50], submitted total 2");
    {
        static const uint32_t pm32[9][2] = {{0xc, 0},     {0x30, 0x1c000}, {0x34, 48},
                                            {0x38, 1650}, {0x3c, 3},       {0x54, 47},
                                            {0x58, 0x80000}, {0x7c, 26400}, {0x80, 8800}};
        int ok = 1;
        for (int i = 0; i < 9; i++)
            ok &= k32(X_JOB_HIGH + 0xc000 + pm32[i][0]) == pm32[i][1];
        ok &= k64(X_JOB_HIGH + 0xc020) == X_PAGE_LIST_HIGH && k64(X_JOB_HIGH + 0xc028) == X_PAGE_LIST &&
              k64(X_JOB_HIGH + 0xc044) == X_JOB_HIGH + 0x18000 &&
              k64(X_JOB_HIGH + 0xc04c) == X_JOB_HIGH + 0x10000 &&
              k64(X_JOB_HIGH + 0xc064) == X_JOB_HIGH + 0x14000 &&
              k64(X_JOB_HIGH + 0xc084) == X_DISCARD - UINT64_C(0x1000000000);
        for (int b = 0; b < 3; b++)
            ok &= k32(X_JOB_HIGH + 0x18000 + (uint64_t)b * 8) ==
                  (uint32_t)((x_pb_blocks[b] - UINT64_C(0x1000000000)) >> 15);
        ok &= k32(X_JOB_HIGH + 0x10000) == 3 && k32(X_JOB_HIGH + 0x10004) == 3 &&
              k32(X_JOB_HIGH + 0x10060) == 1 && k32(X_JOB_HIGH + 0x14000) == 1;
        expect(ok, "PM state, PM blocks, PM shared/counter as spec 2.3 for the logged placements");
    }
    expect(k64(X_JOB_HIGH + 0x30080) == X_METRICS + 0x40 && k64(X_JOB_HIGH + 0x30088) == X_METRICS_HIGH + 0x40 &&
               k64(X_JOB_HIGH + 0x300a8) == X_SCENE - UINT64_C(0x1000000000) + 0x40 &&
               k64(X_JOB_HIGH + 0x300c0) == X_JOB_HIGH + 0x10040 && k64(X_JOB_HIGH + 0x300cc) == 1,
           "scene 1: metrics, metrics alias, cycle, PM shared+0x40, +0x4c = 1");
    {
        static const uint32_t owner[10][2] = {{0, 1},       {8, 1},          {0x10, 2},
                                              {0x1c, 0x80000}, {0x24, 0x2600}, {0x2c, 0x2600},
                                              {0x40, 4},    {0x48, 152},     {0x5c, 0},
                                              {0x60, 2}};
        int ok = k32(X_JOB_HIGH + 0x20000) == 1 && k64(X_JOB_HIGH + 0x1c014) == X_USC_DIR &&
                 k64(X_JOB_HIGH + 0x1c030) == X_FREELIST &&
                 k64(X_JOB_HIGH + 0x1c04c) == X_JOB_HIGH + 0x20000;
        for (int i = 0; i < 10; i++)
            ok &= k32(X_JOB_HIGH + 0x1c000 + owner[i][0]) ==
                  (owner[i][0] == 0x24u && jm.cold_usc_units ? jm.cold_usc_units : owner[i][1]);
        expect(ok, "USC owner (encode_initial_owner) and inner = 1");
    }
    expect(region_is(0, X_JOB_HIGH + 0x38000, 16, 0) && jm.gfx && !memcmp(jm.gfx, jm.gfx_shadow, 0x134000),
           "timestamps zero; gfx-data untouched before install");
}

static void report_payload(uint32_t type, const uint64_t q[5])
{
    uint8_t *p = fw_va(PRIVATE_VA);
    uint32_t prod;
    size_t rec;
    if (!p)
        return;
    prod = ld32(p, 0xee40 + 0x40 + 0x20);
    rec = 0xee40 + 0x2c0 + (size_t)prod * 0x48;
    memset(p + rec, 0, 0x48);
    st32(p, rec, type);
    for (int i = 0; i < 5; i++)
        st64(p, rec + 4 + (size_t)i * 8, q[i]);
    st32(p, 0xee40 + 0x40 + 0x20, (prod + 1) % 256);
}

/* Role-0 trace record (report channel 1): type 5, trace point at word 44. */
static void trace_record(uint32_t point)
{
    uint8_t *p = fw_va(PRIVATE_VA);
    uint32_t prod;
    size_t rec;
    if (!p)
        return;
    prod = ld32(p, 0xee40 + 0x240 + 0x20);
    rec = 0xee40 + 0xa6ac0 + (size_t)prod * 0x48;
    memset(p + rec, 0, 0x48);
    st32(p, rec, 5);
    st32(p, rec + 44, point);
    st32(p, 0xee40 + 0x240 + 0x20, (prod + 1) % 512);
}

static void gfx_put64(size_t off, uint64_t v)
{
    st64(jm.gfx, off, v);
    st64(jm.gfx_shadow, off, v);
}

static void fw_install_complete(void)
{
    /* As logged: consumers reach the producer, inner consumers 1, both queue
     * registrations, scheduler pointers, control [0x2040000, 0xc00], then an
     * unsolicited EP 0x20 message. */
    kput32(PRIVATE_VA + 0x240, (jm.outer_shift + 2u) % 256u);
    kput32(PRIVATE_VA + 0x250, (jm.outer_shift + 2u) % 256u);
    for (int s = 0; s < 2; s++)
    {
        kput32(X_QUEUE_HIGH + (s ? 0xc000 : 0x4000), 1);
        kput32(X_QUEUE_HIGH + (s ? 0xc000 : 0x4000) + 0x30, 1);
        if (!jm.k.install_no_registration)
            for (int i = 0; i < 5; i++)
                gfx_put64(0xdb430 + (size_t)(10 + s) * 0x28 + (size_t)i * 8, x_logged_slots[s][i]);
        gfx_put64(0xd97e0 + (size_t)(10 + s) * 8,
                  jm.k.install_wrong_pointer ? X_QUEUE_HIGH + 0x18008 : X_CONTROL);
    }
    kput32(X_CONTROL, jm.k.install_bad_control ? 0x2030000 : 0x2040000);
    kput64(X_CONTROL + 0x12, 0xc00);
    jm.installed = 1;
    push(0, 0x20, X_UNSOLICITED);
    if (jm.k.many_traces)
        for (uint32_t i = 0; i < 300; i++)
        {
            trace_record(0x1000 + i);
            if (i % 10 == 0)
                trace_record(0x105); /* periodic: counted, not kept (T2) */
        }
    if (jm.k.recovery_install)
        report(0, 0, 4);
    if (jm.k.crash_install)
        push(0, 1, m.fw[0].crash_req);
    if (jm.k.ttbat_busy_after_install)
        st64(m.ttbs, X_CTX * 16, UINT64_C(0x0005000101230001));
    if (jm.k.progress_changed)
        kput32(X_SIGNALS, 3);
    if (jm.k.stale_c00)
        report_payload(1, x_event_payload);
}

/* ---- Firmware: draw ---------------------------------------------------------------------- */

/* The driver objects at the J813-logged placements (USC blocks: X_USC_BLOCK0..). */
static const struct
{
    uint64_t va, bytes;
    int guards;
} x_objects[] = {{X_USC_DIR, 0x400000, 2}, {X_FREELIST, 0x4000, 1}, {(UINT64_C(0x1000400000) + X_COLD_SHIFT), 0x80000, 2},
                 {(UINT64_C(0x1000488000) + X_COLD_SHIFT), 0x80000, 2}, {(UINT64_C(0x1000510000) + X_COLD_SHIFT), 0x80000, 2},
                 {X_PAGE_LIST, 0x1c000, 2}, {X_METRICS, 0x4000, 2}, {X_SCENE, 0x4000, 2},
                 {X_DISCARD, 0x8000, 2}, {X_TARGET, 0x4000, 2}, {X_TPC, 0x4000, 2},
                 {X_DEFLAKE, 0x4000, 2}, {X_TA_STATUS, 0x4000, 2}, {X_FRAGMENT_STATUS, 0x4000, 2},
                 {X_AUX, 0x8000, 2}, {X_COMPUTE, 0x28000, 2}};
#define X_OBJECTS (sizeof(x_objects) / sizeof(x_objects[0]))
/* Item 90: what the GPU reads through TTBAT[5] at every doorbell: each driver
 * object (and USC block) RW non-global with its guards unmapped, and the PB
 * page-list/metrics firmware aliases on the same backing. */
static int objects_reachable(void)
{
    int ok = 1;
    for (size_t i = 0; i < X_OBJECTS; i++)
    {
        ok &= (x_objects[i].va & 0x7fff) == 0 &&
              leaves(X_CTX, x_objects[i].va, (uint32_t)(x_objects[i].bytes / PAGE), X_LEAF_RW);
        for (int g = 0; g < x_objects[i].guards; g++)
            ok &= unmapped(X_CTX, x_objects[i].va + x_objects[i].bytes + (uint64_t)g * PAGE);
    }
    for (int k = 0; k < 19; k++)
    {
        uint64_t block = X_USC_BLOCK0 + (uint64_t)k * X_USC_BLOCK_STRIDE;
        ok &= leaves(X_CTX, block, 128, X_LEAF_RW) && unmapped(X_CTX, block + 0x200000) &&
              unmapped(X_CTX, block + 0x204000);
    }
    return ok && same_pa(0, X_PAGE_LIST_HIGH, X_CTX, X_PAGE_LIST, 7) &&
           same_pa(0, X_METRICS_HIGH, X_CTX, X_METRICS, 1);
}

/* Item 91: all 35 driver objects a client VM maps (the 16 above, then the 19
 * USC blocks), and what agxw_g17_job_open leaves in each, encoded here from
 * the logged placements: the directory's units in block order, 19 free
 * blocks, 48 PB pages, the 256x256 deflake page; everything else zero. */
#define X_ALL_OBJECTS ((int)X_OBJECTS + 19)
#define X_SENTINEL 0x5a
static void x_all_object(int i, uint64_t *va, uint64_t *bytes)
{
    *va = i < (int)X_OBJECTS ? x_objects[i].va : X_USC_BLOCK0 + (uint64_t)(i - (int)X_OBJECTS) * X_USC_BLOCK_STRIDE;
    *bytes = i < (int)X_OBJECTS ? x_objects[i].bytes : 0x200000;
}
enum xscan_set
{
    X_SCAN_ALL,    /* all 35 objects */
    X_SCAN_DEFLAKE /* the deflake page alone */
};
static void x_open_content(uint64_t va, uint8_t *out, uint64_t bytes)
{
    memset(out, 0, bytes);
    if (va == X_USC_DIR)
        for (uint32_t u = 0; u < 0x2600; u++)
            st64(out, (size_t)u * 8, X_USC_BLOCK0 + (uint64_t)(u / 512) * X_USC_BLOCK_STRIDE + (uint64_t)(u % 512) * 0x1000);
    else if (va == X_FREELIST)
        for (int k = 0; k < 19; k++)
            st64(out, (size_t)k * 0x40, (X_USC_BLOCK0 + (uint64_t)k * X_USC_BLOCK_STRIDE) | (UINT64_C(1) << 61));
    else if (va == X_PAGE_LIST)
        for (int blk = 0; blk < 3; blk++)
            for (int p = 0; p < 16; p++)
                st32(out, (size_t)(blk * 16 + p) * 4, (uint32_t)((x_pb_blocks[blk] - UINT64_C(0x1000000000)) >> 15) + (uint32_t)p);
    else if (va == X_DEFLAKE && AGXW_G17_TARGET_MODEL)
    {
        const uint32_t w = jm.model_dimension ? jm.model_dimension : 256u;
        const uint32_t h = jm.model_height ? jm.model_height : w;
        float halfw = (float)w / 2.0f, halfh = (float)h / 2.0f, neg = -halfh;
        uint32_t fw, fh, fn;
        memcpy(&fw, &halfw, 4); memcpy(&fh, &halfh, 4); memcpy(&fn, &neg, 4);
        st32(out,0x9c0,0x3000); st32(out,0x9c4,0x80000000u|((w+31u)/32u-1u));
        st32(out,0x9c8,(h+31u)/32u-1u); st32(out,0x9d0,fw); st32(out,0x9d4,fw);
        st32(out,0x9d8,fh); st32(out,0x9dc,fn); st32(out,0x9e4,0x3f800000u);
    }
    else if (va == X_DEFLAKE && jm.captured_deflake)
        memcpy(out, jm.captured_deflake, 0x4000);
    else if (va == X_DEFLAKE)
    {
        static const uint32_t words[8][2] = {{0x9c0, 0x3000},     {0x9c4, 0x80000007},
                                             {0x9c8, 7},          {0x9d0, 0x43000000},
                                             {0x9d4, 0x43000000}, {0x9d8, 0x43000000},
                                             {0x9dc, 0xc3000000}, {0x9e4, 0x3f800000}};
        for (int i = 0; i < 8; i++)
            st32(out, words[i][0], words[i][1]);
    }
}
static int vm_read(uint64_t ttb0, uint64_t va, uint8_t *out, size_t n);
struct xscan
{
    uint64_t bytes, sentinel, residue, mismatch;
    int unread;
};
/* Every object (or the deflake page alone) through a VM root: sentinel
 * bytes, sentinel bytes the open would not put there (residue), and bytes
 * that differ from the open's content. */
static void x_scan(uint64_t ttb0, enum xscan_set set, struct xscan *s)
{
    memset(s, 0, sizeof(*s));
    for (int i = 0; i < X_ALL_OBJECTS; i++)
    {
        uint64_t va, bytes;
        uint8_t *have, *want;
        x_all_object(i, &va, &bytes);
        if (set == X_SCAN_DEFLAKE && va != X_DEFLAKE)
            continue;
        have = malloc(bytes), want = malloc(bytes);
        if (have == NULL || want == NULL || vm_read(ttb0, va, have, bytes) != 0)
            s->unread++;
        else
        {
            x_open_content(va, want, bytes);
            for (uint64_t k = 0; k < bytes; k++)
            {
                s->sentinel += have[k] == X_SENTINEL;
                s->residue += have[k] == X_SENTINEL && want[k] != X_SENTINEL;
                s->mismatch += have[k] != want[k];
            }
        }
        s->bytes += bytes;
        free(have);
        free(want);
    }
}
/* graphics_usc.rs encode_initial_owner, encoded here: 0x70 bytes and inner 1. */
static int x_owner_open(void)
{
    static const uint32_t words[10][2] = {{0, 1},          {8, 1},          {0x10, 2},
                                          {0x1c, 0x80000}, {0x24, 0x2600}, {0x2c, 0x2600},
                                          {0x40, 4},       {0x48, 152},     {0x5c, 0},
                                          {0x60, 2}};
    uint8_t want[0x70] = {0}, have[0x70];
    for (int i = 0; i < 10; i++)
        st32(want, words[i][0], words[i][1]);
    st64(want, 0x14, X_USC_DIR);
    st64(want, 0x30, X_FREELIST);
    st64(want, 0x4c, X_JOB_HIGH + 0x20000);
    return xread(0, X_JOB_HIGH + 0x1c000, have, sizeof(have)) == 0 && !memcmp(have, want, sizeof(want)) &&
           k32(X_JOB_HIGH + 0x20000) == 1;
}

/*
 * Item 92 (boot 101): the firmware's allocators across generations. The ring
 * state lives in the descriptor slots, where the native handshake loads it
 * before every submit and stores it back on completion (Linux
 * g18/fw/submission.rs: halLoadPBDesc/halStorePBDesc, halLoadUMADesc/
 * halStoreUMADesc, decoded from the 25G83 kernelcache; "a real Metal render
 * leaves the ring state {7, 7, 0, 0}"). The model's reading of it:
 * - PB slot 0 words 2 and 3, low 22 bits (the decoded counters A and B; zero
 *   at the open, g17/fw/buffer.rs reload_descriptor): consumer and producer
 *   of a ring of 0x1c000 / 4 page indices; the free pages are
 *   [A, B + 48). Each render takes X_PB_PAGES at A and returns them at B + 48.
 * - UMA slot 1 word 1: consumer in the low half, producer in the high half
 *   (the open writes 0x2600 << 32: every unit of the directory free), over a
 *   ring of 0x80000 unit addresses (word 2's high half). Each render takes
 *   X_USC_UNITS at the consumer and returns them at the producer
 *   (graphics_usc.rs: "the firmware has been advancing the free-ring cursors
 *   and returning directory units").
 * Fitted, not measured: 720 units per render makes the second device's sixth
 * render the first to read past the 0x2600 entries 0.19.13.0 rebuilt, as boot
 * 101 showed; two PB pages per render is assumed (with four or more, that
 * rebuild would have broken the fifth). A render that takes an entry that is
 * not one of the pool's units or pages stores one 8x4 group of background as
 * (0,0,0,0) per entry (at most 64) and still completes, the shape of boot
 * 101's sixth generation.
 */
#define X_USC_RING 0x80000u
#define X_USC_UNITS 720u
#define X_PB_RING (0x1c000u / 4u)
#define X_PB_PAGES 2u
#define X_PB_COUNT 0x3fffffu
static int x_valid_unit(uint64_t a)
{
    uint64_t off = a - X_USC_BLOCK0;
    return a >= X_USC_BLOCK0 && off / X_USC_BLOCK_STRIDE < 19 && off % X_USC_BLOCK_STRIDE < 0x200000 &&
           (off & 0xfff) == 0;
}
static int x_valid_page(uint32_t p)
{
    for (int b = 0; b < 3; b++)
    {
        uint32_t first = (uint32_t)((x_pb_blocks[b] - UINT64_C(0x1000000000)) >> 15);
        if (p >= first && p < first + 16)
            return 1;
    }
    return 0;
}
static void fw_take_and_return(uint32_t gen)
{
    static uint64_t units[X_USC_UNITS];
    const uint64_t uma1 = k64(X_UMA_TABLE + 0x20 + 8);
    uint32_t pages[X_PB_PAGES], w2 = k32(X_PB_TABLE + 8), w3 = k32(X_PB_TABLE + 12);
    uint32_t read = w2 & X_PB_COUNT, write = w3 & X_PB_COUNT;
    uint32_t consumer = (uint32_t)uma1, producer = (uint32_t)(uma1 >> 32);
    uint64_t bad = 0;
    for (uint32_t i = 0; i < X_USC_UNITS; i++)
    {
        units[i] = 0;
        if (xread(X_CTX, X_USC_DIR + (uint64_t)((consumer + i) % X_USC_RING) * 8, &units[i], 8) ||
            !x_valid_unit(units[i]))
            jm.bad_units++, bad++;
    }
    for (uint32_t i = 0; i < X_USC_UNITS; i++)
        xwrite(X_CTX, X_USC_DIR + (uint64_t)((producer + i) % X_USC_RING) * 8, &units[i], 8);
    kput64(X_UMA_TABLE + 0x20 + 8,
           ((uint64_t)(producer + X_USC_UNITS) << 32) | (uint32_t)(consumer + X_USC_UNITS));
    for (uint32_t i = 0; i < X_PB_PAGES; i++)
    {
        pages[i] = 0;
        if (xread(X_CTX, X_PAGE_LIST + (uint64_t)((read + i) % X_PB_RING) * 4, &pages[i], 4) ||
            !x_valid_page(pages[i]))
            jm.bad_pages++, bad++;
    }
    for (uint32_t i = 0; i < X_PB_PAGES; i++)
        xwrite(X_CTX, X_PAGE_LIST + (uint64_t)((write + 48 + i) % X_PB_RING) * 4, &pages[i], 4);
    kput32(X_PB_TABLE + 8, (w2 & ~X_PB_COUNT) | ((read + X_PB_PAGES) & X_PB_COUNT));
    kput32(X_PB_TABLE + 12, (w3 & ~X_PB_COUNT) | ((write + X_PB_PAGES) & X_PB_COUNT));
    jm.renders++;
    jm.render_bad = bad;
    if (bad && jm.first_bad_generation == 0)
        jm.first_bad_generation = gen;
}

static void fw_check_user_vm(void)
{
    uint64_t t0 = ld64(m.ttbs, X_CTX * 16), t1 = ld64(m.ttbs, X_CTX * 16 + 8);
    const struct agxw_g17_bundle *b = jm.bundle;
    int ok = 1, a5 = 1;
    uint8_t *page = malloc(PAGE);

    expect((t0 & 1) && (t1 & 1) && (t0 >> 48) == X_CTX && (t1 >> 48) == X_CTX &&
               (t1 & PA_MASK) != PA_PAGETABLES && (t1 & PA_MASK) != (ld64(m.ttbs, 0) & PA_MASK) &&
               (t0 & PA_MASK) != (ld64(m.ttbs, 0) & PA_MASK),
           "TTBAT[5] = (user root, private root) tagged ASID 5, not the kernel roots");
    {
        uint8_t *root = pa_cpu(t1 & PA_MASK);
        int empty = root != NULL;
        for (int i = 0; empty && i < 2048; i++)
            empty = ld64(root, (size_t)i * 8) == 0;
        expect(empty && unmapped(X_CTX, PRIVATE_VA) && unmapped(X_CTX, X_JOB_HIGH),
               "context 5 upper root is an empty page: no kernel VA translates through it");
    }
    expect(jm.ttbat_tlbi_seen && ((AGXW_G17_COLD_MODEL &&
               (ld64(m.ttbs, X_CTX * 16) >> 48) == X_CTX) ||
               (jm.ttbat_tlbi_installed && jm.ttbat_tlbi_ptr[0] == 1 &&
                jm.ttbat_tlbi_ptr[1] == 1 && jm.ttbat_tlbi_producer == 2)),
           "TTBAT[5] published after install and invalidated before the draw producer moved");
    for (uint32_t i = 0; i < b->page_count; i++)
    {
        uint64_t va, pa, pte;
        uint32_t flags;
        const uint8_t *data;
        agxw_g17_bundle_page(b, i, &va, &flags, &data);
        if (xwalk(X_CTX, va, &pa, &pte) ||
            (pte & ~PA_MASK) != (flags == AGXW_G17_BUNDLE_RO ? X_LEAF_RO : X_LEAF_RW) ||
            xread(X_CTX, va, page, PAGE) || memcmp(page, data, PAGE))
            ok = 0;
    }
    expect(ok, "all %u bundle pages via TTBAT[5]: RO ...0080..0C8B / RW ...00C0..0C8B, data identical",
           b->page_count);
    for (int i = 0; i < 16; i++)
        a5 &= region_is(X_CTX, X_PIXELS + (uint64_t)i * PAGE, PAGE, 0xa5);
    jm.a5_at_draw = a5;
    expect(a5, "every output page still 0xa5 at the draw doorbell");
    expect(!unmapped(X_CTX, UINT64_C(0x1000018000)) && !unmapped(X_CTX, UINT64_C(0x10000170200)) &&
               !unmapped(X_CTX, UINT64_C(0x10000170400)) && !unmapped(X_CTX, UINT64_C(0x10000170000)) &&
               !unmapped(X_CTX, UINT64_C(0x10000180000)) && !unmapped(X_CTX, UINT64_C(0x100002d8000)),
           "VDM stream, four programs, scissor and depth-bias arrays reachable via TTBAT[5]");
    {
        ok = 1;
        for (size_t i = 0; i < X_OBJECTS; i++)
        {
            ok &= (x_objects[i].va & 0x7fff) == 0 &&
                  leaves(X_CTX, x_objects[i].va, (uint32_t)(x_objects[i].bytes / PAGE), X_LEAF_RW);
            for (int g = 0; g < x_objects[i].guards; g++)
                ok &= unmapped(X_CTX, x_objects[i].va + x_objects[i].bytes + (uint64_t)g * PAGE);
        }
        expect(ok && x_objects[2].va == x_pb_blocks[0] && x_objects[3].va == x_pb_blocks[1] &&
                   x_objects[4].va == x_pb_blocks[2],
               "driver objects at the J813-logged placements: RW non-global, 0x8000-aligned, guards unmapped");
    }
    {
        uint64_t blocks[19];
        ok = 1;
        for (int k = 0; k < 19; k++)
        {
            uint64_t e = 0;
            xread(X_CTX, X_FREELIST + (uint64_t)k * 0x40, &e, 8);
            blocks[k] = e & ~(UINT64_C(1) << 61);
            ok &= (e >> 61) == 1 && blocks[k] == X_USC_BLOCK0 + (uint64_t)k * X_USC_BLOCK_STRIDE &&
                  leaves(X_CTX, blocks[k], 128, X_LEAF_RW) && unmapped(X_CTX, blocks[k] + 0x200000) &&
                  unmapped(X_CTX, blocks[k] + 0x204000);
        }
        expect(ok, "USC free list: 19 free blocks | 1<<61, each 2 MiB RW with two guards");
        ok = 1;
        for (uint32_t pg = 0; pg < 256 && ok; pg++)
        {
            ok &= xread(X_CTX, X_USC_DIR + (uint64_t)pg * PAGE, page, PAGE) == 0;
            for (uint32_t i = 0; i < 2048 && ok; i++)
            {
                uint32_t u = pg * 2048 + i;
                uint64_t want = u < 0x2600 ? blocks[u / 512] + (uint64_t)(u % 512) * 0x1000 : 0;
                ok &= ld64(page, (size_t)i * 8) == want;
            }
        }
        expect(ok, "USC directory: 0x2600 4-KiB units in block order, entries beyond zero");
    }
    ok = 1;
    for (int blk = 0; blk < 3; blk++)
        for (int p = 0; p < 16; p++)
        {
            uint32_t v = 0;
            xread(X_CTX, X_PAGE_LIST + (uint64_t)(blk * 16 + p) * 4, &v, 4);
            ok &= v == (uint32_t)((x_pb_blocks[blk] - UINT64_C(0x1000000000)) >> 15) + (uint32_t)p;
        }
    {
        uint8_t *pl = malloc(0x1c000);
        ok &= pl && xread(X_CTX, X_PAGE_LIST, pl, 0x1c000) == 0;
        for (size_t i = 48 * 4; ok && i < 0x1c000; i++)
            ok &= pl[i] == 0;
        free(pl);
    }
    expect(ok, "PB page list: 48 entries ((block - DRIVER_BASE) >> 15) + page, rest zero");
    expect(same_pa(0, X_PAGE_LIST_HIGH, X_CTX, X_PAGE_LIST, 7) && same_pa(0, X_METRICS_HIGH, X_CTX, X_METRICS, 1),
           "PB page-list and metrics firmware aliases share the user-VM backing");
    {
        uint8_t d[0x4000];
        /* The eight words of the captured 25G76 deflake page (bundle page
         * 0x10_0006_8000): +0x9d0..+0x9dc carry binary32 of HALF the size. */
        static const uint32_t words[8][2] = {{0x9c0, 0x3000},     {0x9c4, 0x80000007},
                                             {0x9c8, 7},          {0x9d0, 0x43000000},
                                             {0x9d4, 0x43000000}, {0x9d8, 0x43000000},
                                             {0x9dc, 0xc3000000}, {0x9e4, 0x3f800000}};
        ok = xread(X_CTX, X_DEFLAKE, d, sizeof(d)) == 0;
        if (jm.captured_deflake && (!jm.model_dimension || jm.model_dimension == 256u))
            expect(ok && !memcmp(d, jm.captured_deflake, sizeof(d)),
                   "deflake page byte-exact with the captured native deflake page");
        for (int i = 0; i < 8; i++)
        {
            uint32_t want_word = words[i][1];
            if (jm.model_dimension == 64u && words[i][0] == 0x9c4) want_word = 0x80000001u;
            if (jm.model_dimension == 64u && words[i][0] == 0x9c8) want_word = 1u;
            if (jm.model_dimension == 64u && words[i][0] >= 0x9d0 && words[i][0] <= 0x9dc)
                want_word = words[i][0] == 0x9dc ? 0xc2000000u : 0x42000000u;
            ok &= ld32(d, words[i][0]) == want_word;
            st32(d, words[i][0], 0);
        }
        for (size_t i = 0; ok && i < sizeof(d); i++)
            ok &= d[i] == 0;
        expect(ok, "deflake page: the eight 256x256 words, the rest zero");
    }
    expect(region_is(X_CTX, X_METRICS, 0x4000, 0) && region_is(X_CTX, X_SCENE, 0x4000, 0) &&
               region_is(X_CTX, X_DISCARD, 0x8000, 0) && region_is(X_CTX, X_TARGET, 0x4000, 0) &&
               region_is(X_CTX, X_TPC, 0x4000, 0) && region_is(X_CTX, X_TA_STATUS, 0x4000, 0) &&
               region_is(X_CTX, X_FRAGMENT_STATUS, 0x4000, 0) && region_is(X_CTX, X_AUX, 0x8000, 0) &&
               region_is(X_CTX, X_COMPUTE, 0x28000, 0) && region_is(X_CTX, x_pb_blocks[0], 0x80000, 0),
           "metrics, scene, discard, target, tpc, status, aux, compute and PB blocks zero-filled");
    free(page);
}

static void fw_check_draw(void)
{
    static const uint32_t items[2] = {0x8000, 0x10000}, cfg[2] = {0xa800, 0x12800};
    expect(jm.installed, "draw doorbell only after the firmware installed both queues");
    expect(pointer_word(0, 0x40) == 4 && pointer_word(1, 0x40) == 4 && outer_word(2) == (4u + jm.outer_shift) % 256u,
           "draw doorbell: host producers 4 (items 1..3), CL_2 producer 4");
    for (int s = 0; s < 2; s++)
    {
        uint8_t r[24], w[24] = {0};
        st64(w, 8, X_QUEUE_HIGH + (uint64_t)(10 + s) * 0xc0), st32(w, 16, 2);
        w[20] = 4, w[22] = (uint8_t)(10 + s), w[23] = 1;
        expect(xread(0, X_RING + (uint64_t)((2u + jm.outer_shift + (uint32_t)s) % 256u) * 24, r, 24) == 0 && !memcmp(r, w, 24) &&
                   k64(X_QUEUE_HIGH + items[s] + 8) == X_JOB_HIGH + (s ? 0x4000 : 0) &&
                   k64(X_QUEUE_HIGH + items[s] + 16) == X_QUEUE_HIGH + cfg[s] + 0x100 &&
                   k64(X_QUEUE_HIGH + items[s] + 24) == X_QUEUE_HIGH + cfg[s] + 0x200,
               "draw record %d: inner head 4; items 1..3 unchanged", 2 + s);
    }
    fw_check_user_vm();
}

/* Items 59-61: what fragment +0x2104 / +0x210c must hold at a draw doorbell. */
static struct agxw_g17_job_ops job_ops;
static void expect_gpc_words(uint32_t gen)
{
    int copy = (job_ops.flags & AGXW_G17_JOB_GPC_PERF) && m.k.gpc_nonzero;
    expect(k32(X_JOB_HIGH + 0x4000 + 0x2104) == (copy ? 1u : 0u) &&
               k32(X_JOB_HIGH + 0x4000 + 0x210c) == (copy ? 5u : 0u),
           "generation %u: fragment +0x2104/+0x210c hold the sampled GPC bits (or zero)", gen);
}

/* Generation N at its doorbell (items 52-57), checked from the model's memory. */
static void mask_stamps(uint8_t *g)
{
    memset(g + 0x7a0, 0, 16);
    memset(g + 0x8b6, 0, 4);
    memset(g + 0x8c6, 0, 8);
    memset(g + 0x4000 + 0x2150, 0, 4);
    memset(g + 0x4000 + 0x2160, 0, 8);
}

/* Stage 1: tib_blocks in a graph (TA at +0, fragment at +0x4000). It is
 * register 0x10051 in the fragment's main list (90 entries of 12 bytes at
 * +0xa0) and +0x1f38. +0x1fac's tib bits sit in the high word that
 * graphics_job.rs forces to 8 (+0x1fb0), so those bytes are 0x300, 8 for
 * every tib. */
static size_t tib_register_at(const uint8_t *g)
{
    for (size_t i = 0; i < 90u; i++)
        if (ld32(g, 0x4000 + 0xa0 + i * 12u) == 0x10051u)
            return 0x4000 + 0xa0 + i * 12u + 4u;
    return 0;
}
static int tib_sites(const uint8_t *g, uint64_t tib, uint64_t seen[2])
{
    const size_t at = tib_register_at(g);
    seen[0] = at ? ld64(g, at) : UINT64_MAX;
    seen[1] = ld64(g, 0x4000 + 0x1f38);
    return at != 0 && seen[0] == tib && seen[1] == tib &&
           ld64(g, 0x4000 + 0x1fac) == ((UINT64_C(8) << 32) | 0x300u);
}
static void set_tib_sites(uint8_t *g, uint64_t tib)
{
    const size_t at = tib_register_at(g);
    if (at != 0)
        st64(g, at, tib);
    st64(g, 0x4000 + 0x1f38, tib);
}
/* What a draw doorbell found: the tib sites, and the descriptors kept. */
static void tib_at_doorbell(uint32_t gen, const uint8_t *g)
{
    uint64_t seen[2];
    const int ok = tib_sites(g, jm.tib, seen);
    expect(ok, "generation %u: fragment 0x10051 and +0x1f38 hold tib_blocks %llu (got %llu, %llu), +0x1fac "
               "0x300 under +0x1fb0 8 (stage 1)", gen, (unsigned long long)jm.tib,
           (unsigned long long)seen[0], (unsigned long long)seen[1]);
    if (gen <= X_TIB_GENERATIONS)
    {
        jm.tib_ok[gen] = ok;
        jm.tib_seen[gen][0] = seen[0], jm.tib_seen[gen][1] = seen[1];
        memcpy(jm.ta_at[gen], g, sizeof(jm.ta_at[gen]));
        memcpy(jm.fragment_at[gen], g + 0x4000, sizeof(jm.fragment_at[gen]));
    }
}
/* 0.19.21.0 (FAILURE-MODES-g17-compute.md F114, F115): the inner head
 * generation g's three pointers reach. The KMD gives the firmware a pointer
 * ring of 0x500 entries (POINTERS +0x60, render and queue 12 alike) and the
 * consumers wrap with it, as Linux's graphics_pointer_head assumes; the first
 * wrap is at generation 427. Stated here independently of the job core. */
#define X_POINTER_RING 0x500u
static uint32_t x_head(uint32_t gen)
{
    return (1u + 3u * gen) % X_POINTER_RING;
}
/* Items 64, 67, 70: a split TA doorbell. Queue 11's head and record are untouched. */
#define X_TA_START UINT64_C(0x34570a9fa)
#define X_TA_END UINT64_C(0x34570aacb)
static void fw_split_ta(uint32_t gen)
{
    const uint32_t head = x_head(gen), prev = x_head(gen - 1u),
                   producer = (2u * gen + 1u + jm.outer_shift) % 256u;
    uint8_t r[24], w[24] = {0};
    expect(pointer_word(0, 0x40) == head && pointer_word(1, 0x40) == prev && outer_word(2) == producer,
           "split generation %u TA doorbell: queue 10 head %u, queue 11 head still %u, producer %u (item 64)",
           gen, head, prev, producer);
    st64(w, 8, X_QUEUE_HIGH + (uint64_t)10 * 0xc0), st32(w, 16, 2);
    w[20] = (uint8_t)head, w[21] = (uint8_t)(head >> 8), w[22] = 10, w[23] = 1;
    expect(xread(0, X_RING + (uint64_t)((2u * gen + jm.outer_shift) % 256u) * 24, r, 24) == 0 && !memcmp(r, w, 24),
           "split generation %u: the TA record equals the paired one (item 67)", gen);
    expect(k64(X_JOB_HIGH + 0x38000) == 0 && k64(X_JOB_HIGH + 0x38008) == 0,
           "split generation %u: TA timestamps zero at its doorbell (item 70)", gen);
    if (gen == 1u)
        fw_check_user_vm();
    jm.split_ta_doorbells++;
    jm.split_phase = 1;
    jm.ta_done = 0;
    jm.ta_countdown = jm.k.split_ta_never ? 0 : 5;
}
/* Item 89: a retired TA as boots 66, 69 and 97 left it. The record is consumed,
 * the TA pointers reach the head, both timestamps land where the TA descriptor
 * says (+0x8fe/+0x906), and the scheduler reads completed 1, linked 1. No stamp:
 * the firmware writes both stamps only with the pair (fw_stamp_pair). */
static void fw_split_ta_done(void)
{
    const uint32_t gen = jm.generation, producer = (2u * gen + 1u + jm.outer_shift) % 256u, head = x_head(gen);
    if (jm.k.split_recovery_wait)
    {
        report(0, 0, 4);
        return;
    }
    kput64(k64(X_JOB_HIGH + 0x8fe), X_TA_START + gen);
    kput64(k64(X_JOB_HIGH + 0x906), X_TA_END + gen);
    kput32(PRIVATE_VA + 0x240, producer);
    kput32(PRIVATE_VA + 0x250, producer);
    kput32(X_QUEUE_HIGH + 0x4000, head);
    kput32(X_QUEUE_HIGH + 0x4000 + 0x30, head);
    kput32(X_JOB_HIGH + 0x8000 + 0xc, 1);
    kput32(X_JOB_HIGH + 0x8000 + 0x94, 1);
    jm.ta_done = 1;
    jm.ta_done_stalled_us = jm.stalled_us;
}
static void fw_split_fragment(uint32_t gen)
{
    const uint64_t need = job_ops.split_delay_us > AGXW_G17_JOB_SPLIT_MAX_US ? AGXW_G17_JOB_SPLIT_MAX_US
                                                                            : job_ops.split_delay_us;
    expect(jm.split_phase == 1 && jm.ta_done,
           "split generation %u: the fragment record only after the TA retired (item 64)", gen);
    expect(jm.stalled_us - jm.ta_done_stalled_us >= need,
           "split generation %u: %llu us settle after the TA retired (item 64, got %llu)", gen,
           (unsigned long long)need, (unsigned long long)(jm.stalled_us - jm.ta_done_stalled_us));
    jm.split_phase = 0;
}

static void fw_check_next(uint32_t gen)
{
    static const uint32_t items[2] = {0x8000, 0x10000}, cfg[2] = {0xa800, 0x12800};
    const uint32_t head = x_head(gen), stamp = gen * 0x100u;
    static uint8_t g[0x8000];
    int ok = 1, a5 = 1;
    expect(pointer_word(0, 0x40) == head && pointer_word(1, 0x40) == head &&
               outer_word(2) == (2u + 2u * gen + jm.outer_shift) % 256u,
           "generation %u doorbell: pointer heads %u, CL_2 producer %u", gen, head,
           (2u + 2u * gen + jm.outer_shift) % 256u);
    for (int s = 0; s < 2; s++)
    {
        uint8_t r[24], w[24] = {0}, kick[AGXW_G17_SKSM_ADD_KICKS_BYTES], have[AGXW_G17_SKSM_ADD_KICKS_BYTES];
        uint64_t want[3] = {X_JOB_HIGH + (s ? 0x4000 : 0), X_QUEUE_HIGH + cfg[s] + 0x100,
                            X_QUEUE_HIGH + cfg[s] + 0x200};
        st64(w, 8, X_QUEUE_HIGH + (uint64_t)(10 + s) * 0xc0), st32(w, 16, 2);
        w[20] = (uint8_t)head, w[21] = (uint8_t)(head >> 8), w[22] = (uint8_t)(10 + s), w[23] = 1;
        ok &= xread(0, X_RING + (uint64_t)((2u * gen + (uint32_t)s + jm.outer_shift) % 256u) * 24, r, 24) == 0 &&
              !memcmp(r, w, 24);
        for (uint32_t i = 0; i < 3; i++)
        {
            uint32_t absolute = 1u + (gen - 1u) * 3u + i;
            ok &= k64(X_QUEUE_HIGH + items[s] + (uint64_t)(absolute % 0x500u) * 8) == want[i];
        }
        ok &= agxw_g17_encode_sksm_add_kicks_for(s ? AGXW_G17_DATA_MASTER_FRAGMENT
                                                    : AGXW_G17_DATA_MASTER_TILING,
                                                (uint8_t)(10 + s), 2, gen, 1, kick) == 0 &&
              xread(0, X_QUEUE_HIGH + cfg[s] + 0x200, have, sizeof(have)) == 0 &&
              !memcmp(kick, have, sizeof(kick));
    }
    expect(ok, "generation %u: two outer records (head %u), items at 1+3(N-1).., kicks for N", gen, head);
    expect(k64(X_JOB_HIGH + 0x7a0) == stamp && k64(X_JOB_HIGH + 0x7a8) == gen &&
               k32(X_JOB_HIGH + 0x8b6) == stamp && k64(X_JOB_HIGH + 0x8c6) == ((UINT64_C(1) << 40) | gen) &&
               k32(X_JOB_HIGH + 0x4000 + 0x2150) == stamp &&
               k64(X_JOB_HIGH + 0x4000 + 0x2160) == ((UINT64_C(1) << 40) | gen),
           "generation %u: per-generation TA/fragment stamp fields as Linux", gen);
    expect(k64(X_JOB_HIGH + 0x8000) == X_SIGNALS && k32(X_JOB_HIGH + 0x8010) == 0x50 &&
               k32(X_JOB_HIGH + 0x800c) == (jm.k.split ? 1u : 0u) &&
               (jm.k.split ? k64(X_JOB_HIGH + 0x38008) == X_TA_END + gen
                           : k64(X_JOB_HIGH + 0x38000) == 0 && k64(X_JOB_HIGH + 0x38008) == 0),
           "generation %u: scheduler cleared and re-armed, timestamps %s", gen,
           jm.k.split ? "the TA's, completed 1 (split)" : "zero");
    if (jm.gen1_saved && xread(0, X_JOB_HIGH, g, sizeof(g)) == 0)
    {
        static uint8_t first[0x8000];
        int same;
        tib_at_doorbell(gen, g);
        if (AGXW_G17_TARGET_MODEL)
        {
            memset(first, 0, sizeof(first));
            expect(x_descriptors(first) == 0, "resized descriptors encode explicit fixture geometry/placements");
        }
        else
            memcpy(first, jm.gen1_graph, sizeof(first));
        mask_stamps(first);
        mask_stamps(g);
        /* Stage 1: generation 1's bytes with this generation's tib at the sites. */
        set_tib_sites(first, jm.tib);
        same = !memcmp(first, g, sizeof(g));
        if (gen <= X_TIB_GENERATIONS)
            jm.rest_ok[gen] = same;
        expect(same, "generation %u: descriptors match current independently specified target geometry", gen);
    }
    expect(k32(X_SIGNALS + 0x4000 + 40) == stamp - 0x100 && k32(X_SIGNALS + 0x4000 + 44) == stamp - 0x100,
           "generation %u: stamps only from firmware, both still the previous generation's (item 89)", gen);
    expect(objects_reachable(),
           "generation %u: every driver object (and USC block) at its placement through TTBAT[5], RW with "
           "guards unmapped; PB page-list/metrics aliases on the same backing (item 90)", gen);
    {
        /* Item 91: the deflake page a render reads, as the open made it; the
         * model faults a render without it. The allocators are checked as the
         * render takes from them (fw_take_and_return, item 92). */
        struct xscan sc;
        x_scan(ld64(m.ttbs, X_CTX * 16), X_SCAN_DEFLAKE, &sc);
        if (sc.unread || sc.mismatch)
            jm.state_broken = 1;
        expect(!jm.state_broken, "generation %u: deflake page as the open made it (item 91; %llu bytes differ)",
               gen, (unsigned long long)sc.mismatch);
    }
    for (int i = 0; i < 16; i++)
        a5 &= region_is(X_CTX, X_PIXELS + (uint64_t)i * PAGE, PAGE, 0xa5);
    if (jm.no_refill)
        expect(!a5, "generation %u: output not refilled without an expectation (item 77)", gen);
    else
        expect(a5, "generation %u: output refilled with 0xa5 before its doorbell", gen);
    expect_gpc_words(gen);
}

static void write_pixels(void)
{
    uint8_t *img = malloc(AGXW_G17_TRIANGLE_BYTES);
    memcpy(img, jm.pixels, AGXW_G17_TRIANGLE_BYTES);
    if (jm.k.wrong_pixels)
        for (size_t i = 0; i < AGXW_G17_TRIANGLE_BYTES; i += 4)
            img[i] = img[i + 1] = img[i + 2] = 16, img[i + 3] = 255;
    if (jm.k.off_by_one)
        for (size_t i = 0; i < AGXW_G17_TRIANGLE_BYTES; i += 4)
            if (img[i] == 64)
            {
                img[i] = 65; /* still inside the +-1 oracle tolerance */
                break;
            }
    /* Item 92: a USC unit or PB page that is not the pool's stores one 8x4
     * group of background (the corner pixel's value) as (0,0,0,0) per entry,
     * spread over the image. */
    {
        uint8_t background[4];
        memcpy(background, img, 4);
        for (uint64_t g = 0; g < jm.render_bad && g < 64; g++)
        {
            const size_t group = (size_t)((g * 397u) % 2048u), x0 = (group % 32) * 8, y0 = (group / 32) * 4;
            for (size_t y = y0; y < y0 + 4; y++)
                for (size_t x = x0; x < x0 + 8; x++)
                    if (!memcmp(img + (y * 256 + x) * 4, background, 4))
                        memset(img + (y * 256 + x) * 4, 0, 4);
        }
    }
    for (int pg = 0; pg < 16; pg++)
    {
        uint64_t pa, pte, va = X_PIXELS + (uint64_t)pg * PAGE;
        if (xwalk(X_CTX, va, &pa, &pte) || (pte & ~PA_MASK) != X_LEAF_RW ||
            xwrite(X_CTX, va, img + (size_t)pg * PAGE, PAGE))
            violation("output page %llx not writable through TTBAT[5]", (unsigned long long)va);
    }
    free(img);
}

/* Both stamps land with the pair, through the descriptors' own words: TA
 * +0x8a6 (where) / +0x8b6 (value), fragment +0x2140 / +0x2150 (item 89). */
static void fw_stamp_pair(void)
{
    const uint32_t ta = k32(X_JOB_HIGH + 0x8b6), fragment = k32(X_JOB_HIGH + 0x4000 + 0x2150);
    kput32(k64(X_JOB_HIGH + 0x8a6), jm.k.wrong_stamps ? ta + 0x100u : ta);
    kput32(k64(X_JOB_HIGH + 0x4000 + 0x2140), jm.k.wrong_stamps ? fragment + 0x100u : fragment);
}

static void fw_draw_complete(void)
{
    const uint32_t gen = jm.generation ? jm.generation : 1u;
    /* 0.19.20.0: compute records consumed in between shift render's ring position. */
    const uint32_t head = x_head(gen), outer = (2u + 2u * gen + jm.outer_shift) % 256u;
    if (jm.k.recovery_draw || (jm.k.recovery_next && gen >= 2u) || jm.state_broken)
    {
        report(0, 0, 4);
        return;
    }
    if (jm.k.crash_draw)
    {
        push(0, 1, m.fw[0].crash_req);
        return;
    }
    if (jm.k.corrupt_cursor_draw)
    {
        uint8_t *p = fw_va(PRIVATE_VA);
        if (p)
            st32(p, 0xee40 + 0x40 + 0x20, 999);
        return;
    }
    fw_take_and_return(gen); /* item 92 */
    write_pixels();
    for (int s = 0; s < 2; s++)
        if (!(jm.k.fragment_stuck && s == 1))
        {
            kput32(X_QUEUE_HIGH + (s ? 0xc000 : 0x4000), head);
            kput32(X_QUEUE_HIGH + (s ? 0xc000 : 0x4000) + 0x30, head);
        }
    kput32(PRIVATE_VA + 0x240, outer);
    kput32(PRIVATE_VA + 0x250, outer);
    fw_stamp_pair();
    kput32(X_JOB_HIGH + 0x8000 + 0xc, 2);
    if (!jm.k.linked_stuck)
        kput32(X_JOB_HIGH + 0x8000 + 0x94, 0);
    if (!jm.k.list_not_empty)
        kput64(X_JOB_LIST, 0);
    if (!jm.k.no_report && !jm.k.stale_c00)
    {
        uint64_t q[5];
        memcpy(q, x_event_payload, sizeof(q));
        if (jm.k.no_c00)
            q[0] = 0x400;
        report_payload(1, q);
    }
    jm.completed = 1;
}

/* ---- Firmware: queue 12 (0.19.20.0, FAILURE-MODES-g17-compute.md N) ---------------------- */
/* Install and dispatch as m5/live_boot.rs drives them. At each doorbell the
 * model reads the five queue-12 objects through TTBAT[0] and requires them to
 * equal its own expectation, byte for byte: zero objects plus the port's
 * install encoding for the job's owner and the stream the test named, then
 * at every later doorbell its copy of what it last accepted (with its own
 * firmware writes) plus prepare_next_dispatch and publish_dispatch for that
 * generation. So the job core wrote exactly those bytes, nothing else. */
#define XC_OBJECTS 5
#define XC_MAX 0x20000u
static const uint64_t xc_va[XC_OBJECTS] = {AGXW_G17_COMPUTE_DESC, AGXW_G17_COMPUTE_ENTRY,
                                           AGXW_G17_COMPUTE_SIGNALS, AGXW_G17_COMPUTE_GRAPH,
                                           AGXW_G17_COMPUTE_LIST};
static const uint32_t xc_bytes[XC_OBJECTS] = {0x10000u, 0x20000u, 0x4000u, 0x10000u, 0x4000u};
static uint8_t xc_have[XC_OBJECTS][XC_MAX], xc_want[XC_OBJECTS][XC_MAX];

static void xc_objects(uint8_t (*b)[XC_MAX], struct agxw_g17_compute_objects *o)
{
    o->descriptor = b[0], o->entry = b[1], o->signals = b[2], o->graph = b[3], o->list = b[4];
}
static int xc_read(uint8_t (*b)[XC_MAX])
{
    for (int i = 0; i < XC_OBJECTS; i++)
        if (xread(0, xc_va[i], b[i], xc_bytes[i]) != 0)
            return -1;
    return 0;
}
static int xc_matches_want(void)
{
    if (xc_read(xc_have) != 0)
        return 0;
    for (int i = 0; i < XC_OBJECTS; i++)
        if (memcmp(xc_have[i], xc_want[i], xc_bytes[i]) != 0)
            return 0;
    return 1;
}
static void xc_owner(struct agxw_g17_compute_owner *o)
{
    o->storage = X_COMPUTE, o->context_id = X_CTX, o->usc_control = X_JOB_HIGH + 0x1c000;
}
/* The stream the test says compute generation `gen` names. */
static uint64_t xc_base(uint32_t gen)
{
    return jm.stream_base[gen % 64u] != 0u ? jm.stream_base[gen % 64u] : jm.compute_base;
}
static uint64_t xc_end(uint32_t gen)
{
    return jm.stream_base[gen % 64u] != 0u ? jm.stream_end[gen % 64u] : jm.compute_end;
}
static void xc_command(struct agxw_g17_translated_compute *t, uint32_t gen)
{
    memset(t, 0, sizeof(*t));
    t->usc_exec_base = UINT64_C(0x10000000000);
    t->control_stream_base = xc_base(gen);
    t->control_stream_end = xc_end(gen);
    t->control_stream_terminator = xc_end(gen) - 4u;
}
static const uint64_t xc_slots[5] = {1, AGXW_G17_COMPUTE_ENTRY, AGXW_G17_COMPUTE_ENTRY_LOW,
                                     UINT64_C(4) << 32, 2};
static void xc_registration(struct agxw_g17_compute_registration *r)
{
    memcpy(r->slot, xc_slots, sizeof(r->slot));
    r->scheduler = AGXW_G17_COMPUTE_GRAPH + AGXW_G17_COMPUTE_CONTROL;
}

static void fw_compute_install_check(void)
{
    struct agxw_g17_compute_objects want;
    struct agxw_g17_compute_owner owner;
    struct agxw_g17_translated_compute t;
    memset(xc_want, 0, sizeof(xc_want));
    xc_objects(xc_want, &want);
    xc_owner(&owner);
    xc_command(&t, 1);
    expect(agxw_g17_compute_install_encode(&want, &owner, &t) == 0 && xc_matches_want(),
           "compute install doorbell: the five queue-12 objects equal the port's install encoding for owner "
           "{0x1000650000, context 5, JOB_HIGH + 0x1c000} and stream [%llx, %llx) (F93, F94)",
           (unsigned long long)xc_base(1), (unsigned long long)xc_end(1));
    expect(leaves(0, AGXW_G17_COMPUTE_DESC, 4, X_LEAF_SHARED) && leaves(0, AGXW_G17_COMPUTE_ENTRY, 8, X_LEAF_SHARED) &&
               leaves(0, AGXW_G17_COMPUTE_GRAPH, 4, X_LEAF_SHARED) &&
               leaves(0, AGXW_G17_COMPUTE_SIGNALS, 1, X_LEAF_SHARED) &&
               leaves(0, AGXW_G17_COMPUTE_LIST, 1, X_LEAF_SHARED) &&
               leaves(0, AGXW_G17_COMPUTE_DESC_LOW, 4, X_LEAF_RW) &&
               leaves(0, AGXW_G17_COMPUTE_ENTRY_LOW, 8, X_LEAF_RW) &&
               same_pa(0, AGXW_G17_COMPUTE_DESC, 0, AGXW_G17_COMPUTE_DESC_LOW, 4) &&
               same_pa(0, AGXW_G17_COMPUTE_ENTRY, 0, AGXW_G17_COMPUTE_ENTRY_LOW, 8) &&
               unmapped(0, AGXW_G17_COMPUTE_DESC + 0x10000u + 0x4000u),
           "compute install doorbell: DESC/ENTRY/GRAPH/SIGNALS/LIST FW_SHARED_RW, DESC_LOW/ENTRY_LOW "
           "GPU_SHARED_RW on the same pages (F91)");
}

/* The stream the descriptor names, read the way the firmware would: the CDM
 * base register (0x1a420) and terminator (+0xee0) of the descriptor, the
 * words through TTBAT[context]. Only the KMD's two admitted shapes may
 * arrive (N2); a launch's program VA selects the dispatch's effect. */
static void fw_compute_stream(uint32_t gen)
{
    const uint32_t number = k32(AGXW_G17_COMPUTE_DESC + 0x4cu), ctx = k32(AGXW_G17_COMPUTE_DESC + 0x0cu);
    const uint64_t base = k64(AGXW_G17_COMPUTE_DESC + 0x50u), term = k64(AGXW_G17_COMPUTE_DESC + 0xee0u);
    uint32_t w[12] = {0};
    int ok = number == 0x1a420u && ctx == X_CTX && base == xc_base(gen) && term == xc_end(gen) - 4u &&
             (term - base == 44u || term - base == 4u) &&
             xread((int)ctx, base, w, (size_t)(term - base) + 4u) == 0;
    jm.compute_pipeline = 0;
    if (ok && term - base == 44u)
    {
        ok = (w[0] >> 27) == 0u && (w[3] & 0xbfffff00u) == 0u && (w[3] & 0x40000000u) != 0u &&
             (w[10] & ~0x1c1eu) == 0x60000160u && w[11] == 0x40000000u;
        jm.compute_pipeline = ((uint64_t)(w[1] >> 22) << 38) | ((uint64_t)w[2] << 6);
    }
    else if (ok)
        ok = ((w[0] & ~0x1c1eu) == 0x60000160u || w[0] == 0x60024102u) && w[1] == 0x40000000u;
    jm.compute_shape_ok += ok;
    expect(ok, "compute dispatch %u: the descriptor names the stream through context 5 and it is one of the two "
               "admitted shapes (N2): CDM base %llx, terminator %llx", gen, (unsigned long long)base,
           (unsigned long long)term);
}

static void fw_compute_doorbell(void)
{
    const uint32_t producer = outer_word(2), index = (producer + 255u) % 256u;
    struct agxw_g17_compute_registration reg;
    struct agxw_g17_compute_owner owner;
    struct agxw_g17_compute_objects want;
    struct agxw_g17_translated_compute t;
    uint8_t r[24], w[24];
    uint32_t gen;
    jm.compute_doorbells++;
    expect(xread(0, X_RING + (uint64_t)index * 24, r, 24) == 0 && outer_word(0) == index && outer_word(1) == index,
           "compute doorbell %d: the consumers stand at its record %u, nothing earlier outstanding (F74, F95)",
           jm.compute_doorbells, index);
    expect((jm.completed || (AGXW_G17_COLD_MODEL && jm.generation == 0u)) && jm.draw_countdown == 0 && jm.compute_countdown == 0 && jm.compute_install_countdown == 0,
           "compute doorbell %d: no render or compute in flight (F74)", jm.compute_doorbells);
    if (!jm.compute_installed)
    {
        expect(agxw_g17_compute_outer_record(0, 0, w) == 0 && !memcmp(r, w, 24),
               "compute install doorbell: the outer record names queue 12, inner head 1 (F96)");
        fw_compute_install_check();
        if (!jm.k.compute_install_never)
            jm.compute_install_countdown = 3;
        return;
    }
    gen = jm.compute_generation + 1u;
    expect(agxw_g17_compute_outer_record(1, gen, w) == 0 && !memcmp(r, w, 24),
           "compute dispatch %u: the outer record names queue 12, inner head %u (F96)", gen, x_head(gen));
    /* What the model accepted last (with its own writes), then the generation's staging. */
    memcpy(xc_want, xc_have, sizeof(xc_want));
    xc_objects(xc_want, &want);
    xc_owner(&owner);
    xc_command(&t, gen);
    xc_registration(&reg);
    {
        const int staged = gen == 1u || agxw_g17_compute_stage_next(&want, &owner, &t, gen, &reg) == 0;
        const int ok = staged && agxw_g17_compute_publish_dispatch(want.graph, gen, &reg) == 0 && xc_matches_want();
        jm.compute_objects_ok += ok;
        expect(ok, "compute dispatch %u: the queue-12 objects equal what the model accepted plus %s and "
                   "publish_dispatch, nothing else (F95, F101)",
               gen, gen == 1u ? "nothing (generation 1 was staged at install)" : "prepare_next_dispatch");
    }
    fw_compute_stream(gen);
    jm.compute_generation = gen;
    /* The firmware links the scheduler record while it runs. */
    kput64(AGXW_G17_COMPUTE_LIST, AGXW_G17_COMPUTE_SCHEDULER);
    kput32(AGXW_G17_COMPUTE_SCHEDULER + 0x94u, 1);
    if (!jm.k.compute_never)
        jm.compute_countdown = 5;
}

static void fw_compute_install_complete(void)
{
    const uint32_t producer = outer_word(2);
    kput32(AGXW_G17_COMPUTE_GRAPH + AGXW_G17_COMPUTE_POINTERS, 1);
    kput32(AGXW_G17_COMPUTE_GRAPH + AGXW_G17_COMPUTE_POINTERS + 0x30u, 1);
    for (int i = 0; i < 5; i++)
        gfx_put64(0xdb430 + 12u * 0x28u + (size_t)i * 8u, xc_slots[i]);
    gfx_put64(0xd97e0 + 12u * 8u, AGXW_G17_COMPUTE_GRAPH + AGXW_G17_COMPUTE_CONTROL);
    kput32(AGXW_G17_COMPUTE_GRAPH + AGXW_G17_COMPUTE_CONTROL, 0x2040000);
    kput64(AGXW_G17_COMPUTE_GRAPH + AGXW_G17_COMPUTE_CONTROL + 0x12u, UINT64_C(1) << 12);
    kput32(PRIVATE_VA + 0x240, producer);
    kput32(PRIVATE_VA + 0x250, producer);
    jm.outer_shift++;
    jm.compute_installed = 1;
    xc_read(xc_have);
}

static void fw_compute_effect(void)
{
    for (int i = 0; i < jm.effect_count; i++)
    {
        const struct xeffect *e = &jm.effects[i];
        uint8_t *buf;
        if (e->pipeline != jm.compute_pipeline || jm.compute_pipeline == 0u || (buf = malloc(e->bytes)) == NULL)
            continue;
        if (e->copy)
            expect(xread(X_CTX, e->src, buf, e->bytes) == 0, "compute effect: copy source readable");
        else
            for (uint64_t o = 0; o + 4u <= e->bytes; o += 4u)
                memcpy(buf + o, &e->value, 4);
        expect(xwrite(X_CTX, e->dst, buf, e->bytes) == 0, "compute effect: destination writable through context 5");
        free(buf);
        jm.effects_run++;
        return;
    }
}

static void fw_compute_complete(void)
{
    const uint32_t gen = jm.compute_generation, head = x_head(gen), producer = outer_word(2);
    if (jm.k.compute_recovery)
    {
        report(0, 0, 4);
        return;
    }
    fw_compute_effect();
    kput32(AGXW_G17_COMPUTE_GRAPH + AGXW_G17_COMPUTE_POINTERS, head);
    kput32(AGXW_G17_COMPUTE_GRAPH + AGXW_G17_COMPUTE_POINTERS + 0x30u, head);
    kput32(AGXW_G17_COMPUTE_SCHEDULER + 0xcu, 1);
    kput32(AGXW_G17_COMPUTE_SCHEDULER + 0x94u, 0);
    /* The stamp lands where the descriptor says (+0xf40), with its value (+0xf50). */
    kput32(k64(AGXW_G17_COMPUTE_DESC + 0xf40u), k32(AGXW_G17_COMPUTE_DESC + 0xf50u));
    kput64(AGXW_G17_COMPUTE_LIST, 0);
    kput32(PRIVATE_VA + 0x240, producer);
    kput32(PRIVATE_VA + 0x250, producer);
    jm.outer_shift++;
    jm.compute_ran++;
    if (!jm.k.compute_no_report)
    {
        const uint64_t q[5] = {UINT64_C(1) << 12, 0, 0, 0, 0};
        report_payload(1, q);
    }
    xc_read(xc_have);
}

/* Is the newest outer record queue 12's? (Render's name queues 10 and 11.) */
static int compute_record_newest(void)
{
    uint8_t r[24];
    const uint32_t index = (outer_word(2) + 255u) % 256u;
    return (jm.doorbells >= 2 || AGXW_G17_COLD_MODEL) && xread(0, X_RING + (uint64_t)index * 24, r, 24) == 0 &&
           r[22] == AGXW_G17_COMPUTE_QUEUE_ID;
}

/* ---- Model hooks --------------------------------------------------------------------------- */

static int job_control(int role, uint64_t msg)
{
    if (msg != X_DOORBELL)
        return 0;
    if (role != 0)
        violation("job doorbell on role %d", role);
    if (compute_record_newest())
    {
        fw_compute_doorbell();
        return 1;
    }
    expect(jm.compute_countdown == 0 && jm.compute_install_countdown == 0,
           "render doorbell: no compute in flight (F74)");
    jm.doorbells++;
    if (jm.doorbells == 1)
    {
        fw_check_install();
        if (!jm.k.install_never)
            jm.install_countdown = 3;
    }
    else if (jm.k.split && jm.split_phase == 0)
    {
        /* Item 66: the TA doorbell of a split generation. */
        if (jm.generation != 0u && !jm.completed)
            violation("split generation %u TA doorbell before the previous one completed", jm.generation + 1u);
        jm.completed = 0;
        jm.generation++;
        fw_split_ta(jm.generation);
    }
    else if (jm.k.split)
    {
        fw_split_fragment(jm.generation);
        if (jm.generation == 1u)
        {
            jm.draw_doorbell = 1;
            jm.gen1_saved = xread(0, X_JOB_HIGH, jm.gen1_graph, sizeof(jm.gen1_graph)) == 0;
            tib_at_doorbell(1, jm.gen1_graph);
            jm.rest_ok[1] = jm.gen1_saved;
            fw_check_draw();
        }
        else
            fw_check_next(jm.generation);
        expect_gpc_words(jm.generation);
        kput32(X_JOB_HIGH + 0x8000 + 0x94, 1);
        kput64(X_JOB_LIST, X_JOB_HIGH + 0x8000);
        jm.draw_countdown = 20;
    }
    else if (jm.doorbells == 2)
    {
        jm.draw_doorbell = 1;
        jm.generation = 1;
        jm.gen1_saved = xread(0, X_JOB_HIGH, jm.gen1_graph, sizeof(jm.gen1_graph)) == 0;
        tib_at_doorbell(1, jm.gen1_graph);
        jm.rest_ok[1] = jm.gen1_saved;
        fw_check_draw();
        expect_gpc_words(1);
        /* The firmware links the scheduler into the job list while it runs. */
        kput32(X_JOB_HIGH + 0x8000 + 0x94, 1);
        kput64(X_JOB_LIST, X_JOB_HIGH + 0x8000);
        jm.draw_countdown = 20;
    }
    else
    {
        /* Generation N only after generation N-1 completed. */
        if (!jm.completed)
            violation("generation %d doorbell before the previous one completed", jm.doorbells - 1);
        jm.completed = 0;
        jm.generation = (uint32_t)(jm.doorbells - 1);
        fw_check_next(jm.generation);
        kput32(X_JOB_HIGH + 0x8000 + 0x94, 1);
        kput64(X_JOB_LIST, X_JOB_HIGH + 0x8000);
        jm.draw_countdown = 20;
    }
    return 1;
}
static void job_tick(void)
{
    if (jm.install_countdown > 0 && --jm.install_countdown == 0)
        fw_install_complete();
    if (jm.ta_countdown > 0 && --jm.ta_countdown == 0)
        fw_split_ta_done();
    if (jm.draw_countdown > 0 && --jm.draw_countdown == 0)
        fw_draw_complete();
    if (jm.compute_install_countdown > 0 && --jm.compute_install_countdown == 0)
        fw_compute_install_complete();
    if (jm.compute_countdown > 0 && --jm.compute_countdown == 0)
        fw_compute_complete();
}
static void job_sleep(uint32_t us)
{
    if (!jm.running)
        return;
    /* Stage B (T): from this sleep on, every step costs num/den of its length. */
    if (jm.cost_switch_at != 0 && jm.sleeps + 1 == jm.cost_switch_at)
        vclock.num = jm.cost_switch_num, vclock.den = jm.cost_switch_den;
    jm.sleeps++;
    if (us < 1000)
        jm.short_sleeps++;
}
static void job_stall(uint32_t us)
{
    if (jm.running)
        jm.stalled_us += us;
}
static void job_tlbi(void)
{
    uint64_t t0, t1;
    if (!jm.running)
        return;
    if (lower_aliases_mapped())
        jm.lower_tlbi_seen = 1;
    t0 = ld64(m.ttbs, X_CTX * 16), t1 = ld64(m.ttbs, X_CTX * 16 + 8);
    if ((t0 || t1) && !jm.ttbat_tlbi_seen && !jm.k.ttbat_busy_before && !jm.k.ttbat_busy_after_install)
    {
        jm.ttbat_tlbi_seen = 1;
        jm.ttbat_tlbi_installed = jm.installed;
        jm.ttbat_tlbi_ptr[0] = pointer_word(0, 0x40);
        jm.ttbat_tlbi_ptr[1] = pointer_word(1, 0x40);
        jm.ttbat_tlbi_producer = outer_word(2);
    }
}
static int job_fifo_full(int role)
{
    return jm.running && jm.k.fifo_full_install && role == 0;
}

/* ---- Platform callbacks for the job --------------------------------------------------------- */

static int job_allocate(void *c, uint32_t purpose, uint64_t bytes, struct agxw_g17_job_memory *out)
{
    uint8_t *cpu;
    (void)c;
    jm.allocations++;
    if (jm.record)
    {
        if (jm.recorded < sizeof(jm.log) / sizeof(jm.log[0]))
            jm.log[jm.recorded] = (struct agxw_g17_job_request){purpose, 0, bytes};
        jm.recorded++;
    }
    if (jm.k.alloc_fail_at && jm.allocations == jm.k.alloc_fail_at)
        return -1;
    out->physical = phys_alloc(bytes, 100 + (int)purpose, &cpu);
    out->cpu = cpu;
    out->bytes = bytes;
    return 0;
}
/* 0.19.20.0: the WDDM read_physical (a cached alias of the translated PFNs):
 * at most one page, the PA inside one model allocation. */
static int job_read_physical(void *c, uint64_t pa, void *out, uint32_t n)
{
    uint8_t *first, *last;
    (void)c;
    jm.compute_reads++;
    if (jm.k.read_fail || n == 0u || (pa & (PAGE - 1u)) + n > PAGE || (first = pa_cpu(pa)) == NULL ||
        (last = pa_cpu(pa + n - 1u)) == NULL || last != first + n - 1u)
        return -1;
    memcpy(out, first, n);
    return 0;
}
/* Item 87: the WDDM allocator's shape -- a prewarmed block of exactly
 * (purpose, bytes) when one is ready, else a live allocation. */
static uint32_t pool_live;
static int pool_allocate(void *c, uint32_t purpose, uint64_t bytes, struct agxw_g17_job_memory *out)
{
    if (agxw_g17_job_pool_take((struct agxw_g17_job_pool *)c, purpose, bytes, out) == 0)
        return 0;
    pool_live++;
    return job_allocate(&jm, purpose, bytes, out);
}
static int32_t failing_table_allocate(void *c, uint32_t level, struct agxw_kernel_uat_page *out)
{
    (void)c, (void)level, (void)out;
    jm.table_allocs++;
    return -1;
}

/* ---- Cases ------------------------------------------------------------------------------------ */

static struct agxw_g17_job *job, *job2;
static struct agxw_g17_bundle bundle;
static struct agxw_g17_job_expect expectation;
static struct agxw_g17_job_ops job_ops = {&jm, job_allocate, AGXW_G17_JOB_GPC_PERF, 0, job_read_physical, 0, 0};
/* (declared above for the model's doorbell checks) */
static int happy_allocations;

static int start(const struct jknobs *k, FILE *transcript)
{
    struct knobs ok = {0};
    int s;
    memset(&ext, 0, sizeof(ext));
    run_case(&ok, &s, transcript);
    {
        uint8_t *gfx = jm.gfx, *shadow = jm.gfx_shadow;
        const uint8_t *pixels = jm.pixels, *deflake = jm.captured_deflake;
        const struct agxw_g17_bundle *b = jm.bundle;
        memset(&jm, 0, sizeof(jm));
        jm.gfx = gfx, jm.gfx_shadow = shadow, jm.pixels = pixels, jm.bundle = b;
        jm.captured_deflake = deflake;
    }
    memset(jm.gfx, 0, 0x134000);
    memset(jm.gfx_shadow, 0, 0x134000);
    jm.k = *k;
    ext.control = job_control;
    ext.tick = job_tick;
    ext.sleep = job_sleep;
    ext.stall = job_stall;
    ext.tlbi = job_tlbi;
    ext.a2i_full = job_fifo_full;
    memset(job, 0, sizeof(*job));
    memset(job2, 0, sizeof(*job2));
    if (k->table_fail)
        boot->config.uat_ops.allocate_page = failing_table_allocate;
    if (k->registration_preexisting)
        gfx_put64(0xdb430 + 10 * 0x28, 1);
    if (k->outer_nonzero)
        kput32(PRIVATE_VA + 0x240, 1);
    if (k->ttbat_busy_before)
        st64(m.ttbs, X_CTX * 16, UINT64_C(0x0005000101230001));
    if (k->pb_slot_busy)
        kput32(X_PB_TABLE, 0x1234);
    jm.running = 1;
    return s;
}

static int run_job(struct agxw_g17_job *j)
{
    return agxw_g17_job_run_triangle(j, boot, &bundle, &job_ops, jm.gfx, &expectation);
}

/* Everything the job made stays mapped: user VM through the job's own root,
 * kernel objects through context 0. */
static int still_mapped(const struct agxw_g17_job *j)
{
    uint64_t pa, pte;
    const struct agxw_g17_job_object *o[] = {&j->usc_directory, &j->usc_freelist, &j->pb_blocks[0],
                                             &j->page_list,     &j->target,       &j->auxiliary,
                                             &j->compute};
    if (!j->trace.user_root)
        return 1;
    for (uint32_t i = 0; i < j->run_count; i++)
        if (j->runs[i].mapped && (walk(j->trace.user_root, j->runs[i].va, &pa, &pte) ||
                                  walk(j->trace.user_root, j->runs[i].va + j->runs[i].bytes - PAGE,
                                       &pa, &pte)))
            return 0;
    for (size_t i = 0; i < sizeof(o) / sizeof(o[0]); i++)
        if (o[i]->mapped && walk(j->trace.user_root, o[i]->va, &pa, &pte))
            return 0;
    if (j->graph.cpu && (unmapped(0, X_JOB_HIGH) || unmapped(0, X_JOB_LOW)))
        return 0;
    if (j->entries[1].cpu && (unmapped(0, X_ENTRY_HIGH + 0x20000) || unmapped(0, X_ENTRY_LOW + 0x20000)))
        return 0;
    return j->user_mapper.mapping_count == j->trace.user_mappings;
}

static void after_fault(const char *name, const struct agxw_g17_job *j)
{
    check(boot->faulted && j->faulted && j->trace.faulted && j->trace.retained && j->trace.quarantined,
          "%s: session faulted, job retained and quarantined", name);
    check(m.nstop == 2 && m.stop_order[0] == 0 && m.stop_order[1] == 1 && !(m.cpu[0] & 0x30) &&
              !(m.cpu[1] & 0x30) && boot->trace.retained,
          "%s: CPUs stopped GFX then GFX1, RUN and bit 5 clear, startup retained", name);
    check(agxw_g17_boot_poll(boot) == AGXW_G17_BOOT_ERR_STATE &&
              agxw_g17_boot_send_control(boot, 0, X_DOORBELL) == AGXW_G17_BOOT_ERR_STATE,
          "%s: the faulted session refuses polls and sends", name);
    {
        const struct agxw_g17_job_postmortem *pm = &j->postmortem;
        uint8_t *image = malloc(AGXW_G17_TRIANGLE_BYTES), digest[32];
        struct agxw_g17_triangle_check c;
        int same;
        /* Before TTBAT[5] is published the model cannot walk context 5; nothing
         * drew, so the retained pages must still hold the bundle's 0xa5. */
        if (image && xread(X_CTX, X_PIXELS, image, AGXW_G17_TRIANGLE_BYTES) != 0)
            memset(image, 0xa5, AGXW_G17_TRIANGLE_BYTES);
        same = image && !memcmp(image, j->rgba, AGXW_G17_TRIANGLE_BYTES);
        check(pm->taken == 1 && pm->magic == AGXW_G17_JOB_POSTMORTEM_MAGIC &&
                  pm->version == AGXW_G17_JOB_POSTMORTEM_VERSION && pm->size == sizeof(*pm),
              "%s: post-mortem taken once after the stop (items 39, 41)", name);
        check(same, "%s: post-mortem image equals the retained output pages", name);
        if (image)
        {
            agxw_g17_triangle_check(image, &c);
            agxw_g17_sha256(image, AGXW_G17_TRIANGLE_BYTES, digest);
            check(pm->oracle[0] == c.foreground && pm->oracle[1] == c.background &&
                      pm->oracle[2] == c.unexpected && pm->oracle[3] == c.wrong &&
                      !memcmp(pm->image_sha256, digest, 32),
                  "%s: post-mortem oracle counts and hash describe that image", name);
        }
        free(image);
        check(!memcmp(pm->scheduler, j->graph.cpu + 0x8000, sizeof(pm->scheduler)) &&
                  !memcmp(pm->control, j->queues.cpu + 0x18000, sizeof(pm->control)) &&
                  !memcmp(pm->fragment_descriptor, j->graph.cpu + 0x4000,
                          sizeof(pm->fragment_descriptor)) &&
                  !memcmp(pm->pm_state, j->graph.cpu + 0xc000, sizeof(pm->pm_state)) &&
                  !memcmp(pm->usc_state, j->graph.cpu + 0x1c000, sizeof(pm->usc_state)),
              "%s: post-mortem objects copied from the retained memory", name);
        check(!j->succeeded && j->trace.status != 0, "%s: post-mortem never turns into success (item 40)",
              name);
        check(pm->live.magic == AGXW_G17_STOPPED_MAGIC && (pm->live.flags & AGXW_G17_STOPPED_LIVE) &&
                  !(pm->live.flags & (AGXW_G17_STOPPED_NOT_RUNNING | AGXW_G17_STOPPED_POWER_OFF)) &&
                  (pm->live.cpu_control[0] & 0x10) && (pm->live.cpu_control[1] & 0x10) &&
                  pm->live.gmmu_fault_info == ((UINT64_C(0xd8c0) << 8) | 64) &&
                  pm->live.slot[AGXW_G17_STOPPED_SLOT_PROGRESS] == ((UINT64_C(0xc078) << 8) | 64),
              "%s: live registers read once at the failure, both CPUs still running (items 62-63)", name);
    }
    {
        /* Items 48-50: guarded, read-only, Linux's list only. */
        struct agxw_g17_stopped_regs regs;
        unsigned long w0 = mmio_writes, r0 = stopped_reads;
        agxw_g17_boot_read_stopped(boot, &regs);
        check(regs.magic == AGXW_G17_STOPPED_MAGIC && regs.size == sizeof(regs) && regs.flags == 0 &&
                  regs.selected_queue == 11 && regs.queue_completed == ((UINT64_C(0x21028) << 8) | 64) &&
                  regs.gmmu_fault_info == ((UINT64_C(0xd8c0) << 8) | 64) &&
                  regs.slot[AGXW_G17_STOPPED_SLOT_PROGRESS] == ((UINT64_C(0xc078) << 8) | 64) &&
                  stopped_reads - r0 == 23 && mmio_writes == w0,
              "%s: stopped registers read after the stop, 23 listed reads, no write (items 48-50)", name);
        m.k.other_queue_selected = 1;
        r0 = stopped_reads;
        agxw_g17_boot_read_stopped(boot, &regs);
        check(regs.flags == AGXW_G17_STOPPED_QUEUE_SKIPPED && regs.queue_completed == 0 &&
                  stopped_reads - r0 == 20 && mmio_writes == w0,
              "%s: another queue selected: queue registers skipped, selector untouched (item 49)", name);
        m.k.other_queue_selected = 0;
        m.k.cpu_busy_after_stop = 1;
        r0 = stopped_reads;
        agxw_g17_boot_read_stopped(boot, &regs);
        {
            unsigned long l0 = live_reads;
            agxw_g17_boot_read_stopped(boot, &regs);
            check(regs.flags == AGXW_G17_STOPPED_NOT_QUIESCED && stopped_reads == r0 &&
                      live_reads == l0 && regs.power[0] == 0 && mmio_writes == w0,
                  "%s: CPU not quiescent: nothing past the ASC status read (item 48)", name);
        }
        m.k.cpu_busy_after_stop = 0;
    }
}

static void after_refusal(const char *name, const struct agxw_g17_job *j, uint64_t ttbat0)
{
    check(!j->published && !j->faulted && boot->running && !boot->faulted && m.nstop == 0 &&
              jm.doorbells == 0 && ld64(m.ttbs, X_CTX * 16) == ttbat0,
          "%s: refused before publication: no doorbell, no stop, TTBAT[5] untouched", name);
    check(j->trace.retained == (j->trace.allocations != 0), "%s: allocations retained (%u)", name,
          j->trace.allocations);
    check(j->postmortem.taken == 0 && j->postmortem.magic == 0 && j->postmortem.live.magic == 0,
          "%s: no post-mortem or live read for a refusal before publication (items 41, 63)", name);
    {
        struct agxw_g17_stopped_regs regs;
        unsigned long r0 = stopped_reads, w0 = mmio_writes;
        agxw_g17_boot_read_stopped(boot, &regs);
        check(regs.flags == AGXW_G17_STOPPED_NOT_FAULTED && stopped_reads == r0 && mmio_writes == w0,
              "%s: running session: stopped-register read refuses (item 48)", name);
    }
}

static void common(const char *name, const struct agxw_g17_job *j)
{
    check(m.graph_frees == 0 && m.table_frees == 0 && still_mapped(j),
          "%s: nothing freed or unmapped", name);
    check(m.violations == 0 && !memcmp(jm.gfx, jm.gfx_shadow, 0x134000),
          "%s: no model violation; gfx-data only written by the firmware", name);
    check(run_job((struct agxw_g17_job *)j) == AGXW_G17_JOB_ERR_STATE, "%s: second run refused", name);
    check(boot->report_log.magic == AGXW_G17_REPORT_LOG_MAGIC &&
              boot->report_log.size == sizeof(boot->report_log) &&
              boot->report_log.channel0_seen == boot->trace.reports_drained &&
              boot->report_log.channel1_seen == boot->trace.trace_records,
          "%s: report log counts every drained record (items 36, 37)", name);
}

static void fault_case(const char *name, struct jknobs k, int status, uint32_t stage)
{
    int s;
    check(start(&k, NULL) == 0 && boot->running, "%s: startup reached RUNNING", name);
    s = run_job(job);
    check(s == status && job->trace.status == status && job->trace.failed_stage == stage &&
              job->trace.published,
          "%s: fails closed after publication at stage %u with %d (got stage %u, %d, detail %llx)",
          name, stage, status, job->trace.failed_stage, s, (unsigned long long)job->trace.detail);
    after_fault(name, job);
    common(name, job);
    jm.running = 0;
}

static void refusal_case(const char *name, struct jknobs k, int status, uint32_t stage)
{
    int s;
    uint64_t ttbat0;
    check(start(&k, NULL) == 0 && boot->running, "%s: startup reached RUNNING", name);
    ttbat0 = ld64(m.ttbs, X_CTX * 16);
    s = run_job(job);
    check(s == status && job->trace.failed_stage == stage,
          "%s: refused at stage %u with %d (got stage %u, %d, detail %llx)", name, stage, status,
          job->trace.failed_stage, s, (unsigned long long)job->trace.detail);
    after_refusal(name, job, ttbat0);
    common(name, job);
    jm.running = 0;
}

/* ---- Inputs ------------------------------------------------------------------------------------ */

static uint8_t *slurp(const char *path, size_t *size)
{
    FILE *f = path ? fopen(path, "rb") : NULL;
    uint8_t *data;
    long n;
    if (!f)
        return NULL;
    fseek(f, 0, SEEK_END);
    n = ftell(f);
    rewind(f);
    data = malloc((size_t)n);
    if (!data || fread(data, 1, (size_t)n, f) != (size_t)n)
    {
        fclose(f);
        free(data);
        return NULL;
    }
    fclose(f);
    *size = (size_t)n;
    return data;
}

/* Synthetic bundle: no captured data. VDM, programs, scissor, depth bias and
 * the 16 0xa5 output pages at the native VAs. */
static uint8_t *synthetic_bundle(size_t *size)
{
    static const struct
    {
        uint64_t va;
        uint32_t flags, pages;
    } runs[] = {{UINT64_C(0x1000018000), 1, 2},  {X_PIXELS, 3, 16},
                {UINT64_C(0x10000170000), 3, 2}, {UINT64_C(0x10000180000), 3, 1},
                {UINT64_C(0x100002d8000), 1, 1}};
    uint32_t count = 0, at = 0;
    uint8_t *b;
    for (size_t i = 0; i < sizeof(runs) / sizeof(runs[0]); i++)
        count += runs[i].pages;
    *size = 64 + (size_t)count * (16 + PAGE);
    b = calloc(1, *size);
    memcpy(b, "M5GFXR01", 8);
    st32(b, 8, 1), st32(b, 12, 64), st32(b, 16, 0x4000), st32(b, 20, count), st32(b, 24, 256);
    st32(b, 28, 256), st32(b, 32, 1024), st32(b, 36, 3), st64(b, 40, X_PIXELS);
    for (size_t i = 0; i < sizeof(runs) / sizeof(runs[0]); i++)
        for (uint32_t p = 0; p < runs[i].pages; p++, at++)
        {
            uint8_t *r = b + 64 + (size_t)at * (16 + PAGE);
            st64(r, 0, runs[i].va + (uint64_t)p * PAGE), st32(r, 8, runs[i].flags), st32(r, 12, 0x4000);
            if (runs[i].va == X_PIXELS)
                memset(r + 16, 0xa5, PAGE);
            else
                for (uint32_t w = 0; w < PAGE; w += 4)
                    st32(r + 16, w, 0x53594e00u ^ (at << 16) ^ w);
        }
    st64(b, 48, agxw_g17_fnv1a64(b + 64, *size - 64));
    return b;
}

static uint8_t *synthetic_pixels(void)
{
    uint8_t *img = malloc(AGXW_G17_TRIANGLE_BYTES);
    for (int i = 0; i < 65536; i++)
    {
        int x = 2 * (i % 256) + 1, y = 2 * (i / 256) + 1;
        int inside = y > 64 && y < 448 && 2 * x + y > 576 && 2 * x - y < 448;
        img[4 * i] = inside ? 64 : 16, img[4 * i + 1] = inside ? 128 : 16;
        img[4 * i + 2] = inside ? 191 : 16, img[4 * i + 3] = 255;
    }
    return img;
}

static void hex(FILE *f, const uint8_t *d, size_t n)
{
    for (size_t i = 0; i < n; i++)
        fprintf(f, "%02x", d[i]);
}
static void write_trace_json(const char *path, const struct agxw_g17_job_trace *t)
{
    FILE *f = fopen(path, "w");
    if (!f)
        return;
    fprintf(f, "{\n  \"magic\": %u, \"version\": %u, \"size\": %u, \"stage\": %u,\n", t->magic,
            t->version, t->size, t->stage);
    fprintf(f, "  \"failed_stage\": %u, \"status\": %d, \"detail\": %llu,\n", t->failed_stage,
            t->status, (unsigned long long)t->detail);
    fprintf(f, "  \"published\": %u, \"faulted\": %u, \"retained\": %u, \"context_id\": %u,\n",
            t->published, t->faulted, t->retained, t->context_id);
    fprintf(f, "  \"bundle_pages\": %u, \"bundle_runs\": %u, \"user_mappings\": %u, "
               "\"kernel_mappings\": %u, \"allocations\": %u, \"allocated_bytes\": %llu,\n",
            t->bundle_pages, t->bundle_runs, t->user_mappings, t->kernel_mappings, t->allocations,
            (unsigned long long)t->allocated_bytes);
    fprintf(f, "  \"doorbells\": %u, \"install_polls\": %u, \"draw_polls\": %u, \"outer_head\": %u,\n",
            t->doorbells, t->install_polls, t->draw_polls, t->outer_head);
    /* Stage B (trace version 3): the measured waits, microseconds and counts. */
    fprintf(f, "  \"waits\": {");
    for (unsigned w = 0; w < 3u; w++)
        fprintf(f, "%s\"%s\": {\"max_us\": %u, \"timeout_us\": %u, \"waits\": %u, \"timeouts\": %u, "
                   "\"backstops\": %u}",
                w ? ", " : "", w == 0 ? "install" : w == 1 ? "first" : "next", t->waits.max_us[w],
                t->waits.timeout_us[w], t->waits.waits[w], t->waits.timeouts[w], t->waits.backstops[w]);
    fprintf(f, "},\n");
    fprintf(f, "  \"unsolicited\": %u, \"unsolicited_message\": %llu,\n", t->unsolicited,
            (unsigned long long)t->unsolicited_message);
    fprintf(f, "  \"oracle\": [%u, %u, %u, %u], \"oracle_passed\": %u, \"output_matches\": %u,\n",
            t->oracle[0], t->oracle[1], t->oracle[2], t->oracle[3], t->oracle_passed,
            t->output_matches);
    fprintf(f, "  \"ttbat\": [%llu, %llu], \"user_root\": %llu, \"empty_root\": %llu,\n",
            (unsigned long long)t->ttbat[0], (unsigned long long)t->ttbat[1],
            (unsigned long long)t->user_root, (unsigned long long)t->empty_root);
    fprintf(f, "  \"placements\": [");
    for (int i = 0; i < AGXW_G17_JOB_PLACEMENTS; i++)
        fprintf(f, "%s%llu", i ? ", " : "", (unsigned long long)t->placements[i]);
    fprintf(f, "],\n  \"snapshots\": [\n");
    for (int s = 0; s < (int)AGXW_G17_JOB_SNAPSHOTS; s++)
    {
        fprintf(f, "    {\"outer\": [%u, %u, %u], \"inner\": [", t->outer[s][0], t->outer[s][1],
                t->outer[s][2]);
        for (int i = 0; i < 6; i++)
            fprintf(f, "%s%u", i ? ", " : "", t->inner[s][i]);
        fprintf(f, "], \"progress\": [");
        for (int i = 0; i < 5; i++)
            fprintf(f, "%s%u", i ? ", " : "", t->progress[s][i]);
        fprintf(f, "], \"registration\": [");
        for (int q = 0; q < 2; q++)
        {
            fprintf(f, "%s[", q ? ", " : "");
            for (int i = 0; i < 5; i++)
                fprintf(f, "%s%llu", i ? ", " : "", (unsigned long long)t->registration[s][q][i]);
            fprintf(f, "]");
        }
        fprintf(f, "], \"scheduler_pointer\": [%llu, %llu], \"control\": [%llu, %llu]}%s\n",
                (unsigned long long)t->scheduler_pointer[s][0],
                (unsigned long long)t->scheduler_pointer[s][1], (unsigned long long)t->control[s][0],
                (unsigned long long)t->control[s][1], s + 1 < (int)AGXW_G17_JOB_SNAPSHOTS ? "," : "");
    }
    fprintf(f, "  ],\n  \"scheduler\": [%u, %u], \"job_list\": [%llu, %llu], \"signalled\": [%llu, %llu],\n",
            t->scheduler[0], t->scheduler[1], (unsigned long long)t->job_list[0],
            (unsigned long long)t->job_list[1], (unsigned long long)t->signalled[0],
            (unsigned long long)t->signalled[1]);
    fprintf(f, "  \"pb_descriptor\": [%u, %u, %u, %u], \"uma_descriptor\": [%llu, %llu, %llu, %llu],\n",
            t->pb_descriptor[0], t->pb_descriptor[1], t->pb_descriptor[2], t->pb_descriptor[3],
            (unsigned long long)t->uma_descriptor[0], (unsigned long long)t->uma_descriptor[1],
            (unsigned long long)t->uma_descriptor[2], (unsigned long long)t->uma_descriptor[3]);
    fprintf(f, "  \"bundle_sha256\": \"");
    hex(f, t->bundle_sha256, 32);
    fprintf(f, "\", \"output_sha256\": \"");
    hex(f, t->output_sha256, 32);
    fprintf(f, "\"\n}\n");
    fclose(f);
}

/* ---- Main ------------------------------------------------------------------------------------- */

static int arrays_equal32(const uint32_t *a, const uint32_t *b, int n)
{
    return !memcmp(a, b, (size_t)n * 4);
}

/* ---- Items 78-83: a device VM owned by the harness (as VidMm + the WDDM device would) ---- */
static struct agxw_kernel_uat_mapper dev_mapper, dev_mapper_b;
static struct ntasi_agx_uat_path_snapshot dev_journal[64];
static void triangle_uapi(struct agxw_g17_uapi_cmd_render *c)
{
    memset(c, 0, sizeof(*c));
    c->base.flags = AGXW_G17_RENDER_PROCESS_EMPTY_TILES | AGXW_G17_RENDER_RSRC_SPEC_HI;
    c->base.vdm_ctrl_stream_base = UINT64_C(0x1000018000);
    c->base.isp_scissor_base = UINT64_C(0x10000180000);
    c->base.isp_dbias_base = UINT64_C(0x100002d8000);
    c->base.ppp_multisamplectl = 0x88u, c->base.ppp_ctrl = 0x202u;
    c->base.width_px = 256u, c->base.height_px = 256u, c->base.layers = 1u;
    c->base.utile_width_px = 32u, c->base.utile_height_px = 32u, c->base.samples = 1u;
    c->base.isp_merge_upper_x = c->base.isp_merge_upper_y = 0x3bddb3d9u;
    c->base.bg.usc = 0x170200u, c->base.bg.rsrc_spec = 0x40u;
    c->base.eot.usc = 0x170400u;
    c->base.partial_bg.usc = 0x170000u, c->base.partial_bg.rsrc_spec = 0x40u;
    c->base.partial_eot.usc = 0x170400u;
    c->base.isp_bgobjdepth = 0x3f800000u;
    c->bg_rsrc_spec_hi = c->bg_partial_rsrc_spec_hi = 0xffff8000u;
}
/* Build a 42/42 VM in `mapper` and map the bundle's pages into it as a client
 * would (skipping `skip_va`, adding one extra RW page at `extra_va`). */
static int device_vm_on(struct agxw_kernel_uat_mapper *mapper, uint64_t *ttb0, uint64_t *ttb1,
                        uint64_t skip_va, uint64_t extra_va)
{
    static const struct ntasi_agx_uat_prot ro = {1, 2, 0, 0, 2, 0, 1}, rw = {1, 2, 1, 0, 2, 0, 1};
    struct ntasi_agx_uat_params geometry = {42, 42};
    struct agxw_g17_job_memory r, e, page;
    struct agxw_kernel_uat_page root, empty;
    if (job_allocate(&jm, AGXW_G17_JOB_MEM_ROOT, PAGE, &r) != 0 ||
        job_allocate(&jm, AGXW_G17_JOB_MEM_ROOT, PAGE, &e) != 0)
        return -1;
    root.physical_address = r.physical, root.cpu_cookie = (uint64_t)(uintptr_t)r.cpu, root.platform_cookie = r.physical;
    empty.physical_address = e.physical, empty.cpu_cookie = (uint64_t)(uintptr_t)e.cpu, empty.platform_cookie = e.physical;
    memset(mapper, 0, sizeof(*mapper));
    agxw_kernel_uat_init(mapper, &boot->config.uat_ops);
    if (agxw_kernel_uat_configure_geometry(mapper, &root, &empty, UINT64_C(0x4000),
                                           (UINT64_C(1) << 42) - UINT64_C(0x8000), &geometry) != 0)
        return -2;
    for (uint32_t i = 0; i < bundle.page_count;)
    {
        static uint64_t pages[64];
        uint64_t va, next;
        uint32_t flags, next_flags, n = 1;
        const uint8_t *data;
        if (agxw_g17_bundle_page(&bundle, i, &va, &flags, &data) != 0)
            return -3;
        if (va == skip_va)
        {
            i++;
            continue;
        }
        /* Contiguous same-permission runs, as a client's allocations would be. */
        while (i + n < bundle.page_count && n < 64u &&
               agxw_g17_bundle_page(&bundle, i + n, &next, &next_flags, NULL) == 0 &&
               next == va + (uint64_t)n * PAGE && next_flags == flags && next != skip_va)
            n++;
        if (job_allocate(&jm, AGXW_G17_JOB_MEM_BUNDLE, (uint64_t)n * PAGE, &page) != 0)
            return -4;
        for (uint32_t k = 0; k < n; k++)
        {
            if (agxw_g17_bundle_page(&bundle, i + k, NULL, NULL, &data) != 0)
                return -3;
            memcpy(page.cpu + (size_t)k * PAGE, data, PAGE);
            pages[k] = page.physical + (uint64_t)k * PAGE;
        }
        if (agxw_kernel_uat_map_pages(mapper, va, pages, n, flags == AGXW_G17_BUNDLE_RO ? &ro : &rw,
                                      dev_journal, 64) != 0)
            return -5;
        i += n;
    }
    if (extra_va != 0)
    {
        if (job_allocate(&jm, AGXW_G17_JOB_MEM_BUNDLE, PAGE, &page) != 0 ||
            agxw_kernel_uat_map_pages(mapper, extra_va, &page.physical, 1, &rw, dev_journal, 64) != 0)
            return -6;
    }
    *ttb0 = r.physical | 1u | ((uint64_t)X_CTX << 48);
    *ttb1 = e.physical | 1u | ((uint64_t)X_CTX << 48);
    return 0;
}
static int device_vm(uint64_t *ttb0, uint64_t *ttb1, uint64_t skip_va, uint64_t extra_va)
{
    return device_vm_on(&dev_mapper, ttb0, ttb1, skip_va, extra_va);
}
/* Item 90: read `n` bytes at `va` through a VM's own root (not TTBAT). */
static int vm_read(uint64_t ttb0, uint64_t va, uint8_t *out, size_t n)
{
    for (size_t done = 0; done < n; done += PAGE)
    {
        uint64_t pa, pte;
        uint8_t *cpu;
        if (walk(ttb0 & PA_MASK, va + done, &pa, &pte) || !(cpu = pa_cpu(pa)))
            return -1;
        memcpy(out + done, cpu, n - done < PAGE ? n - done : PAGE);
    }
    return 0;
}
/* Item 90: every driver object page of the model's list translates to the same
 * physical page through both roots, with the same RW leaf. */
static int same_objects(uint64_t ttb_a, uint64_t ttb_b)
{
    int ok = 1;
    for (size_t i = 0; i <= X_OBJECTS; i++)
    {
        uint64_t va = i < X_OBJECTS ? x_objects[i].va : X_USC_BLOCK0;
        uint64_t bytes = i < X_OBJECTS ? x_objects[i].bytes : 19u * X_USC_BLOCK_STRIDE;
        for (uint64_t off = 0; off < bytes; off += PAGE)
        {
            uint64_t pa, pb, ta, tb;
            int ra = walk(ttb_a & PA_MASK, va + off, &pa, &ta), rb = walk(ttb_b & PA_MASK, va + off, &pb, &tb);
            if (i == X_OBJECTS && (off % X_USC_BLOCK_STRIDE) >= 0x200000)
                ok &= ra != 0 && rb != 0; /* USC block guards */
            else
                ok &= ra == 0 && rb == 0 && pa == pb && (ta & ~PA_MASK) == X_LEAF_RW && ta == tb;
        }
    }
    return ok;
}
static uint64_t retag(uint64_t ttb, uint32_t ctx)
{
    return (ttb & ~(UINT64_C(0xffff) << 48)) | ((uint64_t)ctx << 48);
}
static int unmapped_in(struct agxw_kernel_uat_mapper *mapper, uint64_t va)
{
    uint64_t pa = 0, pte = 0;
    return agxw_kernel_uat_translate(mapper, va, &pa, &pte) == NTASI_AGX_UAT_ERR_UNMAPPED;
}
/* Items 91, 92: client A's shaders write every byte of every driver object
 * its VM maps, allocator lists included, through TTBAT[5]. Returns the bytes
 * written. */
static uint64_t fill_objects_via_ttbat(uint8_t value)
{
    uint8_t page[PAGE];
    uint64_t total = 0;
    memset(page, value, sizeof(page));
    for (int i = 0; i < X_ALL_OBJECTS; i++)
    {
        uint64_t va, bytes;
        x_all_object(i, &va, &bytes);
        for (uint64_t off = 0; off < bytes; off += PAGE)
            if (xwrite(X_CTX, va + off, page, PAGE) == 0)
                total += PAGE;
    }
    return total;
}
/* Items 91, 92: the kernel-only state the scrub must leave as the firmware
 * holds it, read through context 0: the graph's scheduler block and its tail
 * past the timestamps, signals, queues, job list, both SKSM rings, the outer
 * ring and its state. (Descriptors, the allocator records [0xc000, 0x38010)
 * and PB/UMA slots are rebuilt; the case checks them against the open.) */
#define X_HELD_BYTES (0x4000 + 0x7ff0 + 0xc000 + 0x20000 + 0x4000 + 0x40000 + 256 * 24 + 0x30)
static int held_snapshot(uint8_t *out)
{
    static const struct
    {
        uint64_t va, bytes;
    } held[] = {{X_JOB_HIGH + 0x8000, 0x4000}, {X_JOB_HIGH + 0x38010, 0x7ff0}, {X_SIGNALS, 0xc000},
                {X_QUEUE_HIGH, 0x20000}, {X_JOB_LIST, 0x4000}, {X_ENTRY_HIGH, 0x40000},
                {X_RING, 256 * 24}, {PRIVATE_VA + 0x240, 0x30}};
    size_t at = 0;
    for (size_t i = 0; i < sizeof(held) / sizeof(held[0]); i++)
    {
        if (xread(0, held[i].va, out + at, (size_t)held[i].bytes) != 0)
            return -1;
        at += (size_t)held[i].bytes;
    }
    return at == X_HELD_BYTES ? 0 : -1;
}
/* Item 91: the platform barrier (the WDDM ops' DSB SY), counted; while
 * barrier_scan is set it also records what every object held at that moment. */
static void job_barrier(void *c)
{
    (void)c;
    jm.barriers++;
    if (jm.barrier_scan)
    {
        struct xscan sc;
        x_scan(jm.barrier_root, X_SCAN_ALL, &sc);
        jm.barrier_mismatch = sc.mismatch + (uint64_t)sc.unread;
        jm.barrier_owner_open = x_owner_open();
    }
}

/* integration/agx-wddm-g17-refusal reuses everything above (the firmware
 * model, start(), device_vm()) with its own main. */
#ifndef AGXW_G17_JOB_MODEL_ONLY
/* ---- Stage B: the job waits measured in time (waits design 2a-2c) -------------------------- */
/* (F) the condition never comes at the nominal 1 ms step: the old status and
 * detail, at the ruled deadline from the wait's origin; (T) steps fifty times
 * cheaper and three times dearer: still the deadline in model time, and in
 * the cheap run more calls than the old count; a frozen counter: only the
 * backstop ends it, with its own detail; (E) the condition comes: measured,
 * no expiry; a generation submitted after a long idle gap has a fresh origin.
 * The details are the ones the counted waits gave (pinned from the run of
 * these cases against the pre-stage-B code). */
#define PIN_INSTALL_DETAIL UINT64_C(0x20010010000)
#define PIN_FIRST_DETAIL UINT64_C(0x404044444440000)
#define PIN_NEXT_DETAIL UINT64_C(0x404064474470000)

struct jtimed
{
    int status;
    uint32_t stage, elapsed, timeouts, backstops, polls, max_us, waits;
    uint64_t detail;
};

static struct jtimed jtimed_read(const struct agxw_g17_job *j, uint32_t w, uint32_t polls, int status)
{
    struct jtimed r;
    r.status = status;
    r.stage = j->trace.failed_stage;
    r.detail = j->trace.detail;
    r.elapsed = j->trace.waits.timeout_us[w];
    r.timeouts = j->trace.waits.timeouts[w];
    r.backstops = j->trace.waits.backstops[w];
    r.max_us = j->trace.waits.max_us[w];
    r.waits = j->trace.waits.waits[w];
    r.polls = polls;
    return r;
}

static void jclock(uint64_t num, uint64_t den, int frozen)
{
    vclock.num = num, vclock.den = den, vclock.frozen = frozen, vclock.read_ps = 0;
}

/* Generation 2 (2c) after a retired generation 1: never retires when stuck. */
static struct jtimed next_case(uint64_t num, uint64_t den, int frozen, int stuck)
{
    struct jknobs k = {0};
    uint64_t tag = 0;
    uint32_t n = 0;
    int r;
    jclock(1, 1, 0);
    job_ops.split_delay_us = 0;
    if (start(&k, NULL) != 0 || run_job(job) != 0)
    {
        struct jtimed bad = {.status = 99};
        return bad;
    }
    jm.no_refill = 1; /* item 77: a submit without expectation is not refilled */
    jclock(num, den, frozen);
    r = agxw_g17_job_submit(job, NULL, 0, 0x77, NULL);
    if (r == 0 && stuck)
        jm.draw_countdown = 0; /* the firmware never completes generation 2 */
    if (r == 0)
        while ((r = agxw_g17_job_service(job, &tag)) == AGXW_G17_JOB_SERVICE_PENDING && n < 3000000u)
            n++, agxw_g17_boot_sleep(boot, 1000);
    jclock(1, 1, 0);
    return jtimed_read(job, AGXW_G17_JOB_WAIT_NEXT, job->generations[1].polls, r);
}

static void stage_b_job_waits(void)
{
    static const uint64_t scale[3][2] = {{1, 50}, {1, 1}, {3, 1}};
    struct jtimed r;
    int s;

    job_ops.split_delay_us = 0; /* paired publication throughout */

    /* 2a: the graphics queue install never completes: 1.5 s from its doorbell. */
    for (int i = 0; i < 4; i++)
    {
        const int frozen = i == 3;
        const uint64_t num = frozen ? 1 : scale[i][0], den = frozen ? 1 : scale[i][1];
        const uint32_t step = (uint32_t)(1000u * num / den);
        struct jknobs k = {0};
        k.install_never = 1;
        jclock(num, den, frozen);
        check(start(&k, NULL) == 0, "stage B 2a: startup reached RUNNING");
        s = run_job(job);
        jclock(1, 1, 0);
        r = jtimed_read(job, AGXW_G17_JOB_WAIT_INSTALL, job->trace.install_polls, s);
        if (!frozen)
            check(s == AGXW_G17_JOB_ERR_TIMEOUT && r.stage == AGXW_G17_JOB_STAGE_INSTALL_POLL &&
                      r.detail == PIN_INSTALL_DETAIL && r.timeouts == 1 && r.backstops == 0 &&
                      r.elapsed >= 1500000u && r.elapsed <= 1500000u + 2u * step &&
                      (den != 50 || r.polls > 1000u),
                  "stage B 2a (%s x%llu/%llu): install expires at 1.5 s of model time with the old "
                  "status and detail (got %d, stage %u, detail %llx, %u us, %u polls; old count 1000)",
                  den == 1 && num == 1 ? "F" : "T", (unsigned long long)num, (unsigned long long)den, s,
                  r.stage, (unsigned long long)r.detail, r.elapsed, r.polls);
        else
            check(s == AGXW_G17_JOB_ERR_TIMEOUT &&
                      r.detail == AGXW_G17_WAIT_BACKSTOP(AGXW_G17_JOB_WAIT_BACKSTOP_CLASS + AGXW_G17_JOB_WAIT_INSTALL,
                                                         PIN_INSTALL_DETAIL) &&
                      r.backstops == 1 && r.polls >= 150000u && r.polls <= 150001u,
                  "stage B 2a (frozen counter): the backstop ends the install after 150000 polls with "
                  "its own detail (got %d, detail %llx, %u polls)",
                  s, (unsigned long long)r.detail, r.polls);
        jm.running = 0;
    }

    /* 2b: generation 1 never retires: 200 s from its publication. (T) a
     * mixed run: 250000 calls at a fiftieth of the step (5 s: a counted wait
     * gives up at 200000 calls), then one second per call; and x3. */
    for (int i = 0; i < 2; i++)
    {
        struct jknobs k = {0};
        k.no_c00 = 1;
        if (i == 0)
            jclock(1, 50, 0);
        else
            jclock(3, 1, 0);
        check(start(&k, NULL) == 0, "stage B 2b: startup reached RUNNING");
        if (i == 0)
            jm.cost_switch_at = 250000, jm.cost_switch_num = 1000, jm.cost_switch_den = 1;
        s = run_job(job);
        jclock(1, 1, 0);
        r = jtimed_read(job, AGXW_G17_JOB_WAIT_FIRST, job->trace.draw_polls, s);
        check(s == AGXW_G17_JOB_ERR_TIMEOUT && r.stage == AGXW_G17_JOB_STAGE_DRAW_POLL &&
                  r.detail == PIN_FIRST_DETAIL && r.timeouts == 1 && r.backstops == 0 &&
                  r.elapsed >= 200000000u && r.elapsed <= 200000000u + (i == 0 ? 2000000u : 6000u) &&
                  (i != 0 || r.polls > 200000u),
              "stage B 2b (T %s): generation 1 expires at 200 s of model time, old status and detail "
              "(got %d, stage %u, detail %llx, %u us, %u calls; old count 200000)",
              i == 0 ? "x1/50 then 1 s per call" : "x3", s, r.stage, (unsigned long long)r.detail,
              r.elapsed, r.polls);
        jm.running = 0;
    }

    /* 2c: a later generation never retires: 10 s from its publication. */
    r = next_case(1, 1, 0, 1);
    check(r.status == AGXW_G17_JOB_ERR_TIMEOUT && r.stage == AGXW_G17_JOB_STAGE_DRAW_POLL &&
              r.detail == PIN_NEXT_DETAIL && r.timeouts == 1 && r.backstops == 0 && r.elapsed == 10000000u &&
              r.polls == 10001u,
          "stage B 2c (F): generation 2 expires at 10 s from its publication, old status and detail "
          "(got %d, stage %u, detail %llx, %u us, %u calls)",
          r.status, r.stage, (unsigned long long)r.detail, r.elapsed, r.polls);
    jm.running = 0;
    for (int i = 0; i < 3; i += 2)
    {
        const uint64_t num = scale[i][0], den = scale[i][1];
        r = next_case(num, den, 0, 1);
        check(r.status == AGXW_G17_JOB_ERR_TIMEOUT && r.detail == PIN_NEXT_DETAIL && r.timeouts == 1 &&
                  r.backstops == 0 && r.elapsed >= 10000000u &&
                  r.elapsed <= 10000000u + 2u * (uint32_t)(1000u * num / den) && (den != 50 || r.polls > 10000u),
              "stage B 2c (T x%llu/%llu): generation 2 expires at 10 s of model time (got %u us, %u calls; "
              "old count 10000)",
              (unsigned long long)num, (unsigned long long)den, r.elapsed, r.polls);
        jm.running = 0;
    }
    r = next_case(1, 1, 1, 1);
    check(r.status == AGXW_G17_JOB_ERR_TIMEOUT &&
              r.detail == AGXW_G17_WAIT_BACKSTOP(AGXW_G17_JOB_WAIT_BACKSTOP_CLASS + AGXW_G17_JOB_WAIT_NEXT,
                                                 PIN_NEXT_DETAIL) &&
              r.backstops == 1 && r.polls >= 1000000u && r.polls <= 1000001u,
          "stage B 2c (frozen counter): the backstop ends generation 2 after 1000000 calls with its own "
          "detail (got %d, detail %llx, %u calls)",
          r.status, (unsigned long long)r.detail, r.polls);
    jm.running = 0;

    /* (E) generation 2 retires: measured from its publication; then, after a
     * 30 s idle gap, generation 3 has its own origin and retires too. */
    r = next_case(1, 1, 0, 0);
    check(r.status == AGXW_G17_JOB_SERVICE_RETIRED && r.waits == 1 && r.timeouts == 0 &&
              r.max_us == 1000u * (r.polls - 1u),
          "stage B 2c (E): generation 2 retires after %u us (%u calls, one 1 ms step between calls), no expiry",
          r.max_us, r.polls);
    {
        uint64_t tag = 0;
        uint32_t n = 0;
        int x;
        agxw_g17_boot_sleep(boot, 30000000u); /* 30 s idle, longer than the 10 s deadline */
        x = agxw_g17_job_submit(job, NULL, 0, 0x78, NULL);
        if (x == 0)
            while ((x = agxw_g17_job_service(job, &tag)) == AGXW_G17_JOB_SERVICE_PENDING && n < 100000u)
                n++, agxw_g17_boot_sleep(boot, 1000);
        check(x == AGXW_G17_JOB_SERVICE_RETIRED && tag == 0x78 &&
                  job->trace.waits.waits[AGXW_G17_JOB_WAIT_NEXT] == 2 &&
                  job->trace.waits.timeouts[AGXW_G17_JOB_WAIT_NEXT] == 0 &&
                  job->trace.waits.max_us[AGXW_G17_JOB_WAIT_NEXT] < 1000000u,
              "stage B 2c (E): after a 30 s idle gap generation 3 starts a fresh origin and retires "
              "(got %d, %u waits, longest %u us)",
              x, job->trace.waits.waits[AGXW_G17_JOB_WAIT_NEXT], job->trace.waits.max_us[AGXW_G17_JOB_WAIT_NEXT]);
    }
    jm.running = 0;
}

int main(int argc, char **argv)
{
    char path[1024];
    size_t bundle_size = 0, rgba_size = 0;
    uint8_t *bundle_data, *rgba, digest[32];
    int real_bundle, real_rgba, s;
    struct jknobs none = {0};
    FILE *f;

    if (argc < 2)
        return 2;
    setvbuf(stdout, NULL, _IOLBF, 0);
    job = calloc(1, sizeof(*job));
    job2 = calloc(1, sizeof(*job2));
    boot = calloc(1, sizeof(*boot));
    jm.gfx = calloc(1, 0x134000);
    jm.gfx_shadow = calloc(1, 0x134000);

    /* Inputs. */
    bundle_data = argc > 2 ? slurp(argv[2], &bundle_size) : NULL;
    real_bundle = bundle_data != NULL;
    if (!real_bundle)
    {
        bundle_data = synthetic_bundle(&bundle_size);
        snprintf(path, sizeof(path), "%s/synthetic-bundle.bin", argv[1]);
        f = fopen(path, "wb");
        fwrite(bundle_data, 1, bundle_size, f);
        fclose(f);
    }
    rgba = argc > 3 ? slurp(argv[3], &rgba_size) : NULL;
    real_rgba = rgba != NULL && rgba_size == AGXW_G17_TRIANGLE_BYTES;
    if (!real_rgba)
        rgba = synthetic_pixels();
    printf("INPUT bundle=%s rgba=%s\n", real_bundle ? "private" : "synthetic",
           real_rgba ? "linux-j813" : "synthetic");
    check(agxw_g17_bundle_parse(bundle_data, bundle_size, &bundle) == 0 && bundle.output_pages == 16,
          "bundle accepted (%u pages, %u RO, %u RW)", bundle.page_count, bundle.read_only,
          bundle.read_write);
    agxw_g17_sha256((const uint8_t *)"abc", 3, digest);
    check(digest[0] == 0xba && digest[1] == 0x78 && digest[30] == 0x15 && digest[31] == 0xad,
          "SHA-256 known-answer vector (\"abc\")");
    agxw_g17_sha256(bundle_data, bundle_size, expectation.bundle_sha256);
    if (real_bundle)
        check(!memcmp(expectation.bundle_sha256, agxw_g17_triangle_bundle_sha256, 32),
              "private bundle SHA-256 = 915c3c1e...708c (spec 5.1)");
    agxw_g17_sha256(rgba, AGXW_G17_TRIANGLE_BYTES, expectation.output_sha256);
    if (real_rgba)
        check(!memcmp(expectation.output_sha256, agxw_g17_triangle_rgba_sha256, 32),
              "Linux J813 output SHA-256 = ce4e527e...0a13 (spec 5.1)");
    {
        struct agxw_g17_triangle_check c;
        agxw_g17_triangle_check(rgba, &c);
        check(c.passed, "model pixels pass the oracle (%u/%u/%u/%u)", c.foreground, c.background,
              c.unexpected, c.wrong);
    }
    jm.pixels = rgba;
    jm.bundle = &bundle;
    for (uint32_t i = 0; real_bundle && i < bundle.page_count; i++)
    {
        uint64_t va;
        const uint8_t *data;
        if (agxw_g17_bundle_page(&bundle, i, &va, NULL, &data) == 0 && va == UINT64_C(0x1000068000))
            jm.captured_deflake = data;
    }

    /* ---- Happy path with transcript and artifacts. ---- */
    snprintf(path, sizeof(path), "%s/transcript.txt", argv[1]);
    f = fopen(path, "w");
    check(start(&none, f) == 0 && boot->running, "happy: startup reached RUNNING");
    jm.verbose = 1;
    s = run_job(job);
    jm.verbose = 0;
    jm.running = 0;
    fclose(f);
    m.transcript = NULL;
    happy_allocations = jm.allocations;
    {
        const struct agxw_g17_job_trace *t = &job->trace;
        static const uint32_t z3[3] = {0, 0, 0}, first[3] = {0, 0, 2}, two[3] = {2, 2, 2},
                              four[3] = {4, 4, 4};
        static const uint32_t in0[6] = {0, 0, 1, 0, 0, 1}, in1[6] = {1, 1, 1, 1, 1, 1},
                              in4[6] = {4, 4, 4, 4, 4, 4};
        static const uint32_t pr0[5] = {2, 0, 0, 0, 0}, pr4[5] = {2, 0x100, 0, 0x100, 0};
        uint64_t logged[AGXW_G17_JOB_PLACEMENTS] = {
            X_USC_DIR, X_FREELIST, X_USC_BLOCK0, X_USC_BLOCK0 + 18 * X_USC_BLOCK_STRIDE,
            x_pb_blocks[0], x_pb_blocks[1], x_pb_blocks[2], X_PAGE_LIST, X_METRICS, X_SCENE,
            X_DISCARD, X_TARGET, X_TARGET + 0x1000, X_TPC, X_DEFLAKE, X_TA_STATUS,
            X_FRAGMENT_STATUS, X_AUX, X_COMPUTE};
        check(s == 0 && job->succeeded && t->stage == AGXW_G17_JOB_STAGE_DONE && t->failed_stage == 0,
              "happy: job retired and verified (status %d, failed stage %u, detail %llx)", s,
              t->failed_stage, (unsigned long long)t->detail);
        check(m.violations == 0 && jm.doorbells == 2 && t->doorbells == 2 && jm.completed,
              "happy: no model violation; two doorbells (install, draw)");
        check(!memcmp(t->placements, logged, sizeof(logged)),
              "happy: placements equal the J813 log (USC 0x11_0000_0000/0x11_0040_8000, PB 0x10_0040_0000.., "
              "target 0x10_005f_0000 .. aux 0x10_0064_0000); compute after aux");
        check(t->context_id == 5 &&
                  t->ttbat[0] == (t->user_root | 1 | (UINT64_C(5) << 48)) &&
                  t->ttbat[1] == (t->empty_root | 1 | (UINT64_C(5) << 48)) &&
                  ld64(m.ttbs, 5 * 16) == t->ttbat[0] && ld64(m.ttbs, 5 * 16 + 8) == t->ttbat[1],
              "happy: TTBAT[5] = (user root | 1 | 5<<48, empty root | 1 | 5<<48) = %llx %llx",
              (unsigned long long)t->ttbat[0], (unsigned long long)t->ttbat[1]);
        check(arrays_equal32(t->outer[0], z3, 3) && arrays_equal32(t->inner[0], in0, 6) &&
                  arrays_equal32(t->progress[0], pr0, 5),
              "happy: before install outer [0,0,0], inner [[0,0,1],[0,0,1]], progress [2,0,0,0,0] (log)");
        {
            int zero = 1;
            for (int q = 0; q < 2; q++)
                for (int i = 0; i < 5; i++)
                    zero &= t->registration[0][q][i] == 0;
            check(zero && t->scheduler_pointer[0][0] == 0 && t->scheduler_pointer[0][1] == 0 &&
                      t->control[0][0] == 0xffff && t->control[0][1] == 0,
                  "happy: before install registration ([[0;5];2], [0,0], [0xffff,0]) (log)");
        }
        check(arrays_equal32(t->outer[1], first, 3), "happy: first install poll outer [0,0,2] (log)");
        check(!memcmp(t->registration[2], x_logged_slots, sizeof(x_logged_slots)) &&
                  t->scheduler_pointer[2][0] == X_CONTROL && t->scheduler_pointer[2][1] == X_CONTROL &&
                  t->control[2][0] == 0x2040000 && t->control[2][1] == 0xc00 &&
                  arrays_equal32(t->outer[2], two, 3) && arrays_equal32(t->inner[2], in1, 6),
              "happy: installed registration, scheduler pointers 0xfffffc20c0018000, control "
              "[0x2040000, 0xc00], outer [2,2,2], inner [[1;3];2] (log)");
        check(arrays_equal32(t->outer[4], four, 3) && arrays_equal32(t->inner[4], in4, 6) &&
                  arrays_equal32(t->progress[4], pr4, 5) && t->outer_head == 4,
              "happy: retired outer [4,4,4], inner [[4;3];2], progress [2,0x100,0,0x100,0]");
        check(t->scheduler[0] == 2 && t->scheduler[1] == 0 && t->job_list[0] == 0 &&
                  t->job_list[1] == X_JOB_LIST && (t->signalled[0] & 0xc00) == 0xc00,
              "happy: submitted/completed 2/2, linked 0, job list [0, 0xfffffc20c0020000], signalled 0xc00");
        check(t->unsolicited == 1 && t->unsolicited_message == X_UNSOLICITED,
              "happy: unsolicited EP 0x20 0x0042000000000000 seen and ignored");
        check(t->oracle[0] == 18432 && t->oracle[1] == 47104 && t->oracle[2] == 0 && t->oracle[3] == 0 &&
                  t->oracle_passed && t->output_matches &&
                  !memcmp(job->rgba, rgba, AGXW_G17_TRIANGLE_BYTES),
              "happy: read-back RGBA 18432/47104/0/0 and SHA-256 equal to the %s output",
              real_rgba ? "Linux J813" : "model");
        check(t->pb_descriptor[0] == 0x59800 && t->pb_descriptor[1] == 0x30 &&
                  t->uma_descriptor[0] == (X_USC_DIR >> 7),
              "happy: trace PB/UMA descriptor words");
        check(jm.short_sleeps == 0 && jm.sleeps > 0 && t->install_polls >= 2 && t->draw_polls >= 2,
              "happy: every job poll sleeps 1 ms (%d sleeps; install %u, draw %u polls)", jm.sleeps,
              t->install_polls, t->draw_polls);
        check(t->waits.waits[AGXW_G17_JOB_WAIT_INSTALL] == 1 && t->waits.waits[AGXW_G17_JOB_WAIT_FIRST] == 1 &&
                  t->waits.max_us[AGXW_G17_JOB_WAIT_INSTALL] == 1000u * (t->install_polls - 1u) &&
                  t->waits.max_us[AGXW_G17_JOB_WAIT_FIRST] == 1000u * (t->draw_polls - 1u) &&
                  t->waits.timeouts[0] + t->waits.timeouts[1] + t->waits.timeouts[2] == 0u,
              "happy (stage B E): install measured %u us (%u polls), generation 1 %u us (%u calls) from "
              "their doorbells, one 1 ms step between polls, no expiry",
              t->waits.max_us[AGXW_G17_JOB_WAIT_INSTALL], t->install_polls,
              t->waits.max_us[AGXW_G17_JOB_WAIT_FIRST], t->draw_polls);
        check(!memcmp(jm.gfx, jm.gfx_shadow, 0x134000) && m.graph_frees == 0 && m.table_frees == 0,
              "happy: gfx-data only written by the firmware; nothing freed");
        check(boot->running && !boot->faulted && m.nstop == 0, "happy: session still running");
        check(t->magic == AGXW_G17_JOB_TRACE_MAGIC && t->size == sizeof(*t) && t->bundle_pages == bundle.page_count,
              "happy: trace header (%u bytes)", t->size);
        snprintf(path, sizeof(path), "%s/job-trace.bin", argv[1]);
        f = fopen(path, "wb");
        fwrite(t, sizeof(*t), 1, f);
        fclose(f);
        snprintf(path, sizeof(path), "%s/job-trace.json", argv[1]);
        write_trace_json(path, t);
        snprintf(path, sizeof(path), "%s/output.rgba", argv[1]);
        f = fopen(path, "wb");
        fwrite(job->rgba, 1, AGXW_G17_TRIANGLE_BYTES, f);
        fclose(f);
    }
    check(run_job(job) == AGXW_G17_JOB_ERR_STATE, "happy: the same job cannot run twice");
    check(live_reads == 0 && job->postmortem.live.magic == 0,
          "happy: no live register read without a failure (item 63)");
    check(job->postmortem.taken == 0 && boot->report_log.first_recovery == AGXW_G17_REPORT_NONE &&
              boot->report_log.channel0_seen == boot->trace.reports_drained &&
              boot->report_log.channel0_seen >= 1 && ld32(boot->report_log.channel0[0].raw, 0) == 1,
          "happy: no post-mortem, no recovery logged, the type-1 record kept byte for byte");
    {
        int s2 = run_job(job2);
        check(s2 == AGXW_G17_JOB_ERR_BUSY && job2->trace.failed_stage == AGXW_G17_JOB_STAGE_CONTEXT &&
                  !boot->faulted && jm.doorbells == 2,
              "happy: a second job on the same boot is refused at the context claim (TTBAT[5] taken)");
    }

    /* ---- Generation N on the happy session (items 51-58). ---- */
    {
        int okn = 1, sn;
        /* Item 51: not retired (scheduler still linked) -> refused, nothing written. */
        kput32(X_JOB_HIGH + 0x8000 + 0x94, 1);
        sn = agxw_g17_job_run_next(job, &expectation);
        check(sn == AGXW_G17_JOB_ERR_BUSY && jm.doorbells == 2 && job->generation == 1 &&
                  job->generation_count == 1 && boot->running && !boot->faulted && job->succeeded,
              "generation 2 before retirement: refused, no write, session continues (item 51)");
        kput32(X_JOB_HIGH + 0x8000 + 0x94, 0);
        for (uint32_t n = 2; n <= 6; n++)
        {
            const struct agxw_g17_job_generation *g;
            sn = agxw_g17_job_run_next(job, &expectation);
            g = &job->generations[n - 1];
            okn &= sn == 0 && job->generation == n && job->succeeded && job->generation_count == n &&
                   g->generation == n && g->status == 0 && g->oracle_passed && g->output_matches &&
                   g->polls >= 1 && g->done_counter >= g->draw_counter && g->draw_counter != 0;
        }
        check(okn && jm.doorbells == 7 && m.violations == 0 && boot->running && !boot->faulted,
              "generations 2..6 repeat the triangle on the installed queues (items 52-58)");
        check(job->generations[0].generation == 1 && job->generations[0].status == 0 &&
                  job->generations[0].oracle_passed && job->generations[0].output_matches &&
                  job->generations[0].polls >= 1 && job->generations[0].draw_counter != 0,
              "generation 1 recorded");
        check(!memcmp(job->rgba, jm.pixels, AGXW_G17_TRIANGLE_BYTES) && job->trace.output_matches &&
                  k32(X_SIGNALS + 0x4000 + 40) == 6 * 0x100 && k32(X_SIGNALS + 0x4000 + 44) == 6 * 0x100,
              "generation 6: pixels read back after its own draw, stamps 0x600 by firmware");
        check(boot->perf.updates == 0 && job->generations[5].perf_state == UINT32_MAX,
              "model GFX1 emits no power decisions: none recorded (item 58)");
        check(job->generations[0].gpc_control == 0 && job->generations[0].gpc_map == 0 &&
                  job->generations[5].gpc_control == 0 && gpc_reads == 12,
              "GPC perf words sampled before every draw; zero keeps Linux's bytes (items 59, 61)");
    }
    for (int copy = 1; copy >= 0; copy--)
    {
        /* Items 59, 60: nonzero GPC perf words, copied (or only recorded). */
        struct jknobs none2 = {0};
        const char *name = copy ? "GPC perf words nonzero, copied" : "GPC perf words nonzero, copy off";
        int okg = 1;
        job_ops.flags = copy ? AGXW_G17_JOB_GPC_PERF : 0u;
        check(start(&none2, NULL) == 0 && boot->running, "%s: startup reached RUNNING", name);
        m.k.gpc_nonzero = 1;
        okg &= run_job(job) == 0;
        for (int n = 0; n < 3 && okg; n++)
            okg &= agxw_g17_job_run_next(job, &expectation) == 0;
        for (uint32_t i = 0; i < job->generation_count; i++)
            okg &= job->generations[i].gpc_control == 0x80000003u && job->generations[i].gpc_map == 0xa5u;
        check(okg && job->generation == 4 && m.violations == 0 &&
                  k32(X_JOB_HIGH + 0x4000 + 0x2104) == (copy ? 1u : 0u) &&
                  k32(X_JOB_HIGH + 0x4000 + 0x210c) == (copy ? 5u : 0u),
              "%s: four generations, raw words recorded, descriptor bits %s", name,
              copy ? "1 and 5" : "left zero");
        m.k.gpc_nonzero = 0;
        jm.running = 0;
    }
    job_ops.flags = AGXW_G17_JOB_GPC_PERF;

    /* ---- Faults after publication. ---- */
#define K(field) ((struct jknobs){.field = 1})
    fault_case("install never completes", K(install_never), AGXW_G17_JOB_ERR_TIMEOUT,
               AGXW_G17_JOB_STAGE_INSTALL_POLL);
    check(job->trace.install_polls == 1501 &&
              job->trace.waits.timeout_us[AGXW_G17_JOB_WAIT_INSTALL] == 1500000u &&
              job->trace.waits.timeouts[AGXW_G17_JOB_WAIT_INSTALL] == 1u,
          "install never completes: expires at 1.5 s of counter time from the doorbell (1501 polls "
          "at 1 ms, the last one at the deadline; stage B 2a; got %u polls, %u us)",
          job->trace.install_polls, job->trace.waits.timeout_us[AGXW_G17_JOB_WAIT_INSTALL]);
    fault_case("no queue registration", K(install_no_registration), AGXW_G17_JOB_ERR_TIMEOUT,
               AGXW_G17_JOB_STAGE_INSTALL_POLL);
    fault_case("wrong control byte 2", K(install_bad_control), AGXW_G17_JOB_ERR_TIMEOUT,
               AGXW_G17_JOB_STAGE_INSTALL_POLL);
    fault_case("wrong scheduler pointer", K(install_wrong_pointer), AGXW_G17_JOB_ERR_TIMEOUT,
               AGXW_G17_JOB_STAGE_INSTALL_POLL);
    fault_case("registration present before install", K(registration_preexisting),
               AGXW_G17_JOB_ERR_BUSY, AGXW_G17_JOB_STAGE_INSTALL);
    fault_case("outer consumer not zero", K(outer_nonzero), AGXW_G17_JOB_ERR_BUSY,
               AGXW_G17_JOB_STAGE_INSTALL);
    fault_case("progress changed before draw", K(progress_changed), AGXW_G17_JOB_ERR_BUSY,
               AGXW_G17_JOB_STAGE_PUBLISH);
    fault_case("TTBAT[5] taken after install", K(ttbat_busy_after_install), AGXW_G17_JOB_ERR_BUSY,
               AGXW_G17_JOB_STAGE_PUBLISH);
    check(ld64(m.ttbs, 5 * 16) == UINT64_C(0x0005000101230001) && pointer_word(0, 0x40) == 1,
          "TTBAT[5] taken after install: foreign slot kept, draw producer never moved");
    fault_case("recovery report during install", K(recovery_install), AGXW_G17_JOB_ERR_FIRMWARE,
               AGXW_G17_JOB_STAGE_INSTALL_POLL);
    check(job->trace.detail == (uint64_t)(int64_t)AGXW_G17_BOOT_ERR_REPORT,
          "recovery report during install: boot reports type 4 (REPORT)");
    fault_case("crash during install", K(crash_install), AGXW_G17_JOB_ERR_FIRMWARE,
               AGXW_G17_JOB_STAGE_INSTALL_POLL);
    check(job->trace.detail == (uint64_t)(int64_t)AGXW_G17_BOOT_ERR_CRASHED,
          "crash during install: boot reports CRASHED");
    fault_case("outbound FIFO full at the install doorbell", K(fifo_full_install),
               AGXW_G17_JOB_ERR_FIRMWARE, AGXW_G17_JOB_STAGE_INSTALL);
    check(job->trace.detail == (uint64_t)(int64_t)AGXW_G17_BOOT_ERR_TRANSPORT && jm.doorbells == 0,
          "outbound FIFO full: TRANSPORT, the firmware never saw a doorbell");
    fault_case("recovery report during draw", K(recovery_draw), AGXW_G17_JOB_ERR_FIRMWARE,
               AGXW_G17_JOB_STAGE_DRAW_POLL);
    {
        const struct agxw_g17_report_log *log = &boot->report_log;
        uint32_t r = log->first_recovery;
        check(r < AGXW_G17_REPORT_LOG_CHANNEL0 && r < log->channel0_seen &&
                  ld32(log->channel0[r].raw, 0) == 4 && log->channel0[r].role == 0 &&
                  log->channel0[r].channel == 0 && log->channel0[r].counter != 0,
              "recovery report during draw: the type-4 record is logged and indexed (item 38)");
        check(job->postmortem.oracle[2] == 65536 && job->trace.oracle_passed == 0 &&
                  job->trace.output_matches == 0 && job->trace.oracle[0] == 0 &&
                  job->trace.oracle[1] == 0 && job->trace.oracle[2] == 0,
              "recovery report during draw: untouched 0xa5 image recorded only in the post-mortem");
        {
            const struct agxw_g17_job_postmortem *pm = &job->postmortem;
            static uint8_t expect[0x5000];
            int views = 1;
            for (unsigned v = 0; v < AGXW_G17_JOB_VIEWS; v++)
                views &= pm->view_status[v] == 0;
            views &= xread(0, UINT64_C(0xfffffc20c0788000) + 0x2614, expect, 0x80) == 0 &&
                     !memcmp(expect, pm->event_state, 0x80);
            for (unsigned r = 0; r < 4; r++)
                views &= xread(0, UINT64_C(0xfffffc20c07e8000) + r * UINT64_C(0x28000), expect,
                               0x400) == 0 &&
                         !memcmp(expect, pm->event_ring[r], 0x400);
            views &= xread(0, UINT64_C(0xfffffc20001c0000), expect, 0x80) == 0 &&
                     !memcmp(expect, pm->recovery, 0x80);
            views &= xread(0, UINT64_C(0xfffffc20c0793c80), expect, 0x80) == 0 &&
                     !memcmp(expect, pm->classifier, 0x80);
            views &= xread(0, UINT64_C(0xfffffc2000020340), expect, 0x5000) == 0 &&
                     !memcmp(expect, pm->status_b, 0x5000);
            views &= !memcmp(jm.gfx + (0x124000 - 0x4c000), pm->data_124000, 0xc000) &&
                     !memcmp(jm.gfx + (0x177000 - 0x4c000), pm->data_177000, 0x2000);
            check(views, "recovery report during draw: every firmware view resolves and equals the "
                         "model's memory at its VA (item 46)");
            check(pm->draw_counter != 0 && pm->failure_counter >= pm->draw_counter,
                  "recovery report during draw: doorbell and failure counters recorded (item 47)");
        }
        {
            /* Artifacts for the host decoder (same layout the driver persists). */
            char out[1024];
            FILE *a;
            snprintf(out, sizeof(out), "%s/recovery-report-log.bin", argv[1]);
            if ((a = fopen(out, "wb")) != NULL)
                fwrite(log, sizeof(*log), 1, a), fclose(a);
            snprintf(out, sizeof(out), "%s/recovery-postmortem.bin", argv[1]);
            if ((a = fopen(out, "wb")) != NULL)
                fwrite(&job->postmortem, sizeof(job->postmortem), 1, a), fclose(a);
            snprintf(out, sizeof(out), "%s/recovery-job-trace.bin", argv[1]);
            if ((a = fopen(out, "wb")) != NULL)
                fwrite(&job->trace, sizeof(job->trace), 1, a), fclose(a);
            snprintf(out, sizeof(out), "%s/recovery-image.rgba", argv[1]);
            if ((a = fopen(out, "wb")) != NULL)
                fwrite(job->rgba, AGXW_G17_TRIANGLE_BYTES, 1, a), fclose(a);
        }
    }
    {
        /* Items 56, 58: a recovery in generation 2 faults with evidence. */
        struct jknobs k = K(recovery_next);
        int s1, s2;
        check(start(&k, NULL) == 0 && boot->running, "recovery in generation 2: startup reached RUNNING");
        s1 = run_job(job);
        s2 = s1 == 0 ? agxw_g17_job_run_next(job, &expectation) : s1;
        check(s1 == 0 && s2 == AGXW_G17_JOB_ERR_FIRMWARE && job->generation == 1 &&
                  job->generation_count == 2 && job->generations[1].status == AGXW_G17_JOB_ERR_FIRMWARE &&
                  job->generations[1].generation == 2 && jm.doorbells == 3,
              "recovery in generation 2: fails closed, recorded as generation 2");
        after_fault("recovery in generation 2", job);
        check(agxw_g17_job_run_next(job, &expectation) == AGXW_G17_JOB_ERR_STATE && jm.doorbells == 3,
              "recovery in generation 2: no generation after a failure (item 51)");
        common("recovery in generation 2", job);
        jm.running = 0;
    }
    {
        /* Items 64-68, 70: split publication, generation 1 and three repeats. */
        struct jknobs k = K(split);
        int sp, oks = 1;
        job_ops.split_delay_us = 100;
        check(start(&k, NULL) == 0 && boot->running, "split: startup reached RUNNING");
        sp = run_job(job);
        check(sp == 0 && job->trace.output_matches && jm.doorbells == 3 && jm.split_ta_doorbells == 1 &&
                  m.violations == 0,
              "split: generation 1 completes with TA and fragment doorbells (items 64, 66; got %d, %d doorbells)",
              sp, jm.doorbells);
        check(job->trace.version == 3 && job->trace.split_delay_us == 100 && job->trace.split_polls >= 1 &&
                  job->trace.split_ta_end == X_TA_END + 1 && job->trace.split_counters[0] != 0 &&
                  job->trace.split_counters[1] >= job->trace.split_counters[0] &&
                  job->generations[0].split_polls == job->trace.split_polls &&
                  job->generations[0].split_ta_end == X_TA_END + 1 &&
                  job->generations[0].fragment_counter == job->trace.split_counters[1],
              "split: trace and generation 1 keep delay, polls, TA end and both counters (item 68)");
        for (uint32_t n = 2; n <= 4; n++)
        {
            const struct agxw_g17_job_generation *g;
            oks &= agxw_g17_job_run_next(job, &expectation) == 0;
            g = &job->generations[n - 1];
            oks &= g->status == 0 && g->output_matches && g->split_polls >= 1 &&
                   g->split_ta_end == X_TA_END + n && g->fragment_counter >= g->draw_counter;
        }
        check(oks && job->generation == 4 && jm.doorbells == 9 && jm.split_ta_doorbells == 4 &&
                  m.violations == 0 && k32(X_SIGNALS + 0x4000 + 40) == 4 * 0x100,
              "split: generations 2..4 split the same way, each recorded (item 70)");
        check(jm.short_sleeps == 0 && jm.stalled_us >= 4u * 100u,
              "split: the TA wait spins (stalls), no short sleeps; each settle stalled (item 65)");
        common("split", job);
        jm.running = 0;
        job_ops.split_delay_us = 0;
    }
    {
        /* Item 69: the settle is capped. */
        static const uint32_t asked[2] = {1, 1000000}, got[2] = {1, AGXW_G17_JOB_SPLIT_MAX_US};
        for (int c = 0; c < 2; c++)
        {
            struct jknobs k = K(split);
            job_ops.split_delay_us = asked[c];
            check(start(&k, NULL) == 0 && boot->running, "split delay %u: startup reached RUNNING", asked[c]);
            check(run_job(job) == 0 && job->trace.split_delay_us == got[c] && m.violations == 0,
                  "split delay %u us runs as %u us (item 69)", asked[c], got[c]);
            jm.running = 0;
        }
        job_ops.split_delay_us = 0;
    }
    job_ops.split_delay_us = 100;
    fault_case("split: TA never retires", ((struct jknobs){.split = 1, .split_ta_never = 1}), AGXW_G17_JOB_ERR_TIMEOUT,
               AGXW_G17_JOB_STAGE_DRAW_POLL);
    check(job->trace.split_polls == 200001 && (job->trace.detail >> 48) == 0x5354 && jm.doorbells == 2 &&
              jm.split_ta_doorbells == 1 && job->generations[0].split_polls == 200001 &&
              job->trace.waits.timeout_us[AGXW_G17_JOB_WAIT_FIRST] == 200000000u,
          "split: TA never retires: expires at generation 1's 200 s from its publication (200001 service "
          "steps at 1 ms; stage B 2b), tag 'ST', no fragment doorbell (item 65)");
    fault_case("split: recovery while waiting for the TA", ((struct jknobs){.split = 1, .split_recovery_wait = 1}), AGXW_G17_JOB_ERR_FIRMWARE,
               AGXW_G17_JOB_STAGE_DRAW_POLL);
    check(jm.doorbells == 2 && boot->report_log.first_recovery != AGXW_G17_REPORT_NONE,
          "split: recovery while waiting: fails closed before the fragment record, recovery logged (item 65)");
    job_ops.split_delay_us = 0;
    {
        /* Items 71-77: the non-blocking WDDM path, split on (the submit-path default). */
        struct jknobs k = K(split);
        struct agxw_g17_uapi_cmd_render cmd, wide, bad;
        uint64_t tag = 0;
        int r, d0, pend = 0, sleeps0, okw = 1;
        memset(&cmd, 0, sizeof(cmd));
        cmd.base.flags = AGXW_G17_RENDER_PROCESS_EMPTY_TILES | AGXW_G17_RENDER_RSRC_SPEC_HI;
        cmd.base.vdm_ctrl_stream_base = UINT64_C(0x1000018000);
        cmd.base.isp_scissor_base = UINT64_C(0x10000180000);
        cmd.base.isp_dbias_base = UINT64_C(0x100002d8000);
        cmd.base.ppp_multisamplectl = 0x88u, cmd.base.ppp_ctrl = 0x202u;
        cmd.base.width_px = 256u, cmd.base.height_px = 256u, cmd.base.layers = 1u;
        cmd.base.utile_width_px = 32u, cmd.base.utile_height_px = 32u, cmd.base.samples = 1u;
        cmd.base.isp_merge_upper_x = cmd.base.isp_merge_upper_y = 0x3bddb3d9u;
        cmd.base.bg.usc = 0x170200u, cmd.base.bg.rsrc_spec = 0x40u;
        cmd.base.eot.usc = 0x170400u;
        cmd.base.partial_bg.usc = 0x170000u, cmd.base.partial_bg.rsrc_spec = 0x40u;
        cmd.base.partial_eot.usc = 0x170400u;
        cmd.base.isp_bgobjdepth = 0x3f800000u;
        cmd.bg_rsrc_spec_hi = cmd.bg_partial_rsrc_spec_hi = 0xffff8000u;
        wide = cmd, wide.base.width_px = 128u;
        bad = cmd, bad.base.vdm_ctrl_stream_base = 0;
        job_ops.split_delay_us = 100;
        check(start(&k, NULL) == 0 && boot->running && run_job(job) == 0, "wddm: generation 1 completed");
        /* Item 71: submit returns with only the TA record out. */
        d0 = jm.doorbells, sleeps0 = jm.sleeps;
        r = agxw_g17_job_submit(job, &cmd, sizeof(cmd), 0x1234, &expectation);
        check(r == 0 && jm.doorbells == d0 + 1 && job->inflight_phase == AGXW_G17_JOB_PHASE_TA &&
                  !jm.completed && jm.sleeps == sleeps0,
              "wddm: submit returns at once with only the TA record published (items 71, 72)");
        check(agxw_g17_job_submit(job, NULL, 0, 0x9999, &expectation) == AGXW_G17_JOB_ERR_STATE &&
                  jm.doorbells == d0 + 1,
              "wddm: a second submit while one is in flight is refused, nothing written (item 71)");
        while ((r = agxw_g17_job_service(job, &tag)) == AGXW_G17_JOB_SERVICE_PENDING && pend < 1000)
            pend++, agxw_g17_boot_sleep(boot, 1000);
        check(r == AGXW_G17_JOB_SERVICE_RETIRED && tag == 0x1234 && jm.doorbells == d0 + 2 && jm.completed &&
                  job->generation == 2 && job->trace.output_matches && m.violations == 0,
              "wddm: service publishes the fragment after the TA, then retires tag 0x1234 once (items 72, 73)");
        check(agxw_g17_job_service(job, &tag) == AGXW_G17_JOB_SERVICE_IDLE,
              "wddm: nothing in flight after retirement: idle (item 73)");
        /* Item 75: refusals before any write; the session continues.
         * 5b271c9 (FAILURE-MODES-target-rebuild.md:9-15) deliberately stopped
         * refusing a changed render size: the target is rebuilt instead.
         * That acceptance is exercised with the target model by
         * agx-wddm-g17-target-lifecycle, which includes this file. Submitting
         * `wide` here would leave a generation in flight that this fixed
         * 256x256 model cannot retire, so only the bad VDM base stays. */
        (void)wide;
        d0 = jm.doorbells;
        check(agxw_g17_job_submit(job, &bad, sizeof(bad), 2, &expectation) == AGXW_G17_JOB_ERR_TRANSLATE &&
                  jm.doorbells == d0 && job->trace.failed_stage == 0 && job->succeeded &&
                  job->generation_count == 2 && boot->running && !boot->faulted,
              "wddm: a bad VDM base is refused before any write (item 75)");
        {
            /* Item 85: driver memory is never a valid command address. */
            struct agxw_g17_uapi_cmd_render evil = cmd;
            int d1 = jm.doorbells;
            evil.base.isp_scissor_base = UINT64_C(0x1000620000); /* TA status page */
            check(agxw_g17_job_submit(job, &evil, sizeof(evil), 3, &expectation) == AGXW_G17_JOB_ERR_TRANSLATE &&
                      jm.doorbells == d1 && job->succeeded && job->trace.failed_stage == 0,
                  "wddm: a scissor array aimed at a driver object is refused before any write (item 85)");
        }
        /* Item 77: without an expectation the output is not refilled. */
        jm.no_refill = 1;
        r = agxw_g17_job_submit(job, NULL, 0, 0x55, NULL);
        if (r == 0)
            while ((r = agxw_g17_job_service(job, &tag)) == AGXW_G17_JOB_SERVICE_PENDING)
                agxw_g17_boot_sleep(boot, 1000);
        okw &= r == AGXW_G17_JOB_SERVICE_RETIRED && tag == 0x55 && job->generation == 3;
        check(okw && m.violations == 0 && !job->trace.output_matches,
              "wddm: a submit without expectation retires, output neither refilled nor read back (item 77)");
        jm.no_refill = 0;
        common("wddm", job);
        jm.running = 0;
    }
    {
        /* Item 76: paired publication through the same API. */
        struct jknobs none3 = {0};
        uint64_t tag = 0;
        int r, d0;
        job_ops.split_delay_us = 0;
        check(start(&none3, NULL) == 0 && boot->running && run_job(job) == 0,
              "wddm paired: generation 1 completed");
        d0 = jm.doorbells;
        r = agxw_g17_job_submit(job, NULL, 0, 7, &expectation);
        check(r == 0 && jm.doorbells == d0 + 1 && job->inflight_phase == AGXW_G17_JOB_PHASE_DRAW,
              "wddm paired: one doorbell publishes both records (item 76)");
        while ((r = agxw_g17_job_service(job, &tag)) == AGXW_G17_JOB_SERVICE_PENDING)
            agxw_g17_boot_sleep(boot, 1000);
        check(r == AGXW_G17_JOB_SERVICE_RETIRED && tag == 7 && jm.doorbells == d0 + 1 && m.violations == 0,
              "wddm paired: service only waits, retires tag 7 (item 76)");
        jm.running = 0;
    }
    {
        /* Item 74: a recovery seen by service faults with evidence; terminal after. */
        struct jknobs k = {.split = 1, .recovery_next = 1};
        uint64_t tag = 0;
        int r = 0, s1;
        job_ops.split_delay_us = 100;
        check(start(&k, NULL) == 0 && boot->running, "wddm recovery: startup reached RUNNING");
        s1 = run_job(job);
        if (s1 == 0 && (r = agxw_g17_job_submit(job, NULL, 0, 3, &expectation)) == 0)
            while ((r = agxw_g17_job_service(job, &tag)) == AGXW_G17_JOB_SERVICE_PENDING)
                agxw_g17_boot_sleep(boot, 1000);
        check(s1 == 0 && r == AGXW_G17_JOB_ERR_FIRMWARE && job->generations[1].status == AGXW_G17_JOB_ERR_FIRMWARE &&
                  agxw_g17_job_service(job, &tag) == AGXW_G17_JOB_ERR_STATE &&
                  agxw_g17_job_submit(job, NULL, 0, 4, &expectation) == AGXW_G17_JOB_ERR_STATE,
              "wddm recovery: service fails closed, later calls refused (item 74)");
        after_fault("wddm recovery", job);
        jm.running = 0;
        job_ops.split_delay_us = 0;
    }
    {
        /* Items 78-83: open on a device VM the job does not own; the owner publishes. */
        struct jknobs none4 = {.split = 1}; /* the submit path splits (item 69) */
        struct agxw_g17_uapi_cmd_render cmd;
        struct agxw_g17_job_vm vm;
        uint64_t ttb0 = 0, ttb1 = 0, tag = 0;
        uint8_t *img = malloc(AGXW_G17_TRIANGLE_BYTES);
        int r, d0;
        triangle_uapi(&cmd);
        job_ops.split_delay_us = 100;
        check(start(&none4, NULL) == 0 && boot->running && device_vm(&ttb0, &ttb1, 0, 0) == 0,
              "device vm: startup reached RUNNING, client pages mapped in a 42/42 VM");
        vm.mapper = &dev_mapper, vm.context = X_CTX, vm.ttb0 = ttb0, vm.ttb1 = ttb1;
        jm.record = 1, jm.recorded = 0;
        r = agxw_g17_job_open(job, boot, &job_ops, jm.gfx, &vm, &cmd, sizeof(cmd));
        jm.record = 0;
        check(r == 0 && job->published && job->external_vm && jm.doorbells == 1 &&
                  ld64(m.ttbs, X_CTX * 16) == 0 && job->trace.allocations > 0,
              "device vm: open translated against the client pages, built and installed; TTBAT untouched (items 80, 81; got %d)", r);
        {
            /* Item 86: what the WDDM prewarm makes is exactly what this open asked for. */
            static struct agxw_g17_job_request plan[AGXW_G17_JOB_PLAN_MAX];
            uint32_t n = agxw_g17_job_memory_plan(cmd.base.width_px, cmd.base.height_px, cmd.base.layers,
                                                  cmd.base.utile_width_px, cmd.base.utile_height_px,
                                                  plan, AGXW_G17_JOB_PLAN_MAX);
            uint64_t total = 0;
            int same = n != 0u && n == jm.recorded && n == job->trace.allocations &&
                       cmd.base.width_px == AGXW_G17_JOB_PREWARM_WIDTH &&
                       cmd.base.height_px == AGXW_G17_JOB_PREWARM_HEIGHT &&
                       cmd.base.layers == AGXW_G17_JOB_PREWARM_LAYERS &&
                       cmd.base.utile_width_px == AGXW_G17_JOB_PREWARM_UTILE &&
                       cmd.base.utile_height_px == AGXW_G17_JOB_PREWARM_UTILE;
            FILE *pf;
            for (uint32_t i = 0; i < n && i < jm.recorded; i++)
            {
                same = same && plan[i].purpose == jm.log[i].purpose && plan[i].bytes == jm.log[i].bytes;
                total += plan[i].bytes;
            }
            check(same && total == job->trace.allocated_bytes,
                  "device vm: the open's ops->allocate sequence equals agxw_g17_job_memory_plan for the prewarm geometry, %u requests, %llu bytes (item 86)",
                  n, (unsigned long long)total);
            snprintf(path, sizeof(path), "%s/memory-plan.txt", argv[1]);
            if ((pf = fopen(path, "w")) != NULL)
            {
                for (uint32_t i = 0; i < n; i++)
                    fprintf(pf, "%u %u 0x%llx\n", i, plan[i].purpose, (unsigned long long)plan[i].bytes);
                fprintf(pf, "total %u 0x%llx\n", n, (unsigned long long)total);
                fclose(pf);
            }
        }
        d0 = jm.doorbells;
        check(agxw_g17_job_submit(job, NULL, 0, 0x99, NULL) == AGXW_G17_JOB_ERR_STATE && jm.doorbells == d0,
              "device vm: generation 1 refused until the owner publishes TTBAT (item 79)");
        check(agxw_g17_boot_publish_context(boot, X_CTX, ttb0, ttb1) == 0, "device vm: the owner publishes TTBAT[5]");
        {
            /* Item 88 (render-start A9): the stall probe's view of generation 1
             * at submit, when the fragment record goes out, and at retirement. */
            struct agxw_g17_stall_progress at_submit, at_fragment, retired;
            static uint8_t before[sizeof(struct agxw_g17_job)];
            uint64_t d;
            int fragment_seen = 0, writes0;
            r = agxw_g17_job_submit(job, NULL, 0, 0x99, NULL);
            memcpy(before, job, sizeof(*job));
            writes0 = jm.doorbells;
            agxw_g17_job_stall_progress(job, 0, &at_submit);
            check(r == 0 && !memcmp(before, job, sizeof(*job)) && jm.doorbells == writes0 &&
                      at_submit.stage == AGXW_G17_JOB_STAGE_DRAW_POLL &&
                      at_submit.phase == AGXW_G17_JOB_PHASE_TA && at_submit.generation == 1 &&
                      at_submit.outer_head == 3 && at_submit.outer[2] == 3 &&
                      at_submit.outer[0] == 2 && at_submit.outer[1] == 2 &&
                      at_submit.expected_stamp == 0x100 && at_submit.ta_stamp != 0x100 &&
                      at_submit.fragment_stamp != 0x100 && at_submit.submitted == 2 &&
                      at_submit.completed == 0 && at_submit.polls == 0 && !at_submit.faulted &&
                      (at_submit.signalled & 0xc00) == 0,
                  "device vm: the stall probe at submit sees only the TA record out, nothing consumed or stamped, "
                  "and writes nothing (item 88)");
            if (r == 0)
                while ((r = agxw_g17_job_service(job, &tag)) == AGXW_G17_JOB_SERVICE_PENDING)
                {
                    if (!fragment_seen && job->inflight_phase == AGXW_G17_JOB_PHASE_DRAW)
                    {
                        fragment_seen = 1;
                        agxw_g17_job_stall_progress(job, 0, &at_fragment);
                    }
                    agxw_g17_boot_sleep(boot, 1000);
                }
            check(fragment_seen && at_fragment.phase == AGXW_G17_JOB_PHASE_DRAW &&
                      at_fragment.outer_head == 4 && at_fragment.outer[2] == 4 &&
                      at_fragment.ta_stamp == 0 && at_fragment.ta_end != 0 &&
                      at_fragment.completed == 1 && at_fragment.polls >= 1 &&
                      ((agxw_g17_ddi_stall_detail(&at_fragment) >> 5) & 0x5u) == 0x1u,
                  "device vm: once the fragment record is out the probe sees the TA timed, not yet stamped "
                  "(the stamps come with the pair, items 88, 89)");
            /* Retirement wrote the FINAL snapshot; clear it so the refresh shows. */
            memset(job->trace.outer[AGXW_G17_JOB_SNAP_FINAL], 0, sizeof(job->trace.outer[0]));
            job->trace.scheduler[0] = 0;
            agxw_g17_job_stall_progress(job, 1, &retired);
            d = agxw_g17_ddi_stall_detail(&retired);
            check(r == AGXW_G17_JOB_SERVICE_RETIRED && retired.stage == AGXW_G17_JOB_STAGE_DONE &&
                      retired.phase == AGXW_G17_JOB_PHASE_NONE && retired.generation == 1 &&
                      retired.outer[0] == 4 && retired.outer[1] == 4 && retired.outer[2] == 4 &&
                      retired.inner_head == 4 && retired.inner[0] == 4 && retired.inner[5] == 4 &&
                      retired.ta_stamp == 0x100 && retired.fragment_stamp == 0x100 &&
                      retired.completed == 2 && retired.linked == 0 &&
                      (retired.signalled & 0xc00) == 0xc00 &&
                      d == UINT64_C(0x040404444444a8f3) &&
                      job->trace.outer[AGXW_G17_JOB_SNAP_FINAL][0] == 4 &&
                      job->trace.scheduler[0] == 2,
                  "device vm: the probe at retirement matches every retirement condition, packs to the render-start "
                  "A9 'done' detail, and refreshes the trace's FINAL snapshot (item 88; detail 0x%016llx)",
                  (unsigned long long)d);
            agxw_g17_job_stall_progress(NULL, 1, &retired);
            check(retired.stage == 0 && retired.outer[2] == 0 && agxw_g17_ddi_stall_detail(&retired) == 0,
                  "device vm: no job, no progress (item 88)");
        }
        check(r == AGXW_G17_JOB_SERVICE_RETIRED && tag == 0x99 && job->generation == 1 && m.violations == 0 &&
                  ld64(m.ttbs, X_CTX * 16) == ttb0 && ld64(m.ttbs, X_CTX * 16 + 8) == ttb1,
              "device vm: generation 1 drawn and retired, TTBAT still the owner's (items 79, 80)");
        check(img && xread(X_CTX, X_PIXELS, img, AGXW_G17_TRIANGLE_BYTES) == 0 &&
                  !memcmp(img, jm.pixels, AGXW_G17_TRIANGLE_BYTES),
              "device vm: the client's output pages hold the Linux J813 image");
        jm.no_refill = 1; /* item 77: no expectation in the WDDM path */
        r = agxw_g17_job_submit(job, &cmd, sizeof(cmd), 0x9a, NULL);
        if (r == 0)
            while ((r = agxw_g17_job_service(job, &tag)) == AGXW_G17_JOB_SERVICE_PENDING)
                agxw_g17_boot_sleep(boot, 1000);
        jm.no_refill = 0;
        check(r == AGXW_G17_JOB_SERVICE_RETIRED && tag == 0x9a && job->generation == 2 && m.violations == 0,
              "device vm: generation 2 from a submitted command retires");
        {
            /* Item 84: a second session on the same slot is refused. */
            int r2 = agxw_g17_job_open(job2, boot, &job_ops, jm.gfx, &vm, &cmd, sizeof(cmd));
            check(r2 == AGXW_G17_JOB_ERR_BUSY && job2->trace.allocations == 0 && !job2->published,
                  "device vm: a second session on slot 5 refused (BUSY) before any allocation (item 84; got %d)", r2);
        }
        free(img);
        jm.running = 0;
    }
    {
        /* Item 89 (render-start A10, boot 97): the WDDM device-VM submit of the
         * translated M5 render payload, split with the submit path's 1000 us
         * settle, for the first two submits (job generation 0 -> 1, then
         * 1 -> 2 re-translating the command). The model stamps as the hardware
         * did: the TA end timestamp when the TA retires, both stamps only with
         * the pair, each through the descriptor's own target and value. The
         * split rule must hold for a retired TA that is not stamped yet, and
         * completion must read exactly what the descriptors had written. */
        struct jknobs k89 = {.split = 1};
        struct agxw_g17_uapi_cmd_render cmd;
        struct agxw_g17_job_vm vm;
        uint64_t ttb0 = 0, ttb1 = 0, tag = 0;
        int r;
        triangle_uapi(&cmd);
        job_ops.split_delay_us = 1000;
        check(start(&k89, NULL) == 0 && boot->running && device_vm(&ttb0, &ttb1, 0, 0) == 0,
              "stamps: startup reached RUNNING, client pages mapped in a 42/42 VM");
        vm.mapper = &dev_mapper, vm.context = X_CTX, vm.ttb0 = ttb0, vm.ttb1 = ttb1;
        r = agxw_g17_job_open(job, boot, &job_ops, jm.gfx, &vm, &cmd, sizeof(cmd));
        if (r == 0)
            r = agxw_g17_boot_publish_context(boot, X_CTX, ttb0, ttb1);
        check(r == 0 && job->published && job->external_vm,
              "stamps: device-VM open from the translated M5 payload, TTBAT[5] published by the owner (got %d)", r);
        for (uint32_t submit = 0, go = r == 0; go && submit < 2u; submit++)
        {
            const uint32_t gen = submit + 1u, want = gen * 0x100u, prev = want - 0x100u;
            const uint32_t outer_head = 2u * gen + 1u, head = 1u + 3u * gen;
            struct agxw_g17_stall_progress at_submit, at_ta, done;
            uint64_t ta_at, ta_end_at, fragment_at, written_end = 0;
            uint32_t ta_value, fragment_value, ta_polls = 0;
            int seen = 0, d0 = jm.doorbells;
            memset(&at_ta, 0, sizeof(at_ta));
            jm.no_refill = submit != 0u; /* item 77: no expectation in the WDDM path */
            r = agxw_g17_job_submit(job, &cmd, sizeof(cmd), 0x890u + submit, NULL);
            agxw_g17_job_stall_progress(job, 0, &at_submit);
            /* What the published TA record tells the firmware. */
            ta_at = k64(X_JOB_HIGH + 0x8a6), ta_value = k32(X_JOB_HIGH + 0x8b6);
            ta_end_at = k64(X_JOB_HIGH + 0x906);
            fragment_at = k64(X_JOB_HIGH + 0x4000 + 0x2140);
            fragment_value = k32(X_JOB_HIGH + 0x4000 + 0x2150);
            check(r == 0 && job->generation == submit && at_submit.generation == gen &&
                      at_submit.phase == AGXW_G17_JOB_PHASE_TA && jm.doorbells == d0 + 1 &&
                      ta_at == X_SIGNALS + 0x4000 + 40 && fragment_at == X_SIGNALS + 0x4000 + 44 &&
                      ta_end_at == X_JOB_HIGH + 0x38008 && ta_value == want && fragment_value == want &&
                      at_submit.expected_stamp == want,
                  "stamps, submit %u (job generation %u -> %u): the descriptors stamp 0x%x/0x%x into signals "
                  "STAMPS_A + 10/11 * 4 and time the TA end at graph TIMESTAMPS + 8, the words the split rule "
                  "and completion read, and the value they expect (0x%x)",
                  submit + 1u, submit, gen, ta_value, fragment_value, at_submit.expected_stamp);
            for (;;)
            {
                /* After each 1 ms tick, before the service call that would act on it. */
                if (!seen && jm.ta_done && job->inflight_phase == AGXW_G17_JOB_PHASE_TA)
                {
                    seen = 1;
                    ta_polls = job->inflight_polls;
                    written_end = k64(ta_end_at);
                    agxw_g17_job_stall_progress(job, 0, &at_ta);
                }
                r = agxw_g17_job_service(job, &tag);
                if (r != AGXW_G17_JOB_SERVICE_PENDING)
                    break;
                agxw_g17_boot_sleep(boot, 1000);
            }
            check(seen && at_ta.phase == AGXW_G17_JOB_PHASE_TA && at_ta.generation == gen &&
                      at_ta.outer[0] == outer_head && at_ta.outer[1] == outer_head &&
                      at_ta.outer[2] == outer_head && at_ta.inner[0] == head && at_ta.inner[1] == head &&
                      at_ta.inner[2] == head && at_ta.inner[3] == head - 3u && at_ta.inner[4] == head - 3u &&
                      at_ta.inner[5] == head - 3u && written_end == X_TA_END + gen &&
                      at_ta.ta_end == written_end && at_ta.completed == 1 && at_ta.linked == 1 &&
                      at_ta.ta_stamp == prev && at_ta.fragment_stamp == prev && (at_ta.signalled & 0xc00) == 0,
                  "stamps, submit %u: the TA retired as boot 97 saw it (outer %u, TA pointers %u, fragment %u, "
                  "TA end landed, scheduler 1/1, TA stamp still 0x%x, not 0x%x)",
                  submit + 1u, outer_head, head, head - 3u, prev, want);
            if (gen == 1u)
                check(seen && agxw_g17_ddi_stall_detail(&at_ta) == UINT64_C(0x030303444111922c),
                      "stamps: that probe packs to boot 97's 710/1509 ms STALL detail 0x030303444111922c "
                      "(got 0x%016llx)", (unsigned long long)agxw_g17_ddi_stall_detail(&at_ta));
            check(r == AGXW_G17_JOB_SERVICE_RETIRED && tag == 0x890u + submit && job->generation == gen &&
                      jm.doorbells == d0 + 2 && job->generations[submit].generation == gen &&
                      job->generations[submit].split_polls == ta_polls + 1u &&
                      job->generations[submit].split_ta_end == written_end && m.violations == 0,
                  "stamps, submit %u: the next service call met the split rule without the TA stamp and "
                  "published the fragment record; the pair retired (got %d, split polls %u after %u)",
                  submit + 1u, r, job->generations[submit].split_polls, ta_polls);
            agxw_g17_job_stall_progress(job, 0, &done);
            check(done.generation == gen && done.expected_stamp == want && done.ta_stamp == ta_value &&
                      done.fragment_stamp == fragment_value && k32(ta_at) == ta_value &&
                      k32(fragment_at) == fragment_value && done.completed == 2 && done.linked == 0 &&
                      (done.signalled & 0xc00) == 0xc00,
                  "stamps, submit %u: completion read 0x%x/0x%x, the value the descriptors made the firmware "
                  "write at their own targets", submit + 1u, done.ta_stamp, done.fragment_stamp);
            go = r == AGXW_G17_JOB_SERVICE_RETIRED;
        }
        jm.no_refill = 0;
        check(r == AGXW_G17_JOB_SERVICE_RETIRED && job->generation == 2 && !job->faulted && !boot->faulted &&
                  boot->running && m.violations == 0,
              "stamps: both submits retired on the device VM, no fault, no model violation (item 89)");
        jm.running = 0;
        job_ops.split_delay_us = 0;
    }
    {
        /* Items 90-92 (render-start A11-A13, boots 98 and 101): successive
         * devices in one boot, as the WDDM path drives them. Device A (slot 5)
         * opens and retires eight generations, as boot 101's first device did.
         * Before it goes, its shaders scribble every driver object its VM maps
         * and aim the allocators' next entries at B's framebuffer. DestroyDevice
         * redirects TTBAT[5] and scrubs the retained session back to the open's
         * state, ring counters included. A device on another slot may not open a
         * second graph (boot 98). Device B takes the session over on slot 5 and
         * draws 24 generations with its own command. Split with the WDDM 1000 us
         * settle. */
        struct jknobs k90 = {.split = 1};
        struct agxw_g17_uapi_cmd_render cmd;
        struct agxw_g17_job_vm vma, vmb, vm6;
        uint64_t a0 = 0, a1 = 0, b0 = 0, b1 = 0, tag = 0;
        uint8_t *img = malloc(AGXW_G17_TRIANGLE_BYTES), *was_a = malloc(AGXW_G17_TRIANGLE_BYTES);
        static uint8_t open_graph[0x40000], open_slots[48];
        uint32_t a_ok = 0;
        int r, d0, a0k, ready;
        triangle_uapi(&cmd);
        job_ops.split_delay_us = 1000;
        check(start(&k90, NULL) == 0 && boot->running && device_vm(&a0, &a1, 0, 0) == 0 &&
                  device_vm_on(&dev_mapper_b, &b0, &b1, 0, 0) == 0 && img && was_a,
              "handoff: startup reached RUNNING; client pages mapped in VM A and in VM B");
        vma.mapper = &dev_mapper, vma.context = X_CTX, vma.ttb0 = a0, vma.ttb1 = a1;
        r = agxw_g17_job_open(job, boot, &job_ops, jm.gfx, &vma, &cmd, sizeof(cmd));
        if (r == 0)
            r = agxw_g17_boot_publish_context(boot, X_CTX, a0, a1);
        /* Item 92's reference: the graph and both descriptor slots as the open left them. */
        if (r == 0 && (xread(0, X_JOB_HIGH, open_graph, sizeof(open_graph)) != 0 ||
                       xread(0, X_PB_TABLE, open_slots, 16) != 0 || xread(0, X_UMA_TABLE + 0x20, open_slots + 16, 32) != 0))
            r = -100;
        for (uint32_t gen = 1; r == 0 && gen <= 8u; gen++)
        {
            jm.no_refill = gen != 1u; /* generation 1: A's pages still hold the bundle's 0xa5 */
            r = agxw_g17_job_submit(job, &cmd, sizeof(cmd), 0xa0u + gen, NULL);
            if (r == 0)
                while ((r = agxw_g17_job_service(job, &tag)) == AGXW_G17_JOB_SERVICE_PENDING)
                    agxw_g17_boot_sleep(boot, 1000);
            if (r == AGXW_G17_JOB_SERVICE_RETIRED && tag == 0xa0u + gen && job->generation == gen &&
                vm_read(a0, X_PIXELS, img, AGXW_G17_TRIANGLE_BYTES) == 0 &&
                !memcmp(img, jm.pixels, AGXW_G17_TRIANGLE_BYTES))
                a_ok++, r = 0;
        }
        check(a_ok == 8u && m.violations == 0 && jm.renders == 8u && jm.bad_units == 0 && jm.bad_pages == 0 &&
                  k64(X_UMA_TABLE + 0x28) == ((UINT64_C(0x2600) + 8u * X_USC_UNITS) << 32 | 8u * X_USC_UNITS) &&
                  (k32(X_PB_TABLE + 8) & X_PB_COUNT) == 8u * X_PB_PAGES,
              "handoff: VM A opens on slot 5 and retires 8 generations, each the Linux J813 image; the model's rings "
              "moved on in the slots (UMA 0x%llx, PB %u) (got %d, %u drawn)",
              (unsigned long long)k64(X_UMA_TABLE + 0x28), k32(X_PB_TABLE + 8) & X_PB_COUNT, r, a_ok);
        memcpy(was_a, img, AGXW_G17_TRIANGLE_BYTES);
        /* Items 91, 92: before A goes, A's shaders write the sentinel over every
         * byte of every driver object A's VM maps, then aim the next 64 entries
         * of each ring at B's framebuffer (out of the pools' ranges). The
         * firmware's own records changed too (USC owner, inner, statistics, the
         * PB control's read cursor, timestamps). A's command is in the descriptors. */
        {
            uint8_t junk[0x80];
            struct xscan sc;
            const uint64_t filled = fill_objects_via_ttbat(X_SENTINEL);
            const uint32_t consumer = (uint32_t)k64(X_UMA_TABLE + 0x28), pb_read = k32(X_PB_TABLE + 8) & X_PB_COUNT;
            for (uint32_t i = 0; i < 64u; i++)
            {
                const uint64_t unit = X_PIXELS + (uint64_t)(i % 16u) * PAGE;
                const uint32_t page = (uint32_t)((X_PIXELS - UINT64_C(0x1000000000)) >> 15) + i % 8u;
                xwrite(X_CTX, X_USC_DIR + (uint64_t)((consumer + i) % X_USC_RING) * 8, &unit, 8);
                xwrite(X_CTX, X_PAGE_LIST + (uint64_t)((pb_read + i) % X_PB_RING) * 4, &page, 4);
            }
            memset(junk, X_SENTINEL, sizeof(junk));
            xwrite(0, X_JOB_HIGH + 0x1c000, junk, 0x70);
            xwrite(0, X_JOB_HIGH + 0x20000, junk, 4);
            xwrite(0, X_JOB_HIGH + 0x24000, junk, 0x80);
            xwrite(0, X_JOB_HIGH + 0x10008, junk, 4);
            xwrite(0, X_JOB_HIGH + 0x38000, junk, 16);
            x_scan(a0, X_SCAN_ALL, &sc);
            check(filled == sc.bytes && filled == UINT64_C(46088192) && sc.unread == 0 &&
                      sc.sentinel == sc.bytes - 64u * 12u && !x_owner_open() && !region_is(0, X_JOB_HIGH, 0x8000, 0),
                  "handoff: A's shaders filled all %d driver objects (%llu bytes) with 0x%02x through TTBAT[5] and aimed "
                  "the next 64 USC units and PB pages at B's framebuffer; the USC owner, statistics, PB read cursor and "
                  "timestamps changed; A's descriptors in the graph",
                  X_ALL_OBJECTS, (unsigned long long)filled, X_SENTINEL);
            /* The scrub needs A unpublished first: refused, nothing written. */
            r = agxw_g17_job_scrub(job);
            x_scan(a0, X_SCAN_ALL, &sc);
            check(r == AGXW_G17_JOB_ERR_STATE &&
                      job->scrub_detail == (AGXW_G17_JOB_SCRUB_PUBLISHED | X_CTX) && !job->scrubbed &&
                      job->scrubs == 0 && sc.sentinel == sc.bytes - 64u * 12u,
                  "handoff: a scrub while TTBAT[5] still names A is refused STATE (detail 0x%llx), nothing written "
                  "(got %d)", (unsigned long long)job->scrub_detail, r);
        }
        /* DestroyDevice A (render-start F3): the job's slot names A's empty root. */
        r = agxw_g17_boot_redirect_context(boot, X_CTX, a1, a1);
        ready = agxw_g17_job_handoff_ready(job);
        check(r == 0 && ready == 1 && ld64(m.ttbs, X_CTX * 16) == a1,
              "handoff: device A destroyed: TTBAT[5] redirected to A's empty root, the retired session is ready to hand over");
        /* Item 91: no rebind before the scrub. */
        vmb.mapper = &dev_mapper_b, vmb.context = X_CTX, vmb.ttb0 = b0, vmb.ttb1 = b1;
        r = agxw_g17_job_rebind(job, &vmb);
        check(r == AGXW_G17_JOB_ERR_STATE && job->handoff_detail == AGXW_G17_JOB_NOT_SCRUBBED &&
                  job->handoffs == 0 && job->vm == &dev_mapper && unmapped_in(&dev_mapper_b, X_USC_DIR) &&
                  unmapped_in(&dev_mapper_b, X_USC_BLOCK0) && unmapped_in(&dev_mapper_b, x_pb_blocks[0]),
              "handoff: a rebind before the scrub is refused STATE (detail 0x%llx), nothing mapped into B (got %d)",
              (unsigned long long)job->handoff_detail, r);
        /* Items 91, 92: DestroyDevice A scrubs the retained session (render-start A12, A13). */
        {
            static uint8_t held_before[X_HELD_BYTES], held_after[X_HELD_BYTES], graph_after[0x40000];
            uint8_t slots_after[48];
            const int barriers = jm.barriers, doorbells = jm.doorbells;
            int during, held = held_snapshot(held_before) == 0;
            struct xscan sc;
            boot->ops.barrier = job_barrier;
            jm.barrier_scan = 1, jm.barrier_root = a0;
            r = agxw_g17_job_scrub(job);
            jm.barrier_scan = 0;
            during = jm.barriers - barriers;
            held = held && held_snapshot(held_after) == 0 && !memcmp(held_before, held_after, X_HELD_BYTES);
            x_scan(a0, X_SCAN_ALL, &sc);
            xread(0, X_JOB_HIGH, graph_after, sizeof(graph_after));
            xread(0, X_PB_TABLE, slots_after, 16);
            xread(0, X_UMA_TABLE + 0x20, slots_after + 16, 32);
            check(r == 0 && job->scrubbed && job->scrubs == 1 && job->scrub_bytes == sc.bytes &&
                      job->scrub_bytes == UINT64_C(46088192) && job->needs_command && sc.unread == 0 &&
                      sc.residue == 0 && sc.mismatch == 0,
                  "handoff: scrub: all %d objects (%llu bytes) zeroed, then the open's encoders: directory, free "
                  "list, page list and deflake page equal the open's; nothing A wrote is left (%llu bytes read 0x%02x, "
                  "%llu of them where the open does not put that value)",
                  X_ALL_OBJECTS, (unsigned long long)job->scrub_bytes, (unsigned long long)sc.sentinel, X_SENTINEL,
                  (unsigned long long)sc.residue);
            check(region_is(0, X_JOB_HIGH, 0x8000, 0) &&
                      !memcmp(graph_after + 0xc000, open_graph + 0xc000, 0x38010 - 0xc000),
                  "handoff: scrub: A's descriptors zero; PB manager (reset request, read cursor), scene 1, USC owner, "
                  "statistics and timestamps byte-identical to the open's");
            check(!memcmp(slots_after, open_slots, sizeof(open_slots)),
                  "handoff: scrub: PB slot 0 and UMA slot 1 byte-identical to the open's: both rings back at their "
                  "start, in step with the rebuilt lists (item 92; UMA word 1 0x%llx, PB counters %u/%u)",
                  (unsigned long long)ld64(slots_after, 24), ld32(slots_after, 8) & X_PB_COUNT,
                  ld32(slots_after, 12) & X_PB_COUNT);
            check(held && agxw_g17_job_handoff_ready(job) && jm.doorbells == doorbells,
                  "handoff: scrub: scheduler block, signals, queues, job list, SKSM rings and the outer ring "
                  "byte-identical; still handoff-ready; no doorbell");
            check(during > 0 && jm.barrier_mismatch == 0 && jm.barrier_owner_open,
                  "handoff: scrub: the platform barrier issued after the last object write, before B's TTBAT "
                  "(at its last barrier every object and the USC owner held their final bytes; %d barriers)",
                  during);
        }
        /* Boot 98's second device: a fresh slot (6) and a second open. */
        vm6.mapper = &dev_mapper_b, vm6.context = 6, vm6.ttb0 = retag(b0, 6), vm6.ttb1 = retag(b1, 6);
        a0k = jm.allocations, d0 = jm.doorbells;
        r = agxw_g17_job_open(job2, boot, &job_ops, jm.gfx, &vm6, &cmd, sizeof(cmd));
        check(r == AGXW_G17_JOB_ERR_BUSY && job2->trace.failed_stage == AGXW_G17_JOB_STAGE_JOB_GRAPH &&
                  job2->trace.detail == (AGXW_G17_JOB_GRAPH_OWNED | 1u) && job2->trace.allocations == 0 &&
                  jm.allocations == a0k && jm.doorbells == d0 && !job2->published &&
                  unmapped_in(&dev_mapper_b, X_USC_DIR) && unmapped_in(&dev_mapper_b, x_pb_blocks[0]) &&
                  m.violations == 0,
              "handoff: a second open (slot 6) refused BUSY at JOB_GRAPH, detail 0x900001 (slot 5 holds the graph), "
              "before any allocation; nothing mapped into its VM (boot 98: MAPPING at JOB_GRAPH after 37 blocks; "
              "got %d, stage %u, detail 0x%llx, %u allocations)",
              r, job2->trace.failed_stage, (unsigned long long)job2->trace.detail, job2->trace.allocations);
        r = agxw_g17_job_rebind(job, &vm6);
        check(r == AGXW_G17_JOB_ERR_ARGUMENT && job->vm == &dev_mapper && job->handoffs == 0 &&
                  unmapped_in(&dev_mapper_b, X_USC_DIR),
              "handoff: B on slot 6 refused (the queues and descriptors name slot 5), nothing mapped (got %d)", r);
        /* B's owner publishes B in the job's slot (SetRootPageTable replaces the redirect). */
        r = agxw_g17_boot_replace_context(boot, X_CTX, b0, b1);
        if (r == 0)
            r = agxw_g17_job_rebind(job, &vmb);
        check(r == 0 && job->vm == &dev_mapper_b && job->handoffs == 1 && job->needs_command &&
                  job->trace.ttbat[0] == b0 && job->trace.ttbat[1] == b1 && same_objects(a0, b0) &&
                  objects_reachable() && jm.doorbells == d0 && m.violations == 0,
              "handoff: B on slot 5: every driver object aliased at its VA, backing and RW leaf, guards unmapped, "
              "PB aliases on the same backing; no doorbell, nothing firmware-visible written (got %d)", r);
        {
            /* Item 91: what B's shaders can read: no byte A left. */
            struct xscan sc;
            x_scan(b0, X_SCAN_ALL, &sc);
            check(!job->scrubbed && sc.unread == 0 && sc.bytes == UINT64_C(46088192) && sc.residue == 0 &&
                      sc.mismatch == 0,
                  "handoff: through B's root all %d driver objects (%llu bytes) hold exactly what a fresh open "
                  "makes: no byte from A (residue %llu, %llu bytes differ); the rebind consumed the scrub",
                  X_ALL_OBJECTS, (unsigned long long)sc.bytes, (unsigned long long)sc.residue,
                  (unsigned long long)sc.mismatch);
        }
        r = agxw_g17_job_rebind(job, &vmb);
        check(r == AGXW_G17_JOB_ERR_ARGUMENT && job->handoffs == 1, "handoff: rebinding the bound VM is refused (got %d)", r);
        check(agxw_g17_job_submit(job, NULL, 0, 0xb0, NULL) == AGXW_G17_JOB_ERR_STATE && jm.doorbells == d0,
              "handoff: B's first generation needs B's command (A's addresses would be read in B's VM)");
        check(vm_read(b0, X_PIXELS, img, AGXW_G17_TRIANGLE_BYTES) == 0 && img[0] == 0xa5 &&
                  img[AGXW_G17_TRIANGLE_BYTES - 1] == 0xa5,
              "handoff: B's output pages hold the bundle's 0xa5 before its draw");
        /* Item 92: 24 generations on device B (boot 101 broke at its sixth). */
        jm.bad_units = jm.bad_pages = 0, jm.first_bad_generation = 0;
        for (uint32_t n = 1; n <= 24u; n++)
        {
            const uint32_t gen = 8u + n;
            const uint64_t bad_before = jm.bad_units + jm.bad_pages;
            int retired;
            jm.no_refill = n != 1u; /* B's first: its pages are still 0xa5 */
            r = agxw_g17_job_submit(job, &cmd, sizeof(cmd), 0xb0u + gen, NULL);
            if (r == 0)
                while ((r = agxw_g17_job_service(job, &tag)) == AGXW_G17_JOB_SERVICE_PENDING)
                    agxw_g17_boot_sleep(boot, 1000);
            retired = r == AGXW_G17_JOB_SERVICE_RETIRED && tag == 0xb0u + gen && job->generation == gen &&
                      !job->needs_command && ld64(m.ttbs, X_CTX * 16) == b0 && ld64(m.ttbs, X_CTX * 16 + 8) == b1 &&
                      !job->faulted && !boot->faulted;
            check(retired, "handoff: generation %u (device B's %u, B's command) retired on slot 5 with no fault, "
                           "TTBAT[5] still B's (got %d)", gen, n, r);
            check(vm_read(b0, X_PIXELS, img, AGXW_G17_TRIANGLE_BYTES) == 0 &&
                      !memcmp(img, jm.pixels, AGXW_G17_TRIANGLE_BYTES) &&
                      vm_read(a0, X_PIXELS, img, AGXW_G17_TRIANGLE_BYTES) == 0 &&
                      !memcmp(img, was_a, AGXW_G17_TRIANGLE_BYTES),
                  "handoff: generation %u (device B's %u) drew the Linux J813 image into B's pages; A's pages "
                  "untouched (the model took %llu invalid allocator entries)",
                  gen, n, (unsigned long long)(jm.bad_units + jm.bad_pages - bad_before));
            if (!retired)
                break;
        }
        check(jm.bad_units == 0 && jm.bad_pages == 0 && jm.first_bad_generation == 0 && m.violations == 0,
              "handoff: over B's 24 renders the model took only the pools' own units and pages, none of A's "
              "values (%llu invalid units, %llu invalid pages; first at generation %u)",
              (unsigned long long)jm.bad_units, (unsigned long long)jm.bad_pages, jm.first_bad_generation);
        jm.no_refill = 0;
        free(img);
        free(was_a);
        jm.running = 0;
        job_ops.split_delay_us = 0;
    }
    {
        /* Item 91 (render-start A12): the bring-up opt-out. The job asks for
         * AGXW_G17_JOB_UNSAFE_NO_SCRUB (the WDDM driver's
         * AgxwHandoffUnsafeNoScrub = 1). run.py builds this replay without
         * and with AGXW_G17_BRINGUP_UNSAFE_HANDOFF. Without it the request is
         * ignored and the scrub stays enforced; with it the hand-off is
         * 0.19.12.0's: no scrub, and B draws. */
        struct jknobs ku = {.split = 1};
        struct agxw_g17_uapi_cmd_render cmd;
        struct agxw_g17_job_ops unsafe_ops = job_ops;
        struct agxw_g17_job_vm vma, vmb;
        uint64_t a0 = 0, a1 = 0, b0 = 0, b1 = 0, tag = 0;
        uint8_t *img = malloc(AGXW_G17_TRIANGLE_BYTES);
        int r;
        triangle_uapi(&cmd);
        unsafe_ops.flags |= AGXW_G17_JOB_UNSAFE_NO_SCRUB;
        unsafe_ops.split_delay_us = 1000;
        check(start(&ku, NULL) == 0 && boot->running && device_vm(&a0, &a1, 0, 0) == 0 &&
                  device_vm_on(&dev_mapper_b, &b0, &b1, 0, 0) == 0 && img,
              "handoff-unsafe: startup reached RUNNING; client pages mapped in VM A and in VM B");
        vma.mapper = &dev_mapper, vma.context = X_CTX, vma.ttb0 = a0, vma.ttb1 = a1;
        r = agxw_g17_job_open(job, boot, &unsafe_ops, jm.gfx, &vma, &cmd, sizeof(cmd));
        if (r == 0)
            r = agxw_g17_boot_publish_context(boot, X_CTX, a0, a1);
        if (r == 0)
            r = agxw_g17_job_submit(job, &cmd, sizeof(cmd), 0xc1, NULL);
        if (r == 0)
            while ((r = agxw_g17_job_service(job, &tag)) == AGXW_G17_JOB_SERVICE_PENDING)
                agxw_g17_boot_sleep(boot, 1000);
        check(r == AGXW_G17_JOB_SERVICE_RETIRED && job->generation == 1 && m.violations == 0,
              "handoff-unsafe: VM A (asking for the unsafe hand-off) retires generation 1 (got %d)", r);
        r = agxw_g17_boot_redirect_context(boot, X_CTX, a1, a1);
        if (r == 0)
            r = agxw_g17_boot_replace_context(boot, X_CTX, b0, b1);
        vmb.mapper = &dev_mapper_b, vmb.context = X_CTX, vmb.ttb0 = b0, vmb.ttb1 = b1;
        if (r == 0)
            r = agxw_g17_job_rebind(job, &vmb);
#ifdef AGXW_G17_BRINGUP_UNSAFE_HANDOFF
        check(agxw_g17_job_scrub_enforced(job) == 0 && r == 0 && job->handoffs == 1 && job->scrubs == 0 &&
                  job->vm == &dev_mapper_b && same_objects(a0, b0),
              "handoff-unsafe: bring-up build: the opt-out is honoured; B rebinds with no scrub, every driver "
              "object aliased as A left it (0.19.12.0's hand-off; got %d)", r);
#else
        check(agxw_g17_job_scrub_enforced(job) == 1 && r == AGXW_G17_JOB_ERR_STATE &&
                  job->handoff_detail == AGXW_G17_JOB_NOT_SCRUBBED && job->handoffs == 0 &&
                  unmapped_in(&dev_mapper_b, X_USC_DIR),
              "handoff-unsafe: a build without AGXW_G17_BRINGUP_UNSAFE_HANDOFF ignores the opt-out: a rebind "
              "without the scrub is refused (detail 0x%llx), nothing mapped (got %d)",
              (unsigned long long)job->handoff_detail, r);
        r = agxw_g17_job_scrub(job);
        if (r == 0)
            r = agxw_g17_job_rebind(job, &vmb);
        check(r == 0 && job->scrubs == 1 && job->handoffs == 1,
              "handoff-unsafe: scrubbed, B rebinds (got %d)", r);
#endif
        r = agxw_g17_job_submit(job, &cmd, sizeof(cmd), 0xc2, NULL);
        if (r == 0)
            while ((r = agxw_g17_job_service(job, &tag)) == AGXW_G17_JOB_SERVICE_PENDING)
                agxw_g17_boot_sleep(boot, 1000);
        check(r == AGXW_G17_JOB_SERVICE_RETIRED && job->generation == 2 && !job->faulted && m.violations == 0 &&
                  vm_read(b0, X_PIXELS, img, AGXW_G17_TRIANGLE_BYTES) == 0 &&
                  !memcmp(img, jm.pixels, AGXW_G17_TRIANGLE_BYTES),
              "handoff-unsafe: B's generation 2 drew the Linux J813 image (got %d)", r);
        free(img);
        jm.running = 0;
    }
#ifdef AGXW_G17_JOB_REBIND_ALLOW_ALIASED
    {
        /* Item 50: per-submit alternating multi-VM hand-off (A -> B -> A -> B)
         * via agxw_g17_job_handoff (NO_SCRUB | ALLOW_ALIASED). Retract old VM
         * before switching, reuse already-aliased pool mappings on return to A
         * and B without duplicating mappings or scrubbing firmware rings (H1-H6). */
        struct jknobs k50 = {.split = 1};
        struct agxw_g17_uapi_cmd_render cmd;
        struct agxw_g17_job_vm vma, vmb;
        uint64_t a0 = 0, a1 = 0, b0 = 0, b1 = 0, tag = 0;
        uint8_t *img = malloc(AGXW_G17_TRIANGLE_BYTES);
        int r;
        triangle_uapi(&cmd);
        job_ops.split_delay_us = 1000;
        check(start(&k50, NULL) == 0 && boot->running && device_vm(&a0, &a1, 0, 0) == 0 &&
                  device_vm_on(&dev_mapper_b, &b0, &b1, 0, 0) == 0 && img,
              "item50-handoff: startup reached RUNNING; client pages mapped in VM A and VM B");
        vma.mapper = &dev_mapper, vma.context = X_CTX, vma.ttb0 = a0, vma.ttb1 = a1;
        vmb.mapper = &dev_mapper_b, vmb.context = X_CTX, vmb.ttb0 = b0, vmb.ttb1 = b1;
        r = agxw_g17_job_open(job, boot, &job_ops, jm.gfx, &vma, &cmd, sizeof(cmd));
        if (r == 0)
            r = agxw_g17_boot_publish_context(boot, X_CTX, a0, a1);
        if (r == 0)
            r = agxw_g17_job_submit(job, &cmd, sizeof(cmd), 0x501, NULL);
        if (r == 0)
            while ((r = agxw_g17_job_service(job, &tag)) == AGXW_G17_JOB_SERVICE_PENDING)
                agxw_g17_boot_sleep(boot, 1000);
        check(r == AGXW_G17_JOB_SERVICE_RETIRED && tag == 0x501 && job->generation == 1 &&
                  vm_read(a0, X_PIXELS, img, AGXW_G17_TRIANGLE_BYTES) == 0 &&
                  !memcmp(img, jm.pixels, AGXW_G17_TRIANGLE_BYTES) && m.violations == 0,
              "item50-handoff: VM A retires generation 1 (got %d)", r);
        /* Switch A -> B: retract A, handoff without scrub, publish B, render gen 2. */
        r = agxw_g17_boot_redirect_context(boot, X_CTX, a1, a1);
        if (r == 0)
            r = agxw_g17_job_handoff(job, &vmb);
        if (r == 0)
            r = agxw_g17_boot_replace_context(boot, X_CTX, b0, b1);
        check(r == 0 && job->vm == &dev_mapper_b && job->handoffs == 1 && job->scrubs == 0 &&
                  same_objects(a0, b0) && objects_reachable() && m.violations == 0,
              "item50-handoff: A -> B handoff succeeded without scrub, objects aliased (got %d)", r);
        r = agxw_g17_job_submit(job, &cmd, sizeof(cmd), 0x502, NULL);
        if (r == 0)
            while ((r = agxw_g17_job_service(job, &tag)) == AGXW_G17_JOB_SERVICE_PENDING)
                agxw_g17_boot_sleep(boot, 1000);
        check(r == AGXW_G17_JOB_SERVICE_RETIRED && tag == 0x502 && job->generation == 2 &&
                  vm_read(b0, X_PIXELS, img, AGXW_G17_TRIANGLE_BYTES) == 0 &&
                  !memcmp(img, jm.pixels, AGXW_G17_TRIANGLE_BYTES) && m.violations == 0,
              "item50-handoff: VM B retires generation 2 (got %d)", r);
        /* Switch B -> A (return to already-aliased VM A): accept identical pages, no scrub. */
        r = agxw_g17_boot_redirect_context(boot, X_CTX, a1, a1);
        if (r == 0)
            r = agxw_g17_job_handoff(job, &vma);
        if (r == 0)
            r = agxw_g17_boot_replace_context(boot, X_CTX, a0, a1);
        check(r == 0 && job->vm == &dev_mapper && job->handoffs == 2 && job->scrubs == 0 &&
                  same_objects(a0, b0) && objects_reachable() && m.violations == 0,
              "item50-handoff: B -> A return handoff accepted already-aliased pools without scrub (got %d)", r);
        jm.no_refill = 1;
        r = agxw_g17_job_submit(job, &cmd, sizeof(cmd), 0x503, NULL);
        if (r == 0)
            while ((r = agxw_g17_job_service(job, &tag)) == AGXW_G17_JOB_SERVICE_PENDING)
                agxw_g17_boot_sleep(boot, 1000);
        check(r == AGXW_G17_JOB_SERVICE_RETIRED && tag == 0x503 && job->generation == 3 &&
                  m.violations == 0,
              "item50-handoff: VM A retires generation 3 after return handoff (got %d)", r);
        /* Switch A -> B again (return to already-aliased VM B). */
        r = agxw_g17_boot_redirect_context(boot, X_CTX, a1, a1);
        if (r == 0)
            r = agxw_g17_job_handoff(job, &vmb);
        if (r == 0)
            r = agxw_g17_boot_replace_context(boot, X_CTX, b0, b1);
        check(r == 0 && job->vm == &dev_mapper_b && job->handoffs == 3 && job->scrubs == 0 &&
                  same_objects(a0, b0) && objects_reachable() && m.violations == 0,
              "item50-handoff: A -> B second return handoff accepted already-aliased pools (got %d)", r);
        r = agxw_g17_job_submit(job, &cmd, sizeof(cmd), 0x504, NULL);
        if (r == 0)
            while ((r = agxw_g17_job_service(job, &tag)) == AGXW_G17_JOB_SERVICE_PENDING)
                agxw_g17_boot_sleep(boot, 1000);
        check(r == AGXW_G17_JOB_SERVICE_RETIRED && tag == 0x504 && job->generation == 4 &&
                  !job->faulted && !boot->faulted && m.violations == 0,
              "item50-handoff: VM B retires generation 4 across alternating A->B->A->B handoffs (got %d)", r);
        /* Corrupting one aliased pool page in VM A must cause handoff to fail MAPPING. */
        {
            uint64_t pa_a = 0, pte_a = 0;
            uint64_t saved_pte = 0;
            uint8_t *l2_cpu = NULL;
            uint64_t root_pa = a0 & PA_MASK;
            uint64_t e1 = ld64(pa_cpu(root_pa), ((X_USC_DIR >> 36) & 63u) * 8u);
            uint64_t e2 = ld64(pa_cpu(e1 & PA_MASK), ((X_USC_DIR >> 25) & 2047u) * 8u);
            l2_cpu = pa_cpu(e2 & PA_MASK);
            saved_pte = ld64(l2_cpu, ((X_USC_DIR >> 14) & 2047u) * 8u);
            check(walk(root_pa, X_USC_DIR, &pa_a, &pte_a) == 0 && pte_a == saved_pte,
                  "item50-handoff: located VM A USC_DIR leaf PTE for conflict test");
            /* Point VM A's USC_DIR page at a different physical page. */
            st64(l2_cpu, ((X_USC_DIR >> 14) & 2047u) * 8u, saved_pte ^ UINT64_C(0x4000));
            r = agxw_g17_boot_redirect_context(boot, X_CTX, a1, a1);
            if (r == 0)
                r = agxw_g17_job_handoff(job, &vma);
            check(r == AGXW_G17_JOB_ERR_MAPPING && job->vm == &dev_mapper_b && job->handoffs == 3,
                  "item50-handoff: handoff refuses VM A when an aliased pool page points elsewhere (got %d)", r);
            st64(l2_cpu, ((X_USC_DIR >> 14) & 2047u) * 8u, saved_pte);
        }
        jm.no_refill = 0;
        job_ops.split_delay_us = 0;
        free(img);
        jm.running = 0;
    }
#endif /* AGXW_G17_JOB_REBIND_ALLOW_ALIASED */
    {
        /* Items 51, 71; 0.19.21.0 (FAILURE-MODES-g17-compute.md O, F128): the
         * 64 records are a ring shared by every device that holds the boot's
         * job. Generation 64 fills slot 63; generation 65 is accepted and
         * retires into slot 0 (generation 1's), slot 1 still holds generation
         * 2, nothing is written past generations[63] (the post-mortem after it
         * is byte-identical), generation_count stays 64, and the retired
         * session can still be handed over. */
        struct jknobs kc = {0};
        struct agxw_g17_uapi_cmd_render cmd;
        struct agxw_g17_job_vm vm;
        static uint8_t after_before[sizeof(struct agxw_g17_job_postmortem)];
        struct agxw_g17_job_generation second;
        uint64_t ttb0 = 0, ttb1 = 0, tag = 0;
        uint32_t drawn = 0;
        int r, doorbells, next, idle;
        triangle_uapi(&cmd);
        check(start(&kc, NULL) == 0 && boot->running && device_vm(&ttb0, &ttb1, 0, 0) == 0,
              "ring: startup reached RUNNING; client pages mapped in the device VM");
        vm.mapper = &dev_mapper, vm.context = X_CTX, vm.ttb0 = ttb0, vm.ttb1 = ttb1;
        r = agxw_g17_job_open(job, boot, &job_ops, jm.gfx, &vm, &cmd, sizeof(cmd));
        if (r == 0)
            r = agxw_g17_boot_publish_context(boot, X_CTX, ttb0, ttb1);
        for (uint32_t gen = 1; r == 0 && gen <= AGXW_G17_JOB_GENERATIONS; gen++)
        {
            jm.no_refill = gen != 1u;
            r = agxw_g17_job_submit(job, &cmd, sizeof(cmd), 0xd000u + gen, NULL);
            if (r == 0)
                while ((r = agxw_g17_job_service(job, &tag)) == AGXW_G17_JOB_SERVICE_PENDING)
                    agxw_g17_boot_sleep(boot, 1000);
            if (r == AGXW_G17_JOB_SERVICE_RETIRED && tag == 0xd000u + gen && job->generation == gen)
                drawn++, r = 0;
        }
        check(r == 0 && drawn == AGXW_G17_JOB_GENERATIONS && job->generation_count == AGXW_G17_JOB_GENERATIONS &&
                  job->generations[AGXW_G17_JOB_GENERATIONS - 1u].generation == AGXW_G17_JOB_GENERATIONS &&
                  job->generations[AGXW_G17_JOB_GENERATIONS - 1u].status == 0 && !job->faulted &&
                  m.violations == 0,
              "ring: %u generations retired on one job, every slot filled, no fault (got %d)", drawn, r);
        memcpy(after_before, &job->postmortem, sizeof(after_before));
        second = job->generations[1];
        doorbells = jm.doorbells;
        next = agxw_g17_job_submit(job, &cmd, sizeof(cmd), 0xd041u, NULL);
        r = next;
        if (r == 0)
            while ((r = agxw_g17_job_service(job, &tag)) == AGXW_G17_JOB_SERVICE_PENDING)
                agxw_g17_boot_sleep(boot, 1000);
        idle = agxw_g17_job_service(job, &tag);
        check(next == 0 && r == AGXW_G17_JOB_SERVICE_RETIRED && tag == 0xd041u && jm.doorbells == doorbells + 1 &&
                  job->generation == AGXW_G17_JOB_GENERATIONS + 1u &&
                  job->generation_count == AGXW_G17_JOB_GENERATIONS &&
                  job->generations[0].generation == AGXW_G17_JOB_GENERATIONS + 1u &&
                  job->generations[0].status == 0 && job->generations[0].polls != 0u &&
                  agxw_g17_job_generation_record(job, AGXW_G17_JOB_GENERATIONS + 1u) == &job->generations[0] &&
                  agxw_g17_job_generation_record(job, 1u) == NULL &&
                  !memcmp(&second, &job->generations[1], sizeof(second)) &&
                  !memcmp(after_before, &job->postmortem, sizeof(after_before)) &&
                  idle == AGXW_G17_JOB_SERVICE_IDLE && !job->faulted && !boot->faulted && m.violations == 0,
              "ring: generation 65 accepted (got %d) and retired (%d) with one doorbell into slot 0, generation 1's "
              "record gone, slot 1 still generation 2's, generation_count 64, nothing written past generations[63] "
              "(the next field unchanged), nothing in flight (service %d: idle), no fault",
              next, r, idle);
        check(agxw_g17_job_handoff_ready(job) == 1,
              "ring: a session past 64 generations can still be handed over (item 90, F127)");
        jm.no_refill = 0;
        jm.running = 0;
    }
    {
        /* Item 87: the WDDM prewarm's pool serves the open. One USC block and
         * the job list were never made (a prewarm still running, or a failed
         * block): those two are allocated live, every made block is taken
         * exactly once, nothing is zeroed a second time (ZEROED), and
         * generation 1 still draws the Linux J813 image. */
        struct jknobs none7 = {.split = 1};
        struct agxw_g17_uapi_cmd_render cmd;
        struct agxw_g17_job_vm vm;
        struct agxw_g17_job_ops pool_ops;
        struct agxw_g17_job_request q;
        struct agxw_g17_job_memory spare;
        static struct agxw_g17_job_pool pool;
        uint64_t ttb0 = 0, ttb1 = 0, tag = 0;
        uint8_t *img = malloc(AGXW_G17_TRIANGLE_BYTES);
        uint32_t n, made = 0, skip_usc = 0, skip_list = 0;
        int r;
        triangle_uapi(&cmd);
        job_ops.split_delay_us = 100;
        check(start(&none7, NULL) == 0 && boot->running && device_vm(&ttb0, &ttb1, 0, 0) == 0,
              "pooled open: startup reached RUNNING, client pages mapped");
        n = agxw_g17_job_pool_init(&pool, AGXW_G17_JOB_PREWARM_WIDTH, AGXW_G17_JOB_PREWARM_HEIGHT,
                                   AGXW_G17_JOB_PREWARM_LAYERS, AGXW_G17_JOB_PREWARM_UTILE,
                                   AGXW_G17_JOB_PREWARM_UTILE);
        for (uint32_t i = 0; i < n; i++)
        {
            struct agxw_g17_job_memory block;
            if (!agxw_g17_job_pool_claim(&pool, i, &q))
                continue;
            if ((q.purpose == AGXW_G17_JOB_MEM_USC && q.bytes == 0x200000u && skip_usc++ == 0u) ||
                (q.purpose == AGXW_G17_JOB_MEM_KERNEL && q.bytes == 0x4000u && skip_list++ == 0u) ||
                job_allocate(&jm, q.purpose, q.bytes, &block) != 0)
            {
                agxw_g17_job_pool_publish(&pool, i, NULL);
                continue;
            }
            agxw_g17_job_pool_publish(&pool, i, &block);
            made++;
        }
        pool_ops = job_ops;
        pool_ops.context = &pool;
        pool_ops.allocate = pool_allocate;
        pool_ops.flags |= AGXW_G17_JOB_ZEROED;
        pool_live = 0;
        vm.mapper = &dev_mapper, vm.context = X_CTX, vm.ttb0 = ttb0, vm.ttb1 = ttb1;
        r = agxw_g17_job_open(job, boot, &pool_ops, jm.gfx, &vm, &cmd, sizeof(cmd));
        check(r == 0 && job->published && n != 0u && made == n - 2u && pool.hits == made &&
                  pool.misses == 2u && pool_live == 2u && pool.ready == 0u &&
                  job->trace.allocations == n,
              "pooled open: %u of %u blocks from the pool, 2 live, none left ready (item 87; got %d)",
              pool.hits, n, r);
        check(agxw_g17_job_pool_take(&pool, AGXW_G17_JOB_MEM_USC, 0x200000u, &spare) != 0 &&
                  pool.state[3] == AGXW_G17_POOL_TAKEN && agxw_g17_job_pool_claim(&pool, 3, &q) == 1 &&
                  q.purpose == AGXW_G17_JOB_MEM_USC && q.bytes == 0x200000u &&
                  agxw_g17_job_pool_claim(&pool, 3, &q) == 0,
              "pooled open: a taken block is never handed out again; its slot can be refilled once");
        agxw_g17_job_pool_publish(&pool, 3, NULL);
        r = agxw_g17_boot_publish_context(boot, X_CTX, ttb0, ttb1);
        if (r == 0)
            r = agxw_g17_job_submit(job, NULL, 0, 0x77, NULL);
        check(r == 0, "pooled open: the owner publishes TTBAT[5]; generation 1 submitted (got %d)", r);
        if (r == 0)
            while ((r = agxw_g17_job_service(job, &tag)) == AGXW_G17_JOB_SERVICE_PENDING)
                agxw_g17_boot_sleep(boot, 1000);
        check(r == AGXW_G17_JOB_SERVICE_RETIRED && tag == 0x77 && m.violations == 0 && img &&
                  xread(X_CTX, X_PIXELS, img, AGXW_G17_TRIANGLE_BYTES) == 0 &&
                  !memcmp(img, jm.pixels, AGXW_G17_TRIANGLE_BYTES),
              "pooled open: generation 1 retires and the client's pages hold the Linux J813 image (item 87)");
        free(img);
        jm.running = 0;
    }
    {
        /* Item 78: a client page where a driver object goes is never overwritten. */
        struct jknobs none5 = {0};
        struct agxw_g17_uapi_cmd_render cmd;
        struct agxw_g17_job_vm vm;
        uint64_t ttb0 = 0, ttb1 = 0;
        int r;
        triangle_uapi(&cmd);
        check(start(&none5, NULL) == 0 && device_vm(&ttb0, &ttb1, 0, (UINT64_C(0x1000400000) + X_COLD_SHIFT)) == 0,
              "device vm conflict: a client page at the first driver object VA");
        vm.mapper = &dev_mapper, vm.context = X_CTX, vm.ttb0 = ttb0, vm.ttb1 = ttb1;
        r = agxw_g17_job_open(job, boot, &job_ops, jm.gfx, &vm, &cmd, sizeof(cmd));
        check(r == AGXW_G17_JOB_ERR_MAPPING && !job->published && jm.doorbells == 0 && m.violations == 0,
              "device vm conflict: refused with MAPPING before install (item 78; got %d)", r);
        jm.running = 0;
    }
    {
        /* VA1: Honeykrisp binds its zero and scratch pages at 4 GiB (Linux's
         * user range starts at 0x4000). The open takes the VM as it is, and
         * afterwards every leaf in it is a client page or lies in the driver
         * range [0x10_0040_0000, 0x18_0000_0000): nothing else is the KMD's. */
        static const struct ntasi_agx_uat_prot rw = {1, 2, 1, 0, 2, 0, 1};
        struct jknobs none8 = {0};
        struct agxw_g17_uapi_cmd_render cmd;
        struct agxw_g17_job_vm vm;
        struct agxw_g17_job_memory scratch;
        uint64_t ttb0 = 0, ttb1 = 0, pa = 0, pte = 0, client = 0, driver = 0, other = 0;
        int r;
        triangle_uapi(&cmd);
        check(start(&none8, NULL) == 0 && device_vm(&ttb0, &ttb1, 0, UINT64_C(0x100000000)) == 0 &&
                  job_allocate(&jm, AGXW_G17_JOB_MEM_BUNDLE, PAGE, &scratch) == 0 &&
                  agxw_kernel_uat_map_pages(&dev_mapper, UINT64_C(0x100010000), &scratch.physical, 1,
                                            &rw, dev_journal, 64) == 0,
              "device vm 4 GiB: client zero and scratch pages at 0x1_0000_0000 and 0x1_0001_0000");
        vm.mapper = &dev_mapper, vm.context = X_CTX, vm.ttb0 = ttb0, vm.ttb1 = ttb1;
        r = agxw_g17_job_open(job, boot, &job_ops, jm.gfx, &vm, &cmd, sizeof(cmd));
        check(r == 0 && job->published && jm.doorbells == 1 && m.violations == 0 &&
                  walk(ttb0 & PA_MASK, UINT64_C(0x100010000), &pa, &pte) == 0 &&
                  (pa & PA_MASK) == scratch.physical,
              "device vm 4 GiB: open accepted, the scratch page still the client's (VA1; got %d)", r);
        for (uint64_t i = 0; i < 64; i++)
        {
            uint8_t *root = pa_cpu(ttb0 & PA_MASK), *l1, *l2;
            uint64_t e1 = root ? ld64(root, i * 8) : 0;
            if ((e1 & 3) != 3 || !(l1 = pa_cpu(e1 & PA_MASK)))
                continue;
            for (uint64_t j = 0; j < 2048; j++)
            {
                uint64_t e2 = ld64(l1, j * 8);
                if ((e2 & 3) != 3 || !(l2 = pa_cpu(e2 & PA_MASK)))
                    continue;
                for (uint64_t k = 0; k < 2048; k++)
                {
                    uint64_t va = (i << 36) | (j << 25) | (k << 14), bva = 0;
                    uint32_t flags = 0;
                    int is_client = va == UINT64_C(0x100000000) || va == UINT64_C(0x100010000);
                    if ((ld64(l2, k * 8) & 1) == 0)
                        continue;
                    for (uint32_t b = 0; !is_client && b < bundle.page_count; b++)
                        is_client = agxw_g17_bundle_page(&bundle, b, &bva, &flags, NULL) == 0 && bva == va;
                    if (is_client)
                        client++;
                    else if (va >= (UINT64_C(0x1000400000) + X_COLD_SHIFT) && va < UINT64_C(0x1800000000))
                        driver++;
                    else
                        other++;
                }
            }
        }
        check(client == (uint64_t)bundle.page_count + 2u && driver > 0 && other == 0,
              "device vm 4 GiB: %llu client leaves, %llu KMD leaves all in the driver range, %llu elsewhere",
              (unsigned long long)client, (unsigned long long)driver, (unsigned long long)other);
        jm.running = 0;
    }
    {
        /* VA1: a client page in a driver object's guard page, or on the last
         * page of the last USC block, is refused like one on its first page. */
        static const uint64_t at[2] = {X_COMPUTE + UINT64_C(0x28000),
                                       X_USC_BLOCK0 + 18u * X_USC_BLOCK_STRIDE + UINT64_C(0x1fc000)};
        for (int n = 0; n < 2; n++)
        {
            struct jknobs none9 = {0};
            struct agxw_g17_uapi_cmd_render cmd;
            struct agxw_g17_job_vm vm;
            uint64_t ttb0 = 0, ttb1 = 0;
            int r;
            triangle_uapi(&cmd);
            memset(job, 0, sizeof(*job));
            check(start(&none9, NULL) == 0 && device_vm(&ttb0, &ttb1, 0, at[n]) == 0,
                  "device vm conflict: a client page at %llx", (unsigned long long)at[n]);
            vm.mapper = &dev_mapper, vm.context = X_CTX, vm.ttb0 = ttb0, vm.ttb1 = ttb1;
            r = agxw_g17_job_open(job, boot, &job_ops, jm.gfx, &vm, &cmd, sizeof(cmd));
            check(r == AGXW_G17_JOB_ERR_MAPPING && !job->published && jm.doorbells == 0 &&
                      m.violations == 0,
                  "device vm conflict: %s refused with MAPPING before install (VA1; got %d)",
                  n == 0 ? "the compute object's guard page" : "the last USC block's last page", r);
            jm.running = 0;
        }
    }
    {
        /* Items 81, 82: a bad slot, and a first command whose stream is not mapped. */
        struct jknobs none6 = {0};
        struct agxw_g17_uapi_cmd_render cmd;
        struct agxw_g17_job_vm vm;
        uint64_t ttb0 = 0, ttb1 = 0;
        int r1, r2;
        triangle_uapi(&cmd);
        check(start(&none6, NULL) == 0 && device_vm(&ttb0, &ttb1, UINT64_C(0x1000018000), 0) == 0,
              "device vm refusals: client pages mapped without the VDM page");
        vm.mapper = &dev_mapper, vm.context = 4, vm.ttb0 = ttb0, vm.ttb1 = ttb1;
        r1 = agxw_g17_job_open(job, boot, &job_ops, jm.gfx, &vm, &cmd, sizeof(cmd));
        memset(job, 0, sizeof(*job));
        vm.context = X_CTX;
        r2 = agxw_g17_job_open(job, boot, &job_ops, jm.gfx, &vm, &cmd, sizeof(cmd));
        check(r1 == AGXW_G17_JOB_ERR_ARGUMENT && r2 == AGXW_G17_JOB_ERR_TRANSLATE &&
                  job->trace.allocations == 0 && jm.doorbells == 0 && !job->published,
              "device vm refusals: slot 4 refused; an unmapped VDM stream refused before any allocation (items 81, 82)");
        jm.running = 0;
        job_ops.split_delay_us = 0;
    }
    fault_case("crash during draw", K(crash_draw), AGXW_G17_JOB_ERR_FIRMWARE,
               AGXW_G17_JOB_STAGE_DRAW_POLL);
    fault_case("corrupt report cursor during draw", K(corrupt_cursor_draw), AGXW_G17_JOB_ERR_FIRMWARE,
               AGXW_G17_JOB_STAGE_DRAW_POLL);
    fault_case("event without 0xc00", K(no_c00), AGXW_G17_JOB_ERR_TIMEOUT, AGXW_G17_JOB_STAGE_DRAW_POLL);
    check(job->trace.draw_polls == 200001 && (job->trace.signalled[0] & 0xc00) == 0x400 &&
              job->trace.waits.timeout_us[AGXW_G17_JOB_WAIT_FIRST] == 200000000u,
          "event without 0xc00: expires at 200 s from publication (200001 polls at 1 ms; stage B 2b), "
          "signalled 0x400 only");
    fault_case("no type-1 report", K(no_report), AGXW_G17_JOB_ERR_TIMEOUT, AGXW_G17_JOB_STAGE_DRAW_POLL);
    fault_case("stale 0xc00 before the draw", K(stale_c00), AGXW_G17_JOB_ERR_TIMEOUT,
               AGXW_G17_JOB_STAGE_DRAW_POLL);
    check(job->trace.signalled[0] == 0, "stale 0xc00: flags were cleared before publishing the draw");
    fault_case("wrong stamps", K(wrong_stamps), AGXW_G17_JOB_ERR_TIMEOUT, AGXW_G17_JOB_STAGE_DRAW_POLL);
    fault_case("scheduler stays linked", K(linked_stuck), AGXW_G17_JOB_ERR_TIMEOUT,
               AGXW_G17_JOB_STAGE_DRAW_POLL);
    fault_case("job list not empty", K(list_not_empty), AGXW_G17_JOB_ERR_TIMEOUT,
               AGXW_G17_JOB_STAGE_DRAW_POLL);
    fault_case("fragment queue never retires", K(fragment_stuck), AGXW_G17_JOB_ERR_TIMEOUT,
               AGXW_G17_JOB_STAGE_DRAW_POLL);
    {
        struct jknobs k = K(many_traces);
        int s3;
        check(start(&k, NULL) == 0 && boot->running, "many trace records: startup reached RUNNING");
        s3 = run_job(job);
        {
            const struct agxw_g17_report_log *log = &boot->report_log;
            uint32_t last = (log->channel1_kept - 1u) % AGXW_G17_REPORT_LOG_CHANNEL1;
            uint32_t oldest = log->channel1_kept % AGXW_G17_REPORT_LOG_CHANNEL1;
            check(s3 == 0 && job->succeeded && log->channel1_seen == boot->trace.trace_records &&
                      log->channel1_seen == log->channel1_kept + log->periodic &&
                      log->periodic >= 30u && log->channel1_kept >= 300u,
                  "many trace records: the job still succeeds; every record counted, periodic ones not kept (%u/%u/%u, T2)",
                  log->channel1_seen, log->channel1_kept, log->periodic);
            check(ld32(log->channel1[last].raw, 44) == 0x1000u + 299u &&
                      ld32(log->channel1[oldest].raw, 44) ==
                          0x1000u + 300u - AGXW_G17_REPORT_LOG_CHANNEL1 &&
                      log->channel1[last].role == 0 &&
                      log->channel1[last].ordinal == log->ordinals[0][1] - 1u,
                  "many trace records: the ring keeps the last 256 kept records in order (item 37)");
        }
        common("many trace records", job);
        jm.running = 0;
    }
    fault_case("wrong pixels", K(wrong_pixels), AGXW_G17_JOB_ERR_ORACLE, AGXW_G17_JOB_STAGE_ORACLE);
    check(!job->trace.oracle_passed && job->trace.oracle[1] == 65536,
          "wrong pixels: oracle refuses an all-background image");
    fault_case("one pixel off by one", K(off_by_one), AGXW_G17_JOB_ERR_OUTPUT_HASH,
               AGXW_G17_JOB_STAGE_ORACLE);
    check(job->trace.oracle_passed && !job->trace.output_matches,
          "one pixel off by one: oracle passes, SHA-256 refuses");
    /* A faulted session refuses a new job. */
    check(run_job(job2) == AGXW_G17_JOB_ERR_STATE && job2->trace.failed_stage == AGXW_G17_JOB_STAGE_ADMIT &&
              job2->trace.allocations == 0,
          "a job on a stopped session is refused at admission, nothing allocated");

    /* ---- Refusals before publication. ---- */
    {
        struct jknobs k = {0};
        uint8_t saved = expectation.bundle_sha256[7];
        expectation.bundle_sha256[7] ^= 1;
        refusal_case("bundle SHA-256 mismatch", k, AGXW_G17_JOB_ERR_BUNDLE, AGXW_G17_JOB_STAGE_BUNDLE);
        expectation.bundle_sha256[7] = saved;
        check(job->trace.allocations == 0, "bundle SHA-256 mismatch: nothing allocated");
    }
    refusal_case("TTBAT[5] busy before the claim", K(ttbat_busy_before), AGXW_G17_JOB_ERR_BUSY,
                 AGXW_G17_JOB_STAGE_CONTEXT);
    {
        struct jknobs k = {0};
        k.alloc_fail_at = 1;
        refusal_case("first allocation refused", k, AGXW_G17_JOB_ERR_ALLOCATION,
                     AGXW_G17_JOB_STAGE_USER_VM);
        k.alloc_fail_at = 5;
        refusal_case("bundle-run allocation refused", k, AGXW_G17_JOB_ERR_ALLOCATION,
                     AGXW_G17_JOB_STAGE_USER_PAGES);
        k.alloc_fail_at = happy_allocations;
        refusal_case("last allocation refused", k, AGXW_G17_JOB_ERR_ALLOCATION,
                     AGXW_G17_JOB_STAGE_QUEUES);
    }
    refusal_case("page-table allocation refused", K(table_fail), AGXW_G17_JOB_ERR_MAPPING,
                 AGXW_G17_JOB_STAGE_USER_PAGES);
    check(jm.table_allocs > 0, "page-table allocation refused: the user mapper asked the platform");
    refusal_case("PB descriptor slot not empty", K(pb_slot_busy), AGXW_G17_JOB_ERR_BUSY,
                 AGXW_G17_JOB_STAGE_ATTACH);
    {
        /* Same boot: clear the slot; a fresh job finds slot 5 still reserved by the
         * refused job (item 84), before reaching the fixed kernel VAs it also holds. */
        uint64_t ttbat0 = ld64(m.ttbs, X_CTX * 16);
        int s2;
        jm.running = 1;
        kput32(X_PB_TABLE, 0);
        s2 = run_job(job2);
        check(s2 == AGXW_G17_JOB_ERR_BUSY && job2->trace.failed_stage == AGXW_G17_JOB_STAGE_CONTEXT &&
                  job2->trace.detail == (0x5107u | ((uint64_t)X_CTX << 16)),
              "second job after a refusal: slot 5 still reserved, refused (stage %u, %d) (item 84)",
              job2->trace.failed_stage, s2);
        after_refusal("second job after a refusal", job2, ttbat0);
        check(m.violations == 0 && m.graph_frees == 0 && m.table_frees == 0 && still_mapped(job),
              "second job after a refusal: first job's mappings intact, nothing freed");
        jm.running = 0;
    }
    {
        struct agxw_g17_bundle empty = {0};
        check(agxw_g17_job_run_triangle(NULL, boot, &bundle, &job_ops, jm.gfx, &expectation) ==
                      AGXW_G17_JOB_ERR_ARGUMENT &&
                  agxw_g17_job_run_triangle(job2, boot, &bundle, &job_ops, NULL, &expectation) ==
                      AGXW_G17_JOB_ERR_ARGUMENT,
              "missing job or gfx-data view refused");
        memset(job2, 0, sizeof(*job2));
        check(agxw_g17_job_run_triangle(job2, boot, &empty, &job_ops, jm.gfx, &expectation) ==
                  AGXW_G17_JOB_ERR_BUNDLE,
              "unparsed bundle refused");
    }

    stage_b_job_waits();
    printf("RESULT %s %d\n", failures ? "FAIL" : "PASS", checks);
    return failures ? 1 : 0;
}
#endif /* AGXW_G17_JOB_MODEL_ONLY */
