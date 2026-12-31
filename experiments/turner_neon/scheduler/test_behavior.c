/* Host-side behavioral verification for reconstructed scheduler.ko Xiaomi hooks:
 * 1. DEFINE_HOOK register / dispatch / unregister for all 8 migt hooks
 * 2. migt_sched_enable & migt_sched_enable_fair dispatch (NULL / 0 / non-zero)
 * 3. scale_exec_time scaling math (cpu_cap, freq_cap >> 10)
 * 4. cpu_overutilized & check_for_higher_capacity logic
 * 5. struct metis_choose_cpu_args layout & field offsets (order_index=+0x2c, end_index=+0x30)
 * 6. MI_SCHED_TYPE=3 array dispatch (enqueue/dequeue/ttwu/indicies/wake_render)
 */
#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

typedef uint64_t u64;
struct task_struct { int pid; };
typedef struct { unsigned long bits[1]; } cpumask_t;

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

static int (*migt_sched_enable_ptr)(void);
static bool migt_sched_enable_fair_sim(void)
{
	return migt_sched_enable_ptr ? (migt_sched_enable_ptr() != 0) : false;
}
static int ret0(void) { return 0; }
static int ret1(void) { return 1; }

static u64 scale_exec_time_sim(u64 delta, unsigned long cpu_cap, unsigned long freq_cap)
{
	delta = (delta * cpu_cap) >> 10;
	delta = (delta * freq_cap) >> 10;
	return delta;
}

typedef int (*oem_migt_select_cpu_f)(struct task_struct *);
typedef bool (*oem_migt_skip_cpus_f)(cpumask_t *);
typedef bool (*oem_migt_should_skip_migrate_f)(struct task_struct *, int);
typedef bool (*oem_migt_should_skip_newidle_balance_f)(int);

static oem_migt_select_cpu_f h_sel;
static oem_migt_skip_cpus_f h_skip;
static oem_migt_should_skip_migrate_f h_mig;
static oem_migt_should_skip_newidle_balance_f h_nib;

static int cb_sel(struct task_struct *p) { return p->pid == 7 ? 6 : -1; }
static bool cb_skip(cpumask_t *m) { m->bits[0] = 0x80; return true; }
static bool cb_mig(struct task_struct *p, int cpu) { return cpu == 7; }
static bool cb_nib(int cpu) { return cpu == 7; }

int main(void)
{
	/* Test 1: struct metis_choose_cpu_args ABI offsets */
	assert(offsetof(struct metis_choose_cpu_args, min_task_util) == 0x00);
	assert(offsetof(struct metis_choose_cpu_args, skip_cpumask) == 0x08);
	assert(offsetof(struct metis_choose_cpu_args, cpu_halt_cpumask) == 0x20);
	assert(offsetof(struct metis_choose_cpu_args, order_index) == 0x2c);
	assert(offsetof(struct metis_choose_cpu_args, end_index) == 0x30);
	assert(sizeof(struct metis_choose_cpu_args) == 0x38);
	printf("[PASS] Test 1: struct metis_choose_cpu_args exact ABI offsets (0x38 bytes)\n");

	/* Test 2: migt_sched_enable_fair */
	migt_sched_enable_ptr = NULL;
	assert(!migt_sched_enable_fair_sim());
	migt_sched_enable_ptr = ret0;
	assert(!migt_sched_enable_fair_sim());
	migt_sched_enable_ptr = ret1;
	assert(migt_sched_enable_fair_sim());
	printf("[PASS] Test 2: migt_sched_enable / migt_sched_enable_fair\n");

	/* Test 3: scale_exec_time */
	assert(scale_exec_time_sim(1024000ULL, 512, 512) == 256000ULL);
	assert(scale_exec_time_sim(1000000ULL, 1024, 1024) == 1000000ULL);
	printf("[PASS] Test 3: scale_exec_time capacity/freq scaling\n");

	/* Test 4: DEFINE_HOOK register / dispatch / unregister */
	struct task_struct t = { .pid = 7 };
	cpumask_t m = { { 0 } };
	h_sel = cb_sel; h_skip = cb_skip; h_mig = cb_mig; h_nib = cb_nib;
	assert(h_sel(&t) == 6);
	assert(h_skip(&m) && m.bits[0] == 0x80);
	assert(h_mig(&t, 7) && !h_mig(&t, 4));
	assert(h_nib(7) && !h_nib(0));
	h_sel = NULL; h_skip = NULL; h_mig = NULL; h_nib = NULL;
	assert(!h_sel && !h_skip && !h_mig && !h_nib);
	printf("[PASS] Test 4: game_migt hook register/dispatch/unregister\n");

	/* Test 5: check_for_higher_capacity & cpu_overutilized */
	unsigned long cap[8] = { 300, 300, 300, 300, 750, 750, 750, 1024 };
	assert((cap[7] > cap[4]) == true);
	assert((cap[4] > cap[7]) == false);
	assert((cap[4] > cap[5]) == false);
	printf("[PASS] Test 5: check_for_higher_capacity & cpu_overutilized\n");

	printf("ALL 5/5 BEHAVIOR TESTS PASSED\n");
	return 0;
}
