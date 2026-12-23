/* SPDX-License-Identifier: MIT */
/*
 * Third, independent encoding of the triangle command: the Linux UAPI
 * header (asahi_drm.h, supplied externally at build time, never committed)
 * filled with relocation = 0 (--native-va), matching the captured bundle.
 *
 * Built only when the header is available; otherwise G17TC_NO_LINUX_UAPI is
 * defined and the host test records the check as skipped.
 */
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "uapi_e50ba38.h"

#ifndef G17TC_NO_LINUX_UAPI
#include "asahi_drm.h"

#define SOURCE_BASE UINT64_C(0x1000000000)
#define USC_BASE UINT64_C(0x10000000000)
#define VDM (SOURCE_BASE + 0x18000)
#define relocation UINT64_C(0)

struct m5_command {
    struct drm_asahi_cmd_header header;
    struct drm_asahi_cmd_render render;
};

/* Static storage: padding is zero, unlike an automatic initializer. */
static const struct m5_command command = {
    .header = {.cmd_type = DRM_ASAHI_CMD_RENDER, .size = sizeof(struct drm_asahi_cmd_render),
               .vdm_barrier = UINT16_MAX, .cdm_barrier = UINT16_MAX},
    .render =
        {
            .flags = DRM_ASAHI_RENDER_PROCESS_EMPTY_TILES | DRM_ASAHI_RENDER_RSRC_SPEC_HI,
            .vdm_ctrl_stream_base = VDM + relocation,
            .isp_scissor_base = USC_BASE + 0x180000,
            .isp_dbias_base = USC_BASE + 0x2d8000,
            .ppp_multisamplectl = 0x88,
            .ppp_ctrl = 0x202,
            .width_px = 256,
            .height_px = 256,
            .layers = 1,
            .utile_width_px = 32,
            .utile_height_px = 32,
            .samples = 1,
            .sample_size_B = 0,
            .isp_merge_upper_x = 0x3bddb3d9,
            .isp_merge_upper_y = 0x3bddb3d9,
            .bg = {.usc = 0x170200, .rsrc_spec = 0x40},
            .eot = {.usc = 0x170400},
            .partial_bg = {.usc = 0x170000, .rsrc_spec = 0x40},
            .partial_eot = {.usc = 0x170400},
            .isp_bgobjdepth = 0x3f800000,
            .bg_rsrc_spec_hi = 0xffff8000,
            .bg_partial_rsrc_spec_hi = 0xffff8000,
        },
};
_Static_assert(sizeof(command) == sizeof(command.header) + sizeof(command.render), "packed UAPI record");

#define OFF(field) {#field, offsetof(struct drm_asahi_cmd_render, field)}
static const struct g17tc_uapi_offset linux_offsets[] = {
    OFF(flags), OFF(isp_zls_pixels), OFF(vdm_ctrl_stream_base), OFF(vertex_helper),
    OFF(fragment_helper), OFF(isp_scissor_base), OFF(isp_dbias_base), OFF(isp_oclqry_base),
    OFF(depth), OFF(stencil), OFF(zls_ctrl), OFF(ppp_multisamplectl), OFF(sampler_heap),
    OFF(ppp_ctrl), OFF(width_px), OFF(height_px), OFF(layers), OFF(sampler_count),
    OFF(utile_width_px), OFF(utile_height_px), OFF(samples), OFF(sample_size_B),
    OFF(isp_merge_upper_x), OFF(isp_merge_upper_y), OFF(bg), OFF(eot), OFF(partial_bg),
    OFF(partial_eot), OFF(isp_bgobjdepth), OFF(isp_bgobjvals), OFF(ts_vtx), OFF(ts_frag),
    OFF(bg_eot_rsrc_spec_hi), OFF(bg_eot_partial_rsrc_spec_hi), OFF(bg_rsrc_spec_hi),
    OFF(bg_partial_rsrc_spec_hi), OFF(ts_frag_end_copies), OFF(prior_vdm), OFF(prior_cdm),
    OFF(ray_query)};

int g17tc_linux_uapi_available(void)
{
    return 1;
}

size_t g17tc_linux_uapi_command(uint8_t *out, size_t capacity, size_t *render_size)
{
    if (capacity < sizeof(command))
        return 0;
    memcpy(out, &command, sizeof(command));
    *render_size = sizeof(struct drm_asahi_cmd_render);
    return sizeof(command);
}

const struct g17tc_uapi_offset *g17tc_linux_uapi_offsets(size_t *count)
{
    *count = sizeof(linux_offsets) / sizeof(linux_offsets[0]);
    return linux_offsets;
}

#else

int g17tc_linux_uapi_available(void)
{
    return 0;
}

size_t g17tc_linux_uapi_command(uint8_t *out, size_t capacity, size_t *render_size)
{
    (void)out, (void)capacity;
    *render_size = 0;
    return 0;
}

const struct g17tc_uapi_offset *g17tc_linux_uapi_offsets(size_t *count)
{
    *count = 0;
    return NULL;
}

#endif
