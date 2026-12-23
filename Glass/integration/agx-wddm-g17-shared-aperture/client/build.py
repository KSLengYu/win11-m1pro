#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Offline ARM64 client build; bind actual source/dependencies, compiler and link inputs."""
import argparse,hashlib,json,os,pathlib,re,shlex,subprocess
P=pathlib.Path;H=P(__file__).resolve().parent;R=H.parents[2]
ap=argparse.ArgumentParser();ap.add_argument('--out',type=P,required=True);ap.add_argument('--toolchains',type=P,default=P('/path/to/aurora-silicon/toolchains'));a=ap.parse_args();O=a.out.resolve();O.mkdir(parents=True,exist_ok=False);T=a.toolchains.resolve()/'llvm-mingw';cc=T/'bin/aarch64-w64-mingw32-clang'
sha=lambda p:hashlib.sha256(p.read_bytes()).hexdigest()
env=dict(os.environ)
for k in ('CCACHE','CPATH','C_INCLUDE_PATH','CPLUS_INCLUDE_PATH','LIBRARY_PATH','COMPILER_PATH'):env.pop(k,None)
cmd=[str(cc),'-std=c99','-O2','-Wall','-Wextra','-mconsole','-I',str(a.toolchains.resolve()/'downloads/dxvk/include/vulkan/include'),str(R/'gpu/vktests/vkshared.c')]
r={'schema':1,'result':'incomplete','hardware_qualified':False,'source_commit':subprocess.check_output(['git','rev-parse','HEAD'],cwd=R,text=True).strip(),'source_status':subprocess.check_output(['git','status','--porcelain','--untracked-files=normal'],cwd=R,text=True),'compiler':str(cc),'compiler_realpath':str(cc.resolve()),'environment_removed':['CCACHE','CPATH','C_INCLUDE_PATH','CPLUS_INCLUDE_PATH','LIBRARY_PATH','COMPILER_PATH'],'commands':[],'scope':'compiled dependencies, all local ARM64 import/CRT libraries, selected compiler/linker/config/shared-library bytes; not complete macOS transitive runtime attestation'}
def run(c,name):
 r['commands'].append(list(map(str,c)))
 with (O/name).open('w') as f:subprocess.run(list(map(str,c)),cwd=R,env=env,stdout=f,stderr=subprocess.STDOUT,check=True,timeout=120)
try:
 assert not r['source_status'],'commit and clean source required before final build'
 run(cmd+['-M','-MF',O/'dependencies.d'],'dependencies.log')
 dep=(O/'dependencies.d').read_text().replace('\\\n',' ');deps=[P(x).resolve() for x in shlex.split(dep.split(':',1)[1])]
 files=set(deps)|{p.resolve() for p in (T/'aarch64-w64-mingw32/lib').iterdir() if p.is_file()}
 for pattern in ('bin/clang','bin/clang-22','bin/clang-target-wrapper.sh','bin/ld.lld','bin/lld','bin/llvm-readobj','bin/aarch64*cfg','lib/libLLVM*.dylib','lib/libclang-cpp.dylib','lib/clang/22/lib/windows/*aarch64*'):
  files.update(p.resolve() for p in T.glob(pattern) if p.is_file())
 files.update(p.resolve() for p in H.iterdir() if p.is_file());before={str(p):sha(p) for p in sorted(files)}
 run([cc,'--version'],'compiler-version.txt')
 run(cmd+['-Wl,--no-insert-timestamp','-Wl,--verbose','-o',O/'vkshared-arm64.exe','-lkernel32','-luser32','-lgdi32'],'build.log')
 run([T/'bin/llvm-readobj','--file-headers','--coff-imports',O/'vkshared-arm64.exe'],'pe-imports.txt')
 pe=(O/'pe-imports.txt').read_text();assert 'IMAGE_FILE_MACHINE_ARM64 (0xAA64)' in pe
 names=re.findall(r'^  Name: (.+)$',pe,re.M);assert names and all(n.lower() in ('kernel32.dll','user32.dll','gdi32.dll') or n.lower().startswith('api-ms-win-crt-') for n in names),'unexpected import';r['imports']=names
 after={str(p):sha(p) for p in sorted(files)};assert before==after,'build inputs drifted';r['inputs']=before;r['input_count']=len(before);r['inputs_unchanged']=True
 r['binary']={'path':str(O/'vkshared-arm64.exe'),'bytes':(O/'vkshared-arm64.exe').stat().st_size,'sha256':sha(O/'vkshared-arm64.exe')};r['result']='PASS'
except Exception as e:r['result']='FAIL';r['error']=str(e)
r['artifacts']={str(p.relative_to(O)):sha(p) for p in O.rglob('*') if p.is_file()};(O/'build-receipt.json').write_text(json.dumps(r,indent=2)+'\n');print(r['result'],r.get('error'),r.get('binary'));raise SystemExit(r['result']!='PASS')
