// SPDX-License-Identifier: GPL-2.0
#include "lb.h"

int g_lb_msg_level = 3;
module_param_named(lb_debug, g_lb_msg_level, int, 0644);
MODULE_PARM_DESC(lb_debug, "iorap debug msg level");

bool g_only_collect;
module_param_named(lb_only_collect, g_only_collect, bool, 0644);
MODULE_PARM_DESC(lb_only_collect, "iorap only collect");

bool g_atrace_enable;
module_param_named(lb_atrace_enable, g_atrace_enable, bool, 0644);
MODULE_PARM_DESC(lb_atrace_enable, "iorap atrace enable");

bool g_collect_specify_filetype;
module_param_named(lb_collect_specify_filetype, g_collect_specify_filetype, bool, 0644);
MODULE_PARM_DESC(lb_collect_specify_filetype, "iorap only collect specify filetype enable");

bool g_collect_pinfile = true;
module_param_named(lb_collect_pinfile, g_collect_pinfile, bool, 0644);
MODULE_PARM_DESC(lb_collect_pinfile, "iorap collect pinfile");

bool g_debug_verbose;
module_param_named(lb_debug_verbose, g_debug_verbose, bool, 0644);
MODULE_PARM_DESC(lb_debug_verbose, "iorap debug verbose");

bool g_rlock_expire_interruput_enable = true;
module_param_named(lb_rlock_expire_interruput_enable, g_rlock_expire_interruput_enable, bool, 0644);
MODULE_PARM_DESC(lb_rlock_expire_interruput_enable, "interrupt preread when mmap lock acquire time exceed threshold");

bool g_swapin_expire_interruput_enable = true;
module_param_named(lb_swapin_expire_interruput_enable, g_swapin_expire_interruput_enable, bool, 0644);
MODULE_PARM_DESC(lb_swapin_expire_interruput_enable, "interrupt preread when swapin time exceed threshold");

unsigned long long g_rlock_acquire_threshold = 2000;
module_param_named(lb_rlock_acquire_threshold, g_rlock_acquire_threshold, ullong, 0644);
MODULE_PARM_DESC(lb_rlock_acquire_threshold, "(in us) mmap lock acquire time exceed this threshold will stop preread");

unsigned long long g_swapin_total_time_threshold = 30000;
module_param_named(lb_swapin_total_time_threshold, g_swapin_total_time_threshold, ullong, 0644);
MODULE_PARM_DESC(lb_swapin_total_time_threshold, "(in us) swapin time exceed this threshold will stop preread");

bool g_pte_mark_file_anon_enable = true;
module_param_named(lb_pte_mark_file_anon_enable, g_pte_mark_file_anon_enable, bool, 0644);
MODULE_PARM_DESC(lb_pte_mark_file_anon_enable, "mark pte_segment as anon and file or not");

bool g_pte_fadvise_enable;
module_param_named(lb_pte_fadvise_enable, g_pte_fadvise_enable, bool, 0644);
MODULE_PARM_DESC(lb_pte_fadvise_enable, "fadvise enable or not");

bool g_pte_anon_swapin_enable = true;
module_param_named(lb_pte_anon_swapin_enable, g_pte_anon_swapin_enable, bool, 0644);
MODULE_PARM_DESC(lb_pte_anon_swapin_enable, "anon swapin enable or not");

unsigned int g_pte_max_active_apps = 50;
module_param_named(lb_pte_max_active_apps, g_pte_max_active_apps, uint, 0644);
MODULE_PARM_DESC(lb_pte_max_active_apps, "max active apps");

unsigned int g_max_pte_segment_count = 1638400;
module_param_named(lb_max_pte_segment_count, g_max_pte_segment_count, uint, 0644);
MODULE_PARM_DESC(lb_max_pte_segment_count, "max pte segment count to limit memory usage");

bool g_file_page_reclaim_supported;
module_param_named(lb_file_page_reclaim_supported, g_file_page_reclaim_supported, bool, 0644);
MODULE_PARM_DESC(lb_file_page_reclaim_supported, "precise file-backed page reclaim supported");

bool g_real_timing_supported;
module_param_named(lb_real_timing_supported, g_real_timing_supported, bool, 0644);
MODULE_PARM_DESC(lb_real_timing_supported, "real timing app launch boost supported");

