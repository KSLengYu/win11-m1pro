#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""J813 unified VidPN target shape: VIDPN-SHAPE-FAILURES.md (option Y; the X' sibling commit carries its own copy).

Extracts the ACTUAL bodies from drivers/AppleDisplay/AppleDisplay.c (the explicit signal fill, the J813 DMM block
with its predicate and the AppleDisplayFillDmmSignalInfo macro, the signal compare, the source and target add and
rebuild checks with their census helpers, the cofunc enumeration (inner), the pinned-mode check,
RecommendMonitorModes (inner) with its census, AppleDisplayLibraryGetVSyncFrequency) and compiles them twice with
the real AppleDisplayModeCore.c, AppleDisplayEdidCore.c and AppleDisplayDirectDmmCore.c: with
APPLE_DISPLAY_EMBEDDED_LIBRARY (the unified AppleAgxWddm build) and without it (the standalone display-only
driver). Modeled: dxgkrnl/DMM, monitor.sys's mode from the EDID DTD, registry writes, the fast mutex.

  python3 -I vidpn-shape-run.py --out DIR      (DIR must not exist; -I because it reads a hardware receipt)

Also: the same schedule against --base-ref (default 4b2e2a4): the standalone trace must be byte-identical and the
embedded expectations of this option must FAIL there; AppleDisplay.c preprocessed with the standalone build's
flags (clang-cl, the WDK) must be identical before and after; mutants must be killed. Create-only artifact folder;
result.json pins every input by sha256. Offline; no hardware claim.
"""
import argparse, base64, hashlib, json, pathlib, re, subprocess

OPTION = 'Y'   # the expectations of the commit this copy ships in; the X' sibling commit carries 'XPRIME'

R = pathlib.Path(__file__).resolve().parents[2]
H = pathlib.Path(__file__).resolve().parent
D = R / 'drivers/AppleDisplay'
CORE = R / 'drivers/AppleAgxWddm/core'
W = pathlib.Path('/path/to/worktree/aura-internal/build/windows-hardware')
BOOT74 = W / 'display-j813-session-07/monitor-query-74-01/response.txt'
# The EDID Windows received for the J813's panel on boot 74 (BasicDisplay's monitor MONITOR\APP1414, "Apple Panel"),
# copied from BOOT74's edid_b64 so the run is repeatable; when the receipt is present the runner checks it still says so.
EDID_B64 = ('AP///////wAGEBQUAAAAAAAhAQSVHhR4Au6Ro1RMmSYPUFQAAAABAQEBAQEBAQEBAQEBAQEBcWgAUKCAGGAYIDYALsQQAAAeAAAA/ABB'
            'cHBsZSBQYW5lbAogAAAAEAAAAAAAAAAAAAAAAAAAAAAAEAAAAAAAAAAAAAAAAAAAAIY=')
WDK = pathlib.Path('/path/to/aurora-silicon/asahi-workspace/build/deps/wdk-arm64-26100.6584/package/c')
SDK = pathlib.Path('/path/to/aurora-silicon/asahi-workspace/build/deps/windows-sdk-cpp-26100.6584/package/c')
CLANG_CL = pathlib.Path('/opt/homebrew/opt/llvm/bin/clang-cl')

FUNCS = ['AppleDisplayGcdUlong', 'AppleDisplayFillSignalInfo',
         'AppleDisplaySourceModeMatches', 'AppleDisplaySignalInfosEqual', 'AppleDisplayDiagCensusMonitorModes',
         'AppleDisplayFillNotSpecifiedSignalInfo', 'AppleDisplayTargetModeMatches', 'AppleDisplayPackSourceModeFields',
         'AppleDisplayPackTargetModeFields', 'AppleDisplayPackSignalFields', 'AppleDisplayInitializeSourceModeCensus',
         'AppleDisplayInitializeTargetModeCensus', 'AppleDisplayRecordSourceModeCensus',
         'AppleDisplayRecordTargetModeCensus', 'AppleDisplayPublishSourceModeCensus',
         'AppleDisplayPublishTargetModeCensus', 'AppleDisplayValidatePath', 'AppleDisplayPinnedModesMatch',
         'AppleDisplayAddSourceModes', 'AppleDisplayAddSingleTargetMode', 'AppleDisplaySourceModeSetNeedsRebuild',
         'AppleDisplayTargetModeSetNeedsRebuild', 'AppleDisplaySourceModeSetWasConsumed',
         'AppleDisplayTargetModeSetWasConsumed', 'AppleDisplayScalingSupportMask', 'AppleDisplayRotationSupportMask',
         'AppleDisplayEnumVidPnCofuncModalityInner', 'AppleDisplayRecommendMonitorModesInner',
         'AppleDisplayLibraryGetVSyncFrequency']
FILL_DMM_SITES = {'AppleDisplayDiagCensusMonitorModes', 'AppleDisplayTargetModeMatches', 'AppleDisplayPinnedModesMatch',
                  'AppleDisplayAddSingleTargetMode', 'AppleDisplayTargetModeSetNeedsRebuild',
                  'AppleDisplayRecommendMonitorModesInner'}
PREDICATE_SITES = {'AppleDisplayDirectFillDmmSignalInfo', 'AppleDisplayAddSingleTargetMode',
                   'AppleDisplayRecommendMonitorModesInner'}


def pin(p):
    b = pathlib.Path(p).read_bytes()
    return {'sha256': hashlib.sha256(b).hexdigest(), 'bytes': len(b)}


def body(t, n):
    """The definition of n: a line that starts with its return type (call sites are indented)."""
    m = re.search(r'(?m)^(?:static\s+)?\w+[\s*]+' + n + r'\([^;]*?\)\s*\{', t)
    assert m, n
    return t[m.start():t.index('\n}\n', m.start()) + 3]


def enclosing(t, i):
    defs = [m for m in re.finditer(r'(?m)^(?:static\s+)?(?:NTSTATUS|VOID|BOOLEAN|ULONG)\s+(?:APIENTRY\s+)?(\w+)\(', t)
            if m.start() < i]
    return defs[-1].group(1) if defs else '?'


def generate(o, src):
    """vidpn-shape.inc: the census gates, the J813 DMM block exactly as written (from its #if through the macro,
    then the #else macro and #endif), the enumeration diagnostics typedef, then the actual bodies in source order."""
    parts = re.findall(r'(?m)^static volatile LONG AppleDisplay(?:Source|Target)ModeCensusPublished = 0;$', src)
    assert len(parts) == 2
    ids = re.findall(r'(?m)^#define APPLE_DISPLAY_VIDPN_(?:SOURCE|TARGET)_ID\s+\w+$', (D / 'AppleDisplay.h').read_text())
    assert len(ids) == 2
    parts = ids + parts
    a = src.index('#if APPLE_DISPLAY_DIRECT_SESSION\n#include "AppleDisplayDirectDmmCore.h"')
    e = src.index('#define AppleDisplayFillDmmSignalInfo AppleDisplayDirectFillDmmSignalInfo\n', a)
    j813 = src[a:e] + '#define AppleDisplayFillDmmSignalInfo AppleDisplayDirectFillDmmSignalInfo\n'
    tail = '#else\n#define AppleDisplayFillDmmSignalInfo AppleDisplayFillSignalInfo\n#endif\n'
    assert src.count(tail) == 1
    s = src.index('typedef struct _APPLE_DISPLAY_ENUM_DIAGNOSTICS {')
    enum_diag = src[s:src.index('} APPLE_DISPLAY_ENUM_DIAGNOSTICS;', s) + len('} APPLE_DISPLAY_ENUM_DIAGNOSTICS;')]
    bodies = {n: body(src, n) for n in FUNCS}
    order = sorted(FUNCS, key=lambda n: src.index(bodies[n]))
    out = parts[:]
    for n in order:
        if n == 'AppleDisplaySourceModeMatches':     # the J813 block sits between the fill and the first compare
            out.append(j813 + tail)
        if n == 'AppleDisplayScalingSupportMask':
            out.append(enum_diag)
        out.append(bodies[n])
    (o / 'vidpn-shape.inc').write_text('\n'.join(out) + '\n')
    return order


def build(o, name, cc, embedded):
    defs = ['-DAPPLE_DISPLAY_DIRECT_SESSION=1', '-DSHAPE_OPTION_' + OPTION + '=1']
    if embedded:
        defs.append('-DAPPLE_DISPLAY_EMBEDDED_LIBRARY=1')
    cmd = [str(cc), '-std=c17', '-Wall', '-Wextra', '-Werror', '-Wno-unused-function', '-Wno-unused-parameter',
           '-Wno-sign-compare', '-fsanitize=address,undefined', '-g', *defs, '-I' + str(o), '-I' + str(D),
           '-I' + str(CORE), '-o', str(o / name), str(H / 'vidpn-shape-e2e.c'), str(D / 'AppleDisplayModeCore.c'),
           str(D / 'AppleDisplayEdidCore.c'), str(D / 'AppleDisplayDirectDmmCore.c'), str(CORE / 'agxw_unified_cadence.c')]
    p = subprocess.run(cmd, capture_output=True, text=True)
    (o / (name + '.build.log')).write_text(p.stdout + p.stderr)
    assert p.returncode == 0, (name, p.stderr[-3000:])
    return cmd


def run(o, binary, edid, which):
    cases = o / ('cases-' + binary)
    cases.mkdir()
    p = subprocess.run([str(o / binary), str(cases), str(edid), which], capture_output=True, text=True)
    (o / (binary + '-' + which + '.log')).write_text(p.stdout + p.stderr)
    last = p.stdout.strip().splitlines()[-1] if p.stdout.strip() else '{}'
    return p.returncode, json.loads(last), p.stderr, cases


def preprocess(o, name, src_file, embedded):
    """AppleDisplay.c through clang-cl /EP with the standalone build's flags (drivers/AppleDisplay/build-macos.sh)."""
    wi, si = WDK / 'Include/10.0.26100.0', SDK / 'Include/10.0.26100.0'
    shim = o / 'wdk-shim'
    if not shim.exists():
        shim.mkdir()
        (shim / 'wdm.h').write_text((wi / 'km/wdm.h').read_text(errors='surrogateescape')
                                    .replace('&##_variable', '&_variable', 1), errors='surrogateescape')
    cmd = [str(CLANG_CL), '--target=aarch64-pc-windows-msvc', '/nologo', '/EP', '/kernel', '/D_ARM64_', '/DARM64',
           '/D_WIN64', '/D_KERNEL_MODE', '/DPOOL_NX_OPTIN=1', '/DNTDDI_VERSION=0x0A000010', '/D_WIN32_WINNT=0x0A00',
           '/DAPPLE_DISPLAY_DIRECT_SESSION=1', '/DAPPLE_DISPLAY_DIRECT_BURST=0',
           '/I', str(shim), '/I', str(wi / 'km/crt'), '/I', str(wi / 'km'), '/I', str(wi / 'shared'),
           '/I', str(si / 'shared'), '/I', str(si / 'ucrt'), '/I', str(D)]
    if embedded:
        cmd += ['/DAPPLE_DISPLAY_EMBEDDED_LIBRARY=1', '/I', str(R / 'drivers/AppleAgxWddm/km'),
                '/I', str(R / 'drivers/AppleAgxWddm/core')]
    cmd += ['--', str(src_file)]
    p = subprocess.run(cmd, capture_output=True)
    (o / (name + '.log')).write_bytes(p.stderr)
    assert p.returncode == 0, (name, p.stderr[-2000:])
    (o / name).write_bytes(p.stdout)
    return p.stdout, cmd


def main():
    a = argparse.ArgumentParser()
    a.add_argument('--out', type=pathlib.Path, required=True)
    a.add_argument('--base-ref', default='4b2e2a4', help='the commit before the shape change')
    args = a.parse_args()
    o = args.out.resolve()
    o.mkdir(parents=True, exist_ok=False)
    inputs = [H / 'vidpn-shape-e2e.c', H / 'vidpn-shape-run.py', H / 'VIDPN-SHAPE-FAILURES.md', D / 'AppleDisplay.c',
              D / 'AppleDisplay.h', D / 'AppleDisplayModeCore.c', D / 'AppleDisplayModeCore.h',
              D / 'AppleDisplayEdidCore.c', D / 'AppleDisplayEdidCore.h', D / 'AppleDisplayDirectDmmCore.c',
              D / 'AppleDisplayDirectDmmCore.h', D / 'AppleDisplayModeSetCensus.h', D / 'AppleDisplayRuntimeTelemetry.h',
              D / 'AppleDisplayPresentCore.h', D / 'AppleDisplayLibrary.h', R / 'drivers/AppleAgxWddm/build-macos.sh',
              D / 'build-macos.sh', CORE / 'agxw_unified_cadence.c', CORE / 'agxw_unified_admission.h', CLANG_CL]
    before = {str(p): pin(p) for p in inputs}

    # The EDID: boot 74's receipt (untrusted data, parsed as JSON only) must still carry EDID_B64.
    edid = base64.b64decode(EDID_B64)
    assert len(edid) == 128
    receipt = None
    if BOOT74.exists():
        r = json.loads(BOOT74.read_text())
        mons = [m for m in r.get('monitors', []) if m.get('hardware_ids') == ['MONITOR\\APP1414']]
        assert len(mons) == 1 and mons[0].get('edid_b64') == EDID_B64 and \
            mons[0].get('parent') == 'ROOT\\BasicDisplay\\0000', 'boot 74 receipt does not carry the pinned EDID'
        receipt = {'path': str(BOOT74), **pin(BOOT74), 'monitor': mons[0].get('id'), 'parent': mons[0].get('parent')}
    (o / 'edid-boot74.bin').write_bytes(edid)

    # Boots 84-86 (AppleDisplay 0.7.1.0, the sample shape, on the J813): the e2e's table of their diag values must
    # be what the receipts (untrusted data, parsed as JSON only) still say.
    e2e = (H / 'vidpn-shape-e2e.c').read_text()
    table = e2e[e2e.index('boot84_86[] = {'):e2e.index('};', e2e.index('boot84_86[] = {'))]
    want84 = {n: int(v, 0) for n, v in re.findall(r'\{"(AgxDiag\w+)", (0x[0-9A-Fa-f]+|\d+)u\}', table)}
    assert len(want84) == 17
    receipts84 = []
    for run_dir, probe in (('run-07-boot84', 'regprobe-b84'), ('run-08-boot85', 'regprobe-b85'),
                           ('run-09-boot86', 'regprobe-b86')):
        p = W / 'gpu-g17-render-01' / run_dir / probe / 'response.txt'
        if not p.exists():
            continue
        dev = json.loads(p.read_text())['devices']['ACPI\\AURA8180\\0']
        assert dev['driver_key']['DriverVersion'].split()[0] == '0.7.1.0', p
        got = {n: int(dev['dev_params'][n].split()[0]) & 0xFFFFFFFF for n in want84}
        assert got == want84, (p, {n: (got[n], want84[n]) for n in want84 if got[n] != want84[n]})
        receipts84.append({'path': str(p), **pin(p)})

    src = (D / 'AppleDisplay.c').read_text()
    base_src = subprocess.run(['git', 'show', args.base_ref + ':drivers/AppleDisplay/AppleDisplay.c'], cwd=R,
                              capture_output=True, text=True, check=True).stdout
    other = subprocess.run(['git', 'diff', '--name-only', args.base_ref, '--', 'drivers/AppleDisplay'], cwd=R,
                           capture_output=True, text=True, check=True).stdout.split()
    # The display driver's own host gate and its records live under drivers/AppleDisplay/tests/ and change with the
    # harness repairs (coordinator's ruling, 2026-11-18): that ONE path prefix is allowed, nothing more general. The
    # check keeps its meaning: the display driver's SOURCE did not move.
    TESTS_PREFIX = 'drivers/AppleDisplay/tests/'
    allowed_tests = sorted(x for x in other if x.startswith(TESTS_PREFIX))
    other = [x for x in other if not x.startswith(TESTS_PREFIX)]
    # 0.20.3.0 U3 (design F, its own expectation commit): AppleDisplayDirectSessionPlatform.c drops the key flush of
    # the periodic owner/session record write (17.2 ms mean, 48.4 ms max, on the D590 service thread on boot 162).
    # That ONE named file is allowed, nothing more general. The check keeps its meaning: that file holds no VidPN
    # code, and AppleDisplay.c's preprocessed identity below is checked as before.
    U3_FILE = 'drivers/AppleDisplay/AppleDisplayDirectSessionPlatform.c'
    allowed_u3 = sorted(x for x in other if x == U3_FILE)
    other = [x for x in other if x != U3_FILE]
    agxw_build = (R / 'drivers/AppleAgxWddm/build-macos.sh').read_text()
    pred = body(src, 'AppleDisplayDirectDmmDisplayOnly')
    fill_sites = sorted(enclosing(src, m.start()) for m in re.finditer(r'\bAppleDisplayFillDmmSignalInfo\(', src))
    pred_sites = sorted(enclosing(src, m.start()) for m in re.finditer(r'\bAppleDisplayJ813DmmDisplayOnly\(\)', src)
                        if not src[m.start() - 20:m.start()].endswith('BOOLEAN '))
    direct = sorted(enclosing(src, m.start()) for m in re.finditer(r'\bAppleDisplayFillSignalInfo\(Device', src))
    want_direct = ['AppleDisplayDirectFillDmmSignalInfo', 'AppleDisplayRecommendMonitorModesInner']
    want_fill = set(FILL_DMM_SITES)
    if OPTION == 'Y':
        want_direct.append('AppleDisplayLibraryGetVSyncFrequency')
    else:
        want_fill.add('AppleDisplayLibraryGetVSyncFrequency')
    checks = {
        # Merged head: commit B (d8f252d) adds one export prototype to AppleDisplayLibrary.h.
        'only AppleDisplay.c changed under drivers/AppleDisplay since the base (plus commit B\'s export prototype)':
            [x for x in other if x != 'drivers/AppleDisplay/AppleDisplayLibrary.h'] in ([], ['drivers/AppleDisplay/AppleDisplay.c']) and
            ('drivers/AppleDisplay/AppleDisplayLibrary.h' not in other or
             [l for l in subprocess.run(['git', 'diff', '-U0', args.base_ref, '--', 'drivers/AppleDisplay/AppleDisplayLibrary.h'],
                                        cwd=R, capture_output=True, text=True, check=True).stdout.splitlines()
              if l.startswith('+') and not l.startswith('+++') and 'VOID AppleDisplayLibraryQuiesceChildConnect(' in l]),
        'AppleDisplayFillDmmSignalInfo is called exactly at the expected sites': sorted(set(fill_sites)) == sorted(want_fill)
            and len(fill_sites) == len(want_fill),
        'AppleDisplayDirectDmmDisplayOnly() is read exactly by the fill, the telemetry slot and the monitor site':
            sorted(set(pred_sites)) == sorted(PREDICATE_SITES),
        'AppleDisplayFillSignalInfo(Device, ...) is called directly only at the expected sites':
            sorted(direct) == sorted(want_direct),
        'the unified build defines APPLE_DISPLAY_DIRECT_SESSION for every file and APPLE_DISPLAY_EMBEDDED_LIBRARY for '
        'AppleDisplay.c only': '/DAPPLE_DISPLAY_DIRECT_SESSION=1' in agxw_build and
            agxw_build.count('/DAPPLE_DISPLAY_EMBEDDED_LIBRARY=1') == 1 and
            re.search(r'if \[\[ \$src == "\$project_dir/drivers/AppleDisplay/AppleDisplay\.c" \]\]; then\n(?:\s*#.*\n)*'
                      r'\s*extra_flags=\(/DAPPLE_DISPLAY_EMBEDDED_LIBRARY=1', agxw_build) is not None,
        'the standalone display-only build does not define APPLE_DISPLAY_EMBEDDED_LIBRARY':
            'EMBEDDED_LIBRARY' not in (D / 'build-macos.sh').read_text(),
        'start: the J813 owner takes asi_disp_timing_j813_fixed(RefreshHz)':
            '(AppleDisplayDirectOwnerActive()\n             ? asi_disp_timing_j813_fixed(RefreshHz, &Device->NativeTiming)'
            in src,
        'start: ActiveFixed120Enabled = (RefreshHz == 120)':
            'Device->ActiveFixed120Enabled =\n        RefreshHz == ASI_DISP_J414S_REFRESH_HZ;' in src,
        'start: the EDID is asi_disp_edid_build(POST size, J414s mm)':
            'asi_disp_edid_build(\n            Device->PostDisplayInfo.Width, Device->PostDisplayInfo.Height,\n'
            '            ASI_DISP_J414S_WIDTH_MM, ASI_DISP_J414S_HEIGHT_MM,\n            Device->Edid)' in src,
        'the 60 Hz monitor path adds nothing and writes AgxDiagMonitorAddSkipped = 1':
            'if (!Device->ActiveFixed120Enabled) {\n        AppleDisplayWriteDiagValue(Device, L"AgxDiagMonitorAddSkipped", 1u,'
            in body(src, 'AppleDisplayRecommendMonitorModesInner'),
    }
    # The flip start's cadence inputs: every writer of ActiveRefreshMilliHz / ActiveVsyncPeriod100ns in the
    # AppleDisplay and AppleAgxWddm sources (an assignment or an address handed out), with file:line.
    writers = []
    for p in sorted(list(D.glob('*.c')) + list((R / 'drivers/AppleAgxWddm/km').glob('*.c')) + list(CORE.glob('*.c'))):
        t = p.read_text(errors='replace')
        for m in re.finditer(r'(?:\b\w+(?:->|\.)(ActiveRefreshMilliHz|ActiveVsyncPeriod100ns)\s*=(?!=)|'
                             r'&\s*\w+(?:->|\.)(?:\w+\.)?(ActiveRefreshMilliHz|ActiveVsyncPeriod100ns)\b)', t):
            writers.append('%s:%d %s [%s]' % (p.relative_to(R), t.count('\n', 0, m.start()) + 1,
                                              ' '.join(t[m.start():t.index('\n', m.start())].split()),
                                              enclosing(t, m.start())))
    start = body(src, 'AppleDisplayStartDevice')
    checks['cadence inputs: the only writers are a zero clear and AppleDisplayStartDevice (no other file, no fill)'] = (
        len(writers) == 4 and all(w.startswith('drivers/AppleDisplay/AppleDisplay.c:') for w in writers) and
        sum(1 for w in writers if '= 0;' in w) == 2 and
        sum(1 for w in writers if w.endswith('[AppleDisplayStartDevice]') and '= 0;' not in w) == 2)
    checks['cadence inputs: StartDevice sets them from the selection\'s RefreshHz only'] = (
        'asi_disp_fixed_refresh_period_100ns(\n            RefreshHz, &Device->ActiveVsyncPeriod100ns)' in start and
        'Device->ActiveRefreshMilliHz = RefreshHz * 1000u;' in start and
        start.count('&RefreshHz)') == 1 and 'asi_disp_j414s_select_fixed_refresh(' in start and
        re.search(r'\bRefreshHz\s*=(?!=)', start) is None)
    checks['cadence inputs: the unified start is AppleDisplayStartDevice (library forward)'] = re.search(
        r'APPLE_DISPLAY_LIBRARY_FORWARD_STATUS\(\s*AppleDisplayLibraryStartDevice, AppleDisplayStartDevice,', src) is not None
    if OPTION == 'Y':
        checks['Y: the predicate is FALSE in the embedded build and unchanged in the standalone one'] = (
            '#if defined(APPLE_DISPLAY_EMBEDDED_LIBRARY)\n    return FALSE;\n#else\n'
            '    return AppleDisplayDirectOwnerActive();\n#endif\n}' in pred)
    else:
        checks["X': the predicate is unchanged"] = '{\n    return AppleDisplayDirectOwnerActive();\n}' in pred
    (o / 'source-checks.json').write_text(json.dumps({'checks': checks, 'fill_dmm_sites': fill_sites,
                                                      'predicate_sites': pred_sites, 'direct_fill_sites': direct,
                                                      'changed_under_drivers_AppleDisplay': other,
                                                      'cadence_input_writers': writers}, indent=1) + '\n')
    assert all(checks.values()), {n: v for n, v in checks.items() if not v}

    cc = pathlib.Path('/opt/homebrew/opt/llvm/bin/clang').resolve()
    before[str(cc)] = pin(cc)
    generate(o, src)
    cmd_e = build(o, 'embedded', cc, True)
    build(o, 'standalone', cc, False)
    rc_e, res_e, err_e, cases_e = run(o, 'embedded', o / 'edid-boot74.bin', 'all')
    assert rc_e == 0 and res_e.get('result') == 'PASS', err_e[-3000:]
    rc_s, res_s, err_s, cases_s = run(o, 'standalone', o / 'edid-boot74.bin', 'all')
    assert rc_s == 0 and res_s.get('result') == 'PASS', err_s[-3000:]

    # The base: the standalone trace is byte-identical; this option's embedded expectations fail there.
    base = o / 'base'
    base.mkdir()
    (base / 'AppleDisplay.c').write_text(base_src)
    generate(base, base_src)
    build(base, 'embedded', cc, True)
    build(base, 'standalone', cc, False)
    brc_s, bres_s, berr_s, bcases_s = run(base, 'standalone', o / 'edid-boot74.bin', 'all')
    assert brc_s == 0 and bres_s.get('result') == 'PASS', berr_s[-3000:]
    standalone_same = ((cases_s / 'standalone.trace').read_bytes() == (bcases_s / 'standalone.trace').read_bytes() and
                       (cases_s / 'standalone.json').read_bytes() == (bcases_s / 'standalone.json').read_bytes())
    assert standalone_same, 'the standalone display-only trace changed'
    brc_e, bres_e, berr_e, _ = run(base, 'embedded', o / 'edid-boot74.bin', 'embedded')
    base_fails = sorted(set(re.findall(r'(?m)^FAIL (.+)$', berr_e)))
    assert brc_e != 0 and base_fails, 'the embedded expectations passed against the base'

    # The standalone build's preprocessed AppleDisplay.c, before and after (comments vanish; code must not move).
    pp_now, pp_cmd = preprocess(o, 'standalone-now.i', D / 'AppleDisplay.c', False)
    pp_base, _ = preprocess(o, 'standalone-base.i', base / 'AppleDisplay.c', False)
    norm = lambda b: b'\n'.join(x.rstrip() for x in b.splitlines() if x.strip())
    pp_identical_raw = pp_now == pp_base
    pp_identical = norm(pp_now) == norm(pp_base)
    assert pp_identical, 'the standalone preprocessed AppleDisplay.c changed'
    em_now, _ = preprocess(o, 'embedded-now.i', D / 'AppleDisplay.c', True)
    em_base, _ = preprocess(o, 'embedded-base.i', base / 'AppleDisplay.c', True)
    import difflib
    em_diff = [x for x in difflib.unified_diff(norm(em_base).decode(errors='replace').splitlines(),
                                               norm(em_now).decode(errors='replace').splitlines(), lineterm='', n=0)
               if x[:1] in '+-' and x[:3] not in ('+++', '---')]
    (o / 'embedded-preprocessed.diff').write_text('\n'.join(em_diff) + '\n')

    # Mutants (applied to this tree's extracted bodies), each must fail the embedded scenario.
    if OPTION == 'Y':
        table = [('rebuild-expects-sample', 'AppleDisplayTargetModeMatches',
                  'AppleDisplayFillDmmSignalInfo(Device, &Expected);',
                  'AppleDisplayJ813FillDmmSignalInfoSampleForMutant(Device, &Expected);',
                  'rebuild nothing'),
                 ('monitor-keeps-j813-block', 'AppleDisplayRecommendMonitorModesInner',
                  'if (AppleDisplayDirectDmmDisplayOnly()) {', 'if (AppleDisplayDirectOwnerActive()) {',
                  'adds no driver monitor mode'),
                 ('y-reverted', 'AppleDisplayDirectDmmDisplayOnly', '    return FALSE;\n',
                  '    return AppleDisplayDirectOwnerActive();\n', 'explicit')]
    else:
        table = [('describe-allocation-explicit', 'AppleDisplayLibraryGetVSyncFrequency',
                  'AppleDisplayFillDmmSignalInfo(Device, &signal);', 'AppleDisplayFillSignalInfo(Device, &signal);',
                  'DescribeAllocation'),
                 ('monitor-mode-explicit', 'AppleDisplayRecommendMonitorModesInner',
                  'AppleDisplayFillDmmSignalInfo(Device, &Mode->VideoSignalInfo);',
                  'AppleDisplayFillSignalInfo(Device, &Mode->VideoSignalInfo);', 'one monitor mode equals'),
                 ('rebuild-expects-explicit', 'AppleDisplayTargetModeMatches',
                  'AppleDisplayFillDmmSignalInfo(Device, &Expected);', 'AppleDisplayFillSignalInfo(Device, &Expected);',
                  'rebuild nothing')]
    sample_fill = ('\nstatic VOID AppleDisplayJ813FillDmmSignalInfoSampleForMutant(const PAPPLE_DISPLAY_DEVICE Device,\n'
                   '    D3DKMDT_VIDEO_SIGNAL_INFO *Signal)\n{\n    struct asi_disp_signal S;\n'
                   '    (void)asi_disp_signal_display_only(Device->FrameBuffer.width, Device->FrameBuffer.height, &S);\n'
                   '    RtlZeroMemory(Signal, sizeof(*Signal));\n    Signal->VideoStandard = D3DKMDT_VSS_OTHER;\n'
                   '    Signal->TotalSize.cx = (LONG)S.total_cx; Signal->TotalSize.cy = (LONG)S.total_cy;\n'
                   '    Signal->ActiveSize.cx = (LONG)S.active_cx; Signal->ActiveSize.cy = (LONG)S.active_cy;\n'
                   '    Signal->VSyncFreq.Numerator = S.vsync_numerator; Signal->VSyncFreq.Denominator = S.vsync_denominator;\n'
                   '    Signal->HSyncFreq.Numerator = S.hsync_numerator; Signal->HSyncFreq.Denominator = S.hsync_denominator;\n'
                   '    Signal->PixelRate = (SIZE_T)S.pixel_rate; Signal->ScanLineOrdering = D3DDDI_VSSLO_PROGRESSIVE;\n}\n')
    mutants = []
    for name, func, old_text, new_text, witness in table:
        m = o / ('mutant-' + name)
        m.mkdir()
        inc = (o / 'vidpn-shape.inc').read_text()
        fb = body(inc, func)
        assert fb.count(old_text) == 1, name
        new_inc = inc.replace(fb, fb.replace(old_text, new_text))
        if 'SampleForMutant' in new_text:
            new_inc = new_inc.replace('#define AppleDisplayFillDmmSignalInfo AppleDisplayDirectFillDmmSignalInfo\n',
                                      '#define AppleDisplayFillDmmSignalInfo AppleDisplayDirectFillDmmSignalInfo\n' +
                                      sample_fill, 1)
        (m / 'vidpn-shape.inc').write_text(new_inc)
        build(m, 'embedded', cc, True)
        rc, _, err, _ = run(m, 'embedded', o / 'edid-boot74.bin', 'embedded')
        killed = rc != 0 and any(witness in x for x in re.findall(r'(?m)^FAIL (.+)$', err))
        assert killed, ('mutant survived', name, err[-1500:])
        mutants.append({'name': name, 'function': func, 'exit': rc, 'witness': witness,
                        'failed_checks': sorted(set(re.findall(r'(?m)^FAIL (.+)$', err)))})

    assert all(pin(pathlib.Path(p)) == v for p, v in before.items()), 'an input changed during the run'
    commit = subprocess.run(['git', 'rev-parse', 'HEAD'], cwd=R, capture_output=True, text=True).stdout.strip()
    dirty = bool(subprocess.run(['git', 'status', '--porcelain', '--', 'drivers', 'integration'], cwd=R,
                                capture_output=True, text=True).stdout.strip())
    result = {
        'result': 'PASS', 'option': OPTION, 'workflow': 'integration/j813-unified-display/vidpn-shape-run.py',
        'source_commit': commit, 'source_dirty': dirty, 'base_ref': args.base_ref,
        'checks': res_e['checks'] + res_s['checks'], 'embedded': res_e, 'standalone': res_s,
        'case_files': sorted(x.name for x in list(cases_e.glob('*')) + list(cases_s.glob('*'))),
        'standalone_trace_identical_to_base': standalone_same,
        'standalone_preprocessed_identical_to_base': {'after_blank_line_normalization': pp_identical,
                                                      'raw_bytes': pp_identical_raw,
                                                      'sha256_now': hashlib.sha256(pp_now).hexdigest(),
                                                      'sha256_base': hashlib.sha256(pp_base).hexdigest()},
        'embedded_preprocessed_changed_lines': len(em_diff), 'base_embedded_failed_checks': base_fails,
        'mutants': mutants, 'source_checks': checks, 'boot74_receipt': receipt, 'boot84_86_receipts': receipts84,
        'source_scope': {'enforced': 'only drivers/AppleDisplay/AppleDisplay.c (and commit B\'s one export prototype '
                                     'in AppleDisplayLibrary.h) changed under drivers/AppleDisplay since the base',
                         'allowed_prefix': 'drivers/AppleDisplay/tests/',
                         'allowed_prefix_reason': 'the display driver\'s host gate and its records change with the '
                                                  'harness repairs; coordinator\'s ruling 2026-11-18',
                         'allowed_files_seen': allowed_tests,
                         'allowed_file': U3_FILE,
                         'allowed_file_reason': '0.20.3.0 U3: the periodic record write loses its key flush '
                                                '(design F); the file holds no VidPN code',
                         'allowed_file_seen': allowed_u3},
        'edid_sha256': hashlib.sha256(edid).hexdigest(), 'build_command': cmd_e, 'preprocess_command': pp_cmd,
        'inputs': before, 'hardware_qualified': False,
        'limits': ['dxgkrnl/DMM is modeled; its target-add rule is the hardware table in AppleDisplayDirectDmmTests.c '
                   '(no J813 boot has offered the explicit J813 raster to a full-WDDM2 adapter).',
                   "monitor.sys's mode from the DTD is modeled on the J414s 60 Hz census (.268/.269); the J813's "
                   'EDID-mode fields were never recorded on hardware.',
                   'The schedule (27 enumeration passes, then the pinned check) is a model of DMM, not a trace of it.'],
    }
    (o / 'result.json').write_text(json.dumps(result, indent=2) + '\n')
    print(json.dumps({x: result[x] for x in ('result', 'option', 'checks', 'standalone_trace_identical_to_base')} |
                     {'mutants_killed': len(mutants), 'base_embedded_fails': len(base_fails),
                      'pp_identical': pp_identical, 'pp_raw_identical': pp_identical_raw,
                      'embedded_pp_changed_lines': len(em_diff)}))


if __name__ == '__main__':
    main()
