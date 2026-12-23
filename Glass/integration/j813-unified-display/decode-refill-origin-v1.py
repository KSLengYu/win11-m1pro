#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Decode AgxwRefillOriginV1 (core/agxw_unified_refill_origin.h,
struct agxw_unified_refill_origin_v1) as JSON: where the copied snapshot refills
came from (0.20.3.0 origin counter, design r2 A7/E) and the whole-frame map's
counts (reviewer part 37 item 1). REG_BINARY on the device driver key, written
by the flip worker right after AgxwSnapshotCopyV1, on the same open key and
only then (at most once a second while presents happen).

Layout (the coordinator's ruling of 2026-11-19), 56 bytes, little-endian: a
16-byte header of four u32, then five u64 counts; no count is 32-bit.
  0 magic 'J13O' 0x4f33314a   4 version 1   8 byte count 56
 12 reserved: written zero, required zero here (a later count is a new version
    with a new byte count, never this word)
 16 set_address_copies: refills copied for a flip whose flags carry
    AGXW_DISPLAY_FLIP_FLAG_FROM_SET_ADDRESS (DxgkDdiSetVidPnSourceAddress)
 24 blt_represent_copies: every other copied refill (the blt re-present)
 32 whole_map_copies: snapshot copies whose every piece was mapped whole
    (both callers of AgxwStandardSnapshotCopyLocked)
 40 whole_map_fallbacks: pieces copied by 64 KiB spans instead (a NULL map)
 48 flushes: registry writes of this value, this one included (V1's flushes)
Refused, each naming itself: an unknown version, a byte count other than 56
for version 1, a blob shorter or longer than that, a reserved word not zero.
Cross-check: AgxwSnapshotCopyV1.copies == set_address_copies +
blt_represent_copies, and its flushes equal, at every flush.
usage: decode-refill-origin-v1.py <blob> [<AgxwSnapshotCopyV1 blob>]"""
import json, struct, sys

MAGIC, VERSION, SIZE = 0x4F33314A, 1, 56
FORMAT = '<4I5Q'
V1_MAGIC, V1_SIZE, V1_FORMAT = 0x5333314A, 80, '<4I4Q8I'


def decode(blob):
    if len(blob) < 16:
        raise ValueError(f'blob length {len(blob)}: shorter than the 16-byte header')
    magic, version, size, reserved = struct.unpack_from('<4I', blob)
    if magic != MAGIC:
        raise ValueError(f'magic {magic:#x}, expected {MAGIC:#x}')
    if version != VERSION:
        raise ValueError(f'unknown version {version} (this decoder knows version {VERSION})')
    if size != SIZE or struct.calcsize(FORMAT) != SIZE:
        raise ValueError(f'byte count {size}, expected {SIZE} for version {VERSION}')
    if len(blob) != SIZE:
        raise ValueError(f'blob length {len(blob)}, expected the byte count {SIZE}')
    if reserved != 0:
        raise ValueError(f'reserved word {reserved:#x}, required zero')
    f = struct.unpack(FORMAT, blob)
    return {'version': version, 'set_address_copies': f[4], 'blt_represent_copies': f[5],
            'whole_map_copies': f[6], 'whole_map_fallbacks': f[7], 'flushes': f[8]}


def cross_check(origin, v1_blob):
    """V1's copies and flushes against the origin record written beside it."""
    if len(v1_blob) != V1_SIZE:
        raise ValueError(f'V1: {len(v1_blob)} bytes, expected {V1_SIZE}')
    v = struct.unpack(V1_FORMAT, v1_blob)
    if v[0] != V1_MAGIC:
        raise ValueError(f'V1 magic {v[0]:#x}')
    return {'v1_copies': v[4], 'v1_flushes': v[3],
            'copies_match': v[4] == origin['set_address_copies'] + origin['blt_represent_copies'],
            'flushes_match': v[3] == origin['flushes']}


if __name__ == '__main__':
    d = decode(open(sys.argv[1], 'rb').read())
    if len(sys.argv) > 2:
        d['cross_check'] = cross_check(d, open(sys.argv[2], 'rb').read())
    print(json.dumps(d, indent=1))
