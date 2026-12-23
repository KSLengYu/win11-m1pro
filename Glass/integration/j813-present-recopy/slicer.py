#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Header slicer for the present-recopy workflow.

Compiles real KMD function bodies on the host without the WDK: the driver's
own headers (AppleAgxWddm.h, AppleDisplay*.h) are cut into top-level chunks
(#define, typedef, struct/enum/union, prototype, static inline), and only the
chunks the selected bodies need, transitively, are emitted. AGXW_ADAPTER is
emitted with only the members the bodies use, each copied verbatim, so the
fix's new fields are picked up without editing this harness. WDK-free core
headers are included as they are; WDK basics come from shim.h.
"""
import re

COMMENT = re.compile(r'/\*.*?\*/|//[^\n]*', re.S)
IDENT = re.compile(r'\b[A-Za-z_]\w*\b')


CPLUSPLUS = re.compile(r'#\s*if(?:def)?\s*\(?\s*(?:defined\s*\(\s*)?__cplusplus\s*\)?\s*\)?[^\n]*\n.*?#\s*endif[^\n]*', re.S)


def strip_comments(text):
    text = CPLUSPLUS.sub('', text)
    return COMMENT.sub(lambda m: ' ' if m.group(0).startswith('//') else
                       '\n' * m.group(0).count('\n'), text)


def chunks(text):
    """Top-level chunks of a header: (kind, names, text)."""
    text = strip_comments(text)
    out, i, n = [], 0, len(text)
    while i < n:
        while i < n and text[i] in ' \t\r\n':
            i += 1
        if i >= n:
            break
        if text[i] == '#':
            j = i
            while True:
                e = text.find('\n', j)
                e = n if e < 0 else e
                if text[e - 1:e] == '\\':
                    j = e + 1
                    continue
                break
            line = text[i:e]
            m = re.match(r'#\s*define\s+(\w+)', line)
            if m:
                out.append(('define', {m.group(1)}, line + '\n'))
            i = e + 1
            continue
        depth, j = 0, i
        while j < n:
            c = text[j]
            if c == '{':
                depth += 1
            elif c == '}':
                depth -= 1
                if depth == 0:
                    eol = text.find('\n', j)
                    rest = text[j + 1:eol if eol >= 0 else n]
                    if not rest.strip():
                        j += 1
                        break
            elif c == ';' and depth == 0:
                j += 1
                break
            elif c == '#' and depth == 0 and text[j - 1] == '\n':
                break
            j += 1
        body = text[i:j]
        out.append(classify(body))
        i = j
    return [c for c in out if c is not None]


def classify(body):
    b = body.strip()
    if not b:
        return None
    if b.startswith('typedef'):
        tail = b[b.rfind('}') + 1:] if '}' in b else b
        names = set(re.findall(r'\b(\w+)\s*(?:,|;|\[|\))', tail))
        m = re.match(r'typedef\s+(?:struct|union|enum)\s+(\w+)', b)
        if m:
            names.add(m.group(1))
        fp = re.search(r'\(\s*(?:NTAPI\s+|__stdcall\s+)?\*\s*(\w+)\s*\)', b)
        if fp:
            names.add(fp.group(1))
        if '{' not in b and not fp:
            last = re.findall(r'(\w+)\s*;?\s*$', b)
            names |= set(last)
        return ('typedef', names, b + ('\n' if b.endswith(';') else ';\n'))
    m = re.match(r'(?:struct|union|enum)\s+(\w+)\s*\{', b)
    if m:
        names = {m.group(1)}
        if b.startswith('enum'):
            inner = b[b.index('{') + 1:b.rindex('}')]
            names |= set(re.findall(r'(?:^|,)\s*(\w+)', inner))
        return ('struct', names, b + ('\n' if b.endswith(';') else ';\n'))
    if b.startswith('enum') and '{' in b:
        inner = b[b.index('{') + 1:b.rindex('}')]
        return ('struct', set(re.findall(r'(?:^|,)\s*(\w+)', inner)), b + ';\n')
    if b.startswith(('_Static_assert', 'C_ASSERT')):
        return None
    v = re.match(r'(?:static\s+)?(?:const\s+)?\w+\s+\**\s*(\w+)\s*(?:\[[^\]]*\])?\s*=', b)
    if v and '(' not in b.split('=')[0]:
        return ('var', {v.group(1)}, b + ('\n' if b.endswith(';') else ';\n'))
    m = re.search(r'\b(\w+)\s*\([^()]*(?:\([^()]*\)[^()]*)*\)\s*;?\s*$', b.split('{')[0]) if '(' in b else None
    if m and '{' not in b:
        return ('proto', {m.group(1)}, b + ('\n' if b.endswith(';') else ';\n'))
    if m and '{' in b:
        return ('inline', {m.group(1)}, b + '\n')
    return ('other', set(), b + '\n')


def adapter_members(text, tag='_AGXW_ADAPTER', name='AGXW_ADAPTER'):
    """member -> declaration of every member of `typedef struct tag {...} name`."""
    t = strip_comments(text)
    s = t.index('typedef struct %s {' % tag)
    e = t.index('} %s' % name, s)
    body = t[t.index('{', s) + 1:e]
    members, depth, cur = {}, 0, ''
    for c in body:
        cur += c
        if c == '{':
            depth += 1
        elif c == '}':
            depth -= 1
        elif c == ';' and depth == 0:
            decl = cur.strip()
            cur = ''
            if not decl or decl.startswith('#'):
                continue
            decl = re.sub(r'(?m)^\s*#.*$', '', decl).strip()
            tail = decl[decl.rfind('}') + 1:] if '}' in decl else decl
            for name in re.findall(r'\b(\w+)\s*(?:\[[^\]]*\]\s*)*(?:,|;|:\s*\d+\s*[,;]|$)', tail):
                members[name] = decl
    return members


def slice_headers(code, headers, keep_inline, adapter_text, skip=()):
    """Emit the chunks `code` needs. Returns (header_text, adapter_struct)."""
    table = {}
    order = []
    for h in headers:
        for kind, names, txt in chunks(h):
            order.append((kind, names, txt))
            for nm in names:
                table.setdefault(nm, (kind, names, txt))
    members = adapter_members(adapter_text)
    inline_text = ' '.join(txt for kind, names, txt in order if kind == 'inline' and names & set(keep_inline))
    used_members = {m for m in re.findall(r'(?:->|\.)\s*(\w+)', code + inline_text) if m in members}
    chosen, todo, seen_ids = set(), set(IDENT.findall(code)), set()
    adapter_decls = []
    for m in sorted(used_members, key=lambda x: list(members).index(x)):
        if members[m] not in adapter_decls:
            adapter_decls.append(members[m])
    todo |= set(IDENT.findall(' '.join(adapter_decls)))
    while todo:
        ident = todo.pop()
        if ident in seen_ids or ident in skip:
            continue
        seen_ids.add(ident)
        if ident not in table or ident in ('AGXW_ADAPTER', 'PAGXW_ADAPTER', '_AGXW_ADAPTER'):
            continue
        kind, names, txt = table[ident]
        if kind == 'inline' and ident not in keep_inline:
            continue
        if txt in chosen:
            continue
        chosen.add(txt)
        todo |= set(IDENT.findall(txt))
    emitted = [txt for kind, names, txt in order if txt in chosen and kind != 'inline']
    inlines = [txt for kind, names, txt in order if txt in chosen and kind == 'inline']
    adapter = 'struct _AGXW_ADAPTER {\n' + '\n'.join('    ' + d + ';' for d in adapter_decls) + '\n};\n'
    return emitted, inlines, adapter


def reduce_struct(text, tag, name, used):
    """`typedef struct tag {used members only} name, *Pname;` from a header."""
    members = adapter_members(text, tag, name)
    decls = []
    for m in members:
        if m in used and members[m] not in decls:
            decls.append(members[m])
    return ('typedef struct %s {\n' % tag + '\n'.join('    ' + d + ';' for d in decls) +
            '\n} %s, *P%s;\n' % (name, name)), decls
