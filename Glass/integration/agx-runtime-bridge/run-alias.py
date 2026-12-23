#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
import argparse,hashlib,importlib.util,json,pathlib,subprocess,time
HERE=pathlib.Path(__file__).resolve().parent;ROOT=HERE.parents[1];B=ROOT/'gpu/honeykrisp-port/bridge'
spec=importlib.util.spec_from_file_location('extract',ROOT/'integration/agx-wddm-query-allocation/run.py');x=importlib.util.module_from_spec(spec);spec.loader.exec_module(x)
def sha(p):return hashlib.sha256(p.read_bytes()).hexdigest()
def struct(s,n):
 start=s.index('struct '+n+' {');end=s.index('\n};',start)+3;return s[start:end]+'\n'
def main():
 p=argparse.ArgumentParser();p.add_argument('--mesa',required=True);p.add_argument('--output',required=True);a=p.parse_args();lib=pathlib.Path(a.mesa)/'src/asahi/lib';out=pathlib.Path(a.output).resolve();out.mkdir(parents=True,exist_ok=False);receipt={'hardware_accessed':False,'scope':'exact shared-alias transaction and teardown functions plus production alias-owner core; modeled Win32 synchronization/runtime bind; reentrant preservation children intentionally terminated by host after proof','commands':[]}
 try:
  source=(lib/'agx_bridge_vma.c').read_text()
  code='#include "host-windows.h"\n#include <errno.h>\n#include "agx_bridge_vma_core.h"\n#include "agxw_bridge_core.h"\nstruct util_vma_heap { int unused; };\nenum agx_chip { TEST_CHIP };\nstruct agx_d3dkmt_winsys {uint64_t key;void *rt;agx_kmt_handle device;};\nstruct agx_device_ops {void *simple_ioctl;};\nstatic const struct agx_device_ops agx_device_d3dkmt_ops={(void*)1};\nstruct agx_device {struct agx_d3dkmt_winsys *hdev;struct agx_device_ops ops;};\nstruct agx_bo {uint64_t uapi_handle;};\n#define AGX_BRIDGE_ARENA_MAX 8u\n#define AGX_BRIDGE_REG_MAX 256u\n#define DRM_ASAHI_BIND_UNBIND 4u\n'
  consumer=(lib/'agx_d3dkmt_bridge.c').read_text()
  code+='static _Thread_local unsigned g_local_depth[AGXW_BRIDGE_MAX_DEVICES];\nstatic volatile LONG g_local_closing[AGXW_BRIDGE_MAX_DEVICES];\n'
  code+='static void\n'+x.function(consumer,'consumer_preserve_reentrant')+'\nvoid\n'+x.function(consumer,'agx_d3dkmt_bridge_wait_teardown')+'\n'
  code+=struct(source,'agx_bridge_arena')+struct(source,'agx_bridge_reg')+'static SRWLOCK g_lock=SRWLOCK_INIT;\nstatic struct agx_bridge_arena g_arena[AGX_BRIDGE_ARENA_MAX];\nstatic struct agx_bridge_reg g_reg[AGX_BRIDGE_REG_MAX];\n'
  code+='static uint64_t agx_d3dkmt_bridge_vm_key(const struct agx_d3dkmt_winsys *w){return w->key;}\nstatic const void *agx_d3dkmt_bridge_rtdevice(const struct agx_d3dkmt_winsys *w){return w->rt;}\nstatic int agx_bo_bind(struct agx_device*,struct agx_bo*,uint64_t,uint64_t,uint64_t,unsigned);\n'
  types={'arena_find':'static int','reg_find':'static int','arena_of':'static struct agx_bridge_arena *','bootstrap_begin':'static bool','bootstrap_end':'static void','bootstrap_bind_unlocked':'static int','agx_bridge_vma_wait_teardown':'void','agx_bridge_vma_winsys_healthy':'bool','agx_bridge_vma_bootstrap_bind':'int','agx_bridge_vma_bootstrap_unbind_all':'void'}
  for name,t in types.items():code+=t+'\n'+x.function(source[source.index('\n'+name+'(')+1:],name)+'\n'
  code+='#include "alias.c"\n';(out/'production-alias.c').write_text(code)
  cmd=['clang','-std=c11','-g','-fsanitize=address,undefined','-I',str(HERE),'-I',str(B),'-I',str(lib),str(out/'production-alias.c'),str(lib/'agx_bridge_vma_core.c'),'-pthread','-o',str(out/'replay')]
  receipt['source_sha256']={str(p):sha(p) for p in [lib/'agx_d3dkmt_bridge.c',lib/'agx_bridge_vma.c',lib/'agx_bridge_vma.h',lib/'agx_bridge_vma_core.c',lib/'agx_bridge_vma_core.h',lib/'agx_device.c',lib/'agx_device_d3dkmt.c',lib/'agxw_bridge_ddi.h',lib/'agx_d3dkmt.h',HERE/'alias.c',HERE/'host-windows.h',HERE/'run-alias.py']}
  r=subprocess.run(cmd,text=True,stdout=subprocess.PIPE,stderr=subprocess.STDOUT);(out/'build.log').write_text(r.stdout);receipt['commands'].append({'argv':cmd,'returncode':r.returncode});assert r.returncode==0,'build failed'
  receipt['cases']=[]
  for case in ['normal','foreign-thread','nested-open','failed-last','failed-handover','reentrant-last','reentrant-departing','reentrant-successor']:
   log=out/(case+'.log')
   with log.open('w') as stream:
    proc=subprocess.Popen([str(out/'replay'),case],stdout=stream,stderr=subprocess.STDOUT)
    if case.startswith('reentrant-'):
     deadline=time.monotonic()+3;proof=False
     while time.monotonic()<deadline and proc.poll() is None:
      if 'preserving reentrant fixed-alias teardown' in log.read_text():proof=True;break
      time.sleep(.01)
     time.sleep(.05);held=proc.poll() is None
     if held:proc.terminate()
     proc.wait(timeout=5);ok=proof and held and 'UNSAFE' not in log.read_text();receipt['cases'].append({'case':case,'preservation_marker':proof,'remained_alive':held,'host_terminated_benign_child':held,'pass':ok})
    else:
     rc=proc.wait(timeout=15);ok=rc==0;receipt['cases'].append({'case':case,'returncode':rc,'pass':ok})
   assert ok,'case failed: '+case
  receipt['verdict']='PASS'
 except Exception as e:receipt['verdict']='FAIL';receipt['error']=str(e)
 receipt['artifacts_sha256']={p.name:sha(p) for p in out.iterdir() if p.is_file()};(out/'result.json').write_text(json.dumps(receipt,indent=2)+'\n');print(json.dumps({'verdict':receipt['verdict'],'cases':len(receipt.get('cases',[])),'error':receipt.get('error'),'result':str(out/'result.json')}));return receipt['verdict']!='PASS'
if __name__=='__main__':raise SystemExit(main())
