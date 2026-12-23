#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""The composed Windows desktop through g18wddm (full) + the g18d3d10 UMD in QEMU (never J804).

  qemu-desktop-run.py [--no-kmd] [--no-umd] [--timebox S] [--every S] [--keep] [--note TEXT]
                      [--start-at S] [--no-anim] [--umdall] [--extra DIR]

One iteration: build g18wddm ($M6_G18_TREE/tools/build-g6w.sh) and the UMD (build-umd.sh), test-sign both,
the INF with the UMD, a throwaway qcow2 overlay on the base desktop image, a WinRE prep job
(guest/g6dprep.cmd: DISM, the C:\\g6d SYSTEM monitor + a DxgKrnl ETW autologger, the C:\\g6u UMD trace),
the desktop boot through the QEMU display SSDT injector with Explorer as the shell (screens every `every`
s; Start opened by the keyboard at --start-at), then a WinRE inspect job (guest/g6dinspect.cmd).
Run directory: $M6_WORK_DIR/qemu-desktop/runs/<time>/; summary.txt has the present rate from the KMD's
exec statistics and the DWM processes. The base image is never written (overlay only).

Inputs (environment):
  M6_GPU_BASE_IMAGE   base desktop image (raw), as for ../gpu-desktop/gpu-desktop-image.py
  M6_G18_TREE         g18win tree (tools/build-g6w.sh, out/g6w/full); not part of this repository
  M6_MESA_TREE        mesa tree for the UMD (build-umd.sh)
  M6_UMD_OUT          UMD output directory (g18d3d10.dll; default $M6_WORK_DIR/qemu-desktop/umd)
  M6_WINRE_BOOT, M6_TESTSIGN_DIR, M6_WORK_DIR: see ../lib/m6winlib.py
