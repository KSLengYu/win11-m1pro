#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
from pathlib import Path
import hashlib,json,os,subprocess,sys,time,shutil,re
M=Path('/path/to/worktree/j813-g17-windows')
A=Path('/path/to/worktree/AuroraSilicon')
R=Path(__file__).resolve().parents[2]
T=Path('/path/to/aurora-silicon/toolchains')
P=Path('/path/to/aurora-silicon/hk-build/libagx-pin-694afb7')
B=M/'build/primary-runtime';O=B/'component-v1';O.mkdir(parents=True)
sha=lambda p:hashlib.sha256(p.read_bytes()).hexdigest()
def ent(p):return dict(sha256=sha(p),bytes=p.stat().st_size)
def dump(name,x):p=O/name;p.write_text(json.dumps(x,indent=2)+'\n');return p
def git(*args):return subprocess.check_output(['git','-C',str(M),*args],text=True).strip()
assert not git('status','--porcelain');commit=git('rev-parse','HEAD')
source_before={str(M/p):ent(M/p) for p in git('ls-files').splitlines() if (M/p).is_file()}
# Cached Windows headers/import libraries, exact wrappers + underlying compiler/linker,
# generators, cross configs and owning build/audit scripts. Host SDK is nonhermetic;
# actual observed compiler dependencies are additionally retained below.
tool_files={Path(__file__).resolve()}
for root in [T/'llvm-mingw',T/'spirv-tools-aarch64-windows',T/'directx-headers-aarch64-windows',T/'mesa-clc-native-j813',T/'glslang-native',A/'gpu/honeykrisp-port',A/'drivers/AppleAgxWddm/core',P,M/'subprojects']:
 for p in root.rglob('*'):
  if p.is_file():tool_files.add(p)
for p in [T/'mesa-venv/bin/meson',T/'ninja',Path('/opt/homebrew/bin/ninja'),Path('/opt/homebrew/opt/llvm/bin/llvm-readobj'),Path('/opt/homebrew/opt/llvm/bin/llvm-objdump'),Path('/usr/bin/strings'),Path('/bin/zsh'),Path('/opt/homebrew/opt/python@3.14/bin/python3.14'),Path('/opt/homebrew/Caskroom/miniforge/base/bin/python3.10'),Path('/usr/bin/cc'),Path('/usr/bin/c++'),Path('/opt/homebrew/opt/llvm/bin/llvm-ar')]:
 if p.is_file():tool_files.add(p)
tools_before={str(p):ent(p) for p in sorted(tool_files)};dump('tools-before.json',dict(files=tools_before))
env=os.environ.copy();env.update(MESA_SOURCE=str(M),TOOLCHAINS=str(T),BUILD_ROOT=str(B/'windows-native-01'),HONEYKRISP_PINNED_GENERATED=str(P),HONEYKRISP_PINNED_GENERATED_SHA256=sha(P/'SHA256SUMS'))
argv=['/bin/zsh',str(A/'gpu/honeykrisp-port/build-windows.sh'),'arm64','d3dkmt'];started=time.time()
with (O/'native-build.log').open('wb') as log:r=subprocess.run(argv,env=env,stdout=log,stderr=subprocess.STDOUT)
ended=time.time();source_after={p:ent(Path(p))for p in source_before};tools_after={p:ent(Path(p))for p in tools_before}
assert source_before==source_after and tools_before==tools_after,'input drift'
assert r.returncode==0,('native build failed',r.returncode,str(O/'native-build.log'))
assert not git('status','--porcelain') and git('rev-parse','HEAD')==commit
builds=list((B/'windows-native-01').rglob('build.ninja'));assert len(builds)==1,builds;build=builds[0].parent
ninja=Path('/opt/homebrew/bin/ninja');deps=subprocess.check_output([str(ninja),'-C',str(build),'-t','deps'],text=True);(O/'ninja-deps.txt').write_text(deps)
compiled=set()
for row in json.loads((build/'compile_commands.json').read_text()):
 p=(Path(row['directory'])/row['file']).resolve();
 if p.is_file():compiled.add(p)
