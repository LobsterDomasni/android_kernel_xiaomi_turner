/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef TURNER_ZGROUP_POOL_H
#define TURNER_ZGROUP_POOL_H

#include <linux/kref.h>
#include <linux/spinlock.h>

/* Shared with the turner ZRAM group I/O path. The caller owns the pool. */
struct zgroup_pool {
	struct kref kref;
	spinlock_t lock;
	unsigned int nr_pages;
	struct list_head head;
};

#endif
