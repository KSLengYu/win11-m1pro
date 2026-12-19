#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Native transcript/bytes oracle; authentic transport, journal and restoration stay external."""
import argparse, hashlib, json, re, struct
from pathlib import Path
from dxbc import dxbc
SELECTED_TRITON_SHA='__SELECTED_TRITON_SHA__'
SELECTED_TRITON_LENGTH=0
PINS={
 'dxvk_dxgi.dll':('884b87ef71fbff085e9920565f3a57906f4643f1fc64cfe3929db15221f428aa',3825664),
 'dxvk_d3d11.dll':('c36b1639bc88c56ee571d7b2dcdd59728e7ec85d352881967ee3dcf0e724dd0e',5455872),
 'vulkan_asahi.dll':('6ed7380a57db59def52ab4603909b9c7f298649ed9584844f083905739494213',54114304),
 'vulkan-1.dll':('0429254808e7c7800df2571a4aea692bf285329e888c9aca31ae584305e1df43',2499544),
 'd3dcompiler_47.dll':('a32fc7f9b88c8774db9d0032885397fa879f2328f3fd12ec901ef40831d03b96',7974912),
 'dxvk.conf':('731be0c56181ed215e084b334360fdfba53fda08963f74759153e01e23598039',68),
 'AuroraD3D11Triton.dll':(SELECTED_TRITON_SHA,SELECTED_TRITON_LENGTH),
}
ORDER=[*PINS,'dxgi.dll','d3d11.dll']
PASS='J813_D3D11_NATIVE_TRITON_PASS compute_words=64 graphics_pixels=4096 bridge=1 dwm=0'
def need(v,s):
 if not v:raise ValueError(s)
