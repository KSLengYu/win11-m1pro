#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Create-only native registration package; no guest, registry, catalog or install actions."""
import argparse, hashlib, json, os, re, shlex, shutil, struct, subprocess, sys
from pathlib import Path
HERE=Path(__file__).resolve().parent
ROOT=HERE.parents[1]
CHAT=Path('/path/to/aurora-session')
FREE=Path('/path/to/worktree/AuroraSilicon/build/lifecycle/j813-runtime-free-candidate-v1')
KMD=CHAT/'work/cold-compute-deployment/prepare-01'
ICD=Path('/path/to/worktree/j813-g17-windows/build/j813-varying/component-v2')
APP=Path('/path/to/worktree/AuroraSilicon/integration/j813-d3d11-applocal')
OLD=Path('/path/to/worktree/aura-internal/build/windows-hardware/gpu-g17-render-01/run-79-boot122-cold-stage')
TC=Path('/path/to/aurora-silicon/toolchains/llvm-mingw')
SDK=Path('/path/to/aurora-silicon/asahi-workspace/build/deps/windows-sdk-cpp-26100.6584/package/c/Include/10.0.26100.0/shared')
SYS_SHA='84a7bc4bb8a82e7fcb4a0e27b1fe329064cd8de591b5afa820d3daca26401d63'
INF_SHA='3cba37e11919eed70d987f3b6a816b03ed1a76ece4d2c9257a480f14a4254dc3'
ICD_SHA='6ed7380a57db59def52ab4603909b9c7f298649ed9584844f083905739494213'
FREE_SHA='2628dda0be84b1bbad664e8b3eb594dbefa7832bea67ab0777277f4272d44198'
RUNTIME=['AuroraD3D11Triton.dll','dxvk_d3d11.dll','dxvk_dxgi.dll','vulkan_asahi.dll','dxvk.conf','native-triton-icd.json']
MEMBERS=['AppleAgxWddm.sys','AppleAgxNativeTriton.inf',*RUNTIME]

def need(v,s):
    if not v: raise ValueError(s)
def pin(p):
    p=Path(p);need(p.is_file() and not p.is_symlink(),'regular input '+str(p));b=p.read_bytes()
    return {'length':len(b),'sha256':hashlib.sha256(b).hexdigest()}
def write(p,v):
    with Path(p).open('x') as f:json.dump(v,f,indent=2,sort_keys=True);f.write('\n')
def replace_one(s,a,b):
    need(s.count(a)==1,'unique INF replacement '+a[:50]);return s.replace(a,b)
def derive_inf(s):
    s=replace_one(s,'; No user-mode driver is installed.','; Registered native Triton candidate; unchanged .23 kernel and one-shot admission.')
    s=replace_one(s,'DriverVer   = 11/10/2026,0.19.23.0','DriverVer   = 11/10/2026,0.19.23.1')
    s=replace_one(s,'CatalogFile = AppleAgxWddmUnified.cat','CatalogFile = AppleAgxNativeTriton.cat')
    s=replace_one(s,'AppleAgxWddm.sys = 1,,','AppleAgxWddm.sys = 1,,\n'+'\n'.join(x+' = 1,,' for x in RUNTIME))
    s=replace_one(s,'[AppleAgxWddmJ813_Driver]\nAppleAgxWddm.sys','[AppleAgxWddmJ813_Driver]\nAppleAgxWddm.sys\n'+'\n'.join(RUNTIME))
    a=s.index('; dxgkrnl\'s AddAdapter reads');b=s.index('HKR,,InstalledDisplayDrivers',a)
    s=s[:a]+'; Dense KMT slots: unsupported DX9 placeholder, actual DX10/DX11 UMD.\n; Absolute DriverStore path; the real runtime must query and load this exact DLL.\n'+s[b:]
    s=replace_one(s,'HKR,,InstalledDisplayDrivers,%REG_MULTI_SZ%,AgxwNoUmd,AgxwNoUmd,AgxwNoUmd','HKR,,InstalledDisplayDrivers,%REG_MULTI_SZ%,AgxwNoUmd,AuroraD3D11Triton,AuroraD3D11Triton')
    s=replace_one(s,'HKR,,UserModeDriverName,%REG_MULTI_SZ%,AgxwNoUmd.dll,AgxwNoUmd.dll,AgxwNoUmd.dll','HKR,,UserModeDriverName,%REG_MULTI_SZ%,AgxwNoUmd.dll,"%13%\\AuroraD3D11Triton.dll","%13%\\AuroraD3D11Triton.dll"')
    return s
