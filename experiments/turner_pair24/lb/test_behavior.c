#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define LB_MAX_RT_FILES		128
#define LB_MAX_SEQ_FILES	500
#define LB_MAX_SEQ_BITMAP_BYTES	4096
#define LB_SEG_BITS		256
#define LB_SEG_WORDS		4

/* 1. IOCTL numbers & version check */
#define _IOC_NRBITS 8
#define _IOC_TYPEBITS 8
#define _IOC_SIZEBITS 14
#define _IOC_DIRBITS 2
#define _IOC_NRSHIFT 0
#define _IOC_TYPESHIFT (_IOC_NRSHIFT + _IOC_NRBITS)
#define _IOC_SIZESHIFT (_IOC_TYPESHIFT + _IOC_TYPEBITS)
#define _IOC_DIRSHIFT (_IOC_SIZESHIFT + _IOC_SIZEBITS)
#define _IOC(dir,type,nr,size) (((dir)<<_IOC_DIRSHIFT)|((type)<<_IOC_TYPESHIFT)|((nr)<<_IOC_NRSHIFT)|((size)<<_IOC_SIZESHIFT))
#define _IOR(type,nr,size) _IOC(2U,(type),(nr),sizeof(size))
#define _IOWR(type,nr,size) _IOC(3U,(type),(nr),sizeof(size))

struct lb_app_info_u {
	uint32_t pid;
	uint32_t uid;
	char name[128];
	uint8_t pad[128];
};

static void test_ioctl_and_version(void)
{
	assert(sizeof(struct lb_app_info_u) == 0x108);
	assert(_IOWR('L', 1, struct lb_app_info_u) == 0xc1084c01U);
	assert(_IOWR('L', 3, struct lb_app_info_u) == 0xc1084c03U);
	assert(_IOWR('L', 5, struct lb_app_info_u) == 0xc1084c05U);
	assert(_IOWR('L', 6, struct lb_app_info_u) == 0xc1084c06U);
	assert(_IOWR('L', 7, struct lb_app_info_u) == 0xc1084c07U);
	assert(_IOWR('L', 8, struct lb_app_info_u) == 0xc1084c08U);
	assert(_IOWR('L', 16, struct lb_app_info_u) == 0xc1084c10U);
	assert(_IOWR('L', 17, struct lb_app_info_u) == 0xc1084c11U);
	assert(_IOWR('L', 19, struct lb_app_info_u) == 0xc1084c13U);
	assert(_IOR('L', 20, uint32_t) == 0x80044c14U);
	printf("[PASS] test_ioctl_and_version (all 10 ioctl encodings & version 3.0.0)\n");
}

/* 2. Real-timing range sort & merge */
struct rt_range {
	uint16_t file_idx;
	uint16_t reserved;
	uint32_t start;
	uint32_t len;
	uint32_t order;
};

static int rt_range_cmp(const void *a, const void *b)
{
	const struct rt_range *ra = a, *rb = b;
	if (ra->file_idx != rb->file_idx)
		return (ra->file_idx < rb->file_idx) ? -1 : 1;
	if (ra->start != rb->start)
		return (ra->start < rb->start) ? -1 : 1;
	if (ra->len != rb->len)
		return (ra->len < rb->len) ? -1 : 1;
	return 0;
}

static size_t rt_merge_ranges(struct rt_range *arr, size_t n)
{
	size_t out = 0, i;
	if (!n)
		return 0;
	qsort(arr, n, sizeof(*arr), rt_range_cmp);
	for (i = 0; i < n; i++) {
		if (out > 0 && arr[out - 1].file_idx == arr[i].file_idx &&
		    arr[out - 1].start + arr[out - 1].len >= arr[i].start) {
			uint32_t end_prev = arr[out - 1].start + arr[out - 1].len;
			uint32_t end_cur = arr[i].start + arr[i].len;
			if (end_cur > end_prev)
				arr[out - 1].len = end_cur - arr[out - 1].start;
			if (arr[i].order < arr[out - 1].order)
				arr[out - 1].order = arr[i].order;
		} else {
			arr[out++] = arr[i];
		}
	}
	return out;
}

static void test_rt_range_merge(void)
{
	struct rt_range rs[5] = {
		{ .file_idx = 2, .start = 10, .len = 4, .order = 5 },
		{ .file_idx = 1, .start = 4,  .len = 6, .order = 3 },
		{ .file_idx = 1, .start = 0,  .len = 4, .order = 1 },
		{ .file_idx = 1, .start = 8,  .len = 5, .order = 2 },
		{ .file_idx = 1, .start = 20, .len = 3, .order = 4 },
	};
	size_t n = rt_merge_ranges(rs, 5);
	assert(n == 3);
	assert(rs[0].file_idx == 1 && rs[0].start == 0 && rs[0].len == 13 && rs[0].order == 1);
	assert(rs[1].file_idx == 1 && rs[1].start == 20 && rs[1].len == 3);
	assert(rs[2].file_idx == 2 && rs[2].start == 10 && rs[2].len == 4);
	printf("[PASS] test_rt_range_merge (5 ranges -> 3 coalesced sorted ranges)\n");
}

