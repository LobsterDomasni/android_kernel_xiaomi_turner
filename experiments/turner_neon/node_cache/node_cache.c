// SPDX-License-Identifier: GPL-2.0
/*
 * F2FS node page compressed cache (node_cache)
 * Reconstructed cleanly for Redmi K Pad / Xiaomi Pad Mini (turner, MT6991)
 * Global17 OS4.0.3.0.XAOMIXM (GKI 6.6.118-android15-8).
 */

#include <linux/atomic.h>
#include <linux/cpumask.h>
#include <linux/dcache.h>
#include <linux/err.h>
#include <linux/f2fs_fs.h>
#include <linux/fs.h>
#include <linux/gfp.h>
#include <linux/init.h>
#include <linux/kernel.h>
#include <linux/kobject.h>
#include <linux/list.h>
#include <linux/lz4.h>
#include <linux/magic.h>
#include <linux/mm.h>
#include <linux/module.h>
#include <linux/mount.h>
#include <linux/namei.h>
#include <linux/pagemap.h>
#include <linux/percpu.h>
#include <linux/preempt.h>
#include <linux/radix-tree.h>
#include <linux/ratelimit.h>
#include <linux/rcupdate.h>
#include <linux/refcount.h>
#include <linux/sched.h>
#include <linux/shrinker.h>
#include <linux/slab.h>
#include <linux/spinlock.h>
#include <linux/srcu.h>
#include <linux/string.h>
#include <linux/sysfs.h>
#include <linux/tracepoint.h>
#include <linux/vmalloc.h>
#include <linux/wait.h>
#include <linux/workqueue.h>
#include <linux/zsmalloc.h>
#include <trace/hooks/blk.h>
#include <trace/hooks/fs.h>
#include <trace/hooks/mm.h>
#include <trace/hooks/vmscan.h>

#define F2FS_NODE_INO_NUM		1UL
#define NODE_CACHE_DATA_PATH		"/data"
#define NODE_CACHE_DEFAULT_MAX_BYTES	(40U * 1024U * 1024U)
#define NODE_CACHE_LOWMEM_MAX_BYTES	(16U * 1024U * 1024U)
#define NODE_CACHE_LOWMEM_RAM_MB	6144U
#define NODE_CACHE_LOWMEM_STOP_PCT	80U
#define NODE_CACHE_SHRINK_BATCH		16
#define NODE_CACHE_OFS_BIT_SHIFT	3
#define NODE_CACHE_INVALID_OFS		(UINT_MAX >> NODE_CACHE_OFS_BIT_SHIFT)

struct node_cache_entry {
	struct list_head lru;
	unsigned long handle;
	unsigned int comp_len;
	unsigned int idx;
};

struct node_cache_inst {
	struct super_block *sb;
	struct radix_tree_root root;
	struct list_head lru;
	struct list_head free_list;
	spinlock_t lock;
	refcount_t refcnt;
	unsigned int cur_cnt;
	unsigned int cur_bytes;
	unsigned int max_bytes;
	unsigned int shrink_wmark;
	unsigned int comp_ratio;
	unsigned int swapin_cnt;
	unsigned int invalid_cnt;
	unsigned int shrink_cnt;
};

struct node_cache_mgr {
	spinlock_t lock;
	struct node_cache_inst *active;
	struct super_block *sb;
	struct list_head free_list;
	struct work_struct free_work;
	atomic_t live_instances;
	wait_queue_head_t live_waitq;
};

struct node_cache_ctx {
	struct node_cache_inst *nc;
	struct super_block *sb;
};

struct node_cache_percpu_buf {
	void *dst_buf;
	void *wrkmem;
};

static struct node_cache_mgr nc_mgr;
static struct zs_pool *node_cache_pool;
static struct kmem_cache *node_cache_slab;
static unsigned int total_ram_mb;
static bool lowmem_mode;
static unsigned int reclaim_policy;
static struct node_cache_percpu_buf __percpu *node_cache_buf;
static struct shrinker node_cache_shrinker;
static bool trace_enable;

static unsigned int node_cache_max_bytes = NODE_CACHE_DEFAULT_MAX_BYTES;
static bool comp_enable = true;
static unsigned int avail_low_wmark_mb = 500;
static unsigned int node_cache_shrink_wmark = 75;
static unsigned int node_cache_comp_ratio = 50;

static void node_cache_put(struct node_cache_inst *nc)
{
	if (refcount_dec_and_test(&nc->refcnt)) {
		spin_lock(&nc_mgr.lock);
		list_add_tail(&nc->free_list, &nc_mgr.free_list);
		spin_unlock(&nc_mgr.lock);
		schedule_work(&nc_mgr.free_work);
	}
}

static struct node_cache_inst *node_cache_get_active(void)
{
	struct node_cache_inst *nc;

