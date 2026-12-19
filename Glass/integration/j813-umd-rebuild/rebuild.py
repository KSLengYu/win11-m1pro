#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Rebuild the J813 user-mode driver stack from git trees and bind every binary to its inputs.

Builds, each from a `git archive` export into --out (never from a working tree):
  dxvk       gpu/dxvk-port at the branch tip -> dxvk_d3d11.dll + dxvk_dxgi.dll (umd variant);
             must equal the pair that ran on boots 140/153 (c36b1639... / 884b87ef...).
  B-ce611b1  calibration: must reproduce the preserved umd-final-01 build (d2939efc...).
  D-ff94438  calibration: must reproduce the preserved native-01 build (06cec3d2...).
  A-729a30c  the boot-140/153 identity: link-time search for 4a5fb596..., then a linker-made copy.
  C-tip      the branch tip (ff94438's UMD with 0240a506's contract files): the line to ship;
             its objects are compared with A's and D's, and every differing object is recompiled
             from both trees with function/data sections for a layout-independent function diff.

umd/build-macos.sh and gpu/dxvk-port/build-d3d11-windows.sh run unchanged. Two inputs that are not
source are set explicitly and recorded: the source root seen by `__FILE__` (the compiler wrapper adds
-fmacro-prefix-map with -fno-file-reproducible, nothing else) and the link time (SOURCE_DATE_EPOCH,
honoured by lld 22).
Writes only under --out. Fetches nothing. Registers, stages or installs nothing.
See FAILURE-MODEL.md (R1-R18) for what each check is for.
"""
import argparse
import hashlib
import json
import os
import re
import shlex
import shutil
import struct
import subprocess
import sys
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
REPO = Path(subprocess.check_output(['git', '-C', str(HERE), 'rev-parse', '--show-toplevel'],
                                    text=True).strip())
TC = Path('/path/to/aurora-silicon/toolchains')
ASAHI = Path('/path/to/aurora-silicon/asahi-workspace')
WDK = ASAHI / 'build/deps/wdk-arm64-26100.6584/package/c'
SDK = ASAHI / 'build/deps/windows-sdk-cpp-26100.6584/package/c'
DXVK_SOURCE = Path('/path/to/aurora-silicon/toolchains/downloads/dxvk')
PRESERVE = Path('/path/to/aurora-silicon/j813-worktree-preserve-20261117/worktrees')
# ripgrep 14.1.1 as shipped inside the Claude Code app (selected by argv[0] = "rg"); the DXVK
# script uses rg only for checks and for the "DXVK version" manifest line.
RIPGREP = Path('rg'
               '485fdac4332e/claude.app/Contents/MacOS/claude')
CLANG = TC / 'llvm-mingw/bin/aarch64-w64-mingw32-clang'
OBJDUMP = TC / 'llvm-mingw/bin/llvm-objdump'
READOBJ = TC / 'llvm-mingw/bin/llvm-readobj'
OTHER_WORKTREES = [Path('/path/to/aurora-silicon/j813-worktrees/j813-unified-takeover'),
                   Path('/path/to/aurora-silicon/j813-worktrees/j813-mesa-fences')]

KNOWN_DXVK = {
    'dxvk_d3d11.dll': 'c36b1639bc88c56ee571d7b2dcdd59728e7ec85d352881967ee3dcf0e724dd0e',
    'dxvk_dxgi.dll': '884b87ef71fbff085e9920565f3a57906f4643f1fc64cfe3929db15221f428aa',
}
BOOT153_UMD = ('4a5fb596371ee967e470154fcb6006d322cc9e1dc496ca2529b419554080b0a6', 135680)
# CW/native-triton-peer-review/review.json was written at this time (mtime); 729a30c's tree was
# clean at build time, so the link happened between the commit and this review.
REVIEW_MTIME = 1794347796
UMD_DIRS = ['umd', 'drivers/AppleAgxWddm/core']


def sha(path):
    return hashlib.sha256(Path(path).read_bytes()).hexdigest()


def pin(path):
    b = Path(path).read_bytes()
    return {'sha256': hashlib.sha256(b).hexdigest(), 'size': len(b)}


def git(*args, cwd=REPO):
    return subprocess.check_output(['git', '-C', str(cwd), *args], text=True).strip()


def dump(path, value):
    Path(path).write_text(json.dumps(value, indent=2, sort_keys=True) + '\n')
    return pin(path)


def pin_tree(root):
    return {str(p.relative_to(root)): sha(p) for p in sorted(root.rglob('*')) if p.is_file()}


def export(commit, paths, dest):
    """R1: materialize exactly the committed bytes of `paths` at `commit`."""
    dest.mkdir(parents=True)
    archive = subprocess.run(['git', '-C', str(REPO), 'archive', commit, *paths],
                             check=True, stdout=subprocess.PIPE).stdout
    subprocess.run(['tar', '-xf', '-', '-C', str(dest)], input=archive, check=True)
    return {p: git('rev-parse', f'{commit}:{p}') for p in paths}


def base_env(tmp):
    tmp.mkdir(parents=True, exist_ok=True)
    return {'PATH': f'{Path(sys.executable).parent}:/usr/bin:/bin:/usr/sbin:/sbin',
            'HOME': os.environ['HOME'], 'TMPDIR': str(tmp), 'LANG': 'en_US.UTF-8'}


def worktree_states():
    """R12: other worktrees must look the same before and after."""
    return {str(w): {'head': git('rev-parse', 'HEAD', cwd=w),
                     'status': git('status', '--porcelain', cwd=w)} for w in OTHER_WORKTREES}


# --- PE link-time fields ----------------------------------------------------------------------

def pe_stamp_offsets(b):
    """File offsets of the COFF header TimeDateStamp and of every debug-directory TimeDateStamp."""
    pe = struct.unpack_from('<I', b, 0x3c)[0]
    if b[pe:pe + 4] != b'PE\0\0':
        raise ValueError('not a PE image')
    coff = pe + 4
    nsec = struct.unpack_from('<H', b, coff + 2)[0]
    optsz = struct.unpack_from('<H', b, coff + 16)[0]
    opt = coff + 20
    if struct.unpack_from('<H', b, opt)[0] != 0x20b:
        raise ValueError('not PE32+')
    ndirs = struct.unpack_from('<I', b, opt + 108)[0]
    dbg_rva, dbg_size = struct.unpack_from('<II', b, opt + 112 + 6 * 8) if ndirs > 6 else (0, 0)
    offsets = [coff + 4]
    for i in range(nsec):
        s = opt + optsz + 40 * i
        vsize, va, rawsize, rawptr = struct.unpack_from('<IIII', b, s + 8)
        if dbg_rva and va <= dbg_rva < va + max(vsize, rawsize):
            base = rawptr + dbg_rva - va
            offsets += [base + 28 * e + 4 for e in range(dbg_size // 28)]
    return offsets


def pe_stamps(b):
    return [struct.unpack_from('<I', b, o)[0] for o in pe_stamp_offsets(b)]


def with_stamp(b, stamp):
    buf = bytearray(b)
    for o in pe_stamp_offsets(b):
        struct.pack_into('<I', buf, o, stamp)
    return bytes(buf)


def search_stamp(b, want, ranges):
    offs = pe_stamp_offsets(b)
    buf = bytearray(b)
    tried = 0
    for lo, hi in ranges:
        for t in range(lo, hi + 1):
            for o in offs:
                struct.pack_into('<I', buf, o, t)
            tried += 1
            if hashlib.sha256(buf).hexdigest() == want:
                return t, tried
    return None, tried


def readobj_stamp(path):
    """Cross-check of pe_stamp_offsets (R8): llvm-readobj's own reading of the header field."""
    out = subprocess.check_output([str(READOBJ), '--file-headers', str(path)], text=True)
    return int(re.search(r'TimeDateStamp: .*\(0x([0-9A-Fa-f]+)\)', out).group(1), 16)


