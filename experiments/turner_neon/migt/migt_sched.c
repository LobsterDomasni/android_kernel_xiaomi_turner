// SPDX-License-Identifier: GPL-2.0
/*
 * Xiaomi MIGT scheduler integration (migt_sched)
 * Reconstructed for Redmi K Pad / Xiaomi Pad Mini (turner, MT6991)
 */

#include <linux/sched/cputime.h>
#include "sched.h"
#include <linux/pkg_stat.h>
#include <linux/mi_sched.h>
#include <linux/module.h>
#include <linux/kthread.h>
#include <linux/sort.h>
#include <linux/sysctl.h>
#include <linux/seqlock.h>
#include <linux/bitmap.h>
#include <linux/cred.h>
#include <linux/uidgid.h>
#include <linux/sched/user.h>
#include <linux/pid.h>
#include <linux/jiffies.h>
#include <linux/string.h>
#include <linux/cpumask.h>
#include <linux/build_bug.h>

#include "mi_module.h"
#include "migt_internal.h"

/* Verify exact ABI layout of struct mi_task_struct against stock migt.ko */
static_assert(offsetof(struct mi_task_struct, owner_uid) == 0xbc);
static_assert(offsetof(struct mi_task_struct, owner) == 0xd8);
static_assert(offsetof(struct mi_task_struct, list) == 0xe8);
static_assert(offsetof(struct mi_task_struct, delay_list) == 0xf8);
static_assert(offsetof(struct mi_task_struct, pkg) == 0x108);
static_assert(offsetof(struct mi_task_struct, migt) == 0x198);
static_assert(offsetof(struct mi_task_struct, touch_jif) == 0x270);
static_assert(offsetof(struct mi_task_struct, enqueue_tm) == 0x278);

#define MAX_MIGT_TASKS 1024
#define MAX_CPU_INDEX  8

struct migt_work {
	int uid;
};

struct render_task_info {
	seqlock_t lock;
	bool valid;
	pid_t pid;
	unsigned long jif;
	char comm[TASK_COMM_LEN];
	u8 pad[0x40 - 0x28];
};

struct migt_sort_item {
	struct gt_task *gt;
	u64 key;
};

/* Parameters & globals */
unsigned int task_enqueue_time_toolong = 3000;
module_param(task_enqueue_time_toolong, uint, 0644);

unsigned int pick_stask_policy = 1;

unsigned int choose_cpu_exclusive_enable;
module_param(choose_cpu_exclusive_enable, uint, 0644);

unsigned int custom_second_group;
module_param(custom_second_group, uint, 0644);

int stask_prefer_cpu = -1;
int render_prefer_cpu = -1;
int vip_prefer_cpu = -1;
int ip_prefer_cpu = -1;
int stask_affine_cpu = -1;
int render_affine_cpu = -1;
int vip_affine_cpu = -1;
int ip_affine_cpu = -1;

cpumask_t migt_reserve_cpus_rt;
cpumask_t migt_reserve_cpus_mtk_vip;
cpumask_t migt_reserve_cpus;

struct task_struct *migt_thread;

static int migt_has_work_todo;
static int migt_init_sucess;
static int migt_debug;
static struct migt_work g_work;
static struct render_task_info render_info[RENDER_TYPES];
static struct render_task_info rinfo_back[RENDER_TYPES];
static struct ctl_table_header *migt_sched_header;
static struct migt_sort_item user_array[MAX_MIGT_TASKS];

static struct ctl_table migt_table[] = {
	{
		.procname = "enable_pkg_monitor",
		.data = &enable_pkg_monitor,
		.maxlen = sizeof(int),
		.mode = 0644,
		.proc_handler = proc_dointvec,
	},
	{
		.procname = "migt_sched_debug",
		.data = &migt_debug,
		.maxlen = sizeof(int),
		.mode = 0644,
		.proc_handler = proc_dointvec,
	},
	{
		.procname = "render_stask",
		.data = &set_render_as_stask,
		.maxlen = sizeof(int),
		.mode = 0644,
		.proc_handler = proc_dointvec,
	},
	{
		.procname = "stask_candidate_num",
		.data = &stask_candidate_num,
		.maxlen = sizeof(int),
		.mode = 0644,
		.proc_handler = proc_dointvec,
	},
	{
		.procname = "vip_task_max_num",
		.data = &vip_task_max_num,
		.maxlen = sizeof(int),
		.mode = 0644,
		.proc_handler = proc_dointvec,
	},
	{
		.procname = "ip_task_max_num",
		.data = &ip_task_max_num,
		.maxlen = sizeof(int),
		.mode = 0644,
		.proc_handler = proc_dointvec,
	},
	{}
};

