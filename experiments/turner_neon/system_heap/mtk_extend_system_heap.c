// SPDX-License-Identifier: GPL-2.0
/*
 * Xiaomi DMA-BUF System Heap Reserve Pool (MTK adaptation)
 * Donor: MiCode/Xiaomi_Kernel_OpenSource@bixi-v-oss / warsaw-w-oss
 *        drivers/dma-buf/heaps/qcom_extend_system_heap.c
 */
#include <linux/kernel.h>
#include <linux/dma-buf.h>
#include <linux/dma-mapping.h>
#include <linux/dma-heap.h>
#include <linux/err.h>
#include <linux/highmem.h>
#include <linux/mm.h>
#include <linux/module.h>
#include <linux/sysfs.h>
#include <linux/kobject.h>
#include <linux/scatterlist.h>
#include <linux/slab.h>
#include <linux/pid.h>
#include <linux/pid_namespace.h>
#include <linux/vmalloc.h>
#include <linux/kthread.h>
#include <linux/jiffies.h>
#include <linux/sched/signal.h>
#include <linux/sched/task.h>
#include <uapi/linux/sched/types.h>
#include <trace/hooks/sched.h>
#include "mm/internal.h"
#include "mtk_page_pool.h"

#define DYNAMIC_POOL_LOW_MARK_PERCENT 40UL
#define DYNAMIC_POOL_REFILL_DEFER_WINDOW_MS 10
#define DYNAMIC_POOL_KTHREAD_NICE_VAL 10
#define NATIVE_ADJ (-1000)

#define RESERVE_POOL_ATTR(_name, _mode, _show, _store) \
	struct kobj_attribute kobj_attr_##_name \
		= __ATTR(_name, _mode, _show, _store)

enum log_out {
	HIGH_ORDER_SYSTEM_ALLOC = 1,
	RESERVE_POOL = 2,
	RESERVE_POOL_START = 4,
	ALL_CALLER = 8,
	ALL_ORDER_SYSTEM_ALLOC = 16,
	BACK_TO_RESERVE_POOL = 32,
	CLOSE_RESERVE_POOL = 64,
	POOL_LOCK = 128,
};

enum pool_type {
	RESERVE_PROVIDER = 0,
	ALLOCATOR,
	COMPOSER,
	POOL_PROCESS_NUMBER,
};

enum mem_type {
	EIGHT_MEM = 0,
	TWELVE_MEM,
	MEM_TYPE_MAX,
};

enum scene_type {
	CAMERA_FG = 1,
	CAMERA_BG,
};

enum reserve_pool_config {
	ORDER_EIGHT,
	ORDER_FOUR,
	ORDER_ZERO,
	POOL_SERVICE_TIME,
	SLOWPATH_TIME,
	POOL_CONFIG_TYPE_MAX,
};

enum config_show_idx {
	SOURCE_POOL_FREE_ORDER = 0,
	RESERVE_POOL_USED_ORDER,
	RESERVE_POOL_FREE_ORDER,
	RESERVE_POOL_RESERVE_ORDER,
	RESERVE_POOL_REFILL_COUNT,
	RESERVE_POOL_REFILL_AMOUNT,
	RESERVE_POOL_REFILL_LAST_AMOUNT,
	CONFIG_SHOW_MAX,
};

struct reserve_extend reserve_extend_info;
EXPORT_SYMBOL_GPL(reserve_extend_info);

bool reserve_pool_enable;
EXPORT_SYMBOL_GPL(reserve_pool_enable);

struct mtk_dmabuf_page_pool *system_reserve_pools[NUM_ORDERS];
EXPORT_SYMBOL_GPL(system_reserve_pools);

static const char * const config_show_name[CONFIG_SHOW_MAX] = {
	"source_pool_free_order",
	"reserve_pool_used_order",
	"reserve_pool_free_order",
	"reserve_pool_reserve_order",
	"reserve_pool_refill_count",
	"reserve_pool_refill_acount",
	"reserve_pool_refill_last_amount",
};

