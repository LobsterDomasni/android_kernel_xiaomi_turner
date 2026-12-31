#!/usr/bin/env bash
set -euo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
source "$SCRIPT_DIR/env.sh"

DIST="$TURNER_ROOT/out/dist"
PREP="$TURNER_ROOT/out/kbuild_prep"
BDIR="$TURNER_ROOT/out/modules/batch5b_build"
OUT="$TURNER_ROOT/out/modules/batch5b"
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

# 1. Generate stock_deps.symvers ONLY for unported external dependencies (thermal_interface comes from Batch 4!)
DEPS=()
for name in aee_aed ged mediatek-drm met mtk-afe-external mtk-mbox mtk-mmdvfs-debug mtk-mml mtk_gpu_hal mtk_gpufreq_wrapper mtk_tinysys_ipi mtk-scpsys sspm_v3 system_heap tinysys-scmi; do
  if [ -f "$AUDIT_VB/${name}.ko" ]; then
    DEPS+=("$AUDIT_VB/${name}.ko")
  elif [ -f "$AUDIT_VD/${name}.ko" ]; then
    DEPS+=("$AUDIT_VD/${name}.ko")
  elif [ -f "$TURNER_AUDIT/dlkm/vendor_dlkm_a/lib/modules/${name}.ko" ]; then
    DEPS+=("$TURNER_AUDIT/dlkm/vendor_dlkm_a/lib/modules/${name}.ko")
  else
    found=$(find "$TURNER_AUDIT" -name "${name}.ko" -o -name "${name//-/_}.ko" -o -name "${name//_/-}.ko" 2>/dev/null | LC_ALL=C sort | sed -n 1p || true)
    [ -n "$found" ] && DEPS+=("$found") || echo "WARN: stock dep ${name}.ko not found"
  fi
done
python3 "$SCRIPT_DIR/gen_stock_dep_symvers.py" --out "$STOCK_SYMVERS" "${DEPS[@]}"

# 2. Merge ported Module.symvers (Batches 1, 3, 4; excluding STOCK_PREBUILT ufs-mediatek-mod-ise & system_heap) with priority over stock_deps.symvers
python3 "$SCRIPT_DIR/merge_symvers.py" \
  --ported-dirs "$TURNER_ROOT/out/modules/batch1_build" "$TURNER_ROOT/out/modules/batch3_build" "$TURNER_ROOT/out/modules/batch4_build" \
  --exclude-dirs ufs-mediatek-mod-ise system_heap \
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
    grep -E "error:|undefined|ERROR:" "$work/build.log" | head -n 15 | sed 's/^/    /' || tail -n 20 "$work/build.log" | sed 's/^/    /'
    BUILT_FAIL=$((BUILT_FAIL + 1))
    FAIL_LIST+=("$name")
  fi
}

COMMON_INC="-I$SRC/include -I$SRC/drivers/misc/mediatek/include -I$SRC/drivers/misc/mediatek/include/mt-plat"

# --- Stage 1: Base providers (emi, mtk_dramc, mtk-dvfsrc, mcupm, mtk_slbc, slbc_trace, mtk-swpm-perf-arm-pmu) ---
# EMI (emi, emi-mpu, emi-slb, emi-fake-eng) & DRAMC
w="$BDIR/emi"; rm -rf "$w"; mkdir -p "$w"
for f in emi-cen.c emi-isu.c emi-dbg.c emi-mpu.c emi-slb.c emi-fake-eng.c dramc.c dramc_bin.c; do
  ln -sf "$SRC/drivers/memory/mediatek/$f" "$w/"
done
for f in "$SRC/drivers/memory/mediatek/"*.h; do
  [ -f "$f" ] && ln -sf "$f" "$w/"
done
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) $COMMON_INC -include $SRC/include/linux/soc/mediatek/mtk_sip_svc.h -DCONFIG_MTK_AEE_FEATURE=1 -DCONFIG_MTK_EMI=1 -DCONFIG_MTK_DRAMC=1 -DCONFIG_MTK_AEE_AED=1
obj-m += emi.o emi-mpu.o emi-slb.o emi-fake-eng.o mtk_dramc.o
emi-y := emi-cen.o emi-isu.o emi-dbg.o
mtk_dramc-y := dramc.o dramc_bin.o
KB
build_dir "emi"