void update_migt_reserve_cpus(void)
{
	cpumask_clear(&migt_reserve_cpus);
	if (stask_prefer_cpu >= 0)
		cpumask_set_cpu(stask_prefer_cpu, &migt_reserve_cpus);
	if (render_prefer_cpu >= 0)
		cpumask_set_cpu(render_prefer_cpu, &migt_reserve_cpus);
	if (vip_prefer_cpu >= 0)
		cpumask_set_cpu(vip_prefer_cpu, &migt_reserve_cpus);
	if (ip_prefer_cpu >= 0)
		cpumask_set_cpu(ip_prefer_cpu, &migt_reserve_cpus);
}

int set_prefer_cpu_with_check(const char *buf, const struct kernel_param *kp)
{
	int val = 0;
	int ret;

	if (sscanf(buf, "%d", &val) != 1)
		return -EINVAL;

	if (val < -1 || val >= MAX_CPU_INDEX) {
		pr_err("migt-gtc: set prefer cpu error, not allowed: %d\n", val);
		return -EINVAL;
	}

	ret = param_set_int(buf, kp);
	if (ret)
		return ret;

	update_migt_reserve_cpus();
	return 0;
}

static const struct kernel_param_ops param_ops_prefer_cpu = {
	.set = set_prefer_cpu_with_check,
	.get = param_get_int,
};

module_param_cb(stask_prefer_cpu, &param_ops_prefer_cpu, &stask_prefer_cpu, 0644);
module_param_cb(render_prefer_cpu, &param_ops_prefer_cpu, &render_prefer_cpu, 0644);
module_param_cb(vip_prefer_cpu, &param_ops_prefer_cpu, &vip_prefer_cpu, 0644);
module_param_cb(ip_prefer_cpu, &param_ops_prefer_cpu, &ip_prefer_cpu, 0644);
module_param_cb(stask_affine_cpu, &param_ops_prefer_cpu, &stask_affine_cpu, 0644);
module_param_cb(render_affine_cpu, &param_ops_prefer_cpu, &render_affine_cpu, 0644);
module_param_cb(vip_affine_cpu, &param_ops_prefer_cpu, &vip_affine_cpu, 0644);
module_param_cb(ip_affine_cpu, &param_ops_prefer_cpu, &ip_affine_cpu, 0644);

static int set_migt_reserve_cpus_rt(const char *buf, const struct kernel_param *kp)
{
	int ret = bitmap_parse(buf, -1, cpumask_bits(&migt_reserve_cpus_rt), nr_cpu_ids);

	if (ret)
		pr_err("migt-gtc: Failed to set cpumask variable migt_reserve_cpus_rt, invalid input: %s\n",
		       buf);
	return ret;
}

static int get_migt_reserve_cpus_rt(char *buf, const struct kernel_param *kp)
{
	return sprintf(buf, "%*pbl\n", cpumask_pr_args(&migt_reserve_cpus_rt));
}

static const struct kernel_param_ops param_ops_refer_cpumask_migt_reserve_cpus_rt = {
	.set = set_migt_reserve_cpus_rt,
	.get = get_migt_reserve_cpus_rt,
};

module_param_cb(migt_reserve_cpus_rt,
		&param_ops_refer_cpumask_migt_reserve_cpus_rt,
		&migt_reserve_cpus_rt, 0644);

static int set_migt_reserve_cpus_mtk_vip(const char *buf, const struct kernel_param *kp)
{
	int ret = bitmap_parse(buf, -1, cpumask_bits(&migt_reserve_cpus_mtk_vip), nr_cpu_ids);

	if (ret)
		pr_err("migt-gtc: Failed to set cpumask variable migt_reserve_cpus_mtk_vip, invalid input: %s\n",
		       buf);
	return ret;
}

static int get_migt_reserve_cpus_mtk_vip(char *buf, const struct kernel_param *kp)
{
	return sprintf(buf, "%*pbl\n", cpumask_pr_args(&migt_reserve_cpus_mtk_vip));
}

static const struct kernel_param_ops param_ops_refer_cpumask_migt_reserve_cpus_mtk_vip = {
	.set = set_migt_reserve_cpus_mtk_vip,
	.get = get_migt_reserve_cpus_mtk_vip,
};

module_param_cb(migt_reserve_cpus_mtk_vip,
		&param_ops_refer_cpumask_migt_reserve_cpus_mtk_vip,
		&migt_reserve_cpus_mtk_vip, 0644);

struct gt_task *get_gt_task(struct task_struct *tsk)
{
	struct mi_task_struct *mi_tsk = get_mi_task_struct(tsk);

	if (!mi_tsk)
		return NULL;
	return &mi_tsk->migt;
}
EXPORT_SYMBOL_GPL(get_gt_task);

void add_work_to_migt(int uid)
{
	if (!migt_has_work_todo && migt_init_sucess) {
		g_work.uid = uid;
		migt_has_work_todo = 1;
		wake_up_process(migt_thread);
		return;
	}

	if (migt_debug)
		pr_err("migt-gtc: %s, %d, %d \n", __func__, __LINE__, uid);
}

