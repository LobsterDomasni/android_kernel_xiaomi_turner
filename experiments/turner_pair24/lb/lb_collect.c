// SPDX-License-Identifier: GPL-2.0
#include "lb.h"

struct lb_manager *g_manager;
atomic_t collecting_;
static atomic_t compile_ready = ATOMIC_INIT(0);
static struct lb_active_package g_active_package;

static const char *const file_type_list[] = {
	"so", "apk", "dex", "vdex", "odex", "art", "jar", NULL
};

struct lb_rt_file_list {
	struct list_head range_head;
	bool is_app_file;
	u32 i_mtime_sec;
	unsigned long i_ino;
	dev_t s_dev;
	u32 path_len;
	char *path;
};

struct lb_rt_range_node {
	struct list_head file_node;
	struct list_head global_node;
	u32 seq_id;
	bool valid;
	u16 file_index;
	u32 start;
	u32 end;
};

static bool is_vip_task(struct task_struct *p)
{
	if (mi_vip_task(p) || mi_link_vip_task(p) ||
	    mi_ui_task(p) || mi_render_task(p)) {
		if (p && p->cgroups) {
			struct cgroup_subsys_state *css =
				p->cgroups->subsys[cpuset_cgrp_id];
			if (css && css->cgroup && css->cgroup->kn &&
			    strncmp(css->cgroup->kn->name, "background", 11) == 0)
				return p->prio < MAX_RT_PRIO;
		}
		return true;
	}
	return p->prio < MAX_RT_PRIO;
}

static bool is_active_tgid(pid_t tgid)
{
	u32 i;

	for (i = 0; i < g_active_package.pid_count && i < LB_MAX_COLLECT_PIDS; i++) {
		if (g_active_package.pids[i] == tgid)
			return true;
	}
	return false;
}

void mi_lb_skip_async_mmap_readahead(void *data, struct vm_fault *vmf,
				     struct folio *folio, bool *skip)
{
	if (!g_skip_background_readahead_enable || !g_active_package.pkg)
		return;
	if (is_vip_task(current))
		return;
	if (is_active_tgid(current->tgid))
		return;
	*skip = true;
}

void should_skip_fault_around(void *data, struct vm_fault *vmf,
			      bool *should_around)
{
	if (!g_background_faultaround_disable || !g_active_package.pkg)
		return;
	if (is_vip_task(current))
		return;
	if (is_active_tgid(current->tgid))
		return;
	*should_around = false;
}

void adjust_readaround(void *data, unsigned int ra_pages, pgoff_t pgoff,
		       pgoff_t *start, unsigned int *size,
		       unsigned int *async_size)
{
	if (!g_skip_background_readahead_enable || !g_active_package.pkg)
		return;
	if (is_vip_task(current))
		return;
	if (is_active_tgid(current->tgid))
		return;

	*start = (pgoff > (ra_pages >> 2)) ? (pgoff - (ra_pages >> 2)) : 0;
	*size = ra_pages >> 1;
	*async_size = ra_pages >> 3;
}

void adjust_readahead(void *data, struct readahead_control *ractl,
		      unsigned long *max_page)
{
	unsigned long half_ra;

	if (!g_skip_background_readahead_enable || !g_active_package.pkg)
		return;
	if (is_vip_task(current))
		return;
	if (is_active_tgid(current->tgid))
		return;

	half_ra = ractl->ra->ra_pages >> 1;
	if (*max_page > half_ra)
		*max_page = half_ra;
}

static bool is_collecting_current(void)
{
	pid_t cur;
	u32 i;

	if (!g_active_package.pkg || !g_active_package.pid_count)
		return false;

	cur = g_active_package.match_tgid ? current->tgid : current->pid;
	for (i = 0; i < g_active_package.pid_count && i < LB_MAX_COLLECT_PIDS; i++) {
		if (g_active_package.pids[i] == cur)
			return true;
	}
	return false;
}

static void mi_lb_pagecache_collect(struct file *file, pgoff_t pgoff,
				    u32 nr_pages)
{
	struct inode *inode;
	struct super_block *sb;
	u16 i, cnt;
	struct file *recorded = NULL;

	if (!is_collecting_current())
		return;

	inode = file->f_inode;
	sb = inode->i_sb;
	if (!sb)
		return;

	if (sb->s_magic != EXT4_SUPER_MAGIC &&
	    sb->s_magic != F2FS_SUPER_MAGIC &&
	    sb->s_magic != EROFS_SUPER_MAGIC_V1)
		return;

	if (time_after(jiffies, g_manager->collect_start_jiffies + 2 * HZ))
		return;

	spin_lock(&g_manager->lock);
	if (!g_active_package.pkg)
		goto out_unlock;

	cnt = g_manager->collected_num;
	for (i = 0; i < cnt && i < LB_MAX_COLLECT_FILES; i++) {
		if (g_manager->collected_files[i].s_dev == sb->s_dev &&
		    g_manager->collected_files[i].i_ino == inode->i_ino) {
			recorded = g_manager->collected_files[i].file;
			break;
		}
	}

	if (i == cnt) {
		if (cnt >= LB_MAX_COLLECT_FILES)
			goto out_unlock;
		get_file(file);
		g_manager->collected_files[cnt].file = file;
		g_manager->collected_files[cnt].s_dev = sb->s_dev;
		g_manager->collected_files[cnt].i_ino = inode->i_ino;
		g_manager->collected_num++;
		recorded = file;
	} else if (i >= LB_MAX_COLLECT_FILES) {
		goto out_unlock;
	}

	if (g_manager->entries_num < LB_MAX_ENTRIES) {
		struct lb_page_entry *e =
			&g_manager->entries[g_manager->entries_num++];
		e->file = recorded;
		e->pgoff = pgoff;
		e->nr_pages = nr_pages;
	} else if (g_manager->extra_entries &&
		   g_manager->extra_entries_num < LB_MAX_EXTRA_ENTRIES) {
		struct lb_page_entry *e =
			&g_manager->extra_entries[g_manager->extra_entries_num++];
		e->file = recorded;
		e->pgoff = pgoff;
		e->nr_pages = nr_pages;
	}

out_unlock:
	spin_unlock(&g_manager->lock);
}

