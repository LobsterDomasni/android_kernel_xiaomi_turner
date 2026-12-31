// SPDX-License-Identifier: GPL-2.0
/*
 * Xiaomi MIGT (MIUI Game Turbo) core module
 * Reconstructed for Redmi K Pad / Xiaomi Pad Mini (turner, MT6991)
 */

#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/init.h>
#include <linux/cpu.h>
#include <linux/cpufreq.h>
#include <linux/cpumask.h>
#include <linux/pm_qos.h>
#include <linux/hrtimer.h>
#include <linux/ktime.h>
#include <linux/jiffies.h>
#include <linux/workqueue.h>
#include <linux/miscdevice.h>
#include <linux/fs.h>
#include <linux/ioctl.h>
#include <linux/proc_fs.h>
#include <linux/seq_file.h>
#include <linux/pid.h>
#include <linux/cred.h>
#include <linux/sched.h>
#include <linux/sched/signal.h>
#include <linux/sched/task.h>
#include <linux/topology.h>
#include <linux/spinlock.h>
#include <linux/string.h>
#include <linux/slab.h>
#include <linux/uaccess.h>

#include <linux/sched/cputime.h>
#include "sched.h"
#include "migt_internal.h"

#define MIGT_NAME "migt"
#define MAX_CEILING_USERS 10

struct migt_boost_info {
	int cpu;
	unsigned int min_freq;
	unsigned int boost_freq;
	unsigned int max_freq;
	unsigned int ceiling_freq;
};

struct ceiling_user_list {
	int uids[MAX_CEILING_USERS];
	int nr;
};

/* Module parameters & globals */
static unsigned int perf_mod = 1;
module_param(perf_mod, uint, 0644);

static unsigned int first_lunch_fps = 100;
module_param(first_lunch_fps, uint, 0644);

static unsigned int ceiling_slack_ms = 1000;
module_param(ceiling_slack_ms, uint, 0644);

static unsigned int ceiling_from_user;
module_param(ceiling_from_user, uint, 0644);

static unsigned int high_resolution_enable = 1;
module_param(high_resolution_enable, uint, 0644);

static unsigned int migt_debug;
module_param(migt_debug, uint, 0644);

static unsigned int migt_ms = 50;
module_param(migt_ms, uint, 0644);

static int set_positive_uint(const char *buf, const struct kernel_param *kp)
{
	return param_set_uint_minmax(buf, kp, 1, INT_MAX);
}

static const struct kernel_param_ops positive_uint_ops = {
	.set = set_positive_uint,
	.get = param_get_uint,
};

static unsigned int migt_thresh = 18;
module_param_cb(migt_thresh, &positive_uint_ops, &migt_thresh, 0644);

static unsigned int itask_detect_interval = 5000;
module_param_cb(itask_detect_interval, &positive_uint_ops, &itask_detect_interval, 0644);

static unsigned int over_thresh_count;
module_param(over_thresh_count, uint, 0644);

static unsigned int boost_policy;
module_param(boost_policy, uint, 0644);

static unsigned int cpu_boost_cycle = 10;
module_param(cpu_boost_cycle, uint, 0644);

static unsigned int render_update = 1;
module_param(render_update, uint, 0644);

static unsigned int force_cluster_sched_enable;
module_param(force_cluster_sched_enable, uint, 0644);

static unsigned int migt_viptask_thresh = 50;
module_param(migt_viptask_thresh, uint, 0644);

static unsigned int fps_mexec_update_policy;
module_param(fps_mexec_update_policy, uint, 0644);

static unsigned int fps_variance_ratio = 10;
module_param(fps_variance_ratio, uint, 0644);

unsigned int enable_pkg_monitor = 1;
module_param(enable_pkg_monitor, uint, 0644);

unsigned int set_render_as_stask;
module_param(set_render_as_stask, uint, 0644);

unsigned int stask_candidate_num = 2;
module_param(stask_candidate_num, uint, 0644);

unsigned int vip_task_max_num = 15;
module_param(vip_task_max_num, uint, 0644);

unsigned int ip_task_max_num;
module_param(ip_task_max_num, uint, 0644);

unsigned int need_reset_runtime_everytime;
module_param(need_reset_runtime_everytime, uint, 0644);

unsigned int force_reset_runtime;
module_param(force_reset_runtime, uint, 0644);

unsigned int force_forbidden_walt_lb;
module_param(force_forbidden_walt_lb, uint, 0644);

unsigned int force_viptask_select_rq;
module_param(force_viptask_select_rq, uint, 0644);

unsigned int glk_disable = 1;
module_param(glk_disable, uint, 0644);

unsigned int glk_fbreak_enable;
module_param(glk_fbreak_enable, uint, 0644);

unsigned int glk_freq_limit_start;
module_param(glk_freq_limit_start, uint, 0644);

unsigned int glk_freq_limit_walt;
module_param(glk_freq_limit_walt, uint, 0644);

unsigned int glk_maxfreq[NUM_SCHED_CLUSTERS];
static int glk_maxfreq_nr;
module_param_array(glk_maxfreq, uint, &glk_maxfreq_nr, 0644);

unsigned int glk_minfreq[NUM_SCHED_CLUSTERS];
static int glk_minfreq_nr;
module_param_array(glk_minfreq, uint, &glk_minfreq_nr, 0644);

unsigned int gtask_override_schedboost;
module_param(gtask_override_schedboost, uint, 0644);