def derive_cdf():
    return '[CatalogHeader]\nName=AppleAgxNativeTriton.cat\nResultDir=.\\\nPublicVersion=0x00000001\nCatalogVersion=2\nHashAlgorithms=SHA256\nEncodingType=0x00010001\nCATATTR1=0x10010001:OSAttr:2:10.0_ARM64\n[CatalogFiles]\n'+'\n'.join('<HASH>'+x+'=driver\\'+x for x in MEMBERS)+'\n'
def component(path,expected):
    path=Path(path);need(pin(path)['sha256']==expected,'reviewed opt-in UMD component identity');v=json.loads(path.read_text())
    need(v['schema']=='j813-native-triton-opt-in-component-v1' and v['source_root']==str(ROOT) and v['parent_commit']=='3261fa41593333a5cca89d8ba64b358cdb8851e7' and v['hardware_qualified'] is False,'opt-in UMD provenance')
    need(v['production_delta']=='exact HONEYKRISP_RT_DEVICE=1 required before runtime/private state or nested backend','opt-in boundary')
    need(pin(v['UMD']['path'])=={k:v['UMD'][k] for k in ['length','sha256']},'selected UMD bytes')
    for p,r in v['source_files'].items():need(pin(p)==r,'opt-in source drift '+p)
    need(str(ROOT/'umd/vendor/triton/tritonDDI.c') in v['source_files'],'actual CreateDevice source bound')
    for name,filename in [('inputs_before','inputs-before.json'),('inputs_after','inputs-after.json'),('actual_compiled_inputs','actual-compiled-inputs.json'),('build_log','build.log'),('commands','build-command.json'),('compiler_wrapper','cc-wrapper.py')]:need(pin(path.parent/filename)==v[name],'UMD build evidence '+name)
    return v
def donors():
    need(pin(FREE/'MANIFEST.json')['sha256']==FREE_SHA,'frozen FREE manifest')
    f=json.loads((FREE/'MANIFEST.json').read_text())
    for name,row in f['files'].items():need(all(pin(FREE/name)[k]==row[k] for k in ['length','sha256']),'FREE file '+name)
    need(pin(KMD/'AppleAgxWddm.sys')['sha256']==SYS_SHA,'unchanged signed .23 kernel')
    need(pin(KMD/'AppleAgxWddmJ813.inf')['sha256']==INF_SHA,'exact .23 INF donor')
    c=json.loads((ICD/'component-manifest.json').read_text())
    need(c['source']['commit']=='203c607a29bbe3ae214c6c4d5d2d52e1544beaf9' and c['source']['clean'] is True,'corrected ICD source')
    need(c['component']['sha256']==ICD_SHA and pin(ICD/'vulkan_asahi.dll')['sha256']==ICD_SHA,'corrected ICD bytes')
    for row in c['receipts'].values():need(pin(row['path'])['sha256']==row['sha256'],'corrected receipt '+row['path'])
    rows=json.loads((HERE/'source-donors.json').read_text())
    for p,r in rows.items():need(pin(p)==r,'source donor '+p)
    inputs=[FREE/'MANIFEST.json',FREE/'SHA256SUMS.txt',KMD/'manifest.json',KMD/'AppleAgxWddm.sys',KMD/'AppleAgxWddmJ813.inf',ICD/'component-manifest.json',ICD/'vulkan_asahi.dll',APP/'dxvk.conf']
    inputs += [FREE/'bin'/x for x in RUNTIME[:3]]
    inputs += [Path(r['path']) for r in c['receipts'].values()]
    rr=json.loads((OLD/'install/receipt.json').read_text());raw=(OLD/'install/response.txt').read_bytes();body=json.loads(raw)
    need(rr.get('passed') is True and rr.get('response_transport_verified') is True and rr.get('response_complete') is True and not rr.get('cleanup_errors') and rr['response_sha256']==hashlib.sha256(raw).hexdigest() and rr['response_bytes']==len(raw),'authentic old install response')
    need(rr['payload_sha256']==pin(OLD/'scripts/install.ps1')['sha256'],'old install exact request')
    need(body['ok'] is True and body['error'] is None and body['boot']==122 and body['action']=='install' and body['package_manifest_sha256']=='744ae796e67e5a025d275a25ea88fb0c44f8d6c9b6231cb7af220d22ade30c14','old install identity')
    proc=body['process'];need(proc['natural_exit'] is True and proc['process_terminated'] is True and proc['capture_complete'] is True and type(proc['exit_code']) is int and proc['exit_code']==0 and proc['timed_out'] is False and proc['killed'] is False and not proc['errors'],'old natural installation')
    need(body['after']['sys_sha256']==SYS_SHA and body['after']['inf_sha256']==INF_SHA and body['after']['version']=='0.19.23.0','old installed component identity')
    need(body['catalog_sha256']==pin(OLD/'catalog/signed.cat')['sha256']=='380ef94f02693bb0c03b5eb19e6d6770b51d8bafbdf0c713f5aa8e6d45db93e0' and body['catalog_sig']=='Valid' and body['catalog_signer']=='3EC2A996BD5319D0F6137917A1678E785E69E350','old Windows catalog trust')
    inputs += [OLD/x for x in ['catalog/signed.cat','catalog/receipt.json','catalog/crypto-verify.log','install/receipt.json','install/response.txt','scripts/install.ps1']]
    return {str(p):pin(p) for p in inputs}
