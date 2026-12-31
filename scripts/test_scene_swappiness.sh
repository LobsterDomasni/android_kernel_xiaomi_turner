#!/bin/bash
# Host exercise of Turner PID policy and proc callbacks. No kernel changes.
set -euo pipefail
src=${1:?path to scene_swappiness.c required}
tmp=$(mktemp -d)
trap 'rm -f "$tmp/run"; rmdir "$tmp"' EXIT
{
cat <<'C'
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <limits.h>
#include <stdbool.h>
#include <string.h>
#include <ctype.h>
#include <assert.h>
#include <errno.h>
#include <sys/types.h>
typedef long long loff_t;
struct file;
struct signal { int oom_score_adj; };
struct task_struct {
	struct task_struct *group_leader;
	struct signal *signal;
	int pid, tgid;
	char comm[16];
};
static struct signal sig = { 100 };
static struct task_struct leader_task = { NULL, &sig, 123, 123, "process" };
static struct task_struct thread = { &leader_task, &sig, 124, 123, "thread" };
#define current (&thread)
#define __user
#define READ_ONCE(v) (v)
#define DEFINE_SPINLOCK(n) int n
#define spin_lock_irqsave(n,f) do { assert(!(*(n))); (*(n))++; (f)=1; } while (0)
#define spin_unlock_irqrestore(n,f) do { assert((*(n))==1 && (f)); (*(n))--; } while (0)
static int swap_pages=25600, file_pages=51201;
static bool kswapd;
#define get_nr_swap_pages() swap_pages
#define current_is_kswapd() kswapd
#define global_node_page_state(n) file_pages
#define copy_from_user(b,s,n) (memcpy((b),(s),(n)),0)
static char *strim(char *s) {
	size_t n=strlen(s);
	while(n && isspace((unsigned char)s[n-1])) s[--n]=0;
	while(isspace((unsigned char)*s)) s++;
	return s;
}
static int kstrtoint(char *s,int base,int *v) {
	char *end;
	long n=strtol(s,&end,base);
	if (end==s || *end || n<INT_MIN || n>INT_MAX) return -EINVAL;
	*v=n;
	return 0;
}
static ssize_t simple_read_from_buffer(char *buf,size_t count,loff_t *off,const char *src,size_t len) {
	if ((size_t)*off>=len) return 0;
	if (count>len-*off) count=len-*off;
	memcpy(buf,src+*off,count);
	*off+=count;
	return count;
}
C
sed -n '/^static int s_anon_swappiness/,/^static const struct proc_ops proc_pids_ops/{ /struct proc_dir_entry/d; /^static const struct proc_ops proc_pids_ops/!p; }' "$src"
cat <<'C'
static int tune(void) {
	int value=-1;
	to_set_swappiness(NULL,&value);
	return value;
}
#define putpid(s) pids_write(NULL,(s),sizeof(s)-1,NULL)
static void expect_pids(const char *text) {
	char buf[256]={0};
	loff_t off=0;
	while(pids_read(NULL,buf+off,3,&off)>0) {}
	assert(!strcmp(buf,text));
}
int main(void) {
	expect_pids("No pids in whitelist\n");
	assert(tune()==60);
	assert(putpid("")==-EINVAL && putpid(" ")==-EINVAL && putpid("-")==-EINVAL);
	assert(putpid("0")==-EINVAL && putpid("abc")==-EINVAL && putpid("--2")==-EINVAL);
	assert(putpid("12345678901234567890123456789012")==-EINVAL);
	assert(putpid("123\n")==4 && tune()==0);
	assert(putpid("123")==3 && putpid("0x10")==4 && putpid("345")==-ENOSPC);
	expect_pids("Total 2 pids in whitelist (max: 2):\n123 16\n");
	assert(putpid("-999")==4 && putpid("-16")==3);
	free_task_remove_from_whitelist(NULL,&thread);
	assert(tune()==0);
	free_task_remove_from_whitelist(NULL,&leader_task);
	assert(tune()==60);
	expect_pids("No pids in whitelist\n");
	sig.oom_score_adj=0;
	assert(tune()==0);
	file_pages=51200;
	assert(tune()==60);
	file_pages++;
	sig.oom_score_adj=100;
	strcpy(leader_task.comm,"com.miui.home");
	assert(tune()==0);
	strcpy(thread.comm,"swapon01");
	assert(tune()==60);
	kswapd=true;
	assert(tune()==160);
	swap_pages--;
	assert(tune()==0);
	puts("PASS scene swappiness: PID add, duplicate, full, remove, invalid, partial read, task exit, leader, file/swap boundaries, kswapd");
}
C
} | cc -std=c11 -Wall -Wextra -Wno-unused-parameter -Werror -fsanitize=undefined -fno-sanitize-recover=all -x c - -o "$tmp/run"
"$tmp/run"
