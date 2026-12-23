#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Source-bound foreground lifecycle E2E; OS and COM boundary are modeled."""
import argparse,hashlib,importlib.util,json,os,pathlib,subprocess
HERE=pathlib.Path(__file__).resolve().parent;ROOT=HERE.parents[1]
spec=importlib.util.spec_from_file_location('extract',ROOT/'integration/agx-wddm-query-allocation/run.py');extract=importlib.util.module_from_spec(spec);spec.loader.exec_module(extract)
def sha(p):return hashlib.sha256(p.read_bytes()).hexdigest()
def main():
 p=argparse.ArgumentParser();p.add_argument('--output',required=True);a=p.parse_args();out=pathlib.Path(a.output).resolve();out.mkdir(parents=True,exist_ok=False)
 selections={'umd/vendor/triton/tritonView.c':['tritonResourceLinkView','tritonViewUnlink','tritonResourceRecreateViews','tritonCreateRenderTargetView','tritonDestroyRenderTargetView'],
 'umd/vendor/triton/tritonShader.c':['tritonCreateShaderCommon','tritonCreateVertexShader','tritonDestroyShader','tritonUnbindReconVs'],
 'umd/vendor/triton/tritonState.c':['tritonDestroyElementLayout'],
 'umd/compat/tritonDxgi.c':['tritonPresentTakeEventLocked','tritonPresentReturnEventLocked']}
 files=[HERE/'run.py',HERE/'host.h',HERE/'e2e.c',ROOT/'umd/compat/tritonDdiGuard.c',ROOT/'umd/compat/tritonDdiGuard.h',ROOT/'umd/vendor/triton/tritonDDI.c',ROOT/'umd/vendor/triton/triton.h',ROOT/'integration/agx-wddm-query-allocation/run.py']+[ROOT/f for f in selections]
 receipt={'hardware_accessed':False,'capability_enabled':'D3D11DDICAPS_FREETHREADED' in (ROOT/'umd/vendor/triton/tritonDDI.c').read_text(),'scope':'full production foreground guard, selected verbatim DDI bodies; modeled Windows synchronization, COM backend, outer create/destroy shell, shader container construction','commands':[],'source_sha256':{str(f):sha(f) for f in files},'extracted_functions':selections}
 try:
  src=(HERE/'host.h').read_text()+'\n'+(ROOT/'umd/compat/tritonDdiGuard.c').read_text().replace('#include <windows.h>','')+'\n'
  for file,names in selections.items():
   text=(ROOT/file).read_text()
   for name in names:
    function=extract.function(text,name)
    if function.lstrip().startswith(name+'('):
     # Existing extractor begins at the function-name line. Preserve the
     # immediately preceding return type/APIENTRY line verbatim as well.
     function=text[:text.index(function)].splitlines()[-1]+'\n'+function
    src+='\n'+function
  src+='\n'+(HERE/'e2e.c').read_text();(out/'production-e2e.c').write_text(src)
  cmd=[os.environ.get('CC','clang'),'-std=c11','-pthread','-g','-O1','-Wall','-Wextra','-Werror','-Wno-unused-parameter','-Wno-unused-function','-fsanitize=address,undefined','-fno-omit-frame-pointer','-I',str(ROOT/'umd/compat'),str(out/'production-e2e.c'),'-o',str(out/'replay')]
  for name,argv in [('build',cmd),('run',[str(out/'replay')])]:
   r=subprocess.run(argv,capture_output=True,text=True,timeout=60);(out/(name+'.log')).write_text(r.stdout+r.stderr);receipt['commands'].append({'argv':argv,'returncode':r.returncode})
   if r.returncode:raise RuntimeError(name+' failed')
  try:
   r=subprocess.run([str(out/'replay'),'invalid-reentry'],capture_output=True,text=True,timeout=1)
   raise RuntimeError('invalid destructive reentry unexpectedly returned')
  except subprocess.TimeoutExpired as e:
   log=(e.stderr or b'').decode() if isinstance(e.stderr,bytes) else e.stderr or ''
   (out/'invalid-reentry.log').write_text(log)
   if 'preserving active objects' not in log:raise RuntimeError('missing explicit invalid reentry diagnostic')
   receipt['invalid_reentry']={'observed':'diagnosed retention; host harness terminated process','cleanup_complete':False,'valid_api_path':False}
  # Actual creation ordering must match the modeled shell, before any memset.
  body=extract.function((ROOT/'umd/vendor/triton/tritonDDI.c').read_text(),'tritonCreateDevice')
  assert body.index('TRITON_DDI_CREATE_SCOPE')<body.index('memset(p, 0, sizeof(*p))')
  assert '#define TRITON_PRESENT_EVENT_POOL   8' in (ROOT/'umd/vendor/triton/triton.h').read_text() or '#define TRITON_PRESENT_EVENT_POOL 8' in (ROOT/'umd/vendor/triton/triton.h').read_text()
  ddi=(ROOT/'umd/vendor/triton/tritonDDI.c').read_text()
  # The shared KMD extractor starts at the first occurrence; this UMD has a
  # forward declaration before its table fillers, so select the definition.
  destructor=extract.function(ddi[ddi.rindex('static void APIENTRY tritonDestroyDevice('):],'tritonDestroyDevice')
  assert destructor.index('npt_d3d11_wait_backend_completion')<destructor.index('CloseHandle(p->presentEventPool[i])')<destructor.index('tritonBridgeUnpublish(p)')
  mutations={
   'unguarded-view-create':('tritonCreateRenderTargetView','TRITON_DDI_GUARD(hDevice.pDrvPrivate, return);','/* omitted foreground guard */'),
   'dangling-current-shader':('tritonDestroyShader','pD->pCurrentVS = NULL;','/* omitted weak binding clear */'),
   'dangling-current-layout':('tritonDestroyElementLayout','pD->pCurrentLayout = NULL;','/* omitted weak binding clear */'),
   'unbounded-present-events':('tritonPresentTakeEventLocked','pD->presentEventCount >= TRITON_PRESENT_EVENT_POOL','FALSE')}
  receipt['regression_mutations']=[]
  for name,(function,before,after) in mutations.items():
   original=extract.function(src,function);assert before in original
   mutated=src.replace(original,original.replace(before,after,1),1)
   mutant_source=out/(name+'.c');mutant_binary=out/name;mutant_source.write_text(mutated)
   argv=[str(mutant_source) if v==str(out/'production-e2e.c') else str(mutant_binary) if v==str(out/'replay') else v for v in cmd]
   r=subprocess.run(argv,capture_output=True,text=True,timeout=60);(out/(name+'-build.log')).write_text(r.stdout+r.stderr)
   if r.returncode:raise RuntimeError(name+' mutant did not compile')
   r=subprocess.run([str(mutant_binary)],capture_output=True,text=True,timeout=10);(out/(name+'-run.log')).write_text(r.stdout+r.stderr)
   if r.returncode==0:raise RuntimeError(name+' mutation escaped E2E')
   receipt['regression_mutations'].append({'name':name,'returncode':r.returncode,'rejected':True,'source_sha256':sha(mutant_source)})
  receipt['checks']=sum(l.startswith('PASS ') for l in (out/'run.log').read_text().splitlines());receipt['verdict']='PASS'
 except Exception as e:receipt['verdict']='FAIL';receipt['error']=str(e)
 receipt['artifacts_sha256']={p.name:sha(p) for p in out.iterdir() if p.is_file()};(out/'result.json').write_text(json.dumps(receipt,indent=2)+'\n');print(json.dumps({'verdict':receipt['verdict'],'checks':receipt.get('checks'),'error':receipt.get('error'),'result':str(out/'result.json')}));return receipt['verdict']!='PASS'
if __name__=='__main__':raise SystemExit(main())
