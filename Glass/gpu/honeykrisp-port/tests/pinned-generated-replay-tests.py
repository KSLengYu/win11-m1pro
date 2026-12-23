#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""End-to-end test of gpu/honeykrisp-port/pinned-generated-replay.py through real ninja builds.

  python3 -I gpu/honeykrisp-port/tests/pinned-generated-replay-tests.py [--ninja PATH] [--keep DIR]

A small Meson-shaped tree stands in for Mesa: two OpenCL "sources" that include headers from the source
tree and one header generated in the build directory. A generator build (a stand-in mesa_clc that writes
the SPIR-V and a gcc depfile, as the real one does) produces the set; --record-inputs turns ninja's deps
into the pin's INPUTS; then replay builds, whose build.ninja runs the replay as mesa_clc, must accept the
unchanged tree and refuse every stale one.

The ways the replay could let a stale set through or break a good build, written before the code
(2026-11-21); each is a case below:
  F1  a compiled .cl source changed since the pin                       -> refused
  F2  a header the compile includes (directly or transitively) changed  -> refused
  F3  a generated header in the build directory the compile reads changed -> refused
  F4  the pin records no inputs (a pin made before INPUTS existed)        -> refused
  F5  a recorded input no longer exists                                   -> refused
  F6  the compile names a .cl source the pin did not record               -> refused
  F7  the pin recorded a .cl source the compile no longer names           -> refused
  F8  INPUTS edited while SHA256SUMS (the pin's identity) was not         -> refused
  F9  an INPUTS path that is absolute (outside tool) or climbs with ..    -> refused
  F10 an input recorded twice for one output                              -> refused
  F11 no Meson build directory (meson-info) to find the source tree in    -> refused
  F12 the output asked for is not in the pin, or a pinned file was edited -> refused (kept from before)
  F13 the SPIR-V a bindgen/precompile step reads is not the pinned one    -> refused (kept from before)
  F14 a header changes AFTER a good build: ninja must run the replay again (its depfile names the
      inputs), so the change is refused instead of silently keeping the old outputs
  F15 the unchanged tree: every step accepted, outputs byte-equal to the pin, a second ninja is a no-op
"""
import argparse
import hashlib
import json
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
REPLAY = HERE.parent / 'pinned-generated-replay.py'

FAKE_CLC = r'''
import os, sys
args = sys.argv[1:]
out = args[args.index("-o") + 1]
dep = args[args.index("--depfile") + 1]
sep = args.index("--")
srcs = [a for a in args[:sep] if a.endswith(".cl")]
incs = [a[2:] for a in args[sep + 1:] if a.startswith("-I")]
seen, order = set(), []
def visit(path):
    path = os.path.abspath(path)
    if path in seen:
        return
    seen.add(path)
    order.append(path)
    for line in open(path):
        if line.startswith("#include "):
            name = line.split('"')[1]
            for d in [os.path.dirname(path)] + incs:
                if os.path.exists(os.path.join(d, name)):
                    visit(os.path.join(d, name))
                    break
for s in srcs:
    visit(s)
with open(out, "wb") as f:
    for p in order:
        f.write(open(p, "rb").read())
with open(dep, "w") as f:
    f.write(out + ": " + " ".join(order) + "\n")
'''

FAKE_BINDGEN = r'''
import sys
spv, a, b = sys.argv[1:4]
data = open(spv, "rb").read()
open(a, "wb").write(b"// bindings of " + str(len(data)).encode() + b" bytes\n")
open(b, "wb").write(b"// header of " + str(len(data)).encode() + b" bytes\n")
'''


class Fail(Exception):
    pass


def sha(p):
    return hashlib.sha256(Path(p).read_bytes()).hexdigest()


def write(p, text):
    p = Path(p)
    p.parent.mkdir(parents=True, exist_ok=True)
    p.write_text(text)


def make_source(root):
    write(root / 'include/common.h', '#define COMMON 1\n')
    write(root / 'src/lib/shared.h', '#include "common.h"\n#define SHARED 2\n')
    write(root / 'src/lib/libx/a.cl', '#include "shared.h"\n#include "pack.h"\nkernel a\n')
    write(root / 'src/lib/libx/b.cl', '#include "local.h"\nkernel b\n')
    write(root / 'src/lib/libx/local.h', '#define LOCAL 3\n')
    write(root / 'src/lib/genxml/pack.xml', 'pack v1\n')


def build_ninja(build, src, clc_cmd, bindgen_cmd, sources):
    """A Meson-shaped build directory: meson-info, a generated header, mesa_clc then vtn_bindgen2."""
    write(build / 'meson-info/meson-info.json',
          json.dumps({'directories': {'source': str(src), 'build': str(build)}}))
    rel = os.path.relpath(src, build)
    cl = ' '.join(f'{rel}/src/lib/libx/{s}' for s in sources)
    incs = (f'-I{src}/include -I{src}/src/lib -I{src}/src/lib/libx -I{build}/src/lib/genxml')
    py = sys.executable
    write(build / 'build.ninja', f'''ninja_required_version = 1.8
rule gen
  command = {py} -c "import sys; open(sys.argv[2], 'w').write('#define PACK \\"' + open(sys.argv[1]).read().strip() + '\\"\\n')" $in $out
rule clc
  command = {clc_cmd} -o $out --depfile $out.d {cl} -- {incs}
  depfile = $out.d
  deps = gcc
rule bindgen
  command = {bindgen_cmd} $in $out
build src/lib/genxml/pack.h: gen {rel}/src/lib/genxml/pack.xml
build src/lib/libx/libx.spv: clc {cl} | src/lib/genxml/pack.h
build src/lib/libx/libx.cpp src/lib/libx/libx.h: bindgen src/lib/libx/libx.spv
''')


def ninja(ninja_bin, build, *targets):
    r = subprocess.run([ninja_bin, '-C', str(build), *targets], capture_output=True, text=True)
    return r.returncode, r.stdout + r.stderr


def make_pin(work, ninja_bin):
    """Generator build and pin: what a builder of a pinned set does."""
    src = work / 'gen-src'
    make_source(src)
    gbuild = work / 'gen-build'
    write(work / 'fake_clc.py', FAKE_CLC)
    write(work / 'fake_bindgen.py', FAKE_BINDGEN)
    py = sys.executable
    build_ninja(gbuild, src, f'{py} {work}/fake_clc.py', f'{py} {work}/fake_bindgen.py',
                ['a.cl', 'b.cl'])
    rc, log = ninja(ninja_bin, gbuild)
    if rc:
        raise Fail(f'generator build failed:\n{log}')
    pin = work / 'pin'
    outputs = ['src/lib/libx/libx.spv', 'src/lib/libx/libx.cpp', 'src/lib/libx/libx.h']
    for o in outputs:
        (pin / 'files' / o).parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(gbuild / o, pin / 'files' / o)
    r = subprocess.run([py, '-I', str(REPLAY), '--record-inputs', str(gbuild), outputs[0]],
                       capture_output=True, text=True, env=dict(os.environ, NINJA=ninja_bin))
    if r.returncode:
        raise Fail(f'--record-inputs failed: {r.stderr}')
    (pin / 'INPUTS').write_text(r.stdout)
    write_sums(pin, outputs)
    return src, pin, outputs


def write_sums(pin, outputs, with_inputs=True):
    lines = [f"{sha(pin / 'files' / o)}  {o}\n" for o in outputs]
    if with_inputs:
        lines.append(f"{sha(pin / 'INPUTS')}  INPUTS\n")
    (pin / 'SHA256SUMS').write_text(''.join(lines))
    return sha(pin / 'SHA256SUMS')


def replay_build(work, name, src_template, pin, sums_sha, sources=('a.cl', 'b.cl'), meson_info=True):
    src = work / f'{name}-src'
    shutil.copytree(src_template, src)
    build = work / f'{name}-build'
    py = sys.executable
    base = f'{py} -I {REPLAY} {pin} {sums_sha}'
    build_ninja(build, src, f'{base} mesa_clc', f'{base} vtn_bindgen2', list(sources))
    if not meson_info:
        shutil.rmtree(build / 'meson-info')
    return src, build


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--ninja', default=os.environ.get('NINJA', '/opt/homebrew/bin/ninja'))
    ap.add_argument('--keep', type=Path, help='a new folder to keep the trees in')
    a = ap.parse_args()
    if a.keep:
        a.keep.mkdir(parents=True, exist_ok=False)
        work = a.keep.resolve()
    else:
        work = Path(tempfile.mkdtemp(prefix='replay-tests.')).resolve()
    results = []

    def case(name, ok, detail=''):
        results.append((name, ok))
        print(f"{'PASS' if ok else 'FAIL'} {name}{(': ' + detail) if detail and not ok else ''}")

    template, pin, outputs = make_pin(work, a.ninja)
    good_sha = sha(pin / 'SHA256SUMS')
    inputs = (pin / 'INPUTS').read_text()
    case('record: INPUTS names both .cl, the headers and the generated header',
         all(s in inputs for s in ('source  src/lib/libx/a.cl', 'source  src/lib/libx/b.cl',
                                   'source  include/common.h', 'source  src/lib/shared.h',
                                   'source  src/lib/libx/local.h', 'build  src/lib/genxml/pack.h')),
         inputs)

    def refused(name, mutate=None, sources=('a.cl', 'b.cl'), pin_dir=pin, sums_sha=good_sha,
                meson_info=True, expect='', targets=()):
        slug = ''.join(c if c.isalnum() else '-' for c in name)
        src, build = replay_build(work, slug, template, pin_dir, sums_sha, sources, meson_info)
        if mutate:
            mutate(src, build)
        rc, log = ninja(a.ninja, build, *targets)
        case(name, rc != 0 and 'pinned-generated-replay:' in log and expect in log, log[-600:])

    # F15: the unchanged tree.
    src, build = replay_build(work, 'f15', template, pin, good_sha)
    rc, log = ninja(a.ninja, build)
    same = rc == 0 and all(sha(build / o) == sha(pin / 'files' / o) for o in outputs)
    case('F15 unchanged tree: accepted, outputs equal the pin', same, log[-600:])
    rc2, log2 = ninja(a.ninja, build)
    case('F15 second ninja is a no-op', rc2 == 0 and 'no work to do' in log2, log2)
    # F14: a header changes after the good build.
    write(src / 'include/common.h', '#define COMMON 2\n')
    rc3, log3 = ninja(a.ninja, build)
    case('F14 header changed after a good build: ninja reruns the replay, refused',
         rc3 != 0 and 'include/common.h' in log3, log3[-600:])

    refused('F1 changed .cl source',
            lambda s, b: write(s / 'src/lib/libx/b.cl', '#include "local.h"\nkernel b2\n'),
            expect='src/lib/libx/b.cl')
    refused('F2 changed transitive header',
            lambda s, b: write(s / 'include/common.h', '#define COMMON 9\n'), expect='include/common.h')
    refused('F3 changed generated header',
            lambda s, b: write(s / 'src/lib/genxml/pack.xml', 'pack v2\n'), expect='src/lib/genxml/pack.h')

    old = work / 'pin-no-inputs'
    shutil.copytree(pin, old)
    (old / 'INPUTS').unlink()
    old_sha = write_sums(old, outputs, with_inputs=False)
    refused('F4 pin without INPUTS', pin_dir=old, sums_sha=old_sha, expect='records no inputs')

    refused('F5 recorded input missing',
            lambda s, b: (s / 'src/lib/libx/local.h').unlink(), expect='src/lib/libx/local.h')

    def add_c(s, b):
        write(s / 'src/lib/libx/c.cl', 'kernel c\n')
    refused('F6 new .cl source not in the pin', add_c, sources=('a.cl', 'b.cl', 'c.cl'),
            expect='src/lib/libx/c.cl')
    refused('F7 recorded .cl source no longer compiled', sources=('a.cl',), expect='src/lib/libx/b.cl')

    edited = work / 'pin-edited-inputs'
    shutil.copytree(pin, edited)
    (edited / 'INPUTS').write_text(inputs.replace('src/lib/libx/b.cl', 'src/lib/libx/B.cl'))
    refused('F8 INPUTS edited, SHA256SUMS not', pin_dir=edited, sums_sha=good_sha, expect='INPUTS')

    for tag, bad in (('F9 absolute source path', '/etc/hosts'), ('F9 path climbing with ..', '../x.h')):
        d = work / f"pin-{tag.split()[1]}-{len(bad)}"
        shutil.copytree(pin, d)
        (d / 'INPUTS').write_text(inputs + f"{'0' * 64}  src/lib/libx/libx.spv  source  {bad}\n")
        refused(tag, pin_dir=d, sums_sha=write_sums(d, outputs), expect='bad INPUTS line')

    dup = work / 'pin-dup'
    shutil.copytree(pin, dup)
    first = inputs.splitlines()[0]
    (dup / 'INPUTS').write_text(inputs + first + '\n')
    refused('F10 input recorded twice', pin_dir=dup, sums_sha=write_sums(dup, outputs), expect='twice')

    refused('F11 no meson-info', meson_info=False, expect='meson-info')

    bad_file = work / 'pin-edited-file'
    shutil.copytree(pin, bad_file)
    (bad_file / 'files/src/lib/libx/libx.cpp').write_text('edited\n')
    refused('F12 edited pinned file', pin_dir=bad_file, sums_sha=good_sha, expect='libx.cpp')

    # F13 runs the bindgen step as ninja would, on a SPIR-V the replay did not write (ninja
    # itself would first rebuild an edited output from its deps and restore the pinned one).
    src, build = replay_build(work, 'F13', template, pin, good_sha)
    rc, log = ninja(a.ninja, build, 'src/lib/libx/libx.spv')
    (build / 'src/lib/libx/libx.spv').write_bytes(b'not the pinned spirv\n')
    r = subprocess.run([sys.executable, '-I', str(REPLAY), str(pin), good_sha, 'vtn_bindgen2',
                        'src/lib/libx/libx.spv', 'src/lib/libx/libx.cpp', 'src/lib/libx/libx.h'],
                       cwd=build, capture_output=True, text=True)
    case('F13 SPIR-V input of bindgen differs', rc == 0 and r.returncode != 0 and
         'does not match the pinned set' in r.stderr, log + r.stderr)

    r = subprocess.run([sys.executable, '-I', str(REPLAY), '--verify', str(pin), good_sha],
                       capture_output=True, text=True)
    case('--verify accepts the pin', r.returncode == 0, r.stdout + r.stderr)
    r = subprocess.run([sys.executable, '-I', str(REPLAY), '--outputs', str(pin), good_sha],
                       capture_output=True, text=True)
    case('--outputs lists the three outputs, not INPUTS',
         r.returncode == 0 and r.stdout.split() == sorted(outputs), r.stdout + r.stderr)

    failed = [n for n, ok in results if not ok]
    print(f'pinned-generated-replay: {len(results) - len(failed)}/{len(results)} cases passed')
    if not a.keep and not failed:
        shutil.rmtree(work)
    return 1 if failed else 0


if __name__ == '__main__':
    try:
        sys.exit(main())
    except Fail as e:
        print(f'FAIL setup: {e}')
        sys.exit(1)
