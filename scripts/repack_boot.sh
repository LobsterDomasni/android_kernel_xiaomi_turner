#!/usr/bin/env bash
set -euo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
source "$SCRIPT_DIR/env.sh"

KERNEL_IMG="${1:-$TURNER_ROOT/out/dist/Image.lz4}"
OUT_IMG="${2:-$TURNER_ROOT/out/boot-turner-gki-phase2.img}"
MKBOOTIMG="$TURNER_AOSP/tools/mkbootimg/mkbootimg.py"
UNPACK="$TURNER_AOSP/tools/mkbootimg/unpack_bootimg.py"

[ -f "$KERNEL_IMG" ] || { echo "Missing kernel image: $KERNEL_IMG"; exit 1; }
[ -f "$MKBOOTIMG" ] || { echo "Missing mkbootimg.py: $MKBOOTIMG"; exit 1; }

# Matches stock boot.img header v4 (os_version=0, ramdisk_size=0, cmdline='')
python3 "$MKBOOTIMG" \
  --header_version 4 \
  --kernel "$KERNEL_IMG" \
  --cmdline "" \
  --output "$OUT_IMG"

echo "Built boot image: $OUT_IMG ($(stat -c%s "$OUT_IMG") bytes)"
python3 "$UNPACK" --boot_img "$OUT_IMG" --out "$TURNER_ROOT/out/boot_verify"
rm -rf "$TURNER_ROOT/out/boot_verify"