void mi_lb_page_collect_on_readfile(void *data, struct file *file,
				    loff_t pos, size_t size)
{
	u64 span;

	if (!size || pos < 0 || check_add_overflow((u64)offset_in_page(pos),
						    (u64)size, &span))
		return;
	if (span > ((u64)U32_MAX << PAGE_SHIFT))
		return;
	mi_lb_pagecache_collect(file, pos >> PAGE_SHIFT, DIV_ROUND_UP_ULL(span, PAGE_SIZE));
}

void mi_lb_page_collect_on_pagefault(void *data, struct file *file,
				     pgoff_t orig_start_pgoff,
				     pgoff_t last_pgoff, vm_fault_t ret)
{
	if (orig_start_pgoff >= last_pgoff || last_pgoff - orig_start_pgoff >= U32_MAX)
		return;
	mi_lb_pagecache_collect(file, orig_start_pgoff,
				(u32)(last_pgoff - orig_start_pgoff + 1));
}

static void lb_reset_collected_buffers(void)
{
	u16 i;

	for (i = 0; i < g_manager->collected_num && i < LB_MAX_COLLECT_FILES; i++) {
		if (g_manager->collected_files[i].file) {
			fput(g_manager->collected_files[i].file);
			g_manager->collected_files[i].file = NULL;
		}
	}
	g_manager->collected_num = 0;
	g_manager->entries_num = 0;
	if (g_manager->extra_entries) {
		kvfree(g_manager->extra_entries);
		g_manager->extra_entries = NULL;
		g_manager->extra_entries_num = 0;
		g_manager->total_memory -=
			LB_MAX_EXTRA_ENTRIES * sizeof(struct lb_page_entry);
	}
}

static struct lb_package_info *real_timing_package_init(struct lb_app_info *app_info)
{
	struct lb_package_info *pkg, *oldest;

	while (g_manager->real_timing_app_num >= g_max_real_timing_apps) {
		oldest = mi_lb_get_oldest_package_info(true);
		if (!oldest) {
			lb_err("no old package to free");
			break;
		}
		package_info_put(oldest);
	}

	pkg = kzalloc(sizeof(*pkg), GFP_KERNEL);
	if (!pkg) {
		lb_err("alloc package info fail");
		return NULL;
	}

	INIT_LIST_HEAD(&pkg->list);
	pkg->mem_size = sizeof(*pkg);
	pkg->is_cleared = false;
	pkg->is_real_timing = true;
	g_manager->total_memory += sizeof(*pkg);
	memcpy(&pkg->app_info, app_info, sizeof(*app_info));
	return pkg;
}

static struct lb_package_info *file_sequential_package_init(struct lb_app_info *app_info)
{
	struct lb_package_info *pkg, *oldest;

	while (g_manager->file_sequential_app_num >= g_max_file_sequential_apps) {
		oldest = mi_lb_get_oldest_package_info(false);
		if (!oldest) {
			lb_err("no old package to free");
			break;
		}
		package_info_put(oldest);
	}

	pkg = kzalloc(sizeof(*pkg), GFP_KERNEL);
	if (!pkg) {
		lb_err("alloc package info fail");
		return NULL;
	}

	INIT_LIST_HEAD(&pkg->seq.file_list);
	pkg->seq.file_num = 0;
	pkg->is_real_timing = false;
	pkg->is_cleared = false;
	INIT_LIST_HEAD(&pkg->list);
	pkg->mem_size = sizeof(*pkg);
	g_manager->total_memory += sizeof(*pkg);
	memcpy(&pkg->app_info, app_info, sizeof(*app_info));
	return pkg;
}

static bool lb_needs_extra_buffer(const char *pkg_name)
{
	return strcmp(pkg_name, "com.tencent.jkchess") == 0 ||
	       strcmp(pkg_name, "com.tencent.KiHan") == 0 ||
	       strcmp(pkg_name, "com.tencent.tmgp.supercell.brawlstars") == 0 ||
	       strcmp(pkg_name, "com.tencent.msgame") == 0;
}

