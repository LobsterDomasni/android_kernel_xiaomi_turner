// SPDX-License-Identifier: GPL-2.0
#include "lb.h"
#include <trace/hooks/sched.h>
#include <uapi/linux/fadvise.h>

struct lb_hot_mps g_hot_mps;

static struct mps_pte_seg *mps_alloc_seg(struct lb_hot_mps *mps)
{
	struct mps_pte_seg *seg;

	if ((unsigned int)atomic_read(&mps->seg_count) >= g_max_pte_segment_count)
		return NULL;

	seg = kmem_cache_alloc(mps->seg_cache, GFP_NOWAIT | __GFP_ZERO);
	if (!seg)
		return NULL;

	atomic_inc(&mps->seg_count);
	return seg;
}

static void mps_free_seg(struct lb_hot_mps *mps, struct mps_pte_seg *seg)
{
	atomic_dec(&mps->seg_count);
	kmem_cache_free(mps->seg_cache, seg);
}

static struct mps_pte_seg *mps_rec_load_seg(struct mps_record *rec,
					    unsigned long idx, int type)
{
	struct xarray *xa = &rec->xa[type];
	struct mps_pte_seg *seg;
	int ret;

	seg = xa_load(xa, idx);
	if (seg) {
		rec->cached_seg = seg;
		rec->cached_idx = idx;
		rec->cached_type = type;
		return seg;
	}

	seg = mps_alloc_seg(rec->mps);
	if (!seg) {
		lb_err("alloc seg failed");
		return NULL;
	}

	ret = xa_insert(xa, idx, seg, GFP_NOWAIT);
	if (ret) {
		mps_free_seg(rec->mps, seg);
		lb_err("insert seg failed");
		return NULL;
	}

	rec->nr_segs++;
	rec->cached_seg = seg;
	rec->cached_idx = idx;
	rec->cached_type = type;
	return seg;
}

static void mps_delayed_free_rec(struct rcu_head *rcu)
{
	struct mps_record *rec = container_of(rcu, struct mps_record, rcu);
	struct lb_hot_mps *mps = rec->mps;
	struct mps_pte_seg *seg;
	unsigned long index;

	mmdrop(rec->mm);

	xa_for_each(&rec->xa[0], index, seg) {
		mps_free_seg(mps, seg);
		xa_erase(&rec->xa[0], index);
	}
	xa_for_each(&rec->xa[1], index, seg) {
		mps_free_seg(mps, seg);
		xa_erase(&rec->xa[1], index);
	}

	kfree(rec);
	atomic_dec(&mps->rec_count);
}

static inline void mps_put_record(struct mps_record *rec)
{
	if (atomic_dec_and_test(&rec->refcnt))
		call_rcu(&rec->rcu, mps_delayed_free_rec);
}

static void mps_unlink_rec_locked(struct mm_struct *mm)
{
	struct mps_record *rec;

	rec = xa_load(&g_hot_mps.record_xa, (unsigned long)mm);
	if (!rec || rec->mm != mm)
		return;

	g_hot_mps.total_pre_anon_pages += rec->pre_anon_pages;
	g_hot_mps.total_pre_file_pages += rec->pre_file_pages;
	g_hot_mps.active_apps--;
	list_del(&rec->list);
	xa_erase(&g_hot_mps.record_xa, (unsigned long)mm);
	mps_put_record(rec);
}

static int mps_link_rec(struct mps_record *rec)
{
	int ret;

	spin_lock(&g_hot_mps.lock);
	if (g_hot_mps.active_apps >= g_pte_max_active_apps &&
	    !list_empty(&g_hot_mps.record_list)) {
		struct mps_record *oldest =
			list_last_entry(&g_hot_mps.record_list,
					struct mps_record, list);
		lb_dbg("shrink app, uid: %u, pid: %u", oldest->uid, oldest->tgid);
		mps_unlink_rec_locked(oldest->mm);
	}

	ret = xa_insert(&g_hot_mps.record_xa, (unsigned long)rec->mm, rec,
			GFP_NOWAIT);
	if (ret) {
		lb_err("insert mps_rec encounter: %d", ret);
		spin_unlock(&g_hot_mps.lock);
		return ret;
	}

	atomic_inc(&rec->refcnt);
	list_add(&rec->list, &g_hot_mps.record_list);
	g_hot_mps.active_apps++;
	spin_unlock(&g_hot_mps.lock);
	return 0;
}

