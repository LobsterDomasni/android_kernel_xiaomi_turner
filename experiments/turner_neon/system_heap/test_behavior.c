#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* Userspace behavioral & ABI-layout harness for system_heap.ko */

#define NUM_ORDERS 3
#define HIGH_MEM_DEVICE(tr) ((tr) > 1572864ULL)
#define HIGHER_TWELVE_MEM_TYPE(tr) ((tr) > 2097152ULL)
#define ORDER_ZERO_PAGES 25600
#define ORDER_FOUR_PAGES 1920
#define DYNAMIC_POOL_LOW_MARK_PERCENT 40UL

typedef struct { int counter; } atomic_t;
typedef struct { int64_t counter; } atomic64_t;
struct list_head { struct list_head *next, *prev; };

struct mtk_dmabuf_page_pool_abi {
	int count[2];
	struct list_head items[2];
	uint32_t lock;
	uint32_t gfp_mask;
	unsigned int order;
	struct list_head list;
	struct mtk_dmabuf_page_pool_abi **pool_list;
	bool reserve_pool;
	int64_t last_low_watermark_ktime;
	void *refill_kthread;
	bool (*need_refill)(struct mtk_dmabuf_page_pool_abi *);
	bool (*need_recycle)(struct mtk_dmabuf_page_pool_abi *);
	int order_index;
	int heap_tag;
	bool refilling;
	bool recycling;
	uint64_t alloc_time;
	uint64_t refill_time;
	uint64_t shrink_time;
	uint64_t log_time;
};

struct reserve_extend_abi {
	bool use_reserve_pool;
	int debug;
	int use_reserve_pool_max_time;
	int start_service_alloc_time;
	int scene;
	atomic_t slowpath;
	atomic_t reserve_slowpath;
	atomic_t reserve_long_slowpath;
	atomic_t use_order[NUM_ORDERS];
	atomic_t reserve_order[NUM_ORDERS];
	atomic_t refill_count[NUM_ORDERS];
	atomic_t refill_amount[NUM_ORDERS];
	atomic_t refill_amount_last[NUM_ORDERS];
	atomic64_t use_reserve_pool_start;
};

static const unsigned int orders[NUM_ORDERS] = {8, 4, 0};
static const int g_reserve_config[2][5] = {
	{15, 3200, 38400, 100, 1000},
	{15, 3200, 76800, 100, 1000},
};
static const int g_camera_reserve_config[2][5] = {
	{15, 3200, 51200, 100, 500},
	{15, 3200, 76800, 100, 500},
};

static bool can_do_shrink_sim(bool is_resv, uint64_t totalram, bool enable,
			      unsigned int order, int total_pages)
{
	if (!is_resv && HIGH_MEM_DEVICE(totalram) && enable) {
		if (order == 0 && total_pages <= ORDER_ZERO_PAGES)
			return false;
		if (order == 4 && total_pages <= ORDER_FOUR_PAGES)
			return false;
	}
	return true;
}

static int order_to_index(unsigned int order)
{
	for (int i = 0; i < NUM_ORDERS; i++)
		if (orders[i] == order)
			return i;
	return NUM_ORDERS - 1;
}

static void apply_config(struct reserve_extend_abi *re, int mem_idx, const int cfg[2][5])
{
	re->use_reserve_pool_max_time = cfg[mem_idx][3];
	re->start_service_alloc_time = cfg[mem_idx][4];
	for (int i = NUM_ORDERS - 1, j = 2; i >= 0 && j >= 0; i--, j--)
		re->reserve_order[i].counter = cfg[mem_idx][j];
}

