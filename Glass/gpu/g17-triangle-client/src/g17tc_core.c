/* SPDX-License-Identifier: MIT */
#include "g17tc_core.h"

#include <string.h>

#include "agxw_profile.h"
#include "g17tc_sha256.h"

_Static_assert(G17TC_CMDBUF_BYTES == 456, "cmd header + 448-byte M5 render payload");
_Static_assert(G17TC_DMA_BYTES == 472, "ADM1 header + cmdbuf");
_Static_assert(sizeof(struct ntasi_kmd_uapi_cmd_header) == 8, "cmd header");
_Static_assert(sizeof(struct agxw_dma_header) == 16, "ADM1 header");
_Static_assert(AGXW_G17_BUNDLE_PAGE == G17TC_PAGE, "bundle page is the UAT page");
_Static_assert(G17TC_OUTPUT_PAGES == 16, "16 output pages");

static uint64_t round_up(uint64_t v, uint64_t a)
{
    return (v + a - 1u) & ~(a - 1u);
}

const char *g17tc_plan_result_name(int r)
{
    switch (r) {
    case G17TC_PLAN_OK: return "ok";
    case G17TC_PLAN_ERR_ARGUMENT: return "argument";
    case G17TC_PLAN_ERR_BUNDLE: return "bundle";
    case G17TC_PLAN_ERR_MIXED: return "mixed_ro_rw_block";
    case G17TC_PLAN_ERR_USC_SPLIT: return "usc_window_straddle";
    case G17TC_PLAN_ERR_OUTPUT: return "output_not_mapped";
    case G17TC_PLAN_ERR_DMA: return "dma_va";
    case G17TC_PLAN_ERR_CAPACITY: return "capacity";
    default: return "unknown";
    }
}

