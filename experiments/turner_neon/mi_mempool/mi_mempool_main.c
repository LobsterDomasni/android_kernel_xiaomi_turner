// SPDX-License-Identifier: GPL-2.0
/*
 * Xiaomi dynamic page pool (mi_mempool) for Redmi K Pad / Xiaomi Pad Mini (turner, MT6991).
 *
 * Donor base:
 *   MiCode/Xiaomi_Kernel_OpenSource branch bixi-v-oss (blobs 812ff469af89, 5aabed5973b4)
 *     drivers/staging/mi-perf/mi_mempool/mi_mempool.{c,h}
 *
 * Turner Global17 OS4.0.3.0.XAOMIXM additions reconstructed from stock mi_mempool.ko:
 *   - 9 static comm_whitelist entries + 5 dynamic pid_whitelist slots (14 total)
 *   - android_oem_data1[3] bit 0 bypass_throttle fast path
 *   - RAM-size scaling via si_meminfo (> 8 GiB -> order-0 high_mark = 90 MB, else 64 MB)
 *   - direct_reclaim_mark_mb ({17, 1, 1, 1}), try_to_free_pages_threshold + direct_reclaim_threshold
 *   - metis_vip_task + RT prio dynamic oom_low_mark update via reserved_memory_use_limit_percent
 *   - system_server key threads (MiuiIntegratedM, SystemPressureC) 15% low mark
 *   - MTE/KASAN-HW-Tags zero-clear via mempool_mte_zero_clear_page_tags (from arch/arm64/lib/mte.S)
 *   - android_vh_free_unref_page_bypass & android_vh_free_task hooks
 *   - sysfs nodes: pids, direct_reclaim_threshold_mb, reserved_memory_use_limit_percent
 *   - trace_puts markers (tracing_mark_write)
 */

#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/page-flags.h>
#include <linux/mm.h>
#include <linux/sched.h>
#include <linux/sched/rt.h>
#include <linux/swap.h>
#include <linux/slab.h>
#include <linux/sched/signal.h>
#include <linux/list.h>
#include <linux/version.h>
#include <linux/kthread.h>
#include <linux/kasan.h>
#include <linux/ftrace.h>
#include <asm/mte.h>
#include <trace/hooks/mm.h>
#include <trace/hooks/sched.h>
#include "mi_mempool.h"

/* From mm/internal.h (not exported to external modules). */
#define ALLOC_OOM		0x08
#define ALLOC_NON_BLOCK		0x10
#define ALLOC_MIN_RESERVE	0x20
#define ALLOC_HIGHATOMIC	0x200
#define ALLOC_RESERVES (ALLOC_NON_BLOCK | ALLOC_MIN_RESERVE | ALLOC_HIGHATOMIC | ALLOC_OOM)

#define DIRECT_RECLAIM_MIN_PLUS_PAGES 944 /* 0x3b0 in stock alloc_reclaim */

static struct mi_mempool g_mi_mempool;
static struct mi_mempool *pg_mi_mempool;
static struct rb_root proc_tree = RB_ROOT;
static DEFINE_SPINLOCK(proc_tree_lock);
static struct kmem_cache *proc_node_cachep;

static int system_server_id = -1;
static int system_server_key_thread_low_mark = -1;
static pid_t pid_whitelist[PID_WHITELIST_LEN];
static bool invalid_pid_whitelist[PID_WHITELIST_LEN];

static noinline void tracing_mark_write(const char *buf)
{
	__trace_puts(_THIS_IP_, buf, strlen(buf));
}

static struct proc_node *get_proc_node_by_pid_locked(pid_t pid)
{
	struct rb_node *node = proc_tree.rb_node;
	struct proc_node *ret = NULL;

	while (node) {
		ret = rb_entry(node, struct proc_node, rb_node);
		if (ret->pid > pid)
			node = node->rb_right;
		else if (ret->pid < pid)
			node = node->rb_left;
		else
			return ret;
	}
	return NULL;
}

static struct proc_node *insert_proc_node_by_pid_locked(struct proc_node *p_node)
{
	struct rb_node **p = &proc_tree.rb_node;
	struct rb_node *parent = NULL;
	struct proc_node *ret = NULL;

	while (*p) {
		parent = *p;
		ret = rb_entry(*p, struct proc_node, rb_node);
		if (ret->pid > p_node->pid)
			p = &parent->rb_right;
		else if (ret->pid < p_node->pid)
			p = &parent->rb_left;
		else
			return ret;
	}
	rb_link_node(&p_node->rb_node, parent, p);
	rb_insert_color(&p_node->rb_node, &proc_tree);
	pg_mi_mempool->proc_tree_size++;
	return NULL;
}

struct proc_node *del_proc_node_by_pid_locked(pid_t pid)
{
	struct proc_node *node = get_proc_node_by_pid_locked(pid);

	if (node) {
		rb_erase(&node->rb_node, &proc_tree);
		pg_mi_mempool->proc_tree_size--;
	}
	return node;
}

static inline struct proc_node *proc_node_alloc(gfp_t gfp)
{
	return proc_node_cachep != NULL ? kmem_cache_alloc(proc_node_cachep, gfp) : NULL;
}

static void proc_node_free(struct proc_node *proc_node)
{
	if (proc_node_cachep != NULL)
		kmem_cache_free(proc_node_cachep, proc_node);
}

static bool proc_node_init(void)
{
	proc_node_cachep = kmem_cache_create("proc_node", sizeof(struct proc_node),
					     0, 0, NULL);
	return proc_node_cachep != NULL;
}

static noinline void insert_new_proc_node(pid_t pid, int process_id)
{
	struct proc_node *node = proc_node_alloc(GFP_ATOMIC);

	if (node) {
		unsigned long flags;

		node->pid = pid;
		node->process_id = process_id;
		spin_lock_irqsave(&proc_tree_lock, flags);
		if (insert_proc_node_by_pid_locked(node))
			proc_node_free(node);
		spin_unlock_irqrestore(&proc_tree_lock, flags);
	} else if (pg_mi_mempool->config & DEBUG_WHITELIST_CHECK) {
		atomic_inc(&pg_mi_mempool->proc_node_alloc_failure);
	}
}

static void reset_proc_tree(void)
{
	struct proc_node *pos = NULL, *n = NULL;
	unsigned long flags;

	spin_lock_irqsave(&proc_tree_lock, flags);
	rbtree_postorder_for_each_entry_safe(pos, n, &proc_tree, rb_node) {
		proc_node_free(pos);
	}
	proc_tree = RB_ROOT;
	spin_unlock_irqrestore(&proc_tree_lock, flags);
}

static noinline void free_all_proc_nodes_and_caches(void)
{
	reset_proc_tree();
	kmem_cache_destroy(proc_node_cachep);
}

static inline void folio_set_order(struct folio *folio, unsigned int order)
{
	if (WARN_ON_ONCE(!order || !folio_test_large(folio)))
		return;

	folio->_flags_1 = (folio->_flags_1 & ~0xffUL) | order;
#ifdef CONFIG_64BIT
	folio->_folio_nr_pages = 1U << order;
#endif
}