unsigned int g_max_gap_range = 4;
module_param_named(lb_max_gap_range, g_max_gap_range, uint, 0644);
MODULE_PARM_DESC(lb_max_gap_range, "max gap range for file range merge");

unsigned int g_max_merge_range = 128;
module_param_named(lb_max_merge_range, g_max_merge_range, uint, 0644);
MODULE_PARM_DESC(lb_max_merge_range, "max merge range for file range merge");

unsigned int g_max_real_timing_apps = 50;
module_param_named(lb_max_real_timing_apps, g_max_real_timing_apps, uint, 0644);
MODULE_PARM_DESC(lb_max_real_timing_apps, "max number of real timing apps");

unsigned int g_max_file_sequential_apps = 50;
module_param_named(lb_max_file_sequential_apps, g_max_file_sequential_apps, uint, 0644);
MODULE_PARM_DESC(lb_max_file_sequential_apps, "max number of file sequential apps");

bool g_skip_background_readahead_enable;
module_param_named(lb_skip_background_readahead_enable, g_skip_background_readahead_enable, bool, 0644);
MODULE_PARM_DESC(lb_skip_background_readahead_enable, "skip background readahead enable or not");

bool g_background_faultaround_disable;
module_param_named(lb_background_faultaround_disable, g_background_faultaround_disable, bool, 0644);
MODULE_PARM_DESC(lb_background_faultaround_disable, "background fault around disable or not");

struct lb_app_info debug_owner;

static int lb_collect_show(struct seq_file *m, void *v)
{
	struct lb_package_info *pkg;
	int idx;

	seq_printf(m, "iorap version: %u.%u.%u\n",
		   LB_VERSION_MAJOR, LB_VERSION_MINOR, LB_VERSION_PATCH);
	seq_printf(m, "total memory size %lu app_num: %u\n",
		   g_manager->total_memory,
		   g_manager->real_timing_app_num +
		   g_manager->file_sequential_app_num);

	mutex_lock(&g_manager->file_sequential_list_lock);
	if (list_empty(&g_manager->file_sequential_list)) {
		seq_puts(m, "file sequential collect app is empty\n");
	} else {
		seq_printf(m, "file sequential mode aps[%u] list:\n",
			   g_manager->file_sequential_app_num);
		idx = 0;
		list_for_each_entry(pkg, &g_manager->file_sequential_list, list) {
			seq_printf(m, "[%d] app:%s, uid:%d, file num: %d, mm size: %d\n",
				   idx++, pkg->app_info.package_name,
				   pkg->app_info.uid, pkg->seq.file_num,
				   pkg->mem_size);
		}
	}
	mutex_unlock(&g_manager->file_sequential_list_lock);

	seq_printf(m, "real timing mode apps[%u] list:\n",
		   g_manager->real_timing_app_num);
	mutex_lock(&g_manager->real_timing_list_lock);
	if (list_empty(&g_manager->real_timing_list)) {
		seq_puts(m, "file sequential collect app  is empty\n");
	} else {
		idx = 0;
		list_for_each_entry(pkg, &g_manager->real_timing_list, list) {
			seq_printf(m, "[%d] app:%s, uid:%d, file num: %d, mm size: %d\n",
				   idx++, pkg->app_info.package_name,
				   pkg->app_info.uid, pkg->rt.file_num,
				   pkg->mem_size);
		}
	}
	mutex_unlock(&g_manager->real_timing_list_lock);

	return 0;
}

static int lb_collect_file_open(struct inode *inode, struct file *file)
{
	return single_open(file, lb_collect_show, NULL);
}

static const struct proc_ops lb_collect_file_fops = {
	.proc_open = lb_collect_file_open,
	.proc_read = seq_read,
	.proc_lseek = seq_lseek,
	.proc_release = single_release,
};