# mtk-dvfsrc
w="$BDIR/mtk-dvfsrc"; rm -rf "$w"; mkdir -p "$w"
ln -sf "$SRC/drivers/soc/mediatek/mtk-dvfsrc.c" "$w/"
ln -sf "$SRC/drivers/soc/mediatek/mtk-dvfsrc-start.c" "$w/"
for f in "$SRC/drivers/soc/mediatek/"*.h; do
  [ -f "$f" ] && ln -sf "$f" "$w/"
done
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I$COMMON/drivers/soc/mediatek $COMMON_INC -include $SRC/include/linux/soc/mediatek/mtk_sip_svc.h -DCONFIG_MTK_DVFSRC=1
obj-m += mtk-dvfsrc.o mtk-dvfsrc-start.o
KB
build_dir "mtk-dvfsrc"

# mcupm
w="$BDIR/mcupm"; rm -rf "$w"; mkdir -p "$w"
ln -sf "$SRC/drivers/misc/mediatek/mcupm/v1/mcupm_driver.c" "$w/"
cat > "$w/Kbuild" <<KB
ccflags-y += -I$SRC/drivers/misc/mediatek/mcupm/include/v1 -I$SRC/drivers/misc/mediatek/mcupm/include -I$SRC/include/linux/soc/mediatek $COMMON_INC -DCONFIG_MTK_TINYSYS_MCUPM_SUPPORT=1
obj-m += mcupm.o
mcupm-y := mcupm_driver.o
KB
build_dir "mcupm"

# mtk_slbc & slbc_trace
w="$BDIR/mtk_slbc"; rm -rf "$w"; mkdir -p "$w"
for f in slbc.c slbc_trace.c; do
  ln -sf "$SRC/drivers/misc/mediatek/slbc/$f" "$w/"
done
for f in "$SRC/drivers/misc/mediatek/slbc/"*.h; do
  [ -f "$f" ] && ln -sf "$f" "$w/"
done
# Fix TRACE_INCLUDE_PATH if needed
if [ -f "$w/slbc_events.h" ]; then
  rm -f "$w/slbc_events.h"
  sed "s|^#define TRACE_INCLUDE_PATH .*|#define TRACE_INCLUDE_PATH $w|" "$SRC/drivers/misc/mediatek/slbc/slbc_events.h" > "$w/slbc_events.h"
fi
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I$SRC/drivers/misc/mediatek/sspm -I$SRC/drivers/misc/mediatek/sspm/v3 -I$SRC/drivers/misc/mediatek/tinysys_scmi -I$SRC/drivers/dma-buf/heaps $COMMON_INC -DCONFIG_MTK_SLBC=1 -DCONFIG_MTK_SLBC_TRACE=1
obj-m += mtk_slbc.o slbc_trace.o
mtk_slbc-y := slbc.o
KB
build_dir "mtk_slbc"

# mtk-swpm-perf-arm-pmu
w="$BDIR/mtk-swpm-perf-arm-pmu"; rm -rf "$w"; mkdir -p "$w"
ln -sf "$SRC/drivers/misc/mediatek/swpm/swpm_perf_arm_pmu.c" "$w/"
cat > "$w/Kbuild" <<KB
ccflags-y += -I$SRC/drivers/misc/mediatek/swpm/inc $COMMON_INC -DMTK_SWPM_KERNEL_MODULE
obj-m += mtk-swpm-perf-arm-pmu.o
mtk-swpm-perf-arm-pmu-y := swpm_perf_arm_pmu.o
KB
build_dir "mtk-swpm-perf-arm-pmu"

