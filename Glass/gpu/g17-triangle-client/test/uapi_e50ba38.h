/* SPDX-License-Identifier: MIT */
#ifndef G17TC_UAPI_E50BA38_H
#define G17TC_UAPI_E50BA38_H
#include <stddef.h>
#include <stdint.h>

struct g17tc_uapi_offset {
    const char *name;
    size_t offset;
};

int g17tc_linux_uapi_available(void);
/* cmd_header + cmd_render as m5-drm-render.c builds them; returns bytes. */
size_t g17tc_linux_uapi_command(uint8_t *out, size_t capacity, size_t *render_size);
const struct g17tc_uapi_offset *g17tc_linux_uapi_offsets(size_t *count);

/* kmt_layout.c: number of compile-time ABI checks, or -1 if the Honeykrisp
 * header was unavailable. */
int g17tc_kmt_layout_checks(void);

#endif
