/* SPDX-License-Identifier: MIT */
/* Runs the pinned Linux centauri_j813_port_cycle (the sequence that moved
 * J813 N1 from ROM stage 4 to stage 1 on hardware) and cen_pcie_cycle on
 * identical register models, then requires the same ordered hardware writes:
 * every PORT, PHY and GPIO write, plus root 0x80/0x8bc and Control PM_CTRL.
 * Endpoint BAR/command and bridge-window restores are compared separately
 * by effect, because Linux restores saved state and the core reassigns. */
#include "CentauriPcieCore.h"
#include "centauri-pcie-model.h"
#include "linux-shim/centauri.h"
#include <stdarg.h>
#define MAX_WRITES 8192
struct write {unsigned space,function,width;uint32_t offset,value;};
struct trace {struct write w[MAX_WRITES];unsigned n,recording;};
static struct model *current;
static struct trace *recording;
static char logbuf[4096];
static size_t loglen;
static void record(struct model *m,unsigned s,unsigned f,uint32_t off,unsigned width,uint32_t v) {
    (void)m;
    if(!recording || !recording->recording)return;
    CHECK(recording->n<MAX_WRITES);
    recording->w[recording->n++]=(struct write){s,f,width,off,v};
}
/* Kernel shim backed by the current model. */
static uintptr_t token(u64 address,size_t size) {
    if(address==0x488028000ULL && size==0x4000)return (uintptr_t)M_PORT<<28;
    if(address==0x48f010000ULL && size==0x1000)return (uintptr_t)M_PHY<<28;
    if(address==0x39a000300ULL && size==4)return (uintptr_t)M_PAD<<28;
    CHECK(!"unexpected ioremap");return 0;
}
void __iomem *ioremap(u64 address,size_t size){return (void *)token(address,size);}
void iounmap(void __iomem *address){(void)address;}
u32 readl(const void __iomem *address) {
    uintptr_t u=(uintptr_t)address;return model_read(current,(unsigned)(u>>28),0,(uint32_t)(u&0x0fffffff),4);
}
void writel(u32 value,void __iomem *address) {
    uintptr_t u=(uintptr_t)address;CHECK(!model_write(current,(unsigned)(u>>28),0,(uint32_t)(u&0x0fffffff),4,value));
}
void udelay(unsigned long us){current->now+=us;}
void msleep(unsigned int ms){current->now+=(u64)ms*1000;}
void usleep_range(unsigned long min,unsigned long max){(void)max;current->now+=min;}
u64 shim_now(void){return current->now;}
bool of_machine_is_compatible(const char *compatible){return !strcmp(compatible,"apple,j813");}
int pci_read_config_dword(const struct pci_dev *dev,int where,u32 *value) {
    *value=model_read(current,M_ECAM,dev->fn,(uint32_t)where,4);return 0;
}
int pci_write_config_dword(const struct pci_dev *dev,int where,u32 value) {
    return model_write(current,M_ECAM,dev->fn,(uint32_t)where,4,value);
}
int pci_write_config_word(const struct pci_dev *dev,int where,u16 value) {
    return model_write(current,M_ECAM,dev->fn,(uint32_t)where,2,value);
}
int pci_find_capability(struct pci_dev *dev,int capability) {
    unsigned next=model_read(current,M_ECAM,dev->fn,0x34,4)&255,guard=0;
    while(next && guard++<48) {
        uint32_t v=model_read(current,M_ECAM,dev->fn,next,4);
        if((int)(v&255)==capability)return (int)next;
        next=(v>>8)&255;
    }
    return 0;
}
int pcie_capability_read_word(struct pci_dev *dev,int position,u16 *value) {
    int cap=pci_find_capability(dev,0x10);CHECK(cap);
    *value=(u16)model_read(current,M_ECAM,dev->fn,(uint32_t)(cap+position),2);return 0;
}
int pci_save_state(struct pci_dev *dev) {
    unsigned i;for(i=0;i<16;i++)dev->saved[i]=model_read(current,M_ECAM,dev->fn,i*4,4);
    dev->saved_valid=1;return 0;
}
void pci_restore_state(struct pci_dev *dev) {
    unsigned i;CHECK(dev->saved_valid);
    for(i=1;i<16;i++)if(i!=2)CHECK(!model_write(current,M_ECAM,dev->fn,i*4,4,dev->saved[i]));
}
void shim_log(const char *format,...) {
    va_list args;int n;
    va_start(args,format);n=vsnprintf(logbuf+loglen,sizeof(logbuf)-loglen,format,args);va_end(args);
    if(n>0)loglen+=(size_t)n<sizeof(logbuf)-loglen?(size_t)n:sizeof(logbuf)-loglen-1;
}
/* Core host callbacks on the same model. */
static int readio(void *p,enum cen_pcie_space s,unsigned f,uint32_t off,unsigned width,uint32_t *v) {
    *v=model_read(p,(unsigned)s,f,off,width);return 0;
}
static int writeio(void *p,enum cen_pcie_space s,unsigned f,uint32_t off,unsigned width,uint32_t v) {
    return model_write(p,(unsigned)s,f,off,width,v);
}
static void delay(void *p,unsigned us){((struct model *)p)->now+=us;}
static uint64_t now(void *p){return ((struct model *)p)->now;}
/* The hardware-ordered subset compared write for write. */
static int compared(const struct write *w) {
    return w->space!=M_ECAM || (w->function==3 && (w->offset==0x80 || w->offset==0x8bc)) ||
        (w->function==0 && w->offset==0x44);
}
static unsigned first_pad_assert(const struct trace *t) {
    unsigned i;for(i=0;i<t->n;i++)if(t->w[i].space==M_PAD && (t->w[i].value&15)==2)return i;
    return t->n;
}
/* Root command and secondary bus must both be cleared before PERST. */
static int root_closed_before_perst(const struct trace *t) {
    unsigned i,end=first_pad_assert(t),command=0,buses=0;
    for(i=0;i<end;i++) {
        const struct write *w=&t->w[i];
        if(w->space==M_ECAM && w->function==3 && w->offset==4 && !(w->value&7))command=1;
        if(w->space==M_ECAM && w->function==3 && w->offset==0x18 && !((w->value>>8)&0xffff))buses=1;
    }
    return end<t->n && command && buses;
}
static void print_write(const char *label,const struct write *w) {
    printf("{\"event\":\"%s\",\"space\":%u,\"function\":%u,\"offset\":%u,\"width\":%u,\"value\":%u}\n",
           label,w->space,w->function,w->offset,w->width,w->value);
}
static void print_log(void) {
    size_t i;putchar('"');
    for(i=0;i<loglen;i++){char ch=logbuf[i];if(ch=='\n')fputs("\\n",stdout);else if(ch=='"' || ch=='\\')printf("\\%c",ch);else putchar(ch);}
    putchar('"');
}
int main(int argc,char **argv) {
    static struct model a,b;static struct trace la,lb;
    struct pci_bus bus;struct pci_dev root,control;struct cen_pcie pa,pb;
    struct cen_pcie_io ioa={&a,readio,writeio,delay,now,NULL},iob={&b,readio,writeio,delay,now,NULL};
    unsigned i,j,ca=0,cb=0;int linux_result,core_result;
    CHECK(argc==2 && (!strcmp(argv[1],"settled") || !strcmp(argv[1],"hw-observed")));
    /* Both models first receive the same Aura handoff and core admission. */
    model_init(&a,argv[1]);model_init(&b,argv[1]);a.on_write=record;b.on_write=record;
    memset(&pa,0,sizeof(pa));memset(&pb,0,sizeof(pb));
    CHECK(cen_pcie_init(&pa,&ioa)==0 && cen_pcie_init(&pb,&iob)==0);
    memset(&root,0,sizeof(root));memset(&control,0,sizeof(control));
    root.vendor=0x106b;root.device=0x100c;root.fn=3;bus.self=&root;
    control.vendor=0x106b;control.device=0x1900;control.fn=0;control.bus=&bus;
    current=&a;recording=&la;la.recording=1;
    linux_result=centauri_j813_port_cycle(&control);la.recording=0;
    current=&b;recording=&lb;lb.recording=1;
    core_result=cen_pcie_cycle(&pb);lb.recording=0;recording=NULL;
    CHECK(linux_result==0);CHECK(core_result==0);
    CHECK(!a.down && !b.down && a.reset==1 && b.reset==1);
    CHECK(model_routed(&a) && model_routed(&b));
    CHECK(root_closed_before_perst(&la) && root_closed_before_perst(&lb));
    /* Same end state where Linux restores and the core reassigns. */
    CHECK(a.cfg[3][0x18/4]==b.cfg[3][0x18/4] && a.cfg[0][0x10/4]==b.cfg[0][0x10/4]);
    for(i=0,j=0;;) {
        while(i<la.n && !compared(&la.w[i]))i++;
        while(j<lb.n && !compared(&lb.w[j]))j++;
        if(i==la.n || j==lb.n)break;
        if(memcmp(&la.w[i],&lb.w[j],sizeof(la.w[i]))) {
            print_write("linux-mismatch",&la.w[i]);print_write("core-mismatch",&lb.w[j]);
            fprintf(stderr,"write %u differs\n",ca);return 3;
        }
        print_write("matched",&la.w[i]);ca++;cb++;i++;j++;
    }
    while(i<la.n){if(compared(&la.w[i])){print_write("linux-extra",&la.w[i]);ca++;}i++;}
    while(j<lb.n){if(compared(&lb.w[j])){print_write("core-extra",&lb.w[j]);cb++;}j++;}
    if(ca!=cb){fprintf(stderr,"compared writes: linux %u, core %u\n",ca,cb);return 3;}
    printf("{\"mode\":\"%s\",\"result\":\"passed\",\"compared_writes\":%u,\"linux_writes\":%u,"
           "\"core_writes\":%u,\"core_advisory\":%u,\"linux_us\":%llu,\"core_us\":%llu,\"linux_log\":",
           argv[1],ca,la.n,lb.n,pb.advisory,(unsigned long long)a.now,(unsigned long long)b.now);
    print_log();printf("}\n");
    return 0;
}