static int mb_lb_dealwith_collect_start(struct lb_package_cmd *pkg_cmd)
{
	struct lb_package_info *pkg;

	lb_reset_collected_buffers();

	pkg = mi_lb_get_package_info(pkg_cmd, true);
	if (!pkg) {
		if (pkg_cmd->is_real_timing)
			pkg = real_timing_package_init(&pkg_cmd->app_info);
		else
			pkg = file_sequential_package_init(&pkg_cmd->app_info);
		if (!pkg) {
			lb_err("alloc package info fail");
			return -1;
		}
		atomic_inc(&pkg->refcnt);
	}

	g_manager->collect_start_jiffies = jiffies;

	if (lb_needs_extra_buffer(pkg_cmd->app_info.package_name) &&
	    !g_manager->extra_entries) {
		size_t extra_sz = LB_MAX_EXTRA_ENTRIES * sizeof(struct lb_page_entry);

		g_manager->extra_entries = kvmalloc(extra_sz, GFP_KERNEL);
		if (g_manager->extra_entries) {
			g_manager->extra_entries_num = 0;
			g_manager->total_memory += extra_sz;
		} else {
			lb_err("failed to pre-allocate extra 2MB buffer for %s",
			       pkg_cmd->app_info.package_name);
		}
	}

	spin_lock(&g_manager->lock);
	g_active_package.match_tgid = false;
	g_active_package.pids[0] = pkg_cmd->app_info.pid;
	g_active_package.pid_count = 1;
	g_active_package.pkg = pkg;
	spin_unlock(&g_manager->lock);
	schedule_delayed_work(&g_manager->compile_work, 2 * HZ);
	return 0;
}

static int mb_lb_dealwith_collect_finish(struct lb_package_cmd *pkg_cmd)
{
	struct lb_package_info *pkg = g_active_package.pkg;

	if (!pkg) {
		lb_err("active package is NULL");
		return 0;
	}

	if (pkg->app_info.uid != pkg_cmd->app_info.uid ||
	    strcmp(pkg->app_info.package_name, pkg_cmd->app_info.package_name) != 0) {
		lb_err("finish collecting app[%s] != active app[%s]",
		       pkg->app_info.package_name, pkg_cmd->app_info.package_name);
		return 0;
	}

	cancel_delayed_work_sync(&g_manager->compile_work);
	atomic_set(&compile_ready, 1);
	wake_up_all(&g_manager->compiler_wait);
	return 0;
}

static int lb_collect_cmd_locked(u32 cmd, struct lb_package_cmd *pkg_cmd)
{
	lb_dbg("cmd: %d, readahead mode %d uid: %d, pid: %d, packagename: %s",
	       cmd, pkg_cmd->is_real_timing, pkg_cmd->app_info.uid,
	       pkg_cmd->app_info.pid, pkg_cmd->app_info.package_name);

	if (cmd == LB_CMD_COLLECT_START) {
		struct task_struct *task;

		if (atomic_cmpxchg(&collecting_, 0, 1) != 0) {
			if (g_active_package.pkg &&
			    strcmp(g_active_package.pkg->app_info.package_name,
				   pkg_cmd->app_info.package_name) == 0 &&
			    g_active_package.pid_count < LB_MAX_COLLECT_PIDS) {
				g_active_package.pids[g_active_package.pid_count++] =
					pkg_cmd->app_info.pid;
			}
			return 0;
		}

		rcu_read_lock();
		task = get_pid_task(find_vpid(pkg_cmd->app_info.pid), PIDTYPE_PID);
		rcu_read_unlock();
		if (!task) {
			lb_err("get_pid_task fail");
			atomic_set(&collecting_, 0);
			return -1;
		}
		if (strcmp(task->comm, "RenderThread") == 0) {
			lb_err("first launch process is %s, maybe timeout 2s",
			       task->comm);
			put_task_struct(task);
			atomic_set(&collecting_, 0);
			return -1;
		}
		put_task_struct(task);

		if (mb_lb_dealwith_collect_start(pkg_cmd)) {
			lb_err("launch app %s failed",
			       pkg_cmd->app_info.package_name);
			atomic_set(&collecting_, 0);
			return -1;
		}
		return 0;
	}

	if (cmd == LB_CMD_COLLECT_ABORT) {
		struct lb_package_info *pkg = g_active_package.pkg;

		if (!pkg || pkg->app_info.uid != pkg_cmd->app_info.uid ||
		    strcmp(pkg->app_info.package_name, pkg_cmd->app_info.package_name))
			return 0;
		cancel_delayed_work_sync(&g_manager->compile_work);
		atomic_set(&compile_ready, 0);
		spin_lock(&g_manager->lock);
		memset(&g_active_package, 0, sizeof(g_active_package));
		spin_unlock(&g_manager->lock);
		lb_reset_collected_buffers();
		package_info_put(pkg);
		atomic_set(&collecting_, 0);
		return 0;
	}

	if (cmd == LB_CMD_COLLECT_FINISH) {
		if (!atomic_read(&collecting_)) {
			lb_dbg("finish: the app[%s] is not collecting",
			       pkg_cmd->app_info.package_name);
			return 0;
		}
		return mb_lb_dealwith_collect_finish(pkg_cmd);
	}

	lb_err("unknown cold start cmd is %u", cmd);
	return 0;
}

