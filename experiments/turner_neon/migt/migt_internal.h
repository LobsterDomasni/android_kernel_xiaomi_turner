/* SPDX-License-Identifier: GPL-2.0 */
#ifndef _MIGT_INTERNAL_H
#define _MIGT_INTERNAL_H

#include <linux/types.h>
#include <linux/cpumask.h>
#include <linux/proc_fs.h>
#include <linux/cpufreq.h>
#include "mi_module.h"

/* External symbols from mi_schedule.ko */
extern enum cluster_type get_cluster_type(int cpu);
extern void register_sched_load_update_hook(int mod, update_task_load_hook f);
extern void unregister_sched_load_update_hook(int mod);

/* External symbols from scheduler.ko */
extern int (*migt_sched_enable)(void);
extern u64 scale_exec_time(u64 delta, struct rq *rq);
extern void register_game_migt_select_cpu_hook(int (*f)(struct task_struct *));
extern void unregister_game_migt_select_cpu_hook(void);
extern void register_game_migt_skip_cpus_hook(bool (*f)(struct cpumask *));
extern void unregister_game_migt_skip_cpus_hook(void);
extern void register_game_migt_should_skip_this_cpu_rt_hook(bool (*f)(struct task_struct *, int));
extern void unregister_game_migt_should_skip_this_cpu_rt_hook(void);
extern void register_game_migt_should_skip_migrate_hook(bool (*f)(struct task_struct *, int));
extern void unregister_game_migt_should_skip_migrate_hook(void);
extern void register_game_migt_skip_sched_tick_migrate_hook(bool (*f)(struct task_struct *, int));
extern void unregister_game_migt_skip_sched_tick_migrate_hook(void);
extern void register_game_migt_should_skip_newidle_balance_hook(bool (*f)(int));
extern void unregister_game_migt_should_skip_newidle_balance_hook(void);
extern void register_game_migt_skip_lowest_rt_hook(void (*f)(struct cpumask *));
extern void unregister_game_migt_skip_lowest_rt_hook(void);
extern void register_game_migt_skip_vip_cpus_hook(void (*f)(struct cpumask *));
extern void unregister_game_migt_skip_vip_cpus_hook(void);

/* External symbols from mtk_fpsgo.ko */
extern void register_game_migt_should_skip_affinity_task_hook(bool (*f)(void));
extern void unregister_game_migt_should_skip_affinity_task_hook(void);
extern void register_game_migt_group_dep_hook(bool (*f)(int));
extern void unregister_game_migt_group_dep_hook(void);

/* External symbols from cpufreq_sugov_ext.ko */
typedef void (*oem_freq_f)(void *unused, unsigned long util, unsigned long freq,
			   unsigned long cap, unsigned long *next_freq,
			   struct cpufreq_policy *policy, bool *need_freq_update);
extern void register_oem_freq_hook(oem_freq_f hook);
extern void unregister_oem_freq_hook(void);

/* External symbols from mtk_core_ctl.ko */
extern int core_ctl_set_boost(bool boost);

/* External symbols from metis.ko */
extern int cpu_to_cluster(int cpu);
extern u64 fas_sched_clock(void);
extern int get_foreground_uid(void);
extern void set_foreground_app(int uid);
extern void mi_set_fas_req(struct mi_task_struct *mi_tsk);
extern void mi_clean_fas_req(struct mi_task_struct *mi_tsk);
extern bool mi_vip_task(struct task_struct *p);
extern bool rq_deadloop_detect(struct rq *rq);
extern unsigned int in_perf_mod;
extern unsigned int perf_min_freq[NUM_SCHED_CLUSTERS];
extern int render_run_cpu;
extern int ui_run_cpu;
extern int show_traced_uid;
extern void register_mi_sched_enable(int mod, mi_sched_detect_f f);
extern void unregister_mi_sched_enable(int mod);
extern void register_mi_find_energy_efficient_cpu(int mod, mi_find_energy_efficient_cpu f);
extern void unregister_mi_find_energy_efficient_cpu(int mod);
extern void register_mi_walt_get_indicies(int mod, mi_walt_get_indicies f);
extern void unregister_mi_walt_get_indicies(int mod);
extern void register_vip_task_detect(int mod, task_detect_f f);
extern void unregister_vip_task_detect(int mod);
extern void register_ui_task_detect(int mod, task_detect_f f, task_detect_f pipe_f);
extern void register_render_task_detect(int mod, task_detect_f f, task_detect_f pipe_f);
extern void register_mi_lb_detect_func(int mod, mi_lb_detect_f f);
extern void unregister_mi_lb_detect_func(int mod);
extern void register_choose_cpu_overutiled(int mod, task_detect_f f);
extern void unregister_choose_cpu_overutiled(int mod);
extern void register_game_migt_skip_cpus_metis_hook(bool (*f)(struct cpumask *));
extern void unregister_game_migt_skip_cpus_metis_hook(void);
extern void register_game_wake_f(void (*f)(struct task_struct *, int));
extern void unregister_game_wake_f(void);
extern void register_mi_enqueue_task_fair_hook(int mod, mi_enqueue_task_fair f);
extern void unregister_mi_enqueue_task_fair_hook(int mod);

