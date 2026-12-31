// SPDX-License-Identifier: GPL-2.0
/*
 * F2FS fault report telemetry module (fault_report)
 * Reconstructed cleanly for Redmi K Pad / Xiaomi Pad Mini (turner, MT6991)
 * Global17 OS4.0.3.0.XAOMIXM (GKI 6.6.118-android15-8).
 */

#include <linux/init.h>
#include <linux/jiffies.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/proc_fs.h>
#include <linux/seq_file.h>
#include <linux/slab.h>
#include <linux/spinlock.h>
#include <linux/stacktrace.h>
#include <linux/string.h>
#include <linux/tracepoint.h>
#include <linux/uaccess.h>
#include <linux/workqueue.h>
#include "miev/mievent.h"

#define DFX_ID_F2FS_NEED_FSCK	910021002
#define DFX_ID_F2FS_PAGE_EIO	910021003
#define DFX_ID_F2FS_STOP_CP	910021004

#define FAULT_REPORT_MAX_ENTRIES	10
#define FAULT_REPORT_STACK_SKIP		3
#define FAULT_REPORT_STACK_BUF_LEN	1024
#define FAULT_REPORT_FUNC_NAME_LEN	64
#define FAULT_REPORT_KEY_LEN		74
#define FAULT_REPORT_RATELIMIT_SLOTS	16
#define FAULT_REPORT_RATELIMIT_JIFFIES	(12UL * 3600UL * HZ)

struct ratelimit_entry {
	char key[FAULT_REPORT_KEY_LEN];
	unsigned long last_jiffies;
};

struct fault_report_work {
	unsigned long entries[FAULT_REPORT_MAX_ENTRIES];
	struct work_struct work;
	char func[FAULT_REPORT_FUNC_NAME_LEN];
	int miev_code;
	unsigned int nr_entries;
	unsigned int line;
};

static struct tracepoint *tp_f2fs_fault_report;
static struct proc_dir_entry *proc_entry;
static struct workqueue_struct *fault_report_wq;
static struct ratelimit_entry ratelimit_entries[FAULT_REPORT_RATELIMIT_SLOTS];
static bool fault_report_enabled;
static DEFINE_SPINLOCK(ratelimit_lock);

static void find_f2fs_fault_tp(struct tracepoint *tp, void *priv)
{
	if (strcmp(tp->name, "f2fs_fault_report") == 0)
		tp_f2fs_fault_report = tp;
}

static void report_work_handler(struct work_struct *w)
{
	struct fault_report_work *work =
		container_of(w, struct fault_report_work, work);
	char *buf;
	int i, len = 0;

	buf = kmalloc(FAULT_REPORT_STACK_BUF_LEN, GFP_KERNEL);
	if (!buf)
		goto out_free;

	for (i = 0; i < work->nr_entries && len < FAULT_REPORT_STACK_BUF_LEN - 64; i++) {
		len += snprintf(buf + len, FAULT_REPORT_STACK_BUF_LEN - len,
				"%pB\n", (void *)work->entries[i]);
	}

	if (work->miev_code != 0) {
		struct misight_mievent *event = cdev_tevent_alloc(work->miev_code);

		if (event) {
			if (cdev_tevent_add_str(event, "func", work->func) != -1 &&
			    cdev_tevent_add_int(event, "line", work->line) != -1 &&
			    cdev_tevent_add_str(event, "stack", buf) != -1)
				cdev_tevent_write(event);
			cdev_tevent_destroy(event);
		}
	}

	kfree(buf);
out_free:
	kfree(work);
}

