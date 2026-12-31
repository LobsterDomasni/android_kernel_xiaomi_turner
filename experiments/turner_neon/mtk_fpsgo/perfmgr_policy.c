// SPDX-License-Identifier: GPL-2.0
/*
 * Copyright (c) 2021, Xiaomi. All rights reserved.
 * Adapted for MT6991 (turner) mtk_fpsgo from MiCode warsaw-w-oss drivers/mihw/perfmgr/perfmgr_policy.c.
 */
#define pr_fmt(fmt) "perfmgr_policy: " fmt
#include <linux/cpu.h>
#include <linux/cpufreq.h>
#include <linux/init.h>
#include <linux/kernel.h>
#include <linux/sched.h>
#include <linux/slab.h>
#include <linux/time.h>
#include <linux/module.h>
#include <linux/minmax.h>
#include <linux/pm_qos.h>
#include <linux/timer.h>
#include "perfmgr.h"

#define FREQ_MAX_DEFAULT_VALUE S32_MAX
#define FPS_30 30
#define FPS_45 45
#define FPS_49 49
#define FPS_60 60
#define FPS_61 61
#define FPS_90 90
#define FPS_91 91
#define FPS_120 120
#define FPS_121 121
#define FPS_144 144
#define FPS_UNKNOW -1
#define FRAME_COUNT_MAX 30
#define RESCUE_THRES 700
#define MIN_CONTINUS_NOJANK_CNT 6
#define MIN_FASTDOWN_CIRCLE 3
#define MIN_FREQ 600000

#define M 1000
#define N 100

struct cpu_sync {
	int cpu;
	unsigned int limit_max_freq;
	unsigned int limit_min_freq;
};

struct kobject *perfmgr_policy_kobj;
struct perfmgr_work cur_work;

static DEFINE_PER_CPU(struct cpu_sync, sync_info);
static DEFINE_PER_CPU(struct freq_qos_request, qos_max_req);
static DEFINE_PER_CPU(struct freq_qos_request, qos_min_req);

static int last_freq_level;
static int rescue_freq_level;
static int jank_happened = 0;

static inline void get_online_cpus(void) { cpus_read_lock(); }
static inline void put_online_cpus(void) { cpus_read_unlock(); }

int debug_mask = 0;
module_param(debug_mask, int, 0644);
MODULE_PARM_DESC(debug_mask, "debug_mask");

static int timeout_r_freq_level_1 = 2;
module_param(timeout_r_freq_level_1, int, 0644);
MODULE_PARM_DESC(timeout_r_freq_level_1, "timeout_r_freq_level_1");

static int timeout_r_freq_level_2 = 2;
module_param(timeout_r_freq_level_2, int, 0644);
MODULE_PARM_DESC(timeout_r_freq_level_2, "timeout_r_freq_level_2");

static int timeout_r_left_time_1 = 2333;
module_param(timeout_r_left_time_1, int, 0644);
MODULE_PARM_DESC(timeout_r_left_time_1, "timeout_r_left_time_1");

static int timeout_r_left_time_2 = 3333;
module_param(timeout_r_left_time_2, int, 0644);
MODULE_PARM_DESC(timeout_r_left_time_2, "timeout_r_left_time_2");

int perfmgr_enable = 0;
module_param(perfmgr_enable, int, 0644);
MODULE_PARM_DESC(perfmgr_enable, "perfmgr_enable");

static int r_freq_level = 0;
module_param(r_freq_level, int, 0644);
MODULE_PARM_DESC(r_freq_level, "r_freq_level");

static int timeout_r_freq_level = 3;
module_param(timeout_r_freq_level, int, 0644);
MODULE_PARM_DESC(timeout_r_freq_level, "timeout_r_freq_level");

static int r_perf = 1;
module_param(r_perf, int, 0644);
MODULE_PARM_DESC(r_perf, "r_perf");

static int r_step = 750;
module_param(r_step, int, 0644);
MODULE_PARM_DESC(r_step, "r_step");

static int p_freq_level = 1;
module_param(p_freq_level, int, 0644);
MODULE_PARM_DESC(p_freq_level, "p_freq_level");

static int p_perf = 0;
module_param(p_perf, int, 0644);
MODULE_PARM_DESC(p_perf, "p_perf");

static int p_step = 750;
module_param(p_step, int, 0644);
MODULE_PARM_DESC(p_step, "p_step");

