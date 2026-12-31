#!/usr/bin/env bash
# Host harness for the generated EARA worker. All device and workqueue calls are simulated.
set -euo pipefail
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
{
cat <<'C'
#include <assert.h>
#include <stdbool.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
struct work_struct { int unused; };
struct workqueue_struct { int active; };
struct file_operations { int owner; };
struct device { int kobj; };
struct miscdevice {
    const struct file_operations *fops;
    const char *name;
    int minor;
    struct device *this_device;
};
static struct device device;
static struct workqueue_struct wq;
static int lock, registered, queued, changes, inject, fault;
static char last[16];
#define THIS_MODULE 1
#define MISC_DYNAMIC_MINOR 255
#define KOBJ_ADD 1
#define KOBJ_CHANGE 2
#define WQ_MEM_RECLAIM 0
#define DECLARE_WORK(name,fn) struct work_struct name
#define spin_lock_irqsave(l,f) do { assert(!lock); lock=1; f=0; } while (0)
#define spin_unlock_irqrestore(l,f) do { assert(lock && !f); lock=0; } while (0)
#define pr_err(...) ((void)0)
static struct workqueue_struct *alloc_ordered_workqueue(const char *n,int flags){
    if(fault==1)return NULL;
    assert(!wq.active && !strcmp(n,"mpbe_uevent"));
    wq.active=1; return &wq;
}
static int misc_register(struct miscdevice *obj){
    if(fault==2)return -EBUSY;
    assert(!registered && !strcmp(obj->name,"iouevt"));
    registered=1; obj->this_device=&device; return 0;
}
static void misc_deregister(struct miscdevice *obj){
    assert(registered && !queued);registered=0;
}
static int kobject_uevent(int *obj,int action){
    assert(registered && action==KOBJ_ADD);
    return fault==3 ? -EIO : 0;
}
static void queue_work(struct workqueue_struct *q,struct work_struct *work){
    assert(lock && q->active && registered);queued=1;
}
static int kobject_uevent_env(int *,int,char **);
static void destroy_workqueue(struct workqueue_struct *);
C
sed -n '/^static const struct file_operations mpbe_event_fops/,/^void mpbe_earaio_exit(void)/p' "$1/blocktag-earaio.c"
sed -n '/^void mpbe_earaio_exit(void)/,/^}/p' "$1/blocktag-earaio.c" | tail -n +2
cat <<'C'
static void request(bool value){
    lock=1;mpbe_earaio_send_uevt(value);lock=0;
}
static int kobject_uevent_env(int *obj,int action,char **env){
    assert(!lock && registered && action==KOBJ_CHANGE && env[1]==NULL);
    ++changes;
    snprintf(last,sizeof(last),"%s",env[0]);
    if(inject){inject=0;request(false);}
    return fault==4 ? -EIO : 0;
}
static void run(void){
    int limit=4;
    while(queued){assert(--limit);queued=0;mpbe_earaio_uevt_worker(&uevt_work);}
}
static void destroy_workqueue(struct workqueue_struct *q){
    assert(q->active && !lock);run();q->active=0;
}
int main(void){
    for(fault=1;fault<=3;fault++){
        assert(mpbe_earaio_init()<0);
        assert(!wq.active && !registered && !queued);
    }
    fault=0;assert(mpbe_earaio_init()==0);
    request(true);request(false);run();assert(!changes);
    request(true);run();assert(changes==1 && !strcmp(last,"boost=1"));
    request(true);run();assert(changes==1);
    request(false);run();assert(changes==2 && !strcmp(last,"boost=0"));
    fault=4;request(true);run();assert(changes==3 && !uevt_state);
    fault=0;inject=1;request(true);run();assert(changes==5 && !uevt_state);
    request(true);mpbe_earaio_exit();
    assert(changes==6 && !registered && !wq.active && !queued);
    request(false);assert(!queued);
    puts("PASS EARA: init failures, coalescing, transitions, failed send, concurrent request, teardown");
}
C
} >"$tmp/events.c"
cc -Wall -Werror -O2 "$tmp/events.c" -o "$tmp/events"
timeout 5 "$tmp/events"
