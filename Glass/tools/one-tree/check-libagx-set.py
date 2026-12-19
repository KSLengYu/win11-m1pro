#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""check-libagx-set.py: desk check of a generated libagx/libpoly set against the Mesa commit it is for.

  python3 -I -B tools/one-tree/check-libagx-set.py --mesa WORKTREE --commit SHA --generated DIR \
      [--reference OLD_SET_DIR --reference-commit OLD_SHA] [--record FILE]

DIR (and OLD_SET_DIR) hold files/<build path> of the generated set: src/asahi/libagx/libagx.{spv,h,cpp},
src/asahi/lib/libagx_shaders.{c,h}, src/poly/cl/libpoly.{spv,h,cpp}.

(a) Entry points. Every libagx_* name the driver calls (src/asahi/vulkan and src/asahi/lib at the commit,
    `git grep` for "libagx_<name>(") is a precompiled kernel (a dispatch macro in libagx_shaders.h), a
    NIR function (libagx.h), or a helper the tree itself defines in C (.c/.h). A name the tree defines
    only in OpenCL (.cl) and the set lacks is MISSING; one defined nowhere is UNKNOWN. Either fails the
    check. For J813 (g17g) the programs of the kernels the driver dispatches that have no g17g entry
    are listed (some kernels are for other chips only); with --reference, one the reference's g17g
    table had fails.
(b) With --reference: the kernels defined in .cl sources that did not change between the reference
    commit and this one, against the reference set: their programs, their argument structs (the
    layout the driver packs, with its static_asserts), and per chip each program's blob: present,
    length in words, and whether the words are equal. Informational: a difference in the blobs is
    expected from the compilers (LLVM, the asahi compiler) and from changed headers the unchanged
    .cl sources include; programs or argument structs that differ for an unchanged source fail.
    --control adds the reference SPIR-V compiled by this set's asahi_clc: which of this set's blobs
    equal those, so the share of the difference that comes from the SPIR-V (LLVM, sources) shows.
