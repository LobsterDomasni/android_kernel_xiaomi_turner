
#define pr_fmt(fmt) "mi_scene_swappiness: " fmt
#include <linux/module.h>
#include <linux/types.h>
#include <trace/hooks/vmscan.h>
#include <trace/hooks/sched.h>
#include <linux/swap.h>
#include <linux/proc_fs.h>
#include <linux/mm.h>
static int s_anon_swappiness = 60;
static int h_anon_swappiness = 160;
static int zero_anon_swappiness = 0;
static int free_swap_threshold = 25600;
static struct proc_dir_entry *swappiness_entry;
#define PARA_BUF_LEN 128

#define MAX_WHITELIST 2
#define SCENE_FILE_THRESHOLD 51200
static struct proc_dir_entry *pids_entry;
static struct proc_dir_entry *scene_root;
static DEFINE_SPINLOCK(whitelist_lock);
static bool valid_pid_whitelist[MAX_WHITELIST];
static pid_t pid_whitelist[MAX_WHITELIST];

static int find_pid_slot(pid_t pid)
{
	int i;

	for (i = 0; i < MAX_WHITELIST; i++)
		if (valid_pid_whitelist[i] && pid_whitelist[i] == pid)
			return i;
	return -1;
}

static bool in_whitelist(pid_t pid)
{
	unsigned long flags;
	bool found;

	spin_lock_irqsave(&whitelist_lock, flags);
	found = find_pid_slot(pid) >= 0;
	spin_unlock_irqrestore(&whitelist_lock, flags);
	return found;
}

static void to_set_swappiness(void *data, int *swappiness)
{
	struct task_struct *leader = current->group_leader;

	if (get_nr_swap_pages() < READ_ONCE(free_swap_threshold)) {
		*swappiness = zero_anon_swappiness;
	} else if (current_is_kswapd()) {
		*swappiness = READ_ONCE(h_anon_swappiness);
	} else if (strcmp(current->comm, "swapon01") &&
		   (!READ_ONCE(leader->signal->oom_score_adj) ||
		    !strcmp(leader->comm, "com.miui.home") ||
		    in_whitelist(leader->pid)) &&
		   global_node_page_state(NR_INACTIVE_FILE) > SCENE_FILE_THRESHOLD) {
		*swappiness = zero_anon_swappiness;
	} else {
		*swappiness = READ_ONCE(s_anon_swappiness);
	}
}

static void free_task_remove_from_whitelist(void *data, struct task_struct *task)
{
	unsigned long flags;
	int slot;

	if (!task || task->pid != task->tgid)
		return;
	spin_lock_irqsave(&whitelist_lock, flags);
	slot = find_pid_slot(task->pid);
	if (slot >= 0)
		valid_pid_whitelist[slot] = false;
	spin_unlock_irqrestore(&whitelist_lock, flags);
}

static ssize_t pids_write(struct file *file, const char __user *buff,
			  size_t len, loff_t *ppos)
{
	char buf[32], *str;
	unsigned long flags;
	int pid, slot;
	bool remove;
	ssize_t ret = len;

	if (!len || len >= sizeof(buf))
		return -EINVAL;
	if (copy_from_user(buf, buff, len))
		return -EFAULT;
	buf[len] = '\0';
	str = strim(buf);
	remove = *str == '-';
	if (remove)
		str++;
	if (!*str || kstrtoint(str, 0, &pid) || pid <= 0)
		return -EINVAL;

	spin_lock_irqsave(&whitelist_lock, flags);
	slot = find_pid_slot(pid);
	if (remove) {
		if (slot >= 0)
			valid_pid_whitelist[slot] = false;
	} else if (slot < 0) {
		for (slot = 0; slot < MAX_WHITELIST; slot++)
			if (!valid_pid_whitelist[slot])
				break;
		if (slot == MAX_WHITELIST) {
			ret = -ENOSPC;
		} else {
			pid_whitelist[slot] = pid;
			valid_pid_whitelist[slot] = true;
		}
	}
	spin_unlock_irqrestore(&whitelist_lock, flags);
	return ret;
}

static ssize_t pids_read(struct file *file, char __user *buffer,
			 size_t count, loff_t *off)
{
	char buf[256];
	pid_t active[MAX_WHITELIST];
	unsigned long flags;
	int n = 0, len, i;

	spin_lock_irqsave(&whitelist_lock, flags);
	for (i = 0; i < MAX_WHITELIST; i++)
		if (valid_pid_whitelist[i])
			active[n++] = pid_whitelist[i];
	spin_unlock_irqrestore(&whitelist_lock, flags);

	if (!n) {
		len = snprintf(buf, sizeof(buf), "No pids in whitelist\n");
	} else {
		len = snprintf(buf, sizeof(buf), "Total %d pids in whitelist (max: %d):\n",
			       n, MAX_WHITELIST);
		for (i = 0; i < n; i++)
			len += snprintf(buf + len, sizeof(buf) - len, "%d ", active[i]);
		buf[len - 1] = '\n';
	}
	return simple_read_from_buffer(buffer, count, off, buf, len);
}

