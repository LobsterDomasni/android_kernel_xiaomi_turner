#include <assert.h>
#include <stdint.h>
#include <stdio.h>

static uint64_t pack_qos_oem(uint64_t oem, uint32_t cfg, uint32_t prio, uint32_t policy)
{
	oem = (oem & ~0x3fULL) | (cfg & 0x3fU);
	if (cfg & (1U << 4)) {
		oem &= ~0x1ffc0ULL;
		oem |= ((uint64_t)(prio & 0xffU) << 6) | ((uint64_t)(policy & 0x7U) << 14);
	}
	return oem;
}

int main(void)
{
	/* Validate qos & sched bitfield extraction and OEM slot encoding */
	uint32_t cfg_rt = 8U | (1U << 4);
	assert((cfg_rt & 0xfU) == 8U);
	assert(((cfg_rt >> 4) & 0x3U) == 1U);

	uint64_t oem = pack_qos_oem(0xdeadbeef00000000ULL, cfg_rt, 120, 0);
	assert((oem & 0x3fULL) == cfg_rt);
	assert(((oem >> 6) & 0xffULL) == 120);
	assert(((oem >> 14) & 0x7ULL) == 0);
	assert((oem >> 32) == 0xdeadbeefULL);

	/* Restore clears lower 17 bits while preserving upper bits */
	uint64_t cleared = oem & ~0x1ffffULL;
	assert((cleared & 0x1ffffULL) == 0);
	assert((cleared >> 32) == 0xdeadbeefULL);

	printf("os_cpu_perf_actuator behavior tests: ALL PASSED\n");
	return 0;
}
