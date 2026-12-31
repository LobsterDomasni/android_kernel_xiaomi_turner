// SPDX-License-Identifier: GPL-2.0
/*
 * CPQ (Classified Priority Queue) I/O scheduler
 *
 * Donors: MiCode MTK_kernel_device_modules lapis-v-oss (block/cpq/cpq.c, a46d9456)
 *         and Xiaomi_Kernel_OpenSource byron-w-oss (drivers/xiaomi/cpq/cpq.c, 3d003c15)
 * Reconstructed to match Redmi K Pad / Xiaomi Pad Mini (turner, MT6991)
 * Global17 OS4.0.3.0.XAOMIXM stock cpq.ko.
 */
#include <linux/kernel.h>
#include <linux/fs.h>
#include <linux/blkdev.h>
#include <linux/bio.h>
#include <linux/module.h>
#include <linux/slab.h>
#include <linux/init.h>
#include <linux/compiler.h>
#include <linux/rbtree.h>
#include <linux/sbitmap.h>
#include <linux/ioprio.h>
#include <linux/cgroup.h>
#include <linux/blk-cgroup.h>
#include <linux/string.h>
#include <linux/seq_file.h>
#include <linux/rcupdate.h>
#include <trace/events/block.h>

#include "elevator.h"
#include "blk.h"
#include "blk-mq.h"
#include "blk-mq-sched.h"
#include "blk-cgroup.h"

enum cpq_data_dir {
	CPQ_READ	= READ,
	CPQ_WRITE	= WRITE,
	CPQ_DIR_COUNT	= 2,
};

enum cpq_level {
	CPQ_LEVEL_VIP		= 0,
	CPQ_LEVEL_HIPRI		= 1,
	CPQ_LEVEL_DEFAULT	= 2,
	CPQ_LEVEL_LOWPRI	= 3,
	CPQ_LEVEL_LIMIT		= 4,
	CPQ_LEVEL_NR		= 5,
};

struct io_stats_per_prio {
	uint32_t inserted;
	uint32_t merged;
	uint32_t dispatched;
	atomic_t completed;
};

struct cpq_per_prio {
	struct list_head dispatch;
	struct rb_root sort_list[CPQ_DIR_COUNT];
	struct list_head fifo_list[CPQ_DIR_COUNT];
	struct io_stats_per_prio stats;
	unsigned int budget;
	unsigned int dispatched_in_round;
};

struct cpq_data {
	struct cpq_per_prio per_prio[CPQ_LEVEL_NR];

	enum cpq_data_dir last_dir;
	unsigned int batching;
	unsigned int starved;

	int fifo_batch;
	int writes_starved;
	int front_merges;
	u32 async_depth;

	unsigned long prio_aging_expire[CPQ_LEVEL_NR];
	unsigned int level_depth_pct[CPQ_LEVEL_NR];
	int cpq_log;

	spinlock_t lock;
	struct request_queue *q;
};

struct cpq_blkcg {
	struct blkcg_policy_data cpd;
	unsigned int level;
};

struct cpq_group {
	struct blkg_policy_data pd;
	unsigned int dev_level;
	unsigned int level;
};

struct cpq_name_level {
	const char *name;
	unsigned int level;
};

static const struct cpq_name_level cpq_name_level_map[] = {
	{ "vip",    CPQ_LEVEL_VIP },
	{ "hipri",  CPQ_LEVEL_HIPRI },
	{ "lowpri", CPQ_LEVEL_LOWPRI },
	{ "limit",  CPQ_LEVEL_LIMIT },
};

static const unsigned int cpq_default_budget[CPQ_LEVEL_NR] = {
	8, 4, 2, 1, 1,
};

static const unsigned int cpq_default_aging_ms[CPQ_LEVEL_NR] = {
	4, 8, 16, 32, 64,
};

static const unsigned int cpq_default_depth_pct[CPQ_LEVEL_NR] = {
	100, 100, 100, 75, 50,
};

struct blkcg_policy blkcg_policy_cpq;

noinline struct blkcg_gq *cpqg_to_blkg(struct cpq_group *cpqg)
{
	return cpqg ? pd_to_blkg(&cpqg->pd) : NULL;
}

noinline struct cpq_group *blkg_to_cpqg(struct blkcg_gq *blkg)
{
	return blkg ? container_of(blkg_to_pd(blkg, &blkcg_policy_cpq),
				   struct cpq_group, pd) : NULL;
}

static inline struct cpq_group *pd_to_cpqg(struct blkg_policy_data *pd)
{
	return pd ? blkg_to_cpqg(pd_to_blkg(pd)) : NULL;
}

static inline struct cpq_blkcg *blkcg_to_cpq(struct blkcg *blkcg)
{
	return blkcg ? container_of(blkcg_to_cpd(blkcg, &blkcg_policy_cpq),
				    struct cpq_blkcg, cpd) : NULL;
}

