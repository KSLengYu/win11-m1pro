#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Replay Mesa's three native generators from a pinned, Linux-built set.

build-windows.sh points Meson's mesa_clc, vtn_bindgen2 and asahi_clc at this
script (a native file's [binaries]) when HONEYKRISP_PINNED_GENERATED is set.
None of the three tools runs: each invocation copies the pinned files for the
outputs ninja asked for, after checking the pin's SHA256SUMS against the
expected hash and every file involved against SHA256SUMS. Inputs (the SPIR-V
a bindgen/precompile step reads) must equal the pinned SPIR-V. An output the
pin does not list, or any hash mismatch, fails the build step.

The pin also records every file each mesa_clc compile of the set read
(INPUTS, from that build's ninja deps), and a mesa_clc replay refuses unless
the tree it replays into has each of them byte-equal: the .cl sources, every
header they include from the source tree, and the headers generated in the
build directory (genxml). The .cl sources the compile names must be exactly
the recorded ones. A pin without INPUTS is refused. The compiler's own headers
(clang's opencl-c.h) are recorded as "tool" lines and not checked: no compiler
runs here. Nor can a replay see the generators' own sources (the compiler that
made the set): those are the Mesa commit the pin's tools.txt names.

  pinned-generated-replay.py --verify PIN_DIR SUMS_SHA256
  pinned-generated-replay.py --outputs PIN_DIR SUMS_SHA256
  pinned-generated-replay.py --record-inputs BUILD_DIR OUTPUT...
  pinned-generated-replay.py PIN_DIR SUMS_SHA256 {mesa_clc|vtn_bindgen2|asahi_clc} ARGS...

PIN_DIR holds SHA256SUMS (sha256sum format, paths relative to the build
directory, plus the entry INPUTS for PIN_DIR/INPUTS), files/<path> for each
listed path, and INPUTS: lines "<sha256>  <output>  <root>  <path>", root
source (path relative to the Mesa source root), build (relative to the build
directory) or tool (absolute). --record-inputs writes those lines for the
given mesa_clc outputs of a finished build (ninja -t deps; NINJA names ninja).
"""
import hashlib
import json
import os
import shutil
import subprocess
import sys

INPUTS = "INPUTS"
ROOTS = ("source", "build", "tool")


def die(msg):
    sys.exit(f"pinned-generated-replay: {msg}")


def sha256(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def relative_ok(rel):
    return (rel and not os.path.isabs(rel) and rel == os.path.normpath(rel)
            and rel != ".." and not rel.startswith("../"))


def load_pin(pin_dir, sums_sha256):
    sums_path = os.path.join(pin_dir, "SHA256SUMS")
    actual = sha256(sums_path)
    if actual != sums_sha256:
        die(f"{sums_path} is {actual}, expected {sums_sha256}")
    sums = {}
    with open(sums_path, encoding="utf-8") as f:
        for line in f:
            if not line.strip():
                continue
            digest, rel = line.split(None, 1)
            rel = os.path.normpath(rel.strip().lstrip("*"))
            if rel in sums or os.path.isabs(rel) or rel.startswith(".."):
                die(f"bad SHA256SUMS entry: {line.strip()}")
            sums[rel] = digest
    return sums


def outputs_of(sums):
    return {rel: d for rel, d in sums.items() if rel != INPUTS}


def load_inputs(pin_dir, sums):
    """{output: [(root, path, sha256)]}; dies on a pin without INPUTS."""
    if INPUTS not in sums:
        die("the pin records no inputs (no INPUTS entry in SHA256SUMS): a pin "
            "made before input records cannot be checked against this tree")
    path = os.path.join(pin_dir, INPUTS)
    if not os.path.exists(path) or sha256(path) != sums[INPUTS]:
        die(f"{path} does not match its SHA256SUMS entry INPUTS")
    inputs = {}
    with open(path, encoding="utf-8") as f:
        for line in f:
            if not line.strip():
                continue
            fields = line.rstrip("\n").split("  ")
            ok = len(fields) == 4 and len(fields[0]) == 64 and fields[2] in ROOTS
            if ok:
                digest, output, root, rel = fields
                ok = (all(c in "0123456789abcdef" for c in digest) and
                      relative_ok(output) and
                      (os.path.isabs(rel) if root == "tool" else relative_ok(rel)))
            if not ok:
                die(f"bad INPUTS line: {line.strip()}")
            entries = inputs.setdefault(output, [])
            if any((root, rel) == (r, p) for r, p, _ in entries):
                die(f"bad INPUTS: {root} {rel} recorded twice for {output}")
            entries.append((root, rel, digest))
    for output in inputs:
        if output not in sums:
            die(f"INPUTS names {output}, which the pin does not list")
    return inputs


def pinned_file(pin_dir, sums, rel):
    path = os.path.join(pin_dir, "files", rel)
    if rel not in sums or rel == INPUTS:
        die(f"{rel} is not in the pinned set")
    actual = sha256(path)
    if actual != sums[rel]:
        die(f"{path} is {actual}, SHA256SUMS says {sums[rel]}")
    return path


def build_relative(path):
    return os.path.normpath(os.path.relpath(path) if os.path.isabs(path)
                            else path)


def meson_dirs(build_dir):
    info = os.path.join(build_dir, "meson-info", "meson-info.json")
    try:
        with open(info, encoding="utf-8") as f:
            dirs = json.load(f)["directories"]
        return os.path.realpath(dirs["source"]), os.path.realpath(dirs["build"])
    except (OSError, ValueError, KeyError) as e:
        die(f"cannot read the source directory from {info}: {e}")


def check_inputs(output, entries, cl_args, source, build):
    """Every recorded source/build input byte-equal, the .cl list exact."""
    recorded_cl = sorted(p for r, p, _ in entries if r == "source" and p.endswith(".cl"))
    named_cl = sorted(os.path.relpath(os.path.realpath(a), source) for a in cl_args)
    if recorded_cl != named_cl:
        extra = sorted(set(named_cl) - set(recorded_cl))
        missing = sorted(set(recorded_cl) - set(named_cl))
        die(f"mesa_clc for {output} compiles .cl sources the pin did not record "
            f"{extra} or no longer compiles recorded ones {missing}")
    checked = []
    for root, rel, digest in entries:
        if root == "tool":
            continue
        path = os.path.join(source if root == "source" else build, rel)
        if not os.path.exists(path):
            die(f"input {root} {rel} of {output} recorded in the pin does not exist")
        if sha256(path) != digest:
            die(f"input {root} {rel} of {output} differs from the pin's record")
        checked.append(path)
    return checked


def record_inputs(build_dir, outputs):
    source, build = meson_dirs(build_dir)
    ninja = os.environ.get("NINJA", "ninja")
    lines = []
    for output in outputs:
        r = subprocess.run([ninja, "-C", build_dir, "-t", "deps", output],
                           capture_output=True, text=True)
        deps = r.stdout.splitlines()
        if r.returncode or not deps or "(VALID)" not in deps[0]:
            die(f"ninja -t deps {output}: no valid deps recorded\n{r.stdout}{r.stderr}")
        seen = set()
        for dep in deps[1:]:
            dep = dep.strip()
            if not dep:
                continue
            path = os.path.realpath(os.path.join(build, dep))
            if path.startswith(build + os.sep):
                root, rel = "build", os.path.relpath(path, build)
            elif path.startswith(source + os.sep):
                root, rel = "source", os.path.relpath(path, source)
            else:
                root, rel = "tool", path
            if (root, rel) in seen:
                continue
            seen.add((root, rel))
            lines.append(f"{sha256(path)}  {os.path.normpath(output)}  {root}  {rel}")
    return "".join(f"{l}\n" for l in sorted(lines))


def main(argv):
    if len(argv) == 4 and argv[1] in ("--verify", "--outputs"):
        pin_dir, sums_sha256 = argv[2], argv[3]
        sums = load_pin(pin_dir, sums_sha256)
        inputs = load_inputs(pin_dir, sums)
        outs = outputs_of(sums)
        if argv[1] == "--outputs":
            print("\n".join(sorted(outs)))
            return 0
        for rel in sorted(outs):
            pinned_file(pin_dir, sums, rel)
        n = sum(len(v) for v in inputs.values())
        print(f"pinned generated set verified: {len(outs)} files, {n} recorded inputs")
        return 0
    if len(argv) >= 4 and argv[1] == "--record-inputs":
        sys.stdout.write(record_inputs(argv[2], argv[3:]))
        return 0

    if len(argv) < 4:
        die("usage: PIN_DIR SUMS_SHA256 TOOL ARGS...")
    pin_dir, sums_sha256, tool, args = argv[1], argv[2], argv[3], argv[4:]
    sums = load_pin(pin_dir, sums_sha256)
    inputs = load_inputs(pin_dir, sums)

    spirv_inputs, outputs, depfile, deps = [], [], None, []
    if tool == "mesa_clc":
        if "-o" not in args:
            die("mesa_clc without -o")
        outputs.append(args[args.index("-o") + 1])
        if "--depfile" in args:
            depfile = args[args.index("--depfile") + 1]
        head = args[:args.index("--")] if "--" in args else args
        cl_args = [a for a in head if a.endswith(".cl")]
        output = build_relative(outputs[0])
        if output not in inputs:
            die(f"the pin records no inputs for {output}")
        source, build = meson_dirs(os.getcwd())
        deps = check_inputs(output, inputs[output], cl_args, source, build)
    elif tool in ("vtn_bindgen2", "asahi_clc"):
        if len(args) != 3:
            die(f"{tool} expects SPIRV OUT OUT, got {args}")
        spirv_inputs.append(args[0])
        outputs.extend(args[1:3])
    else:
        die(f"unknown tool {tool}")

    for path in spirv_inputs:
        rel = build_relative(path)
        if rel == INPUTS or sha256(path) != sums.get(rel):
            die(f"{tool} input {rel} does not match the pinned set")

    sources = []
    for path in outputs:
        rel = build_relative(path)
        src = pinned_file(pin_dir, sums, rel)
        os.makedirs(os.path.dirname(os.path.abspath(path)), exist_ok=True)
        shutil.copyfile(src, path)
        sources.append(src)

    if depfile is not None:
        # The recorded inputs too, so ninja runs this check again when one changes.
        with open(depfile, "w", encoding="utf-8") as f:
            f.write(f"{outputs[0]}: {' '.join(sources + deps)}\n")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