def sha(b):return hashlib.sha256(b).hexdigest()
def check(root,luid,driver_store,output,system):
 root=Path(root)
 need(re.fullmatch('[0-9a-f]{64}',SELECTED_TRITON_SHA) and SELECTED_TRITON_LENGTH>0,'materialized exact opt-in UMD required')
 need(re.fullmatch('[0-9a-f]{8}:[0-9a-f]{8}',luid) and luid!='00000000:00000000','exact LUID')
 need(re.fullmatch(r'[A-Za-z]:\\Windows\\System32\\DriverStore\\FileRepository\\appleagxnativetriton\.inf_arm64_[0-9a-f]+',driver_store,re.I),'exact installed package path')
 need(set(system)=={'dxgi.dll','d3d11.dll'},'two authenticated system module facts required')
 pins=dict(PINS)
 for name,row in system.items():
  need(set(row)=={'sha256','length'} and re.fullmatch('[0-9a-f]{64}',row['sha256']) and type(row['length']) is int and row['length']>0,'system module fact')
  pins[name]=(row['sha256'],row['length'])
 process=json.loads((root/'process.json').read_text())
 need(process=={'exit_code':0,'natural_exit':True,'capture_complete':True,'timed_out':False,'child_termination_confirmed':True} and type(process['exit_code']) is int and all(type(process[k]) is bool for k in process if k!='exit_code'),'natural complete known child')
 raw=(root/'stdout.txt').read_bytes();err=(root/'stderr.txt').read_bytes()
 need(raw.endswith(b'\n') and len(raw)<=1048576 and len(err)<=1048576,'bounded complete capture')
 lines=raw.decode('utf-8').splitlines();stderr=err.decode('utf-8').splitlines()
 need(not any('FAIL' in x or 'MISMATCH' in x for x in lines),'negative client record')
 rows=[x for x in lines if x.startswith('J813_')];cursor=0;paths={}
 def take():
  nonlocal cursor
  need(cursor<len(rows),'missing ordered native record');v=rows[cursor];cursor+=1;return v
 for name in ORDER:
  m=re.fullmatch(r'J813_FILE name=(\S+) sha256=([0-9a-f]{64}) bytes=(\d+) path=(.+)',take())
  need(m and m[1]==name and (m[2],int(m[3]))==pins[name],'held exact file '+name)
  if name in ['vulkan-1.dll','d3dcompiler_47.dll','dxgi.dll','d3d11.dll']:
   need(re.fullmatch(r'[A-Za-z]:\\Windows\\System32\\'+re.escape(name),m[4],re.I),'actual System32 '+name)
  else:need(m[4].casefold()==(driver_store+'\\'+name).casefold(),'DriverStore '+name)
  paths[name]=m[4]
 need(take()=='J813_CONFIG defaults=1 shader_cache=0 no_vr=1 runtime_bridge=1 log_path='+output,'exact native mode')
 need(take()=='J813_BEGIN luid='+luid+' profile=compute-graphics64 bridge=runtime registry_icd=required','exact workload')
 need(take()=='J813_KMT_UMD version=2 query=0 close=0 path='+paths['AuroraD3D11Triton.dll'],'actual KMT DX11 selection')
 def modules():
  for name in ORDER:
   if name=='dxvk.conf':continue
   m=re.fullmatch(r'J813_MODULE name=(\S+) sha256=([0-9a-f]{64}) path=(.+)',take())
   need(m and m[1]==name and m[2]==pins[name][0] and m[3].casefold()==paths[name].casefold(),'actual loaded module '+name)
 modules()
 bridge=re.fullmatch(r'J813_BRIDGE active=1 abi=4 device=([0-9a-fA-Fx]+) adapter=([0-9a-fA-Fx]+) callbacks=([0-9a-fA-Fx]+) generation=(\d+)',take())
 need(bridge and all(int(bridge[i],16)>0 for i in [1,2,3]) and int(bridge[4])>0,'active genuine provider')
 installed=[s for s in stderr if 'agx_d3dkmt_bridge:' in s]
 need(len(installed)==1,'exact one bridge-install event; no refusal or preserved teardown')
 m=re.fullmatch(r'agx_d3dkmt_bridge: installed on runtime device ([0-9a-fA-Fx]+) slot=(\d+) live=1 \(callbacks ([0-9a-fA-Fx]+)\)',installed[0])
 need(m and 0<=int(m[2])<64 and int(m[1],16)==int(bridge[1],16) and int(m[3],16)==int(bridge[3],16),'actual ICD bound this runtime provider')
 bridge_slot=int(m[2])
 need(not any('preserving reentrant' in s or 'BRIDGE PRESERVED' in s for s in stderr),'no preservation mistaken for cleanup')
 need(take()=='J813_DEVICE luid='+luid+' exact=1','created native device identity')
 need('device created, feature level 11.0' in lines,'exact feature floor')
 need(any(s.startswith('IDXGIVkInteropDevice: ABSENT hr=') for s in lines) and not any('IDXGIVkInteropDevice: PRESENT' in s for s in lines),'system runtime, not exposed private DXVK object')
 artifacts={}
 def artifact(name):
  m=re.fullmatch(r'J813_ARTIFACT name=(\S+) bytes=(\d+) sha256=([0-9a-f]{64})',take());need(m and m[1]==name,'artifact order')
  b=(root/'output'/name).read_bytes();need(0<len(b)<=1048576 and len(b)==int(m[2]) and sha(b)==m[3],'authenticated artifact')
  artifacts[name]={'length':len(b),'sha256':sha(b)};return b
 need(artifact('compute.bin')==struct.pack('<64I',*(3*i for i in range(64))),'all64 words');dxbc(artifact('compute.dxbc'),5)
 need(take()=='J813_COMPUTE words=64 wrong=0 resources_released=1','compute released')
 expected=bytes(c for y in range(64) for x in range(64) for c in ((4*x,4*y,64,255) if x<32 else (16,32,48,255)))
 need(artifact('graphics.rgba')==expected,'all4096 pixels');dxbc(artifact('vertex.dxbc'),1);dxbc(artifact('pixel.dxbc'),0)
 need(take()=='J813_GRAPHICS pixels=4096 wrong=0 resources_released=1','graphics released')
 need(take()=='J813_RELEASE_BEGIN' and take()=='J813_BRIDGE active=0 revoked=1 inflight=0','provider destroyed synchronously')
 modules();need(take()=='J813_RELEASE_END' and take()==PASS and cursor==len(rows) and lines[-1]==PASS,'complete teardown/PASS')
 return {'result':'PASS_NATIVE_CAPTURE','luid':luid,'artifacts':artifacts,'bridge_slot':bridge_slot,'hardware_qualified':False,'dwm_acceleration':False,'required_external':['authenticated complete transport and child closure','exact .23 installed/loaded KMD and native registration','contiguous actual callback-routed GPU journal, retired fences, zero inflight/fault/lost state','owned ICD restoration and retained owner shutdown'],'scope':'native system runtime/registered UMD/private numerical capture; no standalone physical qualification'}
def main():
 ap=argparse.ArgumentParser();ap.add_argument('capture',type=Path)
 for x in ['luid','driver-store','output-root','system-json']:ap.add_argument('--'+x,required=True)
 a=ap.parse_args()
 try:r=check(a.capture,a.luid,a.driver_store,a.output_root,json.loads(Path(a.system_json).read_text()))
 except (ValueError,OSError,KeyError,TypeError,struct.error) as e:r={'result':'FAIL_NATIVE_CAPTURE','error':str(e)}
 print(json.dumps(r,indent=2));raise SystemExit(0 if r['result']=='PASS_NATIVE_CAPTURE' else 1)
if __name__=='__main__':main()
