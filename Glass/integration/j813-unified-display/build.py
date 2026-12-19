#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Recorder reused from integration/j813-primary-scanout/verify.py native_build.
import argparse, hashlib, json, os, subprocess, sys
from pathlib import Path
ROOT=Path(__file__).resolve().parents[2]
D=ROOT/'drivers/AppleAgxWddm'
def digest(p):
 b=Path(p).read_bytes();return {'bytes':len(b),'sha256':hashlib.sha256(b).hexdigest()}
def save(p,v):p.write_text(json.dumps(v,indent=2,sort_keys=True)+'\n')
def run(argv,folder,name,env=None):
 r=subprocess.run([str(x) for x in argv],stdout=subprocess.PIPE,stderr=subprocess.STDOUT,env=env)
 (folder/(name+'.log')).write_bytes(r.stdout);return r
def native_build(out):
    folder=out/'native';folder.mkdir()
    real=Path('/opt/homebrew/opt/llvm/bin/clang-cl')
    linker=Path('/opt/homebrew/bin/lld-link')
    readobj=Path('/opt/homebrew/opt/llvm/bin/llvm-readobj')
    script=D/'build-macos.sh'
    w=folder/'clang-recorder.py'
    w.write_text('''#!/usr/bin/env python3
import os,subprocess,sys,json,hashlib,re
from pathlib import Path
def pin(p):
 b=Path(p).read_bytes();return {'bytes':len(b),'sha256':hashlib.sha256(b).hexdigest()}
real=os.environ['J813_REAL_CLANG'];args=sys.argv[1:];source=args[-1]
before=pin(source)
r=subprocess.run([real,'/showIncludes',*args],stdout=subprocess.PIPE,stderr=subprocess.STDOUT)
text=r.stdout.decode(errors='replace');deps=[]
for line in text.splitlines():
 if 'Note: including file:' in line:deps.append(line.split('Note: including file:',1)[1].strip())
record={'argv':[real,*args],'exit_code':r.returncode,'source':{'path':source,'before':before,'after':pin(source)},'includes':{p:pin(p) for p in deps}}
Path(os.environ['J813_RECORD_DIR'],Path(source).name+'.json').write_text(json.dumps(record,indent=2,sort_keys=True)+'\\n')
print('\\n'.join(line for line in text.splitlines() if 'Note: including file:' not in line))
sys.exit(r.returncode)
''');w.chmod(0o755)
    records=folder/'compile-records';records.mkdir()
    tool_paths=set([real,real.resolve(),linker,linker.resolve(),readobj,readobj.resolve(),script])
    # Bind the implementation libraries, not only small Homebrew launchers.
    pending=[real.resolve(),linker.resolve(),readobj.resolve()]
    visited=set()
    while pending:
        tool=pending.pop()
        if tool in visited: continue
        visited.add(tool)
        for line in subprocess.check_output(['otool','-L',str(tool)],text=True).splitlines()[1:]:
            name=line.strip().split(' (',1)[0]
            if name.startswith('/usr/lib/') or name.startswith('/System/'): continue
            if name.startswith('@rpath/'):
                matches=[tool.parent.parent/'lib'/name.removeprefix('@rpath/'),
                         Path('/opt/homebrew/opt/llvm/lib')/name.removeprefix('@rpath/')]
                dep=next((p.resolve() for p in matches if p.is_file()),None)
                assert dep is not None,name
            elif name.startswith('/'):
                dep=Path(name).resolve(strict=True)
            else: raise AssertionError('unresolved compiler dependency: '+name)
            tool_paths.add(dep);pending.append(dep)
    tools={str(p):digest(p) for p in sorted(tool_paths)}
    env=os.environ.copy();env.update(ASI_ASAHI_WORKSPACE='/path/to/aurora-silicon/asahi-workspace',
        OUT_DIR=str(folder/'package'),CLANG_CL=str(w),J813_REAL_CLANG=str(real),J813_RECORD_DIR=str(records))
    r=run(['zsh',script],folder,'build',env);assert r.returncode==0,'native build failed'
    inputs=dict(tools)
    for p in records.glob('*.json'):
        j=json.loads(p.read_text());assert j['exit_code']==0 and j['source']['before']==j['source']['after']
        inputs[j['source']['path']]=j['source']['before'];inputs.update(j['includes'])
    wdk=Path(env['ASI_ASAHI_WORKSPACE'])/'build/deps/wdk-arm64-26100.6584/package/c/Lib/10.0.26100.0/km/ARM64'
    for n in ['displib.lib','ntoskrnl.lib','hal.lib','libcntpr.lib','bufferoverflowfastfailk.lib']:
        inputs[str(wdk/n)]=digest(wdk/n)
    assert all(digest(p)==h for p,h in inputs.items()),'native input drift'
    save(folder/'inputs.json',inputs)
    binaries={p.name:digest(p) for p in (folder/'package').iterdir() if p.suffix in ['.sys','.inf','.pdb']}
    assert (folder/'package/AppleAgxWddm.inf').is_file()
    r=run([readobj,'--file-headers','--coff-imports',folder/'package/AppleAgxWddm.sys'],folder,'pe')
    assert r.returncode==0 and 'IMAGE_FILE_MACHINE_ARM64' in r.stdout.decode()
    return {'result':'PASS','inputs':digest(folder/'inputs.json'),'input_count':len(inputs),'binaries':binaries}
if __name__=='__main__':
 p=argparse.ArgumentParser();p.add_argument('--out',type=Path,required=True);a=p.parse_args()
 out=a.out.resolve();out.mkdir(parents=True,exist_ok=False)
 result=native_build(out);result.update(hardware_qualified=False,full_enabled=False)
 save(out/'result.json',result);print(json.dumps(result))
