#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""m6img: add the test-signed m6input driver to a Windows image offline.

docs/IMAGE.md (drivers go into the image offline; live loading with drvload
was refused). Route: QEMU TCG with WinPE, against qcow2
overlays of the raw image, so the raw image is untouched until `commit`.
The script is host-neutral: macOS or Linux, QEMU TCG (hvf did not run
the ARM64 WinPE reliably).

Steps (each is a subcommand; nothing is written without --execute):

  winpe     build work/m6pe-boot.img: a WinPE ("stay") tree with
            winpeshl.ini + m6boot.cmd added to boot.wim; m6boot.cmd finds a
            payload volume (\\M6INPKG.TAG), runs its \\job.cmd, powers off.
  stage     overlay-stage.qcow2 (backing: the raw image, read-only use);
            WinPE job stage.cmd: DISM /Add-Driver /ForceUnsigned, BCD
            {default} testsigning on, optional test-cert import.
  selftest  overlay-selftest.qcow2 (backing: overlay-stage); WinPE job
            selftest-prep.cmd (Control\\M6Input\\SelfTest = 1); boot the desktop
            through m6acpild.efi (installs the NTAS2040 self-test SSDT, then
            chains to bootmgfw.efi); WinPE job inspect.cmd; judge on the host;
            delete overlay-selftest (unless --keep).
  commit    OWNER STEP: qemu-img commit overlay-stage into the raw image, in
            place, with SHA-256 before/after. Needs --owner-ok WRITE-win11-m6.img.
  plan      print everything above with resolved paths (default).
  selfcheck internal checks for tools/test.sh (no QEMU, no image access).
  clean     remove the work directory.

