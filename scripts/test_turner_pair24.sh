#!/usr/bin/env bash
# Offline-only Global17 test against an existing Pack32 staging directory.
set -euo pipefail
root=$(cd "$(dirname "$0")/.." && pwd)
B=$(realpath "${1:?pass Pack32 build root}")
optional=()
if [[ $# -ge 2 ]]; then optional+=("$(realpath "$2")"); fi
trial=$(mktemp -d "$HOME/turner-pair-test.XXXXXX")
echo "Work directory: $trial"
cp -R "$root/experiments/turner_pair24/." "$trial/"
cp -R "$root/experiments/mi_schedule_turner" "$trial/mi_schedule"
cd "$trial"
bash build.sh "$B"
bash audit.sh "$B" "${optional[@]}"
