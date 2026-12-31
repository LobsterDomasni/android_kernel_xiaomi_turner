#!/system/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
# Run with adb shell sh < scripts/read_zram_state.sh. No writes or root.
set -eu
echo "kernel $(uname -r)"
echo "boot_completed $(getprop sys.boot_completed)"
echo "uptime $(cut -d' ' -f1 /proc/uptime)"
awk '$1 == "zram" || $1 == "zsmalloc" || $1 == "node_cache" {print $1, $2, $4, $5}' /proc/modules
grep -E '^(SwapTotal|SwapFree|SwapCached):' /proc/meminfo
grep -E '^pswp(in|out) ' /proc/vmstat
dumpsys meminfo | grep -m1 'ZRAM:' || echo "ZRAM statistics unavailable"
for d in /dev/memcg /sys/fs/cgroup; do
    if [ -e "$d/memory.xswapd.stat" ]; then
        echo "cgroup $d"
        for name in enable umrenable pid; do
            printf '%s ' "$name"
            cat "$d/memory.xswapd.$name" || echo unavailable
        done
        grep -E '^(nr_comp|sz_comp|fault_comp|nr_ext|nr_wb|sz_wb|fault_wb|writeback):' "$d/memory.xswapd.stat" || echo "Writeback statistics unavailable"
        exit 0
    fi
done
echo "Xiaomi xswapd counters unavailable"