static struct mps_record *mps_alloc_record(struct mm_struct *mm,
					   pid_t tgid, uid_t uid)
{
	struct mps_record *rec;

	rec = kzalloc(sizeof(*rec), GFP_NOWAIT);
	if (!rec) {
		lb_err("alloc mps_rec %u failed", tgid);
		return NULL;
	}

	atomic_inc(&g_hot_mps.rec_count);
	rec->tgid = tgid;
	rec->uid = uid;
	xa_init(&rec->xa[0]);
	xa_init(&rec->xa[1]);
	mutex_init(&rec->rec_lock);
	atomic_set(&rec->refcnt, 1);
	rec->mps = &g_hot_mps;
	rec->mm = mm;
	rec->create_jiffies = jiffies;

	mmgrab(mm);
	if (mps_link_rec(rec)) {
		mmdrop(mm);
		lb_err("mps_rec %u can not link", tgid);
		kfree(rec);
		atomic_dec(&g_hot_mps.rec_count);
		return NULL;
	}

	return rec;
}

static struct mps_record *mps_find_check_record(struct mps_record *rec,
						pid_t tgid, uid_t uid)
{
	if (!rec)
		return NULL;

	if (rec->tgid != tgid || rec->uid != uid) {
		lb_err("mps_rec %u %d not equal task %u %u",
		       rec->tgid, rec->uid, tgid, uid);
		mps_put_record(rec);
		return NULL;
	}
	return rec;
}

static struct mps_record *mps_find_get_record(pid_t pid, bool create)
{
	struct task_struct *task;
	struct mm_struct *mm;
	struct mps_record *rec;
	pid_t tgid;
	uid_t uid;

	task = get_pid_task(find_vpid(pid), PIDTYPE_PID);
	if (!task) {
		lb_err("get_pid_task %u failed", pid);
		return NULL;
	}

	mm = get_task_mm(task);
	if (!mm) {
		put_task_struct(task);
		return NULL;
	}

	tgid = task->tgid;
	rcu_read_lock();
	uid = __kuid_val(task_uid(task));
	rcu_read_unlock();

	spin_lock(&g_hot_mps.lock);
	rec = xa_load(&g_hot_mps.record_xa, (unsigned long)mm);
	if (rec && rec->mm == mm) {
		if (!atomic_inc_not_zero(&rec->refcnt))
			rec = NULL;
	} else {
		rec = NULL;
	}
	spin_unlock(&g_hot_mps.lock);

	if (create) {
		if (rec) {
			mps_put_record(rec);
			rec = NULL;
		} else {
			rec = mps_alloc_record(mm, tgid, uid);
		}
	} else {
		rec = mps_find_check_record(rec, tgid, uid);
	}

	mmput(mm);
	put_task_struct(task);
	return rec;
}

