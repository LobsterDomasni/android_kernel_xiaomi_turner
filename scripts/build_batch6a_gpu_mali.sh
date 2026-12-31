#!/usr/bin/env bash
set -euo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
source "$SCRIPT_DIR/env.sh"

DIST="$TURNER_ROOT/out/dist"
PREP="$TURNER_ROOT/out/kbuild_prep"
BDIR="$TURNER_ROOT/out/modules/batch6a_build"
OUT="$TURNER_ROOT/out/modules/batch6a"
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

# 1. External unported stock provider .ko for Batch 6A (11 providers)
DEPS=()
for name in \
  aee_aed device-apc-common irq-dbg mediatek-drm met mrdump \
  mtk_ghpm mtk_pbm mtk_sec_heap system_heap tmem_ffa; do
  if [ -f "$AUDIT_VB/${name}.ko" ]; then
    DEPS+=("$AUDIT_VB/${name}.ko")
  elif [ -f "$AUDIT_VD/${name}.ko" ]; then
    DEPS+=("$AUDIT_VD/${name}.ko")
  else
    echo "WARN: stock dep ${name}.ko not found"
  fi
done
python3 "$SCRIPT_DIR/gen_stock_dep_symvers.py" --out "$STOCK_SYMVERS" "${DEPS[@]}"

# 2. Merge ported Module.symvers (Batches 1..5E; excluding all 8 STOCK_PREBUILT ref builds)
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

COMMON_INC="-I$SRC/include -I$SRC/drivers/misc/mediatek/include -I$SRC/drivers/misc/mediatek/include/mt-plat -Wno-macro-redefined"
HDR_OVR="-include $SRC/include/soc/mediatek/smi.h -include $SRC/include/linux/soc/mediatek/mtk_sip_svc.h"
GPU_ROOT="$SRC/drivers/gpu/mediatek"
MALI_ROOT="$GPU_ROOT/gpu_mali/mali_avalon/mali-r49p1"

# --- Wave 1: mtk_gpu_hal, mtk_gpueb, mali_mgm_mt6991_r49 ---

w="$BDIR/mtk_gpu_hal"; rm -rf "$w"; mkdir -p "$w"
ln -sf "$GPU_ROOT/hal/"*.c "$w/"
ln -sf "$GPU_ROOT/hal/"*.h "$w/" 2>/dev/null || true
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I$GPU_ROOT/ged/include -I$GPU_ROOT -I$GPU_ROOT/gpufreq $COMMON_INC -DCONFIG_MTK_GPU_SUPPORT=1 -DCONFIG_MTK_GPUFREQ_V2=1
obj-m += mtk_gpu_hal.o
mtk_gpu_hal-y := mtk_gpu_utility.o
KB
build_dir "mtk_gpu_hal"

w="$BDIR/mtk_gpueb"; rm -rf "$w"; mkdir -p "$w"
cp -rs "$GPU_ROOT/gpueb/." "$w/"
rm -f "$w/Makefile" "$w/Kconfig"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I$GPU_ROOT/gpueb/include -Wno-unused-but-set-variable $HDR_OVR $COMMON_INC -DCONFIG_DEVICE_MODULES_MTK_SMI=1 -DCONFIG_MTK_TINYSYS_GPUEB_SUPPORT=1 -DCONFIG_MTK_GHPM_SUPPORT=1
obj-m += mtk_gpueb.o
mtk_gpueb-y := gpueb.o gpueb_ipi.o gpueb_logger.o gpueb_plat_service.o gpueb_reserved_mem.o gpueb_gpumpu.o gpueb_hwvoter_dbg.o gpueb_debug.o gpueb_timesync.o ghpm_wrapper.o ghpm_debug.o
KB
build_dir "mtk_gpueb"

w="$BDIR/mali_mgm_mt6991_r49"; rm -rf "$w"; mkdir -p "$w"
cp -rs "$MALI_ROOT/." "$w/"
build_dir "mali_mgm_mt6991_r49" --subdir "drivers/base/arm/memory_group_manager" \
  MTK_PLATFORM_VERSION=mt6991 CONFIG_MALI_MEMORY_GROUP_MANAGER=y

# --- Wave 2: mtk_gpufreq_wrapper, met_gpu_api, met_gpu_adv_api, met_gpueb_api ---

w="$BDIR/mtk_gpufreq_wrapper"; rm -rf "$w"; mkdir -p "$w"
ln -sf "$GPU_ROOT/gpufreq/v2/"*.c "$w/"
ln -sf "$GPU_ROOT/gpufreq/v2/"*.h "$w/" 2>/dev/null || true
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I$GPU_ROOT/gpufreq/v2/include -I$GPU_ROOT/ged/include -I$GPU_ROOT/gpueb/include -I$GPU_ROOT/mt-plat -I$GPU_ROOT/gpufreq
ccflags-y += -I$SRC/drivers/clk/mediatek -I$SRC/drivers/misc/mediatek/power_throttling -I$SRC/drivers/misc/mediatek/pbm -I$SRC/drivers/misc/mediatek/aee/aed
ccflags-y += -Wno-unused-variable -Wno-unused-function -Wno-unused-but-set-variable $HDR_OVR $COMMON_INC
ccflags-y += -DCONFIG_DEVICE_MODULES_MTK_SMI=1 -DCONFIG_MTK_GPU_SUPPORT=1 -DCONFIG_MTK_GPUFREQ_V2=1 -DCONFIG_MTK_GPU_MT6991_SUPPORT=1 -DCONFIG_MTK_AEE_FEATURE=1
obj-m += mtk_gpufreq_wrapper.o
mtk_gpufreq_wrapper-y := gpufreq_v2.o gpufreq_history.o gpufreq_debug.o
KB
build_dir "mtk_gpufreq_wrapper"

