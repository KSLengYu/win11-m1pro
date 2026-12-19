#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Actual shared client workflow under an explicit Vulkan/NT ownership model."""
import argparse,hashlib,json,os,pathlib,shutil,subprocess
P=pathlib.Path;H=P(__file__).resolve().parent;R=H.parents[2];V=R/'gpu/vktests'
a=argparse.ArgumentParser();a.add_argument('--out',type=P,required=True);a.add_argument('--headers',type=P,default=P('/path/to/aurora-silicon/toolchains/downloads/dxvk/include/vulkan/include'));a=a.parse_args();O=a.out.resolve();O.mkdir(parents=True,exist_ok=False)
sha=lambda p:hashlib.sha256(p.read_bytes()).hexdigest()
files=[H/'run.py',H/'e2e.c',H.parent/'FAILURE-MODEL.md',V/'vkshared.h',V/'vkshared.c',V/'vksha256.h']+list(a.headers.rglob('*.h'))
r={'result':'incomplete','hardware_qualified':False,'scope':'actual shared_run body; modeled Vulkan memory/NT reference ownership, no hardware or Windows execution','sources':{str(p):sha(p) for p in files},'commands':[],'mutants':[]}
flags=[shutil.which('clang'),'-std=c11','-O1','-g','-fsanitize=address,undefined','-Wall','-Wextra','-Werror','-Wno-unused-function','-I',a.headers,'-I',V]
def execute(c,p):
 r['commands'].append(list(map(str,c)))
 with p.open('w') as f:return subprocess.run(list(map(str,c)),stdout=f,stderr=subprocess.STDOUT,env=dict(os.environ,ASAN_OPTIONS='detect_leaks=0'),timeout=120).returncode
try:
 shutil.copy2(H/'e2e.c',O/'e2e.c');shutil.copy2(V/'vkshared.h',O/'vkshared.h')
 assert execute(flags+[O/'e2e.c','-o',O/'e2e'],O/'build.log')==0,'compile'
 assert execute([O/'e2e',O],O/'run.log')==0,'run'
 text=(O/'run.log').read_text();r['checks']=sum(x.startswith(('PASS ','FAIL ')) for x in text.splitlines());assert 'RESULT PASS' in text
 original=(V/'vkshared.h').read_text()
 mutants=[('missing-copy','a->vkCmdCopyBuffer(cmd,buf[0],buf[1],1,&copy);','(void)copy;'),('missing-acquire','barriers[0].srcQueueFamilyIndex=VK_QUEUE_FAMILY_EXTERNAL;','barriers[0].srcQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;'),('missing-release','barriers[1].dstQueueFamilyIndex=VK_QUEUE_FAMILY_EXTERNAL;','barriers[1].dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;'),('missing-producer-destroy','a->vkDestroyDevice(dev,NULL);dev=NULL;queue=NULL;','dev=NULL;queue=NULL;'),('missing-instance-destroy','a->end_instance(phase);instance_started=0;pd=VK_NULL_HANDLE;','instance_started=0;pd=VK_NULL_HANDLE;')]
 mutants.append(('released-host-read','uint32_t source_wrong=0;','uint32_t source_wrong=0; volatile uint32_t forbidden=map[1][0]; (void)forbidden;'))
 for name,before,after in mutants:
  assert original.count(before)==1,name
  d=O/name;d.mkdir();shutil.copy2(H/'e2e.c',d/'e2e.c');(d/'vkshared.h').write_text(original.replace(before,after))
  assert execute(flags+[d/'e2e.c','-o',d/'e2e'],d/'build.log')==0,'compile mutant '+name
  code=execute([d/'e2e',d],d/'run.log');caught=code!=0 and ('FAIL ' in (d/'run.log').read_text() or (name=='released-host-read' and 'AddressSanitizer: use-after-poison' in (d/'run.log').read_text()));r['mutants'].append({'name':name,'caught':caught});assert caught,name
 assert all(sha(P(p))==h for p,h in r['sources'].items()),'source drift';r['result']='PASS'
except Exception as e:r['result']='FAIL';r['error']=str(e)
r['artifacts']={str(p.relative_to(O)):sha(p) for p in O.rglob('*') if p.is_file()};(O/'result.json').write_text(json.dumps(r,indent=2)+'\n');print(r['result'],r.get('checks'),r.get('error'));raise SystemExit(r['result']!='PASS')
