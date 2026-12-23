#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Whole-production ARM64 DDI replay must reject the actual two policy omissions."""
import argparse,hashlib,json,pathlib,shutil,subprocess,sys
P=pathlib.Path;H=P(__file__).resolve().parent;R=H.parents[1]
a=argparse.ArgumentParser();a.add_argument('--out',type=P,required=True);a.add_argument('--workspace',type=P,required=True);a=a.parse_args();O=a.out.resolve();O.mkdir(parents=True,exist_ok=False)
sha=lambda p:hashlib.sha256(p.read_bytes()).hexdigest()
r={'result':'incomplete','hardware_qualified':False,'cases':[],'source':{str(p):sha(p) for p in [H/'mutants.py',H/'replay-cases.c',R/'drivers/AppleAgxWddm/core/agxw_memory.c',R/'drivers/AppleAgxWddm/km/AppleAgxWddmPaging.c']}}
try:
 for name,file,needle,replacement in [('direct_flag_missing','core/agxw_memory.c','plan->require_direct_aperture = plan->shareable != 0u ? 1u : 0u;','plan->require_direct_aperture = 0u;'),('quarantine_missing','km/AppleAgxWddmPaging.c','    case AGXW_PAGING_DETAIL_SHARED_REQUIRES_DIRECT: /* pure shared PFN refusal */\n','')]:
  d=O/name;tree=d/'tree';tree.mkdir(parents=True);shutil.copytree(R/'drivers',tree/'drivers');p=tree/'drivers/AppleAgxWddm'/file;s=p.read_text();assert s.count(needle)==1;p.write_text(s.replace(needle,replacement));run=d/'replay'
  cmd=[sys.executable,H/'run.py','--tree',tree,'--workspace',a.workspace,'--output',run]
  with (d/'driver.log').open('w') as f:code=subprocess.run(list(map(str,cmd)),stdout=f,stderr=subprocess.STDOUT,timeout=600).returncode
  receipt=json.loads((run/'result.json').read_text());caught=code!=0 and receipt['result']=='failed' and any(c['case']=='fragmented_late_leaf_atomic' and c['verdict']=='FAIL' for c in receipt['cases'])
  r['cases'].append({'name':name,'caught':caught,'source_sha256':sha(p),'receipt':str(run/'result.json'),'receipt_sha256':sha(run/'result.json')});assert caught,name
 r['result']='PASS'
except Exception as e:r.update(result='FAIL',error=str(e))
(O/'result.json').write_text(json.dumps(r,indent=2)+'\n');print(r['result'],r.get('error'),r['cases']);raise SystemExit(r['result']!='PASS')