Also recorded: whether the G18 tessellation kernel libagx_tess_tri, which LLVM 23 tools once made the
AGX3 packer refuse (asr), is in the set and in its g18g table.
"""
import argparse
import hashlib
import json
import os
import re
import subprocess
import sys
from pathlib import Path

GIT_ENV = {'GIT_NO_LAZY_FETCH': '1', 'PATH': '/usr/bin:/bin', 'HOME': os.path.expanduser('~')}
J813_CHIP = 'g17g'


def git(mesa, *args):
    return subprocess.run(['/usr/bin/git', '-C', mesa, *args], check=True, capture_output=True,
                          text=True, env=GIT_ENV).stdout


def read_set(d):
    f = Path(d) / 'files'
    return {k: (f / p).read_text() for k, p in (
        ('shaders_h', 'src/asahi/lib/libagx_shaders.h'), ('shaders_c', 'src/asahi/lib/libagx_shaders.c'),
        ('libagx_h', 'src/asahi/libagx/libagx.h'), ('libpoly_h', 'src/poly/cl/libpoly.h'))}


def parse_set(s):
    h, c = s['shaders_h'], s['shaders_c']
    kernels = {}
    for m in re.finditer(r'^#define (libagx_\w+?)(_struct)?\(_context, _grid, _barrier[^\n]*\\\n(?:[^\n]*\\\n)*?'
                         r'\s*MESA_DISPATCH_PRECOMP\(_context, _grid, _barrier, (\w+)', h, re.M):
        kernels.setdefault(m.group(1), set()).add(m.group(3))
    programs = dict((n, int(v)) for n, v in re.findall(r'^\s+(LIBAGX_\w+) = (\d+),', h, re.M))
    args = {}
    for m in re.finditer(r'^struct (libagx_\w+)_args \{\n(.*?)^\} PACKED;\n', h, re.M | re.S):
        asserts = re.findall(rf'^static_assert\([^\n]*struct {m.group(1)}_args\b[^\n]*$', h, re.M)
        args[m.group(1)] = m.group(2) + '\n'.join(asserts)
    functions = {}
    for text in (s['libagx_h'], s['libpoly_h']):
        for m in re.finditer(r'^(\w+)\(nir_builder \*b[^\n]*$', text, re.M):
            functions[m.group(1)] = m.group(0)
    blobs = {}
    for m in re.finditer(r'^static const uint32_t (\w+)\[(\d+)\] = \{\n(.*?)^\};', c, re.M | re.S):
        words = re.sub(r'\s', '', m.group(3))
        blobs[m.group(1)] = (int(m.group(2)), hashlib.sha256(words.encode()).hexdigest())
    tables = {}
    for m in re.finditer(r'^const uint32_t \*libagx_(g\w+)\[LIBAGX_NUM_PROGRAMS\] = \{\n(.*?)^\};', c, re.M | re.S):
        tables[m.group(1)] = dict(re.findall(r'\[(LIBAGX_\w+)\] = (\w+),', m.group(2)))
    return {'kernels': kernels, 'programs': programs, 'args': args, 'functions': functions,
            'blobs': blobs, 'tables': tables}


def definitions(mesa, commit):
    """{name: set of file kinds ('cl' or 'c')} for libagx_* names the tree itself defines or declares."""
    out = git(mesa, 'grep', '-n', '-E', r'libagx_[a-z0-9_]+ *\(',
              commit, '--', 'src/asahi', 'src/poly', 'src/compiler/libcl')
    defs = {}
    for line in out.splitlines():
        path = line.split(':', 2)[1]
        text = line.split(':', 3)[3]
        kind = 'cl' if path.endswith('.cl') else 'c'
        if text.lstrip().startswith(('return', 'if', '//', '*', '/*')) or '=' in text.split('(')[0]:
            continue
        head = text.split('(')[0]
        m = re.search(r'\b(libagx_[a-z0-9_]+) *$', head)
        if m and (text.startswith(m.group(1)) or text.startswith(('#define', 'static', 'inline', 'KERNEL'))
                  or re.match(r'^[A-Za-z_][\w \*]*\s\**' + m.group(1) + r' *$', head)):
            defs.setdefault(m.group(1), set()).add(kind)
    return defs


def entry_points(mesa, commit, gen):
    calls = git(mesa, 'grep', '-h', '-E', r'libagx_[a-z0-9_]+ *\(', commit, '--',
                'src/asahi/vulkan', 'src/asahi/lib')
    called = sorted({n for line in calls.splitlines()
                     for n in re.findall(r'(?<![A-Za-z0-9_])(libagx_[a-z0-9_]+)(?= *\()', line)})
    defs = definitions(mesa, commit)
    rows = {'kernel': [], 'function': [], 'helper': [], 'missing': [], 'unknown': []}
    for n in called:
        base = n[:-7] if n.endswith('_struct') else n
        if base in gen['kernels']:
            rows['kernel'].append(n)
        elif n in gen['functions']:
            rows['function'].append(n)
        elif 'c' in defs.get(n, ()):
            rows['helper'].append(n)
        elif 'cl' in defs.get(n, ()):
            rows['missing'].append(n)
        else:
            rows['unknown'].append(n)
    table = gen['tables'].get(J813_CHIP, {})
    no_g17g = []
    for n in rows['kernel']:
        base = n[:-7] if n.endswith('_struct') else n
        for prog in sorted(gen['kernels'][base]):
            progs = [p for p in gen['programs'] if p == prog or re.fullmatch(re.escape(prog) + r'_\d+', p)]
            no_g17g += [p for p in progs if p not in table]
    return called, rows, sorted(set(no_g17g))


def cl_kernels(mesa, commit, kernels):
    """{kernel: .cl file at the commit that defines it (name at column 0)}."""
    out = git(mesa, 'grep', '-n', '-E', r'^libagx_[a-z0-9_]+ *\(', commit, '--', '*.cl')
    where = {}
    for line in out.splitlines():
        _, path, _, text = line.split(':', 3)
        name = text.split('(')[0].strip()
        if name in kernels:
            where.setdefault(name, path)
    return where


def compare(mesa, commit, ref_commit, new, old, control=None):
    changed = set(git(mesa, 'diff', '--name-only', ref_commit, commit, '--', '*.cl').split())
    where = cl_kernels(mesa, commit, new['kernels'])
    unchanged = sorted(k for k, p in where.items() if p not in changed)
    per_chip = {}
    detail = {}
    bad = []
    ctl = {}
    for k in unchanged:
        progs_new = sorted(p for p in new['programs'] if any(p == q or re.fullmatch(re.escape(q) + r'_\d+', p)
                                                              for q in new['kernels'][k]))
        progs_old = sorted(p for p in old['programs'] if any(p == q or re.fullmatch(re.escape(q) + r'_\d+', p)
                                                              for q in old['kernels'].get(k, ())))
        args_same = new['args'].get(k) == old['args'].get(k)
        if progs_new != progs_old or not args_same:
            bad.append({'kernel': k, 'programs_new': progs_new, 'programs_old': progs_old,
                        'args_struct_equal': args_same})
        for chip in sorted(set(new['tables']) | set(old['tables'])):
            for p in progs_new:
                bn = new['tables'].get(chip, {}).get(p)
                bo = old['tables'].get(chip, {}).get(p)
                c = per_chip.setdefault(chip, {'programs': 0, 'only_new': 0, 'only_old': 0, 'equal': 0,
                                               'same_length_differ': 0, 'length_differs': 0, 'ratios': []})
                c['programs'] += 1
                if bn and not bo:
                    c['only_new'] += 1
                    continue
                if bo and not bn:
                    c['only_old'] += 1
                    continue
                if not bn:
                    continue
                ln, hn = new['blobs'][bn]
                lo, ho = old['blobs'][bo]
                bc = control['tables'].get(chip, {}).get(p) if control else None
                if bc:
                    t = ctl.setdefault(chip, {'programs': 0, 'equal_to_control': 0})
                    t['programs'] += 1
                    t['equal_to_control'] += control['blobs'][bc][1] == hn
                if hn == ho:
                    c['equal'] += 1
                elif ln == lo:
                    c['same_length_differ'] += 1
                else:
                    c['length_differs'] += 1
                c['ratios'].append(ln / lo)
                if chip == J813_CHIP:
                    detail[p] = {'old_words': lo, 'new_words': ln, 'equal': hn == ho}
    for c in per_chip.values():
        r = sorted(c.pop('ratios'))
        c['length_ratio_new_over_old'] = ({'min': round(r[0], 3), 'median': round(r[len(r) // 2], 3),
                                           'max': round(r[-1], 3)} if r else None)
    funcs = [f for f, p in cl_functions(mesa, commit, new['functions']).items() if p not in changed]
    func_diff = [f for f in funcs if new['functions'].get(f) != old['functions'].get(f)]
    return {'reference_commit': ref_commit, 'cl_sources_changed': sorted(changed),
            'control_same_spirv_new_compiler': ctl or None,
            'kernels_from_unchanged_cl': unchanged,
            'kernels_with_different_programs_or_args': bad,
            'blobs_per_chip': per_chip, 'g17g_blobs': detail,
            'nir_functions_from_unchanged_cl': len(funcs),
            'nir_function_prototypes_that_differ': func_diff}


def cl_functions(mesa, commit, functions):
    out = git(mesa, 'grep', '-n', '-E', r'^[a-z_]+[a-z0-9_]* *\(', commit, '--', '*.cl')
    where = {}
    for line in out.splitlines():
        _, path, _, text = line.split(':', 3)
        name = text.split('(')[0].strip()
        if name in functions:
            where.setdefault(name, path)
    return where


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument('--mesa', required=True)
    ap.add_argument('--commit', required=True)
    ap.add_argument('--generated', type=Path, required=True)
    ap.add_argument('--reference', type=Path)
    ap.add_argument('--reference-commit')
    ap.add_argument('--control', type=Path, help="libagx_shaders.{c,h} this set's asahi_clc made from the "
                    "reference set's libagx.spv")
    ap.add_argument('--record', type=Path)
    a = ap.parse_args()
    gen = parse_set(read_set(a.generated))
    called, rows, no_g17g = entry_points(a.mesa, a.commit, gen)
    tess = sorted(p for p in gen['programs'] if p.startswith('LIBAGX_TESS_TRI'))
    record = {
        'schema': 'j813-libagx-desk-check-v1', 'mesa_commit': a.commit,
        'generated': {'programs': len(gen['programs']), 'kernel_macros': len(gen['kernels']),
                      'nir_functions': len(gen['functions']), 'blobs': len(gen['blobs']),
                      'chips': {c: len(t) for c, t in sorted(gen['tables'].items())}},
        'entry_points': {'called': len(called), **{k: v if k in ('missing', 'unknown') else len(v)
                                                     for k, v in rows.items()},
                         'checked_by_name': {n: next((k for k, v in rows.items() if n in v), 'not called')
                                             for n in ('libagx_task_setup', 'libagx_buffer_texture_nonresident')},
                         'g17g_programs_absent': no_g17g},
        'g18g_tessellation': {'programs': tess,
                              'in_g18g_table': [p for p in tess if p in gen['tables'].get('g18g', {})]},
    }
    ok = not rows['missing'] and not rows['unknown']
    if a.reference:
        old = parse_set(read_set(a.reference))
        control = None
        if a.control:
            control = parse_set({'shaders_h': (a.control / 'libagx_shaders.h').read_text(),
                                 'shaders_c': (a.control / 'libagx_shaders.c').read_text(),
                                 'libagx_h': '', 'libpoly_h': ''})
        record['reference'] = compare(a.mesa, a.commit, a.reference_commit, gen, old, control)
        lost = [p for p in no_g17g if p in old['tables'].get(J813_CHIP, {})]
        record['entry_points']['g17g_programs_lost_since_reference'] = lost
        ok = (ok and not lost and
              not record['reference']['kernels_with_different_programs_or_args'])
    record['verdict'] = 'PASS' if ok else 'FAIL'
    text = json.dumps(record, indent=1, sort_keys=True) + '\n'
    if a.record:
        a.record.write_text(text)
    print(text, end='')
    return 0 if ok else 1


if __name__ == '__main__':
    sys.exit(main())
