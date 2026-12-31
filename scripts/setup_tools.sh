#!/usr/bin/env bash
set -euo pipefail
TURNER_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
TOOLS="$TURNER_ROOT/_tools"
mkdir -p "$TOOLS/bin" "$TOOLS/debs" "$TOOLS/root" "$HOME/.local/bin"

if [ ! -x "$TOOLS/bin/repo" ]; then
  curl -fsSL https://storage.googleapis.com/git-repo-downloads/repo -o "$TOOLS/bin/repo"
  chmod +x "$TOOLS/bin/repo"
fi
test -x "$TOOLS/bin/repo"

cd "$TOOLS/debs"
apt-get download device-tree-compiler libfdt1 erofs-utils cpio zstd jq libjq1 libonig5
for d in *.deb; do
  dpkg-deb -x "$d" "$TOOLS/root"
done
echo "Local no-sudo tools ready in $TOOLS"