int g17tc_plan_build(const struct agxw_g17_bundle *b, uint32_t mode, uint64_t usc_base,
                     uint64_t dma_va, struct g17tc_plan *p)
{
    uint32_t i, count;
    uint64_t mapped = 0;

    if (p == NULL)
        return G17TC_PLAN_ERR_ARGUMENT;
    memset(p, 0, sizeof(*p));
    if (b == NULL || b->data == NULL || (mode != G17TC_MAP_EXACT && mode != G17TC_MAP_BLOCK64) ||
        (usc_base & (G17TC_USC_WINDOW - 1u)) != 0u)
        return G17TC_PLAN_ERR_ARGUMENT;
    p->mode = mode;
    p->usc_base = usc_base;
    p->dma_va = dma_va;
    count = b->page_count;

    /* Runs (contiguous VA, same flags, at most 64 pages) and their merged
     * 64 KiB envelopes, which are the VA reservations. */
    for (i = 0; i < count;) {
        uint64_t va, next, lo, hi;
        uint32_t flags, next_flags, n = 1;
        if (agxw_g17_bundle_page(b, i, &va, &flags, NULL) != AGXW_G17_BUNDLE_OK)
            return G17TC_PLAN_ERR_BUNDLE;
        while (i + n < count && n < G17TC_RUN_MAX_PAGES &&
               agxw_g17_bundle_page(b, i + n, &next, &next_flags, NULL) == AGXW_G17_BUNDLE_OK &&
               next == va + (uint64_t)n * G17TC_PAGE && next_flags == flags)
            n++;
        p->run_count++;
        lo = va & ~(G17TC_WDDM_GRANULE - 1u);
        hi = round_up(va + (uint64_t)n * G17TC_PAGE, G17TC_WDDM_GRANULE);
        if (p->reservation_count != 0 &&
            lo < p->reservation[p->reservation_count - 1].base +
                     p->reservation[p->reservation_count - 1].size) {
            struct g17tc_range *r = &p->reservation[p->reservation_count - 1];
            if (hi > r->base + r->size)
                r->size = hi - r->base;
        } else {
            if (p->reservation_count >= G17TC_MAX_SEGMENTS)
                return G17TC_PLAN_ERR_CAPACITY;
            p->reservation[p->reservation_count].base = lo;
            p->reservation[p->reservation_count].size = hi - lo;
            p->reservation_count++;
        }
        if (mode == G17TC_MAP_EXACT) {
            struct g17tc_segment *s;
            if (p->segment_count >= G17TC_MAX_SEGMENTS)
                return G17TC_PLAN_ERR_CAPACITY;
            s = &p->segment[p->segment_count++];
            s->va = va;
            s->map_bytes = (uint64_t)n * G17TC_PAGE;
            s->alloc_bytes = round_up(s->map_bytes, G17TC_WDDM_GRANULE);
            s->flags = flags;
            s->first_page = i;
            s->page_count = n;
        }
        i += n;
    }

    if (mode == G17TC_MAP_BLOCK64) {
        uint32_t page = 0, r;
        for (r = 0; r < p->reservation_count; r++) {
            struct g17tc_segment *s = &p->segment[p->segment_count++];
            uint64_t va;
            uint32_t flags;
            s->va = p->reservation[r].base;
            s->map_bytes = s->alloc_bytes = p->reservation[r].size;
            s->first_page = page;
            while (page < count &&
                   agxw_g17_bundle_page(b, page, &va, &flags, NULL) == AGXW_G17_BUNDLE_OK &&
                   va < s->va + s->map_bytes) {
                if (s->page_count == 0)
                    s->flags = flags;
                else if (flags != s->flags)
                    return G17TC_PLAN_ERR_MIXED;
                s->page_count++;
                page++;
            }
            if (s->page_count == 0)
                return G17TC_PLAN_ERR_BUNDLE;
        }
        if (page != count)
            return G17TC_PLAN_ERR_BUNDLE;
    }

    for (i = 0; i < p->segment_count; i++) {
        struct g17tc_segment *s = &p->segment[i];
        uint64_t end = s->va + s->map_bytes;
        uint32_t r;
        int inside = s->va >= usc_base && end <= usc_base + G17TC_USC_WINDOW;
        int touches = s->va < usc_base + G17TC_USC_WINDOW && end > usc_base;
        if (touches && !inside)
            return G17TC_PLAN_ERR_USC_SPLIT;
        s->exec = (uint32_t)inside;
        s->reservation = UINT32_MAX;
        for (r = 0; r < p->reservation_count; r++)
            if (s->va >= p->reservation[r].base &&
                end <= p->reservation[r].base + p->reservation[r].size)
                s->reservation = r;
        if (s->reservation == UINT32_MAX || s->alloc_bytes < s->map_bytes ||
            (s->alloc_bytes & (G17TC_WDDM_GRANULE - 1u)) != 0u ||
            (s->map_bytes & (G17TC_PAGE - 1u)) != 0u || (s->va & (G17TC_PAGE - 1u)) != 0u)
            return G17TC_PLAN_ERR_BUNDLE;
        mapped += s->map_bytes;
    }
    p->data_bytes = (uint64_t)count * G17TC_PAGE;
    if (mapped < p->data_bytes)
        return G17TC_PLAN_ERR_BUNDLE;
    p->gap_bytes = mapped - p->data_bytes;

    for (i = 0; i < G17TC_OUTPUT_PAGES; i++) {
        uint64_t va = AGXW_G17_TRIANGLE_PIXELS + (uint64_t)i * G17TC_PAGE;
        uint32_t s;
        for (s = 0; s < p->segment_count; s++)
            if (va >= p->segment[s].va && va + G17TC_PAGE <= p->segment[s].va + p->segment[s].map_bytes)
                break;
        if (s == p->segment_count || p->segment[s].flags != AGXW_G17_BUNDLE_RW)
            return G17TC_PLAN_ERR_OUTPUT;
        p->output[i].segment = s;
        p->output[i].offset = va - p->segment[s].va;
    }

    if ((dma_va & (G17TC_WDDM_GRANULE - 1u)) != 0u || dma_va == 0u ||
        dma_va > UINT64_MAX - G17TC_WDDM_GRANULE)
        return G17TC_PLAN_ERR_DMA;
    for (i = 0; i < p->reservation_count; i++)
        if (dma_va < p->reservation[i].base + p->reservation[i].size &&
            p->reservation[i].base < dma_va + G17TC_WDDM_GRANULE)
            return G17TC_PLAN_ERR_DMA;
    return G17TC_PLAN_OK;
}