	spin_lock(&nc_mgr.lock);
	nc = nc_mgr.active;
	if (!nc || !nc->sb) {
		spin_unlock(&nc_mgr.lock);
		return NULL;
	}
	refcount_inc(&nc->refcnt);
	spin_unlock(&nc_mgr.lock);
	return nc;
}

static void node_cache_free_workfn(struct work_struct *work)
{
	LIST_HEAD(local_list);
	struct node_cache_inst *nc, *tmp;

	spin_lock(&nc_mgr.lock);
	while (!list_empty(&nc_mgr.free_list)) {
		nc = list_first_entry(&nc_mgr.free_list,
				      struct node_cache_inst, free_list);
		list_move_tail(&nc->free_list, &local_list);
	}
	spin_unlock(&nc_mgr.lock);

	list_for_each_entry_safe(nc, tmp, &local_list, free_list) {
		LIST_HEAD(entries);
		struct node_cache_entry *e, *etmp;

		list_del_init(&nc->free_list);

		spin_lock(&nc->lock);
		while (!list_empty(&nc->lru)) {
			e = list_first_entry(&nc->lru,
					     struct node_cache_entry, lru);
			radix_tree_delete(&nc->root, e->idx);
			list_move_tail(&e->lru, &entries);
		}
		INIT_RADIX_TREE(&nc->root, GFP_NOWAIT);
		INIT_LIST_HEAD(&nc->lru);
		nc->cur_cnt = 0;
		nc->cur_bytes = 0;
		nc->swapin_cnt = 0;
		nc->invalid_cnt = 0;
		nc->shrink_cnt = 0;
		spin_unlock(&nc->lock);

		list_for_each_entry_safe(e, etmp, &entries, lru) {
			list_del(&e->lru);
			zs_free(node_cache_pool, e->handle);
			kmem_cache_free(node_cache_slab, e);
		}

		kfree(nc);
		if (atomic_dec_and_test(&nc_mgr.live_instances))
			wake_up_all(&nc_mgr.live_waitq);
	}
}

static int node_cache_shrink_instance(struct node_cache_inst *nc,
				      int nr_to_scan,
				      struct node_cache_ctx *ctx)
{
	LIST_HEAD(free_list);
	struct node_cache_entry *e, *tmp;
	int freed = 0;

	if (nr_to_scan <= 0 || !spin_trylock(&nc->lock))
		return 0;

	if (ctx ? (!ctx->sb || nc->sb != ctx->sb) : !nc->sb) {
		spin_unlock(&nc->lock);
		return 0;
	}

	while (!list_empty(&nc->lru)) {
		e = list_first_entry(&nc->lru, struct node_cache_entry, lru);
		radix_tree_delete(&nc->root, e->idx);
		list_move(&e->lru, &free_list);
		nc->cur_cnt--;
		nc->cur_bytes -= e->comp_len;
		nc->shrink_cnt++;
		freed++;
		if (freed >= nr_to_scan)
			break;
	}
	spin_unlock(&nc->lock);

	list_for_each_entry_safe(e, tmp, &free_list, lru) {
		list_del(&e->lru);
		zs_free(node_cache_pool, e->handle);
		kmem_cache_free(node_cache_slab, e);
	}

	if (freed && trace_enable)
		pr_info_ratelimited("node_cache: shrink freed=%d\n", freed);

	return freed;
}

static unsigned long node_cache_shrink_count(struct shrinker *shrinker,
					     struct shrink_control *sc)
{
	struct node_cache_inst *nc;
	unsigned int cur_cnt, cur_bytes, max_bytes, shrink_wmark;
	unsigned int target;
	long excess, nr;

	nc = node_cache_get_active();
	if (!nc)
		return SHRINK_EMPTY;

	spin_lock(&nc->lock);
	if (!nc->sb) {
		spin_unlock(&nc->lock);
		node_cache_put(nc);
		return SHRINK_EMPTY;
	}
	cur_cnt = nc->cur_cnt;
	cur_bytes = nc->cur_bytes;
	max_bytes = nc->max_bytes;
	shrink_wmark = nc->shrink_wmark;
	spin_unlock(&nc->lock);
	node_cache_put(nc);

	if (!cur_bytes)
		return SHRINK_EMPTY;

	target = ((u64)max_bytes * shrink_wmark) / 100U;
	excess = (long)cur_bytes - (long)target;
	if (excess <= 0)
		return SHRINK_EMPTY;

	nr = (excess * (long)cur_cnt) / (long)cur_bytes;
	return nr ? (unsigned long)nr : SHRINK_EMPTY;
}

static unsigned long node_cache_shrink_scan(struct shrinker *shrinker,
					    struct shrink_control *sc)
{
	struct node_cache_inst *nc;
	int freed;

	nc = node_cache_get_active();
	if (!nc)
		return SHRINK_STOP;

	freed = node_cache_shrink_instance(nc, sc->nr_to_scan, NULL);
	node_cache_put(nc);
	return freed;
}

static bool node_cache_try_enter(struct inode *inode,
				 struct node_cache_ctx *ctx)
{
	struct super_block *sb;
	struct node_cache_inst *nc;

