"""Compile selected functions directly out of the sources against host-side stubs."""
from pathlib import Path
import tempfile, subprocess, os
def body(path,signature):
    data=Path(path).read_text()
    off=data.index(signature)
    return data[off:data.index('\n}',off)+2]+'\n'
s=r'''
#include <stdio.h>
#include <stdlib.h>
#include <stdbool.h>
#include <string.h>
#include <stdint.h>
#include <limits.h>
#include <errno.h>
#include <assert.h>
typedef uint32_t u32;
typedef uint64_t u64;
typedef int64_t s64;
#define READ_ONCE(v) (v)
#define WRITE_ONCE(v,x) ((v)=(x))
#define ARRAY_SIZE(x) (sizeof(x)/sizeof(*x))
#define div64_u64(a,b) ((a)/(b))
#define div_u64(a,b) ((a)/(b))
#define max_t(t,a,b) ((t)(a)>(t)(b)?(t)(a):(t)(b))
#define clamp_t(t,x,a,b) ((x)<(a)?(a):((x)>(b)?(b):(x)))
#define clamp(x,a,b) clamp_t(int,x,a,b)
#define SCHED_CAPACITY_SHIFT 10
#define TASK_ON_RQ_QUEUED 1
#define LAYERED_LOAD_UPDATE 0
#define is_idle_task(p) false
#define trace_sched_update_history_enabled() false
#define trace_sched_update_history(...) ((void)0)
struct flt_task_struct{u32 sum_history[5],util_sum_history[5],util_avg_history[5],sum,util_sum,util_demand;};
struct mtk_task{struct flt_task_struct flt_task;};
struct task_struct{struct mtk_task *android_vendor_data1; int on_rq;};
struct flt_rq{int x;};
struct rq{int cpu;};
struct flt_rq flt_rq;
#define per_cpu(v,x) (v)
int sched_ravg_hist_size=5,sched_ravg_window=8000000;
enum history_event{UPDATE};
int deltas, delta;
#define metis_tp_fixup_cumulative_runnable_avg_hook(r,p,d,...) (deltas++,delta=(d))
enum hrtimer_restart{HRTIMER_NORESTART,HRTIMER_RESTART};
struct hrtimer{int x;};
struct {int perfmgr_state;}cur_work;
enum{PERFMGR_FREQUENCY_RELEASED_ALL_STATE=1,PERFMGR_FREQUENCY_LIMIT_STATE,
PERFMGR_FREQUENCY_RELEASE_AND_SET_FLOOR,PERFMGR_FREQUENCY_RELEASE_AND_SET_FLOOR_HIGH};
#define queue_work(...) ((void)0)
#define hrtimer_forward_now(...) ((void)0)
int rescue_freq_level, max_freq_limit_level=48, min_freq_limit_level_limit, max_freq_limit_level_limit=48;
int timeout_r_freq_level_1=2,timeout_r_freq_level_2=2,timeout_r_left_time_1,timeout_r_left_time_2;
struct kernel_param{const char *name;};
struct migt_boost_info{unsigned boost_freq,ceiling_freq;} migt_info[8];
#undef per_cpu
#define per_cpu(v,i) ((v)[i])
#define NR_CPUS 32
int nr_cpu_ids=8;
typedef unsigned cpumask_t;
#define cpumask_clear(p) (*(p)=0)
#define cpumask_set_cpu(cpu,p) (*(p)|=1U<<(cpu))
#define cpumask_test_cpu(cpu,p) (*(p)&(1U<<(cpu)))
#define for_each_possible_cpu(cpu) for(cpu=0;cpu<8;cpu++)
#define cpu_possible(cpu) ((cpu)<8)
#define kstrdup(s,g) strdup(s)
#define kfree(p) free(p)
#define strim(x) (x)
static int kstrtouint(char *s,int b,unsigned *n){
 char *p;
 unsigned long x=strtoul(s,&p,b);
 if (*p || p==s || x>UINT_MAX) return -EINVAL;
 *n=x;return 0;
}
bool migt_enabled;
'''
s=s.replace('#undef per_cpu',body('scheduler/eas/flt_cal.c','static void update_history(')+'\n#undef per_cpu')
s+=body('mtk_fpsgo/perfmgr_policy.c','static int bounded_freq_level(')
s+=body('mtk_fpsgo/perfmgr_policy.c','enum hrtimer_restart timercallback(')
s+=body('migt/migt_core.c','static int set_migt_freq(')
s+=r'''
int main(){
 struct mtk_task mt={0};struct task_struct t={&mt,1};struct rq r={0};
 struct flt_task_struct *f=&mt.flt_task;
 f->util_demand=800;f->util_sum=4000000;
 update_history(&r,&t,1234,1,1,UPDATE);
 assert(delta==-288 && deltas==1 && f->util_demand==512 && f->util_sum==0);
 f->util_sum=8000000;t.on_rq=2;
 update_history(&r,&t,1234,5,1,UPDATE);
 assert(deltas==1 && f->util_demand==1024);
 f->util_sum=0;t.on_rq=1;
 update_history(&r,&t,1234,1,1,UPDATE);
 assert(deltas==2 && delta==-1024 && f->util_demand==0);
 rescue_freq_level=30;cur_work.perfmgr_state=2;
 assert(timercallback(NULL)==1 && rescue_freq_level==28);
 assert(timercallback(NULL)==1 && rescue_freq_level==26);
 assert(timercallback(NULL)==0 && cur_work.perfmgr_state==1);
 min_freq_limit_level_limit=INT_MIN;
 max_freq_limit_level=INT_MAX;
 assert(bounded_freq_level(INT_MIN)==0 && bounded_freq_level(INT_MAX)==48);
 max_freq_limit_level=-1;assert(bounded_freq_level(6)==0);
 struct kernel_param k={"migt_freq"};
 assert(!set_migt_freq("2300",&k) && migt_enabled && migt_info[7].boost_freq==2300);
 assert(set_migt_freq("4:100 9:0",&k)==-EINVAL && migt_info[4].boost_freq==2300);
 assert(!set_migt_freq("4:100 7:30",&k) && migt_info[4].boost_freq==100 && migt_info[7].boost_freq==30);
 assert(set_migt_freq("",&k)==-EINVAL && set_migt_freq("1:2:3:4",&k)==-EINVAL);
 puts("PASS extracted FLT, PerfMgr timer/limits, MIGT parser");
}
'''
with tempfile.TemporaryDirectory() as d:
    p=Path(d)/'regress'
    subprocess.run(['cc','-x','c','-fsanitize=undefined,address','-fno-sanitize-recover=all','-no-pie','-o',str(p),'-'],input=s,text=True,check=True)
    subprocess.run([str(p)],check=True)
