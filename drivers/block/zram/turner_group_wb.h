// SPDX-License-Identifier: GPL-2.0
/* Lab only. Two independent formats, neither compatible with Xiaomi extents. */
#ifdef TURNER_WB_HOST_TEST
static bool group_wb_lab;
#endif
module_param(group_wb_lab, bool, 0400);
MODULE_PARM_DESC(group_wb_lab, "Enable experimental memcg writeback on disposable test storage");

static u64 group_swap_owner(struct page *page)
{
	struct mem_cgroup *cg;
	u64 serial = 0;

	if (!PageSwapCache(page) || !PageAnon(page))
		return 0;
	rcu_read_lock();
	cg = page_memcg(page);
	if (cg)
		serial = cg->css.serial_nr;
	rcu_read_unlock();
	return serial;
}

/* Caller holds the slot lock. Stale tags on free slots have no size. */
static unsigned int group_bytes(struct zram *zram, u32 i, u64 owner)
{
	if (!owner || zram->table[i].owner_serial != owner ||
	    zram_test_flag(zram, i, ZRAM_SAME) ||
	    zram_test_flag(zram, i, ZRAM_WB) ||
	    zram_test_flag(zram, i, ZRAM_UNDER_WB))
		return 0;
	return zram_get_obj_size(zram, i);
}

#ifdef CONFIG_TURNER_PACKED
#include "turner_packed.h"
#else
/* Caller holds init_lock exclusively, including against sysfs writeback.
 * Copy under the slot lock. Completion checks IDLE for invalidation as usual.
 */
static int group_send(struct zram *zram, u32 i, u64 owner)
{
	struct writeback_batch_pages entry = { .page = zram->writeback_pages, .index = i };
	unsigned long block;
	unsigned int bytes;
	int ret;

	zram_slot_lock(zram, i);
	bytes = group_bytes(zram, i, owner);
	if (!bytes) {
		zram_slot_unlock(zram, i);
		return 0;
	}
	ret = zram_read_from_zspool(zram, entry.page, i);
	if (!ret) {
		zram_set_flag(zram, i, ZRAM_UNDER_WB);
		zram_set_flag(zram, i, ZRAM_IDLE);
	}
	zram_slot_unlock(zram, i);
	if (ret)
		return -EIO;

	block = alloc_block_bdev(zram);
	if (!block) {
		ret = -ENOSPC;
		goto cancel;
	}
	/* Charge all submitted pages, including invalidated or failed I/O. */
	spin_lock(&zram->wb_limit_lock);
	if (!zram->wb_limit_enable || zram->bd_wb_limit < (PAGE_SIZE >> 12)) {
		spin_unlock(&zram->wb_limit_lock);
		free_block_bdev(zram, block);
		ret = -EDQUOT;
		goto cancel;
	}
	zram->bd_wb_limit -= PAGE_SIZE >> 12;
	spin_unlock(&zram->wb_limit_lock);
	ret = wait_for_writeback_batch(zram, block, 1, &entry, true);
	return ret > 0 ? (int)bytes : ret;
cancel:
	zram_slot_lock(zram, i);
	zram_clear_flag(zram, i, ZRAM_UNDER_WB);
	zram_clear_flag(zram, i, ZRAM_IDLE);
	zram_clear_idle_count(zram, i);
	zram_slot_unlock(zram, i);
	return ret;
}

#endif

static int group_flush(struct zram *zram, u64 owner, unsigned int pct)
{
	u64 total = 0, sent = 0, target;
	u64 count = zram->disksize >> PAGE_SHIFT;
	u32 i;
	int ret;

	if (!owner || pct > 100)
		return -EINVAL;
	if (!pct)
		return 0;
	if (!init_done(zram) || !zram->backing_dev || !zram->writeback_pages)
		return -ENODEV;
	if (count > INT_MAX || zram->nr_pages > INT_MAX || PAGE_SIZE != 4096)
		return -EOPNOTSUPP;
	for (i = 0; i < count; i++) {
		if (!(i & 255)) {
			cond_resched();
			if (signal_pending(current))
				return -EINTR;
		}
		zram_slot_lock(zram, i);
		total += group_bytes(zram, i, owner);
		zram_slot_unlock(zram, i);
	}
	target = total * pct / 100;
	for (i = 0; i < count && sent < target;) {
		cond_resched();
		if (signal_pending(current))
			return -EINTR;
#ifdef CONFIG_TURNER_PACKED
		ret = packed_send(zram, &i, count, owner, target - sent);
#else
		ret = group_send(zram, i++, owner);
#endif
		if (ret < 0)
			return ret;
		sent += ret;
	}
	return 0;
}

static int group_parse(const char *buf, size_t n, unsigned int *pct)
{
	unsigned int p = 0;
	size_t i = 0;

	if (n && buf[n - 1] == '\n')
		n--;
	while (i < n && buf[i] >= '0' && buf[i] <= '9') {
		p = p * 10 + buf[i++] - '0';
		if (p > 100)
			return -EINVAL;
	}
	if (!i || n - i != 2 || buf[i] != ' ')
		return -EINVAL;
	if (buf[i + 1] != '1')
		return buf[i + 1] == '0' ? -EOPNOTSUPP : -EINVAL;
	*pct = p;
	return 0;
}

#ifndef TURNER_WB_HOST_TEST
static ssize_t group_swapout(struct kernfs_open_file *of, char *buf,
			     size_t n, loff_t off)
{
	struct cgroup_subsys_state *css = of_css(of);
	struct zram *zram;
	unsigned int pct;
	int ret;

	if (!capable(CAP_SYS_ADMIN) || !css->parent)
		return -EPERM;
	ret = group_parse(buf, n, &pct);
	if (ret)
		return ret;
	if (!mutex_trylock(&zram_index_mutex))
		return -EBUSY;
	zram = idr_find(&zram_index_idr, 0);
	ret = -ENODEV;
	if (zram) {
		ret = -EBUSY;
		if (down_write_trylock(&zram->init_lock)) {
			ret = group_flush(zram, css->serial_nr, pct);
			up_write(&zram->init_lock);
		}
	}
	mutex_unlock(&zram_index_mutex);
	return ret ? ret : n;
}

static struct cftype group_files[] = {
	{ .name = "xswapd.swapout", .flags = CFTYPE_NOT_ON_ROOT, .write = group_swapout },
	{}
};
#endif