static inline bool cpq_is_background_task(void)
{
	struct cgroup_subsys_state *css;
	bool is_bg = true;

	rcu_read_lock();
	css = task_css(current, cpuset_cgrp_id);
	if (css && css->cgroup && css->cgroup->kn)
		is_bg = (strncmp(css->cgroup->kn->name, "background", 11) == 0);
	rcu_read_unlock();

	return is_bg;
}

static inline struct rb_root *
cpq_rb_root(struct cpq_per_prio *per_prio, struct request *rq)
{
	return &per_prio->sort_list[rq_data_dir(rq)];
}

static inline void
cpq_add_rq_rb(struct cpq_per_prio *per_prio, struct request *rq)
{
	struct rb_root *root = cpq_rb_root(per_prio, rq);

	elv_rb_add(root, rq);
}

static inline void
cpq_del_rq_rb(struct cpq_per_prio *per_prio, struct request *rq)
{
	elv_rb_del(cpq_rb_root(per_prio, rq), rq);
}

static void
cpq_remove_request(struct request_queue *q, struct cpq_per_prio *per_prio,
		   struct request *rq)
{
	list_del_init(&rq->queuelist);

	if (!RB_EMPTY_NODE(&rq->rb_node))
		cpq_del_rq_rb(per_prio, rq);

	elv_rqhash_del(q, rq);
	if (q->last_merge == rq)
		q->last_merge = NULL;
}

static void cpq_request_merged(struct request_queue *q, struct request *req,
			       enum elv_merge type)
{
	struct cpq_data *cd = q->elevator->elevator_data;
	unsigned int level = (unsigned long)req->elv.priv[1];
	struct cpq_per_prio *per_prio;

	BUG_ON(level >= CPQ_LEVEL_NR);
	if (type == ELEVATOR_FRONT_MERGE) {
		per_prio = &cd->per_prio[level];
		cpq_del_rq_rb(per_prio, req);
		cpq_add_rq_rb(per_prio, req);
	}
}

static void cpq_merged_requests(struct request_queue *q, struct request *req,
				struct request *next)
{
	struct cpq_data *cd = q->elevator->elevator_data;
	unsigned int next_level = (unsigned long)next->elv.priv[1];
	struct cpq_per_prio *per_prio;

	BUG_ON(next_level >= CPQ_LEVEL_NR);
	per_prio = &cd->per_prio[next_level];
	per_prio->stats.merged++;

	if (req->elv.priv[1] == next->elv.priv[1] &&
	    !list_empty(&req->queuelist) && !list_empty(&next->queuelist)) {
		if (time_before((unsigned long)next->fifo_time,
				(unsigned long)req->fifo_time)) {
			list_move(&req->queuelist, &next->queuelist);
			req->fifo_time = next->fifo_time;
		}
	}

	cpq_remove_request(q, per_prio, next);
}

static struct request *
cpq_fifo_request(struct cpq_per_prio *per_prio, enum cpq_data_dir data_dir)
{
	if (list_empty(&per_prio->fifo_list[data_dir]))
		return NULL;

	return rq_entry_fifo(per_prio->fifo_list[data_dir].next);
}

static noinline struct request *
__cpq_dispatch_request(struct cpq_data *cd, struct cpq_per_prio *per_prio,
		       unsigned long latest_start)
{
	struct request *rq;
	enum cpq_data_dir data_dir;

	if (!list_empty(&per_prio->dispatch)) {
		rq = list_first_entry(&per_prio->dispatch, struct request, queuelist);
		if (time_before(latest_start, (unsigned long)rq->fifo_time))
			return NULL;
		list_del_init(&rq->queuelist);
		goto done;
	}

	BUG_ON(cd->last_dir >= CPQ_DIR_COUNT);
	rq = cpq_fifo_request(per_prio, cd->last_dir);
	if (rq && cd->batching < cd->fifo_batch)
		goto dispatch_find_request;

	/*
	 * Start a new batch: prefer reads unless writes have been starved.
	 */
	if (!list_empty(&per_prio->fifo_list[CPQ_READ])) {
		BUG_ON(RB_EMPTY_ROOT(&per_prio->sort_list[CPQ_READ]));
		if (cpq_fifo_request(per_prio, CPQ_WRITE) &&
		    cd->starved++ >= cd->writes_starved)
			goto dispatch_writes;
		data_dir = CPQ_READ;
		goto dispatch_dir;
	}

	if (!list_empty(&per_prio->fifo_list[CPQ_WRITE])) {
dispatch_writes:
		BUG_ON(RB_EMPTY_ROOT(&per_prio->sort_list[CPQ_WRITE]));
		cd->starved = 0;
		data_dir = CPQ_WRITE;
		goto dispatch_dir;
	}

	return NULL;

dispatch_dir:
	rq = cpq_fifo_request(per_prio, data_dir);
	if (!rq)
		return NULL;
	cd->last_dir = data_dir;
	cd->batching = 0;

dispatch_find_request:
	if (time_before(latest_start, (unsigned long)rq->fifo_time))
		return NULL;

	cd->batching++;
	cpq_remove_request(rq->q, per_prio, rq);

done:
	per_prio->stats.dispatched++;
	rq->rq_flags |= RQF_STARTED;
	return rq;
}

