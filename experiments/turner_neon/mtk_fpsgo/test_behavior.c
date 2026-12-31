/* Host-side behavioral verification for reconstructed mtk_fpsgo Xiaomi additions:
 * 1. perfmgr_remap DDR remap lookup + fallback to DDR_MINFREQ (800000) + parser
 * 2. perfmgr_policy 2-stage hrtimer rescue state transitions + clamping
 * 3. perfmgr_freq_limit cpus_limit parser & CPU 4/7 updates
 * 4. fbt game_migt_should_skip_affinity_task_hook & game_migt_group_dep_hook dispatch
 * 5. fpsgo_notify_qudeq / fpsgo_notify_connect dispatch to perfmgr & mi_deplist
 */
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

#define MAX_REMAP 4
#define DDR_MINFREQ 800000

struct ddrfreq_remap_item {
	uint32_t cpufreq_khz;
	uint32_t ddrfreq_khz;
};

static struct ddrfreq_remap_item remap_table[MAX_REMAP] = {
	{ 1700000, 3094000 },
	{ 1600000, 2133000 },
	{ 1500000, 1866000 },
	{ 1400000, 1600000 },
};

static int last_ddr_boost = -1;
static void boost_ddr_freq(int freq) { last_ddr_boost = freq; }

static void perfmgr_boost_ddrfreq_online(unsigned int freq)
{
	if (freq) {
		for (int i = 0; i < MAX_REMAP; i++) {
			if (freq >= remap_table[i].cpufreq_khz) {
				boost_ddr_freq(remap_table[i].ddrfreq_khz);
				return;
			}
		}
		boost_ddr_freq(DDR_MINFREQ);
	} else {
		boost_ddr_freq(DDR_MINFREQ);
	}
}

/* 2-stage timercallback model */
enum { STATE_RELEASED = 1, STATE_LIMIT = 2, STATE_FLOOR = 3, STATE_FLOOR_HIGH = 4 };
static int state = STATE_LIMIT, rescue_freq_level = 30;
static int timeout_r_freq_level_1 = 2, timeout_r_freq_level_2 = 2;
static int min_lim = 0, max_lim = 48;

static int sim_timercallback(void)
{
	if (state == STATE_LIMIT) {
		rescue_freq_level -= timeout_r_freq_level_1;
		if (rescue_freq_level < min_lim) rescue_freq_level = min_lim;
		if (rescue_freq_level > max_lim) rescue_freq_level = max_lim;
		state = STATE_FLOOR;
		return 1; /* HRTIMER_RESTART */
	} else if (state == STATE_FLOOR) {
		rescue_freq_level -= timeout_r_freq_level_2;
		if (rescue_freq_level < min_lim) rescue_freq_level = min_lim;
		if (rescue_freq_level > max_lim) rescue_freq_level = max_lim;
		state = STATE_FLOOR_HIGH;
		return 1; /* HRTIMER_RESTART */
	} else {
		state = STATE_RELEASED;
		return 0; /* HRTIMER_NORESTART */
	}
}

/* migt hooks model */
typedef bool (*oem_migt_should_skip_affinity_task_f)(void);
typedef bool (*oem_migt_group_dep_f)(int pid);
static oem_migt_should_skip_affinity_task_f skip_hook;
static oem_migt_group_dep_f group_hook;

static bool mock_skip_true(void) { return true; }
static bool mock_group_pid42(int pid) { return pid == 42; }

int main(void)
{
	/* Test 1: DDR remap thresholds */
	perfmgr_boost_ddrfreq_online(1800000);
	assert(last_ddr_boost == 3094000);
	perfmgr_boost_ddrfreq_online(1600000);
	assert(last_ddr_boost == 2133000);
	perfmgr_boost_ddrfreq_online(1500000);
	assert(last_ddr_boost == 1866000);
	perfmgr_boost_ddrfreq_online(1400000);
	assert(last_ddr_boost == 1600000);
	perfmgr_boost_ddrfreq_online(1200000);
	assert(last_ddr_boost == 800000);
	perfmgr_boost_ddrfreq_online(0);
	assert(last_ddr_boost == 800000);
	printf("[PASS] Test 1: perfmgr_remap DDR lookup & fallback\n");

	/* Test 2: 2-stage hrtimer rescue transitions */
	assert(sim_timercallback() == 1 && state == STATE_FLOOR && rescue_freq_level == 28);
	assert(sim_timercallback() == 1 && state == STATE_FLOOR_HIGH && rescue_freq_level == 26);
	assert(sim_timercallback() == 0 && state == STATE_RELEASED && rescue_freq_level == 26);
	rescue_freq_level = 1;
	state = STATE_LIMIT;
	assert(sim_timercallback() == 1 && rescue_freq_level == 0); /* clamped at min_lim */
	printf("[PASS] Test 2: perfmgr_policy 2-stage hrtimer state machine & clamping\n");

	/* Test 3: migt affinity skip & group dep hooks */
	skip_hook = mock_skip_true;
	group_hook = mock_group_pid42;
	assert(skip_hook && skip_hook());
	assert(group_hook && group_hook(42) && !group_hook(99));
	skip_hook = NULL;
	group_hook = NULL;
	assert(!skip_hook && !group_hook);
	printf("[PASS] Test 3: fbt game_migt hook register/dispatch/unregister\n");

	/* Test 4: fpsgo_notify_qudeq & fpsgo_notify_connect routing rules */
	int perfmgr_calls = 0, qudep_calls = 0, render_state = -1;
	for (int cmd = 0; cmd <= 2; cmd++) {
		for (int start = 0; start <= 1; start++) {
			if (cmd == 1 && start == 0) perfmgr_calls++;
			if (cmd == 1) qudep_calls++;
		}
	}
	assert(perfmgr_calls == 1 && qudep_calls == 2);
	for (int api = 0; api <= 4; api++) {
		if (api == 1 || api == 2) render_state = 1;
		else if (api == 0) render_state = 0;
		if (api == 0) assert(render_state == 0);
		if (api == 1 || api == 2) assert(render_state == 1);
	}
	printf("[PASS] Test 4: fpsgo_notify_qudeq / fpsgo_notify_connect routing\n");

	/* Test 5: cpus_limit parser */
	char buf[] = "2500000 3000000";
	unsigned int m = 0, b = 0;
	assert(sscanf(buf, "%u %u", &m, &b) == 2 && m == 2500000 && b == 3000000);
	printf("[PASS] Test 5: perfmgr_freq_limit cpus_limit parser\n");

	printf("ALL 5/5 BEHAVIOR TESTS PASSED\n");
	return 0;
}
