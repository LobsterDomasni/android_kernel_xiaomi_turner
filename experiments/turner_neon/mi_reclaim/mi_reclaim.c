// SPDX-License-Identifier: GPL-2.0
/*
 * mi_reclaim - Memory reclaim optimization module
 *
 * Reconstructed for Redmi K Pad / Xiaomi Pad Mini (turner, MT6991)
 * Global17 OS4.0.3.0.XAOMIXM (GKI 6.6.118-android15-8).
 */

#include <linux/atomic.h>
#include <linux/arch_topology.h>
#include <linux/bitmap.h>
#include <linux/cpumask.h>
#include <linux/delay.h>
#include <linux/errno.h>
#include <linux/gfp.h>
#include <linux/init.h>
#include <linux/kasan-enabled.h>
#include <linux/kernel.h>
#include <linux/kobject.h>
#include <linux/kthread.h>
#include <linux/ktime.h>
#include <linux/list.h>
#include <linux/mm.h>
#include <linux/mmzone.h>
#include <linux/module.h>
#include <linux/moduleparam.h>
#include <linux/mutex.h>
#include <linux/oom.h>
#include <linux/preempt.h>
#include <linux/sched.h>
#include <linux/sched/rt.h>
#include <linux/sched/signal.h>
#include <linux/spinlock.h>
#include <linux/string.h>
#include <linux/swap.h>
#include <linux/sysfs.h>
#include <linux/trace_events.h>
#include <linux/vmstat.h>

#include <trace/hooks/mm.h>
#include <trace/hooks/sched.h>
#include <trace/hooks/vmscan.h>

/* External metis VIP helpers */
extern bool mi_vip_task(struct task_struct *p);
extern bool mi_link_vip_task(struct task_struct *tsk);

/* Exported by GKI mm/page_alloc.c */
extern void prep_new_page(struct page *page, unsigned int order,
			  gfp_t gfp_flags, unsigned int alloc_flags);

/* Defined in mm/vmscan.c */
enum scan_balance {
	SCAN_EQUAL,
	SCAN_FRACT,
	SCAN_ANON,
	SCAN_FILE,
};

#define MI_SCAN_NO		0
#define MI_SCAN_ANON_AND_FILE	5

/* Defined in mm/internal.h */
#define ALLOC_HIGHATOMIC	0x200

/* Enable flags */
#define MI_ENABLE_GLOBAL	BIT(0)
#define MI_ENABLE_EFFICIENCY	BIT(1)
#define MI_ENABLE_MASK		0x3u

/* Efficiency flags */
#define MI_EFF_REFILL_POOL	BIT(0)
#define MI_EFF_FREE_POOL	BIT(1)
#define MI_EFF_SKIP_THROTTLE	BIT(2)
#define MI_EFF_FILE_SCAN	BIT(3)
#define MI_EFF_PROC_EXIT	BIT(4)
#define MI_EFF_BALANCE_FILE	BIT(5)
#define MI_EFF_MASK		0x3fu
#define MI_EFF_BASE_NO_POOLS	(MI_EFF_SKIP_THROTTLE | MI_EFF_FILE_SCAN | \
				 MI_EFF_PROC_EXIT | MI_EFF_BALANCE_FILE)

/* Debug flags */
#define MI_DBG_GLOBAL		BIT(0)
#define MI_DBG_EFFICIENCY	BIT(1)
#define MI_DBG_TRACE		BIT(2)
#define MI_DBG_WINDOW_TRACE	BIT(3)
#define MI_DBG_MASK		0xfu

/* Stats flags */
#define MI_STAT_REFILL_POOL	BIT(0)
#define MI_STAT_SKIP_THROTTLE	BIT(1)
#define MI_STAT_FILE_SCAN	BIT(2)
#define MI_STAT_GLOBAL		BIT(3)
#define MI_STAT_IMPORTANT_PROC	BIT(4)
#define MI_STAT_PROC_EXIT	BIT(5)
#define MI_STAT_FREE_POOL	BIT(6)
#define MI_STAT_MASK		0x7fu

/* Per-task OEM bitmask in task->android_oem_data1[3] */
#define MI_TASK_THROTTLE_BYPASS	BIT(0)
#define MI_TASK_GLOBAL_RECLAIM	BIT(2)
#define MI_TASK_SKIP_BIT6	BIT(6)
#define MI_TASK_SKIP_BIT7	BIT(7)

/* Pool sizing constants (pages, 4K page = 256 pages/MB) */
#define PAGES_PER_MB		256
#define FREE_POOL_MIN_MEM_MB	6144
#define FREE_POOL_MIN_MEM_PAGES	((unsigned long)FREE_POOL_MIN_MEM_MB * PAGES_PER_MB)
#define POOL_RATIO_NUM		4
#define POOL_RATIO_DEN		1000
#define REFILL_MIN_HIGH_LOW_MB	15
#define REFILL_MIN_HIGH_HI_MB	60
#define FREE_MIN_HIGH_LOW_MB	15
#define FREE_MIN_HIGH_HI_MB	80
#define FREE_CAPTURE_GAP_MB	15
#define SHRINK_CAPTURE_THRESH_MB 5
#define REFILL_BATCH_PAGES	512
#define MAX_IMPORTANT_PIDS	32
#define GLOBAL_RECLAIM_MAX_MB	1024
#define GLOBAL_RECLAIM_STEP_PAGES 2560
#define GLOBAL_RECLAIM_MIN_STEP	640
#define DEFAULT_WINDOW_MS	1000
#define CAMERA_EXIT_NICE	(-20)
#define REFILL_GFP_MASK		((GFP_HIGHUSER | __GFP_ZERO | __GFP_NOWARN | \
				  __GFP_NORETRY) & ~__GFP_RECLAIM)

enum mi_proc_stat_src {
	MI_SRC_FILE_SCAN = 0,
	MI_SRC_POOL = 1,
	MI_SRC_MAX = 2,
};

struct mi_page_pool {
	spinlock_t lock;
	struct list_head list;
	atomic_t count;
	int high_mark;
	int low_mark;
	int min_high_mark;
};

struct mi_free_pool {
	spinlock_t lock;
	struct list_head list;
	atomic_t count;
	int high_mark;
	int min_high_mark;
	int capture_gap_pages;
	int shrink_capture_threshold;
	int reserve_mark;
	bool refill_enable;
};

struct mi_window_counter {
	ktime_t last_time;
	atomic_t count;
};

struct mi_key_task_stats {
	atomic64_t in_intr;
	atomic64_t qos;
	atomic64_t vip;
	atomic64_t rt;
	atomic64_t exiting;
	atomic64_t kthread;
	atomic64_t not_key;
};

struct mi_coarse_task_stats {
	atomic64_t fg;
	atomic64_t in_intr;
	atomic64_t not_coarse;
};

struct mi_display_link_stats {
	atomic64_t display_link;
	atomic64_t not_link;
};

struct mi_bg_proc_stats {
	atomic64_t adj_ge_200;
	atomic64_t adj_100_199;
	atomic64_t adj_0_99;
	atomic64_t adj_m700_m1;
	atomic64_t adj_m800_m701;
	atomic64_t adj_m900_m801;
	atomic64_t adj_lt_m900;
	atomic64_t native_cnt;
	atomic64_t prio_gt_120;
	atomic64_t prio_eq_120;
	atomic64_t prio_111_119;
	atomic64_t prio_le_110;
	atomic64_t not_bg;
};

struct mi_reclaim_ctrl {
	struct kobject *kobj;
	unsigned int enable_flags;
	unsigned int efficiency_flags;
	spinlock_t flags_lock;

	struct mutex reclaim_lock;
	int global_scan_type;

	unsigned long total_reclaim;
	unsigned long reclaim_times;
	unsigned long total_reclaim_time;
	unsigned long last_reclaim_time;
	unsigned long last_reclaimed;

	struct mi_page_pool refill_pool;
	struct mi_free_pool free_pool;

	struct task_struct *refill_worker;
	bool refill_pending;
	bool refill_pool_refill_enable;
	spinlock_t refill_lock;

	int refill_count;
	int refill_history;
	unsigned long refill_prio_duration;
	bool refill_prio_boost;
	unsigned long refill_alloc_fail_delay;

	int fg_file_scan_threshold;
	int throttle_file_threshold;
	int proc_exit_nice;
	int balance_file_swappiness;
	unsigned long balance_file_warn_pages;
	unsigned long balance_file_line_pages;

	/* Pool & feature statistics */
	atomic64_t refill_pool_alloc_success;
	atomic64_t refill_pool_alloc_fail;
	atomic64_t refill_pool_alloc_skip;
	atomic_t refill_wakeup_count;
	atomic_t refill_success_count;
	atomic_t refill_fail_count;
	atomic64_t refill_total_time;
	atomic64_t refill_total_count;

	atomic64_t free_pool_alloc_success;
	atomic64_t free_pool_alloc_fail;
	atomic64_t free_pool_free_captured;
	atomic64_t free_pool_reserve_skip;
	atomic64_t free_pool_display_link_alloc;
	atomic64_t free_pool_display_link_fail;

	atomic64_t rescue_total;
	atomic64_t rescue_skip_low_file;

	atomic64_t file_scan_count;
	atomic64_t skip_low_file;

	atomic64_t global_scan_file;
	atomic64_t global_scan_anon;
	atomic64_t global_scan_no;
	atomic64_t global_scan_anon_and_file;
	atomic64_t reclaim_task_skip;

	atomic64_t proc_exit_boost_count;
	atomic64_t balance_file_count;
	atomic64_t balance_file_warn_count;
	atomic64_t proc_exit_camera_count;
	atomic64_t proc_exit_skip_non_exiting;

	int window_ms;
	struct mi_window_counter win_free;
	struct mi_window_counter win_extra1;
	struct mi_window_counter win_free_to_pool;
	struct mi_window_counter win_extra2;

	pid_t important_pids[MAX_IMPORTANT_PIDS];
	int important_pid_count;
	spinlock_t important_pid_lock;

	struct mi_key_task_stats key_stats[MI_SRC_MAX];
	struct mi_coarse_task_stats coarse_stats[MI_SRC_MAX];
	struct mi_display_link_stats display_link_stats[MI_SRC_MAX];
	struct mi_bg_proc_stats bg_stats[MI_SRC_MAX];
};

static char *refill_cpus;
module_param(refill_cpus, charp, 0644);
MODULE_PARM_DESC(refill_cpus,
		 "CPU list for refill worker (e.g., '0,1,2,3' or '0-3'). Auto-detect if empty.");

unsigned int mi_reclaim_debug_flags;
unsigned int mi_reclaim_stats_flags;

struct static_key_false __weak movablecore_enabled = STATIC_KEY_FALSE_INIT;
bool __weak movable_node_enabled;

static struct mi_reclaim_ctrl g_reclaim;

static const char *const src_names[MI_SRC_MAX] = {
	"file_scan",
	"pool",
};

static inline void mi_task_set_flag(struct task_struct *tsk, u64 bit)
{
	u64 old, new;

	do {
		old = READ_ONCE(tsk->android_oem_data1[3]);
		new = old | bit;
	} while (cmpxchg(&tsk->android_oem_data1[3], old, new) != old);
}

static inline void mi_task_clear_flag(struct task_struct *tsk, u64 bit)
{
	u64 old, new;

	do {
		old = READ_ONCE(tsk->android_oem_data1[3]);
		new = old & ~bit;
	} while (cmpxchg(&tsk->android_oem_data1[3], old, new) != old);
}

static inline bool mi_task_test_flag(struct task_struct *tsk, u64 bit)
{
	return !!(READ_ONCE(tsk->android_oem_data1[3]) & bit);
}

static noinline void trace_always_write(const char *buf)
{
	__trace_puts(_THIS_IP_, buf, strlen(buf));
}

static noinline void tracing_mark_write(const char *buf)
{
	if (!(mi_reclaim_debug_flags & MI_DBG_TRACE))
		return;
	__trace_puts(_THIS_IP_, buf, strlen(buf));
}

static inline void mi_trace_begin(const char *name, bool always)
{
	char buf[128] = {0};

	snprintf(buf, sizeof(buf), "B|%d|%s\n", current->tgid, name);
	if (always)
		trace_always_write(buf);
	else
		tracing_mark_write(buf);
}

static inline void mi_trace_end(bool always)
{
	char buf[32] = {0};

	snprintf(buf, sizeof(buf), "E|%d\n", current->tgid);
	if (always)
		trace_always_write(buf);
	else
		tracing_mark_write(buf);
}

static inline void mi_trace_counter(const char *name, unsigned long val)
{
	char buf[128] = {0};

	snprintf(buf, sizeof(buf), "C|0|%s|%lu\n", name, val);
	tracing_mark_write(buf);
}

static inline bool has_enough_mem_for_free_pool(void)
{
	return totalram_pages() >= FREE_POOL_MIN_MEM_PAGES;
}

static inline int calc_pool_default_high_mark(int min_high)
{
	unsigned long by_ratio = (totalram_pages() * POOL_RATIO_NUM) / POOL_RATIO_DEN;

	return max_t(int, min_high, (int)by_ratio);
}

bool mi_is_important_task(struct task_struct *task)
{
	if (mi_vip_task(task))
		return true;
	return mi_link_vip_task(task);
}

static noinline void refill_pool_add_page(struct page *page)
{
	unsigned long flags;

	spin_lock_irqsave(&g_reclaim.refill_pool.lock, flags);
	if (!READ_ONCE(g_reclaim.refill_pool_refill_enable)) {
		spin_unlock_irqrestore(&g_reclaim.refill_pool.lock, flags);
		__free_page(page);
		return;
	}
	list_add(&page->lru, &g_reclaim.refill_pool.list);
	atomic_inc(&g_reclaim.refill_pool.count);
	mod_node_page_state(&contig_page_data, NR_KERNEL_MISC_RECLAIMABLE, 1);
	spin_unlock_irqrestore(&g_reclaim.refill_pool.lock, flags);
}

