#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""build-native-tools.py: mesa_clc, vtn_bindgen2 and asahi_clc for this Mac, from ONE Mesa commit.

The Windows Vulkan build (gpu/honeykrisp-port/build-windows.sh with MESA_CLC_NATIVE) runs these three
programs to generate libagx and libpoly (SPIR-V, bindings, the precompiled libagx_shaders.{c,h}) from
the Mesa commit it compiles, so the DLL's precompiled shaders come from its own source.

  /opt/homebrew/opt/python@3.11/bin/python3.11 -I -B tools/one-tree/build-native-tools.py \
      --commit MESA_COMMIT --dest NEW_FOLDER

The source is `git archive` of the commit from the objects of the Mesa repository named in PINS.json, by
hermetic git (no checkout of Mesa is read). The compilers are the ones PINS.json "native_tools" names; their versions are checked before
anything is built, so a Homebrew upgrade stops the build instead of changing the shaders. Network is
denied (sandbox-exec) and Meson runs with --wrap-mode=nodownload. DEST/bin holds the three programs;
DEST/TOOLS.json records the commit, the compiler versions and the programs' hashes.
"""
import argparse
import hashlib
import json
import os
import re
import shutil
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
PINS = json.loads((HERE / 'PINS.json').read_text())
SANDBOX = '(version 1)(allow default)(deny network-outbound (remote ip))(deny network-inbound (remote ip))'
# Hermetic git, as build-package.py's git_hermetic (a desk test holds these equal to its): no system or global
# config (the global one names git-lfs filters), hooks off, no automatic gc, no lazy fetch, remote IP denied.
GIT_HERMETIC_ENV = {'PATH': '/usr/bin:/bin', 'HOME': '/var/empty', 'GIT_CONFIG_NOSYSTEM': '1',
                    'GIT_CONFIG_GLOBAL': '/dev/null', 'GIT_NO_LAZY_FETCH': '1', 'GIT_TERMINAL_PROMPT': '0',
                    'GIT_OPTIONAL_LOCKS': '0'}
GIT_HERMETIC_ARGS = ('-c', 'core.hooksPath=/dev/null', '-c', 'gc.auto=0', '-c', 'maintenance.auto=false')
MESA_CONFIG_REFUSED = (r'^(filter\..*|core\.(hookspath|sparsecheckout|sparsecheckoutcone|fsmonitor|autocrlf|eol|'
                       r'safecrlf|worktree)|extensions\.worktreeconfig)$')
TARGETS = {'mesa_clc': 'src/compiler/clc/mesa_clc', 'vtn_bindgen2': 'src/compiler/spirv/vtn_bindgen2',
           'asahi_clc': 'src/asahi/clc/asahi_clc'}
# The configuration of the retired toolchains/scripts/build-mesa-clc-native-j813.sh, unchanged: only the
# three generators are built. libclc is not looked up (Mesa's meson.build wants it only for rusticl and
# microsoft-clc), so mesa_clc does not link it, here or on the Linux builder of the retired pin.
MESON_OPTIONS = ['--wrap-mode=nodownload', '--buildtype=release', '-Db_ndebug=true',
                 '-Dllvm=enabled', '-Dshared-llvm=enabled',
                 '-Dmesa-clc=enabled', '-Dinstall-mesa-clc=true',
                 '-Dprecomp-compiler=enabled', '-Dinstall-precomp-compiler=true',
                 '-Dtools=asahi', '-Dgallium-drivers=', '-Dvulkan-drivers=', '-Dplatforms=',
                 '-Dglx=disabled', '-Degl=disabled', '-Dgbm=disabled', '-Dopengl=false',
                 '-Dgles1=disabled', '-Dgles2=disabled',
                 '-Dzstd=disabled', '-Dvalgrind=disabled', '-Dbuild-tests=false']


class Stop(Exception):
    pass


def fsha(p):
    return hashlib.sha256(Path(p).read_bytes()).hexdigest()


def out_of(argv, env):
    r = subprocess.run(argv, env=env, capture_output=True, text=True)
    if r.returncode != 0:
        raise Stop(f'{argv} failed (rc {r.returncode}): {r.stderr.strip()[-400:]}')
    return r.stdout.strip()


def environment(dest):
    nt = PINS['native_tools']
    tc = PINS['toolchains']
    # The Windows build's PATH order: the Mesa Python (mako, yaml) first, then Meson and LLVM.
    py = Path(PINS['tools']['mesa_python']).parent
    return {'PATH': f"{py}:{tc}/mesa-venv/bin:{nt['llvm']}/bin:/opt/homebrew/bin:/usr/bin:/bin:/usr/sbin:/sbin",
            'HOME': os.path.expanduser('~'), 'LANG': 'en_US.UTF-8', 'TMPDIR': str(dest / 'tmp'),
            'CC': f"{nt['llvm']}/bin/clang", 'CXX': f"{nt['llvm']}/bin/clang++",
            'PKG_CONFIG': PINS['tools']['pkg_config'],
            'PKG_CONFIG_PATH': f"{nt['llvmspirvlib']}/lib/pkgconfig:{nt['spirv_tools_pkgconfig']}",
            # The translator's .pc names its pre-move prefix; pkgconf takes it from the file's location.
            'PKG_CONFIG_RELOCATE_PATHS': '1',
            'MESON_PACKAGE_CACHE_DIR': f'{tc}/meson-packagecache'}


def versions(env):
    """The compilers the three programs are built with and link, checked against PINS.json."""
    nt = PINS['native_tools']
    pc = PINS['tools']['pkg_config']
    got = {'llvm': out_of([f"{nt['llvm']}/bin/llvm-config", '--version'], env),
           'clang': out_of([env['CC'], '--version'], env).splitlines()[0],
           'llvmspirvlib': out_of([pc, '--modversion', 'LLVMSPIRVLib'], env),
           'spirv_tools': out_of([pc, '--modversion', 'SPIRV-Tools'], env),
           'glslang': out_of([nt['glslang'], '--version'], env).splitlines()[0],
           'meson': out_of([f"{PINS['toolchains']}/mesa-venv/bin/meson", '--version'], env)}
    want = {'llvm': nt['llvm_version'], 'llvmspirvlib': nt['llvmspirvlib_version'],
            'spirv_tools': nt['spirv_tools_version']}
    for k, v in want.items():
        if got[k] != v:
            raise Stop(f'{k} is {got[k]!r}, PINS.json native_tools says {v!r}')
    if not got['glslang'].endswith(':' + nt['glslang_version']):
        raise Stop(f"glslangValidator is {got['glslang']!r}, PINS.json says {nt['glslang_version']!r}")
    if f"version {nt['llvm_version']}" not in got['clang']:
        raise Stop(f"clang is {got['clang']!r}, not LLVM {nt['llvm_version']}")
    return got


def git_hermetic(cwd, *args, text=True):
    return subprocess.run(['/usr/bin/sandbox-exec', '-p', SANDBOX, '/usr/bin/git', *GIT_HERMETIC_ARGS, '-C', str(cwd),
                           *args], capture_output=True, text=text, env=GIT_HERMETIC_ENV)


def mesa_source_tar(commit, repo=None):
    """`git archive` of the commit from the pinned Mesa repository's objects, so no checkout of Mesa is an input of
    any kind; refused unless the commit is there (nothing is fetched) and the repository's own config sets nothing
    that changes what is written (a filter, line-ending conversion; the same rule as build-package.py's
    mesa_repo_check). `repo` is for the desk tests only."""
    repo = PINS['mesa']['repository'] if repo is None else repo
    if not re.fullmatch(r'[0-9a-f]{40}', commit):
        raise Stop(f'the Mesa commit {commit!r} is not a full commit id')
    if git_hermetic(repo, 'cat-file', '-e', commit + '^{commit}').returncode:
        raise Stop(f'the Mesa commit {commit} is not in {repo} (nothing is fetched)')
    cfg = git_hermetic(repo, 'config', '--local', '--includes', '--get-regexp', MESA_CONFIG_REFUSED)
    if cfg.returncode not in (0, 1) or cfg.stdout.strip():
        raise Stop(f'the Mesa repository {repo} sets config a clean archive cannot have: '
                   f'{(cfg.stdout or cfg.stderr).strip()[:300]}')
    r = git_hermetic(repo, 'archive', '--format=tar', commit, text=False)
    if r.returncode or not r.stdout:
        raise Stop(f'git archive {commit} failed in {repo}: {r.stderr.decode(errors="replace").strip()[-300:]}')
    return r.stdout


def run(argv, env, cwd):
    print('+ ' + ' '.join(argv), flush=True)
    rc = subprocess.run(['/usr/bin/sandbox-exec', '-p', SANDBOX, *argv], env=env, cwd=str(cwd)).returncode
    if rc != 0:
        raise Stop(f'{argv[0]} failed (rc {rc})')


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument('--commit', required=True, help='the full Mesa commit to build from')
    ap.add_argument('--dest', type=Path, required=True, help='a new folder')
    a = ap.parse_args()
    if not re.fullmatch(r'[0-9a-f]{40}', a.commit):
        raise Stop('--commit must be a full 40-digit commit id')
    dest = a.dest.resolve()
    dest.mkdir(parents=True, exist_ok=False)
    for d in ('src', 'tmp', 'bin'):
        (dest / d).mkdir()
    env = environment(dest)
    got = versions(env)
    print('native tools: ' + json.dumps(got, sort_keys=True), flush=True)

    tar = mesa_source_tar(a.commit)
    subprocess.run(['/usr/bin/tar', '-xf', '-', '-C', str(dest / 'src')], input=tar, check=True)
    meson = f"{PINS['toolchains']}/mesa-venv/bin/meson"
    run([meson, 'setup', str(dest / 'build'), str(dest / 'src'), *MESON_OPTIONS], env, dest)
    run([PINS['native_tools']['ninja'], '-C', str(dest / 'build'), *TARGETS.values()], env, dest)

    if versions(env) != got:
        raise Stop('a compiler changed during the build')
    programs = {}
    for name, rel in TARGETS.items():
        shutil.copy2(dest / 'build' / rel, dest / 'bin' / name)
        programs[name] = fsha(dest / 'bin' / name)
    links = out_of(['/usr/bin/otool', '-L', str(dest / 'bin/mesa_clc')], env).splitlines()[1:]
    record = {'schema': 'j813-native-tools-v1', 'mesa_commit': a.commit, 'mesa_repository': PINS['mesa']['repository'],
              'meson_options': MESON_OPTIONS, 'versions': got, 'programs': programs,
              'mesa_clc_links': [l.strip().split(' (')[0] for l in links],
              'libclc': PINS['native_tools']['libclc']}
    (dest / 'TOOLS.json').write_text(json.dumps(record, indent=1, sort_keys=True) + '\n')
    for name, h in programs.items():
        print(f'{h}  bin/{name}')
    return 0


if __name__ == '__main__':
    try:
        sys.exit(main())
    except Stop as e:
        print(f'STOP: {e}', file=sys.stderr)
        sys.exit(1)
