#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Build the real ARM64 probe and repeatable offline lifecycle/oracle artifact."""
import argparse,copy,hashlib,importlib.util,json,os,pathlib,re,shutil,subprocess,sys
HERE=pathlib.Path(__file__).resolve().parent
ROOT=HERE.parents[2]
BASE='efe923febb08a83824bbd178eaf49e825abef005'
CORE=ROOT/'drivers/AppleAgxWddm/core';KM=ROOT/'drivers/AppleAgxWddm/km'
KMT=ROOT/'gpu/g17-triangle-client/src'
TOOLS=pathlib.Path('/path/to/aurora-silicon/toolchains/llvm-mingw/bin')
SDK=pathlib.Path('/path/to/aurora-silicon/asahi-workspace/build/deps/windows-sdk-cpp-26100.6584/package/c/Include/10.0.26100.0/shared')
def sha(p):return hashlib.sha256(p.read_bytes()).hexdigest()
def load(name,p):
    s=importlib.util.spec_from_file_location(name,p);m=importlib.util.module_from_spec(s);s.loader.exec_module(m);return m
def main():
    ap=argparse.ArgumentParser();ap.add_argument('--output',required=True,type=pathlib.Path);a=ap.parse_args();out=a.output.resolve();out.mkdir(parents=True,exist_ok=False)
    result={'hardware_accessed':False,'commands':[],'frozen_kmd_base':BASE,'windows_process_control_executed':False}
    def run(name,argv,want=0):
        p=subprocess.run([str(x) for x in argv],text=True,stdout=subprocess.PIPE,stderr=subprocess.STDOUT)
        (out/(name+'.log')).write_text(p.stdout);result['commands'].append({'name':name,'argv':[str(x) for x in argv],'returncode':p.returncode})
        if p.returncode!=want:raise RuntimeError(name+' unexpected returncode '+str(p.returncode))
        return p
    try:
        result['source_commit']=subprocess.check_output(['git','-C',str(ROOT),'rev-parse','HEAD'],text=True).strip()
        changed=subprocess.check_output(['git','-C',str(ROOT),'diff','--name-only',BASE,'--','drivers/AppleAgxWddm'],text=True).strip()
        if changed:raise RuntimeError('frozen KMD changed: '+changed)
        inputs=list(HERE.glob('*.*'))+[KMT/'g17tc_kmt.h',CORE/'agxw_contract.h',CORE/'agxw_contract.c',CORE/'agxw_memory.h',CORE/'agxw_memory.c',KM/'AppleAgxWddmEscape.c',KM/'AppleAgxWddmMemory.c',HERE.parent/'shim.h',HERE.parent/'run.py']
        result['source_sha256']={str(p.relative_to(ROOT)):sha(p) for p in inputs if p.is_file()}
        headers=out/'sdk';headers.mkdir()
        result['sdk_sha256']={}
        for n in ['d3dkmthk.h','d3dkmdt.h','d3dukmdt.h']:
            shutil.copy2(SDK/n,headers/n);result['sdk_sha256'][str(SDK/n)]=sha(SDK/n)
        includes=['-I',str(HERE),'-I',str(KMT),'-I',str(CORE)]
        run('abi',[TOOLS/'aarch64-w64-mingw32-clang++','-fsyntax-only','-std=c++17','-w','-I',headers,*includes,HERE/'conformance.cpp'])
        package=out/'package';package.mkdir();exe=package/'op4-probe-arm64.exe'
        command=[TOOLS/'aarch64-w64-mingw32-clang','-std=c11','-O2','-Wall','-Wextra','-Werror','-static','-Wl,--no-insert-timestamp',*includes,HERE/'probe.c',HERE/'winmain.c','-o',exe]
        run('arm64-build',command)
        run('arm64-repeat',command[:-1]+[out/'repeat.exe'])
        if sha(exe)!=sha(out/'repeat.exe'):raise RuntimeError('nonreproducible PE')
        pe=run('pe',['/opt/homebrew/opt/llvm/bin/llvm-readobj','--file-headers','--coff-imports',exe]).stdout
        if 'IMAGE_FILE_MACHINE_ARM64' not in pe or 'IMAGE_SUBSYSTEM_WINDOWS_CUI' not in pe:raise RuntimeError('wrong PE machine/subsystem')
        imports=[s.split('Name: ',1)[1].strip() for s in pe.splitlines() if s.strip().startswith('Name: ')]
        if not imports or any(n.lower() not in ['kernel32.dll','msvcrt.dll','ucrtbase.dll'] and not n.lower().startswith('api-ms-win-crt-') for n in imports):raise RuntimeError('unexpected PE import '+str(imports))
        result['imports']=imports;result['exe_reproducible']=True
        exports=sorted({s.decode() for s in re.findall(rb'D3DKMT[A-Za-z0-9]+\x00',exe.read_bytes()) for s in [s[:-1]]})
        expected=sorted('D3DKMT'+n for n in ['OpenAdapterFromLuid','CloseAdapter','QueryAdapterInfo','CreateDevice','DestroyDevice','CreateAllocation2','DestroyAllocation2','Escape'])
        if exports!=expected:raise RuntimeError('unexpected dynamic KMT surface '+str(exports))
        result['dynamic_d3dkmt_exports']=exports
        for n in ['invoke.ps1','oracle.py','README.md']:shutil.copy2(HERE/n,package/n)
        if (package/'invoke.ps1').stat().st_size>10500:raise RuntimeError('runner exceeds request ceiling')
        manifest={'schema':1,'scope':'raw D3DKMT op4 metadata only','source_commit':result['source_commit'],'frozen_kmd_base':BASE,'candidate_version':'0.19.22.0','files':{p.name:sha(p) for p in package.iterdir() if p.is_file()},'source_sha256':result['source_sha256']}
        (package/'package-manifest.json').write_text(json.dumps(manifest,indent=2)+'\n')
        old=load('allocation_replay',HERE.parent/'run.py');s=(KM/'AppleAgxWddmMemory.c').read_text()
        generated='#include "shim.h"\n'+''.join(old.function(s,n) for n in ['AgxwOpenAllocationImpl','AgxwQueryAllocationInfo','AgxwCloseAllocationSingle'])
        generated+=(KM/'AppleAgxWddmEscape.c').read_text().replace('#include "AppleAgxWddm.h"','')+'\n#include "model.c"\n'
        (out/'production-model.c').write_text(generated)
        run('model-build',['clang','-std=c11','-Wall','-Wextra','-Werror','-g','-fsanitize=address,undefined','-fno-omit-frame-pointer',*includes,'-I',HERE.parent,out/'production-model.c',HERE/'probe.c',CORE/'agxw_contract.c',CORE/'agxw_memory.c','-o',out/'model'])
        oracle=load('op4_oracle',HERE/'oracle.py');result['lifecycle_cases']=[]
        for fault,corrupt in [(0,0)]+[(i,0) for i in range(1,16)]+[(0,i) for i in range(1,13)]:
            name=f'flow-{fault}-{corrupt}';path=out/(name+'.json');want=int(bool(fault or corrupt))
            run(name,[out/'model',str(fault),str(corrupt),path],want)
            p=json.loads(path.read_text());accepted=True
            try:oracle.check_probe(p,'offline-proof','00000000:12345678')
            except (ValueError,KeyError,TypeError):accepted=False
            if accepted==bool(want):raise RuntimeError('oracle accepted bad lifecycle '+name)
            result['lifecycle_cases'].append({'name':name,'expected_returncode':want,'oracle_accepted':accepted})
        good=json.loads((out/'flow-0-0.json').read_text());kmd='a5ce047814090040d6752216dbd03440972dba13b69339b4086507c1e7e77384'
        receipt={'schema':1,'kind':'op4-probe-capture','run_id':'offline-proof','luid':'00000000:12345678','package_sha256':sha(package/'package-manifest.json'),'runner_sha256':manifest['files']['invoke.ps1'],'probe_sha256_before':manifest['files']['op4-probe-arm64.exe'],'probe_sha256_after':manifest['files']['op4-probe-arm64.exe'],'kmd_sha256_before':kmd,'kmd_sha256_after':kmd,'started':True,'natural_exit':True,'process_terminated':True,'capture_complete':True,'execution_ok':True,'timed_out':False,'killed':False,'exit_code':0,'elapsed_ms':1,'errors':[],'stdout_file':'stdout.json','stderr_file':'stderr.txt'}
        faults=[('healthy',None,None),('timeout','timed_out',True),('killed','killed',True),('capture_missing','capture_complete',None),('crash','exit_code',1),('boolean_exit','exit_code',False),('wrong_run','run_id','stale'),('wrong_luid','luid','00000000:00000000'),('wrong_exe','probe_sha256_after','0'*64),('wrong_kmd','kmd_sha256_after','0'*64),('wrong_package','package_sha256','0'*64),('late','elapsed_ms',30000)]
        result['oracle_cases']=[]
        for name,key,value in faults:
            folder=out/('capture-'+name);folder.mkdir();r=copy.deepcopy(receipt);p=copy.deepcopy(good)
            if key:r[key]=value
            (folder/'stdout.json').write_text(json.dumps(p));(folder/'stderr.txt').write_text('')
            r['stdout_sha256']=sha(folder/'stdout.json');r['stderr_sha256']=sha(folder/'stderr.txt');(folder/'receipt.json').write_text(json.dumps(r))
            accepted=True
            try:oracle.check_capture(folder/'receipt.json',package/'package-manifest.json','offline-proof','00000000:12345678',kmd)
            except Exception:accepted=False
            if accepted!=(name=='healthy'):raise RuntimeError('capture oracle missed '+name)
            result['oracle_cases'].append({'name':name,'accepted':accepted})
        mutants=[('missing_case',lambda p:p['cases'].pop()),('wrong_order',lambda p:p['cases'].reverse()),('geometry',lambda p:p['cases'][0]['info'].__setitem__('allocation_size',65537)),('echo',lambda p:p['cases'][3]['info'].__setitem__('allocation',7)),('unknown_refusal',lambda p:p['cases'][2].__setitem__('ntstatus',-99)),('wrong_negative_header',lambda p:p['cases'][2].__setitem__('escape_status',-5)),('boolean_status',lambda p:p['cases'][0].__setitem__('ntstatus',False)),('wrong_device',lambda p:p['cases'][3].__setitem__('device',p['handles']['device_a'])),('cleanup_omitted',lambda p:p['calls']['destroy_a'].__setitem__('attempted',False)),('false_identity',lambda p:p['identity'].__setitem__('chip_id',0x6020))]
        for name,mutate in mutants:
            p=copy.deepcopy(good);mutate(p);accepted=True
            try:oracle.check_probe(p,'offline-proof','00000000:12345678')
            except Exception:accepted=False
            (out/('forged-'+name+'.json')).write_text(json.dumps(p,indent=2)+'\n')
            if accepted:raise RuntimeError('probe oracle missed '+name)
            result['oracle_cases'].append({'name':name,'accepted':False})
        if any(sha(ROOT/p)!=h for p,h in result['source_sha256'].items()):raise RuntimeError('source changed during build')
        result['verdict']='PASS'
    except Exception as e:result['verdict']='FAIL';result['error']=str(e)
    result['artifact_sha256']={str(p.relative_to(out)):sha(p) for p in out.rglob('*') if p.is_file()}
    (out/'result.json').write_text(json.dumps(result,indent=2)+'\n');print(json.dumps({'verdict':result['verdict'],'error':result.get('error'),'receipt':str(out/'result.json'),'sha256':sha(out/'result.json')}));return 0 if result['verdict']=='PASS' else 1
if __name__=='__main__':sys.exit(main())