static unsigned int affinity_only;
module_param(affinity_only, uint, 0644);

unsigned int glk_mqs;
module_param(glk_mqs, uint, 0644);

unsigned int vip_task_schedboost;

int stask_prefer_cluster = -1;
int render_prefer_cluster = -1;
int vip_prefer_cluster = -1;
int ip_prefer_cluster = -1;

/* Per-CPU state */
static DEFINE_PER_CPU(struct migt_boost_info, migt_info);
static DEFINE_PER_CPU(struct freq_qos_request, qos_req_min);
static DEFINE_PER_CPU(struct freq_qos_request, qos_req_max);

/* Internal runtime state */
static int last_traced_uid;
static u64 last_update_time;
static unsigned int sys_migt_count;
static u64 migt_monitor_thresh;
static bool migt_boost_flag;
static bool migt_enabled;
static u64 migt_fast_div;
static spinlock_t migt_lock;
static struct work_struct irq_boost_work;
static struct hrtimer vtask_timer;
static struct hrtimer hrtimer;
static struct workqueue_struct *migt_wq;
static struct proc_dir_entry *migt_dir;
static struct proc_dir_entry *exec_buckets_entry;
static struct delayed_work migt_work;
static struct delayed_work migt_rem;
static struct delayed_work ceiling_work;
static struct delayed_work ceiling_rem;
static bool ceiling_freq_limit_work;
static unsigned long ceiling_next_update;
static bool ceiling_enable;
static int last_ui_traced_uid;
static int boost_cycle;
static struct ceiling_user_list ceiling_users;
static int render_pid = -1;
static cpumask_t cpus_visit;

static struct {
	bool flag;
} vtask_boost;

static int update_policy_online(int force);
static void finish_freq_qos_workfn(struct work_struct *work);
static DECLARE_WORK(finish_freq_qos_work, finish_freq_qos_workfn);
static int migt_freq_qos_init(struct notifier_block *nb, unsigned long val, void *data);

static struct notifier_block init_freq_qos_notifier = {
	.notifier_call = migt_freq_qos_init,
};

int migt_enable(void)
{
	return boost_policy;
}

int migt_affinity_only(void)
{
	return affinity_only;
}

void mi_cpu_coregroup_mask(int cpu, struct cpumask *mask)
{
	int cid;
	int i;

	if (cpu >= nr_cpu_ids)
		return;

	cid = cpu_topology[cpu].cluster_id;
	if (cid == -1)
		return;

	for_each_possible_cpu(i) {
		if (cpu_topology[i].cluster_id == cid)
			cpumask_set_cpu(i, mask);
	}
}

void update_freq_limit(void)
{
}

int get_cur_render_uid(void)
{
	return last_traced_uid;
}

int package_runtime_should_stop(void)
{
	return boost_policy == NO_MIGT;
}

unsigned int get_migt_thresh(void)
{
	return migt_thresh;
}

void migt_hook(struct task_struct *p, int cpu, int flag, u64 wallclock, u64 delta)
{
	static unsigned int old_migt_thresh;
	struct gt_task *gt_tsk;
	struct mi_task_struct *mi_tsk;
	u64 now = fas_sched_clock();
	u64 elapsed;
	u64 cur_exec;
	unsigned int idx, i;

	gt_tsk = get_gt_task(p);
	if (!gt_tsk)
		return;

	if (boost_policy < MIGT_2_0)
		return;

	if (boost_policy == MIGT_3_0 || glk_mqs) {
		u64 scaled = scale_exec_time(delta, cpu_rq(cpu));

		game_load_update(p, scaled, cpu);
	}

	mi_tsk = container_of(gt_tsk, struct mi_task_struct, migt);
	if (mi_tsk->owner_uid < USER_PKG_MIN_UID)
		return;

	if (mi_tsk->owner_uid != last_traced_uid)
		return;

	elapsed = now > last_update_time ? now - last_update_time : 0;

	if (gt_tsk->migt_count != sys_migt_count) {
		u64 max_cap;

		if (!old_migt_thresh || old_migt_thresh != migt_thresh) {
			old_migt_thresh = migt_thresh;
			migt_fast_div = 10000 / (int)migt_thresh;
			migt_monitor_thresh = ((s64)migt_thresh * 1000000LL *
					       migt_viptask_thresh) / 100;
		}

		if (delta > elapsed) {
			gt_tsk->fps_exec += delta - elapsed;
			delta = elapsed;
		}

		max_cap = (u64)migt_thresh * 2ULL * 1000000ULL;
		cur_exec = gt_tsk->fps_exec < max_cap ? gt_tsk->fps_exec : max_cap;

		if (gt_tsk->fps_exec_est)
			gt_tsk->fps_exec_est = (gt_tsk->fps_exec_est + cur_exec) >> 1;
		else
			gt_tsk->fps_exec_est = cur_exec;

		if (gt_tsk->fps_exec > migt_monitor_thresh) {
			if (fps_mexec_update_policy == 0)
				gt_tsk->fps_mexec += 1;
			else if (fps_mexec_update_policy == 1)
				gt_tsk->fps_mexec = (gt_tsk->fps_mexec + gt_tsk->fps_exec) >> 1;
			else if (gt_tsk->fps_exec > gt_tsk->fps_mexec)
				gt_tsk->fps_mexec = gt_tsk->fps_exec;
		}

		if (!migt_fast_div)
			migt_fast_div = 10000U / migt_thresh;

		idx = (unsigned int)((migt_fast_div * gt_tsk->fps_exec) / NSEC_PER_SEC) %
		      NUM_MIGT_BUCKETS;
		for (i = 0; i <= idx; i++)
			gt_tsk->bucket[i]++;

		gt_tsk->fps_exec = 0;
		gt_tsk->migt_count = sys_migt_count;
	}

	gt_tsk->fps_exec += delta;

	if (!migt_fast_div)
		migt_fast_div = 10000U / migt_thresh;

	idx = (unsigned int)((migt_fast_div * gt_tsk->fps_exec) / NSEC_PER_SEC) %
	      NUM_MIGT_BUCKETS;

	if (fps_variance_ratio * gt_tsk->bucket[idx] < gt_tsk->bucket[0] &&
	    !migt_boost_flag &&
	    game_ip_task(p) &&
	    gt_tsk->fps_exec > migt_monitor_thresh &&
	    !affinity_only) {
		if (spin_trylock(&migt_lock)) {
			if (!migt_boost_flag)
				vtask_boost.flag = true;
			migt_boost_flag = true;
			spin_unlock(&migt_lock);
		}
		if (vtask_boost.flag &&
		    !work_pending(&irq_boost_work) &&
		    !hrtimer_active(&vtask_timer)) {
			hrtimer_start_range_ns(&vtask_timer, 0, 0, HRTIMER_MODE_REL);
		}
	}
}

