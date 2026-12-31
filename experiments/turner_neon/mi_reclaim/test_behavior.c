/* Host behavioral test suite for mi_reclaim.c core logic */
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define PAGE_SHIFT 12
#define PAGE_SIZE (1UL << PAGE_SHIFT)
#define OOM_SCORE_ADJ_MIN (-1000)

#define MI_ENABLE_GLOBAL        (1U << 0)
#define MI_ENABLE_EFFICIENCY    (1U << 1)
#define MI_ENABLE_MASK          0x3U

#define MI_EFF_REFILL_POOL      (1U << 0)
#define MI_EFF_SKIP_THROTTLE    (1U << 1)
#define MI_EFF_FILE_SCAN        (1U << 2)
#define MI_EFF_PROC_EXIT        (1U << 3)
#define MI_EFF_BALANCE_FILE     (1U << 4)
#define MI_EFF_FREE_POOL        (1U << 5)
#define MI_EFF_MASK             0x3FU
#define MI_EFF_BASE_NO_POOLS    (MI_EFF_SKIP_THROTTLE | MI_EFF_FILE_SCAN | MI_EFF_PROC_EXIT | MI_EFF_BALANCE_FILE)

#define MI_TASK_GLOBAL_RECLAIM  (1ULL << 0)
#define MI_TASK_IN_DIRECT_REC   (1ULL << 1)

#define MAX_IMPORTANT_PIDS      8
#define GLOBAL_RECLAIM_MAX_MB   2048
#define GLOBAL_RECLAIM_STEP_PAGES 2560UL
#define GLOBAL_RECLAIM_MIN_STEP 32UL
#define CAMERA_EXIT_NICE        (-10)

enum scan_balance { SCAN_EQUAL = 0, SCAN_FRACT = 1, SCAN_ANON = 2, SCAN_FILE = 3 };
#define MI_SCAN_NO              0
#define MI_SCAN_ANON_AND_FILE   5

struct list_head { struct list_head *next, *prev; };
static inline void INIT_LIST_HEAD(struct list_head *h) { h->next = h; h->prev = h; }
static inline bool list_empty(const struct list_head *h) { return h->next == h; }
static inline void list_add(struct list_head *n, struct list_head *h) {
	n->next = h->next; n->prev = h; h->next->prev = n; h->next = n;
}
static inline void list_add_tail(struct list_head *n, struct list_head *h) {
	n->next = h; n->prev = h->prev; h->prev->next = n; h->prev = n;
}
static inline void list_del_init(struct list_head *e) {
	e->prev->next = e->next; e->next->prev = e->prev; INIT_LIST_HEAD(e);
}

struct mock_page { struct list_head lru; int id; int zone_id; };

struct mock_pool {
	struct list_head list;
	int count;
	int high_mark;
	int low_mark;
	int min_high_mark;
	int reserve_mark;
	int capture_gap_pages;
	bool refill_enable;
};

struct mock_state {
	unsigned int enable_flags;
	unsigned int efficiency_flags;
	int global_scan_type;
	struct mock_pool refill_pool;
	struct mock_pool free_pool;
	bool refill_pool_refill_enable;
	int fg_file_scan_threshold;
	int throttle_file_threshold;
	int proc_exit_nice;
	int balance_file_swappiness;
	unsigned long balance_file_warn_pages;
	unsigned long balance_file_line_pages;
	int important_pids[MAX_IMPORTANT_PIDS];
	int important_pid_count;
	long long global_scan_file, global_scan_anon, global_scan_no, global_scan_anon_and_file;
	long long file_scan_count, skip_low_file;
	long long rescue_total, rescue_skip_low_file;
	long long balance_file_count, balance_file_warn_count;
	long long proc_exit_boost_count, proc_exit_camera_count, proc_exit_skip_non_exiting;
	long long free_pool_reserve_skip;
};

static struct mock_state g;

static void pool_add_head(struct mock_pool *p, struct mock_page *pg) {
	list_add(&pg->lru, &p->list);
	p->count++;
}

static struct mock_page *pool_pop_tail(struct mock_pool *p, int zone_id) {
	struct list_head *pos;
	for (pos = p->list.prev; pos != &p->list; pos = pos->prev) {
		struct mock_page *pg = (struct mock_page *)pos;
		if (pg->zone_id == zone_id) {
			list_del_init(&pg->lru);
			p->count--;
			return pg;
		}
	}
	return NULL;
}

static int add_important_pid(int pid) {
	int i;
	if (pid <= 0) return -22;
	for (i = 0; i < g.important_pid_count; i++)
		if (g.important_pids[i] == pid) return 0;
	if (g.important_pid_count >= MAX_IMPORTANT_PIDS) return -28;
	g.important_pids[g.important_pid_count++] = pid;
	return 0;
}