void g17tc_triangle_uapi(struct agxw_g17_uapi_cmd_render *c)
{
    /* integration/agx-wddm-g17-job/replay.c triangle_uapi(), unchanged. */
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

size_t g17tc_encode_dma(uint8_t *out, size_t capacity)
{
    struct agxw_dma_header h;
    struct ntasi_kmd_uapi_cmd_header c;
    struct agxw_g17_uapi_cmd_render r;

    if (out == NULL || capacity < G17TC_DMA_BYTES)
        return 0;
    memset(&h, 0, sizeof(h));
    h.magic = AGXW_DMA_MAGIC;
    h.header_size = (uint32_t)sizeof(h);
    h.cmdbuf_size = (uint32_t)G17TC_CMDBUF_BYTES;
    h.reserved = 0;
    memset(&c, 0, sizeof(c));
    c.cmd_type = NTASI_KMD_UAPI_CMD_RENDER;
    c.size = (uint16_t)sizeof(r);
    c.vdm_barrier = NTASI_KMD_UAPI_BARRIER_NONE;
    c.cdm_barrier = NTASI_KMD_UAPI_BARRIER_NONE;
    g17tc_triangle_uapi(&r);
    memcpy(out, &h, sizeof(h));
    memcpy(out + sizeof(h), &c, sizeof(c));
    memcpy(out + sizeof(h) + sizeof(c), &r, sizeof(r));
    return G17TC_DMA_BYTES;
}

size_t g17tc_encode_private(const struct g17tc_plan *p, uint32_t version, uint8_t *out,
                            size_t capacity, uint32_t *range_count)
{
    /* static: 6 KiB would need a stack probe in the CRT-free Windows build */
    static struct agxw_submit_read_range ranges[G17TC_MAX_SEGMENTS];
    uint32_t n = 0, i;
    size_t bytes;

    if (range_count != NULL)
        *range_count = 0;
    if (p == NULL || out == NULL)
        return 0;
    if (version == AGXW_SUBMIT_PRIVATE_VERSION_V1) {
        struct agxw_submit_private v1;
        if (capacity < sizeof(v1))
            return 0;
        memset(&v1, 0, sizeof(v1));
        v1.version = AGXW_SUBMIT_PRIVATE_VERSION_V1;
        v1.struct_size = (uint32_t)sizeof(v1);
        memcpy(out, &v1, sizeof(v1));
        return sizeof(v1);
    }
    if (version != AGXW_SUBMIT_PRIVATE_VERSION_V5)
        return 0;
    for (i = 0; i < p->segment_count; i++) {
        const struct g17tc_segment *s = &p->segment[i];
        if (n != 0 && ranges[n - 1].gpu_va + ranges[n - 1].length == s->va) {
            ranges[n - 1].length += s->map_bytes;
            continue;
        }
        if (n != 0 && s->va < ranges[n - 1].gpu_va + ranges[n - 1].length)
            return 0; /* not canonical: the plan is sorted, so this is a bug */
        ranges[n].gpu_va = s->va;
        ranges[n].length = s->map_bytes;
        n++;
    }
    if (n == 0 || n > AGXW_MAX_READ_RANGES_PER_SUBMIT)
        return 0;
    bytes = sizeof(struct agxw_submit_private_v5) + 2u * (size_t)n * sizeof(ranges[0]);
    if (capacity < bytes)
        return 0;
    {
        struct agxw_submit_private_v5 v5;
        memset(&v5, 0, sizeof(v5));
        v5.base.version = AGXW_SUBMIT_PRIVATE_VERSION_V5;
        v5.base.struct_size = (uint32_t)sizeof(v5);
        v5.base.in_sync_count = 0;
        v5.base.out_sync_count = 0;
        v5.base.result_allocation = 0;
        /* No WRITE_SET_COMPLETE: the stream carries no attachment records, so
         * claiming a complete GPU write set would be false. */
        v5.base.flags = AGXW_SUBMIT_READ_SET_COMPLETE | AGXW_SUBMIT_CLEAN_SET_COMPLETE |
                        AGXW_SUBMIT_HOST_WRITES_RELEASED;
        v5.read_range_count = n;
        v5.clean_range_count = n;
        memcpy(out, &v5, sizeof(v5));
        memcpy(out + sizeof(v5), ranges, (size_t)n * sizeof(ranges[0]));
        memcpy(out + sizeof(v5) + (size_t)n * sizeof(ranges[0]), ranges, (size_t)n * sizeof(ranges[0]));
    }
    if (range_count != NULL)
        *range_count = n;
    return bytes;
}

void g17tc_alloc_private(uint64_t alloc_bytes, struct agxw_alloc_private *out)
{
    memset(out, 0, sizeof(*out));
    out->version = AGXW_ALLOC_PRIVATE_VERSION;
    out->struct_size = (uint32_t)sizeof(*out);
    out->size = alloc_bytes;
    out->flags = 0; /* write-combined, CPU-visible, not shareable */
    out->align_log2 = G17TC_ALLOC_ALIGN_LOG2;
    out->reserved = 0;
}

void g17tc_context_private(uint64_t usc_base, struct agxw_context_private *out)
{
    memset(out, 0, sizeof(*out));
    out->version = AGXW_CONTEXT_PRIVATE_VERSION;
    out->struct_size = (uint32_t)sizeof(*out);
    out->priority = AGXW_PRIORITY_MEDIUM; /* m5-drm-render.c queue priority */
    out->flags = 0;
    out->usc_exec_base = usc_base;
}

void g17tc_segment_protection(const struct g17tc_segment *s, int ro_as_rw, int no_exec,
                              uint64_t *protection, uint64_t *driver_protection)
{
    uint64_t prot = 0, drv = 0;
    if (s->flags == AGXW_G17_BUNDLE_RW || ro_as_rw)
        prot |= UINT64_C(1) << 0; /* Write */
    if (s->exec && !no_exec) {
        prot |= UINT64_C(1) << 1; /* Execute */
        drv |= AGXW_VAPROT_USC;
    }
    *protection = prot;
    *driver_protection = drv;
}

void g17tc_digest_page(struct g17tc_sha256 *s, uint64_t va, uint32_t flags, const uint8_t *page)
{
    uint8_t head[12];
    unsigned i;
    for (i = 0; i < 8; i++)
        head[i] = (uint8_t)(va >> (8 * i));
    for (i = 0; i < 4; i++)
        head[8 + i] = (uint8_t)(flags >> (8 * i));
    g17tc_sha256_update(s, head, sizeof(head));
    g17tc_sha256_update(s, page, (size_t)G17TC_PAGE);
}

void g17tc_classify_output(const uint8_t *rgba, struct g17tc_output_class *o)
{
    uint32_t i;
    o->bytes_a5 = 0;
    o->pixels_a5 = 0;
    for (i = 0; i < AGXW_G17_TRIANGLE_BYTES; i += 4) {
        uint32_t k = (uint32_t)(rgba[i] == 0xa5u) + (uint32_t)(rgba[i + 1] == 0xa5u) +
                     (uint32_t)(rgba[i + 2] == 0xa5u) + (uint32_t)(rgba[i + 3] == 0xa5u);
        o->bytes_a5 += k;
        o->pixels_a5 += (uint32_t)(k == 4u);
    }
    o->name = o->bytes_a5 == AGXW_G17_TRIANGLE_BYTES ? "untouched"
              : o->pixels_a5 != 0u                   ? "partial"
                                                     : "written";
}

/* ------------------------------------------------------------ arguments */

int g17tc_parse_u64_w(const uint16_t *s, uint64_t *out)
{
    uint64_t v = 0;
    int base = 10, digits = 0;
    if (s == NULL)
        return -1;
    if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X'))
        base = 16, s += 2;
    for (; *s; s++) {
        unsigned d;
        if (*s >= '0' && *s <= '9')
            d = (unsigned)(*s - '0');
        else if (base == 16 && *s >= 'a' && *s <= 'f')
            d = (unsigned)(*s - 'a' + 10);
        else if (base == 16 && *s >= 'A' && *s <= 'F')
            d = (unsigned)(*s - 'A' + 10);
        else
            return -1;
        if (v > (UINT64_MAX - d) / (uint64_t)base)
            return -1;
        v = v * (uint64_t)base + d;
        digits++;
    }
    if (digits == 0)
        return -1;
    *out = v;
    return 0;
}

int g17tc_parse_repeat(const uint16_t *s, uint32_t *out)
{
    uint64_t v;
    /* bounds on the 64-bit value: 2^32 + 1 must not truncate to 1 */
    if (g17tc_parse_u64_w(s, &v) != 0 || v < G17TC_REPEAT_MIN || v > G17TC_REPEAT_MAX)
        return -1;
    *out = (uint32_t)v;
    return 0;
}

/* --------------------------------------------------------------- repeat */

static const char *const k_wait_name[4] = {"not_reached", "signalled", "timeout", "error"};

static const char *const k_verdict_name[G17TC_GEN_VERDICTS] = {
    "pass",         "refill_not_a5", "fence_value_reused", "submit_failed",     "device_error",
    "timeout",      "wait_error",    "fence_value_low",    "fence_value_ahead", "no_image",
    "untouched",    "partial",       "oracle_fail",        "not_bit_exact"};

static const char *const k_verdict_reason[G17TC_GEN_VERDICTS] = {
    "pass",
    "repeat: output pages do not hold 0xa5 after the refill; generation not submitted",
    "repeat: fence already at or past this generation's value before submit (value reuse)",
    "repeat: D3DKMTSubmitCommand or the GPU signal failed",
    "repeat: fence value is all ones (device error)",
    "repeat: completion fence did not signal within the bound",
    "repeat: completion wait failed",
    "repeat: event fired but the fence is below this generation's value",
    "repeat: fence is above any value this client signalled",
    "repeat: read-back failed",
    "repeat: completion signalled but output untouched (all 0xa5)",
    "repeat: output partially written (some pixels still a5a5a5a5)",
    "repeat: output fails the triangle oracle",
    "repeat: oracle passed but SHA-256 differs from the Linux output"};

const char *g17tc_wait_result_name(uint32_t w)
{
    return w < 4u ? k_wait_name[w] : "invalid";
}

const char *g17tc_gen_verdict_name(uint32_t v)
{
    return v < G17TC_GEN_VERDICTS ? k_verdict_name[v] : "invalid";
}

const char *g17tc_gen_reason(uint32_t v)
{
    return v < G17TC_GEN_VERDICTS ? k_verdict_reason[v] : "repeat: invalid verdict";
}

int g17tc_gen_exit_code(uint32_t v)
{
    switch (v) {
    case G17TC_GEN_PASS:
        return G17TC_EXIT_PASS;
    case G17TC_GEN_REFILL:
        return G17TC_EXIT_MEMORY; /* as the first run's output pre-check */
    case G17TC_GEN_SUBMIT:
        return G17TC_EXIT_SUBMIT;
    case G17TC_GEN_TIMEOUT:
        return G17TC_EXIT_TIMEOUT;
    case G17TC_GEN_FENCE_REUSED:
    case G17TC_GEN_DEVICE_ERROR:
    case G17TC_GEN_WAIT_ERROR:
    case G17TC_GEN_FENCE_LOW:
    case G17TC_GEN_FENCE_AHEAD:
        return G17TC_EXIT_WAIT;
    case G17TC_GEN_NOT_BIT_EXACT:
        return G17TC_EXIT_NOT_BIT_EXACT;
    default: /* no image, untouched, partial, oracle */
        return G17TC_EXIT_OUTPUT;
    }
}

uint32_t g17tc_gen_presubmit_verdict(const struct g17tc_gen *g)
{
    if (g->refill_bytes_a5 != AGXW_G17_TRIANGLE_BYTES)
        return G17TC_GEN_REFILL;
    if (g->fence_visible && g->fence_before == UINT64_MAX)
        return G17TC_GEN_DEVICE_ERROR;
    if (g->fence_visible && g->fence_before >= g->signal_value)
        return G17TC_GEN_FENCE_REUSED;
    return G17TC_GEN_PASS;
}

uint32_t g17tc_gen_judge(const struct g17tc_gen *g)
{
    uint32_t v = g17tc_gen_presubmit_verdict(g);
    if (v != G17TC_GEN_PASS)
        return v;
    if (!g->submitted)
        return G17TC_GEN_SUBMIT;
    /* before the wait result: a removed device satisfies every wait */
    if (g->fence_visible && g->fence_after == UINT64_MAX)
        return G17TC_GEN_DEVICE_ERROR;
    if (g->wait == G17TC_WAIT_TIMEOUT)
        return G17TC_GEN_TIMEOUT;
    if (g->wait != G17TC_WAIT_SIGNALLED)
        return G17TC_GEN_WAIT_ERROR;
    if (g->fence_visible && g->fence_after < g->signal_value)
        return G17TC_GEN_FENCE_LOW;
    if (g->fence_visible && g->fence_after > g->signal_value)
        return G17TC_GEN_FENCE_AHEAD;
    if (!g->have_image)
        return G17TC_GEN_NO_IMAGE;
    if (g->output.bytes_a5 == AGXW_G17_TRIANGLE_BYTES)
        return G17TC_GEN_UNTOUCHED;
    if (g->output.pixels_a5 != 0u)
        return G17TC_GEN_PARTIAL;
    if (!g->oracle.passed)
        return G17TC_GEN_ORACLE;
    if (!g->matches_linux)
        return G17TC_GEN_NOT_BIT_EXACT;
    return G17TC_GEN_PASS;
}

void g17tc_repeat_init(struct g17tc_repeat *r, uint32_t requested)
{
    memset(r, 0, sizeof(*r));
    if (requested >= G17TC_REPEAT_MIN && requested <= G17TC_REPEAT_MAX)
        r->requested = requested;
}

struct g17tc_gen *g17tc_repeat_next(struct g17tc_repeat *r)
{
    struct g17tc_gen *g;
    if (r->first_failed != 0u || r->completed >= r->requested)
        return NULL;
    g = &r->gen[r->completed];
    g->gen = r->completed + 1u;
    g->signal_value = (uint64_t)r->completed + 1u;
    return g;
}

uint32_t g17tc_repeat_commit(struct g17tc_repeat *r)
{
    struct g17tc_gen *g;
    if (r->first_failed != 0u || r->completed >= r->requested)
        return G17TC_GEN_VERDICTS;
    g = &r->gen[r->completed];
    if (g->gen != r->completed + 1u)
        return G17TC_GEN_VERDICTS; /* g17tc_repeat_next was not called */
    g->verdict = g17tc_gen_judge(g);
    r->completed++;
    if (g->verdict == G17TC_GEN_PASS)
        r->passed++;
    else
        r->first_failed = g->gen;
    return g->verdict;
}

int g17tc_repeat_passed(const struct g17tc_repeat *r)
{
    return r->requested != 0u && r->first_failed == 0u && r->completed == r->requested &&
           r->passed == r->requested;
}

void g17tc_advisory_eval(const struct g17tc_plan *p, const uint8_t *private_data,
                         uint32_t private_size, int ro_as_rw, int no_exec,
                         struct g17tc_advisory *out)
{
    struct agxw_context_private ctx;
    const struct agxw_hardware_profile *j813 = agxw_profile_lookup(AGXW_PROFILE_J813);
    uint32_t i;

    memset(out, 0, sizeof(*out));
    g17tc_context_private(p->usc_base, &ctx);
    /* AppleAgxWddmContext.c passes a zero USC window. */
    out->context_private = agxw_context_private_validate(&ctx, (uint32_t)sizeof(ctx), 0u, 0u);
    out->submit_private =
        agxw_submit_private_validate((const struct agxw_submit_private *)(const void *)private_data,
                                     private_size);
    for (i = 0; i < p->segment_count; i++) {
        const struct g17tc_segment *s = &p->segment[i];
        uint64_t prot, drv;
        g17tc_segment_protection(s, ro_as_rw, no_exec, &prot, &drv);
        if (agxw_va_protection_validate(drv, s->va, s->map_bytes, 1) != 0)
            out->va_protection_fail++;
        if (!agxw_profile_user_range(j813, s->va, s->map_bytes))
            out->segments_not_j813_user++;
        if (!agxw_va_range_is_user(s->va, s->map_bytes))
            out->segments_not_g14_user++;
    }
    out->dma_j813_user = agxw_profile_user_range(j813, p->dma_va, G17TC_WDDM_GRANULE);
}

/* ---------------------------------------------------------------- JSON */

size_t g17tc_strlen(const char *s)
{
    size_t n = 0;
    while (s[n] != 0)
        n++;
    return n;
}

static void put(struct g17tc_json *j, const char *s, size_t n)
{
    if (j->len + n + 1u > j->cap) {
        j->overflow = 1;
        return;
    }
    memcpy(j->buf + j->len, s, n);
    j->len += n;
}

static void putc_(struct g17tc_json *j, char c)
{
    put(j, &c, 1);
}

static void put_escaped(struct g17tc_json *j, const char *s, size_t n)
{
    static const char hex[] = "0123456789abcdef";
    size_t i;
    putc_(j, '"');
    for (i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c == '"' || c == '\\') {
            putc_(j, '\\');
            putc_(j, (char)c);
        } else if (c < 0x20u) {
            char e[6] = {'\\', 'u', '0', '0', hex[c >> 4], hex[c & 15u]};
            put(j, e, sizeof(e));
        } else {
            putc_(j, (char)c);
        }
    }
    putc_(j, '"');
}

