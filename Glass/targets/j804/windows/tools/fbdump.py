#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Read the carrier's BGRA guest-framebuffer shadow over the aura proxy after the guest stopped and save
it as PNG. Optionally restart J804 through the carrier's P_REBOOT on the same link afterwards.

  fbdump.py <proxy device> <run_guest output> <out.png> <aura proxyclient dir> [reboot]

The shadow's address and size come from run_guest's "BGRA shadow 0x... -> ... scanout 0x... (WxH)" line.
"reboot": the session client may not negotiate the checksum-free mode the carrier is left in after a
guest run, so its own restart can fail to get an answer; this link can.
"""
import re
import struct
import sys
import time
import zlib

if len(sys.argv) < 5:
    sys.exit(__doc__)
dev, log, png, proxyclient = sys.argv[1:5]
sys.path.insert(0, proxyclient)
from aura.proxy import UartInterface, AuraProxy  # noqa: E402

txt = open(log, "rb").read().decode("latin1")
m = re.findall(r"BGRA shadow 0x([0-9a-f]+) -> \S+ scanout 0x[0-9a-f]+ \((\d+)x(\d+)\)", txt)
if not m:
    sys.exit("no 'BGRA shadow' line in the run_guest output")
base, w, h = int(m[-1][0], 16), int(m[-1][1]), int(m[-1][2])
iface = UartInterface(dev)
p = AuraProxy(iface)
iface.dev.timeout = 0.5
while iface.dev.read(65536):
    pass
iface.dev.timeout = 5
iface.nop()
p.nop()
size = w * h * 4
buf = bytearray()
t = time.time()
while len(buf) < size:
    n = min(0x100000, size - len(buf))
    for _ in range(3):
        try:
            buf += iface.readmem(base + len(buf), n)
            break
        except Exception:
            iface.dev.timeout = 0.5
            while iface.dev.read(65536):
                pass
            iface.dev.timeout = 5
    else:
        sys.exit(f"read failed at +0x{len(buf):x}")
print(f"read {size} bytes from 0x{base:x} in {time.time() - t:.1f}s")
try:
    from PIL import Image
    Image.frombuffer("RGBA", (w, h), bytes(buf), "raw", "BGRA", 0, 1).convert("RGB").save(png)
except ImportError:
    rows = []
    for y in range(h):
        row = bytearray(b"\x00")
        for x in range(w):
            o = (y * w + x) * 4
            row += bytes((buf[o + 2], buf[o + 1], buf[o]))
        rows.append(bytes(row))

    def chunk(tag, data):
        return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", zlib.crc32(tag + data) & 0xffffffff)

    with open(png, "wb") as f:
        f.write(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0)) +
                chunk(b"IDAT", zlib.compress(b"".join(rows), 6)) + chunk(b"IEND", b""))
print("saved", png)
if len(sys.argv) > 5 and sys.argv[5] == "reboot":
    try:
        p.reboot()
        print("reboot sent (P_REBOOT)")
    except Exception as e:
        print("reboot send:", type(e).__name__, e)