def is_pe(path):
    return path.suffix.lower() in ('.dll', '.exe')


# --- object and function comparison ------------------------------------------------------------

def section_bytes(obj, section):
    out = subprocess.check_output([str(OBJDUMP), '-s', '-j', section, str(obj)], text=True)
    data = bytearray()
    for line in out.splitlines():
        m = re.match(r'^ ([0-9a-f]{4,}) ((?:[0-9a-f]{2,8} ?){1,4})', line)
        if m:
            data += bytes.fromhex(m.group(2).replace(' ', ''))
    return bytes(data)


def disassembly_by_symbol(obj, resolve_rdata=False):
    """Per-function disassembly with layout noise removed. With resolve_rdata, an immediate that
    addresses the object's .rdata (a PAGEOFFSET relocation against .rdata, section below 4 KiB so
    the adrp page addend is 0) is replaced by the constant bytes it reads, so a constant that only
    moved compares equal and a constant that changed does not."""
    text = subprocess.check_output([str(OBJDUMP), '-d', '-r', '--no-show-raw-insn',
                                    '--no-leading-addr', str(obj)], text=True)
    rdata = section_bytes(obj, '.rdata') if resolve_rdata else b''
    rdata_ok = resolve_rdata and len(rdata) < 4096
    functions, name, body = {}, None, []
    for line in text.splitlines():
        m = re.match(r'^<(.+)>:$', line.strip()) or re.match(r'^[0-9a-f]+ <(.+)>:$', line.strip())
        if m:
            if name:
                functions[name] = '\n'.join(body)
            name, body = m.group(1), []
            continue
        if name is None or not line.strip() or line.startswith('Disassembly of section'):
            continue
        line = re.sub(r'^\s*[0-9a-f]+:\s+(IMAGE_REL_)', r'\1', line)   # relocation offsets shift
        line = re.sub(r'0x[0-9a-f]+ <', '<', line)                     # absolute branch targets shift
        if line.strip().startswith('IMAGE_REL_') and body:
            # The instruction before a relocation carries only a placeholder target in an object
            # (adrp/bl print a meaningless "<sym+off>"); the relocation line names the real one.
            body[-1] = re.sub(r'<[^>]*>', '<reloc>', body[-1])
            r = re.match(r'IMAGE_REL_ARM64_PAGEOFFSET_12[AL]\s+\.rdata$', line.strip())
            imm = re.search(r'#0x([0-9a-f]+)', body[-1])
            if rdata_ok and r and imm:
                off = int(imm.group(1), 16)
                width = {'q': 16, 'd': 8, 'x': 8, 's': 4, 'w': 4}.get(
                    body[-1].split()[1][0], 16) if body[-1].startswith('ldr') else 16
                body[-1] = body[-1].replace(imm.group(0), '=' + rdata[off:off + width].hex())
        body.append(line.strip())
    if name:
        functions[name] = '\n'.join(body)
    return functions