static int nor_f_keep = 12;
module_param(nor_f_keep, int, 0644);
MODULE_PARM_DESC(nor_f_keep, "nor_f_keep");

static int cons_no_j_cnt = 0;
module_param(cons_no_j_cnt, int, 0644);
MODULE_PARM_DESC(cons_no_j_cnt, "cons_no_j_cnt");

static int j_f_k_count = 25;
module_param(j_f_k_count, int, 0644);
MODULE_PARM_DESC(j_f_k_count, "j_f_k_count");

static int max_freq_limit_level = 48;
module_param(max_freq_limit_level, int, 0644);
MODULE_PARM_DESC(max_freq_limit_level, "max_freq_limit_level");

static int fast_down_level_thres = 40;
module_param(fast_down_level_thres, int, 0644);
MODULE_PARM_DESC(fast_down_level_thres, "fast_down_level_thres");

static int fast_down_circle_base = 5;
module_param(fast_down_circle_base, int, 0644);
MODULE_PARM_DESC(fast_down_circle_base, "fast_down_circle_base");

static int fast_down_freq_level = -2;
module_param(fast_down_freq_level, int, 0644);
MODULE_PARM_DESC(fast_down_freq_level, "down_freq_level");

static int f_t_fps = FPS_UNKNOW;
module_param(f_t_fps, int, 0644);
MODULE_PARM_DESC(f_t_fps, "f_t_fps");

static int cpu4_offset = 0;
module_param(cpu4_offset, int, 0644);
MODULE_PARM_DESC(cpu4_offset, "cpu4_offset");

static int cpu7_offset = 0;
module_param(cpu7_offset, int, 0644);
MODULE_PARM_DESC(cpu7_offset, "cpu7_offset");

static int b_minfreq = 0;
module_param(b_minfreq, int, 0644);
MODULE_PARM_DESC(b_minfreq, "b_minfreq");

static int scaling_a = 380;
module_param(scaling_a, int, 0644);
MODULE_PARM_DESC(scaling_a, "scaling_a");

static int scaling_a_thres = 550;
module_param(scaling_a_thres, int, 0644);
MODULE_PARM_DESC(scaling_a_thres, "scaling_a_thres");

static int scaling_r_thres = RESCUE_THRES;
module_param(scaling_r_thres, int, 0644);
MODULE_PARM_DESC(scaling_r_thres, "scaling_r_thres");

static int scaling_b = -50;
module_param(scaling_b, int, 0644);
MODULE_PARM_DESC(scaling_b, "scaling_b");

static int scaling_c = 3;
module_param(scaling_c, int, 0644);
MODULE_PARM_DESC(scaling_c, "scaling_c");

static int load_reset = 1;
module_param(load_reset, int, 0644);
MODULE_PARM_DESC(load_reset, "load_reset");

static int load_scaling_x = 10;
module_param(load_scaling_x, int, 0644);
MODULE_PARM_DESC(load_scaling_x, "load_scaling_x");

static int load_scaling_y = -1;
module_param(load_scaling_y, int, 0644);
MODULE_PARM_DESC(load_scaling_y, "load_scaling_y");

static int t_fps_49 = 0;
module_param(t_fps_49, int, 0644);
MODULE_PARM_DESC(t_fps_49, "t_fps_49");

static int t_fps_61 = 0;
module_param(t_fps_61, int, 0644);
MODULE_PARM_DESC(t_fps_61, "t_fps_61");

static int t_fps_91 = 0;
module_param(t_fps_91, int, 0644);
MODULE_PARM_DESC(t_fps_91, "t_fps_91");

static int t_fps_121 = 0;
module_param(t_fps_121, int, 0644);
MODULE_PARM_DESC(t_fps_121, "t_fps_121");

static int l_cpu_start = 4;
module_param(l_cpu_start, int, 0644);
MODULE_PARM_DESC(l_cpu_start, "l_cpu_start");

static int min_freq_limit_level_limit = 0;
module_param(min_freq_limit_level_limit, int, 0644);
MODULE_PARM_DESC(min_freq_limit_level_limit, "min_freq_limit_level_limit");

static int f_minfreq = 600000;
module_param(f_minfreq, int, 0644);
MODULE_PARM_DESC(f_minfreq, "f_minfreq");

static int f_left_minfreq = 1100000;
module_param(f_left_minfreq, int, 0644);
MODULE_PARM_DESC(f_left_minfreq, "f_left_minfreq");

