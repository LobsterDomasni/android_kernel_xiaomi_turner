/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Copyright (C) 2023 MediaTek Inc.
 *
 * DMA BUF PagePool implementation
 * Based on earlier ION code by Google
 *
 */

#ifndef _MTK_DMABUF_PAGE_POOL_H
#define _MTK_DMABUF_PAGE_POOL_H

#include <linux/mm_types.h>
#include <linux/spinlock.h>
#include <linux/shrinker.h>
#include <linux/types.h>
#include <linux/ktime.h>
#include <linux/atomic.h>
#include "mtk_heap_priv.h"

#define LOW_ORDER_GFP (GFP_HIGHUSER | __GFP_ZERO | __GFP_COMP)
#define MID_ORDER_GFP (LOW_ORDER_GFP | __GFP_NOWARN)
#define HIGH_ORDER_GFP  (((GFP_HIGHUSER | __GFP_ZERO | __GFP_NOWARN \
				| __GFP_NORETRY) & ~__GFP_RECLAIM) \
				| __GFP_COMP)
//static gfp_t order_flags[] = {HIGH_ORDER_GFP, LOW_ORDER_GFP | __GFP_NOWARN, LOW_ORDER_GFP};
extern gfp_t order_flags[3];

/*
 * The selection of the orders used for allocation (1MB, 64K, 4K) is designed
 * to match with the sizes often found in IOMMUs. Using order 4 pages instead
 * of order 0 pages can significantly improve the performance of many IOMMUs
 * by reducing TLB pressure and time spent updating page tables.
 */
extern unsigned int orders[3];
#define NUM_ORDERS ARRAY_SIZE(orders)

/* page types we track in the pool */
enum {
	POOL_LOWPAGE,      /* Clean lowmem pages */
	POOL_HIGHPAGE,     /* Clean highmem pages */

	POOL_TYPE_SIZE,
};

/**
 * struct mtk_dmabuf_page_pool - pagepool struct
 * @count[]:		array of number of pages of that type in the pool
 * @items[]:		array of list of pages of the specific type
 * @lock:		lock protecting this struct and especially the count
 *			item list
 * @gfp_mask:		gfp_mask to use from alloc
 * @order:		order of pages in the pool
 * @list:		list node for list of pools
 *
 * Allows you to keep a pool of pre allocated pages to use
 */
struct mtk_dmabuf_page_pool {
	int count[POOL_TYPE_SIZE];
	struct list_head items[POOL_TYPE_SIZE];
	spinlock_t lock;
	gfp_t gfp_mask;
	unsigned int order;
	struct list_head list;
	struct mtk_dmabuf_page_pool **pool_list;
	bool reserve_pool;
	ktime_t last_low_watermark_ktime;

	struct task_struct *refill_kthread;
	bool (*need_refill)(struct mtk_dmabuf_page_pool *pool);
	bool (*need_recycle)(struct mtk_dmabuf_page_pool *pool);

	int order_index;
	int heap_tag;
	bool refilling;
	bool recycling;
	u64 alloc_time;
	u64 refill_time;
	u64 shrink_time;
	u64 log_time;
};

struct mtk_dmabuf_page_pool *mtk_dmabuf_page_pool_create(gfp_t gfp_mask,
						     unsigned int order);
void mtk_dmabuf_page_pool_destroy(struct mtk_dmabuf_page_pool *pool);
struct page *mtk_dmabuf_page_pool_fetch(struct mtk_dmabuf_page_pool *pool);
struct page *mtk_dmabuf_page_pool_alloc(struct mtk_dmabuf_page_pool *pool);
void mtk_dmabuf_page_pool_add(struct mtk_dmabuf_page_pool *pool, struct page *page);
void mtk_dmabuf_page_pool_free(struct mtk_dmabuf_page_pool *pool, struct page *page);

/* get pool size in bytes */
unsigned long mtk_dmabuf_page_pool_get_size(struct mtk_dmabuf_page_pool *pool);

int mtk_dmabuf_page_pool_init_shrinker(void);
int mtk_dmabuf_page_pool_total(struct mtk_dmabuf_page_pool *pool, bool high);
long mtk_dmabuf_page_pool_size(struct dma_heap *heap);

struct mtk_dmabuf_page_pool **dynamic_page_pools_create(unsigned int *orders,
							unsigned int num_orders);
void dynamic_page_pools_free(struct mtk_dmabuf_page_pool **pool_list, unsigned int num_orders);

int mtk_dmabuf_page_pool_do_shrink(struct mtk_dmabuf_page_pool *pool, gfp_t gfp_mask,
				   int nr_to_scan);

int mtk_cache_pool_init(void);


#define HIGH_MEM_DEVICE (totalram > 1572864)
#define HIGHER_TWELVE_MEM_TYPE (totalram > 2097152)
#define ORDER_ZERO_PAGES (25600)
#define ORDER_FOUR_PAGES (1920)

struct reserve_extend {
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

extern u64 totalram;
extern bool reserve_pool_enable;
extern struct reserve_extend reserve_extend_info;
extern struct mtk_dmabuf_page_pool *system_reserve_pools[NUM_ORDERS];

struct page *mtk_dmabuf_page_pool_remove(struct mtk_dmabuf_page_pool *pool, int index);
bool can_do_shrink(struct mtk_dmabuf_page_pool *pool, bool high);
void mtk_sys_heap_reserve_pool_init(struct mtk_dmabuf_page_pool **pools);
bool need_free_to_reserve_pool(int index);
struct page *mtk_extend_sys_heap_alloc_largest_available(
		struct mtk_dmabuf_page_pool **pools,
		unsigned long size, unsigned int max_order);

#endif /* _MTK_DMABUF_PAGE_POOL_H */

