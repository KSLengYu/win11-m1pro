#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
import argparse,hashlib,importlib.util,json,pathlib,re,shutil
P=pathlib.Path;H=P(__file__).resolve().parent;s=importlib.util.spec_from_file_location('oracle',H/'oracle.py');o=importlib.util.module_from_spec(s);s.loader.exec_module(o)
a=argparse.ArgumentParser();a.add_argument('--model',type=P,required=True);a.add_argument('--out',type=P,required=True);a=a.parse_args();O=a.out.resolve();O.mkdir(parents=True,exist_ok=False);sha=lambda p:hashlib.sha256(p.read_bytes()).hexdigest();checks=[]
def check(b,n):checks.append({'name':n,'passed':bool(b)});assert b,n
r={'result':'incomplete','hardware_qualified':False,'scope':'full artifact negatives; positive bytes/control from explicitly modeled API effects, never a hardware capture','sources':{str(p):sha(p) for p in [H/'oracle.py',H/'run-oracle.py']},'model_receipt':{'path':str(a.model.resolve()/'result.json'),'sha256':sha(a.model/'result.json')},'checks':checks}
try:
 check(json.loads((a.model/'result.json').read_text())['result']=='PASS','actual client model passed')
 d=O/'modeled-positive';d.mkdir();text=(a.model/'run.log').read_text();text=text[:text.index('\nPASS ')]+ '\n'
 prefix=f'SHARED_ICD file_sha256={o.ICD}\nSHARED_ICD module_sha256={o.ICD} loader_present=0\n'
 suffix='SHARED_EXIT code=0 cleanup_complete=1 hardware_qualified=0\n'
 (d/'client.log').write_text(prefix+text+suffix)
 for phase in (2,):shutil.copy2(a.model/f'shared-phase{phase}.bin',d)
 def verdict(p):v=o.check_capture(p,'01234567:12345678');(p/'oracle-result.json').write_text(json.dumps(v,indent=2)+'\n');return v
 check(verdict(d)['passed'],'complete modeled producer consumer artifacts')
 def negative(name,mutate):
  x=O/name;shutil.copytree(d,x);mutate(x);check(not verdict(x)['passed'],name)
 def edit(p,fn):q=p/'client.log';q.write_text(fn(q.read_text()))
 for phase in (2,):
  negative(f'missing-bytes-{phase}',lambda p:(p/f'shared-phase{phase}.bin').unlink())
  negative(f'changed-word-{phase}',lambda p:(p/f'shared-phase{phase}.bin').write_bytes(b'\0\0\0\0'+o.EXPECTED[4:]))
  negative(f'truncated-{phase}',lambda p:(p/f'shared-phase{phase}.bin').write_bytes(o.EXPECTED[:-4]))
  negative(f'extra-word-{phase}',lambda p:(p/f'shared-phase{phase}.bin').write_bytes(o.EXPECTED+b'\0'*4))
 for name,needle in [('release','SHARED_BARRIER phase=1 release_external=1\n'),('acquire','SHARED_BARRIER phase=2 acquire_external=1 source_cpu_write=0\n'),('creator-destroy','SHARED_DEVICE_DESTROY< phase=1 complete=1\n'),('consumer-destroy','SHARED_DEVICE_DESTROY< phase=2 complete=1\n'),('nt-close','SHARED_NT_CLOSE complete=1\n'),('instance-destroy','SHARED_INSTANCE_DESTROY< phase=1 complete=1\n')]:
  negative('missing-'+name,lambda p:edit(p,lambda t:t.replace(needle,'')))
 negative('forbidden-producer-artifact',lambda p:(p/'shared-phase1.bin').write_bytes(o.EXPECTED))
 negative('forbidden-producer-output-claim',lambda p:edit(p,lambda t:t.replace('SHARED_RELEASE_RETIRED phase=1 source_wrong=0 output_not_host_read=1',f'SHARED_OUTPUT phase=1 words=65536 wrong=0 poison=0 source_wrong=0 sha256={o.DIGEST}')))
 negative('missing-private-source-proof',lambda p:edit(p,lambda t:t.replace('SHARED_RELEASE_RETIRED phase=1 source_wrong=0 output_not_host_read=1\n','')))
 negative('missing-initial-poison-proof',lambda p:edit(p,lambda t:t.replace('poison_sha256='+o.POISON,'poison_sha256='+'0'*64,1)))
 negative('missing-fence',lambda p:edit(p,lambda t:re.sub(r'^SHARED_CALL.*vkWaitForFences.*\n','',t,flags=re.M)))
 negative('consumer-cpu-map',lambda p:edit(p,lambda t:t.replace('source=imported_gpu_source_never_cpu_mapped','source='+o.DIGEST)))
 negative('wrong-luid',lambda p:edit(p,lambda t:t.replace('luid=01234567:12345678','luid=01234567:12345679')))
 negative('wrong-icd',lambda p:edit(p,lambda t:t.replace(o.ICD,'0'*64)))
 negative('unterminated-log',lambda p:edit(p,lambda t:t.rstrip('\n')))
 negative('failed-wait',lambda p:edit(p,lambda t:t.replace('vkWaitForFences result=0','vkWaitForFences result=2')))
 negative('extra-submit',lambda p:edit(p,lambda t:t+'SHARED_CALL> phase=2 vkQueueSubmit\nSHARED_CALL< phase=2 vkQueueSubmit result=0\n'))
 def move_pairs(t,phase,names,anchor):
  lines=t.splitlines();moved=[x for x in lines if any(x.startswith(f'SHARED_CALL{d} phase={phase} {n}') for d in ('>','<') for n in names)];lines=[x for x in lines if x not in moved];at=lines.index(anchor);lines[at:at]=moved;return '\n'.join(lines)+'\n'
 negative('wait-idle-after-producer-destroy',lambda p:edit(p,lambda t:move_pairs(t,1,['vkWaitForFences','vkDeviceWaitIdle'],'SHARED_DEVICE_CREATE> phase=2 producer_destroyed=1 nt_owner=1')))
 negative('consumer-create-before-producer-destroy',lambda p:edit(p,lambda t:move_pairs(t,2,['vkCreateDevice'],'SHARED_DEVICE_DESTROY> phase=1 nt_owner=1')))
 negative('wait-after-output',lambda p:edit(p,lambda t:move_pairs(t,1,['vkWaitForFences'],'SHARED_CALL> phase=1 vkDeviceWaitIdle')))
 negative('wrong-device-uuid',lambda p:edit(p,lambda t:t.replace('device_uuid='+'11'*16,'device_uuid='+'12'*16,1)))
 negative('wrong-driver-uuid',lambda p:edit(p,lambda t:t.replace('driver_uuid='+'22'*16,'driver_uuid='+'23'*16,1)))
 negative('zero-device-uuid',lambda p:edit(p,lambda t:t.replace('device_uuid='+'11'*16,'device_uuid='+'00'*16)))
 negative('missing-consumer-instance',lambda p:edit(p,lambda t:t.replace('SHARED_INSTANCE_CREATE> phase=2\n','')))
 r['result']='PASS'
except Exception as e:r.update(result='FAIL',error=str(e))
r['artifacts']={str(p.relative_to(O)):sha(p) for p in O.rglob('*') if p.is_file()};(O/'result.json').write_text(json.dumps(r,indent=2)+'\n');print(r['result'],len(checks),r.get('error'));raise SystemExit(r['result']!='PASS')
