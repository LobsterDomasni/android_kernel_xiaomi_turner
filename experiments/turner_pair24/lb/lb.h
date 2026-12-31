/* SPDX-License-Identifier: GPL-2.0 */
#ifndef _MI_LB_H
#define _MI_LB_H

#include <linux/atomic.h>
#include <linux/bitmap.h>
#include <linux/cgroup.h>
#include <linux/device.h>
#include <linux/fs.h>
#include <linux/file.h>
#include <linux/ioctl.h>
#include <linux/jiffies.h>
#include <linux/kthread.h>
#include <linux/ktime.h>
#include <linux/list.h>
#include <linux/list_sort.h>
#include <linux/magic.h>
#include <linux/mm.h>
#include <linux/mmap_lock.h>
#include <linux/module.h>
#include <linux/moduleparam.h>
#include <linux/mutex.h>
#include <linux/page-flags.h>
#include <linux/pagewalk.h>
#include <linux/pid.h>
#include <linux/proc_fs.h>
#include <linux/rcupdate.h>
#include <linux/sched.h>
#include <linux/sched/mm.h>
#include <linux/sched/rt.h>
#include <linux/seq_file.h>
#include <linux/slab.h>
#include <linux/spinlock.h>
#include <linux/string.h>
#include <linux/swap.h>
#include <linux/swapops.h>
#include <linux/uaccess.h>
#include <linux/wait.h>
#include <linux/workqueue.h>
#include <linux/xarray.h>

#define LB_VERSION_MAJOR	3
#define LB_VERSION_MINOR	0
#define LB_VERSION_PATCH	0
#define LB_VERSION_CODE		((LB_VERSION_MAJOR << 16) | (LB_VERSION_MINOR << 8) | LB_VERSION_PATCH)

#define LB_APP_NAME_LEN		256
#define LB_MAX_COLLECT_PIDS	5
#define LB_MAX_COLLECT_FILES	2048
#define LB_MAX_ENTRIES		(43 * 1024)
#define LB_MAX_EXTRA_ENTRIES	(43 * 2048)
#define LB_MAX_PREREAD_BUF	(10 * 1024 * 1024)
#define LB_MEM_WARN_LIMIT	(5 * 1024 * 1024)
#define LB_MAX_FILE_SIZE	0x80000000ULL

#define LB_CMD_COLLECT_START	1
#define LB_CMD_COLLECT_FINISH	3
#define LB_CMD_COLLECT_ABORT	4

#define LB_IOC_MAGIC		'L'

struct lb_app_info {
	int uid;
	int pid;
	char package_name[LB_APP_NAME_LEN];
};

struct lb_package_cmd {
	bool is_real_timing;
	struct lb_app_info app_info;
};

struct lb_preread_size_cmd {
	struct lb_package_cmd pkg_cmd;
	size_t buf_size;
};

struct lb_preread_info_cmd {
	struct lb_package_cmd pkg_cmd;
	size_t buf_size;
	u32 file_num;
	u32 paths_buffer_size;
	u32 mtime_buffer_size;
	u32 range_num;
	u32 ranges_buffer_size;
	u32 pad;
	char data[];
};

#define LB_IOCTL_COLLECT_START		_IOWR(LB_IOC_MAGIC, 1, struct lb_app_info)
#define LB_IOCTL_CLEAR			_IOWR(LB_IOC_MAGIC, 3, struct lb_app_info)
#define LB_IOCTL_COLLECT_FINISH		_IOWR(LB_IOC_MAGIC, 5, struct lb_app_info)
#define LB_IOCTL_COLLECT_ABORT		_IOWR(LB_IOC_MAGIC, 6, struct lb_app_info)
#define LB_IOCTL_GET_PREREAD_SIZE	_IOWR(LB_IOC_MAGIC, 7, struct lb_app_info)
#define LB_IOCTL_GET_PREREAD_INFO	_IOWR(LB_IOC_MAGIC, 8, struct lb_app_info)
#define LB_IOCTL_PTE_SNAPSHOT		_IOWR(LB_IOC_MAGIC, 16, struct lb_app_info)
#define LB_IOCTL_PTE_PREREAD		_IOWR(LB_IOC_MAGIC, 17, struct lb_app_info)
#define LB_IOCTL_PTE_INTERRUPT		_IOWR(LB_IOC_MAGIC, 19, struct lb_app_info)
#define LB_IOCTL_GET_VERSION		_IOR(LB_IOC_MAGIC, 20, u32)

struct lb_file_seq_preread_item {
	struct timespec64 i_mtime;
	unsigned long i_ino;
	unsigned long nr_pages;
	char path[LB_APP_NAME_LEN];
	u32 bitmap_longs;
	u32 pad;
	unsigned long bitmap[];
};

struct lb_real_timing_range {
	u16 file_index;
	u16 pad;
	u32 start;
	u32 end;
};