void user_set_game_vip(struct task_struct *p, bool set)
{
	struct mi_task_struct *mi_tsk, *fas_tsk;

	if (!p)
		return;

	mi_tsk = get_mi_task_struct(p);
	fas_tsk = get_mi_task_struct(p);
	if (!mi_tsk)
		return;

	if (set) {
		mi_tsk->migt.flag &= ~(1 << GAME_IP_TASK_FUSER);
		mi_tsk->migt.flag |= (1 << GAME_VIP_TASK_FUSER);
		if (fas_tsk)
			mi_set_fas_req(fas_tsk);
	} else {
		mi_tsk->migt.flag &= ~(1 << GAME_VIP_TASK_FUSER);
		if (fas_tsk)
			mi_clean_fas_req(fas_tsk);
	}
}

void user_set_game_ip(struct task_struct *p, bool set)
{
	struct mi_task_struct *mi_tsk, *fas_tsk;

	if (!p)
		return;

	mi_tsk = get_mi_task_struct(p);
	fas_tsk = get_mi_task_struct(p);
	if (!mi_tsk)
		return;

	if (set) {
		mi_tsk->migt.flag &= ~(1 << GAME_VIP_TASK_FUSER);
		mi_tsk->migt.flag |= (1 << GAME_IP_TASK_FUSER);
		if (fas_tsk)
			mi_set_fas_req(fas_tsk);
	} else {
		mi_tsk->migt.flag &= ~(1 << GAME_IP_TASK_FUSER);
		if (fas_tsk)
			mi_clean_fas_req(fas_tsk);
	}
}

static inline bool is_cur_game_uid(struct task_struct *p)
{
	if (!migt_enable())
		return false;
	return from_kuid(&init_user_ns, task_uid(p)) == get_cur_render_uid();
}

bool is_uuser_set_vip(struct task_struct *p)
{
	struct gt_task *gt = get_gt_task(p);

	if (!is_cur_game_uid(p) || !gt)
		return false;

	return !!(gt->flag & (1 << GAME_VIP_TASK_FUSER));
}

int game_task(struct task_struct *p)
{
	return is_cur_game_uid(p) ? 1 : 0;
}

bool is_uuser_set_ip(struct task_struct *p)
{
	struct gt_task *gt = get_gt_task(p);

	if (!is_cur_game_uid(p) || !gt)
		return false;

	return !!(gt->flag & (1 << GAME_IP_TASK_FUSER));
}

static void clean_render_flag(struct task_struct *p, enum RENDER_TYPE type)
{
	struct mi_task_struct *mi_tsk = get_mi_task_struct(p);

	if (mi_tsk)
		mi_tsk->migt.flag &= ~(1 << (GAME_QRENDER_TASK + type));

	mi_tsk = get_mi_task_struct(p);
	if (mi_tsk)
		mi_clean_fas_req(mi_tsk);
}

static void set_render_flag(struct task_struct *p, enum RENDER_TYPE type)
{
	struct mi_task_struct *mi_tsk = get_mi_task_struct(p);

	if (mi_tsk)
		mi_tsk->migt.flag |= (1 << (GAME_QRENDER_TASK + type));

	mi_tsk = get_mi_task_struct(p);
	if (mi_tsk)
		mi_set_fas_req(mi_tsk);
}

void reset_render_info(enum RENDER_TYPE type)
{
	pid_t old_pid;
	struct task_struct *p;

	if (type >= RENDER_TYPES)
		return;

	write_seqlock(&render_info[type].lock);
	render_info[type].valid = false;
	render_info[type].jif = 0;
	old_pid = render_info[type].pid;
	render_info[type].pid = -1;
	memset(render_info[type].comm, 0, sizeof(render_info[type].comm));
	write_sequnlock(&render_info[type].lock);

	if (old_pid > 0) {
		rcu_read_lock();
		p = find_task_by_vpid(old_pid);
		if (p)
			clean_render_flag(p, type);
		rcu_read_unlock();
	}
}

void update_render_info(struct task_struct *p, enum RENDER_TYPE type)
{
	pid_t old_pid;
	struct task_struct *old_tsk;

	if (type >= RENDER_TYPES)
		return;

	write_seqlock(&render_info[type].lock);
	if (render_info[type].pid == p->pid) {
		write_sequnlock(&render_info[type].lock);
		return;
	}

	render_info[type].valid = true;
	set_render_flag(p, type);
	render_info[type].valid = true;
	render_info[type].jif = jiffies;
	old_pid = render_info[type].pid;
	render_info[type].pid = p->pid;
	memset(render_info[type].comm, 0, sizeof(render_info[type].comm));
	strncpy(render_info[type].comm, p->comm, strlen(p->comm));
	write_sequnlock(&render_info[type].lock);

	if (old_pid > 0 && old_pid != render_info[type].pid) {
		rcu_read_lock();
		old_tsk = find_task_by_vpid(old_pid);
		if (old_tsk)
			clean_render_flag(old_tsk, type);
		rcu_read_unlock();
	}
}

