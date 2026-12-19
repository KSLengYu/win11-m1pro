#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""The unified preflight's RAM-overlap rule (actual AgxwUnifiedRamOverlap) on a
guest physical memory map, for the six G17 regions. Without --map: two
constructed maps (one with holes at the six regions: admit; one whose RAM
covers them: refuse). With --map FILE (boot 159's RESOURCEMAP Physical
Memory .Translated bytes): runs it and reports the verdict. Create-only
artifact folder; offline; no hardware claim."""
import argparse, hashlib, json, pathlib, re, struct, subprocess
H = pathlib.Path(__file__).resolve().parent
R = H.parents[1]


def pin(p):
    b = pathlib.Path(p).read_bytes()
    return {'sha256': hashlib.sha256(b).hexdigest(), 'bytes': len(b)}


def function(text, name):
    m = re.search(r'(?m)^static int ' + name + r'\(', text)
    assert m, name
    return text[m.start():text.index('\n}\n', m.start()) + 3]


def cm_list(entries):
    """One full list, entries = [(type, flags, start, length32)]."""
    out = struct.pack('<IIIHHI', 1, 15, 0, 1, 1, len(entries))
    for t, f, s, n in entries:
        out += struct.pack('<BBHQI4x', t, 1, f, s, n)
    return out


def main():
    a = argparse.ArgumentParser()
    a.add_argument('--out', type=pathlib.Path, required=True)
    a.add_argument('--map', type=pathlib.Path)
    x = a.parse_args()
    o = x.out.resolve()
    o.mkdir(parents=True, exist_ok=False)
    j813 = R / 'drivers/AppleAgxWddm/km/AppleAgxWddmUnified.c'
    inputs = [j813, H / 'ram-overlap-e2e.c', H / 'ram-overlap-run.py']
    before = {str(p): pin(p) for p in inputs}
    (o / 'ram-overlap.inc').write_text(function(j813.read_text(), 'AgxwUnifiedRamOverlap'))
    cc = '/usr/bin/clang'
    cmd = [cc, '-std=c11', '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined', '-g', '-I' + str(o),
           '-o', str(o / 'ram-overlap'), str(H / 'ram-overlap-e2e.c')]
    r = subprocess.run(cmd, capture_output=True, text=True)
    (o / 'build.log').write_text(r.stdout + r.stderr)
    assert r.returncode == 0, r.stderr[-1500:]
    # Constructed maps (not the guest's): RAM from 0x10000000000 with holes at
    # the regions Mu reserves, and a map whose RAM covers them.
    holes = cm_list([(3, 0, 0x10000000000, 0x2490000),                    # up to the gfx data
                     (7, 0x400, 0x10002700000, 0x3FD830000 >> 16),         # 16 GB to the handoff
                     (3, 0, 0x103fffc0000, 0x40000)])                      # above the ttbs
    covered = cm_list([(7, 0x800, 0x10000000000, 0x4)])                   # 16 GB, no holes
    maps = {'constructed-holes': (holes, 'admit'), 'constructed-covered': (covered, 'refuse')}
    if x.map:
        maps['guest-map'] = (x.map.read_bytes(), None)
        before[str(x.map.resolve())] = pin(x.map)
    results = {}
    for name, (blob, want) in maps.items():
        (o / (name + '.bin')).write_bytes(blob)
        r = subprocess.run([str(o / 'ram-overlap'), str(o / (name + '.bin'))], capture_output=True, text=True)
        (o / (name + '.log')).write_text(r.stdout + r.stderr)
        assert r.returncode == 0, (name, r.returncode, r.stderr[-800:])
        v = json.loads(r.stdout.strip().splitlines()[-1])
        if want is not None:
            assert v['verdict'] == want, (name, v)
        results[name] = v
    assert all(pin(p) == h for p, h in before.items()), 'an input changed during the run'
    result = {'result': 'PASS', 'cases': len(results), 'maps': results, 'command': cmd, 'inputs': before,
              'modelled': 'MmGetPhysicalMemoryRanges taken as the RESOURCEMAP Physical Memory ranges; '
                          'constructed maps are not the guest\'s', 'hardware_qualified': False}
    (o / 'result.json').write_text(json.dumps(result, indent=1) + '\n')
    print(json.dumps({k: v['verdict'] for k, v in results.items()}))


if __name__ == '__main__':
    main()