int mi_lb_dealwith_collect_cmd(u32 cmd, struct lb_package_cmd *pkg_cmd)
{
	int ret;

	mutex_lock(&g_manager->compiler_lock);
	ret = lb_collect_cmd_locked(cmd, pkg_cmd);
	mutex_unlock(&g_manager->compiler_lock);
	return ret;
}

static char *lb_file_path(struct file *file, char *buf)
{
	char mnt_buf[32];
	char tmp_buf[240];
	char *mnt_p, *path_p;
	size_t prefix_len = 0, path_len;

	memset(mnt_buf, 0, sizeof(mnt_buf));
	memset(tmp_buf, 0, sizeof(tmp_buf));

	mnt_p = dentry_path_raw(file->f_path.mnt->mnt_root, mnt_buf, sizeof(mnt_buf));
	if (!IS_ERR(mnt_p) &&
	    strncmp(mnt_p, "/data", 5) != 0 &&
	    strncmp(mnt_p, "/media", 6) != 0) {
		prefix_len = min_t(size_t, strlen(mnt_p), 4095);
		memcpy(buf, mnt_p, prefix_len);
	}

	path_p = d_path(&file->f_path, tmp_buf, sizeof(tmp_buf));
	if (IS_ERR(path_p)) {
		lb_dbg("d_path failed");
		path_p = file_path(file, tmp_buf, sizeof(tmp_buf));
		if (IS_ERR(path_p)) {
			lb_dbg("file_path also failed");
			buf[0] = '\0';
			return ERR_PTR(-ENOENT);
		}
	}

	path_len = strlen(path_p);
	if (prefix_len + path_len > 4095)
		path_len = 4095 - prefix_len;
	memcpy(buf + prefix_len, path_p, path_len);
	buf[prefix_len + path_len] = '\0';
	return buf;
}

static bool lb_match_specify_filetype(struct file *file)
{
	const char *name;
	size_t name_len;
	int i;

	if (!file->f_path.dentry || !file->f_path.dentry->d_name.name)
		return false;

	name = file->f_path.dentry->d_name.name;
	name_len = strlen(name);

	for (i = 0; file_type_list[i]; i++) {
		size_t ext_len = strlen(file_type_list[i]);
		size_t pos;

		if (name_len < ext_len + 2)
			continue;
		for (pos = 1; pos < name_len - ext_len; pos++) {
			if (name[pos] == '.' &&
			    strncasecmp(name + pos + 1, file_type_list[i],
					ext_len) == 0)
				return true;
		}
	}
	return false;
}

static int file_sequential_launch_reset_fileinfo(struct lb_file_info *info,
						 struct file *file)
{
	struct inode *inode = file->f_inode;
	loff_t isize;
	unsigned long nr_pages;

	if (info->bitmap)
		kfree(info->bitmap);

	info->reserved = 0;
	info->s_dev = inode->i_sb->s_dev;
	info->i_ino = inode->i_ino;
	info->i_mtime = inode->i_mtime;
	info->age = 3;

	isize = inode->i_size;
	if (isize > (loff_t)LB_MAX_FILE_SIZE)
		isize = LB_MAX_FILE_SIZE;
	nr_pages = (unsigned long)(isize + PAGE_SIZE - 1) >> PAGE_SHIFT;
	info->nr_pages = nr_pages;
	info->bitmap_longs = BITS_TO_LONGS(nr_pages);
	info->bitmap = bitmap_zalloc(nr_pages, GFP_KERNEL);
	if (!info->bitmap) {
		lb_err("alloc file_info bitmaps err");
		if (info->path)
			kfree(info->path);
		list_del(&info->list);
		kfree(info);
		return -1;
	}
	return 0;
}

static int file_sequential_get_fileinfo(struct lb_package_info *pkg,
					struct file *file,
					struct lb_file_info **out_info)
{
	char *path;
	struct lb_file_info *fi;
	struct inode *inode = file->f_inode;
	loff_t isize;
	unsigned long nr_pages;
	size_t path_len;

	path = lb_file_path(file, g_manager->path_buf);
	if (IS_ERR(path)) {
		lb_err("find filepath error\n");
		return -1;
	}

	list_for_each_entry(fi, &pkg->seq.file_list, list) {
		if (fi->s_dev == inode->i_sb->s_dev &&
		    strcmp(fi->path, path) == 0) {
			if (!fi->touched) {
				list_move(&fi->list, &pkg->seq.file_list);
				fi->touched = true;
			}
			fi->valid = true;
			*out_info = fi;
			if (fi->i_ino != inode->i_ino ||
			    fi->i_mtime.tv_sec != inode->i_mtime.tv_sec ||
			    fi->i_mtime.tv_nsec != inode->i_mtime.tv_nsec)
				return file_sequential_launch_reset_fileinfo(fi, file);
			return 0;
		}
	}

	if (!g_collect_pinfile) {
		if (strncmp(path, "/system", 7) == 0 ||
		    strncmp(path, "/system_ext", 11) == 0)
			return -1;
	}

	if (g_collect_specify_filetype && !lb_match_specify_filetype(file))
		return -1;