static inline bool free_area_empty(struct free_area *area, int migratetype)
{
	return list_empty(&area->free_list[migratetype]);
}

static inline void prep_compound_head(struct page *page, unsigned int order)
{
	struct folio *folio = (struct folio *)page;

	folio_set_order(folio, order);
	atomic_set(&folio->_entire_mapcount, -1);
	atomic_set(&folio->_nr_pages_mapped, 0);
	atomic_set(&folio->_pincount, 0);
	if (order >= 2)
		INIT_LIST_HEAD(&folio->_deferred_list);
}

static inline void prep_compound_tail(struct page *head, int tail_idx)
{
	struct page *p = head + tail_idx;

	p->mapping = TAIL_MAPPING;
	set_compound_head(p, head);
	set_page_private(p, 0);
}

void prep_compound_page(struct page *page, unsigned int order)
{
	int i;
	int nr_pages = 1 << order;

	__SetPageHead(page);
	for (i = 1; i < nr_pages; i++)
		prep_compound_tail(page, i);

	prep_compound_head(page, order);
}

static inline void mi_dynamic_page_pool_add(struct mi_dynamic_page_pool *pool, struct page *page)
{
	unsigned long flags;

	spin_lock_irqsave(&pool->lock, flags);
	list_add(&page->lru, &pool->list);
	mod_node_page_state(page_pgdat(page), NR_KERNEL_MISC_RECLAIMABLE,
			    1 << pool->order);
	spin_unlock_irqrestore(&pool->lock, flags);
	atomic_inc(&pool->count);
	atomic_add(1 << pool->order, &pg_mi_mempool->total_page_num);
}

static noinline struct page *mi_dynamic_page_pool_remove(struct mi_dynamic_page_pool *pool)
{
	struct page *page;
	unsigned long flags;

	spin_lock_irqsave(&pool->lock, flags);
	page = list_first_entry_or_null(&pool->list, struct page, lru);
	if (page) {
		list_del(&page->lru);
		mod_node_page_state(page_pgdat(page), NR_KERNEL_MISC_RECLAIMABLE,
				    -(1 << pool->order));
		spin_unlock_irqrestore(&pool->lock, flags);
		atomic_dec(&pool->count);
		atomic_sub(1 << pool->order, &pg_mi_mempool->total_page_num);
	} else {
		spin_unlock_irqrestore(&pool->lock, flags);
	}
	return page;
}

static inline struct mi_dynamic_page_pool *order_to_pool(int order)
{
	struct mi_dynamic_page_pool *pool = NULL;

	if (order >= 0 && order < NR_PAGE_ORDERS) {
		int pool_id = order_map[order];

		if (pool_id != -1)
			pool = pg_mi_mempool->pools[pool_id];
	}
	return pool;
}

static noinline int check_whitelist(void)
{
	struct proc_node *node = NULL;
	unsigned long flags;
	bool bypass_throttle;
	int cached_id;
	char trace_buf[256] = {0};

	if (pg_mi_mempool->config & DEBUG_WHITELIST_CHECK)
		atomic_inc(&pg_mi_mempool->whitelist_check_num);

	if (current->group_leader && (pg_mi_mempool->config & DEBUG_LOG)) {
		snprintf(trace_buf, sizeof(trace_buf),
			 "I|%d|current->comm: %s, current->group_leader->comm: %s, current->pid: %d, current->tgid: %d\n",
			 current->pid, current->comm, current->group_leader->comm,
			 current->pid, current->tgid);
		tracing_mark_write(trace_buf);
	}

	bypass_throttle = (current->android_oem_data1[3] & 0x1) != 0;
	if (pg_mi_mempool->config & DEBUG_WHITELIST_CHECK)
		pr_info("mi_mempool: cold_start_secne %d bypass_throttle %d",
			0, bypass_throttle);
	if (bypass_throttle)
		return BYPASS_THROTTLE_IDX + 1;

	spin_lock_irqsave(&proc_tree_lock, flags);
	node = get_proc_node_by_pid_locked(current->group_leader->pid);
	cached_id = node ? node->process_id : 0;
	spin_unlock_irqrestore(&proc_tree_lock, flags);

	if (!cached_id) {
		int i, pid_idx = 0;

		for (i = 0; i < COMM_WHITELIST_LEN; i++) {
			if (i == BYPASS_THROTTLE_IDX || i == APP_MAIN_IDX)
				continue;
			if (adj_whitelist[i] == INVALID_ADJ ||
			    adj_whitelist[i] == current->signal->oom_score_adj) {
				if (current->group_leader &&
				    strncmp(current->group_leader->comm,
					    comm_whitelist[i],
					    comm_whitelist_sizes[i]) == 0) {
					pid_idx = i + 1;
					insert_new_proc_node(current->group_leader->pid, pid_idx);
					goto matched;
				}
			}
		}

		/* Dynamic PIDs may be edited at any time. Cache only static
		 * comm matches, never a miss or a mutable whitelist slot.
		 */
		spin_lock_irqsave(&proc_tree_lock, flags);
		for (i = 0; i < PID_WHITELIST_LEN; i++) {
			if (!invalid_pid_whitelist[i] &&
			    current->group_leader->pid == pid_whitelist[i]) {
				pid_idx = COMM_WHITELIST_LEN + i + 1;
				break;
			}
		}
		spin_unlock_irqrestore(&proc_tree_lock, flags);
		return pid_idx;

matched:
		if (pg_mi_mempool->config & DEBUG_LOG) {
			snprintf(trace_buf, sizeof(trace_buf),
				 "I|%d|current->comm: %s, current->group_leader->comm: %s, current->pid: %d, current->tgid: %d\n",
				 current->pid, current->comm, current->group_leader->comm,
				 current->pid, current->tgid);
			tracing_mark_write(trace_buf);
		}
		return pid_idx;
	}
	return cached_id;
}

static bool check_last_refill_time_interval(void)
{
	s64 delta;

	delta = ktime_to_ms(ktime_get()) - atomic_long_read(&pg_mi_mempool->last_refill_time);
	return delta < MI_DYNAMIC_POOL_REFILL_MIN_INTERVAL_MS;
}

static bool check_watermark_interval(struct mi_dynamic_page_pool *pool)
{
	s64 delta;

	delta = ktime_ms_delta(ktime_get(), pool->last_check_watermark_time);
	return delta < MI_DYNAMIC_POOL_REFILL_MIN_CHECK_INTERVAL_MS;
}

static bool __mi_dynamic_pool_zone_watermark_ok(struct zone *z, unsigned int order,
						unsigned long mark, int highest_zoneidx,
						long free_pages)
{
	long min = mark;
	long unusable_free;
	int o;

	if (!zone_is_suitable(z, order))
		return false;

	unusable_free = ((1 << order) - 1) + z->nr_reserved_highatomic;
#ifdef CONFIG_CMA
	unusable_free += zone_page_state(z, NR_FREE_CMA_PAGES);
#endif

	free_pages -= unusable_free;

	if (free_pages <= min + z->lowmem_reserve[highest_zoneidx])
		return false;

	if (!order)
		return true;

	for (o = order; o < NR_PAGE_ORDERS; o++) {
		struct free_area *area = &z->free_area[o];
		int mt;

		if (!area->nr_free)
			continue;

		for (mt = 0; mt < MIGRATE_PCPTYPES; mt++) {
			if (!free_area_empty(area, mt))
				return true;
		}
	}

	return false;
}