static noinline bool free_pool_add_page(struct page *page)
{
	unsigned long flags;

	spin_lock_irqsave(&g_reclaim.free_pool.lock, flags);
	if (!READ_ONCE(g_reclaim.free_pool.refill_enable) ||
	    atomic_read(&g_reclaim.free_pool.count) >= g_reclaim.free_pool.high_mark) {
		spin_unlock_irqrestore(&g_reclaim.free_pool.lock, flags);
		return false;
	}
	list_add(&page->lru, &g_reclaim.free_pool.list);
	atomic_inc(&g_reclaim.free_pool.count);
	mod_node_page_state(&contig_page_data, NR_KERNEL_MISC_RECLAIMABLE, 1);
	spin_unlock_irqrestore(&g_reclaim.free_pool.lock, flags);
	return true;
}

static noinline struct page *free_pool_remove_page(struct zone *zone)
{
	struct page *page = NULL;
	unsigned long flags;

	if (zone_idx(zone) < ZONE_NORMAL)
		return NULL;

	spin_lock_irqsave(&g_reclaim.free_pool.lock, flags);
	mi_trace_counter("free_pool_delete", atomic_read(&g_reclaim.free_pool.count));
	if (!list_empty(&g_reclaim.free_pool.list)) {
		page = list_first_entry(&g_reclaim.free_pool.list, struct page, lru);
		list_del(&page->lru);
		atomic_dec(&g_reclaim.free_pool.count);
		mod_node_page_state(&contig_page_data, NR_KERNEL_MISC_RECLAIMABLE, -1);
	}
	spin_unlock_irqrestore(&g_reclaim.free_pool.lock, flags);

	return page;
}

static noinline struct page *refill_pool_remove_page(struct zone *zone)
{
	struct page *page = NULL;
	unsigned long flags;

	if (zone_idx(zone) < ZONE_NORMAL)
		return NULL;

	spin_lock_irqsave(&g_reclaim.refill_pool.lock, flags);
	mi_trace_counter("refill_pool_delete", atomic_read(&g_reclaim.refill_pool.count));
	if (!list_empty(&g_reclaim.refill_pool.list)) {
		page = list_first_entry(&g_reclaim.refill_pool.list, struct page, lru);
		list_del(&page->lru);
		atomic_dec(&g_reclaim.refill_pool.count);
		mod_node_page_state(&contig_page_data, NR_KERNEL_MISC_RECLAIMABLE, -1);
	}
	spin_unlock_irqrestore(&g_reclaim.refill_pool.lock, flags);

	return page;
}

static noinline void window_trace_free_pool(void)
{
	ktime_t now = ktime_get();
	s64 delta_ms = ktime_to_ms(ktime_sub(now, g_reclaim.win_free_to_pool.last_time));
	int win_ms = g_reclaim.window_ms > 0 ? g_reclaim.window_ms : DEFAULT_WINDOW_MS;

	atomic_inc(&g_reclaim.win_free_to_pool.count);
	if (delta_ms >= win_ms) {
		int cnt = atomic_xchg(&g_reclaim.win_free_to_pool.count, 0);

		g_reclaim.win_free_to_pool.last_time = now;
		mi_trace_counter("window_free_to_pool", (unsigned long)cnt);
	}
}

static noinline bool is_key_task(enum mi_proc_stat_src src)
{
	struct task_struct *tsk = current;

	if (in_interrupt()) {
		if (mi_reclaim_stats_flags & MI_STAT_IMPORTANT_PROC)
			atomic64_inc(&g_reclaim.key_stats[src].in_intr);
		return false;
	}

	if (mi_vip_task(tsk) || mi_link_vip_task(tsk)) {
		if (mi_reclaim_stats_flags & MI_STAT_IMPORTANT_PROC)
			atomic64_inc(&g_reclaim.key_stats[src].vip);
		return true;
	}

	if (rt_task(tsk)) {
		if (mi_reclaim_stats_flags & MI_STAT_IMPORTANT_PROC)
			atomic64_inc(&g_reclaim.key_stats[src].rt);
		return true;
	}

	if (fatal_signal_pending(tsk) || (tsk->flags & PF_EXITING)) {
		if (mi_reclaim_stats_flags & MI_STAT_IMPORTANT_PROC)
			atomic64_inc(&g_reclaim.key_stats[src].exiting);
		return true;
	}

	if (tsk->prio <= 110 && (tsk->flags & PF_KTHREAD)) {
		if (mi_reclaim_stats_flags & MI_STAT_IMPORTANT_PROC)
			atomic64_inc(&g_reclaim.key_stats[src].kthread);
		return true;
	}

	if (mi_reclaim_stats_flags & MI_STAT_IMPORTANT_PROC)
		atomic64_inc(&g_reclaim.key_stats[src].not_key);
	return false;
}

static noinline int add_important_pid(pid_t pid)
{
	unsigned long flags;
	int i;

	spin_lock_irqsave(&g_reclaim.important_pid_lock, flags);
	for (i = 0; i < g_reclaim.important_pid_count; i++) {
		if (i >= MAX_IMPORTANT_PIDS)
			break;
		if (g_reclaim.important_pids[i] == pid) {
			spin_unlock_irqrestore(&g_reclaim.important_pid_lock, flags);
			return 0;
		}
	}

	if (g_reclaim.important_pid_count >= MAX_IMPORTANT_PIDS) {
		spin_unlock_irqrestore(&g_reclaim.important_pid_lock, flags);
		return -ENOSPC;
	}

	g_reclaim.important_pids[g_reclaim.important_pid_count++] = pid;
	spin_unlock_irqrestore(&g_reclaim.important_pid_lock, flags);

	if (mi_reclaim_debug_flags)
		pr_info("mi_reclaim: added pid %d to important list (count=%d)\n",
			pid, g_reclaim.important_pid_count);
	return 0;
}

static noinline int remove_important_pid(pid_t pid)
{
	unsigned long flags;
	int i, j;

	spin_lock_irqsave(&g_reclaim.important_pid_lock, flags);
	for (i = 0; i < g_reclaim.important_pid_count; i++) {
		if (i >= MAX_IMPORTANT_PIDS)
			break;
		if (g_reclaim.important_pids[i] == pid) {
			for (j = i; j < g_reclaim.important_pid_count - 1; j++)
				g_reclaim.important_pids[j] = g_reclaim.important_pids[j + 1];
			g_reclaim.important_pid_count--;
			spin_unlock_irqrestore(&g_reclaim.important_pid_lock, flags);

			if (mi_reclaim_debug_flags)
				pr_info("mi_reclaim: removed pid %d from important list (count=%d)\n",
					pid, g_reclaim.important_pid_count);
			return 0;
		}
	}
	spin_unlock_irqrestore(&g_reclaim.important_pid_lock, flags);
	return -ENOENT;
}

static bool is_pid_in_important_list(pid_t pid)
{
	unsigned long flags;
	bool found = false;
	int i;

	spin_lock_irqsave(&g_reclaim.important_pid_lock, flags);
	for (i = 0; i < g_reclaim.important_pid_count; i++) {
		if (i >= MAX_IMPORTANT_PIDS)
			break;
		if (g_reclaim.important_pids[i] == pid) {
			found = true;
			break;
		}
	}
	spin_unlock_irqrestore(&g_reclaim.important_pid_lock, flags);
	return found;
}

static noinline void mi_reset_stats(void)
{
	int i;

	atomic64_set(&g_reclaim.refill_pool_alloc_success, 0);
	atomic64_set(&g_reclaim.refill_pool_alloc_fail, 0);
	atomic64_set(&g_reclaim.refill_pool_alloc_skip, 0);
	atomic64_set(&g_reclaim.free_pool_alloc_success, 0);
	atomic64_set(&g_reclaim.free_pool_alloc_fail, 0);
	atomic64_set(&g_reclaim.free_pool_free_captured, 0);
	atomic64_set(&g_reclaim.free_pool_reserve_skip, 0);
	atomic64_set(&g_reclaim.free_pool_display_link_alloc, 0);
	atomic64_set(&g_reclaim.free_pool_display_link_fail, 0);
	atomic_set(&g_reclaim.refill_wakeup_count, 0);
	atomic_set(&g_reclaim.refill_success_count, 0);
	atomic_set(&g_reclaim.refill_fail_count, 0);
	atomic64_set(&g_reclaim.rescue_total, 0);
	atomic64_set(&g_reclaim.rescue_skip_low_file, 0);
	atomic64_set(&g_reclaim.refill_total_time, 0);
	atomic64_set(&g_reclaim.refill_total_count, 0);
	atomic64_set(&g_reclaim.file_scan_count, 0);
	atomic64_set(&g_reclaim.skip_low_file, 0);
	atomic64_set(&g_reclaim.global_scan_file, 0);
	atomic64_set(&g_reclaim.global_scan_anon, 0);
	atomic64_set(&g_reclaim.global_scan_no, 0);
	atomic64_set(&g_reclaim.global_scan_anon_and_file, 0);
	atomic64_set(&g_reclaim.reclaim_task_skip, 0);
	atomic64_set(&g_reclaim.proc_exit_boost_count, 0);
	atomic64_set(&g_reclaim.proc_exit_camera_count, 0);
	atomic64_set(&g_reclaim.proc_exit_skip_non_exiting, 0);
	atomic64_set(&g_reclaim.balance_file_count, 0);
	atomic64_set(&g_reclaim.balance_file_warn_count, 0);

	g_reclaim.window_ms = DEFAULT_WINDOW_MS;
	g_reclaim.win_free.last_time = ktime_get();
	atomic_set(&g_reclaim.win_free.count, 0);
	g_reclaim.win_extra1.last_time = ktime_get();
	atomic_set(&g_reclaim.win_extra1.count, 0);
	g_reclaim.win_free_to_pool.last_time = ktime_get();
	atomic_set(&g_reclaim.win_free_to_pool.count, 0);
	g_reclaim.win_extra2.last_time = ktime_get();
	atomic_set(&g_reclaim.win_extra2.count, 0);

	for (i = 0; i < MI_SRC_MAX; i++) {
		atomic64_set(&g_reclaim.key_stats[i].in_intr, 0);
		atomic64_set(&g_reclaim.key_stats[i].qos, 0);
		atomic64_set(&g_reclaim.key_stats[i].vip, 0);
		atomic64_set(&g_reclaim.key_stats[i].rt, 0);
		atomic64_set(&g_reclaim.key_stats[i].exiting, 0);
		atomic64_set(&g_reclaim.key_stats[i].kthread, 0);
		atomic64_set(&g_reclaim.key_stats[i].not_key, 0);

		atomic64_set(&g_reclaim.coarse_stats[i].fg, 0);
		atomic64_set(&g_reclaim.coarse_stats[i].in_intr, 0);
		atomic64_set(&g_reclaim.coarse_stats[i].not_coarse, 0);

		atomic64_set(&g_reclaim.display_link_stats[i].display_link, 0);
		atomic64_set(&g_reclaim.display_link_stats[i].not_link, 0);

		atomic64_set(&g_reclaim.bg_stats[i].adj_ge_200, 0);
		atomic64_set(&g_reclaim.bg_stats[i].adj_100_199, 0);
		atomic64_set(&g_reclaim.bg_stats[i].adj_0_99, 0);
		atomic64_set(&g_reclaim.bg_stats[i].adj_m700_m1, 0);
		atomic64_set(&g_reclaim.bg_stats[i].adj_m800_m701, 0);
		atomic64_set(&g_reclaim.bg_stats[i].adj_m900_m801, 0);
		atomic64_set(&g_reclaim.bg_stats[i].adj_lt_m900, 0);
		atomic64_set(&g_reclaim.bg_stats[i].native_cnt, 0);
		atomic64_set(&g_reclaim.bg_stats[i].prio_gt_120, 0);
		atomic64_set(&g_reclaim.bg_stats[i].prio_eq_120, 0);
		atomic64_set(&g_reclaim.bg_stats[i].prio_111_119, 0);
		atomic64_set(&g_reclaim.bg_stats[i].prio_le_110, 0);
		atomic64_set(&g_reclaim.bg_stats[i].not_bg, 0);
	}

	g_reclaim.total_reclaim = 0;
	g_reclaim.reclaim_times = 0;
	g_reclaim.total_reclaim_time = 0;
	g_reclaim.last_reclaim_time = 0;
}

