#include <assert.h>
#include <stdint.h>
#include <stdio.h>

static uint32_t find_freq_level(const unsigned long *tbl, int count, unsigned long rate)
{
	uint32_t index;
	for (index = 0; (int)index < count - 1; index++) {
		if (tbl[index] >= rate)
			break;
	}
	return index;
}

int main(void)
{
	unsigned long tbl[5] = { 800000000UL, 1600000000UL, 2400000000UL, 3200000000UL, 4266000000UL };
	assert(find_freq_level(tbl, 5, 500000000UL) == 0);
	assert(find_freq_level(tbl, 5, 1600000000UL) == 1);
	assert(find_freq_level(tbl, 5, 2500000000UL) == 3);
	assert(find_freq_level(tbl, 5, 9999999999UL) == 4);
	printf("mtk-dvfsrc-devfreq behavior tests: ALL PASSED\n");
	return 0;
}
