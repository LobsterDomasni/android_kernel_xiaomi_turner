// SPDX-License-Identifier: GPL-2.0
/*
 * Xiaomi MIGT game load & frequency limiting (game_load / GLK)
 * Reconstructed for Redmi K Pad / Xiaomi Pad Mini (turner, MT6991)
 */

#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/cpumask.h>
#include <linux/cpufreq.h>
#include <linux/percpu.h>
#include <linux/spinlock.h>
#include <linux/mutex.h>
#include <linux/slab.h>
#include <linux/sysctl.h>
#include <linux/proc_fs.h>
#include <linux/seq_file.h>
#include <linux/sched.h>
#include <trace/hooks/sched.h>

#include <linux/sched/cputime.h>
#include "sched.h"
#include "migt_internal.h"

#define GLK_HISTORY_ITEMS 21
#define GLK_LOAD_TYPES    7
#define GLK_FREQ_BUCKETS  38

struct glk_load_item {
	u64 cur;
	u64 prev;
	u64 total;
};

struct glk_cpu_load {
	struct glk_load_item items[GLK_LOAD_TYPES];
	u64 pad[2];
	spinlock_t lock;
	int cid;
};

struct glk_cfreq_stat {
	u32 freq[GLK_FREQ_BUCKETS];
	u32 cnt[GLK_FREQ_BUCKETS];
};

struct glk_history_entry {
	u64 load[NUM_SCHED_CLUSTERS];
	u64 frame_start;
	u64 period;
	unsigned long freq[NUM_SCHED_CLUSTERS];
};

static bool game_load_has_init __read_mostly;
static int sysctl_game_load_choose_policy __read_mostly;
static int perf_mod __read_mostly;

static bool glk_maxfreq_limit = true;
static bool glk_minfreq_limit = true;
static bool force_maxfreq_break;
static int glk_highspeed_load[NUM_SCHED_CLUSTERS] = { 90, 90, 90 };
static int glk_lowspeed_load[NUM_SCHED_CLUSTERS] = { 30, 30, 30 };

static u64 last_update_time;
static struct glk_history_entry game_load_history[GLK_HISTORY_ITEMS];
static int cur_history_items;
static u64 cpu_util_freq_divisor;
static cpumask_t cluster_cpumask[NUM_SCHED_CLUSTERS];
static int cluster_number;
static struct proc_dir_entry *game_load_dir;
static struct proc_dir_entry *history_load_entry;
static struct proc_dir_entry *cpu_load_entry;
static struct ctl_table_header *game_load_header;
static unsigned int old_migt_thresh;
static unsigned int frame_tperiod;
static unsigned int game_load_debug;

static DEFINE_PER_CPU(struct glk_cpu_load, load_info);
static DEFINE_PER_CPU(struct glk_cfreq_stat, cfreq);

static int proc_glk_dotload(struct ctl_table *table, int write,
			    void *buffer, size_t *lenp, loff_t *ppos);
static int proc_glk_dofreq(struct ctl_table *table, int write,
			   void *buffer, size_t *lenp, loff_t *ppos);

