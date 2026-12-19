#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
import argparse,hashlib,importlib.util,json,pathlib,re,subprocess
HERE=pathlib.Path(__file__).resolve().parent;ROOT=HERE.parents[1];B=ROOT/'gpu/honeykrisp-port/bridge';OLD=ROOT/'integration/agx-runtime-bridge'
spec=importlib.util.spec_from_file_location('extract',ROOT/'integration/agx-wddm-query-allocation/run.py');x=importlib.util.module_from_spec(spec);spec.loader.exec_module(x)
def sha(p):return hashlib.sha256(p.read_bytes()).hexdigest()
def main():
 p=argparse.ArgumentParser();p.add_argument('--mesa',required=True);p.add_argument('--output',required=True);a=p.parse_args();lib=pathlib.Path(a.mesa)/'src/asahi/lib';out=pathlib.Path(a.output).resolve();out.mkdir(parents=True,exist_ok=False)
 files=[B/'agx_d3dkmt_bridge.c',B/'agxw_bridge_core.c',B/'agxw_bridge_core.h',B/'agxw_bridge_ddi.h',lib/'agx_d3dkmt.h',OLD/'host-windows.h',ROOT/'umd/compat/tritonDdiGuard.c',ROOT/'umd/compat/tritonDdiGuard.h',HERE/'context.c',HERE/'run-context.py']
 receipt={'hardware_accessed':False,'scope':'actual context translation, callbacks, token retirement, whole consumer/provider leases and foreground guard; modeled Win32 synchronization/runtime callbacks','source_sha256':{str(f):sha(f) for f in files},'commands':[]}
 try:
  s=(B/'agx_d3dkmt_bridge.c').read_text();src='#include "host-windows.h"\n#include "agxw_bridge_core.h"\n'
  src+='typedef uint64_t ULONGLONG;\ntypedef pthread_mutex_t CRITICAL_SECTION;\nstatic bool InitializeCriticalSectionEx(CRITICAL_SECTION *p,unsigned a,unsigned b){(void)a;(void)b;pthread_mutexattr_t attr;assert(!pthread_mutexattr_init(&attr));assert(!pthread_mutexattr_settype(&attr,PTHREAD_MUTEX_RECURSIVE));assert(!pthread_mutex_init(p,&attr));pthread_mutexattr_destroy(&attr);return true;}\nstatic atomic_uint gate_attempts;\nstatic void EnterCriticalSection(CRITICAL_SECTION *p){assert(!host_lock_depth);atomic_fetch_add(&gate_attempts,1);assert(!pthread_mutex_lock(p));}\nstatic void LeaveCriticalSection(CRITICAL_SECTION *p){assert(!pthread_mutex_unlock(p));}\nstatic void DeleteCriticalSection(CRITICAL_SECTION *p){assert(!pthread_mutex_destroy(p));}\nstatic uint64_t GetTickCount64(void){struct timespec t;clock_gettime(CLOCK_MONOTONIC,&t);return (uint64_t)t.tv_sec*1000+t.tv_nsec/1000000;}\n'
  src+=(ROOT/'umd/compat/tritonDdiGuard.c').read_text().replace('#include <windows.h>','')
  src+='\n#define AGXW_STATUS_DEVICE_REMOVED ((agx_kmt_status)0xC00002B6)\n#define AGXW_STATUS_INVALID_PARAMETER ((agx_kmt_status)0xC000000D)\n'
  src+='static struct agxw_bridge_registry g_registry;\nstatic volatile LONG g_local_calls[AGXW_BRIDGE_MAX_DEVICES],g_local_closing[AGXW_BRIDGE_MAX_DEVICES];\nstatic _Thread_local unsigned g_local_depth[AGXW_BRIDGE_MAX_DEVICES];\n'
  src+=s[s.index('static CRITICAL_SECTION g_context_gate'):s.index('static bool\nconsumer_enter')]
  for n in ['consumer_enter','consumer_leave','consumer_preserve_reentrant','consumer_close','provider_revoked','bridge_enter','bridge_leave']:
   src+=('static bool\n' if n in ['consumer_enter','provider_revoked','bridge_enter'] else 'static void\n')+x.function(s,n)+'\n'
  src+=s[s.index('#define CONSUMER_INVOKE'):s.index('static SRWLOCK g_ctx_lock')]
  src+=s[s.index('static SRWLOCK g_ctx_lock'):s.index('static bool\ndiag_target_handle_locked')]
  src+=s[s.index('#define BRIDGE_INVOKE'):s.index('/* -------------------------------------------------------------------------',s.index('#define PROVIDER'))]
  for n in ['impl_submit_command','impl_destroy_context','impl_wait_from_cpu']:
   src+='static agx_kmt_status\n'+x.function(s,n)+'\n'
  wrappers={}
  for short in ['sc','dc','wcpu']:
   pattern=r'static agx_kmt_status AGX_KMT_API bt_'+short+r'_##N\([^}]+?\}'
   match=re.search(pattern,s);assert match,short
   body=match[0].replace('\\\n','\n').replace('##N','0').replace('(N)','(0)');src+=body+'\n';wrappers[short]=body
  assert 'CONTEXT_INVOKE' not in wrappers['wcpu']
  for name in ['impl_update_gpuva','impl_create_context_virtual','impl_destroy_context','impl_submit_command','impl_signal_from_gpu','impl_wait_from_gpu','impl_escape']:
   assert re.search(r'CONTEXT_INVOKE\(\(N\), '+name+r'\(\(N\), a\)\)',s),name
  src+=(HERE/'context.c').read_text();(out/'production-context.c').write_text(src)
  cmd=['clang','-std=c11','-pthread','-g','-O1','-fsanitize=address,undefined','-Wno-incompatible-pointer-types','-I',str(OLD),'-I',str(ROOT/'umd/compat'),'-I',str(B),'-I',str(lib),str(out/'production-context.c'),str(B/'agxw_bridge_core.c'),'-o',str(out/'replay')]
  for name,argv in [('build',cmd),('run',[str(out/'replay')])]:
   r=subprocess.run(argv,capture_output=True,text=True,timeout=30);(out/(name+'.log')).write_text(r.stdout+r.stderr);receipt['commands'].append({'argv':argv,'returncode':r.returncode})
   if r.returncode:raise RuntimeError(name+' failed')
  mutants={
    'missing-context-serialization':src.replace('EnterCriticalSection(&g_context_gate[(slot_)]);','/* omitted context enter */').replace('LeaveCriticalSection(&g_context_gate[(slot_)]);','/* omitted context leave */'),
    'cpu-wait-holds-context':src.replace('CONSUMER_INVOKE((0), impl_wait_from_cpu((0), a))','CONSUMER_INVOKE((0), CONTEXT_INVOKE((0), impl_wait_from_cpu((0), a)))')}
  receipt['regression_mutations']=[]
  for name,mutated in mutants.items():
   assert mutated!=src;source=out/(name+'.c');binary=out/name;source.write_text(mutated)
   argv=[str(source) if v==str(out/'production-context.c') else str(binary) if v==str(out/'replay') else v for v in cmd]
   r=subprocess.run(argv,capture_output=True,text=True,timeout=30);(out/(name+'-build.log')).write_text(r.stdout+r.stderr)
   if r.returncode:raise RuntimeError('mutant build failed '+name)
   try:
    r=subprocess.run([str(binary)],capture_output=True,text=True,timeout=2);(out/(name+'-run.log')).write_text(r.stdout+r.stderr)
    if r.returncode==0:raise RuntimeError('mutation escaped '+name)
    result={'returncode':r.returncode}
   except subprocess.TimeoutExpired as e:
    if name!='cpu-wait-holds-context':raise
    (out/(name+'-run.log')).write_text('Expected deadlock observed; bounded host replay terminated.\n')
    result={'deadlock_observed':True,'host_process_terminated':True}
   receipt['regression_mutations'].append({'name':name,'rejected':True,**result,'source_sha256':sha(source)})
  receipt['checks']=sum(l.startswith('PASS ') for l in (out/'run.log').read_text().splitlines());receipt['verdict']='PASS'
 except Exception as e:receipt['verdict']='FAIL';receipt['error']=str(e)
 receipt['artifacts_sha256']={p.name:sha(p) for p in out.iterdir() if p.is_file()};(out/'result.json').write_text(json.dumps(receipt,indent=2)+'\n');print(json.dumps({'verdict':receipt['verdict'],'checks':receipt.get('checks'),'error':receipt.get('error'),'result':str(out/'result.json')}));return receipt['verdict']!='PASS'
if __name__=='__main__':raise SystemExit(main())