Stdlib only; needs qemu-system-aarch64, qemu-img,
mtools (mformat, mcopy, mmd, mdir) and wimlib-imagex on the host that runs it.
"""

from __future__ import annotations

import argparse
import binascii
import hashlib
import json
import os
import shutil
import socket
import struct
import subprocess
import sys
import tempfile
import time
import uuid

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(HERE)
WINPE_DIR = os.path.join(HERE, "winpe")

ESP_TYPE = uuid.UUID("c12a7328-f81f-11d2-ba4b-00a0c93ec93b")
BASIC_DATA = uuid.UUID("ebd0a0a2-b9e5-4433-87c0-68b6b72699c7")
SECTOR = 512
MIB = 1 << 20
OWNER_PHRASE = "WRITE-win11-m6.img"


def platform_defaults() -> dict:
    """Default paths. Every one can be set by environment variable (and by the
    matching command-line option): M6IMG_IMAGE, M6IMG_WORK, M6IMG_WINPE_BASE,
    M6IMG_EDK2_CODE, M6IMG_EDK2_VARS."""
    if sys.platform == "darwin":
        share = "/opt/homebrew/share/qemu"
        code, vars_ = f"{share}/edk2-aarch64-code.fd", f"{share}/edk2-arm-vars.fd"
    else:
        for d in ("/usr/share/qemu", "/usr/share/AAVMF", "/usr/share/edk2/aarch64"):
            if os.path.exists(f"{d}/edk2-aarch64-code.fd"):
                code, vars_ = f"{d}/edk2-aarch64-code.fd", f"{d}/edk2-arm-vars.fd"
                break
            if os.path.exists(f"{d}/AAVMF_CODE.fd"):
                code, vars_ = f"{d}/AAVMF_CODE.fd", f"{d}/AAVMF_VARS.fd"
                break
        else:
            code, vars_ = "/usr/share/qemu/edk2-aarch64-code.fd", "/usr/share/qemu/edk2-arm-vars.fd"
    home = os.path.expanduser("~/m6win")
    env = os.environ.get
    return {
        "image": env("M6IMG_IMAGE", f"{home}/win11-m6.img"),
        "work": env("M6IMG_WORK", f"{home}/m6input-image"),
        "winpe_base": env("M6IMG_WINPE_BASE", f"{home}/WINPE-stay.img"),
        "edk2_code": env("M6IMG_EDK2_CODE", code),
        "edk2_vars": env("M6IMG_EDK2_VARS", vars_),
    }


class Fail(RuntimeError):
    pass


# ---------------------------------------------------------------- disk images

def read_gpt(path: str) -> list[dict]:
    """Primary GPT partitions of a raw image (read only)."""
    with open(path, "rb") as f:
        f.seek(SECTOR)
        h = f.read(92)
        if h[:8] != b"EFI PART":
            raise Fail(f"{path}: no GPT header")
        entry_lba, n, size = struct.unpack_from("<QII", h, 72)
        f.seek(entry_lba * SECTOR)
        raw = f.read(n * size)
    out = []
    for i in range(n):
        e = raw[i * size:(i + 1) * size]
        if e[:16] == bytes(16):
            continue
        first, last = struct.unpack_from("<QQ", e, 32)
        out.append({"index": i + 1, "type": uuid.UUID(bytes_le=e[:16]), "first": first, "last": last,
                    "name": e[56:128].decode("utf-16le").rstrip("\0")})
    return out


def check_target_layout(image: str) -> dict:
    parts = read_gpt(image)
    if not parts or parts[0]["index"] != 1 or parts[0]["type"] != ESP_TYPE:
        raise Fail(f"{image}: partition 1 is not the ESP (stage.cmd assigns S: to partition 1)")
    with open(image, "rb") as f:
        f.seek(parts[0]["first"] * SECTOR)
        bs = f.read(SECTOR)
    if bs[0x52:0x57] != b"FAT32":
        raise Fail(f"{image}: ESP is not FAT32")
    ntfs = [p for p in parts if p["type"] == BASIC_DATA]
    if len(ntfs) != 1:
        raise Fail(f"{image}: expected one Basic Data (Windows) partition, found {len(ntfs)}")
    with open(image, "rb") as f:
        f.seek(ntfs[0]["first"] * SECTOR)
        if f.read(11)[3:11] != b"NTFS    ":
            raise Fail(f"{image}: Windows partition is not NTFS")
    return {"esp": parts[0], "windows": ntfs[0], "partitions": len(parts)}


def write_gpt_image(path: str, size_bytes: int, part_name: str, seed: bytes) -> tuple[int, int]:
    """Sparse raw image with a protective MBR and a GPT holding one Basic Data
    partition from 1 MiB to 1 MiB before the end. GUIDs derive from `seed`, so
    the result is reproducible. Returns (first_lba, last_lba)."""
    total = size_bytes // SECTOR
    first, last = MIB // SECTOR, total - MIB // SECTOR - 1
    disk_guid = uuid.UUID(bytes=hashlib.sha256(seed + b"disk").digest()[:16])
    part_guid = uuid.UUID(bytes=hashlib.sha256(seed + b"part").digest()[:16])
    entry = (BASIC_DATA.bytes_le + part_guid.bytes_le + struct.pack("<QQQ", first, last, 0)
             + part_name.encode("utf-16le").ljust(72, b"\0"))
    entries = entry.ljust(128 * 128, b"\0")
    ecrc = binascii.crc32(entries) & 0xFFFFFFFF

    def header(cur, alt, elba):
        h = struct.pack("<8sIIIIQQQQ16sQIII", b"EFI PART", 0x00010000, 92, 0, 0, cur, alt, 34,
                        total - 34, disk_guid.bytes_le, elba, 128, 128, ecrc)
        crc = binascii.crc32(h) & 0xFFFFFFFF
        return (h[:16] + struct.pack("<I", crc) + h[20:]).ljust(SECTOR, b"\0")

    mbr = bytearray(SECTOR)
    mbr[446:462] = struct.pack("<BBBBBBBBII", 0, 0, 2, 0, 0xEE, 0xFF, 0xFF, 0xFF, 1,
                               min(total - 1, 0xFFFFFFFF))
    mbr[510:512] = b"\x55\xaa"
    with open(path, "wb") as f:
        f.truncate(size_bytes)
        f.write(mbr)
        f.write(header(1, total - 1, 2))
        f.write(entries)
        f.seek((total - 33) * SECTOR)
        f.write(entries)
        f.write(header(total - 1, 1, total - 33))
    return first, last


def write_mbr_image(path: str, size_bytes: int) -> int:
    """Sparse raw image with an MBR and one FAT32 (LBA, 0x0C) partition at 1 MiB."""
    total = size_bytes // SECTOR
    first = MIB // SECTOR
    mbr = bytearray(SECTOR)
    mbr[440:444] = b"M6IN"
    mbr[446:462] = struct.pack("<BBBBBBBBII", 0, 0xFE, 0xFF, 0xFF, 0x0C, 0xFE, 0xFF, 0xFF, first,
                               total - first)
    mbr[510:512] = b"\x55\xaa"
    with open(path, "wb") as f:
        f.truncate(size_bytes)
        f.write(mbr)
    return total - first


def to_crlf(data: bytes) -> bytes:
    return data.replace(b"\r\n", b"\n").replace(b"\n", b"\r\n")


# ---------------------------------------------------------------- runner

class Runner:
    def __init__(self, execute: bool, work: str):
        self.execute = execute
        self.work = work
        self.log_path = os.path.join(work, "MANIFEST.txt")

    def note(self, msg: str) -> None:
        print(msg)
        if self.execute:
            os.makedirs(self.work, exist_ok=True)
            with open(self.log_path, "a") as f:
                f.write(time.strftime("%Y-%m-%dT%H:%M:%S ") + msg + "\n")

    def run(self, argv: list[str], **kw) -> subprocess.CompletedProcess | None:
        shown = " ".join(_q(a) for a in argv)
        if not self.execute:
            print(f"  would run: {shown}")
            return None
        self.note(f"run: {shown}")
        return subprocess.run(argv, check=True, **kw)


def _q(a: str) -> str:
    return a if a and all(c.isalnum() or c in "-_./:=,@+%" for c in a) else "'" + a.replace("'", "'\\''") + "'"


def need_tools(names: list[str]) -> None:
    missing = [n for n in names if not shutil.which(n)]
    if missing:
        raise Fail("missing host tools: " + ", ".join(missing))


def sha256_file(path: str) -> str:
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(8 * MIB), b""):
            h.update(chunk)
    return h.hexdigest()


def free_bytes(path: str) -> int:
    d = path
    while not os.path.exists(d):
        d = os.path.dirname(d)
    st = os.statvfs(d)
    return st.f_bavail * st.f_frsize


def fat_put(r: Runner, spec: str, files: dict[str, bytes | str], dirs: list[str]) -> None:
    """Copy into a FAT image (`img@@offset`). Values: bytes (written via a
    temp file) or a host path."""
    for d in dirs:
        r.run(["mmd", "-i", spec, "::/" + d])
    for dst, src in files.items():
        if isinstance(src, bytes):
            if not r.execute:
                print(f"  would write ::/{dst} ({len(src)} bytes)")
                continue
            with tempfile.NamedTemporaryFile(delete=False) as t:
                t.write(src)
            try:
                r.run(["mcopy", "-i", spec, "-o", t.name, "::/" + dst])
            finally:
                os.unlink(t.name)
        else:
            r.run(["mcopy", "-i", spec, "-o", src, "::/" + dst])


# ---------------------------------------------------------------- QEMU

class Qemu:
    def __init__(self, a, run_dir: str):
        self.a = a
        self.run_dir = run_dir
        self.mon = os.path.join(run_dir, "mon.sock")

    def base_argv(self, vars_copy: str) -> list[str]:
        a = self.a
        return [
            "qemu-system-aarch64",
            "-M", "virt,highmem=on,gic-version=3",
            "-accel", a.accel,
            "-cpu", "max,pauth-impdef=on",
            "-smp", str(a.smp), "-m", str(a.mem),
            "-drive", f"if=pflash,format=raw,readonly=on,file={a.edk2_code}",
            "-drive", f"if=pflash,format=raw,file={vars_copy}",
            "-device", "ramfb",
            "-device", "qemu-xhci,id=xhci",
            "-device", "usb-kbd,bus=xhci.0",
            "-device", "usb-tablet,bus=xhci.0",
            "-nic", "none",
            "-display", "none",
            "-serial", f"file:{os.path.join(self.run_dir, 'serial.log')}",
            "-monitor", f"unix:{self.mon},server,nowait",
            "-no-reboot",
        ]

    def target_argv(self, overlay: str, bootindex: int | None = None) -> list[str]:
        """The target disk. ArmVirtQemu's BDS connects only the devices QEMU lists in
        fw_cfg bootorder, so a disk the firmware must see (the desktop boot, where
        m6acpild.efi looks for bootmgfw.efi) needs a bootindex; WinPE jobs need none."""
        bus = self.a.target_bus
        drive = f"if=none,id=sys,format=qcow2,file={overlay},cache=writeback"
        bi = f",bootindex={bootindex}" if bootindex is not None else ""
        if bus == "nvme":
            return ["-drive", drive, "-device", f"nvme,drive=sys,serial=M6SYS{bi}"]
        if bus == "ahci":
            return ["-drive", drive, "-device", "ich9-ahci,id=ahci0", "-device", f"ide-hd,drive=sys,bus=ahci0.0{bi}"]
        if bus == "usb":
            return ["-drive", drive, "-device", f"usb-storage,bus=xhci.0,drive=sys{bi}"]
        raise Fail(f"unknown target bus {bus}")

    def monitor(self, cmd: str) -> str:
        try:
            s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
            s.settimeout(5)
            s.connect(self.mon)
            s.recv(4096)
            s.sendall((cmd + "\n").encode())
            time.sleep(0.5)
            out = s.recv(65536).decode(errors="replace")
            s.close()
            return out
        except OSError as e:
            return f"(monitor: {e})"

    def run(self, r: Runner, argv: list[str], timebox_s: int, screen_every_s: int, powerdown: bool) -> str:
        """Run QEMU to exit or timebox. Returns 'exited' / 'powerdown' / 'killed'."""
        shown = " ".join(_q(x) for x in argv)
        if not r.execute:
            print(f"  would run (timebox {timebox_s} s): {shown}")
            return "dry-run"
        r.note(f"qemu (timebox {timebox_s} s): {shown}")
        with open(os.path.join(self.run_dir, "qemu.stderr"), "wb") as err:
            p = subprocess.Popen(argv, stdout=subprocess.DEVNULL, stderr=err)
        t0, next_shot, shot = time.monotonic(), 30.0, 0
        try:
            while p.poll() is None:
                el = time.monotonic() - t0
                if screen_every_s and el >= next_shot:
                    self.monitor(f"screendump {os.path.join(self.run_dir, f'screen-{shot:04d}.png')} -f png")
                    shot += 1
                    next_shot += screen_every_s
                if el > timebox_s:
                    break
                time.sleep(2)
            if p.poll() is not None:
                return "exited"
            self.monitor(f"screendump {os.path.join(self.run_dir, 'screen-timebox.png')} -f png")
            if powerdown:
                r.note("timebox reached: system_powerdown, 300 s grace")
                self.monitor("system_powerdown")
                try:
                    p.wait(300)
                    return "powerdown"
                except subprocess.TimeoutExpired:
                    pass
            r.note("stopping QEMU (monitor quit)")
            self.monitor("quit")
            try:
                p.wait(30)
            except subprocess.TimeoutExpired:
                p.kill()
                p.wait()
            return "killed"
        finally:
            if p.poll() is None:
                p.kill()
                p.wait()


# ---------------------------------------------------------------- steps

def paths(a) -> dict:
    w = a.work
    return {
        "boot": os.path.join(w, "m6pe-boot.img"),
        "stage": os.path.join(w, "overlay-stage.qcow2"),
        "stage_meta": os.path.join(w, "overlay-stage.json"),
        "selftest": os.path.join(w, "overlay-selftest.qcow2"),
        "loader": os.path.join(w, "m6acpild-disk.img"),
    }


def check_common(a, need_image=True) -> None:
    if os.path.realpath(a.work).startswith(os.path.realpath(REPO) + os.sep):
        raise Fail("work directory must be outside the repository")
    if need_image:
        if not os.path.isfile(a.image):
            raise Fail(f"image not found: {a.image}")
        lay = check_target_layout(a.image)
        print(f"target {a.image}: ESP p1 at LBA {lay['esp']['first']}, Windows NTFS p{lay['windows']['index']}"
              f" ({lay['partitions']} partitions) [read-only check]")
    for f in ("edk2_code", "edk2_vars"):
        if not os.path.isfile(getattr(a, f)):
            raise Fail(f"{f}: not found: {getattr(a, f)}")


def check_pkg(a) -> list[str]:
    sysf = os.path.join(a.pkg, "m6input.sys")
    inf = os.path.join(a.pkg, "m6input.inf")
    for f in (sysf, inf):
        if not os.path.isfile(f):
            raise Fail(f"driver package incomplete: {f} (run tools/build-driver.sh and image/sign-driver.sh)")
    with open(sysf, "rb") as f:
        data = f.read()
    pe = struct.unpack_from("<I", data, 0x3C)[0]
    opt = pe + 24
    magic = struct.unpack_from("<H", data, opt)[0]
    sec_dir = opt + (144 if magic == 0x20B else 128)
    cert_off, cert_len = struct.unpack_from("<II", data, sec_dir)
    if not cert_len:
        if not a.allow_unsigned:
            raise Fail(f"{sysf} has no Authenticode signature (image/sign-driver.sh); --allow-unsigned overrides")
        print(f"warning: {sysf} is unsigned; testsigning mode still needs a signature [?]")
    out = [sysf, inf]
    reg = os.path.join(a.pkg, "m6input-cert.reg")
    if os.path.isfile(reg):
        out.append(reg)
    return out


def make_vars(r: Runner, a, run_dir: str) -> str:
    v = os.path.join(run_dir, "vars.fd")
    if r.execute:
        shutil.copyfile(a.edk2_vars, v)
    return v


def make_payload(r: Runner, a, run_dir: str, job: str, pkg_files: list[str]) -> str:
    img = os.path.join(run_dir, f"payload-{job}.img")
    spec = f"{img}@@1M"
    size = a.payload_mib * MIB
    if r.execute:
        sectors = write_mbr_image(img, size)
    else:
        sectors = (size - MIB) // SECTOR
        print(f"  would write MBR image {img} ({a.payload_mib} MiB)")
    r.run(["mformat", "-i", spec, "-F", "-T", str(sectors), "-h", "64", "-s", "32", "-v", "M6INPKG", "::"])
    files: dict[str, bytes | str] = {
        "M6INPKG.TAG": f"m6input image job {job}\r\n".encode(),
        "job.cmd": to_crlf(open(os.path.join(WINPE_DIR, f"{job}.cmd"), "rb").read()),
        "common.cmd": to_crlf(open(os.path.join(WINPE_DIR, "common.cmd"), "rb").read()),
    }
    for f in pkg_files:
        files["pkg/" + os.path.basename(f)] = f
    fat_put(r, spec, files, ["pkg", "out"])
    return img


def read_payload_out(r: Runner, img: str, run_dir: str) -> str:
    dest = os.path.join(run_dir, "out")
    if not r.execute:
        print(f"  would copy ::/out from {img} to {dest}")
        return dest
    os.makedirs(dest, exist_ok=True)
    subprocess.run(["mcopy", "-s", "-n", "-o", "-i", f"{img}@@1M", "::/out/*", dest + "/"], check=False)
    return dest


def text_of(path: str) -> str:
    try:
        data = open(path, "rb").read()
    except FileNotFoundError:
        return ""
    if data[:2] in (b"\xff\xfe", b"\xfe\xff") or data[1:2] == b"\0":
        return data.decode("utf-16", errors="replace")
    return data.decode("latin-1")


def last_marker(path: str, prefix: str) -> str:
    lines = [ln.strip() for ln in text_of(path).splitlines() if ln.strip().startswith(prefix)]
    return lines[-1] if lines else f"{prefix}-MISSING"


def winpe_job(r: Runner, a, job: str, overlay: str, pkg_files: list[str], marker: str, log_name: str) -> str:
    run_dir = os.path.join(a.work, f"run-{job}-{time.strftime('%Y%m%d-%H%M%S')}")
    if r.execute:
        os.makedirs(run_dir)
    p = paths(a)
    if r.execute and not os.path.isfile(p["boot"]):
        raise Fail(f"{p['boot']} missing: run the winpe step first")
    payload = make_payload(r, a, run_dir, job, pkg_files)
    q = Qemu(a, run_dir)
    argv = q.base_argv(make_vars(r, a, run_dir))
    argv += ["-drive", f"if=none,id=boot,format=raw,file={p['boot']},snapshot=on",
             "-device", "virtio-blk-pci,drive=boot,bootindex=0"]
    argv += q.target_argv(overlay)
    argv += ["-drive", f"if=none,id=pkg,format=raw,file={payload}", "-device", "usb-storage,bus=xhci.0,drive=pkg"]
    how = q.run(r, argv, a.winpe_timebox, a.screens, powerdown=False)
    out = read_payload_out(r, payload, run_dir)
    if not r.execute:
        return "dry-run"
    result = last_marker(os.path.join(out, log_name), marker)
    r.note(f"{job}: QEMU {how}; result: {result}")
    return result


def pkg_hashes(files: list[str]) -> dict[str, str]:
    return {os.path.basename(f): sha256_file(f) for f in files}


def read_meta(path: str) -> dict:
    with open(path) as f:
        return json.load(f)


def write_meta(path: str, meta: dict) -> None:
    tmp = path + ".tmp"
    with open(tmp, "w") as f:
        json.dump(meta, f, indent=1)
        f.flush()
        os.fsync(f.fileno())
    os.replace(tmp, path)


def commit_refusals(meta: dict, stage_sha256: str | None, skip_selftest: bool) -> list[str]:
    """Why `commit` must not run, from overlay-stage.json and the stage overlay's current hash.

    Pure (tested by selfcheck). Empty list: the stage and self-test conditions hold.
    """
    out = []
    if meta.get("stage_result") != "M6STAGE-OK":
        out.append(f"the stage job did not report M6STAGE-OK (recorded: {meta.get('stage_result')})")
    if skip_selftest:
        return out
    st = meta.get("selftest")
    if not isinstance(st, dict) or st.get("result") != "PASS":
        got = st.get("result") if isinstance(st, dict) else None
        out.append(f"no self-test PASS is recorded for this stage (recorded: {got}); run selftest, "
                   "or pass --skip-selftest with --owner-ok")
        return out
    if not stage_sha256 or st.get("stage_sha256") != stage_sha256:
        out.append("overlay-stage.qcow2 changed since the self-test passed (SHA-256 differs)")
    if st.get("packages") != meta.get("packages") or not meta.get("packages"):
        out.append("the self-test PASS was for another package than the one staged")
    return out


def step_winpe(r: Runner, a) -> None:
    need_tools(["mcopy", "mformat", "mmd", "mdir", "wimlib-imagex"])
    p = paths(a)
    if not os.path.isfile(a.winpe_base):
        raise Fail(f"WinPE base not found: {a.winpe_base} (build it from your own Windows ARM64 media; docs/IMAGE.md)")
    base_spec = f"{a.winpe_base}@@1M"
    tree = os.path.join(a.work, "winpe-tree")
    r.note(f"winpe: base {a.winpe_base}")
    if r.execute:
        if os.path.exists(tree):
            shutil.rmtree(tree)
        os.makedirs(tree)
        top = subprocess.run(["mdir", "-b", "-i", base_spec, "::/"], check=True, capture_output=True,
                             text=True).stdout.split()
    else:
        top = ["::/EFI", "::/boot", "::/sources"]
    for t in top:
        r.run(["mcopy", "-s", "-n", "-m", "-i", base_spec, t, tree + "/"])
    wim = os.path.join(tree, "sources", "boot.wim")
    if r.execute and not os.path.isfile(wim):
        cands = [os.path.join(d, f) for d, _, fs in os.walk(tree) for f in fs if f.lower() == "boot.wim"]
        if len(cands) != 1:
            raise Fail("boot.wim not found in the WinPE base")
        wim = cands[0]
    scripts = os.path.join(a.work, "winpe-scripts")
    cmds = (f"add '{scripts}/winpeshl.ini' /Windows/System32/winpeshl.ini\n"
            f"add '{scripts}/m6boot.cmd' /Windows/System32/m6boot.cmd\n")
    if r.execute:
        os.makedirs(scripts, exist_ok=True)
        for n in ("winpeshl.ini", "m6boot.cmd"):
            with open(os.path.join(WINPE_DIR, n), "rb") as f, open(os.path.join(scripts, n), "wb") as g:
                g.write(to_crlf(f.read()))
        r.note("wimlib update commands: " + cmds.replace("\n", "; "))
        subprocess.run(["wimlib-imagex", "update", wim, "1"], input=cmds.encode(), check=True)
    else:
        print(f"  would run: wimlib-imagex update {wim} 1   <<< {cmds!r}")
    tree_bytes = (sum(os.path.getsize(os.path.join(d, f)) for d, _, fs in os.walk(tree) for f in fs)
                  if r.execute else 560 * MIB)
    size = ((tree_bytes + 96 * MIB) // MIB + 1) * MIB
    if r.execute:
        first, last = write_gpt_image(p["boot"], size, "M6PEBOOT", b"m6input-winpe-boot")
    else:
        first, last = MIB // SECTOR, size // SECTOR - MIB // SECTOR - 1
        print(f"  would write GPT image {p['boot']} ({size // MIB} MiB)")
    spec = f"{p['boot']}@@1M"
    r.run(["mformat", "-i", spec, "-F", "-T", str(last - first + 1), "-c", "8", "-h", "64", "-s", "32",
           "-v", "M6PEBOOT", "::"])
    for t in top:
        r.run(["mcopy", "-s", "-m", "-i", spec, os.path.join(tree, os.path.basename(t.rstrip("/"))), "::/"])
    if r.execute:
        shutil.rmtree(tree)
        r.note(f"winpe: {p['boot']} sha256 {sha256_file(p['boot'])}")


def step_stage(r: Runner, a) -> None:
    need_tools(["qemu-system-aarch64", "qemu-img", "mcopy", "mformat", "mmd"])
    check_common(a)
    pkg = check_pkg(a)
    p = paths(a)
    if os.path.exists(p["stage"]) and not a.force_new_overlay:
        raise Fail(f"{p['stage']} exists (an earlier stage); --force-new-overlay discards it")
    if r.execute and free_bytes(a.work) < 4 << 30:
        raise Fail("less than 4 GiB free for the work directory")
    packages = {}
    if r.execute:
        os.makedirs(a.work, exist_ok=True)
        r.note(f"stage: hashing {a.image} (read only)")
        before = sha256_file(a.image)
        r.note(f"stage: raw image sha256 {before}")
        packages = pkg_hashes(pkg)
        for name, h in packages.items():
            r.note(f"stage: package {name} sha256 {h}")
    r.run(["qemu-img", "create", "-f", "qcow2", "-b", os.path.abspath(a.image), "-F", "raw", p["stage"]])
    if r.execute:
        write_meta(p["stage_meta"], {"backing": os.path.abspath(a.image), "backing_sha256": before,
                                     "created": time.strftime("%Y-%m-%dT%H:%M:%S"),
                                     "packages": packages, "allow_unsigned": bool(a.allow_unsigned),
                                     "stage_result": "RUNNING"})
    result = winpe_job(r, a, "stage", p["stage"], pkg, "M6STAGE-", "stage.log")
    if r.execute:
        meta = read_meta(p["stage_meta"])
        meta["stage_result"] = result
        write_meta(p["stage_meta"], meta)
    if r.execute and result != "M6STAGE-OK":
        raise Fail(f"stage failed: {result} (logs in {a.work}/run-stage-*/out)")


HID_PARENT_IDS = ("NTAS2040", "VID_1209&PID_0001")


def hid_collection(dump: str, col: str) -> str:
    """From a `reg query ...\\Enum\\HID /s` dump, the value lines of the device
    instance key(s) of our collection `col`. hidclass names a child after the
    VID/PID (HID\\VID_1209&PID_0001&Col01) or, for an ACPI parent, after its _HID
    (HID\\NTAS2040&Col01); accept both. Pure (tested by selfcheck)."""
    out, take = [], False
    for ln in dump.splitlines():
        if ln.startswith("HKEY_"):
            parts = ln.split("\\")
            take = False
            if len(parts) >= 3 and parts[-3].upper() == "HID":
                dev = parts[-2].upper()
                take = dev.endswith("&" + col.upper()) and any(p in dev for p in HID_PARENT_IDS)
            if take:
                out.append(ln)
        elif take:
            out.append(ln)
    return "\n".join(out)


def judge_selftest(out_dir: str) -> tuple[bool, list[str]]:
    """Read the inspect job's reg dumps and decide. Pure (tested by selfcheck)."""
    notes, ok = [], True
    sel = text_of(os.path.join(out_dir, "select.txt"))
    cur = 1
    for ln in sel.splitlines():
        parts = ln.split()
        if len(parts) == 3 and parts[0] == "Current":
            cur = int(parts[2], 16)
    cs = f"ControlSet{cur:03d}"
    acpi = text_of(os.path.join(out_dir, f"{cs}-enum-acpi.txt"))

    def val(text: str, name: str) -> str | None:
        for ln in text.splitlines():
            parts = ln.split(None, 2)
            if len(parts) == 3 and parts[0] == name:
                return parts[2].strip()
        return None

    def dword(text: str, name: str) -> int | None:
        v = val(text, name)
        try:
            return int(v.split()[-1], 16) if v else None
        except ValueError:
            return None

    def check(cond: bool, msg: str, required: bool = True) -> None:
        nonlocal ok
        notes.append(("PASS " if cond else ("FAIL " if required else "WARN ")) + msg)
        if required and not cond:
            ok = False

    svc = val(acpi, "Service")
    check(svc is not None and svc.split()[-1].lower() == "m6input", f"{cs} ACPI\\NTAS2040 Service = {svc}")
    cf = dword(acpi, "ConfigFlags")
    check(cf == 0, f"ACPI\\NTAS2040 ConfigFlags = {cf} (0: installed, no reinstall/fail flags)")
    mode = dword(acpi, "M6InputMode")
    check(mode == 2, f"M6InputMode = {mode} (2: self-test source started)")
    reads = dword(acpi, "M6InputReads") or 0
    check(reads > 0, f"M6InputReads = {reads} (hidclass read reports)")
    hid_dump = text_of(os.path.join(out_dir, f"{cs}-enum-hid.txt"))
    for col, svc_want, req in (("Col01", "kbdhid", True), ("Col02", "mouhid", True), ("Col03", "mouhid", True),
                               ("Col04", None, False)):
        t = hid_collection(hid_dump, col) or text_of(os.path.join(out_dir, f"{cs}-hid-{col}.txt"))
        s = val(t, "Service")
        if svc_want:
            check(s is not None and s.split()[-1].lower() == svc_want, f"HID {col} Service = {s}", req)
        else:
            check(bool(t.strip()) and "ERROR" not in t, f"HID {col} (consumer control) enumerated", req)
    caps = dword(acpi, "M6InputCapsToggles") or 0
    check(caps >= 2, f"M6InputCapsToggles = {caps} (kbdhid sent Caps Lock LED reports: the bitmap keyboard "
          "is processed end to end) [?]", required=False)
    done = dword(acpi, "M6SelfTestDone")
    check(done == 1, f"M6SelfTestDone = {done}", required=False)
    return ok, notes