static bool mi_dynamic_pool_zone_watermark_ok_safe(struct zone *z, unsigned int order,
						   unsigned long mark, int highest_zoneidx)
{
	long free_pages = zone_page_state(z, NR_FREE_PAGES);

	if (z->percpu_drift_mark && free_pages < z->percpu_drift_mark)
		free_pages = zone_page_state_snapshot(z, NR_FREE_PAGES);

	return __mi_dynamic_pool_zone_watermark_ok(z, order, mark, highest_zoneidx, free_pages);
}

static enum zone_type mi_dynamic_pool_gfp_zone(gfp_t flags)
{
	enum zone_type z;
	gfp_t local_flags = flags;
	int bit;

	bit = (__force int)((local_flags) & GFP_ZONEMASK);
	z = (GFP_ZONE_TABLE >> (bit * GFP_ZONES_SHIFT)) &
			((1 << GFP_ZONES_SHIFT) - 1);
	VM_BUG_ON((GFP_ZONE_BAD >> bit) & 1);
	return z;
}

static bool check_watermark(struct mi_dynamic_page_pool *pool)
{
	unsigned long mark, free_pages;
	int i;
	enum zone_type classzone_idx = mi_dynamic_pool_gfp_zone(pool->gfp_mask);

	if (check_watermark_interval(pool))
		return true;

	for (i = classzone_idx; i >= 0; i--) {
		struct zone *zone = &NODE_DATA(numa_node_id())->node_zones[i];

		if (!strcmp(zone->name, "DMA32"))
			continue;
		mark = low_wmark_pages(zone);
		mark += 1 << pool->order;
		free_pages = zone_page_state(zone, NR_FREE_PAGES);

		if (!mi_dynamic_pool_zone_watermark_ok_safe(zone, pool->order, mark,
							    classzone_idx)) {
			if (pg_mi_mempool->config & DEBUG_LOG)
				pr_info("mi_mempool %s name=%s pool->order=%d mark=%lu free_pages=%lu highatomic=%lu cma=%lu",
					__func__, zone->name, pool->order, mark, free_pages,
					zone->nr_reserved_highatomic,
					zone_page_state(zone, NR_FREE_CMA_PAGES));
			pool->last_check_watermark_time = ktime_get();
			return true;
		}
	}
	return false;
}

static inline bool mi_dynamic_page_pool_below_highmark(struct mi_dynamic_page_pool *pool)
{
	return atomic_read(&pool->count) < pool->high_mark;
}

static inline bool mi_dynamic_page_pool_below_lowmark(struct mi_dynamic_page_pool *pool)
{
	return atomic_read(&pool->count) <= pool->low_mark;
}

static int mi_dynamic_page_pool_refill(struct mi_dynamic_page_pool *pool)
{
	struct page *page = NULL;
	gfp_t gfp_mask = pool->gfp_mask;
	int count = 0;

	while (mi_dynamic_page_pool_below_highmark(pool) && !check_watermark(pool)) {
		page = alloc_pages(gfp_mask, pool->order);
		if (!page)
			break;
		mi_dynamic_page_pool_add(pool, page);
		count++;
	}
	return count;
}

static inline void mi_mempool_handle_page_tags(struct page *page, int order, gfp_t gfp_mask)
{
#ifdef CONFIG_KASAN_HW_TAGS
	int i;
	int nr_pages = 1 << order;

	if (!kasan_hw_tags_enabled())
		return;

	if ((gfp_mask & __GFP_ZEROTAGS) && (gfp_mask & __GFP_SKIP_KASAN)) {
		clear_bit(PG_mte_lock, &page->flags);
		clear_bit(PG_mte_tagged, &page->flags);
		for (i = 0; i < nr_pages; i++) {
			struct page *p = page + i;

			if (try_page_mte_tagging(p)) {
				mempool_mte_zero_clear_page_tags(page_address(p));
				set_page_mte_tagged(p);
			}
			page_kasan_tag_reset(p);
		}
	} else if (gfp_mask & __GFP_SKIP_KASAN) {
		clear_bit(PG_mte_lock, &page->flags);
		clear_bit(PG_mte_tagged, &page->flags);
		for (i = 0; i < nr_pages; i++)
			page_kasan_tag_reset(page + i);
	}
#endif
}

static noinline struct page *mi_dynamic_page_pool_alloc(int order,
							struct mi_dynamic_page_pool *pool,
							gfp_t gfp_mask, bool is_oom)
{
	struct page *page = NULL;

	if (current == pg_mi_mempool->refill_worker)
		return page;
	if (pool) {
		enum zone_type classzone_idx = mi_dynamic_pool_gfp_zone(pool->gfp_mask);
		enum zone_type highest_zoneidx = mi_dynamic_pool_gfp_zone(gfp_mask);

		if (highest_zoneidx >= classzone_idx) {
			page = mi_dynamic_page_pool_remove(pool);
			if (page) {
				if (is_oom)
					atomic_inc(&pool->oom_use_count);
				else
					atomic_inc(&pool->reclaim_use_count);

				mi_mempool_handle_page_tags(page, order, gfp_mask);
			}
			if (page && order && (gfp_mask & __GFP_COMP))
				prep_compound_page(page, order);

			if (pg_mi_mempool->refill_worker != NULL &&
			    mi_dynamic_page_pool_below_lowmark(pool) &&
			    !check_last_refill_time_interval() &&
			    !READ_ONCE(pg_mi_mempool->refill_worker_running)) {
				unsigned long flags;

				spin_lock_irqsave(&pg_mi_mempool->refill_wakeup_lock, flags);
				if (!READ_ONCE(pg_mi_mempool->refill_worker_running)) {
					WRITE_ONCE(pg_mi_mempool->refill_worker_running, true);
					wake_up_process(pg_mi_mempool->refill_worker);
				}
				spin_unlock_irqrestore(&pg_mi_mempool->refill_wakeup_lock, flags);
			}
		}
	}
	return page;
}

static noinline unsigned long zone_can_reclaimable_pages(struct zone *zone)
{
	unsigned long nr;

	nr = zone_page_state_snapshot(zone, NR_ZONE_INACTIVE_FILE) +
	     zone_page_state_snapshot(zone, NR_ZONE_ACTIVE_FILE);
	if (get_nr_swap_pages() > 0)
		nr += zone_page_state_snapshot(zone, NR_ZONE_INACTIVE_ANON) +
		      zone_page_state_snapshot(zone, NR_ZONE_ACTIVE_ANON);

	return nr;
}