# --- Stage 2: DVFSRC dependents, QoS, SLBC IPI/MT6991 ---
# mtk-dvfsrc-devfreq
w="$BDIR/mtk-dvfsrc-devfreq"; rm -rf "$w"; mkdir -p "$w"
ln -sf "$SRC/drivers/devfreq/mtk-dvfsrc-devfreq.c" "$w/"
cat > "$w/Kbuild" <<KB
ccflags-y += -I$COMMON/drivers/devfreq $COMMON_INC -include $SRC/include/linux/soc/mediatek/mtk_sip_svc.h -DCONFIG_MTK_DVFSRC_DEVFREQ=1
obj-m += mtk-dvfsrc-devfreq.o
KB
build_dir "mtk-dvfsrc-devfreq"

# mtk-dvfsrc-regulator
w="$BDIR/mtk-dvfsrc-regulator"; rm -rf "$w"; mkdir -p "$w"
ln -sf "$SRC/drivers/regulator/mtk-dvfsrc-regulator.c" "$w/"
for f in "$SRC/drivers/regulator/"*.h; do
  [ -f "$f" ] && ln -sf "$f" "$w/"
done
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I$COMMON/drivers/regulator $COMMON_INC -DCONFIG_DEVICE_MODULES_REGULATOR_MTK_DVFSRC=1 -DCONFIG_MTK_DVFSRC=1
obj-m += mtk-dvfsrc-regulator.o
KB
build_dir "mtk-dvfsrc-regulator"

# mtk-dvfsrc-helper
w="$BDIR/mtk-dvfsrc-helper"; rm -rf "$w"; mkdir -p "$w"
for f in dvfsrc-helper.c dvfsrc-debug-v3.c dvfsrc-sysfs.c dvfsrc-debug-v2.c dvfsrc-met.c dvfsrc-met-v6873.c dvfsrc-met-v6983.c dvfsrc-mb.c dvfsrc-debugfs.c; do
  ln -sf "$SRC/drivers/misc/mediatek/dvfsrc/$f" "$w/"
done
for f in "$SRC/drivers/misc/mediatek/dvfsrc/"*.h; do
  [ -f "$f" ] && ln -sf "$f" "$w/"
done
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I$SRC/drivers/misc/mediatek/sspm -I$SRC/drivers/misc/mediatek/sspm/v3 -I$SRC/drivers/misc/mediatek/mmdvfs $COMMON_INC -include $SRC/include/linux/soc/mediatek/mtk_sip_svc.h -DCONFIG_MTK_AEE_FEATURE=1 -DCONFIG_MTK_DVFSRC=1 -DCONFIG_MTK_DVFSRC_HELPER=1 -DCONFIG_MTK_DVFSRC_MET=1 -DCONFIG_MTK_DVFSRC_MET_MT6873=1 -DCONFIG_MTK_DVFSRC_MB=1 -DCONFIG_MTK_DVFSRC_DEBUGFS=1 -DCONFIG_MTK_DRAMC=1 -DCONFIG_MTK_AEE_AED=1 -DCONFIG_MTK_MMDVFS=1
obj-m += mtk-dvfsrc-helper.o
mtk-dvfsrc-helper-y := dvfsrc-helper.o dvfsrc-debug-v3.o dvfsrc-sysfs.o dvfsrc-debug-v2.o dvfsrc-met.o dvfsrc-met-v6873.o dvfsrc-met-v6983.o dvfsrc-mb.o dvfsrc-debugfs.o
KB
build_dir "mtk-dvfsrc-helper"

# mtk-emi (interconnect)
w="$BDIR/mtk-emi"; rm -rf "$w"; mkdir -p "$w"
ln -sf "$SRC/drivers/interconnect/mediatek/mtk-emi.c" "$w/"
ln -sf "$SRC/drivers/interconnect/mediatek/mtk-emi.h" "$w/"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I$COMMON/drivers/interconnect -I$SRC/drivers/misc/mediatek/mtk-interconnect $COMMON_INC -DCONFIG_INTERCONNECT_MTK_EMI=1 -DCONFIG_MTK_DVFSRC=1
obj-m += mtk-emi.o
KB
build_dir "mtk-emi"

# mtk_qos
w="$BDIR/mtk_qos"; rm -rf "$w"; mkdir -p "$w"
for f in mtk_qos_common.c mtk_qos_bound.c mtk_qos_sysfs.c mtk_qos_share.c qos-v6873.c mtk_qos_scmi.c; do
  ln -sf "$SRC/drivers/misc/mediatek/qos/$f" "$w/"