def step_selftest(r: Runner, a) -> None:
    need_tools(["qemu-system-aarch64", "qemu-img", "mcopy", "mformat", "mmd"])
    check_common(a)
    pkg = check_pkg(a)
    p = paths(a)
    loader = a.loader
    if not os.path.isfile(loader):
        raise Fail(f"{loader} missing (tools/build-efi.sh)")
    if r.execute and not os.path.isfile(p["stage"]):
        raise Fail("no overlay-stage.qcow2: run the stage step first")
    if r.execute and free_bytes(a.work) < 12 << 30:
        raise Fail("less than 12 GiB free: the desktop boot writes into overlay-selftest")
    stage_sha = None
    if r.execute:
        if not os.path.isfile(p["stage_meta"]):
            raise Fail("no overlay-stage.json: run the stage step first")
        meta = read_meta(p["stage_meta"])
        if meta.get("stage_result") != "M6STAGE-OK":
            raise Fail(f"the stage job did not report M6STAGE-OK ({meta.get('stage_result')}): stage again")
        if pkg_hashes(pkg) != meta.get("packages"):
            raise Fail(f"{a.pkg} is not the package that was staged (hashes differ): stage again")
        r.note("selftest: hashing overlay-stage.qcow2")
        stage_sha = sha256_file(p["stage"])
        meta["selftest"] = {"result": "RUNNING", "stage_sha256": stage_sha,
                            "packages": meta.get("packages"),
                            "started": time.strftime("%Y-%m-%dT%H:%M:%S")}
        write_meta(p["stage_meta"], meta)
    if os.path.exists(p["selftest"]):
        r.run(["rm", "-f", p["selftest"]])
    r.run(["qemu-img", "create", "-f", "qcow2", "-b", p["stage"], "-F", "qcow2", p["selftest"]])

    res = winpe_job(r, a, "selftest-prep", p["selftest"], [], "M6PREP-", "prep.log")
    if r.execute and res != "M6PREP-OK":
        raise Fail(f"selftest-prep failed: {res}")

    run_dir = os.path.join(a.work, f"run-desktop-{time.strftime('%Y%m%d-%H%M%S')}")
    if r.execute:
        os.makedirs(run_dir)
    ldisk = os.path.join(run_dir, "loader.img")
    if r.execute:
        sectors = write_mbr_image(ldisk, 34 * MIB)
    else:
        sectors = 33 * MIB // SECTOR
    lspec = f"{ldisk}@@1M"
    r.run(["mformat", "-i", lspec, "-F", "-T", str(sectors), "-h", "64", "-s", "32", "-v", "M6ACPILD", "::"])
    fat_put(r, lspec, {"EFI/BOOT/BOOTAA64.EFI": loader}, ["EFI", "EFI/BOOT"])
    q = Qemu(a, run_dir)
    argv = q.base_argv(make_vars(r, a, run_dir))
    argv += ["-drive", f"if=none,id=ldr,format=raw,file={ldisk},readonly=on",
             "-device", "virtio-blk-pci,drive=ldr,bootindex=0"]
    argv += q.target_argv(p["selftest"], bootindex=1)
    how = q.run(r, argv, a.desktop_timebox, a.screens, powerdown=True)
    r.note(f"desktop self-test boot: QEMU {how}")

    res = winpe_job(r, a, "inspect", p["selftest"], [], "M6INSPECT-", "inspect.log")
    if not r.execute:
        return
    if res != "M6INSPECT-OK":
        raise Fail(f"inspect failed: {res}")
    runs = sorted(d for d in os.listdir(a.work) if d.startswith("run-inspect-"))
    ok, notes = judge_selftest(os.path.join(a.work, runs[-1], "out"))
    for n in notes:
        r.note("selftest: " + n)
    r.note("selftest: " + ("PASS" if ok else "FAIL"))
    after = sha256_file(p["stage"])
    if after != stage_sha:
        ok = False
        r.note("selftest: FAIL overlay-stage.qcow2 changed during the self-test")
    meta = read_meta(p["stage_meta"])
    meta["selftest"] = {"result": "PASS" if ok else "FAIL", "stage_sha256": stage_sha,
                        "packages": meta.get("packages"), "run": runs[-1],
                        "finished": time.strftime("%Y-%m-%dT%H:%M:%S")}
    write_meta(p["stage_meta"], meta)
    if not a.keep:
        os.unlink(p["selftest"])
        r.note("selftest: overlay-selftest.qcow2 removed (throwaway)")
    if not ok:
        raise Fail("self-test failed; overlay-stage is unchanged")


