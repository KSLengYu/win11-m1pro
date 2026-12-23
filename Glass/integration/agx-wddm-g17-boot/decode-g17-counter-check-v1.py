#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Decode AgxwCounterCheck (REG_BINARY, driver key; not the older, different value AgxwClocks): struct agxw_g17_clock_record in
drivers/AppleAgxWddm/core/agxw_agx3_boot.h, 'G17K' version 1, 128 bytes, written
by the KMD after every G17 boot run (COUNTER-RATE-FAILURES.md CR4/CR5).
Offsets: 0 magic, 4 version, 8 bytes, 12 check, 16 counter_hz (Hz, CNTFRQ),
24 measured_hz (Hz, best window), 32 ticks_per_us (0 when refused), 36
best_window (index, 0xffffffff none), 40 qpc_hz (Hz), 48 windows[5] of
{counter_ticks u64, qpc_ticks u64} (raw deltas over each ~1 ms window).
usage: decode-g17-counter-check-v1.py <blob>"""
import json, struct, sys

MAGIC, VERSION, SIZE = 0x4B373147, 1, 128
CHECKS = {0: 'unchecked', 1: 'ok', 2: 'unsupported-frequency', 3: 'not-measured', 4: 'mismatch'}


def decode(blob):
    if len(blob) != SIZE:
        raise ValueError(f'{len(blob)} bytes, expected {SIZE}')
    magic, version, size, check, hz, measured, tpu, best, qhz = struct.unpack_from('<4I2Q2IQ', blob, 0)
    if (magic, version, size) != (MAGIC, VERSION, SIZE):
        raise ValueError(f'header {magic:#x}/{version}/{size}')
    windows = []
    for w in range(5):
        ct, qt = struct.unpack_from('<2Q', blob, 48 + 16 * w)
        rate = (ct * qhz // qt) if (ct and qt and qhz) else None
        windows.append({'counter_ticks': ct, 'qpc_ticks': qt, 'rate_hz': rate})
    return {'version': version, 'check': CHECKS.get(check, check), 'counter_hz': hz, 'measured_hz': measured,
            'ticks_per_us': tpu, 'best_window': None if best == 0xFFFFFFFF else best, 'qpc_hz': qhz,
            'windows': windows}


if __name__ == '__main__':
    print(json.dumps(decode(open(sys.argv[1], 'rb').read()), indent=1))