static struct request *cpq_dispatch_request(struct blk_mq_hw_ctx *hctx)
{
	struct cpq_data *cd = hctx->queue->elevator->elevator_data;
	const unsigned long now = jiffies;
	struct request *rq = NULL;
	struct cpq_per_prio *fallback = NULL;
	unsigned int prio;

	spin_lock_irq(&cd->lock);

	/* Pass 1: dispatch aged requests across all levels */
	for (prio = 0; prio < CPQ_LEVEL_NR; prio++) {
		struct cpq_per_prio *per_prio = &cd->per_prio[prio];

		if (per_prio->stats.inserted == atomic_read(&per_prio->stats.completed))
			continue;
		rq = __cpq_dispatch_request(cd, per_prio,
					    now - cd->prio_aging_expire[prio]);
		if (rq)
			goto done;
	}

	/* Pass 2: VIP level bypasses round-robin budget */
	if (cd->per_prio[CPQ_LEVEL_VIP].stats.inserted !=
	    atomic_read(&cd->per_prio[CPQ_LEVEL_VIP].stats.completed)) {
		rq = __cpq_dispatch_request(cd, &cd->per_prio[CPQ_LEVEL_VIP], now);
		if (rq)
			goto done;
	}

	/* Pass 3: budgeted dispatch across HIPRI..LIMIT */
	for (prio = CPQ_LEVEL_HIPRI; prio < CPQ_LEVEL_NR; prio++) {
		struct cpq_per_prio *per_prio = &cd->per_prio[prio];

		if (per_prio->stats.inserted == atomic_read(&per_prio->stats.completed))
			continue;
		if (per_prio->dispatched_in_round < per_prio->budget) {
			rq = __cpq_dispatch_request(cd, per_prio, now);
			if (rq)
				goto done;
		} else if (!fallback) {
			fallback = per_prio;
		}
	}

	if (fallback) {
		for (prio = 0; prio < CPQ_LEVEL_NR; prio++)
			cd->per_prio[prio].dispatched_in_round = 0;
		rq = __cpq_dispatch_request(cd, fallback, now);
	}

done:
	if (rq) {
		struct cpq_per_prio *per_prio = rq->elv.priv[0];

		per_prio->dispatched_in_round++;
	}
	spin_unlock_irq(&cd->lock);

	return rq;
}

static void cpq_exit_sched(struct elevator_queue *e)
{
	struct cpq_data *cd = e->elevator_data;
	unsigned int prio;

	for (prio = 0; prio < CPQ_LEVEL_NR; prio++) {
		struct cpq_per_prio *per_prio = &cd->per_prio[prio];
		const struct io_stats_per_prio *stats = &per_prio->stats;
		uint32_t inserted, completed;

		WARN_ON_ONCE(!list_empty(&per_prio->fifo_list[CPQ_READ]));
		WARN_ON_ONCE(!list_empty(&per_prio->fifo_list[CPQ_WRITE]));

		spin_lock_irq(&cd->lock);
		inserted = stats->inserted;
		completed = atomic_read(&stats->completed);
		spin_unlock_irq(&cd->lock);

		WARN_ONCE(inserted != completed,
			  "statistics for level %d: i %u m %u d %u c %u\n",
			  prio, stats->inserted, stats->merged,
			  stats->dispatched, atomic_read(&stats->completed));
	}

	blkcg_deactivate_policy(cd->q->disk, &blkcg_policy_cpq);
	kfree(cd);
}

static int cpq_init_sched(struct request_queue *q, struct elevator_type *e)
{
	struct cpq_data *cd;
	struct elevator_queue *eq;
	unsigned int prio;
	int ret;

	eq = elevator_alloc(q, e);
	if (!eq)
		return -ENOMEM;

	cd = kzalloc_node(sizeof(*cd), GFP_KERNEL, q->node);
	if (!cd) {
		kobject_put(&eq->kobj);
		return -ENOMEM;
	}
	eq->elevator_data = cd;
	cd->q = q;

	for (prio = 0; prio < CPQ_LEVEL_NR; prio++) {
		struct cpq_per_prio *per_prio = &cd->per_prio[prio];

		INIT_LIST_HEAD(&per_prio->dispatch);
		INIT_LIST_HEAD(&per_prio->fifo_list[CPQ_READ]);
		INIT_LIST_HEAD(&per_prio->fifo_list[CPQ_WRITE]);
		per_prio->sort_list[CPQ_READ] = RB_ROOT;
		per_prio->sort_list[CPQ_WRITE] = RB_ROOT;
		per_prio->budget = cpq_default_budget[prio];
		per_prio->dispatched_in_round = 0;
		cd->prio_aging_expire[prio] = msecs_to_jiffies(cpq_default_aging_ms[prio]);
		cd->level_depth_pct[prio] = cpq_default_depth_pct[prio];
	}

	cd->last_dir = CPQ_WRITE;
	cd->fifo_batch = 16;
	cd->writes_starved = 2;
	cd->front_merges = 1;
	spin_lock_init(&cd->lock);

	ret = blkcg_activate_policy(q->disk, &blkcg_policy_cpq);
	if (ret) {
		kfree(cd);
		kobject_put(&eq->kobj);
		return ret;
	}

	blk_queue_flag_set(QUEUE_FLAG_SQ_SCHED, q);
	q->elevator = eq;
	return 0;
}

