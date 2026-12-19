#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Offline miniport allocation lifecycle E2E; no hardware or Windows execution."""
import argparse, hashlib, json, os, pathlib, subprocess
HERE=pathlib.Path(__file__).resolve().parent
ROOT=HERE.parents[1]
CORE=ROOT/'drivers/AppleAgxWddm/core'
KM=ROOT/'drivers/AppleAgxWddm/km'
def sha(p): return hashlib.sha256(p.read_bytes()).hexdigest()
def function(s,name):
    pos=s.index(name+'('); start=s.rfind('\n',0,pos)+1
    brace=s.index('{',pos); depth=1; end=brace+1
    while depth:
        depth+=(s[end]=='{')-(s[end]=='}');end+=1
    return s[start:end]+'\n'
def main():
    ap=argparse.ArgumentParser();ap.add_argument('--output',required=True);a=ap.parse_args()
    out=pathlib.Path(a.output).resolve();out.mkdir(parents=True,exist_ok=False)
    receipt={'hardware_accessed':False,'scope':'exact production DDI bodies with modeled Dxgkrnl callbacks','commands':[]}
    sources=[KM/'AppleAgxWddmMemory.c',KM/'AppleAgxWddmEscape.c',KM/'AppleAgxWddm.h',CORE/'agxw_contract.c',CORE/'agxw_contract.h',CORE/'agxw_memory.c',CORE/'agxw_memory.h',KM.parent/'AppleAgxWddmJ813.inf',HERE/'e2e.c',HERE/'shim.h',HERE/'run.py',HERE/'FAILURE-MODEL.md']
    receipt['source_sha256']={str(p.relative_to(ROOT)):sha(p) for p in sources}
    receipt['base_head']=subprocess.check_output(['git','-C',str(ROOT),'rev-parse','HEAD'],text=True).strip()
    try:
        memory=(KM/'AppleAgxWddmMemory.c').read_text()
        generated='#include "shim.h"\n'+''.join(function(memory,n) for n in ['AgxwOpenAllocationImpl','AgxwQueryAllocationInfo','AgxwCloseAllocationSingle'])
        generated+=(KM/'AppleAgxWddmEscape.c').read_text().replace('#include "AppleAgxWddm.h"','')
        generated+='\n#include "e2e.c"\n';(out/'production-replay.c').write_text(generated)
        cmd=[os.environ.get('CC','clang'),'-std=c11','-Wall','-Wextra','-Werror','-g','-fsanitize=address,undefined','-fno-omit-frame-pointer','-I',str(HERE),'-I',str(CORE),str(out/'production-replay.c'),str(CORE/'agxw_contract.c'),str(CORE/'agxw_memory.c'),'-o',str(out/'replay')]
        for name,command in [('build',cmd),('run',[str(out/'replay')])]:
            p=subprocess.run(command,text=True,stdout=subprocess.PIPE,stderr=subprocess.STDOUT)
            (out/(name+'.log')).write_text(p.stdout);receipt['commands'].append({'argv':command,'returncode':p.returncode})
            if p.returncode:raise RuntimeError(name+' failed; see '+str(out/(name+'.log')))
        receipt['checks']=sum(x.startswith('PASS ') for x in (out/'run.log').read_text().splitlines())
        mutants={
          'device_specific_removed':('get.Flags.DeviceSpecific = 1;','get.Flags.DeviceSpecific = 0;'),
          'device_binding_removed':('open->Adapter == Adapter && open->Device == device &&','open->Adapter == Adapter &&'),
          'handle_binding_removed':('open->RuntimeAllocation == Query->allocation &&',''),
          'release_removed':('Adapter->DxgkInterface.DxgkCbReleaseHandleData(release);','(void)release;'),
          'size_bound_removed':('allocation->Plan.allocation_size >= allocation->Plan.requested_size &&',''),
          'version_check_removed':('Query->version != AGXW_ALLOCATION_INFO_VERSION ||',''),
        }
        receipt['mutants']=[]
        for name,(old,new) in mutants.items():
            if generated.count(old)!=1:raise RuntimeError('non-unique mutation anchor '+name)
            source=out/(name+'.c');source.write_text(generated.replace(old,new))
            binary=out/name;command=[str(source) if x==str(out/'production-replay.c') else str(binary) if x==str(out/'replay') else x for x in cmd]
            p=subprocess.run(command,text=True,stdout=subprocess.PIPE,stderr=subprocess.STDOUT)
            (out/(name+'-build.log')).write_text(p.stdout)
            if p.returncode:raise RuntimeError('mutant failed to compile: '+name)
            p=subprocess.run([str(binary)],text=True,stdout=subprocess.PIPE,stderr=subprocess.STDOUT)
            (out/(name+'-run.log')).write_text(p.stdout)
            receipt['mutants'].append({'name':name,'build_argv':command,'returncode':p.returncode,'rejected':p.returncode!=0})
            if p.returncode==0:raise RuntimeError('replay missed mutation '+name)
        receipt['verdict']='PASS'
    except Exception as e:receipt['verdict']='FAIL';receipt['error']=str(e)
    receipt['artifacts_sha256']={p.name:sha(p) for p in out.iterdir() if p.is_file()}
    (out/'result.json').write_text(json.dumps(receipt,indent=2)+'\n')
    print(json.dumps({'verdict':receipt['verdict'],'result':str(out/'result.json'),'sha256':sha(out/'result.json'),'error':receipt.get('error'),'checks':receipt.get('checks')}))
    return 0 if receipt['verdict']=='PASS' else 1
if __name__=='__main__':raise SystemExit(main())
