#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Whole offline build/package/capture workflow; Windows/COM boundary is modeled."""
import argparse, copy, hashlib, importlib.util, json, shutil, struct, subprocess, sys
from pathlib import Path
import package, catalog, oracle
HERE=Path(__file__).resolve().parent
def write(p,v):Path(p).write_text(json.dumps(v,indent=2,sort_keys=True)+'\n')
def shader(kind):
 body=struct.pack('<II',(kind<<16)|0x50,2)
 return b'DXBC'+bytes(16)+struct.pack('<III',1,52,1)+struct.pack('<I',36)+b'SHEX'+struct.pack('<I',len(body))+body
def der(tag,value):
 n=len(value);length=bytes([n]) if n<128 else bytes([128+(n.bit_length()+7)//8])+n.to_bytes((n.bit_length()+7)//8,'big');return bytes([tag])+length+value
def seq(*xs):return der(48,b''.join(xs))
def model_catalog(plan):
 oid=lambda h:der(6,bytes.fromhex(h));rows=[]
 for name,row in plan['members'].items():
  digest=bytes.fromhex(row['catalog_digest']);kind='2b06010401823702010f' if row['kind']=='pe' else '2b060104018237020119'
  indirect=seq(seq(oid(kind),der(5,b'')),seq(seq(oid('608648016503040201'),der(5,b'')),der(4,digest)))
  rows.append(seq(der(4,digest),der(49,seq(oid('2b060104018237020104'),der(49,indirect)))))
  rows.append(seq(der(4,hashlib.sha1(name.encode()).digest()),der(49,seq(oid('2b0601040182370c0203'),der(49,der(4,name.encode()))))))
 ctl=seq(der(2,b'\x01'),der(4,b''),der(23,b'261110000000Z'),seq(),seq(*rows),seq())
 return seq(oid('2a864886f70d010702'),der(160,seq(der(2,b'\x01'),der(49,b''),seq(oid('2b0601040182370a01'),der(160,ctl)),der(49,b''))))
def model_capture(root):
 root.mkdir();(root/'output').mkdir();luid='12345678:87654321';store=r'C:\Windows\System32\DriverStore\FileRepository\appleagxnativetriton.inf_arm64_0123456789abcdef';output=r'C:\ProgramData\AuroraNative\MODELED-ONLY'
 system={'dxgi.dll':{'sha256':'1'*64,'length':1234},'d3d11.dll':{'sha256':'2'*64,'length':2345}}
 pins={**oracle.PINS,**{n:(r['sha256'],r['length']) for n,r in system.items()}};paths={};rows=[]
 for n in oracle.ORDER:
  paths[n]=(r'C:\Windows\System32' if n in ['vulkan-1.dll','d3dcompiler_47.dll','dxgi.dll','d3d11.dll'] else store)+'\\'+n
  rows.append(f'J813_FILE name={n} sha256={pins[n][0]} bytes={pins[n][1]} path={paths[n]}')
 rows += ['J813_CONFIG defaults=1 shader_cache=0 no_vr=1 runtime_bridge=1 log_path='+output,'J813_BEGIN luid='+luid+' profile=compute-graphics64 bridge=runtime registry_icd=required','J813_KMT_UMD version=2 query=0 close=0 path='+paths['AuroraD3D11Triton.dll']]
 mods=[f'J813_MODULE name={n} sha256={pins[n][0]} path={paths[n]}' for n in oracle.ORDER if n!='dxvk.conf']
 rows += mods+['J813_BRIDGE active=1 abi=4 device=0000000000001234 adapter=0000000000005678 callbacks=0000000000009999 generation=1','J813_DEVICE luid='+luid+' exact=1','device created, feature level 11.0','IDXGIVkInteropDevice: ABSENT hr=0x80004002  (NOT a DXVK device)']
 def artifact(n,b):
  (root/'output'/n).write_bytes(b);rows.append(f'J813_ARTIFACT name={n} bytes={len(b)} sha256={hashlib.sha256(b).hexdigest()}')
 artifact('compute.bin',struct.pack('<64I',*(3*i for i in range(64))));artifact('compute.dxbc',shader(5));rows.append('J813_COMPUTE words=64 wrong=0 resources_released=1')
 artifact('graphics.rgba',bytes(c for y in range(64) for x in range(64) for c in ((4*x,4*y,64,255) if x<32 else (16,32,48,255))))
 artifact('vertex.dxbc',shader(1));artifact('pixel.dxbc',shader(0));rows.append('J813_GRAPHICS pixels=4096 wrong=0 resources_released=1')
 rows += ['J813_RELEASE_BEGIN','J813_BRIDGE active=0 revoked=1 inflight=0']+mods+['J813_RELEASE_END',oracle.PASS]
 (root/'stdout.txt').write_bytes(('\r\n'.join(rows)+'\r\n').encode());(root/'stderr.txt').write_text('agx_d3dkmt_bridge: installed on runtime device 0000000000001234 slot=0 live=1 (callbacks 0000000000009999)\n')
 write(root/'process.json',{'exit_code':0,'natural_exit':True,'capture_complete':True,'timed_out':False,'child_termination_confirmed':True})
 write(root/'MODELED-NOT-HARDWARE.json',{'scope':'modeled native/Windows/COM boundary; synthetic structural DXBC and system DLL facts, never deployable evidence'})
 return luid,store,output,system
def main():
 global oracle
 ap=argparse.ArgumentParser();ap.add_argument('--out',type=Path,required=True);ap.add_argument('--umd-component',type=Path,required=True);ap.add_argument('--umd-component-sha256',required=True);a=ap.parse_args();out=a.out.resolve();out.mkdir(parents=True,exist_ok=False);cases=[]
 def command(name,args):
  p=subprocess.run(list(map(str,args)),cwd=package.ROOT,capture_output=True,text=True);(out/(name+'.log')).write_text(p.stdout+p.stderr);write(out/(name+'-command.json'),{'argv':list(map(str,args)),'returncode':p.returncode});package.need(p.returncode==0,name+' failed');cases.append({'name':name,'passed':True})
 command('actual-package',[sys.executable,HERE/'package.py','--out',out/'package','--umd-component',a.umd_component,'--umd-component-sha256',a.umd_component_sha256])
 spec=importlib.util.spec_from_file_location('materialized_native_oracle',out/'package/oracle.py');oracle=importlib.util.module_from_spec(spec);spec.loader.exec_module(oracle)
 command('actual-SIP-digests',[sys.executable,HERE/'catalog.py','--prepare',out/'package','--out',out/'catalog-inputs'])
 p=out/'package';m=package.validate(p);cases.append({'name':'actual-package-readback','passed':True})
 # Exercise actual validator against copied delivery artifacts. Frozen donors
 # and the successful package remain untouched; nothing is signed/deployed.
 for name,rel,mutate in [('kernel-byte','driver/AppleAgxWddm.sys',lambda b:b[:-1]+bytes([b[-1]^1])),('class-widening','driver/AppleAgxNativeTriton.inf',lambda b:b.replace(b'Class       = System',b'Class       = Display')),('catalog-extra','AppleAgxNativeTriton.cdf',lambda b:b+b'<HASH>extra=extra\n')]:
  q=out/('bad-'+name);shutil.copytree(p,q);f=q/rel;f.write_bytes(mutate(f.read_bytes()));j=json.loads((q/'package-manifest.json').read_text());j['files'][rel]=package.pin(f);write(q/'package-manifest.json',j)
  try:package.validate(q)
  except ValueError as e:cases.append({'name':name,'passed':True,'rejected':str(e)})
  else:raise AssertionError('accepted '+name)
 # The input/output identities used by signing are actual extracted SIP data.
 plan=json.loads((out/'catalog-inputs/catalog-plan.json').read_text());package.need(len(plan['members'])==8 and sum(r['kind']=='pe' for r in plan['members'].values())==5,'five actual PE plus three raw members');cases.append({'name':'actual-catalog-digest-inventory','passed':True})
 modeled=model_catalog(plan);(out/'MODELED-UNSIGNED-NOT-DEPLOYABLE.cat').write_bytes(modeled);catalog.check(modeled,plan);cases.append({'name':'modeled-eight-member-catalog-envelope','passed':True})
 changed=copy.deepcopy(plan);changed['members']['AppleAgxWddm.sys']['catalog_digest']='f'*64
 malformed=[('wrong-catalog-digest',model_catalog(changed)),('truncated-catalog',modeled[:-1]),('trailing-catalog',modeled+b'\x00'),('actual-old-catalog-refused',(package.OLD/'catalog/signed.cat').read_bytes())]
 for name,b in malformed:
  (out/(name+'.cat')).write_bytes(b)
  try:catalog.check(b,plan)
  except (ValueError,KeyError,IndexError) as e:cases.append({'name':name,'passed':True,'rejected':str(e)})
  else:raise AssertionError('accepted '+name)
 base=out/'modeled-native';args=model_capture(base);r=oracle.check(base,*args);package.need(r['result']=='PASS_NATIVE_CAPTURE' and r['hardware_qualified'] is False and len(r['required_external'])==4,'capture remains external-proof-scoped');cases.append({'name':'whole-modeled-native-success','passed':True})
 changes=[('wrong-luid','stdout.txt',lambda s:s.replace('J813_DEVICE luid=12345678:87654321','J813_DEVICE luid=12345678:87654322')),('raw-dxvk-fallback','stdout.txt',lambda s:s.replace('IDXGIVkInteropDevice: ABSENT','IDXGIVkInteropDevice: PRESENT')),('missing-kmt-name','stdout.txt',lambda s:'\n'.join(x for x in s.splitlines() if not x.startswith('J813_KMT'))+'\n'),('pending-query','stdout.txt',lambda s:s.replace('query=0 close=0','query=259 close=0')),('wrong-module','stdout.txt',lambda s:s.replace(oracle.SELECTED_TRITON_SHA,'3'*64)),('missing-provider','stdout.txt',lambda s:s.replace('active=1 abi=4','active=0 abi=4')),('wrong-bridge-owner','stderr.txt',lambda s:s.replace('0000000000001234','0000000000001111')),('missing-install','stderr.txt',lambda s:''),('ambiguous-install','stderr.txt',lambda s:s+s),('live-teardown','stdout.txt',lambda s:s.replace('active=0 revoked=1 inflight=0','active=1 revoked=0 inflight=1')),('partial-release','stdout.txt',lambda s:s.replace('J813_RELEASE_END\n','')),('trailing-failure','stdout.txt',lambda s:s+'FAIL incomplete cleanup\n')]
 for name,rel,fn in changes:
  q=out/name;shutil.copytree(base,q);f=q/rel;f.write_text(fn(f.read_text()))
  try:oracle.check(q,*args)
  except (ValueError,KeyError,TypeError) as e:cases.append({'name':name,'passed':True,'rejected':str(e)})
  else:raise AssertionError('accepted '+name)
 for name,value in [('unknown-child',False),('numeric-child',1),('missing-child',None)]:
  q=out/name;shutil.copytree(base,q);process=json.loads((q/'process.json').read_text())
  if value is None:process.pop('child_termination_confirmed')
  else:process['child_termination_confirmed']=value
  write(q/'process.json',process)
  try:oracle.check(q,*args)
  except (ValueError,KeyError,TypeError) as e:cases.append({'name':name,'passed':True,'rejected':str(e)})
  else:raise AssertionError('accepted '+name)
 q=out/'coherent-bad-pixel';shutil.copytree(base,q);f=q/'output/graphics.rgba';old=package.pin(f)['sha256'];b=bytearray(f.read_bytes());b[500]^=1;f.write_bytes(b);t=q/'stdout.txt';t.write_text(t.read_text().replace(old,package.pin(f)['sha256']))
 try:oracle.check(q,*args)
 except ValueError as e:cases.append({'name':'coherent-bad-pixel','passed':True,'rejected':str(e)})
 else:raise AssertionError('accepted bad pixel')
 result={'result':'PASS_OFFLINE_WORKFLOW','cases':cases,'hardware_executed':False,'Windows_PowerShell_executed':False,'platform_boundary':'native/Windows/COM transcript modeled, not a real driver run; PE/SDK/compiler/package/SIP extraction actual','source':{str(p):package.pin(p) for p in sorted(HERE.glob('*')) if p.is_file()},'artifacts':{str(p.relative_to(out)):package.pin(p) for p in sorted(out.rglob('*')) if p.is_file()}}
 write(out/'result.json',result);print(json.dumps({'result':result['result'],'cases':len(cases),'receipt':package.pin(out/'result.json')}))
if __name__=='__main__':main()