static const struct proc_ops proc_pids_ops = {
	.proc_write = pids_write,
	.proc_read = pids_read,
	.proc_lseek = default_llseek,
};

static int register_scene_swappiness_vendor_hooks(void)
{
	int ret;

	ret = register_trace_android_vh_tune_swappiness(to_set_swappiness, NULL);
	if (ret)
		return ret;
	ret = register_trace_android_vh_free_task(free_task_remove_from_whitelist, NULL);
	if (ret)
		unregister_trace_android_vh_tune_swappiness(to_set_swappiness, NULL);
	if (ret)
		tracepoint_synchronize_unregister();
	return ret;
}

static void destroy_swappiness_proc(void)
{
	proc_remove(scene_root);
}

static void unregister_scene_swappiness_vendor_hooks(void)
{
	unregister_trace_android_vh_free_task(free_task_remove_from_whitelist, NULL);
	unregister_trace_android_vh_tune_swappiness(to_set_swappiness, NULL);
}

static inline bool check_val(char *buf, char *token, unsigned long *val)
{
	int ret = -EINVAL;
	char *str = strstr(buf, token);
	if (!str)
		return ret;
	ret = kstrtoul(str + strlen(token), 0, val);
	if (ret)
		return -EINVAL;
	if (*val > 200) {
		pr_err("%lu is invalid\n", *val);
		return -EINVAL;
	}
	return 0;
}
static ssize_t swappiness_write(struct file *file,
		const char __user *buff, size_t len, loff_t *ppos)
{
	char kbuf[PARA_BUF_LEN] = {'\0'};
	char *str;
	long val;
	if (len > PARA_BUF_LEN - 1) {
		pr_err("len %lu is too long\n", len);
		return -EINVAL;
	}
	if (copy_from_user(&kbuf, buff, len))
		return -EFAULT;
	kbuf[len] = '\0';
	str = strstrip(kbuf);
	if (!str) {
		pr_err("buff %s is invalid\n", kbuf);
		return -EINVAL;
	}
	if (!check_val(str, "h_anon_swappiness=", &val)) {
		h_anon_swappiness = val;
		return len;
	}
	if (!check_val(str, "s_anon_swappiness=", &val)) {
		s_anon_swappiness = val;
		return len;
	}
	if (!check_val(str, "free_swap_threshold=", &val)) {
		free_swap_threshold = val*2560;
		return len;
	}
	return -EINVAL;
}
static ssize_t swappiness_read(struct file *file,
		char __user *buffer, size_t count, loff_t *off)
{
	char kbuf[PARA_BUF_LEN] = {'\0'};
	int len;
	len = snprintf(kbuf, PARA_BUF_LEN,
			"Tend to recycle file pages,s_anon_swappiness: %d\n", s_anon_swappiness);
	len += snprintf(kbuf + len, PARA_BUF_LEN - len,
			"h_anon_swappiness: %d\n", h_anon_swappiness);
	len += snprintf(kbuf + len, PARA_BUF_LEN - len,
			"free_swap_threshold: %d\n", free_swap_threshold);
	if (len == PARA_BUF_LEN)
		kbuf[len - 1] = '\0';
	if (len > *off)
		len -= *off;
	else
		len = 0;
	if (copy_to_user(buffer, kbuf + *off, (len < count ? len : count)))
		return -EFAULT;
	*off += (len < count ? len : count);
	return (len < count ? len : count);
}
static const struct proc_ops proc_swappiness_ops = {
	.proc_write          = swappiness_write,
	.proc_read		= swappiness_read,
	.proc_lseek		= default_llseek,
};

static int __init create_swappiness_proc(void)
{
	scene_root = proc_mkdir("mi_mem_swappiness", NULL);
	if (!scene_root)
		return -ENOMEM;
	swappiness_entry = proc_create("swappiness_para", 0666, scene_root, &proc_swappiness_ops);
	pids_entry = proc_create("pids", 0666, scene_root, &proc_pids_ops);
	if (!swappiness_entry || !pids_entry) {
		destroy_swappiness_proc();
		return -ENOMEM;
	}
	return 0;
}

static int __init scene_swappiness_init(void)
{
	int ret = 0;
	ret = create_swappiness_proc();
	if (ret)
		return ret;
	ret = register_scene_swappiness_vendor_hooks();
	if (ret != 0) {
		destroy_swappiness_proc();
		return ret;
	}
	pr_info("scene_swappiness_init succeed!\n");
	return 0;
}
static void __exit scene_swappiness_exit(void)
{
	unregister_scene_swappiness_vendor_hooks();
	tracepoint_synchronize_unregister();
	destroy_swappiness_proc();
	pr_info("scene_swappiness_exit succeed!\n");
	return;
}
module_init(scene_swappiness_init);
module_exit(scene_swappiness_exit);
module_param_named(kswapd_vm_swappiness, h_anon_swappiness, int, S_IRUGO | S_IWUSR);
module_param_named(vm_swappiness, s_anon_swappiness, int, S_IRUGO | S_IWUSR);
MODULE_LICENSE("GPL v2");
