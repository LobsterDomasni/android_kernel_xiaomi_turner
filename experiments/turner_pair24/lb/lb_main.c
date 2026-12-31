// SPDX-License-Identifier: GPL-2.0
#include "lb.h"
#include <trace/hooks/mm.h>

struct lb_dev_data {
	int major;
	struct class *cls;
	struct device *dev;
	unsigned long reserved;
};

static struct lb_dev_data g_lb_data;

static bool is_real_timing_package(const char *pkg_name)
{
	if (!pkg_name)
		return g_real_timing_supported;

	if (strcmp(pkg_name, "com.tencent.jkchess") == 0 ||
	    strcmp(pkg_name, "com.eg.android.AlipayGphone") == 0 ||
	    strcmp(pkg_name, "com.kugou.android") == 0 ||
	    strcmp(pkg_name, "com.tencent.KiHan") == 0 ||
	    strcmp(pkg_name, "com.tencent.tmgp.supercell.brawlstars") == 0 ||
	    strcmp(pkg_name, "com.tencent.msgame") == 0)
		return true;

	return g_real_timing_supported;
}

static long mi_lb_ioctl(struct file *filp, unsigned int cmd, unsigned long arg)
{
	struct lb_app_info app_info;
	struct lb_package_cmd pkg_cmd;
	struct lb_preread_size_cmd size_cmd;
	int ret = 0;

	memset(&app_info, 0, sizeof(app_info));
	memset(&pkg_cmd, 0, sizeof(pkg_cmd));
	memset(&size_cmd, 0, sizeof(size_cmd));

	switch (cmd) {
	case LB_IOCTL_COLLECT_START:
		if (copy_from_user(&pkg_cmd.app_info, (void __user *)arg,
				   sizeof(pkg_cmd.app_info))) {
			lb_err("copy from user fail");
			return -EFAULT;
		}
		pkg_cmd.app_info.package_name[LB_APP_NAME_LEN - 1] = '\0';
		pkg_cmd.is_real_timing =
			is_real_timing_package(pkg_cmd.app_info.package_name);
		ret = mi_lb_dealwith_collect_cmd(LB_CMD_COLLECT_START, &pkg_cmd);
		if (ret)
			lb_err("lb collect cmd fail");
		return ret;

	case LB_IOCTL_COLLECT_FINISH:
		if (copy_from_user(&pkg_cmd.app_info, (void __user *)arg,
				   sizeof(pkg_cmd.app_info))) {
			lb_err("copy from user fail");
			return -EFAULT;
		}
		debug_owner.uid = -1;
		pkg_cmd.app_info.package_name[LB_APP_NAME_LEN - 1] = '\0';
		pkg_cmd.is_real_timing =
			is_real_timing_package(pkg_cmd.app_info.package_name);
		ret = mi_lb_dealwith_collect_cmd(LB_CMD_COLLECT_FINISH, &pkg_cmd);
		if (ret)
			lb_err("lb collect finish fail");
		return ret;

	case LB_IOCTL_COLLECT_ABORT:
		if (copy_from_user(&pkg_cmd.app_info, (void __user *)arg,
				   sizeof(pkg_cmd.app_info))) {
			lb_err("copy from user fail");
			return -EFAULT;
		}
		debug_owner.uid = -1;
		pkg_cmd.app_info.package_name[LB_APP_NAME_LEN - 1] = '\0';
		pkg_cmd.is_real_timing =
			is_real_timing_package(pkg_cmd.app_info.package_name);
		ret = mi_lb_dealwith_collect_cmd(LB_CMD_COLLECT_ABORT, &pkg_cmd);
		if (ret)
			lb_err("lb collect abort fail");
		return ret;

	case LB_IOCTL_CLEAR:
		if (copy_from_user(&pkg_cmd.app_info, (void __user *)arg,
				   sizeof(pkg_cmd.app_info))) {
			lb_err("copy from user fail");
			return -EFAULT;
		}
		pkg_cmd.app_info.package_name[LB_APP_NAME_LEN - 1] = '\0';
		pkg_cmd.is_real_timing =
			is_real_timing_package(pkg_cmd.app_info.package_name);
		mi_lb_dealwith_clear_cmd(&pkg_cmd);
		return 0;

	case LB_IOCTL_GET_PREREAD_SIZE:
		if (g_only_collect)
			return -1;
		if (copy_from_user(&size_cmd, (void __user *)arg,
				   sizeof(size_cmd))) {
			lb_err("copy from user fail");
			return -EFAULT;
		}
		size_cmd.pkg_cmd.app_info.package_name[LB_APP_NAME_LEN - 1] = '\0';
		size_cmd.pkg_cmd.is_real_timing =
			is_real_timing_package(size_cmd.pkg_cmd.app_info.package_name);
		ret = mi_lb_dealwith_preread_size_cmd(&size_cmd);
		if (ret < -1) {
			lb_err("lb preread size fail");
			return -1;
		}
		if (ret == -1) {
			lb_err("lb app %s cold start",
			       size_cmd.pkg_cmd.app_info.package_name);
			return -ENOENT;
		}
		if (copy_to_user((void __user *)arg, &size_cmd, sizeof(size_cmd))) {
			lb_err("LB_GET_PREREAD_INFO_SIZE: copy to user fail");
			return -EFAULT;
		}
		return ret;

	case LB_IOCTL_GET_PREREAD_INFO: {
		size_t buf_size = 0;
		struct lb_preread_info_cmd __user *uinfo =
			(struct lb_preread_info_cmd __user *)arg;
		struct lb_preread_info_cmd *info;

		if (get_user(buf_size, &uinfo->buf_size)) {
			lb_err("get_user fail");
			return -EFAULT;
		}
		if (buf_size < sizeof(*info) || buf_size > LB_MAX_PREREAD_BUF) {
			lb_err("invalid buf_size %lu", (unsigned long)buf_size);
			return -EINVAL;
		}
		info = kvmalloc(buf_size, GFP_KERNEL | __GFP_ZERO);
		if (!info) {
			lb_err("alloc app_preread_info err");
			return -ENOMEM;
		}
		if (copy_from_user(info, (void __user *)arg, sizeof(*info))) {
			lb_err("copy from user fail");
			kvfree(info);
			return -EFAULT;
		}
		if (info->buf_size != buf_size) {
			kvfree(info);
			return -EINVAL;
		}
		info->pkg_cmd.app_info.package_name[LB_APP_NAME_LEN - 1] = '\0';
		info->pkg_cmd.is_real_timing =
			is_real_timing_package(info->pkg_cmd.app_info.package_name);
		if (mi_lb_dealwith_preread_info_cmd(info)) {
			lb_err("lb pre read fail");
			kvfree(info);
			return -1;
		}
		if (copy_to_user((void __user *)arg, info, info->buf_size)) {
			lb_err("LB_GET_PREREAD_INFO_SIZE: copy to user fail");
			kvfree(info);
			return -EFAULT;
		}
		kvfree(info);
		return 0;
	}

	case LB_IOCTL_PTE_SNAPSHOT:
		if (copy_from_user(&app_info, (void __user *)arg,
				   sizeof(app_info))) {
			lb_err("copy from user fail");
			return -EFAULT;
		}
		app_info.package_name[LB_APP_NAME_LEN - 1] = '\0';
		ret = mi_lb_dealwith_pte_snapshot_cmd(&app_info);
		if (ret)
			lb_err("lb pte snapshot fail");
		return ret;

	case LB_IOCTL_PTE_PREREAD:
		if (copy_from_user(&app_info, (void __user *)arg,
				   sizeof(app_info))) {
			lb_err("copy from user fail");
			return -EFAULT;
		}
		app_info.package_name[LB_APP_NAME_LEN - 1] = '\0';
		ret = mi_lb_dealwith_pte_preread_cmd(&app_info);
		if (ret)
			lb_err("lb pte preread fail");
		return ret;

	case LB_IOCTL_PTE_INTERRUPT:
		if (copy_from_user(&app_info, (void __user *)arg,
				   sizeof(app_info))) {
			lb_err("copy from user fail");
			return -EFAULT;
		}
		app_info.package_name[LB_APP_NAME_LEN - 1] = '\0';
		ret = mi_lb_dealwith_pte_interrupt_cmd(&app_info);
		if (ret)
			lb_err("lb pte interrupt fail");
		return ret;

	case LB_IOCTL_GET_VERSION: {
		u32 version = LB_VERSION_CODE;

		if (copy_to_user((void __user *)arg, &version, sizeof(version))) {
			lb_err("LB_GET_VERSION: copy to user fail");
			return -EFAULT;
		}
		lb_info("iorap version %u.%u.%u",
			LB_VERSION_MAJOR, LB_VERSION_MINOR, LB_VERSION_PATCH);
		return 0;
	}

	default:
		lb_err("unknown cmd, cmd is %u", cmd);
		return -ENOIOCTLCMD;
	}
}

