#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Build only the corrected probe; all installed catalog members remain donors."""
import argparse,hashlib,json,pathlib,re,shlex,subprocess
H=pathlib.Path(__file__).resolve().parent;ROOT=H.parents[1]
OLD=pathlib.Path('/path/to/worktree/AuroraSilicon')
PACKAGE=OLD/'build/native-triton/final-01/package'
PACKAGE_SHA='c835c745192170a3a14d7efda793df1477674f1b8fcb8b2e958fdcd8914df543'
def pin(p):
 b=pathlib.Path(p).read_bytes();return {'sha256':hashlib.sha256(b).hexdigest(),'length':len(b)}
def load(p):return json.loads(pathlib.Path(p).read_bytes())
def write(p,v):
 with pathlib.Path(p).open('x')as f:json.dump(v,f,indent=2,sort_keys=True);f.write('\n')
def need(v,s):
 if not v:raise ValueError(s)
def main():
 ap=argparse.ArgumentParser();ap.add_argument('--out',required=True,type=pathlib.Path);a=ap.parse_args();out=a.out.resolve();out.mkdir(parents=True,exist_ok=False)
 need(pin(PACKAGE/'package-manifest.json')['sha256']==PACKAGE_SHA,'immutable donor manifest')
 m=load(PACKAGE/'package-manifest.json')
 for name,row in m['files'].items():need(pin(PACKAGE/name)==row,'donor member '+name)
 prior=load(PACKAGE/'evidence/build.json');before={}
 for name,row in prior['actual_compiler_inputs'].items():
  p=pathlib.Path(name);need(pin(p)==row,'old compiler input '+name)
  target=ROOT/p.relative_to(OLD) if p.is_relative_to(OLD) else p
  if target!=H/'native_bound.h':need(pin(target)==row,'unchanged new input '+str(target))
  before[str(target)]=pin(target)
 for p in [H/'build-crt-supplement.py',H/'crt-environment-e2e.py',H/'CRT-ENVIRONMENT-FAILURE-MODEL.md']:
  before[str(p)]=pin(p)
 write(out/'inputs-before.json',before)
 oldtext=(OLD/'integration/j813-native-triton/native_bound.h').read_text();text=(H/'native_bound.h').read_text()
 left=text.index('/* The UMD reads the Win32 environment;');right=text.index('static int j813_hold_modules',left)
 restored=(text[:left]+text[right:]).replace('!j813_set_owned_environment(', '!SetEnvironmentVariableA(')
 need(restored==oldtext,'only helper and five owned calls differ')
 need((H/'probe.c').read_bytes()==(OLD/'integration/j813-native-triton/probe.c').read_bytes(),'complete numerical/module/lifetime probe unchanged')
 need((H/'oracle.py').read_bytes()==(OLD/'integration/j813-native-triton/oracle.py').read_bytes(),'oracle unchanged')
 commands=[]
 def run(name,cmd):
  r=subprocess.run(list(map(str,cmd)),cwd=ROOT,capture_output=True,text=True);(out/(name+'.log')).write_text(r.stdout+r.stderr);commands.append(dict(name=name,argv=list(map(str,cmd)),returncode=r.returncode));need(r.returncode==0,name+' failed');return r.stdout+r.stderr
 cmd=load(PACKAGE/'evidence/native-build-command.json')['argv'][:]
 cmd[cmd.index('-MF')+1]=str(out/'probe.d');cmd[cmd.index('-o')+1]=str(out/'native-triton-arm64.exe');cmd[cmd.index(str(OLD/'integration/j813-native-triton/probe.c'))]=str(H/'probe.c')
 log=run('native-build',cmd);cmd2=cmd[:];cmd2[cmd2.index('-o')+1]=str(out/'repeat.exe');run('native-repeat',cmd2)
 need(pin(out/'repeat.exe')==pin(out/'native-triton-arm64.exe'),'repeatable ARM64 PE')
 objdump=pathlib.Path(cmd[0]).parent/'llvm-objdump';pe=run('imports',[objdump,'-p',out/'native-triton-arm64.exe'])
 need('file format coff-arm64' in pe,'ARM64 PE')
 imports=re.findall(r'DLL Name: (\S+)',pe)
 need(all(x.lower() in ['kernel32.dll','msvcrt.dll','bcrypt.dll'] or re.fullmatch('api-ms-win-crt-[a-z]+-l1-1-0.dll',x.lower()) for x in imports),'no graphics static imports')
 for s in ['_initialize_narrow_environment','_putenv_s','getenv','SetEnvironmentVariableA','GetEnvironmentVariableA']:need(s in pe,'actual imported view API '+s)
 deps=shlex.split((out/'probe.d').read_text().replace('\\\n',' ').split(': ',1)[1]);actual={str(pathlib.Path(x).resolve()):pin(pathlib.Path(x).resolve()) for x in deps}
 for x in re.findall(r'(/[^\s()\"]+\.(?:a|o))',log):
  if pathlib.Path(x).is_file():actual[str(pathlib.Path(x).resolve())]=pin(pathlib.Path(x).resolve())
 for p,r in actual.items():need(p in before and before[p]==r,'actual compiled input not prebound '+p)
 need(before=={p:pin(p)for p in before},'source/tool drift during build')
 write(out/'actual-inputs.json',actual);write(out/'commands.json',commands);write(out/'inputs-after.json',before)
 source={'root':str(ROOT),'commit':subprocess.check_output(['git','rev-parse','HEAD'],cwd=ROOT,text=True).strip(),'status':subprocess.check_output(['git','status','--porcelain'],cwd=ROOT,text=True).strip()}
 need(source['status']=='','clean source build required')
 result={'schema':'j813-native-crt-probe-supplement-v1','result':'PASS','source':source,'probe':{'path':str(out/'native-triton-arm64.exe'),**pin(out/'native-triton-arm64.exe')},'donor_manifest':{'path':str(PACKAGE/'package-manifest.json'),**pin(PACKAGE/'package-manifest.json')},'installed_members':{name:row for name,row in m['files'].items() if name.startswith('driver/')},'oracle':{'path':str(PACKAGE/'oracle.py'),**pin(PACKAGE/'oracle.py')},'reproducible':True,'hardware_qualified':False,'Windows_executed':False,'scope':'probe-only shared-UCRT/Win32 setup; all eight installed members and acceptance criteria unchanged','artifacts':{p.name:pin(p)for p in out.iterdir()if p.is_file()}}
 write(out/'component.json',result);print(json.dumps({'result':'PASS','probe':result['probe']}))
if __name__=='__main__':main()