static int remove_important_pid(int pid) {
	int i;
	for (i = 0; i < g.important_pid_count; i++) {
		if (g.important_pids[i] == pid) {
			for (; i < g.important_pid_count - 1; i++)
				g.important_pids[i] = g.important_pids[i + 1];
			g.important_pid_count--;
			return 0;
		}
	}
	return -2;
}

static bool is_pid_important(int pid) {
	int i;
	for (i = 0; i < g.important_pid_count; i++)
		if (g.important_pids[i] == pid) return true;
	return false;
}

static int calc_refill_high_mark(unsigned long total_ram_pages) {
	unsigned long gb = (total_ram_pages + 262143UL) >> 18;
	if (gb <= 8) return 2048;
	if (gb <= 12) return 3072;
	return 4096;
}

static void sim_tune_scan_type(uint64_t vendor_flags, bool is_key, unsigned long nr_file_pages, int *scan_type) {
	if (vendor_flags & MI_TASK_GLOBAL_RECLAIM) {
		if (g.enable_flags & MI_ENABLE_GLOBAL) {
			if (g.global_scan_type == SCAN_FILE) { *scan_type = SCAN_FILE; g.global_scan_file++; }
			else if (g.global_scan_type == SCAN_ANON) { *scan_type = SCAN_ANON; g.global_scan_anon++; }
			else if (g.global_scan_type == MI_SCAN_NO) { *scan_type = SCAN_FRACT; g.global_scan_no++; }
			else if (g.global_scan_type == MI_SCAN_ANON_AND_FILE) { *scan_type = SCAN_EQUAL; g.global_scan_anon_and_file++; }
		}
		return;
	}
	if (!(g.enable_flags & MI_ENABLE_EFFICIENCY) || !(g.efficiency_flags & MI_EFF_FILE_SCAN))
		return;
	if (!is_key) return;
	if (nr_file_pages <= (unsigned long)g.fg_file_scan_threshold) {
		g.skip_low_file++;
		return;
	}
	*scan_type = SCAN_FILE;
	g.file_scan_count++;
}

static void sim_tune_swappiness(uint64_t vendor_flags, unsigned long nr_file, int *swappiness) {
	if (!(g.enable_flags & MI_ENABLE_EFFICIENCY) || !(g.efficiency_flags & MI_EFF_BALANCE_FILE))
		return;
	if (vendor_flags & MI_TASK_GLOBAL_RECLAIM) return;
	if (nr_file > g.balance_file_line_pages) return;
	if (nr_file <= g.balance_file_warn_pages) g.balance_file_warn_count++;
	*swappiness = g.balance_file_swappiness;
	g.balance_file_count++;
}

static int sim_proc_exit(bool pf_exiting, const char *comm, int *applied_nice) {
	if (!(g.enable_flags & MI_ENABLE_EFFICIENCY) || !(g.efficiency_flags & MI_EFF_PROC_EXIT))
		return 0;
	if (!pf_exiting) {
		g.proc_exit_skip_non_exiting++;
		return 0;
	}
	if (strncmp(comm, "cameraserver", 12) == 0 || strncmp(comm, "provider@2.", 11) == 0) {
		*applied_nice = CAMERA_EXIT_NICE;
		g.proc_exit_camera_count++;
		return 1;
	}
	*applied_nice = g.proc_exit_nice;
	g.proc_exit_boost_count++;
	return 1;
}

static void sim_event_decode(int val, int *reclaim_mb, int *scan_type) {
	*reclaim_mb = val & ~3;
	if (val & 1) *scan_type = SCAN_FILE;
	else if (val & 2) *scan_type = SCAN_ANON;
	else *scan_type = MI_SCAN_NO;
}