static int f_rescue_minfreq = 1800000;
module_param(f_rescue_minfreq, int, 0644);
MODULE_PARM_DESC(f_rescue_minfreq, "f_rescue_minfreq");

static int f_rescue_freq_level = 27;
module_param(f_rescue_freq_level, int, 0644);
MODULE_PARM_DESC(f_rescue_freq_level, "f_rescue_freq_level");

static int better_perf = 1;
module_param(better_perf, int, 0644);
MODULE_PARM_DESC(better_perf, "better_perf");

static int perf_count = 1;
module_param(perf_count, int, 0644);
MODULE_PARM_DESC(perf_count, "perf_count");

static int timeout = 6000;
module_param(timeout, int, 0644);
MODULE_PARM_DESC(timeout, "timeout");

static int timeout_144 = 9100;
module_param(timeout_144, int, 0644);
MODULE_PARM_DESC(timeout_144, "timeout_144");

static int timeout_120 = 12500;
module_param(timeout_120, int, 0644);
MODULE_PARM_DESC(timeout_120, "timeout_120");

static int timeout_90 = 15500;
module_param(timeout_90, int, 0644);
MODULE_PARM_DESC(timeout_90, "timeout_90");

static int timeout_60 = 24000;
module_param(timeout_60, int, 0644);
MODULE_PARM_DESC(timeout_60, "timeout_60");

static int timeout_49 = 27000;
module_param(timeout_49, int, 0644);
MODULE_PARM_DESC(timeout_49, "timeout_49");

static int timeout_30 = 44000;
module_param(timeout_30, int, 0644);
MODULE_PARM_DESC(timeout_30, "timeout_30");

static int timeout_left = 2333;
module_param(timeout_left, int, 0644);
MODULE_PARM_DESC(timeout_left, "timeout_left");

static int max_freq_limit_level_limit = 0;

static unsigned int cpufreq_table4[] = {
	3000000, 3000000, 2900000, 2900000, 2800000, 2800000, 2700000,
	2700000, 2600000, 2600000, 2500000, 2500000, 2400000, 2400000,
	2300000, 2300000, 2200000, 2200000, 2100000, 2100000, 2000000,
	2000000, 1900000, 1900000, 1800000, 1800000, 1700000, 1700000,
	1600000, 1600000, 1500000, 1500000, 1400000, 1400000, 1300000,
	1300000, 1200000, 1200000, 1100000, 1100000, 1000000, 1000000,
	 900000,  900000,  800000,  800000,  700000,  700000,  700000,
};

static unsigned int cpufreq_table7[] = {
	3250000, 3250000, 3200000, 3200000, 3100000, 3100000, 3000000,
	3000000, 2900000, 2900000, 2800000, 2800000, 2700000, 2700000,
	2600000, 2600000, 2500000, 2500000, 2400000, 2400000, 2300000,
	2300000, 2200000, 2200000, 2100000, 2100000, 2000000, 2000000,
	1900000, 1900000, 1800000, 1800000, 1700000, 1700000, 1600000,
	1600000, 1500000, 1500000, 1400000, 1400000, 1300000, 1300000,
	1200000, 1200000, 1100000, 1100000, 1000000, 1000000, 1000000,
};

static void update_policy_online(void)
{
	unsigned int i;
	struct cpufreq_policy *policy;
	struct cpumask online_cpus;
	struct cpu_sync *s;
	unsigned int max_freq, min_freq;
	int ret;

	get_online_cpus();
	online_cpus = *cpu_online_mask;
	for_each_cpu(i, &online_cpus) {
		policy = cpufreq_cpu_get(i);
		if (!policy) {
			pr_err("%s: cpufreq policy not found for cpu%d\n", __func__, i);
			break;
		}
		if (policy->cpu == 0) {
			cpumask_andnot(&online_cpus, &online_cpus, policy->related_cpus);
			cpufreq_cpu_put(policy);
			continue;
		}
		s = &per_cpu(sync_info, policy->cpu);
		max_freq = s->limit_max_freq;
		min_freq = s->limit_min_freq;
		if (max_freq == FREQ_MAX_DEFAULT_VALUE) {
			max_freq = policy->cpuinfo.max_freq;
			min_freq = policy->cpuinfo.min_freq;
		} else if (b_minfreq && !jank_happened) {
			min_freq = policy->cpuinfo.min_freq;
		}

		perfmgr_boost_ddrfreq_and_timeout(
			max_freq == policy->cpuinfo.max_freq ? 0 : max_freq);

		if (b_minfreq)
			min_freq = jank_happened ? s->limit_min_freq : policy->cpuinfo.min_freq;

		max_freq = clamp(max_freq, policy->cpuinfo.min_freq, policy->cpuinfo.max_freq);
		ret = freq_qos_update_request(&per_cpu(qos_max_req, policy->cpu), max_freq);
		if (ret < 0)
			pr_err("Failed to update freq constraint in boost_adjust: %d\n", max_freq);

		min_freq = clamp(min_freq, policy->cpuinfo.min_freq, policy->cpuinfo.max_freq);
		ret = freq_qos_update_request(&per_cpu(qos_min_req, policy->cpu), min_freq);
		if (ret < 0)
			pr_err("Failed to update freq constraint in boost_adjust: %d\n", min_freq);

		cpumask_andnot(&online_cpus, &online_cpus, policy->related_cpus);
		cpufreq_cpu_put(policy);
	}
	put_online_cpus();
}