static void element(struct g17tc_json *j, const char *key)
{
    if (j->depth != 0) {
        if (!j->first[j->depth])
            putc_(j, ',');
        j->first[j->depth] = 0;
    }
    if (key != NULL) {
        put_escaped(j, key, g17tc_strlen(key));
        putc_(j, ':');
    }
}

void g17tc_json_init(struct g17tc_json *j, char *buf, size_t cap)
{
    memset(j, 0, sizeof(*j));
    j->buf = buf;
    j->cap = cap;
}

static void open_(struct g17tc_json *j, const char *key, char c)
{
    element(j, key);
    putc_(j, c);
    if (j->depth + 1u >= sizeof(j->first)) {
        j->overflow = 1;
        return;
    }
    j->depth++;
    j->first[j->depth] = 1;
}

static void close_(struct g17tc_json *j, char c)
{
    if (j->depth != 0)
        j->depth--;
    putc_(j, c);
}

void g17tc_json_obj_begin(struct g17tc_json *j, const char *key) { open_(j, key, '{'); }
void g17tc_json_obj_end(struct g17tc_json *j) { close_(j, '}'); }
void g17tc_json_arr_begin(struct g17tc_json *j, const char *key) { open_(j, key, '['); }
void g17tc_json_arr_end(struct g17tc_json *j) { close_(j, ']'); }

