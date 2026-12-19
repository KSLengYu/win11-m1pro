# SPDX-License-Identifier: MIT
"""Shared host helpers for the J804 Windows tools (host and QEMU only; nothing here touches J804).

- QEMU TCG runs of an ARM64 Windows image with screendumps, a disk watchdog and one run at a time;
- FAT payload disks for WinRE jobs (the m6boot.cmd protocol: a volume with \\M6INPKG.TAG and \\job.cmd)
  and reading their out\\ directory back;
- embedded Authenticode test signing with osslsigncode;
- the QEMU-only display SSDT injector (../qemu-display) and a desktop boot through it.

Configuration (environment):
  M6_WORK_DIR       work root for run directories (required by the tools that write runs; keep it
                    outside any repository)
  M6_WINRE_BOOT     the WinRE job boot disk: m6input's `image/m6img.py winpe --winpe-base <WinRE base>`
                    output (work/m6pe-boot.img); docs/IMAGE.md in drivers/m6input
  M6_TESTSIGN_DIR   test certificate directory (key.pem, cert.pem; drivers/m6input/image/make-testcert.sh)
  M6_EDK2_DIR       QEMU's aarch64 edk2 firmware directory (default: Homebrew's share/qemu)
  LLVM              LLVM bin directory (clang, lld-link) for the injector build
  M6_STOP_GIB       free-space stop line on / in GiB (default 10)
  M6_QEMU_LOCK      lock file held for each QEMU run (default <tmp>/m6win-qemu.lock)
"""
from __future__ import annotations

import fcntl
import hashlib
import os
import pathlib
import shutil
import socket
import struct
import subprocess
import sys
import tempfile
import time

HERE = pathlib.Path(__file__).resolve().parent
TOOLS = HERE.parent
WINDOWS = TOOLS.parent
DISPLAY = TOOLS / "qemu-display"
PE_CHECKSUM = WINDOWS / "drivers" / "m6input" / "tools" / "pe_checksum.py"

MIB = 1 << 20
EDK2 = pathlib.Path(os.environ.get("M6_EDK2_DIR", "/opt/homebrew/share/qemu"))
LLVM = pathlib.Path(os.environ.get("LLVM", "/opt/homebrew/opt/llvm/bin"))
LLD = shutil.which("lld-link") or str(LLVM / "lld-link")
STOP_GIB = float(os.environ.get("M6_STOP_GIB", "10"))
WATCH_GIB = STOP_GIB + 0.5
QLOCK = os.environ.get("M6_QEMU_LOCK", os.path.join(tempfile.gettempdir(), "m6win-qemu.lock"))


def die(msg):
    sys.exit(f"m6win: {msg}")


def env_path(name, what, must_exist=True):
    v = os.environ.get(name)
    if not v:
        die(f"set {name} ({what})")
    p = pathlib.Path(v).expanduser()
    if must_exist and not p.exists():
        die(f"{name}={p}: not found ({what})")
    return p


def work_dir(sub):
    d = env_path("M6_WORK_DIR", "work root for run directories, outside any repository", must_exist=False) / sub
    private_dir(d)
    return d


def winre_boot():
    return env_path("M6_WINRE_BOOT", "WinRE job boot disk: m6img.py winpe output")


