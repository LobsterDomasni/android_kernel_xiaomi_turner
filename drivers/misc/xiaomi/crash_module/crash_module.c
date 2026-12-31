// SPDX-License-Identifier: GPL-2.0-only
/*
 * Turner Global17 /proc/crash_module text mailbox.
 * Reconstructed for the stock procfs ABI. Each write replaces the buffer,
 * including its leading zero bytes when a nonzero file position is used.
 */
#include <linux/module.h>
#include <linux/proc_fs.h>
#include <linux/spinlock.h>
#include <linux/string.h>
#include <linux/fs.h>

#define CRASH_MAILBOX_SIZE 1024
static char page[CRASH_MAILBOX_SIZE];
static DEFINE_SPINLOCK(page_lock);

static ssize_t crash_module_procs_read(struct file *file, char __user *buf,
				       size_t count, loff_t *pos)
{
	char snapshot[CRASH_MAILBOX_SIZE];

	spin_lock(&page_lock);
	memcpy(snapshot, page, sizeof(snapshot));
	spin_unlock(&page_lock);

	return simple_read_from_buffer(buf, count, pos, snapshot,
				       strnlen(snapshot, sizeof(snapshot)));
}

static ssize_t crash_module_procs_write(struct file *file, const char __user *buf,
					size_t count, loff_t *pos)
{
	char snapshot[CRASH_MAILBOX_SIZE] = {};
	ssize_t ret;

	ret = simple_write_to_buffer(snapshot, sizeof(snapshot), pos, buf,
				     min(count, sizeof(snapshot)));
	if (ret < 0)
		return ret;

	spin_lock(&page_lock);
	memcpy(page, snapshot, sizeof(page));
	spin_unlock(&page_lock);
	return ret;
}

static const struct proc_ops module_ops = {
	.proc_read = crash_module_procs_read,
	.proc_write = crash_module_procs_write,
	.proc_lseek = default_llseek,
};

static int __init crash_module_init(void)
{
	if (!proc_create("crash_module", 0666, NULL, &module_ops)) {
		pr_err("%s: Can't create crash_module proc entry\n", __func__);
		return -ENOMEM;
	}
	pr_info("%s: init done!", __func__);
	return 0;
}

static void __exit crash_module_exit(void)
{
	remove_proc_entry("crash_module", NULL);
}

module_init(crash_module_init);
module_exit(crash_module_exit);
MODULE_LICENSE("GPL v2");
