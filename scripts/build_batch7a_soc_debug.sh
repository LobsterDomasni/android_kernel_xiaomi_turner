#!/usr/bin/env bash
set -euo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
source "$SCRIPT_DIR/env.sh"

DIST="$TURNER_ROOT/out/dist"
PREP="$TURNER_ROOT/out/kbuild_prep"
BDIR="$TURNER_ROOT/out/modules/batch7a_build"
OUT="$TURNER_ROOT/out/modules/batch7a"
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
  echo "ERROR: $PREP not prepared."
  exit 1
fi

mkdir -p "$BDIR" "$OUT"
rm -f "$OUT"/*.ko

# 1. External unported stock provider .ko for Batch 7A (2 providers)
DEPS=()
for name in cpufreq_sugov_ext mediatek-drm; do
  if [ -f "$AUDIT_VB/${name}.ko" ]; then
    DEPS+=("$AUDIT_VB/${name}.ko")
  elif [ -f "$AUDIT_VD/${name}.ko" ]; then
    DEPS+=("$AUDIT_VD/${name}.ko")
  else
    echo "WARN: stock dep ${name}.ko not found"
  fi
done
python3 "$SCRIPT_DIR/gen_stock_dep_symvers.py" --out "$STOCK_SYMVERS" "${DEPS[@]}"

# 2. Merge ported Module.symvers (Batches 1..6B; excluding all 8 STOCK_PREBUILT ref builds)
python3 "$SCRIPT_DIR/merge_symvers.py" \
  --ported-dirs \
    "$TURNER_ROOT/out/modules/batch1_build" \
    "$TURNER_ROOT/out/modules/batch3_build" \
    "$TURNER_ROOT/out/modules/batch4_build" \
    "$TURNER_ROOT/out/modules/batch5b_build" \
    "$TURNER_ROOT/out/modules/batch5a_build" \
    "$TURNER_ROOT/out/modules/batch5c_build" \
    "$TURNER_ROOT/out/modules/batch5d_build" \
    "$TURNER_ROOT/out/modules/batch5e_build" \
    "$TURNER_ROOT/out/modules/batch6a_build" \
    "$TURNER_ROOT/out/modules/batch6b_build" \
  --exclude-dirs \
    ufs-mediatek-mod-ise system_heap mtk-dvfsrc-devfreq \
    mdp_drv_mt6991 mtk-mml \
    cpufreq_sugov_ext scheduler mtk_fpsgo \
  --stock "$STOCK_SYMVERS" \
  --out "$EXTRA_SYMVERS"

cp -f "$DIST/kernel_aarch64_Module.symvers" "$PREP/Module.symvers"
ln -sf "$DIST/vmlinux" "$PREP/vmlinux"

fi

BUILT_OK=0
BUILT_FAIL=0
FAIL_LIST=()

build_dir() {
  local name="$1"
  local work="$BDIR/$name"
  shift
  local subdir=""
  if [ "${1:-}" = "--subdir" ]; then
    subdir="$2"
    shift 2
  fi
  local mpath="$work"
  [ -n "$subdir" ] && mpath="$work/$subdir"
  echo "=== [$name] ==="
  if [[ ${prepare_global17:-0} == 1 ]]; then
    record_global17 "$name" "$mpath" "$@"
    return
  fi
  if make -C "$PREP" M="$mpath" \
      ARCH=arm64 LLVM=1 LLVM_IAS=1 \
      DEVICE_MODULES_PATH="$SRC" \
      KBUILD_EXTRA_SYMBOLS="$EXTRA_SYMVERS" \
      "$@" \
      -j"${JOBS:-6}" modules > "$work/build.log" 2>&1; then
    before_group=$BUILT_OK
    for ko in "$mpath"/*.ko; do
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
    if [ -f "$mpath/Module.symvers" ] && [ -s "$mpath/Module.symvers" ]; then
      cat "$mpath/Module.symvers" >> "$EXTRA_SYMVERS"
    fi
  else
    echo "  [FAIL] $name"
    grep -E "error:|undefined|ERROR:" "$work/build.log" | head -n 18 | sed 's/^/    /' || tail -n 20 "$work/build.log" | sed 's/^/    /'
    BUILT_FAIL=$((BUILT_FAIL + 1))
    FAIL_LIST+=("$name")
  fi
}

COMMON_INC="-I$SRC/include -I$SRC/drivers/misc/mediatek/include -I$SRC/drivers/misc/mediatek/include/mt-plat -Wno-macro-redefined -Wno-unused-variable -Wno-unused-function -Wno-unused-but-set-variable -Wno-frame-address"
HDR_OVR="-I$SRC/include -include $SRC/include/linux/soc/mediatek/mtk_sip_svc.h"
AEE_ROOT="$SRC/drivers/misc/mediatek/aee"
SDA_ROOT="$SRC/drivers/misc/mediatek/sda"
PBM_ROOT="$SRC/drivers/misc/mediatek/pbm"
PT_ROOT="$SRC/drivers/misc/mediatek/power_throttling"
DEVAPC_ROOT="$SRC/drivers/soc/mediatek/devapc"
MMP_ROOT="$SRC/drivers/misc/mediatek/mmp"
CM_ROOT="$SRC/drivers/misc/mediatek/cm_mgr"

# --- Wave 1 (14 modules) ---

w="$BDIR/aee_aed"; rm -rf "$w"; mkdir -p "$w"
ln -sf "$AEE_ROOT/aed/"*.c "$AEE_ROOT/aed/"*.h "$w/" 2>/dev/null || true
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I$AEE_ROOT/mrdump -I$COMMON/kernel $COMMON_INC $HDR_OVR -DCONFIG_MTK_AEE_FEATURE=1 -DCONFIG_MTK_AEE_AED=1
obj-m += aee_aed.o
aee_aed-y := aed-main.o aed-debug.o aee-common.o slog.o
KB
build_dir "aee_aed"

w="$BDIR/mrdump"; rm -rf "$w"; mkdir -p "$w"
cp -rs "$AEE_ROOT/mrdump/." "$w/"
rm -f "$w/Makefile" "$w/Kconfig"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I$SRC/drivers/misc/mediatek/mtprof -I$COMMON/kernel -I$COMMON/drivers/android -DTEXT_OFFSET=0x0 $COMMON_INC -DCONFIG_MTK_AEE_FEATURE=1 -DCONFIG_MTK_AEE_AED=1 -DCONFIG_MTK_AEE_IPANIC=1
KASAN_SANITIZE := n
obj-m += mrdump.o
mrdump-y := mboot_params.o mrdump_control.o mrdump_mini.o mrdump_panic.o mrdump_helper.o mrdump_arm64.o
KB
build_dir "mrdump"

for mod in irq-dbg dbgtop-drm systracker; do
  w="$BDIR/$mod"; rm -rf "$w"; mkdir -p "$w"
  ln -sf "$SDA_ROOT/${mod}.c" "$w/"
  ln -sf "$SDA_ROOT/"*.h "$w/" 2>/dev/null || true
  cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I$SDA_ROOT/include -I$AEE_ROOT/aed -I$COMMON/kernel $COMMON_INC $HDR_OVR -DCONFIG_MTK_AEE_FEATURE=1 -DCONFIG_MTK_IRQ_DBG=1
obj-m += ${mod}.o
KB
  build_dir "$mod"
done

w="$BDIR/cpudvfs"; rm -rf "$w"; mkdir -p "$w"
ln -sf "$SRC/drivers/misc/mediatek/cpufreq_lite/"*.c "$w/"
ln -sf "$SRC/drivers/misc/mediatek/cpufreq_lite/"*.h "$w/" 2>/dev/null || true
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I$SRC/drivers/misc/mediatek/sched $COMMON_INC
obj-m += cpudvfs.o
cpudvfs-y := cpufreq-dbg-lite.o
KB
build_dir "cpudvfs"

w="$BDIR/mtk_cm_ipi"; rm -rf "$w"; mkdir -p "$w"
ln -sf "$CM_ROOT/mtk_cm_ipi.c" "$CM_ROOT/"*.h "$w/"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I$SRC/drivers/misc/mediatek/tinysys_scmi $COMMON_INC
obj-m += mtk_cm_ipi.o
KB
build_dir "mtk_cm_ipi"

w="$BDIR/mtk_sync"; rm -rf "$w"; mkdir -p "$w"
ln -sf "$SRC/drivers/gpu/drm/mediatek/mediatek_v2/mtk_sync.c" "$SRC/drivers/gpu/drm/mediatek/mediatek_v2/mtk_sync.h" "$w/"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) $COMMON_INC
obj-m += mtk_sync.o
KB
build_dir "mtk_sync"

w="$BDIR/mtk_ghpm"; rm -rf "$w"; mkdir -p "$w"
ln -sf "$SRC/drivers/gpu/mediatek/gpueb/ghpm.c" "$w/"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I$SRC/drivers/gpu/mediatek/gpueb/include $COMMON_INC
obj-m += mtk_ghpm.o
mtk_ghpm-y := ghpm.o
KB
build_dir "mtk_ghpm"

w="$BDIR/i2c-mt65xx"; rm -rf "$w"; mkdir -p "$w"
ln -sf "$SRC/drivers/i2c/busses/i2c-mt65xx.c" "$w/"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) $COMMON_INC
obj-m += i2c-mt65xx.o
KB
build_dir "i2c-mt65xx"

for mod in mtk_bp_thl mtk_battery_oc_throttling mtk_dynamic_loading_throttling pmic_lbat_service; do
  w="$BDIR/$mod"; rm -rf "$w"; mkdir -p "$w"
  ln -sf "$PT_ROOT/"*.c "$PT_ROOT/"*.h "$w/"
  cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I$PT_ROOT -I$SRC/drivers/gpu/mediatek/gpufreq $COMMON_INC -include $SRC/include/linux/mfd/mt6357/registers.h -include $SRC/include/linux/mfd/mt6358/registers.h -include $SRC/include/linux/mfd/mt6359p/registers.h -include $SRC/include/linux/mfd/mt6359p/core.h -include $SRC/include/linux/mfd/mt6397/core.h -DCONFIG_MTK_BATTERY_PERCENT_THROTTLING=1 -DCONFIG_MTK_BATTERY_OC_POWER_THROTTLING=1 -DCONFIG_MTK_DYNAMIC_LOADING_POWER_THROTTLING=1 -DCONFIG_PMIC_LBAT_SERVICE=1
obj-m += ${mod}.o
KB
  build_dir "$mod"
done

# --- Wave 2 (6 modules) ---

w="$BDIR/aee_hangdet"; rm -rf "$w"; mkdir -p "$w"
ln -sf "$AEE_ROOT/hangdet/"*.c "$AEE_ROOT/hangdet/"*.h "$w/" 2>/dev/null || true
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I$AEE_ROOT/mrdump -I$COMMON/kernel $COMMON_INC $HDR_OVR -DCONFIG_MTK_AEE_FEATURE=1 -DCONFIG_MTK_AEE_IPANIC=1 -DCONFIG_MTK_AEE_HANGDET=1 -DCONFIG_MTK_HANG_DETECT_DB=1
obj-m += aee_hangdet.o
aee_hangdet-y := hangdet.o sched_debug.o timer_list_debug.o
KB
build_dir "aee_hangdet"

w="$BDIR/aee_rs"; rm -rf "$w"; mkdir -p "$w"
ln -sf "$AEE_ROOT/aed/aee_rs.c" "$AEE_ROOT/aed/"*.h "$w/" 2>/dev/null || true
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I$COMMON/kernel $COMMON_INC -DCONFIG_MTK_AEE_FEATURE=1 -DCONFIG_MTK_AEE_AED=1 -I$SRC/drivers/gpu/drm/mediatek/mediatek_v2 -DCONFIG_DEVICE_MODULES_DRM_MEDIATEK=1
obj-m += aee_rs.o
KB
build_dir "aee_rs"

w="$BDIR/device-apc-common"; rm -rf "$w"; mkdir -p "$w"
ln -sf "$DEVAPC_ROOT/"*.c "$DEVAPC_ROOT/"*.h "$w/"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I$AEE_ROOT/aed $COMMON_INC $HDR_OVR -DCONFIG_MTK_AEE_FEATURE=1 -DCONFIG_DEVAPC_ARCH_MULTI=1 -DCONFIG_MTK_AEE_AED=1
obj-m += device-apc-common.o
device-apc-common-y := devapc-mtk-multi-ao.o
KB
build_dir "device-apc-common"

w="$BDIR/mmprofile"; rm -rf "$w"; mkdir -p "$w"
ln -sf "$MMP_ROOT/src/"*.c "$MMP_ROOT/"*.h "$w/" 2>/dev/null || true
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I$MMP_ROOT $COMMON_INC -DCONFIG_MMPROFILE=1 -DCONFIG_MTK_AEE_FEATURE=1 -DCONFIG_MTK_AEE_AED=1 -DCONFIG_MTK_MMPROFILE_DEBUG=1
obj-m += mmprofile.o
KB
build_dir "mmprofile"

w="$BDIR/mtk_pbm"; rm -rf "$w"; mkdir -p "$w"
ln -sf "$PBM_ROOT/"*.c "$PBM_ROOT/"*.h "$w/"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I$PBM_ROOT -I$SRC/drivers/gpu/mediatek/gpufreq -I$SRC/drivers/gpu/mediatek/gpueb -I$SRC/drivers/misc/mediatek/cg_ppt -I$SRC/drivers/misc/mediatek/mdpm -I$PT_ROOT $COMMON_INC -DCONFIG_MTK_PBM=1 -DCONFIG_MTK_DYNAMIC_LOADING_POWER_THROTTLING=1 -DCONFIG_MTK_MDPM=1
obj-m += mtk_pbm.o
KB
build_dir "mtk_pbm"

w="$BDIR/mtk_low_battery_throttling"; rm -rf "$w"; mkdir -p "$w"
ln -sf "$PT_ROOT/"*.c "$PT_ROOT/"*.h "$w/"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I$PT_ROOT -I$SRC/drivers/gpu/mediatek/gpufreq $COMMON_INC -include $SRC/include/linux/mfd/mt6357/registers.h -include $SRC/include/linux/mfd/mt6358/registers.h -include $SRC/include/linux/mfd/mt6359p/registers.h -include $SRC/include/linux/mfd/mt6359p/core.h -include $SRC/include/linux/mfd/mt6397/core.h -DCONFIG_MTK_LOW_BATTERY_POWER_THROTTLING=1 -DCONFIG_PMIC_LBAT_SERVICE=1
obj-m += mtk_low_battery_throttling.o
KB
build_dir "mtk_low_battery_throttling"

# --- Wave 3 (1 module) ---

w="$BDIR/device-apc-mt6991"; rm -rf "$w"; mkdir -p "$w"
ln -sf "$DEVAPC_ROOT/"*.c "$DEVAPC_ROOT/"*.h "$w/"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) $COMMON_INC -DCONFIG_DEVAPC_ARCH_MULTI=1 -DCONFIG_DEVAPC_MT6991=1
obj-m += device-apc-mt6991.o
device-apc-mt6991-y := devapc-mt6991.o
KB
build_dir "device-apc-mt6991"

echo ""
echo "=== BATCH 7A (SoC/Debug) BUILD SUMMARY ==="
echo "  Modules OK  : $BUILT_OK .ko"
echo "  Groups FAIL : $BUILT_FAIL (${FAIL_LIST[*]:-none})"
echo "  Total .ko in $OUT : $(find "$OUT" -maxdepth 1 -name '*.ko' | wc -l)"
if (( BUILT_FAIL != 0 )); then exit 1; fi