static bool is_render_sibling(struct task_struct *p)
{
	if (rinfo_back[RENDER_QUEUE_THREAD].valid &&
	    !strncmp(rinfo_back[RENDER_QUEUE_THREAD].comm, p->comm,
		     strlen(rinfo_back[RENDER_QUEUE_THREAD].comm)))
		return true;

	if (rinfo_back[RENDER_DEQUEUE_THREAD].valid &&
	    !strncmp(rinfo_back[RENDER_DEQUEUE_THREAD].comm, p->comm,
		     strlen(rinfo_back[RENDER_DEQUEUE_THREAD].comm)))
		return true;

	return false;
}

bool is_frender_sibling(struct task_struct *p)
{
	return is_render_sibling(p);
}

int is_render_thread(struct task_struct *p)
{
	struct mi_task_struct *mi_tsk = get_mi_task_struct(p);

	if (!mi_tsk)
		return 0;
	return mi_tsk->migt.flag & MASK_RTASK;
}

void trigger_ceiling_limit(void)
{
}

static int cmp(const void *a, const void *b)
{
	const struct migt_sort_item *ia = a;
	const struct migt_sort_item *ib = b;

	if (ia->key < ib->key)
		return 1;
	if (ia->key > ib->key)
		return -1;
	return 0;
}

static void clean_gt_task_flag(struct mi_task_struct *mi_tsk)
{
	struct task_struct *owner = mi_tsk->owner;

	if (owner && is_render_thread(owner)) {
		if (!set_render_as_stask)
			mi_tsk->migt.flag &= ~MASK_STASK;
		return;
	}

	if (mi_tsk->migt.flag & MASK_STASK) {
		struct mi_task_struct *fas = get_mi_task_struct(owner);

		if (fas)
			mi_clean_fas_req(fas);
	}
	mi_tsk->migt.flag &= MASK_CLE_GTASK;
}