static int mps_hot_pte_range(pmd_t *pmd, unsigned long addr,
			     unsigned long end, struct mm_walk *walk)
{
	struct mps_record *rec = walk->private;
	struct vm_area_struct *vma = walk->vma;
	pte_t *ptep;
	spinlock_t *ptl;
	u32 count = 0;
	int type = 0;
	int ret = 0;

	if (pmd_trans_huge(*pmd) || pmd_devmap(*pmd))
		return 0;

	if (!g_pte_anon_swapin_enable && !vma->vm_file)
		return 0;
	if (!g_pte_fadvise_enable && vma->vm_file)
		return 0;

	if (g_pte_mark_file_anon_enable && vma->vm_file)
		type = 1;

	ptep = pte_offset_map_lock(vma->vm_mm, pmd, addr, &ptl);
	if (!ptep)
		return 0;

	for (; addr != end; ptep++, addr += PAGE_SIZE) {
		pte_t ptent = READ_ONCE(*ptep);
		struct page *page;
		struct mps_pte_seg *seg;
		unsigned long idx;
		bool record = false;

		if (!pte_present(ptent))
			continue;

		page = vm_normal_page(vma, addr, ptent);
		if (!page)
			continue;

		if (PageActive(page)) {
			rec->active_pages++;
			record = true;
		} else if (pte_young(ptent)) {
			rec->young_pages++;
			if (PageReferenced(page)) {
				rec->young_ref_pages++;
				rec->ref_pages++;
				record = true;
			}
		} else if (PageReferenced(page)) {
			rec->ref_pages++;
		}

		if (!record)
			continue;

		idx = addr >> PMD_SHIFT;
		if (rec->cached_seg && rec->cached_idx == idx &&
		    rec->cached_type == type) {
			seg = rec->cached_seg;
		} else {
			seg = mps_rec_load_seg(rec, idx, type);
			if (!seg) {
				ret = -ENOMEM;
				break;
			}
		}

		__set_bit((addr >> PAGE_SHIFT) & (LB_SEG_BITS - 1), seg->bitmap);
		count++;
	}

	pte_unmap_unlock(ptep, ptl);

	if (vma->vm_file)
		rec->file_pages += count;
	else
		rec->anon_pages += count;

	return ret;
}

int mi_lb_dealwith_pte_snapshot_cmd(struct lb_app_info *app_info)
{
	struct mps_record *rec;
	struct mm_struct *mm;
	struct vm_area_struct *vma;
	const struct mm_walk_ops walk_ops = {
		.pmd_entry = mps_hot_pte_range,
	};
	int ret = 0;

	lb_dbg("uid: %d, pid: %d, packagename: %s",
	       app_info->uid, app_info->pid, app_info->package_name);

	rec = mps_find_get_record(app_info->pid, true);
	if (!rec) {
		lb_err("mps_rec %u maybe has snapshot", app_info->pid);
		return 0;
	}

	mutex_lock(&rec->rec_lock);
	mm = rec->mm;
	if (!mmget_not_zero(mm)) {
		mutex_unlock(&rec->rec_lock);
		mps_put_record(rec);
		return -ESRCH;
	}
	{
	VMA_ITERATOR(vmi, mm, 0);
	mmap_read_lock(mm);
	for_each_vma(vmi, vma) {
		if (!vma->vm_file && (vma->vm_end >> 32) == 0)
			continue;
		if (vma->vm_flags & (VM_PFNMAP | VM_MIXEDMAP))
			continue;
		ret = walk_page_range(mm, vma->vm_start, vma->vm_end,
				      &walk_ops, rec);
		if (ret)
			break;
	}
	}
	mmap_read_unlock(mm);
	mmput(mm);

	spin_lock(&g_hot_mps.lock);
	g_hot_mps.total_anon_pages += rec->anon_pages;
	g_hot_mps.total_file_pages += rec->file_pages;
	spin_unlock(&g_hot_mps.lock);

	mutex_unlock(&rec->rec_lock);
	mps_put_record(rec);
	if (ret)
		g_hot_mps.err_cnt++;
	return ret;
}

struct mps_swapin_ctx {
	struct mps_record *rec;
	struct vm_area_struct *vma;
};

static int mps_swapin_walk_pmd_entry(pmd_t *pmd, unsigned long addr,
				     unsigned long end, struct mm_walk *walk)
{
	struct mps_swapin_ctx *ctx = walk->private;
	struct mps_record *rec = ctx->rec;
	struct vm_area_struct *vma = ctx->vma;
	pte_t *ptep = NULL;
	spinlock_t *ptl = NULL;

	for (; addr < end; addr += PAGE_SIZE) {
		pte_t ptent;
		swp_entry_t entry;
		struct page *page;

		if (!ptep) {
			ptep = pte_offset_map_lock(vma->vm_mm, pmd, addr, &ptl);
			if (!ptep)
				break;
		} else {
			ptep++;
		}

		ptent = READ_ONCE(*ptep);
		if (pte_none(ptent) || pte_present(ptent))
			continue;

		entry = pte_to_swp_entry(ptent);
		if (non_swap_entry(entry))
			continue;

		pte_unmap_unlock(ptep, ptl);
		ptep = NULL;

		page = read_swap_cache_async(entry, GFP_HIGHUSER_MOVABLE,
					     vma, addr, NULL);
		if (page) {
			put_page(page);
			rec->pre_anon_pages++;
		}
	}

	if (ptep)
		pte_unmap_unlock(ptep, ptl);
	return 0;
}

