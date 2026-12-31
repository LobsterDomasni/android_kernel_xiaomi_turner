/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Copyright (C) 2021 XiaoMi Inc.
 * Adapted for MT6991 (turner) mtk_fpsgo from MiCode warsaw-w-oss drivers/mihw/perfmgr/perfmgr.h.
 */
#ifndef PERFMGR_H
#define PERFMGR_H

#include <linux/jiffies.h>
#include <linux/proc_fs.h>
#include <linux/seq_file.h>
#include <linux/utsname.h>
#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/moduleparam.h>
#include <linux/uaccess.h>
#include <linux/printk.h>
#include <linux/string.h>
#include <linux/notifier.h>
#include <linux/suspend.h>
#include <linux/fs.h>
#include <linux/sched.h>
#include <linux/hrtimer.h>
#include <linux/workqueue.h>
#include <linux/slab.h>
#include <linux/platform_device.h>
#include <linux/ioctl.h>

#define FRAME_UNIT 5

enum print_reason {
	PERFMGR_FREQ = BIT(0),
	PERFMGR_POLICY = BIT(1),
	PERFMGR_INIT = BIT(2),
	PERFMGR_CALLBACK = BIT(3),
	PERFMGR_PARAMETERS = BIT(4),
	PERFMGR_DCVS = BIT(5),
};

#define perfmgr_dbg(debug_mask, reason, fmt, ...)                               \
	do {                                                                    \
		if (debug_mask & (reason))                                      \
			pr_info("%s: %s: " fmt, "perfmgr", __func__, ##__VA_ARGS__); \
		else                                                            \
			pr_debug("%s: %s: " fmt, "perfmgr", __func__, ##__VA_ARGS__); \
	} while (0)

enum BUFFER_PUSH_TYPE {
	PERFMGR_NOTIFIER_QUEUE_DEQUEUE		= 0x01,
	PERFMGR_NOTIFIER_CONNECT		= 0x02,
	PERFMGR_NOTIFIER_VSYNC			= 0x03,
};

enum PERFMGR_STATE {
	PERFMGR_FREQUENCY_RELEASED_ALL_STATE = 0x01,
	PERFMGR_FREQUENCY_LIMIT_STATE = 0x02,
	PERFMGR_FREQUENCY_RELEASE_AND_SET_FLOOR = 0x03,
	PERFMGR_FREQUENCY_RELEASE_AND_SET_FLOOR_HIGH = 0x04,
};

struct perfmgr_work {
	int fps;
	int perfmgr_state;
	struct work_struct queue_work;
	struct delayed_work release_work;
	struct hrtimer hr_timer;
	struct workqueue_struct *cpufreq_wq;
};

struct PERFMGR_NOTIFIER_PUSH_TAG {
	enum BUFFER_PUSH_TYPE ePushType;
	__u32 pid;
	__u32 connectedAPI;
	__u64 identifier;
	struct work_struct sWork;
};

struct connected_buffer {
	int smooth;
	int is_rendering;
	int pid;
	ktime_t last_time;
	ktime_t last_jank_time;
	s64 last_frame_unit[FRAME_UNIT];
	int target_fps;
	int rescue_keep_count;
	int keep_continus_count;
	int rescue_keep_total_count;
	int frame_count;
	s64 count_time;
	__u64 identifier;
	struct list_head list;
};

extern int debug_mask;
extern int perfmgr_enable;
extern int perfmgr_policy_init(void);
extern void perfmgr_do_policy(struct connected_buffer *cur);
extern int boost_ddr_freq(int freq);
extern void perfmgr_boost_ddrfreq_and_timeout(unsigned int maxfreq);
extern int perfmgr_remap_init(void);
extern int perfmgr_freq_limit_init(void);
extern int perfmgr_is_enable(void);
extern void perfmgr_notify_qudeq(int pid, unsigned long long identifier);

#endif
