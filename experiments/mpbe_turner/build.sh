#!/usr/bin/env bash
# Isolated comparison only. Incomplete statistics ABI, do not load.
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
source "$here/../../scripts/env.sh"
out="$(realpath "${1:-$TURNER_ROOT/out}")"
work=$(mktemp -d)
echo "Offline MPBE build in $work"
python3 "$here/prepare.py" "$work"
cd "$work"
patch -s -p1 < "$here/turner.diff"
cp "$here/Kbuild" .
make -s -C "$out/kbuild_prep" M="$work" ARCH=arm64 LLVM=1 LLVM_IAS=1 \
    KBUILD_EXTRA_SYMBOLS="$out/modules/batch3_build/extra.symvers" -j4 modules
echo "For comparison only. Do not load."
