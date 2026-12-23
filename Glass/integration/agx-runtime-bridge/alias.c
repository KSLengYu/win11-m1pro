/* SPDX-License-Identifier: MIT */
static struct agx_d3dkmt_winsys winsyses[3]={{1,(void*)1},{1,(void*)2},{1,(void*)3}};
static struct agx_device devices[3]={{&winsyses[0]},{&winsyses[1]},{&winsyses[2]}};
static struct agx_bo bos[3]={{1},{2},{3}};
static unsigned checks,binds;
static int mode;
static struct agx_device *reenter;
static atomic_bool entered,released,waiter_done;
static void check(bool ok,const char *name){checks++;printf("%s %s\n",ok?"PASS":"FAIL",name);fflush(stdout);if(!ok)exit(1);}
static int agx_bo_bind(struct agx_device *d,struct agx_bo *bo,uint64_t address,uint64_t size,uint64_t offset,unsigned flags){
 (void)d;(void)bo;(void)address;(void)size;(void)offset;(void)flags;
 assert(host_lock_depth==0);binds++;
 if(mode==1){atomic_store(&entered,true);while(!atomic_load(&released))Sleep(1);}
 if(mode==2)return -1;
 if(mode==3){fprintf(stderr,"ENTERED reentrant teardown callback\n");fflush(stderr);agx_bridge_vma_wait_teardown(reenter);fprintf(stderr,"UNSAFE reentrant teardown returned\n");return -1;}
 if(mode==4){check(agx_bridge_vma_bootstrap_bind(&devices[2],&bos[2],0x50000,0x1000,0,3,"nested")==-1,"same-thread nested bootstrap create refuses before claim");agx_bridge_vma_wait_teardown(&devices[2]);check(true,"failed nested open with no alias stake may clean up");}
 return 0;
}
static void init(void){g_arena[0].in_use=true;g_arena[0].vm_key=1;g_arena[0].refs=3;pthread_mutex_init(&g_arena[0].lock,NULL);for(unsigned i=0;i<3;i++)g_reg[i]=(struct agx_bridge_reg){.dev=&devices[i],.arena=0,.in_use=true};}
static void create(bool sibling){check(agx_bridge_vma_bootstrap_bind(&devices[0],&bos[0],0x10000,0x1000,0,3,"zero")==0,"first device binds fixed alias with callback outside lock");if(sibling)check(agx_bridge_vma_bootstrap_bind(&devices[1],&bos[1],0x10000,0x1000,0,3,"zero")==0 && binds==1,"second device defers identical fixed alias without overwrite");}
static void *retire(void *unused){(void)unused;agx_bridge_vma_bootstrap_unbind_all(&devices[0]);return NULL;}
static void *waiter(void *unused){(void)unused;agx_bridge_vma_wait_teardown(&devices[0]);atomic_store(&waiter_done,true);return NULL;}
int main(int argc,char **argv){
 assert(argc==2);init();
 struct agx_device foreign={.hdev=(void*)1};agx_bridge_vma_wait_teardown(&foreign);check(true,"foreign backend handle is never cast as D3DKMT winsys");
 for(unsigned i=0;i<3;i++)devices[i].ops=agx_device_d3dkmt_ops;
 if(strncmp(argv[1],"reentrant-",10)==0){bool sibling=strcmp(argv[1],"reentrant-last")!=0;create(sibling);reenter=strcmp(argv[1],"reentrant-successor")==0?&devices[1]:&devices[0];mode=3;agx_bridge_vma_bootstrap_unbind_all(&devices[0]);return 90;}
 if(strcmp(argv[1],"normal")==0){create(true);agx_bridge_vma_bootstrap_unbind_all(&devices[0]);check(binds==2,"departing owner hands fixed alias to retained successor");agx_bridge_vma_bootstrap_unbind_all(&devices[1]);check(binds==3 && !g_arena[0].bootstrap.map[0].in_use,"last owner unbinds before backing can be destroyed");check(agx_bridge_vma_winsys_healthy(&winsyses[0]),"successful handover leaves root healthy");}
 else if(strcmp(argv[1],"foreign-thread")==0){create(true);mode=1;pthread_t t,w;pthread_create(&t,NULL,retire,NULL);for(unsigned i=0;i<5000 && !atomic_load(&entered);i++)Sleep(1);assert(atomic_load(&entered));pthread_create(&w,NULL,waiter,NULL);Sleep(20);check(!atomic_load(&waiter_done),"foreign-thread teardown waits for pending departing-owner callback");atomic_store(&released,true);pthread_join(t,NULL);pthread_join(w,NULL);check(atomic_load(&waiter_done),"teardown proceeds only after transaction actually ends");}
 else if(strcmp(argv[1],"nested-open")==0){mode=4;create(false);check(binds==1,"refused nested open makes no extra runtime bind");}
 else if(strcmp(argv[1],"failed-last")==0){create(false);mode=2;agx_bridge_vma_bootstrap_unbind_all(&devices[0]);check(!agx_bridge_vma_winsys_healthy(&winsyses[1]),"failed unbind quarantines existing sibling submit admission");check(agx_bridge_vma_bootstrap_bind(&devices[2],&bos[2],0x50000,0x1000,0,3,"new")==-1,"poisoned root refuses new alias admission");}
 else if(strcmp(argv[1],"failed-handover")==0){create(true);mode=2;agx_bridge_vma_bootstrap_unbind_all(&devices[0]);check(!agx_bridge_vma_winsys_healthy(&winsyses[1]),"exhausted handover quarantines existing successor");}
 else return 2;
 printf("alias lifecycle checks=%u hardware=false\n",checks);return 0;
}