static int migt_hardwork(void *data)
{
	struct migt_work *work = data;

	while (1) {
		struct user_struct *user;
		struct mi_user_struct *mi_user;
		struct mi_task_struct *mi_tsk, *tmp;
		struct list_head delay_put;
		unsigned int seq;
		int count = 0;
		int i, sup_idx = 0;

		set_current_state(TASK_INTERRUPTIBLE);
		if (!READ_ONCE(migt_has_work_todo) && !kthread_should_stop())
			schedule();
		__set_current_state(TASK_RUNNING);
		if (kthread_should_stop())
			break;

		if (!work->uid) {
			migt_has_work_todo = 0;
			continue;
		}

		INIT_LIST_HEAD(&delay_put);
		user = find_user(make_kuid(&init_user_ns, work->uid));
		if (!user) {
			work->uid = 0;
			migt_has_work_todo = 0;
			continue;
		}

		mi_user = get_mi_user_struct(user);
		if (!mi_user) {
			free_uid(user);
			work->uid = 0;
			migt_has_work_todo = 0;
			continue;
		}

		/* Snapshot render_info[0..1] into rinfo_back[0..1] */
		rinfo_back[0].valid = false;
		do {
			seq = read_seqbegin(&render_info[0].lock);
			rinfo_back[0].valid = render_info[0].valid;
			memcpy(rinfo_back[0].comm, render_info[0].comm, TASK_COMM_LEN);
		} while (read_seqretry(&render_info[0].lock, seq));

		rinfo_back[1].valid = false;
		do {
			seq = read_seqbegin(&render_info[1].lock);
			rinfo_back[1].valid = render_info[1].valid;
			memcpy(rinfo_back[1].comm, render_info[1].comm, TASK_COMM_LEN);
		} while (read_seqretry(&render_info[1].lock, seq));

		read_lock_irq(&mi_user->lock);
		if (list_empty(&mi_user->list)) {
			read_unlock_irq(&mi_user->lock);
			free_uid(user);
			work->uid = 0;
			migt_has_work_todo = 0;
			continue;
		}

		list_for_each_entry(mi_tsk, &mi_user->list, list) {
			struct task_struct *owner = mi_tsk->owner;
			struct mi_task_struct *cur_mi;

			if (!owner || count >= ARRAY_SIZE(user_array))
				break;
			if (!refcount_inc_not_zero(&owner->usage))
				continue;

			cur_mi = get_mi_task_struct(owner);
			if (!cur_mi || mi_tsk->owner_uid < 0) {
				list_add(&mi_tsk->delay_list, &delay_put);
				continue;
			}

			BUG_ON(mi_tsk->owner_uid != __kuid_val(user->uid));

			if (need_reset_runtime_everytime || force_reset_runtime)
				memset(cur_mi->migt.bucket, 0, sizeof(cur_mi->migt.bucket));

			if (is_render_thread(owner) || is_render_sibling(owner)) {
				if (is_render_sibling(owner))
					clean_gt_task_flag(cur_mi);

				if (need_reset_runtime_everytime || force_reset_runtime)
					cur_mi->migt.fps_mexec = 0;

				if (set_render_as_stask) {
					struct mi_task_struct *fas;

					cur_mi->migt.flag |= MASK_STASK;
					fas = get_mi_task_struct(cur_mi->owner);
					if (fas)
						mi_set_fas_req(fas);
				} else {
					cur_mi->migt.flag |= (1 << GAME_VIP_TASK);
				}
				list_add(&mi_tsk->delay_list, &delay_put);
				continue;
			}

			if (cur_mi->migt.wake_render) {
				user_array[count].gt = &cur_mi->migt;
				user_array[count].key = cur_mi->migt.wake_render;
				if (need_reset_runtime_everytime || force_reset_runtime)
					cur_mi->migt.fps_mexec = 0;
				count++;
			} else {
				clean_gt_task_flag(cur_mi);
				if (need_reset_runtime_everytime || force_reset_runtime)
					cur_mi->migt.fps_mexec = 0;
				list_add(&mi_tsk->delay_list, &delay_put);
			}
		}
		read_unlock_irq(&mi_user->lock);

		list_for_each_entry_safe(mi_tsk, tmp, &delay_put, delay_list) {
			list_del(&mi_tsk->delay_list);
			if (mi_tsk->owner)
				put_task_struct(mi_tsk->owner);
		}

		if (count > 0) {
			sort(user_array, count, sizeof(struct migt_sort_item), cmp, NULL);

			if (pick_stask_policy == 1) {
				int cand = stask_candidate_num < count ?
					   stask_candidate_num : count;
				int m_idx = 0, e_idx = 0;
				u64 max_mexec = 0, max_est = 0;

				for (i = 0; i < cand; i++) {
					struct gt_task *gt = user_array[i].gt;

					if (gt->fps_mexec > max_mexec) {
						max_mexec = gt->fps_mexec;
						m_idx = i;
					}
					if (gt->fps_exec_est > max_est) {
						max_est = gt->fps_exec_est;
						e_idx = i;
					}
				}
				if (migt_debug)
					pr_info("migt-gtc: max %d mindex %d, max_r %llu, m_exec %llu, V: %d\n",
						m_idx, e_idx, max_est, max_mexec, 50);
				sup_idx = (max_mexec > 49) ? m_idx : e_idx;
			} else {
				sup_idx = 0;
			}

			for (i = 0; i < count; i++) {
				struct gt_task *gt = user_array[i].gt;
				struct mi_task_struct *cur_mi;
				struct task_struct *owner;

				if (!gt) {
					pr_err("migt-gtc: %d: task is NULL\n", i);
					continue;
				}

				cur_mi = container_of(gt, struct mi_task_struct, migt);
				owner = cur_mi->owner;

				if (i < 20 && migt_debug) {
					pr_err("migt-gtc: %3d:comm %16s pid %6d key:%llu load %llu est %llu sup:%d\n",
					       i, owner->comm, owner->pid,
					       user_array[i].key,
					       gt->fps_mexec, gt->fps_exec_est,
					       sup_idx);
				}

				clean_gt_task_flag(cur_mi);

				if (i == sup_idx) {
					struct mi_task_struct *fas;

					gt->flag |= MASK_STASK;
					fas = get_mi_task_struct(owner);
					if (fas)
						mi_set_fas_req(fas);
				} else if (i < (int)(stask_candidate_num + vip_task_max_num)) {
					gt->flag |= (1 << GAME_VIP_TASK);
				} else if (i < (int)(stask_candidate_num + vip_task_max_num +
						     ip_task_max_num)) {
					gt->flag |= (1 << GAME_IP_TASK);
				}

				if (need_reset_runtime_everytime || force_reset_runtime)
					gt->wake_render = 0;

				put_task_struct(owner);
				user_array[i].gt = NULL;
				user_array[i].key = 0;
			}
		}

		force_reset_runtime = 0;
		free_uid(user);
		work->uid = 0;
		migt_has_work_todo = 0;
	}

	pr_info("migt-gtc: migt_ca has exit\n");
	return 0;
}

bool game_vvip_task(struct task_struct *p)
{
	struct mi_task_struct *mi_tsk;

	if (!is_cur_game_uid(p))
		return false;

	mi_tsk = get_mi_task_struct(p);
	if (!mi_tsk)
		return false;

	if (mi_tsk->migt.flag & (1 << GAME_VIP_TASK_FUSER))
		return true;
	if (mi_tsk->migt.flag & (1 << GAME_IP_TASK_FUSER))
		return false;
	return !!(mi_tsk->migt.flag & MASK_VTASK);
}