static int cpq_init_hctx(struct blk_mq_hw_ctx *hctx, unsigned int hctx_idx)
{
	struct cpq_data *cd = hctx->queue->elevator->elevator_data;
	struct blk_mq_tags *tags = hctx->sched_tags;

	cd->async_depth = hctx->queue->nr_requests;
	sbitmap_queue_min_shallow_depth(&tags->bitmap_tags, 1);
	return 0;
}

static void cpq_depth_updated(struct blk_mq_hw_ctx *hctx)
{
	struct cpq_data *cd = hctx->queue->elevator->elevator_data;
	struct blk_mq_tags *tags = hctx->sched_tags;

	cd->async_depth = hctx->queue->nr_requests;
	sbitmap_queue_min_shallow_depth(&tags->bitmap_tags, 1);
}

static bool cpq_bio_merge(struct request_queue *q, struct bio *bio,
			  unsigned int nr_segs)
{
	struct cpq_data *cd = q->elevator->elevator_data;
	struct request *free = NULL;
	bool ret;

	spin_lock_irq(&cd->lock);
	ret = blk_mq_sched_try_merge(q, bio, nr_segs, &free);
	spin_unlock_irq(&cd->lock);

	if (free)
		blk_mq_free_request(free);

	return ret;
}

static int cpq_request_merge(struct request_queue *q, struct request **rq,
			     struct bio *bio)
{
	struct cpq_data *cd = q->elevator->elevator_data;
	sector_t sector = bio_end_sector(bio);
	struct request *__rq;
	unsigned int prio;

	if (!cd->front_merges)
		return ELEVATOR_NO_MERGE;

	for (prio = 0; prio < CPQ_LEVEL_NR; prio++) {
		__rq = elv_rb_find(&cd->per_prio[prio].sort_list[bio_data_dir(bio)],
				   sector);
		if (__rq) {
			BUG_ON(sector != blk_rq_pos(__rq));
			if (elv_bio_merge_ok(__rq, bio)) {
				*rq = __rq;
				if (blk_discard_mergable(__rq))
					return ELEVATOR_DISCARD_MERGE;
				return ELEVATOR_FRONT_MERGE;
			}
		}
	}

	return ELEVATOR_NO_MERGE;
}

static void cpq_limit_depth(blk_opf_t op, struct blk_mq_alloc_data *data)
{
	struct cpq_data *cd = data->q->elevator->elevator_data;
	struct blk_mq_hw_ctx *hctx = data->hctx;
	struct blk_mq_tags *tags = hctx->sched_tags;
	unsigned int min_shallow;
	unsigned int level;

	if (!op_is_write(op) && op_is_sync(op))
		return;

	min_shallow = DIV_ROUND_UP(cd->async_depth << tags->bitmap_tags.sb.shift,
				   hctx->queue->nr_requests);
	level = cpq_is_background_task() ? CPQ_LEVEL_LOWPRI : CPQ_LEVEL_DEFAULT;
	data->shallow_depth = max_t(unsigned int, 1, (min_shallow * cd->level_depth_pct[level]) / 100);
}

static void cpq_prepare_request(struct request *rq)
{
	rq->elv.priv[0] = NULL;
	rq->elv.priv[1] = NULL;
}

static void cpq_finish_request(struct request *rq)
{
	struct cpq_per_prio *per_prio = rq->elv.priv[0];

	if (per_prio)
		atomic_inc(&per_prio->stats.completed);
}

static noinline unsigned int cpq_classify_rq(struct request *rq)
{
	if (rq) {
		u8 ioprio_class = IOPRIO_PRIO_CLASS(rq->ioprio);

		if (ioprio_class == IOPRIO_CLASS_RT)
			return CPQ_LEVEL_VIP;
		if (ioprio_class == IOPRIO_CLASS_IDLE && cpq_is_background_task())
			return CPQ_LEVEL_LIMIT;
		if (rq->bio && rq->bio->bi_blkg) {
			struct cpq_group *cpqg = blkg_to_cpqg(rq->bio->bi_blkg);

			if (cpqg && cpqg->level != CPQ_LEVEL_NR)
				return cpqg->level;
		}
	}

	return cpq_is_background_task() ? CPQ_LEVEL_LOWPRI : CPQ_LEVEL_DEFAULT;
}