static struct mtk_dmabuf_page_pool **config_show_pool[CONFIG_SHOW_MAX];
static atomic_t *config_show_val[CONFIG_SHOW_MAX];
static int pool_pid[POOL_PROCESS_NUMBER];
static int pool_pid_usable_index;
static u8 g_mem_type_index = EIGHT_MEM;

static const int g_reserve_config[MEM_TYPE_MAX][POOL_CONFIG_TYPE_MAX] = {
	{15, 3200, 38400, 100, 1000},
	{15, 3200, 76800, 100, 1000},
};

static const int g_camera_reserve_config[MEM_TYPE_MAX][POOL_CONFIG_TYPE_MAX] = {
	{15, 3200, 51200, 100, 500},
	{15, 3200, 76800, 100, 500},
};

static inline int order_to_index(unsigned int order)
{
	int i;

	for (i = 0; i < NUM_ORDERS; i++) {
		if (orders[i] == order)
			return i;
	}

	return NUM_ORDERS - 1;
}

static inline int get_pool_total_count(struct mtk_dmabuf_page_pool *pool)
{
	int count;

	spin_lock(&pool->lock);
	count = pool->count[POOL_LOWPAGE] + pool->count[POOL_HIGHPAGE];
	spin_unlock(&pool->lock);

	return count;
}

static int get_reserve_pool_fillmark(struct mtk_dmabuf_page_pool *pool)
{
	return atomic_read(&reserve_extend_info.reserve_order[order_to_index(pool->order)]);
}

static bool reserve_pool_fillmark_reached(struct mtk_dmabuf_page_pool *pool)
{
	return get_pool_total_count(pool) >= get_reserve_pool_fillmark(pool);
}

static int get_reserve_pool_lowmark(struct mtk_dmabuf_page_pool *pool)
{
	return (atomic_read(&reserve_extend_info.reserve_order[order_to_index(pool->order)]) *
		DYNAMIC_POOL_LOW_MARK_PERCENT) / 100;
}

static bool reserve_pool_count_below_lowmark(struct mtk_dmabuf_page_pool *pool)
{
	return get_pool_total_count(pool) < get_reserve_pool_lowmark(pool);
}