/* Cross-CU globals defined in migt.c */
extern unsigned int enable_pkg_monitor;
extern unsigned int set_render_as_stask;
extern unsigned int stask_candidate_num;
extern unsigned int vip_task_max_num;
extern unsigned int ip_task_max_num;
extern unsigned int need_reset_runtime_everytime;
extern unsigned int force_reset_runtime;
extern unsigned int force_forbidden_walt_lb;
extern unsigned int force_viptask_select_rq;
extern unsigned int glk_disable;
extern unsigned int glk_fbreak_enable;
extern unsigned int glk_freq_limit_start;
extern unsigned int glk_freq_limit_walt;
extern unsigned int glk_maxfreq[NUM_SCHED_CLUSTERS];
extern unsigned int glk_minfreq[NUM_SCHED_CLUSTERS];
extern unsigned int gtask_override_schedboost;
extern unsigned int glk_mqs;
extern unsigned int vip_task_schedboost;
extern int stask_prefer_cluster;
extern int render_prefer_cluster;
extern int vip_prefer_cluster;
extern int ip_prefer_cluster;

/* Cross-CU functions in migt.c */
int migt_enable(void);
int migt_affinity_only(void);
void mi_cpu_coregroup_mask(int cpu, struct cpumask *mask);
void update_freq_limit(void);
int get_cur_render_uid(void);
int package_runtime_should_stop(void);
void migt_hook(struct task_struct *p, int cpu, int flag, u64 wallclock, u64 delta);
unsigned int get_migt_thresh(void);

/* Cross-CU functions in migt_sched.c */
void update_migt_reserve_cpus(void);
struct gt_task *get_gt_task(struct task_struct *tsk);
void add_work_to_migt(int uid);
void user_set_game_vip(struct task_struct *p, bool set);
void user_set_game_ip(struct task_struct *p, bool set);
bool is_uuser_set_vip(struct task_struct *p);
int game_task(struct task_struct *p);
bool is_uuser_set_ip(struct task_struct *p);
void reset_render_info(enum RENDER_TYPE type);
void update_render_info(struct task_struct *p, enum RENDER_TYPE type);
bool is_frender_sibling(struct task_struct *p);
int is_render_thread(struct task_struct *p);
void trigger_ceiling_limit(void);
int migt_sched_init(void);
void migt_sched_exit(void);
bool game_vvip_task(struct task_struct *p);
bool game_ssuper_task(struct task_struct *p);
bool game_stask_pipeline(struct task_struct *p);
bool game_render_task(struct task_struct *p);
bool game_render_pipeline(struct task_struct *p);
bool game_lb_control(struct task_struct *p, int src_cpu, int next_cpu, int flag);
bool game_choose_cpu_overutiled(struct task_struct *p);
int migt_choose_exclusive_cpu(struct task_struct *p);
bool migt_skip_cpus(struct cpumask *mask);
bool migt_should_skip_this_cpu_rt(struct task_struct *p, int cpu);
bool migt_should_skip_migrate(struct task_struct *p, int cpu);
bool migt_should_skip_this_cpu(int cpu);
void migt_skip_lowest_rt(struct cpumask *lowest_mask);
void migt_skip_mtk_vip_cpus(struct cpumask *mask);
bool migt_should_skip_mtk_affinity_task(void);
bool migt_add_task_to_second(int pid);
int game_ip_task(struct task_struct *p);
int game_vip_task(struct task_struct *p);
int game_super_task(struct task_struct *p);
void wake_render(struct task_struct *p);
bool game_task_override_schedboost(struct task_struct *p);

/* Cross-CU functions in frame_load.c */
bool frame_load_enable(void);
bool flw_update_freq_enable(void);
void game_wake_task(struct task_struct *p);
bool is_rcal_task(struct task_struct *p, int force);
void frame_load_reset(void);
int frame_load_init(struct proc_dir_entry *parent);
void frame_load_exit(void);

/* Cross-CU functions in game_link.c */
void game_link_init(void);
void game_link_exit(void);

/* Cross-CU functions in game_load.c */
void glk_update_util(void);
int glk_enable(void);
void game_load_update(struct task_struct *p, u64 delta, int cpu);
void glk_force_maxfreq_break(bool flag);
void glk_maxfreq_break(bool flag);
void glk_minfreq_break(bool flag);
void game_load_history_update(unsigned int count);
void game_load_reset(void);
void create_game_load_proc(struct proc_dir_entry *parent);
void delete_game_load_proc(void);
int game_load_init(void);
void game_load_exit(void);

#endif /* _MIGT_INTERNAL_H */