static void cpq_insert_requests(struct blk_mq_hw_ctx *hctx,
				struct list_head *list, blk_insert_t flags)
{
	struct request_queue *q = hctx->queue;
	struct cpq_data *cd = q->elevator->elevator_data;
	LIST_HEAD(free);

	spin_lock_irq(&cd->lock);
	while (!list_empty(list)) {
		struct request *rq;
		struct cpq_per_prio *per_prio;
		enum cpq_data_dir data_dir;
		unsigned int level;

		rq = list_first_entry(list, struct request, queuelist);
		list_del_init(&rq->queuelist);

		data_dir = rq_data_dir(rq);
		level = cpq_classify_rq(rq);
		rq->elv.priv[1] = (void *)(unsigned long)level;
		BUG_ON(level >= CPQ_LEVEL_NR);

		per_prio = &cd->per_prio[level];
		if (rq->elv.priv[0] != per_prio) {
			if (rq->elv.priv[0]) {
				struct cpq_per_prio *old = rq->elv.priv[0];

				old->stats.inserted--;
			}
			per_prio->stats.inserted++;
			rq->elv.priv[0] = per_prio;
		}

		if (blk_mq_sched_try_insert_merge(q, rq, &free))
			continue;

		trace_block_rq_insert(rq);

		if (flags & BLK_MQ_INSERT_AT_HEAD) {
			list_add(&rq->queuelist, &per_prio->dispatch);
			rq->fifo_time = jiffies;
		} else {
			cpq_add_rq_rb(per_prio, rq);
			if (rq_mergeable(rq)) {
				elv_rqhash_add(q, rq);
				if (!q->last_merge)
					q->last_merge = rq;
			}
			rq->fifo_time = jiffies;
			list_add_tail(&rq->queuelist, &per_prio->fifo_list[data_dir]);
		}
	}
	spin_unlock_irq(&cd->lock);

	while (!list_empty(&free)) {
		struct request *rq = list_first_entry(&free, struct request, queuelist);

		list_del_init(&rq->queuelist);
		blk_mq_free_request(rq);
	}
}

static bool cpq_has_work(struct blk_mq_hw_ctx *hctx)
{
	struct cpq_data *cd = hctx->queue->elevator->elevator_data;
	unsigned int prio;

	for (prio = 0; prio < CPQ_LEVEL_NR; prio++) {
		struct cpq_per_prio *per_prio = &cd->per_prio[prio];

		if (!list_empty_careful(&per_prio->dispatch) ||
		    !list_empty_careful(&per_prio->fifo_list[CPQ_READ]) ||
		    !list_empty_careful(&per_prio->fifo_list[CPQ_WRITE]))
			return true;
	}

	return false;
}

/* sysfs attributes */
static ssize_t cpq_writes_starved_show(struct elevator_queue *e, char *page)
{
	struct cpq_data *cd = e->elevator_data;

	return sysfs_emit(page, "%d\n", cd->writes_starved);
}

static ssize_t cpq_writes_starved_store(struct elevator_queue *e,
					const char *page, size_t count)
{
	struct cpq_data *cd = e->elevator_data;
	int val = 0;
	int ret = kstrtoint(page, 0, &val);

	if (ret < 0)
		return ret;
	cd->writes_starved = val;
	return count;
}

static ssize_t cpq_front_merges_show(struct elevator_queue *e, char *page)
{
	struct cpq_data *cd = e->elevator_data;

	return sysfs_emit(page, "%d\n", cd->front_merges);
}

static ssize_t cpq_front_merges_store(struct elevator_queue *e,
				      const char *page, size_t count)
{
	struct cpq_data *cd = e->elevator_data;
	int val = 0;
	int ret = kstrtoint(page, 0, &val);

	if (ret < 0)
		return ret;
	cd->front_merges = val > 0 ? 1 : 0;
	return count;
}

static ssize_t cpq_async_depth_show(struct elevator_queue *e, char *page)
{
	struct cpq_data *cd = e->elevator_data;

	return sysfs_emit(page, "%d\n", cd->async_depth);
}

static ssize_t cpq_async_depth_store(struct elevator_queue *e,
				     const char *page, size_t count)
{
	struct cpq_data *cd = e->elevator_data;
	int val = 0;
	int ret = kstrtoint(page, 0, &val);

	if (ret < 0)
		return ret;
	cd->async_depth = min_t(u32, max(val, 1), cd->q->nr_requests);
	return count;
}

static ssize_t cpq_fifo_batch_show(struct elevator_queue *e, char *page)
{
	struct cpq_data *cd = e->elevator_data;

	return sysfs_emit(page, "%d\n", cd->fifo_batch);
}

static ssize_t cpq_fifo_batch_store(struct elevator_queue *e,
				    const char *page, size_t count)
{
	struct cpq_data *cd = e->elevator_data;
	int val = 0;
	int ret = kstrtoint(page, 0, &val);

	if (ret < 0)
		return ret;
	cd->fifo_batch = max(val, 0);
	return count;
}

