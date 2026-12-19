/* SPDX-License-Identifier: MIT */
/* C engine of the differential translator harness. Reads the case file written
 * by run.py, runs the production C translator (core/agxw_agx3_translate.c) and
 * prints `<id> <status> <hex>` per case in the same format as reference.rs. It
 * also checks a C-only property: on refusal every output still holds its
 * pre-call contents (CVIOLATION otherwise).
 *
 * Built with -DAGXW_TRANSLATE_JOB it is instead the job-shim: it includes the
 * triangle_command, full_program(), triangle_parameters() and translate()
 * that run.py extracted from core/agxw_agx3_job.c (stub fail()/covers()) and
 * prints their inputs and outputs. */
#include "agxw_agx3_render.h"
#include "agxw_agx3_translate.h"
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- Byte output and the parameter/controls layouts (shared by both modes) ---- */

#define OUT_MAX 0x10000

static uint8_t h_out[OUT_MAX];
static size_t h_out_len;

static void h_put(uint64_t v, unsigned width)
{
    for (unsigned i = 0; i < width; i++)
        if (h_out_len < OUT_MAX)
            h_out[h_out_len++] = (uint8_t)(v >> (8u * i));
}

static void h_print_hex(FILE *f, const uint8_t *b, size_t n)
{
    if (n == 0)
        fputc('-', f);
    for (size_t i = 0; i < n; i++)
        fprintf(f, "%02x", b[i]);
}

#define PARAM_FIELDS(X)                                                                          \
    X(width, 4) X(height, 4) X(context_base, 8) X(context_generation, 1) X(tilemap, 8)         \
    X(layermeta, 8) X(heapmeta, 8) X(tpc, 8) X(tpc_size, 8) X(deflake_1, 8) X(deflake_2, 8)    \
    X(deflake_3, 8) X(encoder, 8) X(ta_status, 8) X(fragment_status, 8)                         \
    X(store_pipeline_bind, 8) X(store_pipeline, 8) X(load_pipeline_bind, 8) X(load_pipeline, 8) \
    X(partial_store_pipeline_bind, 8) X(partial_store_pipeline, 8)                              \
    X(partial_load_pipeline_bind, 8) X(partial_load_pipeline, 8) X(scissor_array, 8)            \
    X(depth_bias_array, 8) X(aux_fb, 8) X(occlusion_query_base, 8) X(depth_buffer, 8)           \
    X(stencil_buffer, 8) X(depth_aux_buffer, 8) X(stencil_aux_buffer, 8) X(depth_stride, 8)     \
    X(stencil_stride, 8) X(depth_aux_stride, 8) X(stencil_aux_stride, 8)                        \
    X(depth_clear_value_bits, 4) X(stencil_clear_value, 4) X(depth_flags, 8)                    \
    X(partial_depth_flags, 8) X(depth_dimensions, 8) X(merge_upper_x_bits, 4)                   \
    X(merge_upper_y_bits, 4) X(layers, 2) X(utile_width, 1) X(utile_height, 1)                  \
    X(utile_config, 8) X(multisample_control, 8) X(ppp_control, 8) X(tib_blocks, 8)            \
    X(tile_config, 8) X(aux_fb_flags, 8) X(aux_fb_page_count, 8) X(cycle, 8)                    \
    X(record_index, 8) X(lifecycle, 8) X(fragment_lifecycle, 8) X(sampler_array, 8)             \
    X(sampler_count, 4) X(process_empty_tiles, 1) X(ta_timestamp_start, 8)                      \
    X(ta_timestamp_end, 8) X(fragment_timestamp_start, 8) X(fragment_timestamp_end, 8)          \
    X(absolute_pointers, 1) X(bg_resource_prefix, 8) X(native_pm_bytes, 1)                      \
    X(ta_hardware_buffer_id, 4) X(usc_flist_hardware_buffer_id, 4) X(native_ta_registers, 4)   \
    X(gpc_perf_state_map, 4) X(gpc_perf_state_map_low, 4) X(gpc_perf_state_control, 4)         \
    X(parameter_buffer, 8)