static int mps_rec_prepage_seg_range(struct mps_record *rec,
				     unsigned long start, unsigned long end,
				     u32 mode_flags)
{
	struct lb_hot_mps *mps = rec->mps;
	struct mm_struct *mm = rec->mm;
	struct vm_area_struct *vma;
	struct file *file = NULL;
	loff_t offset = 0;
	bool rlock_expired = false;
	s64 now_us, delta_us;
	int ret = 0;

	if (!mmget_not_zero(mm))
		return -ESRCH;
	rec->rlock_start_us = ktime_to_us(ktime_get());
	mmap_read_lock(mm);
	now_us = ktime_to_us(ktime_get());
	delta_us = now_us - rec->rlock_start_us;
	if (g_rlock_expire_interruput_enable &&
	    delta_us > (s64)g_rlock_acquire_threshold) {
		rlock_expired = true;
		rec->interrupted = 1;
		atomic64_inc(&mps->interrupt_by_rlock);
	}
	rec->rlock_total_us += delta_us;

	vma = find_vma(mm, start);
	if (!vma || start < vma->vm_start || start >= end || (vma->vm_flags & (VM_PFNMAP | VM_MIXEDMAP)))
		goto out_unlock;

	if (vma->vm_file) {
		if (!(mode_flags & 0x20))
			goto out_unlock;
		if (end > vma->vm_end)
			end = vma->vm_end;
		if (atomic_long_inc_not_zero(&vma->vm_file->f_count)) {
			file = vma->vm_file;
			offset = (start - vma->vm_start) +
				 ((loff_t)vma->vm_pgoff << PAGE_SHIFT);
		}
	} else {
		if (!(mode_flags & 0x10) || rlock_expired)
			goto out_unlock;
		if (end > vma->vm_end)
			end = vma->vm_end;
		{
			struct mps_swapin_ctx ctx = {
				.rec = rec,
				.vma = vma,
			};
			const struct mm_walk_ops walk_ops = {
				.pmd_entry = mps_swapin_walk_pmd_entry,
			};

			rec->swapin_start_us = ktime_to_us(ktime_get());
			ret = walk_page_range(mm, start, end, &walk_ops, &ctx);
			if (ret > 0)
				ret = 0;
			rec->swapin_total_us +=
				ktime_to_us(ktime_get()) - rec->swapin_start_us;
		}
	}

out_unlock:
	mmap_read_unlock(mm);
	mmput(mm);

	if (file) {
		size_t len = end - start;

		if (g_atrace_enable) {
			char path[LB_APP_NAME_LEN];
			char *p = file_path(file, path, sizeof(path));

			if (!IS_ERR(p))
				lb_dbg("pre_hot_file:%s [0x%lld 0x%lld]",
				       p, (s64)offset, (s64)(offset + len));
		}

		rec->fadvise_start_us = ktime_to_us(ktime_get());
		ret = vfs_fadvise(file, offset, len, POSIX_FADV_WILLNEED);
		if (!ret)
			rec->pre_file_pages += len >> PAGE_SHIFT;
		fput(file);
		rec->fadvise_total_us +=
			ktime_to_us(ktime_get()) - rec->fadvise_start_us;
	}

	return ret;
}