ANALYSIS_ROOT = '/aurora-analysis-root'


def analysis_object(build_dir, name, dest):
    """Recompile one object of a build with its recorded argv, plus -ffunction-sections and
    -fdata-sections and one neutral __FILE__ root, so that a function's code no longer depends on
    where its neighbours or its string constants landed. Comparison only; never linked."""
    for p in sorted((build_dir / 'deps').glob('*.json')):
        a = json.loads(p.read_text())
        if '-c' in a and a[a.index('-o') + 1].endswith('/obj/' + name):
            break
    else:
        raise ValueError(f'no recorded compile for {name} in {build_dir}')
    i = a.index('-MF')
    del a[i:i + 2]
    a.remove('-MD')
    a = [f"-fmacro-prefix-map={x.split('=')[1]}={ANALYSIS_ROOT}" if x.startswith('-fmacro-prefix-map=')
         else x for x in a]
    a[a.index('-o') + 1] = str(dest)
    dest.parent.mkdir(parents=True, exist_ok=True)
    subprocess.run([str(CLANG), *a, '-ffunction-sections', '-fdata-sections'], check=True)
    return dest


def constant_sections(obj):
    """Multiset of read-only data section contents (names vary; contents identify constants)."""
    out = subprocess.check_output([str(OBJDUMP), '-s', str(obj)], text=True)
    found, name, rows = [], None, []
    for line in out.splitlines() + ['Contents of section <end>:']:
        m = re.match(r'^Contents of section (\S+):', line)
        if m:
            if name and name.startswith('.rdata'):
                found.append(hashlib.sha256('\n'.join(r[5:] for r in rows).encode()).hexdigest())
            name, rows = m.group(1), []
        elif name:
            rows.append(line)
    return sorted(found)


