#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Capture the guest's COM0 output from aura's vUART CDC port into a new file, with a <file>.ts
side file of "<seconds since start> <bytes>" lines. Runs until killed; never writes to the port.

  serial-reader.py <guest CDC device> <out.bin>      (needs pyserial)
"""
import sys
import time

import serial

if len(sys.argv) != 3:
    sys.exit(__doc__)
s = serial.Serial(sys.argv[1], 115200, timeout=0.2)
s.dtr = True
t0 = time.time()
with open(sys.argv[2], "xb") as f, open(sys.argv[2] + ".ts", "x") as ts:
    while True:
        d = s.read(4096)
        if d:
            f.write(d)
            f.flush()
            ts.write(f"{time.time() - t0:.3f} {len(d)}\n")
            ts.flush()