void g17tc_json_strn(struct g17tc_json *j, const char *key, const char *v, size_t n)
{
    element(j, key);
    put_escaped(j, v, n);
}

void g17tc_json_str(struct g17tc_json *j, const char *key, const char *v)
{
    if (v == NULL) {
        g17tc_json_null(j, key);
        return;
    }
    g17tc_json_strn(j, key, v, g17tc_strlen(v));
}

static void put_u64(struct g17tc_json *j, uint64_t v)
{
    char t[20];
    int n = 0;
    do {
        t[n++] = (char)('0' + (int)(v % 10u));
        v /= 10u;
    } while (v != 0);
    while (n > 0)
        putc_(j, t[--n]);
}

void g17tc_json_u64(struct g17tc_json *j, const char *key, uint64_t v)
{
    element(j, key);
    put_u64(j, v);
}

void g17tc_json_i64(struct g17tc_json *j, const char *key, int64_t v)
{
    element(j, key);
    if (v < 0) {
        putc_(j, '-');
        put_u64(j, (uint64_t)(-(v + 1)) + 1u);
    } else {
        put_u64(j, (uint64_t)v);
    }
}

static void put_hex(struct g17tc_json *j, uint64_t v, int min_digits)
{
    static const char hex[] = "0123456789abcdef";
    int i, started = 0;
    put(j, "\"0x", 3);
    for (i = 15; i >= 0; i--) {
        unsigned d = (unsigned)(v >> (4 * i)) & 15u;
        if (d != 0 || i < min_digits)
            started = 1;
        if (started)
            putc_(j, hex[d]);
    }
    putc_(j, '"');
}