def analyse_difference(build_a, build_b, name, dest):
    oa = analysis_object(build_a, name, dest / 'a' / name)
    ob = analysis_object(build_b, name, dest / 'b' / name)
    fa, fb = disassembly_by_symbol(oa, True), disassembly_by_symbol(ob, True)
    ca, cb = constant_sections(oa), constant_sections(ob)
    return {'identical_object': sha(oa) == sha(ob),
            'functions_code_changed': sorted(k for k in set(fa) & set(fb) if fa[k] != fb[k]),
            'functions_added': sorted(set(fa) - set(fb)),
            'functions_removed': sorted(set(fb) - set(fa)),
            'functions_same_code': len([k for k in set(fa) & set(fb) if fa[k] == fb[k]]),
            'constants_only_in_first': len([h for h in ca if h not in cb]),
            'constants_only_in_second': len([h for h in cb if h not in ca])}


def section_digests(obj):
    out = subprocess.check_output([str(OBJDUMP), '-s', str(obj)], text=True)
    sections, name, rows = {}, None, []
    for line in out.splitlines():
        m = re.match(r'^Contents of section (\S+):', line)
        if m:
            if name:
                sections[name] = hashlib.sha256('\n'.join(rows).encode()).hexdigest()
            name, rows = m.group(1), []
        elif name:
            rows.append(line)
    if name:
        sections[name] = hashlib.sha256('\n'.join(rows).encode()).hexdigest()
    return sections


def compare_objects(ours, theirs):
    a = {p.name: p for p in ours.glob('*.o')}
    b = {p.name: p for p in theirs.glob('*.o')}
    result = {'identical': [], 'different': {}, 'only_ours': sorted(set(a) - set(b)),
              'only_theirs': sorted(set(b) - set(a))}
    for n in sorted(set(a) & set(b)):
        if sha(a[n]) == sha(b[n]):
            result['identical'].append(n)
            continue
        fa, fb = disassembly_by_symbol(a[n]), disassembly_by_symbol(b[n])
        sa, sb = section_digests(a[n]), section_digests(b[n])
        result['different'][n] = {
            'functions_changed': sorted(k for k in set(fa) & set(fb) if fa[k] != fb[k]),
            'functions_added': sorted(set(fa) - set(fb)),
            'functions_removed': sorted(set(fb) - set(fa)),
            'functions_same': len([k for k in set(fa) & set(fb) if fa[k] == fb[k]]),
            'sections_differing': sorted(k for k in set(sa) | set(sb) if sa.get(k) != sb.get(k)),
        }
    return result


# --- builds --------------------------------------------------------------------------------------

