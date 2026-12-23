#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Decode AgxwUnifiedAdmissionV2 (core/agxw_unified_admission.h,
struct agxw_unified_admission_v2) as JSON. AgxwUnifiedAdmissionV1 keeps its
own layout and decoder; this is a new decoder under a new name.
usage: decode-admission-v2.py <blob>"""
import json, struct, sys

MAGIC, VERSION, SIZE = 0x3233314A, 2, 60
MODES = {0: 'none', 1: 'full-no-producer'}
REFUSALS = {0: 'admitted', 1: 'not-armed', 2: 'unknown-mode', 3: 'dcp-session-arm', 4: 'blocker', 5: 'resources'}
REASONS = {0: 'none', 1: 'not-in-mode', 0x10: 'primary: standard CPU-visible only',
           0x20: 'GPU lease: no GPU producer for the boot', 0x21: 'GPU lease: refused, no-producer gate missing or not the expected version',
           0x30: 'cadence: nominal timer, accepted limit'}


def reason(v):
    return REASONS.get(v, v)


def gate(v):
    # The no-producer gate's version as the GPU-lease decision read it ('NP01').
    text = struct.pack('>I', v).decode('ascii', 'replace') if v else 'none'
    return f'{v:#010x} ({text})'


def decode(blob):
    if len(blob) != SIZE:
        raise ValueError(f'{len(blob)} bytes, expected {SIZE}')
    f = struct.unpack('<IIIiIIII3IIIII', blob)
    if (f[0], f[1], f[2]) != (MAGIC, VERSION, SIZE):
        raise ValueError(f'header {f[0]:#x}/{f[1]}/{f[2]}')
    return {'version': f[1], 'status': f[3], 'mode': MODES.get(f[4], f[4]), 'blocked_before': f[5],
            'blocked_after': f[6], 'refusal': REFUSALS.get(f[7], f[7]),
            'reasons': {'primary': reason(f[8]), 'gpu_lease': reason(f[9]), 'cadence': reason(f[10])},
            'unified_arm_seen': f'{f[11]:#010x}', 'dcp_session_arm_seen': f'{f[12]:#010x}',
            'resource_count': f[13], 'gpu_gate_version': gate(f[14])}


if __name__ == '__main__':
    print(json.dumps(decode(open(sys.argv[1], 'rb').read()), indent=1))