static int check_reclaim_wmark(gfp_t gfp_mask, int order, int alloc_flags)
{
	pg_data_t *pgdat;
	int i;
	int min_pages = 0, free_pages = 0, cma_free = 0, high_free = 0, sfree = 0;
	int threshold1, threshold2, res;
	long dr_thresh;

	if (current->flags & PF_KTHREAD)
		return 0;
	if (fatal_signal_pending(current))
		return 0;

	pgdat = NODE_DATA(numa_node_id());
	for (i = 0; i <= ZONE_NORMAL; i++) {
		struct zone *zone = &pgdat->node_zones[i];

		if (!managed_zone(zone))
			continue;
		if (!zone_can_reclaimable_pages(zone))
			continue;
		min_pages += min_wmark_pages(zone);
		free_pages += zone_page_state(zone, NR_FREE_PAGES);
#ifdef CONFIG_CMA
		if (!(gfp_mask & __GFP_CMA))
			cma_free += zone_page_state(zone, NR_FREE_CMA_PAGES);
#endif
		if (!(alloc_flags & ALLOC_RESERVES))
			high_free += zone->nr_reserved_highatomic;
		if (pg_mi_mempool->config & DEBUG_LOG)
			sfree += zone_page_state_snapshot(zone, NR_FREE_PAGES);
	}

	threshold1 = pg_mi_mempool->try_to_free_pages_threshold;
	dr_thresh = pg_mi_mempool->direct_reclaim_threshold;
	if (dr_thresh == -1) {
		int min_plus = min_pages + DIRECT_RECLAIM_MIN_PLUS_PAGES;

		threshold2 = min_plus > threshold1 ? min_plus : threshold1;
	} else {
		threshold2 = dr_thresh;
	}

	if (free_pages <= threshold1)
		res = 2;
	else if (free_pages - (cma_free + high_free) <= threshold2)
		res = 1;
	else
		res = 0;

	if (pg_mi_mempool->config & DEBUG_LOG) {
		char trace_buf[256] = {0};

		snprintf(trace_buf, sizeof(trace_buf),
			 "I|%d|mi_pool: check_wmark_result:%d o:%d free:%d sfree:%d cma_free:%d high_free:%d threshold1:%d threshold2:%d",
			 task_tgid_vnr(current), res, order, free_pages, sfree,
			 cma_free, high_free, threshold1, threshold2);
		tracing_mark_write(trace_buf);
	}

	return res;
}

static int update_oom_low_mark_by_prio(struct mi_dynamic_page_pool *pool, int proc_idx)
{
	bool is_vip = metis_vip_task(current);
	int limit_percent;
	int mark;

	if (current->prio < MAX_RT_PRIO)
		limit_percent = READ_ONCE(pg_mi_mempool->reserved_memory_use_limit_percent[PRIO_RT]);
	else if (is_vip)
		limit_percent = READ_ONCE(pg_mi_mempool->reserved_memory_use_limit_percent[PRIO_VIP]);
	else
		limit_percent = READ_ONCE(pg_mi_mempool->reserved_memory_use_limit_percent[PRIO_DEFAULT]);

	mark = pool->high_mark * limit_percent / 100;
	WRITE_ONCE(pool->oom_low_mark[proc_idx], mark);

	if (pg_mi_mempool->config & DEBUG_LOG) {
		char trace_buf[256] = {0};

		snprintf(trace_buf, sizeof(trace_buf),
			 "I|%d|mi_pool: update_oom_low_mark_by_prio: %s,%d,%d,%d,%d",
			 current->pid, current->comm, current->prio, proc_idx,
			 (int)is_vip, mark);
		tracing_mark_write(trace_buf);
	}
	return mark;
}

void mi_mempool_alloc_reclaim(void *unused, gfp_t gfp_mask, int order, int alloc_flags,
			      int migratetype, struct page **page)
{
	int process_id = 0;
	int proc_idx;
	int wmark_check_result = 0;
	int dr_mark_ok = 0;
	int low_mark_suited = 0, current_mark;
	int sskey_thread = 0;
	struct mi_dynamic_page_pool *pool;

	if (*page)
		return;

	pool = order_to_pool(order);
	if (pg_mi_mempool->config & DEBUG_LOG) {
		char trace_buf[256] = {0};

		snprintf(trace_buf, sizeof(trace_buf), "I|%d|order: %d", current->pid, order);
		tracing_mark_write(trace_buf);
	}

	process_id = check_whitelist();
	if (!process_id || !pool)
		return;

	proc_idx = process_id - 1;
	wmark_check_result = check_reclaim_wmark(gfp_mask, order, alloc_flags);
	if (wmark_check_result == 2)
		dr_mark_ok = 1;
	else
		dr_mark_ok = atomic_read(&pool->count) > pool->direct_reclaim_mark;

	current_mark = update_oom_low_mark_by_prio(pool, proc_idx);

	if (pg_mi_mempool->config & DEBUG_LOG) {
		char trace_buf[256] = {0};

		snprintf(trace_buf, sizeof(trace_buf),
			 "I|%d|atomic_read(&pool->count): %d, pool->oom_low_mark[%d]: %d\n",
			 current->pid, atomic_read(&pool->count), proc_idx,
			 current_mark);
		tracing_mark_write(trace_buf);
	}

	low_mark_suited = atomic_read(&pool->count) > current_mark;
	if (!low_mark_suited && order == 0 && proc_idx == system_server_id) {
		if (strncmp(current->comm, "MiuiIntegratedM", 15) == 0 ||
		    strncmp(current->comm, "SystemPressureC", 15) == 0) {
			sskey_thread = 1;
			low_mark_suited = atomic_read(&pool->count) > system_server_key_thread_low_mark;
		}
	}

	if (dr_mark_ok && low_mark_suited)
		*page = mi_dynamic_page_pool_alloc(order, pool, gfp_mask, false);

	if (pg_mi_mempool->config & DEBUG_LOG) {
		char trace_buf[256] = {0};
		int success = (*page != NULL);

		pr_info("mi_pool: o:%d wmark_check_result:%d dr_mark_ok:%d count:%d dr_mark:%d low_mark_suited:%d sskey_thread:%d sskey_thread_mark:%d scucess:%d process_id:%d",
			order, wmark_check_result, dr_mark_ok, atomic_read(&pool->count),
			pool->direct_reclaim_mark, low_mark_suited, sskey_thread,
			system_server_key_thread_low_mark, success, process_id);
		snprintf(trace_buf, sizeof(trace_buf),
			 "I|%d|mi_pool: o:%d wmark_check_result:%d dr_mark_ok:%d count:%d dr_mark:%d low_mark_suited:%d sskey_thread:%d sskey_thread_mark:%d scucess:%d process_id %d",
			 task_tgid_vnr(current), order, wmark_check_result, dr_mark_ok,
			 atomic_read(&pool->count), pool->direct_reclaim_mark, low_mark_suited,
			 sskey_thread, system_server_key_thread_low_mark, success, process_id);
		tracing_mark_write(trace_buf);
	}

	if (pg_mi_mempool->config & NEED_PROCESS_USE_COUNT) {
		if (*page)
			atomic_inc(&pool->process_use_counts[proc_idx][PROCESS_RECLAIM_SUCCESS]);
		else
			atomic_inc(&pool->process_use_counts[proc_idx][PROCESS_RECLAIM_FAILED]);
	}
}