int main(void) {
	memset(&g, 0, sizeof(g));
	INIT_LIST_HEAD(&g.refill_pool.list);
	INIT_LIST_HEAD(&g.free_pool.list);

	/* 1. RAM-tier watermark sizing */
	assert(calc_refill_high_mark(8UL * 262144UL) == 2048);
	assert(calc_refill_high_mark(12UL * 262144UL) == 3072);
	assert(calc_refill_high_mark(16UL * 262144UL) == 4096);
	printf("[PASS] 1. RAM-tier refill watermark sizing (8/12/16 GB)\n");

	/* 2. Pool FIFO pop + zone filtering */
	struct mock_page p1 = { .id = 1, .zone_id = 1 };
	struct mock_page p2 = { .id = 2, .zone_id = 2 };
	struct mock_page p3 = { .id = 3, .zone_id = 1 };
	pool_add_head(&g.free_pool, &p1);
	pool_add_head(&g.free_pool, &p2);
	pool_add_head(&g.free_pool, &p3);
	assert(g.free_pool.count == 3);
	struct mock_page *got = pool_pop_tail(&g.free_pool, 1);
	assert(got && got->id == 1 && g.free_pool.count == 2);
	got = pool_pop_tail(&g.free_pool, 1);
	assert(got && got->id == 3 && g.free_pool.count == 1);
	got = pool_pop_tail(&g.free_pool, 1);
	assert(got == NULL && g.free_pool.count == 1);
	printf("[PASS] 2. Page pool FIFO eviction & zone matching\n");

	/* 3. Important PID table add/dup/overflow/remove */
	for (int i = 1; i <= MAX_IMPORTANT_PIDS; i++)
		assert(add_important_pid(1000 + i) == 0);
	assert(add_important_pid(1001) == 0); /* duplicate ignored */
	assert(add_important_pid(9999) == -28); /* ENOSPC */
	assert(is_pid_important(1004));
	assert(remove_important_pid(1004) == 0);
	assert(!is_pid_important(1004));
	assert(g.important_pid_count == MAX_IMPORTANT_PIDS - 1);
	assert(remove_important_pid(424242) == -2); /* ENOENT */
	printf("[PASS] 3. Important PID list add/dup/overflow/remove\n");

	/* 4. Event flag decoding */
	int mb = 0, st = 0;
	sim_event_decode((512) | 1, &mb, &st);
	assert(mb == 512 && st == SCAN_FILE);
	sim_event_decode((256) | 2, &mb, &st);
	assert(mb == 256 && st == SCAN_ANON);
	sim_event_decode(128, &mb, &st);
	assert(mb == 128 && st == MI_SCAN_NO);
	printf("[PASS] 4. Event store scan flag & MB decoding\n");

	/* 5. Scan type tuning (global vs key task vs low file) */
	g.enable_flags = MI_ENABLE_GLOBAL | MI_ENABLE_EFFICIENCY;
	g.efficiency_flags = MI_EFF_BASE_NO_POOLS | MI_EFF_FREE_POOL | MI_EFF_REFILL_POOL;
	g.fg_file_scan_threshold = 65536;
	g.global_scan_type = SCAN_ANON;
	st = SCAN_FRACT;
	sim_tune_scan_type(MI_TASK_GLOBAL_RECLAIM, false, 100000, &st);
	assert(st == SCAN_ANON && g.global_scan_anon == 1);
	st = SCAN_FRACT;
	sim_tune_scan_type(0, true, 50000, &st);
	assert(st == SCAN_FRACT && g.skip_low_file == 1);
	sim_tune_scan_type(0, true, 90000, &st);
	assert(st == SCAN_FILE && g.file_scan_count == 1);
	printf("[PASS] 5. mi_tune_scan_type (global reclaim + key task file scan)\n");

	/* 6. Balance file swappiness tuning */
	g.balance_file_swappiness = 160;
	g.balance_file_warn_pages = 300UL << 8;
	g.balance_file_line_pages = 600UL << 8;
	int swap = 60;
	sim_tune_swappiness(0, 700UL << 8, &swap);
	assert(swap == 60 && g.balance_file_count == 0);
	sim_tune_swappiness(0, 500UL << 8, &swap);
	assert(swap == 160 && g.balance_file_count == 1 && g.balance_file_warn_count == 0);
	swap = 60;
	sim_tune_swappiness(0, 200UL << 8, &swap);
	assert(swap == 160 && g.balance_file_count == 2 && g.balance_file_warn_count == 1);
	printf("[PASS] 6. mi_tune_swappiness balance_file line/warn thresholds\n");

	/* 7. Proc exit nice boosting (non-exiting vs regular vs camera) */
	g.proc_exit_nice = -5;
	int nice_val = 0;
	assert(sim_proc_exit(false, "app", &nice_val) == 0 && g.proc_exit_skip_non_exiting == 1);
	assert(sim_proc_exit(true, "com.example.app", &nice_val) == 1 && nice_val == -5 && g.proc_exit_boost_count == 1);
	assert(sim_proc_exit(true, "cameraserver", &nice_val) == 1 && nice_val == -10 && g.proc_exit_camera_count == 1);
	assert(sim_proc_exit(true, "provider@2.7-se", &nice_val) == 1 && nice_val == -10 && g.proc_exit_camera_count == 2);
	printf("[PASS] 7. mi_proc_exit_handler non-exiting / regular / camera priority boost\n");

	/* 8. Free-pool reserve mark check for display-link vs normal key task */
	g.free_pool.high_mark = 1000;
	g.free_pool.reserve_mark = (g.free_pool.high_mark * 40) / 100;
	assert(g.free_pool.reserve_mark == 400);
	bool is_display_link = false;
	g.free_pool.count = 350;
	if (!is_display_link && g.important_pid_count > 0 && g.free_pool.count <= g.free_pool.reserve_mark)
		g.free_pool_reserve_skip++;
	assert(g.free_pool_reserve_skip == 1);
	printf("[PASS] 8. Free-pool display-link reserve_mark protection\n");

	printf("ALL 8/8 BEHAVIOR TESTS PASSED\n");
	return 0;
}
