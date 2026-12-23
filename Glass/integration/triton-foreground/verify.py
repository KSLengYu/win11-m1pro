#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Repeatable offline bridge/lifecycle suite; emits a source-bound aggregate."""
import argparse,concurrent.futures,hashlib,json,pathlib,subprocess,sys
HERE=pathlib.Path(__file__).resolve().parent;ROOT=HERE.parents[1]
def sha(p):return hashlib.sha256(p.read_bytes()).hexdigest()
def main():
 p=argparse.ArgumentParser();p.add_argument('--mesa',required=True);p.add_argument('--dxvk',required=True);p.add_argument('--compiler',required=True);p.add_argument('--winddk',required=True);p.add_argument('--output',required=True);a=p.parse_args()
 out=pathlib.Path(a.output).resolve();out.mkdir(parents=True,exist_ok=False)
 tasks=[('foreground',[HERE/'run.py']),('context',[HERE/'run-context.py','--mesa',a.mesa]),('completion',[HERE/'run-completion.py','--dxvk',a.dxvk]),('coverage',[HERE/'coverage.py','--compiler',a.compiler,'--winddk',a.winddk])]
 for n,script in [('transport','run.py'),('publisher','run-publisher.py'),('adapter','run-adapter.py'),('alias','run-alias.py')]:tasks.append((n,[ROOT/'integration/agx-runtime-bridge'/script,'--mesa',a.mesa]))
 def run(task):
  name,args=task;cmd=[sys.executable,*map(str,args),'--output',str(out/name)];r=subprocess.run(cmd,capture_output=True,text=True,timeout=180);(out/(name+'.log')).write_text(r.stdout+r.stderr);return {'name':name,'argv':cmd,'returncode':r.returncode}
 with concurrent.futures.ThreadPoolExecutor(max_workers=4) as pool:results=list(pool.map(run,tasks))
 receipt={'hardware_accessed':False,'capability_enabled':True,'commands':results,'children':{},'source_sha256':{},'script_sha256':sha(pathlib.Path(__file__))};ok=True
 for r in results:
  path=out/r['name']/'result.json'
  if r['returncode'] or not path.exists():ok=False;continue
  d=json.loads(path.read_text());ok &= d.get('verdict')=='PASS';receipt['children'][r['name']]={'path':str(path),'sha256':sha(path),'checks':d.get('checks'),'targets':len(d.get('targets',[])),'assignments':len(d.get('assignments',[]))}
  for source,digest in d.get('source_sha256',{}).items():
   if sha(pathlib.Path(source))!=digest:ok=False
   if source in receipt['source_sha256'] and receipt['source_sha256'][source]!=digest:ok=False
   receipt['source_sha256'][source]=digest
 overlay=ROOT/'gpu/honeykrisp-port/bridge/agx_d3dkmt_bridge.c';mesa=pathlib.Path(a.mesa)/'src/asahi/lib/agx_d3dkmt_bridge.c';ok &= sha(overlay)==sha(mesa)
 receipt['verdict']='PASS' if ok else 'FAIL';receipt['checks']=sum(c.get('checks') or 0 for c in receipt['children'].values());(out/'result.json').write_text(json.dumps(receipt,indent=2)+'\n');print(json.dumps({'verdict':receipt['verdict'],'checks':receipt['checks'],'result':str(out/'result.json')}));return not ok
if __name__=='__main__':raise SystemExit(main())
