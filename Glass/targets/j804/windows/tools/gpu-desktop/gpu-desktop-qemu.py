#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""QEMU smoke test of a GPU desktop image (never J804).

  gpu-desktop-qemu.py <image name> [--timebox S]

A throwaway qcow2 overlay of $M6_GPU_IMAGES/<name>.img boots through the QEMU display SSDT injector
with the display device's _HID changed to AGHN0001 (J804 GPU0's id, so the image's INF binds it; there
is no scanout page and no GPU: g18win refuses the resources and stays up in state NONE). Prints the
driver lines of the serial log. Run directory: $M6_WORK_DIR/gpu-desktop-qemu/<name>-<time>/.
"""
import argparse
import pathlib
import subprocess
import sys
import time

HERE = pathlib.Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent / "lib"))
import m6winlib as L  # noqa: E402


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("name")
    ap.add_argument("--timebox", type=int, default=900)
    a = ap.parse_args()
    img = L.env_path("M6_GPU_IMAGES", "image directory") / f"{a.name}.img"
    if not img.is_file():
        L.die(f"no image {img}")
    L.disk_gate("before the QEMU smoke test", 3.0)
    rd = L.work_dir("gpu-desktop-qemu") / f"{a.name}-{time.strftime('%Y%m%d-%H%M%S')}"
    rd.mkdir(parents=True)
    inj = L.build_inj(rd, hid="AGHN0001")
    ov = rd / "overlay.qcow2"
    subprocess.run(["qemu-img", "create", "-q", "-f", "qcow2", "-b", str(img), "-F", "raw", str(ov)], check=True)
    db = rd / "desktop"
    db.mkdir()
    how, el = L.desktop(db, ov, inj, a.timebox, 60)
    print(f"desktop: {how} after {el} s")
    ov.unlink(missing_ok=True)
    ser = (db / "serial.log").read_text(errors="replace")
    for ln in ser.splitlines():
        if "G18WDDM" in ln or "G18WIN" in ln or "G18TOOL" in ln or "G6H" in ln:
            print(ln[:300])
    print(rd)
    return 0


if __name__ == "__main__":
    sys.exit(main())