void mi_mempool_alloc_oom(void *unused, gfp_t gfp_mask, int order, int alloc_flags,
			  int migratetype, struct page **page)
{
	struct mi_dynamic_page_pool *pool = NULL;

	if (!(gfp_mask & __GFP_NOWARN))
		pool = order_to_pool(order);
	if (pool) {
		if (pg_mi_mempool->config & DEBUG_LOG)
			pr_info("mi_mempool alloc_oom comm=%s pid=%d order=%d gfp_mask:%#x(%pGg)",
				current->comm, current->pid, order, gfp_mask, &gfp_mask);
		*page = mi_dynamic_page_pool_alloc(order, pool, gfp_mask, true);
		if (pg_mi_mempool->config & NEED_PROCESS_USE_COUNT) {
			int process_id = check_whitelist();

			if (process_id) {
				if (*page)
					atomic_inc(&pool->process_use_counts[process_id - 1][PROCESS_OOM_SUCCESS]);
				else
					atomic_inc(&pool->process_use_counts[process_id - 1][PROCESS_OOM_FAILED]);
			}
		}
	}
	if (!(gfp_mask & __GFP_NOWARN) && !(*page) && order >= 0 && order < NR_PAGE_ORDERS)
		atomic_inc(&pg_mi_mempool->oom_use_failure_count[order]);
}

void mi_mempool_refill_check(void *unused, struct page *page, int order,
			     int migratetype, bool *bypass)
{
	if (!check_last_refill_time_interval() && pg_mi_mempool->has_lowmark_pool &&
	    !READ_ONCE(pg_mi_mempool->refill_worker_running)) {
		unsigned long flags;

		spin_lock_irqsave(&pg_mi_mempool->refill_wakeup_lock, flags);
		if (!READ_ONCE(pg_mi_mempool->refill_worker_running)) {
			pg_mi_mempool->refill_check_wakeup = true;
			WRITE_ONCE(pg_mi_mempool->refill_worker_running, true);
			wake_up_process(pg_mi_mempool->refill_worker);
		}
		spin_unlock_irqrestore(&pg_mi_mempool->refill_wakeup_lock, flags);
	}
}

void mi_mempool_free_task(void *unused, struct task_struct *p)
{
	unsigned long flags;
	struct proc_node *node;
	int i;

	if (p->pid != p->tgid)
		return;

	spin_lock_irqsave(&proc_tree_lock, flags);
	node = del_proc_node_by_pid_locked(p->pid);
	for (i = 0; i < PID_WHITELIST_LEN; i++)
		if (pid_whitelist[i] == p->pid)
			invalid_pid_whitelist[i] = true;
	spin_unlock_irqrestore(&proc_tree_lock, flags);
	if (node) {
		proc_node_free(node);
		if (pg_mi_mempool->config & DEBUG_LOG)
			pr_info("mi_mempool free_task comm=%s pid=%d", p->comm, p->pid);
	}

}

static int mi_mempool_refill_work(void *unused)
{
	int i, tmp, refill_count;
	unsigned long flags;
	struct mi_dynamic_page_pool **pools = pg_mi_mempool->pools;
	char refill_logs[300] = {0};

	for (;;) {
		int pos = 0;

		atomic_long_set(&pg_mi_mempool->last_refill_time, ktime_to_ms(ktime_get()));
		pg_mi_mempool->last_refill_count = 0;
		pg_mi_mempool->history_refill_count++;
		pg_mi_mempool->has_lowmark_pool = false;

		if (pg_mi_mempool->config & DEBUG_LOG)
			pos = scnprintf(refill_logs, sizeof(refill_logs),
					"I|%d|mi_pool: refill ", task_tgid_vnr(current));

		for (i = 0; i < NUM_ORDERS; i++) {
			refill_count = 0;
			if (!pools[i]->first_filled ||
			    mi_dynamic_page_pool_below_lowmark(pools[i])) {
				tmp = mi_dynamic_page_pool_refill(pools[i]) << pools[i]->order;
				if (!pools[i]->first_filled) {
					if (mi_dynamic_page_pool_below_highmark(pools[i])) {
						pg_mi_mempool->has_lowmark_pool = true;
						pools[i]->first_fill_retries++;
						if (pools[i]->first_fill_retries >=
						    MI_DYNAMIC_POOL_MAX_FIRST_REFILL_RETRIES)
							pools[i]->first_filled = true;
					} else {
						pools[i]->first_filled = true;
					}
				} else if (mi_dynamic_page_pool_below_lowmark(pools[i])) {
					pg_mi_mempool->has_lowmark_pool = true;
				}
				pg_mi_mempool->last_refill_count += tmp;
				refill_count += tmp;
			}
			if ((pg_mi_mempool->config & DEBUG_LOG) && pos < sizeof(refill_logs))
				pos += scnprintf(refill_logs + pos, sizeof(refill_logs) - pos,
						 "order-%d:%d ", pools[i]->order, refill_count);
		}
		if (pg_mi_mempool->config & DEBUG_LOG) {
			pos += scnprintf(refill_logs + pos, sizeof(refill_logs) - pos,
					 " cost_ms=%lld wakeup=%d",
					 ktime_to_ms(ktime_get()) -
					 atomic_long_read(&pg_mi_mempool->last_refill_time),
					 pg_mi_mempool->refill_check_wakeup);
			refill_logs[pos < sizeof(refill_logs) ? pos : sizeof(refill_logs) - 1] = '\0';
			tracing_mark_write(refill_logs);
		}

		pg_mi_mempool->refill_check_wakeup = false;
		set_current_state(TASK_INTERRUPTIBLE);
		if (unlikely(kthread_should_stop())) {
			set_current_state(TASK_RUNNING);
			break;
		}

		spin_lock_irqsave(&pg_mi_mempool->refill_wakeup_lock, flags);
		WRITE_ONCE(pg_mi_mempool->refill_worker_running, false);
		spin_unlock_irqrestore(&pg_mi_mempool->refill_wakeup_lock, flags);

		schedule();
		set_current_state(TASK_RUNNING);
	}
	return 0;
}

static struct mi_dynamic_page_pool *mi_dynamic_page_pool_create(gfp_t gfp_mask, int order,
								int high_mb, int dr_mb)
{
	int i, j;
	struct mi_dynamic_page_pool *pool = kmalloc(sizeof(*pool), GFP_KERNEL);

	if (!pool)
		return NULL;
	pool->gfp_mask = gfp_mask;
	pool->order = order;
	pool->last_check_watermark_time = 0UL;
	INIT_LIST_HEAD(&pool->list);
	spin_lock_init(&pool->lock);
	atomic_set(&pool->count, 0);
	atomic_set(&pool->reclaim_use_count, 0);
	atomic_set(&pool->oom_use_count, 0);
	for (i = 0; i < TOTAL_WHITELIST_LEN; i++)
		for (j = 0; j < NR_PROCESS_COUNT_STATE; j++)
			atomic_set(&pool->process_use_counts[i][j], 0);
	pool->high_mark = (high_mb * BYTES_PER_MB / PAGE_SIZE) >> order;
	pool->low_mark = pool->high_mark * MI_DYNAMIC_POOL_LOW_MARK_PERCENT / 100;
	pool->direct_reclaim_mark = (dr_mb * BYTES_PER_MB / PAGE_SIZE) >> order;
	pool->first_filled = false;
	pool->first_fill_retries = 0;
	return pool;
}

