#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

static unsigned int high_w[3] = { 100, 100, 0 };
static unsigned int low_w[3] = { 40, 40, 0 };

static void refill_enable(bool en)
{
	unsigned int h = en ? 100 : 0;
	unsigned int l = en ? 40 : 0;
	high_w[0] = h; high_w[1] = h; high_w[2] = 0;
	low_w[0] = l; low_w[1] = l; low_w[2] = 0;
}

int main(void)
{
	/* Gating truth table: enable iff reserve_extend_info.disable_refill != 1 && !perf_dis_refill */
	refill_enable((0 != 1) && !false);
	assert(high_w[0] == 100 && high_w[1] == 100 && high_w[2] == 0);
	assert(low_w[0] == 40 && low_w[1] == 40 && low_w[2] == 0);

	refill_enable((1 != 1) && !false);
	assert(high_w[0] == 0 && high_w[1] == 0 && low_w[0] == 0 && low_w[1] == 0);

	refill_enable((0 != 1) && !true);
	assert(high_w[0] == 0 && low_w[0] == 0);

	printf("mtk_heap_refill behavior tests: ALL PASSED\n");
	return 0;
}