#define PARAM_ASSERT(name, w)                                                                    \
    _Static_assert(sizeof(((struct agxw_g17_render_parameters *)0)->name) == (w), #name);
PARAM_FIELDS(PARAM_ASSERT)

struct h_field
{
    size_t offset;
    unsigned width;
};

#define PARAM_ENTRY(name, w) {offsetof(struct agxw_g17_render_parameters, name), (w)},
static const struct h_field h_param_fields[] = {PARAM_FIELDS(PARAM_ENTRY)};
#define PARAM_COUNT (sizeof(h_param_fields) / sizeof(h_param_fields[0]))
_Static_assert(PARAM_COUNT == 73, "73 G17pRenderParameters fields");

static uint64_t h_load(const void *base, size_t offset, unsigned width)
{
    const uint8_t *p = (const uint8_t *)base + offset;
    switch (width)
    {
    case 1: return *p;
    case 2: { uint16_t v; memcpy(&v, p, 2); return v; }
    case 4: { uint32_t v; memcpy(&v, p, 4); return v; }
    default: { uint64_t v; memcpy(&v, p, 8); return v; }
    }
}

static void h_put_params(const struct agxw_g17_render_parameters *p)
{
    for (size_t i = 0; i < PARAM_COUNT; i++)
        h_put(h_load(p, h_param_fields[i].offset, h_param_fields[i].width), h_param_fields[i].width);
}

static void h_put_stage(const struct agxw_g17_stage_controls *s)
{
    h_put(s->resource_flags, 8);
    h_put(s->resource_control, 8);
    h_put(s->ptc_max, 4);
    h_put(s->work_key, 8);
}

static void h_put_controls(const struct agxw_g17_render_controls *c)
{
    h_put_stage(&c->ta);
    h_put_stage(&c->fragment);
    h_put(c->ta_tile_control, 8);
    h_put(c->ta_dispatch_control, 8);
    h_put(c->fragment_raster_control, 8);
    h_put(c->fragment_tile_flags, 8);
    h_put(c->store_pipeline_2_bind, 8);
    h_put(c->store_pipeline_2, 8);
    h_put(c->partial_store_pipeline_2_bind, 8);
    h_put(c->partial_store_pipeline_2, 8);
    h_put(c->partial_tile_flags, 8);
}

#define CONTROLS_BYTES (2u * 28u + 9u * 8u)

/* ---- Address-space model (the same predicate as reference.rs model_covers) ---- */

#define MAX_REGIONS 256
#define MAX_LOG 256

struct h_region
{
    uint64_t base, size, perm;
};
static struct h_region h_regions[MAX_REGIONS];
static size_t h_region_count;
static struct
{
    uint64_t address, size;
    uint8_t access;
} h_log[MAX_LOG];
static size_t h_log_count;
static int h_logging, h_log_overflow;

static int h_covers(void *context, uint64_t address, uint64_t size, enum agxw_g17_gpu_access access)
{
    uint64_t need = access == AGXW_G17_GPU_READ ? 1u : access == AGXW_G17_GPU_WRITE ? 2u : 3u;
    (void)context;
    if (h_logging)
    {
        if (h_log_count < MAX_LOG)
        {
            h_log[h_log_count].address = address;
            h_log[h_log_count].size = size;
            h_log[h_log_count].access = (uint8_t)access;
            h_log_count++;
        }
        else
            h_log_overflow = 1;
    }
    for (size_t i = 0; i < h_region_count; i++)
    {
        const struct h_region *r = &h_regions[i];
        if ((r->perm & need) == need && address >= r->base && size <= r->size &&
            address - r->base <= r->size - size)
            return 1;
    }
    return 0;
}

static void h_put_log(void)
{
    h_put(h_log_count, 4);
    for (size_t i = 0; i < h_log_count; i++)
    {
        h_put(h_log[i].address, 8);
        h_put(h_log[i].size, 8);
        h_put(h_log[i].access, 1);
    }
    h_log_count = 0;
    h_logging = 0;
}

#ifndef AGXW_TRANSLATE_JOB

/* ---- Case file ---- */

#define MAX_KEYS 32
#define MAX_BYTES 0x4000

struct kv
{
    const char *key;
    const char *value;
    int used;
};

struct tc
{
    struct kv kv[MAX_KEYS];
    size_t n;
    char error[160];
};

static char status[160];

static void bad(struct tc *c, const char *key)
{
    if (!c->error[0])
        snprintf(c->error, sizeof(c->error), "BADCASE:%s", key);
}

static const char *raw(struct tc *c, const char *key)
{
    for (size_t i = 0; i < c->n; i++)
    {
        if (strcmp(c->kv[i].key, key) == 0)
        {
            c->kv[i].used = 1;
            return c->kv[i].value;
        }
    }
    bad(c, key);
    return "-";
}

static int nibble(char ch)
{
    if (ch >= '0' && ch <= '9')
        return ch - '0';
    if (ch >= 'a' && ch <= 'f')
        return ch - 'a' + 10;
    if (ch >= 'A' && ch <= 'F')
        return ch - 'A' + 10;
    return -1;
}

static uint64_t hex_span(struct tc *c, const char *key, const char *s, size_t n)
{
    uint64_t v = 0;
    if (n == 0 || n > 16)
        bad(c, key);
    for (size_t i = 0; i < n; i++)
    {
        int d = nibble(s[i]);
        if (d < 0)
        {
            bad(c, key);
            return 0;
        }
        v = (v << 4) | (uint64_t)d;
    }
    return v;
}

/* `-` is zero bytes. */
static size_t bytes(struct tc *c, const char *key, uint8_t *out, size_t cap)
{
    const char *s = raw(c, key);
    size_t n = strlen(s);
    if (strcmp(s, "-") == 0)
        return 0;
    if (n % 2 != 0 || n / 2 > cap)
    {
        bad(c, key);
        return 0;
    }
    for (size_t i = 0; i < n / 2; i++)
    {
        int hi = nibble(s[2 * i]), lo = nibble(s[2 * i + 1]);
        if (hi < 0 || lo < 0)
        {
            bad(c, key);
            return 0;
        }
        out[i] = (uint8_t)(hi << 4 | lo);
    }
    return n / 2;
}

/* `a:b:c,d:e:f`; `-` is empty. Returns entries. */
static size_t list(struct tc *c, const char *key, size_t fields, uint64_t *out, size_t max)
{
    const char *s = raw(c, key);
    size_t count = 0;
    if (strcmp(s, "-") == 0)
        return 0;
    while (*s)
    {
        for (size_t f = 0; f < fields; f++)
        {
            const char *end = s;
            while (*end && *end != ':' && *end != ',')
                end++;
            if (count >= max)
            {
                bad(c, key);
                return 0;
            }
            out[count * fields + f] = hex_span(c, key, s, (size_t)(end - s));
            if (f + 1 < fields && *end != ':')
                bad(c, key);
            if (f + 1 == fields && *end == ':')
                bad(c, key);
            s = *end ? end + 1 : end;
        }
        count++;
    }
    return count;
}

static void h_store(void *base, size_t offset, unsigned width, uint64_t value)
{
    uint8_t *p = (uint8_t *)base + offset;
    switch (width)
    {
    case 1: *p = (uint8_t)value; break;
    case 2: { uint16_t v = (uint16_t)value; memcpy(p, &v, 2); break; }
    case 4: { uint32_t v = (uint32_t)value; memcpy(p, &v, 4); break; }
    default: memcpy(p, &value, 8); break;
    }
}

static void read_params(struct tc *c, struct agxw_g17_render_parameters *p)
{
    uint8_t b[1024];
    size_t n = bytes(c, "profile", b, sizeof(b)), at = 0;
    memset(p, 0, sizeof(*p));
    for (size_t i = 0; i < PARAM_COUNT; i++)
    {
        unsigned w = h_param_fields[i].width;
        uint64_t v = 0;
        if (at + w > n)
        {
            bad(c, "profile");
            return;
        }
        for (unsigned k = 0; k < w; k++)
            v |= (uint64_t)b[at + k] << (8u * k);
        at += w;
        h_store(p, h_param_fields[i].offset, w, v);
    }
    if (at != n)
        bad(c, "profile");
}

static uint64_t take(const uint8_t *b, size_t *at, unsigned w)
{
    uint64_t v = 0;
    for (unsigned k = 0; k < w; k++)
        v |= (uint64_t)b[*at + k] << (8u * k);
    *at += w;
    return v;
}

static void read_stage(const uint8_t *b, size_t *at, struct agxw_g17_stage_controls *s)
{
    s->resource_flags = take(b, at, 8);
    s->resource_control = take(b, at, 8);
    s->ptc_max = (uint32_t)take(b, at, 4);
    s->work_key = take(b, at, 8);
}

static void read_controls(struct tc *c, struct agxw_g17_render_controls *ctl)
{
    uint8_t b[256];
    size_t n = bytes(c, "controls", b, sizeof(b)), at = 0;
    memset(ctl, 0, sizeof(*ctl));
    if (n != CONTROLS_BYTES)
    {
        bad(c, "controls");
        return;
    }
    read_stage(b, &at, &ctl->ta);
    read_stage(b, &at, &ctl->fragment);
    ctl->ta_tile_control = take(b, &at, 8);
    ctl->ta_dispatch_control = take(b, &at, 8);
    ctl->fragment_raster_control = take(b, &at, 8);
    ctl->fragment_tile_flags = take(b, &at, 8);
    ctl->store_pipeline_2_bind = take(b, &at, 8);
    ctl->store_pipeline_2 = take(b, &at, 8);
    ctl->partial_store_pipeline_2_bind = take(b, &at, 8);
    ctl->partial_store_pipeline_2 = take(b, &at, 8);
    ctl->partial_tile_flags = take(b, &at, 8);
}

static void read_window(struct tc *c, struct agxw_g17_translate_space *space)
{
    uint64_t w[3] = {0, 0, 0};
    if (list(c, "win", 3, w, 1) != 1)
        bad(c, "win");
    space->usc_base = w[0];
    space->user_start = w[1];
    space->user_end = w[2];
}

static void read_space(struct tc *c, struct agxw_g17_translate_space *space, int with_window)
{
    static uint64_t v[MAX_REGIONS * 3];
    size_t n = list(c, "regions", 3, v, MAX_REGIONS);
    for (size_t i = 0; i < n; i++)
    {
        h_regions[i].base = v[3 * i];
        h_regions[i].size = v[3 * i + 1];
        h_regions[i].perm = v[3 * i + 2];
    }
    h_region_count = n;
    h_log_count = 0;
    h_log_overflow = 0;
    h_logging = 1;
    memset(space, 0, sizeof(*space));
    space->covers = h_covers;
    if (with_window)
        read_window(c, space);
}

static const char *variant(int e)
{
    static const char *const names[] = {
        "OK", "HeaderTruncated", "PayloadTruncated", "PayloadTail", "CommandType",
        "AttachmentPayloadSize", "AttachmentCount", "AttachmentFields", "AttachmentBarrier",
        "HardwareCommandCount", "BarrierFuture", "QueueUscAlignment", "QueueUscRange",
        "AddressRange", "AddressAlignment", "FlagsUnknownBits", "FlagsUnsupported", "Dimensions",
        "Layers", "UtileDimensions", "Samples", "TilebufferSize", "SamplerCount", "SamplerPair",
        "HelperProgram", "Add3ProofAttachments", "ProgramOffset", "ZlsFields"};
    if (e >= 0 && (size_t)e < sizeof(names) / sizeof(names[0]))
        return names[e];
    return "UNKNOWN";
}

static void set_status(int e)
{
    if (e == 0)
        snprintf(status, sizeof(status), "OK");
    else if (e == AGXW_G17_TRANSLATE_REFERENCE_REFUSED)
        snprintf(status, sizeof(status), "ERR:Reference");
    else if (e == AGXW_G17_TRANSLATE_PRIOR_REFUSED)
        snprintf(status, sizeof(status), "ERR:Prior");
    else if ((e & AGXW_G17_TRANSLATE_DEPTH_REFUSED) != 0)
        snprintf(status, sizeof(status), "ERR:Depth(%s)", variant(e & ~AGXW_G17_TRANSLATE_DEPTH_REFUSED));
    else
        snprintf(status, sizeof(status), "ERR:%s", variant(e));
}

static void violation(const char *what)
{
    snprintf(status, sizeof(status), "CVIOLATION:%s", what);
}

static void put_helper(const struct agxw_g17_uapi_helper *h)
{
    h_put(h->binary, 4);
    h_put(h->config, 4);
    h_put(h->data, 8);
}

static void put_zls(const struct agxw_g17_uapi_zls *z)
{
    h_put(z->base, 8);
    h_put(z->compression_base, 8);
    h_put(z->stride, 4);
    h_put(z->compression_stride, 4);
}

static void put_program(const struct agxw_g17_uapi_program *p)
{
    h_put(p->usc, 4);
    h_put(p->resource_spec, 8);
}

static void put_stamps(const struct agxw_g17_uapi_stamps *t)
{
    h_put(t->start.handle, 4);
    h_put(t->start.offset, 4);
    h_put(t->end.handle, 4);
    h_put(t->end.offset, 4);
}

static void put_command(const struct agxw_g17_render_command *c)
{
    h_put(c->flags, 4);
    h_put(c->depth_dimensions, 4);
    h_put(c->vdm_base, 8);
    put_helper(&c->vertex_helper);
    put_helper(&c->fragment_helper);
    h_put(c->scissor_base, 8);
    h_put(c->depth_bias_base, 8);
    h_put(c->occlusion_query_base, 8);
    put_zls(&c->depth);
    put_zls(&c->stencil);
    h_put(c->zls_control, 8);
    h_put(c->multisample_control, 8);
    h_put(c->sampler_heap, 8);
    h_put(c->ppp_control, 4);
    h_put(c->width, 2);
    h_put(c->height, 2);
    h_put(c->layers, 2);
    h_put(c->sampler_count, 2);
    h_put(c->utile_width, 1);
    h_put(c->utile_height, 1);
    h_put(c->samples, 1);
    h_put(c->sample_size, 1);
    h_put(c->merge_upper_x, 4);
    h_put(c->merge_upper_y, 4);
    put_program(&c->background);
    put_program(&c->end_of_tile);
    put_program(&c->partial_background);
    put_program(&c->partial_end_of_tile);
    h_put(c->depth_clear, 4);
    h_put(c->stencil_clear, 4);
    put_stamps(&c->vertex_timestamps);
    put_stamps(&c->fragment_timestamps);
    h_put(c->prior_vdm, 8);
    h_put(c->prior_cdm, 8);
    for (size_t i = 0; i < 20; i++)
        h_put(c->g18_resources[i], 4);
}

static void put_list(const struct agxw_g17_attachment_list *l)
{
    for (size_t i = 0; i < AGXW_G17_UAPI_MAX_ATTACHMENTS; i++)
    {
        h_put(l->entries[i].address, 8);
        h_put(l->entries[i].size, 8);
    }
    h_put(l->count, 1);
}

static void put_translated(const struct agxw_g17_translated_render *t)
{
    h_put(t->render_order_sequence, 8);
    h_put(t->render_order_has_wait_through, 1);
    h_put(t->render_order_wait_through, 8);
    h_put(t->render_barrier, 2);
    h_put(t->compute_barrier, 2);
    h_put(t->has_compute_wait_through, 1);
    h_put(t->compute_wait_through, 8);
    h_put(t->flags, 4);
    h_put(t->vdm_base, 8);
    h_put_params(&t->parameters);
    put_list(&t->vertex_attachments);
    put_list(&t->fragment_attachments);
    put_stamps(&t->vertex_timestamps);
    put_stamps(&t->fragment_timestamps);
}

static int untouched(const void *p, size_t n)
{
    const uint8_t *b = (const uint8_t *)p;
    for (size_t i = 0; i < n; i++)
        if (b[i] != 0xa5u)
            return 0;
    return 1;
}

/* An attachment key: `-` is absent (NULL list, no SET command). */
struct raw_list
{
    uint8_t b[MAX_BYTES];
    size_t n;
    int present;
};

static void read_raw_list(struct tc *c, const char *key, struct raw_list *r)
{
    r->present = strcmp(raw(c, key), "-") != 0;
    r->n = bytes(c, key, r->b, sizeof(r->b));
}

/* UapiAttachmentList::parse for a present list; returns 0 or a status. */
static int parse_list(const struct raw_list *r, struct agxw_g17_attachment_list *l,
                      const struct agxw_g17_attachment_list **out)
{
    *out = NULL;
    if (!r->present)
        return 0;
    *out = l;
    return agxw_g17_parse_attachments(r->n ? r->b : NULL, r->n, l);
}

/* Stage 1 (drivers/AppleAgxWddm/FAILURE-MODES-stage1-tib.md, failure mode
 * 12): what agxw_agx3_job.c does with a command, from the translator's output
 * to the graph: apply_owned_state's placements (`own`), the C encoders'
 * TA and fragment records and USC state, and encode_descriptors' /
 * rebuild_frame's overrides for the generation (`ov`), as reference.rs's
 * "job" op does in the unchanged Linux Rust. Output: TA (0x9c0) || fragment
 * (0x2240). */
static void run_job(struct tc *c)
{
    static uint8_t payload[MAX_BYTES], graph[0x8000];
    static struct agxw_g17_attachment_list vl, fl;
    static struct agxw_g17_render_parameters profile, p;
    static struct agxw_g17_render_controls controls, out_controls;
    static struct raw_list va, fa;
    static uint64_t ov[64 * 3];
    const struct agxw_g17_attachment_list *vp = NULL, *fp = NULL;
    struct agxw_g17_translate_space space;
    struct agxw_g17_descriptor_objects objects;
    struct agxw_g17_descriptor_metadata mta, mfa;
    struct agxw_g17_usc_state uta, ufr;
    uint64_t usc[2], own[18], obj[4], mt[5], mf[5], low[2], uk[3];
    size_t n, nov;
    int e;

    /* Every key first: the Rust reads them all before translating. */
    if (list(c, "own", 18, own, 1) != 1 || list(c, "obj", 4, obj, 1) != 1 || list(c, "mt", 5, mt, 1) != 1 ||
        list(c, "mf", 5, mf, 1) != 1 || list(c, "low", 2, low, 1) != 1 || list(c, "usc", 3, uk, 1) != 1)
    {
        bad(c, "job");
        return;
    }
    nov = list(c, "ov", 3, ov, 64);
    n = bytes(c, "payload", payload, sizeof(payload));
    read_raw_list(c, "va", &va);
    read_raw_list(c, "fa", &fa);
    read_params(c, &profile);
    read_controls(c, &controls);
    read_space(c, &space, 1);
    if ((e = parse_list(&va, &vl, &vp)) == 0 && (e = parse_list(&fa, &fl, &fp)) == 0)
        e = agxw_g17_translate_render(n ? payload : NULL, n, vp, fp, &space, &profile, &controls, &p,
                                      &out_controls, usc);
    h_log_count = 0;
    h_logging = 0;
    set_status(e);
    if (e != 0)
        return;
    p.context_base = own[0];
    p.tilemap = own[1];
    p.heapmeta = own[2];
    p.tpc = own[3];
    p.deflake_3 = own[4];
    p.deflake_2 = own[5];
    p.deflake_1 = own[6];
    p.ta_status = own[7];
    p.fragment_status = own[8];
    p.aux_fb = own[9];
    p.cycle = own[10];
    p.record_index = own[11];
    p.ta_hardware_buffer_id = (uint32_t)own[12];
    p.usc_flist_hardware_buffer_id = (uint32_t)own[13];
    p.ta_timestamp_start = own[14];
    p.ta_timestamp_end = own[15];
    p.fragment_timestamp_start = own[16];
    p.fragment_timestamp_end = own[17];
    objects.record_a = obj[0], objects.shared = obj[1], objects.record_b = obj[2], objects.zero = obj[3];
    mta.context_id = (uint32_t)mt[0], mta.submission_ordinal = mt[1];
    mta.command_buffer_state_word = (uint32_t)mt[2], mta.ta_hardware_buffer_id = (uint32_t)mt[3];
    mta.submit_sequence = mt[4];
    mfa.context_id = (uint32_t)mf[0], mfa.submission_ordinal = mf[1];
    mfa.command_buffer_state_word = (uint32_t)mf[2], mfa.ta_hardware_buffer_id = (uint32_t)mf[3];
    mfa.submit_sequence = mf[4];
    uta.control = uk[0], uta.required_bytes = usc[0], uta.allocated_bytes = uk[1], uta.statistics = uk[2];
    ufr = uta;
    ufr.required_bytes = usc[1], ufr.statistics = uk[2] + 0x40u;
    memset(graph, 0, sizeof(graph));
    e = agxw_g17_build_ta_descriptor_base(&p, &out_controls, &objects, &mta, low[0], graph,
                                          AGXW_G17_TA_DESCRIPTOR_SIZE);
    if (e == 0)
        e = agxw_g17_build_fragment_descriptor_base(&p, &out_controls, &objects, &mfa, low[1], graph + 0x4000,
                                                    AGXW_G17_FRAGMENT_DESCRIPTOR_SIZE);
    if (e == 0)
        e = agxw_g17_apply_usc_submission_state(graph, 0x4000, graph + 0x4000, 0x4000, &uta, &ufr);
    if (e != 0)
    {
        snprintf(status, sizeof(status), "ERR:Render");
        return;
    }
    for (size_t i = 0; i < nov; i++)
    {
        const uint64_t offset = ov[3 * i], width = ov[3 * i + 1], value = ov[3 * i + 2];
        if (width > 8u || offset + width > sizeof(graph))
        {
            bad(c, "ov");
            return;
        }
        for (uint64_t b = 0; b < width; b++)
            graph[offset + b] = (uint8_t)(value >> (8u * b));
    }
    for (size_t i = 0; i < AGXW_G17_TA_DESCRIPTOR_SIZE; i++)
        h_put(graph[i], 1);
    for (size_t i = 0; i < AGXW_G17_FRAGMENT_DESCRIPTOR_SIZE; i++)
        h_put(graph[0x4000 + i], 1);
}

static void run(const char *op, struct tc *c)
{
    static uint8_t payload[MAX_BYTES];
    static struct agxw_g17_render_command command;
    static struct agxw_g17_attachment_list vl, fl;
    static struct agxw_g17_translated_render translated;
    static struct agxw_g17_render_parameters profile, out_parameters;
    static struct agxw_g17_render_controls controls, out_controls;
    static struct raw_list va, fa;
    const struct agxw_g17_attachment_list *vp = NULL, *fp = NULL;
    struct agxw_g17_translate_space space;
    uint64_t usc[2];
    size_t n;
    int e;

    status[0] = 0;
    if (strcmp(op, "parse") == 0)
    {
        n = bytes(c, "payload", payload, sizeof(payload));
        memset(&command, 0xa5, sizeof(command));
        e = agxw_g17_parse_render_command(n ? payload : NULL, n, &command);
        set_status(e);
        if (e == 0)
            put_command(&command);
        else if (!untouched(&command, sizeof(command)))
            violation("parse_output_written");
    }
    else if (strcmp(op, "barrier") == 0)
    {
        const char *v = raw(c, "vdm"), *d = raw(c, "cdm");
        uint64_t vdm = hex_span(c, "vdm", v, strlen(v)), cdm = hex_span(c, "cdm", d, strlen(d));
        if (vdm > 0xffffu || cdm > 0xffffu)
            bad(c, "barrier");
        set_status(agxw_g17_single_command_barriers((uint16_t)vdm, (uint16_t)cdm));
    }
    else if (strcmp(op, "attachments") == 0)
    {
        n = bytes(c, "raw", payload, sizeof(payload));
        memset(&vl, 0xa5, sizeof(vl));
        e = agxw_g17_parse_attachments(n ? payload : NULL, n, &vl);
        set_status(e);
        if (e == 0)
            put_list(&vl);
        else if (!untouched(&vl, sizeof(vl)))
            violation("attachment_output_written");
    }
    else if (strcmp(op, "window") == 0)
    {
        memset(&space, 0, sizeof(space));
        read_window(c, &space);
        set_status(agxw_g17_queue_usc_window_validate(&space));
    }
    else if (strcmp(op, "translate") == 0)
    {
        n = bytes(c, "payload", payload, sizeof(payload));
        read_raw_list(c, "va", &va);
        read_raw_list(c, "fa", &fa);
        read_params(c, &profile);
        read_space(c, &space, 1);
        memset(&translated, 0xa5, sizeof(translated));
        if ((e = parse_list(&va, &vl, &vp)) == 0 && (e = parse_list(&fa, &fl, &fp)) == 0 &&
            (e = agxw_g17_parse_render_command(n ? payload : NULL, n, &command)) == 0)
            e = agxw_g17_translate_render_command(&command, vp, fp, &space, &profile, &translated);
        set_status(e);
        if (e == 0)
            put_translated(&translated);
        else if (!untouched(&translated, sizeof(translated)))
            violation("translate_output_written");
        h_put_log();
    }
    else if (strcmp(op, "depth") == 0)
    {
        n = bytes(c, "payload", payload, sizeof(payload));
        read_space(c, &space, 0);
        if ((e = agxw_g17_parse_render_command(n ? payload : NULL, n, &command)) == 0)
            e = agxw_g17_validate_m5_reference_depth(&command, &space);
        set_status(e);
        h_put_log();
    }
    else if (strcmp(op, "admit") == 0)
    {
        n = bytes(c, "payload", payload, sizeof(payload));
        if ((e = agxw_g17_parse_render_command(n ? payload : NULL, n, &command)) == 0)
            e = agxw_g17_admit_reference_render(&command);
        set_status(e);
    }
    else if (strcmp(op, "submit") == 0)
    {
        n = bytes(c, "payload", payload, sizeof(payload));
        read_raw_list(c, "va", &va);
        read_raw_list(c, "fa", &fa);
        read_params(c, &profile);
        read_controls(c, &controls);
        read_space(c, &space, 1);
        memset(&out_parameters, 0xa5, sizeof(out_parameters));
        memset(&out_controls, 0xa5, sizeof(out_controls));
        memset(usc, 0xa5, sizeof(usc));
        if ((e = parse_list(&va, &vl, &vp)) == 0 && (e = parse_list(&fa, &fl, &fp)) == 0)
            e = agxw_g17_translate_render(n ? payload : NULL, n, vp, fp, &space, &profile, &controls,
                                          &out_parameters, &out_controls, usc);
        set_status(e);
        if (e == 0)
        {
            h_put_params(&out_parameters);
            h_put_controls(&out_controls);
            h_put(1, 4); /* drm.rs:362 submit_application(.., 1, ..) */
            h_put(usc[0], 8);
            h_put(usc[1], 8);
        }
        else if (!untouched(&out_parameters, sizeof(out_parameters)) ||
                 !untouched(&out_controls, sizeof(out_controls)) || !untouched(usc, sizeof(usc)))
            violation("submit_output_written");
        h_put_log();
    }
    else if (strcmp(op, "job") == 0)
        run_job(c);
    else
        bad(c, op);
    if (h_log_overflow)
        violation("covers_log_overflow");
}

int main(int argc, char **argv)
{
    FILE *in, *out;
    char *text;
    long size;

    if (argc != 3)
    {
        fprintf(stderr, "usage: %s cases.txt results.txt\n", argv[0]);
        return 2;
    }
    in = fopen(argv[1], "rb");
    out = fopen(argv[2], "wb");
    if (!in || !out)
        return 2;
    fseek(in, 0, SEEK_END);
    size = ftell(in);
    fseek(in, 0, SEEK_SET);
    text = (char *)malloc((size_t)size + 1);
    if (!text || fread(text, 1, (size_t)size, in) != (size_t)size)
        return 2;
    text[size] = 0;
    for (char *line = text; *line;)
    {
        char *end = strchr(line, '\n'), *id, *op, *tok;
        static struct tc c;
        if (end)
            *end = 0;
        memset(&c, 0, sizeof(c));
        id = strtok(line, " ");
        op = strtok(NULL, " ");
        while ((tok = strtok(NULL, " ")) != NULL)
        {
            char *eq = strchr(tok, '=');
            if (!eq || c.n >= MAX_KEYS)
            {
                bad(&c, "syntax");
                break;
            }
            *eq = 0;
            c.kv[c.n].key = tok;
            c.kv[c.n].value = eq + 1;
            c.n++;
        }
        h_out_len = 0;
        if (id && op)
        {
            run(op, &c);
            for (size_t i = 0; i < c.n; i++)
                if (!c.kv[i].used)
                    bad(&c, c.kv[i].key);
            if (h_out_len >= OUT_MAX)
                violation("output_overflow");
            if (c.error[0])
            {
                fprintf(out, "%s %s -\n", id, c.error);
            }
            else
            {
                fprintf(out, "%s %s ", id, status);
                h_print_hex(out, h_out, h_out_len);
                fputc('\n', out);
            }
        }
        if (!end)
            break;
        line = end + 1;
    }
    fclose(out);
    free(text);
    return 0;
}

#else /* AGXW_TRANSLATE_JOB: the agxw_agx3_job.c translate() shim */

#include "agxw_agx3_job.h"
#include "agxw_agx3_uapi.h"

static int fail(struct agxw_g17_job *j, int status_code, uint64_t detail)
{
    (void)j;
    (void)detail;
    return status_code;
}

/* Every page is mapped: the triangle's addresses are the queue's own. */
static int covers(struct agxw_g17_job *j, uint64_t va, uint64_t size, int write)
{
    (void)j;
    return h_covers(NULL, va, size, write ? AGXW_G17_GPU_WRITE : AGXW_G17_GPU_READ) || 1;
}

#include "job_triangle.inc"

int main(int argc, char **argv)
{
    static struct agxw_g17_job job;
    static struct agxw_g17_render_parameters profile;
    static struct agxw_g17_render_controls profile_controls;
    FILE *out;
    int rc;

    if (argc != 2 || (out = fopen(argv[1], "wb")) == NULL)
        return 2;
    triangle_parameters(&profile, &profile_controls);
    memset(&job, 0, sizeof(job));
    h_logging = 1;
    rc = translate(&job, &triangle_command);
    fprintf(out, "command ");
    h_print_hex(out, (const uint8_t *)&triangle_command, sizeof(triangle_command));
    fprintf(out, "\nprofile ");
    h_out_len = 0;
    h_put_params(&profile);
    h_print_hex(out, h_out, h_out_len);
    fprintf(out, "\ncontrols ");
    h_out_len = 0;
    h_put_controls(&profile_controls);
    h_print_hex(out, h_out, h_out_len);
    fprintf(out, "\nstatus %d\nparameters ", rc);
    h_out_len = 0;
    h_put_params(&job.parameters);
    h_print_hex(out, h_out, h_out_len);
    fprintf(out, "\nout_controls ");
    h_out_len = 0;
    h_put_controls(&job.controls);
    h_print_hex(out, h_out, h_out_len);
    fprintf(out, "\nusc ");
    h_out_len = 0;
    h_put(job.usc_required[0], 8);
    h_put(job.usc_required[1], 8);
    h_print_hex(out, h_out, h_out_len);
    fprintf(out, "\ncovers ");
    h_out_len = 0;
    h_put_log();
    h_print_hex(out, h_out, h_out_len);
    fprintf(out, "\n");
    fclose(out);
    return 0;
}

#endif