static int refill_worker_fn(void *data)
{
	cpumask_t mask;
	int ret;

	cpumask_clear(&mask);
	if (refill_cpus && refill_cpus[0] != '\0') {
		ret = cpulist_parse(refill_cpus, &mask);
		if (ret || cpumask_empty(&mask)) {
			pr_warn("mi_reclaim: invalid refill_cpus '%s', using auto-detect\n",
				refill_cpus);
			goto auto_detect;
		}
	} else {
auto_detect:
		{
			int cpu, min_cpu = -1;
			unsigned long min_cap = ULONG_MAX;

			cpumask_clear(&mask);
			for_each_online_cpu(cpu) {
				unsigned long cap = per_cpu(cpu_scale, cpu);

				if (cap < min_cap) {
					min_cap = cap;
					min_cpu = cpu;
				}
			}

			if (min_cpu >= 0) {
				cpumask_and(&mask, cpu_online_mask,
					    topology_cluster_cpumask(min_cpu));
				if (cpumask_empty(&mask))
					cpumask_copy(&mask, cpu_online_mask);
			} else {
				cpumask_copy(&mask, cpu_online_mask);
			}
			pr_info("mi_reclaim: refill worker CPUs: %*pbl\n",
				cpumask_pr_args(&mask));
		}
	}

	ret = set_cpus_allowed_ptr(current, &mask);
	if (ret)
		pr_warn("mi_reclaim: failed to set refill worker CPU affinity: %d\n", ret);

	while (1) {
		set_current_state(TASK_INTERRUPTIBLE);
		if (kthread_should_stop())
			break;

		/* Consume the queued wake even if cleanup disabled refill. */
		if (!READ_ONCE(g_reclaim.refill_pending)) {
			schedule();
			continue;
		}

		set_current_state(TASK_RUNNING);
		g_reclaim.refill_count = 0;
		mi_trace_begin("refill", true);

		while (!kthread_should_stop() && READ_ONCE(g_reclaim.refill_pool_refill_enable) &&
		       atomic_read(&g_reclaim.refill_pool.count) <
		       g_reclaim.refill_pool.high_mark) {
			ktime_t start = ktime_get();
			int batch = 0;
			int i;

			for (i = 0; i < REFILL_BATCH_PAGES && !kthread_should_stop() &&
			     READ_ONCE(g_reclaim.refill_pool_refill_enable) &&
			     atomic_read(&g_reclaim.refill_pool.count) <
			     g_reclaim.refill_pool.high_mark; i++) {
				struct page *page = alloc_pages(REFILL_GFP_MASK, 0);

				if (page) {
					refill_pool_add_page(page);
					batch++;
					if (mi_reclaim_stats_flags & MI_STAT_REFILL_POOL)
						atomic_inc(&g_reclaim.refill_success_count);
				} else {
					if (mi_reclaim_stats_flags & MI_STAT_REFILL_POOL)
						atomic_inc(&g_reclaim.refill_fail_count);
					if (g_reclaim.refill_alloc_fail_delay)
						msleep(g_reclaim.refill_alloc_fail_delay);
				}
			}

			{
				s64 ms = ktime_to_ms(ktime_sub(ktime_get(), start));

				if (batch > 0 && (mi_reclaim_stats_flags & MI_STAT_REFILL_POOL)) {
					atomic64_add(ms, &g_reclaim.refill_total_time);
					atomic64_inc(&g_reclaim.refill_total_count);
				}
			}

			g_reclaim.refill_count += batch;
			g_reclaim.refill_history += batch;
			if (!batch)
				break;
		}

		{
			char msg[128] = {0};

			snprintf(msg, sizeof(msg), "refill done: pool=%d refilled=%d",
				 atomic_read(&g_reclaim.refill_pool.count),
				 g_reclaim.refill_count);
			mi_trace_begin(msg, true);
			mi_trace_end(true);
			mi_trace_end(true);
		}

		{
			unsigned long flags;

			spin_lock_irqsave(&g_reclaim.refill_lock, flags);
			WRITE_ONCE(g_reclaim.refill_pending, false);
			spin_unlock_irqrestore(&g_reclaim.refill_lock, flags);
		}
	}

	set_current_state(TASK_RUNNING);
	return 0;
}

/* ==================== Vendor Hook Handlers ==================== */

static void mi_alloc_pages_reclaim_bypass(void *data, gfp_t gfp_mask, int order,
					  int alloc_flags, int migratetype,
					  struct page **page)
{
	struct task_struct *tsk = current;
	bool is_key, is_coarse, is_display_link = false;
	enum zone_type high_zoneidx;
	struct zoneref *z;
	struct zone *zone;

	if (order != 0)
		return;
	if (!(g_reclaim.enable_flags & MI_ENABLE_EFFICIENCY))
		return;

	if (*page) {
		if (mi_reclaim_stats_flags & MI_STAT_REFILL_POOL)
			atomic64_inc(&g_reclaim.refill_pool_alloc_skip);
		return;
	}

	if (tsk == g_reclaim.refill_worker)
		return;
	if (!(g_reclaim.efficiency_flags & (MI_EFF_REFILL_POOL | MI_EFF_FREE_POOL)))
		return;

	is_key = is_key_task(MI_SRC_POOL);

	if (in_interrupt()) {
		if (mi_reclaim_stats_flags & MI_STAT_IMPORTANT_PROC)
			atomic64_inc(&g_reclaim.coarse_stats[MI_SRC_POOL].in_intr);
		is_coarse = false;
	} else if (tsk->signal) {
		short adj = tsk->signal->oom_score_adj;
		int prio = tsk->prio;

		if (mi_reclaim_stats_flags & MI_STAT_IMPORTANT_PROC) {
			if (adj >= 250)
				atomic64_inc(&g_reclaim.bg_stats[MI_SRC_POOL].adj_ge_200);
			else if (adj >= 100)
				atomic64_inc(&g_reclaim.bg_stats[MI_SRC_POOL].adj_100_199);
			else if (adj >= 0)
				atomic64_inc(&g_reclaim.bg_stats[MI_SRC_POOL].adj_0_99);
			else if (adj >= -700)
				atomic64_inc(&g_reclaim.bg_stats[MI_SRC_POOL].adj_m700_m1);
			else if (adj >= -800)
				atomic64_inc(&g_reclaim.bg_stats[MI_SRC_POOL].adj_m800_m701);
			else if (adj >= -900)
				atomic64_inc(&g_reclaim.bg_stats[MI_SRC_POOL].adj_m900_m801);
			else {
				atomic64_inc(&g_reclaim.bg_stats[MI_SRC_POOL].adj_lt_m900);
				if (adj == OOM_SCORE_ADJ_MIN)
					atomic64_inc(&g_reclaim.bg_stats[MI_SRC_POOL].native_cnt);
			}

			if (prio > 120)
				atomic64_inc(&g_reclaim.bg_stats[MI_SRC_POOL].prio_gt_120);
			else if (prio == 120)
				atomic64_inc(&g_reclaim.bg_stats[MI_SRC_POOL].prio_eq_120);
			else if (prio >= 111)
				atomic64_inc(&g_reclaim.bg_stats[MI_SRC_POOL].prio_111_119);
			else
				atomic64_inc(&g_reclaim.bg_stats[MI_SRC_POOL].prio_le_110);
		}

		if (adj >= 250 || (prio >= 120 && adj == OOM_SCORE_ADJ_MIN) || prio > 120) {
			if (mi_reclaim_stats_flags & MI_STAT_IMPORTANT_PROC)
				atomic64_inc(&g_reclaim.coarse_stats[MI_SRC_POOL].not_coarse);
			is_coarse = false;
		} else {
			if (mi_reclaim_stats_flags & MI_STAT_IMPORTANT_PROC)
				atomic64_inc(&g_reclaim.bg_stats[MI_SRC_POOL].not_bg);
			if (mi_reclaim_stats_flags & MI_STAT_IMPORTANT_PROC)
				atomic64_inc(&g_reclaim.coarse_stats[MI_SRC_POOL].fg);
			is_coarse = true;
		}
	} else {
		if (mi_reclaim_stats_flags & MI_STAT_IMPORTANT_PROC)
			atomic64_inc(&g_reclaim.coarse_stats[MI_SRC_POOL].fg);
		is_coarse = true;
	}

	if (is_pid_in_important_list(tsk->tgid)) {
		if (mi_vip_task(tsk) || mi_link_vip_task(tsk) || rt_task(tsk)) {
			if (mi_reclaim_stats_flags & MI_STAT_IMPORTANT_PROC)
				atomic64_inc(&g_reclaim.display_link_stats[MI_SRC_POOL].display_link);
			is_display_link = true;
		} else {
			if (mi_reclaim_stats_flags & MI_STAT_IMPORTANT_PROC)
				atomic64_inc(&g_reclaim.display_link_stats[MI_SRC_POOL].not_link);
		}
	}

	if (!is_display_link && !is_key && !is_coarse) {
		mi_trace_begin("pool: not eligible", false);
		mi_trace_end(false);
		return;
	}

	high_zoneidx = __gfp_zone(gfp_mask);
	if (high_zoneidx < ZONE_NORMAL)
		return;

	{
		struct zonelist *zl = node_zonelist(numa_node_id(), gfp_mask);

		for (z = zl->_zonerefs; z->zone && z->zone_idx > high_zoneidx; z++)
			;
	}
	zone = z ? zonelist_zone(z) : NULL;
	if (!zone)
		return;

	if (mi_reclaim_debug_flags & MI_DBG_TRACE) {
		long free_pages = global_zone_page_state(NR_FREE_PAGES);
		long real_free = free_pages;

		mi_trace_counter("inactive_file", global_node_page_state(NR_INACTIVE_FILE));
		mi_trace_counter("active_file", global_node_page_state(NR_ACTIVE_FILE));
		mi_trace_counter("free_pages", free_pages);
		mi_trace_counter("cma_free", global_zone_page_state(NR_FREE_CMA_PAGES));
		mi_trace_counter("highatomic", zone->nr_reserved_highatomic);

		if (!(alloc_flags & ALLOC_HIGHATOMIC))
			real_free -= zone->nr_reserved_highatomic;
		if (!(gfp_mask & __GFP_MOVABLE))
			real_free -= global_zone_page_state(NR_FREE_CMA_PAGES);
		if (real_free < 0)
			real_free = 0;
		mi_trace_counter("real_free", (unsigned long)real_free);
	}

	if (g_reclaim.efficiency_flags & MI_EFF_FREE_POOL) {
		if (!is_display_link && g_reclaim.important_pid_count > 0 &&
		    atomic_read(&g_reclaim.free_pool.count) <=
		    g_reclaim.free_pool.reserve_mark) {
			if (mi_reclaim_stats_flags & MI_STAT_FREE_POOL)
				atomic64_inc(&g_reclaim.free_pool_reserve_skip);
			mi_trace_begin("free_pool_reserve_skip", false);
			mi_trace_end(false);
		} else {
			*page = free_pool_remove_page(zone);
			if (*page) {
				prep_new_page(*page, 0, gfp_mask & ~__GFP_DIRECT_RECLAIM,
					      alloc_flags);
				if (mi_reclaim_stats_flags & MI_STAT_FREE_POOL) {
					atomic64_inc(&g_reclaim.free_pool_alloc_success);
					if (is_display_link)
						atomic64_inc(&g_reclaim.free_pool_display_link_alloc);
				}
				goto got_page;
			}
			if (mi_reclaim_stats_flags & MI_STAT_FREE_POOL) {
				atomic64_inc(&g_reclaim.free_pool_alloc_fail);
				if (is_display_link)
					atomic64_inc(&g_reclaim.free_pool_display_link_fail);
			}
		}
	}

	if (g_reclaim.efficiency_flags & MI_EFF_REFILL_POOL) {
		*page = refill_pool_remove_page(zone);
		if (mi_reclaim_stats_flags & MI_STAT_REFILL_POOL) {
			if (*page)
				atomic64_inc(&g_reclaim.refill_pool_alloc_success);
			else
				atomic64_inc(&g_reclaim.refill_pool_alloc_fail);
		}
	}

got_page:
	if (*page) {
		if (mi_reclaim_debug_flags & MI_DBG_EFFICIENCY)
			pr_info("mi_reclaim efficiency: pool alloc: %s got page from pool\n",
				tsk->comm);
		mi_trace_begin("pool_s", false);
		mi_trace_end(false);
	} else {
		mi_trace_begin("pool_f", false);
		mi_trace_end(false);
		mi_trace_counter("pool_miss", 1);
	}
}

static void mi_free_page_to_pool(void *data, struct page *page, int order,
				 int migratetype, bool *bypass)
{
	struct zone *zone;
	unsigned long free_pages, cma_free, avail, threshold;

	if (order != 0)
		return;

	if (mi_reclaim_debug_flags & MI_DBG_WINDOW_TRACE) {
		ktime_t now = ktime_get();
		s64 delta_ms = ktime_to_ms(ktime_sub(now, g_reclaim.win_free.last_time));
		int win_ms = g_reclaim.window_ms > 0 ? g_reclaim.window_ms : DEFAULT_WINDOW_MS;

		atomic_inc(&g_reclaim.win_free.count);
		if (delta_ms >= win_ms) {
			int cnt = atomic_xchg(&g_reclaim.win_free.count, 0);

			g_reclaim.win_free.last_time = now;
			mi_trace_counter("window_free", (unsigned long)cnt);
		}
	}

	if (*bypass)
		return;

	zone = page_zone(page);
	if (!zone || zone_idx(zone) != ZONE_NORMAL)
		return;

	if (!(g_reclaim.enable_flags & MI_ENABLE_EFFICIENCY))
		return;
	if (!(g_reclaim.efficiency_flags & MI_EFF_FREE_POOL))
		return;
	if (migratetype > MIGRATE_MOVABLE)
		return;
	if (!READ_ONCE(g_reclaim.free_pool.refill_enable))
		return;

	free_pages = zone_page_state(zone, NR_FREE_PAGES);
	cma_free = zone_page_state(zone, NR_FREE_CMA_PAGES);
	avail = READ_ONCE(zone->nr_reserved_highatomic);
	if (free_pages <= cma_free || free_pages - cma_free <= avail)
		return;
	avail = free_pages - cma_free - avail;
	threshold = min_wmark_pages(zone) + g_reclaim.free_pool.capture_gap_pages;
	if (avail <= threshold)
		return;

	if (current == g_reclaim.refill_worker)
		return;

	if (atomic_read(&g_reclaim.free_pool.count) >= g_reclaim.free_pool.high_mark)
		return;

	if (!free_pool_add_page(page))
		return;
	*bypass = true;

	if (mi_reclaim_debug_flags & MI_DBG_WINDOW_TRACE)
		window_trace_free_pool();

	if (mi_reclaim_stats_flags & MI_STAT_FREE_POOL)
		atomic64_inc(&g_reclaim.free_pool_free_captured);

	mi_trace_begin("free_pool_add", false);
	mi_trace_end(false);
}

