// SPDX-License-Identifier: GPL-2.0
#include "lb.h"

static void get_file_sequential_preread_info(struct lb_package_info *pkg,
					     struct lb_preread_info_cmd *cmd)
{
	struct lb_file_info *fi;
	size_t offset = sizeof(*cmd);

	cmd->file_num = 0;
	list_for_each_entry_reverse(fi, &pkg->seq.file_list, list) {
		size_t bm_bytes, next_off, path_len;
		struct lb_file_seq_preread_item *item;

		if (!fi->valid)
			continue;

		bm_bytes = (size_t)fi->bitmap_longs * sizeof(unsigned long);
		next_off = offset + sizeof(*item) + bm_bytes;
		if (next_off > cmd->buf_size) {
			lb_err("Exceeded preread_info memory size %zu", cmd->buf_size);
			break;
		}

		item = (struct lb_file_seq_preread_item *)((char *)cmd + offset);
		item->i_mtime = fi->i_mtime;
		item->i_ino = fi->i_ino;
		item->nr_pages = fi->nr_pages;

		path_len = strlen(fi->path);
		if (path_len < LB_APP_NAME_LEN) {
			strncpy(item->path, fi->path, path_len);
			item->path[path_len] = '\0';
		} else {
			lb_err("file path is too long %s", fi->path);
			item->path[0] = '\0';
		}

		item->bitmap_longs = fi->bitmap_longs;
		memcpy(item->bitmap, fi->bitmap, bm_bytes);
		cmd->file_num++;
		offset = next_off;
	}
}

int mi_lb_dealwith_preread_size_cmd(struct lb_preread_size_cmd *cmd)
{
	struct lb_package_info *pkg;
	size_t total_size;
	int ret = 0;

	lb_dbg("preread size: package uid: %d, packagename: %s",
	       cmd->pkg_cmd.app_info.uid, cmd->pkg_cmd.app_info.package_name);

	mutex_lock(&g_manager->compiler_lock);
	pkg = mi_lb_get_package_info(&cmd->pkg_cmd, false);
	if (!pkg) {
		lb_dbg("app first cold start, No pre-reading");
		ret = -1;
		goto out;
	}

	if (pkg->is_real_timing) {
		total_size = sizeof(struct lb_preread_info_cmd) +
			     (size_t)pkg->rt.mtime_buffer_size +
			     (size_t)pkg->rt.paths_buffer_size +
			     (size_t)pkg->rt.ranges_buffer_size;
		cmd->buf_size = total_size;
		package_info_put(pkg);
		ret = 0;
		goto out;
	}

	if (list_empty(&pkg->seq.file_list)) {
		lb_dbg("app has collected, but no pre-reading files");
		package_info_put(pkg);
		ret = -2;
		goto out;
	}

	total_size = sizeof(struct lb_preread_info_cmd);
	{
		struct lb_file_info *fi;

		list_for_each_entry(fi, &pkg->seq.file_list, list) {
			if (!fi->valid)
				continue;
			total_size += sizeof(struct lb_file_seq_preread_item) +
				      (size_t)fi->bitmap_longs * sizeof(unsigned long);
		}
	}

	if (!total_size) {
		lb_dbg("app has collected, but no pre-reading files");
		package_info_put(pkg);
		ret = -2;
		goto out;
	}

	cmd->buf_size = total_size;
	package_info_put(pkg);
	ret = 0;

out:
	mutex_unlock(&g_manager->compiler_lock);
	return ret;
}

int mi_lb_dealwith_preread_info_cmd(struct lb_preread_info_cmd *cmd)
{
	struct lb_package_info *pkg;
	char *dst;

	lb_dbg("preread info uid: %d, packagename: %s",
	       cmd->pkg_cmd.app_info.uid, cmd->pkg_cmd.app_info.package_name);

	mutex_lock(&g_manager->compiler_lock);
	pkg = mi_lb_get_package_info(&cmd->pkg_cmd, false);
	if (!pkg) {
		mutex_unlock(&g_manager->compiler_lock);
		lb_dbg("app first cold start, No pre-reading");
		return -1;
	}

	if (pkg->is_real_timing) {
		size_t required = sizeof(*cmd) + (size_t)pkg->rt.mtime_buffer_size +
				  pkg->rt.paths_buffer_size + pkg->rt.ranges_buffer_size;

		if (required > cmd->buf_size ||
		    (pkg->rt.mtime_buffer_size && !pkg->rt.i_mtime_buffer) ||
		    (pkg->rt.paths_buffer_size && !pkg->rt.file_paths) ||
		    (pkg->rt.ranges_buffer_size && !pkg->rt.ranges)) {
			package_info_put(pkg);
			mutex_unlock(&g_manager->compiler_lock);
			return -EINVAL;
		}
		cmd->file_num = pkg->rt.file_num;
		cmd->mtime_buffer_size = pkg->rt.mtime_buffer_size;
		cmd->paths_buffer_size = pkg->rt.paths_buffer_size;
		cmd->ranges_buffer_size = pkg->rt.ranges_buffer_size;
		cmd->range_num = pkg->rt.range_num;

		dst = cmd->data;
		if (pkg->rt.i_mtime_buffer && pkg->rt.mtime_buffer_size)
			memcpy(dst, pkg->rt.i_mtime_buffer, pkg->rt.mtime_buffer_size);
		dst += pkg->rt.mtime_buffer_size;
		if (pkg->rt.file_paths && pkg->rt.paths_buffer_size)
			memcpy(dst, pkg->rt.file_paths, pkg->rt.paths_buffer_size);
		dst += pkg->rt.paths_buffer_size;
		if (pkg->rt.ranges && pkg->rt.ranges_buffer_size)
			memcpy(dst, pkg->rt.ranges, pkg->rt.ranges_buffer_size);
	} else {
		get_file_sequential_preread_info(pkg, cmd);
	}

	package_info_put(pkg);
	mutex_unlock(&g_manager->compiler_lock);
	return 0;
}