static void do_frame_limit_freq(int set_freq_level)
{
	unsigned int i;
	struct cpu_sync *i_sync_info;

	pr_debug("do_frame_limit_freq set_freq_level=%d\n", set_freq_level);
	for_each_possible_cpu(i) {
		switch (i) {
		case 4:
		case 5:
		case 6:
			if (i >= l_cpu_start) {
				i_sync_info = &per_cpu(sync_info, i);
				i_sync_info->limit_max_freq = cpufreq_table4[set_freq_level] + cpu4_offset;
			}
			break;
		case 7:
			if (i >= l_cpu_start) {
				i_sync_info = &per_cpu(sync_info, i);
				i_sync_info->limit_max_freq = cpufreq_table7[set_freq_level] + cpu7_offset;
			}
			break;
		default:
			break;
		}
	}
	update_policy_online();
}

static void do_maxfreq_release(void)
{
	unsigned int i;
	struct cpu_sync *i_sync_info;

	for_each_possible_cpu(i) {
		i_sync_info = &per_cpu(sync_info, i);
		i_sync_info->limit_max_freq = FREQ_MAX_DEFAULT_VALUE;
	}
	update_policy_online();
}

void maxfreq_release_timeout(int us)
{
	pr_debug("%s us %d\n", __func__, us);
	queue_delayed_work(cur_work.cpufreq_wq, &cur_work.release_work, usecs_to_jiffies(us));
}

static void do_maxfreq_release_work(struct work_struct *work)
{
	pr_debug("do_maxfreq_release_work\n");
	do_maxfreq_release();
}

static int left_shift(s64 *str, int len)
{
	int i;
	long sum = 0;

	for (i = 1; i <= len; i++) {
		str[i - 1] = str[i];
		sum += str[i];
	}
	return sum;
}

static int calulate_fps(s64 frame_usecs64, struct connected_buffer *cur)
{
	int average_time = 0;

	if (cur == NULL)
		return 0;
	if (cur->target_fps == 0) {
		int i;

		for (i = 0; i < FRAME_UNIT; i++)
			cur->count_time += cur->last_frame_unit[i];
		average_time = cur->count_time / FRAME_UNIT;
	} else {
		cur->frame_count++;
		cur->count_time += frame_usecs64;
		if (cur->frame_count != FRAME_COUNT_MAX)
			return 0;
		average_time = cur->count_time / FRAME_COUNT_MAX;
	}
	perfmgr_dbg(debug_mask, PERFMGR_POLICY,
		    "cur->identifier is %llu cur->target fps is %d, cur->frame_count is %d average_time is %d",
		    cur->identifier, cur->target_fps, cur->frame_count, average_time);
	cur->frame_count = 0;
	cur->count_time = 0;
	if (average_time < 8130)
		return FPS_144;
	else if (average_time < 10753)
		return t_fps_121 ? FPS_121 : FPS_120;
	else if (average_time < 16129)
		return t_fps_91 ? FPS_91 : FPS_90;
	else if (average_time < (t_fps_49 ? 20000 : 21277))
		return t_fps_61 ? FPS_61 : FPS_60;
	else if (average_time < 31250)
		return t_fps_49 ? FPS_49 : FPS_45;
	else if (average_time < 50000)
		return FPS_30;
	return -1;
}