static const struct file_operations lb_fops = {
	.owner = THIS_MODULE,
	.unlocked_ioctl = mi_lb_ioctl,
	.compat_ioctl = mi_lb_ioctl,
};

static int mi_lb_chrdev_register(void)
{
	int major;
	struct class *cls;
	struct device *dev;

	lb_dbg("enter");
	major = register_chrdev(0, "iorap_dev", &lb_fops);
	g_lb_data.major = major;
	if (major < 0) {
		lb_err("register chrdev fail\n");
		return -ENXIO;
	}

	cls = class_create("iorap");
	g_lb_data.cls = cls;
	if (IS_ERR_OR_NULL(cls)) {
		lb_err("class create fail");
		unregister_chrdev(g_lb_data.major, "iorap_dev");
		return PTR_ERR(cls);
	}

	dev = device_create(cls, NULL, MKDEV(g_lb_data.major, 0), NULL, "iorap_dev");
	g_lb_data.dev = dev;
	if (IS_ERR_OR_NULL(dev)) {
		lb_err("device create fail");
		class_destroy(g_lb_data.cls);
		unregister_chrdev(g_lb_data.major, "iorap_dev");
		return PTR_ERR(dev);
	}

	dev_set_drvdata(dev, &g_lb_data);
	lb_dbg("exit");
	return 0;
}