	if (!inode)
		return false;

	sb = inode->i_sb;
	if (!sb || inode->i_ino != F2FS_NODE_INO_NUM)
		return false;

	spin_lock(&nc_mgr.lock);
	nc = nc_mgr.active;
	if (!nc || !nc->sb || nc->sb != sb || nc_mgr.sb != sb) {
		spin_unlock(&nc_mgr.lock);
		return false;
	}
	refcount_inc(&nc->refcnt);
	spin_unlock(&nc_mgr.lock);

	ctx->nc = nc;
	ctx->sb = inode->i_sb;
	return true;
}

static struct node_cache_entry *node_cache_lookup_locked(struct node_cache_ctx *ctx,
							 unsigned int idx,
							 bool is_invalid)
{
	struct node_cache_inst *nc = ctx->nc;
	struct node_cache_entry *entry;

	spin_lock(&nc->lock);
	if (!ctx->sb || nc->sb != ctx->sb) {
		spin_unlock(&nc->lock);
		return NULL;
	}

	entry = radix_tree_delete(&nc->root, idx);
	if (!entry) {
		spin_unlock(&nc->lock);
		return NULL;
	}

	list_del(&entry->lru);
	nc->cur_cnt--;
	nc->cur_bytes -= entry->comp_len;
	if (is_invalid)
		nc->invalid_cnt++;
	else
		nc->swapin_cnt++;
	spin_unlock(&nc->lock);

	if (trace_enable)
		pr_info_ratelimited("node_cache: delete idx=%u\n", idx);

	return entry;
}

static void node_cache_invalid(struct node_cache_ctx *ctx, pgoff_t idx)
{
	struct node_cache_entry *entry;

	if (idx > UINT_MAX)
		return;
	entry = node_cache_lookup_locked(ctx, (unsigned int)idx, true);
	if (!entry)
		return;

	zs_free(node_cache_pool, entry->handle);
	kmem_cache_free(node_cache_slab, entry);

	if (trace_enable)
		pr_info_ratelimited("node_cache: invalid idx=%lu\n", idx);
}

static bool node_cache_valid_node_data(struct folio *folio, pgoff_t idx)
{
	struct f2fs_node *rn;
	unsigned int flag;

	if (!idx || idx > UINT_MAX)
		return false;

	rn = folio_address(folio);
	if (le32_to_cpu(rn->footer.nid) != (u32)idx)
		return false;

	flag = le32_to_cpu(rn->footer.flag);
	return (flag >> NODE_CACHE_OFS_BIT_SHIFT) < NODE_CACHE_INVALID_OFS;
}

static void node_cache_insert(struct node_cache_ctx *ctx, unsigned int idx,
			      unsigned long handle, unsigned int comp_len)
{
	struct node_cache_inst *nc = ctx->nc;
	struct node_cache_entry *entry;
	int ret;

	entry = kmem_cache_alloc(node_cache_slab, GFP_NOWAIT);
	if (!entry) {
		if (trace_enable)
			pr_info_ratelimited("node_cache: insert_fail idx=%u ret=%d\n",
					    idx, -ENOMEM);
		zs_free(node_cache_pool, handle);
		return;
	}

	entry->handle = handle;
	entry->comp_len = comp_len;
	entry->idx = idx;
	INIT_LIST_HEAD(&entry->lru);

	spin_lock(&nc->lock);
	if (!ctx->sb || nc->sb != ctx->sb) {
		ret = -EINVAL;
		goto err_unlock;
	}

	ret = radix_tree_insert(&nc->root, entry->idx, entry);
	if (ret == -EEXIST) {
		/* Do not leave an older version of this node visible on a collision. */
		struct node_cache_entry *old = radix_tree_lookup(&nc->root, idx);

		if (old) {
			unsigned long old_handle = old->handle;

			nc->cur_bytes -= old->comp_len;
			nc->cur_bytes += comp_len;
			old->handle = handle;
			old->comp_len = comp_len;
			list_move_tail(&old->lru, &nc->lru);
			spin_unlock(&nc->lock);
			kmem_cache_free(node_cache_slab, entry);
			zs_free(node_cache_pool, old_handle);
			return;
		}
	}
	if (ret)
		goto err_unlock;

	nc->cur_bytes += entry->comp_len;
	nc->cur_cnt++;
	list_add_tail(&entry->lru, &nc->lru);
	spin_unlock(&nc->lock);

	if (trace_enable)
		pr_info_ratelimited("node_cache: insert idx=%u\n", idx);
	return;

err_unlock:
	spin_unlock(&nc->lock);
	kmem_cache_free(node_cache_slab, entry);
	if (trace_enable)
		pr_info_ratelimited("node_cache: insert_fail idx=%u ret=%d\n",
				    idx, ret);
	zs_free(node_cache_pool, handle);
}