static int frame_time(int target_fps)
{
	if (target_fps == FPS_144)
		return 6944;
	else if (target_fps == FPS_121)
		return 8264;
	else if (target_fps == FPS_120)
		return 8333;
	else if (target_fps == FPS_91)
		return 10989;
	else if (target_fps == FPS_90)
		return 11111;
	else if (target_fps == FPS_61)
		return 16393;
	else if (target_fps == FPS_60)
		return 16666;
	else if (target_fps == FPS_49)
		return 20408;
	else if (target_fps == FPS_45)
		return 22222;
	else if (target_fps == FPS_30)
		return 33333;
	else
		return 11111;
}

static void do_freq(int cpu4_max, int cpu4_min, int cpu7_max, int cpu7_min)
{
	unsigned int i;
	struct cpu_sync *i_sync_info;

	perfmgr_dbg(debug_mask, PERFMGR_POLICY,
		    "cpu4max %d cpu4min %d cpu7max %d cpu7min %d\n",
		    cpu4_max, cpu4_min, cpu7_max, cpu7_min);
	for_each_possible_cpu(i) {
		switch (i) {
		case 4:
		case 5:
		case 6:
			if (i >= l_cpu_start) {
				i_sync_info = &per_cpu(sync_info, i);
				i_sync_info->limit_max_freq = cpu4_max + cpu4_offset;
				i_sync_info->limit_min_freq = cpu4_min;
			}
			break;
		case 7:
			if (i >= l_cpu_start) {
				i_sync_info = &per_cpu(sync_info, i);
				i_sync_info->limit_max_freq = cpu7_max + cpu7_offset;
				i_sync_info->limit_min_freq = cpu7_min;
			}
			break;
		default:
			break;
		}
	}
	update_policy_online();
}

void perfmgr_set_hrtimer(struct connected_buffer *cur, int us)
{
	cur_work.fps = cur->target_fps;
	pr_debug("%s us %d cur.fps %d\n", __func__, us, cur_work.fps);
	hrtimer_start(&cur_work.hr_timer, ns_to_ktime((s64)us * 1000), HRTIMER_MODE_REL);
}

static void perfmgr_set_ceiling_and_floor(struct connected_buffer *cur, int set_freq_level)
{
	int time = 0;

	if (better_perf == 1) {
		if (cur->target_fps == 144)
			time = timeout_144;
		else if (cur->target_fps == 120)
			time = timeout_120;
		else if (cur->target_fps == 90)
			time = timeout_90;
		else if (cur->target_fps == 60)
			time = timeout_60;
		else if (cur->target_fps == 49 || cur->target_fps == 45)
			time = timeout_49;
		else if (cur->target_fps == 30)
			time = timeout_30;
		else
			time = timeout_60;
	} else {
		time = timeout;
	}
	pr_debug("%s smooth %d timeout %d\n", __func__, cur->smooth, time);
	WRITE_ONCE(cur_work.perfmgr_state, PERFMGR_FREQUENCY_LIMIT_STATE);
	if (cur->smooth)
		do_freq(cpufreq_table4[set_freq_level], f_minfreq,
			cpufreq_table7[set_freq_level], f_minfreq);
	else
		do_freq(cpufreq_table4[0], f_minfreq,
			cpufreq_table7[0], f_minfreq);
	perfmgr_set_hrtimer(cur, max(time, 1));
}

/* Parameters are writable while both the policy and the timer run. */
static int bounded_freq_level(s64 level)
{
	int high = clamp(READ_ONCE(max_freq_limit_level), 0, max_freq_limit_level_limit);
	int low = clamp(READ_ONCE(min_freq_limit_level_limit), 0, high);

	return clamp_t(s64, level, low, high);
}

static void perfmgr_set_freq(struct connected_buffer *cur, int r_p_level, int level)
{
	int set_freq_level = 0;

	if (cur == NULL)
		return;
	set_freq_level = bounded_freq_level((s64)last_freq_level - r_p_level - level);
	/* A timeout must not shift the baseline of the next frame. */
	last_freq_level = set_freq_level;
	WRITE_ONCE(rescue_freq_level, set_freq_level);
	if (better_perf)
		perfmgr_set_ceiling_and_floor(cur, set_freq_level);
	else
		do_frame_limit_freq(set_freq_level);
	perfmgr_dbg(debug_mask, PERFMGR_POLICY,
		    "last_freq_level %d level =%d end\n", last_freq_level, level);
	if (load_reset && level >= 0) {
		cur->last_frame_unit[FRAME_UNIT - 1] =
			(frame_time(cur->target_fps) +
			 ((frame_time(cur->target_fps) * load_scaling_y) >> load_scaling_x));
	}
}