static struct ctl_table game_load_table[] = {
	{
		.procname = "game_load_choose_policy",
		.data = &sysctl_game_load_choose_policy,
		.maxlen = sizeof(int),
		.mode = 0644,
		.proc_handler = proc_dointvec,
	},
	{
		.procname = "glk_disable",
		.data = &glk_disable,
		.maxlen = sizeof(int),
		.mode = 0644,
		.proc_handler = proc_dointvec,
	},
	{
		.procname = "glk_freq_limit_walt",
		.data = &glk_freq_limit_walt,
		.maxlen = sizeof(int),
		.mode = 0644,
		.proc_handler = proc_dointvec,
	},
	{
		.procname = "game_hispeed_load",
		.data = glk_highspeed_load,
		.maxlen = sizeof(glk_highspeed_load),
		.mode = 0644,
		.proc_handler = proc_glk_dotload,
	},
	{
		.procname = "game_lowspeed_load",
		.data = glk_lowspeed_load,
		.maxlen = sizeof(glk_lowspeed_load),
		.mode = 0644,
		.proc_handler = proc_glk_dotload,
	},
	{
		.procname = "game_minfreq_limit",
		.data = glk_minfreq,
		.maxlen = sizeof(glk_minfreq),
		.mode = 0644,
		.proc_handler = proc_glk_dofreq,
	},
	{
		.procname = "freq_break_enable",
		.data = &glk_fbreak_enable,
		.maxlen = sizeof(int),
		.mode = 0644,
		.proc_handler = proc_dointvec,
	},
	{
		.procname = "game_maxfreq_limit",
		.data = glk_maxfreq,
		.maxlen = sizeof(glk_maxfreq),
		.mode = 0644,
		.proc_handler = proc_glk_dofreq,
	},
	{
		.procname = "perf_mod",
		.data = &perf_mod,
		.maxlen = sizeof(int),
		.mode = 0644,
		.proc_handler = proc_dointvec,
	},
	{
		.procname = "load_debug",
		.data = &game_load_debug,
		.maxlen = sizeof(int),
		.mode = 0644,
		.proc_handler = proc_dointvec,
	},
	{}
};

void glk_update_util(void)
{
}

int glk_enable(void)
{
	if (glk_disable)
		return 0;

	if (fas_sched_clock() - last_update_time >= NSEC_PER_SEC)
		return 0;

	return migt_enable() > MIGT_2_0;
}

void game_load_update(struct task_struct *p, u64 delta, int cpu)
{
	int is_gt, is_vip, is_sup, is_ren;
	unsigned long flags;
	struct glk_cpu_load *info;
	struct cpufreq_policy *policy;

	if (!game_load_has_init)
		return;

	is_gt = game_task(p);
	is_vip = game_vip_task(p);
	is_sup = game_super_task(p);
	is_ren = is_render_thread(p);

	if (cpu < 0 || cpu >= NR_CPUS)
		return;

	info = &per_cpu(load_info, cpu);
	spin_lock_irqsave(&info->lock, flags);
	info->items[0].cur += delta;
	info->items[0].total += delta;
	if (is_gt) {
		info->items[1].cur += delta;
		info->items[1].total += delta;
	}
	if (is_sup) {
		info->items[2].cur += delta;
		info->items[2].total += delta;
	}
	if (is_vip) {
		info->items[3].cur += delta;
		info->items[3].total += delta;
	}
	if (is_ren) {
		info->items[4].cur += delta;
		info->items[4].total += delta;
	}
	spin_unlock_irqrestore(&info->lock, flags);

	policy = cpufreq_cpu_get(cpu);
	if (policy) {
		unsigned int cur = policy->cur;

		if (cur >= 1 && cur <= 3799999) {
			unsigned int idx = cur / 100000;
			struct glk_cfreq_stat *st = &per_cpu(cfreq, cpu);

			st->freq[idx] = cur;
			st->cnt[idx]++;
		}
		cpufreq_cpu_put(policy);
	}
}

void glk_force_maxfreq_break(bool flag)
{
	force_maxfreq_break = flag;
}

void glk_maxfreq_break(bool flag)
{
	if (glk_fbreak_enable)
		glk_maxfreq_limit = !flag;
}

void glk_minfreq_break(bool flag)
{
	if (glk_fbreak_enable)
		glk_minfreq_limit = !flag;
}

static unsigned int migt_thresh_to_tperiod(unsigned int thresh)
{
	if (thresh >= 11 && thresh <= 16)
		return 11;
	if (thresh >= 17 && thresh <= 24)
		return 16;
	if (thresh >= 25 && thresh <= 33)
		return 25;
	return 33;
}