def validate(root):
    root=Path(root);m=json.loads((root/'package-manifest.json').read_text())
    need(m['kernel_version']=='0.19.23.0' and m['package_version']=='0.19.23.1','explicit kernel/package versions')
    need(m['hardware_qualified'] is False and m['catalog_present'] is False and m['installed'] is False,'offline status')
    for name,r in m['files'].items():need(pin(root/name)==r,'package member '+name)
    need(pin(root/'driver/AppleAgxWddm.sys')['sha256']==SYS_SHA,'kernel byte identity')
    need((root/'driver/AppleAgxNativeTriton.inf').read_text()==derive_inf((KMD/'AppleAgxWddmJ813.inf').read_text()),'exact registration-only INF delta')
    need(sorted(p.name for p in (root/'driver').iterdir())==sorted(MEMBERS),'exact DriverStore inventory')
    need((root/'AppleAgxNativeTriton.cdf').read_text()==derive_cdf(),'exact catalog source')
    need(m['icd_sha256']==ICD_SHA and m['files']['driver/vulkan_asahi.dll']['sha256']==ICD_SHA,'consistent ICD identity')
    selected=component(m['UMD_component']['path'],m['UMD_component']['sha256'])
    need(pin(root/'driver/AuroraD3D11Triton.dll')=={k:selected['UMD'][k] for k in ['length','sha256']},'exact constrained native UMD')
    fm=json.loads((FREE/'MANIFEST.json').read_text());need(pin(FREE/'MANIFEST.json')['sha256']==FREE_SHA,'immutable runtime provenance')
    for name in RUNTIME[1:3]:need(pin(root/'driver'/name)['sha256']==fm['files']['bin/'+name]['sha256'],'exact runtime member '+name)
    need(pin(root/'driver/dxvk.conf')['sha256']=='731be0c56181ed215e084b334360fdfba53fda08963f74759153e01e23598039','exact DXVK configuration')
    need(json.loads((root/'driver/native-triton-icd.json').read_text())=={'file_format_version':'1.0.0','ICD':{'library_path':'.\\vulkan_asahi.dll','api_version':'1.3.0','library_arch':'64'}},'exact adjacent ICD JSON')
    return m