done
for f in "$SRC/drivers/misc/mediatek/qos/"*.h; do
  [ -f "$f" ] && ln -sf "$f" "$w/"
done
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I$SRC/drivers/misc/mediatek/sspm/v3 -I$SRC/drivers/misc/mediatek/tinysys_scmi $COMMON_INC -DMTK_SCMI -DCONFIG_MTK_QOS_FRAMEWORK=1 -DCONFIG_MTK_TINYSYS_SSPM_SUPPORT=1 -DCONFIG_MTK_TINYSYS_SSPM_V3=1 -include $SRC/drivers/misc/mediatek/sspm/v3/sspm_reservedmem.h
obj-m += mtk_qos.o
mtk_qos-y := mtk_qos_common.o mtk_qos_bound.o mtk_qos_sysfs.o mtk_qos_share.o qos-v6873.o mtk_qos_scmi.o
KB
build_dir "mtk_qos"

# mtk_gpu_qos
w="$BDIR/mtk_gpu_qos"; rm -rf "$w"; mkdir -p "$w"
ln -sf "$SRC/drivers/gpu/mediatek/gpu_bm/gpu_bm.c" "$w/"
for f in "$SRC/drivers/gpu/mediatek/gpu_bm/"*.h; do
  [ -f "$f" ] && ln -sf "$f" "$w/"
done
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I$SRC/drivers/misc/mediatek/sspm/v3 -I$SRC/drivers/misc/mediatek/qos -I$SRC/drivers/gpu/mediatek/gpufreq -I$SRC/drivers/gpu/mediatek/gpufreq/v2/include -I$SRC/drivers/gpu/mediatek/ged/include -I$SRC/drivers/gpu/mediatek -I$SRC/drivers/gpu/mediatek/mt-plat $COMMON_INC -DMTK_QOS_FRAMEWORK -DMTK_SCMI -DCONFIG_MTK_GPU_SUPPORT=1 -DCONFIG_MTK_GPUFREQ_V2=1
obj-m += mtk_gpu_qos.o
mtk_gpu_qos-y := gpu_bm.o
KB
build_dir "mtk_gpu_qos"

# cpuqos_v3
w="$BDIR/cpuqos_v3"; rm -rf "$w"; mkdir -p "$w"
for f in cpuqos_v3_proto.c cpuqos_sys_common.c; do
  ln -sf "$SRC/drivers/misc/mediatek/cache-auditor/cpuqos_v3/$f" "$w/"
done
for f in "$SRC/drivers/misc/mediatek/cache-auditor/cpuqos_v3/"*.h; do
  [ -f "$f" ] && ln -sf "$f" "$w/"
done
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I$COMMON/kernel -I$SRC/drivers/misc/mediatek/slbc -I$SRC/drivers/misc/mediatek/sched $COMMON_INC -DCONFIG_MTK_CPUQOS_V3=1 -DCONFIG_MTK_SLBC=1 -DCONFIG_MAX_NR_CPUS=8
obj-m += cpuqos_v3.o
cpuqos_v3-y := cpuqos_v3_proto.o cpuqos_sys_common.o
KB
build_dir "cpuqos_v3"

# slbc_ipi & slbc_mt6991
w="$BDIR/slbc_mt6991"; rm -rf "$w"; mkdir -p "$w"
for f in slbc_ipi.c slbc_mt6991.c; do
  ln -sf "$SRC/drivers/misc/mediatek/slbc/$f" "$w/"
done
for f in "$SRC/drivers/misc/mediatek/slbc/"*.h; do
  [ -f "$f" ] && ln -sf "$f" "$w/"
