#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Decode AgxwSnapshotSlotV1 (core/agxw_unified_snapshot_slot.h,
struct agxw_unified_snapshot_slot_v1) as JSON: which memory the two standard
snapshot slots took (0.20.3.0 U1a, design r2 B4). requested is the
AgxwSnapshotSlotCache DWORD read at pool init (None when absent); applied
0 = the released pool slots (MmNonCached), 1 = own write-combined chunks.
Written to the device driver key at pool init and at the first reservation.
usage: decode-snapshot-slot-v1.py <blob>"""
import json, struct, sys

MAGIC, VERSION, SIZE = 0x5133314A, 1, 40
FORMAT = '<5Ii4I'
ABSENT = 0xFFFFFFFF


def decode(blob):
    if len(blob) != SIZE or struct.calcsize(FORMAT) != SIZE:
        raise ValueError(f'{len(blob)} bytes, expected {SIZE}')
    f = struct.unpack(FORMAT, blob)
    if (f[0], f[1], f[2]) != (MAGIC, VERSION, SIZE):
        raise ValueError(f'header {f[0]:#x}/{f[1]}/{f[2]}')
    if f[4] not in (0, 1) or f[9] not in (0, 1):
        raise ValueError(f'applied {f[4]}, copy_loop_applied {f[9]}')
    return {'version': f[1], 'requested': None if f[3] == ABSENT else f[3], 'applied': f[4],
            'status': f[5], 'status_hex': f'{f[5] & 0xFFFFFFFF:#010x}', 'slot_pages': f[6],
            'own_capacity_pages': f[7], 'copy_loop_requested': None if f[8] == ABSENT else f[8],
            'copy_loop_applied': f[9]}


if __name__ == '__main__':
    print(json.dumps(decode(open(sys.argv[1], 'rb').read()), indent=1))
