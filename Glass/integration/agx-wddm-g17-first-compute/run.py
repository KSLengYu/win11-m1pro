#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Production-core cold owner E2E. Firmware startup is explicitly modeled."""
import argparse,hashlib,importlib.util,json,os,shutil,subprocess,sys
from pathlib import Path
HERE=Path(__file__).resolve().parent; ROOT=HERE.parents[1]
spec=importlib.util.spec_from_file_location('km',HERE.parent/'agx-wddm-g17-compute-km/run.py');km=importlib.util.module_from_spec(spec);spec.loader.exec_module(km)
def sha(p):return hashlib.sha256(p.read_bytes()).hexdigest()
p=argparse.ArgumentParser();p.add_argument('--output',type=Path,required=True);p.add_argument('--no-mutants',action='store_true');args=p.parse_args();out=args.output.resolve();out.mkdir(parents=True,exist_ok=True)
r={'result':'incomplete','hardware_qualified':False,'model_assumptions':['firmware accepts common USC/UMA owner and queue12 without graphics','dispatch effect keyed by pipeline, not shader execution','km routing mirrored, production core compiled'],'commands':[],'sources':{},'artifacts':{},'cases':[]}
def run(cmd,name):
 r['commands'].append([str(x) for x in cmd]);
 with (out/name).open('w') as f:return subprocess.run([str(x) for x in cmd],stdout=f,stderr=subprocess.STDOUT,env=dict(os.environ,ASAN_OPTIONS='detect_leaks=0'),timeout=1800).returncode
