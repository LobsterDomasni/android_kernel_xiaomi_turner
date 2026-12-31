#!/bin/bash
set -euo pipefail
base=$(cd "$(dirname "$0")" && pwd)
B=$(realpath "$1")
source "$B/scripts/env.sh"
cd "$base"
prep="$B/out/kbuild_prep"
extra="$B/out/modules/_all_check/extra.symvers"
test -s "$extra"
python3 "$B/scripts/gen_stock_dep_symvers.py" --out "$base/drm.symvers" "$B/global-audit/vendor_boot/ramdisk0/lib/modules/mediatek-drm.ko"
awk '!seen[$2]++' "$extra" "$base/drm.symvers" >"$base/pair-extra.symvers"
extra="$base/pair-extra.symvers"
if grep -qw add_common_data_to_buf "$extra"; then echo 'remove external Xiaomi touch provider first' >&2; exit 1;fi
for m in xiaomi_touch_turner nt36536e_touch_turner lb mi_schedule/mi_sched; do
  if [[ $m == mi_schedule/mi_sched && ! -d $m ]]; then continue; fi
  sym="$extra"
  if [[ $m == nt36536e_touch_turner ]]; then sym+=" $base/xiaomi_touch_turner/Module.symvers";fi
  if [[ $m == mi_schedule/mi_sched ]]; then
    awk '$3!="mi_schedule"' "$extra" >"$base/sched-extra.symvers"
    sym=$base/sched-extra.symvers
  fi
  args=(-C "$prep" M="$base/$m" ARCH=arm64 LLVM=1 LLVM_IAS=1 CROSS_COMPILE=aarch64-linux-gnu- KBUILD_EXTRA_SYMBOLS="$sym")
  make "${args[@]}" clean
  make -j5 "${args[@]}" modules
done
make -C "$prep" M="$base/matt" ARCH=arm64 LLVM=1 LLVM_IAS=1 CROSS_COMPILE=aarch64-linux-gnu- cc.o
gcc -Wall -Werror -fsanitize=address,undefined -no-pie test_csv.c -o test_csv
./test_csv
python3 test_thp.py
python3 test_startup.py