	fi = kzalloc(sizeof(*fi), GFP_KERNEL);
	if (!fi) {
		lb_err("alloc file_info err");
		return -1;
	}

	fi->reserved = 0;
	fi->s_dev = inode->i_sb->s_dev;
	fi->i_ino = inode->i_ino;
	fi->i_mtime = inode->i_mtime;
	fi->touched = true;
	fi->valid = true;
	fi->age = 3;

	isize = inode->i_size;
	if (isize > (loff_t)LB_MAX_FILE_SIZE)
		isize = LB_MAX_FILE_SIZE;
	nr_pages = (unsigned long)(isize + PAGE_SIZE - 1) >> PAGE_SHIFT;
	fi->nr_pages = nr_pages;
	fi->bitmap_longs = BITS_TO_LONGS(nr_pages);
	fi->bitmap = bitmap_zalloc(nr_pages, GFP_KERNEL);
	if (!fi->bitmap) {
		lb_err("alloc file_info bitmaps err");
		kfree(fi);
		return -1;
	}

	path_len = strlen(path) + 1;
	fi->path = kzalloc(path_len, GFP_KERNEL);
	if (!fi->path) {
		lb_err("info->path alloc fail\n");
		bitmap_free(fi->bitmap);
		kfree(fi);
		return -1;
	}
	strncpy(fi->path, path, path_len);

	*out_info = fi;
	list_add(&fi->list, &pkg->seq.file_list);
	pkg->seq.file_num++;
	fi->mem_size = sizeof(*fi) + path_len +
		       fi->bitmap_longs * sizeof(unsigned long);
	pkg->mem_size += fi->mem_size;
	g_manager->total_memory += fi->mem_size;
	return 0;
}

static u16 real_timing_lookup_file_index(struct lb_package_info *pkg,
					 struct lb_rt_file_list *file_lists,
					 u16 *used_num,
					 struct lb_page_entry *entry)
{
	struct inode *inode = entry->file->f_inode;
	u16 i, cur = *used_num;
	u16 max_num = g_manager->collected_num;
	char *path;
	u32 path_len;

	for (i = 0; i < cur; i++) {
		if (file_lists[i].s_dev == inode->i_sb->s_dev &&
		    file_lists[i].i_ino == inode->i_ino)
			return i;
	}

	if (cur >= max_num)
		return max_num;

	path = lb_file_path(entry->file, g_manager->path_buf);
	if (IS_ERR(path)) {
		lb_err("find filepath error\n");
		return g_manager->collected_num;
	}

	path_len = strlen(path) + 1;
	file_lists[cur].path_len = path_len;
	file_lists[cur].path = kzalloc(path_len, GFP_KERNEL);
	if (!file_lists[cur].path) {
		lb_err("info->path alloc fail\n");
		return g_manager->collected_num;
	}

	file_lists[cur].s_dev = inode->i_sb->s_dev;
	file_lists[cur].i_ino = inode->i_ino;
	memcpy(file_lists[cur].path, path, file_lists[cur].path_len);
	file_lists[cur].i_mtime_sec = (u32)inode->i_mtime.tv_sec;
	INIT_LIST_HEAD(&file_lists[cur].range_head);

	if (g_file_page_reclaim_supported && pkg->dex_bitmap_enable &&
	    strstr(file_lists[cur].path, pkg->app_info.package_name))
		file_lists[cur].is_app_file = true;

	pkg->rt.paths_buffer_size += path_len;
	pkg->rt.file_num++;
	(*used_num)++;
	return cur;
}

static void dex_files_for_bitmap_record(struct lb_package_info *pkg,
					struct lb_page_entry *entry,
					u16 file_index,
					struct lb_rt_file_list *file_lists)
{
	int type;
	struct inode *inode;
	loff_t isize;
	unsigned long nr_pages;

	if (!file_lists[file_index].is_app_file)
		return;

	if (strstr(file_lists[file_index].path, ".apk"))
		type = 0;
	else if (strstr(file_lists[file_index].path, ".odex"))
		type = 1;
	else if (strstr(file_lists[file_index].path, ".vdex"))
		type = 2;
	else
		return;

	inode = entry->file->f_inode;
	isize = inode->i_size;
	if (isize > (loff_t)LB_MAX_FILE_SIZE)
		isize = LB_MAX_FILE_SIZE;
	nr_pages = (unsigned long)(isize + PAGE_SIZE - 1) >> PAGE_SHIFT;

	if (!pkg->rt.dex_bitmaps[type].bitmap) {
		u32 longs = BITS_TO_LONGS(nr_pages);

		pkg->rt.dex_bitmaps[type].bitmap_longs = longs;
		pkg->rt.dex_bitmaps[type].bitmap = bitmap_zalloc(nr_pages, GFP_KERNEL);
		if (!pkg->rt.dex_bitmaps[type].bitmap) {
			lb_err("alloc file_info bitmaps err");
			return;
		}
		pkg->mem_size += longs * sizeof(unsigned long);
		g_manager->total_memory += longs * sizeof(unsigned long);
	}

	if (entry->pgoff + entry->nr_pages <= nr_pages)
		bitmap_set(pkg->rt.dex_bitmaps[type].bitmap,
			   entry->pgoff, entry->nr_pages);
}

