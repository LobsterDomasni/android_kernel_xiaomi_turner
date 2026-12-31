// SPDX-License-Identifier: GPL-2.0+
/*
 * mi_locking will show kernel lock wait/hold time.
 *
 * Copyright (C) 2024 Xiaomi Ltd.
 */

#define MI_LOCK_LOG_TAG       "locking_main"

#include <linux/module.h>

#include "locking_main.h"
#include "holdlock.h"
#include "waitlock.h"

/*  wait&hold lock cnt */
unsigned int g_opt_enable;
DEFINE_MUTEX(locking_hooks_lock);
/*  debug log printf */
unsigned int g_opt_debug;
/*  wait&hold stack trace */
unsigned int g_opt_stack;
/* wait lock sort by max,avg,total,cnt */
unsigned int g_opt_sort;
/* hold lock check nvcsw first */
unsigned int g_opt_nvcsw;

#define XM_LOCKING_DIRNAME		"xiaomi_locking"
#define WAITLOCK_DIRNAME        "wait"
#define HOLDLOCK_DIRNAME        "hold"

struct proc_dir_entry *d_xm_locking;
struct proc_dir_entry *d_xm_locking_wait;
struct proc_dir_entry *d_xm_locking_hold;

static int lock_sysfs_init(void)
{
    /* create /proc/xiaomi_locking */
    d_xm_locking = proc_mkdir(XM_LOCKING_DIRNAME, NULL);
    if (!d_xm_locking) {
        ml_err("Failed to create /proc/xiaomi_locking\n");
        goto err_exit;
    }

    /* create /proc/xiaomi_locking/wait */
    d_xm_locking_wait = proc_mkdir(WAITLOCK_DIRNAME, d_xm_locking);
    if (!d_xm_locking_wait) {
        ml_err("Failed to create /proc/xiaomi_locking/wait\n");
        goto err_cleanup_d_xm_locking;
    }

    // create /proc/xiaomi_locking/hold */
    d_xm_locking_hold = proc_mkdir(HOLDLOCK_DIRNAME, d_xm_locking);
    if (!d_xm_locking_hold) {
        ml_err("Failed to create /proc/xiaomi_locking/hold\n");
        goto err_cleanup_d_xm_locking_wait;
    }

    ml_info("Successfully created /proc/xiaomi_locking and subdirectories\n");
    return 0;

err_cleanup_d_xm_locking_wait:
    remove_proc_entry(WAITLOCK_DIRNAME, d_xm_locking);

err_cleanup_d_xm_locking:
    remove_proc_entry(XM_LOCKING_DIRNAME, NULL);

err_exit:
    return -ENOMEM;
}

void lock_sysfs_exit(void)
{
    if (d_xm_locking_hold) {
        remove_proc_subtree(HOLDLOCK_DIRNAME, d_xm_locking);
        d_xm_locking_hold = NULL;
        ml_info("Removed /proc/xiaomi_locking/hold\n");
    } else {
        ml_err("/proc/xiaomi_locking/hold does not exist\n");
    }

    if (d_xm_locking_wait) {
        remove_proc_subtree(WAITLOCK_DIRNAME, d_xm_locking);
        d_xm_locking_wait = NULL;
        ml_info("Removed /proc/xiaomi_locking/wait\n");
    } else {
        ml_err("/proc/xiaomi_locking/wait does not exist\n");
    }

    if (d_xm_locking) {
        remove_proc_entry(XM_LOCKING_DIRNAME, NULL);
        d_xm_locking = NULL;
        ml_info("Removed /proc/xiaomi_locking\n");
    } else {
        ml_err("/proc/xiaomi_locking does not exist\n");
    }
}


static bool hooks_ready;
static unsigned int requested_hooks;

static int set_hooks_locked(unsigned int mask)
{
	unsigned int old = g_opt_enable;
	int ret;

	/* Register first so a failed registration preserves existing hooks. */
	if (mask & WAIT_LK_ENABLE) {
		ret = wait_set_enabled_locked(true);
		if (ret)
			return ret;
	}
	if (mask & HOLD_LK_ENABLE) {
		ret = hold_set_enabled_locked(true);
		if (ret) {
			if (!(old & WAIT_LK_ENABLE))
				wait_set_enabled_locked(false);
			return ret;
		}
	}
	if (!(mask & WAIT_LK_ENABLE))
		wait_set_enabled_locked(false);
	if (!(mask & HOLD_LK_ENABLE))
		hold_set_enabled_locked(false);
	return 0;
}

static int locking_param_set(const char *val, const struct kernel_param *kp)
{
	unsigned int mask;
	int ret = kstrtouint(val, 0, &mask);

	if (ret || mask & ~(WAIT_LK_ENABLE | HOLD_LK_ENABLE))
		return -EINVAL;
	mutex_lock(&locking_hooks_lock);
	if (hooks_ready)
		ret = set_hooks_locked(mask);
	else
		requested_hooks = mask;
	mutex_unlock(&locking_hooks_lock);
	return ret;
}

static int locking_param_get(char *buf, const struct kernel_param *kp)
{
	int ret;

	mutex_lock(&locking_hooks_lock);
	ret = param_get_uint(buf, kp);
	mutex_unlock(&locking_hooks_lock);
	return ret;
}

static const struct kernel_param_ops locking_ops = {
	.set = locking_param_set,
	.get = locking_param_get,
};

static int __init xm_locking_init(void)
{
	int ret = 0;

	g_opt_enable = 0;
	//g_opt_enable |= WAIT_LK_ENABLE;
	//g_opt_enable |= HOLD_LK_ENABLE;
	g_opt_nvcsw = 0;
	g_opt_stack = 0;
	g_opt_sort = 0;

	waitlock_sort_init();
	ret = lock_sysfs_init();
	if (ret)
		return ret;
	ret = kern_lstat_init();
	if (!ret)
		ret = holdlock_init();
	if (!ret) {
		mutex_lock(&locking_hooks_lock);
		ret = set_hooks_locked(requested_hooks);
		hooks_ready = !ret;
		mutex_unlock(&locking_hooks_lock);
	}
	if (ret) {
		lock_sysfs_exit();
		holdlock_exit();
		kern_lstat_exit();
	}
	return ret;
}

static void __exit xm_locking_exit(void)
{
	mutex_lock(&locking_hooks_lock);
	hooks_ready = false;
	mutex_unlock(&locking_hooks_lock);
	/* Drain proc callbacks before disabling hooks and freeing trace storage. */
	lock_sysfs_exit();
	holdlock_exit();
	kern_lstat_exit();
}

module_init(xm_locking_init);
module_exit(xm_locking_exit);

module_param_named(locking_stack, g_opt_stack, uint, 0660);
module_param_cb(locking_enable, &locking_ops, &g_opt_enable, 0660);
module_param_named(locking_sort, g_opt_sort, uint, 0660);
module_param_named(locking_debug, g_opt_debug, uint, 0660);
module_param_named(locking_nvcsw, g_opt_nvcsw, uint, 0660);

MODULE_DESCRIPTION("Xiaomi Locking Vender Hooks Driver");
MODULE_LICENSE("GPL v2");
