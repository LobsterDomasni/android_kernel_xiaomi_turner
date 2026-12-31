#!/bin/bash
# Host tests of the generated driver logic. No live reclaim or CPU changes.
set -euo pipefail
src=${1:?perf_helper.c required}
tmp=$(mktemp -d)
trap 'rm -f "$tmp/run"; rmdir "$tmp"' EXIT
{
cat <<'C'
#include <stdint.h>
#include <stdbool.h>
#include <sys/types.h>
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <errno.h>
#include <stdlib.h>
typedef unsigned int u32;
typedef unsigned long cpumask_t;
struct file;
struct mem_cgroup {int state;};
struct kernfs_open_file {struct mem_cgroup cg;};
#define __user
#define READ_ONCE(v) (v)
#define WRITE_ONCE(v,n) ((v)=(n))
#define copy_from_user(d,s,n) (memcpy((d),(s),(n)),0)
#define cpumask_clear(p) (*(p)=0)
#define cpumask_bits(p) (p)
#define pr_err(...) ((void)0)
#define pr_info(...) ((void)0)
#define printk(...) ((void)0)
#define mutex_lock(p) ((void)0)
#define mutex_unlock(p) ((void)0)
static int pKswapd=1;
static unsigned long seen;
static int set_cpus_allowed_ptr(int task,cpumask_t *mask){seen=*mask;return 0;}
static int kstrtobool(const char *s,bool *b){
	if (*s!='1' && *s!='0') return -EINVAL;
	*b=*s=='1';return 0;
}
static int kstrtoul(char *s,int base,unsigned long *out){
	char *end;
	*out=strtoul(s,&end,base);
	return *end || end==s ? -EINVAL : 0;
}
#define strstrip(s) (s)
#define of_css(f) (&(f)->cg)
#define mem_cgroup_from_css(c) (c)
#define set_process_state_from_memcg(m,v) ((m)->state=(v))
#define get_process_state_from_memcg(m) ((m)->state)
#define GFP_KERNEL 0
static int scan_type,calls,stop_after;
#define atomic_set(p,v) (*(p)=(v))
static unsigned long try_to_free_mem_cgroup_pages(struct mem_cgroup *m,unsigned long pages,int flags,bool swap){
	assert(swap && pages && scan_type==2);
	if (++calls==stop_after) m->state=1;
	return 1;
}
C
sed -n '/^#define BUFF_SIZE/p; /^#define RECLAIM_TARGET_SHIFT/p; /^enum scan_balance {/,/^};/p; /^static void set_scan_type(/,/^}/p; /^static void restore_scan_type(/,/^}/p; /^static ssize_t kswapd_affinity_write(/,/^}/p; /^static bool is_game_mode;/p; /^static ssize_t game_mode_write(/,/^}/p; /^static ssize_t memcg_reclaim_once(/,/^}/p' "$src"
cat <<'C'
int main(void)
{
	struct kernfs_open_file file={0};
	char request[]="20000013", full[65];
	memset(full,'1',sizeof(full));
	assert(game_mode_write(NULL,full,65,NULL)==-EINVAL);
	assert(game_mode_write(NULL,full,64,NULL)==64 && is_game_mode);
	assert(game_mode_write(NULL,"?",1,NULL)==-EINVAL && is_game_mode);
	assert(memcg_reclaim_once(&file,request,8,0)==8 && calls==0);
	assert(game_mode_write(NULL,"0",1,NULL)==1 && !is_game_mode);
	assert(memcg_reclaim_once(&file,request,8,0)==8 && calls==10 && !scan_type);
	calls=0;stop_after=2;
	assert(memcg_reclaim_once(&file,request,8,0)==8 && calls==2 && !scan_type);
	for (unsigned i=0;i<256;i++){
		char s[32];
		int n=snprintf(s,sizeof(s),"%u",0x10000+(i<<8)+33);
		assert(kswapd_affinity_write(NULL,s,n,NULL)==n && seen==i);
	}
	puts("PASS perf_helper: game mode, invalid input, 64-byte limit, reclaim cap and foreground stop, 256 affinity masks");
}
C
} | cc -std=gnu11 -Wall -Werror -fsanitize=undefined -fno-sanitize-recover=all -x c - -o "$tmp/run"
"$tmp/run"