def build_dxvk(out, commit):
    d = out / 'dxvk'
    root = d / 'src/AuroraSilicon'
    trees = export(commit, ['gpu/dxvk-port'], root)
    tools = d / 'tools'
    tools.mkdir()
    rg = tools / 'rg'
    rg.write_text('#!/bin/zsh\nexec -a rg ' + shlex.quote(str(RIPGREP)) + ' "$@"\n')
    rg.chmod(0o755)
    env = base_env(d / 'tmp')
    env.update(DXVK_SOURCE=str(DXVK_SOURCE), TOOLCHAINS=str(TC), BUILD_ROOT=str(d / 'build'),
               PATH=f"{tools}:{env['PATH']}")
    argv = ['/bin/zsh', str(root / 'gpu/dxvk-port/build-d3d11-windows.sh'), 'arm64', 'umd']
    src_before = pin_tree(root)
    started = time.time()
    with (d / 'build.log').open('w') as log:
        rc = subprocess.run(argv, env=env, cwd=d, stdout=log, stderr=subprocess.STDOUT).returncode
    result = {'label': 'dxvk', 'commit': commit, 'trees': trees, 'argv': argv, 'environment': env,
              'returncode': rc, 'seconds': round(time.time() - started, 1),
              'build_log': {'path': str(d / 'build.log'), **pin(d / 'build.log')},
              'dxvk_source': {'path': str(DXVK_SOURCE), 'commit': git('rev-parse', 'HEAD', cwd=DXVK_SOURCE),
                              'submodules': git('submodule', 'status', '--recursive', cwd=DXVK_SOURCE),
                              'status': git('status', '--porcelain', cwd=DXVK_SOURCE)},
              'ripgrep': {'path': str(RIPGREP), 'version': subprocess.run(
                  [str(rg), '--version'], capture_output=True, text=True).stdout.splitlines()[0]},
              'source_unchanged': pin_tree(root) == src_before}
    pkg = d / 'build/dxvk-d3d11-umd-windows/arm64'
    result['outputs'] = {str(p.relative_to(pkg)): {'path': str(p), **pin(p)}
                         for p in sorted(pkg.rglob('*')) if p.is_file()} if pkg.exists() else {}
    result['equal_to_boot153_pair'] = {
        n: result['outputs'].get(f'bin/{n}', {}).get('sha256') == h for n, h in KNOWN_DXVK.items()}
    result['bin'] = str(pkg / 'bin')
    result['manifest'] = str(pkg / 'BUILD-MANIFEST.txt')
    return result


WRAPPER = '''#!{python}
# Compiler wrapper for one rebuild. Adds, for compiles only, the dependency file and one
# -fmacro-prefix-map (the source root seen by __FILE__). -fno-file-reproducible keeps '/' in the
# remapped __FILE__: clang otherwise switches it to the Windows target's '\\' whenever a prefix
# map is given (run-01 showed exactly that), while the original builds had no map and kept '/'.
# Every argv is recorded.
import hashlib, json, subprocess, sys
from pathlib import Path
a = sys.argv[1:]
d = Path({deps!r})
n = hashlib.sha256(json.dumps(a).encode()).hexdigest()
if "-c" in a:
    a = [{prefix_map!r}, "-fno-file-reproducible"] + a + ["-MD", "-MF", str(d / (n + ".d"))]
(d / (n + ".json")).write_text(json.dumps(a))
raise SystemExit(subprocess.call([{clang!r}] + a))
'''


