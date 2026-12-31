// SPDX-License-Identifier: GPL-2.0
/*
 * Xiaomi MIGT frame load window (frame_load)
 * Reconstructed for Redmi K Pad / Xiaomi Pad Mini (turner, MT6991)
 */

#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/cpumask.h>
#include <linux/cpufreq.h>
#include <linux/irq_work.h>
#include <linux/percpu.h>
#include <linux/proc_fs.h>
#include <linux/seq_file.h>
#include <linux/sched.h>
#include <trace/hooks/cpufreq.h>

#include <linux/sched/cputime.h>
#include "sched.h"
#include "migt_internal.h"

#define FLW_HISTORY_ITEMS 21
#define FLW_LOAD_TYPES    7

struct flw_frame_history {
	u32 divisor;
	u32 pad0;
	u64 stats[7];
	u32 pad1;
	u32 pad2;
	u8  cpu_data[0x1c0];
	u64 cluster_loads[6];
	u8  pad3[0x98];
	u64 frame_start;
	u64 frame_end;
	u64 target_period;
	u64 period;
	u64 last_update;
	u8  pad4[0x58];
	u32 valid;
	u32 pad5;
};

struct flw_cpu_load {
	u64 cur[FLW_LOAD_TYPES];
	u64 prev[FLW_LOAD_TYPES];
	u64 total[FLW_LOAD_TYPES];
	int cid;
	int pad;
};

static unsigned int flw_debug;
module_param(flw_debug, uint, 0644);

static unsigned int choose_load_policy = 10;
module_param(choose_load_policy, uint, 0644);

static unsigned int flw_freq_enable;
module_param(flw_freq_enable, uint, 0644);

static unsigned int choose_other_cluster_load;
module_param(choose_other_cluster_load, uint, 0644);

static unsigned int choose_other_cluster_freq;
module_param(choose_other_cluster_freq, uint, 0644);

static unsigned int choose_run_cluster_load = 2;
module_param(choose_run_cluster_load, uint, 0644);

static unsigned int choose_flw_type = 5;
module_param(choose_flw_type, uint, 0644);

static unsigned int target_delta = 1650;
module_param(target_delta, uint, 0644);

static unsigned int choose_wake_state = 1;
module_param(choose_wake_state, uint, 0644);

static unsigned int fpercent;
module_param(fpercent, uint, 0644);

static int up_thresh_margin = 50;
module_param(up_thresh_margin, int, 0644);

static int down_thresh_margin = 200;
module_param(down_thresh_margin, int, 0644);

static unsigned int flw_enable;
static bool frame_load_has_init __read_mostly;

static struct flw_frame_history frame_load_history[FLW_HISTORY_ITEMS];
static DEFINE_PER_CPU(struct flw_cpu_load, load_info);
static cpumask_t cluster_cpumask[NUM_SCHED_CLUSTERS];
static int cluster_number;
static unsigned int cur_record_freq[NUM_SCHED_CLUSTERS];
static u64 last_freq_change_time[NUM_SCHED_CLUSTERS];
static u64 sum_freq_rt[NUM_SCHED_CLUSTERS];
static int need_to_base;
static int need_to_update;
static int need_to_record;
static int flw_work_in_process;
static struct proc_dir_entry *frame_load_dir;
static struct proc_dir_entry *history_load_entry;
static struct proc_dir_entry *cpu_load_entry;
static struct irq_work flw_cpufreq_irq_work;
static unsigned int old_target_delta;
static u64 frame_tperiod;

bool frame_load_enable(void)
{
	return migt_enable() && flw_enable && frame_load_has_init;
}

bool flw_update_freq_enable(void)
{
	return frame_load_enable() && flw_freq_enable;
}

void game_wake_task(struct task_struct *p)
{
	struct mi_task_struct *mi_tsk;

	if (frame_load_enable()) {
		(void)get_gt_task(current);
		if (flw_debug == 2)
			pr_info("flw: %16s-%5d set %d",
				current->comm, current->pid, MASK_AGING_CAL);
	}

	if (frame_load_enable()) {
		(void)get_gt_task(p);
		if (flw_debug == 2)
			pr_info("flw: %16s-%5d set %d",
				p->comm, p->pid, MASK_CAL);
	}

	mi_tsk = get_mi_task_struct(p);
	if (mi_tsk)
		mi_set_fas_req(mi_tsk);
}

