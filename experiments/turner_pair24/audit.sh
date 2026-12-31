#!/bin/bash
set -euo pipefail
B=$(realpath "$1")
cd "$(dirname "$0")"
source "$B/scripts/env.sh"
export PYTHONPATH="$B/scripts"
v="$B/out/staging/vendor_dlkm/lib/modules"
s="$B/global-audit/dlkm/system_dlkm_a/lib/modules"
vb="$B/out/staging/vendor_boot_modules"
vd="$B/global-audit/dlkm/vendor_dlkm_a/lib/modules"
negative=
stage=$(mktemp -d "$PWD/trial.XXXXXX")
mkdir "$stage/vd" "$stage/vb"
for i in "$v"/*.ko;do ln -s "$i" "$stage/vd/";done
for i in "$vb"/*.ko;do if [[ $i == */system_heap.stripped.ko ]]; then echo "Ignored non-manifest duplicate: $i"; continue; fi; ln -s "$i" "$stage/vb/";done
install_candidate() {
  local k=$1 f dir
  f=$(basename "$k")
  local found=0
  local dirs=("$stage/vd" "$stage/vb")
  if [[ -n $negative ]]; then dirs=("$negative"); fi
  for dir in "${dirs[@]}"; do
    [[ -L "$dir/$f" ]] || continue
    unlink "$dir/$f"
    llvm-strip --strip-debug "$k" -o "$dir/$f"
    found=1
  done
  test "$found" = 1
}
for i in lb xiaomi_touch_turner nt36536e_touch_turner;do install_candidate "$i/$i.ko";done
if [[ -n ${2:-} ]];then
  for i in mi_thermal_interface mi_mempool node_cache rss_monitor fault_report mtk-dvfsrc-devfreq mtk_heap_refill os_cpu_perf_actuator bootmonitor cpq mi_reclaim mitee cpufreq_sugov_ext mtk_fpsgo scheduler panel-o88-42-02-0a-dsc-vdo system_heap migt; do install_candidate "$2/$i/$i.ko";done
fi
python3 check.py "$vd"
verify() { python3 "$B/scripts/check_module_set.py" "$B/out/dist/vmlinux.symvers" "$stage/vb" "${negative:-$stage/vd}" "$s"; }
echo "Candidate set $stage"
verify
[[ -d mi_schedule/mi_sched ]] || exit 0
echo "Negative control with experimental mi_schedule"
mkdir "$stage/negative"; cp -a "$stage/vd/." "$stage/negative/"
negative="$stage/negative"
install_candidate mi_schedule/mi_sched/mi_schedule.ko
if verify >"$stage/sched.txt";then echo 'Unexpectedly compatible schedule' >&2;exit 1;fi
cat "$stage/sched.txt"
grep -q "5 errors$" "$stage/sched.txt"
grep -q "^metis.ko mi_runqueues " "$stage/sched.txt"
grep -q "^metis.ko get_mi_task_struct_unsafe " "$stage/sched.txt"
for m in metis mi_locking migt; do grep -q "^$m.ko get_mi_task_struct " "$stage/sched.txt"; done
