#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Freeze unsigned .24 + actual NT shared-memory client and offline evidence."""
import argparse,hashlib,json,pathlib,shutil,subprocess
P=pathlib.Path;H=P(__file__).resolve().parent;R=H.parents[1];sha=lambda p:hashlib.sha256(p.read_bytes()).hexdigest()
a=argparse.ArgumentParser();a.add_argument('--out',type=P,required=True)
for n in ['driver','client','replay','model','oracle','mutants','query','render']:a.add_argument('--'+n,type=P,required=True)
a=a.parse_args();O=a.out.resolve();assert not O.exists();assert not subprocess.check_output(['git','status','--porcelain'],cwd=R,text=True),'clean commit required'
head=subprocess.check_output(['git','rev-parse','HEAD'],cwd=R,text=True).strip();receipts={}
for name in ['driver','client','replay','model','oracle','mutants','query','render']:
 p=getattr(a,name).resolve();f=p/('build-receipt.json' if name in ['driver','client'] else 'result.json');r=json.loads(f.read_text());assert r.get('result',r.get('verdict')) in ['PASS','passed'],name
 if name in ['driver','client']:assert r['source_commit']==head and not r['source_status'] and r['inputs_unchanged'],name
 for key in ['sources','source_sha256','source','inputs']:
  for n,h in r.get(key,{}).items():
   if not isinstance(h,str) or len(h)!=64:continue
   path=P(n);path=path if path.is_absolute() else R/path
   if path.is_file():assert sha(path)==h,f'{name}: changed input {path}'
 for key in ['artifacts','outputs']:
  for n,h in r.get(key,{}).items():
   if not isinstance(h,str) or len(h)!=64:continue
   path=p/n;assert path.is_file() and sha(path)==h,f'{name}: changed artifact {path}'
 receipts[name]={'path':str(f),'sha256':sha(f),'result':r.get('result',r.get('verdict'))}
O.mkdir(parents=True);(O/'components').mkdir();(O/'host').mkdir();(O/'evidence').mkdir()
for src,name in [(a.driver/'driver/AppleAgxWddm.sys','AppleAgxWddm.sys'),(a.driver/'driver/AppleAgxWddmJ813.inf','AppleAgxWddmJ813.inf'),(a.client/'vkshared-arm64.exe','vkshared-arm64.exe')]:shutil.copy2(src,O/'components'/name)
for src,name in [(H/'client/oracle.py','oracle.py'),(H/'client/run-oracle.py','run-oracle.py')]:shutil.copy2(src,O/'host'/name)
for name in ['driver','client','replay','model','oracle','mutants','query','render']:
 p=getattr(a,name);dst=O/'evidence'/name;dst.mkdir()
 # Preserve receipts plus full logs/binary oracles. Mutant source trees and
 # intermediate objects remain in source-bound build paths; avoid duplicating
 # caches or labeling them deployment inputs.
 for f in p.rglob('*'):
  if not f.is_file() or 'tree' in f.relative_to(p).parts:continue
  if f.suffix.lower() not in ['.json','.log','.txt','.bin','.png','.py','.c','.h'] and f.name not in ['replay.exe']:continue
  target=dst/f.relative_to(p);target.parent.mkdir(parents=True,exist_ok=True);shutil.copy2(f,target)
for name in ['FAILURE-MODEL.md','README.md']:shutil.copy2(H/name,O/name)
with (O/'source.tar').open('wb') as f:subprocess.run(['git','archive',head,'drivers','integration/agx-wddm-g17-shared-aperture','integration/agx-wddm-g17-paging','integration/agx-wddm-query-allocation','integration/agx-wddm-g17-render-start','gpu/vktests/vkshared.c','gpu/vktests/vkshared.h','gpu/vktests/vksha256.h','AGENTS.md'],cwd=R,stdout=f,check=True)
manifest={'schema':1,'name':'j813-shared-aperture-0.19.24.0-candidate-v1','version':'0.19.24.0','source_commit':head,'source_clean':True,'hardware_qualified':False,'signed':False,'scope':'directly representable shared non-primary VidMm aperture pages; actual NT-handle Vulkan producer/consumer client; offline build/model evidence only','preserved':['System class/NoUmd','primary/scanout/adoption guards','VM-private isolation','common-owner/shared-ring cold lifecycle','ShadowLive refusal'],'unsupported':['fragmented shared shadow coherence','concurrent independent G17 job graphs','physical Windows NT/cross-process/RO/security/eviction qualification','DWM/primary/scanout/registration/general sharing'],'receipts':receipts,'icd_sha256_required':'0d280580a3a15cdcf83a9a15911776753b4d833d41a8bc2db123148ddc582d1b','files':{str(p.relative_to(O)):{'bytes':p.stat().st_size,'sha256':sha(p)} for p in O.rglob('*') if p.is_file()}}
(O/'package-manifest.json').write_text(json.dumps(manifest,indent=2)+'\n');print(str(O),sha(O/'package-manifest.json'),len(manifest['files']))