void game_load_history_update(unsigned int count)
{
	u64 now = fas_sched_clock();
	unsigned int thresh;
	int cur, next, cid, cpu;
	int policy_sel;

	if (!game_load_has_init)
		return;

	last_update_time = now;
	thresh = get_migt_thresh();
	cur = cur_history_items;
	if (cur < 0 || cur >= GLK_HISTORY_ITEMS)
		return;

	if (!game_load_history[cur].frame_start) {
		game_load_history[cur].frame_start = now;
		return;
	}

	game_load_history[cur].period = now - game_load_history[cur].frame_start;

	if (old_migt_thresh != thresh || !frame_tperiod) {
		old_migt_thresh = thresh;
		frame_tperiod = migt_thresh_to_tperiod(thresh);
	}
	cpu_util_freq_divisor = (u64)frame_tperiod << 10;

	policy_sel = sysctl_game_load_choose_policy;
	for (cid = 0; cid < cluster_number && cid < NUM_SCHED_CLUSTERS; cid++) {
		u64 loads[GLK_LOAD_TYPES] = { 0 };
		u64 chosen;

		for_each_cpu(cpu, &cluster_cpumask[cid]) {
			struct glk_cpu_load *info = &per_cpu(load_info, cpu);
			u64 v;
			unsigned long flags;

			spin_lock_irqsave(&info->lock, flags);
			v = info->items[0].cur;
			info->items[0].cur = 0;
			info->items[0].prev = v;
			if (v > loads[0])
				loads[0] = v;

			v = info->items[1].cur;
			info->items[1].cur = 0;
			info->items[1].prev = v;
			loads[1] += v;

			v = info->items[2].cur;
			info->items[2].cur = 0;
			info->items[2].prev = v;
			loads[2] += v;

			v = info->items[3].cur;
			info->items[3].cur = 0;
			info->items[3].prev = v;
			loads[3] += v;

			v = info->items[4].cur;
			info->items[4].cur = 0;
			info->items[4].prev = v;
			loads[4] += v;

			v = info->items[5].cur;
			info->items[5].cur = 0;
			info->items[5].prev = v;
			loads[5] += v;

			v = info->items[6].cur;
			info->items[6].cur = 0;
			info->items[6].prev = v;
			loads[6] += v;
			spin_unlock_irqrestore(&info->lock, flags);
		}

		chosen = (policy_sel >= 0 && policy_sel <= 4) ?
			 loads[policy_sel] : loads[2];
		game_load_history[cur].load[cid] =
			(s64)(int)(chosen / cpu_util_freq_divisor);
	}

	next = (cur + 1) % GLK_HISTORY_ITEMS;
	cur_history_items = next;

	for (cid = 0; cid < cluster_number && cid < NUM_SCHED_CLUSTERS; cid++)
		game_load_history[next].load[cid] = 0;
	game_load_history[next].period = 0;
	game_load_history[next].frame_start = now;
}

void game_load_reset(void)
{
	int i, cid, cpu;
	unsigned long flags;

	if (!game_load_has_init)
		return;

	for (i = 0; i < GLK_HISTORY_ITEMS; i++) {
		game_load_history[i].frame_start = 0;
		game_load_history[i].period = 0;
		for (cid = 0; cid < cluster_number && cid < NUM_SCHED_CLUSTERS; cid++)
			game_load_history[i].load[cid] = 0;
	}
	cur_history_items = 0;

	for (cid = 0; cid < cluster_number && cid < NUM_SCHED_CLUSTERS; cid++) {
		for_each_cpu(cpu, &cluster_cpumask[cid]) {
			struct glk_cpu_load *info = &per_cpu(load_info, cpu);
			struct glk_cfreq_stat *st = &per_cpu(cfreq, cpu);

			spin_lock_irqsave(&info->lock, flags);
			memset(info->items, 0, sizeof(info->items));
			spin_unlock_irqrestore(&info->lock, flags);

			for (i = 0; i < GLK_FREQ_BUCKETS; i++) {
				st->freq[i] = 0;
				st->cnt[i] = 0;
			}
		}
	}
}

