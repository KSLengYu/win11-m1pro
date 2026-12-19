#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Full byte and lifecycle artifact check; physical runner owns journal/fence/exit gates."""
import argparse,hashlib,json,pathlib,re,struct
P=pathlib.Path;ICD='0d280580a3a15cdcf83a9a15911776753b4d833d41a8bc2db123148ddc582d1b';WORDS=65536
EXPECTED=struct.pack('<%dI'%WORDS,*(0x89100000|i for i in range(WORDS)));DIGEST=hashlib.sha256(EXPECTED).hexdigest();POISON=hashlib.sha256(struct.pack('<I',0xdeadbeef)*WORDS).hexdigest()
def check_capture(artifact_dir,expected_luid):
 r={'passed':False,'hardware_qualified':False,'scope':'exact shared producer/consumer bytes and client lifecycle only; require separately pinned .24 driver/ICD/client, natural exit/full capture, fresh activation, exact GPU journal/fence transitions, zero dropped binds/faults/inflight and retained clean shutdown','errors':[]}
 try:
  assert re.fullmatch('[0-9a-fA-F]{8}:[0-9a-fA-F]{8}',expected_luid) and int(expected_luid.replace(':',''),16),'LUID';expected_luid=expected_luid.lower()
  d=P(artifact_dir);blob=(d/'client.log').read_bytes();assert blob and len(blob)<8*1024*1024 and blob.endswith(b'\n') and b'\0' not in blob,'complete log'
  text=blob.decode('utf8');lines=text.splitlines();assert not any('FAIL' in x or 'retained=1' in x for x in lines),'client failure'
  assert lines[:2]==[f'SHARED_ICD file_sha256={ICD}',f'SHARED_ICD module_sha256={ICD} loader_present=0'],'ICD binding'
  identities=re.findall(r'^SHARED_IDENTITY phase=([12]) valid=1 node_mask=1 luid=([0-9a-f]{8}:[0-9a-f]{8}) expected=([0-9a-f]{8}:[0-9a-f]{8}) device_uuid=([0-9a-f]{32}) driver_uuid=([0-9a-f]{32}) result=PASS$',text,re.M)
  assert len(identities)==2 and [x[0] for x in identities]==['1','2'] and all(x[1]==x[2]==expected_luid and int(x[3],16) and int(x[4],16) for x in identities) and identities[0][3:]==identities[1][3:],'two independent instance identities must match exact LUID/deviceUUID/driverUUID'
  caps=re.findall(r'^SHARED_CAPS phase=([12]) features=0x([0-9a-f]+) compatible=0x([0-9a-f]+) handle_type=2 bytes=262144$',text,re.M);assert len(caps)==2 and [x[0] for x in caps]==['1','2'] and all(int(x[1],16)&6==6 and int(x[2],16)&2 for x in caps),'bidirectional external memory capabilities for both instances'
  export=re.findall(r'^SHARED_EXPORT handle_type=2 owning_nt=1 allocation_size=(\d+) memory_type=(\d+)$',text,re.M);assert len(export)==1 and int(export[0][0])>=len(EXPECTED) and int(export[0][0])%65536==0 and int(export[0][1])<32,'owning NT export and geometry'
  pending=None;calls={1:[],2:[]}
  for line in lines:
   if not line.startswith('SHARED_CALL'):continue
   m=re.fullmatch(r'SHARED_CALL([<>]) phase=([12]) (vk\w+)(?: result=(-?\d+))?',line);assert m,'call syntax';direction,phase,name,status=m.groups();phase=int(phase)
   if direction=='>':assert pending is None and status is None,'call entry';pending=(phase,name)
   else:assert pending==(phase,name) and status=='0','paired successful call';calls[phase].append(name);pending=None
  assert pending is None,'unterminated API call'
  for phase in (1,2):
   want=['vkCreateDevice']
   for b in (0,1):want+=['vkCreateBuffer','vkAllocateMemory','vkBindBufferMemory']+(['vkMapMemory'] if not(phase==2 and b==0) else [])
   if phase==1:want+=['vkGetMemoryWin32HandleKHR']
   want+=['vkCreateCommandPool','vkAllocateCommandBuffers','vkBeginCommandBuffer','vkEndCommandBuffer','vkCreateFence','vkQueueSubmit','vkWaitForFences','vkDeviceWaitIdle']
   assert calls[phase]==want,'exact creation/mapping/submit/retire calls'
  assert {p.name for p in d.glob('shared-phase*.bin')}=={'shared-phase2.bin'},'consumer-only artifact set; producer output is undefined after release'
  raw=(d/'shared-phase2.bin').read_bytes();assert raw==EXPECTED,'every end-to-end consumer word'
  want=lines[:2]
  def api(phase,name):want.extend([f'SHARED_CALL> phase={phase} {name}',f'SHARED_CALL< phase={phase} {name} result=0'])
  for phase in (1,2):
   identity=identities[phase-1];cap=caps[phase-1]
   want += [f'SHARED_INSTANCE_CREATE> phase={phase}',f'SHARED_IDENTITY phase={phase} valid=1 node_mask=1 luid={expected_luid} expected={expected_luid} device_uuid={identity[3]} driver_uuid={identity[4]} result=PASS',f'SHARED_INSTANCE_CREATE< phase={phase} complete=1',f'SHARED_CAPS phase={phase} features=0x{cap[1]} compatible=0x{cap[2]} handle_type=2 bytes=262144']
   want += [f'SHARED_DEVICE_CREATE> phase={phase} producer_destroyed={int(phase==2)} nt_owner={int(phase==2)}']
   api(phase,'vkCreateDevice');want += [f'SHARED_DEVICE_CREATE< phase={phase} complete=1']
   for b in (0,1):
    for name in ('vkCreateBuffer','vkAllocateMemory','vkBindBufferMemory'):api(phase,name)
    if not(phase==2 and b==0):api(phase,'vkMapMemory')
   if phase==1:
    api(phase,'vkGetMemoryWin32HandleKHR');want += [f'SHARED_EXPORT handle_type=2 owning_nt=1 allocation_size={export[0][0]} memory_type={export[0][1]}']
   want += [f'SHARED_INPUT phase={phase} source={DIGEST if phase==1 else "imported_gpu_source_never_cpu_mapped"} poison_sha256={POISON} imported_cpu_map=0']
   for name in ('vkCreateCommandPool','vkAllocateCommandBuffers','vkBeginCommandBuffer'):api(phase,name)
   want += [f'SHARED_BARRIER phase={phase} acquire_external={int(phase==2)} source_cpu_write={int(phase==1)}',f'SHARED_COPY phase={phase} bytes=262144 gpu=1']
   if phase==1:want+=['SHARED_BARRIER phase=1 release_external=1']
   for name in ('vkEndCommandBuffer','vkCreateFence','vkQueueSubmit','vkWaitForFences'):api(phase,name)
   if phase==1:want += ['SHARED_RELEASE_RETIRED phase=1 source_wrong=0 output_not_host_read=1']
   else:want += [f'SHARED_OUTPUT phase=2 words=65536 wrong=0 poison=0 source_wrong=0 sha256={DIGEST}',f'SHARED_DUMP phase=2 bytes=262144 sha256={DIGEST} complete=1']
   api(phase,'vkDeviceWaitIdle')
   want += [f'SHARED_DEVICE_DESTROY> phase={phase} nt_owner=1',f'SHARED_DEVICE_DESTROY< phase={phase} complete=1',f'SHARED_INSTANCE_DESTROY> phase={phase}',f'SHARED_INSTANCE_DESTROY< phase={phase} complete=1']
  want+=['SHARED_NT_CLOSE complete=1','SHARED_RESULT=PASS phase=3 stage=vkDeviceWaitIdle result=0 cleanup_complete=1 gpu_copies=2','SHARED_EXIT code=0 cleanup_complete=1 hardware_qualified=0']
  assert lines==want,'exact interleaved API/control/barrier/cleanup order'
  r.update(passed=True,words_checked=WORDS,bytes_each=len(EXPECTED),sha256_each=DIGEST,producer_output_read=False,gpu_copies=2)
 except (AssertionError,OSError,ValueError,UnicodeError,struct.error) as e:r['errors'].append(str(e))
 return r
if __name__=='__main__':
 a=argparse.ArgumentParser();a.add_argument('--artifacts',type=P,required=True);a.add_argument('--expected-luid',required=True);a.add_argument('--out',type=P,required=True);a=a.parse_args();r=check_capture(a.artifacts,a.expected_luid);a.out.write_text(json.dumps(r,indent=2)+'\n');print(json.dumps(r));raise SystemExit(not r['passed'])
