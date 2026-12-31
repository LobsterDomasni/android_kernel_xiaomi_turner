// SPDX-License-Identifier: GPL-2.0
/*
 * Per-process RSS memory change tracking via tracepoints (rss_monitor)
 * Reconstructed cleanly for Redmi K Pad / Xiaomi Pad Mini (turner, MT6991)
 * Global17 OS4.0.3.0.XAOMIXM (GKI 6.6.118-android15-8).
 */

#include <linux/atomic.h>
#include <linux/cred.h>
#include <linux/hashtable.h>
#include <linux/init.h>
#include <linux/jiffies.h>
#include <linux/jump_label.h>
#include <linux/kernel.h>
#include <linux/ktime.h>
#include <linux/mm.h>
#include <linux/mm_types.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/percpu_counter.h>
#include <linux/proc_fs.h>
#include <linux/rcupdate.h>
#include <linux/sched.h>
#include <linux/seq_file.h>
#include <linux/skbuff.h>
#include <linux/slab.h>
#include <linux/spinlock.h>
#include <linux/string.h>
#include <linux/tracepoint.h>
#include <linux/uaccess.h>
#include <linux/uidgid.h>
#include <linux/workqueue.h>
#include <net/genetlink.h>
#include <net/netlink.h>

#define RSS_MON_HT_BITS			10
#define RSS_MON_DEFAULT_RSS_KB		3072UL
#define RSS_MON_DEFAULT_TIME_MS		2500UL
#define RSS_MON_DEFAULT_EVENT_THRESH	10UL
#define RSS_MON_DEFAULT_MAX_PENDING	256UL
#define RSS_MON_EVENT_ID		50004U

enum rss_mon_attr {
	RSS_MON_ATTR_UNSPEC,
	RSS_MON_ATTR_EVENT_ID,
	RSS_MON_ATTR_TGID,
	RSS_MON_ATTR_PPID,
	RSS_MON_ATTR_UID,
	RSS_MON_ATTR_COMM,
	RSS_MON_ATTR_CUR_RSS,
	RSS_MON_ATTR_PREV_RSS,
	__RSS_MON_ATTR_MAX,
};
#define RSS_MON_ATTR_MAX (__RSS_MON_ATTR_MAX - 1)

struct rss_track_entry {
	struct hlist_node hnode;
	pid_t tgid;
	spinlock_t sample_lock;
	int last_rss[NR_MM_COUNTERS];
	int reserved;
	unsigned long last_report_jiffies;
	struct rcu_head rcu;
};

struct rss_nl_work {
	struct work_struct work;
	pid_t tgid;
	pid_t ppid;
	u32 uid;
	char comm[TASK_COMM_LEN];
	int cur_rss[NR_MM_COUNTERS];
	int prev_rss[NR_MM_COUNTERS];
};

struct rss_monitor_ctx {
	unsigned long rss_threshold_pages;
	unsigned long time_threshold_jiffies;
	DECLARE_HASHTABLE(ht, RSS_MON_HT_BITS);
	int enabled;
	unsigned long rss_threshold_kb;
	unsigned long time_threshold_ms;
	int debug;
	unsigned long event_threshold;
	unsigned long max_pending_works;
	spinlock_t ht_lock;
	struct kmem_cache *entry_cache;
	struct kmem_cache *work_cache;
	struct workqueue_struct *wq;
	atomic_t events_this_sec;
	unsigned long rate_window_start;
	struct proc_dir_entry *proc_dir;
	atomic_t entry_count;
	atomic_t dropped_events;
	atomic_t pending_works;
	struct static_key_false debug_key;
	atomic64_t probe_total_ns;
	atomic64_t probe_count;
};

struct tp_interest {
	const char *name;
	void *func;
	struct tracepoint *tp;
};

static struct rss_monitor_ctx rss_mon;
static DEFINE_MUTEX(rss_enable_mutex);

static const struct genl_multicast_group rss_mon_mcgrps[] = {
	{ .name = "events" },
};