MET_DIR="$SRC/drivers/misc/mediatek/met_drv_v3"
w="$BDIR/met_gpu_api"; rm -rf "$w"; mkdir -p "$w"
ln -sf "$MET_DIR/met_api/met_gpu_api/met_gpu_api.c" "$w/"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I$MET_DIR/common -I$MET_DIR/met_api -I$GPU_ROOT/mt-plat -I$GPU_ROOT/hal -DMET_GPU -DMET_GPU_LOAD_MONITOR -DMET_GPU_DVFS_MONITOR $COMMON_INC
obj-m += met_gpu_api.o
KB
build_dir "met_gpu_api"

w="$BDIR/met_gpu_adv_api"; rm -rf "$w"; mkdir -p "$w"
ln -sf "$MET_DIR/met_api/met_gpu_adv_api/met_gpu_adv_api.c" "$w/"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I$MET_DIR/common -I$MET_DIR/met_api -I$GPU_ROOT/mt-plat -I$GPU_ROOT/hal -DMET_GPU -DMET_GPU_PMU_MONITOR $COMMON_INC
obj-m += met_gpu_adv_api.o
KB
build_dir "met_gpu_adv_api"

w="$BDIR/met_gpueb_api"; rm -rf "$w"; mkdir -p "$w"
ln -sf "$MET_DIR/met_api/met_gpueb_api/met_gpueb_api.c" "$w/"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I$MET_DIR/common -I$MET_DIR/met_api -I$GPU_ROOT/gpueb/include -DMET_GPUEB $COMMON_INC
obj-m += met_gpueb_api.o
KB
build_dir "met_gpueb_api"

# --- Wave 3: ged, mtk_gpufreq_mt6991, mali_prot_alloc_mt6991_r49 ---

w="$BDIR/ged"; rm -rf "$w"; mkdir -p "$w"
cp -rs "$GPU_ROOT/ged/." "$w/"
rm -f "$w/Makefile" "$w/Kconfig"
cat > "$w/Kbuild" <<KB
ccflags-y += -Wno-unused-variable -Wno-unused-function
ccflags-y += -DMTK_GPUFREQ_V2 -DMTK_GED_KPI -DMET_USER_EVENT_SUPPORT -DMTK_GPU_DVFS -DGED_DVFS_DEBUG_BUF -DMTK_GPU_BM_2
ccflags-y += -DCONFIG_MTK_GPU_FW_IDLE -DCONFIG_MTK_GPU_APO_SUPPORT -DCONFIG_MTK_GPU_POWER_ON_OFF_TEST -DMTK_GPU_SLC_POLICY
ccflags-y += -DMTK_GPU_EB_SUPPORT -DENABLE_COMMON_DVFS -DENABLE_TIMER_BACKUP -DGED_DCS_POLICY -DGED_DEBUG_FS
ccflags-y += -DCONFIG_DEVICE_MODULES_MTK_SMI=1 -DCONFIG_MTK_GPU_SUPPORT=1 -DCONFIG_MTK_GPUFREQ_V2=1 -DCONFIG_MTK_GPU_COMMON_DVFS_SUPPORT=1 -DCONFIG_DEBUG_FS=1 -DCONFIG_SYNC_FILE=1
ccflags-y += -I\$(src) -I$GPU_ROOT/ged/include -I$GPU_ROOT/hal -I$GPU_ROOT -I$GPU_ROOT/gpufreq -I$GPU_ROOT/gpufreq/v1/include -I$GPU_ROOT/gpufreq/v2/include -I$GPU_ROOT/gpufreq/v2_legacy/include
ccflags-y += -I$GPU_ROOT/gpueb/include -I$GPU_ROOT/gpueb -I$GPU_ROOT/gpu_bm
ccflags-y += -I$SRC/drivers/misc/mediatek/performance/fpsgo_v3 -I$SRC/drivers/gpu/drm/mediatek/mediatek_v2 -I$SRC/drivers/dma-buf/heaps -I$SRC/drivers/thermal/mediatek -I$SRC/drivers/misc/mediatek/qos
ccflags-y += $HDR_OVR $COMMON_INC
obj-m += ged.o
ged-y := src/ged_debugFS.o src/ged_gpufreq_v2.o src/ged_dcs.o \\
  src/ged.o src/ged_base.o src/ged_main.o src/ged_sysfs.o src/ged_hal.o src/ged_log.o \\
  src/ged_bridge.o src/ged_monitor_3D_fence.o src/ged_notify_sw_vsync.o src/ged_hashtable.o \\
  src/ged_thread.o src/ged_ge.o src/ged_dvfs.o src/ged_gpu_tuner.o src/ged_kpi.o \\
  src/ged_eb.o src/ged_gpu_bm.o src/ged_gpu_slc.o src/ged_mali_event.o src/ged_sync.o