def step_commit(r: Runner, a) -> None:
    need_tools(["qemu-img"])
    check_common(a)
    p = paths(a)
    if a.owner_ok != OWNER_PHRASE:
        raise Fail(f"commit writes {a.image} in place. It needs the owner's OK in chat, then "
                   f"--owner-ok {OWNER_PHRASE}")
    if not os.path.isfile(p["stage"]) or not os.path.isfile(p["stage_meta"]):
        raise Fail("no staged overlay to commit")
    if os.path.exists(p["selftest"]):
        raise Fail("overlay-selftest.qcow2 still exists (it would be invalidated): remove it first")
    meta = read_meta(p["stage_meta"])
    r.note("commit: hashing overlay-stage.qcow2")
    refusals = commit_refusals(meta, sha256_file(p["stage"]), a.skip_selftest)
    if refusals:
        raise Fail("commit refused: " + "; ".join(refusals))
    if a.skip_selftest:
        r.note("commit: --skip-selftest: committing WITHOUT a recorded self-test PASS (owner's decision)")
    else:
        r.note(f"commit: self-test PASS recorded for this overlay ({meta['selftest'].get('run')})")
    if meta["backing"] != os.path.abspath(a.image):
        raise Fail(f"overlay backing {meta['backing']} is not {a.image}")
    info = json.loads(subprocess.run(["qemu-img", "info", "--output=json", p["stage"]], check=True,
                                     capture_output=True, text=True).stdout)
    if os.path.abspath(info.get("full-backing-filename", info.get("backing-filename", ""))) != meta["backing"]:
        raise Fail(f"qemu-img reports another backing file: {info.get('backing-filename')}")
    r.note(f"commit: hashing {a.image} before")
    before = sha256_file(a.image)
    if before != meta["backing_sha256"]:
        raise Fail("the raw image changed since the overlay was created; refusing")
    r.note(f"commit: before sha256 {before}")
    if not r.execute:
        print(f"  would run: qemu-img commit -f qcow2 {p['stage']}")
        return
    r.run(["qemu-img", "commit", "-f", "qcow2", p["stage"]])
    after = sha256_file(a.image)
    r.note(f"commit: after sha256 {after}")
    os.unlink(p["stage"])
    r.note("commit: overlay-stage.qcow2 removed; the AHCI store needs a re-upload at the next launch")