done
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I$SRC/drivers/misc/mediatek/sspm -I$SRC/drivers/misc/mediatek/sspm/v3 -I$SRC/drivers/misc/mediatek/tinysys_scmi -I$SRC/drivers/dma-buf/heaps -I$SRC/drivers/memory/mediatek $COMMON_INC -include $SRC/include/linux/soc/mediatek/mtk_sip_svc.h -DCONFIG_MTK_SLBC=1 -DCONFIG_MTK_SLBC_IPI=1 -DCONFIG_MTK_SLBC_TRACE=1 -DCONFIG_MTK_SLBC_MT6991=1 -DCONFIG_MTK_TINYSYS_SCMI=1 -DCONFIG_MTK_TINYSYS_SSPM_V3=1
obj-m += slbc_ipi.o slbc_mt6991.o
KB
build_dir "slbc_mt6991"

# --- Stage 3: SWPM (core + v1 + v6991) ---
SWPM_DIR="$SRC/drivers/misc/mediatek/swpm"
SWPM_INC="-I$SWPM_DIR/inc -I$SWPM_DIR/mtk_swpm_fs -I$SWPM_DIR/modules/include -I$SWPM_DIR/modules/include/v6991 -I$SWPM_DIR/modules/debug/v1 -I$SWPM_DIR/modules/debug/v6991 -I$SWPM_DIR/modules/debug/v6991/subsys -I$SRC/drivers/misc/mediatek/sspm/v3 -I$SRC/drivers/misc/mediatek/qos -I$SRC/drivers/misc/mediatek/tinysys_scmi -I$SRC/drivers/misc/mediatek/pmsr/v3 -I$SRC/drivers/thermal/mediatek -I$SRC/drivers/gpu/drm/mediatek/mml $COMMON_INC -Wno-macro-redefined -DMTK_SWPM_KERNEL_MODULE -DCONFIG_MTK_SWPM_MODULE=1 -DCONFIG_MTK_QOS_FRAMEWORK=1 -DCONFIG_MTK_TINYSYS_SSPM_SUPPORT=1 -DCONFIG_MTK_TINYSYS_SSPM_V3=1 -include $SRC/drivers/misc/mediatek/sspm/v3/sspm_reservedmem.h -DCONFIG_MTK_TINYSYS_SCMI=1 -DCONFIG_DEVICE_MODULES_MTK_THERMAL=1 -DCONFIG_MTK_CMDQ_MBOX_EXT=1"

w="$BDIR/mtk-swpm"; rm -rf "$w"; mkdir -p "$w/mtk_swpm_fs"
ln -sf "$SWPM_DIR/swpm_module.c" "$w/"
ln -sf "$SWPM_DIR/swpm_module_psp.c" "$w/"
SWPM_FS_OBJS=""
for f in "$SWPM_DIR/mtk_swpm_fs/"*.c; do
  [ -f "$f" ] || continue
  bn="$(basename "$f")"
  ln -sf "$f" "$w/mtk_swpm_fs/$bn"
  SWPM_FS_OBJS="$SWPM_FS_OBJS mtk_swpm_fs/${bn%.c}.o"
done
for f in "$SWPM_DIR/mtk_swpm_fs/"*.h; do
  [ -f "$f" ] && ln -sf "$f" "$w/mtk_swpm_fs/"
done
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) $SWPM_INC
obj-m += mtk-swpm.o
mtk-swpm-y := swpm_module.o swpm_module_psp.o $SWPM_FS_OBJS
KB
build_dir "mtk-swpm"

# mtk-swpm-dbg-common-v1 & mtk-swpm-isp-wrapper
w="$BDIR/mtk-swpm-v1"; rm -rf "$w"; mkdir -p "$w/subsys"
ln -sf "$SWPM_DIR/modules/debug/v1/swpm_dbg_fs_common.c" "$w/"
ln -sf "$SWPM_DIR/modules/debug/v1/subsys/swpm_isp_wrapper.c" "$w/subsys/"
for f in "$SWPM_DIR/modules/debug/v1/"*.h; do
  [ -f "$f" ] && ln -sf "$f" "$w/"
done
for f in "$SWPM_DIR/modules/debug/v1/subsys/"*.h; do
  [ -f "$f" ] && ln -sf "$f" "$w/subsys/"