"""
import argparse
import os
import pathlib
import re
import subprocess
import sys
import time

HERE = pathlib.Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent / "lib"))
import m6winlib as L  # noqa: E402

GUEST = HERE / "guest"


def umd_inf(text: str) -> str:
    """the KMD INF plus the UMD (DLL in the driver store, UserModeDriverName = %13%\\g18d3d10.dll x4)"""
    t = text.replace("\r\n", "\n")
    t = re.sub(r"(\[SourceDisksFiles\]\n)", r"\1g18d3d10.dll = 1,,\n", t, count=1)
    t = re.sub(r"(\[G18W_Files\]\n)", r"\1g18d3d10.dll\n", t, count=1)
    t = re.sub(r"(?m)^HKR,, *UserModeDriverName,.*\n", "", t)
    t = re.sub(r"(\[G18W_SoftwareSettings\]\n)",
               r"\1HKR,, UserModeDriverName, 0x00010000, %13%\\g18d3d10.dll, %13%\\g18d3d10.dll, "
               r"%13%\\g18d3d10.dll, %13%\\g18d3d10.dll\n", t, count=1)
    for need in ("g18d3d10.dll = 1,,", "UserModeDriverName"):
        if need not in t:
            L.die(f"INF edit failed ({need})")
    return t


def summarize(rd):
    out = []
    ser = (rd / "desktop" / "serial.log").read_text(errors="replace") if (rd / "desktop" / "serial.log").exists() else ""
    lines = [ln for ln in ser.splitlines() if "G18WDDM" in ln]
    out.append(f"serial: {len(lines)} G18WDDM lines")
    ex = [(int(m.group(1)), int(m.group(2)), int(m.group(3)))
          for m in (re.search(r"exec t=(\d+)s submits (\d+) .* flips (\d+)", ln) for ln in lines) if m]
    if len(ex) >= 2:
        rates = []
        for (t0, s0, f0), (t1, s1, f1) in zip(ex, ex[1:]):
            if t1 > t0:
                rates.append((t1, (f1 - f0) / (t1 - t0), (s1 - s0) / (t1 - t0)))
        out.append("flip rate (per 10 s window, flips/s): " + " ".join(f"{t}s:{r:.1f}" for t, r, _ in rates))
        last = [r for _, r, _ in rates[-30:]]
        if last:
            out.append(f"flip rate last {len(last)} windows: avg {sum(last) / len(last):.2f}/s min {min(last):.2f} max {max(last):.2f}")
    bad = [ln for ln in lines if "bad packet" in ln or "fail" in ln.lower() and "fail 0" not in ln]
    out += ["serial: " + ln for ln in bad[:20]]
    ud = rd / "g6dinspect" / "out" / "g6u"
    dwm = sorted(ud.glob("umd-dwm.exe-*.log")) if ud.exists() else []
    out.append(f"UMD logs: {len(list(ud.glob('*.log'))) if ud.exists() else 0}; dwm.exe processes: {len(dwm)}")
    if ud.exists():
        allocf = 0
        for f in ud.glob("*.log"):
            t = f.read_text(errors="replace")
            allocf += len(re.findall(r"AllocateCb .*-> hr 0x8", t))
        out.append(f"UMD AllocateCb failures (all processes): {allocf}")
        for f in dwm:
            t = f.read_text(errors="replace")
            out.append(f"  {f.name}: {t.count('PresentCb')} PresentCb, {len(re.findall(r'-> 0x8', t))} failed callbacks, "
                       f"{len(re.findall(r'hr 0x8', t))} failed hr")
    s = "\n".join(out)
    (rd / "summary.txt").write_text(s + "\n")
    return s

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--no-kmd", action="store_true")
    ap.add_argument("--no-umd", action="store_true")
    ap.add_argument("--timebox", type=int, default=1320)
    ap.add_argument("--every", type=int, default=30)
    ap.add_argument("--keep", action="store_true")
    ap.add_argument("--note", default="")
    ap.add_argument("--start-at", type=int, default=600, help="s after QEMU start to open Start (0: never)")
    ap.add_argument("--no-anim", action="store_true")
    ap.add_argument("--umdall", action="store_true", help="UMD log of every DDI call (C:\\g6u\\umdlog.all)")
    ap.add_argument("--extra", help="dir: files copied to C:\\g6d (extra-sys.cmd runs as SYSTEM)")
    a = ap.parse_args()
    base = L.env_path("M6_GPU_BASE_IMAGE", "base desktop image")
    g18 = L.env_path("M6_G18_TREE", "g18win tree")
    wout = g18 / "out/g6w/full"
    work = L.work_dir("qemu-desktop")
    ubin = pathlib.Path(os.environ.get("M6_UMD_OUT", work / "umd"))
    L.disk_gate("before the QEMU desktop run", 4.0)
    L.private_dir(work / "runs")
    rd = work / "runs" / time.strftime("%Y%m%d-%H%M%S")
    rd.mkdir()
    log = rd / "run.log"
    L.note(log, f"qemu-desktop run {rd.name} {a.note}")
    L.note(log, "g18win: " + L.sh(["git", "-C", g18, "log", "-1", "--format=%h %s"]).strip() +
           (" +dirty" if L.sh(["git", "-C", g18, "status", "--porcelain", "wddm"]).strip() else ""))
    mesa = os.environ.get("M6_MESA_TREE")
    if mesa:
        L.note(log, "mesa: " + L.sh(["git", "-C", mesa, "log", "-1", "--format=%h %s"]).strip() +
               (" +dirty" if L.sh(["git", "-C", mesa, "status", "--porcelain", "src"]).strip() else ""))
    if not a.no_kmd:
        L.note(log, "kmd build: " + L.sh([g18 / "tools/build-g6w.sh"]).strip().replace("\n", " | "))
    if not a.no_umd:
        L.env_path("M6_MESA_TREE", "mesa tree for the UMD")
        out = subprocess.run(["bash", HERE / "build-umd.sh"], env=dict(os.environ, OB=str(ubin)),
                             stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        if out.returncode:
            L.die("build-umd.sh failed:\n" + out.stdout[-4000:])
        L.note(log, "umd build: " + out.stdout.strip().splitlines()[-1])
    pkg = rd / "pkg"
    pkg.mkdir()
    L.note(log, "sign sys: " + L.sign_pe(wout / "g18wddm.sys", pkg / "g18wddm.sys"))
    L.note(log, "sign dll: " + L.sign_pe(ubin / "g18d3d10.dll", pkg / "g18d3d10.dll"))
    (pkg / "g18wddm.inf").write_bytes(L.crlf(umd_inf((wout / "g18wddm.inf").read_text())))
    L.note(log, "sha256: " + " | ".join(f"{p.name} {L.sha256(p)}" for p in sorted(pkg.iterdir())))
    inj = L.build_inj(rd)
    files = {"pkg/g18wddm.sys": pkg / "g18wddm.sys", "pkg/g18wddm.inf": pkg / "g18wddm.inf",
             "pkg/g18d3d10.dll": pkg / "g18d3d10.dll",
             "g6d/svc.cmd": L.crlf((GUEST / "svc.cmd").read_text()),
             "g6d/sys.cmd": L.crlf((GUEST / "sys.cmd").read_text()),
             "g6u/umdlog.on": b"on\r\n"}
    if a.umdall:
        files["g6u/umdlog.all"] = b"on\r\n"
    anim = g18 / "out/g6w/g6anim.exe"
    if anim.exists() and not a.no_anim:
        files["g6d/g6anim.exe"] = anim
    if a.extra:
        for p in sorted(pathlib.Path(a.extra).iterdir()):
            files[f"g6d/{p.name}"] = L.crlf(p.read_text()) if p.suffix == ".cmd" else p
    ov = rd / "ov.qcow2"
    subprocess.run(["qemu-img", "create", "-q", "-f", "qcow2", "-b", str(base), "-F", "raw", str(ov)], check=True)
    res = L.winre_job(rd, GUEST / "g6dprep.cmd", ov, files, ("pkg", "g6d", "g6u"), "G6DPREP-", "prep.log")
    L.note(log, f"prep: {res}")
    if not res.startswith("G6DPREP-OK"):
        L.die("prep failed")
    db = rd / "desktop"
    db.mkdir()
    keys = [(a.start_at, "meta_l"), (a.start_at + 45, "esc")] if a.start_at else []
    how, el = L.desktop(db, ov, inj, a.timebox, a.every, keys)
    L.note(log, f"desktop: QEMU {how} after {el} s")
    L.note(log, "inspect: " + L.winre_job(rd, GUEST / "g6dinspect.cmd", ov, {}, (), "G6DINSPECT-", "inspect.log"))
    if not a.keep:
        ov.unlink(missing_ok=True)
    s = summarize(rd)
    L.note(log, "summary:\n" + s)
    print(s)
    print(rd)
    L.disk_gate("after the QEMU desktop run")
    return 0


if __name__ == "__main__":
    sys.exit(main())