static struct genl_family rss_mon_genl_family __ro_after_init = {
	.name = "RSS_MONITOR",
	.version = 1,
	.maxattr = RSS_MON_ATTR_MAX,
	.module = THIS_MODULE,
	.mcgrps = rss_mon_mcgrps,
	.n_mcgrps = ARRAY_SIZE(rss_mon_mcgrps),
};

static void rss_stat_probe(void *data, struct mm_struct *mm, int member);
static void process_exit_probe(void *data, struct task_struct *p);

static struct tp_interest interests[] = {
	{ .name = "rss_stat", .func = rss_stat_probe, .tp = NULL },
	{ .name = "sched_process_exit", .func = process_exit_probe, .tp = NULL },
};

static void lookup_tracepoints(struct tracepoint *tp, void *ignore)
{
	int i;

	for (i = 0; i < ARRAY_SIZE(interests); i++) {
		if (strcmp(interests[i].name, tp->name) == 0)
			interests[i].tp = tp;
	}
}

static bool rss_comm_filtered(const char *comm)
{
	if (strcmp(comm, "sh") == 0)
		return true;
	return strcmp(comm, "dumpsys") == 0;
}

static DEFINE_SPINLOCK(rss_rate_lock);

static bool rss_rate_allow(void)
{
	unsigned long now = jiffies;
	int cnt;

	unsigned long flags;

	spin_lock_irqsave(&rss_rate_lock, flags);
	if (time_after(now, rss_mon.rate_window_start + HZ)) {
		atomic_set(&rss_mon.events_this_sec, 0);
		rss_mon.rate_window_start = now;
	}

	cnt = atomic_inc_return(&rss_mon.events_this_sec);
	spin_unlock_irqrestore(&rss_rate_lock, flags);
	if ((unsigned long)cnt > rss_mon.event_threshold) {
		atomic_inc(&rss_mon.dropped_events);
		if (static_branch_unlikely(&rss_mon.debug_key))
			pr_err("rss_monitor: rate limited, dropped=%d\n",
			       atomic_read(&rss_mon.dropped_events));
		return false;
	}
	return true;
}

static void rss_track_entry_free_rcu(struct rcu_head *head)
{
	struct rss_track_entry *entry = container_of(head, struct rss_track_entry, rcu);

	kmem_cache_free(rss_mon.entry_cache, entry);
}

