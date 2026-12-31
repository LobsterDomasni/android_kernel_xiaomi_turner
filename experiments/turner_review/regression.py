"""Compile selected production functions against host stubs. No device I/O."""
import subprocess
import sys
import tempfile
from pathlib import Path

root = Path(__file__).resolve().parents[2]
neon = Path(sys.argv[1])
heap = (neon / 'system_heap/mtk_page_pool.c').read_text()
ext = (neon / 'system_heap/mtk_extend_system_heap.c').read_text()
charger = (root / 'drivers/power/supply/charger_partition.c').read_text()
reclaim = (neon / 'mi_reclaim/mi_reclaim.c').read_text()


def function(src, name):
    start = src.index(name + '(')
    return src[src.rindex('\n', 0, start)+1:src.index('\n}', start)+2] + '\n'


code = r"""
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <errno.h>
#include <string.h>
#include <stdlib.h>
#include <stdio.h>
typedef unsigned gfp_t;
enum {POOL_LOWPAGE, POOL_HIGHPAGE, __GFP_HIGHMEM=2};
struct page { int ref; } dummy;
struct mtk_dmabuf_page_pool {int count[2], lock, order, reserve_pool;};
#define spin_lock(l) do { assert(!*(l)); *(l)=1; } while(0)
#define spin_unlock(l) do { assert(*(l)); *(l)=0; } while(0)
#define HIGH_MEM_DEVICE 1
#define ORDER_ZERO_PAGES 25600
#define ORDER_FOUR_PAGES 1920
static bool reserve_pool_enable = true;
static int current_is_kswapd(void) {return 0;}
static struct page *mtk_dmabuf_page_pool_remove(struct mtk_dmabuf_page_pool *p, int i){
    struct page *ret=NULL;
    spin_lock(&p->lock);
    if(p->count[i]) {p->count[i]--;ret=&dummy;}
    spin_unlock(&p->lock);
    return ret;
}
static void mtk_dmabuf_page_pool_free_pages(struct mtk_dmabuf_page_pool *p, struct page *page){
    assert(!p->lock && page==&dummy);
}
"""
for name in ['mtk_dmabuf_page_pool_total', 'pool_reclaimable', 'can_do_shrink', 'mtk_dmabuf_page_pool_do_shrink']:
    code += function(heap, name)

code += r"""
#define GFP_NOWAIT 0
#define WRITE_ONCE(a,b) ((a)=(b))
#define READ_ONCE(a) (a)
#define cond_resched() ((void)0)
enum {ZONE_NORMAL};
struct zone {int id;};
static struct {struct zone node_zones[1];} contig_page_data;
static struct {bool refill_pool_refill_enable; struct {bool refill_enable;} free_pool;} g_reclaim;
int replenished=3,captured=4,freed,prepared;
static struct page *refill_pool_remove_page(struct zone *z){
    assert(!g_reclaim.refill_pool_refill_enable);
    if(!replenished)return NULL;
    replenished--;dummy.ref=1;return &dummy;
}
static struct page *free_pool_remove_page(struct zone *z){
    assert(!g_reclaim.free_pool.refill_enable);
    if(!captured)return NULL;
    captured--;dummy.ref=0;return &dummy;
}
static void prep_new_page(struct page *p,int order,int gfp,int flags){
    assert(!p->ref && !order);p->ref=1;prepared++;
}
static void __free_page(struct page *p){assert(p->ref==1);p->ref=0;freed++;}
"""
code += function(reclaim, 'drain_pools')
code += r"""
typedef uint8_t u8;
struct task_struct {int id;};
static struct task_struct a,b,*current=&a,*partition_owner;
static int partition_io_lock,fail_alloc,fail_release;
static void *rw_buf;
static bool mutex_trylock(int *lock){if(*lock)return false;*lock=1;return true;}
static void mutex_unlock(int *lock){assert(*lock);*lock=0;}
#define kfree free
static int __charger_partition_alloc(u8 a,u8 b,uint32_t n){
    rw_buf=malloc(n);return fail_alloc ? -EIO : 0;
}
static int __charger_partition_dealloc(u8 a,u8 b,uint32_t n){return fail_release ? -EIO : 0;}
"""
for name in ['charger_partition_alloc','charger_partition_dealloc']:
    code += function(charger, 'int ' + name)
code += r"""
int main(void){
    struct mtk_dmabuf_page_pool p={.count={25603,0}};
    assert(mtk_dmabuf_page_pool_do_shrink(&p,0,0)==3);
    assert(mtk_dmabuf_page_pool_do_shrink(&p,0,40)==3);
    assert(mtk_dmabuf_page_pool_do_shrink(&p,0,1)==0);
    p.order=4;p.count[0]=121;
    assert(mtk_dmabuf_page_pool_do_shrink(&p,0,160)==16);
    p.reserve_pool=1;
    assert(mtk_dmabuf_page_pool_do_shrink(&p,0,32)==32);
    g_reclaim.refill_pool_refill_enable=g_reclaim.free_pool.refill_enable=true;
    drain_pools();drain_pools();
    assert(freed==7 && prepared==4);
    fail_alloc=1;
    assert(charger_partition_alloc(0,0,16)==-EIO && !rw_buf && !partition_io_lock);
    fail_alloc=0;
    assert(!charger_partition_alloc(0,0,16));
    current=&b;
    assert(charger_partition_alloc(0,0,16)==-EBUSY);
    assert(charger_partition_dealloc(0,0,16)==-EPERM && rw_buf);
    current=&a;fail_release=1;
    assert(charger_partition_dealloc(0,0,16)==-EIO && !rw_buf && !partition_io_lock);
    fail_release=0;
    assert(!charger_partition_alloc(0,0,16) && !charger_partition_dealloc(0,0,16));
    assert(charger_partition_dealloc(0,0,16)==-EPERM);
    puts("PASS heap watermarks, two-pool drain, charger transaction and error recovery");
}
"""
assert 'spin_lock(&pool->lock)' not in function(ext, 'reserve_page_pool_free')
assert 'mtk_dmabuf_page_pool_fetch(spool)' in ext
with tempfile.TemporaryDirectory() as d:
    exe = Path(d) / 'regression'
    subprocess.run(['cc','-x','c','-std=c11','-Wall','-Werror','-O1','-no-pie',
                    '-fsanitize=address,undefined','-fno-sanitize-recover=all',
                    '-o',str(exe),'-'], input=code, text=True, check=True)
    subprocess.run([exe], check=True)