static void get_stack_info(void *data, void *sb, unsigned int err_code,
			   const char *func, unsigned int line)
{
	static const unsigned int err_code_to_miev[3] = {
		DFX_ID_F2FS_NEED_FSCK,
		DFX_ID_F2FS_PAGE_EIO,
		DFX_ID_F2FS_STOP_CP,
	};
	unsigned long entries[FAULT_REPORT_MAX_ENTRIES] = { };
	char key[FAULT_REPORT_KEY_LEN] = { };
	unsigned long now, flags;
	struct fault_report_work *work;
	unsigned int nr_entries;
	int i, empty_idx = -1, oldest_idx = -1, target_idx = -1;

	if (!fault_report_enabled)
		return;

	now = jiffies;
	snprintf(key, sizeof(key), "%s%u", func, line);

	spin_lock_irqsave(&ratelimit_lock, flags);
	for (i = 0; i < FAULT_REPORT_RATELIMIT_SLOTS; i++) {
		if (ratelimit_entries[i].key[0] == '\0') {
			if (empty_idx == -1)
				empty_idx = i;
			continue;
		}
		if (strcmp(ratelimit_entries[i].key, key) == 0) {
			target_idx = i;
			break;
		}
		if (time_after(now, ratelimit_entries[i].last_jiffies +
			       FAULT_REPORT_RATELIMIT_JIFFIES)) {
			if (oldest_idx == -1 ||
			    time_before(ratelimit_entries[i].last_jiffies,
					ratelimit_entries[oldest_idx].last_jiffies))
				oldest_idx = i;
		}
	}

	if (target_idx == -1)
		target_idx = (empty_idx != -1) ? empty_idx : oldest_idx;

	if (target_idx < 0) {
		spin_unlock_irqrestore(&ratelimit_lock, flags);
		return;
	}

	if (strcmp(ratelimit_entries[target_idx].key, key) == 0) {
		if (!time_after(now, ratelimit_entries[target_idx].last_jiffies +
				FAULT_REPORT_RATELIMIT_JIFFIES)) {
			spin_unlock_irqrestore(&ratelimit_lock, flags);
			return;
		}
	} else {
		strscpy(ratelimit_entries[target_idx].key, key,
			sizeof(ratelimit_entries[target_idx].key));
	}
	ratelimit_entries[target_idx].last_jiffies = now;
	spin_unlock_irqrestore(&ratelimit_lock, flags);

	nr_entries = stack_trace_save(entries, ARRAY_SIZE(entries),
				      FAULT_REPORT_STACK_SKIP);
	if (!nr_entries)
		return;

	work = kmalloc(sizeof(*work), GFP_ATOMIC);
	if (!work)
		return;

	work->miev_code = (err_code < ARRAY_SIZE(err_code_to_miev)) ?
			  err_code_to_miev[err_code] : 0;
	strscpy(work->func, func, sizeof(work->func));
	work->nr_entries = min_t(unsigned int, nr_entries, ARRAY_SIZE(work->entries));
	work->line = line;
	memcpy(work->entries, entries, work->nr_entries * sizeof(unsigned long));

	INIT_WORK(&work->work, report_work_handler);
	if (!queue_work(fault_report_wq, &work->work))
		kfree(work);
}

static int fault_report_proc_show(struct seq_file *m, void *v)
{
	seq_printf(m, "%d\n", fault_report_enabled);
	return 0;
}

static int fault_report_proc_open(struct inode *inode, struct file *file)
{
	return single_open(file, fault_report_proc_show, NULL);
}

static ssize_t fault_report_proc_write(struct file *file,
				       const char __user *buf,
				       size_t count, loff_t *ppos)
{
	unsigned int val = 0;
	int ret;

	ret = kstrtouint_from_user(buf, count, 10, &val);
	if (ret < 0)
		return ret;
	if (val > 1)
		return -EINVAL;

	fault_report_enabled = (val == 1);
	return count;
}

static const struct proc_ops fault_report_proc_ops = {
	.proc_open = fault_report_proc_open,
	.proc_read = seq_read,
	.proc_write = fault_report_proc_write,
	.proc_lseek = seq_lseek,
	.proc_release = single_release,
};

static int __init fault_report_init(void)
{
	int i, ret;

	for_each_kernel_tracepoint(find_f2fs_fault_tp, NULL);
	if (!tp_f2fs_fault_report) {
		pr_warn("fault_report: tracepoint f2fs_fault_report not found\n");
		return 0;
	}

	fault_report_wq = alloc_ordered_workqueue("fault_report_wq",
						  WQ_MEM_RECLAIM);
	if (!fault_report_wq) {
		pr_err("fault_report: failed to create workqueue\n");
		return -ENOMEM;
	}

	for (i = 0; i < FAULT_REPORT_RATELIMIT_SLOTS; i++) {
		ratelimit_entries[i].key[0] = '\0';
		ratelimit_entries[i].last_jiffies = 0;
	}

	ret = tracepoint_probe_register(tp_f2fs_fault_report,
					get_stack_info, NULL);
	if (ret) {
		pr_err("fault_report: failed to register probe, ret=%d\n", ret);
		destroy_workqueue(fault_report_wq);
		return ret;
	}

	proc_entry = proc_create("fault_report", 0660, NULL,
				 &fault_report_proc_ops);
	if (!proc_entry) {
		tracepoint_probe_unregister(tp_f2fs_fault_report,
					    get_stack_info, NULL);
		tracepoint_synchronize_unregister();
		destroy_workqueue(fault_report_wq);
		pr_err("fault_report: failed to create proc entry");
		return -ENOMEM;
	}

	pr_info("fault_report: module loaded\n");
	return 0;
}

static void __exit fault_report_exit(void)
{
	if (tp_f2fs_fault_report)
		tracepoint_probe_unregister(tp_f2fs_fault_report,
					    get_stack_info, NULL);
	tracepoint_synchronize_unregister();

	if (proc_entry) {
		proc_remove(proc_entry);
		proc_entry = NULL;
	}

	if (fault_report_wq) {
		flush_workqueue(fault_report_wq);
		destroy_workqueue(fault_report_wq);
		fault_report_wq = NULL;
	}
}

module_init(fault_report_init);
module_exit(fault_report_exit);

MODULE_LICENSE("GPL v2");
MODULE_SOFTDEP("pre: miev");
