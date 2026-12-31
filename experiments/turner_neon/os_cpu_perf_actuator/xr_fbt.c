// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * XR FBT misc device and Metis VIP QoS ioctl bridge for os_cpu_perf_actuator.ko
 * Reconstructed cleanly for Redmi K Pad / Xiaomi Pad Mini (turner, MT6991)
 * Global17 OS4.0.3.0.XAOMIXM.
 */

#define pr_fmt(fmt) "xr_fbt: " fmt

#include <linux/cred.h>
#include <linux/device.h>
#include <linux/fs.h>
#include <linux/miscdevice.h>
#include <linux/module.h>
#include <linux/pid.h>
#include <linux/rcupdate.h>
#include <linux/rwsem.h>
#include <linux/sched.h>
#include <linux/sched/task.h>
#include <linux/uaccess.h>
#include <linux/uidgid.h>
#include <uapi/linux/sched/types.h>
#include "perf_actuator.h"

#define XR_FBT_METIS_VIP_QOS_IDX	7
#define XR_FBT_VIP_FLAG_NORMAL		0x100000
#define XR_FBT_VIP_FLAG_RT		0x140000
#define XR_FBT_OEM_SLOT			4

extern void set_vip_task_common(struct task_struct *p, int flag);
extern void clean_vip_task_common(struct task_struct *p, int flag);

struct xr_fbt_unit {
	unsigned int cmd;
	XR_FBT_FUNC func;
};

struct xr_fbt_qos_req {
	u32 qos_cfg;
	int pid;
};

struct xr_fbt_unit g_xr_fbt_table[XR_FBT_MAX_NR];

static DECLARE_RWSEM(g_xr_fbt_rwsem);

int register_xr_fbt(unsigned int cmd, XR_FBT_FUNC func)
{
	unsigned int idx = _IOC_NR(cmd);

	if (idx >= XR_FBT_MAX_NR || func == NULL)
		return -EINVAL;

	down_write(&g_xr_fbt_rwsem);

	if (g_xr_fbt_table[idx].func)
		pr_err("xr_fbt: register %u conflict\n", cmd);

	g_xr_fbt_table[idx].cmd = cmd;
	g_xr_fbt_table[idx].func = func;

	up_write(&g_xr_fbt_rwsem);

	return 0;
}
EXPORT_SYMBOL_GPL(register_xr_fbt);

int unregister_xr_fbt(unsigned int cmd)
{
	unsigned int idx = _IOC_NR(cmd);

	if (idx >= XR_FBT_MAX_NR)
		return -EINVAL;

	down_write(&g_xr_fbt_rwsem);

	if (g_xr_fbt_table[idx].func == NULL ||
	    g_xr_fbt_table[idx].cmd != cmd)
		pr_err("xr_fbt: unregister %u conflict\n", cmd);

	g_xr_fbt_table[idx].cmd = 0;
	g_xr_fbt_table[idx].func = NULL;

	up_write(&g_xr_fbt_rwsem);

	return 0;
}
EXPORT_SYMBOL_GPL(unregister_xr_fbt);

static DEFINE_MUTEX(xr_qos_lock);