for line in deps.splitlines():
 if line.startswith('    '):
  p=(build/line.strip()).resolve()
  if p.is_file():compiled.add(p)
source_pins={};observed={};generated={}
for p in sorted(compiled):
 v=ent(p)
 if str(p) in source_before:
  assert source_before[str(p)]==v;source_pins[str(p)]=v
 elif p.is_relative_to(A):source_pins[str(p)]=v
 elif p.is_relative_to(build):generated[str(p)]=v
 else:observed[str(p)]=v
# Bind actual source/header dependencies separately from generated build products.
cs=dump('compiled-source-inputs.json',dict(schema=1,files=source_pins,source_commit=commit,source_stable=True,compiled_source_count=len(source_pins)))
tf=dump('tools.json',dict(schema=1,files={**tools_before,**observed},before_after_stable=True,scope='Cached Windows toolchain/sysroot + scripts and observed dependencies; host macOS SDK/runtime are nonhermetic',observed_dependency_count=len(observed)))
artifacts=list((B/'windows-native-01').rglob('bin/vulkan_asahi.dll'));assert len(artifacts)==1,artifacts;dll=artifacts[0];out=O/'vulkan_asahi.dll';shutil.copyfile(dll,out)
headers=subprocess.check_output(['/opt/homebrew/opt/llvm/bin/llvm-readobj','--file-headers',str(out)],text=True);(O/'pe-headers.txt').write_text(headers);assert 'IMAGE_FILE_MACHINE_ARM64' in headers and 'Magic: 0x20B' in headers
nb=dump('native-build.json',dict(schema=1,result='PASS',argv=argv,environment={k:env[k]for k in ['MESA_SOURCE','TOOLCHAINS','BUILD_ROOT','HONEYKRISP_PINNED_GENERATED','HONEYKRISP_PINNED_GENERATED_SHA256']},returncode=r.returncode,started_unix=started,ended_unix=ended,source_commit=commit,source_clean=True,source_and_tool_inputs_stable=True,files={str(p):ent(p)for p in [O/'native-build.log',O/'pe-headers.txt',build/'build.ninja',build/'compile_commands.json',O/'ninja-deps.txt',out]},generated_dependencies=generated))

# Bind the focused runtime resource lifecycle; OS/backend effects stay modeled.
e2e=R/'build/primary-runtime/e2e-dev-03/result.json'
ej=json.loads(e2e.read_text());assert ej['result']=='PASS' and len(ej['cases'])==6
for p,h in ej['source_pins'].items():assert sha(Path(p))==h
for p,h in ej['artifacts'].items():assert sha(e2e.parent/p)==h
receipts={}
for name,p in dict(compiled_source_inputs=cs,tools=tf,native_build=nb,primary_runtime_e2e=e2e).items():receipts[name]=dict(path=str(p),**ent(p))
gfiles={}
for line in (P/'SHA256SUMS').read_text().splitlines():
 digest,name=line.split(maxsplit=1);name=name.lstrip('*');p=P/'files'/name;assert sha(p)==digest;gfiles[name]=dict(path=str(p),**ent(p))
manifest=dump('component-manifest.json',dict(schema=1,kind='j813-primary-runtime-cpu-map-contract-icd',source=dict(path=str(M),commit=commit,clean=True,base_commit='90b34f506e8bc40fbff11c90c3343d3f35aed667'),component=dict(path=str(out),**ent(out),pe_machine='ARM64'),receipts=receipts,generated=dict(directory=str(P),file_prefix='files',sha256sums_sha256=sha(P/'SHA256SUMS'),files=gfiles),hardware_qualified=False,full_enabled=False))
print(json.dumps({'manifest':str(manifest),'sha256':sha(manifest),'component':ent(out),'compiled_sources':len(source_pins),'tools':len(tools_before),'observed_dependencies':len(observed)}))