def sha256(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for blk in iter(lambda: f.read(8 * MIB), b""):
            h.update(blk)
    return h.hexdigest()


def run(cmd, check=True):
    cmd = [str(c) for c in cmd]
    r = subprocess.run(cmd, env=dict(os.environ, MTOOLS_SKIP_CHECK="1"), stdout=subprocess.PIPE,
                       stderr=subprocess.STDOUT)
    out = r.stdout.decode(errors="replace")
    if check and r.returncode:
        die(f"{cmd[0]} failed ({r.returncode}):\n{out[-3000:]}")
    return out


sh = run


def crlf(text: str) -> bytes:
    return text.replace("\r\n", "\n").replace("\n", "\r\n").encode("ascii")


def private_dir(d: pathlib.Path):
    d.mkdir(parents=True, exist_ok=True)
    os.chmod(d, 0o700)


def text_of(path) -> str:
    """A log written by cmd.exe or reg.exe: UTF-16 with a BOM or plain bytes."""
    try:
        data = open(path, "rb").read()
    except FileNotFoundError:
        return ""
    if data[:2] in (b"\xff\xfe", b"\xfe\xff") or data[1:2] == b"\0":
        return data.decode("utf-16", errors="replace")
    return data.decode("latin-1")


def last_marker(path, prefix):
    lines = [ln.strip() for ln in text_of(path).splitlines() if ln.strip().startswith(prefix)]
    return lines[-1] if lines else f"{prefix}MISSING"


def note(log, msg):
    print(msg, flush=True)
    if log:
        with open(log, "a") as f:
            f.write(time.strftime("%Y-%m-%dT%H:%M:%S ") + msg + "\n")


# ---------------------------------------------------------------- disk space

def free_gib():
    st = os.statvfs("/")
    return st.f_bavail * st.f_frsize / (1 << 30)


def disk_gate(when, need_gib=0.0):
    f = free_gib()
    print(f"disk: {f:.1f} GiB free on / ({when})", flush=True)
    if f - need_gib < STOP_GIB:
        die(f"{f:.1f} GiB free on /; this step may use {need_gib:.1f} GiB and the stop line is {STOP_GIB} GiB: stop")
    return f


def du_bytes(p):
    """Allocated bytes (an APFS clone allocates only the blocks that differ from its source)."""
    try:
        return os.stat(p).st_blocks * 512
    except FileNotFoundError:
        return 0


def gib(n):
    return f"{n / (1 << 30):.2f} GiB"


# ---------------------------------------------------------------- test signing

def signing_dir():
    d = pathlib.Path(os.environ.get("M6_TESTSIGN_DIR", "~/.local/share/m6input-testsign")).expanduser()
    if not ((d / "key.pem").is_file() and (d / "cert.pem").is_file()):
        die(f"no test certificate in {d} (drivers/m6input/image/make-testcert.sh; or set M6_TESTSIGN_DIR)")
    return d


def signed_ok(path):
    r = subprocess.run(["osslsigncode", "verify", "-CAfile", str(signing_dir() / "cert.pem"), "-in", str(path)],
                       stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    return r.returncode == 0


def sign_pe(src, dst):
    """Embedded Authenticode (SHA-256) with the test certificate, PE checksum refreshed, verified. The
    signing time is pinned to the certificate's notBefore so that re-signing gives the same bytes."""
    src, dst = pathlib.Path(src), pathlib.Path(dst)
    if src.read_bytes()[:2] != b"MZ":
        die(f"{src}: not a PE image")
    if signed_ok(src):
        shutil.copyfile(src, dst)
        return "already signed with the test certificate"
    d = signing_dir()
    nb = run(["openssl", "x509", "-in", d / "cert.pem", "-noout", "-startdate"]).strip().split("=", 1)[1]
    import email.utils
    t = os.environ.get("M6_SIGN_TIME") or str(int(email.utils.parsedate_to_datetime(
        nb.replace(" GMT", " +0000")).timestamp()))
    dst.unlink(missing_ok=True)
    run(["osslsigncode", "sign", "-certs", d / "cert.pem", "-key", d / "key.pem", "-h", "sha256", "-time", t,
         "-n", f"{src.stem} (test)", "-in", src, "-out", dst])
    run([sys.executable, "-I", PE_CHECKSUM, "--fix", dst])
    run([sys.executable, "-I", PE_CHECKSUM, dst])
    if not signed_ok(dst):
        die(f"{dst}: signature does not verify")
    return f"signed here, sha256 {sha256(dst)}"


# ---------------------------------------------------------------- payload disks

def write_mbr_fat(img: pathlib.Path, mib: int, label: str, files: dict, dirs=()):
    """An MBR disk with one FAT32 partition at 1 MiB holding `files` ({dest: path or bytes})."""
    size = mib * MIB
    with open(img, "wb") as f:
        f.truncate(size)
        mbr = bytearray(512)
        sectors = size // 512 - 2048
        mbr[446:462] = struct.pack("<B3sB3sII", 0, b"\x00\x02\x00", 0x0C, b"\xff\xff\xff", 2048, sectors)
        mbr[440:444] = b"M6PL"
        mbr[510:512] = b"\x55\xaa"
        f.seek(0)
        f.write(mbr)
    spec = f"{img}@@1M"
    run(["mformat", "-i", spec, "-F", "-T", str(sectors), "-h", "64", "-s", "32", "-v", label, "::"])
    for d in dirs:
        run(["mmd", "-i", spec, f"::/{d}"])
    with tempfile.TemporaryDirectory(dir=img.parent) as td:
        for dst, src in files.items():
            if isinstance(src, (bytes, bytearray)):
                tmp = pathlib.Path(td) / dst.replace("/", "_")
                tmp.write_bytes(src)
                src = tmp
            run(["mcopy", "-i", spec, "-o", src, f"::/{dst}"])
    return spec


def read_out(img, dest):
    dest.mkdir(parents=True, exist_ok=True)
    subprocess.run(["mcopy", "-s", "-n", "-o", "-i", f"{img}@@1M", "::/out/*", str(dest) + "/"],
                   env=dict(os.environ, MTOOLS_SKIP_CHECK="1"), check=False)


def job_payload(rd, job_cmd: pathlib.Path, files, dirs, tag="m6win job", mib=256):
    img = rd / f"payload-{job_cmd.stem}.img"
    allf = {"M6INPKG.TAG": f"{tag}\r\n".encode(), "job.cmd": crlf(job_cmd.read_text())}
    allf.update(files)
    write_mbr_fat(img, mib, "M6INPKG", allf, dirs=("out",) + tuple(dirs))
    return img


# ---------------------------------------------------------------- QEMU

class Run:
    """One QEMU TCG guest: argv, monitor, screendumps every `every` s, a disk watchdog every 10 s."""

    def __init__(self, rd: pathlib.Path):
        self.rd = rd
        # A UNIX socket path must stay under 104 bytes: a short private directory.
        self.sockdir = pathlib.Path(tempfile.mkdtemp(prefix="m6q-", dir="/tmp"))
        self.mon = self.sockdir / "mon.sock"
        self.log = rd / "run.log"
        self.max_du = {}

    def shot(self, dest):
        """screendump through the short socket dir (HMP splits a file name at its spaces), then move."""
        tmp = self.sockdir / "s.png"
        self.monitor(f"screendump {tmp} -f png")
        time.sleep(1)
        if tmp.exists():
            shutil.move(str(tmp), str(dest))

    def monitor(self, cmd):
        try:
            s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
            s.settimeout(5)
            s.connect(str(self.mon))
            s.recv(4096)
            s.sendall((cmd + "\n").encode())
            time.sleep(0.5)
            out = s.recv(65536).decode(errors="replace")
            s.close()
            return out
        except OSError as e:
            return f"(monitor: {e})"

    def argv(self, code_fd=None, smp=4, mem=4096):
        code_fd = code_fd or EDK2 / "edk2-aarch64-code.fd"
        vars_fd = self.rd / "vars.fd"
        shutil.copyfile(EDK2 / "edk2-arm-vars.fd", vars_fd)
        return ["qemu-system-aarch64", "-M", "virt,highmem=on,gic-version=3",
                "-accel", "tcg,thread=multi,tb-size=1024", "-cpu", "max,pauth-impdef=on",
                "-smp", str(smp), "-m", str(mem),
                "-drive", f"if=pflash,format=raw,readonly=on,file={code_fd}",
                "-drive", f"if=pflash,format=raw,file={vars_fd}",
                "-device", "ramfb", "-device", "qemu-xhci,id=xhci",
                "-device", "usb-kbd,bus=xhci.0", "-device", "usb-tablet,bus=xhci.0",
                "-nic", "none", "-display", "none", "-serial", f"file:{self.rd / 'serial.log'}",
                "-monitor", f"unix:{self.mon},server,nowait", "-no-reboot"]

    def go(self, argv, timebox, every, powerdown, watch=()):
        """Run to exit or timebox. One QEMU guest at a time (the disk gates assume one run): an exclusive
        lock on QLOCK, refused at once when another run holds it."""
        lk = open(QLOCK, "a")
        try:
            fcntl.flock(lk, fcntl.LOCK_EX | fcntl.LOCK_NB)
        except OSError:
            lk.close()
            die(f"another QEMU run holds {QLOCK}: runs go one at a time")
        try:
            return self._go(argv, timebox, every, powerdown, watch)
        finally:
            fcntl.flock(lk, fcntl.LOCK_UN)
            lk.close()

    def _go(self, argv, timebox, every, powerdown, watch=()):
        note(self.log, "qemu: " + " ".join(argv))
        with open(self.rd / "qemu.stderr", "wb") as err:
            p = subprocess.Popen(argv, stdout=subprocess.DEVNULL, stderr=err)
        t0 = time.monotonic()
        nshot, shot, nwatch = every, 0, 0.0
        how = None
        self.min_free = free_gib()
        try:
            while p.poll() is None:
                el = time.monotonic() - t0
                if every and el >= nshot:
                    self.shot(self.rd / f"shot-{shot:03d}-{int(el):05d}s.png")
                    shot += 1
                    nshot += every
                if el >= nwatch:
                    nwatch += 10
                    self.min_free = min(self.min_free, free_gib())
                    for w in watch:
                        self.max_du[str(w)] = max(self.max_du.get(str(w), 0), du_bytes(w))
                    if free_gib() < WATCH_GIB:
                        how = f"disk-stop ({free_gib():.1f} GiB free < {WATCH_GIB})"
                        note(self.log, f"DISK WATCHDOG: {how}: quitting QEMU")
                        self.monitor("quit")
                        break
                if el > timebox:
                    break
                time.sleep(2)
            if p.poll() is not None and how is None:
                how = "exited"
            elif how is None:
                self.shot(self.rd / f"shot-timebox-{int(time.monotonic() - t0):05d}s.png")
                how = "killed"
                if powerdown:
                    note(self.log, "timebox: system_powerdown, 300 s grace")
                    self.monitor("system_powerdown")
                    try:
                        p.wait(300)
                        how = "powerdown"
                    except subprocess.TimeoutExpired:
                        pass
                if p.poll() is None:
                    self.monitor("quit")
            try:
                p.wait(30)
            except subprocess.TimeoutExpired:
                p.kill()
                p.wait()
        finally:
            if p.poll() is None:
                p.kill()
                p.wait()
            for w in watch:
                self.max_du[str(w)] = max(self.max_du.get(str(w), 0), du_bytes(w))
            shutil.rmtree(self.sockdir, ignore_errors=True)
        el = int(time.monotonic() - t0)
        note(self.log, f"qemu: {how} after {el} s; lowest free space {self.min_free:.1f} GiB; " +
             ", ".join(f"{pathlib.Path(k).name} max {gib(v)}" for k, v in self.max_du.items()))
        return how, el


def winre_job(rd, job_cmd: pathlib.Path, system, files, dirs, marker, logname, timebox=1800, fmt="qcow2"):
    """Boot the WinRE job disk with `system` (the Windows disk, an overlay or a raw clone) on NVMe and a
    payload holding job_cmd + files; read the payload's out\\ back; return the last `marker` line."""
    jd = rd / job_cmd.stem
    jd.mkdir(parents=True, exist_ok=True)
    pl = job_payload(jd, job_cmd, files, dirs)
    r = Run(jd)
    argv = r.argv()
    argv += ["-drive", f"if=none,id=boot,format=raw,file={winre_boot()},snapshot=on",
             "-device", "virtio-blk-pci,drive=boot,bootindex=0",
             "-drive", f"if=none,id=sys,format={fmt},file={system},cache=writeback",
             "-device", "nvme,drive=sys,serial=M6SYS",
             "-drive", f"if=none,id=pkg,format=raw,file={pl}", "-device", "usb-storage,bus=xhci.0,drive=pkg"]
    how, el = r.go(argv, timebox, 0, powerdown=False, watch=(system,))
    read_out(pl, jd / "out")
    pl.unlink(missing_ok=True)
    (jd / "vars.fd").unlink(missing_ok=True)
    res = last_marker(jd / "out" / logname, marker)
    note(r.log, f"{job_cmd.name}: QEMU {how} after {el} s; result {res}")
    return res


# ---------------------------------------------------------------- QEMU display device

def build_inj(rd, hid="AGHN0002"):
    """The QEMU-only SSDT injector (qemu-display/): GOP framebuffer + a reserved UMA pool patched into
    a display device with _HID `hid`, installed, then \\EFI\\BOOT\\BOOTAA64.EFI chain-loaded."""
    t = rd / "inj"
    t.mkdir(parents=True, exist_ok=True)
    asl = (DISPLAY / "gdsp.asl").read_text()
    if hid != "AGHN0002":
        asl = asl.replace('"AGHN0002"', f'"{hid}"')
    (t / "gdsp.asl").write_text(asl)
    shutil.copyfile(DISPLAY / "ssdtinj-w.c", t / "ssdtinj-w.c")
    run(["iasl", "-p", t / "gdsp", t / "gdsp.asl"])
    aml = (t / "gdsp.aml").read_bytes()
    (t / "aml.h").write_text("static unsigned char aml_ssdt[] = {" + ",".join(map(str, aml)) + "};\n")
    run([LLVM / "clang", "--target=aarch64-unknown-windows", "-ffreestanding", "-fno-stack-protector",
         "-fshort-wchar", "-mno-red-zone", "-O2", "-fno-builtin", "-c", t / "ssdtinj-w.c", "-o", t / "ssdtinj-w.o"])
    run([LLD, "/nologo", "/subsystem:efi_application", "/entry:efi_main", "/nodefaultlib", "/machine:arm64",
         "/Brepro", f"/out:{t / 'ssdtinj-w.efi'}", t / "ssdtinj-w.o"])
    return t / "ssdtinj-w.efi"


def desktop(rd, overlay, inj, timebox, every, keys=()):
    """Boot the Windows desktop from `overlay` (qcow2) through the injector; `keys` = [(s, key), ...]
    sent through the monitor at those times after QEMU starts."""
    import threading
    r = Run(rd)
    img = rd / "inj.img"
    write_mbr_fat(img, 34, "SSDTINJ", {"EFI/BOOT/BOOTAA64.EFI": inj}, dirs=("EFI", "EFI/BOOT"))
    argv = r.argv()
    argv += ["-drive", f"if=none,id=inj,format=raw,file={img},snapshot=on",
             "-device", "virtio-blk-pci,drive=inj,bootindex=0",
             "-drive", f"if=none,id=sys,format=qcow2,file={overlay},cache=writeback",
             "-device", "nvme,drive=sys,serial=M6SYS,bootindex=1"]

    def sender():
        t0 = time.monotonic()
        for at, k in keys:
            while time.monotonic() - t0 < at:
                time.sleep(1)
            r.monitor(f"sendkey {k}")
            note(r.log, f"sendkey {k}")

    if keys:
        threading.Thread(target=sender, daemon=True).start()
    how, el = r.go(argv, timebox, every, powerdown=True, watch=(overlay,))
    (rd / "vars.fd").unlink(missing_ok=True)
    img.unlink(missing_ok=True)
    return how, el