int ioctl_to_metis(void __user *uarg, unsigned int idx)
{
	u64 old, val, observed;
	int ret = 0;
	struct xr_fbt_qos_req req = { };
	struct task_struct *p;
	u32 qos, sched_mode, old_qos;
	uid_t cur_uid, target_uid;

	if (idx != XR_FBT_METIS_VIP_QOS_IDX)
		return -ENOENT;

	if (copy_from_user(&req, uarg, sizeof(req))) {
		pr_err("set qos: failed to copy from user\n");
		return -EFAULT;
	}

	qos = req.qos_cfg & 0xfU;
	sched_mode = (req.qos_cfg >> 4) & 0x3U;
	if (req.pid < 1 || qos > 10 || sched_mode == 3) {
		pr_err("invalid pid[%d] qos[%u] sched[%u]\n",
		       req.pid, qos, sched_mode);
		return -EINVAL;
	}

	rcu_read_lock();
	p = find_task_by_vpid(req.pid);
	if (!p) {
		rcu_read_unlock();
		pr_err("set qos: find task failed\n");
		return -EINVAL;
	}

	cur_uid = __kuid_val(current_uid());
	if (cur_uid != 0 && cur_uid != 1000) {
		if (cur_uid == (uid_t)-1) {
			pr_err("invalid uid\n");
			rcu_read_unlock();
			pr_err("set qos: cred check failed\n");
			return -EINVAL;
		}
		target_uid = __kuid_val(task_uid(p));
		if (cur_uid != target_uid) {
			rcu_read_unlock();
			pr_err("set qos: cred check failed\n");
			return -EINVAL;
		}
	}

	if (READ_ONCE(p->__state) == TASK_DEAD) {
		rcu_read_unlock();
		pr_err("set qos: task is dead\n");
		return -EINVAL;
	}

	get_task_struct(p);
	rcu_read_unlock();

	mutex_lock(&xr_qos_lock);
	old = READ_ONCE(p->android_oem_data1[XR_FBT_OEM_SLOT]);
	old_qos = old & 0xf;
	if ((qos && qos < 6) ||
	    (old_qos == qos && (!qos || (old & 0x3f) == (req.qos_cfg & 0x3f))))
		goto out;

	val = qos ? (req.qos_cfg & 0x3f) : 0;
	if ((old & BIT(4)) && !(val & BIT(4))) {
		u32 policy = (old >> 14) & 7;
		struct sched_param param = { };

		if (policy == SCHED_RR || policy == SCHED_FIFO)
			param.sched_priority = MAX_RT_PRIO - 1 - ((old >> 6) & 0xff);
		ret = sched_setscheduler_nocheck(p, policy | SCHED_RESET_ON_FORK, &param);
		if (ret)
			goto out;
		clean_vip_task_common(p, XR_FBT_VIP_FLAG_RT);
	}
	if (val & BIT(4)) {
		if (old & BIT(4)) {
			/* Retain the pre-boost state across successive RT levels. */
			val |= old & 0x1ffc0ULL;
		} else {
			struct sched_param param = { .sched_priority = 1 };
			u32 policy = READ_ONCE(p->policy);

			if (policy == SCHED_DEADLINE) {
				ret = -EINVAL;
				goto out;
			}
			val |= ((u64)(READ_ONCE(p->normal_prio) & 0xff) << 6) |
			       ((u64)(policy & 7) << 14);
			ret = sched_setscheduler_nocheck(p, SCHED_RR | SCHED_RESET_ON_FORK, &param);
			if (ret)
				goto out;
			set_vip_task_common(p, XR_FBT_VIP_FLAG_RT);
		}
	}
	if ((old & BIT(5)) && !(val & BIT(5)))
		clean_vip_task_common(p, XR_FBT_VIP_FLAG_NORMAL);
	if ((val & BIT(5)) && !(old & BIT(5)))
		set_vip_task_common(p, XR_FBT_VIP_FLAG_NORMAL);
	do {
		observed = READ_ONCE(p->android_oem_data1[XR_FBT_OEM_SLOT]);
	} while (cmpxchg(&p->android_oem_data1[XR_FBT_OEM_SLOT], observed,
			 (observed & ~0x1ffffULL) | val) != observed);
out:
	mutex_unlock(&xr_qos_lock);
	put_task_struct(p);
	return ret;
}

static long xr_fbt_ioctl(struct file *file, unsigned int cmd, unsigned long arg)
{
	void __user *uarg = (void __user *)(uintptr_t)arg;
	unsigned int idx = _IOC_NR(cmd);
	int ret;

	if (uarg == NULL) {
		pr_err("xr_fbt: invalid user uarg\n");
		return -EINVAL;
	}

	if (_IOC_TYPE(cmd) != PERF_ACTUATOR_MAGIC) {
		pr_err("xr_fbt: invalid magic %u\n", _IOC_TYPE(cmd));
		return -EINVAL;
	}

	if (idx >= XR_FBT_MAX_NR) {
		pr_err("xr_fbt: invalid cmd, %u > %d\n", idx, XR_FBT_MAX_NR);
		return -ERANGE;
	}

	ret = ioctl_to_metis(uarg, idx);
	if (ret != -ENOENT)
		return ret;

	down_read(&g_xr_fbt_rwsem);
	if (g_xr_fbt_table[idx].func == NULL ||
	    g_xr_fbt_table[idx].cmd != cmd) {
		pr_err("xr_fbt: cmd not match or not registered!\n");
		ret = -ENOENT;
	} else {
		ret = g_xr_fbt_table[idx].func(uarg);
	}

	up_read(&g_xr_fbt_rwsem);
	return ret;
}

static int xr_fbt_open(struct inode *inode, struct file *file)
{
	return 0;
}

static int xr_fbt_release(struct inode *inode, struct file *file)
{
	return 0;
}

static const struct file_operations xr_fbt_fops = {
	.owner = THIS_MODULE,
	.unlocked_ioctl = xr_fbt_ioctl,
	.open = xr_fbt_open,
	.release = xr_fbt_release,
};

static struct miscdevice xr_fbt_device = {
	.minor = MISC_DYNAMIC_MINOR,
	.name = "xr_fbt",
	.fops = &xr_fbt_fops,
};

int __init xr_fbt_dev_init(void)
{
	return misc_register(&xr_fbt_device);
}

void __exit xr_fbt_dev_exit(void)
{
	misc_deregister(&xr_fbt_device);
}
