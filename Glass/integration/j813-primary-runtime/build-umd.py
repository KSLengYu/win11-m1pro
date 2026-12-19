#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Source-bound constrained Triton build using the unchanged native UMD recipe."""
import argparse,hashlib,json,os,shlex,subprocess,sys
from pathlib import Path
HERE=Path(__file__).resolve().parent;ROOT=HERE.parents[1]
TC=Path('/path/to/aurora-silicon/toolchains/llvm-mingw')
A=Path('/path/to/aurora-silicon/asahi-workspace')
FREE=Path('/path/to/worktree/AuroraSilicon/build/lifecycle/j813-runtime-free-candidate-v1')
def pin(p):
 b=Path(p).read_bytes();return {'length':len(b),'sha256':hashlib.sha256(b).hexdigest()}
def write(p,v):
 with Path(p).open('x') as f:json.dump(v,f,indent=2,sort_keys=True);f.write('\n')
def main():
 ap=argparse.ArgumentParser();ap.add_argument('--out',type=Path,required=True);a=ap.parse_args();out=a.out.resolve();out.mkdir(parents=True,exist_ok=False);deps=out/'deps';deps.mkdir()
 paths=[]
 for d in [ROOT/'umd',ROOT/'drivers/AppleAgxWddm/core',A/'build/deps/wdk-arm64-26100.6584/package/c/Include',A/'build/deps/windows-sdk-cpp-26100.6584/package/c/Include',TC/'aarch64-w64-mingw32/include',TC/'aarch64-w64-mingw32/lib',TC/'lib/clang']:
  paths += [p for p in d.rglob('*') if p.is_file() and p.suffix in ['.c','.h','.inc','.hpp','.inl','.a','.o','.def','.sh','.py']]
 paths += [HERE/'build-umd.py',TC/'bin/aarch64-w64-mingw32-clang',TC/'bin/clang',TC/'bin/ld.lld',TC/'bin/llvm-strip',TC/'lib/libclang-cpp.dylib',TC/'lib/libLLVM.dylib',Path('/opt/homebrew/opt/llvm/bin/llvm-readobj'),Path('/opt/homebrew/opt/llvm/bin/llvm-nm'),Path(sys.executable),FREE/'bin/dxvk_d3d11.dll',FREE/'bin/dxvk_dxgi.dll',FREE/'evidence/dxvk/BUILD-MANIFEST.txt',*list((TC/'bin').glob('*.cfg'))]
 before={str(p.resolve()):pin(p.resolve()) for p in paths};write(out/'inputs-before.json',before)
 # The wrapper adds only dependency output. Its exact source and every real
 # command are retained; no compile/link behavior or owning recipe is patched.
 wrapper=out/'cc-wrapper.py';wrapper.write_text('#!'+sys.executable+'\nimport sys,subprocess,json,hashlib\nfrom pathlib import Path\na=sys.argv[1:]\nd=Path('+repr(str(deps))+')\nn=hashlib.sha256(json.dumps(a).encode()).hexdigest()\nif "-c" in a:a += ["-MD","-MF",str(d/(n+".d"))]\n(d/(n+".json")).write_text(json.dumps(a))\nraise SystemExit(subprocess.call(['+repr(str(TC/'bin/aarch64-w64-mingw32-clang'))+']+a))\n');wrapper.chmod(0o755)
 env=dict(os.environ);env.update(AURORA_ASAHI_WORKSPACE=str(A),TOOLCHAINS=str(TC.parent),BUILD_ROOT=str(out/'native'),CC=str(wrapper),AURORA_DXVK_UMD_DIR=str(FREE/'bin'),AURORA_DXVK_UMD_MANIFEST=str(FREE/'evidence/dxvk/BUILD-MANIFEST.txt'),AGX_GPU_DIAG='0',AURORA_UMD_BACKEND='none')
 cmd=['/bin/zsh',str(ROOT/'umd/build-macos.sh')]
 with (out/'build.log').open('w') as f:r=subprocess.run(cmd,env=env,cwd=ROOT,stdout=f,stderr=subprocess.STDOUT)
 write(out/'build-command.json',{'argv':cmd,'environment':{k:env[k] for k in ['AURORA_ASAHI_WORKSPACE','TOOLCHAINS','BUILD_ROOT','CC','AURORA_DXVK_UMD_DIR','AURORA_DXVK_UMD_MANIFEST','AGX_GPU_DIAG','AURORA_UMD_BACKEND']},'returncode':r.returncode})
 if r.returncode:raise SystemExit('UMD build failed; log retained')
 after={str(p.resolve()):pin(p.resolve()) for p in paths};write(out/'inputs-after.json',after)
 if after!=before:raise SystemExit('source/tool inputs changed')
 actual={}
 for p in deps.glob('*.d'):
  for s in shlex.split(p.read_text().replace('\\\n',' ').split(': ',1)[1]):
   q=Path(s).resolve();actual[str(q)]=pin(q)
   if str(q) in before and before[str(q)]!=actual[str(q)]:raise SystemExit('compiled input changed '+str(q))
   if str(q) not in before and not q.is_relative_to(out):raise SystemExit('unbound compiler input '+str(q))
 write(out/'actual-compiled-inputs.json',actual)
 umd=out/'native/aurora-umd/AuroraD3D11Triton.dll'
 record={'schema':'j813-primary-runtime-umd-component-v1','kind':'same-allocation standard CPU-visible and GPU-only primary reopen; activation remains closed','source_root':str(ROOT),'source_commit':subprocess.check_output(['git','rev-parse','HEAD'],cwd=ROOT,text=True).strip(),'source_status':subprocess.check_output(['git','status','--porcelain'],cwd=ROOT,text=True).strip(),'source_files':{p:r for p,r in before.items() if Path(p).is_relative_to(ROOT)},'production_delta':'admit exact standard CPU-visible primary role with authoritative pitch; preserve GPU-only layout/map policy and borrowed lifetime','parent_commit':'ce611b1a330d516dd0b8ac8f4809dfdca1f7ee40','UMD':{'path':str(umd),**pin(umd)},'unchanged_private_backend':{n:pin(FREE/'bin'/n) for n in ['dxvk_d3d11.dll','dxvk_dxgi.dll']},'recipe':{'path':str(ROOT/'umd/build-macos.sh'),**pin(ROOT/'umd/build-macos.sh')},'inputs_before':pin(out/'inputs-before.json'),'inputs_after':pin(out/'inputs-after.json'),'actual_compiled_inputs':pin(out/'actual-compiled-inputs.json'),'build_log':pin(out/'build.log'),'commands':pin(out/'build-command.json'),'compiler_wrapper':pin(wrapper),'hardware_qualified':False,'scope':'tracked/selected headers, actual dependencies and selected compiler/linker implementation files; not full host attestation'}
 write(out/'component.json',record);print(json.dumps({'result':'PASS_NATIVE_UMD','component':pin(out/'component.json'),'umd':record['UMD']}))
if __name__=='__main__':main()