void g17tc_json_hex(struct g17tc_json *j, const char *key, uint64_t v)
{
    element(j, key);
    put_hex(j, v, 1);
}

void g17tc_json_hex32(struct g17tc_json *j, const char *key, uint32_t v)
{
    element(j, key);
    put_hex(j, v, 8);
}

void g17tc_json_bool(struct g17tc_json *j, const char *key, int v)
{
    element(j, key);
    if (v)
        put(j, "true", 4);
    else
        put(j, "false", 5);
}

void g17tc_json_null(struct g17tc_json *j, const char *key)
{
    element(j, key);
    put(j, "null", 4);
}

void g17tc_hex_digest(const uint8_t d[32], char out[65])
{
    static const char hex[] = "0123456789abcdef";
    unsigned i;
    for (i = 0; i < 32; i++) {
        out[2 * i] = hex[d[i] >> 4];
        out[2 * i + 1] = hex[d[i] & 15u];
    }
    out[64] = 0;
}

void g17tc_json_digest(struct g17tc_json *j, const char *key, const uint8_t d[32])
{
    char t[65];
    g17tc_hex_digest(d, t);
    g17tc_json_strn(j, key, t, 64);
}

void g17tc_json_raw(struct g17tc_json *j, const char *key, const char *raw, size_t n)
{
    element(j, key);
    put(j, raw, n);
}