static void mi_dynamic_page_pool_destory(struct mi_dynamic_page_pool *pool)
{
	struct page *page;

	while ((page = mi_dynamic_page_pool_remove(pool)))
		__free_pages(page, pool->order);
	kfree(pool);
}

static void init_mi_dynamic_page_pools_oom_low_mark_policy(struct mi_dynamic_page_pool **pools)
{
	int i, j;
	struct mi_dynamic_page_pool *pool;

	for (i = 0; i < NUM_ORDERS; i++) {
		pool = pools[i];
		if (pool->order == 0)
			system_server_key_thread_low_mark =
				pool->high_mark * MI_DYNAMIC_POOL_SS_KEY_THREAD_PERCENT / 100;
		for (j = 0; j < TOTAL_WHITELIST_LEN; j++)
			pool->oom_low_mark[j] =
				pool->high_mark * MI_DYNAMIC_POOL_OOM_DEFAULT_LOW_PERCENT / 100;
	}

	for (i = 0; i < ARRAY_SIZE(oom_low_mark_policys); i++) {
		int pool_id = order_map[oom_low_mark_policys[i].order];
		int process_id = oom_low_mark_policys[i].process_id;
		int pct = oom_low_mark_policys[i].oom_low_mark_percent;
		int oom_low_mark = pools[pool_id]->high_mark * pct / 100;

		if (process_id == -1)
			for (j = 0; j < TOTAL_WHITELIST_LEN; j++)
				pools[pool_id]->oom_low_mark[j] = oom_low_mark;
		else
			pools[pool_id]->oom_low_mark[process_id] = oom_low_mark;
	}
}

static int mi_dynamic_page_pools_create(void)
{
	int i;

	pg_mi_mempool->pools = kzalloc(sizeof(struct mi_dynamic_page_pool *) * NUM_ORDERS,
				       GFP_KERNEL);
	if (!pg_mi_mempool->pools)
		return -1;
	for (i = 0; i < NR_PAGE_ORDERS; i++)
		order_map[i] = -1;
	for (i = 0; i < NUM_ORDERS; i++) {
		pg_mi_mempool->pools[i] = mi_dynamic_page_pool_create(order_flags[i],
								      orders[i],
								      high_mark_mb[i],
								      direct_reclaim_mark_mb[i]);
		order_map[orders[i]] = i;
		if (!pg_mi_mempool->pools[i])
			goto out_free;
	}
	for (i = 0; i < NUM_LIMITED_ORDER; i++) {
		int pool_id = order_map[refill_limited_order[i]];

		if (pool_id != -1)
			pg_mi_mempool->pools[pool_id]->low_mark = -1;
	}
	init_mi_dynamic_page_pools_oom_low_mark_policy(pg_mi_mempool->pools);
	return 0;

out_free:
	if (pg_mi_mempool->pools) {
		for (i = 0; i < NUM_ORDERS; i++) {
			if (pg_mi_mempool->pools[i])
				mi_dynamic_page_pool_destory(pg_mi_mempool->pools[i]);
		}
		kfree(pg_mi_mempool->pools);
	}
	return -1;
}

static noinline void mi_dynamic_page_pools_destory(void)
{
	int i;

	for (i = 0; i < NUM_ORDERS; i++)
		mi_dynamic_page_pool_destory(pg_mi_mempool->pools[i]);
	kfree(pg_mi_mempool->pools);
	pg_mi_mempool->pools = NULL;
}

ssize_t process_use_count_show(struct kobject *kobj, struct kobj_attribute *attr, char *buf)
{
	int process_id, pool_id;
	int ret = 0;
	struct mi_dynamic_page_pool *pool;

	for (process_id = 0; process_id < TOTAL_WHITELIST_LEN; process_id++) {
		if (process_id < COMM_WHITELIST_LEN) {
			ret += sysfs_emit_at(buf, ret, "comm:%s\n",
					comm_whitelist[process_id]);
		} else {
			int pid_idx = process_id - COMM_WHITELIST_LEN;

			if (invalid_pid_whitelist[pid_idx])
				continue;
			ret += sysfs_emit_at(buf, ret, "comm:pid-%d\n",
					pid_whitelist[pid_idx]);
		}
		for (pool_id = 0; pool_id < NUM_ORDERS; pool_id++) {
			pool = pg_mi_mempool->pools[pool_id];
			ret += sysfs_emit_at(buf, ret, "order-%d:%d %d %d %d %d\n",
					pool->order,
					atomic_read(&pool->process_use_counts[process_id][PROCESS_RECLAIM_SUCCESS]),
					atomic_read(&pool->process_use_counts[process_id][PROCESS_RECLAIM_FAILED]),
					atomic_read(&pool->process_use_counts[process_id][PROCESS_OOM_SUCCESS]),
					atomic_read(&pool->process_use_counts[process_id][PROCESS_OOM_FAILED]),
					READ_ONCE(pool->oom_low_mark[process_id]));
		}
	}
	return ret;
}

ssize_t pids_show(struct kobject *kobj, struct kobj_attribute *attr, char *buf)
{
	int i, ret = 0;

	for (i = 0; i < PID_WHITELIST_LEN; i++)
		ret += sysfs_emit_at(buf, ret, "%d-%d ",
				pid_whitelist[i], invalid_pid_whitelist[i]);
	ret += sysfs_emit_at(buf, ret, "\n");
	return ret;
}

ssize_t pids_store(struct kobject *kobj, struct kobj_attribute *attr,
		   const char *buf, size_t count)
{
	int pid = 0, i, ret;
	bool remove = (buf[0] == '-');
	unsigned long flags;
	int slot = -1;

	ret = kstrtoint(remove ? buf + 1 : buf, 0, &pid);
	if (ret < 0)
		return -EINVAL;
	if (pid <= 0) {
		pr_info("mi_mempool pid OVF! pid:%d\n", pid);
		return count;
	}

	spin_lock_irqsave(&proc_tree_lock, flags);
	for (i = 0; i < PID_WHITELIST_LEN; i++) {
		if (invalid_pid_whitelist[i]) {
			if (slot < 0)
				slot = i;
		} else if (pid_whitelist[i] == pid) {
			if (remove)
				invalid_pid_whitelist[i] = true;
			goto out;
		}
	}
	if (!remove && slot >= 0) {
		pid_whitelist[slot] = pid;
		invalid_pid_whitelist[slot] = false;
	}
out:
	spin_unlock_irqrestore(&proc_tree_lock, flags);
	return count;
}