static enum hrtimer_restart do_boost_work(struct hrtimer *timer)
{
	if (!work_pending(&irq_boost_work))
		queue_work(migt_wq, &irq_boost_work);
	return HRTIMER_NORESTART;
}

static void do_migt(struct work_struct *work)
{
	int cpu;
	bool was_pending = cancel_delayed_work_sync(&migt_rem);

	if (migt_debug)
		pr_err("migt: migt boost start....%d %llu", __LINE__,
		       ktime_to_ms(ktime_get()));

	vip_task_schedboost = 1;
	if (!was_pending)
		core_ctl_set_boost(true);
	glk_maxfreq_break(true);

	for_each_possible_cpu(cpu) {
		struct migt_boost_info *info = &per_cpu(migt_info, cpu);

		info->min_freq = info->boost_freq;
	}

	if (!affinity_only)
		update_policy_online(0);

	queue_delayed_work(migt_wq, &migt_rem, msecs_to_jiffies(migt_ms));
	boost_cycle = cpu_boost_cycle;
}

static void do_migt_rem(struct work_struct *work)
{
	int cpu, ret;

	if (--boost_cycle >= 1) {
		queue_delayed_work(migt_wq, &migt_rem, msecs_to_jiffies(migt_ms));
		glk_force_maxfreq_break(true);
		return;
	}

	glk_force_maxfreq_break(false);

	if (migt_debug)
		pr_err("migt: migt boost end...%d %llu", __LINE__,
		       ktime_to_ms(ktime_get()));

	glk_maxfreq_break(false);

	for_each_possible_cpu(cpu) {
		struct migt_boost_info *info = &per_cpu(migt_info, cpu);

		info->min_freq = 0;
	}

	ret = update_policy_online(1);
	core_ctl_set_boost(false);
	if (ret) {
		/* An offline cluster may have lost its leader. Drop stale MIN
		 * requests directly instead of re-arming boost on idle CPUs.
		 */
		cpus_read_lock();
		for_each_possible_cpu(cpu) {
			struct freq_qos_request *req = &per_cpu(qos_req_min, cpu);

			if (freq_qos_request_active(req) && READ_ONCE(req->pnode.prio) > 0)
				freq_qos_update_request(req, 0);
		}
		cpus_read_unlock();
	}

	vip_task_schedboost = 0;
}

static void do_ceiling_limit(struct work_struct *work)
{
	int i, n, cpu;

	if (!ceiling_freq_limit_work) {
		n = ceiling_users.nr < MAX_CEILING_USERS ?
		    ceiling_users.nr : MAX_CEILING_USERS;
		for (i = 0; i < n; i++) {
			if (ceiling_users.uids[i] == last_traced_uid) {
				ceiling_freq_limit_work = true;
				break;
			}
		}
		if (!ceiling_freq_limit_work)
			return;
	}

	if (migt_debug)
		pr_err("migt: migt trigger_ceiling_limit ....%d %llu\n",
		       __LINE__, ktime_to_ms(ktime_get()));

	if (!ceiling_from_user)
		return;

	for_each_possible_cpu(cpu) {
		struct migt_boost_info *info = &per_cpu(migt_info, cpu);

		info->max_freq = info->ceiling_freq;
	}

	if (!affinity_only)
		update_policy_online(0);
}

static void do_ceiling_rem(struct work_struct *work)
{
	int cpu;

	if (!ceiling_freq_limit_work)
		return;

	if (migt_debug == 1)
		pr_err("migt: migt do ceiling_rem....%d %llu",
		       __LINE__, ktime_to_ms(ktime_get()));

	for_each_possible_cpu(cpu) {
		struct migt_boost_info *info = &per_cpu(migt_info, cpu);

		info->max_freq = INT_MAX;
	}

	update_policy_online(1);
	ceiling_freq_limit_work = false;
}

static void find_energy_hook(struct task_struct *p, bool *is_vip)
{
	wake_render(p);
	if (*is_vip)
		*is_vip = true;
	else
		*is_vip = !!game_vip_task(p);
}

