#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Actual CreateDevice admission prefix; WinAPI and continuation are modeled."""
import argparse, hashlib, json, subprocess
from pathlib import Path
ROOT=Path(__file__).resolve().parents[2]
def sha(p):return hashlib.sha256(p.read_bytes()).hexdigest()
def main():
 ap=argparse.ArgumentParser();ap.add_argument('--out',type=Path,required=True);ap.add_argument('--expect-old-refusal-failure',action='store_true');a=ap.parse_args();out=a.out.resolve();out.mkdir(parents=True,exist_ok=False)
 source=ROOT/'umd/vendor/triton/tritonDDI.c';text=source.read_text();start=text.index('static HRESULT APIENTRY tritonCreateDevice(');end=text.index('    PTRITON_ADAPTER pAdapter',start);prefix=text[start:end]
 head=r'''#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
typedef int32_t HRESULT; typedef uint32_t DWORD; typedef void *D3D10DDI_HADAPTER; typedef void D3D10DDIARG_CREATEDEVICE;
#define APIENTRY
#define DXGI_ERROR_UNSUPPORTED ((HRESULT)0x887a0004u)
#define TR_LOG(...) ((void)0)
static const char *environment; static int api_error,backend_calls;
static DWORD GetEnvironmentVariableA(const char *key,char *out,DWORD size) {
 if(strcmp(key,"HONEYKRISP_RT_DEVICE"))abort();
 if(api_error || !environment)return 0;
 size_t n=strlen(environment);if(n+1>size)return (DWORD)n+1;
 memcpy(out,environment,n+1);return (DWORD)n;
}
'''
 tail=r'''
    backend_calls++; return 0; /* modeled continuation boundary; no runtime body claim */
}
int main(void) {
 const char *bad[]={NULL,"","0","01","1x","true","1111111111111111111111"};
 for(unsigned i=0;i<sizeof bad/sizeof bad[0];i++) {
  environment=bad[i];backend_calls=0;api_error=0;
  if(tritonCreateDevice(NULL,NULL)!=DXGI_ERROR_UNSUPPORTED || backend_calls) {fprintf(stderr,"FAIL refused-case %u reached continuation\n",i);return 1;}
  printf("PASS rejected %u before runtime/private/backend access\n",i);
 }
 environment="1";api_error=1;backend_calls=0;
 if(tritonCreateDevice(NULL,NULL)!=DXGI_ERROR_UNSUPPORTED || backend_calls)return 2;
 printf("PASS environment API failure refused\n");
 environment="1";api_error=0;backend_calls=0;
 if(tritonCreateDevice(NULL,NULL)!=0 || backend_calls!=1)return 3;
 printf("PASS explicit exact1 reaches unchanged-body boundary\n");return 0;
}
'''
 c=out/'actual-entry-prefix.c';c.write_text(head+prefix+tail)
 cc='/usr/bin/clang';cmd=[cc,'-std=c11','-Wall','-Wextra','-Wno-unused-parameter','-Wno-unused-function','-fsanitize=address,undefined','-g',str(c),'-o',str(out/'entry')]
 p=subprocess.run(cmd,capture_output=True,text=True);(out/'build.log').write_text(p.stdout+p.stderr);assert p.returncode==0
 p=subprocess.run([str(out/'entry')],capture_output=True,text=True,timeout=10);(out/'run.log').write_text(p.stdout+p.stderr)
 expected=1 if a.expect_old_refusal_failure else 0;assert p.returncode==expected,(p.returncode,expected)
 mutants=[]
 if not expected:
  gate=prefix[prefix.index('    char runtime_mode[2]'):prefix.index('        return DXGI_ERROR_UNSUPPORTED;')+len('        return DXGI_ERROR_UNSUPPORTED;')]
  for name,changed in [('omitted-gate',prefix.replace(gate,'')),('wrong-admitted-value',prefix.replace("runtime_mode[0] != '1'","runtime_mode[0] != '0'"))]:
   assert changed!=prefix
   mc=out/(name+'.c');mc.write_text(head+changed+tail);exe=out/name;mcmd=cmd.copy();mcmd[mcmd.index(str(c))]=str(mc);mcmd[-1]=str(exe)
   built=subprocess.run(mcmd,capture_output=True,text=True);(out/(name+'-build.log')).write_text(built.stdout+built.stderr);assert built.returncode==0
   run=subprocess.run([str(exe)],capture_output=True,text=True,timeout=10);(out/(name+'-run.log')).write_text(run.stdout+run.stderr);assert run.returncode==1 and 'reached continuation' in run.stderr
   mutants.append({'name':name,'command':mcmd,'compiled':True,'rejected':True,'returncode':run.returncode})
 result={'result':'EXPECTED_OLD_PATH_REACHED_CONTINUATION' if expected else 'PASS_ENTRY_WORKFLOW','scope':'exact actual production CreateDevice prefix, modeled Windows environment API and inert continuation; full UMD built separately','source':{str(source):sha(source),str(Path(__file__).resolve()):sha(Path(__file__).resolve())},'source_prefix':prefix,'host_compiler':{'path':cc,'sha256':sha(Path(cc))},'command':cmd,'returncode':p.returncode,'checks':sum(x.startswith('PASS ') for x in p.stdout.splitlines()),'mutations':mutants,'artifacts':{p.name:sha(p) for p in out.iterdir() if p.is_file()}}
 (out/'result.json').write_text(json.dumps(result,indent=2)+'\n');print(json.dumps({'result':result['result'],'checks':result['checks'],'sha256':sha(out/'result.json')}))
if __name__=='__main__':main()