struct lb_dex_bitmap {
	u32 bitmap_longs;
	unsigned long *bitmap;
};

struct lb_file_info {
	struct list_head list;
	u32 age;
	unsigned long i_ino;
	dev_t s_dev;
	char *path;
	struct timespec64 i_mtime;
	unsigned long reserved;
	unsigned long nr_pages;
	bool touched;
	bool valid;
	u32 mem_size;
	u32 bitmap_longs;
	unsigned long *bitmap;
};

struct lb_package_info {
	struct list_head list;
	union {
		struct {
			struct list_head file_list;
			u32 file_num;
		} seq;
		struct {
			u32 file_num;
			u32 mtime_buffer_size;
			u32 paths_buffer_size;
			u32 *i_mtime_buffer;
			char *file_paths;
			u32 range_num;
			u32 ranges_buffer_size;
			struct lb_real_timing_range *ranges;
			struct lb_dex_bitmap dex_bitmaps[3];
		} rt;
	};
	struct lb_app_info app_info;
	u32 mem_size;
	bool is_cleared;
	bool is_real_timing;
	bool dex_bitmap_enable;
	atomic_t refcnt;
};

struct lb_collected_file {
	unsigned long i_ino;
	dev_t s_dev;
	struct file *file;
};

struct lb_page_entry {
	struct file *file;
	pgoff_t pgoff;
	u32 nr_pages;
};

struct lb_manager {
	spinlock_t lock;
	struct mutex file_sequential_list_lock;
	struct mutex real_timing_list_lock;
	struct task_struct *compiler_thread;
	char path_buf[4096];
	struct list_head file_sequential_list;
	struct list_head real_timing_list;
	struct lb_collected_file collected_files[LB_MAX_COLLECT_FILES];
	u16 collected_num;
	struct lb_page_entry *entries;
	u32 entries_num;
	struct lb_page_entry *extra_entries;
	u32 extra_entries_num;
	wait_queue_head_t compiler_wait;
	struct mutex compiler_lock;
	struct mutex clear_lock;
	struct delayed_work compile_work;
	unsigned long total_memory;
	unsigned long collect_start_jiffies;
	u8 real_timing_app_num;
	u8 file_sequential_app_num;
};

struct lb_active_package {
	struct lb_package_info *pkg;
	u32 pid_count;
	bool match_tgid;
	pid_t pids[LB_MAX_COLLECT_PIDS];
};

struct lb_hot_mps {
	spinlock_t lock;
	struct kmem_cache *seg_cache;
	struct list_head record_list;
	struct xarray record_xa;
	atomic_t seg_count;
	atomic_t rec_count;
	u32 active_apps;
	u32 prepage_cnt;
	u32 pad_stat;
	u32 err_cnt;
	u64 total_anon_pages;
	u64 total_pre_anon_pages;
	u64 total_file_pages;
	u64 total_pre_file_pages;
	char file_path_buf[LB_APP_NAME_LEN];
	s64 max_swapin_time;
	char max_swapin_app[LB_APP_NAME_LEN];
	s64 min_swapin_time;
	char min_swapin_app[LB_APP_NAME_LEN];
	atomic64_t total_rlock_time;
	atomic64_t total_swapin_time;
	atomic64_t total_fadvise_time;
	atomic64_t total_time;
	atomic64_t total_count;
	atomic64_t interrupt_by_ioctl;
	atomic64_t interrupt_by_rlock;
	atomic64_t interrupt_by_swapin;
};

#define LB_SEG_BITS	512
#define LB_SEG_LONGS	(LB_SEG_BITS / BITS_PER_LONG)

struct mps_pte_seg {
	unsigned long bitmap[LB_SEG_LONGS];
};

struct mps_record {
	pid_t tgid;
	uid_t uid;
	struct mm_struct *mm;
	struct xarray xa[2];
	struct rcu_head rcu;
	struct mutex rec_lock;
	struct mps_pte_seg *cached_seg;
	unsigned long cached_idx;
	int cached_type;
	atomic_t refcnt;
	struct lb_hot_mps *mps;
	struct list_head list;
	unsigned long create_jiffies;
	u32 nr_segs;
	u32 anon_pages;
	u32 file_pages;
	u32 active_pages;
	u32 young_ref_pages;
	u32 ref_pages;
	u32 young_pages;
	u32 pre_anon_pages;
	u32 pre_file_pages;
	u32 pad_pages[3];
	u32 hit_anon;
	u32 hit_file;
	int interrupted;
	s64 rlock_start_us;
	s64 rlock_total_us;
	s64 swapin_start_us;
	s64 swapin_total_us;
	s64 fadvise_start_us;
	s64 fadvise_total_us;
	s64 preread_start_us;
	s64 preread_total_us;
};

