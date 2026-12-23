#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""New client-only v2 package; retain exact frozen v1 KMD build provenance."""
from pathlib import Path as P
import argparse,hashlib,json,shutil,subprocess
H=P(__file__).resolve().parent;R=H.parents[1]
sha=lambda p:hashlib.sha256(P(p).read_bytes()).hexdigest()
ap=argparse.ArgumentParser();ap.add_argument('--base',type=P,required=True);ap.add_argument('--client',type=P,required=True);ap.add_argument('--model',type=P,required=True);ap.add_argument('--oracle',type=P,required=True);ap.add_argument('--out',type=P,required=True);a=ap.parse_args()
O=a.out.resolve();B=a.base.resolve();assert not O.exists()
assert not subprocess.check_output(['git','status','--porcelain'],cwd=R,text=True)
head=subprocess.check_output(['git','rev-parse','HEAD'],cwd=R,text=True).strip()
bm=B/'package-manifest.json';assert sha(bm)=='f867d68c616022e6014712f37644d8cc44afe461d1977e7052cc2e327f6f16f3'
b=json.loads(bm.read_text());assert b['source_commit']=='34b801cdcad4e0225f13f8326876418cda6c4851'
for n,row in b['files'].items():assert (B/n).stat().st_size==row['bytes'] and sha(B/n)==row['sha256'],n
oldtree=subprocess.check_output(['git','rev-parse',b['source_commit']+':drivers'],cwd=R,text=True).strip()
assert oldtree==subprocess.check_output(['git','rev-parse',head+':drivers'],cwd=R,text=True).strip(),'driver tree changed'
oldreceipt=P(b['receipts']['driver']['path']);assert sha(oldreceipt)==b['receipts']['driver']['sha256'];dr=json.loads(oldreceipt.read_text())
changed=[];stable={}
for n,h in dr['inputs'].items():
 p=P(n)
 if sha(p)==h:stable[n]=h
 else:
  # The old native recorder conservatively included this whole integration
  # folder, even client-only code/docs. It is not a compiler dependency list.
  assert p.is_relative_to(H), 'changed driver/tool/SDK input '+n
  changed.append({'path':n,'old_sha256':h,'current_sha256':sha(p),'scope':'client/integration recorder input, outside identical production drivers tree'})
receipts={}
for name in ['client','model','oracle']:
 d=getattr(a,name).resolve();rp=d/('build-receipt.json' if name=='client' else 'result.json');r=json.loads(rp.read_text());assert r['result']=='PASS'
 if name=='client':assert r['source_commit']==head and not r['source_status'] and r['inputs_unchanged']
 for k in ['inputs','sources']:
  for n,h in r.get(k,{}).items():assert sha(n)==h,n
 for n,h in r['artifacts'].items():assert sha(d/n)==h,n
 receipts[name]={'path':str(rp),'sha256':sha(rp),'source_commit':head if name=='client' else 'bound by current source hashes','result':'PASS'}
O.mkdir(parents=True);(O/'components').mkdir();(O/'host').mkdir();(O/'evidence').mkdir()
for n in ['AppleAgxWddm.sys','AppleAgxWddmJ813.inf']:shutil.copy2(B/'components'/n,O/'components'/n)
shutil.copy2(a.client/'vkshared-arm64.exe',O/'components/vkshared-arm64.exe')
shutil.copy2(H/'client/oracle.py',O/'host/oracle.py')
for n in ['README.md','FAILURE-MODEL.md']:shutil.copy2(H/n,O/n)
# Prior driver/whole-DDI evidence remains explicitly historical and byte-bound.
for name in ['driver','replay','mutants','query','render']:shutil.copytree(B/'evidence'/name,O/'evidence'/('v1-'+name))
for name in ['client','model','oracle']:
 d=getattr(a,name);dest=O/'evidence'/name;dest.mkdir()
 for f in d.rglob('*'):
  if f.is_file() and f.suffix.lower() in ['.json','.log','.txt','.bin','.py','.c','.h']:
   q=dest/f.relative_to(d);q.parent.mkdir(parents=True,exist_ok=True);shutil.copy2(f,q)
reuse={'source_commit':b['source_commit'],'drivers_tree':oldtree,'base_manifest_sha256':sha(bm),'base_package':str(B),'native_build_receipt_sha256':sha(oldreceipt),'stable_recorded_inputs':stable,'changed_non_driver_recorded_inputs':changed,'compiled_again':False,'note':'Exact v1 SYS/INF retained; production drivers tree and remaining recorded compiler/SDK inputs unchanged. Historical integration recorder entries explicitly differ.'}
(O/'driver-reuse.json').write_text(json.dumps(reuse,indent=2)+'\n')
with (O/'source.tar').open('wb') as f:subprocess.run(['git','archive',head,'drivers','integration/agx-wddm-g17-shared-aperture','gpu/vktests/vkshared.c','gpu/vktests/vkshared.h','gpu/vktests/vksha256.h','AGENTS.md'],cwd=R,stdout=f,check=True)
m={'schema':2,'name':'j813-shared-aperture-0.19.24.0-candidate-v2','version':'0.19.24.0','source_commit':head,'driver_source_commit':b['source_commit'],'driver_rebuilt':False,'source_clean':True,'hardware_qualified':False,'signed':False,'scope':'same KMD; corrected consumer-only end-to-end shared client; exact two GPU copies/fences, no producer post-release shared host access','receipts':receipts,'prior_driver_receipts':{k:b['receipts'][k] for k in ['driver','replay','mutants','query','render']},'icd_sha256_required':b['icd_sha256_required'],'preserved':b['preserved'],'unsupported':b['unsupported'],'files':{str(p.relative_to(O)):{'bytes':p.stat().st_size,'sha256':sha(p)} for p in O.rglob('*') if p.is_file()}}
(O/'package-manifest.json').write_text(json.dumps(m,indent=2)+'\n');print(str(O),sha(O/'package-manifest.json'),len(m['files']))
