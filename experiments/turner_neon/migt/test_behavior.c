// SPDX-License-Identifier: GPL-2.0
/*
 * Host behavioral test suite for reconstructed migt.ko core algorithms.
 * Tests exact math, flag precedence, sorting, boost/ceiling triggers,
 * exclusive-CPU / migration guards, and GLK frequency limiting logic.
 */
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef uint8_t  u8;
typedef uint32_t u32;
typedef uint64_t u64;
typedef int32_t  s32;
typedef int64_t  s64;

#define NUM_SCHED_CLUSTERS 3
#define MAX_CLUSTERS 3

/* --- 1. ABI layout verification (mirrors include/linux/pkg_stat.h & mi_sched.h) --- */
struct migt_task_stat {
	u64 bucket[8];
	u64 fps_mexec;
	u64 fps_mexec_last;
	u32 flag;
	u32 pad;
	u64 last_update;
	u64 last_enqueue;
	u64 boost_end;
	u64 reserved[14];
};

struct package_runtime_info {
	u64 runtime[NUM_SCHED_CLUSTERS];
	u64 total_runtime;
	u64 window_runtime[NUM_SCHED_CLUSTERS];
	u64 max_runtime;
	u64 min_runtime;
	u64 update_time;
	u64 reserved[8];
};

static_assert(sizeof(struct package_runtime_info) == 0x90, "pkg_stat size must be 0x90");

/* --- 2. Flag masks & precedence (mirrors migt_sched.c) --- */
#define MASK_VIP_USER   (1U << 0)
#define MASK_VIP_TASK   (1U << 1)
#define MASK_IP_USER    (1U << 2)
#define MASK_IP_TASK    (1U << 3)
#define MASK_STASK      (1U << 4)
#define MASK_SSTASK     (1U << 5)
#define MASK_VVIP_TASK  (1U << 6)
#define MASK_RENDER     (1U << 7)

static int check_game_vip(u32 flag, bool vip_en)
{
	if (!vip_en)
		return 0;
	if (flag & (MASK_VIP_USER | MASK_VIP_TASK))
		return 1;
	return 0;
}

static int check_game_ip(u32 flag, bool ip_en)
{
	if (!ip_en)
		return 0;
	if (flag & (MASK_IP_USER | MASK_IP_TASK))
		return 1;
	return 0;
}

static int check_game_super(u32 flag, bool super_en)
{
	if (!super_en)
		return 0;
	return !!(flag & MASK_STASK);
}

static int check_game_vvip(u32 flag, bool vvip_en)
{
	if (!vvip_en)
		return 0;
	return !!(flag & MASK_VVIP_TASK);
}

/* --- 3. Descending comparator (mirrors migt_sched.c cmp()) --- */
struct sort_item {
	int id;
	u64 key;
};

static int cmp_desc(const void *a, const void *b)
{
	const struct sort_item *sa = a;
	const struct sort_item *sb = b;

	if (sa->key > sb->key)
		return -1;
	if (sa->key < sb->key)
		return 1;
	return 0;
}

/* --- 4. migt_thresh -> target period conversion (mirrors migt_core.c) --- */
static u64 migt_thresh_to_tperiod(u32 fps)
{
	if (!fps)
		return 16666667ULL;
	return 1000000000ULL / fps;
}

/* --- 5. Bucket & boost threshold logic (mirrors migt_core.c migt_hook) --- */
struct boost_state {
	u64 buckets[8];
	u32 migt_thresh;
	u32 boost_cnt;
	bool triggered;
};

static void sim_migt_hook(struct boost_state *st, u64 delta_ns, u64 now_ns, u64 window_ns)
{
	u32 idx = (u32)((now_ns / window_ns) & 7ULL);
	st->buckets[idx] += delta_ns;
	if (st->buckets[idx] >= (u64)st->migt_thresh * 1000000ULL) {
		st->triggered = true;
		st->boost_cnt++;
	}
}

/* --- 6. GLK frequency clamping & break logic (mirrors game_load.c set_next_freq) --- */
struct glk_cfg {
	bool glk_disable;
	bool glk_minfreq_limit;
	bool glk_maxfreq_limit;
	bool force_maxfreq_break;
	int  perf_mod;
	int  hispeed_load[MAX_CLUSTERS];
	int  lowspeed_load[MAX_CLUSTERS];
	u32  min_limit[MAX_CLUSTERS];
	u32  max_limit[MAX_CLUSTERS];
};

static u32 sim_set_next_freq(const struct glk_cfg *cfg, int cid, u32 req_freq, int cur_load)
{
	u32 out = req_freq;

	if (cfg->glk_disable || cid < 0 || cid >= MAX_CLUSTERS)
		return req_freq;

	if (cfg->perf_mod) {
		if (cfg->glk_minfreq_limit && cfg->min_limit[cid] && out < cfg->min_limit[cid])
			out = cfg->min_limit[cid];
		return out;
	}

	if (cfg->glk_minfreq_limit && cur_load >= cfg->hispeed_load[cid]) {
		if (cfg->min_limit[cid] && out < cfg->min_limit[cid])
			out = cfg->min_limit[cid];
	}

	if (cfg->glk_maxfreq_limit && !cfg->force_maxfreq_break &&
	    cur_load <= cfg->lowspeed_load[cid]) {
		if (cfg->max_limit[cid] && out > cfg->max_limit[cid])
			out = cfg->max_limit[cid];
	}

	return out;
}

