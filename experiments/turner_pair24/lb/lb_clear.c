// SPDX-License-Identifier: GPL-2.0
#include "lb.h"

void file_sequential_free_one_fileinfo(struct lb_package_info *pkg,
				       struct lb_file_info *info)
{
	list_del(&info->list);
	pkg->seq.file_num--;
	pkg->mem_size -= info->mem_size;
	g_manager->total_memory -= info->mem_size;
	if (info->path)
		kfree(info->path);
	if (info->bitmap)
		kfree(info->bitmap);
	kfree(info);
}

int package_info_do_destroy(struct lb_package_info *pkg)
{
	g_manager->total_memory -= pkg->mem_size;
	if (pkg->is_real_timing) {
		if (pkg->rt.ranges)
			kvfree(pkg->rt.ranges);
		if (pkg->rt.file_paths)
			kvfree(pkg->rt.file_paths);
		if (pkg->rt.i_mtime_buffer)
			kvfree(pkg->rt.i_mtime_buffer);
		if (pkg->rt.dex_bitmaps[0].bitmap)
			kfree(pkg->rt.dex_bitmaps[0].bitmap);
		if (pkg->rt.dex_bitmaps[1].bitmap)
			kfree(pkg->rt.dex_bitmaps[1].bitmap);
		if (pkg->rt.dex_bitmaps[2].bitmap)
			kfree(pkg->rt.dex_bitmaps[2].bitmap);
		kfree(pkg);
	} else {
		struct lb_file_info *fi, *tmp;


		list_for_each_entry_safe(fi, tmp, &pkg->seq.file_list, list) {
			list_del(&fi->list);
			pkg->seq.file_num--;
			if (fi->path)
				kfree(fi->path);
			if (fi->bitmap)
				kfree(fi->bitmap);
			kfree(fi);
		}
		kfree(pkg);
	}
	return 1;
}

int mi_lb_dealwith_clear_cmd(struct lb_package_cmd *cmd)
{
	struct lb_package_info *pkg;

	if (!cmd)
		return -EINVAL;

	lb_dbg("clear cmd : package uid: %d, pid: %d, packagename: %s",
	       cmd->app_info.uid, cmd->app_info.pid, cmd->app_info.package_name);

	mutex_lock(&g_manager->compiler_lock);
	mutex_lock(&g_manager->clear_lock);
	pkg = mi_lb_get_package_info(cmd, false);
	if (!pkg) {
		mutex_unlock(&g_manager->clear_lock);
		mutex_unlock(&g_manager->compiler_lock);
		lb_dbg("app not found, don't clear");
		return -1;
	}

	if (!pkg->is_cleared) {
		pkg->is_cleared = true;
		mi_lb_remove_package_info_from_list(pkg);
	}
	package_info_put(pkg);
	mutex_unlock(&g_manager->clear_lock);
	mutex_unlock(&g_manager->compiler_lock);
	return 0;
}
