#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
import argparse,hashlib,importlib.util,json,pathlib,subprocess
HERE=pathlib.Path(__file__).resolve().parent;ROOT=HERE.parents[1];B=ROOT/'gpu/honeykrisp-port/bridge';U=ROOT/'umd/compat';CORE=ROOT/'drivers/AppleAgxWddm/core'
spec=importlib.util.spec_from_file_location('extract',ROOT/'integration/agx-wddm-query-allocation/run.py');x=importlib.util.module_from_spec(spec);spec.loader.exec_module(x)
def sha(p):return hashlib.sha256(p.read_bytes()).hexdigest()
def main():
 p=argparse.ArgumentParser();p.add_argument('--mesa',required=True);p.add_argument('--output',required=True);a=p.parse_args();lib=pathlib.Path(a.mesa)/'src/asahi/lib';out=pathlib.Path(a.output).resolve();out.mkdir(parents=True,exist_ok=False);receipt={'hardware_accessed':False,'scope':'exact production runtime/raw adapter binding helper and Mesa identity parser with complete modeled owned-handle enumeration','commands':[]}
 try:
  body=x.function((B/'agx_d3dkmt_bridge.c').read_text(),'bridge_adapter_matches')
  src='#include "host-windows.h"\n#include "aurora_gpu_bridge.h"\n#include "agx_d3dkmt_core.h"\n#define AGXW_STATUS_DEVICE_REMOVED ((agx_kmt_status)0xC00002B6)\n#include "adapter.c"\nstatic bool\n'+body;(out/'production-adapter.c').write_text(src)
  cmd=['clang','-std=c11','-g','-fsanitize=address,undefined','-Wno-incompatible-pointer-types','-I',str(HERE),'-I',str(B),'-I',str(U),'-I',str(CORE),'-I',str(lib),str(out/'production-adapter.c'),str(lib/'agx_d3dkmt_core.c'),str(CORE/'agxw_contract.c'),'-pthread','-o',str(out/'replay')]
  receipt['source_sha256']={str(p):sha(p) for p in [B/'agx_d3dkmt_bridge.c',U/'aurora_gpu_bridge.h',lib/'agx_d3dkmt_core.c',lib/'agx_d3dkmt_core.h',lib/'agx_d3dkmt.h',B/'agxw_bridge_ddi.h',CORE/'agxw_contract.c',CORE/'agxw_contract.h',HERE/'adapter.c',HERE/'host-windows.h',HERE/'run-adapter.py']}
  for name,command in [('build',cmd),('run',[str(out/'replay')])]:
   r=subprocess.run(command,text=True,stdout=subprocess.PIPE,stderr=subprocess.STDOUT,timeout=30);(out/(name+'.log')).write_text(r.stdout);receipt['commands'].append({'argv':command,'returncode':r.returncode})
   if r.returncode:raise RuntimeError(name+' failed: '+str(out/(name+'.log')))
  receipt['checks']=sum(l.startswith('PASS ') for l in (out/'run.log').read_text().splitlines());receipt['verdict']='PASS'
 except Exception as e:receipt['verdict']='FAIL';receipt['error']=str(e)
 receipt['artifacts_sha256']={p.name:sha(p) for p in out.iterdir() if p.is_file()};(out/'result.json').write_text(json.dumps(receipt,indent=2)+'\n');print(json.dumps({'verdict':receipt['verdict'],'checks':receipt.get('checks'),'error':receipt.get('error'),'result':str(out/'result.json')}));return receipt['verdict']!='PASS'
if __name__=='__main__':raise SystemExit(main())
