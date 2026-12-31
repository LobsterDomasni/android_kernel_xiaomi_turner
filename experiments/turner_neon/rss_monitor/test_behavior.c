#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define PAGE_SHIFT 12
#define HZ 250UL

static bool comm_filtered(const char *comm)
{
	return strcmp(comm, "sh") == 0 || strcmp(comm, "dumpsys") == 0;
}

static unsigned long kb_to_pages(unsigned long kb)
{
	return (kb << 10) >> PAGE_SHIFT;
}

struct rate_state {
	unsigned long window_start;
	unsigned long threshold;
	int events_this_sec;
	int dropped;
};

static bool rate_allow(struct rate_state *st, unsigned long now)
{
	if ((long)(st->window_start + HZ - now) < 0) {
		st->events_this_sec = 0;
		st->window_start = now;
	}
	int cnt = ++st->events_this_sec;
	if ((unsigned long)cnt > st->threshold) {
		st->dropped++;
		return false;
	}
	return true;
}

int main(void)
{
	/* 1. Threshold conversion defaults: 3072 KB -> 768 pages */
	assert(kb_to_pages(3072) == 768);
	assert(kb_to_pages(4096) == 1024);

	/* 2. Comm filter */
	assert(comm_filtered("sh") == true);
	assert(comm_filtered("dumpsys") == true);
	assert(comm_filtered("system_server") == false);

	/* 3. Rate limiter: 10 events/sec window */
	struct rate_state st = { .window_start = 1000, .threshold = 10 };
	for (int i = 0; i < 10; i++)
		assert(rate_allow(&st, 1000 + i) == true);
	assert(rate_allow(&st, 1100) == false);
	assert(st.dropped == 1);
	/* After HZ+1 jiffies, window resets */
	assert(rate_allow(&st, 1251) == true);
	assert(st.events_this_sec == 1);

	/* 4. Genl payload size check: 4*8 + 20 + 2*36 = 124 (+4 genl + 16 nl = 144) */
	size_t payload = 4 * 8 + (4 + 16) + 2 * (4 + 32);
	assert(payload == 124);
	assert(16 + 4 + payload == 144);

	printf("rss_monitor behavior tests: ALL PASSED\n");
	return 0;
}