static int real_timing_file_range_cmp(void *priv, const struct list_head *a,
				      const struct list_head *b)
{
	const struct lb_rt_range_node *ra =
		container_of(a, struct lb_rt_range_node, file_node);
	const struct lb_rt_range_node *rb =
		container_of(b, struct lb_rt_range_node, file_node);

	if (ra->start < rb->start)
		return -1;
	if (ra->start > rb->start)
		return 1;
	if (ra->end < rb->end)
		return -1;
	return ra->end != rb->end;
}

static void real_timing_file_range_add_to_list(struct lb_package_info *pkg,
					       struct lb_rt_file_list *file_lists,
					       u16 *used_num,
					       struct list_head *global_ranges,
					       struct lb_page_entry *entries,
					       u32 count,
					       u32 seq_base)
{
	u32 i;

	for (i = 0; i < count; i++) {
		struct lb_rt_range_node *node;
		u16 fidx;

		node = kzalloc(sizeof(*node), GFP_KERNEL);
		if (!node) {
			lb_err("alloc range_list err");
			continue;
		}

		fidx = real_timing_lookup_file_index(pkg, file_lists, used_num,
						     &entries[i]);
		if (fidx == g_manager->collected_num) {
			lb_err("file_index is g_manager->collected_num");
			kfree(node);
			continue;
		}

		node->seq_id = seq_base + i;
		node->file_index = fidx;
		node->start = (u32)entries[i].pgoff;
		node->end = (u32)(entries[i].pgoff + entries[i].nr_pages);
		node->valid = true;

		list_add_tail(&node->file_node, &file_lists[fidx].range_head);
		list_add_tail(&node->global_node, global_ranges);

		if (g_file_page_reclaim_supported && pkg->dex_bitmap_enable)
			dex_files_for_bitmap_record(pkg, &entries[i], fidx,
						    file_lists);
	}
}

static void real_timing_file_range_copy_to_array(struct lb_package_info *pkg,
						 struct list_head *global_ranges)
{
	struct lb_rt_range_node *node, *tmp;
	u32 idx = 0;

	pkg->rt.ranges = kvmalloc(pkg->rt.range_num * sizeof(*pkg->rt.ranges),
				  GFP_KERNEL);
	if (!pkg->rt.ranges) {
		lb_err("alloc package->ranges err");
		list_for_each_entry_safe(node, tmp, global_ranges, global_node) {
			list_del(&node->global_node);
			kfree(node);
		}
		return;
	}

	pkg->rt.ranges_buffer_size = pkg->rt.range_num * sizeof(*pkg->rt.ranges);
	pkg->mem_size += pkg->rt.ranges_buffer_size;
	g_manager->total_memory += pkg->rt.ranges_buffer_size;

	list_for_each_entry_safe(node, tmp, global_ranges, global_node) {
		if (node->valid && idx < pkg->rt.range_num) {
			pkg->rt.ranges[idx].file_index = node->file_index;
			pkg->rt.ranges[idx].start = node->start;
			pkg->rt.ranges[idx].end = node->end;
			idx++;
		}
		list_del(&node->global_node);
		kfree(node);
	}
}

static int real_timing_file_path_copy_to_array(struct lb_package_info *pkg,
					       struct lb_rt_file_list *file_lists)
{
	u32 i;
	char *pos;

	pkg->rt.file_paths = kvmalloc(pkg->rt.paths_buffer_size, GFP_KERNEL);
	if (!pkg->rt.file_paths) {
		lb_err("alloc package->file_info.file_paths err");
		return -ENOMEM;
	}
	pkg->mem_size += pkg->rt.paths_buffer_size;
	g_manager->total_memory += pkg->rt.paths_buffer_size;

	pkg->rt.mtime_buffer_size = pkg->rt.file_num * sizeof(u32);
	pkg->rt.i_mtime_buffer = kzalloc(pkg->rt.mtime_buffer_size, GFP_KERNEL);
	if (!pkg->rt.i_mtime_buffer) {
		lb_err("alloc package->file_info.i_mtime_buffer err");
		kvfree(pkg->rt.file_paths);
		pkg->rt.file_paths = NULL;
		return -ENOMEM;
	}
	pkg->mem_size += pkg->rt.mtime_buffer_size;
	g_manager->total_memory += pkg->rt.mtime_buffer_size;

	pos = pkg->rt.file_paths;
	for (i = 0; i < pkg->rt.file_num; i++) {
		if (pos + file_lists[i].path_len >
		    pkg->rt.file_paths + pkg->rt.paths_buffer_size) {
			lb_err("pos + file_lists[i].path_len > package->file_info.file_paths + package->file_info.paths_buffer_size");
			return -EINVAL;
		}
		memcpy(pos, file_lists[i].path, file_lists[i].path_len);
		pkg->rt.i_mtime_buffer[i] = file_lists[i].i_mtime_sec;
		kfree(file_lists[i].path);
		file_lists[i].path = NULL;
		pos += file_lists[i].path_len;
	}
	return 0;
}

