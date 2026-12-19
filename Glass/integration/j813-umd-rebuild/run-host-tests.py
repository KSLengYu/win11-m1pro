#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Run every host-side test and workflow that covers the user-mode driver and its runtime, from this branch,
with explicit inputs, and write one record (host-tests-result.json) with each command, exit code, verdict,
counts and hashed logs/receipts. Writes only under --out. No Windows, GPU or network.

Inputs (all on disk): --mesa, a Mesa source tree (e.g. the fences-tip clone of rebuild-mesa.py); --winddk, the
staged WDK headers of a UMD build (e.g. rebuild.py's C-tip native/aurora-umd/winddk); --umd-dir, that build's
native/aurora-umd folder. The patched DXVK source tree triton-foreground needs is rebuilt here with
gpu/dxvk-port/build-d3d11-windows.sh (DXVK_SCRATCH kept) and its two DLLs are compared with the boot-153 pair.
"""
import argparse
import importlib.util
import json
import os
import re
import subprocess
import sys
import time
from pathlib import Path

sys.dont_write_bytecode = True
HERE = Path(__file__).resolve().parent
_spec = importlib.util.spec_from_file_location('umd_rebuild', HERE / 'rebuild.py')
rb = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(rb)
R = rb.REPO
PY = sys.executable

# Workflows on this branch that cannot run: their pinned inputs lived in worktrees emptied on 2026-11-14.
NOT_RUNNABLE = {
    'integration/j813-native-triton/e2e.py': 'runs package.py, which pins the FREE backend, the .23.0 KMD package and the corrected ICD '
                                            'from emptied worktrees (package.py:8-11)',
    'integration/j813-native-triton/bridge-pair-e2e.py': 'reads build/native-triton/final-01 of the emptied j813-native-triton worktree',
    'integration/j813-native-triton/crt-environment-e2e.py': 'reads agx_d3dkmt_bridge.c of the emptied j813-g17-constant-interpolation '
                                                            'worktree and the emptied j813-native-triton tree',
    'integration/j813-primary-runtime/build-umd.py': 'superseded by rebuild.py: pins the emptied j813-bridge-lifecycle FREE backend '
                                                    'and writes under the source tree',
    'integration/j813-primary-runtime/build-mesa.py': 'superseded by rebuild-mesa.py: builds inside a ~/.codex worktree',
    'umd/tools/scan-ddi-acceptance.py': "scans Microsoft's ARM64 d3d11.dll, which is not on this host; not a UMD test",
}


def run(out, name, argv, env=None, receipt=None, parse=None):
    d = out / name
    d.mkdir(parents=True, exist_ok=True)
    full_env = dict(os.environ)
    full_env.update(TMPDIR=str(d / 'tmp'))
    (d / 'tmp').mkdir(exist_ok=True)
    if env:
        full_env.update(env)
    started = time.time()
    p = subprocess.run([str(a) for a in argv], cwd=R, env=full_env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                       text=True)
    (d / 'stdout.log').write_text(p.stdout)
    row = {'name': name, 'argv': [str(a) for a in argv], 'env': env or {}, 'returncode': p.returncode,
           'seconds': round(time.time() - started, 1), 'log': {'path': str(d / 'stdout.log'), **rb.pin(d / 'stdout.log')}}
    if receipt is not None and Path(receipt).is_file():
        data = json.loads(Path(receipt).read_text())
        row['receipt'] = {'path': str(receipt), **rb.pin(receipt)}
        row['verdict'] = data.get('result') or data.get('verdict')
        if isinstance(data.get('cases'), list):
            row['cases'] = len(data['cases'])
            row['cases_passed'] = sum(1 for c in data['cases'] if c.get('passed', c.get('pass')))
            row['checks'] = sum(c.get('checks') or 0 for c in data['cases'])
        elif data.get('checks') is not None:
            row['checks'] = data['checks'] if not isinstance(data['checks'], list) else len(data['checks'])
        if 'expected_red' in data:
            row['expected_red'] = [{k: x[k] for k in ('case', 'state', 'summary')} for x in data['expected_red']]
    if parse:
        row.update(parse(p.stdout))
    row['passed'] = p.returncode == 0 and row.get('verdict', 'PASS') not in ('FAIL',)
    return row


def ok_lines(stdout):
    oks = [x for x in stdout.splitlines() if re.search(r': OK\b', x)]
    fails = [x for x in stdout.splitlines() if 'FAIL' in x]
    return {'ok_lines': len(oks), 'fail_lines': fails[:10], 'verdict': 'PASS' if not fails else 'FAIL'}


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument('--out', type=Path, required=True)
    ap.add_argument('--mesa', type=Path, required=True)
    ap.add_argument('--winddk', type=Path, required=True)
    ap.add_argument('--umd-dir', type=Path, required=True)
    a = ap.parse_args()
    out = a.out.resolve()
    out.mkdir(parents=True, exist_ok=False)
    mesa, winddk, umd = a.mesa.resolve(), a.winddk.resolve(), a.umd_dir.resolve()
    record = {'schema': 'j813-umd-host-tests-v1', 'started': time.strftime('%Y-%m-%d %H:%M:%S %Z'),
              'branch_commit': rb.git('rev-parse', 'HEAD'), 'branch_status': rb.git('status', '--porcelain'),
              'script': rb.pin(Path(__file__)), 'hardware_accessed': False,
              'inputs': {'mesa': str(mesa), 'mesa_commit': subprocess.check_output(
                  ['git', '-C', str(mesa), 'rev-parse', 'HEAD'], text=True).strip(),
                         'winddk': str(winddk), 'umd_dir': str(umd),
                         'umd_triton_dll': rb.pin(umd / 'AuroraD3D11Triton.dll')},
              'tests': [], 'not_runnable': {}}
    before = rb.worktree_states()

    # Patched DXVK source tree for triton-foreground (kept scratch), rebuilt with the unchanged script.
    dx = out / 'dxvk'
    port = dx / 'src/AuroraSilicon'
    rb.export(record['branch_commit'], ['gpu/dxvk-port'], port)
    tools = dx / 'tools'
    tools.mkdir()
    (tools / 'rg').write_text('#!/bin/zsh\nexec -a rg "' + str(rb.RIPGREP) + '" "$@"\n')
    (tools / 'rg').chmod(0o755)
    env = rb.base_env(dx / 'tmp')
    env.update(DXVK_SOURCE=str(rb.DXVK_SOURCE), TOOLCHAINS=str(rb.TC), BUILD_ROOT=str(dx / 'build'),
               DXVK_SCRATCH=str(dx / 'scratch'), PATH=f"{tools}:{env['PATH']}")
    with (dx / 'build.log').open('w') as log:
        rc = subprocess.run(['/bin/zsh', str(port / 'gpu/dxvk-port/build-d3d11-windows.sh'), 'arm64', 'umd'], env=env,
                            cwd=dx, stdout=log, stderr=subprocess.STDOUT).returncode
    bin_dir = dx / 'build/dxvk-d3d11-umd-windows/arm64/bin'
    record['dxvk_scratch'] = {'returncode': rc, 'scratch': str(dx / 'scratch'),
                              'pair_equals_boot153': rc == 0 and all(
                                  rb.sha(bin_dir / n) == h for n, h in rb.KNOWN_DXVK.items())}

    tests = record['tests']
    tests.append(run(out, 'umd-host-tests', ['/bin/sh', R / 'umd/tests/run-host-tests.sh'],
                     {'CC': 'cc', 'AURORA_ASAHI_WORKSPACE': str(rb.ASAHI)}, parse=ok_lines))
    tests.append(run(out, 'native-triton-entry-gate', [PY, R / 'integration/j813-native-triton/entry-workflow.py',
                                                       '--out', out / 'native-triton-entry-gate/out'],
                     receipt=out / 'native-triton-entry-gate/out/result.json'))
    tests.append(run(out, 'primary-runtime', [PY, R / 'integration/j813-primary-runtime/run.py', '--mesa', mesa,
                                              '--out', out / 'primary-runtime/out'],
                     receipt=out / 'primary-runtime/out/result.json'))
    tests.append(run(out, 'primary-runtime-create', [PY, R / 'integration/j813-primary-runtime/run-create.py',
                                                     '--out', out / 'primary-runtime-create/out'],
                     receipt=out / 'primary-runtime-create/out/result.json'))
    tests.append(run(out, 'triton-foreground', [PY, R / 'integration/triton-foreground/verify.py', '--mesa', mesa,
                                                '--dxvk', dx / 'scratch', '--compiler',
                                                rb.TC / 'llvm-mingw/bin/aarch64-w64-mingw32-clang',
                                                '--winddk', winddk, '--output', out / 'triton-foreground/out'],
                     receipt=out / 'triton-foreground/out/result.json'))
    # The aggregate verdict also requires the AuroraSilicon overlay copy of the bridge to equal Mesa's: record both.
    fg = tests[-1]
    fg_out = out / 'triton-foreground/out'
    fg['children'] = {c.name: json.loads((c / 'result.json').read_text()).get('verdict')
                      for c in sorted(fg_out.iterdir()) if (c / 'result.json').is_file()}
    fg['overlay_bridge_sha256'] = rb.sha(R / 'gpu/honeykrisp-port/bridge/agx_d3dkmt_bridge.c')
    fg['mesa_bridge_sha256'] = rb.sha(mesa / 'src/asahi/lib/agx_d3dkmt_bridge.c')
    fg['overlay_equals_mesa_bridge'] = fg['overlay_bridge_sha256'] == fg['mesa_bridge_sha256']
    for script, name in [('run.py', 'runtime-bridge-transport'), ('run-publisher.py', 'runtime-bridge-publisher'),
                         ('run-adapter.py', 'runtime-bridge-adapter'), ('run-alias.py', 'runtime-bridge-alias')]:
        tests.append(run(out, name, [PY, R / 'integration/agx-runtime-bridge' / script, '--mesa', mesa,
                                     '--output', out / name / 'out'], receipt=out / name / 'out/result.json'))
    tests.append(run(out, 'bridge-abi-conformance', ['/bin/zsh', R / 'gpu/honeykrisp-port/bridge/run-conformance.sh'],
                     {'WINDDK': str(winddk), 'MESALIB': str(mesa / 'src/asahi/lib'), 'TOOLCHAINS': str(rb.TC)},
                     parse=ok_lines))
    tests.append(run(out, 'backend-provenance', [PY, R / 'umd/tools/verify-backend-provenance.py', umd / 'AuroraD3D11.dll',
                                                 '--claim', 'none', '--unstripped', umd / 'AuroraD3D11.unstripped.dll']))

    for rel, why in NOT_RUNNABLE.items():
        record['not_runnable'][rel] = why
    record['other_worktrees_unchanged'] = rb.worktree_states() == before
    record['summary'] = {'run': len(tests), 'passed': sum(t['passed'] for t in tests),
                         'failed': [t['name'] for t in tests if not t['passed']],
                         'not_runnable': len(NOT_RUNNABLE)}
    record['ended'] = time.strftime('%Y-%m-%d %H:%M:%S %Z')
    rb.dump(out / 'host-tests-result.json', record)
    print(json.dumps({'summary': record['summary'], 'dxvk_scratch': record['dxvk_scratch'],
                      'result': str(out / 'host-tests-result.json')}, indent=1))
    return 0 if not record['summary']['failed'] else 1


if __name__ == '__main__':
    raise SystemExit(main())
