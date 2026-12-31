#!/usr/bin/env bash
# Offline comparison only, not for loading or packaging.
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
source "$here/../../scripts/env.sh"
src="$(realpath "${1:?MiCode tanzanite-w-oss drivers/ufs directory required}")"
mp="$(realpath "${2:?Directory containing experimental MPBE Module.symvers required}")"
out="$(realpath "${3:-$TURNER_ROOT/out}")"
work=$(mktemp -d)
echo "Offline UFS build in $work"
python3 "$here/prepare.py" "$src" "$work"
cd "$work"
patch -s -p1 < "$here/host.diff"
cp "$here/Kbuild" .
awk '$3!="ufs-mediatek-dbg" && $3!~/ufs-mediatek-mod-ise$/' "$out/modules/batch3_build/extra.symvers" > deps.symvers
cat "$out/modules/batch14b_build/ufs-mediatek-dbg/Module.symvers" >> deps.symvers
awk '$2=="mpbe_ufs_transfer_trace"' "$mp/Module.symvers" >> deps.symvers
awk '$2 ~ /^cdev_tevent_(alloc|add_str|destroy|write)$/' "$out/modules/_all_check/combined.symvers" >> deps.symvers
make -s -C "$out/kbuild_prep" M="$work" ARCH=arm64 LLVM=1 LLVM_IAS=1 \
    KBUILD_EXTRA_SYMBOLS="$work/deps.symvers" -j4 modules
echo "For comparison only. Do not load."