def step_plan(r: Runner, a) -> None:
    print("m6img plan (nothing is written without --execute):")
    print(f"  image       {a.image}")
    print(f"  work        {a.work}")
    print(f"  winpe base  {a.winpe_base}")
    print(f"  package     {a.pkg}")
    print(f"  loader      {a.loader}")
    print(f"  edk2        {a.edk2_code} (+ vars copy of {a.edk2_vars})")
    print(f"  QEMU        accel {a.accel}, {a.smp} CPUs, {a.mem} MiB, target bus {a.target_bus}")
    for name, fn in (("winpe", step_winpe), ("stage", step_stage), ("selftest", step_selftest)):
        print(f"\n== {name}")
        try:
            fn(r, a)
        except Fail as e:
            print(f"  (precondition not met now: {e})")
    print(f"\n== commit (owner step, --owner-ok {OWNER_PHRASE})")
    print(f"  qemu-img commit -f qcow2 {paths(a)['stage']}   # writes {a.image} in place")


def step_clean(r: Runner, a) -> None:
    if os.path.realpath(a.work) in ("/", os.path.realpath(os.path.expanduser("~"))):
        raise Fail("refusing to remove that directory")
    if os.path.exists(paths(a)["stage"]) and not a.force:
        raise Fail("work dir holds overlay-stage.qcow2 (uncommitted staging); --force removes it anyway")
    r.run(["rm", "-rf", a.work])