static int update_circle(int circle)
{
	int limit = clamp(READ_ONCE(max_freq_limit_level), 0, max_freq_limit_level_limit);

	if (last_freq_level < limit / 3)
		circle = circle - circle / 3;
	else if (last_freq_level < limit / 2 &&
		 last_freq_level >= limit / 3)
		circle = circle - circle / 4;
	else if (last_freq_level >= limit / 2 &&
		 last_freq_level > limit * 2 / 3)
		;
	else
		circle = circle + circle / 4;
	return circle;
}

void perfmgr_do_policy(struct connected_buffer *cur)
{
	int target_fps = 0;
	int r_p_level = 0;
	int level = 0;
	int fast_down_circle = 0;
	ktime_t current_time;
	s64 frame_usecs64;
	s64 frame_four_usecs64;
	s64 frame_unit_usecs64;
	s64 frame_usecs64_x_fps;
	s64 frame_unit_usecs64_x_fps;
	static ktime_t last_limit_time;
	static int down_count = 0;

	if (cur == NULL)
		return;

	/* Ordered policy work is the sole frame producer. Drain the
	 * previous frame before publishing any limit, even across a
	 * change to better_perf. The timer never takes list_lock.
	 */
	hrtimer_cancel(&cur_work.hr_timer);
	cancel_work_sync(&cur_work.queue_work);
	cancel_delayed_work_sync(&cur_work.release_work);
	current_time = ktime_get();
	frame_usecs64 = ktime_to_us(ktime_sub(current_time, cur->last_time));
	maxfreq_release_timeout(50000);
	if (cur->last_time == 0) {
		cur->last_time = current_time;
		return;
	}
	cur->last_time = current_time;

	if (cur->target_fps == 0 && cur->frame_count < FRAME_UNIT) {
		cur->last_frame_unit[cur->frame_count] = frame_usecs64;
		cur->frame_count++;
	} else {
		frame_four_usecs64 = left_shift(cur->last_frame_unit, FRAME_UNIT - 1);
		cur->last_frame_unit[FRAME_UNIT - 1] = frame_usecs64;
		frame_unit_usecs64 = frame_four_usecs64 + frame_usecs64;
		if (f_t_fps == -1) {
			target_fps = calulate_fps(frame_usecs64, cur);
			if (target_fps == -1) {
				perfmgr_dbg(debug_mask, PERFMGR_POLICY,
					    "cpufreq unkown fps continus,frame_usecs64=%lld\n",
					    frame_usecs64);
			} else if (target_fps == 0) {
				perfmgr_dbg(debug_mask, PERFMGR_POLICY,
					    "cpufreq target_fps 0 continus,frame_usecs64=%lld\n",
					    frame_usecs64);
			} else {
				cur->target_fps = target_fps;
			}
		} else {
			cur->target_fps = f_t_fps;
		}

		frame_usecs64_x_fps = frame_usecs64 * (cur->target_fps);
		frame_unit_usecs64_x_fps = frame_unit_usecs64 * (cur->target_fps);
		perfmgr_dbg(debug_mask, PERFMGR_POLICY,
			    "t_fps=%d pid=%d id:%llu usecs64_x_fps %lld frame_unit_usecs64_x_fps %lld\n",
			    cur->target_fps, cur->pid, cur->identifier,
			    frame_usecs64_x_fps, frame_unit_usecs64_x_fps);

		if (frame_usecs64_x_fps > (1 * M * M + scaling_r_thres * M)) {
			jank_happened = 1;
			cur->rescue_keep_count = 0;
			cur->keep_continus_count = 0;
			cur->smooth = 0;
			if (r_perf == 0) {
				if (r_step > 300 &&
				    frame_usecs64_x_fps > (1 * M * M + scaling_r_thres * M + r_step * M)) {
					r_p_level = r_freq_level + 1;
					level = 1;
				} else {
					r_p_level = r_freq_level;
					level = 1;
				}
			} else {
				if (frame_usecs64_x_fps > (1 * M * M + 5 * r_step * M))
					level = 5;
				else if (frame_usecs64_x_fps > (1 * M * M + 4 * r_step * M))
					level = 4;
				else if (frame_usecs64_x_fps > (1 * M * M + 3 * r_step * M))
					level = 3;
				else if (frame_usecs64_x_fps > (1 * M * M + 2 * r_step * M))
					level = 2;
				else
					level = 1;
				r_p_level = r_freq_level;
			}
			perfmgr_set_freq(cur, r_p_level, level);
			perfmgr_dbg(debug_mask, PERFMGR_POLICY,
				    "scaling r up %lld %d\n",
				    frame_usecs64 * (cur->target_fps),
				    (1 * M * M + scaling_r_thres * M * N));
			return;
		} else {
			cur->smooth = 1;
			cur->keep_continus_count++;
			if (frame_unit_usecs64_x_fps < (FRAME_UNIT * M * M - scaling_b * M)) {
				cur->rescue_keep_count++;
				if (better_perf == 1 && cur->keep_continus_count > perf_count)
					perfmgr_set_freq(cur, 0, 0);
				if (jank_happened)
					cur->rescue_keep_total_count = nor_f_keep + j_f_k_count;
				else
					cur->rescue_keep_total_count = nor_f_keep;
				if (fast_down_freq_level != -1) {
					fast_down_circle = update_circle(fast_down_circle_base);
					fast_down_circle = fast_down_circle > MIN_FASTDOWN_CIRCLE ?
							   fast_down_circle : MIN_FASTDOWN_CIRCLE;
				}
				if (((cur->rescue_keep_count >= cur->rescue_keep_total_count) ||
				     (cons_no_j_cnt && cur->keep_continus_count > cons_no_j_cnt)) &&
				    ((current_time - last_limit_time) * cur->target_fps > (scaling_c * M * M))) {
					jank_happened = 0;
					cur->rescue_keep_count = 0;
					cur->keep_continus_count = 0;
					r_p_level = 0;
					level = -1;
					if (level != fast_down_freq_level) {
						if (last_freq_level < fast_down_level_thres) {
							down_count++;
							if (down_count % fast_down_circle == 1) {
								level = fast_down_freq_level;
								down_count = 1;
							}
						}
					}
					perfmgr_set_freq(cur, r_p_level, level);
					last_limit_time = current_time;
				}
			} else if (frame_unit_usecs64_x_fps > (FRAME_UNIT * M * M + scaling_a * M)) {
				if (p_perf == 0) {
					if (frame_unit_usecs64_x_fps >
					    (FRAME_UNIT * M * M + (scaling_a_thres + p_step) * M)) {
						r_p_level = p_freq_level;
						level = 2;
					} else if (frame_unit_usecs64_x_fps >
						   (FRAME_UNIT * M * M + scaling_a_thres * M)) {
						r_p_level = p_freq_level;
						level = 1;
					} else {
						r_p_level = 0;
						level = 1;
					}
				} else {
					if (frame_unit_usecs64_x_fps >
					    (FRAME_UNIT * M * M + (scaling_a_thres + 2 * p_step) * M))
						level = 3;
					else if (frame_unit_usecs64_x_fps >
						 (FRAME_UNIT * M * M + (scaling_a_thres + p_step) * M))
						level = 2;
					else
						level = 1;
					r_p_level = p_freq_level;
				}
				perfmgr_set_freq(cur, r_p_level, level);
			} else {
				perfmgr_dbg(debug_mask, PERFMGR_POLICY, "scaling keep\n");
			}
		}
	}
}

