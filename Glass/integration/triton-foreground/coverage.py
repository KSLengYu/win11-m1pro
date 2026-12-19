#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Audit actual preprocessed published Triton DDI targets, including setters."""
import argparse, hashlib, json, pathlib, re, subprocess

ROOT = pathlib.Path(__file__).resolve().parents[2]
def sha(p): return hashlib.sha256(p.read_bytes()).hexdigest()
def matching(s, start, opening, closing):
    depth = 0
    for i in range(start, len(s)):
        if s[i] == opening: depth += 1
        elif s[i] == closing:
            depth -= 1
            if not depth: return i
    raise ValueError('unterminated source')

def definition(s, name):
    for m in re.finditer(re.escape(name) + r'\s*\(', s):
        if m.start() and (s[m.start()-1].isalnum() or s[m.start()-1]=='_'): continue
        op = s.index('(', m.start()); end = matching(s, op, '(', ')')
        body = end + 1
        while s[body].isspace(): body += 1
        if s[body] == '{':
            return s[body:matching(s, body, '{', '}')+1]
    return None

def main():
    p=argparse.ArgumentParser();p.add_argument('--compiler',required=True)
    p.add_argument('--winddk',required=True);p.add_argument('--output',required=True);a=p.parse_args()
    out=pathlib.Path(a.output).resolve();out.mkdir(parents=True,exist_ok=False)
    sources=sorted((ROOT/'umd/vendor/triton').glob('*.c'))+sorted((ROOT/'umd/compat').glob('triton*.c'))
    flags=['-std=c11','-E','-P','-D_WIN32_WINNT=0x0A00','-DNTDDI_VERSION=0x0A000010','-DAGX_GPU_DIAG=0',
           '-Wno-ignored-attributes','-Wno-microsoft-enum-forward-reference']
    for include in [pathlib.Path(a.winddk),ROOT/'umd/core',ROOT/'umd/ddi',ROOT/'umd/compat',ROOT/'umd/vendor/triton',ROOT/'drivers/AppleAgxWddm/core']:
        flags+=['-I',str(include)]
    texts={};commands=[]
    for source in sources:
        cmd=[a.compiler,*flags,str(source)];r=subprocess.run(cmd,capture_output=True,text=True)
        commands.append({'argv':cmd,'returncode':r.returncode})
        if r.returncode: raise RuntimeError(r.stderr)
        texts[str(source.relative_to(ROOT))]=r.stdout
        (out/(source.stem+'.i')).write_text(r.stdout)
    assignments=[];targets=set();unclassified=[];callback_storage=[]
    for source,s in texts.items():
        for m in re.finditer(r'(?:->|\.)\s*(pfn\w+)\s*=(?!=)\s*([^;]+);',s):
            rhs=m.group(2).strip()
            names=re.findall(r'\btriton\w+\b',rhs)
            if names:
                targets.add(names[-1]);assignments.append({'source':source,'field':m.group(1),'target':names[-1]})
            elif re.sub(r'[()\s*]|\bvoid\b','',rhs) in ('0','NULL') or re.fullmatch(r'\(PFN\w+\)\s*0',rhs):
                callback_storage.append({'source':source,'field':m.group(1),'kind':'null assignment'})
            elif source=='umd/compat/tritonDxgi.c' and m.group(1) in ('pfnPresentCb','pfnPresentMpoCb') and re.fullmatch(r'args->DXGIBaseDDI.pDXGIBaseCallbacks\s*->pfnPresent(?:Cb|MultiplaneOverlayCb)',rhs):
                callback_storage.append({'source':source,'field':m.group(1),'kind':'runtime callback copied into private storage'})
            else:
                unclassified.append({'source':source,'field':m.group(1),'rhs':rhs})
    exemptions={
        'tritonCalcPrivateDeviceSize':'adapter entry, no device exists',
        'tritonGetSupportedVersions':'adapter entry, no device state',
        'tritonGetCaps':'adapter capability query; no mutable device metadata',
        'tritonCloseAdapter':'adapter lifetime, runtime-owned adapter serialized by runtime',
    }
    coverage=[]
    for name in sorted(targets):
        bodies=[(source,definition(s,name)) for source,s in texts.items()]
        bodies=[(source,body) for source,body in bodies if body is not None]
        if len(bodies)!=1: raise RuntimeError(f'{name}: definitions={len(bodies)}')
        source,body=bodies[0]
        if name in exemptions: kind='adapter';reason=exemptions[name]
        elif name=='tritonCreateDevice' and 'tritonDdiCreate(' in body: kind='private construction';reason='separate construction admission'
        elif name=='tritonDestroyDevice' and 'tritonDdiCloseBegin(' in body: kind='close';reason='close admission, drain, synchronous body'
        elif 'tritonDdiEnter(' in body: kind='guarded';reason='admission precedes function body'
        else: raise RuntimeError(f'unguarded target {name}')
        coverage.append({'target':name,'source':source,'kind':kind,'reason':reason,'body_sha256':hashlib.sha256(body.encode()).hexdigest()})
    if unclassified: raise RuntimeError(f'unclassified pointer writes: {unclassified}')
    caps=(ROOT/'umd/vendor/triton/tritonDDI.c').read_text()
    assert 'pCaps->Caps = D3D11DDICAPS_FREETHREADED;' in caps
    receipt={'verdict':'PASS','hardware_accessed':False,'capability_enabled':True,
      'scope':'preprocessed table assignments and exact function guard presence; does not prove full semantic or runtime correctness',
      'assignments':assignments,'targets':coverage,'runtime_callback_storage':callback_storage,'commands':commands,
      'source_sha256':{str(p):sha(p) for p in sources+[pathlib.Path(__file__)]},
      'preprocessed_sha256':{p.name:sha(p) for p in out.glob('*.i')}}
    (out/'result.json').write_text(json.dumps(receipt,indent=2)+'\n')
    print(json.dumps({'verdict':'PASS','assignments':len(assignments),'targets':len(coverage),'result':str(out/'result.json')}))
if __name__=='__main__':main()
