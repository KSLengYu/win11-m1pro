/* SPDX-License-Identifier: MIT */
#include <windows.h>
#include "probe.h"
#include <string.h>
static void step(const char *s){fprintf(stderr,"op4-probe: %s\n",s);fflush(stderr);}
static int hex(char c){if(c>='0'&&c<='9')return c-'0';if(c>='a'&&c<='f')return c-'a'+10;if(c>='A'&&c<='F')return c-'A'+10;return -1;}
static int luid_arg(const char *s,struct kmt_luid *l){
    uint32_t v[2]={0};if(strlen(s)!=17||s[8]!=':')return 0;
    for(unsigned j=0;j<2;j++)for(unsigned n=0;n<8;n++){int h=hex(s[j*9+n]);if(h<0)return 0;v[j]=(v[j]<<4)|(unsigned)h;}
    l->HighPart=(int32_t)v[0];l->LowPart=v[1];return 1;
}
static int run_id_valid(const char *s){size_t n=strlen(s);if(!n||n>64)return 0;for(size_t i=0;i<n;i++)if(!((s[i]>='a'&&s[i]<='z')||(s[i]>='A'&&s[i]<='Z')||(s[i]>='0'&&s[i]<='9')||s[i]=='_'||s[i]=='-'))return 0;return 1;}
int main(int argc,char **argv){
    struct kmt_luid luid={0};struct qp_api k={0};struct qp_result r;
    if(argc==1||(argc==2&&!strcmp(argv[1],"--plan"))){puts("{\"schema\":1,\"mode\":\"plan\",\"hardware_accessed\":false,\"requires\":[\"--run\",\"--luid HIGH:LOW\",\"--run-id ID\"],\"requested_size\":65537,\"expected_allocation_size\":131072,\"gpu_commands\":0}");return 0;}
    if(argc!=6||strcmp(argv[1],"--run")||strcmp(argv[2],"--luid")||strcmp(argv[4],"--run-id")||!luid_arg(argv[3],&luid)||!run_id_valid(argv[5])){fputs("usage: op4-probe.exe --run --luid HHHHHHHH:LLLLLLLL --run-id ID\n",stderr);return 2;}
    HMODULE module=LoadLibraryExW(L"gdi32.dll",NULL,LOAD_LIBRARY_SEARCH_SYSTEM32);
    if(!module){fputs("system gdi32 unavailable\n",stderr);return 3;}
#define LOAD(n) do { FARPROC p=GetProcAddress(module,"D3DKMT" #n);if(!p){fprintf(stderr,"missing D3DKMT%s\n",#n);FreeLibrary(module);return 3;}memcpy(&k.n,&p,sizeof(p)); } while(0)
    LOAD(OpenAdapterFromLuid);LOAD(CloseAdapter);LOAD(QueryAdapterInfo);LOAD(CreateDevice);LOAD(DestroyDevice);LOAD(CreateAllocation2);LOAD(DestroyAllocation2);LOAD(Escape);
#undef LOAD
    k.progress=step;int rc=qp_run(&k,luid,&r);qp_json(stdout,&r,argv[5]);FreeLibrary(module);return rc;
}