static void do_current_work(struct work_struct *work)
{
	int state = READ_ONCE(cur_work.perfmgr_state);
	int level = READ_ONCE(rescue_freq_level);

	if (state == PERFMGR_FREQUENCY_RELEASE_AND_SET_FLOOR ||
	    state == PERFMGR_FREQUENCY_RELEASE_AND_SET_FLOOR_HIGH) {
		if (level >= 0 && level <= max_freq_limit_level_limit)
			do_freq(cpufreq_table4[level], f_left_minfreq,
				cpufreq_table7[level], f_left_minfreq);
	} else if (state == PERFMGR_FREQUENCY_RELEASED_ALL_STATE) {
		do_maxfreq_release();
	}
}

enum hrtimer_restart timercallback(struct hrtimer *timer)
{
	int state = READ_ONCE(cur_work.perfmgr_state);
	int step, timeout_now;

	if (state == PERFMGR_FREQUENCY_LIMIT_STATE) {
		step = READ_ONCE(timeout_r_freq_level_1);
		timeout_now = READ_ONCE(timeout_r_left_time_1);
		state = PERFMGR_FREQUENCY_RELEASE_AND_SET_FLOOR;
	} else if (state == PERFMGR_FREQUENCY_RELEASE_AND_SET_FLOOR) {
		step = READ_ONCE(timeout_r_freq_level_2);
		timeout_now = READ_ONCE(timeout_r_left_time_2);
		state = PERFMGR_FREQUENCY_RELEASE_AND_SET_FLOOR_HIGH;
	} else {
		WRITE_ONCE(cur_work.perfmgr_state, PERFMGR_FREQUENCY_RELEASED_ALL_STATE);
		queue_work(cur_work.cpufreq_wq, &cur_work.queue_work);
		return HRTIMER_NORESTART;
	}

