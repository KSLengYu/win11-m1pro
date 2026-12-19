#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""GET_TIME case (umd rebuild R27): what Mesa's timestamp consumers return when the kernel's AGXW_ESC_GET_TIME escape
answers at 1 GHz (after the kernel's S0 fix), at 24 MHz (today's kernel), or fails (today's kernel at 1 GHz).

For each Mesa tree (boot 153: ad6e0e20 with AuroraSilicon 3261fa4; ship: codex/j813-mesa-fences 1c230cc with this
branch's contract), the real bodies are taken from the committed blobs (git show), compiled with the real escape ABI
from the matching contract, and run against the model escape in e2e.c. Also records whether Gallium's asahi driver
(the timestamp query and screen get_timestamp) is built into the Windows ICD at all (--ship-build: a rebuild-mesa.py
build directory). Writes only under --out. No Windows, GPU or network.
"""
from pathlib import Path
import argparse, hashlib, json, os, re, shutil, subprocess, sys

sys.dont_write_bytecode = True
H = Path(__file__).resolve().parent
R = H.parents[1]
MESA = Path('/path/to/aurora-silicon/mesa')
TREES = [('boot153', 'ad6e0e20584e6774cdb8dc1c32c2a8ecb451453a', '3261fa41593333a5cca89d8ba64b358cdb8851e7'),
         ('ship', '1c230ccdc7e4fca40138cdf1b1d7a781589b3aa3', 'HEAD')]
BODIES = [('src/asahi/lib/agx_device.c', 'static void', 'agx_init_timestamps'),
          ('src/asahi/lib/agx_device.h', 'static inline uint64_t', 'agx_gpu_timestamp_to_ns'),
          ('src/asahi/lib/agx_device_d3dkmt.c', 'static int', 'd3dkmt_escape'),
          ('src/asahi/lib/agx_device_d3dkmt.c', 'static int', 'd3dkmt_get_time'),
          ('src/asahi/lib/agx_device.c', 'uint64_t', 'agx_get_gpu_timestamp'),
          ('src/asahi/vulkan/hk_device.c', 'static VkResult', 'hk_get_timestamp'),
          ('src/gallium/drivers/asahi/agx_pipe.c', 'static uint64_t', 'agx_get_timestamp')]
SCENARIOS = ['s0-1ghz', '24mhz', 'fail-1ghz']


def sha(b):
    return hashlib.sha256(b).hexdigest()


def body(text, rtype, name):
    m = list(re.finditer(r'(?m)^' + re.escape(rtype) + r'\n' + re.escape(name) + r'\([^;{]*\)\n\{', text))
    assert len(m) == 1, (name, len(m))
    start, depth, end = m[0].start(), 1, text.index('{', m[0].start()) + 1
    while depth:
        depth += (text[end] == '{') - (text[end] == '}')
        end += 1
    return text[start:end] + '\n'


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument('--out', type=Path, required=True)
    ap.add_argument('--ship-build', type=Path, help='a rebuild-mesa.py M2 build directory (compile_commands.json)')
    a = ap.parse_args()
    out = a.out.resolve()
    out.mkdir(parents=True, exist_ok=False)
    cc = Path(shutil.which(os.environ.get('CC', 'clang'))).resolve()
    result = {'scope': 'real Mesa timestamp bodies and escape ABI; D3DKMTEscape modeled; no Windows/GPU', 'hardware_accessed': False,
              'compiler': {'path': str(cc), 'sha256': sha(cc.read_bytes())}, 'harness': {p.name: sha(p.read_bytes()) for p in
              (H / 'shim.h', H / 'e2e.c', H / 'run.py')}, 'trees': {}}
    for label, mesa_ref, as_ref in TREES:
        d = out / label
        core = d / 'core'
        core.mkdir(parents=True)
        archive = subprocess.run(['git', '-C', str(R), 'archive', as_ref, 'drivers/AppleAgxWddm/core'], check=True,
                                 stdout=subprocess.PIPE).stdout
        subprocess.run(['tar', '-xf', '-', '-C', str(core), '--strip-components', '3'], input=archive, check=True)
        blobs, parts = {}, []
        for path, rtype, name in BODIES:
            text = subprocess.check_output(['git', '-C', str(MESA), 'show', f'{mesa_ref}:{path}'])
            blobs[path] = sha(text)
            parts.append(body(text.decode(), rtype, name))
        src = d / 'workflow.c'
        src.write_text('#include "shim.h"\n' + ''.join(parts) + '#include "e2e.c"\n')
        exe = d / 'workflow'
        cmd = [str(cc), '-std=c11', '-Wall', '-Wextra', '-Werror', '-Wno-unused-function', '-Wno-format',
               '-g', '-fsanitize=address,undefined', '-I', str(H), '-I', str(core), str(src), '-o', str(exe)]
        b = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        (d / 'build.log').write_text(b.stdout)
        if b.returncode:
            raise SystemExit(f'compile failed: {d / "build.log"}')
        runs = {}
        for s in SCENARIOS:
            r = subprocess.run([str(exe), s], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
            (d / f'{s}.log').write_text(r.stdout)
            line = next((x for x in r.stdout.splitlines() if x.startswith('RESULT ')), '')
            runs[s] = {'returncode': r.returncode, 'passed': r.returncode == 0 and f'PASS scenario {s}' in r.stdout,
                       'values': dict(kv.split('=', 1) for kv in line.split()[1:]),
                       'stderr_lines': [x for x in r.stdout.splitlines() if 'GET_TIME failed' in x]}
        result['trees'][label] = {'mesa_commit': mesa_ref, 'as_commit': subprocess.check_output(
            ['git', '-C', str(R), 'rev-parse', as_ref], text=True).strip(), 'blob_sha256': blobs, 'argv': cmd,
            'scenarios': runs}
    if a.ship_build:
        cmds = json.loads((a.ship_build / 'compile_commands.json').read_text())
        files = [c['file'] for c in cmds]
        result['windows_icd_build'] = {
            'compile_commands': str(a.ship_build / 'compile_commands.json'), 'units': len(files),
            'gallium_asahi_units': sum('gallium/drivers/asahi' in f for f in files),
            'hk_device_units': sum(f.endswith('hk_device.c') for f in files),
            'agx_device_d3dkmt_units': sum(f.endswith('agx_device_d3dkmt.c') for f in files)}
    result['result'] = 'PASS' if all(r['passed'] for t in result['trees'].values()
                                     for r in t['scenarios'].values()) else 'FAIL'
    (out / 'result.json').write_text(json.dumps(result, indent=2) + '\n')
    print(json.dumps({'result': result['result'], 'trees': {k: {s: v['values'] for s, v in t['scenarios'].items()}
                      for k, t in result['trees'].items()}, 'windows_icd_build': result.get('windows_icd_build')}, indent=1))
    return result['result'] != 'PASS'


if __name__ == '__main__':
    raise SystemExit(main())
