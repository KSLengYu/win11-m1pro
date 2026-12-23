#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Host checks for the J804 Windows profile (targets/j804). Run through `build.sh test`.

Ways this profile can fail that the m6input host tests do not catch, written down first:

kernel-safety
  - a driver call site uses a legacy or executable pool API, or maps MMIO executable or without an
    explicit protection (the rules of tests/check-kernel-safety.py, applied to drivers/m6input).
    The hand-written declaration headers (driver/include) are skipped: a prototype's "ULONG Protect"
    parameter is a declaration, not a mapping.
tools
  - a shell script no longer parses (bash -n), a Python tool no longer parses;
  - the day rule's gate matrix regresses (dayrule.py selftest on fixtures, no real records);
  - the shared library needs the environment at import time (every tool must be able to print its
    usage with nothing configured);
  - a session script starts without its required configuration instead of refusing.
hygiene
  - a file has no SPDX header (except formats that cannot carry a comment, listed below);
  - a file carries a host home path, a private data directory, a capture/research path, a
    publication-embargo banner, an e-mail address, an IPv4 address other than loopback, or a MAC
    address;
  - a binary, a firmware container, a key or certificate, a Python cache or a backup directory is in
    the profile.
builds
  - publication-builds.json no longer matches a fresh build of m6input.sys/.inf (the record is stale).