static void walt_get_indicies_hook(struct task_struct *p, int *start_index,
				   int *order_index, int flag, bool *is_gt)
{
	if (!boost_policy)
		return;

	if (force_cluster_sched_enable)
		*order_index = 0;

	if (game_super_task(p)) {
		if (stask_prefer_cluster >= 0) {
			if (stask_prefer_cluster >= NUM_SCHED_CLUSTERS)
				stask_prefer_cluster = NUM_SCHED_CLUSTERS - 1;
			*start_index = stask_prefer_cluster;
			*order_index = 0;
		} else {
			*start_index = 1;
		}
		*is_gt = true;
		return;
	}

	if (game_stask_pipeline(p) && ui_run_cpu >= 0) {
		*start_index = get_cluster_type(ui_run_cpu);
		*is_gt = true;
		return;
	}

	if (is_render_thread(p)) {
		if (render_prefer_cluster >= 0) {
			*start_index = render_prefer_cluster;
			*order_index = 0;
		} else {
			*start_index = 1;
		}
		*is_gt = true;
		return;
	}

	if (game_render_pipeline(p) && render_run_cpu >= 0) {
		*start_index = get_cluster_type(render_run_cpu);
		*is_gt = true;
		return;
	}

	if (game_vip_task(p)) {
		if (vip_prefer_cluster >= 0) {
			*start_index = vip_prefer_cluster;
		} else {
			*start_index = 1;
			if (render_run_cpu >= 0) {
				int cid = get_cluster_type(render_run_cpu);

				*start_index = (cid == BIG_CLUSTER) ? 1 : cid;
			}
		}
		*is_gt = true;
		return;
	}

	if (game_ip_task(p) && ip_prefer_cluster >= 0) {
		*start_index = ip_prefer_cluster;
		*is_gt = true;
		return;
	}

	*is_gt = false;
}

static int set_migt_freq(const char *buf, const struct kernel_param *kp)
{
	unsigned int cpu, freq, values[NR_CPUS];
	cpumask_t changed;
	char *str, *pos, *token;
	bool enabled = false;
	bool is_ceiling = strstr(kp->name, "migt_ceiling_freq") != NULL;
	int ret = -EINVAL;

	if (!buf || !*buf)
		return -EINVAL;
	str = kstrdup(buf, GFP_KERNEL);
	if (!str)
		return -ENOMEM;
	pos = strim(str);
	cpumask_clear(&changed);
	if (!strchr(pos, ':')) {
		if (kstrtouint(pos, 10, &freq))
			goto out;
		for_each_possible_cpu(cpu) {
			values[cpu] = freq;
			cpumask_set_cpu(cpu, &changed);
		}
	} else {
		while ((token = strsep(&pos, " \t"))) {
			char *number;

			if (!*token)
				continue;
			number = strsep(&token, ":");
			if (!token || kstrtouint(number, 10, &cpu) ||
			    cpu >= nr_cpu_ids || !cpu_possible(cpu) ||
			    kstrtouint(token, 10, &values[cpu]))
				goto out;
			cpumask_set_cpu(cpu, &changed);
		}
	}

	/* Commit only after every CPU and frequency has been parsed. */
	for_each_possible_cpu(cpu) {
		struct migt_boost_info *info = &per_cpu(migt_info, cpu);

		if (cpumask_test_cpu(cpu, &changed)) {
			if (is_ceiling)
				WRITE_ONCE(info->ceiling_freq, values[cpu]);
			else
				WRITE_ONCE(info->boost_freq, values[cpu]);
		}
		enabled |= !!READ_ONCE(info->boost_freq);
	}
	WRITE_ONCE(migt_enabled, enabled);
	ret = 0;
out:
	kfree(str);
	return ret;
}

static int get_migt_freq(char *buf, const struct kernel_param *kp)
{
	int cnt = 0, cpu;
	bool is_ceiling;
	size_t len = strlen(kp->name);

	(void)strnstr(kp->name, "migt_freq", len);
	is_ceiling = !!strnstr(kp->name, "migt_ceiling_freq", len);

	for_each_possible_cpu(cpu) {
		unsigned int freq = is_ceiling ?
				    per_cpu(migt_info, cpu).ceiling_freq :
				    per_cpu(migt_info, cpu).boost_freq;

		cnt += scnprintf(buf + cnt, PAGE_SIZE - cnt, "%d:%u ", cpu, freq);
	}
	cnt += scnprintf(buf + cnt, PAGE_SIZE - cnt, "\n");
	return cnt;
}

static const struct kernel_param_ops param_ops_migt_freq = {
	.set = set_migt_freq,
	.get = get_migt_freq,
};

module_param_cb(migt_freq, &param_ops_migt_freq, NULL, 0644);
module_param_cb(migt_ceiling_freq, &param_ops_migt_freq, NULL, 0644);

