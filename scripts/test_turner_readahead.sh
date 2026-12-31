#!/bin/bash
# Exercise the compiled driver's UID logic with local stand-ins for kernel APIs.
set -euo pipefail
tmp=$(mktemp -d)
trap 'rm -f "$tmp/run"; rmdir "$tmp"' EXIT
cd "$(dirname "$0")/.."
{
cat <<'C'
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <sys/types.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
struct kernel_param;
struct vm_fault;
static uid_t user;
#define PAGE_SIZE 4096
#define __kuid_val(x) (x)
#define current_uid() user
#define DECLARE_BITMAP(b,n) uint64_t b[(n)/64]
#define test_bit(i,b) ((b[(i)/64] >> ((i)%64)) & 1)
#define set_bit(i,b) (b[(i)/64] |= UINT64_C(1) << ((i)%64))
#define clear_bit(i,b) (b[(i)/64] &= ~(UINT64_C(1) << ((i)%64)))
#define scnprintf snprintf
static int kstrtouint(const char *s,int base,unsigned *out)
{
	char *end;
	unsigned long n=strtoul(s,&end,base);
	if (end==s || *end || n>UINT32_MAX) return -EINVAL;
	*out=n;
	return 0;
}
C
sed -n '/^#define APPS_UID_HEAD/p; /^#define FAULT_AROUND_APPS/,/^static const struct kernel_param_ops/{ /^static const struct kernel_param_ops/!p; }' mm/dynamic_readahead/dynamic_readahead.c
cat <<'C'
static bool allow(uid_t id)
{
	bool value=false;
	user=id;
	should_fault_around(NULL,NULL,&value);
	return value;
}
int main(void)
{
	char s[32], list[PAGE_SIZE]={0};
	assert(!allow(9999) && allow(10000));
	assert(fault_around_set("9999",NULL)==-EINVAL);
	assert(fault_around_set("invalid",NULL)==-EINVAL);
	assert(fault_around_set("10512",NULL)==-ENOSPC && allow(10512));
	for (unsigned i=0;i<512;i++) {
		snprintf(s,sizeof(s),"%u",110000+i);
		assert(!fault_around_set(s,NULL));
		assert(!allow(10000+i) && !allow(110000+i));
	}
	assert(!fault_around_set("10000",NULL));
	assert(fault_around_get(list,NULL)==3072);
	assert(!strncmp(list,"10000\n",6) && !strcmp(list+3066,"10511\n"));
	assert(!fault_around_set("0",NULL) && !fault_around_get(list,NULL));
	for (unsigned i=0;i<512;i++) assert(allow(10000+i));
	puts("PASS dynamic_readahead: 512 IDs, aliases, boundaries, repeat, listing and clear");
}
C
} | cc -std=c11 -Wall -Werror -fsanitize=undefined -fno-sanitize-recover=all -x c - -o "$tmp/run"
"$tmp/run"