bool game_ssuper_task(struct task_struct *p)
{
	struct mi_task_struct *mi_tsk;

	if (!is_cur_game_uid(p))
		return false;

	mi_tsk = get_mi_task_struct(p);
	if (!mi_tsk)
		return false;
	return !!(mi_tsk->migt.flag & MASK_STASK);
}

bool game_stask_pipeline(struct task_struct *p)
{
	if (is_cur_game_uid(p))
		(void)get_mi_task_struct(p);
	return false;
}

bool game_render_task(struct task_struct *p)
{
	return !!is_render_thread(p);
}

bool game_render_pipeline(struct task_struct *p)
{
	if (is_cur_game_uid(p))
		(void)get_mi_task_struct(p);
	return false;
}

int game_ip_task(struct task_struct *p)
{
	struct mi_task_struct *mi_tsk;

	if (!is_cur_game_uid(p))
		return 0;

	mi_tsk = get_mi_task_struct(p);
	if (!mi_tsk)
		return 0;

	if (mi_tsk->migt.flag & MASK_FUSER_TASK)
		return 1;
	return !!(mi_tsk->migt.flag & MASK_ITASK);
}

int game_vip_task(struct task_struct *p)
{
	struct mi_task_struct *mi_tsk;

	if (!is_cur_game_uid(p))
		return 0;

	mi_tsk = get_mi_task_struct(p);
	if (!mi_tsk)
		return 0;

	if (mi_tsk->migt.flag & (1 << GAME_VIP_TASK_FUSER))
		return 1;
	if (mi_tsk->migt.flag & (1 << GAME_IP_TASK_FUSER))
		return 0;
	return mi_tsk->migt.flag & MASK_VTASK;
}

int game_super_task(struct task_struct *p)
{
	struct mi_task_struct *mi_tsk;

	if (!is_cur_game_uid(p))
		return 0;

	mi_tsk = get_mi_task_struct(p);
	if (!mi_tsk)
		return 0;
	return mi_tsk->migt.flag & MASK_STASK;
}

void wake_render(struct task_struct *p)
{
	struct mi_task_struct *cur_mi;

	if (!is_render_thread(p))
		return;

	cur_mi = get_mi_task_struct(current);
	if (cur_mi)
		cur_mi->migt.wake_render++;
}

bool game_lb_control(struct task_struct *p, int src_cpu, int next_cpu, int flag)
{
	struct mi_task_struct *mi_tsk;
	struct rq *rq = cpu_rq(src_cpu);
	u64 now;

	mi_tsk = get_mi_task_struct(p);
	if (!migt_enable() || !p || !mi_tsk || !force_forbidden_walt_lb)
		return false;

	if (rq_deadloop_detect(rq))
		return false;

	now = fas_sched_clock();
	if (mi_tsk->enqueue_tm && p->on_rq &&
	    now - mi_tsk->enqueue_tm > (u64)task_enqueue_time_toolong * 1000000ULL)
		return false;

	if (next_cpu == cpumask_last(cpu_possible_mask) && !game_super_task(p) &&
	    stask_prefer_cluster == BIG_CLUSTER)
		return true;

	if (next_cpu == cpumask_last(cpu_possible_mask) && !is_render_thread(p) &&
	    render_prefer_cluster == BIG_CLUSTER)
		return true;

	if (game_super_task(p) && stask_prefer_cluster >= 0) {
		if (get_cluster_type(next_cpu) != stask_prefer_cluster &&
		    get_cluster_type(src_cpu) == stask_prefer_cluster)
			return true;
	}

	if (is_render_thread(p) && render_prefer_cluster >= 0) {
		if (get_cluster_type(next_cpu) != render_prefer_cluster &&
		    get_cluster_type(src_cpu) == render_prefer_cluster)
			return true;
	}

	if (force_forbidden_walt_lb <= 1) {
		if (is_uuser_set_vip(p) && vip_prefer_cluster >= 0) {
			if (get_cluster_type(next_cpu) != vip_prefer_cluster &&
			    get_cluster_type(src_cpu) == vip_prefer_cluster)
				return true;
		}
		if (is_uuser_set_ip(p) && ip_prefer_cluster >= 0) {
			if (get_cluster_type(next_cpu) != ip_prefer_cluster &&
			    get_cluster_type(src_cpu) == ip_prefer_cluster)
				return true;
		}
	} else {
		if (game_vip_task(p) && vip_prefer_cluster >= 0) {
			if (get_cluster_type(next_cpu) != vip_prefer_cluster &&
			    get_cluster_type(src_cpu) == vip_prefer_cluster)
				return true;
		}
		if (game_ip_task(p) && ip_prefer_cluster >= 0) {
			if (get_cluster_type(next_cpu) != ip_prefer_cluster &&
			    get_cluster_type(src_cpu) == ip_prefer_cluster)
				return true;
		}
	}

	return false;
}

