#!/bin/bash
# SPDX-License-Identifier: GPL-2.0
# Run only in QEMU. All swap data stays in guest RAM.
set -euo pipefail
image=$(realpath "${1:?pass Image and a directory with zram.ko and zsmalloc.ko}")
mods=$(realpath "${2:?pass a module directory}")
src=$(realpath "$(dirname "$0")")
qemu=$(command -v qemu-system-aarch64)
tmp=$(mktemp -d)
trap 'rm -rf -- "$tmp"' EXIT
cd "$tmp"
mkdir -p fs/{proc,sys,cg,dev}
cp -L "$mods"/{zram,zsmalloc}.ko fs/
modes="3 0 1 2"
if [[ ${3:-} == packed ]]; then
	modes="4 5 6 7 8 3"
fi
for mode in $modes; do
	echo "MODE $mode (3 disabled, 0/4 full, 1/5 half, 2/6 quota, 7 raw, 8 mixed)"
	clang --target=aarch64-linux-android -fuse-ld=lld -O2 -ffreestanding \
		-fno-stack-protector -nostdlib -static -Wl,-e,_start -DMODE="$mode" \
		"$src/init.c" -o fs/init
	(cd fs; find . | cpio --quiet -o -H newc) > initrd
	status=0
	timeout 65 "$qemu" -M virt,gic-version=3 -cpu max -smp 2 -m 768 \
		-nodefaults -display none -serial stdio -no-reboot -kernel "$image" \
		-initrd initrd -append 'earlycon=pl011,0x9000000 console=ttyAMA0 rdinit=/init panic=1 ramdisk_size=32768' \
		>boot.log 2>&1 || status=$?
	tr -d '\r' <boot.log | grep -E '^(/sys/|/dev/|PASS |FAIL )' || true
	if ((status)) || grep -Eq 'BUG:|WARNING:|Kernel panic|^FAIL ' boot.log || ! grep -q '^PASS ' boot.log; then
		tail -45 boot.log >&2
		exit 1
	fi
done