static void node_cache_compress_folio(struct node_cache_ctx *ctx,
				      struct folio *folio, pgoff_t idx)
{
	struct node_cache_inst *nc = ctx->nc;
	unsigned int max_bytes = nc->max_bytes;
	unsigned int cur_bytes = nc->cur_bytes;
	unsigned int comp_ratio = nc->comp_ratio;
	struct node_cache_percpu_buf *buf;
	unsigned long handle;
	void *dst;
	int comp_len;

	if (!comp_enable || !max_bytes)
		return;

	if (lowmem_mode) {
		if (avail_low_wmark_mb) {
			long avail_mb = si_mem_available() >> (20 - PAGE_SHIFT);

			if ((unsigned long)avail_mb < avail_low_wmark_mb)
				return;
		}
		if (cur_bytes >= ((u64)max_bytes * NODE_CACHE_LOWMEM_STOP_PCT) / 100ULL)
			return;
	}

	if (cur_bytes > max_bytes)
		node_cache_shrink_instance(nc, NODE_CACHE_SHRINK_BATCH, ctx);

	buf = get_cpu_ptr(node_cache_buf);
	comp_len = LZ4_compress_default(folio_address(folio), buf->dst_buf,
					PAGE_SIZE, PAGE_SIZE, buf->wrkmem);
	if (comp_len <= 0 ||
	    (u64)comp_len >= ((u64)comp_ratio * PAGE_SIZE) / 100ULL)
		goto out_put_cpu;

	if (trace_enable)
		pr_info_ratelimited("node_cache: compress idx=%lu\n", idx);

	handle = zs_malloc(node_cache_pool, comp_len, GFP_NOWAIT);
	if (IS_ERR_VALUE(handle)) {
		if (trace_enable)
			pr_info_ratelimited("node_cache: compress_fail idx=%lu ret=%d\n",
					    idx, -ENOMEM);
		goto out_put_cpu;
	}

	dst = zs_map_object(node_cache_pool, handle, ZS_MM_WO);
	memcpy(dst, buf->dst_buf, comp_len);
	zs_unmap_object(node_cache_pool, handle);

	node_cache_insert(ctx, (unsigned int)folio->index, handle, comp_len);

out_put_cpu:
	put_cpu_ptr(node_cache_buf);
}

static void node_cache_decompress_folio(struct node_cache_ctx *ctx,
					struct folio *folio)
{
	pgoff_t idx = folio->index;
	struct node_cache_entry *entry;
	void *src;
	int ret;

	if (idx > UINT_MAX)
		return;
	entry = node_cache_lookup_locked(ctx, (unsigned int)idx, false);
	if (!entry)
		return;

	src = zs_map_object(node_cache_pool, entry->handle, ZS_MM_RO);
	ret = LZ4_decompress_safe(src, folio_address(folio),
				  entry->comp_len, PAGE_SIZE);
	zs_unmap_object(node_cache_pool, entry->handle);

	if (ret != PAGE_SIZE) {
		pr_warn("failed to decompress, len %d idx %lu", ret, idx);
		if (trace_enable)
			pr_info_ratelimited("node_cache: decompress_fail idx=%lu len=%d\n",
					    idx, ret);
		goto out_free;
	}

	if (!node_cache_valid_node_data(folio, idx)) {
		if (trace_enable)
			pr_info_ratelimited("node_cache: decompress_invalid idx=%lu\n",
					    idx);
		goto out_free;
	}

	folio_mark_uptodate(folio);
	if (trace_enable)
		pr_info_ratelimited("node_cache: decompress idx=%lu\n", idx);

out_free:
	zs_free(node_cache_pool, entry->handle);
	kmem_cache_free(node_cache_slab, entry);
}

static int node_cache_attach(struct super_block *sb)
{
	struct node_cache_inst *nc;

	nc = kzalloc(sizeof(*nc), GFP_NOWAIT);
	if (!nc)
		return -ENOMEM;

	nc->sb = sb;
	INIT_RADIX_TREE(&nc->root, GFP_NOWAIT);
	INIT_LIST_HEAD(&nc->lru);
	INIT_LIST_HEAD(&nc->free_list);
	spin_lock_init(&nc->lock);
	refcount_set(&nc->refcnt, 1);
	nc->max_bytes = node_cache_max_bytes;
	nc->shrink_wmark = node_cache_shrink_wmark;
	nc->comp_ratio = node_cache_comp_ratio;

	atomic_inc(&nc_mgr.live_instances);

	spin_lock(&nc_mgr.lock);
	if (nc_mgr.active) {
		spin_unlock(&nc_mgr.lock);
		atomic_dec(&nc_mgr.live_instances);
		kfree(nc);
		return -EBUSY;
	}
	nc_mgr.active = nc;
	nc_mgr.sb = sb;
	spin_unlock(&nc_mgr.lock);

	return 0;
}

static void vh_remove_mapping(void *data, struct address_space *mapping,
			      struct folio *folio, bool reclaimed)
{
	struct inode *inode;
	struct node_cache_ctx ctx = { };

