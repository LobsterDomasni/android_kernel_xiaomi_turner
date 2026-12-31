// SPDX-License-Identifier: GPL-2.0
#include "lb.h"

bool package_info_put(struct lb_package_info *pkg)
{
	if (atomic_dec_and_test(&pkg->refcnt)) {
		package_info_do_destroy(pkg);
		return true;
	}
	return false;
}

int mi_lb_add_package_info(struct lb_package_info *pkg)
{
	struct mutex *lock;
	struct list_head *head;
	struct lb_package_info *first;

	if (!pkg)
		return -EINVAL;

	if (pkg->is_real_timing) {
		lock = &g_manager->real_timing_list_lock;
		head = &g_manager->real_timing_list;
	} else {
		lock = &g_manager->file_sequential_list_lock;
		head = &g_manager->file_sequential_list;
	}

	mutex_lock(lock);
	if (pkg->is_cleared || !list_empty(&pkg->list)) {
		mutex_unlock(lock);
		return 0;
	}
	if (!list_empty(head)) {
		first = list_first_entry(head, struct lb_package_info, list);
		if (first->app_info.uid == pkg->app_info.uid &&
		    strcmp(first->app_info.package_name,
			   pkg->app_info.package_name) == 0) {
			mutex_unlock(lock);
			return 0;
		}
	}

	list_add(&pkg->list, head);
	atomic_inc(&pkg->refcnt);
	if (pkg->is_real_timing)
		g_manager->real_timing_app_num++;
	else
		g_manager->file_sequential_app_num++;

	mutex_unlock(lock);
	return 0;
}

struct lb_package_info *mi_lb_get_package_info(struct lb_package_cmd *cmd,
					       bool move_head)
{
	struct mutex *lock;
	struct list_head *head;
	struct lb_package_info *pos, *found = NULL;

	if (!cmd)
		return NULL;

	if (cmd->is_real_timing) {
		lock = &g_manager->real_timing_list_lock;
		head = &g_manager->real_timing_list;
	} else {
		lock = &g_manager->file_sequential_list_lock;
		head = &g_manager->file_sequential_list;
	}

	mutex_lock(lock);
	list_for_each_entry(pos, head, list) {
		if (pos->app_info.uid == cmd->app_info.uid &&
		    strcmp(pos->app_info.package_name,
			   cmd->app_info.package_name) == 0) {
			found = pos;
			if (move_head)
				list_move(&pos->list, head);
			atomic_inc(&pos->refcnt);
			break;
		}
	}
	mutex_unlock(lock);
	return found;
}

bool mi_lb_is_in_package_list(struct lb_package_info *pkg)
{
	struct mutex *lock;
	struct list_head *head;
	bool in_head;

	if (!pkg)
		return false;

	if (pkg->is_real_timing) {
		lock = &g_manager->real_timing_list_lock;
		head = &g_manager->real_timing_list;
	} else {
		lock = &g_manager->file_sequential_list_lock;
		head = &g_manager->file_sequential_list;
	}

	mutex_lock(lock);
	in_head = (head->next == &pkg->list);
	mutex_unlock(lock);
	return in_head;
}

struct lb_package_info *mi_lb_get_oldest_package_info(bool is_real_timing)
{
	struct mutex *lock;
	struct list_head *head;
	struct lb_package_info *oldest = NULL;

	if (is_real_timing) {
		lock = &g_manager->real_timing_list_lock;
		head = &g_manager->real_timing_list;
	} else {
		lock = &g_manager->file_sequential_list_lock;
		head = &g_manager->file_sequential_list;
	}

	mutex_lock(lock);
	/* Transfer the list reference to the caller, even with live readers. */
	if (!list_empty(head)) {
		oldest = list_last_entry(head, struct lb_package_info, list);
		list_del_init(&oldest->list);
		if (is_real_timing)
			g_manager->real_timing_app_num--;
		else
			g_manager->file_sequential_app_num--;
	}
	mutex_unlock(lock);
	return oldest;
}

bool mi_lb_remove_package_info_from_list(struct lb_package_info *pkg)
{
	struct mutex *lock;
	struct list_head *head;
	struct lb_package_info *pos;
	bool found = false;

	if (!pkg)
		return false;

	if (pkg->is_real_timing) {
		lock = &g_manager->real_timing_list_lock;
		head = &g_manager->real_timing_list;
	} else {
		lock = &g_manager->file_sequential_list_lock;
		head = &g_manager->file_sequential_list;
	}

	mutex_lock(lock);
	list_for_each_entry(pos, head, list) {
		if (pos == pkg) {
			list_del_init(&pkg->list);
			if (pkg->is_real_timing)
				g_manager->real_timing_app_num--;
			else
				g_manager->file_sequential_app_num--;
			found = true;
			break;
		}
	}
	mutex_unlock(lock);

	if (!found)
		return false;

	if (atomic_dec_and_test(&pkg->refcnt))
		package_info_do_destroy(pkg);
	return true;
}