KB
build_dir "ged"

w="$BDIR/mtk_gpufreq_mt6991"; rm -rf "$w"; mkdir -p "$w"
ln -sf "$GPU_ROOT/gpufreq/v2/"*.c "$w/"
ln -sf "$GPU_ROOT/gpufreq/v2/"*.h "$w/" 2>/dev/null || true
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I$GPU_ROOT/gpufreq/v2/include -I$GPU_ROOT/ged/include -I$GPU_ROOT/gpueb/include -I$GPU_ROOT/mt-plat -I$GPU_ROOT/gpufreq
ccflags-y += -I$SRC/drivers/clk/mediatek -I$SRC/drivers/misc/mediatek/power_throttling -I$SRC/drivers/misc/mediatek/pbm -I$SRC/drivers/misc/mediatek/aee/aed
ccflags-y += -Wno-unused-variable -Wno-unused-function -Wno-unused-but-set-variable $HDR_OVR $COMMON_INC
ccflags-y += -DCONFIG_DEVICE_MODULES_MTK_SMI=1 -DCONFIG_MTK_GPU_SUPPORT=1 -DCONFIG_MTK_GPUFREQ_V2=1 -DCONFIG_MTK_GPU_MT6991_SUPPORT=1 -DCONFIG_MTK_AEE_FEATURE=1
obj-m += mtk_gpufreq_mt6991.o
mtk_gpufreq_mt6991-y := gpufreq_history_mt6991.o gpuppm.o gpufreq_mt6991.o
KB
build_dir "mtk_gpufreq_mt6991"

w="$BDIR/mali_prot_alloc_mt6991_r49"; rm -rf "$w"; mkdir -p "$w"
cp -rs "$MALI_ROOT/." "$w/"
build_dir "mali_prot_alloc_mt6991_r49" --subdir "drivers/base/arm/protected_memory_allocator" \
  MTK_PLATFORM_VERSION=mt6991 CONFIG_MALI_PROTECTED_MEMORY_ALLOCATOR=y

# --- Wave 4: mtk_gpu_pdma_mt6991 ---

w="$BDIR/mtk_gpu_pdma_mt6991"; rm -rf "$w"; mkdir -p "$w"
cp -rs "$GPU_ROOT/gpu_pdma/." "$w/"
rm -f "$w/Makefile" "$w/Kconfig"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I$GPU_ROOT/gpu_pdma/include -I$GPU_ROOT/ged/include -I$GPU_ROOT/gpueb/include -I$GPU_ROOT/gpufreq $COMMON_INC -DCONFIG_MTK_GPU_MT6991_SUPPORT=1 -DCONFIG_MTK_GPUFREQ_V2=1
obj-m += mtk_gpu_pdma_mt6991.o
mtk_gpu_pdma_mt6991-y := gpu_pdma_mt6991.o
KB
build_dir "mtk_gpu_pdma_mt6991"

# --- Wave 5: mali_kbase_mt6991_r49 ---

w="$BDIR/mali_kbase_mt6991_r49"; rm -rf "$w"; mkdir -p "$w"
cp -rs "$MALI_ROOT/." "$w/"
build_dir "mali_kbase_mt6991_r49" --subdir "drivers/gpu/arm/midgard" \
  BUILD_RULE=OOT MTK_PLATFORM_VERSION=mt6991 CONFIG_MALI_MIDGARD=m \
  CONFIG_MTK_GPU_SUPPORT=m CONFIG_MTK_GPUFREQ_V2=y CONFIG_MTK_GPU_COMMON_DVFS_SUPPORT=y \
  CONFIG_MTK_TINYSYS_SSPM_SUPPORT=y CONFIG_MTK_GPU_SWPM_SUPPORT=y \
  CONFIG_MALI_MTK_MBRAIN_SUPPORT=y \
  KCFLAGS="-Wno-macro-redefined $HDR_OVR -DCONFIG_DEVICE_MODULES_MTK_SMI=1 -DCONFIG_MTK_GPUFREQ_V2=1 -I$SRC/include -I$SRC/drivers/misc/mediatek/include -I$SRC/drivers/misc/mediatek/include/mt-plat"

echo ""
echo "=== BATCH 6A (GPU Mali) BUILD SUMMARY ==="
echo "  Modules OK  : $BUILT_OK .ko"
echo "  Groups FAIL : $BUILT_FAIL (${FAIL_LIST[*]:-none})"
echo "  Total .ko in $OUT : $(find "$OUT" -maxdepth 1 -name '*.ko' | wc -l)"
if (( BUILT_FAIL != 0 )); then exit 1; fi
