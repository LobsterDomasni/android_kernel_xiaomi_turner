#!/bin/bash
# Host-side exercise of the late-binding and task policy. No device I/O.
set -euo pipefail
cd "$(dirname "$0")/.."
src=drivers/misc/xiaomi/mi_wq_dynamic_priority/mi_wq_dynamic_priority.c
tmp=$(mktemp -d)
trap 'rm -f "$tmp/run"; rmdir "$tmp"' EXIT
{
cat <<'C'
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <stdbool.h>
#include <assert.h>
#include <stdio.h>
typedef uint32_t u32;
struct task_struct {bool rt, foreground; int id;};
struct kernel_symbol {uintptr_t value; const char *name,*namespace;};
struct module {const char *name; int32_t *gpl_crcs; int num_gpl_syms; struct kernel_symbol *gpl_syms;};
struct notifier_block { int (*notifier_call)(struct notifier_block *,unsigned long,void *); };
enum { MODULE_STATE_LIVE, MODULE_STATE_GOING, MODULE_STATE_COMING, NOTIFY_DONE };
static int grace;
#define __rcu
#define rcu_replace_pointer(p,v,c) ({ __auto_type old=(p); (p)=(v); old; })
#define rcu_assign_pointer(p,v) ((p)=(v))
#define rcu_dereference(p) (p)
#define rcu_read_lock() ((void)0)
#define rcu_read_unlock() ((void)0)
#define synchronize_rcu() grace++
#define kfree free
#define kmalloc(n,f) malloc(n)
#define kernel_symbol_value(s) ((s)->value)
#define pr_warn(x) ((void)0)
#define is_fore_task(t) ((t)->foreground)
#define rt_task(t) ((t)->rt)
C
sed -n '/^typedef bool (\*mi_task_test)/,/^static bool is_fore_task/{ /^static bool is_fore_task/!p; }; /^static bool is_vip_task/,/^}/p' "$src"
cat <<'C'
static bool vip(struct task_struct *t){return t->id==1;}
static bool linked(struct task_struct *t){return t->id==2;}
static bool ui(struct task_struct *t){return t->id==3;}
static bool render(struct task_struct *t){return t->id==4;}
int main(void)
{
	struct kernel_symbol syms[]={
		{(uintptr_t)vip,"mi_vip_task",NULL}, {(uintptr_t)linked,"mi_link_vip_task",""},
		{(uintptr_t)ui,"mi_ui_task",NULL}, {(uintptr_t)render,"mi_render_task",NULL}};
	int32_t crcs[]={0x47383a73,0x46cbfb95,0x41a95deb,0x7ed6fe58};
	struct module m={"metis",crcs,4,syms};
	struct task_struct task={false,true,1};
	struct notifier_block *nb=&metis_notifier;
	assert(!is_vip_task(&task));
	task.rt=true;
	assert(is_vip_task(&task));
	task.rt=false;
	nb->notifier_call(nb,MODULE_STATE_COMING,&m);
	assert(!metis);
	crcs[2]++;
	nb->notifier_call(nb,MODULE_STATE_LIVE,&m);
	assert(!metis);
	crcs[2]--;
	syms[1].namespace="other";
	nb->notifier_call(nb,MODULE_STATE_LIVE,&m);
	assert(!metis);
	syms[1].namespace=NULL;
	nb->notifier_call(nb,MODULE_STATE_LIVE,&m);
	assert(metis);
	for (int i=1;i<=5;i++){
		task.id=i;
		task.foreground=true;
		assert(is_vip_task(&task)==(i<=4));
		task.foreground=false;
		assert(!is_vip_task(&task));
	}
	nb->notifier_call(nb,MODULE_STATE_GOING,&m);
	assert(!metis && grace==1);
	puts("PASS workqueue: RT fallback, late load, incompatible CRC and namespace, four task classes, background, unload");
}
C
} | cc -std=gnu11 -Wall -Werror -fsanitize=undefined -fno-sanitize-recover=all -x c - -o "$tmp/run"
"$tmp/run"
