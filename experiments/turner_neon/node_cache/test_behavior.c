#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define PAGE_SIZE 4096U
#define NODE_CACHE_LOWMEM_RAM_MB 6144U
#define NODE_CACHE_LOWMEM_STOP_PCT 80U
#define NODE_CACHE_OFS_BIT_SHIFT 3
#define NODE_CACHE_INVALID_OFS (0xFFFFFFFFU >> NODE_CACHE_OFS_BIT_SHIFT)

static bool valid_node_data(const uint8_t page[PAGE_SIZE], uint64_t idx)
{
	uint32_t nid, flag;
	if (!idx || idx > 0xFFFFFFFFULL)
		return false;
	memcpy(&nid, page + 0xfe8, 4);
	if (nid != (uint32_t)idx)
		return false;
	memcpy(&flag, page + 0xff0, 4);
	return (flag >> NODE_CACHE_OFS_BIT_SHIFT) < NODE_CACHE_INVALID_OFS;
}

static long shrink_count(uint32_t cur_cnt, uint32_t cur_bytes,
			 uint32_t max_bytes, uint32_t shrink_wmark)
{
	if (!cur_bytes)
		return -2;
	uint32_t target = (max_bytes * shrink_wmark) / 100U;
	long excess = (long)cur_bytes - (long)target;
	if (excess <= 0)
		return -2;
	long nr = (excess * (long)cur_cnt) / (long)cur_bytes;
	return nr ? nr : -2;
}

static bool should_compress(bool comp_enable, bool lowmem_mode,
			    uint32_t avail_wmark_mb, long avail_pages,
			    uint32_t cur_bytes, uint32_t max_bytes,
			    uint32_t comp_ratio, int comp_len)
{
	if (!comp_enable || !max_bytes)
		return false;
	if (lowmem_mode) {
		if (avail_wmark_mb) {
			long avail_mb = avail_pages >> 8;
			if ((uint64_t)avail_mb < avail_wmark_mb)
				return false;
		}
		if (cur_bytes >= ((uint64_t)max_bytes * NODE_CACHE_LOWMEM_STOP_PCT) / 100ULL)
			return false;
	}
	if (comp_len <= 0 || (uint64_t)comp_len >= ((uint64_t)comp_ratio * PAGE_SIZE) / 100ULL)
		return false;
	return true;
}

int main(void)
{
	uint8_t page[PAGE_SIZE];
	uint32_t v;

	/* 1. Node footer validation */
	memset(page, 0, sizeof(page));
	v = 123;
	memcpy(page + 0xfe8, &v, 4);
	v = (42U << 3) | 1U;
	memcpy(page + 0xff0, &v, 4);
	assert(valid_node_data(page, 123) == true);
	assert(valid_node_data(page, 0) == false);
	assert(valid_node_data(page, 124) == false);
	assert(valid_node_data(page, 0x100000000ULL) == false);

	/* Corrupted 0xFFFFFFFF flag -> ofs == 0x1FFFFFFF -> invalid */
	v = 0xFFFFFFF8U;
	memcpy(page + 0xff0, &v, 4);
	assert(valid_node_data(page, 123) == false);
	v = 0xFFFFFFF7U;
	memcpy(page + 0xff0, &v, 4);
	assert(valid_node_data(page, 123) == true);

	/* 2. Shrinker count math */
	assert(shrink_count(100, 0, 40U << 20, 75) == -2);
	assert(shrink_count(100, 30U << 20, 40U << 20, 75) == -2);
	assert(shrink_count(1000, 40U << 20, 40U << 20, 75) == 250);

	/* 3. Lowmem RAM threshold (< 6144 MB => lowmem_mode, 16MB, policy=1) */
	assert((1572863UL >> 8) < NODE_CACHE_LOWMEM_RAM_MB);
	assert(!((1572864UL >> 8) < NODE_CACHE_LOWMEM_RAM_MB));

	/* 4. Compression gating & ratio checks */
	assert(should_compress(true, false, 500, 100 << 8, 10 << 20, 40 << 20, 50, 2047) == true);
	assert(should_compress(true, false, 500, 100 << 8, 10 << 20, 40 << 20, 50, 2048) == false);
	assert(should_compress(true, true, 500, 499 << 8, 1 << 20, 16 << 20, 50, 1000) == false);
	assert(should_compress(true, true, 500, 500 << 8, 1 << 20, 16 << 20, 50, 1000) == true);
	assert(should_compress(true, true, 500, 800 << 8, (16U << 20) * 80 / 100, 16 << 20, 50, 1000) == false);

	printf("node_cache behavior tests: ALL PASSED\n");
	return 0;
}