static void rss_nl_send_work(struct work_struct *work)
{
	struct rss_nl_work *w = container_of(work, struct rss_nl_work, work);
	s64 cur_bytes[NR_MM_COUNTERS];
	s64 prev_bytes[NR_MM_COUNTERS];
	struct sk_buff *skb;
	void *hdr;
	int i, ret;
	size_t payload_sz;

	for (i = 0; i < NR_MM_COUNTERS; i++) {
		cur_bytes[i] = (s64)w->cur_rss[i] << PAGE_SHIFT;
		prev_bytes[i] = (s64)w->prev_rss[i] << PAGE_SHIFT;
	}

	payload_sz = nla_total_size(sizeof(u32)) * 4 +
		     nla_total_size(TASK_COMM_LEN) +
		     nla_total_size(sizeof(cur_bytes)) * 2;

	skb = genlmsg_new(payload_sz, GFP_KERNEL);
	if (!skb) {
		if (static_branch_unlikely(&rss_mon.debug_key))
			pr_err("rss_monitor: send failed tgid=%d ret=-ENOMEM\n",
			       w->tgid);
		goto out_free;
	}

	hdr = genlmsg_put(skb, 0, 0, &rss_mon_genl_family, 0, 0);
	if (!hdr)
		goto err_msgsize;

	if (nla_put_u32(skb, RSS_MON_ATTR_EVENT_ID, RSS_MON_EVENT_ID))
		goto err_msgsize;
	if (nla_put_s32(skb, RSS_MON_ATTR_TGID, w->tgid))
		goto err_msgsize;
	if (nla_put_s32(skb, RSS_MON_ATTR_PPID, w->ppid))
		goto err_msgsize;
	if (nla_put_u32(skb, RSS_MON_ATTR_UID, w->uid))
		goto err_msgsize;
	if (nla_put(skb, RSS_MON_ATTR_COMM, TASK_COMM_LEN, w->comm))
		goto err_msgsize;
	if (nla_put(skb, RSS_MON_ATTR_CUR_RSS, sizeof(cur_bytes), cur_bytes))
		goto err_msgsize;
	if (nla_put(skb, RSS_MON_ATTR_PREV_RSS, sizeof(prev_bytes), prev_bytes))
		goto err_msgsize;

	genlmsg_end(skb, hdr);

	ret = genlmsg_multicast(&rss_mon_genl_family, skb, 0, 0, GFP_KERNEL);
	if (ret < 0) {
		if (ret == -ESRCH) {
			if (static_branch_unlikely(&rss_mon.debug_key))
				pr_err("rss_monitor: no listener, skip send\n");
		} else {
			if (static_branch_unlikely(&rss_mon.debug_key))
				pr_err("rss_monitor: send failed tgid=%d ret=%d\n",
				       w->tgid, ret);
		}
	} else {
		if (static_branch_unlikely(&rss_mon.debug_key))
			pr_err("rss_monitor: sent tgid=%d\n", w->tgid);
	}
	goto out_free;

err_msgsize:
	if (static_branch_unlikely(&rss_mon.debug_key))
		pr_err("rss_monitor: send failed tgid=%d ret=-EMSGSIZE\n",
		       w->tgid);
	nlmsg_free(skb);

out_free:
	atomic_dec(&rss_mon.pending_works);
	kmem_cache_free(rss_mon.work_cache, w);
}

static bool rss_check_and_report(struct rss_track_entry *entry,
				 struct task_struct *task,
				 int member, int prev_val, int cur_val)
{
	unsigned long now = jiffies;
	struct rss_nl_work *w;
	u32 uid;

	if (entry->last_report_jiffies &&
	    time_before(now, entry->last_report_jiffies + rss_mon.time_threshold_jiffies)) {
		if (static_branch_unlikely(&rss_mon.debug_key))
			pr_err("rss_monitor: throttled tgid=%d\n", entry->tgid);
		return false;
	}

	if (!rss_rate_allow())
		return false;

	if ((unsigned long)atomic_read(&rss_mon.pending_works) >= rss_mon.max_pending_works) {
		atomic_inc(&rss_mon.dropped_events);
		return false;
	}

	w = kmem_cache_alloc(rss_mon.work_cache, GFP_ATOMIC);
	if (!w) {
		atomic_inc(&rss_mon.dropped_events);
		return false;
	}

	w->tgid = entry->tgid;
	rcu_read_lock();
	w->ppid = rcu_dereference(task->real_parent)->tgid;
	uid = __kuid_val(task_uid(task));
	rcu_read_unlock();
	w->uid = uid;
	memcpy(w->comm, task->comm, TASK_COMM_LEN);
	memcpy(w->cur_rss, entry->last_rss, sizeof(w->cur_rss));
	memcpy(w->prev_rss, entry->last_rss, sizeof(w->prev_rss));
	w->cur_rss[member] = cur_val;
	w->prev_rss[member] = prev_val;

	INIT_WORK(&w->work, rss_nl_send_work);
	atomic_inc(&rss_mon.pending_works);
	queue_work(rss_mon.wq, &w->work);

	entry->last_report_jiffies = now;

	if (static_branch_unlikely(&rss_mon.debug_key))
		pr_err("rss_monitor: report tgid=%d comm=%s member=%d delta=%d pages\n",
		       entry->tgid, task->comm, member, cur_val - prev_val);

	return true;
}

static void rss_ht_try_insert(pid_t tgid, struct task_struct *task,
			      struct mm_struct *mm)
{
	struct rss_track_entry *entry, *cur;

