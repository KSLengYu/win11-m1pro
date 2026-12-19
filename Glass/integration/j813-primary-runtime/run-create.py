#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Create-path primary kind (umd rebuild R23): the real tritonCreateAliasedTexture2D, tritonIsDirectScanoutCandidate,
tritonAllocateDirectScanout and tritonDxgiToD3dFormat bodies, compiled against modeled runtime callbacks, bridge and
backend (create-shim.h, create-model.h) and driven over swap-chain and shared shapes (create-e2e.c).

Variants:
  change          this tree's umd/compat/tritonResource.c: must request no DIRECT_SCANOUT/NO_CPU_MAP allocation for
                  any shape, bridge on or off, and must still create every flip buffer as a standard primary.
  without-change  ff94438's tritonResource.c (the mutant): must fail on the flip-buffer shape.
  standard-linear (R25): every standard primary linear at width x 4 with a 64K-rounded pitch x height allocation and
                  the standard declaration, or failed closed. Gating since the fix (ruling PM16).
  standard-linear-before-fix  a37d8b7's tritonResource.c (the R25 mutant): must stay RED.
  standard-linear-without-declaration  15aae7b's tritonResource.c (the R26 mutant, no LINEAR_TIGHT): must stay RED.
  create-failure-reported (R28): the real tritonCreateResource setup and external-memory block: a refused standard primary fails
                  the DDI create (E_OUTOFMEMORY via pfnSetErrorCb) with no handle left; its mutant returns S_OK after retiring.
Writes only under --out. No Windows, GPU or scanout runs.
"""
from pathlib import Path
import argparse, hashlib, json, os, re, shutil, subprocess, sys

sys.dont_write_bytecode = True
H = Path(__file__).resolve().parent
R = H.parents[1]
U = R / 'umd/compat/tritonResource.c'
K = R / 'drivers/AppleAgxWddm/core'
MUTANT_REF = 'ff944386d658a3d4e383a89bd8e70f9e65aad601'
# In dependency order. tritonStandardPrimaryLayout (R25 fix) is absent from older sources (the mutant).
NAMES = ['tritonDxgiToD3dFormat', 'tritonIsDirectScanoutCandidate', 'tritonAllocateDirectScanout',
         'tritonStandardPrimaryLayout', 'tritonCreateAliasedTexture2D', 'tritonResourceNeedsExternalMemory']
OPTIONAL = {'tritonStandardPrimaryLayout'}
MUTANT_FAILURE = 'FAIL no direct-scanout flags for shape flip-buffer bridge=1'
R25_BEFORE_REF = 'a37d8b77d538e827b374c81df68680a19bf69b91'
R26_BEFORE_REF = '15aae7ba18ae269035b916e95289eaeb86d6fde1'


def sha(p):
    return hashlib.sha256(Path(p).read_bytes()).hexdigest()


def function(s, name):
    pattern = (r'(?m)^(?:static )?(?:void(?: APIENTRY)?|BOOL|HRESULT|DXGI_FORMAT)[ \t\n]+' + re.escape(name) +
               r'\([^;{]*\)\n\{')
    matches = list(re.finditer(pattern, s))
    assert len(matches) == 1, (name, len(matches))
    start = matches[0].start()
    brace = s.index('{', start)
    depth, end = 1, brace + 1
    while depth:
        depth += (s[end] == '{') - (s[end] == '}')
        end += 1
    return s[start:end] + '\n'


def block(source, start):
    """A verbatim brace-balanced block of the source, from the unique line `start` to its closing brace."""
    assert source.count(start) == 1, start
    i = source.index(start)
    depth, end = 1, source.index('{', i) + 1
    while depth:
        depth += (source[end] == '{') - (source[end] == '}')
        end += 1
    return source[i:end] + '\n'


def outer_create(source):
    """R28: tritonCreateResource's resource setup (:1851-1866) and external-memory block (:1876-1928), verbatim."""
    body = source[source.index('tritonCreateResource(D3D10DDI_HDEVICE hDevice,'):]
    setup_start = '    memset(r, 0, sizeof(*r));\n    r->hRTResource = hRTResource;'
    setup = body[body.index(setup_start):body.index('    tritonTranslateUsage(pArgs, &usage, &cpu, &bind, &misc);')]
    external = block(body, '    if (tritonResourceNeedsExternalMemory(pArgs)) {')
    return ('static void tritonSetError(PTRITON_DEVICE, HRESULT);\n'
            'static void outer_create(PTRITON_DEVICE pD, const D3D11DDIARG_CREATERESOURCE *pArgs,\n'
            '                         D3D10DDI_HRTRESOURCE hRTResource, PTRITON_RESOURCE r, D3D11_USAGE usage,\n'
            '                         UINT cpu, UINT bind, UINT misc, int *declined)\n{\n'
            '    HRESULT hr = E_INVALIDARG;\n' + setup + external + '    *declined = 1;\n}\n')