static ssize_t cpq_prio_aging_expire_show(struct elevator_queue *e, char *page)
{
	struct cpq_data *cd = e->elevator_data;

	return sysfs_emit(page, "%u,%u,%u,%u,%u\n",
			  jiffies_to_msecs(cd->prio_aging_expire[0]),
			  jiffies_to_msecs(cd->prio_aging_expire[1]),
			  jiffies_to_msecs(cd->prio_aging_expire[2]),
			  jiffies_to_msecs(cd->prio_aging_expire[3]),
			  jiffies_to_msecs(cd->prio_aging_expire[4]));
}

static ssize_t cpq_prio_aging_expire_store(struct elevator_queue *e,
					   const char *page, size_t count)
{
	struct cpq_data *cd = e->elevator_data;
	unsigned int vals[CPQ_LEVEL_NR] = { 0 };
	unsigned int i;

	if (sscanf(page, "%u,%u,%u,%u,%u",
		   &vals[0], &vals[1], &vals[2], &vals[3], &vals[4]) != CPQ_LEVEL_NR)
		return -EINVAL;

	for (i = 0; i < CPQ_LEVEL_NR; i++)
		cd->prio_aging_expire[i] = msecs_to_jiffies(vals[i]);

	return count;
}

static ssize_t cpq_level_budget_show(struct elevator_queue *e, char *page)
{
	struct cpq_data *cd = e->elevator_data;

	return sysfs_emit(page, "%u,%u,%u,%u,%u\n",
			  cd->per_prio[0].budget,
			  cd->per_prio[1].budget,
			  cd->per_prio[2].budget,
			  cd->per_prio[3].budget,
			  cd->per_prio[4].budget);
}

static ssize_t cpq_level_budget_store(struct elevator_queue *e,
				      const char *page, size_t count)
{
	struct cpq_data *cd = e->elevator_data;
	unsigned int vals[CPQ_LEVEL_NR] = { 0 };
	unsigned int i;

	if (sscanf(page, "%u,%u,%u,%u,%u",
		   &vals[0], &vals[1], &vals[2], &vals[3], &vals[4]) != CPQ_LEVEL_NR)
		return -EINVAL;

	for (i = 0; i < CPQ_LEVEL_NR; i++) {
		if (!vals[i])
			return -EINVAL;
	}

	spin_lock_irq(&cd->lock);
	for (i = 0; i < CPQ_LEVEL_NR; i++)
		cd->per_prio[i].budget = vals[i];
	spin_unlock_irq(&cd->lock);

	return count;
}

static ssize_t cpq_level_depth_pct_show(struct elevator_queue *e, char *page)
{
	struct cpq_data *cd = e->elevator_data;

	return sysfs_emit(page, "%u,%u,%u,%u,%u\n",
			  cd->level_depth_pct[0],
			  cd->level_depth_pct[1],
			  cd->level_depth_pct[2],
			  cd->level_depth_pct[3],
			  cd->level_depth_pct[4]);
}

static ssize_t cpq_level_depth_pct_store(struct elevator_queue *e,
					 const char *page, size_t count)
{
	struct cpq_data *cd = e->elevator_data;
	unsigned int vals[CPQ_LEVEL_NR] = { 0 };
	unsigned int i;

	if (sscanf(page, "%u,%u,%u,%u,%u",
		   &vals[0], &vals[1], &vals[2], &vals[3], &vals[4]) != CPQ_LEVEL_NR)
		return -EINVAL;

	for (i = 0; i < CPQ_LEVEL_NR; i++) {
		if (vals[i] > 100)
			return -EINVAL;
	}

	for (i = 0; i < CPQ_LEVEL_NR; i++)
		cd->level_depth_pct[i] = vals[i];

	return count;
}

static ssize_t cpq_cpq_log_show(struct elevator_queue *e, char *page)
{
	struct cpq_data *cd = e->elevator_data;

	return sysfs_emit(page, "%d\n", cd->cpq_log);
}

static ssize_t cpq_cpq_log_store(struct elevator_queue *e,
				 const char *page, size_t count)
{
	struct cpq_data *cd = e->elevator_data;
	int val = 0;
	int ret = kstrtoint(page, 0, &val);

	if (ret < 0)
		return ret;
	cd->cpq_log = max(val, 0);
	return count;
}