	if (rss_comm_filtered(task->comm)) {
		if (static_branch_unlikely(&rss_mon.debug_key))
			pr_err("rss_monitor: filtered tgid=%d comm=%s\n",
			       tgid, task->comm);
		return;
	}

	entry = kmem_cache_alloc(rss_mon.entry_cache, GFP_ATOMIC);
	if (!entry)
		return;

	entry->tgid = tgid;
	entry->last_rss[MM_FILEPAGES] = (int)get_mm_counter(mm, MM_FILEPAGES);
	entry->last_rss[MM_ANONPAGES] = (int)get_mm_counter(mm, MM_ANONPAGES);
	entry->last_rss[MM_SWAPENTS] = (int)get_mm_counter(mm, MM_SWAPENTS);
	entry->last_rss[MM_SHMEMPAGES] = (int)get_mm_counter(mm, MM_SHMEMPAGES);
	entry->reserved = 0;
	spin_lock_init(&entry->sample_lock);
	entry->last_report_jiffies = 0;

	spin_lock(&rss_mon.ht_lock);
	hash_for_each_possible(rss_mon.ht, cur, hnode, tgid) {
		if (cur->tgid == tgid) {
			spin_unlock(&rss_mon.ht_lock);
			kmem_cache_free(rss_mon.entry_cache, entry);
			if (static_branch_unlikely(&rss_mon.debug_key))
				pr_err("rss_monitor: dup tgid=%d, skip insert\n",
				       tgid);
			return;
		}
	}
	hash_add_rcu(rss_mon.ht, &entry->hnode, tgid);
	atomic_inc(&rss_mon.entry_count);
	spin_unlock(&rss_mon.ht_lock);

	if (static_branch_unlikely(&rss_mon.debug_key))
		pr_err("rss_monitor: insert tgid=%d comm=%s\n",
		       tgid, task->comm);
}

static void rss_stat_probe(void *data, struct mm_struct *mm, int member)
{
	ktime_t start = 0;
	struct task_struct *task;
	struct rss_track_entry *entry;
	pid_t tgid;

	if (static_branch_unlikely(&rss_mon.debug_key))
		start = ktime_get();

	if ((unsigned int)member >= NR_MM_COUNTERS)
		return;
	rcu_read_lock();
	task = current;
	if (task->mm != mm) {
		task = READ_ONCE(mm->owner);
		if (!task)
			goto out;
	}

	if (task->flags & PF_KTHREAD)
		goto out;

	tgid = task->tgid;
	if (task->pid != tgid)
		goto out;

	hash_for_each_possible_rcu(rss_mon.ht, entry, hnode, tgid) {
		if (entry->tgid == tgid) {
			int cur = (int)get_mm_counter(mm, member);
			int prev;
			unsigned long flags, delta;

			if (!spin_trylock_irqsave(&entry->sample_lock, flags))
				goto out;
			prev = entry->last_rss[member];
			delta = abs((long)cur - prev);

			if ((unsigned long)delta >= rss_mon.rss_threshold_pages) {
				if (rss_check_and_report(entry, task, member, prev, cur))
					entry->last_rss[member] = cur;
			}
			spin_unlock_irqrestore(&entry->sample_lock, flags);
			goto out;
		}
	}

	rss_ht_try_insert(tgid, task, mm);

out:
	rcu_read_unlock();
	if (static_branch_unlikely(&rss_mon.debug_key) && start) {
		atomic64_add(ktime_to_ns(ktime_sub(ktime_get(), start)),
			     &rss_mon.probe_total_ns);
		atomic64_inc(&rss_mon.probe_count);
	}
}