bool game_choose_cpu_overutiled(struct task_struct *p)
{
	if (!migt_enable() || !p || !force_viptask_select_rq)
		return false;

	if (game_super_task(p) && stask_prefer_cluster >= 0)
		return true;
	if (is_render_thread(p) && render_prefer_cluster >= 0)
		return true;

	if (force_viptask_select_rq <= 1) {
		if (is_uuser_set_vip(p) && vip_prefer_cluster >= 0)
			return true;
		if (is_uuser_set_ip(p) && ip_prefer_cluster >= 0)
			return true;
	} else {
		if (game_vip_task(p) && vip_prefer_cluster >= 0)
			return true;
		if (game_ip_task(p) && ip_prefer_cluster >= 0)
			return true;
	}

	return false;
}

int migt_choose_exclusive_cpu(struct task_struct *p)
{
	if (!migt_enable() || !choose_cpu_exclusive_enable ||
	    cpumask_empty(&migt_reserve_cpus))
		return -1;

	if (!game_task(p))
		return -1;

	if (game_super_task(p))
		return stask_prefer_cpu >= 0 ? stask_prefer_cpu : stask_affine_cpu;

	if (is_render_thread(p))
		return render_prefer_cpu >= 0 ? render_prefer_cpu : render_affine_cpu;

	if (is_uuser_set_vip(p))
		return vip_prefer_cpu >= 0 ? vip_prefer_cpu : vip_affine_cpu;

	if (is_uuser_set_ip(p))
		return ip_prefer_cpu >= 0 ? ip_prefer_cpu : ip_affine_cpu;

	return -1;
}

bool migt_skip_cpus(struct cpumask *mask)
{
	if (!migt_enable() || !choose_cpu_exclusive_enable ||
	    cpumask_empty(&migt_reserve_cpus))
		return false;

	cpumask_clear(mask);
	cpumask_copy(mask, &migt_reserve_cpus);
	return true;
}

bool migt_should_skip_this_cpu_rt(struct task_struct *p, int cpu)
{
	if (!migt_enable() || !choose_cpu_exclusive_enable ||
	    cpumask_empty(&migt_reserve_cpus))
		return false;

	return cpumask_test_cpu(cpu, &migt_reserve_cpus);
}

bool migt_should_skip_migrate(struct task_struct *p, int cpu)
{
	if (!migt_enable() || !choose_cpu_exclusive_enable ||
	    cpumask_empty(&migt_reserve_cpus))
		return false;

	if (cpumask_test_cpu(cpu, &migt_reserve_cpus)) {
		if (!p || !game_task(p))
			return true;
		if (is_render_thread(p) && render_prefer_cpu != -1 &&
		    render_prefer_cpu == cpu)
			return false;
		if (game_super_task(p) && stask_prefer_cpu != -1 &&
		    stask_prefer_cpu == cpu)
			return false;
		if (is_uuser_set_vip(p) && vip_prefer_cpu != -1 &&
		    vip_prefer_cpu == cpu)
			return false;
		if (is_uuser_set_ip(p) && ip_prefer_cpu != -1 &&
		    ip_prefer_cpu == cpu)
			return false;
		return true;
	}

	if (!p || !game_task(p))
		return false;

	if (is_render_thread(p) &&
	    (render_prefer_cpu != -1 || render_affine_cpu != -1))
		return true;
	if (game_super_task(p) &&
	    (stask_prefer_cpu != -1 || stask_affine_cpu != -1))
		return true;
	if (is_uuser_set_vip(p) &&
	    (vip_prefer_cpu != -1 || vip_affine_cpu != -1))
		return true;
	if (is_uuser_set_ip(p) &&
	    (ip_prefer_cpu != -1 || ip_affine_cpu != -1))
		return true;

	return false;
}

bool migt_should_skip_this_cpu(int cpu)
{
	if (!migt_enable() || !choose_cpu_exclusive_enable ||
	    cpumask_empty(&migt_reserve_cpus))
		return false;

	return cpumask_test_cpu(cpu, &migt_reserve_cpus);
}

void migt_skip_lowest_rt(struct cpumask *lowest_mask)
{
	cpumask_t orig;

	if (!migt_enable() || !choose_cpu_exclusive_enable ||
	    cpumask_empty(&migt_reserve_cpus))
		return;

	cpumask_copy(&orig, lowest_mask);
	cpumask_andnot(lowest_mask, lowest_mask, &migt_reserve_cpus_rt);
	if (cpumask_empty(lowest_mask))
		cpumask_copy(lowest_mask, &orig);
}