	if (!mapping || IS_ERR_OR_NULL(folio))
		return;

	inode = mapping->host;
	if (!inode || folio_test_swapcache(folio))
		return;

	if (!reclaimed) {
		if (inode->i_ino != F2FS_NODE_INO_NUM)
			return;
		if (!nc_mgr.active || nc_mgr.sb != inode->i_sb)
			return;
		if (!node_cache_try_enter(inode, &ctx))
			return;
		node_cache_invalid(&ctx, folio->index);
		node_cache_put(ctx.nc);
		return;
	}

	if (reclaim_policy == 1) {
		if (!(current->flags & PF_KSWAPD))
			return;
	} else if (reclaim_policy == 2) {
		if (!(current->flags & PF_KSWAPD) && current->mm)
			return;
	}

	if (inode->i_ino != F2FS_NODE_INO_NUM)
		return;
	if (!comp_enable || !nc_mgr.active || nc_mgr.sb != inode->i_sb)
		return;
	if (!folio_test_uptodate(folio))
		return;
	if (!node_cache_valid_node_data(folio, folio->index))
		return;
	if (!node_cache_try_enter(mapping->host, &ctx))
		return;

	node_cache_compress_folio(&ctx, folio, folio->index);
	node_cache_put(ctx.nc);
}

static void vh_remove_mapping_failed(void *data, struct address_space *mapping,
				     struct folio *folio, bool reclaimed)
{
	struct inode *inode;
	struct node_cache_ctx ctx = { };

	if (!mapping || IS_ERR_OR_NULL(folio))
		return;

	inode = mapping->host;
	if (!inode || folio_test_swapcache(folio))
		return;
	if (!reclaimed)
		return;
	if (inode->i_ino != F2FS_NODE_INO_NUM)
		return;
	if (!nc_mgr.active || nc_mgr.sb != inode->i_sb)
		return;
	if (!node_cache_try_enter(inode, &ctx))
		return;

	node_cache_invalid(&ctx, folio->index);
	node_cache_put(ctx.nc);
}

static void vh_filemap_get_folio_end(void *data, struct address_space *mapping,
				     struct folio *folio)
{
	struct inode *inode;
	struct node_cache_ctx ctx = { };

	if (!mapping || IS_ERR_OR_NULL(folio))
		return;

	inode = mapping->host;
	if (!inode)
		return;
	if (folio_test_uptodate(folio))
		return;
	if (inode->i_ino != F2FS_NODE_INO_NUM)
		return;
	if (!nc_mgr.active || nc_mgr.sb != inode->i_sb)
		return;
	if (!node_cache_try_enter(inode, &ctx))
		return;

	node_cache_decompress_folio(&ctx, folio);
	node_cache_put(ctx.nc);
}

static void vh_do_new_mount_fc(void *data, struct path *mountpoint,
			       struct vfsmount *mnt)
{
	struct super_block *sb;
	char *buf, *p;
	int ret;

	if (!mountpoint || !mnt)
		return;

	sb = mnt->mnt_sb;
	if (!sb || sb->s_magic != F2FS_SUPER_MAGIC)
		return;

	buf = kmem_cache_alloc(names_cachep, GFP_NOWAIT);
	if (!buf)
		return;

	p = d_path(mountpoint, buf, PATH_MAX);
	if (!IS_ERR(p) && strcmp(p, NODE_CACHE_DATA_PATH) == 0) {
		ret = node_cache_attach(sb);
		if (ret == 0)
			pr_info("node_cache module init success with f2fs path=%s\n", p);
		else if (ret != -EBUSY)
			pr_err("failed to create node cache %d\n", ret);
	}

	kmem_cache_free(names_cachep, buf);
}

static void vh_put_super(void *data, struct super_block *sb)
{
	struct node_cache_inst *nc;

	if (!sb)
		return;

	spin_lock(&nc_mgr.lock);
	nc = nc_mgr.active;
	if (!nc || nc->sb != sb) {
		spin_unlock(&nc_mgr.lock);
		return;
	}
	nc_mgr.active = NULL;
	nc_mgr.sb = NULL;
	spin_lock(&nc->lock);
	nc->sb = NULL;
	spin_unlock(&nc->lock);
	spin_unlock(&nc_mgr.lock);

	node_cache_put(nc);
}

