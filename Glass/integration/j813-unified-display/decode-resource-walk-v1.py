#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Decode AgxwResourceWalkV1 (REG_BINARY, driver key), written by the unified
preflight on every walk of the translated resource list (RESOURCE-WALK-FAILURES.md
DG1): 'J13W' version 1, 44 bytes. The header is in km/AppleAgxWddmUnified.c
(AgxwUnifiedPreflight, `walk`); the report is struct agxw_unified_walk_report in
drivers/AppleAgxWddm/core/agxw_unified_resources.h.
Offsets: 0 magic, 4 version, 8 bytes, 12 code, 16 full_lists, 20 partials, 24
memory, 28 private_entries, 32 other, 36 first_bad_index (0xffffffff none), 40
first_bad_type (CM type: 3 memory, 129 device-private, 2 interrupt, 7 MemoryLarge).
usage: decode-resource-walk-v1.py <blob>"""
import json, struct, sys

MAGIC, VERSION, SIZE = 0x5733314A, 1, 44
CODES = {0: 'ok', 1: 'argument', 2: 'not-one-full-list', 3: 'partial-count-above-64',
         4: 'partial-count-beyond-bytes', 5: 'other-type', 6: 'too-many-memory', 7: 'bad-start',
         8: 'too-few-memory'}


def decode(blob):
    if len(blob) != SIZE:
        raise ValueError(f'{len(blob)} bytes, expected {SIZE}')
    f = struct.unpack('<11I', blob)
    if (f[0], f[1], f[2]) != (MAGIC, VERSION, SIZE):
        raise ValueError(f'header {f[0]:#x}/{f[1]}/{f[2]}')
    return {'version': f[1], 'code': CODES.get(f[3], f[3]), 'full_lists': f[4], 'partials': f[5],
            'memory': f[6], 'private_entries': f[7], 'other': f[8],
            'first_bad_index': None if f[9] == 0xFFFFFFFF else f[9], 'first_bad_type': f[10]}


if __name__ == '__main__':
    print(json.dumps(decode(open(sys.argv[1], 'rb').read()), indent=1))