static int set_migt_flag(const char *buf, const struct kernel_param *kp)
{
	int pid_val = 0;
	struct pid *pid;
	struct task_struct *p;
	size_t len;

	if (sscanf(buf, "%d", &pid_val) != 1)
		return -EINVAL;

	pid = find_get_pid(pid_val);
	if (!pid) {
		pr_err("migt: %s fail to find_get_pid\n", __func__);
		return -EINVAL;
	}

	p = get_pid_task(pid, PIDTYPE_PID);
	put_pid(pid);
	if (!p)
		return -ESRCH;
	len = strlen(kp->name);

	if (strnstr(kp->name, "add_vip_group", len))
		user_set_game_vip(p, true);
	if (strnstr(kp->name, "add_ip_group", len))
		user_set_game_ip(p, true);
	if (strnstr(kp->name, "clean_user_group", len)) {
		user_set_game_vip(p, false);
		user_set_game_ip(p, false);
	}

	put_task_struct(p);
	return 0;
}

static int get_migt_flag(char *buf, const struct kernel_param *kp)
{
	return 0;
}

static const struct kernel_param_ops param_ops_migt_flag = {
	.set = set_migt_flag,
	.get = get_migt_flag,
};

module_param_cb(add_ip_group, &param_ops_migt_flag, NULL, 0644);
module_param_cb(add_vip_group, &param_ops_migt_flag, NULL, 0644);
module_param_cb(clean_user_group, &param_ops_migt_flag, NULL, 0644);

static int exec_buckets_set(const char *buf, const struct kernel_param *kp)
{
	return 0;
}

static const char *task_role_str(struct task_struct *t)
{
	if (game_super_task(t))
		return "sup ";
	if (is_render_thread(t))
		return "ren ";
	if (is_uuser_set_vip(t))
		return "uvip";
	if (is_uuser_set_ip(t))
		return "uip ";
	if (game_vip_task(t))
		return "vip ";
	if (game_ip_task(t))
		return "imp ";
	return "nor ";
}

static int exec_buckets_get(char *buf, const struct kernel_param *kp)
{
	struct task_struct *p, *t;
	int cnt = 0;

	rcu_read_lock();
	for_each_process(p) {
		uid_t uid = from_kuid(&init_user_ns, task_uid(p));

		if (uid != show_traced_uid)
			continue;

		for_each_thread(p, t) {
			if (!get_gt_task(t))
				continue;
			if (!mi_vip_task(t))
				continue;
			cnt += scnprintf(buf + cnt, PAGE_SIZE - cnt, "%5d,%16s ",
					t->pid, t->comm);
			cnt += scnprintf(buf + cnt, PAGE_SIZE - cnt, "%s %c\n",
					task_role_str(t),
					mi_vip_task(t) ? 'v' : 'c');
		}
	}
	rcu_read_unlock();
	return cnt;
}

static const struct kernel_param_ops param_ops_exec_buckets = {
	.set = exec_buckets_set,
	.get = exec_buckets_get,
};

module_param_cb(exec_buckets, &param_ops_exec_buckets, NULL, 0644);

static int set_prefer_cluster_with_check(const char *buf,
					 const struct kernel_param *kp)
{
	int val = 0;

	if (sscanf(buf, "%d", &val) != 1)
		return -EINVAL;

	if (val < -1 || val >= NUM_SCHED_CLUSTERS) {
		pr_err("migt: set prefer cluster error, not allowed: %d\n", val);
		return -EINVAL;
	}

	return param_set_int(buf, kp);
}

static const struct kernel_param_ops param_ops_prefer_cluster = {
	.set = set_prefer_cluster_with_check,
	.get = param_get_int,
};

module_param_cb(stask_prefer_cluster, &param_ops_prefer_cluster,
		&stask_prefer_cluster, 0644);
module_param_cb(render_prefer_cluster, &param_ops_prefer_cluster,
		&render_prefer_cluster, 0644);
module_param_cb(vip_prefer_cluster, &param_ops_prefer_cluster,
		&vip_prefer_cluster, 0644);
module_param_cb(ip_prefer_cluster, &param_ops_prefer_cluster,
		&ip_prefer_cluster, 0644);

static int update_policy_online(int force)
{
	int cpu, cluster_idx = 0;
	int ret = 0;
	cpumask_t mask;

	cpumask_clear(&mask);
	cpus_read_lock();
	for_each_possible_cpu(cpu) {
		int first_online;
		struct cpufreq_policy *policy;
		struct migt_boost_info *info;
		unsigned int min_f, max_f;

		if (!cpu_online(cpu))
			ret = 1;

		cpumask_clear(&mask);
		mi_cpu_coregroup_mask(cpu, &mask);
		cpumask_and(&mask, &mask, cpu_online_mask);
		first_online = cpumask_first(&mask);
		if (first_online != cpu)
			continue;

		if (!force) {
			if (boost_policy == MIGT_2_0 || boost_policy == MIGT_3_0) {
				if (cluster_idx == 0) {
					cluster_idx++;
					continue;
				}
			} else if (boost_policy == MIGT_1_0) {
				if (cluster_idx != 1) {
					cluster_idx++;
					continue;
				}
			} else {
				cluster_idx++;
				continue;
			}
		}

		info = &per_cpu(migt_info, cpu);
		min_f = info->min_freq;
		max_f = info->max_freq;

		policy = cpufreq_cpu_get(cpu);
		if (!policy) {
			cluster_idx++;
			continue;
		}

		if (freq_qos_update_request(&per_cpu(qos_req_min, policy->cpu), min_f) < 0 ||
		    freq_qos_update_request(&per_cpu(qos_req_max, policy->cpu), max_f) < 0) {
			cpufreq_cpu_put(policy);
			ret = 1;
			break;
		}

		cpufreq_cpu_put(policy);
		cluster_idx++;
	}
	cpus_read_unlock();

	return (ret || !force) ? 1 : 0;
}

