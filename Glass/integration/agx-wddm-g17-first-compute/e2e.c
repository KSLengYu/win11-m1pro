/* SPDX-License-Identifier: MIT */
/* Actual boot/job/compute/mapper cores; miniport routing mirrored by km_*.
 * Firmware assumption: a common USC/UMA owner is sufficient for cold queue12.
 * Model dispatch is a programmed fill/copy effect, not shader execution. */
#define AGXW_G17_COLD_MODEL 1
#define main render_first_regression_main
#include "../agx-wddm-g17-compute-km/e2e.c"
#undef main

static void artifact(const char *name, const void *data, size_t bytes)
{
    char path[1200];
    snprintf(path, sizeof(path), "%s/%s/%s", out_dir, kb.name, name);
    FILE *f = fopen(path, "wb");
    check(f != NULL, "artifact %s opened", name);
    if (f) { check(fwrite(data, 1, bytes, f) == bytes, "artifact %s complete", name); fclose(f); }
}
static void owner_evidence(const char *label)
{
    char name[100];
    const struct agxw_g17_job_object *objects[64];
    uint32_t n = agxw_g17_job_collect_objects(job, objects, 64);
    uint64_t rows[64][4] = {{0}};
    for (uint32_t i = 0; i < n; i++) {
        rows[i][0] = objects[i]->va; rows[i][1] = objects[i]->bytes;
        rows[i][2] = objects[i]->memory.physical; rows[i][3] = objects[i]->guards;
    }
    snprintf(name,sizeof(name),"%s-inventory.bin",label); artifact(name,rows,n*sizeof(rows[0]));
    snprintf(name,sizeof(name),"%s-graph.bin",label); artifact(name,job->graph.cpu,(size_t)job->graph.bytes);
    snprintf(name,sizeof(name),"%s-trace.bin",label); artifact(name,&job->trace,sizeof(job->trace));
    snprintf(name,sizeof(name),"%s-compute.bin",label); artifact(name,job->compute_descriptor.cpu,(size_t)job->compute_descriptor.bytes);
    const struct agxw_g17_job_memory *kernel[11]={&job->graph,&job->signals,&job->queues,&job->job_list,&job->entries[0],&job->entries[1],&job->compute_descriptor,&job->compute_entry,&job->compute_signals,&job->compute_graph,&job->compute_list};
    for(unsigned i=0;i<11;i++)if(kernel[i]->cpu){snprintf(name,sizeof(name),"%s-kernel-%u.bin",label,i);artifact(name,kernel[i]->cpu,(size_t)kernel[i]->bytes);}
    uint8_t hashes[64][32];for(uint32_t i=0;i<n;i++)agxw_g17_sha256(objects[i]->memory.cpu,(size_t)objects[i]->bytes,hashes[i]);
    snprintf(name,sizeof(name),"%s-user-object-sha256.bin",label);artifact(name,hashes,n*32u);
    uint8_t slots[48];xread(0,X_PB_TABLE,slots,16);xread(0,X_UMA_TABLE+32,slots+16,32);
    snprintf(name,sizeof(name),"%s-allocator-slots.bin",label);artifact(name,slots,sizeof(slots));
    snprintf(name,sizeof(name),"%s-allocations.bin",label);artifact(name,jm.log,jm.recorded*sizeof(jm.log[0]));
}
static void cold_start(const char *name, struct jknobs knobs, uint8_t *cmd, uint32_t *n)
{
    boot_begin(name, knobs);
    const uint64_t base = one_dispatch(0, P_FILL, BARRIER_STRONG);
    effect(P_FILL, 0, FILL_VA, 0, PAGE, 0x11223344u);
    *n = compute_cmd(cmd, base, base+48u, 128u, 0xffffu, 0xffffu);
    jm.compute_base=base; jm.compute_end=base+48u;
    jm.record=1; jm.recorded=0;
}
static void cold_sequence(void)
{
    uint8_t cmd[CMD_MAX]; uint32_t n;
    begin("FC01_cold_compute_retirement");
    cold_start("cold-mixed", (struct jknobs){0}, cmd, &n);
    artifact("first-command.bin",cmd,n); artifact("first-stream.bin",stream_cpu,48);
    compute_ok("cold fill",cmd,n,1,STREAM_VA,STREAM_VA+48u);
    uint32_t v=0; int all=1;
    for(uint32_t i=0;i<PAGE;i+=4){memcpy(&v,fill_cpu+i,4);all &= v==0x11223344u;}
    check(all && job->generation==0 && job->generation_count==0 && jm.doorbells==0 &&
          job->common_ready && !job->graphics_ready && !job->signals.cpu && !job->queues.cpu &&
          job->compute_generation==1 && agxw_g17_job_handoff_ready(job),
          "real cold fill retires with zero render generations/doorbells and compute-only handoff proof");
    owner_evidence("cold-retired"); artifact("fill.bin",fill_cpu,PAGE);
    end("common owner and queue12, genuine compute retirement, no graphics generation");
    begin("FC20_complete_census");
    const struct agxw_g17_job_object *list[64];
    uint32_t count=agxw_g17_job_collect_objects(job,list,64);
    check(count==22 && agxw_g17_job_collect_objects(job,list,count-1)==0,"cold census22 and capacity refusal");
    job->target.va=UINT64_C(0x1000700000);
    check(agxw_g17_job_collect_objects(job,list,64)==0,"undeclared graphics object cannot disappear from census");job->target.va=0;
    job->compute.mapped=0;
    check(agxw_g17_job_collect_objects(job,list,64)==0,"unmapped mandatory object refuses whole census");
    job->compute.mapped=1;
    uint64_t saved=job->compute.bytes;job->compute.bytes=UINT64_C(0x100000000);
    check(agxw_g17_job_collect_objects(job,list,64)==0,"oversized mandatory object refuses whole census");job->compute.bytes=saved;
    end("complete-or-zero inventory, never silently truncated");
    begin("FC02_compute_real_render_compute");
    uint8_t usc[0x8000], uma[32];
    /* Controlled model counter movement: lazy construction must preserve it. */
    jm.cold_usc_units=0x25ff; jm.cold_uma_cursor=1;
    kput32(X_JOB_HIGH+0x1c024,jm.cold_usc_units);kput64(X_UMA_TABLE+40,(UINT64_C(0x2600)<<32)|1u);
    memcpy(usc,job->graph.cpu+0x1c000,sizeof(usc));xread(0,X_UMA_TABLE+32,uma,32);
    uint64_t storage=job->compute.va;uint32_t outer=job->outer_head;
    uint8_t render[CMD_MAX]; uint32_t rn=render_cmd(render,0);
    check(agxw_g17_job_prepare_graphics(job,render+CMD_HEADER,rn-CMD_HEADER)==0,"lazy graphics preparation and real install acknowledge");
    uint8_t after_uma[32];xread(0,X_UMA_TABLE+32,after_uma,32);
    check(job->generation==0 && job->graphics_ready && job->compute.va==storage &&
          job->outer_head==(outer+2u)%256u && !memcmp(usc,job->graph.cpu+0x1c000,sizeof(usc)) &&
          !memcmp(uma,after_uma,32),"lazy graphics preserves USC/UMA/storage and uses real outer head");
    /* Return to the existing draw model's initial allocator state after the preservation assertion. */
    kput32(X_JOB_HIGH+0x1c024,0x2600);kput64(X_UMA_TABLE+40,UINT64_C(0x2600)<<32);
    jm.cold_usc_units=jm.cold_uma_cursor=0;
    render_ok("first real triangle256",0,2);
    compute_ok("after real render",cmd,n,3,STREAM_VA,STREAM_VA+48u);
    check(job->generation==1 && job->compute_generation==2 && !kb.lost,"compute-render-compute generations1/2");
    owner_evidence("mixed-retired");artifact("render.rgba",jm.pixels,AGXW_G17_TRIANGLE_BYTES);
    end("real256 draw retained;64 case separately requires exact requested-shape model");
    begin("FC19_cold_mixed_ring_wrap");
    uint32_t next_fence=4;kb.persist_generations=1;
    for(uint32_t gen=2;gen<=700;gen++){
        render_ok("cold mixed ring render",0,next_fence++);
        if(gen%3!=0 && job->compute_generation<467)
            compute_ok("cold mixed ring compute",cmd,n,next_fence++,STREAM_VA,STREAM_VA+48);
        if(gen==64 || gen==427 || gen==699){
            uint8_t saved_ring[sizeof(job->generations)];memcpy(saved_ring,job->generations,sizeof(saved_ring));
            uint32_t oh=job->outer_head;uint8_t bad[CMD_MAX];memcpy(bad,cmd,n);bad[CMD_HEADER+0x10]=0;
            check(agxw_g17_job_submit_compute(job,bad+CMD_HEADER,n-CMD_HEADER,next_fence)!=0 &&
                  job->outer_head==oh && !memcmp(saved_ring,job->generations,sizeof(saved_ring)),
                  "refusal at mixed wrap%u preserves outer and graphics record bytes",gen);
        }
    }
    check(job->generation==700 && job->compute_generation==467 && job->generation_count==64 &&
          agxw_g17_job_generation_record(job,636)==NULL && agxw_g17_job_generation_record(job,700)!=NULL,
          "cold owner survives700 graphics/467 computes, all bounded rings wrap");
    artifact("mixed-generations.bin",job->generations,sizeof(job->generations));
    end("700 graphics/467 computes; every modeled output/fence and three boundary refusals checked");
    boot_end();
}
static int open_cold_direct(uint8_t *cmd,uint32_t n)
{
    struct agxw_g17_job_vm vm={&dev_mapper,X_CTX,kb.ttb0,kb.ttb1};
    if ((ld64(m.ttbs,X_CTX*16)&1u)==0u)
        (void)agxw_g17_boot_publish_context(boot,X_CTX,kb.ttb0,kb.ttb1);
    return agxw_g17_job_open_compute(job,boot,&job_ops,jm.gfx,&vm,cmd+CMD_HEADER,n-CMD_HEADER);
}
static int map_target, map_fired;
static int32_t fail_mapping(void *c,const struct agxw_kernel_uat_page *p,uint32_t off,uint64_t v)
{
    if(!map_fired && v && map_target==(int)(job->trace.user_mappings+job->trace.kernel_mappings+1u)){
        map_fired=1;return -1;
    }
    return uat_write(c,p,off,v);
}
static void failures_before_publication(void)
{
    uint8_t cmd[CMD_MAX];uint32_t n;char name[64];
    begin("FC04_FC05_cold_refusals");
    for(int mode=0;mode<8;mode++){
        snprintf(name,sizeof(name),"cold-refusal-%d",mode);cold_start(name,(struct jknobs){0},cmd,&n);
        if(mode==0)cmd[CMD_HEADER+0x08]=1; /* unaligned actual stream */
        if(mode==1)cmd[CMD_HEADER+0x10]=0; /* reversed/truncated stream */
        if(mode==2)st32(stream_cpu,0,0x20000000); /* link */
        if(mode==3)st32(stream_cpu,0,0x80000000); /* unknown block */
        if(mode==4)st32(stream_cpu,44,0); /* missing terminator */
        if(mode==5)jm.k.read_fail=1;
        if(mode==6)n=CMD_HEADER+15;
        if(mode==7)st32(stream_cpu,12,0); /* indirect launch shape */
        int r=open_cold_direct(cmd,n);
        check(r!=0 && job->trace.allocations==0 && !job->published && jm.doorbells==0 && jm.compute_doorbells==0,
              "cold malformed input%d refuses before allocation/publication (%d)",mode,r);
        artifact("refused-command.bin",cmd,n);artifact("refused-stream.bin",stream_cpu,48);boot_end();
    }
    end("payload and actual mapped words rejected before owner construction");
    begin("FC06_FC07_allocation_mapping_sweeps");
    uint32_t allocs=0,maps=0;
    cold_start("cold-plan",(struct jknobs){0},cmd,&n);int base=jm.allocations;
    check(open_cold_direct(cmd,n)==0,"plan common owner opens");
    check(agxw_g17_job_submit_compute(job,cmd+CMD_HEADER,n-CMD_HEADER,1)==0,"plan queue12 install publishes");
    allocs=(uint32_t)(jm.allocations-base);maps=job->trace.user_mappings+job->trace.kernel_mappings;
    artifact("allocation-plan.bin",jm.log,jm.recorded*sizeof(jm.log[0]));boot_end();
    for(uint32_t i=1;i<=allocs;i++){
        snprintf(name,sizeof(name),"cold-alloc-%u",i);cold_start(name,(struct jknobs){0},cmd,&n);
        jm.k.alloc_fail_at=jm.allocations+(int)i;
        int r=open_cold_direct(cmd,n);if(!r)r=agxw_g17_job_submit_compute(job,cmd+CMD_HEADER,n-CMD_HEADER,1);
        check(r!=0 && jm.compute_doorbells==0 && jm.doorbells==0 && job->generation==0 && job->compute_generation==0,
              "cold allocation%u/%u refuses without queue publication or success generation",i,allocs);
        boot_end();
    }
    for(uint32_t i=1;i<=maps;i++){
        snprintf(name,sizeof(name),"cold-map-%u",i);cold_start(name,(struct jknobs){0},cmd,&n);
        map_target=(int)i;map_fired=0;boot->mapper.ops.write64=fail_mapping;dev_mapper.ops.write64=fail_mapping;
        int r=open_cold_direct(cmd,n);if(!r)r=agxw_g17_job_submit_compute(job,cmd+CMD_HEADER,n-CMD_HEADER,1);
        check(map_fired && r!=0 && jm.compute_doorbells==0 && jm.doorbells==0 && job->compute_generation==0,
              "cold map transaction%u/%u write callback fails, no queue publication",i,maps);
        boot_end();
    }
    end("every actual allocation and map transaction failure injected at production callback");
}
static void owner_and_vm_guards(void)
{
    uint8_t cmd[CMD_MAX];uint32_t n;
    begin("FC08_FC09_owner_vm");cold_start("cold-owner-vm",(struct jknobs){0},cmd,&n);
    compute_ok("owner A",cmd,n,1,STREAM_VA,STREAM_VA+48);
    struct agxw_g17_job_vm vm={&dev_mapper,X_CTX,kb.ttb0,kb.ttb1};
    int before=jm.allocations;
    check(agxw_g17_job_open_compute(job2,boot,&job_ops,jm.gfx,&vm,cmd+CMD_HEADER,n-CMD_HEADER)==AGXW_G17_JOB_ERR_BUSY && jm.allocations==before,
          "second fixed common owner refused before allocation");
    uint64_t t=ld64(m.ttbs,X_CTX*16);st64(m.ttbs,X_CTX*16,t^UINT64_C(0x4000));
    check(agxw_g17_job_submit_compute(job,cmd+CMD_HEADER,n-CMD_HEADER,2)==AGXW_G17_JOB_ERR_STATE && job->compute_generation==1,
          "changed TTBAT refuses dispatch before queue write");st64(m.ttbs,X_CTX*16,t);
    compute_ok("owner after refusal",cmd,n,2,STREAM_VA,STREAM_VA+48);
    boot_end();end("single-owner and exact VM identity preserved");
}
static void completion_guards(void)
{
    uint8_t cmd[CMD_MAX];uint32_t n;char name[64];
    begin("FC10_FC11_complete_retirement");
    for(int mode=0;mode<9;mode++){
        snprintf(name,sizeof(name),"cold-completion-%d",mode);cold_start(name,(struct jknobs){0},cmd,&n);
        compute_ok("completion baseline",cmd,n,1,STREAM_VA,STREAM_VA+48);
        uint64_t at=0,old=0;int wide=0;
        if(mode==0){at=AGXW_G17_COMPUTE_GRAPH+AGXW_G17_COMPUTE_POINTERS;old=k32(at);kput32(at,old+1);}
        if(mode==1){at=AGXW_G17_COMPUTE_GRAPH+AGXW_G17_COMPUTE_POINTERS+0x30;old=k32(at);kput32(at,old+1);}
        if(mode==2){at=AGXW_G17_COMPUTE_GRAPH+AGXW_G17_COMPUTE_POINTERS+0x40;old=k32(at);kput32(at,old+1);}
        if(mode==3){at=AGXW_G17_COMPUTE_SIGNALS+0x40;old=k32(at);kput32(at,0);}
        if(mode==4){at=AGXW_G17_COMPUTE_SCHEDULER+0xc;old=k32(at);kput32(at,0);}
        if(mode==5){at=AGXW_G17_COMPUTE_SCHEDULER+0x94;old=k32(at);kput32(at,1);}
        if(mode==6){at=AGXW_G17_COMPUTE_LIST;old=k64(at);wide=1;kput64(at,AGXW_G17_COMPUTE_SCHEDULER);}
        if(mode==7){old=boot->signalled[0];boot->signalled[0]&=~(UINT64_C(1)<<12);}
        if(mode==8){old=ld64(jm.gfx,0xd97e0+12u*8);gfx_put64(0xd97e0+12u*8,old+8);}
        check(!agxw_g17_job_handoff_ready(job),"completion condition%d independently prevents handoff",mode);
        if(at){if(wide)kput64(at,old);else kput32(at,(uint32_t)old);}else if(mode==7)boot->signalled[0]=old;else gfx_put64(0xd97e0+12u*8,old);
        check(agxw_g17_job_handoff_ready(job),"completion condition%d repaired restores retirement",mode);boot_end();
    }
    end("all queue12 counters, scheduler,list,stamp,event,registration independently required");
}
static void compute_only_handoff(void)
{
    uint8_t cmd[CMD_MAX];uint32_t n;
    begin("FC15_FC16_compute_only_handoff");cold_start("cold-handoff",(struct jknobs){0},cmd,&n);
    compute_ok("A cold",cmd,n,1,STREAM_VA,STREAM_VA+48);
    memset(job->compute.memory.cpu,0x5a,(size_t)job->compute.bytes);
    uint64_t b0,b1;check(device_vm_on(&dev_mapper_b,&b0,&b1,0,0)==0,"B client VM exists");
    struct agxw_g17_job_vm b={&dev_mapper_b,X_CTX,b0,b1};
    check(agxw_g17_job_scrub(job)==AGXW_G17_JOB_ERR_STATE,"published old VM refuses scrub");
    check(agxw_g17_boot_redirect_context(boot,X_CTX,kb.ttb1,kb.ttb1)==0,"old VM redirected before scrub");
    check(agxw_g17_job_rebind(job,&b)==AGXW_G17_JOB_ERR_STATE,"unscrubbed common owner refuses B");
    job->compute.mapped=0;
    check(agxw_g17_job_scrub(job)==AGXW_G17_JOB_ERR_STATE,"missing common mapping refuses scrub");job->compute.mapped=1;
    check(agxw_g17_job_scrub(job)==0 && job->scrubbed && job->generation==0 && agxw_g17_job_handoff_ready(job),
          "compute-only scrub restores common allocator and genuine queue12 retirement");
    int zero=1;for(uint64_t i=0;i<job->compute.bytes;i++)zero &= job->compute.memory.cpu[i]==0;
    check(zero && job->compute_command.control_stream_base==0,"old client scratch and saved command removed");
    check(agxw_g17_boot_replace_context(boot,X_CTX,b0,b1)==0 && agxw_g17_job_rebind(job,&b)==0 && !job->scrubbed,
          "same-slot B rebind consumes scrub, maps exact retained pages");
    /* map_client helper uses dev_mapper; swap only its host handle while constructing B clients. */
    struct agxw_kernel_uat_mapper a=dev_mapper;dev_mapper=dev_mapper_b;
    check(map_client(STREAM_VA,1,0,&stream_cpu)==0 && map_client(FILL_VA,1,1,&fill_cpu)==0,"B distinct stream/output mappings");
    dev_mapper_b=dev_mapper;dev_mapper=a;kb.ttb0=b0;kb.ttb1=b1;
    one_dispatch(0,P_FILL,BARRIER_STRONG);compute_ok("B cold owner",cmd,n,2,STREAM_VA,STREAM_VA+48);
    check(job->generation==0 && job->compute_generation==2 && job->handoffs==1,"B compute runs without any graphics generation");
    owner_evidence("handoff-B");artifact("B-fill.bin",fill_cpu,PAGE);boot_end();end("compute-only destroy/scrub/rebind/compute, no prior client scratch");
}
static void cold_faults(void)
{
    uint8_t cmd[CMD_MAX],rcmd[CMD_MAX];uint32_t n;char name[64];
    begin("FC12_FC13_FC14_cold_lost");
    for(int mode=0;mode<5;mode++){
        snprintf(name,sizeof(name),"cold-lost-%d",mode);cold_start(name,(struct jknobs){.compute_install_never=mode==0,.compute_never=mode!=0,.compute_recovery=mode==1},cmd,&n);
        check(km_submit(cmd,n,1)==KM_SUCCESS,"cold install accepted for loss case%d",mode);
        if(mode<2){int e=km_run(20000);check(e<0&&kb.lost&&job->faulted&&job->compute_generation==0,"cold timeout/recovery terminal%d",mode);}
        else{
            while(job->inflight_phase==AGXW_G17_JOB_PHASE_COMPUTE_INSTALL){km_poll();agxw_g17_boot_sleep(boot,1000);e2e_clock+=POLL_TICKS;}
            uint32_t rn=render_cmd(rcmd,0);check(km_submit(rcmd,rn,2)==0&&km_submit(cmd,n,3)==0,"cold fault queued render+compute");
            int d=jm.doorbells,cd=jm.compute_doorbells;km_timeout(0);km_timeout(1);
            fw_compute_complete();
            if(mode==3)(void)km_wait_idle(1000);
            else km_poll();
            check(kb.lost && !kb.pcount && jm.doorbells==d && jm.compute_doorbells==cd && job->compute_generation==0,
                  "cold reset/late completion%d cannot resurrect or publish queued work",mode);
        }
        check(!agxw_g17_job_handoff_ready(job)&&km_submit(cmd,n,4)==KM_HARDWARE_ERROR,"lost owner never handed off or resubmitted");boot_end();
    }
    end("terminal install/dispatch failure, TDR and destroy wait reject late completion");
}
static void lazy_failures(void)
{
    uint8_t cmd[CMD_MAX],render[CMD_MAX];uint32_t n;char name[64];
    begin("FC17_FC18_lazy_graphics_failures");
    for(int i=1;i<=18;i++){
        snprintf(name,sizeof(name),"lazy-alloc-%d",i);cold_start(name,(struct jknobs){0},cmd,&n);
        compute_ok("lazy baseline",cmd,n,1,STREAM_VA,STREAM_VA+48);
        uint8_t usc[0x8000];memcpy(usc,job->graph.cpu+0x1c000,sizeof(usc));int d=jm.doorbells;
        jm.k.alloc_fail_at=jm.allocations+i;uint32_t rn=render_cmd(render,0);
        int s=agxw_g17_job_prepare_graphics(job,render+CMD_HEADER,rn-CMD_HEADER);
        check(s!=0&&job->faulted&&jm.doorbells==d&&job->generation==0&& !memcmp(usc,job->graph.cpu+0x1c000,sizeof(usc)),
              "lazy allocation%d retains common owner bytes and terminally refuses before graphics doorbell",i);boot_end();
    }
    cold_start("lazy-install-timeout",(struct jknobs){0},cmd,&n);compute_ok("lazy install baseline",cmd,n,1,STREAM_VA,STREAM_VA+48);
    jm.k.install_never=1;uint32_t rn=render_cmd(render,0);int s=agxw_g17_job_prepare_graphics(job,render+CMD_HEADER,rn-CMD_HEADER);
    check(s==AGXW_G17_JOB_ERR_TIMEOUT&&job->faulted&&job->generation==0&&jm.doorbells==1,"lazy graphics publication timeout terminal");boot_end();
    end("all18 lazy allocations plus post-publication timeout, no common allocator reset");
}
static void install_ack_guards(void)
{
    uint8_t cmd[CMD_MAX];uint32_t n;char name[64];
    begin("FC10_install_ack_all_conditions");
    for(int mode=0;mode<11;mode++){
        snprintf(name,sizeof(name),"cold-install-ack-%d",mode);cold_start(name,(struct jknobs){.compute_install_never=1},cmd,&n);
        check(km_submit(cmd,n,1)==0,"cold install submitted%d",mode);fw_compute_install_complete();
        uint64_t at=0,old=0;int gfx=0,wide=0;
        if(mode<5){at=0xdb430+12u*0x28u+(uint64_t)mode*8;old=ld64(jm.gfx,(size_t)at);gfx=1;gfx_put64((size_t)at,old^1u);}
        else if(mode==5){at=0xd97e0+12u*8;old=ld64(jm.gfx,(size_t)at);gfx=1;gfx_put64((size_t)at,old+8);}
        else if(mode<9){const uint32_t off[3]={0,0x30,0x40};at=AGXW_G17_COMPUTE_GRAPH+AGXW_G17_COMPUTE_POINTERS+off[mode-6];old=k32(at);kput32(at,(uint32_t)old+1);}
        else if(mode==9){at=AGXW_G17_COMPUTE_GRAPH+AGXW_G17_COMPUTE_CONTROL;old=k32(at);kput32(at,0);}
        else{at=AGXW_G17_COMPUTE_GRAPH+AGXW_G17_COMPUTE_CONTROL+0x12;old=k64(at);wide=1;kput64(at,0);}
        int e=km_poll();
        check(e==0 && job->inflight_phase==AGXW_G17_JOB_PHASE_COMPUTE_INSTALL && jm.compute_doorbells==1 && !kb.nreported,
              "incomplete install condition%d prevents dispatch and fence success",mode);
        if(gfx)gfx_put64((size_t)at,old);else if(wide)kput64(at,old);else kput32(at,(uint32_t)old);
        check(km_run(20000)==0&&job->compute_generation==1&&kb.nreported==1,"repaired authentic install%d permits genuine dispatch",mode);
        boot_end();
    }
    end("five registration words,scheduler,three counters,control and event mask required before dispatch");
}
static void cold_real64(void)
{
    uint8_t cmd[CMD_MAX],render[CMD_MAX];uint32_t n;
    begin("FC02_64_FC21_profile_shape");cold_start("cold-real64",(struct jknobs){0},cmd,&n);
    compute_ok("cold before64",cmd,n,1,STREAM_VA,STREAM_VA+48);
    uint32_t rn=render_cmd(render,16); /* existing TIB8 unsupported profile */
    int a=jm.allocations,d=jm.doorbells;
    check(agxw_g17_job_prepare_graphics(job,render+CMD_HEADER,rn-CMD_HEADER)!=0 && jm.allocations==a && jm.doorbells==d && !job->faulted,
          "first real render unsupported TIB refused before extending owner");
    rn=render_cmd(render,0);struct agxw_g17_uapi_cmd_render *r=(void *)(render+CMD_HEADER);
    r->base.width_px=r->base.height_px=64;jm.model_dimension=64;
    check(km_submit(render,rn,2)==0 && km_run(20000)==0 && job->parameters.width==64 && job->parameters.height==64 && job->generation==1 && !m.violations,
          "actual64x64 request builds64 descriptors and retires after cold compute (modeled firmware output)");
    compute_ok("compute after64",cmd,n,3,STREAM_VA,STREAM_VA+48);
    rn=render_cmd(render,0);((struct agxw_g17_uapi_cmd_render *)(render+CMD_HEADER))->base.width_px=0; a=jm.allocations;d=jm.doorbells;
    check(agxw_g17_job_submit(job,render+CMD_HEADER,rn-CMD_HEADER,4,NULL)==AGXW_G17_JOB_ERR_TRANSLATE && jm.allocations==a && jm.doorbells==d,
          "retained64 owner refuses malformed zero-width command without mutation");
    owner_evidence("real64");artifact("requested64-command.bin",&job->parameters,sizeof(job->parameters));boot_end();
    end("independent64 and256 workload coverage; profile refusal unchanged; resize covered by target-lifecycle E2E");
}
static void lazy_mapping_failures(void)
{
    uint8_t cmd[CMD_MAX],render[CMD_MAX];uint32_t n;char name[64];
    begin("FC17_lazy_mapping_sweep");
    cold_start("lazy-map-plan",(struct jknobs){0},cmd,&n);compute_ok("lazy map plan",cmd,n,1,STREAM_VA,STREAM_VA+48);
    uint32_t base=job->trace.user_mappings+job->trace.kernel_mappings,rn=render_cmd(render,0);
    check(agxw_g17_job_prepare_graphics(job,render+CMD_HEADER,rn-CMD_HEADER)==0,"lazy map plan installs");
    uint32_t maps=job->trace.user_mappings+job->trace.kernel_mappings-base;boot_end();
    for(uint32_t i=1;i<=maps;i++){
        snprintf(name,sizeof(name),"lazy-map-%u",i);cold_start(name,(struct jknobs){0},cmd,&n);compute_ok("lazy map baseline",cmd,n,1,STREAM_VA,STREAM_VA+48);
        map_target=(int)(job->trace.user_mappings+job->trace.kernel_mappings+i);map_fired=0;
        boot->mapper.ops.write64=fail_mapping;dev_mapper.ops.write64=fail_mapping;
        uint8_t usc[0x8000];memcpy(usc,job->graph.cpu+0x1c000,sizeof(usc));
        int e=agxw_g17_job_prepare_graphics(job,render+CMD_HEADER,rn-CMD_HEADER);
        check(map_fired&&e!=0&&job->faulted&&jm.doorbells==0&&!memcmp(usc,job->graph.cpu+0x1c000,sizeof(usc)),
              "lazy map%u/%u fails in actual mapper, retains USC and faults before graphics publication",i,maps);boot_end();
    }
    end("every graphics extension mapping transaction, retained common owner never reset");
}
#ifndef AGXW_G17_COLD_ENTRY
#define AGXW_G17_COLD_ENTRY main
#endif
int AGXW_G17_COLD_ENTRY(int argc,char **argv)
{
    if(argc<2)return 2;out_dir=argv[1];setvbuf(stdout,NULL,_IOLBF,0);
    job=calloc(1,sizeof(*job));job2=calloc(1,sizeof(*job2));boot=calloc(1,sizeof(*boot));
    jm.gfx=calloc(1,0x134000);jm.gfx_shadow=calloc(1,0x134000);
    size_t bs=0,rs=0;uint8_t *bd=argc>2?slurp(argv[2],&bs):NULL;
    if(!bd)bd=synthetic_bundle(&bs);
    uint8_t *rgba=argc>3?slurp(argv[3],&rs):NULL;if(!rgba||rs!=AGXW_G17_TRIANGLE_BYTES)rgba=synthetic_pixels();
    if(agxw_g17_bundle_parse(bd,bs,&bundle)!=0)return 2;
    agxw_g17_sha256(bd,bs,expectation.bundle_sha256);agxw_g17_sha256(rgba,AGXW_G17_TRIANGLE_BYTES,expectation.output_sha256);
    jm.pixels=rgba;jm.bundle=&bundle;
    for(uint32_t i=0;i<bundle.page_count;i++){uint64_t va;const uint8_t *data;if(agxw_g17_bundle_page(&bundle,i,&va,NULL,&data)==0&&va==UINT64_C(0x1000068000))jm.captured_deflake=data;}
    char path[1200];snprintf(path,sizeof(path),"%s/cases.txt",out_dir);cases_file=fopen(path,"w");
    cold_sequence();
    failures_before_publication();
    owner_and_vm_guards();
    completion_guards();
    compute_only_handoff();
    cold_faults();
    lazy_failures();
    install_ack_guards();
    cold_real64();
    lazy_mapping_failures();
    fclose(cases_file);printf("RESULT %s %d checks %d failures\n",failures?"FAIL":"PASS",checks,failures);
    return failures?1:0;
}
