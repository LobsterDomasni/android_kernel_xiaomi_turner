#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

enum cpq_level {
	CPQ_LEVEL_VIP = 0,
	CPQ_LEVEL_HIPRI = 1,
	CPQ_LEVEL_DEFAULT = 2,
	CPQ_LEVEL_LOWPRI = 3,
	CPQ_LEVEL_LIMIT = 4,
	CPQ_LEVEL_NR = 5,
};

struct mock_prio {
	unsigned int budget;
	unsigned int dispatched_in_round;
	unsigned int queued;
};

static int dispatch_round_robin(struct mock_prio p[CPQ_LEVEL_NR])
{
	/* Pass 2: VIP always wins if queued */
	if (p[CPQ_LEVEL_VIP].queued > 0) {
		p[CPQ_LEVEL_VIP].queued--;
		p[CPQ_LEVEL_VIP].dispatched_in_round++;
		return CPQ_LEVEL_VIP;
	}
	/* Pass 3: budgeted across HIPRI..LIMIT */
	int fallback = -1;
	for (int i = CPQ_LEVEL_HIPRI; i < CPQ_LEVEL_NR; i++) {
		if (p[i].queued == 0)
			continue;
		if (p[i].dispatched_in_round < p[i].budget) {
			p[i].queued--;
			p[i].dispatched_in_round++;
			return i;
		} else if (fallback < 0) {
			fallback = i;
		}
	}
	if (fallback >= 0) {
		for (int i = 0; i < CPQ_LEVEL_NR; i++)
			p[i].dispatched_in_round = 0;
		p[fallback].queued--;
		p[fallback].dispatched_in_round++;
		return fallback;
	}
	return -1;
}

static unsigned int map_cgroup_name(const char *name)
{
	static const struct { const char *n; unsigned int lvl; } map[] = {
		{ "vip", CPQ_LEVEL_VIP },
		{ "hipri", CPQ_LEVEL_HIPRI },
		{ "lowpri", CPQ_LEVEL_LOWPRI },
		{ "limit", CPQ_LEVEL_LIMIT },
	};
	for (size_t i = 0; i < sizeof(map)/sizeof(map[0]); i++) {
		if (strcmp(name, map[i].n) == 0)
			return map[i].lvl;
	}
	return CPQ_LEVEL_NR;
}

static unsigned int classify(unsigned int ioprio_class, bool is_bg, unsigned int cg_level)
{
	if (ioprio_class == 1) /* RT */
		return CPQ_LEVEL_VIP;
	if (ioprio_class == 3 && is_bg) /* IDLE + background */
		return CPQ_LEVEL_LIMIT;
	if (cg_level != CPQ_LEVEL_NR)
		return cg_level;
	return is_bg ? CPQ_LEVEL_LOWPRI : CPQ_LEVEL_DEFAULT;
}

int main(void)
{
	/* 1. Verify cgroup name -> level mapping */
	assert(map_cgroup_name("vip") == CPQ_LEVEL_VIP);
	assert(map_cgroup_name("hipri") == CPQ_LEVEL_HIPRI);
	assert(map_cgroup_name("lowpri") == CPQ_LEVEL_LOWPRI);
	assert(map_cgroup_name("limit") == CPQ_LEVEL_LIMIT);
	assert(map_cgroup_name("other") == CPQ_LEVEL_NR);

	/* 2. Verify classification precedence */
	assert(classify(1, true, CPQ_LEVEL_LIMIT) == CPQ_LEVEL_VIP);
	assert(classify(3, true, CPQ_LEVEL_HIPRI) == CPQ_LEVEL_LIMIT);
	assert(classify(3, false, CPQ_LEVEL_HIPRI) == CPQ_LEVEL_HIPRI);
	assert(classify(2, false, CPQ_LEVEL_NR) == CPQ_LEVEL_DEFAULT);
	assert(classify(2, true, CPQ_LEVEL_NR) == CPQ_LEVEL_LOWPRI);

	/* 3. Verify budgeted round-robin dispatch ratios (8:4:2:1:1) */
	struct mock_prio p[CPQ_LEVEL_NR] = {
		{8, 0, 0}, {4, 0, 10}, {2, 0, 10}, {1, 0, 10}, {1, 0, 10}
	};
	int counts[CPQ_LEVEL_NR] = {0};
	for (int k = 0; k < 8; k++) {
		int lvl = dispatch_round_robin(p);
		assert(lvl >= 1 && lvl <= 4);
		counts[lvl]++;
	}
	/* In one complete round (4 + 2 + 1 + 1 = 8 dispatches): */
	assert(counts[1] == 4 && counts[2] == 2 && counts[3] == 1 && counts[4] == 1);
	/* Next dispatch resets round and starts with HIPRI again */
	assert(dispatch_round_robin(p) == CPQ_LEVEL_HIPRI);
	/* VIP always preempts */
	p[CPQ_LEVEL_VIP].queued = 2;
	assert(dispatch_round_robin(p) == CPQ_LEVEL_VIP);
	assert(dispatch_round_robin(p) == CPQ_LEVEL_VIP);

	/* 4. Verify depth_pct calculation */
	unsigned int min_shallow = 32;
	unsigned int pct[CPQ_LEVEL_NR] = {100, 100, 100, 75, 50};
	assert((min_shallow * pct[CPQ_LEVEL_DEFAULT]) / 100 == 32);
	assert((min_shallow * pct[CPQ_LEVEL_LOWPRI]) / 100 == 24);
	assert((min_shallow * pct[CPQ_LEVEL_LIMIT]) / 100 == 16);

	printf("cpq behavior tests: ALL PASSED\n");
	return 0;
}