static int migt_freq_qos_init(struct notifier_block *nb, unsigned long val, void *data)
{
	int cpu, ret;
	struct cpufreq_policy *policy;

	if (val != CPUFREQ_CREATE_POLICY)
		return 0;

	for_each_present_cpu(cpu) {
		policy = cpufreq_cpu_get(cpu);
		if (!policy) {
			pr_err("migt: %s: Failed to get cpufreq policy for cpu%d\n",
			       __func__, cpu);
			ret = -EAGAIN;
			goto err_remove;
		}

		cpumask_andnot(&cpus_visit, &cpus_visit, policy->related_cpus);

		ret = freq_qos_add_request(&policy->constraints,
					   &per_cpu(qos_req_min, cpu),
					   FREQ_QOS_MIN, 0);
		if (ret < 0) {
			pr_err("migt: %s: Failed to add min freq constraint (%d)\n",
			       __func__, ret);
			cpufreq_cpu_put(policy);
			goto err_remove;
		}

		ret = freq_qos_add_request(&policy->constraints,
					   &per_cpu(qos_req_max, cpu),
					   FREQ_QOS_MAX, INT_MAX);
		if (ret < 0) {
			pr_err("migt: %s: Failed to add max freq constraint (%d)\n",
			       __func__, ret);
			cpufreq_cpu_put(policy);
			goto err_remove;
		}

		cpufreq_cpu_put(policy);
	}

	if (cpumask_empty(&cpus_visit))
		schedule_work(&finish_freq_qos_work);

	return 0;

err_remove:
	for_each_present_cpu(cpu) {
		struct freq_qos_request *req;

		req = &per_cpu(qos_req_min, cpu);
		if (freq_qos_request_active(req))
			freq_qos_remove_request(req);
		req = &per_cpu(qos_req_max, cpu);
		if (freq_qos_request_active(req))
			freq_qos_remove_request(req);
	}
	return ret;
}

static void finish_freq_qos_workfn(struct work_struct *work)
{
	cpufreq_unregister_notifier(&init_freq_qos_notifier,
				    CPUFREQ_POLICY_NOTIFIER);
	pr_err("migt: finish_freq_qos_workfn!");
}

static int exec_buckets_show(struct seq_file *m, void *v)
{
	int target_uid = *(int *)m->private;
	struct task_struct *p, *t;
	struct gt_task *gt;
	int i;

	rcu_read_lock();
	for_each_process(p) {
		uid_t uid = from_kuid(&init_user_ns, task_uid(p));

		if (uid != target_uid)
			continue;

		seq_printf(m, "traced_uid: %d\n", target_uid);
		for_each_thread(p, t) {
			gt = get_gt_task(t);
			if (!gt)
				continue;
			seq_printf(m, "%5d,%16s buckests:{", t->pid, t->comm);
			for (i = 0; i < NUM_MIGT_BUCKETS; i++)
				seq_printf(m, " %8d", gt->bucket[i]);
			seq_printf(m, "  } %s %c\n",
				   task_role_str(t),
				   mi_vip_task(t) ? 'v' : 'c');
		}
	}
	rcu_read_unlock();
	return 0;
}

static int exec_buckets_open(struct inode *inode, struct file *file)
{
	int ret = single_open(file, exec_buckets_show, NULL);

	if (!ret) {
		struct seq_file *m = file->private_data;

		m->private = &show_traced_uid;
	}
	return ret;
}

static const struct proc_ops exec_buckets_fops = {
	.proc_open = exec_buckets_open,
	.proc_read = seq_read,
	.proc_lseek = seq_lseek,
	.proc_release = single_release,
};