int g17tc_json_finish(struct g17tc_json *j)
{
    if (j->len < j->cap)
        j->buf[j->len] = 0;
    return j->overflow ? -1 : 0;
}

void g17tc_gen_json(struct g17tc_json *j, const struct g17tc_gen *g)
{
    static const char *const image_keys[] = {"classification", "bytes_a5", "pixels_a5", "foreground",
                                             "background", "unexpected", "wrong", "oracle_passed",
                                             "sha256"};
    char sha[65];
    unsigned i;

    g17tc_json_u64(j, "gen", g->gen);
    g17tc_json_str(j, "verdict", g17tc_gen_verdict_name(g->verdict));
    g17tc_json_u64(j, "signal_value", g->signal_value);
    if (g->fence_visible)
        g17tc_json_u64(j, "fence_value_before_submit", g->fence_before);
    else
        g17tc_json_null(j, "fence_value_before_submit");
    g17tc_json_str(j, "wait", g17tc_wait_result_name(g->wait));
    g17tc_json_u64(j, "wait_ms", g->wait_ms);
    if (g->fence_visible && g->submitted)
        g17tc_json_u64(j, "fence_value_after_wait", g->fence_after);
    else
        g17tc_json_null(j, "fence_value_after_wait");
    g17tc_json_u64(j, "refill_bytes_a5", g->refill_bytes_a5);
    if (g->have_image) {
        g17tc_json_str(j, "classification", g->output.name);
        g17tc_json_u64(j, "bytes_a5", g->output.bytes_a5);
        g17tc_json_u64(j, "pixels_a5", g->output.pixels_a5);
        g17tc_json_u64(j, "foreground", g->oracle.foreground);
        g17tc_json_u64(j, "background", g->oracle.background);
        g17tc_json_u64(j, "unexpected", g->oracle.unexpected);
        g17tc_json_u64(j, "wrong", g->oracle.wrong);
        g17tc_json_bool(j, "oracle_passed", (int)g->oracle.passed);
        g17tc_hex_digest(g->sha256, sha);
        g17tc_json_strn(j, "sha256", sha, 16);
    } else {
        for (i = 0; i < sizeof(image_keys) / sizeof(image_keys[0]); i++)
            g17tc_json_null(j, image_keys[i]);
    }
    g17tc_json_bool(j, "matches_linux", g->have_image && g->matches_linux);
}

void g17tc_repeat_json(struct g17tc_json *j, const char *key, const struct g17tc_repeat *r,
                       const char *fail_image)
{
    uint32_t i;
    g17tc_json_obj_begin(j, key);
    g17tc_json_u64(j, "requested", r->requested);
    g17tc_json_u64(j, "completed", r->completed);
    g17tc_json_u64(j, "passed", r->passed);
    if (r->first_failed != 0u)
        g17tc_json_u64(j, "first_failed_gen", r->first_failed);
    else
        g17tc_json_null(j, "first_failed_gen");
    g17tc_json_str(j, "fail_image", fail_image);
    g17tc_json_arr_begin(j, "generations");
    for (i = 0; i < r->completed && i < G17TC_REPEAT_MAX; i++) {
        g17tc_json_obj_begin(j, NULL);
        g17tc_gen_json(j, &r->gen[i]);
        g17tc_json_obj_end(j);
    }
    g17tc_json_arr_end(j);
    g17tc_json_obj_end(j);
}
