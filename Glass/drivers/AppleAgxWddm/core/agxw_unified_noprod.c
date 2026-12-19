/* SPDX-License-Identifier: MIT */
/*
 * Stage E, section C (integration/j813-unified-display/FULL-NO-PRODUCER-
 * FAILURES.md FP15): the kind of a submit refused in the no-GPU-producer
 * state. Counting only: every kind is refused. Layouts are read as bytes so
 * this file builds without the contract or uapi headers; the KMD ties the
 * offsets to the real structs (km/AppleAgxWddmUnified.c static asserts).
 */
#include <stddef.h>
#include "agxw_unified_admission.h"
#include "agxw_unified_noprod.h"

#define AGXW_UNIFIED_NP_HEADER_BYTES 8u    /* struct ntasi_kmd_uapi_cmd_header */
#define AGXW_UNIFIED_NP_CMD_RENDER 0u      /* NTASI_KMD_UAPI_CMD_RENDER */
#define AGXW_UNIFIED_NP_CMD_COMPUTE 1u     /* NTASI_KMD_UAPI_CMD_COMPUTE */
#define AGXW_UNIFIED_NP_SET_RENDER_RES 5u  /* DRM_ASAHI_SET_RENDER_RESOURCES */
#define AGXW_UNIFIED_NP_SET_COMPUTE_RES 6u /* DRM_ASAHI_SET_COMPUTE_RESOURCES */
#define AGXW_UNIFIED_NP_V6 6u              /* AGXW_SUBMIT_PRIVATE_VERSION_V6 */
#define AGXW_UNIFIED_NP_V6_BYTES 32u       /* struct agxw_submit_private_v6 */
#define AGXW_UNIFIED_NP_V6_WRITE_COUNT 28u /* .primary_write_range_count */

static uint32_t agxw_unified_np_u32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

uint32_t agxw_unified_np_classify(const uint8_t *cmd, uint32_t cmd_bytes, const uint8_t *priv,
                               uint32_t priv_bytes, uint32_t *declares_writes)
{
    uint32_t kind = AGXW_UNIFIED_NP_OTHER;

    /* A header too short to name its type (or none) is "other". */
    if (cmd != NULL && cmd_bytes >= AGXW_UNIFIED_NP_HEADER_BYTES) {
        const uint32_t type = (uint32_t)cmd[0] | ((uint32_t)cmd[1] << 8);

        if (type == AGXW_UNIFIED_NP_CMD_RENDER)
            kind = AGXW_UNIFIED_NP_RENDER;
        else if (type == AGXW_UNIFIED_NP_CMD_COMPUTE)
            kind = AGXW_UNIFIED_NP_COMPUTE;
        else if (type == AGXW_UNIFIED_NP_SET_RENDER_RES) {
            const uint32_t res_size = (uint32_t)cmd[2] | ((uint32_t)cmd[3] << 8);
            const uint32_t next_off = AGXW_UNIFIED_NP_HEADER_BYTES + res_size;
            if (next_off >= AGXW_UNIFIED_NP_HEADER_BYTES &&
                next_off + AGXW_UNIFIED_NP_HEADER_BYTES <= cmd_bytes) {
                const uint32_t next_type =
                    (uint32_t)cmd[next_off] | ((uint32_t)cmd[next_off + 1u] << 8);
                if (next_type == AGXW_UNIFIED_NP_CMD_RENDER)
                    kind = AGXW_UNIFIED_NP_RENDER;
            }
        }
        else if (type == AGXW_UNIFIED_NP_SET_COMPUTE_RES) {
            const uint32_t res_size = (uint32_t)cmd[2] | ((uint32_t)cmd[3] << 8);
            const uint32_t next_off = AGXW_UNIFIED_NP_HEADER_BYTES + res_size;
            if (next_off >= AGXW_UNIFIED_NP_HEADER_BYTES &&
                next_off + AGXW_UNIFIED_NP_HEADER_BYTES <= cmd_bytes) {
                const uint32_t next_type =
                    (uint32_t)cmd[next_off] | ((uint32_t)cmd[next_off + 1u] << 8);
                if (next_type == AGXW_UNIFIED_NP_CMD_COMPUTE)
                    kind = AGXW_UNIFIED_NP_COMPUTE;
            }
        }
    }
    /* A v6 private that names at least one primary-write range declares GPU
     * writes, whatever its command (counted besides the command's kind). */
    if (declares_writes != NULL)
        *declares_writes = priv != NULL && priv_bytes >= AGXW_UNIFIED_NP_V6_BYTES &&
                                   agxw_unified_np_u32(priv) == AGXW_UNIFIED_NP_V6 &&
                                   agxw_unified_np_u32(priv + AGXW_UNIFIED_NP_V6_WRITE_COUNT) != 0u
                               ? 1u
                               : 0u;
    return kind;
}

/* Linked by the GPU-lease admission: without this file the KMD does not link,
 * so the no-producer state can never be admitted without its gate. */
uint32_t agxw_unified_np_gate_version(void)
{
    return AGXW_UNIFIED_NP_GATE_VERSION;
}
