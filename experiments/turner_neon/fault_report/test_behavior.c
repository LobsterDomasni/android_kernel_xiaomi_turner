#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define SLOTS 16
#define HZ 250UL
#define INTERVAL (12UL * 3600UL * HZ)

struct entry {
	char key[74];
	unsigned long last_jiffies;
};

static bool time_after(unsigned long a, unsigned long b)
{
	return (long)(b - a) < 0;
}

static bool time_before(unsigned long a, unsigned long b)
{
	return time_after(b, a);
}

static bool check_ratelimit(struct entry tab[SLOTS], const char *func,
			    unsigned int line, unsigned long now)
{
	char key[74] = {0};
	snprintf(key, sizeof(key), "%s%u", func, line);
	int empty = -1, oldest = -1, target = -1;
	for (int i = 0; i < SLOTS; i++) {
		if (!tab[i].key[0]) {
			if (empty == -1) empty = i;
			continue;
		}
		if (strcmp(tab[i].key, key) == 0) {
			target = i;
			break;
		}
		if (time_after(now, tab[i].last_jiffies + INTERVAL)) {
			if (oldest == -1 || time_before(tab[i].last_jiffies, tab[oldest].last_jiffies))
				oldest = i;
		}
	}
	if (target == -1)
		target = (empty != -1) ? empty : oldest;
	if (target < 0)
		return false;
	if (strcmp(tab[target].key, key) == 0) {
		if (!time_after(now, tab[target].last_jiffies + INTERVAL))
			return false;
	} else {
		snprintf(tab[target].key, sizeof(tab[target].key), "%s", key);
	}
	tab[target].last_jiffies = now;
	return true;
}

int main(void)
{
	struct entry tab[SLOTS];
	memset(tab, 0, sizeof(tab));
	assert(INTERVAL == 0xa4cb80UL);

	/* First occurrence allowed, immediate duplicate blocked */
	assert(check_ratelimit(tab, "f2fs_iget", 100, 1000) == true);
	assert(check_ratelimit(tab, "f2fs_iget", 100, 1000 + INTERVAL) == false);
	assert(check_ratelimit(tab, "f2fs_iget", 100, 1000 + INTERVAL + 1) == true);

	/* Fill all 16 slots, 17th blocked until one expires */
	memset(tab, 0, sizeof(tab));
	for (int i = 0; i < SLOTS; i++)
		assert(check_ratelimit(tab, "fn", i, 5000 + i) == true);
	assert(check_ratelimit(tab, "fn", 99, 6000) == false);
	assert(check_ratelimit(tab, "fn", 99, 5000 + INTERVAL + 1) == true);
	assert(strcmp(tab[0].key, "fn99") == 0);

	printf("fault_report behavior tests: ALL PASSED\n");
	return 0;
}
