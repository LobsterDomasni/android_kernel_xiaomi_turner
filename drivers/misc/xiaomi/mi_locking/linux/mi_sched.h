/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef TURNER_LOCKING_MI_SCHED_H
#define TURNER_LOCKING_MI_SCHED_H
#include <linux/sched.h>

/*
 * Private view of Global17 Turner's mi_schedule allocation. No ownership.
 * Only the timestamp accessed by waitlock.c is known here. Keep this header
 * local to mi_locking. Other scheduler clients need their own layout checks.
 */
struct mi_task_struct {
	u8 opaque_before[0x2e0];
	struct {
		u64 waittime_stamp;
	} lkinfo;
	u8 opaque_after[0x328 - 0x2e8];
};
static_assert(offsetof(struct mi_task_struct, lkinfo.waittime_stamp) == 0x2e0);
static_assert(sizeof(struct mi_task_struct) == 0x328);
struct mi_task_struct *get_mi_task_struct(struct task_struct *tsk);
#endif