static void process_exit_probe(void *data, struct task_struct *p)
{
	struct rss_track_entry *entry;
	pid_t tgid = p->pid;

	if (tgid != p->tgid)
		return;

	spin_lock(&rss_mon.ht_lock);
	hash_for_each_possible(rss_mon.ht, entry, hnode, tgid) {
		if (entry->tgid == tgid) {
			hash_del_rcu(&entry->hnode);
			atomic_dec(&rss_mon.entry_count);
			spin_unlock(&rss_mon.ht_lock);
			if (static_branch_unlikely(&rss_mon.debug_key))
				pr_err("rss_monitor: exit tgid=%d\n", tgid);
			call_rcu(&entry->rcu, rss_track_entry_free_rcu);
			return;
		}
	}
	spin_unlock(&rss_mon.ht_lock);
}

static int proc_enable_show(struct seq_file *m, void *v)
{
	seq_printf(m, "%d\n", rss_mon.enabled);
	return 0;
}

static int proc_enable_open(struct inode *inode, struct file *file)
{
	return single_open(file, proc_enable_show, NULL);
}

static ssize_t proc_enable_write(struct file *file, const char __user *buf,
				 size_t count, loff_t *ppos)
{
	int val = 0;
	int ret;

	ret = kstrtoint_from_user(buf, count, 10, &val);
	if (ret)
		return ret;
	if (val != 0 && val != 1)
		return -EINVAL;

	mutex_lock(&rss_enable_mutex);
	if (val == 1 && !rss_mon.enabled) {
		atomic_set(&rss_mon.dropped_events, 0);
		atomic_set(&rss_mon.events_this_sec, 0);
		ret = tracepoint_probe_register(interests[0].tp,
						interests[0].func, NULL);
		if (ret) {
			mutex_unlock(&rss_enable_mutex);
			return ret;
		}
		rss_mon.enabled = 1;
		pr_err("rss_monitor: enabled\n");
	} else if (val == 0 && rss_mon.enabled) {
		struct rss_track_entry *entry;
		struct hlist_node *tmp;
		int bkt;

		rss_mon.enabled = 0;
		tracepoint_probe_unregister(interests[0].tp,
					    interests[0].func, NULL);
		tracepoint_synchronize_unregister();
		rcu_barrier();
		flush_workqueue(rss_mon.wq);

		spin_lock(&rss_mon.ht_lock);
		hash_for_each_safe(rss_mon.ht, bkt, tmp, entry, hnode) {
			hlist_del_init(&entry->hnode);
			kmem_cache_free(rss_mon.entry_cache, entry);
		}
		atomic_set(&rss_mon.entry_count, 0);
		spin_unlock(&rss_mon.ht_lock);

		atomic_set(&rss_mon.dropped_events, 0);
		atomic_set(&rss_mon.events_this_sec, 0);
		atomic64_set(&rss_mon.probe_total_ns, 0);
		atomic64_set(&rss_mon.probe_count, 0);
		pr_err("rss_monitor: disabled\n");
	}
	mutex_unlock(&rss_enable_mutex);
	return count;
}

static const struct proc_ops proc_enable_ops = {
	.proc_open = proc_enable_open,
	.proc_read = seq_read,
	.proc_write = proc_enable_write,
	.proc_lseek = seq_lseek,
	.proc_release = single_release,
};

static int proc_rss_threshold_show(struct seq_file *m, void *v)
{
	seq_printf(m, "%lu\n", rss_mon.rss_threshold_kb);
	return 0;
}

static int proc_rss_threshold_open(struct inode *inode, struct file *file)
{
	return single_open(file, proc_rss_threshold_show, NULL);
}

static ssize_t proc_rss_threshold_write(struct file *file,
					const char __user *buf,
					size_t count, loff_t *ppos)
{
	unsigned long val = 0;
	int ret;

	ret = kstrtoul_from_user(buf, count, 10, &val);
	if (ret)
		return ret;

	rss_mon.rss_threshold_kb = val;
	rss_mon.rss_threshold_pages = val >> (PAGE_SHIFT - 10);
	return count;
}

static const struct proc_ops proc_rss_threshold_ops = {
	.proc_open = proc_rss_threshold_open,
	.proc_read = seq_read,
	.proc_write = proc_rss_threshold_write,
	.proc_lseek = seq_lseek,
	.proc_release = single_release,
};

