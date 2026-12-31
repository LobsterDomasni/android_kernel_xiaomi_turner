// SPDX-License-Identifier: GPL-2.0
/* Run the driver selection and completion code against deterministic mock I/O. */
#include <assert.h>
#include <errno.h>
#include <limits.h>
#include <stdint.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
typedef uint64_t u64;
typedef uint32_t u32;
#define PAGE_SHIFT 12
#define PAGE_SIZE 4096
#define MAX_WRITEBACK_SIZE 32
#define TURNER_WB_HOST_TEST
#define module_param(a,b,c)
#define MODULE_PARM_DESC(a,b)
#define rcu_read_lock()
#define rcu_read_unlock()
#define PageSwapCache(p) ((p)->swap)
#define PageAnon(p) ((p)->anon)
#define page_memcg(p) ((p)->cg)
struct mem_cgroup { struct { u64 serial_nr; } css; };
struct page { bool swap, anon; struct mem_cgroup *cg; int data; };
struct writeback_batch_pages { struct page *page; int index; };
struct slot { u64 owner_serial; int size, flags, block, data; };
struct zram {
	struct slot table[8];
	struct page *writeback_pages;
	int backing_dev, nr_pages, bd_wb_limit, wb_limit_enable;
	u64 disksize;
	struct { int pages_stored, bd_writes; } stats;
};
static struct zram dev;
static struct page scratch;
static int locked, allocated, fail, interrupt, reads, disk[9];
enum { ZRAM_SAME=1, ZRAM_WB=2, ZRAM_UNDER_WB=4, ZRAM_IDLE=8 };
#define zram_slot_lock(z,i) do { assert(!locked); locked = (i)+1; } while (0)
#define zram_slot_unlock(z,i) do { assert(locked == (i)+1); locked = 0; } while (0)
#define slot(z,i) (assert(locked == (i)+1), &(z)->table[i])
#define zram_test_flag(z,i,f) (slot(z,i)->flags & (f))
#define zram_set_flag(z,i,f) (slot(z,i)->flags |= (f))
#define zram_clear_flag(z,i,f) (slot(z,i)->flags &= ~(f))
#define zram_clear_idle_count(z,i) ((void)0)
#define zram_allocated(z,i) (slot(z,i)->size != 0)
#define zram_get_obj_size(z,i) (slot(z,i)->size)
#define zram_set_element(z,i,b) (slot(z,i)->block = (b))
#define spin_lock(l)
#define spin_unlock(l)
#define atomic64_inc(p) (++*(p))
#define signal_pending(c) interrupt
#define cond_resched()
#define init_done(z) ((z)->disksize)
#define alloc_block_bdev(z) (fail == 1 ? 0 : ++allocated)
#define free_block_bdev(z,b) do { assert((b)==allocated); allocated--; } while (0)
static void zram_free_page(struct zram *z, int i)
{
	slot(z,i)->size = 0;
	slot(z,i)->flags &= ZRAM_UNDER_WB;
	z->stats.pages_stored--;
}
static int zram_read_from_zspool(struct zram *z, struct page *page, u32 i)
{
	assert(slot(z,i)->owner_serial == 9);
	page->data = slot(z,i)->data;
	reads++;
	return fail == 2 ? -EIO : 0;
}
struct bio_vec { int dummy; };
struct bio { struct { int bi_sector; } bi_iter; struct page *page; };
#define bio_init(b,d,v,n,f) ((void)(v))
#define __bio_add_page(b,p,s,o) ((b)->page = (p))
static int submit_bio_wait(struct bio *bio)
{
	assert(!locked);
	if (fail == 3)
		return -EIO;
	disk[bio->bi_iter.bi_sector / 8] = bio->page->data;
	if (fail == 4) {
		/* Slot reused while the write is in flight. */
		dev.table[0] = (struct slot){10, 12, ZRAM_UNDER_WB, 0, 789};
	}
	return 0;
}
#include "batch.h"
#include "turner_group_wb.h"

static int flush(int f, int quota, int pct)
{
	assert(!locked);
	allocated = reads = 0;
	fail = f;
	dev = (struct zram){
		.table = {{9,100,0,0,123},{10,200},{9,200,ZRAM_UNDER_WB},
			  {9,200,ZRAM_SAME},{9,200,ZRAM_WB},{9,300,0,0,456},{9,0}},
		.disksize = 8*4096, .nr_pages = 9, .writeback_pages = &scratch,
		.backing_dev = 1, .bd_wb_limit = quota, .wb_limit_enable = quota >= 0,
	};
	return group_flush(&dev, 9, pct);
}

int main(void)
{
	struct mem_cgroup cg = {{9}};
	struct page p = {true,true,&cg};
	unsigned int pct;
	assert(!group_wb_lab);
	assert(group_swap_owner(&p) == 9);
	p.swap = false;
	assert(!group_swap_owner(&p));
	assert(!group_parse("100 1\n",6,&pct) && pct == 100);
	assert(!group_parse("0 1",3,&pct) && !pct);
	assert(group_parse("1 0",3,&pct) == -EOPNOTSUPP);
	assert(group_parse("99999999999 1",13,&pct) == -EINVAL);
	assert(group_parse("1 1\0x",5,&pct) == -EINVAL);
	assert(group_parse("-1 1",4,&pct) == -EINVAL);
	assert(!flush(0,2,0) && !reads);
	assert(!flush(0,2,25) && allocated == 1 && disk[1] == 123);
	assert(!flush(0,2,100) && reads == 2 && disk[2] == 456);
	assert(dev.table[5].block == 2 && dev.table[1].size == 200);
	assert(dev.stats.bd_writes == 2 && !dev.bd_wb_limit);
	assert(flush(0,1,100) == -EDQUOT && allocated == 1 && !dev.table[5].flags);
	assert(flush(0,-1,100) == -EDQUOT && !allocated);
	for (int i = 1; i <= 3; i++) {
		assert(flush(i,1,100) == (i == 1 ? -ENOSPC : -EIO));
		assert(!allocated && !dev.table[0].flags && dev.table[0].size == 100);
		assert(dev.bd_wb_limit == (i == 3 ? 0 : 1));
	}
	assert(flush(4,1,100) == -EDQUOT && !allocated);
	assert(!dev.table[0].flags && dev.table[0].data == 789);
	interrupt = 1;
	assert(flush(0,2,100) == -EINTR && !reads && !locked);
	puts("PASS parser, ownership, isolation, byte targets, quota, space, read/write errors, reuse, interruption");
}