void migt_skip_mtk_vip_cpus(struct cpumask *mask)
{
	if (!migt_enable() || !choose_cpu_exclusive_enable ||
	    cpumask_empty(&migt_reserve_cpus))
		return;

	cpumask_clear(mask);
	cpumask_copy(mask, &migt_reserve_cpus_mtk_vip);
}

bool migt_should_skip_mtk_affinity_task(void)
{
	if (!migt_enable() || !choose_cpu_exclusive_enable ||
	    cpumask_empty(&migt_reserve_cpus))
		return false;

	return !cpumask_empty(&migt_reserve_cpus_mtk_vip);
}

bool migt_add_task_to_second(int pid)
{
	struct task_struct *p;
	bool ret = false;

	if (pid < 0 || !migt_enable() || !choose_cpu_exclusive_enable ||
	    cpumask_empty(&migt_reserve_cpus) || !custom_second_group)
		return false;

	rcu_read_lock();
	p = find_task_by_vpid(pid);
	if (p) {
		if (is_uuser_set_ip(p) || is_uuser_set_vip(p))
			ret = true;
	}
	rcu_read_unlock();
	return ret;
}

bool game_task_override_schedboost(struct task_struct *p)
{
	if (!migt_enable() || !p || !gtask_override_schedboost)
		return false;

	if (gtask_override_schedboost == 2)
		return true;
	if (gtask_override_schedboost == 1)
		return !!game_ip_task(p);
	return false;
}

int migt_sched_init(void)
{
	migt_thread = kthread_run(migt_hardwork, &g_work, "migt_thread");
	if (IS_ERR_OR_NULL(migt_thread)) {
		pr_err("migt-gtc: migt_thread %s: error create thread!\n", __func__);
		return -1;
	}

	seqlock_init(&render_info[RENDER_QUEUE_THREAD].lock);
	reset_render_info(RENDER_QUEUE_THREAD);
	seqlock_init(&render_info[RENDER_DEQUEUE_THREAD].lock);
	reset_render_info(RENDER_DEQUEUE_THREAD);

	register_vip_task_detect(0, game_vvip_task);
	register_ui_task_detect(0, game_ssuper_task, game_stask_pipeline);
	register_render_task_detect(0, game_render_task, game_render_pipeline);
	register_mi_lb_detect_func(0, game_lb_control);
	register_choose_cpu_overutiled(0, game_choose_cpu_overutiled);
	register_game_migt_select_cpu_hook(migt_choose_exclusive_cpu);
	register_game_migt_skip_cpus_hook(migt_skip_cpus);
	register_game_migt_skip_cpus_metis_hook(migt_skip_cpus);
	register_game_migt_should_skip_this_cpu_rt_hook(migt_should_skip_this_cpu_rt);
	register_game_migt_should_skip_migrate_hook(migt_should_skip_migrate);
	register_game_migt_skip_sched_tick_migrate_hook(migt_should_skip_migrate);
	register_game_migt_should_skip_newidle_balance_hook(migt_should_skip_this_cpu);
	register_game_migt_skip_lowest_rt_hook(migt_skip_lowest_rt);
	register_game_migt_skip_vip_cpus_hook(migt_skip_mtk_vip_cpus);
	register_game_migt_should_skip_affinity_task_hook(migt_should_skip_mtk_affinity_task);
	register_game_migt_group_dep_hook(migt_add_task_to_second);
	update_migt_reserve_cpus();

	pr_info("migt-gtc: migt_sched %s: inited!\n", __func__);
	migt_init_sucess = 1;

	WARN_ON(migt_sched_header);
	migt_sched_header = register_sysctl("migt", migt_table);
	return 0;
}
EXPORT_SYMBOL_GPL(migt_sched_init);

void migt_sched_exit(void)
{
	migt_init_sucess = 0;

	unregister_mi_lb_detect_func(0);
	unregister_vip_task_detect(0);
	unregister_choose_cpu_overutiled(0);
	unregister_game_migt_select_cpu_hook();
	unregister_game_migt_skip_cpus_hook();
	unregister_game_migt_skip_cpus_metis_hook();
	unregister_game_migt_should_skip_migrate_hook();
	unregister_game_migt_should_skip_this_cpu_rt_hook();
	unregister_game_migt_skip_sched_tick_migrate_hook();
	unregister_game_migt_should_skip_newidle_balance_hook();
	unregister_game_migt_skip_lowest_rt_hook();
	unregister_game_migt_skip_vip_cpus_hook();
	unregister_game_migt_should_skip_affinity_task_hook();
	unregister_game_migt_group_dep_hook();

	if (migt_sched_header)
		unregister_sysctl_table(migt_sched_header);
	migt_sched_header = NULL;

	if (!IS_ERR_OR_NULL(migt_thread))
		kthread_stop(migt_thread);

	pr_info("migt-gtc: %s, success \n", __func__);
}
EXPORT_SYMBOL_GPL(migt_sched_exit);
