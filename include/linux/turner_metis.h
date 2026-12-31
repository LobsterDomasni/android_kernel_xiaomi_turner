/* SPDX-License-Identifier: GPL-2.0 */
#ifndef _LINUX_TURNER_METIS_H
#define _LINUX_TURNER_METIS_H
#include <linux/types.h>
struct task_struct;

/* The hook cookie is not part of the Global 17 provider ABI. */
extern void mi_select_task_rq_fair(struct task_struct *p, int prev_cpu,
				   int sd_flag, int wake_flags, int *target_cpu);
extern bool metis_vip_task(struct task_struct *p);
extern bool migt_sched_enable_fair(void);
#endif
