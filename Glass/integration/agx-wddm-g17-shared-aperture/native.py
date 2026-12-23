#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Clean committed ARM64 miniport build with before/after local input binding."""
import argparse,hashlib,json,os,pathlib,shutil,subprocess,sys
P=pathlib.Path;H=P(__file__).resolve().parent;R=H.parents[1]
a=argparse.ArgumentParser();a.add_argument('--out',type=P,required=True);a.add_argument('--workspace',type=P,default=P('/path/to/aurora-silicon/asahi-workspace'));a=a.parse_args();O=a.out.resolve();O.mkdir(parents=True,exist_ok=False)
sha=lambda p:hashlib.sha256(p.read_bytes()).hexdigest()
r={'schema':1,'result':'incomplete','hardware_qualified':False,'source_commit':subprocess.check_output(['git','rev-parse','HEAD'],cwd=R,text=True).strip(),'source_status':subprocess.check_output(['git','status','--porcelain'],cwd=R,text=True),'scope':'entire driver source tree, selected WDK/SDK include and ARM64 library trees, invoked tool bytes and LLVM implementation libraries before/after build; not complete host runtime attestation'}
try:
 assert not r['source_status'],'final native build requires clean committed source'
 deps=a.workspace/'build/deps';files={p.resolve() for p in (R/'drivers').rglob('*') if p.is_file() and not any(x in p.parts for x in ['__pycache__'])}
 for pkg in ['wdk-arm64-26100.6584','windows-sdk-cpp-26100.6584']:
  base=deps/pkg/'package/c';assert base.is_dir(),base
  files.update(p.resolve() for p in base.rglob('*') if p.is_file())
 for name in ['/opt/homebrew/opt/llvm/bin/clang-cl','/opt/homebrew/bin/lld-link','/opt/homebrew/opt/llvm/bin/llvm-readobj','/opt/homebrew/opt/llvm/bin/llvm-objdump',sys.executable,shutil.which('zsh')]:files.add(P(name).resolve())
 for pattern in ['libLLVM*.dylib','libclang-cpp*.dylib']:files.update(p.resolve() for p in P('/opt/homebrew/opt/llvm/lib').glob(pattern))
 files.update(p.resolve() for p in H.rglob('*') if p.is_file() and '__pycache__' not in p.parts)
 before={str(p):sha(p) for p in sorted(files)};r['inputs']=before;r['input_count']=len(before)
 env=dict(os.environ,AURORA_ASAHI_WORKSPACE=str(a.workspace.resolve()),OUT_DIR=str(O/'driver'),CLANG_CL='/opt/homebrew/opt/llvm/bin/clang-cl',LINKER='/opt/homebrew/bin/lld-link',LLVM_READOBJ='/opt/homebrew/opt/llvm/bin/llvm-readobj',LLVM_OBJDUMP='/opt/homebrew/opt/llvm/bin/llvm-objdump')
 for k in ['CCACHE','CPATH','C_INCLUDE_PATH','CPLUS_INCLUDE_PATH','LIBRARY_PATH','COMPILER_PATH','WDK_ROOT','SDK_ROOT','SDK_LIB_ROOT']:env.pop(k,None)
 cmd=['zsh',str(R/'drivers/AppleAgxWddm/build-macos.sh')];r['command']=cmd
 with (O/'build.log').open('w') as f:code=subprocess.run(cmd,cwd=R,env=env,stdout=f,stderr=subprocess.STDOUT,timeout=600).returncode
 r['exit']=code;assert code==0,'native build failed; see build.log'
 shutil.copy2(R/'drivers/AppleAgxWddm/AppleAgxWddmJ813.inf',O/'driver/AppleAgxWddmJ813.inf')
 assert before=={str(p):sha(p) for p in sorted(files)},'inputs changed during build';r['inputs_unchanged']=True
 assert not subprocess.check_output(['git','status','--porcelain'],cwd=R,text=True),'source status changed'
 r['components']={n:{'sha256':sha(O/'driver'/n),'bytes':(O/'driver'/n).stat().st_size} for n in ['AppleAgxWddm.sys','AppleAgxWddmJ813.inf']};r['result']='PASS'
except Exception as e:r.update(result='FAIL',error=str(e))
r['artifacts']={str(p.relative_to(O)):sha(p) for p in O.rglob('*') if p.is_file()};(O/'build-receipt.json').write_text(json.dumps(r,indent=2)+'\n');print(r['result'],r.get('error'),r.get('components'));raise SystemExit(r['result']!='PASS')