def build_umd(out, label, commit, root, stamp, dxvk):
    d = out / label
    src = d / 'src/AuroraSilicon'
    trees = export(commit, UMD_DIRS, src)
    src_before = pin_tree(src)
    deps = d / 'deps'
    deps.mkdir()
    wrapper = d / 'cc-wrapper.py'
    wrapper.write_text(WRAPPER.format(python=sys.executable, deps=str(deps), clang=str(CLANG),
                                      prefix_map=f'-fmacro-prefix-map={src}={root}'))
    wrapper.chmod(0o755)
    env = base_env(d / 'tmp')
    env.update(AURORA_ASAHI_WORKSPACE=str(ASAHI), TOOLCHAINS=str(TC), BUILD_ROOT=str(d / 'native'),
               CC=str(wrapper), AURORA_DXVK_UMD_DIR=dxvk['bin'],
               AURORA_DXVK_UMD_MANIFEST=dxvk['manifest'], AGX_GPU_DIAG='0',
               AURORA_UMD_BACKEND='none', SOURCE_DATE_EPOCH=str(stamp))
    argv = ['/bin/zsh', str(src / 'umd/build-macos.sh')]
    started = time.time()
    with (d / 'build.log').open('w') as log:
        rc = subprocess.run(argv, env=env, cwd=src, stdout=log, stderr=subprocess.STDOUT).returncode
    result = {'label': label, 'commit': commit, 'trees': trees, 'source_root_in_FILE': root,
              'link_time': stamp, 'argv': argv, 'environment': env, 'returncode': rc,
              'seconds': round(time.time() - started, 1),
              'build_log': {'path': str(d / 'build.log'), **pin(d / 'build.log')},
              'compiler_wrapper': {'path': str(wrapper), **pin(wrapper)},
              'source_unchanged': pin_tree(src) == src_before}
    # R4/R5: every compiled input must be in the export, the pinned toolchain or headers, or the
    # build's own staged header folder.
    allowed = [src, TC.resolve(), WDK.resolve(), SDK.resolve(), (d / 'native').resolve()]
    compiled, unbound = {}, []
    for p in sorted(deps.glob('*.d')):
        for s in shlex.split(p.read_text().replace('\\\n', ' ').split(': ', 1)[1]):
            q = Path(s).resolve()
            compiled[str(q)] = sha(q)
            if not any(q.is_relative_to(a) for a in allowed):
                unbound.append(str(q))
    result['compiled_inputs'] = dump(d / 'compiled-inputs.json', compiled)
    result['compiled_input_count'] = len(compiled)
    result['unbound_inputs'] = sorted(set(unbound))
    result['contract'] = {n: compiled.get(str(src / 'drivers/AppleAgxWddm/core' / n))
                          for n in ('agxw_contract.c', 'agxw_contract.h')}
    umd = d / 'native/aurora-umd'
    result['outputs'] = {p.name: {'path': str(p), **pin(p)} for p in sorted(umd.glob('*'))
                         if p.is_file()} if umd.exists() else {}
    result['objects'] = str(umd / 'obj')
    result['staged_headers'] = {p.name: sha(p) for p in sorted((umd / 'winddk').glob('*'))} \
        if (umd / 'winddk').exists() else {}
    return result


