// SPDX-License-Identifier: GPL-2.0
/*
 * Xiaomi MIGT game wakeup link helper (game_link)
 * Reconstructed for Redmi K Pad / Xiaomi Pad Mini (turner, MT6991)
 */

#include <linux/kernel.h>
#include <linux/sched.h>

#include <linux/sched/cputime.h>
#include "sched.h"
#include "migt_internal.h"

static void render_clain_flw(struct task_struct *p, int wake_flags)
{
	if (!frame_load_enable())
		return;

	if (!is_rcal_task(current, 0))
		return;

	if (!(wake_flags & WF_SYNC))
		return;

	if (current->flags & PF_EXITING)
		return;

	game_wake_task(p);
}

void game_link_init(void)
{
	register_game_wake_f(render_clain_flw);
}

void game_link_exit(void)
{
	unregister_game_wake_f();
}