static long migt_ioctl(struct file *file, unsigned int cmd, unsigned long arg)
{
	int uid = from_kuid(&init_user_ns, current_uid());
	unsigned int nr = _IOC_NR(cmd);

	if (!boost_policy)
		return 0;

	if (migt_debug)
		pr_err("migt: migt boost comming. uid %d %d %d %llu",
		       uid, __LINE__, nr, ktime_to_ms(ktime_get()));

	switch (nr) {
	case 1: {
		struct mi_task_struct *mi_tsk;
		unsigned int thresh;
		u64 now;

		uid = from_kuid(&init_user_ns, current_uid());
		if (uid != last_traced_uid || uid != get_foreground_uid()) {
			if (ceiling_freq_limit_work) {
				cancel_delayed_work_sync(&ceiling_rem);
				ceiling_next_update = jiffies;
				queue_delayed_work(migt_wq, &ceiling_rem, 1);
			}
			reset_render_info(RENDER_QUEUE_THREAD);
			reset_render_info(RENDER_DEQUEUE_THREAD);
			sys_migt_count = 0;
			if (boost_policy == MIGT_3_0 || glk_mqs)
				game_load_reset();
			last_traced_uid = uid;
			force_reset_runtime = 1;
			show_traced_uid = uid;
			if (boost_policy)
				set_foreground_app(uid);
		}

		update_render_info(current, RENDER_QUEUE_THREAD);

		if (!migt_enabled || !boost_policy)
			return 0;

		thresh = migt_thresh;
		mi_tsk = get_mi_task_struct(current);
		if (mi_tsk)
			mi_tsk->touch_jif = jiffies;

		sys_migt_count++;
		if (sys_migt_count > first_lunch_fps && boost_policy >= MIGT_2_0) {
			if ((sys_migt_count % itask_detect_interval == 0) ||
			    current->pid != render_pid) {
				glk_freq_limit_start = 1;
				if (current->pid != render_pid) {
					if (migt_debug)
						pr_info("migt: render pid change from %d to %d\n",
							render_pid, current->pid);
					if (render_update)
						add_work_to_migt(from_kuid(&init_user_ns,
									   current_uid()));
				} else {
					add_work_to_migt(from_kuid(&init_user_ns,
								   current_uid()));
				}
			}
		}

		if (sys_migt_count <= first_lunch_fps)
			glk_freq_limit_start = 0;

		render_pid = current->pid;
		now = fas_sched_clock();
		if (now - last_update_time >= (u64)migt_thresh * 1000000ULL)
			over_thresh_count++;

		last_update_time = now;
		migt_boost_flag = false;
		boost_cycle = 0;

		if (ceiling_freq_limit_work &&
		    time_after(jiffies, ceiling_next_update)) {
			ceiling_next_update = jiffies +
					      msecs_to_jiffies(ceiling_slack_ms >> 1);
			cancel_delayed_work_sync(&ceiling_rem);
			queue_delayed_work(migt_wq, &ceiling_rem,
					   msecs_to_jiffies(ceiling_slack_ms));
		}

		switch (boost_policy) {
		case NO_MIGT:
		case MIGT_2_0:
			break;
		case MIGT_3_0:
			game_load_history_update(sys_migt_count);
			if (ceiling_enable)
				queue_delayed_work(migt_wq, &ceiling_work, 1);
			thresh = migt_thresh + (migt_thresh >> 1);
			fallthrough;
		case MIGT_1_0:
			if (high_resolution_enable) {
				if (hrtimer_active(&hrtimer))
					hrtimer_cancel(&hrtimer);
				hrtimer_start_range_ns(&hrtimer,
						       (s64)thresh * 1000000LL,
						       0, HRTIMER_MODE_REL);
			} else {
				cancel_delayed_work_sync(&migt_work);
				queue_delayed_work(migt_wq, &migt_work,
						   msecs_to_jiffies(thresh));
			}
			break;
		default:
			pr_err("migt: invalid version number %d\n", boost_policy);
			break;
		}
		break;
	}
	case 3:
		update_render_info(current, RENDER_DEQUEUE_THREAD);
		break;
	case 4: {
		int i, n;
		int cur_uid = last_traced_uid;

		ceiling_enable = true;
		n = ceiling_users.nr < MAX_CEILING_USERS ?
		    ceiling_users.nr : MAX_CEILING_USERS;

		if (migt_debug) {
			printk("--------ceiling_user list--------\n");
			for (i = 0; i < n; i++)
				printk("%d ", ceiling_users.uids[i]);
		}

		for (i = 0; i < n; i++) {
			if (ceiling_users.uids[i] == cur_uid)
				return 0;
		}

		if (migt_debug)
			printk("\nadd uid %d to ceiling users\n", cur_uid);

		if (ceiling_users.nr < MAX_CEILING_USERS) {
			ceiling_users.uids[ceiling_users.nr++] = cur_uid;
		} else {
			for (i = 0; i < n - 1; i++)
				ceiling_users.uids[i] = ceiling_users.uids[i + 1];
			ceiling_users.uids[MAX_CEILING_USERS - 1] = cur_uid;
		}
		break;
	}
	case 8:
		if (uid != last_ui_traced_uid) {
			if (boost_policy == MIGT_2_0)
				frame_load_reset();
			last_ui_traced_uid = uid;
		}
		break;
	default:
		break;
	}

	return 0;
}

static int migt_mmap(struct file *file, struct vm_area_struct *vma)
{
	return 0;
}

static bool migt_ready;
static int migt_open(struct inode *inode, struct file *file)
{
	return smp_load_acquire(&migt_ready) ? 0 : -EAGAIN;
}

static int migt_release(struct inode *inode, struct file *file)
{
	return 0;
}

static const struct file_operations migt_fops = {
	.owner = THIS_MODULE,
	.unlocked_ioctl = migt_ioctl,
	.compat_ioctl = migt_ioctl,
	.mmap = migt_mmap,
	.open = migt_open,
	.release = migt_release,
};

static struct miscdevice migt_misc = {
	.minor = MISC_DYNAMIC_MINOR,
	.name = MIGT_NAME,
	.fops = &migt_fops,
};

static int migt_freq_qos_request_init_first(void)
{
	int cpu, ret;
	struct cpufreq_policy *policy;

	cpumask_copy(&cpus_visit, cpu_possible_mask);

	for_each_present_cpu(cpu) {
		policy = cpufreq_cpu_get(cpu);
		if (!policy) {
			pr_err("migt: %s: Failed to get cpufreq policy for cpu%d\n",
			       __func__, cpu);
			ret = -EAGAIN;
			goto err_remove;
		}

		ret = freq_qos_add_request(&policy->constraints,
					   &per_cpu(qos_req_min, cpu),
					   FREQ_QOS_MIN, 0);
		if (ret < 0) {
			pr_err("migt: %s: Failed to add min freq constraint (%d)\n",
			       __func__, ret);
			cpufreq_cpu_put(policy);
			goto err_remove;
		}

		ret = freq_qos_add_request(&policy->constraints,
					   &per_cpu(qos_req_max, cpu),
					   FREQ_QOS_MAX, INT_MAX);
		if (ret < 0) {
			pr_err("migt: %s: Failed to add max freq constraint (%d)\n",
			       __func__, ret);
			cpufreq_cpu_put(policy);
			goto err_remove;
		}

		cpufreq_cpu_put(policy);
	}

	return 0;

err_remove:
	for_each_present_cpu(cpu) {
		struct freq_qos_request *req;

		req = &per_cpu(qos_req_min, cpu);
		if (freq_qos_request_active(req))
			freq_qos_remove_request(req);
		req = &per_cpu(qos_req_max, cpu);
		if (freq_qos_request_active(req))
			freq_qos_remove_request(req);
	}
	return ret;
}