def compare_with_reference(build, ref):
    """B and D: the preserved build of the same commit, file by file and object by object."""
    umd = ref / 'native/aurora-umd'
    report = {'reference': str(ref), 'files': {}}
    for p in sorted(umd.glob('*')):
        if not p.is_file() or p.name not in build['outputs']:
            continue
        ours = Path(build['outputs'][p.name]['path']).read_bytes()
        theirs = p.read_bytes()
        row = {'reference_sha256': hashlib.sha256(theirs).hexdigest(),
               'ours_sha256': hashlib.sha256(ours).hexdigest(), 'identical': ours == theirs}
        if is_pe(p) and not row['identical']:
            stamps = pe_stamps(theirs)
            row['reference_link_time'] = stamps[0]
            row['identical_at_reference_link_time'] = with_stamp(ours, stamps[0]) == theirs
        report['files'][p.name] = row
    report['staged_headers_identical'] = build['staged_headers'] == {
        q.name: sha(q) for q in sorted((umd / 'winddk').glob('*'))}
    report['objects'] = compare_objects(Path(build['objects']), umd / 'obj')
    return report


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument('--out', type=Path, required=True, help='new directory for this run')
    a = ap.parse_args()
    out = a.out.resolve()
    out.mkdir(parents=True, exist_ok=False)
    head = git('rev-parse', 'HEAD')
    started = time.strftime('%Y-%m-%d %H:%M:%S %Z')
    before = worktree_states()
    record = {'schema': 'j813-umd-rebuild-v1', 'started': started, 'workflow_commit': head,
              'workflow_status': git('status', '--porcelain'), 'repo': str(REPO),
              'workflow_script': pin(Path(__file__)), 'hardware_accessed': False,
              'network': 'none: git archive of local objects, meson --wrap-mode=nodownload',
              'toolchain': {
                  'clang': {'path': str(CLANG), **pin(CLANG.resolve()), 'resolved': str(CLANG.resolve()),
                            'version': subprocess.check_output([str(CLANG), '--version'],
                                                               text=True).splitlines()[0]},
                  'ld.lld': {'path': str(TC / 'llvm-mingw/bin/ld.lld'),
                             **pin((TC / 'llvm-mingw/bin/ld.lld').resolve()),
                             'version': subprocess.check_output(
                                 [str(TC / 'llvm-mingw/bin/ld.lld'), '--version'], text=True).strip()},
                  'llvm-mingw': str((TC / 'llvm-mingw').resolve()),
                  'wdk': str(WDK), 'sdk': str(SDK), 'python': sys.executable,
                  'python_version': sys.version.split()[0]}}

    dxvk = build_dxvk(out, head)
    record['dxvk'] = dxvk
    if dxvk['returncode'] != 0:
        record['result'] = 'FAIL_DXVK_BUILD'
        dump(out / 'result.json', record)
        raise SystemExit(f"DXVK build failed; log {dxvk['build_log']['path']}")

    builds = {}
    for label, commit, root, ref in [
            ('B-ce611b1', 'ce611b1a330d516dd0b8ac8f4809dfdca1f7ee40',
             '/path/to/worktree/AuroraSilicon',
             PRESERVE / 'j813-primary-runtime-umd/AuroraSilicon/build/primary-runtime/umd-final-01'),
            ('D-ff94438', 'ff944386d658a3d4e383a89bd8e70f9e65aad601',
             '/path/to/worktree/AuroraSilicon',
             PRESERVE / 'j813-standard-primary-umd/AuroraSilicon/build/standard-primary-runtime/native-01')]:
        ref_dll = ref / 'native/aurora-umd/AuroraD3D11Triton.dll'
        stamp = pe_stamps(ref_dll.read_bytes())[0]
        b = build_umd(out, label, commit, root, stamp, dxvk)
        b['reference_link_time_readobj'] = readobj_stamp(ref_dll)
        b['reference_link_time_parsed'] = stamp
        if b['returncode'] == 0:
            b['comparison'] = compare_with_reference(b, ref)
        builds[label] = b

    # A: 729a30c. First build at the commit time, then search the link time of 4a5fb596.
    a_commit = '729a30c878504a0261e7b061b80ef49559f42ddf'
    a_root = '/path/to/worktree/AuroraSilicon'
    a_ct = int(git('show', '-s', '--format=%ct', a_commit))
    a = build_umd(out, 'A-729a30c', a_commit, a_root, a_ct, dxvk)
    builds['A-729a30c'] = a
    if a['returncode'] == 0:
        dll = Path(a['outputs']['AuroraD3D11Triton.dll']['path']).read_bytes()
        ranges = [(a_ct, REVIEW_MTIME), (a_ct - 86400, a_ct - 1), (REVIEW_MTIME + 1, REVIEW_MTIME + 86400)]
        found, tried = search_stamp(dll, BOOT153_UMD[0], ranges)
        a['search'] = {'target': BOOT153_UMD[0], 'target_size': BOOT153_UMD[1], 'size': len(dll),
                       'ranges': ranges, 'candidates_tried': tried, 'found_link_time': found}
        if found is not None:
            a2 = build_umd(out, 'A2-729a30c-linked', a_commit, a_root, found, dxvk)
            a2['identical_to_boot153'] = a2['outputs'].get('AuroraD3D11Triton.dll', {}).get('sha256') == BOOT153_UMD[0]
            builds['A2-729a30c-linked'] = a2

    # C: the branch tip. Root as the worktree path; link time = the last commit that touched an input.
    c_stamp = int(git('log', '-1', '--format=%ct', head, '--', *UMD_DIRS))
    c = build_umd(out, 'C-tip', head, str(REPO), c_stamp, dxvk)
    builds['C-tip'] = c
    if c['returncode'] == 0:
        c['objects_vs'] = {k: compare_objects(Path(c['objects']), Path(builds[k]['objects']))
                           for k in ('A-729a30c', 'D-ff94438') if builds[k]['returncode'] == 0}
        # Function by function, independent of layout: each differing object recompiled from both
        # trees with function/data sections and one __FILE__ root (comparison only).
        for k, v in c['objects_vs'].items():
            for name in v['different']:
                v['different'][name]['isolated'] = analyse_difference(
                    out / 'C-tip', out / k, name, out / 'analysis' / f'C-tip-vs-{k}')
        c['compiled_input_tree_vs_ff94438'] = {
            p: {'tip': c['trees'][p], 'ff94438': builds['D-ff94438']['trees'][p]} for p in UMD_DIRS}

    record['builds'] = builds
    record['other_worktrees_unchanged'] = worktree_states() == before
    record['other_worktrees'] = before
    checks = {
        'dxvk_pair_equals_boot153': all(dxvk['equal_to_boot153_pair'].values()),
        'B_triton_identical_to_d2939efc': builds['B-ce611b1'].get('comparison', {}).get('files', {}).get(
            'AuroraD3D11Triton.dll', {}).get('identical', False),
        'D_triton_identical_to_06cec3d2': builds['D-ff94438'].get('comparison', {}).get('files', {}).get(
            'AuroraD3D11Triton.dll', {}).get('identical', False),
        'B_D_objects_identical_to_preserved': all(
            builds[k].get('comparison', {}).get('objects', {}).get('different', {'x': 1}) == {}
            and not builds[k]['comparison']['objects']['only_theirs'] for k in ('B-ce611b1', 'D-ff94438')),
        'B_D_staged_headers_identical': all(
            builds[k].get('comparison', {}).get('staged_headers_identical', False) for k in ('B-ce611b1', 'D-ff94438')),
        'pe_stamp_parser_agrees_with_readobj': all(
            builds[k]['reference_link_time_readobj'] == builds[k]['reference_link_time_parsed']
            for k in ('B-ce611b1', 'D-ff94438')),
        'A_link_time_found': builds['A-729a30c'].get('search', {}).get('found_link_time') is not None,
        'A2_linker_output_is_4a5fb596': builds.get('A2-729a30c-linked', {}).get('identical_to_boot153', False),
        'C_built_and_audited': builds['C-tip']['returncode'] == 0,
        'all_builds_exit_0': all(b['returncode'] == 0 for b in builds.values()),
        'no_unbound_compiler_inputs': all(not b.get('unbound_inputs') for b in builds.values()),
        'sources_unchanged_by_builds': dxvk['source_unchanged'] and all(b['source_unchanged'] for b in builds.values()),
        'other_worktrees_unchanged': record['other_worktrees_unchanged'],
    }
    record['checks'] = checks
    record['result'] = 'PASS' if all(checks.values()) else 'FAIL'
    record['ended'] = time.strftime('%Y-%m-%d %H:%M:%S %Z')
    result_pin = dump(out / 'result.json', record)

    manifest = {'schema': 'j813-umd-rebuild-manifest-v1', 'result_json': {'path': str(out / 'result.json'), **result_pin},
                'binaries': {}}
    for label, b in [('dxvk', dxvk), *builds.items()]:
        for name, o in b['outputs'].items():
            if name.endswith(('.dll', '.exe')):
                manifest['binaries'][f'{label}/{name}'] = {
                    'path': o['path'], 'sha256': o['sha256'], 'size': o['size'], 'source_commit': b['commit'],
                    'build_log': b['build_log']['path'], 'link_time': b.get('link_time')}
    dump(out / 'manifest.json', manifest)
    print(json.dumps({'result': record['result'], 'checks': checks,
                      'result_json': str(out / 'result.json'), 'manifest': str(out / 'manifest.json')}, indent=1))
    return 0 if record['result'] == 'PASS' else 1


if __name__ == '__main__':
    raise SystemExit(main())