ssize_t direct_reclaim_threshold_mb_show(struct kobject *kobj, struct kobj_attribute *attr,
					 char *buf)
{
	pg_data_t *pgdat = NODE_DATA(numa_node_id());
	int i, ret = 0;
	int min_pages = 0, low_pages = 0, high_pages = 0;
	unsigned long ttfp_mb = pg_mi_mempool->try_to_free_pages_threshold * PAGE_SIZE / BYTES_PER_MB;
	int dr_mb = pg_mi_mempool->direct_reclaim_threshold < 0 ? -1 :
		(int)(pg_mi_mempool->direct_reclaim_threshold * PAGE_SIZE / BYTES_PER_MB);

	for (i = 0; i <= ZONE_NORMAL; i++) {
		struct zone *zone = &pgdat->node_zones[i];

		if (!managed_zone(zone))
			continue;
		if (!zone_can_reclaimable_pages(zone))
			continue;
		min_pages += min_wmark_pages(zone);
		low_pages += low_wmark_pages(zone);
		high_pages += high_wmark_pages(zone);
	}

	ret += sysfs_emit_at(buf, ret,
			"# echo format: echo 'id threshold_mb' > direct_reclaim_threshold_mb\n");
	ret += sysfs_emit_at(buf, ret,
			"# id = 0, modify try_to_free_pages_threshold, id = 1, modify direct_reclaim_threshold\n");
	ret += sysfs_emit_at(buf, ret,
			"# if try_to_free_pages_threshold == -1, then use max(try_to_free_pages_threshold, min_plus_10mb)\n");
	ret += sysfs_emit_at(buf, ret,
			"try_to_free_pages_threshold:%dmb\n", (int)ttfp_mb);
	ret += sysfs_emit_at(buf, ret,
			"direct_reclaim_threshold:%dmb\n", dr_mb);
	ret += sysfs_emit_at(buf, ret,
			"min:%dmb, low:%dmb, high:%dmb, min_plus_10mb:%dmb\n",
			min_pages >> 8, low_pages >> 8, high_pages >> 8,
			(int)((min_pages + (10 * BYTES_PER_MB / PAGE_SIZE)) >> 8));
	return ret;
}

ssize_t direct_reclaim_threshold_mb_store(struct kobject *kobj, struct kobj_attribute *attr,
					  const char *buf, size_t count)
{
	int id = 0, val = 0;

	if (sscanf(buf, "%d %d", &id, &val) != 2)
		return -EINVAL;

	if (id == 0) {
		if (val < 0)
			return -EINVAL;
		pg_mi_mempool->try_to_free_pages_threshold = ((long)val * BYTES_PER_MB) / PAGE_SIZE;
	} else if (id == 1) {
		if (val < -1)
			return -EINVAL;
		if (val >= 0 &&
		    (unsigned long)val < (pg_mi_mempool->try_to_free_pages_threshold * PAGE_SIZE / BYTES_PER_MB))
			return -EINVAL;
		pg_mi_mempool->direct_reclaim_threshold =
			(val == -1) ? -1L : (((long)val * BYTES_PER_MB) / PAGE_SIZE);
	}
	return count;
}

ssize_t reserved_memory_use_limit_percent_show(struct kobject *kobj, struct kobj_attribute *attr,
					       char *buf)
{
	int i, ret = 0;

	for (i = 0; i < NR_PRIO_LEVELS; i++) {
		ret += scnprintf(buf + ret, PAGE_SIZE - ret, "%d\n",
				 pg_mi_mempool->reserved_memory_use_limit_percent[i]);
		if (ret >= PAGE_SIZE - 32)
			break;
	}
	return ret;
}

ssize_t reserved_memory_use_limit_percent_store(struct kobject *kobj, struct kobj_attribute *attr,
						const char *buf, size_t count)
{
	int v[NR_PRIO_LEVELS] = {0};

	if (sscanf(buf, "%d %d %d", &v[0], &v[1], &v[2]) != 3) {
		pr_info("usage: total three levels, DEFAULT VIP RT");
		return -EINVAL;
	}
	if (v[0] < 0 || v[0] > 100 || v[1] < 0 || v[1] > 100 ||
	    v[2] < 0 || v[2] > 100)
		return -EINVAL;
	WRITE_ONCE(pg_mi_mempool->reserved_memory_use_limit_percent[0], v[0]);
	WRITE_ONCE(pg_mi_mempool->reserved_memory_use_limit_percent[1], v[1]);
	WRITE_ONCE(pg_mi_mempool->reserved_memory_use_limit_percent[2], v[2]);
	return count;
}

ssize_t config_show(struct kobject *kobj, struct kobj_attribute *attr, char *buf)
{
	return sprintf(buf, "%d\n", pg_mi_mempool->config);
}

ssize_t config_store(struct kobject *kobj, struct kobj_attribute *attr,
		     const char *buf, size_t count)
{
	int val, ret;

	ret = kstrtoint(buf, 0, &val);
	if (ret < 0)
		return -EINVAL;
	pg_mi_mempool->config = val;
	return count;
}

ssize_t general_stat_info_show(struct kobject *kobj, struct kobj_attribute *attr, char *buf)
{
	int ret = 0, pool_id = 0, order = 0, total_oom_count = 0;

	ret += sysfs_emit_at(buf, ret, "total_page_num: %d\n",
			atomic_read(&pg_mi_mempool->total_page_num));
	ret += sysfs_emit_at(buf, ret, "last_refill: %lu %d %d\n",
			atomic_long_read(&pg_mi_mempool->last_refill_time),
			pg_mi_mempool->last_refill_count, pg_mi_mempool->history_refill_count);
	for (; pool_id < NUM_ORDERS; pool_id++) {
		struct mi_dynamic_page_pool *pool = pg_mi_mempool->pools[pool_id];

		ret += sysfs_emit_at(buf, ret, "order-%d: %d %d %d %d %d %d\n",
				pool->order,
				atomic_read(&pool->count),
				atomic_read(&pool->reclaim_use_count),
				atomic_read(&pool->oom_use_count),
				pool->low_mark,
				pool->direct_reclaim_mark,
				pool->high_mark);
	}
	ret += sysfs_emit_at(buf, ret, "rb_tree: %d %d %d\n",
			atomic_read(&pg_mi_mempool->whitelist_check_num),
			pg_mi_mempool->proc_tree_size,
			atomic_read(&pg_mi_mempool->proc_node_alloc_failure));

	for (; order < NR_PAGE_ORDERS; order++) {
		int tmp = atomic_read(&pg_mi_mempool->oom_use_failure_count[order]);

		total_oom_count += tmp;
		if (!order)
			ret += sysfs_emit_at(buf, ret, "oom_use_failure_count: %d:%d",
					order, tmp);
		else
			ret += sysfs_emit_at(buf, ret, " %d:%d", order, tmp);
	}
	ret += sysfs_emit_at(buf, ret, " %d\n", total_oom_count);
	ret += sysfs_emit_at(buf, ret, "system_server: %d %d\n",
			system_server_id, system_server_key_thread_low_mark);
	return ret;
}

static MI_MEMPOOL_ATTR_RO(process_use_count);
static MI_MEMPOOL_ATTR_RO(general_stat_info);
static MI_MEMPOOL_ATTR_RW(config);
static MI_MEMPOOL_ATTR_RW(direct_reclaim_threshold_mb);
static MI_MEMPOOL_ATTR_RW(pids);
static MI_MEMPOOL_ATTR_RW(reserved_memory_use_limit_percent);