static void set_flw_flag(struct task_struct *p, int set_bit, int clear_bit)
{
	struct gt_task *gt;

	if (!frame_load_enable())
		return;

	gt = get_gt_task(p);
	if (gt) {
		gt->flag |= (1 << set_bit);
		gt->flag &= ~(1 << clear_bit);
	}

	if (flw_debug == 2)
		pr_info("flw: %16s-%5d set %d", p->comm, p->pid, set_bit);
}

bool is_rcal_task(struct task_struct *p, int force)
{
	struct gt_task *gt;
	unsigned int f;

	if (!frame_load_enable())
		return false;

	gt = get_gt_task(p);
	if (!gt)
		return false;

	f = gt->flag;
	if (!(f & MASK_CAL))
		return false;
	return force || !(f & MASK_AGING_CAL);
}

void frame_load_reset(void)
{
	int i, cid, cpu;
	u64 target_ns;

	if (!frame_load_enable())
		return;

	target_ns = (u64)target_delta * 10000ULL;

	for (i = 0; i < FLW_HISTORY_ITEMS; i++) {
		struct flw_frame_history *h = &frame_load_history[i];

		memset(h->stats, 0, sizeof(h->stats));
		h->pad1 = 0;
		memset(h->cpu_data, 0, sizeof(h->cpu_data));
		memset(h->cluster_loads, 0, sizeof(h->cluster_loads));
		h->frame_start = 0;
		h->frame_end = 0;
		h->period = 0;
		h->last_update = 0;

		if (old_target_delta != target_delta || !frame_tperiod) {
			old_target_delta = target_delta;
			frame_tperiod = target_ns;
		}
		h->divisor = (u32)(frame_tperiod >> 10);
		h->target_period = frame_tperiod;
		h->valid = 0;
	}

	for (cid = 0; cid < cluster_number && cid < NUM_SCHED_CLUSTERS; cid++) {
		for_each_cpu(cpu, &cluster_cpumask[cid]) {
			struct flw_cpu_load *info = &per_cpu(load_info, cpu);

			for (i = 0; i < FLW_LOAD_TYPES; i++) {
				info->cur[i] = 0;
				info->total[i] = 0;
			}
		}
	}

	memset(cur_record_freq, 0, sizeof(cur_record_freq));
	memset(last_freq_change_time, 0, sizeof(last_freq_change_time));
	memset(sum_freq_rt, 0, sizeof(sum_freq_rt));
	need_to_base = 0;
	need_to_update = 0;
	need_to_record = 0;

	if (flw_debug == 1)
		pr_info("flw: frame load reset!!!!");
}

static void render_clain_flw(struct task_struct *p, int wake_flags)
{
	struct mi_task_struct *mi_tsk;
	struct gt_task *gt;

	if (!frame_load_enable())
		return;

	if (migt_enable()) {
		mi_tsk = get_mi_task_struct(p);
		if (mi_tsk && mi_tsk->owner_uid == 0) {
			gt = get_gt_task(p);
			if (flw_debug == 12 && game_vip_task(p) && gt)
				pr_info("flw: %s set wake %llu", p->comm, gt->wake_ts);
		}
	}

	if (!is_render_thread(current) && !is_rcal_task(current, 0))
		return;

	if (!(wake_flags & WF_SYNC))
		return;

	if (current->flags & PF_EXITING)
		return;

	if (is_rcal_task(current, 0)) {
		set_flw_flag(current, GAME_CAL_AGING, 0);
		set_flw_flag(p, GAME_CAL_TASK, GAME_CAL_AGING);
	}

	mi_tsk = get_mi_task_struct(p);
	if (mi_tsk)
		mi_set_fas_req(mi_tsk);
}

static void game_set_cid(struct rq *rq, struct task_struct *p, int flags)
{
	if (!frame_load_enable())
		return;

	(void)is_render_thread(p);
}

