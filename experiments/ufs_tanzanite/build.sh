#!/usr/bin/env bash
# Isolated comparison only. Never copy these modules to the shipping tree.
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
source "$here/../../scripts/env.sh"
src="$(realpath "${1:?Specify MiCode tanzanite-w-oss drivers/ufs directory}")"
out="$(realpath "${2:-$TURNER_ROOT/out}")"
work=$(mktemp -d)
echo "Offline UFS build in $work"
mkdir -p "$work/linux"
(cd "$src"; sha256sum --quiet -c "$here/sources.sha256")
while read -r hash path; do
    mkdir -p "$work/$(dirname "$path")"
    cp "$src/$path" "$work/$path"
done < "$here/sources.sha256"
cd "$work"
patch -s -p1 < "$here/linux66.diff"
cp "$here/Kbuild" .
cp "$TURNER_ROOT/drivers/misc/xiaomi/mi_memory/ufsctx.h" mi_ufs/core/mi_ufsctx.h
echo '#include <asm/unaligned.h>' > linux/unaligned.h
awk '$3 != "ufs-mediatek-dbg"' "$out/modules/batch3_build/extra.symvers" > deps.symvers
awk '$2=="aee_kernel_warning_api_func" || $2=="aee_is_printk_too_much"' \
    "$out/modules/_all_check/combined.symvers" >> deps.symvers
make -s -C "$out/kbuild_prep" M="$work" ARCH=arm64 LLVM=1 LLVM_IAS=1 \
    KBUILD_EXTRA_SYMBOLS="$work/deps.symvers" -j4 modules
echo "For comparison only. Do not load either module."
