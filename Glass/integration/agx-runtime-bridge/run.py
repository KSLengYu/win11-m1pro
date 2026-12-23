#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Exact bridge routing -> KMD allocation lifecycle -> Mesa import admission."""
import argparse,hashlib,importlib.util,json,os,pathlib,subprocess
HERE=pathlib.Path(__file__).resolve().parent; ROOT=HERE.parents[1]
OLD=ROOT/'integration/agx-wddm-query-allocation'; CORE=ROOT/'drivers/AppleAgxWddm/core'; KM=CORE.parent/'km'; BRIDGE=ROOT/'gpu/honeykrisp-port/bridge'
spec=importlib.util.spec_from_file_location('original_replay',OLD/'run.py');old=importlib.util.module_from_spec(spec);spec.loader.exec_module(old)
def sha(p):return hashlib.sha256(p.read_bytes()).hexdigest()
def main():
 p=argparse.ArgumentParser();p.add_argument('--mesa',required=True);p.add_argument('--output',required=True);a=p.parse_args()
 lib=pathlib.Path(a.mesa).resolve()/'src/asahi/lib';out=pathlib.Path(a.output).resolve();out.mkdir(parents=True,exist_ok=False)
 receipt={'hardware_accessed':False,'scope':'production bridge dispatch, exact KMD bodies and real Mesa import-size admission with modeled runtime/Dxgkrnl transport','commands':[]}
 try:
  files=[KM/'AppleAgxWddmMemory.c',KM/'AppleAgxWddmEscape.c',CORE/'agxw_contract.c',CORE/'agxw_contract.h',CORE/'agxw_memory.c',CORE/'agxw_memory.h',OLD/'shim.h',OLD/'e2e.c',OLD/'run.py',HERE/'transport.c',HERE/'run.py',lib/'agx_d3dkmt_core.c',lib/'agx_d3dkmt_core.h',lib/'agx_d3dkmt.h',BRIDGE/'agxw_bridge_escape.c',BRIDGE/'agxw_bridge_escape.h',BRIDGE/'agxw_bridge_core.c',BRIDGE/'agxw_bridge_core.h',BRIDGE/'agxw_bridge_ddi.h']
  receipt['source_sha256']={str(p):sha(p) for p in files}
  memory=(KM/'AppleAgxWddmMemory.c').read_text();src='#include "shim.h"\n#include "agxw_bridge_escape.h"\n#include "agx_d3dkmt_core.h"\n'
  src+=''.join(old.function(memory,n) for n in ['AgxwOpenAllocationImpl','AgxwQueryAllocationInfo','AgxwCloseAllocationSingle'])
  src+=(KM/'AppleAgxWddmEscape.c').read_text().replace('#include "AppleAgxWddm.h"','')
  fixture=(OLD/'e2e.c').read_text();fn=old.function(fixture,'query');start=fixture.index(fn);end=start+len(fn)
  assert fixture[start:end].rstrip().endswith('}')
  fixture=fixture[:start]+(HERE/'transport.c').read_text()+fixture[end:]
  anchor='    check(open_on(&second,1,false)==0,"shared allocation opens on second device");'
  assert fixture.count(anchor)==1;fixture=fixture.replace(anchor,'    bridge_negatives(&a,&d);\n'+anchor)
  src+='\n'+fixture;(out/'production-routing.c').write_text(src)
  cmd=[os.environ.get('CC','clang'),'-std=c11','-Wall','-Wextra','-Werror','-g','-fsanitize=address,undefined','-fno-omit-frame-pointer','-I',str(OLD),'-I',str(CORE),'-I',str(BRIDGE),'-I',str(lib),str(out/'production-routing.c'),str(CORE/'agxw_contract.c'),str(CORE/'agxw_memory.c'),str(BRIDGE/'agxw_bridge_core.c'),str(BRIDGE/'agxw_bridge_escape.c'),str(lib/'agx_d3dkmt_core.c'),'-o',str(out/'replay')]
  for name,command in [('build',cmd),('run',[str(out/'replay')])]:
   r=subprocess.run(command,text=True,stdout=subprocess.PIPE,stderr=subprocess.STDOUT);(out/(name+'.log')).write_text(r.stdout);receipt['commands'].append({'argv':command,'returncode':r.returncode})
   if r.returncode:raise RuntimeError(name+' failed: '+str(out/(name+'.log')))
  receipt['checks']=sum(l.startswith('PASS ') for l in (out/'run.log').read_text().splitlines());receipt['verdict']='PASS'
 except Exception as e:receipt['verdict']='FAIL';receipt['error']=str(e)
 receipt['artifacts_sha256']={p.name:sha(p) for p in out.iterdir() if p.is_file()};(out/'result.json').write_text(json.dumps(receipt,indent=2)+'\n');print(json.dumps({'verdict':receipt['verdict'],'checks':receipt.get('checks'),'result':str(out/'result.json'),'error':receipt.get('error')}));return receipt['verdict']!='PASS'
if __name__=='__main__':raise SystemExit(main())
