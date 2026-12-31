#!/bin/bash
# Test generated exit code with a blocked reader and simulated kernel primitives.
set -euo pipefail
cd "${1:?generated MPBE directory}"
tmp=$(mktemp -d)
trap 'rm -f "$tmp/run"; rmdir "$tmp"' EXIT
{
cat <<'C'
#include <assert.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#include <sched.h>
struct mpbe { void *wq; };
static struct mpbe device;
static _Atomic(struct mpbe *) ufs_mpbe;
static pthread_mutex_t ufs_mpbe_lock = PTHREAD_MUTEX_INITIALIZER;
static atomic_bool in_callback = true;
static int stage;
#define mutex_lock(l) assert(!pthread_mutex_lock(l))
#define mutex_unlock(l) assert(!pthread_mutex_unlock(l))
#define rcu_replace_pointer(p,v,guard) atomic_exchange(&(p),v)
static void synchronize_rcu(void)
{
	assert(!atomic_load(&ufs_mpbe));
	while (atomic_load(&in_callback)) sched_yield();
	assert(stage++ == 0);
}
static void destroy_workqueue(void *wq)
{
	assert(wq == &device && !atomic_load(&in_callback) && stage++ == 1);
}
static void mpbe_free(struct mpbe *p)
{
	assert(p == &device && stage++ == 2);
}
C
sed -n '/^int mpbe_ufs_exit(void)/,/^}/p' blocktag-ufs.c
cat <<'C'
static void *stop(void *arg)
{
	(void)arg;
	assert(mpbe_ufs_exit()==0);
	return NULL;
}
int main(void)
{
	pthread_t a, b;
	device.wq = &device;
	atomic_store(&ufs_mpbe, &device);
	assert(!pthread_create(&a,NULL,stop,NULL));
	assert(!pthread_create(&b,NULL,stop,NULL));
	while (atomic_load(&ufs_mpbe)) sched_yield();
	atomic_store(&in_callback,false);
	assert(!pthread_join(a,NULL) && !pthread_join(b,NULL));
	assert(!mpbe_ufs_exit() && stage==3 && !atomic_load(&ufs_mpbe));
	puts("PASS MPBE simulated shutdown: blocked reader, two concurrent exits, repeated exit, single drain and release");
	return 0;
}
C
} | cc -pthread -std=c11 -Wall -Wextra -Werror -x c - -o "$tmp/run"
timeout 5 "$tmp/run"