def main():
    need(not sys.flags.optimize,'optimized Python forbidden')
    ap=argparse.ArgumentParser();ap.add_argument('--out',type=Path);ap.add_argument('--validate',type=Path);ap.add_argument('--umd-component',type=Path);ap.add_argument('--umd-component-sha256');a=ap.parse_args()
    if a.validate:validate(a.validate);print('PASS_PACKAGE_IDENTITY');return
    need(a.out is not None and a.umd_component is not None and a.umd_component_sha256 is not None,'--out and explicitly reviewed UMD component/hash required');selected=component(a.umd_component,a.umd_component_sha256);out=a.out.resolve();out.mkdir(parents=True,exist_ok=False)
    e=out/'evidence';e.mkdir();d=out/'driver';d.mkdir();p=out/'probe';p.mkdir();sdk=e/'sdk';sdk.mkdir()
    inputs=donors();inputs[str(a.umd_component.resolve())]=pin(a.umd_component);inputs[selected['UMD']['path']]=pin(selected['UMD']['path']);write(e/'donors.json',inputs)
    numerical=[]
    for file in [HERE/'probe.c',APP.parents[1]/'gpu/vkprobe/d3d11probe.c']:
        text=file.read_text();begin=text.index('    if (g_run_compute) {');end=text.index('    if (j813_enabled) {\n        ID3D11DeviceContext_ClearState(ctx)',begin);numerical.append(text[begin:end].encode())
    need(numerical[0]==numerical[1],'unchanged donor compute/graphics numerical body')
    numerical_identity={'length':len(numerical[0]),'sha256':hashlib.sha256(numerical[0]).hexdigest(),'donor':str(APP.parents[1]/'gpu/vkprobe/d3d11probe.c')}
    sources={str(x):pin(x) for x in [*sorted(HERE.glob('*')),ROOT/'umd/compat/aurora_gpu_bridge.h'] if x.is_file()}
    source={'root':str(ROOT),'commit':subprocess.check_output(['git','rev-parse','HEAD'],cwd=ROOT,text=True).strip(),'status':subprocess.check_output(['git','status','--porcelain'],cwd=ROOT,text=True).strip(),'files':sources}
    for n in ['d3dkmthk.h','d3dkmdt.h','d3dukmdt.h']:shutil.copyfile(SDK/n,sdk/n);inputs[str(SDK/n)]=pin(SDK/n)
    selected_tools=[TC/'bin'/x for x in ['aarch64-w64-mingw32-clang','aarch64-w64-mingw32-clang++','clang','ld.lld','llvm-objdump']]+list((TC/'bin').glob('*.cfg'))+[TC/'lib/libclang-cpp.dylib',TC/'lib/libLLVM.dylib']
    # Capture the cached target SDK and archives before compilation, then retain
    # just actual dependency/link inputs in the receipt (no hermetic-host claim).
    before={str(x.resolve()):pin(x.resolve()) for x in [*selected_tools,*list((TC/'aarch64-w64-mingw32/include').rglob('*')),*list((TC/'aarch64-w64-mingw32/lib').glob('*.a')),*list((TC/'aarch64-w64-mingw32/lib').glob('*.o')),*list((TC/'lib/clang').rglob('*.h')),*list((TC/'lib/clang').rglob('*.a'))] if x.is_file()}
    commands=[]
    def run(name,argv):
        argv=list(map(str,argv));r=subprocess.run(argv,cwd=ROOT,stdout=subprocess.PIPE,stderr=subprocess.STDOUT,text=True)
        (e/(name+'.log')).write_text(r.stdout);commands.append({'name':name,'argv':argv,'returncode':r.returncode});write(e/(name+'-command.json'),commands[-1]);need(r.returncode==0,name+' failed; log retained');return r.stdout
    run('sdk-conformance',[TC/'bin/aarch64-w64-mingw32-clang++','-fsyntax-only','-std=c++17','-w','-I',sdk,HERE/'conformance.cpp'])
    cmd=[TC/'bin/aarch64-w64-mingw32-clang','-std=c11','-O2','-Wall','-Wextra','-Werror','-mconsole','-DNATIVE_TRITON_SHA256="'+selected['UMD']['sha256']+'"','-MD','-MF',e/'probe.d',HERE/'probe.c','-o',p/'native-triton-arm64.exe','-ldxguid','-luuid','-lbcrypt','-Wl,--no-insert-timestamp','-Wl,--verbose','-v']
    log=run('native-build',cmd);repeat=cmd.copy();repeat[repeat.index('-o')+1]=e/'repeat.exe';run('native-repeat',repeat)
    need(pin(e/'repeat.exe')==pin(p/'native-triton-arm64.exe'),'reproducible native PE')
    pe=run('native-pe',[TC/'bin/llvm-objdump','-p',p/'native-triton-arm64.exe']);imports=re.findall(r'DLL Name: (\S+)',pe)
    need(all(x.lower() in ['kernel32.dll','msvcrt.dll','bcrypt.dll'] or re.fullmatch('api-ms-win-crt-[a-z]+-l1-1-0.dll',x.lower()) for x in imports),'no static graphics imports')
    exe=(p/'native-triton-arm64.exe').read_bytes();off=struct.unpack_from('<I',exe,0x3c)[0];need(exe[off:off+4]==b'PE\0\0' and struct.unpack_from('<H',exe,off+4)[0]==0xaa64,'ARM64 PE')
    deps=shlex.split((e/'probe.d').read_text().replace('\\\n',' ').split(': ',1)[1])
    actual={str(Path(x).resolve()):pin(Path(x).resolve()) for x in deps}
    for x in selected_tools:actual[str(x.resolve())]=pin(x.resolve())
    for x in re.findall(r'(/[^\s()\"]+\.(?:a|o))',log):
        if Path(x).is_file():actual[str(Path(x).resolve())]=pin(Path(x).resolve())
    for path,row in actual.items():
        if path in before:need(row==before[path],'compiler input changed '+path)
        else:need(Path(path).is_relative_to(ROOT),'unbound input '+path)
    shutil.copyfile(KMD/'AppleAgxWddm.sys',d/'AppleAgxWddm.sys')
    (d/'AppleAgxNativeTriton.inf').write_text(derive_inf((KMD/'AppleAgxWddmJ813.inf').read_text()))
    shutil.copyfile(selected['UMD']['path'],d/'AuroraD3D11Triton.dll')
    for x in RUNTIME[1:3]:shutil.copyfile(FREE/'bin'/x,d/x)
    shutil.copyfile(ICD/'vulkan_asahi.dll',d/'vulkan_asahi.dll');shutil.copyfile(APP/'dxvk.conf',d/'dxvk.conf')
    rollback=out/'rollback';rollback.mkdir()
    for src,name in [(KMD/'AppleAgxWddm.sys','AppleAgxWddm.sys'),(KMD/'AppleAgxWddmJ813.inf','AppleAgxWddmJ813.inf'),(OLD/'catalog/signed.cat','AppleAgxWddmUnified.cat')]:shutil.copyfile(src,rollback/name)
    write(e/'rollback-observation.json',{'boot':122,'scope':'authentic prior installation, not a fresh current-state query','after':json.loads((OLD/'install/response.txt').read_text())['after'],'catalog_sha256':pin(rollback/'AppleAgxWddmUnified.cat')['sha256'],'catalog_Windows_status':'Valid','source_inputs':{str(x):pin(x) for x in [OLD/'install/receipt.json',OLD/'install/response.txt',OLD/'scripts/install.ps1',OLD/'catalog/receipt.json']}})
    write(d/'native-triton-icd.json',{'file_format_version':'1.0.0','ICD':{'library_path':'.\\vulkan_asahi.dll','api_version':'1.3.0','library_arch':'64'}})
    (out/'AppleAgxNativeTriton.cdf').write_text(derive_cdf())
    run('registration-shape',[sys.executable,ROOT/'umd/tools/validate-umd-registration.py','--driver','AuroraD3D11Triton.dll',d/'AppleAgxNativeTriton.inf'])
    for name in ['dxbc.py','README.md','FAILURE-MODEL.md']:
        if (HERE/name).exists():shutil.copyfile(HERE/name,out/name)
    template=(HERE/'oracle.py').read_text();template=replace_one(template,'__SELECTED_TRITON_SHA__',selected['UMD']['sha256']);template=replace_one(template,'SELECTED_TRITON_LENGTH=0','SELECTED_TRITON_LENGTH='+str(selected['UMD']['length']));(out/'oracle.py').write_text(template)
    need(all(pin(path)==row for path,row in inputs.items()),'donor input drift')
    need(all(pin(path)==row for path,row in sources.items()),'source drift')
    write(e/'build.json',{'source':source,'commands':commands,'actual_compiler_inputs':actual,'inputs':inputs,'imports':imports,'unchanged_numerical_body':numerical_identity,'reproducible':True,'downloads':False,'Windows_executed':False,'scope':'selected compiler/config/archive/header inputs; not complete host attestation'})
    write(out/'package-manifest.json',{'schema':'j813-native-triton-registration-v1','package_version':'0.19.23.1','kernel_version':'0.19.23.0','kernel_sha256':SYS_SHA,'icd_sha256':ICD_SHA,'UMD_component':{'path':str(a.umd_component.resolve()),**pin(a.umd_component)},'hardware_qualified':False,'catalog_present':False,'installed':False,'shared_primary_qualified':False,'source_commit':source['commit'],'source_dirty':bool(source['status']),'catalog_members':MEMBERS,'files':{str(x.relative_to(out)):pin(x) for x in sorted(out.rglob('*')) if x.is_file()},'remaining':['native Windows catalog generation, exact membership, signing and Windows trust','fresh current-state and preserved rollback availability check','protected staging, exact DriverStore path, signature and KMT filename after fresh activation','actual native System32 adapter/bridge/numerical/journal qualification','owned ICD restoration and retained graceful shutdown']})
    validate(out);print(json.dumps({'result':'PASS_OFFLINE_PREPARATION','out':str(out),'manifest':pin(out/'package-manifest.json'),'native':pin(p/'native-triton-arm64.exe')}))
if __name__=='__main__':main()