static int __init migt_init(void)
{
	int ret, cpu;

	bool notifier_registered = false;

	ret = migt_freq_qos_request_init_first();
	if (ret) {
		pr_err("migt: migt_freq failed %d to wq!\n", __LINE__);
		ret = cpufreq_register_notifier(&init_freq_qos_notifier,
						CPUFREQ_POLICY_NOTIFIER);
		if (ret)
			return ret;
		notifier_registered = true;
	}

	hrtimer_init(&hrtimer, CLOCK_MONOTONIC, HRTIMER_MODE_REL);
	hrtimer.function = do_boost_work;

	hrtimer_init(&vtask_timer, CLOCK_MONOTONIC, HRTIMER_MODE_REL);
	vtask_timer.function = do_boost_work;

	migt_wq = alloc_workqueue("migt_wq", WQ_HIGHPRI, 0);
	if (!migt_wq) {
		ret = -EFAULT;
		goto err_wq;
	}

	migt_dir = proc_mkdir(MIGT_NAME, NULL);
	if (!migt_dir) {
		ret = -EFAULT;
		goto err_proc;
	}

	exec_buckets_entry = proc_create("show_exec_buckets", 0664, migt_dir,
					 &exec_buckets_fops);
	create_game_load_proc(migt_dir);

	ret = misc_register(&migt_misc);
	if (ret)
		goto err_misc;

	INIT_DELAYED_WORK(&migt_work, do_migt);
	INIT_WORK(&irq_boost_work, do_migt);
	INIT_DELAYED_WORK(&migt_rem, do_migt_rem);
	INIT_DELAYED_WORK(&ceiling_work, do_ceiling_limit);
	INIT_DELAYED_WORK(&ceiling_rem, do_ceiling_rem);
	spin_lock_init(&migt_lock);

	for_each_possible_cpu(cpu) {
		struct migt_boost_info *info = &per_cpu(migt_info, cpu);

		info->cpu = cpu;
		info->max_freq = INT_MAX;
	}

	/* No fallible prerequisites after publishing scheduler callbacks. */
	ret = migt_sched_init();
	if (ret) {
		misc_deregister(&migt_misc);
		goto err_misc;
	}
	game_load_init();
	migt_sched_enable = migt_enable;
	register_mi_sched_enable(0, migt_enable);
	register_sched_load_update_hook(0, migt_hook);
	register_mi_find_energy_efficient_cpu(0, find_energy_hook);
	register_mi_walt_get_indicies(0, walt_get_indicies_hook);
	smp_store_release(&migt_ready, true);
	return 0;

err_misc:
	if (migt_dir) {
		if (exec_buckets_entry)
			proc_remove(exec_buckets_entry);
		delete_game_load_proc();
		proc_remove(migt_dir);
	}
err_proc:
	flush_workqueue(migt_wq);
	destroy_workqueue(migt_wq);
err_wq:
	if (notifier_registered) {
		cpufreq_unregister_notifier(&init_freq_qos_notifier, CPUFREQ_POLICY_NOTIFIER);
		cancel_work_sync(&finish_freq_qos_work);
	}
	for_each_present_cpu(cpu) {
		struct freq_qos_request *req;

		req = &per_cpu(qos_req_min, cpu);
		if (freq_qos_request_active(req))
			freq_qos_remove_request(req);
		req = &per_cpu(qos_req_max, cpu);
		if (freq_qos_request_active(req))
			freq_qos_remove_request(req);
	}
	return ret;
}

static void __exit migt_exit(void)
{
	int cpu;

	frame_load_exit();
	migt_sched_enable = NULL;
	unregister_sched_load_update_hook(0);
	unregister_mi_find_energy_efficient_cpu(0);
	unregister_mi_walt_get_indicies(0);
	unregister_mi_sched_enable(0);
	misc_deregister(&migt_misc);

	if (migt_dir) {
		if (exec_buckets_entry)
			proc_remove(exec_buckets_entry);
		delete_game_load_proc();
		proc_remove(migt_dir);
	}

	flush_workqueue(migt_wq);
	destroy_workqueue(migt_wq);

	for_each_present_cpu(cpu) {
		struct freq_qos_request *req;

		req = &per_cpu(qos_req_min, cpu);
		if (freq_qos_request_active(req))
			freq_qos_remove_request(req);
		req = &per_cpu(qos_req_max, cpu);
		if (freq_qos_request_active(req))
			freq_qos_remove_request(req);
	}

	game_load_exit();
	migt_sched_exit();
	printk("%s success\n", __func__);
}

module_init(migt_init);
/* Hooks shared with Metis and FPSGO are live for the lifetime of the kernel. */

MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Xiaomi MIGT Performance Module");