static void mi_lb_chrdev_unregister(void)
{
	if (g_lb_data.dev)
		device_destroy(g_lb_data.cls, MKDEV(g_lb_data.major, 0));
	if (g_lb_data.cls)
		class_destroy(g_lb_data.cls);
	if (g_lb_data.major > 0)
		unregister_chrdev(g_lb_data.major, "iorap_dev");
}

static int mi_lb_register_hooks(void)
{
	int ret;

	ret = register_trace_android_vh_filemap_read(
		mi_lb_page_collect_on_readfile, NULL);
	if (ret) {
		lb_err("register hook mi_lb_page_collect_on_readfile failed");
		return ret;
	}

	ret = register_trace_android_vh_filemap_map_pages_range(
		mi_lb_page_collect_on_pagefault, NULL);
	if (ret) {
		lb_err("register hook mi_lb_page_collect_on_pagefault failed");
		unregister_trace_android_vh_filemap_read(
			mi_lb_page_collect_on_readfile, NULL);
		return ret;
	}

	ret = register_trace_android_vh_do_async_mmap_readahead(
		mi_lb_skip_async_mmap_readahead, NULL);
	if (ret)
		lb_err("register hook mi_lb_page_collect_on_pagefault failed");

	ret = register_trace_android_vh_ra_tuning_max_page(
		adjust_readahead, NULL);
	if (ret)
		lb_err("register_trace_android_vh_ra_tuning_max_page failed! ret=%d\n", ret);

	ret = register_trace_android_vh_tune_mmap_readaround(
		adjust_readaround, NULL);
	if (ret)
		lb_err("register_trace_android_vh_tune_mmap_readaround failed! ret=%d\n", ret);

	ret = register_trace_android_vh_should_fault_around(
		should_skip_fault_around, NULL);
	if (ret)
		lb_err("register_trace_android_vh_should_fault_around failed! ret=%d\n", ret);

	return 0;
}

static void lb_cold_exit(void)
{
	unregister_trace_android_vh_filemap_read(
		mi_lb_page_collect_on_readfile, NULL);
	unregister_trace_android_vh_filemap_map_pages_range(
		mi_lb_page_collect_on_pagefault, NULL);
	unregister_trace_android_vh_do_async_mmap_readahead(
		mi_lb_skip_async_mmap_readahead, NULL);
	unregister_trace_android_vh_should_fault_around(
		should_skip_fault_around, NULL);
	unregister_trace_android_vh_ra_tuning_max_page(
		adjust_readahead, NULL);
	unregister_trace_android_vh_tune_mmap_readaround(
		adjust_readaround, NULL);
	mi_lb_chrdev_unregister();
	mi_lb_exit_manager();
}

static int lb_cold_init(void)
{
	int ret;

	memset(&g_lb_data, 0, sizeof(g_lb_data));
	ret = mi_lb_chrdev_register();
	if (ret)
		return ret;

	ret = mi_lb_init_manager();
	if (ret) {
		mi_lb_chrdev_unregister();
		return ret;
	}

	ret = mi_lb_register_hooks();
	if (ret) {
		mi_lb_exit_manager();
		mi_lb_chrdev_unregister();
		return ret;
	}

	return 0;
}

static int __init mi_lb_init(void)
{
	int ret;

	ret = lb_cold_init();
	if (ret) {
		lb_err("lb_cold_init failed\n");
		return ret;
	}

	ret = lb_hot_init();
	if (ret) {
		lb_err("lb_cold_init failed\n");
		lb_cold_exit();
		return ret;
	}

	ret = mi_lb_dbg_init();
	if (ret) {
		lb_err("dbg init failed\n");
		lb_hot_exit();
		lb_cold_exit();
		return ret;
	}

	return 0;
}

static void __exit mi_lb_exit(void)
{
	remove_proc_subtree("iorap_node", NULL);
	lb_cold_exit();
	lb_hot_exit();
}

module_init(mi_lb_init);
module_exit(mi_lb_exit);

MODULE_IMPORT_NS(VFS_internal_I_am_really_a_filesystem_and_am_NOT_a_driver);
MODULE_LICENSE("GPL v2");