# ---------------------------------------------------------------- selfcheck

def selfcheck() -> int:
    fails = 0

    def ck(cond, msg):
        nonlocal fails
        print(("ok   " if cond else "FAIL ") + msg)
        if not cond:
            fails += 1

    with tempfile.TemporaryDirectory() as d:
        img = os.path.join(d, "g.img")
        first, last = write_gpt_image(img, 64 * MIB, "M6PEBOOT", b"x")
        parts = read_gpt(img)
        ck(len(parts) == 1 and parts[0]["first"] == 2048 and parts[0]["last"] == last, "GPT writer round trip")
        with open(img, "rb") as f:
            f.seek(SECTOR)
            h = bytearray(f.read(92))
        crc = struct.unpack_from("<I", h, 16)[0]
        h[16:20] = b"\0\0\0\0"
        ck(binascii.crc32(bytes(h)) & 0xFFFFFFFF == crc, "GPT header CRC")
        with open(img, "rb") as f:
            f.seek(64 * MIB - SECTOR)
            ck(f.read(8) == b"EFI PART", "backup GPT header at the last LBA")
        write_gpt_image(os.path.join(d, "h.img"), 64 * MIB, "M6PEBOOT", b"x")
        ck(open(img, "rb").read(2 * MIB) == open(os.path.join(d, "h.img"), "rb").read(2 * MIB),
           "GPT writer reproducible")
        m = os.path.join(d, "m.img")
        n = write_mbr_image(m, 32 * MIB)
        b = open(m, "rb").read(512)
        ck(b[510:] == b"\x55\xaa" and b[450] == 0x0C and struct.unpack_from("<II", b, 454) == (2048, n),
           "MBR writer")
        # Layout checks refuse a disk whose partition 1 is not an ESP.
        try:
            check_target_layout(img)
            ck(False, "layout check refuses a non-ESP partition 1")
        except Fail:
            ck(True, "layout check refuses a non-ESP partition 1")
        # Judge: synthetic reg dumps.
        out = os.path.join(d, "out")
        os.makedirs(out)
        open(os.path.join(out, "select.txt"), "w").write(
            "HKEY_LOCAL_MACHINE\\M6SYS\\Select\n    Current    REG_DWORD    0x1\n")
        acpi = ("HKEY_LOCAL_MACHINE\\M6SYS\\ControlSet001\\Enum\\ACPI\\NTAS2040\\0\n"
                "    Service    REG_SZ    m6input\n    ConfigFlags    REG_DWORD    0x0\n\n"
                "HKEY_LOCAL_MACHINE\\M6SYS\\ControlSet001\\Enum\\ACPI\\NTAS2040\\0\\Device Parameters\n"
                "    M6InputMode    REG_DWORD    0x2\n    M6InputReads    REG_DWORD    0x1e0\n"
                "    M6InputCapsToggles    REG_DWORD    0x3c\n    M6SelfTestDone    REG_DWORD    0x1\n")
        open(os.path.join(out, "ControlSet001-enum-acpi.txt"), "w", encoding="utf-16").write(acpi)
        for col, s in (("Col01", "kbdhid"), ("Col02", "mouhid"), ("Col03", "mouhid"), ("Col04", "")):
            open(os.path.join(out, f"ControlSet001-hid-{col}.txt"), "w").write(
                f"HKEY_LOCAL_MACHINE\\...\\{col}\\1\n" + (f"    Service    REG_SZ    {s}\n" if s else "    x\n"))
        ok, notes = judge_selftest(out)
        ck(ok and all(not x.startswith("FAIL") for x in notes), "judge passes a good synthetic dump")
        open(os.path.join(out, "ControlSet001-hid-Col01.txt"), "w").write("ERROR: not found\n")
        ok, _ = judge_selftest(out)
        ck(not ok, "judge fails without the kbdhid collection")
        # hidclass naming the children after the ACPI parent (first M6 run).
        for col in ("Col01", "Col02", "Col03", "Col04"):
            os.unlink(os.path.join(out, f"ControlSet001-hid-{col}.txt"))
        dump = "".join(
            f"HKEY_LOCAL_MACHINE\\M6SYS\\ControlSet001\\Enum\\HID\\NTAS2040&{c}\\3&30b6f359&0&000{i}\n"
            f"    Service    REG_SZ    {s}\n    ConfigFlags    REG_DWORD    0x0\n\n"
            f"HKEY_LOCAL_MACHINE\\M6SYS\\ControlSet001\\Enum\\HID\\NTAS2040&{c}\\3&30b6f359&0&000{i}\\Device Parameters\n"
            "    FlipFlopWheel    REG_DWORD    0x0\n\n"
            for i, (c, s) in enumerate((("Col01", "kbdhid"), ("Col02", "mouhid"), ("Col03", "mouhid"),
                                        ("Col04", "HidServ"))))
        dump += ("HKEY_LOCAL_MACHINE\\M6SYS\\ControlSet001\\Enum\\HID\\VID_045E&PID_0001&Col01\\1\n"
                 "    Service    REG_SZ    mouhid\n")
        open(os.path.join(out, "ControlSet001-enum-hid.txt"), "w", encoding="utf-16").write(dump)
        ok, notes = judge_selftest(out)
        ck(ok and all(not x.startswith("FAIL") for x in notes), "judge finds HID\\NTAS2040&Col0N children")
        ck("kbdhid" in hid_collection(dump, "Col01") and "VID_045E" not in hid_collection(dump, "Col01"),
           "hid_collection ignores other devices' collections")
    # Commit gate: a stage without a recorded self-test PASS for this overlay and package is refused.
    pk = {"m6input.sys": "aa", "m6input.inf": "bb"}
    good = {"stage_result": "M6STAGE-OK", "packages": pk,
            "selftest": {"result": "PASS", "stage_sha256": "s1", "packages": dict(pk)}}
    ck(commit_refusals(good, "s1", False) == [], "commit gate: PASS for this overlay and package")
    ck(commit_refusals(dict(good, selftest={"result": "FAIL", "stage_sha256": "s1", "packages": pk}),
                       "s1", False) != [], "commit gate: refuses a FAIL")
    ck(commit_refusals(dict(good, selftest={"result": "RUNNING", "stage_sha256": "s1", "packages": pk}),
                       "s1", False) != [], "commit gate: refuses an interrupted self-test")
    ck(commit_refusals({k: v for k, v in good.items() if k != "selftest"}, "s1", False) != [],
       "commit gate: refuses a stage that was never self-tested (or whose selftest overlay was deleted)")
    ck(commit_refusals(good, "s2", False) != [], "commit gate: refuses a stage overlay changed since PASS")
    ck(commit_refusals(dict(good, packages={"m6input.sys": "cc", "m6input.inf": "bb"}), "s1", False) != [],
       "commit gate: refuses a PASS for another package")
    ck(commit_refusals(dict(good, stage_result="M6STAGE-FAIL"), "s1", True) != [],
       "commit gate: --skip-selftest still refuses a failed stage")
    ck(commit_refusals({"stage_result": "M6STAGE-OK", "packages": pk}, None, True) == [],
       "commit gate: --skip-selftest drops only the self-test condition")
    for n in ("m6boot.cmd", "winpeshl.ini", "common.cmd", "stage.cmd", "selftest-prep.cmd", "inspect.cmd"):
        t = open(os.path.join(WINPE_DIR, n), "rb").read()
        ck(t.isascii() and b"\r" not in t, f"winpe/{n}: ASCII, LF in the repo (CRLF on the payload)")
    ck(to_crlf(b"a\nb\r\nc") == b"a\r\nb\r\nc", "CRLF conversion")
    stage = open(os.path.join(WINPE_DIR, "stage.cmd")).read()
    ck("/ForceUnsigned" in stage and "testsigning on" in stage, "stage.cmd: DISM /ForceUnsigned + testsigning")
    ck("M6Input" in open(os.path.join(WINPE_DIR, "selftest-prep.cmd")).read(), "selftest-prep sets Control\\M6Input")
    drv = open(os.path.join(REPO, "driver", "src", "m6input.c")).read()
    ck("Control\\\\\\\\M6Input" in drv or "Control\\\\M6Input" in drv,
       "driver reads the same Control\\M6Input switch")
    print(f"selfcheck: {'ok' if not fails else f'{fails} failure(s)'}")
    return 1 if fails else 0