static void mi_get_page_wmark_handler(void *data, unsigned int alloc_flags,
				      unsigned long *page_wmark)
{
	unsigned long flags;

	if (!(g_reclaim.efficiency_flags & MI_EFF_REFILL_POOL))
		return;
	if (!READ_ONCE(g_reclaim.refill_pool_refill_enable))
		return;
	if (atomic_read(&g_reclaim.refill_pool.count) >= g_reclaim.refill_pool.low_mark)
		return;

	spin_lock_irqsave(&g_reclaim.refill_lock, flags);
	if (g_reclaim.refill_pending) {
		spin_unlock_irqrestore(&g_reclaim.refill_lock, flags);
		return;
	}
	WRITE_ONCE(g_reclaim.refill_pending, true);
	if (mi_reclaim_stats_flags & MI_STAT_REFILL_POOL)
		atomic_inc(&g_reclaim.refill_wakeup_count);
	spin_unlock_irqrestore(&g_reclaim.refill_lock, flags);

	wake_up_process(g_reclaim.refill_worker);
}

static void mi_alloc_pages_slowpath_start(void *data, u64 *stime)
{
	if (!(g_reclaim.enable_flags & MI_ENABLE_EFFICIENCY))
		return;
	if (mi_reclaim_debug_flags & MI_DBG_EFFICIENCY)
		pr_info("mi_reclaim efficiency: slowpath start: %s (refill_pool_count=%d)\n",
			current->comm, atomic_read(&g_reclaim.refill_pool.count));
}

static void mi_direct_reclaim_end(void *data, int prio)
{
	if (!(g_reclaim.enable_flags & MI_ENABLE_EFFICIENCY))
		return;

	if (mi_task_test_flag(current, MI_TASK_THROTTLE_BYPASS)) {
		mi_task_clear_flag(current, MI_TASK_THROTTLE_BYPASS);
		if (mi_reclaim_debug_flags & MI_DBG_EFFICIENCY)
			pr_info("mi_reclaim efficiency: direct reclaim end: clear throttle bit for %s\n",
				current->comm);
	}

	if (mi_reclaim_debug_flags & MI_DBG_EFFICIENCY)
		pr_info("mi_reclaim efficiency: direct reclaim end: %s\n", current->comm);
}

static void mi_tune_scan_type(void *data, enum scan_balance *scan_type)
{
	struct task_struct *tsk = current;

	if (!(g_reclaim.enable_flags & MI_ENABLE_EFFICIENCY))
		return;

	if (mi_task_test_flag(tsk, MI_TASK_SKIP_BIT6) ||
	    mi_task_test_flag(tsk, MI_TASK_SKIP_BIT7)) {
		if (mi_reclaim_stats_flags & MI_STAT_GLOBAL)
			atomic64_inc(&g_reclaim.reclaim_task_skip);
		return;
	}

	if ((g_reclaim.efficiency_flags & MI_EFF_SKIP_THROTTLE) &&
	    mi_task_test_flag(tsk, MI_TASK_THROTTLE_BYPASS)) {
		mi_task_clear_flag(tsk, MI_TASK_THROTTLE_BYPASS);
		mi_trace_begin("scan file", false);
		*scan_type = SCAN_FILE;
		mi_trace_end(false);
		return;
	}

	if (mi_task_test_flag(tsk, MI_TASK_GLOBAL_RECLAIM)) {
		int st = g_reclaim.global_scan_type;

		if (mi_reclaim_debug_flags & MI_DBG_GLOBAL) {
			const char *name;

			if (st == SCAN_ANON)
				name = "SCAN_ANON";
			else if (st == SCAN_FILE)
				name = "SCAN_FILE";
			else if (st == MI_SCAN_ANON_AND_FILE)
				name = "SCAN_ANON+FILE";
			else
				name = "SCAN_NO";
			pr_info("mi_reclaim global: tune scan_type: %d (%s)\n", st, name);
		}

		if (st != MI_SCAN_NO) {
			*scan_type = st;
			if (mi_reclaim_stats_flags & MI_STAT_GLOBAL) {
				if (st == SCAN_FILE)
					atomic64_inc(&g_reclaim.global_scan_file);
				else if (st == SCAN_ANON)
					atomic64_inc(&g_reclaim.global_scan_anon);
				else if (st == MI_SCAN_ANON_AND_FILE)
					atomic64_inc(&g_reclaim.global_scan_anon_and_file);
			}
		} else if (mi_reclaim_stats_flags & MI_STAT_GLOBAL) {
			atomic64_inc(&g_reclaim.global_scan_no);
		}
		return;
	}

	if (tsk->flags & PF_KSWAPD)
		return;
	if (!(g_reclaim.efficiency_flags & MI_EFF_FILE_SCAN))
		return;
	if (!is_key_task(MI_SRC_FILE_SCAN))
		return;

	if (global_node_page_state(NR_INACTIVE_FILE) > g_reclaim.fg_file_scan_threshold) {
		mi_trace_begin("scan file", false);
		*scan_type = SCAN_FILE;
		mi_trace_end(false);
		if (mi_reclaim_stats_flags & MI_STAT_FILE_SCAN)
			atomic64_inc(&g_reclaim.file_scan_count);
	} else {
		if (mi_reclaim_stats_flags & MI_STAT_FILE_SCAN)
			atomic64_inc(&g_reclaim.skip_low_file);
	}
}

static void mi_throttle_direct_reclaim_bypass(void *data, bool *bypass)
{
	unsigned long file_pages;

	if (!(g_reclaim.enable_flags & MI_ENABLE_EFFICIENCY))
		return;
	if (!(g_reclaim.efficiency_flags & MI_EFF_SKIP_THROTTLE))
		return;

	file_pages = global_node_page_state(NR_INACTIVE_FILE) +
		     global_node_page_state(NR_ACTIVE_FILE);
	if (file_pages < g_reclaim.throttle_file_threshold) {
		if (mi_reclaim_stats_flags & MI_STAT_SKIP_THROTTLE)
			atomic64_inc(&g_reclaim.rescue_skip_low_file);
		return;
	}

	mi_task_set_flag(current, MI_TASK_THROTTLE_BYPASS);

	if (mi_reclaim_debug_flags & MI_DBG_EFFICIENCY)
		pr_info("mi_reclaim efficiency: skip throttle: %s\n",
			current->group_leader->comm);

	if (mi_reclaim_stats_flags & MI_STAT_SKIP_THROTTLE)
		atomic64_inc(&g_reclaim.rescue_total);

	mi_trace_begin("skip throttle", false);
	*bypass = true;
	mi_trace_end(false);
}

static void mi_free_task(void *data, struct task_struct *p)
{
	pid_t tgid;

	if (!p || p->group_leader != p)
		return;

	tgid = p->tgid;
	if (!is_pid_in_important_list(tgid))
		return;

	remove_important_pid(tgid);
	if (mi_reclaim_debug_flags)
		pr_info("mi_reclaim: removed exited tgid %d from important list\n", tgid);
}

static void mi_proc_exit_handler(void *data, void *unused)
{
	struct task_struct *tsk = current;
	struct task_struct *leader;
	int old_nice, target_nice;

	if (!(g_reclaim.enable_flags & MI_ENABLE_EFFICIENCY))
		return;
	if (!(g_reclaim.efficiency_flags & MI_EFF_PROC_EXIT))
		return;

	leader = tsk->group_leader;
	if (!(leader->flags & PF_EXITING)) {
		if (mi_reclaim_stats_flags & MI_STAT_PROC_EXIT)
			atomic64_inc(&g_reclaim.proc_exit_skip_non_exiting);
		return;
	}

	old_nice = task_nice(tsk);
	target_nice = g_reclaim.proc_exit_nice;
	if (old_nice > target_nice) {
		if (strncmp(leader->comm, ".android.camera", 15) == 0) {
			if (old_nice >= -19) {
				set_user_nice(tsk, CAMERA_EXIT_NICE);
				if (mi_reclaim_stats_flags & MI_STAT_PROC_EXIT)
					atomic64_inc(&g_reclaim.proc_exit_camera_count);
			}
		} else {
			set_user_nice(tsk, target_nice);
		}
	}

	if (mi_reclaim_stats_flags & MI_STAT_PROC_EXIT)
		atomic64_inc(&g_reclaim.proc_exit_boost_count);

	if (mi_reclaim_debug_flags & MI_DBG_EFFICIENCY)
		pr_info("mi_reclaim efficiency: proc_exit: %s pid=%d nice %d->%d\n",
			tsk->group_leader->comm, tsk->pid, old_nice, task_nice(tsk));
}

static void mi_tune_swappiness(void *data, int *swappiness)
{
	unsigned long file_pages;

	if (!(g_reclaim.enable_flags & MI_ENABLE_EFFICIENCY))
		return;
	if (!(g_reclaim.efficiency_flags & MI_EFF_BALANCE_FILE))
		return;

	file_pages = global_node_page_state(NR_INACTIVE_FILE) +
		     global_node_page_state(NR_ACTIVE_FILE);

	if (file_pages < g_reclaim.balance_file_warn_pages) {
		*swappiness = 180;
		if (mi_reclaim_stats_flags & MI_STAT_FILE_SCAN)
			atomic64_inc(&g_reclaim.balance_file_warn_count);
		return;
	}

	if ((current->flags & PF_KSWAPD) && file_pages < g_reclaim.balance_file_line_pages) {
		*swappiness = g_reclaim.balance_file_swappiness;
		if (mi_reclaim_stats_flags & MI_STAT_FILE_SCAN)
			atomic64_inc(&g_reclaim.balance_file_count);
	}
}

/* ==================== Sysfs Interface ==================== */

