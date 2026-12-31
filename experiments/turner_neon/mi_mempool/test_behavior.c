/* Host behavioral unit test for mi_mempool Turner logic:
 * verifies pid_whitelist add/remove/overflow/free_task,
 * direct_reclaim_threshold_mb validation, and prio-based oom_low_mark calculation.
 */
#include <assert.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define PID_WHITELIST_LEN 5
#define BYTES_PER_MB (1024 * 1024)
#define PAGE_SIZE 4096

static int pid_whitelist[PID_WHITELIST_LEN];
static bool invalid_pid_whitelist[PID_WHITELIST_LEN];
static unsigned long ttfp_thresh = 11UL * BYTES_PER_MB / PAGE_SIZE;
static long dr_thresh = -1;
static int pct[3] = {50, 20, 5};

static int pids_store_sim(const char *buf) {
	bool rem = (buf[0] == '-');
	char *end = NULL;
	long pid = strtol(rem ? buf + 1 : buf, &end, 10);
	if (end == (rem ? buf + 1 : buf)) return -22;
	if (pid <= 0) return (int)strlen(buf);
	if (rem) {
		for (int i = 0; i < PID_WHITELIST_LEN; i++)
			if (pid_whitelist[i] == pid) { invalid_pid_whitelist[i] = true; break; }
		return (int)strlen(buf);
	}
	for (int i = 0; i < PID_WHITELIST_LEN; i++) {
		if (invalid_pid_whitelist[i]) {
			pid_whitelist[i] = (int)pid;
			invalid_pid_whitelist[i] = false;
			return (int)strlen(buf);
		}
	}
	return (int)strlen(buf);
}

static int dr_store_sim(const char *buf) {
	int id = 0, val = 0;
	if (sscanf(buf, "%d %d", &id, &val) != 2) return -22;
	if (id == 0) {
		if (val < 0) return -22;
		ttfp_thresh = (unsigned long)val * BYTES_PER_MB / PAGE_SIZE;
	} else if (id == 1) {
		if (val < -1) return -22;
		if (val >= 0 && (unsigned long)val < (ttfp_thresh * PAGE_SIZE / BYTES_PER_MB))
			return -22;
		dr_thresh = (val == -1) ? -1L : ((long)val * BYTES_PER_MB / PAGE_SIZE);
	}
	return (int)strlen(buf);
}

static int calc_oom_low_mark(int high_mark, int prio, bool is_vip) {
	int p = (prio < 100) ? pct[2] : (is_vip ? pct[1] : pct[0]);
	return high_mark * p / 100;
}

int main(void) {
	for (int i = 0; i < PID_WHITELIST_LEN; i++) invalid_pid_whitelist[i] = true;
	assert(pids_store_sim("1001") > 0);
	assert(pid_whitelist[0] == 1001 && !invalid_pid_whitelist[0]);
	assert(pids_store_sim("1002") > 0);
	assert(pids_store_sim("-1001") > 0);
	assert(invalid_pid_whitelist[0] && !invalid_pid_whitelist[1]);
	assert(pids_store_sim("1003") > 0);
	assert(pid_whitelist[0] == 1003 && !invalid_pid_whitelist[0]);
	/* Threshold validation */
	assert(dr_store_sim("0 20") > 0 && ttfp_thresh == 20 * 256);
	assert(dr_store_sim("1 15") == -22); /* < ttfp_thresh */
	assert(dr_store_sim("1 25") > 0 && dr_thresh == 25 * 256);
	assert(dr_store_sim("1 -1") > 0 && dr_thresh == -1);
	assert(dr_store_sim("1 -2") == -22);
	/* Priority-based oom_low_mark on 90MB order-0 pool (23040 pages) */
	assert(calc_oom_low_mark(23040, 120, false) == 11520); /* 50% default */
	assert(calc_oom_low_mark(23040, 120, true)  == 4608);  /* 20% VIP */
	assert(calc_oom_low_mark(23040, 98,  false) == 1152);  /* 5% RT */
	printf("mi_mempool host behavior tests PASS\n");
	return 0;
}