static ssize_t stat_show(struct kobject *kobj, struct kobj_attribute *attr,
			 char *buf)
{
	struct node_cache_inst *nc;
	int inited = 0;
	unsigned int cur_cnt = 0, cur_bytes = 0;
	unsigned int swapin_cnt = 0, invalid_cnt = 0, shrink_cnt = 0;

	nc = node_cache_get_active();
	if (nc) {
		spin_lock(&nc->lock);
		cur_cnt = nc->cur_cnt;
		cur_bytes = nc->cur_bytes;
		swapin_cnt = nc->swapin_cnt;
		invalid_cnt = nc->invalid_cnt;
		shrink_cnt = nc->shrink_cnt;
		spin_unlock(&nc->lock);
		node_cache_put(nc);
		inited = 1;
	}

	return sysfs_emit(buf,
			  "init                     %d\n"
			  "live_instances           %d\n"
			  "comp_enable              %d\n"
			  "trace_enable             %d\n"
			  "reclaim_policy           %u\n"
			  "total_ram_mb             %u\n"
			  "lowmem_mode              %d\n"
			  "avail_low_wmark_mb       %u\n"
			  "cur_cnt                  %u\n"
			  "cur_bytes                %u\n"
			  "swapin_cnt               %u\n"
			  "invalid_cnt              %u\n"
			  "shrink_cnt               %u\n",
			  inited,
			  atomic_read(&nc_mgr.live_instances),
			  comp_enable,
			  trace_enable,
			  reclaim_policy,
			  total_ram_mb,
			  lowmem_mode,
			  avail_low_wmark_mb,
			  cur_cnt,
			  cur_bytes,
			  swapin_cnt,
			  invalid_cnt,
			  shrink_cnt);
}

static ssize_t max_bytes_show(struct kobject *kobj,
			      struct kobj_attribute *attr, char *buf)
{
	return sysfs_emit(buf, "%u\n", node_cache_max_bytes);
}

static ssize_t max_bytes_store(struct kobject *kobj,
			       struct kobj_attribute *attr,
			       const char *buf, size_t count)
{
	struct node_cache_inst *nc;
	unsigned int val = 0;
	int ret;

	ret = kstrtouint(buf, 0, &val);
	if (ret)
		return ret;

	node_cache_max_bytes = val;
	nc = node_cache_get_active();
	if (nc) {
		spin_lock(&nc->lock);
		nc->max_bytes = val;
		spin_unlock(&nc->lock);
		node_cache_put(nc);
	}
	return count;
}

static ssize_t shrink_wmark_show(struct kobject *kobj,
				 struct kobj_attribute *attr, char *buf)
{
	return sysfs_emit(buf, "%u\n", node_cache_shrink_wmark);
}

static ssize_t shrink_wmark_store(struct kobject *kobj,
				  struct kobj_attribute *attr,
				  const char *buf, size_t count)
{
	struct node_cache_inst *nc;
	unsigned int val = 0;
	int ret;

	ret = kstrtouint(buf, 0, &val);
	if (ret)
		return ret;
	if (val > 100)
		return -EINVAL;

	node_cache_shrink_wmark = val;
	nc = node_cache_get_active();
	if (nc) {
		spin_lock(&nc->lock);
		nc->shrink_wmark = val;
		spin_unlock(&nc->lock);
		node_cache_put(nc);
	}
	return count;
}

static ssize_t comp_ratio_show(struct kobject *kobj,
			       struct kobj_attribute *attr, char *buf)
{
	return sysfs_emit(buf, "%u\n", node_cache_comp_ratio);
}

static ssize_t comp_ratio_store(struct kobject *kobj,
				struct kobj_attribute *attr,
				const char *buf, size_t count)
{
	struct node_cache_inst *nc;
	unsigned int val = 0;
	int ret;

	ret = kstrtouint(buf, 0, &val);
	if (ret)
		return ret;
	if (val > 100)
		return -EINVAL;

	node_cache_comp_ratio = val;
	nc = node_cache_get_active();
	if (nc) {
		spin_lock(&nc->lock);
		nc->comp_ratio = val;
		spin_unlock(&nc->lock);
		node_cache_put(nc);
	}
	return count;
}

static ssize_t comp_enable_show(struct kobject *kobj,
				struct kobj_attribute *attr, char *buf)
{
	return sysfs_emit(buf, "%d\n", comp_enable);
}

static ssize_t comp_enable_store(struct kobject *kobj,
				 struct kobj_attribute *attr,
				 const char *buf, size_t count)
{
	bool val = false;
	int ret;

	ret = kstrtobool(buf, &val);
	if (ret)
		return ret;

	comp_enable = val;
	return count;
}

static ssize_t trace_enable_show(struct kobject *kobj,
				 struct kobj_attribute *attr, char *buf)
{
	return sysfs_emit(buf, "%d\n", trace_enable);
}

static ssize_t trace_enable_store(struct kobject *kobj,
				  struct kobj_attribute *attr,
				  const char *buf, size_t count)
{
	bool val = false;
	int ret;

	ret = kstrtobool(buf, &val);
	if (ret)
		return ret;

	trace_enable = val;
	return count;
}

static ssize_t reclaim_policy_show(struct kobject *kobj,
				   struct kobj_attribute *attr, char *buf)
{
	return sysfs_emit(buf, "%u\n", reclaim_policy);
}

static ssize_t reclaim_policy_store(struct kobject *kobj,
				    struct kobj_attribute *attr,
				    const char *buf, size_t count)
{
	unsigned int val = 0;
	int ret;

	ret = kstrtouint(buf, 0, &val);
	if (ret)
		return ret;
	if (val > 2)
		return -EINVAL;

	reclaim_policy = val;
	return count;
}