static int proc_time_threshold_show(struct seq_file *m, void *v)
{
	seq_printf(m, "%lu\n", rss_mon.time_threshold_ms);
	return 0;
}

static int proc_time_threshold_open(struct inode *inode, struct file *file)
{
	return single_open(file, proc_time_threshold_show, NULL);
}

static ssize_t proc_time_threshold_write(struct file *file,
					 const char __user *buf,
					 size_t count, loff_t *ppos)
{
	unsigned long val = 0;
	int ret;

	ret = kstrtoul_from_user(buf, count, 10, &val);
	if (ret)
		return ret;

	rss_mon.time_threshold_ms = val;
	rss_mon.time_threshold_jiffies = msecs_to_jiffies(val);
	return count;
}

static const struct proc_ops proc_time_threshold_ops = {
	.proc_open = proc_time_threshold_open,
	.proc_read = seq_read,
	.proc_write = proc_time_threshold_write,
	.proc_lseek = seq_lseek,
	.proc_release = single_release,
};

static int proc_debug_show(struct seq_file *m, void *v)
{
	seq_printf(m, "%d\n", rss_mon.debug);
	return 0;
}

static int proc_debug_open(struct inode *inode, struct file *file)
{
	return single_open(file, proc_debug_show, NULL);
}

static ssize_t proc_debug_write(struct file *file, const char __user *buf,
				size_t count, loff_t *ppos)
{
	int val = 0;
	int ret;

	ret = kstrtoint_from_user(buf, count, 10, &val);
	if (ret)
		return ret;
	if (val != 0 && val != 1)
		return -EINVAL;

	mutex_lock(&rss_enable_mutex);
	if (val && !rss_mon.debug) {
		static_branch_enable(&rss_mon.debug_key);
		rss_mon.debug = 1;
	} else if (!val && rss_mon.debug) {
		static_branch_disable(&rss_mon.debug_key);
		rss_mon.debug = 0;
	}
	mutex_unlock(&rss_enable_mutex);
	return count;
}

static const struct proc_ops proc_debug_ops = {
	.proc_open = proc_debug_open,
	.proc_read = seq_read,
	.proc_write = proc_debug_write,
	.proc_lseek = seq_lseek,
	.proc_release = single_release,
};

static int proc_event_threshold_show(struct seq_file *m, void *v)
{
	seq_printf(m, "%lu\n", rss_mon.event_threshold);
	return 0;
}

static int proc_event_threshold_open(struct inode *inode, struct file *file)
{
	return single_open(file, proc_event_threshold_show, NULL);
}

static ssize_t proc_event_threshold_write(struct file *file,
					  const char __user *buf,
					  size_t count, loff_t *ppos)
{
	unsigned long val = 0;
	int ret;

	ret = kstrtoul_from_user(buf, count, 10, &val);
	if (ret)
		return ret;
	if (!val)
		return -EINVAL;

	rss_mon.event_threshold = val;
	return count;
}

static const struct proc_ops proc_event_threshold_ops = {
	.proc_open = proc_event_threshold_open,
	.proc_read = seq_read,
	.proc_write = proc_event_threshold_write,
	.proc_lseek = seq_lseek,
	.proc_release = single_release,
};

static int proc_max_pending_works_show(struct seq_file *m, void *v)
{
	seq_printf(m, "%lu\n", rss_mon.max_pending_works);
	return 0;
}

static int proc_max_pending_works_open(struct inode *inode, struct file *file)
{
	return single_open(file, proc_max_pending_works_show, NULL);
}

static ssize_t proc_max_pending_works_write(struct file *file,
					    const char __user *buf,
					    size_t count, loff_t *ppos)
{
	unsigned long val = 0;
	int ret;

	ret = kstrtoul_from_user(buf, count, 10, &val);
	if (ret)
		return ret;
	if (!val)
		return -EINVAL;

	rss_mon.max_pending_works = val;
	return count;
}

