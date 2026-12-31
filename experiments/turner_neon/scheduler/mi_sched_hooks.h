/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Xiaomi metis / migt / mi_schedule integration hooks for MT6991 (turner) scheduler.ko.
 * Adapted from MiCode shuntian-x-oss drivers/mihw/include/mi_module.h and stock scheduler.ko.
 */
#ifndef _MI_SCHED_HOOKS_H
#define _MI_SCHED_HOOKS_H

#include <linux/sched.h>
#include <linux/cpumask.h>
#include <linux/export.h>

struct rq;
struct sched_entity;

enum MI_SCHED_MOD {
	GRP_FRAME,
	GT_TASK,
	METIS_TASK,
	MI_SCHED_TYPE,
};

enum LAYERED_LOAD_CMD {
	LAYERED_LOAD_DEC = -1,
	LAYERED_LOAD_UPDATE,
	LAYERED_LOAD_INC,
};

typedef int (*mi_sched_detect_f)(void);
typedef void (*mi_enqueue_task_fair)(struct rq *, struct task_struct *, int);
typedef void (*mi_dequeue_task_fair)(struct rq *, struct task_struct *, int);
typedef void (*mi_try_to_wake_up)(void *nouse, struct task_struct *task);
typedef void (*mi_walt_get_indicies)(struct task_struct *, int *, int *, int, bool *);
typedef void (*mi_find_energy_efficient_cpu)(struct task_struct *, bool *);

struct enqueue_task_fair_hooks {
	mi_enqueue_task_fair f;
};

struct dequeue_task_fair_hooks {
	mi_dequeue_task_fair f;
};

struct mi_try_to_wake_up_hooks {
	mi_try_to_wake_up f;
};

struct walt_get_indicies_hooks {
	mi_walt_get_indicies f;
};

struct find_energy_cpu_hooks {
	mi_find_energy_efficient_cpu f;
};

struct metis_choose_cpu_args {
	unsigned long min_task_util;
	cpumask_t *skip_cpumask;
	cpumask_t *start_clus_cpumask;
	cpumask_t *render_clus_cpumask;
	cpumask_t *cpu_halt_cpumask;
	int reserved;
	int order_index;
	int end_index;
};

#define DEFINE_HOOK(name, return_type, ...)				\
	typedef return_type (*oem_##name##_f)(__VA_ARGS__);		\
	static oem_##name##_f game_##name##_hook = NULL;		\
	void register_game_##name##_hook(oem_##name##_f f)		\
	{								\
		if (likely(f))						\
			game_##name##_hook = f;				\
	}								\
	EXPORT_SYMBOL_GPL(register_game_##name##_hook);			\
	void unregister_game_##name##_hook(void)			\
	{								\
		game_##name##_hook = NULL;				\
	}								\
	EXPORT_SYMBOL_GPL(unregister_game_##name##_hook)

extern mi_sched_detect_f migt_sched_enable;
extern bool migt_sched_enable_fair(void);

extern struct enqueue_task_fair_hooks mi_enqueue_task_fair_func[MI_SCHED_TYPE];
extern struct dequeue_task_fair_hooks mi_dequeue_task_fair_func[MI_SCHED_TYPE];
extern struct mi_try_to_wake_up_hooks mi_try_to_wake_up_func[MI_SCHED_TYPE];
extern struct walt_get_indicies_hooks mi_walt_get_indicies_func[MI_SCHED_TYPE];
extern struct find_energy_cpu_hooks wake_render_func[MI_SCHED_TYPE];

extern void mi_task_fork(void *unused, struct task_struct *p);
extern bool pkg_enable(void);
extern void update_pkg_load(struct task_struct *p, int cpu, int flag,
			    u64 wallclock, u64 delta);

extern void mi_scheduler_tick_hook(struct rq *rq);
extern void mi_after_enqueue_task_hook(void *data, struct rq *rq,
				       struct task_struct *p, int flags);
extern void mi_schedule_hook(struct task_struct *prev, struct task_struct *next,
			     struct rq *rq);
extern void metis_schlat_schedule_hook(struct task_struct *prev,
				       struct task_struct *next, int cpu);
extern void metis_io_schedule_hook(struct task_struct *prev,
				   struct task_struct *next, struct rq *rq);
extern void metis_deadline_schedule(struct task_struct *prev,
				    struct task_struct *next, int cpu);
extern void metis_deadline_try_to_wake_up(struct task_struct *p);
extern void metis_tp_fixup_cumulative_runnable_avg_hook(struct rq *rq,
							struct task_struct *p,
							s64 demand_scaled_delta,
							s64 pred_demand_delta,
							int cmd, void *grp,
							u64 wallclock);
extern bool metis_vip_task(struct task_struct *p);
extern bool mi_lb_enable(struct task_struct *p, int dst_cpu);
extern void mi_select_task_rq_fair(void *data, struct task_struct *p,
				   int sd_flag, int flags, int *target_cpu);
extern bool metis_coldstart_skip_thiscpu_rt(struct task_struct *p, int cpu);
extern void metis_coldstart_rt_find_lowest_rq(struct task_struct *p,
					      struct cpumask *lowest_mask,
					      int ret, int *lowest_cpu,
					      void *unused);
extern bool metis_tp_check_cpu_layered_load(int cpu, unsigned long *util);
extern int metis_choose_cpu_fastpath(struct task_struct *p,
				     struct metis_choose_cpu_args *args,
				     bool *should_skip);
extern int metis_lb_find_busiest_cpu(int this_cpu, int cluster_id,
				     int *task_type);
extern int metis_lb_pull_tasks(int dst_cpu, int src_cpu, struct task_struct *p,
			       int *task_type);
extern void mi_check_preempt_wakeup_hook(void *unused, struct rq *rq,
					 struct task_struct *p, bool *preempt,
					 bool *nopreempt, int wake_flags,
					 struct sched_entity *se,
					 struct sched_entity *pse,
					 int next_buddy_marked,
					 unsigned int gran, bool *skip);
extern void mi_pick_next_task_fair_hook(void *unused, struct rq *rq,
					struct task_struct **p,
					struct sched_entity **se, bool *repick,
					bool simple, struct task_struct *prev);
extern void mi_after_dequeue_task_hook(void *unused, struct rq *rq,
				       struct task_struct *p, int flags);
extern void mi_wake_up_new_task_hook(void *unused, struct task_struct *new);

extern unsigned long (*get_cpu_util_without)(int cpu, struct task_struct *p);
extern cpumask_t ***metis_lb_cpu_array;
extern struct cpumask *metis_lb_cpu_halt_mask;
extern bool (*metis_lb_cpu_overutilized)(int cpu);
extern bool (*metis_lb_check_for_higher_capacity)(int cpu1, int cpu2);

#endif /* _MI_SCHED_HOOKS_H */
