#!/usr/bin/env bash
# Source this file: source ~/turner-kernel/scripts/env.sh
export TURNER_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
export TURNER_TOOLS="$TURNER_ROOT/_tools"
export TURNER_AOSP="$TURNER_ROOT/aosp-gki"
export TURNER_AUDIT="${TURNER_AUDIT:-$HOME/turner-kernel-audit}"
export TURNER_STOCK_IMAGES="${TURNER_STOCK_IMAGES:-$TURNER_ROOT/stock/images}"

export PATH="$TURNER_TOOLS/bin:$TURNER_TOOLS/root/usr/bin:$TURNER_TOOLS/root/bin:$HOME/.local/bin:$PATH"
export LD_LIBRARY_PATH="$TURNER_TOOLS/root/usr/lib/x86_64-linux-gnu:$TURNER_TOOLS/root/lib/x86_64-linux-gnu${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"

if [ -d "$TURNER_AOSP/prebuilts/clang/host/linux-x86" ]; then
  CLANG_DIR="$(ls -d "$TURNER_AOSP/prebuilts/clang/host/linux-x86"/clang-r* 2>/dev/null | sort -V | tail -n 1 || true)"
  if [ -n "$CLANG_DIR" ] && [ -d "$CLANG_DIR/bin" ]; then
    export PATH="$CLANG_DIR/bin:$PATH"
  fi
fi
if [ -d "$TURNER_AOSP/tools/mkbootimg" ]; then
  export PATH="$TURNER_AOSP/tools/mkbootimg:$PATH"
fi
if [ -d "$TURNER_AOSP/prebuilts/kernel-build-tools/linux-x86/bin" ]; then
  export PATH="$TURNER_AOSP/prebuilts/kernel-build-tools/linux-x86/bin:$PATH"
fi
if [ -d "$TURNER_AOSP/prebuilts/kernel-build-tools/linux-x86/lib64" ]; then
  export LD_LIBRARY_PATH="$TURNER_AOSP/prebuilts/kernel-build-tools/linux-x86/lib64${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
fi