try:
 files=[HERE/'e2e.c',HERE/'run.py',HERE/'bind-baseline.py',HERE/'README.md',HERE/'FAILURE-MODEL.md',HERE/'cases.json',km.HERE/'e2e.c',km.JOB_REPLAY,km.BOOT_REPLAY,km.DECODER,ROOT/'drivers/AppleAgxWddm/km/AppleAgxWddmUnifiedRender.c']+km.CORE_SOURCES+list(km.CORE.glob('*.h'))
 r['sources']={str(x.relative_to(ROOT)):sha(x) for x in files}
 cc=shutil.which('clang');flags=[cc,'-std=c11','-Wall','-Wextra','-Werror','-Wno-unused-function','-g','-O1','-fsanitize=address,undefined','-fno-sanitize-recover=undefined','-I',km.CORE,'-I',km.UAT,'-I',km.KMD]
 assert run(flags+[HERE/'e2e.c']+km.CORE_SOURCES+['-o',out/'e2e'],'build.log')==0,'build'
 inputs=[km.DEFAULT_BUNDLE,km.DEFAULT_RGBA];assert all(x.is_file() for x in inputs),'cached inputs missing';r['inputs']={str(x):sha(x) for x in inputs}
 rc=run([out/'e2e',out]+inputs,'e2e.log');lines=(out/'e2e.log').read_text().splitlines();r['cases']=[x for x in lines if x.startswith('CASE ')];r['failures']=[x for x in lines if x.startswith(('FAIL','VIOLATION'))];r['checks']=sum(x.startswith(('PASS ','FAIL ')) for x in lines);r['exit']=rc;assert rc==0,'execution'
 assert len(r['cases'])==14 and all(x.startswith('CASE PASS ') for x in r['cases']),'case census'
 r['decoder']={}
 for journal in sorted(out.glob('*/journal.bin')):
  d=journal.parent;expect=dict(x.split('=',1) for x in (d/'expect.txt').read_text().splitlines() if '=' in x)
  assert run([sys.executable,'-I',km.DECODER,'--json','--registry',d/'registry.txt',journal],str(d.relative_to(out)/'journal.json'))==0,'decoder '+d.name
  decoded=json.loads((d/'journal.json').read_text());entries=decoded['entries'];ref=decoded.get('refusals') or {}
  assert decoded['header']['total']==int(expect['journal_total']),'journal total '+d.name
  assert ref.get('count',0)==int(expect['refusals']),'refusal count '+d.name
  assert bool(ref.get('record'))==(expect['record']=='1'),'record presence '+d.name
  for key,value in expect.items():
   if key.startswith('reason.'):
    name=km.REASON.get(int(key.split('.')[1]));assert sum(e['reason']==name for e in entries)==int(value),'reason '+d.name+':'+key
  r['decoder'][d.name]={'entries':len(entries),'total':decoded['header']['total'],'refusals':ref.get('count',0),'reported':expect.get('reported','')}
 assert len(r['decoder'])>100,'all fault sweep journals decoded'
 r['coverage']={'executed_model_ids':['FC01','FC02','FC04','FC05','FC06','FC07','FC08','FC09','FC10','FC11','FC12','FC13','FC14','FC15','FC16','FC17','FC18','FC19','FC20','FC21'],
  'separate_render_first_regression':'FC03: agx-wddm-g17-compute-km and job/ring suites',
  'unavailable':['FC22: actual shutdown/drain requires root hardware run'],
  'deferred':['FC23','FC24'],
  'limits':['FC07/FC17 inject every map transaction, not every page-table leaf','FC04/FC05 sample eight malformed inputs here; existing compute suite covers full supported-profile refusal corpus','FC14 models bounded job idle/drop; no live Windows destruction','FC21 supported first64/256 and existing profile/shape refusal; arbitrary shader/TIB/dimension conformance unproven','all hardware gates remain pending']}
 # Every mutant compiles the same production boot/job path and runs the full E2E.
 mutations=[
  ('require_fake_render','        j->common_ready, j->compute_generation,','        j->succeeded ? j->generation : 0u, j->compute_generation,','FAIL cold fill'),
  ('reset_usc_on_lazy','    if (!j->common_ready)\n        encode_usc_owner(j, g);','    encode_usc_owner(j, g);','FAIL lazy graphics preserves'),
  ('reset_uma_on_lazy','write_slots(j, pb, j->common_ready ? NULL : umad);','write_slots(j, pb, umad);','FAIL lazy graphics preserves'),
  ('reset_outer_install','const uint32_t start = j->outer_head;','const uint32_t start = 0;','FAIL lazy graphics preparation'),
  ('ignore_compute_retirement','    if (!j->compute_owner)\n        return j->compute_generation == 0u;','    return 1;\n    if (!j->compute_owner)\n        return j->compute_generation == 0u;','FAIL completion condition'),
  ('truncate_census','    if (n == 0u || capacity < n)\n        return 0;','    if (n == 0u) return 0;\n    if (capacity < n) n = capacity;','FAIL cold census22'),
 ]
 r['mutants']=[]
 if not args.no_mutants:
  original=km.JOB_C.read_text()
  for name,needle,replacement,witness in mutations:
   assert original.count(needle)==1, 'mutant needle '+name
   md=out/'mutants'/name;md.mkdir(parents=True);src=md/'agxw_agx3_job.c';src.write_text(original.replace(needle,replacement,1))
   sources=[src if x==km.JOB_C else x for x in km.CORE_SOURCES]
   built=run(flags+[HERE/'e2e.c']+sources+['-o',md/'e2e'],'mutants/'+name+'/build.log')
   assert built==0,'mutant build '+name
   code=run([md/'e2e',md]+inputs,'mutants/'+name+'/e2e.log');log=(md/'e2e.log').read_text()
   item={'name':name,'exit':code,'witness':witness,'witness_observed':witness in log,'source_sha256':sha(src),'rejected':code!=0 and witness in log};r['mutants'].append(item)
   assert item['rejected'],'mutant not rejected '+name
 r['result']='PASS'
except Exception as e:r['result']='FAIL';r['error']=str(e)
finally:
 r['artifacts']={str(x.relative_to(out)):sha(x) for x in out.rglob('*') if x.is_file() and x.name!='result.json'};(out/'result.json').write_text(json.dumps(r,indent=2)+'\n');print(r['result'],r.get('error'),r.get('checks'))
sys.exit(r['result']!='PASS')