/* --- 7. Exclusive CPU & migration skip guard (mirrors migt_sched.c) --- */
static bool sim_should_skip_migrate(bool is_super, int src_cpu, int dst_cpu,
				    int exclusive_cpu, bool migt_enabled)
{
	if (!migt_enabled || exclusive_cpu < 0)
		return false;
	if (!is_super && dst_cpu == exclusive_cpu)
		return true;
	if (is_super && src_cpu == exclusive_cpu && dst_cpu != exclusive_cpu)
		return true;
	return false;
}

int main(void)
{
	/* Test 1: struct package_runtime_info size */
	assert(sizeof(struct package_runtime_info) == 0x90);
	printf("[PASS] Test 1: package_runtime_info ABI size == 0x90 (NUM_SCHED_CLUSTERS=3)\n");

	/* Test 2: Task role flag precedence & gating */
	assert(check_game_vip(MASK_VIP_USER, true) == 1);
	assert(check_game_vip(MASK_VIP_TASK, true) == 1);
	assert(check_game_vip(MASK_VIP_USER, false) == 0);
	assert(check_game_ip(MASK_IP_USER, true) == 1);
	assert(check_game_ip(MASK_IP_TASK, true) == 1);
	assert(check_game_ip(MASK_VIP_USER, true) == 0);
	assert(check_game_super(MASK_STASK, true) == 1);
	assert(check_game_super(MASK_STASK, false) == 0);
	assert(check_game_vvip(MASK_VVIP_TASK, true) == 1);
	printf("[PASS] Test 2: Game task role flags (VIP/IP/STASK/VVIP) precedence and gating\n");

	/* Test 3: Descending sort comparator for migt_hardwork candidate selection */
	struct sort_item items[5] = {
		{ 1, 100 }, { 2, 500 }, { 3, 250 }, { 4, 500 }, { 5, 50 }
	};
	qsort(items, 5, sizeof(items[0]), cmp_desc);
	assert(items[0].key == 500 && items[1].key == 500);
	assert(items[2].key == 250 && items[3].key == 100 && items[4].key == 50);
	printf("[PASS] Test 3: Descending comparator (cmp) orders runtime candidates correctly\n");

	/* Test 4: Target frame period conversion */
	assert(migt_thresh_to_tperiod(0) == 16666667ULL);
	assert(migt_thresh_to_tperiod(60) == 16666666ULL);
	assert(migt_thresh_to_tperiod(120) == 8333333ULL);
	assert(migt_thresh_to_tperiod(144) == 6944444ULL);
	printf("[PASS] Test 4: Target frame period calculation (0/60/120/144 FPS)\n");

	/* Test 5: Bucket accumulation and boost threshold trigger */
	struct boost_state st = { .migt_thresh = 18 };
	sim_migt_hook(&st, 10000000ULL, 100000000ULL, 16666666ULL);
	assert(!st.triggered && st.boost_cnt == 0);
	sim_migt_hook(&st, 9000000ULL, 100000000ULL, 16666666ULL);
	assert(st.triggered && st.boost_cnt == 1);
	printf("[PASS] Test 5: migt_hook bucket accumulation triggers boost at threshold\n");

	/* Test 6: GLK frequency clamping (default / high-load floor / low-load ceiling / break / perf_mod / disabled) */
	struct glk_cfg gcfg = {
		.glk_disable = false,
		.glk_minfreq_limit = true,
		.glk_maxfreq_limit = true,
		.force_maxfreq_break = false,
		.perf_mod = 0,
		.hispeed_load = { 90, 90, 90 },
		.lowspeed_load = { 30, 30, 30 },
		.min_limit = { 1200000, 1800000, 2200000 },
		.max_limit = { 1500000, 2100000, 2600000 },
	};
	/* Mid-load: unchanged */
	assert(sim_set_next_freq(&gcfg, 1, 1600000, 50) == 1600000);
	/* High-load >= 90: raised to min_limit */
	assert(sim_set_next_freq(&gcfg, 1, 1400000, 92) == 1800000);
	/* Low-load <= 30: capped to max_limit */
	assert(sim_set_next_freq(&gcfg, 1, 2500000, 25) == 2100000);
	/* force_maxfreq_break bypasses cap */
	gcfg.force_maxfreq_break = true;
	assert(sim_set_next_freq(&gcfg, 1, 2500000, 25) == 2500000);
	/* perf_mod raises floor regardless of load and skips ceiling */
	gcfg.force_maxfreq_break = false;
	gcfg.perf_mod = 1;
	assert(sim_set_next_freq(&gcfg, 2, 1500000, 20) == 2200000);
	assert(sim_set_next_freq(&gcfg, 2, 3000000, 20) == 3000000);
	/* glk_disable passes through untouched */
	gcfg.glk_disable = true;
	assert(sim_set_next_freq(&gcfg, 2, 1500000, 95) == 1500000);
	printf("[PASS] Test 6: GLK set_next_freq floor/ceiling/break/perf_mod/disable paths\n");

	/* Test 7: Exclusive CPU protection against non-super migration */
	assert(sim_should_skip_migrate(false, 2, 7, 7, true) == true);
	assert(sim_should_skip_migrate(false, 2, 6, 7, true) == false);
	assert(sim_should_skip_migrate(true, 7, 6, 7, true) == true);
	assert(sim_should_skip_migrate(true, 2, 7, 7, true) == false);
	assert(sim_should_skip_migrate(false, 2, 7, 7, false) == false);
	printf("[PASS] Test 7: Exclusive CPU migration protection for super/non-super tasks\n");

	printf("ALL 7/7 MIGT BEHAVIOR TESTS PASSED\n");
	return 0;
}