static const struct proc_ops proc_max_pending_works_ops = {
	.proc_open = proc_max_pending_works_open,
	.proc_read = seq_read,
	.proc_write = proc_max_pending_works_write,
	.proc_lseek = seq_lseek,
	.proc_release = single_release,
};

static int proc_stats_show(struct seq_file *m, void *v)
{
	int cnt = atomic_read(&rss_mon.entry_count);

	seq_printf(m, "entry_count: %d\n", cnt);
	seq_printf(m, "memory_bytes: %zu\n",
		   (size_t)cnt * sizeof(struct rss_track_entry));
	seq_printf(m, "events_this_sec: %d\n",
		   atomic_read(&rss_mon.events_this_sec));
	seq_printf(m, "dropped_events: %d\n",
		   atomic_read(&rss_mon.dropped_events));
	seq_printf(m, "pending_works: %d\n",
		   atomic_read(&rss_mon.pending_works));

	if (rss_mon.debug) {
		s64 total = atomic64_read(&rss_mon.probe_total_ns);
		s64 n = atomic64_read(&rss_mon.probe_count);

		seq_printf(m, "probe_avg_ns: %lld\n", n > 0 ? total / n : 0LL);
	}
	return 0;
}

static int proc_stats_open(struct inode *inode, struct file *file)
{
	return single_open(file, proc_stats_show, NULL);
}

static ssize_t proc_stats_write(struct file *file, const char __user *buf,
				size_t count, loff_t *ppos)
{
	int val = 0;
	int ret;

	ret = kstrtoint_from_user(buf, count, 10, &val);
	if (ret)
		return ret;
	if (val != 1)
		return -EINVAL;

	atomic_set(&rss_mon.dropped_events, 0);
	atomic_set(&rss_mon.events_this_sec, 0);
	atomic64_set(&rss_mon.probe_total_ns, 0);
	atomic64_set(&rss_mon.probe_count, 0);
	return count;
}

static const struct proc_ops proc_stats_ops = {
	.proc_open = proc_stats_open,
	.proc_read = seq_read,
	.proc_write = proc_stats_write,
	.proc_lseek = seq_lseek,
	.proc_release = single_release,
};

