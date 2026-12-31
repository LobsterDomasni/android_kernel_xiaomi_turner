#!/usr/bin/env bash
# Exercise the two callbacks with a synthetic current task, without loading a module.
set -eu
cd "$(dirname "$0")/.."
tmp=$(mktemp -d)
trap 'rm -f "$tmp/test.c" "$tmp/test"; rmdir "$tmp"' EXIT
cat > "$tmp/test.c" <<'C'
#include <stdbool.h>
#include <sys/types.h>
#include <assert.h>
#include <stdio.h>
typedef unsigned int gfp_t;
struct mem_cgroup;
static struct task { pid_t pid; } task, *current = &task;
C
sed -n '/^#define MAX_PIDS/,/^static int mimem_scene_show/{ /^static int mimem_scene_show/!p; }' drivers/staging/mi_mem_engine/unfairmem.c >> "$tmp/test.c"
cat >> "$tmp/test.c" <<'C'
int main(void)
{
    int checks = 0;
    msf_pid = 105;
    for (int i = 0; i < MAX_PIDS; i++)
        pid_array[i] = i == MAX_PIDS - 1 ? msf_pid : 101 + i;
    for (int scene = 0; scene <= 3; scene++) {
        boost_ing = scene;
        for (int stop = 0; stop <= 5; stop++) {
            if (stop < 5) pid_array[stop] = 0;
            for (int i = 0; i <= 5; i++) {
                current->pid = 101 + i;
                bool selected = (scene == 1 || scene == 2) && i < stop;
                bool skip = false;
                unsigned long wmark = 103;
                mi_get_page_wmark_boost(NULL, 0, &wmark);
                try_shrink_skip(NULL, 0, 0, NULL, 0, &skip);
                assert(wmark == (selected ? 78 : 103));
                assert(skip == selected);
                skip = true;
                try_shrink_skip(NULL, 0, 0, NULL, 0, &skip);
                assert(skip);
                checks++;
            }
            if (stop < 5) pid_array[stop] = 101 + stop;
        }
    }
    printf("mi_unfairmem: %d callback cases passed\n", checks);
}
C
cc -std=c11 -Wall -Werror "$tmp/test.c" -o "$tmp/test"
"$tmp/test"
