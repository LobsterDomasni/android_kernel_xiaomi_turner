#!/usr/bin/env bash
set -euo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
source "$SCRIPT_DIR/env.sh"

# Expose turner defconfig fragment cleanly as an untracked Bazel package in aosp-gki
mkdir -p "$TURNER_AOSP/turner_cfg"
cp "$TURNER_ROOT/configs/turner_gki_phase2.fragment" "$TURNER_AOSP/turner_cfg/turner_gki_phase2.fragment"
cat > "$TURNER_AOSP/turner_cfg/BUILD.bazel" <<'BAZEL'
exports_files(["turner_gki_phase2.fragment"])
BAZEL

DIST_DIR="$TURNER_ROOT/out/dist"
mkdir -p "$DIST_DIR"

cd "$TURNER_AOSP"
./tools/bazel --host_jvm_args=-Xmx2g run \
  --jobs="${JOBS:-6}" \
  --lto=none \
  --defconfig_fragment=//turner_cfg:turner_gki_phase2.fragment \
  //common:kernel_aarch64_dist \
  -- --dist_dir="$DIST_DIR"

# Ensure LZ4 legacy (magic 02214c18) matches stock boot.img header v4 kernel format
if [ -f "$DIST_DIR/Image" ]; then
  lz4 -l -12 -f "$DIST_DIR/Image" "$DIST_DIR/Image.lz4-legacy"
  echo "Image.lz4-legacy header: $(xxd -l 4 -p "$DIST_DIR/Image.lz4-legacy" 2>/dev/null || od -An -tx1 -N4 "$DIST_DIR/Image.lz4-legacy")"
fi
ls -lh "$DIST_DIR"