static int mps_rec_prepage(struct mps_record *rec)
{
	struct lb_hot_mps *mps = rec->mps;
	u32 anon_limit = rec->anon_pages;
	u32 file_limit = rec->file_pages;
	u32 mode_flags = 0x30;
	int ret = 0;
	int pass;

	rec->pre_anon_pages = 0;
	rec->pre_file_pages = 0;
	rec->preread_start_us = ktime_to_us(ktime_get());

	for (pass = 0; pass < 2; pass++) {
		struct mps_pte_seg *seg;
		unsigned long idx;

		if (pass == 1 &&
		    !(g_pte_mark_file_anon_enable && g_pte_fadvise_enable))
			break;

		xa_for_each(&rec->xa[pass], idx, seg) {
			unsigned int bit, next_zero;

			if (rec->interrupted)
				goto done;

			for (bit = find_next_bit(seg->bitmap, LB_SEG_BITS, 0);
			     bit < LB_SEG_BITS;
			     bit = find_next_bit(seg->bitmap, LB_SEG_BITS,
						 next_zero + 1)) {
				unsigned long start, end;

				next_zero = find_next_zero_bit(seg->bitmap,
							       LB_SEG_BITS,
							       bit + 1);
				if (bit >= next_zero || rec->interrupted)
					break;

				start = (idx << PMD_SHIFT) +
					((unsigned long)bit << PAGE_SHIFT);
				end = (idx << PMD_SHIFT) +
				      ((unsigned long)next_zero << PAGE_SHIFT);
				ret = mps_rec_prepage_seg_range(rec, start, end,
								mode_flags);
				if (ret)
					break;
			}

			if (rec->pre_anon_pages >= anon_limit)
				mode_flags &= ~0x10U;
			if (rec->pre_file_pages >= file_limit)
				mode_flags &= ~0x20U;

			if (ret == -ENOMEM || !(mode_flags & 0x30U))
				break;

			if (g_swapin_expire_interruput_enable) {
				s64 elapsed = ktime_to_us(ktime_get()) -
					      rec->preread_start_us;
				if (elapsed > (s64)g_swapin_total_time_threshold) {
					rec->interrupted = 1;
					atomic64_inc(&mps->interrupt_by_swapin);
					goto done;
				}
			}
		}
	}

done:
	rec->preread_total_us +=
		ktime_to_us(ktime_get()) - rec->preread_start_us;
	lb_dbg("mps_rec %u ret %d prepage %u %u seg %u, rlock: %lld, swapin: %lld, fadvise: %lld, total: %lld, interrupt: %d",
	       rec->tgid, ret, rec->pre_anon_pages, rec->pre_file_pages,
	       rec->nr_segs, rec->rlock_total_us, rec->swapin_total_us,
	       rec->fadvise_total_us, rec->preread_total_us, rec->interrupted);
	return ret;
}

int mi_lb_dealwith_pte_preread_cmd(struct lb_app_info *app_info)
{
	struct mps_record *rec;
	struct mm_struct *mm;
	int ret;

	lb_dbg("uid: %d, pid: %d, packagename: %s",
	       app_info->uid, app_info->pid, app_info->package_name);

	rec = mps_find_get_record(app_info->pid, false);
	if (!rec) {
		lb_err("mps_rec %u maybe no snapshot", app_info->pid);
		return 0;
	}

	mutex_lock(&rec->rec_lock);
	ret = mps_rec_prepage(rec);

	spin_lock(&g_hot_mps.lock);
	g_hot_mps.prepage_cnt++;
	spin_unlock(&g_hot_mps.lock);
	mutex_unlock(&rec->rec_lock);

	if (rec->preread_total_us < g_hot_mps.min_swapin_time) {
		g_hot_mps.min_swapin_time = rec->preread_total_us;
		memcpy(g_hot_mps.min_swapin_app, app_info->package_name,
		       LB_APP_NAME_LEN);
	}
	if (rec->preread_total_us > g_hot_mps.max_swapin_time) {
		g_hot_mps.max_swapin_time = rec->preread_total_us;
		memcpy(g_hot_mps.max_swapin_app, app_info->package_name,
		       LB_APP_NAME_LEN);
	}

	atomic64_add(rec->rlock_total_us, &g_hot_mps.total_rlock_time);
	atomic64_add(rec->swapin_total_us, &g_hot_mps.total_swapin_time);
	atomic64_add(rec->fadvise_total_us, &g_hot_mps.total_fadvise_time);
	atomic64_add(rec->preread_total_us, &g_hot_mps.total_time);
	atomic64_inc(&g_hot_mps.total_count);

	mm = rec->mm;
	spin_lock(&g_hot_mps.lock);
	if (xa_load(&g_hot_mps.record_xa, (unsigned long)mm) == rec)
		mps_unlink_rec_locked(mm);
	spin_unlock(&g_hot_mps.lock);
	mps_put_record(rec);

	if (ret)
		g_hot_mps.err_cnt++;
	return ret;
}