done
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I\$(src)/subsys $SWPM_INC
obj-m += mtk-swpm-dbg-common-v1.o mtk-swpm-isp-wrapper.o
mtk-swpm-dbg-common-v1-y := swpm_dbg_fs_common.o
mtk-swpm-isp-wrapper-y := subsys/swpm_isp_wrapper.o
KB
build_dir "mtk-swpm-v1"

# mtk-swpm-*-v6991 (6 modules)
w="$BDIR/mtk-swpm-v6991"; rm -rf "$w"; mkdir -p "$w/subsys"
for f in "$SWPM_DIR/modules/debug/v6991/"*.c "$SWPM_DIR/modules/debug/v6991/"*.h; do
  [ -f "$f" ] && ln -sf "$f" "$w/"
done
for f in "$SWPM_DIR/modules/debug/v6991/subsys/"*.c "$SWPM_DIR/modules/debug/v6991/subsys/"*.h; do
  [ -f "$f" ] && ln -sf "$f" "$w/subsys/"
done
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I\$(src)/subsys $SWPM_INC
obj-m += mtk-swpm-dbg-v6991.o mtk-swpm-cpu-dbg-v6991.o mtk-swpm-mml-dbg-v6991.o mtk-swpm-isp-dbg-v6991.o mtk-swpm-disp-dbg-v6991.o mtk-swpm-audio-dbg-v6991.o
mtk-swpm-dbg-v6991-y := swpm_v6991.o swpm_v6991_ext.o swpm_v6991_subsys.o swpm_v6991_dbg_init.o
mtk-swpm-cpu-dbg-v6991-y := subsys/swpm_cpu_v6991.o subsys/swpm_cpu_v6991_dbg_init.o
mtk-swpm-mml-dbg-v6991-y := subsys/swpm_mml_v6991.o subsys/swpm_mml_v6991_dbg_init.o
mtk-swpm-isp-dbg-v6991-y := subsys/swpm_isp_v6991.o
mtk-swpm-disp-dbg-v6991-y := subsys/swpm_disp_v6991.o subsys/swpm_disp_v6991_dbg_init.o
mtk-swpm-audio-dbg-v6991-y := subsys/swpm_audio_v6991.o subsys/swpm_audio_v6991_dbg_init.o
KB
build_dir "mtk-swpm-v6991"

# --- Stage 4: MET EMI / MCUPM API (polished with real MET_* macros) ---
MET_DIR="$SRC/drivers/misc/mediatek/met_drv_v3"
w="$BDIR/met_emi_api"; rm -rf "$w"; mkdir -p "$w"
ln -sf "$MET_DIR/met_api/met_emi_api/met_emi_api.c" "$w/"
printf "ccflags-y += -I\$(src) -I$MET_DIR/common -I$MET_DIR/met_api -DMET_EMI -DCONFIG_MTK_DRAMC=1 -DCONFIG_MTK_DVFSRC_MET=1 -DCONFIG_MTK_DVFSRC_HELPER=1 %s\nobj-m += met_emi_api.o\n" "$COMMON_INC" > "$w/Kbuild"
build_dir "met_emi_api"

w="$BDIR/met_mcupm_api"; rm -rf "$w"; mkdir -p "$w"
ln -sf "$MET_DIR/met_api/met_mcupm_api/met_mcupm_api.c" "$w/"
printf "ccflags-y += -I\$(src) -I$MET_DIR/common -I$MET_DIR/met_api -I$SRC/drivers/misc/mediatek/mcupm/include -I$SRC/drivers/misc/mediatek/mcupm/include/v1 -DMET_MCUPM %s\nobj-m += met_mcupm_api.o\n" "$COMMON_INC" > "$w/Kbuild"
build_dir "met_mcupm_api"

echo ""
echo "=== BATCH 5B BUILD SUMMARY ==="
echo "  Modules OK  : $BUILT_OK .ko"
echo "  Groups FAIL : $BUILT_FAIL (${FAIL_LIST[*]:-none})"
echo "  Total .ko in $OUT : $(find "$OUT" -maxdepth 1 -name '*.ko' | wc -l)"
if (( BUILT_FAIL != 0 )); then exit 1; fi