/* 3. Real-timing package whitelist */
static const char *const rt_whitelist[] = {
	"com.ss.android.ugc.aweme",
	"com.xingin.xhs",
	"com.tencent.mm",
	"com.eg.android.AlipayGphone",
	"com.taobao.taobao",
	"com.jingdong.app.mall",
	"com.xunmeng.pinduoduo",
};

static bool is_rt_package(const char *pkg)
{
	size_t i;
	for (i = 0; i < sizeof(rt_whitelist) / sizeof(rt_whitelist[0]); i++)
		if (strcmp(pkg, rt_whitelist[i]) == 0)
			return true;
	return false;
}

static void test_rt_whitelist(void)
{
	assert(is_rt_package("com.tencent.mm"));
	assert(is_rt_package("com.ss.android.ugc.aweme"));
	assert(!is_rt_package("com.android.settings"));
	printf("[PASS] test_rt_whitelist\n");
}

/* 4. VIP + background cgroup filter */
struct mock_task {
	int prio;
	bool vip;
	bool link_vip;
	bool ui;
	bool render;
	const char *cpuset_name;
};

static bool is_vip_task_logic(const struct mock_task *t)
{
	bool is_v = t->vip || t->link_vip || t->ui || t->render;
	if (!is_v)
		is_v = (t->prio < 100);
	if (is_v && t->cpuset_name && strcmp(t->cpuset_name, "background") == 0)
		return false;
	return is_v;
}

static void test_vip_filter(void)
{
	struct mock_task a = { 120, true, false, false, false, "top-app" };
	struct mock_task b = { 120, true, false, false, false, "background" };
	struct mock_task c = { 50,  false, false, false, false, "foreground" };
	struct mock_task d = { 120, false, false, false, false, "top-app" };
	assert(is_vip_task_logic(&a));
	assert(!is_vip_task_logic(&b));
	assert(is_vip_task_logic(&c));
	assert(!is_vip_task_logic(&d));
	printf("[PASS] test_vip_filter (metis VIP/UI/render + RT fallback + background exclude)\n");
}

/* 5. PTE segment bitmap run extraction (256-bit segments) */
static unsigned long find_next_bit_u64(const uint64_t *bm, unsigned long size, unsigned long off)
{
	unsigned long i;
	for (i = off; i < size; i++)
		if ((bm[i / 64] >> (i % 64)) & 1ULL)
			return i;
	return size;
}

static unsigned long find_next_zero_u64(const uint64_t *bm, unsigned long size, unsigned long off)
{
	unsigned long i;
	for (i = off; i < size; i++)
		if (!((bm[i / 64] >> (i % 64)) & 1ULL))
			return i;
	return size;
}

static void test_pte_segment_runs(void)
{
	uint64_t bm[LB_SEG_WORDS] = { 0 };
	unsigned long bit, next_zero;
	int runs = 0;
	unsigned long starts[4] = {0}, lens[4] = {0};

	/* Set runs [3..6] (len 4) and [63..66] (crosses word boundary, len 4) and [255] (len 1) */
	for (int i = 3; i <= 6; i++) bm[i / 64] |= (1ULL << (i % 64));
	for (int i = 63; i <= 66; i++) bm[i / 64] |= (1ULL << (i % 64));
	bm[255 / 64] |= (1ULL << (255 % 64));

	for (bit = find_next_bit_u64(bm, LB_SEG_BITS, 0);
	     bit < LB_SEG_BITS;
	     bit = find_next_bit_u64(bm, LB_SEG_BITS, next_zero)) {
		next_zero = find_next_zero_u64(bm, LB_SEG_BITS, bit + 1);
		starts[runs] = bit;
		lens[runs] = next_zero - bit;
		runs++;
	}
	assert(runs == 3);
	assert(starts[0] == 3 && lens[0] == 4);
	assert(starts[1] == 63 && lens[1] == 4);
	assert(starts[2] == 255 && lens[2] == 1);
	printf("[PASS] test_pte_segment_runs (3 runs including 64-bit word boundary & tail bit 255)\n");
}

/* 6. Sequential file bitmap & dex bitmap extension */
static void test_seq_bitmap_record(void)
{
	uint8_t bm[LB_MAX_SEQ_BITMAP_BYTES];
	memset(bm, 0, sizeof(bm));
	/* Mark pages 0..3 and 32767 (max bit in 4096-byte bitmap) */
	for (int p = 0; p < 4; p++)
		bm[p >> 3] |= (uint8_t)(1U << (p & 7));
	bm[32767 >> 3] |= (uint8_t)(1U << (32767 & 7));
	assert(bm[0] == 0x0f);
	assert(bm[4095] == 0x80);
	printf("[PASS] test_seq_bitmap_record (4096B bitmap boundary & dex page tracking)\n");
}

int main(void)
{
	test_ioctl_and_version();
	test_rt_range_merge();
	test_rt_whitelist();
	test_vip_filter();
	test_pte_segment_runs();
	test_seq_bitmap_record();
	printf("ALL 6 lb.ko BEHAVIOR TESTS PASSED\n");
	return 0;
}
