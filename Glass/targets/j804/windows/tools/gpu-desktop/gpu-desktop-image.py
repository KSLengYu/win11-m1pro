#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""The RAM-route GPU desktop image for J804 (host and QEMU only; nothing here touches J804).

  gpu-desktop-image.py build --variant dod|full|hw [--umd DLL] [--extra DIR] [--name NAME]
                             [--dwm-zink] [--lowfx] [--manifest-only]

An APFS clone (cp -c: only changed blocks cost space) of the base desktop image is prepared in place by a
WinRE job under QEMU TCG (guest/g6hprep.cmd): any g18win KMDF package leaves the driver store, g18svc is
disabled, the test-signed g18wddm package binds ACPI\\AGHN0001 (J804's GPU0), C:\\g6w carries the load
(g6anim) and the monitor. Variant hw adds the render-node filter (g18win.sys), the boot-time GPU steps
(guest/hw0.cmd as the g6hrun service) and the Winlogon shell guest/hw.cmd.

Inputs (environment):
  M6_GPU_BASE_IMAGE   base desktop image (raw GPT): Windows 11 ARM64 26100 that boots on the carrier's AHCI
                      RAM route, test signing on, an autologon user, the image's own WinRE
  M6_G18_TREE         the g18win build tree (out/g6w[/full] for dod/full, out/g6h for hw); not part of
                      this repository
  M6_UMD_DLL          hw: the D3D10/11 UMD (g18d3d10.dll; d3d11tri.exe next to it)
  M6_HK_DIR           hw: directory with vulkan_asahi.dll (mesa hk for Windows)
  M6_GPU_REPLAY_DIR   hw: directory with cap-cs.g18r and cap-cs.spv for g18replay (your own capture)
  M6_GPU_IMAGES       output directory (<NAME>.img, MANIFEST-<NAME>.txt, <NAME>.sha256)
  M6_WINRE_BOOT, M6_TESTSIGN_DIR, M6_WORK_DIR: see ../lib/m6winlib.py
"""
import argparse
import hashlib
import os
import pathlib
import subprocess
import sys
import time

HERE = pathlib.Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent / "lib"))
import m6winlib as L  # noqa: E402

GUEST = HERE / "guest"


def main():
    ap = argparse.ArgumentParser()
    sp = ap.add_subparsers(dest="cmd", required=True)
    b = sp.add_parser("build")
    b.add_argument("--variant", choices=("dod", "full", "hw"), required=True)
    b.add_argument("--umd")
    b.add_argument("--extra")
    b.add_argument("--name")
    b.add_argument("--dwm-zink", action="store_true", help="hw: machine-wide GALLIUM_DRIVER=zink (DWM composes on the GPU once live)")
    b.add_argument("--lowfx", action="store_true", help="hw: transparency, animations and visual effects off, no wallpaper (DWM's GPU memory)")
    b.add_argument("--manifest-only", action="store_true", help="re-hash an image prepared by an earlier build")
    a = ap.parse_args()
    out_dir = L.env_path("M6_GPU_IMAGES", "image output directory", must_exist=False)
    base = L.env_path("M6_GPU_BASE_IMAGE", "base desktop image")
    g18 = L.env_path("M6_G18_TREE", "g18win build tree")
    L.disk_gate("before the image build", float(os.environ.get("M6_GATE_GIB", "2.0")))
    L.private_dir(out_dir)
    name = a.name or f"DESKTOP-GPU-{a.variant.upper()}"
    rd = out_dir / "build" / f"{name}-{time.strftime('%Y%m%d-%H%M%S')}"
    rd.mkdir(parents=True)
    log = rd / "build.log"
    src = g18 / ("out/g6h" if a.variant == "hw" else "out/g6w" + ("/full" if a.variant == "full" else ""))
    rev = subprocess.run(["git", "-C", str(g18), "rev-parse", "--short=12", "HEAD"], capture_output=True,
                         text=True).stdout.strip()
    dirty = subprocess.run(["git", "-C", str(g18), "status", "--porcelain", "--untracked-files=no"],
                           capture_output=True, text=True).stdout.strip()
    pkg = rd / "pkg"
    pkg.mkdir()
    L.note(log, "sign: " + L.sign_pe(src / "g18wddm.sys", pkg / "g18wddm.sys"))
    inf = (src / "g18wddm.inf").read_bytes().decode("ascii")
    umd = a.umd or (os.environ.get("M6_UMD_DLL") if a.variant == "hw" else None)
    if a.variant == "hw" and not umd:
        L.die("hw needs the UMD: --umd or M6_UMD_DLL")
    if umd:
        L.note(log, "umd: " + L.sign_pe(pathlib.Path(umd), pkg / "g18d3d10.dll"))
    if a.umd:
        inf = inf.replace("g18wddm.sys = 1,,\r\n", "g18wddm.sys = 1,,\r\ng18d3d10.dll = 1,,\r\n")
        inf = inf.replace("[G18W_Files]\r\ng18wddm.sys\r\n", "[G18W_Files]\r\ng18wddm.sys\r\ng18d3d10.dll\r\n")
        inf = inf.replace("g18d3d10.dll, g18d3d10.dll, g18d3d10.dll, g18d3d10.dll", ", ".join(["%13%\\g18d3d10.dll"] * 4))
    if a.variant == "hw":
        L.note(log, "g18win (filter): " + L.sign_pe(src / "g18win.sys", pkg / "g18win.sys"))
    if "AGHN0001" not in inf:
        L.die("the INF does not name ACPI\\AGHN0001")
    (pkg / "g18wddm.inf").write_bytes(inf.encode("ascii"))
    files = {"pkg/g18wddm.sys": pkg / "g18wddm.sys", "pkg/g18wddm.inf": pkg / "g18wddm.inf",
             **({"pkg/g18d3d10.dll": pkg / "g18d3d10.dll"} if umd else {}),
             **({"pkg/g18win.sys": pkg / "g18win.sys"} if a.variant == "hw" else {}),
             "g6w/mon.cmd": L.crlf((GUEST / "mon.cmd").read_text())}
    for exe in ("g6anim.exe", "g6kmt.exe"):
        if (g18 / "out/g6w" / exe).exists():
            files[f"g6w/{exe}"] = g18 / "out/g6w" / exe
    files["g6w/extra.cmd"] = L.crlf((GUEST / "extra.cmd").read_text())
    dirs = ("pkg", "g6w")
    if a.variant == "hw":
        files["g6w/hw.cmd"] = L.crlf((GUEST / "hw.cmd").read_text())
        files["g6w/hw0.cmd"] = L.crlf((GUEST / "hw0.cmd").read_text())
        hk = L.env_path("M6_HK_DIR", "directory with vulkan_asahi.dll")
        rp = L.env_path("M6_GPU_REPLAY_DIR", "directory with cap-cs.g18r and cap-cs.spv")
        extra = {"g18replay.exe": src / "g18replay.exe", "vkrender.exe": src / "vkrender.exe",
                 "g6hlog.exe": src / "g6hlog.exe", "vulkan_asahi.dll": hk / "vulkan_asahi.dll",
                 "cap-cs.g18r": rp / "cap-cs.g18r", "cap-cs.spv": rp / "cap-cs.spv",
                 "d3d11tri.exe": pathlib.Path(umd).parent / "d3d11tri.exe"}
        for k, v in extra.items():
            if not pathlib.Path(v).is_file():
                L.die(f"missing {v}")
            files[f"g6x/g18/{k}"] = pathlib.Path(v)
        dirs = ("pkg", "g6w", "g6x", "g6x/g18")
        if os.environ.get("M6_GPU_DWMTRACE"):
            files["g6w/dwmtrace.on"] = b"1\r\n"
        if a.lowfx:
            files["g6w/lowfx.on"] = b"1\r\n"
        if a.dwm_zink:
            files["g6w/dwmzink.on"] = b"1\r\n"
    if a.extra:
        for p in sorted(pathlib.Path(a.extra).iterdir()):
            files[f"g6w/{p.name}"] = p
    img = out_dir / f"{name}.img"
    if a.manifest_only:
        res = "G6HPREP-OK"
    else:
        img.unlink(missing_ok=True)
        subprocess.run(["cp", "-c", str(base), str(img)], check=True)
        L.note(log, f"clone: {img} from {base.name}")
        res = L.winre_job(rd, GUEST / "g6hprep.cmd", img, files, dirs, "G6HPREP-", "prep.log", timebox=1500,
                          fmt="raw")
    L.note(log, f"prep: {res}")
    if res != "G6HPREP-OK":
        img.unlink(missing_ok=True)
        L.die(f"prep failed ({res}); see {rd}/g6hprep/out")
    isha = L.sha256(img)
    man = out_dir / f"MANIFEST-{name}.txt"
    lines = [f"# {name}.img (J804 GPU desktop) {time.strftime('%Y-%m-%d %H:%M:%S')}",
             f"base: {base.name} (APFS clone) + g6hprep.cmd (g18win package removed, g18svc Start=4)",
             f"store: --windows-ahci-store-size {img.stat().st_size >> 20}M",
             f"variant: {a.variant}; g18win {rev}{' (dirty)' if dirty else ''}",
             f"g18wddm.sys (unsigned build) {L.sha256(src / 'g18wddm.sys')}",
             f"g18wddm.sys (signed) {L.sha256(pkg / 'g18wddm.sys')}"]
    if umd:
        lines.append(f"umd {pathlib.Path(umd).name} {L.sha256(pathlib.Path(umd))}")
    for k, v in sorted(files.items()):
        h = hashlib.sha256(v).hexdigest() if isinstance(v, (bytes, bytearray)) else L.sha256(v)
        lines.append(f"  {k} {h}")
    lines.append(f"allocated: {L.du_bytes(img) / (1 << 30):.2f} GiB of {img.stat().st_size} bytes")
    lines.append(f"{isha}  {img.stat().st_size}  {img.name}")
    man.write_text("\n".join(lines) + "\n")
    (out_dir / f"{name}.sha256").write_text(f"{isha}  {img.name}\n")
    print(f"IMAGE {img} {isha}")
    L.disk_gate("after the image build")
    return 0


if __name__ == "__main__":
    sys.exit(main())