#define APPEND_LINE(buf, len, fmt, ...)					\
	do {								\
		if ((len) < PAGE_SIZE)					\
			(len) += scnprintf((buf) + (len),		\
					  PAGE_SIZE - (len),		\
					  fmt, ##__VA_ARGS__);		\
	} while (0)

static ssize_t info_show(struct kobject *kobj, struct kobj_attribute *attr, char *buf)
{
	int len = 0;
	int eff = g_reclaim.efficiency_flags;
	int en = g_reclaim.enable_flags;
	int win_ms = g_reclaim.window_ms > 0 ? g_reclaim.window_ms : DEFAULT_WINDOW_MS;

	APPEND_LINE(buf, len, "refill_pool_enabled:%d refill_total:%d refill_remain:%d\n",
		    !!((en & MI_ENABLE_EFFICIENCY) && (eff & MI_EFF_REFILL_POOL)),
		    g_reclaim.refill_pool.high_mark,
		    atomic_read(&g_reclaim.refill_pool.count));
	APPEND_LINE(buf, len, "free_pool_enabled:%d free_total:%d free_remain:%d\n",
		    !!((en & MI_ENABLE_EFFICIENCY) && (eff & MI_EFF_FREE_POOL)),
		    g_reclaim.free_pool.high_mark,
		    atomic_read(&g_reclaim.free_pool.count));
	APPEND_LINE(buf, len, "refill_pool_refill: %d  free_pool_refill: %d\n",
		    g_reclaim.refill_pool_refill_enable,
		    g_reclaim.free_pool.refill_enable);
	APPEND_LINE(buf, len, "enable_flags: 0x%x (bit0=global_reclaim, bit1=efficiency)\n",
		    g_reclaim.enable_flags);
	APPEND_LINE(buf, len, "efficiency_flags: 0x%x\n", g_reclaim.efficiency_flags);
	APPEND_LINE(buf, len,
		    "  bit0 refill_pool:%d  bit1 free_pool:%d  bit2 skip_throttle:%d\n",
		    !!(g_reclaim.efficiency_flags & MI_EFF_REFILL_POOL),
		    !!(g_reclaim.efficiency_flags & MI_EFF_FREE_POOL),
		    !!(g_reclaim.efficiency_flags & MI_EFF_SKIP_THROTTLE));
	APPEND_LINE(buf, len,
		    "  bit3 file_scan:%d  bit4 proc_exit:%d  bit5 balance_file:%d\n",
		    !!(g_reclaim.efficiency_flags & MI_EFF_FILE_SCAN),
		    !!(g_reclaim.efficiency_flags & MI_EFF_PROC_EXIT),
		    !!(g_reclaim.efficiency_flags & MI_EFF_BALANCE_FILE));
	APPEND_LINE(buf, len, "debug_flags: 0x%x\n", mi_reclaim_debug_flags);
	APPEND_LINE(buf, len,
		    "  bit0 global:%d  bit1 efficiency:%d  bit2 trace:%d  bit3 window_trace:%d (window_ms: %d)\n",
		    !!(mi_reclaim_debug_flags & MI_DBG_GLOBAL),
		    !!(mi_reclaim_debug_flags & MI_DBG_EFFICIENCY),
		    !!(mi_reclaim_debug_flags & MI_DBG_TRACE),
		    !!(mi_reclaim_debug_flags & MI_DBG_WINDOW_TRACE),
		    win_ms);
	APPEND_LINE(buf, len,
		    "stats_flags: 0x%x (bit0=refill_pool, bit1=skip_throttle, bit2=file_scan, bit3=global, bit4=important_proc, bit5=proc_exit, bit6=free_pool)\n",
		    mi_reclaim_stats_flags);
	APPEND_LINE(buf, len, "kasan: %s\n", kasan_enabled() ? "supported" : "not supported");

	if (mi_reclaim_stats_flags & MI_STAT_REFILL_POOL) {
		u64 total_time = atomic64_read(&g_reclaim.refill_total_time);
		u64 total_cnt = atomic64_read(&g_reclaim.refill_total_count);
		u64 avg_time = total_cnt ? (total_time / total_cnt) : 0;

		APPEND_LINE(buf, len, "\n+---------------------------+\n");
		APPEND_LINE(buf, len, "| [Refill Pool Statistics] |\n");
		APPEND_LINE(buf, len, "+---------------------------+\n");
		APPEND_LINE(buf, len, "| refill_pool_enabled: %d\n",
			    !!(g_reclaim.efficiency_flags & MI_EFF_REFILL_POOL));
		APPEND_LINE(buf, len, "| refill_enabled: %d\n",
			    g_reclaim.refill_pool_refill_enable);
		APPEND_LINE(buf, len, "| refill_pool_count: %d\n",
			    atomic_read(&g_reclaim.refill_pool.count));
		APPEND_LINE(buf, len, "| refill_pool_high_mark: %d\n",
			    g_reclaim.refill_pool.high_mark);
		APPEND_LINE(buf, len, "| refill_pool_low_mark: %d\n",
			    g_reclaim.refill_pool.low_mark);
		APPEND_LINE(buf, len, "| refill_pool_min_high_mark: %d\n",
			    g_reclaim.refill_pool.min_high_mark);
		APPEND_LINE(buf, len, "| refill_pool_alloc_success: %lld\n",
			    (long long)atomic64_read(&g_reclaim.refill_pool_alloc_success));
		APPEND_LINE(buf, len, "| refill_pool_alloc_fail: %lld\n",
			    (long long)atomic64_read(&g_reclaim.refill_pool_alloc_fail));
		APPEND_LINE(buf, len, "| refill_pool_alloc_skip: %lld\n",
			    (long long)atomic64_read(&g_reclaim.refill_pool_alloc_skip));
		APPEND_LINE(buf, len, "| refill_wakeup_count: %d\n",
			    atomic_read(&g_reclaim.refill_wakeup_count));
		APPEND_LINE(buf, len, "| refill_success_count: %d\n",
			    atomic_read(&g_reclaim.refill_success_count));
		APPEND_LINE(buf, len, "| refill_fail_count: %d\n",
			    atomic_read(&g_reclaim.refill_fail_count));
		APPEND_LINE(buf, len, "| refill_count: %d\n", g_reclaim.refill_count);
		APPEND_LINE(buf, len, "| refill_history: %d\n", g_reclaim.refill_history);
		APPEND_LINE(buf, len, "| refill_total_time: %llu ms\n", total_time);
		APPEND_LINE(buf, len, "| refill_total_count: %llu\n", total_cnt);
		APPEND_LINE(buf, len, "| refill_avg_time: %llu ms\n", avg_time);
		APPEND_LINE(buf, len, "| refill_alloc_fail_delay: %lu ms\n",
			    g_reclaim.refill_alloc_fail_delay);
		APPEND_LINE(buf, len, "| refill_prio_duration: %lu ms\n",
			    g_reclaim.refill_prio_duration);
		APPEND_LINE(buf, len, "| refill_prio_boost: %d\n",
			    g_reclaim.refill_prio_boost);
		APPEND_LINE(buf, len, "+----------------------+\n");
	}

	if (mi_reclaim_stats_flags & MI_STAT_FREE_POOL) {
		APPEND_LINE(buf, len, "\n+----------------------+\n");
		APPEND_LINE(buf, len, "| [Free Pool Statistics]\n");
		APPEND_LINE(buf, len, "+----------------------+\n");
		APPEND_LINE(buf, len, "| free_pool_enabled: %d\n",
			    !!(g_reclaim.efficiency_flags & MI_EFF_FREE_POOL));
		APPEND_LINE(buf, len, "| refill_enabled: %d\n",
			    g_reclaim.free_pool.refill_enable);
		APPEND_LINE(buf, len, "| free_pool_count: %d\n",
			    atomic_read(&g_reclaim.free_pool.count));
		APPEND_LINE(buf, len, "| free_pool_high_mark: %d\n",
			    g_reclaim.free_pool.high_mark);
		APPEND_LINE(buf, len, "| free_pool_min_high_mark: %d\n",
			    g_reclaim.free_pool.min_high_mark);
		APPEND_LINE(buf, len, "| free_pool_capture_gap: %d (%lu MB)\n",
			    g_reclaim.free_pool.capture_gap_pages,
			    (unsigned long)g_reclaim.free_pool.capture_gap_pages >> 8);
		APPEND_LINE(buf, len, "| shrink_capture_threshold: %d (%lu MB)\n",
			    g_reclaim.free_pool.shrink_capture_threshold,
			    (unsigned long)g_reclaim.free_pool.shrink_capture_threshold >> 8);
		APPEND_LINE(buf, len, "| free_pool_reserve_mark: %d\n",
			    g_reclaim.free_pool.reserve_mark);
		APPEND_LINE(buf, len, "| free_pool_alloc_success: %lld\n",
			    (long long)atomic64_read(&g_reclaim.free_pool_alloc_success));
		APPEND_LINE(buf, len, "| free_pool_alloc_fail: %lld\n",
			    (long long)atomic64_read(&g_reclaim.free_pool_alloc_fail));
		APPEND_LINE(buf, len, "| free_pool_free_captured: %lld\n",
			    (long long)atomic64_read(&g_reclaim.free_pool_free_captured));
		APPEND_LINE(buf, len, "| free_pool_reserve_skip: %lld\n",
			    (long long)atomic64_read(&g_reclaim.free_pool_reserve_skip));
		APPEND_LINE(buf, len, "| free_pool_display_link_alloc: %lld\n",
			    (long long)atomic64_read(&g_reclaim.free_pool_display_link_alloc));
		APPEND_LINE(buf, len, "| free_pool_display_link_fail: %lld\n",
			    (long long)atomic64_read(&g_reclaim.free_pool_display_link_fail));
		APPEND_LINE(buf, len, "+----------------------+\n");
	}

	if (mi_reclaim_stats_flags & MI_STAT_SKIP_THROTTLE) {
		APPEND_LINE(buf, len, "\n+---------------------------+\n");
		APPEND_LINE(buf, len, "| [Skip Throttle Statistics]|\n");
		APPEND_LINE(buf, len, "+---------------------------+\n");
		APPEND_LINE(buf, len, "| skip_throttle_enabled: %d\n",
			    !!(g_reclaim.efficiency_flags & MI_EFF_SKIP_THROTTLE));
		APPEND_LINE(buf, len, "| rescue_total: %lld\n",
			    (long long)atomic64_read(&g_reclaim.rescue_total));
		APPEND_LINE(buf, len, "| rescue_skip_low_file: %lld\n",
			    (long long)atomic64_read(&g_reclaim.rescue_skip_low_file));
		APPEND_LINE(buf, len, "+---------------------------+\n");
	}

	if (mi_reclaim_stats_flags & MI_STAT_FILE_SCAN) {
		APPEND_LINE(buf, len, "\n+----------------------+\n");
		APPEND_LINE(buf, len, "| [File Scan Stats]    |\n");
		APPEND_LINE(buf, len, "+----------------------+\n");
		APPEND_LINE(buf, len, "| file_scan_enabled: %d\n",
			    !!(g_reclaim.efficiency_flags & MI_EFF_FILE_SCAN));
		APPEND_LINE(buf, len, "| fg_file_scan_thresh: %d\n",
			    g_reclaim.fg_file_scan_threshold);
		APPEND_LINE(buf, len, "| throttle_file_thresh: %d\n",
			    g_reclaim.throttle_file_threshold);
		APPEND_LINE(buf, len, "| file_scan_count: %lld\n",
			    (long long)atomic64_read(&g_reclaim.file_scan_count));
		APPEND_LINE(buf, len, "| skip_low_file: %lld\n",
			    (long long)atomic64_read(&g_reclaim.skip_low_file));
		APPEND_LINE(buf, len, "+----------------------+\n");

		APPEND_LINE(buf, len, "\n+----------------------+\n");
		APPEND_LINE(buf, len, "| [Balance File Stats] |\n");
		APPEND_LINE(buf, len, "+----------------------+\n");
		APPEND_LINE(buf, len, "| balance_file_enabled: %d\n",
			    !!(g_reclaim.efficiency_flags & MI_EFF_BALANCE_FILE));
		APPEND_LINE(buf, len, "| balance_file_swappiness: %d\n",
			    g_reclaim.balance_file_swappiness);
		APPEND_LINE(buf, len, "| balance_file_warn_mb: %lu\n",
			    g_reclaim.balance_file_warn_pages >> 8);
		APPEND_LINE(buf, len, "| balance_file_line_mb: %lu\n",
			    g_reclaim.balance_file_line_pages >> 8);
		APPEND_LINE(buf, len, "| balance_file_count: %lld\n",
			    (long long)atomic64_read(&g_reclaim.balance_file_count));
		APPEND_LINE(buf, len, "| balance_file_warn_count: %lld\n",
			    (long long)atomic64_read(&g_reclaim.balance_file_warn_count));
		APPEND_LINE(buf, len, "+----------------------+\n");
	}

	if (mi_reclaim_stats_flags & MI_STAT_GLOBAL) {
		unsigned long avg = g_reclaim.reclaim_times ?
			(g_reclaim.total_reclaim_time / g_reclaim.reclaim_times) : 0;

		APPEND_LINE(buf, len, "\n+----------------------+\n");
		APPEND_LINE(buf, len, "| [Global Reclaim Stats]|\n");
		APPEND_LINE(buf, len, "+----------------------+\n");
		APPEND_LINE(buf, len, "| global_enabled: %d\n",
			    !!(g_reclaim.enable_flags & MI_ENABLE_GLOBAL));
		APPEND_LINE(buf, len, "| total_reclaim: %lu pages\n",
			    g_reclaim.total_reclaim);
		APPEND_LINE(buf, len, "| reclaim_times: %lu\n",
			    g_reclaim.reclaim_times);
		APPEND_LINE(buf, len, "| total_reclaim_time: %lu ms\n",
			    g_reclaim.total_reclaim_time);
		APPEND_LINE(buf, len, "| last_reclaim_time: %lu ms\n",
			    g_reclaim.last_reclaim_time);
		APPEND_LINE(buf, len, "| avg_reclaim_time: %lu ms\n", avg);
		APPEND_LINE(buf, len, "| global_scan_file: %lld\n",
			    (long long)atomic64_read(&g_reclaim.global_scan_file));
		APPEND_LINE(buf, len, "| global_scan_anon: %lld\n",
			    (long long)atomic64_read(&g_reclaim.global_scan_anon));
		APPEND_LINE(buf, len, "| global_scan_no: %lld\n",
			    (long long)atomic64_read(&g_reclaim.global_scan_no));
		APPEND_LINE(buf, len, "| global_scan_anon_and_file: %lld\n",
			    (long long)atomic64_read(&g_reclaim.global_scan_anon_and_file));
		APPEND_LINE(buf, len, "| reclaim_task_skip: %lld\n",
			    (long long)atomic64_read(&g_reclaim.reclaim_task_skip));
		APPEND_LINE(buf, len, "+----------------------+\n");
	}

	if (mi_reclaim_stats_flags & MI_STAT_PROC_EXIT) {
		APPEND_LINE(buf, len, "\n+----------------------+\n");
		APPEND_LINE(buf, len, "| [Proc Exit Stats]   |\n");
		APPEND_LINE(buf, len, "+----------------------+\n");
		APPEND_LINE(buf, len, "| proc_exit_enabled: %d\n",
			    !!(g_reclaim.efficiency_flags & MI_EFF_PROC_EXIT));
		APPEND_LINE(buf, len, "| proc_exit_nice: %d (camera: %d)\n",
			    g_reclaim.proc_exit_nice, CAMERA_EXIT_NICE);
		APPEND_LINE(buf, len, "| skip_non_exiting: %lld\n",
			    (long long)atomic64_read(&g_reclaim.proc_exit_skip_non_exiting));
		APPEND_LINE(buf, len, "| boost_count: %lld\n",
			    (long long)atomic64_read(&g_reclaim.proc_exit_boost_count));
		APPEND_LINE(buf, len, "| camera_count: %lld\n",
			    (long long)atomic64_read(&g_reclaim.proc_exit_camera_count));
		APPEND_LINE(buf, len, "+----------------------+\n");
	}

	APPEND_LINE(buf, len, "\n");
	return len;
}

static void sync_pool_refill_flags(unsigned int old_eff, unsigned int new_eff)
{
	if ((old_eff & MI_EFF_REFILL_POOL) && !(new_eff & MI_EFF_REFILL_POOL))
		WRITE_ONCE(g_reclaim.refill_pool_refill_enable, false);
	if ((old_eff & MI_EFF_FREE_POOL) && !(new_eff & MI_EFF_FREE_POOL))
		WRITE_ONCE(g_reclaim.free_pool.refill_enable, false);

	if (g_reclaim.efficiency_flags & MI_EFF_REFILL_POOL)
		WRITE_ONCE(g_reclaim.refill_pool_refill_enable, true);
	if (g_reclaim.efficiency_flags & MI_EFF_FREE_POOL)
		WRITE_ONCE(g_reclaim.free_pool.refill_enable, true);
}

/* Serialize pool controls. Neither the allocator hook nor the worker takes
 * this mutex. They recheck the enable flag under the respective list lock.
 */
static DEFINE_MUTEX(pool_control_lock);

static void drain_pools(void)
{
	struct zone *zone = &contig_page_data.node_zones[ZONE_NORMAL];
	struct page *page;

	WRITE_ONCE(g_reclaim.refill_pool_refill_enable, false);
	WRITE_ONCE(g_reclaim.free_pool.refill_enable, false);
	while ((page = refill_pool_remove_page(zone))) {
		__free_page(page);
		cond_resched();
	}
	while ((page = free_pool_remove_page(zone))) {
		/* Captured after free_pages_prepare(), with a zero refcount.
		 * Restore the allocator state just as on pool allocation.
		 */
		prep_new_page(page, 0, GFP_NOWAIT, 0);
		__free_page(page);
		cond_resched();
	}
}

static ssize_t info_store_locked(struct kobject *kobj, struct kobj_attribute *attr,
			  const char *buf, size_t count)
{
	char cmd[32] = {0};
	int val = 0;

	int fields = sscanf(buf, "%31s %i", cmd, &val);

	if (fields < 1 || (fields == 1 && strcmp(cmd, "prefill") &&
			   strcmp(cmd, "reset_stats") && strcmp(cmd, "cleanup")))
		return -EINVAL;

	if (strcmp(cmd, "enable") == 0) {
		unsigned long flags;
		unsigned int old_eff, new_eff;

		val &= MI_ENABLE_MASK;
		spin_lock_irqsave(&g_reclaim.flags_lock, flags);
		old_eff = g_reclaim.efficiency_flags;
		if (val & MI_ENABLE_EFFICIENCY) {
			new_eff = MI_EFF_BASE_NO_POOLS;
			if (!kasan_enabled())
				new_eff |= MI_EFF_REFILL_POOL;
			if (has_enough_mem_for_free_pool())
				new_eff |= MI_EFF_FREE_POOL;
		} else {
			new_eff = 0;
		}
		g_reclaim.efficiency_flags = new_eff;
		g_reclaim.enable_flags = val;
		spin_unlock_irqrestore(&g_reclaim.flags_lock, flags);

		sync_pool_refill_flags(old_eff, new_eff);
		return count;
	}

	if (strcmp(cmd, "efficiency") == 0 && sscanf(buf, "%*s %i", &val) == 1) {
		unsigned long flags;
		unsigned int old_eff, new_eff;

		val &= MI_EFF_MASK;
		spin_lock_irqsave(&g_reclaim.flags_lock, flags);
		old_eff = g_reclaim.efficiency_flags;
		new_eff = val;
		if (kasan_enabled())
			new_eff &= ~MI_EFF_REFILL_POOL;
		if (!has_enough_mem_for_free_pool())
			new_eff &= ~MI_EFF_FREE_POOL;
		g_reclaim.efficiency_flags = new_eff;
		spin_unlock_irqrestore(&g_reclaim.flags_lock, flags);

		sync_pool_refill_flags(old_eff, new_eff);
		return count;
	}

	if (strcmp(cmd, "debug") == 0) {
		mi_reclaim_debug_flags = val & MI_DBG_MASK;
		return count;
	}

	if (strcmp(cmd, "stats") == 0) {
		mi_reclaim_stats_flags = val & MI_STAT_MASK;
		return count;
	}

	if (strcmp(cmd, "prefill") == 0) {
		if (g_reclaim.refill_pool_refill_enable) {
			int need = g_reclaim.refill_pool.high_mark -
				   atomic_read(&g_reclaim.refill_pool.count);
			int prefilled = 0;
			int i;

			if (need > 0) {
				for (i = 0; i < need; i++) {
					struct page *page = alloc_pages(REFILL_GFP_MASK, 0);

					if (!page)
						break;
					refill_pool_add_page(page);
					prefilled++;
					cond_resched();
				}
				if (mi_reclaim_debug_flags)
					pr_info("mi_reclaim: prefilled %d pages, total %d\n",
						prefilled,
						atomic_read(&g_reclaim.refill_pool.count));
			}
		}
		return count;
	}

	if (strcmp(cmd, "cleanup") == 0) {
		drain_pools();
		return count;
	}

	if (strcmp(cmd, "fg_file_scan_threshold") == 0) {
		g_reclaim.fg_file_scan_threshold = val;
		return count;
	}

	if (strcmp(cmd, "throttle_file_threshold") == 0) {
		g_reclaim.throttle_file_threshold = val;
		return count;
	}

	if (strcmp(cmd, "proc_exit_nice") == 0) {
		g_reclaim.proc_exit_nice = val;
		return count;
	}

	if (strcmp(cmd, "balance_file_swappiness") == 0 && val >= 0) {
		g_reclaim.balance_file_swappiness = val;
		return count;
	}

	if (strcmp(cmd, "balance_file_warn_mb") == 0 && val >= 0) {
		g_reclaim.balance_file_warn_pages = (unsigned long)val << 8;
		return count;
	}

	if (strcmp(cmd, "balance_file_line_mb") == 0 && val >= 0) {
		g_reclaim.balance_file_line_pages = (unsigned long)val << 8;
		return count;
	}

	if (strcmp(cmd, "reset_stats") == 0) {
		mi_reset_stats();
		return count;
	}

	if (strcmp(cmd, "refill_pool_high_mark") == 0 && val > 0) {
		int high = max(val, g_reclaim.refill_pool.min_high_mark);

		g_reclaim.refill_pool.high_mark = high;
		g_reclaim.refill_pool.low_mark = (high * 80) / 100;
		return count;
	}

	if (strcmp(cmd, "refill_pool_low_mark") == 0 && val > 0) {
		g_reclaim.refill_pool.low_mark = val;
		return count;
	}

	if (strcmp(cmd, "refill_pool_min_high_mark") == 0 && val >= 0) {
		g_reclaim.refill_pool.min_high_mark = val;
		if (g_reclaim.refill_pool.high_mark < val) {
			g_reclaim.refill_pool.high_mark = val;
			g_reclaim.refill_pool.low_mark = (val * 80) / 100;
		}
		return count;
	}

	if (strcmp(cmd, "free_pool_high_mark") == 0 && val > 0) {
		int high = max(val, g_reclaim.free_pool.min_high_mark);

		g_reclaim.free_pool.high_mark = high;
		g_reclaim.free_pool.reserve_mark = (high * 40) / 100;
		return count;
	}

	if (strcmp(cmd, "free_pool_min_high_mark") == 0 && val >= 0) {
		g_reclaim.free_pool.min_high_mark = val;
		if (g_reclaim.free_pool.high_mark < val)
			g_reclaim.free_pool.high_mark = val;
		g_reclaim.free_pool.reserve_mark = (g_reclaim.free_pool.high_mark * 40) / 100;
		return count;
	}

	if (strcmp(cmd, "free_pool_reserve_mark") == 0 && val >= 0) {
		g_reclaim.free_pool.reserve_mark = val;
		return count;
	}

	if (strcmp(cmd, "free_pool_capture_gap_mb") == 0 && val >= 0) {
		g_reclaim.free_pool.capture_gap_pages = val << 8;
		return count;
	}

	if (strcmp(cmd, "shrink_capture_threshold_mb") == 0 && val >= 0) {
		g_reclaim.free_pool.shrink_capture_threshold = val << 8;
		return count;
	}

	if (strcmp(cmd, "refill_alloc_fail_delay") == 0 && val >= 0) {
		g_reclaim.refill_alloc_fail_delay = val;
		return count;
	}

	if (strcmp(cmd, "refill_prio_duration") == 0) {
		g_reclaim.refill_prio_duration = val;
		return count;
	}

	if (strcmp(cmd, "refill_prio_boost") == 0) {
		g_reclaim.refill_prio_boost = (val != 0);
		return count;
	}

	if (strcmp(cmd, "refill_enable") == 0) {
		bool en = (val != 0);

		if (en && (kasan_enabled() || !has_enough_mem_for_free_pool()))
			return -EOPNOTSUPP;
		WRITE_ONCE(g_reclaim.refill_pool_refill_enable, en);
		WRITE_ONCE(g_reclaim.free_pool.refill_enable, en);
		if (mi_reclaim_debug_flags & MI_DBG_EFFICIENCY)
			pr_info("mi_reclaim efficiency: refill_enable set to %d\n", val);
		return count;
	}

	if (strcmp(cmd, "refill_pool_refill_enable") == 0) {
		if (val && kasan_enabled())
			return -EOPNOTSUPP;
		WRITE_ONCE(g_reclaim.refill_pool_refill_enable, (val != 0));
		if (mi_reclaim_debug_flags & MI_DBG_EFFICIENCY)
			pr_info("mi_reclaim efficiency: refill_pool_refill_enable set to %d\n",
				val);
		return count;
	}

	if (strcmp(cmd, "free_pool_refill_enable") == 0) {
		if (val && !has_enough_mem_for_free_pool())
			return -EOPNOTSUPP;
		WRITE_ONCE(g_reclaim.free_pool.refill_enable, (val != 0));
		if (mi_reclaim_debug_flags & MI_DBG_EFFICIENCY)
			pr_info("mi_reclaim efficiency: free_pool_refill_enable set to %d\n",
				val);
		return count;
	}

	if (strcmp(cmd, "window_ms") == 0 && val > 0) {
		g_reclaim.window_ms = val;
		if (mi_reclaim_debug_flags & MI_DBG_EFFICIENCY)
			pr_info("mi_reclaim efficiency: window_ms set to %d\n", val);
		return count;
	}

	return -EINVAL;
}

static ssize_t info_store(struct kobject *kobj, struct kobj_attribute *attr,
			  const char *buf, size_t count)
{
	ssize_t ret;

	mutex_lock(&pool_control_lock);
	ret = info_store_locked(kobj, attr, buf, count);
	mutex_unlock(&pool_control_lock);
	return ret;
}

static ssize_t event_show(struct kobject *kobj, struct kobj_attribute *attr, char *buf)
{
	return scnprintf(buf, PAGE_SIZE, "%lu\n", g_reclaim.last_reclaimed);
}

static ssize_t event_store(struct kobject *kobj, struct kobj_attribute *attr,
			   const char *buf, size_t count)
{
	int val = 0;
	int reclaim_mb, target_mb, scan_type, loops = 0, i;
	unsigned long total_reclaimed = 0;
	unsigned long nr_free, nr_cma, nr_file, nr_anon;
	ktime_t start;
	s64 elapsed_ms;
	const char *scan_name;
	char msg[50] = {0};

	if (kstrtoint(buf, 0, &val))
		return -EINVAL;

	if (!(g_reclaim.enable_flags & MI_ENABLE_GLOBAL))
		return count;

	mutex_lock(&g_reclaim.reclaim_lock);

	mi_trace_begin("greclaim_s", true);
	mi_task_set_flag(current, MI_TASK_GLOBAL_RECLAIM);

	nr_anon = global_node_page_state(NR_INACTIVE_ANON) +
		  global_node_page_state(NR_ACTIVE_ANON);
	nr_file = global_node_page_state(NR_INACTIVE_FILE) +
		  global_node_page_state(NR_ACTIVE_FILE);
	nr_free = global_zone_page_state(NR_FREE_PAGES);
	nr_cma = global_zone_page_state(NR_FREE_CMA_PAGES);

	reclaim_mb = val & ~3;
	if (val & 1) {
		scan_type = SCAN_FILE;
		scan_name = "file";
	} else if (val & 2) {
		scan_type = SCAN_ANON;
		scan_name = "anon";
	} else {
		scan_type = MI_SCAN_NO;
		scan_name = "none";
	}

	mi_trace_end(true);

	g_reclaim.global_scan_type = scan_type;
	target_mb = min(reclaim_mb, GLOBAL_RECLAIM_MAX_MB);

	if (mi_reclaim_debug_flags & MI_DBG_GLOBAL)
		pr_info("mi_reclaim global: reclaim start: free %lu cma %lu file %lu anon %lu scan %d\n",
			nr_free, nr_cma, nr_file, nr_anon, scan_type);

	start = ktime_get();

	if (reclaim_mb > 0) {
		int max_loops = max(1, (target_mb + 9) / 10);
		unsigned long target_pages = ((unsigned long)target_mb << 20) >> PAGE_SHIFT;

		for (i = 0; i < max_loops; i++) {
			unsigned long reclaimed;

			reclaimed = try_to_free_mem_cgroup_pages(NULL,
								 GLOBAL_RECLAIM_STEP_PAGES,
								 GFP_KERNEL,
								 MEMCG_RECLAIM_MAY_SWAP);
			total_reclaimed += reclaimed;
			if (reclaimed < GLOBAL_RECLAIM_MIN_STEP ||
			    total_reclaimed > target_pages)
				break;
		}
		loops = i;
	}

	elapsed_ms = ktime_to_ms(ktime_sub(ktime_get(), start));

	snprintf(msg, sizeof(msg), "real reclaimed %lu time %lld ms scan:%s",
		 total_reclaimed, (long long)elapsed_ms, scan_name);
	mi_trace_begin(msg, true);

	if (mi_reclaim_debug_flags & MI_DBG_GLOBAL)
		pr_info("mi_reclaim global: reclaim done: time %lld ms loops %d reclaimed %lu pages\n",
			(long long)elapsed_ms, loops, total_reclaimed);

	g_reclaim.last_reclaimed = total_reclaimed;

	if (mi_reclaim_stats_flags & MI_STAT_GLOBAL) {
		g_reclaim.total_reclaim += total_reclaimed;
		g_reclaim.reclaim_times++;
		g_reclaim.total_reclaim_time += elapsed_ms;
		g_reclaim.last_reclaim_time = elapsed_ms;
	}

	mi_trace_end(true);

	g_reclaim.global_scan_type = MI_SCAN_NO;
	mi_task_clear_flag(current, MI_TASK_GLOBAL_RECLAIM);

	mutex_unlock(&g_reclaim.reclaim_lock);
	return count;
}

static ssize_t pid_show(struct kobject *kobj, struct kobj_attribute *attr, char *buf)
{
	unsigned long flags;
	int len = 0;
	int i;

	spin_lock_irqsave(&g_reclaim.important_pid_lock, flags);
	APPEND_LINE(buf, len, "important_pid_count: %d\n", g_reclaim.important_pid_count);
	APPEND_LINE(buf, len, "important_pids: ");
	for (i = 0; i < g_reclaim.important_pid_count; i++) {
		if (i >= MAX_IMPORTANT_PIDS)
			break;
		APPEND_LINE(buf, len, "%d ", g_reclaim.important_pids[i]);
	}
	spin_unlock_irqrestore(&g_reclaim.important_pid_lock, flags);
	APPEND_LINE(buf, len, "\n");
	return len;
}

static ssize_t pid_store(struct kobject *kobj, struct kobj_attribute *attr,
			 const char *buf, size_t count)
{
	char arg[32] = {0};
	int pid = 0;
	int ret;

	if (sscanf(buf, "%31s", arg) < 1)
		return -EINVAL;

	if (strcmp(arg, "clear") == 0) {
		unsigned long flags;

		spin_lock_irqsave(&g_reclaim.important_pid_lock, flags);
		g_reclaim.important_pid_count = 0;
		spin_unlock_irqrestore(&g_reclaim.important_pid_lock, flags);
		if (mi_reclaim_debug_flags)
			pr_info("mi_reclaim: cleared important pid list\n");
		return count;
	}

	if (arg[0] == '-') {
		if (kstrtoint(arg + 1, 10, &pid))
			return -EINVAL;
		ret = remove_important_pid(pid);
		return ret ? ret : count;
	}

	if (arg[0] == '+') {
		if (kstrtoint(arg + 1, 10, &pid))
			return -EINVAL;
		ret = add_important_pid(pid);
		return ret ? ret : count;
	}

	if (kstrtoint(arg, 10, &pid))
		return -EINVAL;
	ret = add_important_pid(pid);
	return ret ? ret : count;
}

static ssize_t usage_show(struct kobject *kobj, struct kobj_attribute *attr, char *buf)
{
	int len = 0;

	APPEND_LINE(buf, len, "mi_reclaim - Memory Reclaim Optimization Module\n");
	APPEND_LINE(buf, len, "================================================\n\n");
	APPEND_LINE(buf, len, "[Sysfs Nodes]\n");
	APPEND_LINE(buf, len, "  info  - Show statistics and configuration\n");
	APPEND_LINE(buf, len, "  event - Trigger global reclaim\n");
	APPEND_LINE(buf, len, "  pid   - Manage important process list\n");
	APPEND_LINE(buf, len, "  usage - Show this help message\n\n");

	APPEND_LINE(buf, len, "[info Node Commands]\n");
	APPEND_LINE(buf, len, "  echo \"enable <flags>\" > info\n");
	APPEND_LINE(buf, len, "    flags: 0x1=global_reclaim, 0x2=efficiency\n");
	APPEND_LINE(buf, len, "    example: echo \"enable 3\" > info\n\n");
	APPEND_LINE(buf, len, "  echo \"efficiency <flags>\" > info\n");
	APPEND_LINE(buf, len, "    flags: 0x01=refill_pool, 0x02=free_pool, 0x04=skip_throttle\n");
	APPEND_LINE(buf, len, "           0x08=file_scan, 0x10=proc_exit, 0x20=balance_file\n");
	APPEND_LINE(buf, len, "    example: echo \"efficiency 0x3f\" > info\n\n");
	APPEND_LINE(buf, len, "  echo \"debug <flags>\" > info\n");
	APPEND_LINE(buf, len, "    flags: 0x1=global, 0x2=efficiency, 0x4=trace\n\n");
	APPEND_LINE(buf, len, "  cat proc_stats\n");
	APPEND_LINE(buf, len, "  echo \"stats <flags>\" > info\n");
	APPEND_LINE(buf, len, "    flags: 0x01=refill_pool, 0x02=skip_throttle, 0x04=file_scan\n");
	APPEND_LINE(buf, len, "           0x08=global, 0x10=important_proc\n");
	APPEND_LINE(buf, len, "           0x20=proc_exit, 0x40=free_pool\n\n");
	APPEND_LINE(buf, len, "  echo \"reset_stats\" > info\n");
	APPEND_LINE(buf, len, "    Reset all statistics counters\n\n");
	APPEND_LINE(buf, len, "  echo \"prefill\" > info\n");
	APPEND_LINE(buf, len, "    Prefill memory pool to high mark\n\n");
	APPEND_LINE(buf, len, "  echo \"cleanup\" > info\n");
	APPEND_LINE(buf, len, "    Free all pages in memory pool\n\n");
	APPEND_LINE(buf, len, "  echo \"fg_file_scan_threshold <pages>\" > info\n");
	APPEND_LINE(buf, len, "    Set file pages threshold for file-only scan\n\n");
	APPEND_LINE(buf, len, "  echo \"throttle_file_threshold <pages>\" > info\n");
	APPEND_LINE(buf, len, "    Set file pages threshold for throttle bypass\n\n");

	APPEND_LINE(buf, len, "[Refill Pool Commands]\n");
	APPEND_LINE(buf, len, "  echo \"refill_pool_high_mark <pages>\" > info\n");
	APPEND_LINE(buf, len, "    Set refill pool high water mark (low_mark auto set to 80%%)\n\n");
	APPEND_LINE(buf, len, "  echo \"refill_pool_low_mark <pages>\" > info\n");
	APPEND_LINE(buf, len, "    Set refill pool low water mark\n\n");
	APPEND_LINE(buf, len, "  echo \"refill_pool_min_high_mark <pages>\" > info\n");
	APPEND_LINE(buf, len, "    Set minimum refill pool high mark floor (default: %dMB for <8GB, %dMB for >=8GB)\n",
		    REFILL_MIN_HIGH_LOW_MB, REFILL_MIN_HIGH_HI_MB);
	APPEND_LINE(buf, len, "    high_mark will be clamped to this minimum\n\n");

	APPEND_LINE(buf, len, "[Free Pool Commands]\n");
	APPEND_LINE(buf, len, "  echo \"free_pool_refill_enable <0|1>\" > info\n");
	APPEND_LINE(buf, len, "    Enable/disable free pool refill (0=off, 1=on)\n\n");
	APPEND_LINE(buf, len, "  echo \"free_pool_high_mark <pages>\" > info\n");
	APPEND_LINE(buf, len, "    Set free pool high water mark (default: %d/1000 of total memory)\n",
		    POOL_RATIO_NUM);
	APPEND_LINE(buf, len, "    Minimum: %dMB for <8GB, %dMB for >=8GB\n\n",
		    FREE_MIN_HIGH_LOW_MB, FREE_MIN_HIGH_HI_MB);
	APPEND_LINE(buf, len, "  echo \"free_pool_min_high_mark <pages>\" > info\n");
	APPEND_LINE(buf, len, "    Set minimum free pool high mark floor\n");
	APPEND_LINE(buf, len, "    high_mark will be clamped to this minimum\n\n");
	APPEND_LINE(buf, len, "  echo \"free_pool_capture_gap_mb <MB>\" > info\n");
	APPEND_LINE(buf, len, "    Set gap above min_mark for free pool capture (default: %dMB)\n",
		    FREE_CAPTURE_GAP_MB);
	APPEND_LINE(buf, len, "    Pages freed when system free (minus highatomic) > min_mark + gap\n\n");
	APPEND_LINE(buf, len, "  echo \"free_pool_reserve_mark <pages>\" > info\n");
	APPEND_LINE(buf, len, "    Set reserved pages for display_link_task\n\n");
	APPEND_LINE(buf, len, "  echo \"refill_alloc_fail_delay <ms>\" > info\n");
	APPEND_LINE(buf, len, "    Set delay after alloc failure (default 15ms)\n\n");
	APPEND_LINE(buf, len, "  echo \"refill_prio_duration <ms>\" > info\n");
	APPEND_LINE(buf, len, "    Set priority duration for refill worker (default 100ms)\n\n");
	APPEND_LINE(buf, len, "  echo \"refill_prio_boost <0|1>\" > info\n");
	APPEND_LINE(buf, len, "    Enable/disable priority boost for refill worker (default 1)\n\n");
	APPEND_LINE(buf, len, "  echo \"refill_enable <0|1>\" > info\n");
	APPEND_LINE(buf, len, "    Enable/disable both pools refill (0=off, 1=on)\n");
	APPEND_LINE(buf, len, "    When disabled, pools stop background refill but alloc still works\n\n");
	APPEND_LINE(buf, len, "  echo \"refill_pool_refill_enable <0|1>\" > info\n");
	APPEND_LINE(buf, len, "    Enable/disable refill pool refill only (0=off, 1=on)\n\n");

	APPEND_LINE(buf, len, "[Proc Exit Commands]\n");
	APPEND_LINE(buf, len, "  Note: Enable via efficiency flags (bit4=0x10)\n");
	APPEND_LINE(buf, len, "  Boost nice for exiting processes to speed up memory release\n");
	APPEND_LINE(buf, len, "  Camera process (.android.camera) gets nice -20\n");
	APPEND_LINE(buf, len, "  Non-camera process: normalize nice > 0 to 0\n\n");
	APPEND_LINE(buf, len, "  echo \"proc_exit_nice <value>\" > info\n");
	APPEND_LINE(buf, len, "    Set nice value for non-camera exiting processes (default 0)\n");
	APPEND_LINE(buf, len, "    example: echo \"proc_exit_nice -5\" > info\n\n");

	APPEND_LINE(buf, len, "[event Node Commands]\n");
	APPEND_LINE(buf, len, "  echo \"<reclaim_mb>\" > event\n");
	APPEND_LINE(buf, len, "    Trigger global reclaim for specified MB\n");
	APPEND_LINE(buf, len, "    example: echo \"100\" > event\n\n");
	APPEND_LINE(buf, len, "  Special values (low 4 bits):\n");
	APPEND_LINE(buf, len, "    0x1=RECLAIM_FILE, 0x2=RECLAIM_ANON\n");
	APPEND_LINE(buf, len, "    example: echo \"101\" > event  (100MB + FILE flag)\n\n");

	APPEND_LINE(buf, len, "[pid Node Commands]\n");
	APPEND_LINE(buf, len, "  echo \"+<pid>\" > pid    - Add pid to important list\n");
	APPEND_LINE(buf, len, "  echo \"-<pid>\" > pid    - Remove pid from list\n");
	APPEND_LINE(buf, len, "  echo \"<pid>\" > pid     - Add pid (default)\n");
	APPEND_LINE(buf, len, "  echo \"clear\" > pid     - Clear all pids\n");
	APPEND_LINE(buf, len, "    example: echo \"+1234\" > pid\n\n");

	APPEND_LINE(buf, len, "[Examples]\n");
	APPEND_LINE(buf, len, "  cat /sys/kernel/mi_reclaim/info     # View stats\n");
	APPEND_LINE(buf, len, "  cat /sys/kernel/mi_reclaim/usage    # View this help\n");
	APPEND_LINE(buf, len, "  echo \"enable 3\" > /sys/kernel/mi_reclaim/info\n");
	APPEND_LINE(buf, len, "  echo \"100\" > /sys/kernel/mi_reclaim/event\n");

	return len;
}

static ssize_t proc_stats_show(struct kobject *kobj, struct kobj_attribute *attr, char *buf)
{
	ssize_t len = 0;
	int i;

	if (!(mi_reclaim_stats_flags & MI_STAT_IMPORTANT_PROC))
		return 0;

	APPEND_LINE(buf, len, "+-----------------------------+\n");
	APPEND_LINE(buf, len, "| [Key Task Stats]           |\n");
	APPEND_LINE(buf, len, "+-----------------------------+\n");

	for (i = 0; i < MI_SRC_MAX; i++) {
		s64 in_intr = atomic64_read(&g_reclaim.key_stats[i].in_intr);
		s64 qos = atomic64_read(&g_reclaim.key_stats[i].qos);
		s64 vip = atomic64_read(&g_reclaim.key_stats[i].vip);
		s64 rt = atomic64_read(&g_reclaim.key_stats[i].rt);
		s64 exiting = atomic64_read(&g_reclaim.key_stats[i].exiting);
		s64 kthread = atomic64_read(&g_reclaim.key_stats[i].kthread);
		s64 not_key = atomic64_read(&g_reclaim.key_stats[i].not_key);
		s64 total = in_intr + qos + vip + rt + exiting + kthread + not_key;

		APPEND_LINE(buf, len, "[%s] total: %lld\n", src_names[i], (long long)total);
		APPEND_LINE(buf, len, "  in_intr   : %lld\n", (long long)in_intr);
		APPEND_LINE(buf, len, "  qos       : %lld\n", (long long)qos);
		APPEND_LINE(buf, len, "  vip       : %lld\n", (long long)vip);
		APPEND_LINE(buf, len, "  rt        : %lld\n", (long long)rt);
		APPEND_LINE(buf, len, "  exiting   : %lld\n", (long long)exiting);
		APPEND_LINE(buf, len, "  kthread   : %lld\n", (long long)kthread);
		APPEND_LINE(buf, len, "  not_key   : %lld\n", (long long)not_key);
	}

	APPEND_LINE(buf, len, "+-----------------------------+\n");
	APPEND_LINE(buf, len, "+-----------------------------+\n");
	APPEND_LINE(buf, len, "| [Coarse Task Stats]        |\n");
	APPEND_LINE(buf, len, "+-----------------------------+\n");

	for (i = 0; i < MI_SRC_MAX; i++) {
		s64 fg = atomic64_read(&g_reclaim.coarse_stats[i].fg);
		s64 in_intr = atomic64_read(&g_reclaim.coarse_stats[i].in_intr);
		s64 not_coarse = atomic64_read(&g_reclaim.coarse_stats[i].not_coarse);

		APPEND_LINE(buf, len, "[%s] total: %lld\n", src_names[i],
			    (long long)(fg + in_intr + not_coarse));
		APPEND_LINE(buf, len, "  fg        : %lld\n", (long long)fg);
		APPEND_LINE(buf, len, "  in_intr   : %lld\n", (long long)in_intr);
		APPEND_LINE(buf, len, "  not_coarse: %lld\n", (long long)not_coarse);
	}

	APPEND_LINE(buf, len, "+-----------------------------+\n");
	APPEND_LINE(buf, len, "+-----------------------------+\n");
	APPEND_LINE(buf, len, "| [Display Link Stats]       |\n");
	APPEND_LINE(buf, len, "+-----------------------------+\n");

	for (i = 0; i < MI_SRC_MAX; i++) {
		s64 dl = atomic64_read(&g_reclaim.display_link_stats[i].display_link);
		s64 nl = atomic64_read(&g_reclaim.display_link_stats[i].not_link);

		APPEND_LINE(buf, len, "[%s] total: %lld\n", src_names[i], (long long)(dl + nl));
		APPEND_LINE(buf, len, "  display_link : %lld\n", (long long)dl);
		APPEND_LINE(buf, len, "  not_link     : %lld\n", (long long)nl);
	}

	APPEND_LINE(buf, len, "+-----------------------------+\n");
	APPEND_LINE(buf, len, "+-----------------------------+\n");
	APPEND_LINE(buf, len, "| [Background Proc Stats]     |\n");
	APPEND_LINE(buf, len, "+-----------------------------+\n");

	for (i = 0; i < MI_SRC_MAX; i++) {
		struct mi_bg_proc_stats *b = &g_reclaim.bg_stats[i];
		s64 adj_ge_200 = atomic64_read(&b->adj_ge_200);
		s64 adj_100_199 = atomic64_read(&b->adj_100_199);
		s64 adj_0_99 = atomic64_read(&b->adj_0_99);
		s64 adj_m700_m1 = atomic64_read(&b->adj_m700_m1);
		s64 adj_m800_m701 = atomic64_read(&b->adj_m800_m701);
		s64 adj_m900_m801 = atomic64_read(&b->adj_m900_m801);
		s64 adj_lt_m900 = atomic64_read(&b->adj_lt_m900);
		s64 native_cnt = atomic64_read(&b->native_cnt);
		s64 prio_gt_120 = atomic64_read(&b->prio_gt_120);
		s64 prio_eq_120 = atomic64_read(&b->prio_eq_120);
		s64 prio_111_119 = atomic64_read(&b->prio_111_119);
		s64 prio_le_110 = atomic64_read(&b->prio_le_110);
		s64 not_bg = atomic64_read(&b->not_bg);
		s64 total = adj_ge_200 + adj_100_199 + adj_0_99 + adj_m700_m1 +
			    adj_m800_m701 + adj_m900_m801 + adj_lt_m900 +
			    native_cnt + not_bg;

		APPEND_LINE(buf, len, "[%s] total: %lld\n", src_names[i], (long long)total);
		APPEND_LINE(buf, len, "  [ADJ distribution]\n");
		APPEND_LINE(buf, len, "  adj>=200    : %lld\n", (long long)adj_ge_200);
		APPEND_LINE(buf, len, "  adj100~199  : %lld\n", (long long)adj_100_199);
		APPEND_LINE(buf, len, "  adj0~99     : %lld\n", (long long)adj_0_99);
		APPEND_LINE(buf, len, "  adj-700~-1  : %lld\n", (long long)adj_m700_m1);
		APPEND_LINE(buf, len, "  adj-800~-701: %lld\n", (long long)adj_m800_m701);
		APPEND_LINE(buf, len, "  adj-900~-801: %lld\n", (long long)adj_m900_m801);
		APPEND_LINE(buf, len, "  adj<-900    : %lld\n", (long long)adj_lt_m900);
		APPEND_LINE(buf, len, "  [Prio tier]\n");
		APPEND_LINE(buf, len, "  native_cnt   : %lld\n", (long long)native_cnt);
		APPEND_LINE(buf, len, "  prio>120    : %lld\n", (long long)prio_gt_120);
		APPEND_LINE(buf, len, "  prio==120   : %lld\n", (long long)prio_eq_120);
		APPEND_LINE(buf, len, "  prio111~119 : %lld\n", (long long)prio_111_119);
		APPEND_LINE(buf, len, "  prio<=110   : %lld\n", (long long)prio_le_110);
		APPEND_LINE(buf, len, "  not_bg      : %lld\n", (long long)not_bg);
	}

	APPEND_LINE(buf, len, "+-----------------------------+\n");
	return len;
}

static struct kobj_attribute info_attr = __ATTR(info, 0660, info_show, info_store);
static struct kobj_attribute event_attr = __ATTR(event, 0660, event_show, event_store);
static struct kobj_attribute pid_attr = __ATTR(pid, 0660, pid_show, pid_store);
static struct kobj_attribute usage_attr = __ATTR_RO(usage);
static struct kobj_attribute proc_stats_attr = __ATTR_RO(proc_stats);

static struct attribute *mi_reclaim_attrs[] = {
	&info_attr.attr,
	&event_attr.attr,
	&pid_attr.attr,
	&usage_attr.attr,
	&proc_stats_attr.attr,
	NULL,
};

static const struct attribute_group mi_reclaim_attr_group = {
	.attrs = mi_reclaim_attrs,
};

static int __init mi_reclaim_init(void)
{
	struct mi_reclaim_ctrl *pg = &g_reclaim;
	unsigned long flags;
	unsigned int eff_flags;
	int ret;

	spin_lock_init(&pg->flags_lock);
	spin_lock_init(&pg->refill_pool.lock);
	INIT_LIST_HEAD(&pg->refill_pool.list);
	atomic_set(&pg->refill_pool.count, 0);
	pg->refill_pool.min_high_mark = has_enough_mem_for_free_pool() ?
		(REFILL_MIN_HIGH_HI_MB * PAGES_PER_MB) :
		(REFILL_MIN_HIGH_LOW_MB * PAGES_PER_MB);
	pg->refill_pool.high_mark = calc_pool_default_high_mark(pg->refill_pool.min_high_mark);
	pg->refill_pool.low_mark = (pg->refill_pool.high_mark * 80) / 100;

	spin_lock_init(&pg->free_pool.lock);
	INIT_LIST_HEAD(&pg->free_pool.list);
	atomic_set(&pg->free_pool.count, 0);
	pg->free_pool.min_high_mark = has_enough_mem_for_free_pool() ?
		(FREE_MIN_HIGH_HI_MB * PAGES_PER_MB) :
		(FREE_MIN_HIGH_LOW_MB * PAGES_PER_MB);
	pg->free_pool.capture_gap_pages = FREE_CAPTURE_GAP_MB * PAGES_PER_MB;
	pg->free_pool.shrink_capture_threshold = SHRINK_CAPTURE_THRESH_MB * PAGES_PER_MB;
	pg->free_pool.high_mark = calc_pool_default_high_mark(pg->free_pool.min_high_mark);
	pg->free_pool.reserve_mark = (pg->free_pool.high_mark * 40) / 100;
	pg->free_pool.refill_enable = false;

	pg->refill_pending = false;
	pg->refill_pool_refill_enable = false;
	spin_lock_init(&pg->refill_lock);
	pg->refill_prio_duration = 100;
	pg->refill_alloc_fail_delay = 15;
	pg->fg_file_scan_threshold = 51200;
	pg->throttle_file_threshold = 12800;
	pg->proc_exit_nice = 0;
	pg->balance_file_swappiness = 160;
	pg->balance_file_warn_pages = 600 * PAGES_PER_MB;
	pg->balance_file_line_pages = 800 * PAGES_PER_MB;

	pg->important_pid_count = 0;
	spin_lock_init(&pg->important_pid_lock);

	mutex_init(&pg->reclaim_lock);
	pg->global_scan_type = MI_SCAN_NO;

	pg->kobj = kobject_create_and_add("mi_reclaim", kernel_kobj);
	if (!pg->kobj)
		return -ENOMEM;

	pg->refill_worker = kthread_run(refill_worker_fn, NULL, "umms_refill");
	if (IS_ERR(pg->refill_worker)) {
		pr_err("mi_reclaim: failed to create refill worker\n");
		if (pg->kobj) {
			kobject_put(pg->kobj);
			pg->kobj = NULL;
		}
		return PTR_ERR(pg->refill_worker);
	}

	ret = register_trace_android_vh_alloc_pages_reclaim_bypass(
			mi_alloc_pages_reclaim_bypass, NULL);
	if (ret)
		goto err_stop_worker;

	ret = register_trace_android_vh_free_unref_page_bypass(
			mi_free_page_to_pool, NULL);
	if (ret)
		goto err_unreg_alloc_bypass;

	ret = register_trace_android_vh_get_page_wmark(
			mi_get_page_wmark_handler, NULL);
	if (ret)
		goto err_unreg_free_bypass;

	ret = register_trace_android_vh_alloc_pages_slowpath_start(
			mi_alloc_pages_slowpath_start, NULL);
	if (ret)
		goto err_unreg_wmark;

	ret = register_trace_android_vh_direct_reclaim_end(
			mi_direct_reclaim_end, NULL);
	if (ret)
		goto err_unreg_slowpath;

	ret = register_trace_android_vh_tune_scan_type(
			mi_tune_scan_type, NULL);
	if (ret)
		goto err_unreg_reclaim_end;

	ret = register_trace_android_vh_throttle_direct_reclaim_bypass(
			mi_throttle_direct_reclaim_bypass, NULL);
	if (ret)
		goto err_unreg_scan_type;

	ret = register_trace_android_vh_free_task(
			mi_free_task, NULL);
	if (ret)
		goto err_unreg_throttle;

	ret = register_trace_android_vh_mmput(
			mi_proc_exit_handler, NULL);
	if (ret)
		goto err_unreg_free_task;

	ret = register_trace_android_vh_tune_swappiness(
			mi_tune_swappiness, NULL);
	if (ret)
		goto err_unreg_mmput;

	pg->enable_flags = MI_ENABLE_GLOBAL | MI_ENABLE_EFFICIENCY;
	if (!kasan_enabled()) {
		eff_flags = MI_EFF_BASE_NO_POOLS | MI_EFF_REFILL_POOL;
		pr_info("mi_reclaim: refill pool enabled (KASAN not active)\n");
	} else {
		eff_flags = MI_EFF_BASE_NO_POOLS;
		pr_info("mi_reclaim: refill pool disabled (KASAN enabled)\n");
	}

	if (has_enough_mem_for_free_pool()) {
		eff_flags |= MI_EFF_FREE_POOL;
		pr_info("mi_reclaim: free pool enabled\n");
	} else {
		pr_info("mi_reclaim: free pool disabled (memory < %dMB)\n",
			FREE_POOL_MIN_MEM_MB);
	}

	spin_lock_irqsave(&pg->flags_lock, flags);
	pg->efficiency_flags = eff_flags;
	spin_unlock_irqrestore(&pg->flags_lock, flags);

	pg->refill_prio_boost = false;
	pr_info("  enable_flags: 0x%x, efficiency_flags: 0x%x, refill_prio_boost: %d\n",
		pg->enable_flags, pg->efficiency_flags, pg->refill_prio_boost);

	ret = sysfs_create_group(pg->kobj, &mi_reclaim_attr_group);
	if (!ret)
		return 0;

	unregister_trace_android_vh_tune_swappiness(mi_tune_swappiness, NULL);
err_unreg_mmput:
	unregister_trace_android_vh_mmput(mi_proc_exit_handler, NULL);
err_unreg_free_task:
	unregister_trace_android_vh_free_task(mi_free_task, NULL);
err_unreg_throttle:
	unregister_trace_android_vh_throttle_direct_reclaim_bypass(
			mi_throttle_direct_reclaim_bypass, NULL);
err_unreg_scan_type:
	unregister_trace_android_vh_tune_scan_type(mi_tune_scan_type, NULL);
err_unreg_reclaim_end:
	unregister_trace_android_vh_direct_reclaim_end(mi_direct_reclaim_end, NULL);
err_unreg_slowpath:
	unregister_trace_android_vh_alloc_pages_slowpath_start(
			mi_alloc_pages_slowpath_start, NULL);
err_unreg_wmark:
	unregister_trace_android_vh_get_page_wmark(mi_get_page_wmark_handler, NULL);
err_unreg_free_bypass:
	unregister_trace_android_vh_free_unref_page_bypass(mi_free_page_to_pool, NULL);
err_unreg_alloc_bypass:
	unregister_trace_android_vh_alloc_pages_reclaim_bypass(
			mi_alloc_pages_reclaim_bypass, NULL);
err_stop_worker:
	tracepoint_synchronize_unregister();
	kthread_stop(pg->refill_worker);
	drain_pools();
	if (pg->kobj) {
		kobject_put(pg->kobj);
		pg->kobj = NULL;
	}
	return ret;
}

static void __exit mi_reclaim_exit(void)
{
	struct mi_reclaim_ctrl *pg = &g_reclaim;

	sysfs_remove_group(pg->kobj, &mi_reclaim_attr_group);
	unregister_trace_android_vh_tune_swappiness(mi_tune_swappiness, NULL);
	unregister_trace_android_vh_mmput(mi_proc_exit_handler, NULL);
	unregister_trace_android_vh_free_task(mi_free_task, NULL);
	unregister_trace_android_vh_throttle_direct_reclaim_bypass(
			mi_throttle_direct_reclaim_bypass, NULL);
	unregister_trace_android_vh_tune_scan_type(mi_tune_scan_type, NULL);
	unregister_trace_android_vh_direct_reclaim_end(mi_direct_reclaim_end, NULL);
	unregister_trace_android_vh_alloc_pages_slowpath_start(
			mi_alloc_pages_slowpath_start, NULL);
	unregister_trace_android_vh_get_page_wmark(mi_get_page_wmark_handler, NULL);
	unregister_trace_android_vh_free_unref_page_bypass(mi_free_page_to_pool, NULL);
	unregister_trace_android_vh_alloc_pages_reclaim_bypass(
			mi_alloc_pages_reclaim_bypass, NULL);

	tracepoint_synchronize_unregister();
	kthread_stop(pg->refill_worker);
	drain_pools();

	if (pg->kobj) {
		kobject_put(pg->kobj);
		pg->kobj = NULL;
	}

	pr_info("mi_reclaim: unloaded\n");
}

module_init(mi_reclaim_init);
module_exit(mi_reclaim_exit);

MODULE_LICENSE("GPL");
MODULE_AUTHOR("cang from MI Performance Team");
MODULE_DESCRIPTION("Memory reclaim optimization module");
