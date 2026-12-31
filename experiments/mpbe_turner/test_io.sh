#!/bin/bash
# Host test of the actual generated MPBE functions. No UFS device access.
set -euo pipefail
cd "${1:?generated MPBE directory}"
tmp=$(mktemp -d)
trap 'rm -f "$tmp/run"; rmdir "$tmp"' EXIT
{
cat <<'C'
#include <stdint.h>
#include <stdbool.h>
#include <assert.h>
#include <stdio.h>
#include <string.h>
typedef uint64_t __u64;
typedef uint32_t __u32;
typedef uint16_t __u16;
typedef int8_t __s8;
typedef int spinlock_t;
struct list_head { void *prev, *next; };
#define BTAG_MAX_TAG 512
#define CONFIG_MTK_BLOCK_IO_DEBUG_BUILD 1
#define CONFIG_SCSI_UFS_HPB 0
#define IS_ENABLED(x) (x)
#define UFS_LOGBLK_SHIFT 12
enum { READ_6=8, WRITE_6=10, READ_10=40, WRITE_10=42, READ_16=136, WRITE_16=138 };
struct scsi_cmnd { unsigned char cmnd[16]; };
#define spin_lock_irqsave(l,f) ((f)=0)
#define spin_unlock_irqrestore(l,f) ((void)(f))
#define rcu_read_lock() ((void)0)
#define rcu_read_unlock() ((void)0)
#define do_div(n,d) ((n)/=(d))
#define div64_u64(n,d) ((n)/(d))
static __u64 now;
#define sched_clock() now
C
sed -n '/^enum mpbe_io_type {/,/^};/p; /^struct mpbe_mictx_queue {/,/^};/p; /^struct mpbe_mictx {/,/^};/p' blocktag-internal.h
sed -n '/^struct mpbe_mictx_iostat {/,/^};/p' mtk_blocktag.h
sed -n '/^static inline __u16 chbe16_to_u16/,/^static struct btag_ufs_ctx \*btag_ufs_ctx/{ /^static struct btag_ufs_ctx /!p; }' blocktag-ufs.c
cat <<'C'
struct ops { bool earaio_enabled; };
struct mpbe { struct ops *vops; };
static struct mpbe_mictx_queue queues[2];
static struct mpbe_mictx ctx = { .q=queues, .queue_nr=2, .full_logging=true };
#define list_for_each_entry_rcu(m,h,l) for ((m)=&ctx; (m); (m)=NULL)
static int notified = -1;
#define mpbe_earaio_update_pwd(t,len) (notified=(t))
C
sed -n '/^void mpbe_mictx_send_command/,/^int mpbe_mictx_get_data/{ /^int mpbe_mictx_get_data/!p; }' blocktag-mictx.c
cat <<'C'
static struct mpbe_mictx_iostat sample(void)
{
	struct mpbe_mictx_iostat s = {0};
	mictx_evaluate_workload(&ctx, &s);
	mictx_evaluate_queue(&ctx, &s);
	if (ctx.full_logging)
		mictx_evaluate_avg_qd(&ctx, &s);
	return s;
}
int main(void)
{
	const int op[] = {READ_6, WRITE_6, READ_10, WRITE_10, READ_16, WRITE_16};
	const int pos[] = {4,4,8,8,13,13};
	struct ops v = {true};
	struct mpbe b = {&v};
	struct scsi_cmnd c = {0};
	const __u64 ms = 1000000;
	assert(cmd_to_io_type(&c) == BTAG_IO_UNKNOWN);
	for (unsigned i=0;i<6;i++) {
		memset(&c,0,sizeof(c));
		c.cmnd[0]=op[i];
		for (unsigned blocks=0;blocks<256;blocks++) {
			c.cmnd[pos[i]]=blocks;
			assert(scsi_cmnd_len(&c)==blocks*4096);
			assert(cmd_to_io_type(&c)==(i%2)+(blocks==1?2:0));
		}
		if (i>=2) {
			c.cmnd[pos[i]-1]=1;
			c.cmnd[pos[i]]=1;
			assert(scsi_cmnd_len(&c)==257*4096);
			assert(cmd_to_io_type(&c)==i%2);
		}
	}
	now=ms;
	ctx.wl.window_begin=now;
	ctx.wl.idle_begin=now;
	for (unsigned i=0;i<4;i++) {
		c=(struct scsi_cmnd){.cmnd={op[2+i%2]}};
		c.cmnd[8]=i<2?2:1;
		mpbe_mictx_send_command(&b,now,cmd_to_io_type(&c),scsi_cmnd_len(&c),
				       i>=2?4096:0,i,i%2);
		assert(ctx.tags[i].io_type==i);
		if (i>=2) assert(notified==(int)i);
	}
	for (unsigned i=0;i<4;i++) {
		now=ms*(2+i);
		mpbe_mictx_complete_command(&b,now,i,i%2);
	}
	struct mpbe_mictx_iostat s=sample();
	assert(s.duration==4*ms && s.wl==100 && s.top==33 && s.q_depth==2);
	assert(s.reqsz_sr==8192 && s.reqsz_sw==8192 && s.reqsz_rr==4096 && s.reqsz_rw==4096);
	assert(s.reqcnt_sr==1 && s.reqcnt_sw==1 && s.reqcnt_rr==1 && s.reqcnt_rw==1);
	assert(s.tp_req_r==9333 && s.tp_req_w==5000 && s.tp_all_r==3000 && s.tp_all_w==3000);
	s=sample();
	assert(!s.duration && !s.wl && !s.top && !s.q_depth && !s.tp_req_r && !s.reqcnt_rw);
	now+=ms;
	s=sample();
	assert(s.duration==ms && !s.wl && !s.tp_all_w && !s.reqsz_rr);
	ctx.full_logging=false;
	mpbe_mictx_send_command(&b,now,BTAG_IO_RND_READ,4096,4096,0,0);
	now+=ms;
	mpbe_mictx_complete_command(&b,now,0,0);
	s=sample();
	assert(s.reqcnt_rr==1 && s.top==100 && !s.tp_req_r && !s.q_depth);
	puts("PASS MPBE: 1536 CDB lengths, multi-byte lengths, two queues, overlapping I/O, rates, depth, reset, short logging");
	return 0;
}
C
} | cc -std=c11 -Wall -Wextra -Werror -funsigned-char -fsanitize=undefined -fno-sanitize-recover=all -x c - -o "$tmp/run"
"$tmp/run"