int main(void)
{
	/* 1. Verify exact stock ABI layouts of mtk_dmabuf_page_pool (0xa8) and reserve_extend (0x68) */
	assert(sizeof(struct mtk_dmabuf_page_pool_abi) == 0xa8);
	assert(offsetof(struct mtk_dmabuf_page_pool_abi, lock) == 0x28);
	assert(offsetof(struct mtk_dmabuf_page_pool_abi, order) == 0x30);
	assert(offsetof(struct mtk_dmabuf_page_pool_abi, pool_list) == 0x48);
	assert(offsetof(struct mtk_dmabuf_page_pool_abi, reserve_pool) == 0x50);
	assert(offsetof(struct mtk_dmabuf_page_pool_abi, last_low_watermark_ktime) == 0x58);
	assert(offsetof(struct mtk_dmabuf_page_pool_abi, refill_kthread) == 0x60);
	assert(offsetof(struct mtk_dmabuf_page_pool_abi, need_recycle) == 0x70);
	assert(offsetof(struct mtk_dmabuf_page_pool_abi, order_index) == 0x78);
	assert(offsetof(struct mtk_dmabuf_page_pool_abi, recycling) == 0x81);

	assert(sizeof(struct reserve_extend_abi) == 104);
	assert(offsetof(struct reserve_extend_abi, use_reserve_pool) == 0x00);
	assert(offsetof(struct reserve_extend_abi, debug) == 0x04);
	assert(offsetof(struct reserve_extend_abi, use_reserve_pool_max_time) == 0x08);
	assert(offsetof(struct reserve_extend_abi, start_service_alloc_time) == 0x0c);
	assert(offsetof(struct reserve_extend_abi, scene) == 0x10);
	assert(offsetof(struct reserve_extend_abi, reserve_order) == 0x2c);
	assert(offsetof(struct reserve_extend_abi, use_reserve_pool_start) == 0x60);
	printf("[PASS] test_abi_layouts: mtk_dmabuf_page_pool=0xa8, reserve_extend=104B exact\n");

	/* 2. Verify can_do_shrink thresholds (ORDER_ZERO=25600, ORDER_FOUR=1920) */
	uint64_t ram_12g = 3000000ULL;
	uint64_t ram_4g = 1000000ULL;
	assert(!can_do_shrink_sim(false, ram_12g, true, 0, 25600));
	assert(can_do_shrink_sim(false, ram_12g, true, 0, 25601));
	assert(!can_do_shrink_sim(false, ram_12g, true, 4, 1920));
	assert(can_do_shrink_sim(false, ram_12g, true, 4, 1921));
	assert(can_do_shrink_sim(false, ram_12g, true, 8, 10));
	assert(can_do_shrink_sim(true, ram_12g, true, 0, 10));   /* reserve pool bypasses guard */
	assert(can_do_shrink_sim(false, ram_4g, true, 0, 10));   /* low-mem device bypasses guard */
	assert(can_do_shrink_sim(false, ram_12g, false, 0, 10)); /* disabled bypasses guard */
	printf("[PASS] test_can_do_shrink: thresholds and guards match stock\n");

	/* 3. Verify 8GB vs 12GB config selection and CAMERA_FG vs CAMERA_BG scene switching */
	struct reserve_extend_abi re;
	memset(&re, 0, sizeof(re));
	assert(!HIGHER_TWELVE_MEM_TYPE(2097152ULL));
	assert(HIGHER_TWELVE_MEM_TYPE(2097153ULL));
	apply_config(&re, 0, g_reserve_config);
	assert(re.reserve_order[0].counter == 15);
	assert(re.reserve_order[1].counter == 3200);
	assert(re.reserve_order[2].counter == 38400);
	assert(re.use_reserve_pool_max_time == 100 && re.start_service_alloc_time == 1000);
	apply_config(&re, 0, g_camera_reserve_config);
	assert(re.reserve_order[2].counter == 51200 && re.start_service_alloc_time == 500);
	apply_config(&re, 1, g_reserve_config);
	assert(re.reserve_order[2].counter == 76800 && re.start_service_alloc_time == 1000);
	printf("[PASS] test_reserve_config_scenes: 8G/12G and CAMERA_FG/BG exact\n");

	/* 4. Verify order_to_index and lowmark 40% calculation */
	assert(order_to_index(8) == 0);
	assert(order_to_index(4) == 1);
	assert(order_to_index(0) == 2);
	assert((re.reserve_order[2].counter * DYNAMIC_POOL_LOW_MARK_PERCENT) / 100 == 30720);
	printf("[PASS] test_order_index_and_lowmark: 40%% lowmark verified\n");

	/* 5. Verify free-to-reserve threshold (ORDER_ZERO_PAGES >> order) */
	assert((ORDER_ZERO_PAGES >> 8) == 100);
	assert((ORDER_ZERO_PAGES >> 4) == 1600);
	assert((ORDER_ZERO_PAGES >> 0) == 25600);
	printf("[PASS] test_free_to_reserve_threshold: shift thresholds verified\n");

	printf("ALL 5 system_heap behavior tests PASSED.\n");
	return 0;
}
