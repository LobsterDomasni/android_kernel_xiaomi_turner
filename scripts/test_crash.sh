#!/bin/bash
# Host-side mailbox smoke test. Never touches a live proc entry.
set -euo pipefail
src=${1:?path to crash_module.c}
tmp=$(mktemp -d)
trap 'rm -f "$tmp/run"; rmdir "$tmp"' EXIT
{
cat <<'C'
#include <stdint.h>
#include <stdio.h>
#include <assert.h>
#include <stddef.h>
#include <sys/types.h>
#include <errno.h>
#include <string.h>
#include <pthread.h>
struct file;
typedef int64_t loff_t;
#define __user
#define DEFINE_SPINLOCK(name) pthread_mutex_t name=PTHREAD_MUTEX_INITIALIZER
#define spin_lock(l) assert(!pthread_mutex_lock(l))
#define spin_unlock(l) assert(!pthread_mutex_unlock(l))
#define min(a,b) ((a)<(b)?(a):(b))
static ssize_t transfer(char *to, const char *from, size_t n, size_t total,
			loff_t *offset, int writing)
{
	if (*offset < 0) return -EINVAL;
	if ((size_t)*offset >= total || !n) return 0;
	if (!to || !from) return -EFAULT;
	n=min(n, total-*offset);
	memcpy(to + (writing ? *offset : 0), from + (writing ? 0 : *offset), n);
	*offset += n;
	return n;
}
#define simple_read_from_buffer(to,n,p,from,len) transfer(to,from,n,len,p,0)
#define simple_write_to_buffer(to,len,p,from,n) transfer(to,from,n,len,p,1)
C
sed -n '/^#define CRASH_MAILBOX_SIZE/,/^static const struct proc_ops/{ /^static const struct proc_ops/!p; }' "$src"
cat <<'C'
static void *stress(void *data)
{
	char src[1024], dst[1024];
	memset(src, *(char *)data, sizeof(src));
	for (int i=0; i<2000; i++) {
		loff_t p=0;
		assert(crash_module_procs_write(NULL,src,sizeof(src),&p)==1024);
		p=0;
		assert(crash_module_procs_read(NULL,dst,sizeof(dst),&p)==1024);
		for (int k=1; k<1024; k++) assert(dst[0]==dst[k]);
	}
	return NULL;
}
int main(void)
{
	char src[1025], dst[1025];
	loff_t p=0;
	assert(!crash_module_procs_read(NULL,dst,10,&p));
	memset(src,'Y',sizeof(src));
	assert(crash_module_procs_write(NULL,src,sizeof(src),&p)==1024);
	assert(p==1024);
	p=0;
	assert(crash_module_procs_read(NULL,dst,2,&p)==2);
	assert(crash_module_procs_read(NULL,dst+2,1023,&p)==1022);
	assert(!memcmp(src,dst,1024));
	p=0;
	assert(crash_module_procs_write(NULL,"ab\0cd",5,&p)==5);
	p=0;
	assert(crash_module_procs_write(NULL,NULL,4,&p)==-EFAULT);
	assert(crash_module_procs_read(NULL,dst,5,&p)==2 && !memcmp(dst,"ab",2));
	assert(crash_module_procs_write(NULL,"more",4,&p)==4);
	p=0;
	assert(!crash_module_procs_read(NULL,dst,5,&p));
	p=-1;
	assert(crash_module_procs_write(NULL,"bad",3,&p)==-EINVAL);
	pthread_t a, b;
	assert(!pthread_create(&a,NULL,stress,"a"));
	assert(!pthread_create(&b,NULL,stress,"b"));
	assert(!pthread_join(a,NULL));
	assert(!pthread_join(b,NULL));
	puts("PASS crash_module: offsets, clipping, zero termination, error paths, 4000 concurrent read/write cycles");
}
C
} | cc -pthread -std=c11 -D_POSIX_C_SOURCE=200809L -Wall -Werror -fsanitize=undefined -fno-sanitize-recover=all -x c - -o "$tmp/run"
"$tmp/run"