static ssize_t avail_low_wmark_mb_show(struct kobject *kobj,
				       struct kobj_attribute *attr, char *buf)
{
	return sysfs_emit(buf, "%u\n", avail_low_wmark_mb);
}

static ssize_t avail_low_wmark_mb_store(struct kobject *kobj,
					struct kobj_attribute *attr,
					const char *buf, size_t count)
{
	unsigned int val = 0;
	int ret;

	ret = kstrtouint(buf, 0, &val);
	if (ret)
		return ret;

	avail_low_wmark_mb = val;
	return count;
}

static struct kobj_attribute stat_attr = __ATTR_RO(stat);
static struct kobj_attribute max_bytes_attr = __ATTR_RW(max_bytes);
static struct kobj_attribute shrink_wmark_attr = __ATTR_RW(shrink_wmark);
static struct kobj_attribute comp_ratio_attr = __ATTR_RW(comp_ratio);
static struct kobj_attribute comp_enable_attr = __ATTR_RW(comp_enable);
static struct kobj_attribute trace_enable_attr = __ATTR_RW(trace_enable);
static struct kobj_attribute reclaim_policy_attr = __ATTR_RW(reclaim_policy);
static struct kobj_attribute avail_low_wmark_mb_attr = __ATTR_RW(avail_low_wmark_mb);

static struct attribute *node_cache_attrs[] = {
	&stat_attr.attr,
	&max_bytes_attr.attr,
	&shrink_wmark_attr.attr,
	&comp_ratio_attr.attr,
	&comp_enable_attr.attr,
	&trace_enable_attr.attr,
	&reclaim_policy_attr.attr,
	&avail_low_wmark_mb_attr.attr,
	NULL,
};

static const struct attribute_group node_cache_attr_group = {
	.name = "node_cache",
	.attrs = node_cache_attrs,
};

static void node_cache_try_attach_existing(void)
{
	struct path path = { };
	struct super_block *sb;
	int ret;

	if (kern_path(NODE_CACHE_DATA_PATH, LOOKUP_FOLLOW, &path))
		return;

	if (!path.mnt || !path.mnt->mnt_sb)
		goto out_put;

	sb = path.mnt->mnt_sb;
	if (!down_read_trylock(&sb->s_umount))
		goto out_put;

	if (sb->s_magic == F2FS_SUPER_MAGIC &&
	    sb->s_root &&
	    (sb->s_flags & (SB_BORN | SB_DYING)) == SB_BORN) {
		ret = node_cache_attach(sb);
		if (ret == 0)
			pr_info("node_cache module init success with existing f2fs path=%s\n",
				NODE_CACHE_DATA_PATH);
		else if (ret != -EBUSY)
			pr_err("failed to create node cache from existing f2fs %d\n",
			       ret);
	}

	up_read(&sb->s_umount);
out_put:
	path_put(&path);
}