int mi_lb_dealwith_pte_interrupt_cmd(struct lb_app_info *app_info)
{
	struct mps_record *rec;
	struct mm_struct *mm;

	lb_dbg("uid: %d, pid: %d, packagename: %s",
	       app_info->uid, app_info->pid, app_info->package_name);

	rec = mps_find_get_record(app_info->pid, false);
	if (!rec) {
		lb_err("mps_rec %u maybe no snapshot", app_info->pid);
		return -ENOENT;
	}

	lb_dbg("uid: %d, pid: %d, packagename: %s, interrupt preread",
	       app_info->uid, app_info->pid, app_info->package_name);

	rec->interrupted = 1;
	atomic64_inc(&g_hot_mps.interrupt_by_ioctl);

	mm = rec->mm;
	spin_lock(&g_hot_mps.lock);
	if (xa_load(&g_hot_mps.record_xa, (unsigned long)mm) == rec)
		mps_unlink_rec_locked(mm);
	spin_unlock(&g_hot_mps.lock);
	mps_put_record(rec);
	return 0;
}

int mi_lb_dealwith_pte_clean_cmd(struct lb_app_info *app_info)
{
	struct mps_record *rec, *tmp;

	spin_lock(&g_hot_mps.lock);
	list_for_each_entry_safe(rec, tmp, &g_hot_mps.record_list, list) {
		if (rec->tgid == app_info->pid && rec->uid == app_info->uid) {
			mps_unlink_rec_locked(rec->mm);
			break;
		}
	}
	spin_unlock(&g_hot_mps.lock);
	return 0;
}

static void mps_rec_mmput_hook(void *data, struct mm_struct *mm)
{
	if (!mm)
		return;
	spin_lock(&g_hot_mps.lock);
	mps_unlink_rec_locked(mm);
	spin_unlock(&g_hot_mps.lock);
}

int lb_hot_init(void)
{
	lb_info("init");
	memset(&g_hot_mps, 0, sizeof(g_hot_mps));
	spin_lock_init(&g_hot_mps.lock);

	g_hot_mps.seg_cache = kmem_cache_create("pte_segment",
						sizeof(struct mps_pte_seg),
						8, SLAB_ACCOUNT, NULL);
	if (!g_hot_mps.seg_cache)
		return -ENOMEM;

	INIT_LIST_HEAD(&g_hot_mps.record_list);
	xa_init(&g_hot_mps.record_xa);
	atomic_set(&g_hot_mps.seg_count, 0);
	atomic_set(&g_hot_mps.rec_count, 0);
	g_hot_mps.min_swapin_time = LLONG_MAX;

	register_trace_android_vh_mmput_mm(mps_rec_mmput_hook, NULL);
	return 0;
}

void lb_hot_exit(void)
{
	struct mps_record *rec, *tmp;

	lb_info("exit");
	unregister_trace_android_vh_mmput_mm(mps_rec_mmput_hook, NULL);

	spin_lock(&g_hot_mps.lock);
	list_for_each_entry_safe(rec, tmp, &g_hot_mps.record_list, list)
		mps_unlink_rec_locked(rec->mm);
	spin_unlock(&g_hot_mps.lock);

	rcu_barrier();
	kmem_cache_destroy(g_hot_mps.seg_cache);
}