static struct attribute *attrs[] = {
	&kobj_attr_process_use_count.attr,
	&kobj_attr_general_stat_info.attr,
	&kobj_attr_config.attr,
	&kobj_attr_direct_reclaim_threshold_mb.attr,
	&kobj_attr_pids.attr,
	&kobj_attr_reserved_memory_use_limit_percent.attr,
	NULL
};

static struct kobject *mi_mempool_sysfs_create(void)
{
	int err;
	struct kobject *kobj = kobject_create_and_add("mi_mempool", kernel_kobj);

	if (!kobj) {
		pr_err("failed to create mi_mempool node.\n");
		return NULL;
	}
	err = sysfs_create_files(kobj, (const struct attribute **)attrs);
	if (err) {
		pr_err("failed to create mi_mempool attrs.\n");
		kobject_put(kobj);
		return NULL;
	}
	return kobj;
}

static void mi_mempool_sysfs_destory(void)
{
	if (pg_mi_mempool->kobj) {
		kobject_put(pg_mi_mempool->kobj);
		pg_mi_mempool->kobj = NULL;
	}
}

static inline void whitelist_init(void)
{
	int i;

	for (i = 0; comm_whitelist[i]; i++) {
		comm_whitelist_sizes[i] = strlen(comm_whitelist[i]);
		if (strncmp(comm_whitelist[i], "system_server", comm_whitelist_sizes[i]) == 0)
			system_server_id = i;
	}
	for (i = 0; i < PID_WHITELIST_LEN; i++)
		invalid_pid_whitelist[i] = true;
}

static int vendor_hook_register(void)
{
	int ret;

	ret = register_trace_android_vh_alloc_pages_reclaim_bypass(mi_mempool_alloc_reclaim, NULL);
	if (ret) {
		pr_err("Failed to register alloc_pages_reclaim_bypass hook.\n");
		return ret;
	}

	ret = register_trace_android_vh_alloc_pages_failure_bypass(mi_mempool_alloc_oom, NULL);
	if (ret) {
		unregister_trace_android_vh_alloc_pages_reclaim_bypass(mi_mempool_alloc_reclaim, NULL);
		pr_err("Failed to register alloc_pages_failure_bypass hook.\n");
		return ret;
	}

	ret = register_trace_android_vh_free_unref_page_bypass(mi_mempool_refill_check, NULL);
	if (ret) {
		unregister_trace_android_vh_alloc_pages_reclaim_bypass(mi_mempool_alloc_reclaim, NULL);
		unregister_trace_android_vh_alloc_pages_failure_bypass(mi_mempool_alloc_oom, NULL);
		pr_err("Failed to register mmput hook.\n");
		return ret;
	}

	ret = register_trace_android_vh_free_task(mi_mempool_free_task, NULL);
	if (ret) {
		unregister_trace_android_vh_free_unref_page_bypass(mi_mempool_refill_check, NULL);
		unregister_trace_android_vh_alloc_pages_failure_bypass(mi_mempool_alloc_oom, NULL);
		unregister_trace_android_vh_alloc_pages_reclaim_bypass(mi_mempool_alloc_reclaim, NULL);
		pr_err("Failed to register free_task hook.\n");
		return ret;
	}

	return 0;
}

static int vendor_hook_unregister(void)
{
	unregister_trace_android_vh_alloc_pages_reclaim_bypass(mi_mempool_alloc_reclaim, NULL);
	unregister_trace_android_vh_alloc_pages_failure_bypass(mi_mempool_alloc_oom, NULL);
	unregister_trace_android_vh_free_unref_page_bypass(mi_mempool_refill_check, NULL);
	unregister_trace_android_vh_free_task(mi_mempool_free_task, NULL);
	return 0;
}

int __init mi_mempool_init(void)
{
	int ret = -ENOMEM;
	int i = 0;
	struct sysinfo si = {0};

	pg_mi_mempool = &g_mi_mempool;
	si_meminfo(&si);
	if (si.totalram > (8UL << (30 - PAGE_SHIFT)))
		high_mark_mb[0] = 90;

	atomic_set(&pg_mi_mempool->total_page_num, 0);
	pg_mi_mempool->history_refill_count = 0;
	pg_mi_mempool->has_lowmark_pool = false;
	pg_mi_mempool->refill_check_wakeup = false;
	pg_mi_mempool->config = 0;
	WRITE_ONCE(pg_mi_mempool->refill_worker_running, true);
	spin_lock_init(&pg_mi_mempool->refill_wakeup_lock);
	atomic_set(&pg_mi_mempool->whitelist_check_num, 0);
	for (i = 0; i < NR_PAGE_ORDERS; i++)
		atomic_set(&pg_mi_mempool->oom_use_failure_count[i], 0);

	atomic_set(&pg_mi_mempool->proc_node_alloc_failure, 0);
	pg_mi_mempool->proc_tree_size = 0;
	pg_mi_mempool->reserved_memory_use_limit_percent[PRIO_DEFAULT] = 50;
	pg_mi_mempool->reserved_memory_use_limit_percent[PRIO_VIP] = 20;
	pg_mi_mempool->reserved_memory_use_limit_percent[PRIO_RT] = 5;

	whitelist_init();
	pg_mi_mempool->try_to_free_pages_threshold =
		BYTES_PER_MB * MI_DYNAMIC_POOL_DEFAULT_DIRECT_RECLAIM_THRESHOLD_MB / PAGE_SIZE;
	pg_mi_mempool->direct_reclaim_threshold = -1;

	if (mi_dynamic_page_pools_create())
		return -ENOMEM;

	if (!proc_node_init())
		goto destroy_pools;

	pg_mi_mempool->refill_worker = kthread_run(mi_mempool_refill_work, NULL, "mi_mempool");
	if (IS_ERR(pg_mi_mempool->refill_worker)) {
		ret = PTR_ERR(pg_mi_mempool->refill_worker);
		goto free_nodes;
	}

	pg_mi_mempool->kobj = mi_mempool_sysfs_create();
	if (!pg_mi_mempool->kobj)
		goto stop_worker;

	ret = vendor_hook_register();
	if (ret) {
		/* Registration unwinds partial hooks, but callbacks may be in flight. */
		tracepoint_synchronize_unregister();
		mi_mempool_sysfs_destory();
		goto stop_worker;
	}

	pr_info("mi_mempool init ok\n");
	return 0;

stop_worker:
	kthread_stop(pg_mi_mempool->refill_worker);
free_nodes:
	free_all_proc_nodes_and_caches();
destroy_pools:
	mi_dynamic_page_pools_destory();
	return ret;
}

void __exit mi_mempool_exit(void)
{
	vendor_hook_unregister();
	tracepoint_synchronize_unregister();
	mi_mempool_sysfs_destory();
	kthread_stop(pg_mi_mempool->refill_worker);
	free_all_proc_nodes_and_caches();
	mi_dynamic_page_pools_destory();
}

module_init(mi_mempool_init);
module_exit(mi_mempool_exit);
MODULE_LICENSE("GPL");
MODULE_AUTHOR("zhouwenhao");
MODULE_DESCRIPTION("A moudle to preserve some pages for some core apps"
		   " or memory allocation failures.");