static int __init node_cache_init(void)
{
	struct sysinfo si = { };
	int cpu, ret;

	spin_lock_init(&nc_mgr.lock);
	nc_mgr.active = NULL;
	nc_mgr.sb = NULL;
	INIT_LIST_HEAD(&nc_mgr.free_list);
	INIT_WORK(&nc_mgr.free_work, node_cache_free_workfn);
	atomic_set(&nc_mgr.live_instances, 0);
	init_waitqueue_head(&nc_mgr.live_waitq);

	si_meminfo(&si);
	total_ram_mb = (unsigned int)(si.totalram >> (20 - PAGE_SHIFT));
	if (total_ram_mb < NODE_CACHE_LOWMEM_RAM_MB) {
		lowmem_mode = true;
		node_cache_max_bytes = NODE_CACHE_LOWMEM_MAX_BYTES;
		reclaim_policy = 1;
	}

	node_cache_slab = kmem_cache_create("node_cache_entry",
					    sizeof(struct node_cache_entry),
					    0, SLAB_RECLAIM_ACCOUNT, NULL);
	if (!node_cache_slab) {
		ret = -ENOMEM;
		goto out_err;
	}

	node_cache_pool = zs_create_pool("node_cache_pool");
	if (!node_cache_pool) {
		ret = -ENOMEM;
		goto err_slab;
	}

	node_cache_buf = alloc_percpu(struct node_cache_percpu_buf);
	if (!node_cache_buf) {
		ret = -ENOMEM;
		goto err_pool;
	}

	for_each_possible_cpu(cpu) {
		struct node_cache_percpu_buf *buf = per_cpu_ptr(node_cache_buf, cpu);

		buf->wrkmem = kvmalloc(LZ4_MEM_COMPRESS, GFP_KERNEL);
		if (!buf->wrkmem) {
			ret = -ENOMEM;
			goto err_percpu;
		}
		buf->dst_buf = kmalloc(PAGE_SIZE, GFP_KERNEL);
		if (!buf->dst_buf) {
			ret = -ENOMEM;
			goto err_percpu;
		}
	}

	node_cache_shrinker.count_objects = node_cache_shrink_count;
	node_cache_shrinker.scan_objects = node_cache_shrink_scan;
	node_cache_shrinker.seeks = DEFAULT_SEEKS;
	ret = register_shrinker(&node_cache_shrinker, "f2fs-node-cache");
	if (ret)
		goto err_percpu;

	ret = sysfs_create_group(kernel_kobj, &node_cache_attr_group);
	if (ret)
		goto err_shrinker;

	ret = register_trace_android_vh_remove_mapping(vh_remove_mapping, NULL);
	if (ret)
		goto err_sysfs;

	ret = register_trace_android_vh_remove_mapping_failed(vh_remove_mapping_failed, NULL);
	if (ret)
		goto err_vh_rm;

	ret = register_trace_android_vh_filemap_get_folio_end(vh_filemap_get_folio_end, NULL);
	if (ret)
		goto err_vh_rm_fail;

	/* Install the last fallible hook before any mount can attach a cache. */
	ret = register_trace_android_vh_put_super(vh_put_super, NULL);
	if (ret)
		goto err_vh_get_folio;

	ret = register_trace_android_vh_do_new_mount_fc(vh_do_new_mount_fc, NULL);
	if (ret)
		goto err_vh_put_super;

	node_cache_try_attach_existing();
	printk("node_cache module insmod success\n");
	return 0;

err_vh_put_super:
	unregister_trace_android_vh_put_super(vh_put_super, NULL);
err_vh_get_folio:
	unregister_trace_android_vh_filemap_get_folio_end(vh_filemap_get_folio_end, NULL);
err_vh_rm_fail:
	unregister_trace_android_vh_remove_mapping_failed(vh_remove_mapping_failed, NULL);
err_vh_rm:
	unregister_trace_android_vh_remove_mapping(vh_remove_mapping, NULL);
	tracepoint_synchronize_unregister();
err_sysfs:
	sysfs_remove_group(kernel_kobj, &node_cache_attr_group);
err_shrinker:
	unregister_shrinker(&node_cache_shrinker);
err_percpu:
	for_each_possible_cpu(cpu) {
		struct node_cache_percpu_buf *buf = per_cpu_ptr(node_cache_buf, cpu);

		kvfree(buf->wrkmem);
		kfree(buf->dst_buf);
	}
	free_percpu(node_cache_buf);
err_pool:
	zs_destroy_pool(node_cache_pool);
err_slab:
	kmem_cache_destroy(node_cache_slab);
out_err:
	pr_err("Unable to init node_cache: %d\n", ret);
	return ret;
}

static void __exit node_cache_exit(void)
{
	struct node_cache_inst *nc;
	int cpu;

	unregister_trace_android_vh_remove_mapping(vh_remove_mapping, NULL);
	unregister_trace_android_vh_remove_mapping_failed(vh_remove_mapping_failed, NULL);
	unregister_trace_android_vh_filemap_get_folio_end(vh_filemap_get_folio_end, NULL);
	unregister_trace_android_vh_do_new_mount_fc(vh_do_new_mount_fc, NULL);
	unregister_trace_android_vh_put_super(vh_put_super, NULL);
	tracepoint_synchronize_unregister();

	sysfs_remove_group(kernel_kobj, &node_cache_attr_group);

	spin_lock(&nc_mgr.lock);
	nc = nc_mgr.active;
	if (nc) {
		nc_mgr.active = NULL;
		nc_mgr.sb = NULL;
		spin_lock(&nc->lock);
		nc->sb = NULL;
		spin_unlock(&nc->lock);
		spin_unlock(&nc_mgr.lock);
		node_cache_put(nc);
	} else {
		spin_unlock(&nc_mgr.lock);
	}

	wait_event(nc_mgr.live_waitq, atomic_read(&nc_mgr.live_instances) == 0);
	flush_work(&nc_mgr.free_work);

	unregister_shrinker(&node_cache_shrinker);

	for_each_possible_cpu(cpu) {
		struct node_cache_percpu_buf *buf = per_cpu_ptr(node_cache_buf, cpu);

		kvfree(buf->wrkmem);
		kfree(buf->dst_buf);
	}
	free_percpu(node_cache_buf);
	zs_destroy_pool(node_cache_pool);
	kmem_cache_destroy(node_cache_slab);
}

module_init(node_cache_init);
module_exit(node_cache_exit);

MODULE_AUTHOR("qiwenjie@xiaomi.com");
MODULE_DESCRIPTION("node cache for f2fs");
MODULE_LICENSE("GPL v2");
MODULE_IMPORT_NS(ANDROID_GKI_VFS_EXPORT_ONLY);
MODULE_IMPORT_NS(VFS_internal_I_am_really_a_filesystem_and_am_NOT_a_driver);
