#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Decode AgxwSnapshotCopyV1 (core/agxw_unified_snapshot_copy.h,
struct agxw_unified_snapshot_copy_v1) as JSON: the per-present standard snapshot
refill's DeviceLock wait and copy time (SNAPSHOT-FLIP-FAILURES.md SF17).
Written by the flip worker to the device driver key at most once a second
while presents happen. Counts and microseconds only.
usage: decode-snapshot-copy-v1.py <blob>"""
import json, struct, sys

MAGIC, VERSION, SIZE = 0x5333314A, 1, 80
FORMAT = '<4I4Q8I'


def decode(blob):
    if len(blob) != SIZE or struct.calcsize(FORMAT) != SIZE:
        raise ValueError(f'{len(blob)} bytes, expected {SIZE}')
    f = struct.unpack(FORMAT, blob)
    if (f[0], f[1], f[2]) != (MAGIC, VERSION, SIZE):
        raise ValueError(f'header {f[0]:#x}/{f[1]}/{f[2]}')
    copies, copy_total, waits, wait_total = f[4], f[5], f[6], f[7]
    return {'version': f[1], 'flushes': f[3],
            'copies': copies, 'copy_total_us': copy_total, 'copy_max_us': f[8], 'copy_last_us': f[9],
            'copy_mean_us': copy_total // copies if copies else None,
            'lock_waits': waits, 'lock_wait_total_us': wait_total, 'lock_wait_max_us': f[10],
            'lock_wait_mean_us': wait_total // waits if waits else None,
            'failures': f[11], 'held': f[12], 'copy_bytes': f[13]}


if __name__ == '__main__':
    print(json.dumps(decode(open(sys.argv[1], 'rb').read()), indent=1))