static int __init rss_monitor_init(void)
{
	int i, ret;

	rss_mon.enabled = 0;
	rss_mon.rss_threshold_kb = RSS_MON_DEFAULT_RSS_KB;
	rss_mon.time_threshold_ms = RSS_MON_DEFAULT_TIME_MS;
	rss_mon.rss_threshold_pages = (RSS_MON_DEFAULT_RSS_KB << 10) >> PAGE_SHIFT;
	rss_mon.time_threshold_jiffies = msecs_to_jiffies(RSS_MON_DEFAULT_TIME_MS);
	rss_mon.debug = 0;
	rss_mon.event_threshold = RSS_MON_DEFAULT_EVENT_THRESH;
	rss_mon.max_pending_works = RSS_MON_DEFAULT_MAX_PENDING;

	hash_init(rss_mon.ht);
	spin_lock_init(&rss_mon.ht_lock);
	atomic_set(&rss_mon.entry_count, 0);
	atomic_set(&rss_mon.dropped_events, 0);
	atomic_set(&rss_mon.pending_works, 0);
	atomic_set(&rss_mon.events_this_sec, 0);
	rss_mon.rate_window_start = jiffies;
	atomic64_set(&rss_mon.probe_total_ns, 0);
	atomic64_set(&rss_mon.probe_count, 0);

	rss_mon.entry_cache = kmem_cache_create("rss_track_entry",
						sizeof(struct rss_track_entry),
						0, 0, NULL);
	if (!rss_mon.entry_cache)
		return -ENOMEM;

	rss_mon.work_cache = kmem_cache_create("rss_nl_work",
					       sizeof(struct rss_nl_work),
					       0, 0, NULL);
	if (!rss_mon.work_cache) {
		ret = -ENOMEM;
		goto err_entry_cache;
	}

	rss_mon.wq = alloc_workqueue("rss_mon_wq", WQ_UNBOUND | WQ_MEM_RECLAIM, 0);
	if (!rss_mon.wq) {
		ret = -ENOMEM;
		goto err_work_cache;
	}

	ret = genl_register_family(&rss_mon_genl_family);
	if (ret)
		goto err_wq;

	for_each_kernel_tracepoint(lookup_tracepoints, NULL);
	for (i = 0; i < ARRAY_SIZE(interests); i++) {
		if (!interests[i].tp) {
			pr_err("rss_monitor: tracepoint %s not found\n",
			       interests[i].name);
			ret = -ENOENT;
			goto err_genl;
		}
	}

	ret = tracepoint_probe_register(interests[1].tp, interests[1].func, NULL);
	if (ret)
		goto err_genl;

	rss_mon.proc_dir = proc_mkdir("rss_monitor", NULL);
	if (!rss_mon.proc_dir) {
		ret = -ENOMEM;
		goto err_exit_probe;
	}

	if (!proc_create("rss_threshold", 0644, rss_mon.proc_dir, &proc_rss_threshold_ops) ||
	    !proc_create("time_threshold", 0644, rss_mon.proc_dir, &proc_time_threshold_ops) ||
	    !proc_create("debug", 0644, rss_mon.proc_dir, &proc_debug_ops) ||
	    !proc_create("event_threshold", 0644, rss_mon.proc_dir, &proc_event_threshold_ops) ||
	    !proc_create("max_pending_works", 0644, rss_mon.proc_dir, &proc_max_pending_works_ops) ||
	    !proc_create("stats", 0644, rss_mon.proc_dir, &proc_stats_ops) ||
	    !proc_create("enable", 0644, rss_mon.proc_dir, &proc_enable_ops)) {
		ret = -ENOMEM;
		goto err_proc;
	}

	pr_err("rss_monitor: loaded\n");
	return 0;

err_proc:
	proc_remove(rss_mon.proc_dir);
err_exit_probe:
	tracepoint_probe_unregister(interests[1].tp, interests[1].func, NULL);
	tracepoint_synchronize_unregister();
err_genl:
	genl_unregister_family(&rss_mon_genl_family);
err_wq:
	destroy_workqueue(rss_mon.wq);
err_work_cache:
	kmem_cache_destroy(rss_mon.work_cache);
err_entry_cache:
	kmem_cache_destroy(rss_mon.entry_cache);
	return ret;
}

static void __exit rss_monitor_exit(void)
{
	struct rss_track_entry *entry;
	struct hlist_node *tmp;
	int bkt;

	proc_remove(rss_mon.proc_dir);
	if (rss_mon.enabled)
		tracepoint_probe_unregister(interests[0].tp,
					    interests[0].func, NULL);

	tracepoint_probe_unregister(interests[1].tp, interests[1].func, NULL);
	tracepoint_synchronize_unregister();
	rcu_barrier();

	flush_workqueue(rss_mon.wq);
	destroy_workqueue(rss_mon.wq);
	genl_unregister_family(&rss_mon_genl_family);

	spin_lock(&rss_mon.ht_lock);
	hash_for_each_safe(rss_mon.ht, bkt, tmp, entry, hnode) {
		hlist_del_init(&entry->hnode);
		kmem_cache_free(rss_mon.entry_cache, entry);
	}
	atomic_set(&rss_mon.entry_count, 0);
	spin_unlock(&rss_mon.ht_lock);

	kmem_cache_destroy(rss_mon.entry_cache);
	kmem_cache_destroy(rss_mon.work_cache);
	pr_err("rss_monitor: unloaded\n");
}

module_init(rss_monitor_init);
module_exit(rss_monitor_exit);

MODULE_LICENSE("GPL");
MODULE_AUTHOR("gaoxiang17 <gaoxiang17@xiaomi.com>");
MODULE_DESCRIPTION("Per-process RSS memory change tracking via tracepoints");