def program(source, e2e):
    prelude = source[source.index('typedef uint64_t TRITON_VK_IMAGE;'):source.index('SIZE_T APIENTRY')]
    return ('#include "create-shim.h"\n' + prelude + '#include "create-model.h"\n' +
            ''.join(function(source, n) for n in NAMES
                    if n not in OPTIONAL or re.search(r'(?m)^' + re.escape(n) + r'\(', source)) +
            (outer_create(source) if e2e == 'create-outer-e2e.c' else '') +
            f'#include "{e2e}"\n')


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument('--out', type=Path, required=True)
    a = ap.parse_args()
    out = a.out.resolve()
    out.mkdir(parents=True, exist_ok=False)
    files = [U, K / 'agxw_contract.c', K / 'agxw_contract.h', H / 'create-shim.h', H / 'create-model.h',
             H / 'create-e2e.c', H / 'create-linear-e2e.c', H / 'create-outer-e2e.c', H / 'run-create.py']
    pins = {str(p): sha(p) for p in files}
    mutant = subprocess.check_output(['git', 'show', f'{MUTANT_REF}:umd/compat/tritonResource.c'], cwd=R, text=True)
    # R25 fix mutant: the tree before the standard-primary layout fix (a37d8b7) must stay red on the R25 case.
    mutant_r25 = subprocess.check_output(['git', 'show', f'{R25_BEFORE_REF}:umd/compat/tritonResource.c'], cwd=R,
                                         text=True)
    # R26 mutant: the PM16 fix without the LINEAR_TIGHT declaration (15aae7b) must be refused by the kernel model.
    mutant_r26 = subprocess.check_output(['git', 'show', f'{R26_BEFORE_REF}:umd/compat/tritonResource.c'], cwd=R,
                                         text=True)
    # R28 mutant: this tree's source with the layout refusal returning S_OK after it retired the allocation.
    refusal = ('                return DXGI_ERROR_UNSUPPORTED;\n            }\n'
               '            resource->pResource = (ID3D11Resource *)scanout_texture;')
    current = U.read_text()
    assert current.count(refusal) == 1, 'R28 mutant anchor'
    mutant_r28 = current.replace(refusal, refusal.replace('return DXGI_ERROR_UNSUPPORTED;', 'return S_OK;'))
    # (name, source, driver, expectation): 'success' and 'mutant' gate the result; 'expected-red' (R25) is
    # recorded as RED or GREEN and does not gate it until its user-mode fix is ruled in.
    variants = [('change', U.read_text(), 'create-e2e.c', 'success'),
                ('without-change', mutant, 'create-e2e.c', 'mutant'),
                ('standard-linear', U.read_text(), 'create-linear-e2e.c', 'success'),
                ('standard-linear-before-fix', mutant_r25, 'create-linear-e2e.c', 'mutant-red'),
                ('standard-linear-without-declaration', mutant_r26, 'create-linear-e2e.c', 'mutant-red'),
                ('create-failure-reported', U.read_text(), 'create-outer-e2e.c', 'success'),
                ('create-failure-reported-mutant', mutant_r28, 'create-outer-e2e.c', 'mutant-red')]
    cc = Path(shutil.which(os.environ.get('CC', 'clang'))).resolve()
    result = {'scope': 'actual Triton create-path bodies; runtime callbacks, bridge, DXVK textures and layout measurement '
                       'modeled; no Windows/GPU/scanout execution',
              'hardware_accessed': False, 'source_pins': pins, 'mutant_source': f'{MUTANT_REF}:umd/compat/tritonResource.c',
              'mutant_source_sha256': hashlib.sha256(mutant.encode()).hexdigest(),
              'compiler': {'path': str(cc), 'sha256': sha(cc)}, 'cases': []}
    for name, text, e2e, expectation in variants:
        p = out / name
        p.mkdir()
        src = p / 'workflow.c'
        src.write_text(program(text, e2e))
        exe = p / 'workflow'
        cmd = [str(cc), '-std=c11', '-Wall', '-Wextra', '-Werror', '-Wno-unused-function', '-Wno-unused-const-variable',
               '-Wno-unused-parameter', '-Wno-missing-field-initializers', '-g', '-fsanitize=address,undefined',
               '-fno-omit-frame-pointer', '-I', str(H), '-I', str(K), str(src), str(K / 'agxw_contract.c'), '-o', str(exe)]
        b = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        (p / 'build.log').write_text(b.stdout)
        if b.returncode:
            raise RuntimeError('compile failed ' + str(p / 'build.log'))
        rr = subprocess.run([str(exe)], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        (p / 'run.log').write_text(rr.stdout)
        green = rr.returncode == 0 and 'RESULT PASS' in rr.stdout
        if expectation == 'expected-red':
            state = 'GREEN' if green else ('RED' if rr.returncode == 4 and 'RESULT RED' in rr.stdout else 'BROKEN')
            result.setdefault('expected_red', []).append({
                'case': name, 'state': state, 'returncode': rr.returncode, 'driver': e2e,
                'summary': [x for x in rr.stdout.splitlines() if x.startswith(('SUMMARY', 'RESULT'))],
                'violations': [x for x in rr.stdout.splitlines() if x.startswith('VIOLATION')], 'argv': cmd})
            continue
        if expectation == 'success':
            passed = green
        elif expectation == 'mutant-red':
            passed = rr.returncode == 4 and 'RESULT RED' in rr.stdout
        else:
            passed = rr.returncode != 0 and MUTANT_FAILURE in rr.stdout
        result['cases'].append({'case': name, 'passed': passed, 'returncode': rr.returncode, 'driver': e2e,
                                'checks': sum(x.startswith('PASS ') for x in rr.stdout.splitlines()),
                                'observations': [x for x in rr.stdout.splitlines() if x.startswith('OBS ')],
                                'expectation': {'success': 'success', 'mutant-red': 'RESULT RED (R25 before fix)'}.get(
                                    expectation, MUTANT_FAILURE),
                                'argv': cmd})
    assert pins == {str(p): sha(p) for p in files}, 'source changed'
    result['result'] = 'PASS' if all(x['passed'] for x in result['cases']) else 'FAIL'
    result['artifacts'] = {str(p.relative_to(out)): sha(p) for p in out.rglob('*') if p.is_file()}
    (out / 'result.json').write_text(json.dumps(result, indent=2) + '\n')
    print(result['result'], [(x['case'], x['passed'], x['checks']) for x in result['cases']],
          [(x['case'], x['state'], x['summary']) for x in result.get('expected_red', [])])
    return result['result'] != 'PASS'


if __name__ == '__main__':
    raise SystemExit(main())
