#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
import argparse,hashlib,importlib.util,json,os,shutil,subprocess,sys
from pathlib import Path
H=Path(__file__).resolve().parent;R=H.parents[1]
s=importlib.util.spec_from_file_location('km',H.parent/'agx-wddm-g17-compute-km/run.py');km=importlib.util.module_from_spec(s);s.loader.exec_module(km)
p=argparse.ArgumentParser();p.add_argument('--output',type=Path,required=True);p.add_argument('--mutants',action='store_true');a=p.parse_args();o=a.output.resolve();o.mkdir(parents=True,exist_ok=False)
sha=lambda p:hashlib.sha256(p.read_bytes()).hexdigest()
files=[H/'e2e.c',H/'run.py',H.parent/'agx-wddm-g17-first-compute/e2e.c',km.HERE/'e2e.c',km.JOB_REPLAY,km.BOOT_REPLAY,H/'README.md',R/'drivers/AppleAgxWddm/FAILURE-MODES-target-rebuild.md',R/'drivers/AppleAgxWddm/km/AppleAgxWddmUnifiedRender.c']+km.CORE_SOURCES+list(km.CORE.glob('*.h'))
r={'result':'FAIL','hardware_qualified':False,'sources':{str(p):sha(p) for p in files},'inputs':{str(p):sha(p) for p in (km.DEFAULT_BUNDLE,km.DEFAULT_RGBA)},'commands':[],'model_limits':['firmware scheduling and raster effects modeled','actual KMD publication body; OS logging and object-check boundary modeled','large-dimension lifecycle is not shader/image qualification']}
def run(c,f):
 r['commands'].append([str(x) for x in c])
 with (o/f).open('w') as log:return subprocess.run([str(x) for x in c],stdout=log,stderr=subprocess.STDOUT,timeout=300,env=dict(os.environ,ASAN_OPTIONS='detect_leaks=0')).returncode
def publish(text):
 start=text.index('static NTSTATUS AgxwG17rPublish(');end=text.index('\n_Use_decl_annotations_',start)
 return text[start:end]+'\n'
cc=Path(subprocess.check_output(['xcrun','--find','clang'],text=True).strip()).resolve();sdk=Path(subprocess.check_output(['xcrun','--show-sdk-path'],text=True).strip()).resolve();ld=Path(subprocess.check_output(['xcrun','--find','ld'],text=True).strip()).resolve();resource=Path(subprocess.check_output([str(cc),'--print-resource-dir'],text=True).strip()).resolve();tool_files=[cc,ld]+list(resource.glob('lib/darwin/libclang_rt.asan_osx_dynamic.dylib'))+[x for x in (sdk/'SDKSettings.json',sdk/'SDKSettings.plist') if x.is_file()];r['tools']={str(x):sha(x) for x in tool_files};r['sdk_path']=str(sdk);r['compiler_version']=subprocess.check_output([str(cc),'--version'],text=True);r['toolchain_scope']='Actual host compiler pinned; system SDK/libc/linker runtime is not a hermetic closure. ARM64 WDK build has its separate full input receipt.'
body=publish((R/'drivers/AppleAgxWddm/km/AppleAgxWddmUnifiedRender.c').read_text());(o/'publish.inc').write_text(body)
try:
 c=[cc,'-isysroot',sdk,'-std=c11','-Wall','-Wextra','-Werror','-Wno-unused-function','-Wno-unused-parameter','-Wno-unused-variable','-g','-O1','-fsanitize=address,undefined','-fno-sanitize-recover=undefined','-I',o,'-I',km.CORE,'-I',km.UAT,'-I',km.KMD,H/'e2e.c']+km.CORE_SOURCES+['-o',o/'e2e']
 assert run(c,'build.log')==0,'compile';r['exit']=run([o/'e2e',o,km.DEFAULT_BUNDLE,km.DEFAULT_RGBA],'e2e.log')
 lines=(o/'e2e.log').read_text().splitlines();r['cases']=[x for x in lines if x.startswith('CASE ')];r['checks']=sum(x.startswith(('PASS ','FAIL ')) for x in lines);r['failures']=[x for x in lines if x.startswith(('FAIL','VIOLATION'))]
 assert r['exit']==0 and len(r['cases'])==4 and not r['failures'],'lifecycle'
 r['mutants']=[]
 if a.mutants:
  original=km.JOB_C.read_text();start=original.index('static int prepare_target(');end=original.index('int agxw_g17_job_submit(',start);block=original[start:end]
  mutations=[('retirement',original[:start]+block.replace('if (!owner_retired(j))','if (0)',1)+original[end:],body,'FAIL unfinished retirement condition'),('census',original.replace('out[n++] = &j->retired_targets[i];','(void)i;',1),body,'FAIL each replacement keeps old mapping'),('deflake',original[:start]+block.replace('status = encode_deflake(j)','status = 0',1)+original[end:],body,'deflake page'),('KMD_prepare',original,body.replace('result = agxw_g17_job_prepare_graphics(Vm->Job, Payload, Bytes);','result = 0;',1),'FAIL actual KMD prepares growth')]
  for name,code,pub,witness in mutations:
   d=o/'mutants'/name;d.mkdir(parents=True);(d/'publish.inc').write_text(pub);(d/'job.c').write_text(code)
   mc=[d/'job.c' if x==km.JOB_C else (d if x==o else d/'e2e' if x==o/'e2e' else x) for x in c]
   rel=str(d.relative_to(o));assert run(mc,rel+'/build.log')==0,'mutant compile '+name
   rc=run([d/'e2e',d,km.DEFAULT_BUNDLE,km.DEFAULT_RGBA],rel+'/e2e.log');log=(d/'e2e.log').read_text();caught=rc!=0 and witness in log
   r['mutants'].append({'name':name,'exit':rc,'witness':witness,'rejected':caught});assert caught,'mutant '+name
 r['result']='PASS'
except Exception as e:r['error']=str(e)
r['artifacts']={str(p.relative_to(o)):sha(p) for p in o.rglob('*') if p.is_file() and p.name!='result.json'}
(o/'result.json').write_text(json.dumps(r,indent=2)+'\n');print(r['result'],r.get('error'),r.get('checks'),r.get('failures',[])[:8]);sys.exit(r['result']!='PASS')
