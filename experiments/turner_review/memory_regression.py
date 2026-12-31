"""Compile the edited Turner C paths against synthetic devices. Requires Linux GCC."""
import subprocess
import sys
import tempfile
from pathlib import Path
src = Path(sys.argv[1]) if len(sys.argv)>1 else Path.home()/'turner-neon32'
def function(file, signature):
    s=(src/file).read_text()
    i=s.index(signature)
    return s[i:s.index('\n}',i)+2]+'\n'

c=r"""
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdbool.h>
#include <stdint.h>
#include <errno.h>
#include <string.h>
#define MTN_PRINT_START()
#define MTN_PRINT_INFO(...)
#define PAGE_MASK ~0UL
#define BOOT_MONITOR_HEADER_SIZE 4
#define PARTITION_PMSG_SIZE 13
#define min(a,b) ((a)<(b)?(a):(b))
#define min_t(t,a,b) min((t)(a),(t)(b))
typedef int atomic_t;
#define atomic_read(x) (*(x))
struct bootmonitor_context {
 struct { unsigned long mem_address,console_size,pmsg_size,mem_size; } monitor_data;
 unsigned char *oops_buf;
};
static char *fake_ram;
static int maps;
static char *ram_vmap(unsigned long addr,size_t size){maps++;return fake_ram;}
static void vunmap(void *v){assert(v==fake_ram);maps--;}
"""
c+=function('bootmonitor/boot_monitor.h','struct pmsg_buffer_hdr {').strip()+';\n'
c+=function('bootmonitor/bm_device.c','void monitor_get_pmsg(')
c+=r"""
typedef uint32_t u32;
typedef uint64_t u64;
#define __user
#define READ_ONCE(v) (v)
#define XR_FBT_OEM_SLOT 4
#define XR_FBT_METIS_VIP_QOS_IDX 9
#define TASK_DEAD 1
#define SCHED_RR 2
#define SCHED_FIFO 1
#define SCHED_DEADLINE 6
#define SCHED_RESET_ON_FORK (1<<30)
#define MAX_RT_PRIO 100
#define BIT(x) (1ULL<<(x))
#define pr_err(...)
#define rcu_read_lock()
#define rcu_read_unlock()
#define current_uid() 0
#define task_uid(p) 0
#define __kuid_val(u) (u)
#define mutex_lock(p)
#define mutex_unlock(p)
#define cmpxchg(ptr,old,val) __sync_val_compare_and_swap(ptr,old,val)
#define copy_from_user(dst,src,sz) (memcpy(dst,src,sz),0)
#define set_vip_task_common(p,x)
#define clean_vip_task_common(p,x)
static int refs;
#define get_task_struct(p) refs++
#define put_task_struct(p) refs--
struct xr_fbt_qos_req { int pid; u32 qos_cfg; };
struct task_struct { unsigned int __state, policy; int normal_prio; u64 android_oem_data1[5]; };
struct sched_param {int sched_priority;};
static struct task_struct model;
#define find_task_by_vpid(pid) (&model)
static int fail;
static int sched_setscheduler_nocheck(struct task_struct *p,int policy,struct sched_param *x) {
 if(fail)return -EIO;
 p->policy=policy&7;
 if(p->policy==1||p->policy==2){
    assert(x->sched_priority>0 && x->sched_priority<100);
    p->normal_prio=99-x->sched_priority;
 }else p->normal_prio=120;
 return 0;
}
"""
c+=function('os_cpu_perf_actuator/xr_fbt.c','int ioctl_to_metis(')
c+=r"""
static int boost(int level){
 struct xr_fbt_qos_req req={42,level};
 int err=ioctl_to_metis(&req,9);assert(!refs);return err;
}
int main(void){
 int n=0;
 for(int size=0;size<=32;size++){
   size_t bytes=sizeof(struct pmsg_buffer_hdr)+size;
   fake_ram=calloc(1,bytes);
   struct pmsg_buffer_hdr *h=(void*)fake_ram;
   h->sig=0x43474244;
   for(int i=0;i<size;i++)h->data[i]=1+i;
   for(int len=-1;len<=size+1;len++)for(int pos=-1;pos<=size+1;pos++){
     h->start=pos;h->size=len;
     unsigned char out[13]={0},expected[13]={0};
     struct bootmonitor_context ctx={{1,0,bytes,bytes+0xF000},out};
     monitor_get_pmsg(&ctx);
     assert(!maps);
     if(len>0 && len<=size && pos>=0 && pos<=len){
       int take=min(len,9);
       for(int i=0;i<take;i++)expected[4+i]=1+(pos+len-take+i)%len;
     }
     assert(!memcmp(expected,out,sizeof out));n++;
   }
   free(fake_ram);
 }
 for(int policy=0;policy<=2;policy++){
    model.policy=policy; model.normal_prio=policy?60:120;
    model.android_oem_data1[4]=BIT(49);
    assert(!boost(6|16)&&model.policy==2);
    assert(!boost(10|16)&&model.policy==2);
    fail=1;assert(boost(0)==-EIO&&model.policy==2);
    fail=0;assert(!boost(0)&&model.policy==policy);
    assert(model.normal_prio==(policy?60:120));
    assert(model.android_oem_data1[4]==BIT(49));
    assert(!boost(7|16)&&model.policy==2);
    assert(!boost(7|32)&&model.policy==policy);
    assert(!boost(0)&&model.policy==policy);
 }
 printf("PASS %d pmsg cases and QoS RT transitions, restore and rollback (three policies)\n",n);
}
"""
with tempfile.TemporaryDirectory() as td:
    exe = Path(td)/'test'
    subprocess.run(['cc','-x','c','-std=gnu11','-Wall','-Werror','-O1','-no-pie','-fsanitize=address,undefined','-fno-sanitize-recover=all','-o',exe,'-'],input=c,text=True,check=True)
    subprocess.run([exe],check=True)