#define lb_err(fmt, ...) \
	do { \
		if (g_lb_msg_level >= 0) \
			printk(KERN_NOTICE "[LB E]:%s %d: " fmt, __func__, __LINE__, ##__VA_ARGS__); \
	} while (0)

#define lb_info(fmt, ...) \
	do { \
		if (g_lb_msg_level >= 2) \
			printk(KERN_NOTICE "[LB I]:%s %d: " fmt, __func__, __LINE__, ##__VA_ARGS__); \
	} while (0)

#define lb_dbg(fmt, ...) \
	do { \
		if (g_lb_msg_level >= 3) \
			printk(KERN_NOTICE "[LB D]:%s %d: " fmt, __func__, __LINE__, ##__VA_ARGS__); \
	} while (0)

/* metis exports */
extern bool mi_vip_task(struct task_struct *p);
extern bool mi_link_vip_task(struct task_struct *p);
extern bool mi_ui_task(struct task_struct *p);
extern bool mi_render_task(struct task_struct *p);

/* swap cache helper exported by GKI mm/swap_state.c */
extern struct page *read_swap_cache_async(swp_entry_t entry, gfp_t gfp_mask,
					  struct vm_area_struct *vma,
					  unsigned long addr,
					  struct swap_iocb **plug);

/* module parameters and globals */
extern int g_lb_msg_level;
extern bool g_only_collect;
extern bool g_atrace_enable;
extern bool g_collect_specify_filetype;
extern bool g_collect_pinfile;
extern bool g_debug_verbose;
extern bool g_rlock_expire_interruput_enable;
extern bool g_swapin_expire_interruput_enable;
extern unsigned long long g_rlock_acquire_threshold;
extern unsigned long long g_swapin_total_time_threshold;
extern bool g_pte_mark_file_anon_enable;
extern bool g_pte_fadvise_enable;
extern bool g_pte_anon_swapin_enable;
extern unsigned int g_pte_max_active_apps;
extern unsigned int g_max_pte_segment_count;
extern bool g_file_page_reclaim_supported;
extern bool g_real_timing_supported;
extern unsigned int g_max_gap_range;
extern unsigned int g_max_merge_range;
extern unsigned int g_max_real_timing_apps;
extern unsigned int g_max_file_sequential_apps;
extern bool g_skip_background_readahead_enable;
extern bool g_background_faultaround_disable;

extern struct lb_app_info debug_owner;
extern struct lb_manager *g_manager;
extern atomic_t collecting_;
extern struct lb_hot_mps g_hot_mps;

/* lb_package.c */
bool package_info_put(struct lb_package_info *pkg);
int mi_lb_add_package_info(struct lb_package_info *pkg);
struct lb_package_info *mi_lb_get_package_info(struct lb_package_cmd *cmd, bool move_head);
bool mi_lb_is_in_package_list(struct lb_package_info *pkg);
struct lb_package_info *mi_lb_get_oldest_package_info(bool is_real_timing);
bool mi_lb_remove_package_info_from_list(struct lb_package_info *pkg);

/* lb_collect.c */
void mi_lb_skip_async_mmap_readahead(void *data, struct vm_fault *vmf,
				     struct folio *folio, bool *skip);
void should_skip_fault_around(void *data, struct vm_fault *vmf, bool *should_around);
void adjust_readaround(void *data, unsigned int ra_pages, pgoff_t pgoff,
		       pgoff_t *start, unsigned int *size, unsigned int *async_size);
void adjust_readahead(void *data, struct readahead_control *ractl,
		      unsigned long *max_page);
void mi_lb_page_collect_on_readfile(void *data, struct file *file,
				    loff_t pos, size_t size);
void mi_lb_page_collect_on_pagefault(void *data, struct file *file,
				     pgoff_t orig_start_pgoff,
				     pgoff_t last_pgoff, vm_fault_t ret);
int mi_lb_dealwith_collect_cmd(u32 cmd, struct lb_package_cmd *pkg_cmd);
int mi_lb_init_manager(void);
int mi_lb_exit_manager(void);

/* lb_preread.c */
int mi_lb_dealwith_preread_size_cmd(struct lb_preread_size_cmd *cmd);
int mi_lb_dealwith_preread_info_cmd(struct lb_preread_info_cmd *cmd);

/* lb_clear.c */
void file_sequential_free_one_fileinfo(struct lb_package_info *pkg,
				       struct lb_file_info *info);
int package_info_do_destroy(struct lb_package_info *pkg);
int mi_lb_dealwith_clear_cmd(struct lb_package_cmd *cmd);

/* lb_dbg.c */
int mi_lb_dbg_init(void);

/* lb_hot.c */
int mi_lb_dealwith_pte_snapshot_cmd(struct lb_app_info *app_info);
int mi_lb_dealwith_pte_preread_cmd(struct lb_app_info *app_info);
int mi_lb_dealwith_pte_interrupt_cmd(struct lb_app_info *app_info);
int mi_lb_dealwith_pte_clean_cmd(struct lb_app_info *app_info);
int lb_hot_init(void);
void lb_hot_exit(void);

#endif /* _MI_LB_H */