static void real_timing_app_compiler(struct lb_package_info *pkg)
{
	struct lb_rt_file_list *file_lists;
	LIST_HEAD(global_ranges);
	u16 used_num = 0;
	u32 i;

	if ((g_manager->entries_num + g_manager->extra_entries_num) == 0 ||
	    g_manager->collected_num == 0) {
		lb_err("total collected == 0 || g_manager->collected_num == 0");
		goto out_add;
	}

	file_lists = kzalloc((size_t)g_manager->collected_num * sizeof(*file_lists),
			     GFP_KERNEL);
	if (!file_lists) {
		lb_err("alloc file_list err");
		goto out_add;
	}

	real_timing_file_range_add_to_list(pkg, file_lists, &used_num,
					   &global_ranges, g_manager->entries,
					   g_manager->entries_num, 0);
	if (g_manager->extra_entries && g_manager->extra_entries_num) {
		real_timing_file_range_add_to_list(pkg, file_lists, &used_num,
						   &global_ranges,
						   g_manager->extra_entries,
						   g_manager->extra_entries_num,
						   g_manager->entries_num);
	}

	pkg->rt.range_num = 0;
	for (i = 0; i < pkg->rt.file_num; i++) {
		struct lb_rt_range_node *cur, *prev = NULL;

		if (list_empty(&file_lists[i].range_head))
			continue;

		list_sort(NULL, &file_lists[i].range_head,
			  real_timing_file_range_cmp);
		list_for_each_entry(cur, &file_lists[i].range_head, file_node) {
			if (!prev) {
				prev = cur;
				pkg->rt.range_num++;
				continue;
			}
			if (prev->end + g_max_gap_range >= cur->start) {
				u32 new_end = max(prev->end, cur->end);
				u32 new_start = min(prev->start, cur->start);

				if (new_end - prev->start <= g_max_merge_range) {
					if (prev->seq_id < cur->seq_id) {
						prev->start = new_start;
						prev->end = new_end;
						cur->valid = false;
					} else {
						cur->start = new_start;
						cur->end = new_end;
						prev->valid = false;
						prev = cur;
					}
					continue;
				}
			}
			prev = cur;
			pkg->rt.range_num++;
		}
	}

	real_timing_file_range_copy_to_array(pkg, &global_ranges);
	if (real_timing_file_path_copy_to_array(pkg, file_lists)) {
		lb_err("real_timing_file_path_copy_to_array err");
		for (i = 0; i < pkg->rt.file_num; i++) {
			if (file_lists[i].path)
				kfree(file_lists[i].path);
		}
	}
	kfree(file_lists);

out_add:
	mi_lb_add_package_info(pkg);
	package_info_put(pkg);
}

static void file_sequential_app_compiler(struct lb_package_info *pkg)
{
	struct lb_file_info *fi, *tmp;
	u32 i;

	list_for_each_entry(fi, &pkg->seq.file_list, list)
		fi->valid = false;

	if (g_manager->entries_num > LB_MAX_ENTRIES)
		g_manager->entries_num = LB_MAX_ENTRIES;

	for (i = 0; i < g_manager->entries_num; i++) {
		struct lb_file_info *info = NULL;
		struct lb_page_entry *e = &g_manager->entries[i];

		if (file_sequential_get_fileinfo(pkg, e->file, &info) == 0 &&
		    e->pgoff + e->nr_pages <= info->nr_pages)
			bitmap_set(info->bitmap, e->pgoff, e->nr_pages);
	}

	if (g_manager->extra_entries && g_manager->extra_entries_num) {
		for (i = 0; i < g_manager->extra_entries_num; i++) {
			struct lb_file_info *info = NULL;
			struct lb_page_entry *e = &g_manager->extra_entries[i];

			if (file_sequential_get_fileinfo(pkg, e->file, &info) == 0 &&
			    e->pgoff + e->nr_pages <= info->nr_pages)
				bitmap_set(info->bitmap, e->pgoff, e->nr_pages);
		}
	}

	list_for_each_entry_safe(fi, tmp, &pkg->seq.file_list, list) {
		bool seen = false;
		u16 j;

		fi->touched = false;
		for (j = 0; j < g_manager->collected_num && j < LB_MAX_COLLECT_FILES; j++) {
			if (g_manager->collected_files[j].s_dev == fi->s_dev &&
			    g_manager->collected_files[j].i_ino == fi->i_ino) {
				seen = true;
				break;
			}
		}
		if (seen) {
			fi->age = 3;
		} else if (--fi->age == 0) {
			file_sequential_free_one_fileinfo(pkg, fi);
		}
	}

	mi_lb_add_package_info(pkg);
	package_info_put(pkg);
}

static void mi_lb_app_compiler(struct lb_package_info *pkg)
{
	if (!pkg->is_real_timing) {
		file_sequential_app_compiler(pkg);
		return;
	}

	{
		struct lb_app_info saved_app = pkg->app_info;

		mutex_lock(&g_manager->clear_lock);
		if (pkg->is_cleared) {
			package_info_put(pkg);
			mutex_unlock(&g_manager->clear_lock);
			return;
		}
		if (mi_lb_is_in_package_list(pkg)) {
			pkg->is_cleared = true;
			mi_lb_remove_package_info_from_list(pkg);
			package_info_put(pkg);
			mutex_unlock(&g_manager->clear_lock);

			pkg = real_timing_package_init(&saved_app);
			if (!pkg) {
				lb_err("real_timing_package_init err");
				return;
			}
			atomic_inc(&pkg->refcnt);
		} else {
			mutex_unlock(&g_manager->clear_lock);
		}
	}

	real_timing_app_compiler(pkg);
}

