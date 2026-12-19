#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Narrow complete-capture cardinality cases; original native evidence is read-only."""
import argparse,importlib.util,json,pathlib,shutil,sys
H=pathlib.Path(__file__).resolve().parent
OLD=pathlib.Path('/path/to/worktree/AuroraSilicon/build/native-triton/final-01')
ACTUAL=pathlib.Path('/path/to/worktree/aura-internal/build/windows-hardware/gpu-g17-render-01/run-170-boot134-native-triton-runtime-r2/oracle-input')
def main():
 ap=argparse.ArgumentParser();ap.add_argument('--out',required=True,type=pathlib.Path);a=ap.parse_args();a.out.mkdir(parents=True,exist_ok=False)
 import materialize_bridge_pair as producer
 producer.build(a.out/'oracle')
 sys.path.insert(0,str(OLD/'package'));s=importlib.util.spec_from_file_location('selected_pair_oracle',a.out/'oracle/oracle.py');o=importlib.util.module_from_spec(s);s.loader.exec_module(o)
 fixture=OLD/'modeled-native';assert fixture.is_dir()
 luid='12345678:87654321';store=r'C:\Windows\System32\DriverStore\FileRepository\appleagxnativetriton.inf_arm64_0123456789abcdef';output=r'C:\ProgramData\AuroraNative\MODELED-ONLY'
 system={'dxgi.dll':{'sha256':'1'*64,'length':1234},'d3d11.dll':{'sha256':'2'*64,'length':2345}}
 one=(fixture/'stderr.txt').read_text();two=one+one.replace('slot=0 live=1','slot=1 live=2')
 cases=[('pair',two,True),('zero','',False),('one',one,False),('three',two+one.replace('slot=0 live=1','slot=2 live=3'),False),('same-slot',two.replace('slot=1','slot=0'),False),('second-owner',two.replace('device 0000000000001234 slot=1','device 0000000000004321 slot=1'),False),('first-owner',two.replace('device 0000000000001234 slot=0','device 0000000000004321 slot=0'),False),('second-callback',two.replace('slot=1 live=2 (callbacks 0000000000009999)','slot=1 live=2 (callbacks 0000000000008888)'),False),('reversed-live',one.replace('live=1','live=2')+one.replace('slot=0','slot=1'),False),('slot64',two.replace('slot=1','slot=64'),False),('refusal',two+'agx_d3dkmt_bridge: refused\n',False),('retained',two+'agx bridge: preserving reentrant consumer teardown;\n',False)]
 results=[]
 for name,err,expected in cases:
  p=a.out/name;shutil.copytree(fixture,p);(p/'stderr.txt').write_text(err)
  try:r=o.check(p,luid,store,output,system);passed=True;error=None
  except ValueError as e:r=None;passed=False;error=str(e)
  assert passed is expected,(name,passed,error)
  results.append(dict(name=name,expected=expected,accepted=passed,error=error))
 # Actual170 remains an authentic negative. Do not add or synthesize events.
 raw=(ACTUAL/'stdout.txt').read_text();import re
 real_luid=re.search(r'J813_BEGIN luid=(\S+)',raw)[1];real_store=re.search(r'J813_KMT_UMD.* path=(.*)\\AuroraD3D11Triton.dll',raw)[1];real_out=re.search(r'J813_CONFIG.* log_path=(.*)',raw)[1]
 facts={}
 for name in ['dxgi.dll','d3d11.dll']:
  q=re.search(r'J813_FILE name='+re.escape(name)+r' sha256=(\w+) bytes=(\d+)',raw);facts[name]={'sha256':q[1],'length':int(q[2])}
 try:o.check(ACTUAL,real_luid,real_store,real_out,facts)
 except ValueError as e:
  assert str(e)=='exact two bridge-install events; no refusal or preserved teardown';results.append(dict(name='actual170-zero-bridge',accepted=False,error=str(e)))
 else:raise AssertionError('actual170 falsely accepted')
 sources=[H/'bridge-pair-e2e.py',H/'materialize_bridge_pair.py',OLD/'package/oracle.py',OLD/'package/dxbc.py',*ACTUAL.glob('*')]
 receipt={'result':'PASS','cases':results,'count':len(results),'scope':'modeled full capture pair/negatives plus unchanged actual170 refusal; no Windows execution','inputs':{str(p):producer.pin(p)for p in sources if p.is_file()},'artifacts':{str(p.relative_to(a.out)):producer.pin(p)for p in a.out.rglob('*')if p.is_file()}}
 (a.out/'result.json').write_text(json.dumps(receipt,indent=2)+'\n');print(json.dumps({'result':'PASS','cases':len(results)}))
if __name__=='__main__':main()
