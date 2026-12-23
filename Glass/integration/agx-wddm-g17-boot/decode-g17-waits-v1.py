#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Decode AgxwWaits (REG_BINARY, driver key): struct agxw_g17_waits_record in
drivers/AppleAgxWddm/core/agxw_agx3_boot.h, 'G17W' version 1, 208 bytes, written
with AgxwBootTrace after every G17 boot run. Per wait class (12 slots, 11
used), for the LAST wait of that class: elapsed microseconds and polls, how it
ended; and the most polls any wait of the class took. The trace's own waits
record (v2+) keeps max_us, waits, timeouts, timeout_us and backstops.
Offsets: 0 magic, 4 version, 8 bytes, 12 slots, 16 last_us[12] (us), 64
last_polls[12], 112 max_polls[12], 160 last_end[12] (0 none, 1 condition,
2 deadline, 3 backstop).
usage: decode-g17-waits-v1.py <blob>"""
import json, struct, sys

MAGIC, VERSION, SIZE, SLOTS = 0x57373147, 1, 208, 12
CLASSES = ['tx_boot', 'tx_run', 'epmap', 'iop', 'ap', 'initdata', 'counters', 'power', 'handoff',
           'retained', 'readback']
ENDS = {0: 'none', 1: 'condition', 2: 'deadline', 3: 'backstop'}


def decode(blob):
    if len(blob) != SIZE:
        raise ValueError(f'{len(blob)} bytes, expected {SIZE}')
    magic, version, size, slots = struct.unpack_from('<4I', blob, 0)
    if (magic, version, size, slots) != (MAGIC, VERSION, SIZE, SLOTS):
        raise ValueError(f'header {magic:#x}/{version}/{size}/{slots}')
    arrays = [struct.unpack_from('<12I', blob, 16 + 48 * a) for a in range(4)]
    out = {}
    for i, name in enumerate(CLASSES):
        out[name] = {'last_us': arrays[0][i], 'last_polls': arrays[1][i], 'max_polls': arrays[2][i],
                     'last_end': ENDS.get(arrays[3][i], arrays[3][i])}
    return {'version': version, 'waits': out}


if __name__ == '__main__':
    print(json.dumps(decode(open(sys.argv[1], 'rb').read()), indent=1))
