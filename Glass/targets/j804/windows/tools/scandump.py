# SPDX-License-Identifier: MIT
# Read the panel's scanout surface (A2R10G10B10, the iBoot framebuffer the DCP scans) over the
# aura proxy after the guest stopped, and save it as PNG (8-bit).
# usage: scandump.py <device> <run_guest.out> <out.png> <proxyclient dir>
import re, sys, time
sys.path.insert(0, sys.argv[4])
from aura.proxy import UartInterface, AuraProxy
dev, log, png = sys.argv[1:4]
txt = open(log, 'rb').read().decode('latin1')
m = re.findall(r"BGRA shadow 0x([0-9a-f]+) -> \S+ scanout 0x([0-9a-f]+) \((\d+)x(\d+)\)", txt)
if not m:
    sys.exit("no scanout line in the run_guest output")
base, w, h = int(m[-1][1], 16), int(m[-1][2]), int(m[-1][3])
st = re.findall(r"scanout: panel \d+x\d+, stride (\d+)", txt)
stride = int(st[-1]) if st else w * 4
iface = UartInterface(dev); p = AuraProxy(iface)
iface.dev.timeout = 0.5
while iface.dev.read(65536): pass
iface.dev.timeout = 5
iface.nop(); p.nop()
buf = bytearray(); t = time.time(); size = stride * h
while len(buf) < size:
    n = min(0x100000, size - len(buf))
    for _ in range(3):
        try:
            buf += iface.readmem(base + len(buf), n); break
        except Exception:
            iface.dev.timeout = 0.5
            while iface.dev.read(65536): pass
            iface.dev.timeout = 5
    else:
        sys.exit(f"read failed at +0x{len(buf):x}")
print(f"read scanout {size} bytes from 0x{base:x} (stride {stride}) in {time.time()-t:.1f}s")
from PIL import Image
import array
px = array.array("I", bytes(buf))
out = bytearray(w * h * 3)
for y in range(h):
    row = y * (stride // 4); o = y * w * 3
    for x in range(w):
        v = px[row + x]
        out[o] = (v >> 22) & 0xff; out[o + 1] = (v >> 12) & 0xff; out[o + 2] = (v >> 2) & 0xff; o += 3
Image.frombytes("RGB", (w, h), bytes(out)).save(png)
print("saved", png)