# ---------------------------------------------------------------- main

def main(argv=None) -> int:
    dflt = platform_defaults()
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("step", nargs="?", default="plan",
                    choices=("plan", "winpe", "stage", "selftest", "commit", "clean", "selfcheck"))
    ap.add_argument("--execute", action="store_true", help="really do it (default: print the plan only)")
    ap.add_argument("--image", default=dflt["image"])
    ap.add_argument("--work", default=dflt["work"])
    ap.add_argument("--winpe-base", default=dflt["winpe_base"])
    ap.add_argument("--pkg", default=os.path.join(REPO, "out", "pkg"),
                    help="dir with the signed m6input.sys + m6input.inf (+ optional m6input-cert.reg)")
    ap.add_argument("--loader", default=os.path.join(REPO, "out", "efi", "m6acpild.efi"))
    ap.add_argument("--edk2-code", default=dflt["edk2_code"])
    ap.add_argument("--edk2-vars", default=dflt["edk2_vars"])
    ap.add_argument("--accel", default="tcg,thread=multi,tb-size=1024")
    ap.add_argument("--smp", type=int, default=4)
    ap.add_argument("--mem", type=int, default=4096)
    ap.add_argument("--target-bus", default="nvme", choices=("nvme", "ahci", "usb"))
    ap.add_argument("--payload-mib", type=int, default=128)
    ap.add_argument("--winpe-timebox", type=int, default=1500)
    ap.add_argument("--desktop-timebox", type=int, default=2700)
    ap.add_argument("--screens", type=int, default=60, help="screendump period in s (0: off)")
    ap.add_argument("--allow-unsigned", action="store_true")
    ap.add_argument("--force-new-overlay", action="store_true")
    ap.add_argument("--keep", action="store_true", help="keep overlay-selftest after the self-test")
    ap.add_argument("--owner-ok", default="")
    ap.add_argument("--skip-selftest", action="store_true",
                    help="commit: do not require a recorded self-test PASS (needs --owner-ok too)")
    ap.add_argument("--force", action="store_true")
    a = ap.parse_args(argv)
    if a.step == "selfcheck":
        return selfcheck()
    r = Runner(a.execute and a.step != "plan", a.work)
    try:
        {"plan": step_plan, "winpe": step_winpe, "stage": step_stage, "selftest": step_selftest,
         "commit": step_commit, "clean": step_clean}[a.step](r, a)
    except Fail as e:
        print(f"m6img: {e}", file=sys.stderr)
        return 1
    except subprocess.CalledProcessError as e:
        print(f"m6img: command failed ({e.returncode}): {' '.join(map(str, e.cmd))}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