"""
from __future__ import annotations

import ast
import hashlib
import importlib.util
import json
import os
import pathlib
import re
import subprocess
import sys
import tempfile

PROFILE = pathlib.Path(__file__).resolve().parents[1]
TARGET = PROFILE.parent
REPO = TARGET.parents[1]
M6INPUT = PROFILE / "drivers" / "m6input"
TOOLS = PROFILE / "tools"

NO_COMMENT_FORMATS = {".json", ".ini"}  # .md files follow the repository's convention (no SPDX line)
SKIP_DIRS = {"out", "build", "__pycache__", ".git"}
fails: list[str] = []


def fail(msg):
    print("FAIL " + msg)
    fails.append(msg)


def ok(msg):
    print("ok   " + msg)


def files():
    for p in sorted(TARGET.rglob("*")):
        if p.is_file() and not (set(p.relative_to(TARGET).parts) & SKIP_DIRS):
            yield p


# ---------------------------------------------------------------- kernel-safety

def kernel_safety():
    spec = importlib.util.spec_from_file_location("ks", REPO / "tests" / "check-kernel-safety.py")
    ks = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(ks)
    srcs = sorted((M6INPUT / "driver" / "src").glob("*.[ch]"))
    if not srcs:
        fail("no m6input driver sources found")
    n = 0
    for p in srcs:
        for problem in ks.scan_text(ks.strip_comments_and_strings(p.read_text(errors="replace"))):
            fail(f"{p.relative_to(REPO)}: {problem}")
            n += 1
    # the checker itself must still catch its own bad samples, or a clean result means nothing
    for name, src in ks.BAD_SOURCES.items():
        if not ks.scan_text(ks.strip_comments_and_strings(src)):
            fail(f"kernel-safety rules no longer catch '{name}'")
    if not n:
        ok(f"kernel-safety rules: {len(srcs)} m6input sources clean")


# ---------------------------------------------------------------- tools

def tools():
    for p in files():
        if p.suffix == ".sh" or (p.suffix == "" and p.read_bytes()[:11] == b"#!/bin/bash"):
            r = subprocess.run(["bash", "-n", str(p)], capture_output=True, text=True)
            (ok if r.returncode == 0 else fail)(f"bash -n {p.relative_to(TARGET)}" + (f": {r.stderr.strip()}" if r.returncode else ""))
        if p.suffix == ".py":
            try:
                ast.parse(p.read_text(), str(p))
                ok(f"parses {p.relative_to(TARGET)}")
            except SyntaxError as e:
                fail(f"{p.relative_to(TARGET)}: {e}")
    r = subprocess.run([sys.executable, "-I", str(TOOLS / "dayrule.py"), "selftest", "--root", ""],
                       capture_output=True, text=True)
    last = (r.stdout.strip().splitlines() or ["(no output)"])[-1]
    (ok if r.returncode == 0 and last == "DAYRULE SELFTEST PASS" else fail)(f"dayrule selftest: {last}")
    clean = {k: v for k, v in os.environ.items() if not (k.startswith("M6_") or k.startswith("J804_"))}
    for script in ("gpu-desktop/gpu-desktop-image.py", "gpu-desktop/gpu-desktop-qemu.py",
                   "qemu-desktop/qemu-desktop-run.py"):
        r = subprocess.run([sys.executable, "-I", str(TOOLS / script), "--help"], capture_output=True, text=True,
                           env=clean)
        (ok if r.returncode == 0 and "usage:" in r.stdout else fail)(f"{script} --help with nothing configured")
    with tempfile.TemporaryDirectory() as td:
        for script, args in (("m6-input-session.sh", ["probe", "--gates-only"]),
                             ("gpu-desktop/m6-gpu-desktop-session.sh", ["IMG", "--gates-only"])):
            r = subprocess.run(["bash", str(TOOLS / script), *args], capture_output=True, text=True,
                               env=dict(clean, HOME=td), timeout=60)
            out = (r.stdout + r.stderr).strip().splitlines()
            refused = r.returncode != 0 and out and out[-1].startswith("REFUSED: set ")
            (ok if refused else fail)(f"{script} refuses with nothing configured ({out[-1] if out else 'no output'})")


# ---------------------------------------------------------------- hygiene

HOME_PATH = re.compile(r"/(?:Users|home)/[A-Za-z0-9._-]+/")
PRIVATE = re.compile("|".join([r"j804-" + "private-data/", r"research/" + "captures", r"NOT FOR " + "PUBLICATION"]),
                     re.I)
EMAIL = re.compile(r"\b[A-Za-z0-9._%+-]+@[A-Za-z0-9-]+(?:\.[A-Za-z0-9-]+)*\.[A-Za-z]{2,}\b")
IPV4 = re.compile(r"(?<![\d.])(\d{1,3})\.(\d{1,3})\.(\d{1,3})\.(\d{1,3})(?![\d.])")
MAC = re.compile(r"\b[0-9A-Fa-f]{2}(?::[0-9A-Fa-f]{2}){5}\b")
FORBIDDEN_NAMES = re.compile(r"(\.pem|\.key|\.der|\.pfx|\.p12|\.bin|\.fd|\.img|\.sys|\.dll|\.exe|\.efi|\.pyc)$|^\.pre-")


def hygiene():
    n, before = 0, len(fails)
    for p in files():
        rel = p.relative_to(TARGET)
        n += 1
        if FORBIDDEN_NAMES.search(p.name) or any(part.startswith(".pre-") for part in rel.parts):
            fail(f"{rel}: binary, key, firmware or backup file in the profile")
            continue
        data = p.read_bytes()
        if b"\0" in data:
            fail(f"{rel}: binary content")
            continue
        text = data.decode("utf-8", errors="replace")
        if (p.suffix not in NO_COMMENT_FORMATS | {".md"} and p.name != ".gitignore"
                and "SPDX-License-Identifier:" not in "\n".join(text.splitlines()[:5])):
            fail(f"{rel}: no SPDX header in the first 5 lines")
        for rx, what in ((HOME_PATH, "host home path"), (PRIVATE, "private path or banner"), (MAC, "MAC address")):
            m = rx.search(text)
            if m:
                fail(f"{rel}: {what}: {m.group(0)!r}")
        for m in EMAIL.finditer(text):
            if not m.group(0).endswith("@users.noreply.github.com"):
                fail(f"{rel}: e-mail address {m.group(0)!r}")
        for m in IPV4.finditer(text):
            line = text[text.rfind("\n", 0, m.start()) + 1:m.start()]
            if line.lstrip().startswith("DriverVer"):
                continue  # an INF driver version, not an address
            octets = [int(x) for x in m.groups()]
            if all(o <= 255 for o in octets) and m.group(0) not in ("127.0.0.1", "0.0.0.0"):
                fail(f"{rel}: IPv4 address {m.group(0)!r}")
    if len(fails) == before:
        ok(f"hygiene: {n} files checked")


# ---------------------------------------------------------------- builds

def builds(out):
    rec = json.loads((PROFILE / "publication-builds.json").read_text())
    for name, want in rec["artifacts"].items():
        p = pathlib.Path(out) / pathlib.Path(name).name
        got = hashlib.sha256(p.read_bytes()).hexdigest() if p.is_file() else "missing"
        (ok if got == want else fail)(f"{name}: {got[:16]} (recorded {want[:16]})")


def main():
    what = sys.argv[1] if len(sys.argv) > 1 else "all"
    if what in ("kernel-safety", "all"):
        kernel_safety()
    if what in ("tools", "all"):
        tools()
    if what in ("hygiene", "all"):
        hygiene()
    if what == "builds":
        builds(sys.argv[2])
    if fails:
        print(f"{len(fails)} check(s) failed")
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
