#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Create a strict two-consumer derivative of the frozen native capture oracle."""
import argparse,hashlib,json,pathlib
OLD=pathlib.Path('/path/to/worktree/AuroraSilicon/build/native-triton/final-01/package')
SHA='c835c745192170a3a14d7efda793df1477674f1b8fcb8b2e958fdcd8914df543'
def pin(p):
 b=pathlib.Path(p).read_bytes();return {'sha256':hashlib.sha256(b).hexdigest(),'length':len(b)}
BEFORE=""" need(len(installed)==1,'exact one bridge-install event; no refusal or preserved teardown')
 m=re.fullmatch(r'agx_d3dkmt_bridge: installed on runtime device ([0-9a-fA-Fx]+) slot=(\\d+) live=1 \\(callbacks ([0-9a-fA-Fx]+)\\)',installed[0])
 need(m and 0<=int(m[2])<64 and int(m[1],16)==int(bridge[1],16) and int(m[3],16)==int(bridge[3],16),'actual ICD bound this runtime provider')
 bridge_slot=int(m[2])
"""
AFTER=""" need(len(installed)==2,'exact two bridge-install events; no refusal or preserved teardown')
 bridge_slots=[]
 for expected_live,event in enumerate(installed,1):
  m=re.fullmatch(r'agx_d3dkmt_bridge: installed on runtime device ([0-9a-fA-Fx]+) slot=(\\d+) live=(\\d+) \\(callbacks ([0-9a-fA-Fx]+)\\)',event)
  need(m and 0<=int(m[2])<64 and int(m[3])==expected_live and int(m[1],16)==int(bridge[1],16) and int(m[4],16)==int(bridge[3],16),'actual ICD bound both consumers to this runtime provider')
  bridge_slots.append(int(m[2]))
 need(len(set(bridge_slots))==2,'distinct physical/logical consumer slots')
 bridge_slot=bridge_slots[0]
"""
def build(out):
 out=pathlib.Path(out);out.mkdir(parents=True,exist_ok=False)
 assert pin(OLD/'package-manifest.json')['sha256']==SHA
 m=json.loads((OLD/'package-manifest.json').read_text());assert pin(OLD/'oracle.py')==m['files']['oracle.py'];assert pin(OLD/'dxbc.py')==m['files']['dxbc.py']
 s=(OLD/'oracle.py').read_text();assert s.count(BEFORE)==1;s=s.replace(BEFORE,AFTER);assert s.replace(AFTER,BEFORE)==(OLD/'oracle.py').read_text()
 (out/'oracle.py').write_text(s);(out/'dxbc.py').write_bytes((OLD/'dxbc.py').read_bytes())
 result={'schema':'native-two-consumer-oracle-v1','result':'PASS','producer':{'path':str(pathlib.Path(__file__).resolve()),**pin(__file__)},'old_manifest':{'path':str(OLD/'package-manifest.json'),**pin(OLD/'package-manifest.json')},'old_oracle':{'path':str(OLD/'oracle.py'),**pin(OLD/'oracle.py')},'files':{p.name:pin(p)for p in out.iterdir()},'only_delta':'exact two bridge events; same provider/callbacks; distinct slots; live1 then2','hardware_qualified':False}
 (out/'manifest.json').write_text(json.dumps(result,indent=2)+'\n');return result
if __name__=='__main__':
 p=argparse.ArgumentParser();p.add_argument('--out',required=True,type=pathlib.Path);build(p.parse_args().out)
