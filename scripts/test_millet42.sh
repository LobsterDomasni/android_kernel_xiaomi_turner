#!/usr/bin/env bash
# Host test of the actual send path with an instrumented netlink allocator.
set -euo pipefail
src="$(cd "$(dirname "$0")/../drivers/mihw/millet" && pwd)"
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
{
sed -n '/^enum MSG_TYPE {/,/^#define TYPE_VALID/p' "$src/uapi/millet.h"
cat <<'C'
#include <assert.h>
#include <stdio.h>
#include <string.h>
#define RET_ERR -1
#define RET_OK 0
#define MILLET_KERNEL_ID 1
#define MILLET_USER_ID 2
#define unlikely(x) (x)
#define pr_info(...)
#define pr_err(...)
#define atomic_read(x) (*(x))
#define ktime_get_ts64(x) memset(x,0,sizeof(*(x)))
#define dump_send_msg(x) ((void)0)
struct timespec64 { long tv_sec, tv_nsec; };
struct task_struct;
struct millet_data {
    int msg_type,owner,monitor,src_port,dst_port;
    struct { long sec, nsec; } tm;
};
struct millet_sock { struct { int monitor,has_init,loop_init,port; } mod[MILLET_TYPES_NUM]; };
struct nlmsghdr { struct millet_data data; };
struct sk_buff { struct nlmsghdr header; };
static struct sk_buff buf;
static int millet_debug=1,live,fail,sends,allocs;
#define nlmsg_new(len,flags) (fail==1 ? NULL : (live++,allocs++,&buf))
#define nlmsg_put(s,a,b,c,d,e) (fail==2 ? NULL : &(s)->header)
#define nlmsg_data(h) (&(h)->data)
static void kfree_skb(struct sk_buff *skb){assert(skb==&buf && live==1); live--;}
static int send_mock(struct sk_buff *skb,int port){
    assert(port==42 && skb->header.data.monitor==SIG_TYPE);
    sends++;
    kfree_skb(skb);
    return fail==3 ? -1 : 0;
}
#define nlmsg_unicast(sk,s,p) send_mock(s,p)
C
sed -n '/^int millet_sendto_user(/,/^}/p' "$src/millet_core.c"
cat <<'C'
int main(void){
    struct millet_data msg={.msg_type=MSG_TO_USER,.owner=SIG_TYPE};
    struct millet_sock sk={0};
    assert(millet_sendto_user(NULL,NULL,&sk)==RET_ERR);
    assert(millet_sendto_user(NULL,&msg,NULL)==RET_ERR);
    msg.owner=MILLET_TYPES_NUM;
    assert(millet_sendto_user(NULL,&msg,&sk)==RET_ERR);
    msg.owner=SIG_TYPE;
    msg.msg_type=O_MSG;
    assert(millet_sendto_user(NULL,&msg,&sk)==RET_ERR && !allocs);
    msg.msg_type=MSG_TO_USER;
    sk.mod[SIG_TYPE].port=42;
    for(int mask=0;mask<4;mask++){
        sk.mod[SIG_TYPE].has_init=mask&1;
        sk.mod[SIG_TYPE].loop_init=mask&2;
        for(fail=0;fail<4;fail++){
            int old=sends;
            int rc=millet_sendto_user(NULL,&msg,&sk);
            assert(rc==(mask==3 && !fail ? RET_OK : RET_ERR));
            assert(sends-old==(mask==3 && (fail==0 || fail==3)));
            assert(!live);
        }
    }
    puts("Millet: 20 host cases passed, all allocated buffers released");
}
C
} >"$tmp/test.c"
cc -Wall -Werror -O2 "$tmp/test.c" -o "$tmp/test"
"$tmp/test"
