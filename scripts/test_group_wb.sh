#!/bin/bash
# SPDX-License-Identifier: GPL-2.0
set -eu
cd "$(dirname "$0")/.."
tmp=$(mktemp -d)
trap 'rm -f "$tmp/batch.h" "$tmp/test"; rmdir "$tmp"' EXIT
sed -n '/^static int wait_for_writeback_batch(/,/^}/p' drivers/block/zram/zram_drv.c > "$tmp/batch.h"
${HOSTCC:-cc} -std=c11 -O1 -Wall -Werror -fsanitize=undefined -fno-sanitize-recover=all \
	-I"$tmp" -Idrivers/block/zram scripts/test_group_wb.c -o "$tmp/test"
"$tmp/test"
