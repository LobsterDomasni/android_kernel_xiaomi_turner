#!/usr/bin/env bash
set -euo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
source "$SCRIPT_DIR/env.sh"

DIST="$TURNER_ROOT/out/dist"
PREP="$TURNER_ROOT/out/kbuild_prep"
BDIR="$TURNER_ROOT/out/modules/batch4_build"
OUT="$TURNER_ROOT/out/modules/batch4"
COMMON="$TURNER_AOSP/common"
SRC="$TURNER_ROOT"
AUDIT_VB="$TURNER_AUDIT/vendor_boot/ramdisk0/lib/modules"
AUDIT_VD="$TURNER_AUDIT/dlkm/vendor_dlkm_a/lib/modules"
STOCK_SYMVERS="$BDIR/stock_deps.symvers"
EXTRA_SYMVERS="$BDIR/extra.symvers"

prepare_global17=0
# Offline Global 17 builds reuse these source layouts in an isolated checkout.
if [[ ${1:-} == --prepare-global17 ]]; then
  source "$SCRIPT_DIR/prepare_global17.sh"
else
if [ ! -f "$PREP/scripts/mod/modpost" ]; then
  echo "ERROR: $PREP not prepared. Run scripts/build_batch1_mainline.sh first."
  exit 1
fi

mkdir -p "$BDIR" "$OUT"
rm -f "$OUT"/*.ko

# 1. Generate stock dependency symvers for external unported deps (gitignored under out/)
DEPS=()
for name in aee_aed mrdump i2c-mt65xx extdev_io_class device-apc-common vcp_status_v2 leds-mtk mediatek-drm mtk_dramc mtk_gpueb mtk_gpufreq_wrapper mtk_core_ctl connadp; do
  if [ -f "$AUDIT_VB/${name}.ko" ]; then
    DEPS+=("$AUDIT_VB/${name}.ko")
  elif [ -f "$AUDIT_VD/${name}.ko" ]; then
    DEPS+=("$AUDIT_VD/${name}.ko")
  else
    echo "WARN: stock dep ${name}.ko not found"
  fi
done
python3 "$SCRIPT_DIR/gen_stock_dep_symvers.py" --out "$STOCK_SYMVERS" "${DEPS[@]}"

cp -f "$DIST/kernel_aarch64_Module.symvers" "$PREP/Module.symvers"
ln -sf "$DIST/vmlinux" "$PREP/vmlinux"
cp -f "$STOCK_SYMVERS" "$EXTRA_SYMVERS"

fi

BUILT_OK=0
BUILT_FAIL=0
FAIL_LIST=()

# Build helper (non-fatal so all groups report in a single run)
build_dir() {
  local name="$1"
  local work="$BDIR/$name"
  shift
  echo "=== [$name] ==="
  if [[ ${prepare_global17:-0} == 1 ]]; then
    record_global17 "$name" "$work" "$@"
    return
  fi
  if make -C "$PREP" M="$work" \
      ARCH=arm64 LLVM=1 LLVM_IAS=1 \
      DEVICE_MODULES_PATH="$SRC" \
      KBUILD_EXTRA_SYMBOLS="$EXTRA_SYMVERS" \
      "$@" \
      -j"${JOBS:-6}" modules > "$work/build.log" 2>&1; then
    before_group=$BUILT_OK
    for ko in "$work"/*.ko; do
      [ -f "$ko" ] || continue
      cp -f "$ko" "$OUT/$(basename "$ko")"
      echo "  [OK] $(basename "$ko") ($(stat -c%s "$ko") B)"
      BUILT_OK=$((BUILT_OK + 1))
    done
    if (( BUILT_OK == before_group )); then
      echo "ERROR: no module produced in ${work:-${w:-unknown}}" >&2
      BUILT_FAIL=$((BUILT_FAIL + 1))
      FAIL_LIST+=("empty:${work:-${w:-unknown}}")
    fi
    if [ -f "$work/Module.symvers" ] && [ -s "$work/Module.symvers" ]; then
      cat "$work/Module.symvers" >> "$EXTRA_SYMVERS"
    fi
  else
    echo "  [FAIL] $name"
    grep -E "error:|undefined|ERROR:" "$work/build.log" | head -n 12 | sed 's/^/    /' || tail -n 15 "$work/build.log" | sed 's/^/    /'
    BUILT_FAIL=$((BUILT_FAIL + 1))
    FAIL_LIST+=("$name")
  fi
}

COMMON_INC="-I$SRC/include -I$SRC/drivers/misc/mediatek/include -I$SRC/drivers/misc/mediatek/include/mt-plat"
# Note: preserve AOSP headers first; local MTK headers added via ccflags-y

# --- 4A: watchdog, timer, nvmem, pinctrl ---
w="$BDIR/mtk_wdt"; rm -rf "$w"; mkdir -p "$w"
ln -sf "$SRC/drivers/watchdog/mtk_wdt.c" "$w/"
printf "ccflags-y += %s\nobj-m += mtk_wdt.o\n" "$COMMON_INC" > "$w/Kbuild"
build_dir "mtk_wdt"

w="$BDIR/timer-mediatek"; rm -rf "$w"; mkdir -p "$w"
ln -sf "$SRC/drivers/clocksource/timer-mediatek.c" "$w/"
printf "ccflags-y += -I$SRC/drivers/clocksource -I%s/drivers/clocksource %s\nobj-m += timer-mediatek.o\n" "$COMMON" "$COMMON_INC" > "$w/Kbuild"
build_dir "timer-mediatek"

for mod_pair in "nvmem_mtk-devinfo:mtk-devinfo.c" "nvmem-mt635x-efuse:mt635x-efuse.c" "nvmem-mt6681-efuse:mt6681-efuse.c"; do
  mod="${mod_pair%%:*}"; srcf="${mod_pair##*:}"
  w="$BDIR/$mod"; rm -rf "$w"; mkdir -p "$w"
  ln -sf "$SRC/drivers/nvmem/$srcf" "$w/"
  base="${srcf%.c}"
  printf "ccflags-y += %s\nobj-m += %s.o\n%s-y := %s.o\n" "$COMMON_INC" "$mod" "$mod" "$base" > "$w/Kbuild"
  build_dir "$mod"
done

# pinctrl-mtk-v2 (core)
w="$BDIR/pinctrl-mtk-v2"; rm -rf "$w"; mkdir -p "$w"
for f in "$SRC/drivers/pinctrl/mediatek/"*.h; do [ -f "$f" ] && ln -sf "$f" "$w/"; done
for f in mtk-eint.c pinctrl-mtk-common-v2.c pinctrl-paris.c; do
  [ -f "$SRC/drivers/pinctrl/mediatek/$f" ] && ln -sf "$SRC/drivers/pinctrl/mediatek/$f" "$w/"
done
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I$COMMON/drivers/pinctrl -I$COMMON/drivers/pinctrl/mediatek $COMMON_INC -DCONFIG_DEVICE_MODULES_EINT_MTK=1 -DCONFIG_DEVICE_MODULES_PINCTRL_MTK_V2_MODULE=1 -include $SRC/include/dt-bindings/pinctrl/mt65xx.h -DCONFIG_DEVICE_MODULES_PINCTRL_MTK_V2=1 -DCONFIG_DEVICE_MODULES_PINCTRL_MTK_PARIS=1
obj-m += pinctrl-mtk-v2.o
pinctrl-mtk-v2-y := mtk-eint.o pinctrl-mtk-common-v2.o pinctrl-paris.o
KB
build_dir "pinctrl-mtk-v2"

# pinctrl children
for mod in pinctrl-mtk-common-v2_debug pinctrl-mt6991 pinctrl-mt6363 pinctrl-mt6373; do
  w="$BDIR/$mod"; rm -rf "$w"; mkdir -p "$w"
  for f in "$SRC/drivers/pinctrl/mediatek/"*.h; do
    [ -f "$f" ] && ln -sf "$f" "$w/"
  done
  ln -sf "$SRC/drivers/pinctrl/mediatek/${mod}.c" "$w/"
  printf "ccflags-y += -I\$(src) -I$COMMON/drivers/pinctrl -I$COMMON/drivers/pinctrl/mediatek %s -DCONFIG_DEVICE_MODULES_EINT_MTK=1 -DCONFIG_DEVICE_MODULES_PINCTRL_MTK_V2_MODULE=1 -include $SRC/include/dt-bindings/pinctrl/mt65xx.h -DCONFIG_DEVICE_MODULES_PINCTRL_MTK_V2=1 -DCONFIG_DEVICE_MODULES_PINCTRL_MTK_PARIS=1\nobj-m += %s.o\n" "$COMMON_INC" "$mod" > "$w/Kbuild"
  build_dir "$mod"
done

# --- 4B: SPMI, PMIC wrap, MFD, Regulators, pmic_protect, pmic_lvsys_notify ---
w="$BDIR/spmi"; rm -rf "$w"; mkdir -p "$w"
for f in "$SRC/drivers/spmi/"*.c "$SRC/drivers/spmi/"*.h; do
  [ -f "$f" ] && ln -sf "$f" "$w/"
done
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I$SRC/drivers/mfd -I$COMMON/drivers/spmi $COMMON_INC -DCONFIG_MTK_AEE_FEATURE=1 -DCONFIG_MTK_AEE_IPANIC=1 -DCONFIG_DEVICE_MODULES_SPMI_MTK_PMIF=1 -DCONFIG_MTK_AEE_AED=1
obj-m += spmi-mtk-pmif.o spmi-mtk-mpu.o
spmi-mtk-pmif-y := spmi-mtk-pmif-core.o spmi-mtk-debug.o
KB
build_dir "spmi"

w="$BDIR/mtk-pmic-wrap"; rm -rf "$w"; mkdir -p "$w"
ln -sf "$SRC/drivers/soc/mediatek/mtk-pmic-wrap.c" "$w/"
printf "ccflags-y += %s -DCONFIG_MTK_AEE_FEATURE=1 -DCONFIG_MTK_AEE_AED=1\nobj-m += mtk-pmic-wrap.o\n" "$COMMON_INC" > "$w/Kbuild"
build_dir "mtk-pmic-wrap"

# mfd (6 modules)
w="$BDIR/mfd"; rm -rf "$w"; mkdir -p "$w"
for f in mtk-spmi-pmic.c mtk-spmi-pmic-debug.c mt6379-spmi.c mt6379-core.c mt6681-core.c mt6685-core.c mt6685-audclk.c; do
  [ -f "$SRC/drivers/mfd/$f" ] && ln -sf "$SRC/drivers/mfd/$f" "$w/"
done
for f in "$SRC/drivers/mfd/"*.h; do
  [ -f "$f" ] && ln -sf "$f" "$w/"
done
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I$COMMON/drivers/mfd $COMMON_INC -DCONFIG_MFD_MTK_SPMI_PMIC=1 -DCONFIG_MFD_MT6379_SPMI=1 -DCONFIG_MFD_MT6681=1 -DCONFIG_MFD_MT6685=1 -DCONFIG_MT6685_AUDCLK=1
obj-m += mtk-spmi-pmic.o mtk-spmi-pmic-debug.o mt6379s.o mt6681-core.o mt6685-core.o mt6685-audclk.o
mt6379s-y := mt6379-spmi.o mt6379-core.o
KB
build_dir "mfd"

# regulator (7 modules)
for mod in mt6316-regulator mt6363-regulator mt6373-regulator mt6379-regulator mt6681-regulator rt5133-regulator rt6160-regulator; do
  w="$BDIR/$mod"; rm -rf "$w"; mkdir -p "$w"
  ln -sf "$SRC/drivers/regulator/${mod}.c" "$w/"
  for f in "$SRC/drivers/regulator/"*.h; do
    [ -f "$f" ] && ln -sf "$f" "$w/"
  done
  printf "ccflags-y += -I\$(src) -I$COMMON/drivers/regulator %s\nobj-m += %s.o\n" "$COMMON_INC" "$mod" > "$w/Kbuild"
  build_dir "$mod"
done

w="$BDIR/mtk-pmic-oc-debug"; rm -rf "$w"; mkdir -p "$w"
ln -sf "$SRC/drivers/misc/mediatek/pmic_protect/mtk-pmic-oc-debug.c" "$w/"
printf "ccflags-y += %s -DCONFIG_MTK_AEE_FEATURE=1\nobj-m += mtk-pmic-oc-debug.o\n" "$COMMON_INC" > "$w/Kbuild"
build_dir "mtk-pmic-oc-debug"

w="$BDIR/pmic_lvsys_notify"; rm -rf "$w"; mkdir -p "$w"
ln -sf "$SRC/drivers/misc/mediatek/power_throttling/pmic_lvsys_notify.c" "$w/"
for f in "$SRC/drivers/misc/mediatek/power_throttling/"*.h; do
  [ -f "$f" ] && ln -sf "$f" "$w/"
done
printf "ccflags-y += -I\$(src) %s\nobj-m += pmic_lvsys_notify.o\n" "$COMMON_INC" > "$w/Kbuild"
build_dir "pmic_lvsys_notify"

# --- 4C: Clocks & Clkbuf ---
CLK_INC="-I$SRC/include/linux/soc/mediatek -I$SRC/drivers/misc/mediatek/devapc -I$SRC/drivers/clk/mediatek -I$COMMON/drivers/clk/mediatek -I$SRC/drivers/soc/mediatek -I$SRC/drivers/misc/mediatek/vcp/rv -I$SRC/drivers/misc/mediatek/vcp/include -I$SRC/drivers/iommu/arm/arm-smmu-v3 $COMMON_INC -DCONFIG_MTK_AEE_FEATURE=1 -DCONFIG_DEVICE_MODULES_COMMON_CLK_MEDIATEK=1 -DCONFIG_DEVICE_MODULES_MTK_DEVAPC=1"

w="$BDIR/clk-common"; rm -rf "$w"; mkdir -p "$w"
for f in clk-mtk.c clk-pll.c clk-gate.c clk-mux.c clkchk.c clk-fmeter.c mtk-pd-chk.c clkdbg.c clk-disable-unused.c; do
  ln -sf "$SRC/drivers/clk/mediatek/$f" "$w/"
done
for f in "$SRC/drivers/clk/mediatek/"*.h; do
  [ -f "$f" ] && ln -sf "$f" "$w/"
done
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) $CLK_INC -DCONFIG_MTK_AEE_AED=1
obj-m += clk-common.o clk-disable-unused.o
clk-common-y := clk-mtk.o clk-pll.o clk-gate.o clk-mux.o clkchk.o clk-fmeter.o mtk-pd-chk.o clkdbg.o
KB
build_dir "clk-common"

# Individual mt6991 clock modules
for mod in clk-mt6991 clk-mt6991-adsp clk-mt6991-bus clk-mt6991-cam clk-mt6991-img clk-mt6991-mdpsys clk-mt6991-mmsys clk-mt6991-peri clk-mt6991-vcodec clk-fmeter-mt6991; do
  w="$BDIR/$mod"; rm -rf "$w"; mkdir -p "$w"
  ln -sf "$SRC/drivers/clk/mediatek/${mod}.c" "$w/"
  for f in "$SRC/drivers/clk/mediatek/"*.h; do
    [ -f "$f" ] && ln -sf "$f" "$w/"
  done
  printf "ccflags-y += -I\$(src) %s\nobj-m += %s.o\n" "$CLK_INC" "$mod" > "$w/Kbuild"
  build_dir "$mod"
done

# clk-chk-mt6991, clk-dbg-mt6991, pd-chk-mt6991
for pair in "clk-chk-mt6991:clkchk-mt6991.c" "clk-dbg-mt6991:clkdbg-mt6991.c" "pd-chk-mt6991:mtk-pd-chk-mt6991.c"; do
  mod="${pair%%:*}"; srcf="${pair##*:}"
  w="$BDIR/$mod"; rm -rf "$w"; mkdir -p "$w"
  ln -sf "$SRC/drivers/clk/mediatek/$srcf" "$w/"
  for f in "$SRC/drivers/clk/mediatek/"*.h; do
    [ -f "$f" ] && ln -sf "$f" "$w/"
  done
  base="${srcf%.c}"
  printf "ccflags-y += -I\$(src) %s -DCONFIG_MTK_TINYSYS_VCP_SUPPORT=1\nobj-m += %s.o\n%s-y := %s.o\n" "$CLK_INC" "$mod" "$mod" "$base" > "$w/Kbuild"
  build_dir "$mod"
done

# clkbuf (uses spmi-mtk-pmif symvers!)
w="$BDIR/clkbuf"; rm -rf "$w"; mkdir -p "$w/src"
for f in "$SRC/drivers/misc/mediatek/clkbuf/src/"*; do
  [ -f "$f" ] && ln -sf "$f" "$w/src/"
done
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src)/src -I$SRC/drivers/spmi $COMMON_INC -DCONFIG_MTK_CLKBUF_CTRL=1
obj-m += clkbuf.o
clkbuf-y := src/clkbuf-ctrl.o src/clkbuf-pmic.o src/srclken.o src/clkbuf-pmif.o src/platform-hdlr.o src/clkbuf-debug.o src/dcxo-6357.o src/dcxo-6357-tb.o src/dcxo-6358.o src/dcxo-6358-tb.o src/dcxo-6685.o src/dcxo-6685-tb.o src/dcxo-6359p.o src/dcxo-6359p-tb.o src/pmif-data-v1.o src/src-data-v1.o src/src-data-v2.o
KB
build_dir "clkbuf"

# --- 4D: Thermal & Cooling ---
THM_INC="-I$SRC/drivers/misc/mediatek/sched/core_ctl -I$SRC/drivers/thermal/mediatek -I$COMMON/drivers/thermal -I$SRC/drivers/leds -I$SRC/drivers/gpu/mediatek/gpufreq -I$SRC/drivers/gpu/mediatek/gpueb/include -I$SRC/drivers/gpu/mediatek/gpufreq/v2/include -I$SRC/drivers/misc/mediatek/connectivity/power_throttling $COMMON_INC"

# thermal_interface first (depended on by soc_temp_lvts, vtskin_temp, thermal_trace)
w="$BDIR/thermal_interface"; rm -rf "$w"; mkdir -p "$w"
ln -sf "$SRC/drivers/thermal/mediatek/thermal_interface.c" "$w/"
for f in "$SRC/drivers/thermal/mediatek/"*.h; do
  [ -f "$f" ] && ln -sf "$f" "$w/"
done
printf "ccflags-y += -I\$(src) %s -DCONFIG_MTK_GPUFREQ_V2=1 -DCONFIG_LEDS_MTK_MODULE=1 -DCONFIG_DEVICE_MODULES_DRM_MEDIATEK=1 -DCONFIG_MTK_DRAMC=1 -DCONFIG_MTK_CMDQ_MBOX_EXT=1\nobj-m += thermal_interface.o\n" "$THM_INC" > "$w/Kbuild"
build_dir "thermal_interface"

for mod in soc_temp_lvts pmic_temp board_temp vtskin_temp thermal_trace backlight_cooling charger_cooling cpu_isolate_cooling wifi_cooling; do
  w="$BDIR/$mod"; rm -rf "$w"; mkdir -p "$w"
  ln -sf "$SRC/drivers/thermal/mediatek/${mod}.c" "$w/"
  for f in "$SRC/drivers/thermal/mediatek/"*.h; do
    [ -f "$f" ] && ln -sf "$f" "$w/"
  done
  printf "ccflags-y += -I\$(src) %s\nobj-m += %s.o\n" "$THM_INC" "$mod" > "$w/Kbuild"
  build_dir "$mod"
done

# --- 4E: system_heap ---
w="$BDIR/system_heap"; rm -rf "$w"; mkdir -p "$w"
for f in "$SRC/drivers/dma-buf/heaps/"*.c "$SRC/drivers/dma-buf/heaps/"*.h; do
  [ -f "$f" ] && ln -sf "$f" "$w/"
done
rm -f "$w/mtk_dmabuf_events.h"
sed "s|^#define TRACE_INCLUDE_PATH .*|#define TRACE_INCLUDE_PATH $w|" "$SRC/drivers/dma-buf/heaps/mtk_dmabuf_events.h" > "$w/mtk_dmabuf_events.h"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I$SRC/drivers/misc/mediatek/iommu -I$SRC/drivers/iommu/arm/arm-smmu-v3 -I$SRC/include/soc/mediatek -include $SRC/include/dt-bindings/memory/mtk-smi-larb-port.h -include $SRC/include/dt-bindings/memory/mtk-memory-port.h -include $SRC/include/soc/mediatek/smi.h -I$COMMON/drivers/dma-buf/heaps $COMMON_INC -Wno-macro-redefined -Wno-shift-count-overflow -DCONFIG_DEVICE_MODULES_DMABUF_HEAPS_SYSTEM=1 -DCONFIG_DEVICE_MODULES_DMABUF_HEAPS_DEFERRED_FREE=1 -DCONFIG_DEVICE_MODULES_DMABUF_HEAPS_PAGE_POOL=1 -DCONFIG_DEVICE_MODULES_MTK_SMI=1
obj-m += system_heap.o
system_heap-y := mtk_system_heap.o mtk_page_pool.o mtk_cache_pool.o mtk_dmabuf_monitor.o mtk-deferred-free-helper.o
KB
build_dir "system_heap"

echo ""
echo "=== BATCH 4 BUILD SUMMARY ==="
echo "  Groups/modules OK  : $BUILT_OK .ko"
echo "  Groups/modules FAIL: $BUILT_FAIL (${FAIL_LIST[*]:-none})"
echo "  Total .ko in $OUT  : $(find "$OUT" -maxdepth 1 -name '*.ko' | wc -l)"
if (( BUILT_FAIL != 0 )); then exit 1; fi
