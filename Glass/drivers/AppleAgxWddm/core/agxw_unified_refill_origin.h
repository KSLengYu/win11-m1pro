/* SPDX-License-Identifier: MIT */
#ifndef AGXW_UNIFIED_REFILL_ORIGIN_H
#define AGXW_UNIFIED_REFILL_ORIGIN_H
/*
 * 0.20.3.0 origin counter (design r2 A7 and E; the layout is the
 * coordinator's ruling of 2026-11-19, design errata 2 item 3): where the
 * copied snapshot refills came from, a flip from
 * DxgkDdiSetVidPnSourceAddress (its flags carry
 * AGXW_DISPLAY_FLIP_FLAG_FROM_SET_ADDRESS) or the blt re-present, and the
 * whole-frame map's counts (reviewer part 37 item 1). Registry value
 * AgxwRefillOriginV1 (REG_BINARY, device driver key), written by the flip
 * worker right after AgxwSnapshotCopyV1 on the same open key, and only
 * then. agxw_unified_snapshot_copy.h (V1) is not touched. Decoder:
 * integration/j813-unified-display/decode-refill-origin-v1.py. 56 bytes: a
 * header of four u32, then five u64 counts; no count is 32-bit, and a later
 * count is a new version with a new byte count, never the reserved word.
 * WDK-free.
 */
#include <stdint.h>

#if defined(__cplusplus)
extern "C" {
#endif

#define AGXW_UNIFIED_REFILL_ORIGIN_MAGIC UINT32_C(0x4f33314a) /* 'J13O' */
#define AGXW_UNIFIED_REFILL_ORIGIN_VERSION 1u

struct agxw_unified_refill_origin_v1 {
    uint32_t magic;
    uint32_t version;
    uint32_t bytes;                /* 56 */
    uint32_t reserved;             /* written zero; the decoder requires zero */
    uint64_t set_address_copies;   /* refills copied for a flip from SetVidPnSourceAddress */
    uint64_t blt_represent_copies; /* every other copied refill (the blt re-present) */
    uint64_t whole_map_copies;     /* part 37 item 1: snapshot copies whose every piece was
                                    * mapped whole (both callers of the copy) */
    uint64_t whole_map_fallbacks;  /* part 37 item 1: pieces copied by 64 KiB spans instead
                                    * (a NULL map) */
    uint64_t flushes;              /* registry writes of this value, this one included */
};

_Static_assert(sizeof(struct agxw_unified_refill_origin_v1) == 56u,
               "AgxwRefillOriginV1 is 56 bytes (decode-refill-origin-v1.py '<4I5Q')");

/*
 * First-draw round 2 (the coordinator's ruling: producer S1's completion with
 * retained content coexists with the origin record, as a new origin): registry
 * value AgxwRefillOriginV2, written right after V1 on the same open key
 * and only then. V1 keeps its value, bytes and meaning. 64 bytes: V1's header
 * layout (version 2, bytes 64, reserved zero), V1's five counts as V1 is
 * written, then the flips completed with the retained picture instead of a
 * refill (every cause, AgxwSnapshotCopyV2's cwrc_* counts summed).
 */
#define AGXW_UNIFIED_REFILL_ORIGIN_V2_VERSION 2u
struct agxw_unified_refill_origin_v2 {
    uint32_t magic;   /* AGXW_UNIFIED_REFILL_ORIGIN_MAGIC */
    uint32_t version; /* 2 */
    uint32_t bytes;   /* 64 */
    uint32_t reserved;
    uint64_t set_address_copies;
    uint64_t blt_represent_copies;
    uint64_t whole_map_copies;
    uint64_t whole_map_fallbacks;
    uint64_t flushes;               /* V1's count, as V1 is written */
    uint64_t retained_completions;  /* completed with the retained picture, any cause */
};

_Static_assert(sizeof(struct agxw_unified_refill_origin_v2) == 64u,
               "AgxwRefillOriginV2 is 64 bytes ('<4I6Q')");

#if defined(__cplusplus)
}
#endif
#endif