#define CPQ_ATTR(name) \
	__ATTR(name, 0644, cpq_##name##_show, cpq_##name##_store)

static struct elv_fs_entry cpq_attrs[] = {
	CPQ_ATTR(writes_starved),
	CPQ_ATTR(front_merges),
	CPQ_ATTR(async_depth),
	CPQ_ATTR(fifo_batch),
	CPQ_ATTR(prio_aging_expire),
	CPQ_ATTR(level_budget),
	CPQ_ATTR(level_depth_pct),
	CPQ_ATTR(cpq_log),
	__ATTR_NULL
};

/* blkcg policy callbacks */
static struct blkcg_policy_data *cpq_cpd_alloc(gfp_t gfp)
{
	struct cpq_blkcg *cpq_blkcg;

	cpq_blkcg = kzalloc(sizeof(*cpq_blkcg), gfp);
	if (!cpq_blkcg)
		return NULL;
	cpq_blkcg->level = CPQ_LEVEL_NR;
	return &cpq_blkcg->cpd;
}

static void cpq_cpd_free(struct blkcg_policy_data *cpd)
{
	kfree(container_of(cpd, struct cpq_blkcg, cpd));
}

static struct blkg_policy_data *cpq_pd_alloc(struct gendisk *disk,
					     struct blkcg *blkcg, gfp_t gfp)
{
	struct cpq_group *cpqg;

	cpqg = kzalloc_node(sizeof(*cpqg), gfp, disk->node_id);
	if (!cpqg)
		return NULL;
	return &cpqg->pd;
}

static void cpq_pd_init(struct blkg_policy_data *pd)
{
	struct cpq_group *cpqg = pd_to_cpqg(pd);
	struct blkcg *blkcg = pd_to_blkg(pd)->blkcg;
	struct cpq_blkcg *cpq_blkcg = blkcg_to_cpq(blkcg);
	struct cgroup *cgrp = blkcg->css.cgroup;
	const char *name = (cgrp && cgrp->kn) ? cgrp->kn->name : NULL;
	unsigned int level = CPQ_LEVEL_NR;
	unsigned int i;

	if (name && cpq_blkcg->level == CPQ_LEVEL_NR) {
		for (i = 0; i < ARRAY_SIZE(cpq_name_level_map); i++) {
			if (strcmp(name, cpq_name_level_map[i].name) == 0) {
				level = cpq_name_level_map[i].level;
				break;
			}
		}
		cpqg->level = level;
		cpq_blkcg->level = level;
	} else {
		cpqg->level = cpq_blkcg->level;
	}
	cpqg->dev_level = CPQ_LEVEL_NR;
}

static void cpq_pd_free(struct blkg_policy_data *pd)
{
	kfree(container_of(pd, struct cpq_group, pd));
}

static u64 cpqg_prfill_level_device(struct seq_file *sf,
				    struct blkg_policy_data *pd, int off)
{
	struct cpq_group *cpqg = container_of(pd, struct cpq_group, pd);

	if (cpqg->dev_level == CPQ_LEVEL_NR)
		return 0;
	return __blkg_prfill_u64(sf, pd, cpqg->dev_level);
}

static int cpq_io_show_level_legacy(struct seq_file *sf, void *v)
{
	struct blkcg *blkcg = css_to_blkcg(seq_css(sf));
	struct cpq_blkcg *cpq_blkcg = blkcg_to_cpq(blkcg);
	unsigned int level = cpq_blkcg ? cpq_blkcg->level : 0;

	seq_printf(sf, "%u\n", level);
	return 0;
}

static int cpq_io_set_level_legacy(struct cgroup_subsys_state *css,
				   struct cftype *cftype, u64 val)
{
	struct blkcg *blkcg = css_to_blkcg(css);
	struct cpq_blkcg *cpq_blkcg = blkcg_to_cpq(blkcg);
	struct blkcg_gq *blkg;

	if (val >= CPQ_LEVEL_NR)
		return -ERANGE;

	spin_lock_irq(&blkcg->lock);
	cpq_blkcg->level = val;
	hlist_for_each_entry(blkg, &blkcg->blkg_list, blkcg_node) {
		struct cpq_group *cpqg = blkg_to_cpqg(blkg);

		if (cpqg) {
			cpqg->dev_level = CPQ_LEVEL_NR;
			cpqg->level = val;
		}
	}
	spin_unlock_irq(&blkcg->lock);
	return 0;
}

static int cpq_io_show_level(struct seq_file *sf, void *v)
{
	struct blkcg *blkcg = css_to_blkcg(seq_css(sf));
	struct cpq_blkcg *cpq_blkcg = blkcg_to_cpq(blkcg);

	seq_printf(sf, "default %u\n", cpq_blkcg->level);
	blkcg_print_blkgs(sf, blkcg, cpqg_prfill_level_device,
			  &blkcg_policy_cpq, 0, false);
	return 0;
}

static ssize_t cpq_io_set_level(struct kernfs_open_file *of,
				char *buf, size_t nbytes, loff_t off)
{
	char *endp = NULL;
	u64 val;

	buf = strim(buf);
	if (!*buf)
		return -EINVAL;
	val = simple_strtoull(buf, &endp, 0);
	if (*endp == '\0' || sscanf(buf, "default %llu", &val) == 1) {
		struct blkcg *blkcg = css_to_blkcg(of_css(of));
		struct cpq_blkcg *cpq_blkcg = blkcg_to_cpq(blkcg);
		struct blkcg_gq *blkg;

		if (val >= CPQ_LEVEL_NR)
			return -ERANGE;

		spin_lock_irq(&blkcg->lock);
		cpq_blkcg->level = val;
		hlist_for_each_entry(blkg, &blkcg->blkg_list, blkcg_node) {
			struct cpq_group *cpqg = blkg_to_cpqg(blkg);

			if (cpqg) {
				cpqg->dev_level = CPQ_LEVEL_NR;
				cpqg->level = val;
			}
		}
		spin_unlock_irq(&blkcg->lock);
		return nbytes;
	}

	{
		struct blkcg *blkcg = css_to_blkcg(of_css(of));
		struct blkg_conf_ctx ctx;
		struct cpq_group *cpqg;
		u64 dev_val = 0;
		int ret;

		memset(&ctx, 0, sizeof(ctx));
		blkg_conf_init(&ctx, buf);
		ret = blkg_conf_prep(blkcg, &blkcg_policy_cpq, &ctx);
		if (ret)
			goto out_exit;

		if (sscanf(ctx.body, "%llu", &dev_val) == 1) {
			if (!dev_val && *strim(ctx.body) != '0') {
				ret = -ERANGE;
				goto out_exit;
			}
		} else if (strcmp(strim(ctx.body), "default") == 0) {
			dev_val = CPQ_LEVEL_NR;
		} else {
			ret = -EINVAL;
			goto out_exit;
		}

		if (dev_val >= CPQ_LEVEL_NR && strcmp(strim(ctx.body), "default")) {
			ret = -ERANGE;
			goto out_exit;
		}

		cpqg = blkg_to_cpqg(ctx.blkg);
		cpqg->dev_level = dev_val;
		cpqg->level = (dev_val == CPQ_LEVEL_NR) ?
			      (u16)blkcg_to_cpq(blkcg)->level : (u16)dev_val;
		blkg_conf_exit(&ctx);
		return nbytes;

out_exit:
		blkg_conf_exit(&ctx);
		return ret;
	}
}

struct cftype cpq_blkcg_legacy_files[] = {
	{
		.name = "cpq.level",
		.flags = CFTYPE_NOT_ON_ROOT,
		.seq_show = cpq_io_show_level_legacy,
		.write_u64 = cpq_io_set_level_legacy,
	},
	{
		.name = "cpq.level_device",
		.flags = CFTYPE_NOT_ON_ROOT,
		.seq_show = cpq_io_show_level,
		.write = cpq_io_set_level,
	},
	{}
};

struct cftype cpq_blkg_files[] = {
	{
		.name = "cpq.level",
		.flags = CFTYPE_NOT_ON_ROOT,
		.seq_show = cpq_io_show_level,
		.write = cpq_io_set_level,
	},
	{}
};

struct blkcg_policy blkcg_policy_cpq = {
	.dfl_cftypes		= cpq_blkg_files,
	.legacy_cftypes		= cpq_blkcg_legacy_files,
	.cpd_alloc_fn		= cpq_cpd_alloc,
	.cpd_free_fn		= cpq_cpd_free,
	.pd_alloc_fn		= cpq_pd_alloc,
	.pd_init_fn		= cpq_pd_init,
	.pd_free_fn		= cpq_pd_free,
};

static struct elevator_type iosched_cpq_mq = {
	.ops = {
		.insert_requests	= cpq_insert_requests,
		.dispatch_request	= cpq_dispatch_request,
		.prepare_request	= cpq_prepare_request,
		.finish_request		= cpq_finish_request,
		.next_request		= elv_rb_latter_request,
		.former_request		= elv_rb_former_request,
		.bio_merge		= cpq_bio_merge,
		.request_merge		= cpq_request_merge,
		.requests_merged	= cpq_merged_requests,
		.request_merged		= cpq_request_merged,
		.has_work		= cpq_has_work,
		.limit_depth		= cpq_limit_depth,
		.depth_updated		= cpq_depth_updated,
		.init_hctx		= cpq_init_hctx,
		.init_sched		= cpq_init_sched,
		.exit_sched		= cpq_exit_sched,
	},
	.elevator_attrs		= cpq_attrs,
	.elevator_name		= "cpq",
	.elevator_alias		= "cpq",
	.elevator_owner		= THIS_MODULE,
};

static int __init cpq_init(void)
{
	int ret;

	ret = blkcg_policy_register(&blkcg_policy_cpq);
	if (ret)
		return ret;

	ret = elv_register(&iosched_cpq_mq);
	if (ret)
		blkcg_policy_unregister(&blkcg_policy_cpq);

	return ret;
}

static void __exit cpq_exit(void)
{
	elv_unregister(&iosched_cpq_mq);
	blkcg_policy_unregister(&blkcg_policy_cpq);
}

module_init(cpq_init);
module_exit(cpq_exit);

MODULE_AUTHOR("wangshuai12@xiaomi.com");
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("CPQ IO scheduler");
MODULE_ALIAS("cpq-iosched");