static bool __reserve_pool_zone_watermark_ok(struct zone *z, unsigned int order,
					     unsigned long mark, int highest_zoneidx,
					     long free_pages)
{
	long min = mark;
	int o;
	long unusable_free;

	free_pages -= (1 << order) - 1;
	unusable_free = ((1 << order) - 1) + z->nr_reserved_highatomic;
#ifdef CONFIG_CMA
	unusable_free += zone_page_state(z, NR_FREE_CMA_PAGES);
#endif
	free_pages -= unusable_free;

	if (free_pages <= min + z->lowmem_reserve[highest_zoneidx])
		return false;

	if (!order)
		return true;

	for (o = order; o < MAX_ORDER; o++) {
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

static bool reserve_pool_zone_watermark_ok_safe(struct zone *z, unsigned int order,
						unsigned long mark, int highest_zoneidx)
{
	long free_pages = zone_page_state(z, NR_FREE_PAGES);

	if (z->percpu_drift_mark && free_pages < z->percpu_drift_mark)
		free_pages = zone_page_state_snapshot(z, NR_FREE_PAGES);

	return __reserve_pool_zone_watermark_ok(z, order, mark, highest_zoneidx, free_pages);
}

static inline enum zone_type reserve_pool_gfp_zone(gfp_t flags)
{
	enum zone_type z;
	int bit = (__force int)(flags & GFP_ZONEMASK);

	z = (GFP_ZONE_TABLE >> (bit * GFP_ZONES_SHIFT)) &
	    ((1 << GFP_ZONES_SHIFT) - 1);
	return z;
}

static bool reserve_pool_refill_ok(struct mtk_dmabuf_page_pool *pool)
{
	int i, mark;
	enum zone_type classzone_idx = reserve_pool_gfp_zone(pool->gfp_mask);
	s64 delta;

	delta = ktime_ms_delta(ktime_get(), pool->last_low_watermark_ktime);
	if (delta < DYNAMIC_POOL_REFILL_DEFER_WINDOW_MS)
		return false;

	for (i = classzone_idx; i >= 0; i--) {
		struct zone *zone;

		zone = &NODE_DATA(numa_node_id())->node_zones[i];
		if (!strcmp(zone->name, "DMA32"))
			continue;

		mark = high_wmark_pages(zone);
		mark += 1 << pool->order;
		if (!reserve_pool_zone_watermark_ok_safe(zone, pool->order, mark, classzone_idx)) {
			pool->last_low_watermark_ktime = ktime_get();
			return false;
		}
	}

	return true;
}

static void reserve_page_pool_refill(struct mtk_dmabuf_page_pool *pool)
{
	gfp_t gfp_refill = (pool->gfp_mask | __GFP_RECLAIM) & ~__GFP_NORETRY;
	bool refilled = false;

	if (pool->order > 0)
		return;

	while (reserve_extend_info.use_reserve_pool &&
	       !reserve_pool_fillmark_reached(pool) &&
	       reserve_pool_refill_ok(pool)) {
		struct page *page;

		if (!refilled) {
			atomic_inc(&reserve_extend_info.refill_count[order_to_index(pool->order)]);
			atomic_set(&reserve_extend_info.refill_amount_last[order_to_index(pool->order)], 0);
			refilled = true;
		}

		page = alloc_pages(gfp_refill, pool->order);
		if (!page)
			break;

		atomic_inc(&reserve_extend_info.refill_amount_last[order_to_index(pool->order)]);
		atomic_inc(&reserve_extend_info.refill_amount[order_to_index(pool->order)]);
		mtk_dmabuf_page_pool_add(pool, page);
	}
}

static int reserve_pool_refill_kthread(void *data)
{
	struct mtk_dmabuf_page_pool **pool_list = data;
	int i;

	for (;;) {
		for (i = 0; i < NUM_ORDERS; i++) {
			if (reserve_pool_count_below_lowmark(pool_list[i]))
				reserve_page_pool_refill(pool_list[i]);
			if (reserve_extend_info.debug & RESERVE_POOL) {
				pr_info("%s : pools<%d>  = POOL_LOWPAGE : %d + POOL_HIGHPAGE : %d\n",
					"reserve_pool_lowmark", pool_list[i]->order,
					pool_list[i]->count[POOL_LOWPAGE],
					pool_list[i]->count[POOL_HIGHPAGE]);
			}
		}

		set_current_state(TASK_INTERRUPTIBLE);
		if (unlikely(kthread_should_stop())) {
			set_current_state(TASK_RUNNING);
			break;
		}
		schedule();
		set_current_state(TASK_RUNNING);
	}

	return 0;
}

bool need_free_to_reserve_pool(int index)
{
	if (reserve_extend_info.use_reserve_pool &&
	    index >= 0 && index < NUM_ORDERS &&
	    system_reserve_pools[index] &&
	    !reserve_pool_fillmark_reached(system_reserve_pools[index])) {
		if (reserve_extend_info.debug & BACK_TO_RESERVE_POOL)
			pr_info("%s order[%d %d]", __func__, index,
				system_reserve_pools[index]->order);
		return true;
	}
	return false;
}
EXPORT_SYMBOL_GPL(need_free_to_reserve_pool);

static void reserve_page_pool_free(struct mtk_dmabuf_page_pool **reserve_pool)
{
	int i;

	for (i = 0; i < NUM_ORDERS; i++) {
		LIST_HEAD(pages);
		int freed = 0;
		struct page *page, *tmp = NULL;
		struct mtk_dmabuf_page_pool *pool = reserve_pool[i];

		if (!pool)
			continue;

		while (true) {
			/* remove() serializes the list and its count. */
			page = mtk_dmabuf_page_pool_remove(pool, POOL_LOWPAGE);
			if (!page)
				page = mtk_dmabuf_page_pool_remove(pool, POOL_HIGHPAGE);
			if (!page)
				break;
			list_add(&page->lru, &pages);
			freed++;
		}

		list_for_each_entry_safe(page, tmp, &pages, lru) {
			list_del(&page->lru);
			__free_pages(page, pool->order);
		}
		if (reserve_extend_info.debug & CLOSE_RESERVE_POOL)
			pr_info("reserve pool free %d order %d", freed, pool->order);
	}
}

static void reserve_config_init(const int (*p_config)[POOL_CONFIG_TYPE_MAX])
{
	int i, j;

	reserve_extend_info.use_reserve_pool_max_time =
		p_config[g_mem_type_index][POOL_SERVICE_TIME];
	reserve_extend_info.start_service_alloc_time =
		p_config[g_mem_type_index][SLOWPATH_TIME];

	for (i = NUM_ORDERS - 1, j = ORDER_ZERO; i >= 0 && j >= 0; i--, j--)
		atomic_set(&reserve_extend_info.reserve_order[i],
			   p_config[g_mem_type_index][j]);
}

static ssize_t enable_show(struct kobject *kobj,
			   struct kobj_attribute *attr, char *buf)
{
	return scnprintf(buf, PAGE_SIZE, "%u\n", reserve_extend_info.use_reserve_pool);
}

static ssize_t enable_store(struct kobject *kobj,
			    struct kobj_attribute *attr, const char *buf, size_t len)
{
	int value, ret;

	ret = kstrtoint(buf, 0, &value);
	if (ret)
		return ret;

	if (value) {
		reserve_extend_info.use_reserve_pool = true;
		reserve_pool_enable = true;
	} else {
		reserve_extend_info.use_reserve_pool = false;
		reserve_pool_enable = false;
		reserve_page_pool_free(system_reserve_pools);
	}

	return len;
}

static ssize_t debug_show(struct kobject *kobj,
			  struct kobj_attribute *attr, char *buf)
{
	return scnprintf(buf, PAGE_SIZE, "%u\n", reserve_extend_info.debug);
}

static ssize_t debug_store(struct kobject *kobj,
			   struct kobj_attribute *attr, const char *buf, size_t len)
{
	int value, ret;

	ret = kstrtoint(buf, 0, &value);
	if (ret)
		return ret;

	reserve_extend_info.debug = value;
	return len;
}

static ssize_t config_show(struct kobject *kobj,
			   struct kobj_attribute *attr, char *buf)
{
	int i, j, len = 0;

	for (i = 0; i < CONFIG_SHOW_MAX; i++) {
		char format[10] = {"%d "};

		len += snprintf(buf + len, PAGE_SIZE - len, "%s[", config_show_name[i]);
		for (j = 0; j < NUM_ORDERS; j++) {
			int val;

			if (j == NUM_ORDERS - 1)
				memcpy(format, "%d]\n", sizeof("%d]\n"));
			if (i == SOURCE_POOL_FREE_ORDER || i == RESERVE_POOL_FREE_ORDER)
				val = config_show_pool[i] && config_show_pool[i][j] ?
				      get_pool_total_count(config_show_pool[i][j]) : 0;
			else
				val = config_show_val[i] ? atomic_read(&config_show_val[i][j]) : 0;
			if (len < PAGE_SIZE - 1)
				len += snprintf(buf + len, PAGE_SIZE - len, format, val);
		}
	}

	if (len < PAGE_SIZE - 1)
		len += snprintf(buf + len, PAGE_SIZE - len,
				"reserve_slowpath[%d]\n"
				"reserve_long_slowpath[%d]\n"
				"slowpath[%d]\n"
				"pool_service_time[%d]\n"
				"pool_start_service_alloc_time[%d]\n"
				"used_reserve_pool %d\n",
				atomic_read(&reserve_extend_info.reserve_slowpath),
				atomic_read(&reserve_extend_info.reserve_long_slowpath),
				atomic_read(&reserve_extend_info.slowpath),
				reserve_extend_info.use_reserve_pool_max_time,
				reserve_extend_info.start_service_alloc_time,
				reserve_extend_info.use_reserve_pool);

	return len;
}

#define TEMP_POOL_CONFIG_TYPE_MAX 5
static ssize_t config_store(struct kobject *kobj,
			    struct kobj_attribute *attr, const char *buf, size_t len)
{
	int val[TEMP_POOL_CONFIG_TYPE_MAX];
	int i;

	if (sscanf(buf, "%d %d %d %d %d",
		   &val[0], &val[1], &val[2], &val[3], &val[4]) != TEMP_POOL_CONFIG_TYPE_MAX) {
		pr_info("usage: total five args, three reserve, one used time and one alloc time");
		return -EINVAL;
	}

	for (i = 0; i < TEMP_POOL_CONFIG_TYPE_MAX; i++)
		if (val[i] < 0)
			return -EINVAL;
	for (i = 0; i < NUM_ORDERS; i++)
		atomic_set(&reserve_extend_info.reserve_order[i], val[i]);

	reserve_extend_info.use_reserve_pool_max_time = val[3];
	reserve_extend_info.start_service_alloc_time = val[4];

	return len;
}

static ssize_t pid_show(struct kobject *kobj,
			struct kobj_attribute *attr, char *buf)
{
	return scnprintf(buf, PAGE_SIZE, "%d %d %d \n",
			 pool_pid[0], pool_pid[1], pool_pid[2]);
}

static bool update_pool_pid(int new_pid)
{
	int i;

	for (i = 0; i < POOL_PROCESS_NUMBER; i++) {
		int pid = pool_pid[i];

		rcu_read_lock();
		if (pid < 0 || !find_task_by_vpid(pid)) {
			pr_info("pid update %d -> %d", pool_pid[i], new_pid);
			pool_pid[i] = new_pid;
			rcu_read_unlock();
			break;
		}
		rcu_read_unlock();
	}

	if (i == POOL_PROCESS_NUMBER) {
		pr_info("no find index for %d", new_pid);
		return false;
	}

	return true;
}

static ssize_t pid_store(struct kobject *kobj,
			 struct kobj_attribute *attr, const char *buf, size_t len)
{
	int pid, ret;

	ret = kstrtoint(buf, 0, &pid);
	if (ret)
		return ret;

	if (pid > 0) {
		struct task_struct *task;
		int ppid;

		rcu_read_lock();
		ppid = pid_alive(current) ?
		       task_tgid_nr_ns(rcu_dereference(current->real_parent), &init_pid_ns) : 0;
		task = find_task_by_vpid(pid);
		if (!task) {
			rcu_read_unlock();
			return -ESRCH;
		}
		get_task_struct(task);
		rcu_read_unlock();

		pr_info("caller pid %d %s ppid %d", current->pid, current->comm, ppid);
		if (pool_pid_usable_index < POOL_PROCESS_NUMBER) {
			pool_pid[pool_pid_usable_index++] = pid;
			pr_info("pid %d %s %d %s %d",
				pid, task->comm,
				task->group_leader->pid, task->group_leader->comm,
				pool_pid_usable_index);
		} else {
			pr_info("pid OVF! %d %s %d",
				pid, task->group_leader->comm, pool_pid_usable_index);
			if (!update_pool_pid(pid))
				pr_info("warning pid %d %s %d %s %d",
					pid, task->comm,
					task->group_leader->pid, task->group_leader->comm,
					pool_pid_usable_index);
		}
		put_task_struct(task);
	}

	return len;
}

static ssize_t scene_show(struct kobject *kobj,
			  struct kobj_attribute *attr, char *buf)
{
	return scnprintf(buf, PAGE_SIZE, "%d\n", reserve_extend_info.scene);
}

static ssize_t scene_store(struct kobject *kobj,
			   struct kobj_attribute *attr, const char *buf, size_t len)
{
	int scene, ret;
	const int (*p_config)[POOL_CONFIG_TYPE_MAX];

	ret = kstrtoint(buf, 0, &scene);
	if (ret)
		return ret;

	if (scene == CAMERA_FG) {
		p_config = g_camera_reserve_config;
	} else if (scene == CAMERA_BG) {
		p_config = g_reserve_config;
	} else {
		pr_info("error");
		return len;
	}

	reserve_extend_info.scene = scene;
	reserve_config_init(p_config);
	return len;
}

static RESERVE_POOL_ATTR(enable, 0660, enable_show, enable_store);
static RESERVE_POOL_ATTR(debug, 0660, debug_show, debug_store);
static RESERVE_POOL_ATTR(config, 0660, config_show, config_store);
static RESERVE_POOL_ATTR(pid, 0660, pid_show, pid_store);
static RESERVE_POOL_ATTR(scene, 0660, scene_show, scene_store);

static struct attribute *reserve_pool_attrs[] = {
	&kobj_attr_enable.attr,
	&kobj_attr_debug.attr,
	&kobj_attr_config.attr,
	&kobj_attr_pid.attr,
	&kobj_attr_scene.attr,
	NULL,
};

static struct attribute_group reserve_pool_attr_group = {
	.attrs = reserve_pool_attrs,
};

static void clear_pid_from_pool_pid(void *unused1, void *unused2)
{
	int i;

	if (!reserve_extend_info.use_reserve_pool ||
	    !(current->group_leader->flags & PF_EXITING))
		return;

	for (i = 0; i < POOL_PROCESS_NUMBER; i++) {
		if (pool_pid[i] == current->group_leader->pid) {
			pr_info("pid %d from list", pool_pid[i]);
			pool_pid[i] = -1;
			break;
		}
	}
}

static void reserve_pool_sysfs_create(void)
{
	int err;
	struct kobject *kobj = kobject_create_and_add("reserve_pool", kernel_kobj);

	if (!kobj) {
		pr_err("failed to create reserve pool node.\n");
		return;
	}
	err = sysfs_create_group(kobj, &reserve_pool_attr_group);
	if (err) {
		pr_err("failed to create reserve pool attrs.\n");
		kobject_put(kobj);
	}
}

void mtk_sys_heap_reserve_pool_init(struct mtk_dmabuf_page_pool **pools)
{
	struct task_struct *refill_worker;
	struct sched_attr attr = { .sched_nice = DYNAMIC_POOL_KTHREAD_NICE_VAL };
	int i, ret;

	g_mem_type_index = HIGHER_TWELVE_MEM_TYPE ? TWELVE_MEM : EIGHT_MEM;

	for (i = 0; i < NUM_ORDERS; i++) {
		system_reserve_pools[i] = mtk_dmabuf_page_pool_create(order_flags[i], orders[i]);
		if (IS_ERR_OR_NULL(system_reserve_pools[i])) {
			int j;

			pr_err("%s: page pool creation failed for the order %u pool!\n",
			       __func__, orders[i]);
			system_reserve_pools[i] = NULL;
			for (j = 0; j < i; j++) {
				mtk_dmabuf_page_pool_destroy(system_reserve_pools[j]);
				system_reserve_pools[j] = NULL;
			}
			return;
		} else {
			pr_info("%s: order<%d> reserve page pool create success!\n",
				__func__, orders[i]);
			system_reserve_pools[i]->reserve_pool = true;
			system_reserve_pools[i]->order_index = i;
			system_reserve_pools[i]->pool_list = system_reserve_pools;
		}
	}

	reserve_extend_info.debug = 0;
	reserve_extend_info.scene = CAMERA_BG;
	reserve_config_init(g_reserve_config);

	config_show_pool[SOURCE_POOL_FREE_ORDER] = pools;
	config_show_pool[RESERVE_POOL_FREE_ORDER] = system_reserve_pools;
	config_show_val[RESERVE_POOL_USED_ORDER] = reserve_extend_info.use_order;
	config_show_val[RESERVE_POOL_RESERVE_ORDER] = reserve_extend_info.reserve_order;
	config_show_val[RESERVE_POOL_REFILL_COUNT] = reserve_extend_info.refill_count;
	config_show_val[RESERVE_POOL_REFILL_AMOUNT] = reserve_extend_info.refill_amount;
	config_show_val[RESERVE_POOL_REFILL_LAST_AMOUNT] = reserve_extend_info.refill_amount_last;

	register_trace_android_vh_mmput(clear_pid_from_pool_pid, NULL);

	reserve_extend_info.use_reserve_pool = true;
	reserve_pool_enable = true;
	reserve_pool_sysfs_create();

	refill_worker = kthread_run(reserve_pool_refill_kthread,
				    system_reserve_pools, "reserve-refill");
	if (IS_ERR(refill_worker)) {
		pr_err("%s: failed to create reserve-refill: %ld\n",
		       __func__, PTR_ERR(refill_worker));
		return;
	}

	ret = sched_setattr(refill_worker, &attr);
	if (ret) {
		pr_warn("%s: failed to set task priority for ret = %d\n", __func__, ret);
		kthread_stop(refill_worker);
		return;
	}

	for (i = 0; i < NUM_ORDERS; i++) {
		if (!IS_ERR_OR_NULL(system_reserve_pools[i]))
			system_reserve_pools[i]->refill_kthread = refill_worker;
	}
}
EXPORT_SYMBOL_GPL(mtk_sys_heap_reserve_pool_init);

static bool is_served_app(void)
{
	int j;

	get_task_struct(current);
	if (current->signal && current->signal->oom_score_adj == NATIVE_ADJ) {
		for (j = 0; j < POOL_PROCESS_NUMBER; j++) {
			if (current->group_leader->pid == pool_pid[j]) {
				put_task_struct(current);
				return true;
			}
		}
	}
	put_task_struct(current);
	return false;
}

static inline void get_pool_count(struct mtk_dmabuf_page_pool *spool,
				  struct mtk_dmabuf_page_pool *reserve_pool,
				  int *spool_high_count, int *spool_low_count,
				  int *reserve_pool_high_count, int *reserve_pool_low_count)
{
	spin_lock(&spool->lock);
	*spool_high_count = spool->count[POOL_HIGHPAGE];
	*spool_low_count = spool->count[POOL_LOWPAGE];
	spin_unlock(&spool->lock);

	spin_lock(&reserve_pool->lock);
	*reserve_pool_high_count = reserve_pool->count[POOL_HIGHPAGE];
	*reserve_pool_low_count = reserve_pool->count[POOL_LOWPAGE];
	spin_unlock(&reserve_pool->lock);
}

static inline void pr_info_normal(const char *tag, struct page *page, bool served_app,
				  struct mtk_dmabuf_page_pool *spool,
				  struct mtk_dmabuf_page_pool *reserve_pool)
{
	int sh, sl, rh, rl;

	get_pool_count(spool, reserve_pool, &sh, &sl, &rh, &rl);
	pr_info("%s: page %p %s[%s %d] order %d spool[%d %d] reserve_pool[%d %d] served_app %d",
		tag, page, current->group_leader->comm, current->comm, current->pid,
		spool->order, sh, sl, rh, rl, served_app);
}

static inline void pr_info_with_alloc_info(const char *tag, struct page *page, bool served_app,
					   struct mtk_dmabuf_page_pool *spool,
					   struct mtk_dmabuf_page_pool *reserve_pool,
					   s64 delta, gfp_t *gfp_mask)
{
	int sh, sl, rh, rl;

	get_pool_count(spool, reserve_pool, &sh, &sl, &rh, &rl);
	pr_info("%s: page %p %s[%s %d] order %d spool[%d %d] reserve_pool[%d %d] served_app %d time %lldus mode:%#x(%pGg)",
		tag, page, current->group_leader->comm, current->comm, current->pid,
		spool->order, sh, sl, rh, rl, served_app, delta, *gfp_mask, gfp_mask);
}

static inline struct page *get_page_from_reserve_pool(bool served_app,
						      struct mtk_dmabuf_page_pool *spool,
						      struct mtk_dmabuf_page_pool *reserve_pool)
{
	struct page *page = NULL;
	bool high_order = reserve_pool->order > 0;

	if (served_app) {
		u64 start = 0;

		if (!high_order)
			start = atomic64_read(&reserve_extend_info.use_reserve_pool_start);
		if (high_order || start != 0) {
			u64 delta = 0;

			if (!high_order)
				delta = ktime_to_ms(ktime_get()) - start;
			if (delta < reserve_extend_info.use_reserve_pool_max_time) {
				page = mtk_dmabuf_page_pool_fetch(reserve_pool);
				if (reserve_extend_info.debug & RESERVE_POOL)
					pr_info_normal("reserve pool", page, served_app, spool, reserve_pool);
				if (page)
					atomic_inc(&reserve_extend_info.use_order[order_to_index(reserve_pool->order)]);
			} else {
				atomic64_set(&reserve_extend_info.use_reserve_pool_start, 0);
				if (reserve_extend_info.debug & RESERVE_POOL_START)
					pr_info_normal("used reserve pool timeout", page, served_app, spool, reserve_pool);
			}
		}
	}

	return page;
}

struct page *mtk_extend_sys_heap_alloc_largest_available(struct mtk_dmabuf_page_pool **pools,
							 unsigned long size,
							 unsigned int max_order)
{
	struct page *page = NULL;
	bool served_app = is_served_app();
	int i;

	for (i = 0; i < NUM_ORDERS; i++) {
		struct mtk_dmabuf_page_pool *spool = pools[i];
		struct mtk_dmabuf_page_pool *rpool = system_reserve_pools[i];

		if (size < (PAGE_SIZE << orders[i]))
			continue;
		if (max_order < orders[i])
			continue;

		if (IS_ERR_OR_NULL(rpool)) {
			pr_err("%s: global reserve pool have NULL, order=%d\n",
			       "reserve_pool_empty", orders[i]);
			page = alloc_pages(spool->gfp_mask, spool->order);
			if (page)
				return page;
			continue;
		}

		page = mtk_dmabuf_page_pool_fetch(spool);
		if (!page && spool->order > 0) {
			page = alloc_pages(spool->gfp_mask, spool->order);
			if (reserve_extend_info.debug & HIGH_ORDER_SYSTEM_ALLOC)
				pr_info_normal("high order alloc", page, served_app, spool, rpool);
		}

		if (!page)
			page = get_page_from_reserve_pool(served_app, spool, rpool);

		if (reserve_extend_info.debug & ALL_CALLER)
			pr_info_normal("All", page, served_app, spool, rpool);

		if (!page) {
			s64 delta;
			ktime_t start_ktime = ktime_get();

			page = alloc_pages(spool->gfp_mask, spool->order);
			delta = ktime_us_delta(ktime_get(), start_ktime);
			if (served_app && delta > reserve_extend_info.start_service_alloc_time) {
				atomic64_set(&reserve_extend_info.use_reserve_pool_start,
					     ktime_to_ms(ktime_get()));
				atomic_inc(&reserve_extend_info.reserve_long_slowpath);
				if (reserve_extend_info.debug & RESERVE_POOL_START)
					pr_info_with_alloc_info("reserve-sp", page, served_app,
								spool, rpool, delta, &spool->gfp_mask);
			}
			if (reserve_extend_info.debug & ALL_ORDER_SYSTEM_ALLOC)
				pr_info_with_alloc_info("All alloc", page, served_app,
							spool, rpool, delta, &spool->gfp_mask);
			if (spool->order == 0) {
				if (served_app)
					atomic_inc(&reserve_extend_info.reserve_slowpath);
				else
					atomic_inc(&reserve_extend_info.slowpath);
			}
		}

		if (!page)
			continue;

		if (served_app && rpool->refill_kthread &&
		    reserve_extend_info.scene != CAMERA_FG &&
		    reserve_pool_count_below_lowmark(rpool)) {
			if (reserve_extend_info.debug & RESERVE_POOL)
				pr_info("reserve_pool_lowmark: current_proc-order<%d, %d> wakeupreserve_pool-1\n",
					current->pid, rpool->order);
			wake_up_process(rpool->refill_kthread);
		}

		if (spool->refill_kthread && !spool->refilling &&
		    reserve_extend_info.scene != CAMERA_FG &&
		    spool->need_refill && spool->need_refill(spool)) {
			if (reserve_extend_info.debug & RESERVE_POOL)
				pr_info("system_pool_lowmark: current_proc-order<%d, %d> wakeupsystem_pool-2\n",
					current->pid, spool->order);
			wake_up_process(spool->refill_kthread);
		}

		return page;
	}

	return NULL;
}