static void dump_his_load_info(int idx, struct seq_file *m)
{
	int slot = idx % GLK_HISTORY_ITEMS;
	static const char tags[NUM_SCHED_CLUSTERS] = { 'l', 'm', 'b' };
	int cid;

	if (slot < 0 || slot >= GLK_HISTORY_ITEMS)
		return;

	if (!game_load_history[slot].period)
		return;

	seq_printf(m, "period %llu: \n", game_load_history[slot].period);
	for (cid = 0; cid < cluster_number && cid < NUM_SCHED_CLUSTERS; cid++) {
		seq_printf(m, "%c: %llu %lu\t\n", tags[cid],
			   game_load_history[slot].load[cid],
			   game_load_history[slot].freq[cid]);
	}
	seq_printf(m, "\n");
}

static int history_load_show(struct seq_file *m, void *v)
{
	int cur = cur_history_items;
	int i;

	for (i = cur + 1; i < GLK_HISTORY_ITEMS; i++)
		dump_his_load_info(i, m);
	for (i = 0; i <= cur; i++)
		dump_his_load_info(i, m);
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
	int prev = cur_history_items ? cur_history_items - 1 : GLK_HISTORY_ITEMS - 1;
	int cid, cpu, i;

	seq_printf(m, "Period :%d\n", (int)game_load_history[prev].period);

	for (cid = 0; cid < cluster_number && cid < NUM_SCHED_CLUSTERS; cid++) {
		seq_printf(m, "---cluster %d--- \n", cid);
		for_each_cpu(cpu, &cluster_cpumask[cid]) {
			struct glk_cpu_load *info = &per_cpu(load_info, cpu);

			for (i = 0; i < GLK_LOAD_TYPES; i++) {
				if (!cpu_util_freq_divisor)
					cpu_util_freq_divisor = 1;
				seq_printf(m, "%9lu \t",
					   (unsigned long)(info->items[i].prev /
							   cpu_util_freq_divisor));
			}
		}
		seq_printf(m, "\n");
	}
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

void create_game_load_proc(struct proc_dir_entry *parent)
{
	if (!parent)
		return;

	game_load_dir = proc_mkdir("glk", parent);
	if (!game_load_dir)
		return;

	history_load_entry = proc_create("game_history_load", 0664,
					 game_load_dir, &history_load_fops);
	cpu_load_entry = proc_create("game_cpu_load", 0664,
				     game_load_dir, &cpu_load_fops);
}

void delete_game_load_proc(void)
{
	if (!game_load_dir)
		return;

	if (cpu_load_entry)
		proc_remove(cpu_load_entry);
	if (history_load_entry)
		proc_remove(history_load_entry);
	proc_remove(game_load_dir);
}

int proc_glk_dointvec(struct ctl_table *table, int write,
		      void *buffer, size_t *lenp, loff_t *ppos,
		      proc_handler *handler)
{
	static DEFINE_MUTEX(mutex);
	void *data = table->data;
	void *backup = NULL;
	proc_handler *fn = handler ? handler : proc_dointvec;
	int ret;

	mutex_lock(&mutex);
	if (table->maxlen != NUM_SCHED_CLUSTERS * sizeof(int))
		table->maxlen = NUM_SCHED_CLUSTERS * sizeof(int);

	if (write) {
		backup = kmalloc(NUM_SCHED_CLUSTERS * sizeof(int), GFP_KERNEL);
		if (!backup) {
			ret = -ENOMEM;
			goto out_unlock;
		}
		memcpy(backup, data, table->maxlen);
		ret = fn(table, write, buffer, lenp, ppos);
		if (ret)
			memcpy(data, backup, table->maxlen);
		kfree(backup);
	} else {
		ret = fn(table, 0, buffer, lenp, ppos);
	}

out_unlock:
	mutex_unlock(&mutex);
	return ret;
}

static int proc_glk_dotload(struct ctl_table *table, int write,
			    void *buffer, size_t *lenp, loff_t *ppos)
{
	int ret = proc_glk_dointvec(table, write, buffer, lenp, ppos, NULL);
	int cid;

	if (game_load_debug) {
		for (cid = 0; cid < NUM_SCHED_CLUSTERS; cid++)
			pr_info("glk: cid %d minload %d maxload %d\n",
				cid, glk_lowspeed_load[cid],
				glk_highspeed_load[cid]);
	}
	return ret;
}

static int proc_glk_dofreq(struct ctl_table *table, int write,
			   void *buffer, size_t *lenp, loff_t *ppos)
{
	int ret = proc_glk_dointvec(table, write, buffer, lenp, ppos, NULL);
	int cid;

	if (game_load_debug) {
		for (cid = 0; cid < NUM_SCHED_CLUSTERS; cid++)
			pr_info("glk: cid %d minfreq %d maxfreq %d\n",
				cid, glk_minfreq[cid], glk_maxfreq[cid]);
	}
	return ret;
}

static void set_next_freq(void *unused, unsigned long util, unsigned long freq,
			  unsigned long cap, unsigned long *next_freq,
			  struct cpufreq_policy *policy, bool *need_freq_update)
{
	unsigned long orig_freq;
	unsigned int target_freq = 0;

	if (!game_load_has_init)
		return;

	orig_freq = *next_freq;

	if (migt_affinity_only())
		return;

	if (!migt_enable()) {
		if (in_perf_mod) {
			int cid = per_cpu(load_info, policy->cpu).cid;
			unsigned long min_f;

			if (cid < 0 || cid >= NUM_SCHED_CLUSTERS)
				return;

			min_f = max_t(unsigned int, perf_min_freq[cid], policy->min);
			if (game_load_debug)
				pr_info("glk: min_freq %lu\n", min_f);
			*next_freq = max_t(unsigned long, min_f, *next_freq);
			if (*next_freq != orig_freq)
				*need_freq_update = true;
		} else if (*next_freq != orig_freq) {
			*need_freq_update = true;
		}
		return;
	}

	if (glk_enable() && game_load_has_init) {
		int prev = cur_history_items ? cur_history_items - 1 :
					       GLK_HISTORY_ITEMS - 1;
		int cid = per_cpu(load_info, policy->cpu).cid;
		unsigned int max_f, min_f;
		u64 period_ns;

		if (cid >= 0 && cid < NUM_SCHED_CLUSTERS) {
			/* Stock GLK compares min_f (upper) vs max_f (lower) */
			max_f = glk_maxfreq_limit ? glk_maxfreq[cid] : policy->max;
			min_f = glk_minfreq_limit ? glk_minfreq[cid] : policy->min;
			period_ns = game_load_history[prev].period;

			if (min_f >= max_f && period_ns >= 1000000ULL) {
				u64 period_ms = period_ns / 1000000ULL;
				unsigned long cap_orig = cpu_rq(policy->cpu)->cpu_capacity_orig;
				u64 glk_load;

				if (!glk_minfreq[cid])
					glk_minfreq[cid] = policy->min;

				if (period_ms > (u64)get_migt_thresh() * 2ULL) {
					if (policy->cur < min_f || !perf_mod)
						target_freq = min_f;
					else
						target_freq = policy->max;
				} else {
					glk_load = (game_load_history[prev].load[cid] * 100ULL) /
						   cap_orig;
					if (glk_load > glk_highspeed_load[cid]) {
						target_freq = min_f;
					} else if (glk_load < glk_lowspeed_load[cid]) {
						target_freq = max_f;
					} else {
						u64 calc = (glk_load * (min_f + (min_f >> 3))) / 100ULL;

						target_freq = clamp_t(u64, calc, max_f, min_f);
						if (game_load_debug)
							pr_info("glk: glk_load %llu, target_freq %d\n",
								glk_load, target_freq);
					}
				}
			}
		}
	}

	if (!target_freq) {
		target_freq = (unsigned int)*next_freq;
		if (glk_freq_limit_walt && glk_freq_limit_start && game_load_has_init) {
			int cid = per_cpu(load_info, policy->cpu).cid;
			unsigned int upper, lower;

			if (cid >= 0 && cid < NUM_SCHED_CLUSTERS) {
				upper = (glk_maxfreq_limit && !force_maxfreq_break) ?
					glk_maxfreq[cid] : policy->max;
				lower = glk_minfreq_limit ?
					glk_minfreq[cid] : policy->min;
				lower = max_t(unsigned int, lower, policy->min);
				if (!upper)
					upper = policy->max;
				target_freq = max_t(unsigned int, lower, target_freq);
				target_freq = min_t(unsigned int, upper, target_freq);
			}
		}
	}

	(void)flw_update_freq_enable();
	*next_freq = target_freq;
	if (*next_freq != orig_freq)
		*need_freq_update = true;
}

static int set_glk_load(const char *buf, const struct kernel_param *kp)
{
	return 0;
}

static int get_glk_load(char *buf, const struct kernel_param *kp)
{
	u64 loads[NUM_SCHED_CLUSTERS][5] = { { 0 } };
	u64 freqs[NUM_SCHED_CLUSTERS][GLK_FREQ_BUCKETS] = { { 0 } };
	int cnt = 0;
	int i, cid, cpu, j;

	for (i = 0; i < 5; i++) {
		for (cid = 0; cid < cluster_number && cid < NUM_SCHED_CLUSTERS; cid++) {
			for_each_cpu(cpu, &cluster_cpumask[cid])
				loads[cid][i] += per_cpu(load_info, cpu).items[i].total;
			if (cnt != PAGE_SIZE)
				cnt += scnprintf(buf + cnt, PAGE_SIZE - cnt, "%llu ",
						loads[cid][i] / 1000000ULL);
		}
	}

	for (cid = 0; cid < cluster_number && cid < NUM_SCHED_CLUSTERS; cid++) {
		for (j = 0; j < GLK_FREQ_BUCKETS; j++) {
			for_each_cpu(cpu, &cluster_cpumask[cid]) {
				struct glk_cfreq_stat *st = &per_cpu(cfreq, cpu);

				if (st->freq[j])
					freqs[cid][j] += st->cnt[j];
			}
			if (freqs[cid][j] && cnt != PAGE_SIZE)
				cnt += scnprintf(buf + cnt, PAGE_SIZE - cnt,
						"%d %d %llu ", cid, j,
						freqs[cid][j]);
		}
	}

	return cnt;
}

static const struct kernel_param_ops param_ops_glk_load = {
	.set = set_glk_load,
	.get = get_glk_load,
};

module_param_cb(game_load, &param_ops_glk_load, NULL, 0644);

int game_load_init(void)
{
	cpumask_t remain, mask;
	int cpu, i, cid = 0;

	cpumask_copy(&remain, cpu_possible_mask);
	for_each_cpu(cpu, &remain) {
		if (cid >= NUM_SCHED_CLUSTERS)
			break;
		cpumask_clear(&mask);
		mi_cpu_coregroup_mask(cpu, &mask);
		if (cpumask_first(&mask) != cpu)
			continue;
		for_each_cpu(i, &mask) {
			per_cpu(load_info, i).cid = cid;
			spin_lock_init(&per_cpu(load_info, i).lock);
		}
		cpumask_copy(&cluster_cpumask[cid], &mask);
		cpumask_andnot(&remain, &remain, &mask);
		cid++;
	}
	cluster_number = cid;

	WARN_ON(game_load_header);
	game_load_header = register_sysctl("migt/glk", game_load_table);

	register_oem_freq_hook(set_next_freq);
	game_load_has_init = true;
	pr_err("glk: game load init success\n");
	return 0;
}
EXPORT_SYMBOL_GPL(game_load_init);

void game_load_exit(void)
{
	game_load_has_init = false;
	unregister_oem_freq_hook();
	if (game_load_header)
		unregister_sysctl_table(game_load_header);
	game_load_header = NULL;
	pr_info("glk: game load exit success\n");
}
EXPORT_SYMBOL_GPL(game_load_exit);