static void android_rvh_cpufreq_transition(void *unused,
					   struct cpufreq_policy *policy)
{
	int cid = cpu_to_cluster(policy->cpu);
	u64 now = 0;
	u64 delta;

	if (cid < 0 || cid >= NUM_SCHED_CLUSTERS)
		return;

	delta = now - last_freq_change_time[cid];
	sum_freq_rt[cid] += delta * cur_record_freq[cid];
	last_freq_change_time[cid] = now;
	cur_record_freq[cid] = policy->cur;

	if (flw_debug == 4)
		pr_info("flw: [%d]%llu, %d", cid, delta, policy->cur);
}

static int history_load_show(struct seq_file *m, void *v)
{
	(void)migt_enable();
	return 0;
}

static int history_load_open(struct inode *inode, struct file *file)
{
	return single_open(file, history_load_show, NULL);
}

static const struct proc_ops history_load_fops = {
	.proc_open = history_load_open,
	.proc_read = seq_read,
	.proc_lseek = seq_lseek,
	.proc_release = single_release,
};

static int cpu_load_show(struct seq_file *m, void *v)
{
	(void)migt_enable();
	return 0;
}

static int cpu_load_open(struct inode *inode, struct file *file)
{
	return single_open(file, cpu_load_show, NULL);
}

static const struct proc_ops cpu_load_fops = {
	.proc_open = cpu_load_open,
	.proc_read = seq_read,
	.proc_lseek = seq_lseek,
	.proc_release = single_release,
};

static int set_flw_enable(const char *buf, const struct kernel_param *kp)
{
	unsigned int val = 0;

	if (sscanf(buf, "%u\n", &val) != 1)
		return -EINVAL;

	if (!val)
		frame_load_reset();
	flw_enable = val;
	return 0;
}

static int get_flw_enable(char *buf, const struct kernel_param *kp)
{
	return sprintf(buf, "%u\n", flw_enable);
}

static const struct kernel_param_ops param_ops_flw_enable = {
	.set = set_flw_enable,
	.get = get_flw_enable,
};

module_param_cb(flw_enable, &param_ops_flw_enable, NULL, 0644);

int frame_load_init(struct proc_dir_entry *parent)
{
	cpumask_t remain, mask;
	int cpu, i, cid = 0;

	need_to_base = 0;
	need_to_update = 0;
	need_to_record = 0;
	flw_work_in_process = 0;

	cpumask_copy(&remain, cpu_possible_mask);
	for_each_cpu(cpu, &remain) {
		if (cid >= NUM_SCHED_CLUSTERS)
			break;
		cpumask_clear(&mask);
		mi_cpu_coregroup_mask(cpu, &mask);
		if (cpumask_first(&mask) != cpu)
			continue;
		for_each_cpu(i, &mask)
			per_cpu(load_info, i).cid = cid;
		cpumask_copy(&cluster_cpumask[cid], &mask);
		cpumask_andnot(&remain, &remain, &mask);
		cid++;
	}
	cluster_number = cid;

	register_game_wake_f(render_clain_flw);
	register_mi_enqueue_task_fair_hook(0, game_set_cid);
	register_trace_android_rvh_cpufreq_transition(android_rvh_cpufreq_transition,
						      NULL);

	if (parent) {
		frame_load_dir = proc_mkdir("flw", parent);
		history_load_entry = proc_create("frame_history_load", 0664,
						 frame_load_dir,
						 &history_load_fops);
		cpu_load_entry = proc_create("cpu_history_load", 0664,
					     frame_load_dir, &cpu_load_fops);
	}

	frame_load_has_init = true;
	pr_err("flw: frame load init success\n");
	return 0;
}

void frame_load_exit(void)
{
	frame_load_has_init = false;

	if (frame_load_dir) {
		if (history_load_entry)
			proc_remove(history_load_entry);
		if (cpu_load_entry)
			proc_remove(cpu_load_entry);
		proc_remove(frame_load_dir);
	}

	unregister_mi_enqueue_task_fair_hook(0);
	unregister_game_wake_f();
	irq_work_sync(&flw_cpufreq_irq_work);
}