static int lb_hot_collect_show(struct seq_file *m, void *v)
{
	s64 cnt = atomic64_read(&g_hot_mps.total_count);
	s64 div = cnt > 1 ? cnt : 1;
	s64 min_t = g_hot_mps.min_swapin_time == LLONG_MAX ? 0 : g_hot_mps.min_swapin_time;
	unsigned int seg_cnt = atomic_read(&g_hot_mps.seg_count);
	unsigned int rec_cnt = atomic_read(&g_hot_mps.rec_count);
	struct mps_record *rec;
	int idx;

	seq_printf(m,
		   "######################################################################\n"
		   "min_swapin, time: %lld, app: %s\n"
		   "max_swapin, time: %lld, app: %s\n"
		   "avg time, rlock: %lld, swapin: %lld, fadvise: %lld, total: %lld, total count: %lld\n"
		   "interrupt, by ioctl: %lld, by rlock: %lld, by swapin: %lld\n"
		   "memory usage, pte_segment: %u (%luMB), pte_record: %u (%luMB)\n"
		   "######################################################################\n",
		   min_t, g_hot_mps.min_swapin_app,
		   g_hot_mps.max_swapin_time, g_hot_mps.max_swapin_app,
		   atomic64_read(&g_hot_mps.total_rlock_time) / div,
		   atomic64_read(&g_hot_mps.total_swapin_time) / div,
		   atomic64_read(&g_hot_mps.total_fadvise_time) / div,
		   atomic64_read(&g_hot_mps.total_time) / div,
		   cnt,
		   atomic64_read(&g_hot_mps.interrupt_by_ioctl),
		   atomic64_read(&g_hot_mps.interrupt_by_rlock),
		   atomic64_read(&g_hot_mps.interrupt_by_swapin),
		   seg_cnt, ((unsigned long)seg_cnt * sizeof(struct mps_pte_seg)) >> 20,
		   rec_cnt, ((unsigned long)rec_cnt * sizeof(struct mps_record)) >> 20);

	spin_lock(&g_hot_mps.lock);
	if (list_empty(&g_hot_mps.record_list)) {
		seq_puts(m, "g_hot_record_list_user0 is empty\n");
	} else {
		seq_printf(m, "snapshot: %u prepage: %u err: %u\n",
			   g_hot_mps.active_apps, g_hot_mps.prepage_cnt,
			   g_hot_mps.err_cnt);
		seq_printf(m, "anon: %llu pre_anon: %llu file: %llu pre_file: %llu\n",
			   g_hot_mps.total_anon_pages,
			   g_hot_mps.total_pre_anon_pages,
			   g_hot_mps.total_file_pages,
			   g_hot_mps.total_pre_file_pages);
		idx = 0;
		list_for_each_entry(rec, &g_hot_mps.record_list, list) {
			seq_printf(m, "[%d] uid:%d pid:%d , segs %u pages %u %u pre %u %u hit %u %u, refer/active: %u/%u\n",
				   idx++, rec->uid, rec->tgid, rec->nr_segs,
				   rec->anon_pages, rec->file_pages,
				   rec->pre_anon_pages, rec->pre_file_pages,
				   rec->hit_anon, rec->hit_file,
				   rec->young_ref_pages, rec->active_pages);
		}
	}
	spin_unlock(&g_hot_mps.lock);
	return 0;
}

static int lb_hot_collect_file_open(struct inode *inode, struct file *file)
{
	return single_open(file, lb_hot_collect_show, NULL);
}

static const struct proc_ops lb_hot_collect_file_fops = {
	.proc_open = lb_hot_collect_file_open,
	.proc_read = seq_read,
	.proc_lseek = seq_lseek,
	.proc_release = single_release,
};

static int mi_lb_create_proc(void)
{
	struct proc_dir_entry *dir;

	dir = proc_mkdir("iorap_node", NULL);
	if (!dir) {
		lb_err("proc_mkdir failed\n");
		return -ENOMEM;
	}

	if (!proc_create("collect", 0, dir, &lb_collect_file_fops)) {
		remove_proc_entry("iorap_node", NULL);
		lb_err("proc_create lb_collect failed\n");
		return -ENOMEM;
	}

	if (!proc_create("hot_collect", 0, dir, &lb_hot_collect_file_fops)) {
		remove_proc_entry("collect", dir);
		remove_proc_entry("iorap_node", NULL);
		lb_err("proc_create lb_hot_collect failed\n");
		return -ENOMEM;
	}

	return 0;
}

int mi_lb_dbg_init(void)
{
	int ret;

	ret = mi_lb_create_proc();
	if (ret) {
		lb_err("lb_create_proc failed\n");
		return ret;
	}
	return 0;
}
