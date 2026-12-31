#!/usr/bin/env bash
set -euo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
source "$SCRIPT_DIR/env.sh"

mkdir -p "$TURNER_AOSP"
cd "$TURNER_AOSP"

if [ -f "$TURNER_ROOT/manifest/gki_pin.xml" ]; then
  mkdir -p "$TURNER_AOSP/.repo/manifests"
  repo init -u https://android.googlesource.com/kernel/manifest -b common-android15-6.6-2026-01 --depth=1 --no-repo-verify
  cp "$TURNER_ROOT/manifest/gki_pin.xml" "$TURNER_AOSP/.repo/manifests/gki_pin.xml"
  repo init -m gki_pin.xml --depth=1 --no-repo-verify
else
  repo init -u https://android.googlesource.com/kernel/manifest -b common-android15-6.6-2026-01 --depth=1 --no-repo-verify
fi

repo sync -c -j4 --no-tags --no-clone-bundle --optimized-fetch
echo "AOSP GKI synced in $TURNER_AOSP"