static void mi_lb_compiler_do_work(void)
{
	ktime_t start_t, end_t;
	struct lb_package_info *pkg;

	start_t = ktime_get();
	mutex_lock(&g_manager->compiler_lock);
	if (!atomic_xchg(&compile_ready, 0)) {
		mutex_unlock(&g_manager->compiler_lock);
		return;
	}
	spin_lock(&g_manager->lock);
	pkg = g_active_package.pkg;
	memset(&g_active_package, 0, sizeof(g_active_package));
	spin_unlock(&g_manager->lock);

	if (!pkg) {
		mutex_unlock(&g_manager->compiler_lock);
		lb_err("package is null");
		return;
	}

	mi_lb_app_compiler(pkg);
	lb_reset_collected_buffers();
	atomic_set(&collecting_, 0);
	mutex_unlock(&g_manager->compiler_lock);

	end_t = ktime_get();
	lb_dbg("compiler finish, compile_time: %lld ms, total_apps: %u, total_memory: %lu.%02luMB",
	       ktime_to_ms(ktime_sub(end_t, start_t)),
	       g_manager->real_timing_app_num + g_manager->file_sequential_app_num,
	       g_manager->total_memory >> 20,
	       ((g_manager->total_memory * 100) >> 20) % 100);

	if (g_manager->total_memory > LB_MEM_WARN_LIMIT) {
		lb_err("total_memory exceeded 5MB limit: %lu.%02luMB, total_apps: %u",
		       g_manager->total_memory >> 20,
		       ((g_manager->total_memory * 100) >> 20) % 100,
		       g_manager->real_timing_app_num + g_manager->file_sequential_app_num);
	}
}

static void mi_lb_do_compile(struct work_struct *work)
{
	atomic_set(&compile_ready, 1);
	wake_up_all(&g_manager->compiler_wait);
}

static int mi_lb_compiler_thread(void *data)
{
	struct lb_manager *mgr = data;

	if (!mgr) {
		lb_err("data is null");
		return -EINVAL;
	}

	while (!kthread_should_stop()) {
		wait_event_interruptible(mgr->compiler_wait,
					 kthread_should_stop() ||
					 atomic_read(&compile_ready));
		if (kthread_should_stop())
			break;
		if (!atomic_read(&compile_ready))
			continue;
		mi_lb_compiler_do_work();
	}

	return 0;
}

int mi_lb_init_manager(void)
{
	struct task_struct *t;
	size_t entries_sz = LB_MAX_ENTRIES * sizeof(struct lb_page_entry);

	g_manager = kzalloc(sizeof(*g_manager), GFP_KERNEL);
	if (!g_manager)
		return -ENOMEM;

	g_manager->entries = kvmalloc(entries_sz, GFP_KERNEL);
	if (!g_manager->entries) {
		kfree(g_manager);
		g_manager = NULL;
		return -ENOMEM;
	}

	g_manager->extra_entries = NULL;
	g_manager->extra_entries_num = 0;
	g_manager->total_memory = sizeof(*g_manager) + entries_sz;

	spin_lock_init(&g_manager->lock);
	mutex_init(&g_manager->compiler_lock);
	mutex_init(&g_manager->clear_lock);
	mutex_init(&g_manager->file_sequential_list_lock);
	mutex_init(&g_manager->real_timing_list_lock);

	INIT_LIST_HEAD(&g_manager->file_sequential_list);
	INIT_LIST_HEAD(&g_manager->real_timing_list);
	INIT_DELAYED_WORK(&g_manager->compile_work, mi_lb_do_compile);

	g_manager->collected_num = 0;
	g_manager->entries_num = 0;
	init_waitqueue_head(&g_manager->compiler_wait);

	t = kthread_run(mi_lb_compiler_thread, g_manager, "lb:g_manager");
	g_manager->compiler_thread = t;
	if (IS_ERR(t)) {
		int ret = PTR_ERR(t);

		lb_err("create compiler_thread fail, ret: %d", ret);
		kvfree(g_manager->entries);
		kfree(g_manager);
		g_manager = NULL;
		return ret;
	}

	memset(&g_active_package, 0, sizeof(g_active_package));
	return 0;
}

int mi_lb_exit_manager(void)
{
	struct lb_package_info *pkg;

	if (!g_manager)
		return 0;

	cancel_delayed_work_sync(&g_manager->compile_work);
	if (g_manager->compiler_thread)
		kthread_stop(g_manager->compiler_thread);

	if (g_active_package.pkg)
		package_info_put(g_active_package.pkg);
	while ((pkg = mi_lb_get_oldest_package_info(false)))
		package_info_put(pkg);
	while ((pkg = mi_lb_get_oldest_package_info(true)))
		package_info_put(pkg);
	lb_reset_collected_buffers();
	if (g_manager->entries)
		kvfree(g_manager->entries);
	kfree(g_manager);
	g_manager = NULL;
	return 0;
}
