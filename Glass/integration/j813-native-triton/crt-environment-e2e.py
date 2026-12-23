#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Actual environment producer/consumer source with separate modeled OS/CRT views."""
import argparse, hashlib, json, pathlib, subprocess
H=pathlib.Path(__file__).resolve().parent
OLD=pathlib.Path('/path/to/worktree/AuroraSilicon/integration/j813-native-triton')
MESA=pathlib.Path('/path/to/worktree/j813-g17-windows/src/asahi/lib/agx_d3dkmt_bridge.c')
UMD=OLD.parents[1]/'umd/vendor/triton/tritonDDI.c'
CC=pathlib.Path('/opt/homebrew/opt/llvm/bin/clang').resolve()
def pin(p):
 b=pathlib.Path(p).read_bytes();return {'sha256':hashlib.sha256(b).hexdigest(),'bytes':len(b)}
def function(s,name):
 a=s.index(name+'(');a=s.rfind('\n',0,a)+1;b=s.index('{',a);depth=1;i=b+1
 while depth:
  depth+=(s[i]=='{')-(s[i]=='}');i+=1
 return s[a:i]
def setup(s,needle):
 a=s.index('    if (!'+needle+'("HONEYKRISP_RT_DEVICE"');b=s.index('return 0;',a)+len('return 0;')
 return 'static int setup(void) {\n'+s[a:b]+'\nreturn 1;\n}\n'
def main():
 ap=argparse.ArgumentParser();ap.add_argument('--out',type=pathlib.Path,required=True);a=ap.parse_args();a.out.mkdir(parents=True,exist_ok=False)
 before={str(p):pin(p) for p in [H/'native_bound.h',H/'crt-environment-e2e.py',OLD/'native_bound.h',MESA,UMD,CC]}
 helper=function((H/'native_bound.h').read_text(),'j813_set_owned_environment')
 consumer='bool '+function(MESA.read_text(),'agx_d3dkmt_bridge_enabled')
 old=setup((OLD/'native_bound.h').read_text(),'SetEnvironmentVariableA').replace('setup(void)','old_setup(void)')
 new=setup((H/'native_bound.h').read_text(),'j813_set_owned_environment')
 umd=UMD.read_text();left=umd.index('    char runtime_mode[2] = {0};');right=umd.index('        return DXGI_ERROR_UNSUPPORTED;',left)+len('        return DXGI_ERROR_UNSUPPORTED;')
 umd='static long umd_prefix(void){\n'+umd[left:right]+'\nreturn 0x1234;\n}\nstatic int umd_enabled(void){return umd_prefix()==0x1234;}\n'
 pre=r'''
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <stdbool.h>
#define MAX_PATH 260
#define DXGI_ERROR_UNSUPPORTED 0x887a0004L
typedef unsigned long DWORD;
static const char *names[]={"HONEYKRISP_RT_DEVICE","DXVK_CONFIG_FILE","DXVK_SHADER_CACHE","DXVK_NO_VR","DXVK_LOG_PATH"};
static char os_env[5][520],crt_env[5][520];
static int fault, calls;
static int index_of(const char *name){for(int i=0;i<5;i++)if(!strcmp(name,names[i]))return i;abort();}
static int SetEnvironmentVariableA(const char *n,const char *v){calls++;if(fault==1)return 0;strcpy(os_env[index_of(n)],v);return 1;}
static int model_putenv(const char *n,const char *v){calls++;if(fault==2)return 1;strcpy(crt_env[index_of(n)],v);return 0;}
static char *model_getenv(const char *n){if(fault==4)return "wrong";if(fault==5)return NULL;return crt_env[index_of(n)][0]?crt_env[index_of(n)]:NULL;}
static DWORD GetEnvironmentVariableA(const char *n,char *v,DWORD cap){
 const char *s=os_env[index_of(n)];if(fault==3)s="wrong";
 if(fault==6)return cap+1;if(fault==7)return 0;
 size_t len=strlen(s);if(len>=cap)return len+1;memcpy(v,s,len+1);return len;
}
#define _putenv_s model_putenv
#define getenv model_getenv
static struct {const char *path;} j813_modules[6]={{0},{0},{0},{0},{0},{"C:\\owned\\dxvk.conf"}};
static const char *j813_output="C:\\owned\\capture\\output";
static void reset(int f){memset(os_env,0,sizeof os_env);memset(crt_env,0,sizeof crt_env);fault=f;calls=0;}
static int checks;
#define CHECK(x) do{checks++;if(!(x)){fprintf(stderr,"FAIL line=%d check=%d\n",__LINE__,checks);return 1;}}while(0)
'''
 tail=r'''
int main(void){
 reset(0);CHECK(old_setup()==1&&umd_enabled()==1&&agx_d3dkmt_bridge_enabled()==0);
 reset(0);CHECK(setup()==1&&umd_enabled()==1&&agx_d3dkmt_bridge_enabled()==1);
 for(int i=0;i<5;i++)CHECK(os_env[i][0]&&!strcmp(os_env[i],crt_env[i]));
 for(int f=1;f<=7;f++){reset(f);CHECK(setup()==0);}
 reset(0);char oversized[521];memset(oversized,'x',520);oversized[520]=0;
 CHECK(j813_set_owned_environment(names[0],oversized)==0&&calls==0);
 printf("PASS checks=%d old_split_reproduced=1 windows_effects=modeled\n",checks);return 0;
}
'''
 source=pre+'\nstatic int '+helper+'\n'+consumer+'\n'+umd+old+new+tail
 # The helper extractor starts at the declaration's function name.
 (a.out/'actual-source.c').write_text(source)
 commands=[]
 def run(name,cmd):
  r=subprocess.run(list(map(str,cmd)),capture_output=True,text=True);(a.out/(name+'.stdout')).write_text(r.stdout);(a.out/(name+'.stderr')).write_text(r.stderr);commands.append({'name':name,'argv':list(map(str,cmd)),'returncode':r.returncode});return r
 r=run('compile',[CC,'-std=c11','-Wall','-Wextra','-Werror','-fsanitize=address,undefined',a.out/'actual-source.c','-o',a.out/'actual-source']);assert r.returncode==0,r.stderr
 r=run('replay',[a.out/'actual-source']);assert r.returncode==0,r.stderr
 assert before=={p:pin(p) for p in before},'inputs changed'
 result={'result':'PASS','checks':15,'actual_source':True,'Windows_effects':'modeled independent OS/CRT views; no Windows/GPU execution','old_split_reproduced':True,'source_files':before,'commands':commands,'stdout':r.stdout,'artifacts':{p.name:pin(p) for p in a.out.iterdir() if p.is_file()}}
 (a.out/'result.json').write_text(json.dumps(result,indent=2)+'\n');print(json.dumps({'result':'PASS','checks':15}))
if __name__=='__main__':main()