	WRITE_ONCE(rescue_freq_level,
		bounded_freq_level((s64)READ_ONCE(rescue_freq_level) - step));
	WRITE_ONCE(cur_work.perfmgr_state, state);
	queue_work(cur_work.cpufreq_wq, &cur_work.queue_work);
	hrtimer_forward_now(timer, ns_to_ktime((s64)max(timeout_now, 1) * 1000));
	return HRTIMER_RESTART;
}

int perfmgr_policy_init(void)
{
	int cpu = 0;
	int ret = 0;
	struct cpu_sync *s;
	struct cpufreq_policy *policy;
	struct freq_qos_request *req;
	struct device *dev_root;

	max_freq_limit_level_limit = min(ARRAY_SIZE(cpufreq_table4),
					 ARRAY_SIZE(cpufreq_table7)) - 1;
	pr_info("%s max_freq_limit_level_limit %d\n", __func__, max_freq_limit_level_limit);
	cur_work.cpufreq_wq = alloc_workqueue("cpufreq_wq", WQ_HIGHPRI, 0);
	if (!cur_work.cpufreq_wq)
		return -EFAULT;
	INIT_DELAYED_WORK(&cur_work.release_work, do_maxfreq_release_work);
	INIT_WORK(&cur_work.queue_work, do_current_work);

	hrtimer_init(&cur_work.hr_timer, CLOCK_MONOTONIC, HRTIMER_MODE_REL);
	cur_work.hr_timer.function = timercallback;

	for_each_possible_cpu(cpu) {
		s = &per_cpu(sync_info, cpu);
		s->cpu = cpu;
		req = &per_cpu(qos_max_req, cpu);
		policy = cpufreq_cpu_get(cpu);
		if (!policy) {
			pr_err("%s: cpufreq policy not found for cpu%d\n", __func__, cpu);
			ret = -ESRCH;
			goto fail;
		}
		ret = freq_qos_add_request(&policy->constraints, req,
					   FREQ_QOS_MAX, FREQ_QOS_MAX_DEFAULT_VALUE);
		cpufreq_cpu_put(policy);
		if (ret < 0) {
			pr_err("%s: Failed to add freq constraint (%d)\n", __func__, ret);
			goto fail;
		}

		req = &per_cpu(qos_min_req, cpu);
		policy = cpufreq_cpu_get(cpu);
		if (!policy) {
			pr_err("%s: cpufreq policy not found for cpu%d\n", __func__, cpu);
			ret = -ESRCH;
			goto fail;
		}
		ret = freq_qos_add_request(&policy->constraints, req,
					   FREQ_QOS_MIN, FREQ_QOS_MIN_DEFAULT_VALUE);
		cpufreq_cpu_put(policy);
		if (ret < 0) {
			pr_err("%s: Failed to add freq constraint (%d)\n", __func__, ret);
			goto fail;
		}
	}

	dev_root = bus_get_dev_root(&cpu_subsys);
	if (!dev_root) {
		pr_err("%s: Failed to init dev_root (%d)\n", __func__, ret);
		ret = -EINVAL;
		goto fail;
	}
	perfmgr_policy_kobj = kobject_create_and_add("perfmgr_policy", &dev_root->kobj);
	put_device(dev_root);
	if (!perfmgr_policy_kobj) {
		pr_err("%s: Failed to create perfmgr_policy_kobj\n", __func__);
		ret = -ENOMEM;
		goto fail;
	}
	return 0;
fail:
	for_each_possible_cpu(cpu) {
		req = &per_cpu(qos_min_req, cpu);
		if (freq_qos_request_active(req))
			freq_qos_remove_request(req);
		req = &per_cpu(qos_max_req, cpu);
		if (freq_qos_request_active(req))
			freq_qos_remove_request(req);
	}
	destroy_workqueue(cur_work.cpufreq_wq);
	cur_work.cpufreq_wq = NULL;
	return ret;
}
