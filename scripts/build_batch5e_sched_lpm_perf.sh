#!/usr/bin/env bash
set -euo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
source "$SCRIPT_DIR/env.sh"

DIST="$TURNER_ROOT/out/dist"
PREP="$TURNER_ROOT/out/kbuild_prep"
BDIR="$TURNER_ROOT/out/modules/batch5e_build"
OUT="$TURNER_ROOT/out/modules/batch5e"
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

# Known STOCK_PREBUILT reference builds inside 5E (do not export their symvers downstream)
NO_EXPORT_MODS=(cpufreq_sugov_ext scheduler mtk_fpsgo)

# 1. External unported stock provider .ko for Batch 5E
DEPS=()
for name in \
  cpudvfs cpufreq_sugov_ext ged mediatek-drm metis mi_schedule mtk-dvfsrc-devfreq \
  mtk_battery_oc_throttling mtk_bp_thl mtk_cm_ipi mtk_disp_notify mtk_fpsgo \
  mtk_gpu_hal mtk_gpueb mtk_gpufreq_wrapper mtk_low_battery_throttling scheduler; do
  if [ -f "$AUDIT_VB/${name}.ko" ]; then
    DEPS+=("$AUDIT_VB/${name}.ko")
  elif [ -f "$AUDIT_VD/${name}.ko" ]; then
    DEPS+=("$AUDIT_VD/${name}.ko")
  else
    echo "WARN: stock dep ${name}.ko not found"
  fi
done
python3 "$SCRIPT_DIR/gen_stock_dep_symvers.py" --out "$STOCK_SYMVERS" "${DEPS[@]}"

# 2. Merge ported Module.symvers (Batches 1, 3, 4, 5B, 5A, 5C, 5D; excluding all 5 prior STOCK_PREBUILT ref builds)
python3 "$SCRIPT_DIR/merge_symvers.py" \
  --ported-dirs \
    "$TURNER_ROOT/out/modules/batch1_build" \
    "$TURNER_ROOT/out/modules/batch3_build" \
    "$TURNER_ROOT/out/modules/batch4_build" \
    "$TURNER_ROOT/out/modules/batch5b_build" \
    "$TURNER_ROOT/out/modules/batch5a_build" \
    "$TURNER_ROOT/out/modules/batch5c_build" \
    "$TURNER_ROOT/out/modules/batch5d_build" \
  --exclude-dirs ufs-mediatek-mod-ise system_heap mtk-dvfsrc-devfreq mdp_drv_mt6991 mtk-mml \
  --stock "$STOCK_SYMVERS" \
  --out "$EXTRA_SYMVERS"

cp -f "$DIST/kernel_aarch64_Module.symvers" "$PREP/Module.symvers"
ln -sf "$DIST/vmlinux" "$PREP/vmlinux"

fi

BUILT_OK=0
BUILT_FAIL=0
FAIL_LIST=()

skip_export() {
  local name="$1"
  local s
  for s in "${NO_EXPORT_MODS[@]:-}"; do
    [ "$s" = "$name" ] && return 0
  done
  return 1
}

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
    if ! skip_export "$name" && [ -f "$work/Module.symvers" ] && [ -s "$work/Module.symvers" ]; then
      cat "$work/Module.symvers" >> "$EXTRA_SYMVERS"
    fi
  else
    echo "  [FAIL] $name"
    grep -E "error:|undefined|ERROR:" "$work/build.log" | head -n 16 | sed 's/^/    /' || tail -n 20 "$work/build.log" | sed 's/^/    /'
    BUILT_FAIL=$((BUILT_FAIL + 1))
    FAIL_LIST+=("$name")
  fi
}

COMMON_INC="-I$SRC/include -I$SRC/drivers/misc/mediatek/include -I$SRC/drivers/misc/mediatek/include/mt-plat -Wno-macro-redefined"
HDR_OVR="-include $SRC/include/soc/mediatek/smi.h -include $SRC/include/linux/soc/mediatek/mtk_sip_svc.h"
LPM_ROOT="$SRC/drivers/misc/mediatek/lpm"
SCHED_ROOT="$SRC/drivers/misc/mediatek/sched"
PERF_ROOT="$SRC/drivers/misc/mediatek/performance"

# --- Wave 1: Roots ---

# 1. ise_lpm
w="$BDIR/ise_lpm"; rm -rf "$w"; mkdir -p "$w"
ln -sf "$SRC/drivers/misc/mediatek/ise_lpm/"*.c "$w/"
ln -sf "$SRC/drivers/misc/mediatek/ise_lpm/"*.h "$w/" 2>/dev/null || true
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I$SRC/drivers/misc/mediatek/tinysys_scmi -I$SRC/include/linux/soc/mediatek $HDR_OVR $COMMON_INC -DCONFIG_MTK_ISE_LPM_SUPPORT=1 -DCONFIG_MTK_TINYSYS_SCMI=1
obj-m += ise_lpm.o
KB
build_dir "ise_lpm"

# 2. mediatek-cpufreq-hw
w="$BDIR/mediatek-cpufreq-hw"; rm -rf "$w"; mkdir -p "$w"
ln -sf "$SRC/drivers/cpufreq/mediatek-cpufreq-hw_main.c" "$w/"
ln -sf "$SRC/drivers/cpufreq/mediatek-cpufreq-hw_fdvfs.c" "$w/"
ln -sf "$SRC/drivers/cpufreq/"*.h "$w/" 2>/dev/null || true
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I$COMMON/drivers/cpufreq $HDR_OVR $COMMON_INC -DCONFIG_DEVICE_MODULES_ARM_MEDIATEK_CPUFREQ_HW=1 -DCONFIG_DEVICE_MODULES_MTK_SMI=1
obj-m += mediatek-cpufreq-hw.o
mediatek-cpufreq-hw-y := mediatek-cpufreq-hw_main.o mediatek-cpufreq-hw_fdvfs.o
KB
build_dir "mediatek-cpufreq-hw"

# 3. rps_perf
w="$BDIR/rps_perf"; rm -rf "$w"; mkdir -p "$w"
ln -sf "$SRC/drivers/misc/mediatek/rps/"*.c "$w/"
ln -sf "$SRC/drivers/misc/mediatek/rps/"*.h "$w/" 2>/dev/null || true
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) $COMMON_INC -DCONFIG_MTK_NET_RPS=1
obj-m += rps_perf.o
KB
build_dir "rps_perf"

# 4. mtk-lpm
w="$BDIR/mtk-lpm"; rm -rf "$w"; mkdir -p "$w"
ln -sf "$LPM_ROOT/"*.c "$w/"
ln -sf "$LPM_ROOT/"*.h "$w/" 2>/dev/null || true
for sub in mtk_lpm_fs platform lpm_trace_event; do
  cp -rs "$LPM_ROOT/$sub" "$w/$sub"
done
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I$LPM_ROOT/platform -I$LPM_ROOT -I$LPM_ROOT/inc -I$LPM_ROOT/inc/lpm_trace_event -I$LPM_ROOT/lpm_trace_event -I$LPM_ROOT/mtk_lpm_fs $HDR_OVR $COMMON_INC -DMTK_LPM_MODE_MODULE -DCONFIG_MTK_LOW_POWER_MODULE=1 -DCONFIG_DEVICE_MODULES_MTK_SMI=1
obj-m += mtk-lpm.o
mtk-lpm-objs := lpm_module.o lpm_call.o lpm_registry.o \\
  mtk_lpm_fs/mtk_cpuidle_sysfs.o mtk_lpm_fs/mtk_lp_sysfs.o mtk_lpm_fs/mtk_suspend_sysfs.o \\
  mtk_lpm_fs/mtk_spm_sysfs.o mtk_lpm_fs/mtk_lpm_sysfs.o mtk_lpm_fs/mtk_lp_sysfs_procfs.o \\
  platform/lpm_platform.o platform/lpm_irqremain.o platform/lpm_resource_ctrl.o platform/lpm_rc.o platform/lpm_trace.o \\
  lpm_trace_event/lpm_trace_event.o
KB
build_dir "mtk-lpm"

# 5. mtk_cpu_power_throttling
w="$BDIR/mtk_cpu_power_throttling"; rm -rf "$w"; mkdir -p "$w"
ln -sf "$SRC/drivers/misc/mediatek/power_throttling/mtk_cpu_power_throttling.c" "$w/"
ln -sf "$SRC/drivers/misc/mediatek/power_throttling/"*.h "$w/"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I$SRC/drivers/misc/mediatek/power_throttling -I$SRC/drivers/gpu/mediatek/gpufreq $COMMON_INC -DCONFIG_MTK_CPU_POWER_THROTTLING_MODULE=1 -DCONFIG_MTK_LOW_BATTERY_POWER_THROTTLING=1 -DCONFIG_MTK_BATTERY_OC_POWER_THROTTLING=1 -DCONFIG_MTK_BATTERY_PERCENT_THROTTLING=1
obj-m += mtk_cpu_power_throttling.o
KB
build_dir "mtk_cpu_power_throttling"

# 6. mtk_gpu_power_throttling
w="$BDIR/mtk_gpu_power_throttling"; rm -rf "$w"; mkdir -p "$w"
ln -sf "$SRC/drivers/misc/mediatek/power_throttling/mtk_gpu_power_throttling.c" "$w/"
ln -sf "$SRC/drivers/misc/mediatek/power_throttling/"*.h "$w/"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I$SRC/drivers/misc/mediatek/power_throttling -I$SRC/drivers/gpu/mediatek/gpufreq $COMMON_INC -DCONFIG_MTK_GPU_POWER_THROTTLING=1
obj-m += mtk_gpu_power_throttling.o
KB
build_dir "mtk_gpu_power_throttling"

# 7. mtk_peak_power_budget
w="$BDIR/mtk_peak_power_budget"; rm -rf "$w"; mkdir -p "$w"
ln -sf "$SRC/drivers/misc/mediatek/pbm/mtk_peak_power_budget.c" "$w/"
ln -sf "$SRC/drivers/misc/mediatek/pbm/"*.h "$w/"
rm -f "$w/mtk_peak_power_budget_trace.h"
sed "s|^#define TRACE_INCLUDE_PATH .*|#define TRACE_INCLUDE_PATH $w|" "$SRC/drivers/misc/mediatek/pbm/mtk_peak_power_budget_trace.h" > "$w/mtk_peak_power_budget_trace.h"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I$SRC/drivers/gpu/mediatek/gpufreq -I$SRC/drivers/gpu/mediatek/gpueb -I$SRC/drivers/misc/mediatek/cg_ppt -I$SRC/drivers/misc/mediatek/mdpm -I$SRC/drivers/misc/mediatek/power_throttling -I$SRC/drivers/misc/mediatek/mbraink $COMMON_INC -DCONFIG_MTK_PEAK_POWER_BUDGET=1 -DCONFIG_MTK_MDPM=1 -DCONFIG_MTK_PBM=1 -DCONFIG_MTK_LOW_BATTERY_POWER_THROTTLING=1 -DCONFIG_MTK_BATTERY_PERCENT_THROTTLING=1
obj-m += mtk_peak_power_budget.o
KB
build_dir "mtk_peak_power_budget"

# 8. mtk_cm_mgr
w="$BDIR/mtk_cm_mgr"; rm -rf "$w"; mkdir -p "$w"
ln -sf "$SRC/drivers/misc/mediatek/cm_mgr/mtk_cm_mgr_common.c" "$w/"
ln -sf "$SRC/drivers/misc/mediatek/cm_mgr/"*.h "$w/"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I$SRC/drivers/misc/mediatek/cm_mgr -I$SRC/drivers/misc/mediatek/dramc -I$SRC/drivers/misc/mediatek/sspm -I$SRC/drivers/misc/mediatek/sspm/v3 -I$SRC/drivers/misc/mediatek/tinysys_scmi -I$SRC/drivers/misc/mediatek/qos -I$SRC/drivers/gpu/drm/mediatek/mediatek_v2 -I$SRC/drivers/thermal/mediatek $COMMON_INC -DCONFIG_MTK_CM_MGR=1 -DCONFIG_MTK_CM_IPI=1
obj-m += mtk_cm_mgr.o
mtk_cm_mgr-y := mtk_cm_mgr_common.o
KB
build_dir "mtk_cm_mgr"

# 9-11. mtk_ioctl_powerhal, mtk_perf_ioctl, mtk_perf_ioctl_magt
for mod_pair in "mtk_ioctl_powerhal:ioctl_powerhal.c" "mtk_perf_ioctl:perf_ioctl.c" "mtk_perf_ioctl_magt:perf_ioctl_magt.c"; do
  mod="${mod_pair%%:*}"
  srcf="${mod_pair#*:}"
  w="$BDIR/$mod"; rm -rf "$w"; mkdir -p "$w"
  ln -sf "$PERF_ROOT/perf_ioctl/$srcf" "$w/"
  ln -sf "$PERF_ROOT/perf_ioctl/"*.h "$w/" 2>/dev/null || true
  cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I$COMMON/kernel -I$PERF_ROOT/perf_ioctl -I$PERF_ROOT/include -I$PERF_ROOT/powerhal_cpu_ctrl -I$PERF_ROOT/fpsgo_v3/base/include $COMMON_INC -DCONFIG_MTK_FPSGO_V3 -DCONFIG_MTK_PERFORMANCE_MODULE=1 -DCONFIG_MTK_PERF_IOCTL_MAGT=1
obj-m += ${mod}.o
${mod}-objs := ${srcf%.c}.o
KB
  build_dir "$mod"
done

# 12. c2ps_perf_ioctl (micode_mtk_dali)
w="$BDIR/c2ps_perf_ioctl"; rm -rf "$w"; mkdir -p "$w"
ln -sf "$SRC/drivers/misc/mediatek/mtkcam/sched/c2ps_ioctl/"*.c "$w/"
ln -sf "$SRC/drivers/misc/mediatek/mtkcam/sched/c2ps_ioctl/"*.h "$w/" 2>/dev/null || true
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) $COMMON_INC -DCONFIG_MTK_C2PS=1 -DCONFIG_MAX_NR_CPUS=8
obj-m += c2ps_perf_ioctl.o
KB
build_dir "c2ps_perf_ioctl"

# 13. cpufreq_sugov_ext
w="$BDIR/cpufreq_sugov_ext"; rm -rf "$w"; mkdir -p "$w"
ln -sf "$SCHED_ROOT/common.c" "$w/"
ln -sf "$SCHED_ROOT/"*.h "$w/"
cp -rs "$SCHED_ROOT/sugov" "$w/sugov"
mkdir -p "$w/mtk_energy_model"
cp -rs "$SCHED_ROOT/mtk_energy_model/v3" "$w/mtk_energy_model/v3"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I$COMMON/kernel -I$SRC/drivers/thermal/mediatek -I$SCHED_ROOT -I$SRC/drivers/cpufreq -I$SRC/drivers/misc/mediatek/include/upower -I$SRC/drivers/misc/mediatek/power_throttling $HDR_OVR $COMMON_INC
ccflags-y += -DCONFIG_DEVICE_MODULES_MTK_SMI=1 -DCONFIG_MAX_NR_CPUS=8 -DCONFIG_MTK_OPP_CAP_INFO=1 -DCONFIG_NONLINEAR_FREQ_CTL=1 -DCONFIG_MTK_CPUFREQ_SUGOV_EXT=1 -DCONFIG_MTK_GEARLESS_SUPPORT=1 -DCONFIG_MTK_LEAKAGE_AWARE_TEMP=1 -DCONFIG_MTK_THERMAL_AWARE_SCHEDULING=1 -DCONFIG_MTK_THERMAL_INTERFACE=1 -DCONFIG_MTK_EAS=1 -DCONFIG_MTK_NEWIDLE_BALANCE=1 -DCONFIG_UCLAMP_TASK_GROUP=1
obj-m += cpufreq_sugov_ext.o
cpufreq_sugov_ext-y := sugov/cpufreq_sugov_main.o mtk_energy_model/v3/static_power.o sugov/nonlinear_opp_cap.o sugov/dsu_interface.o sugov/sched_version_ctrl.o common.o
KB
build_dir "cpufreq_sugov_ext"

# --- Wave 2 ---

# 14. mtk-lpm-dbg-common-v2
w="$BDIR/mtk-lpm-dbg-common-v2"; rm -rf "$w"; mkdir -p "$w"
cp -rs "$LPM_ROOT/modules/debug/v2/." "$w/"
rm -f "$w/Makefile"
cp -rs "$LPM_ROOT/modules/debug/sys_res" "$w/sys_res"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I$LPM_ROOT/mtk_lpm_fs -I$LPM_ROOT/modules/include -I$LPM_ROOT/modules/debug/v2/cpc -I$LPM_ROOT/modules/debug/v2 -I$LPM_ROOT/modules/debug/sys_res -I$LPM_ROOT/modules/common -I$LPM_ROOT/inc -I$SRC/drivers/misc/mediatek/swpm/inc $HDR_OVR $COMMON_INC -DMTK_LPM_MODE_MODULE -DCONFIG_MTK_LOW_POWER_MODULE=1 -DCONFIG_MTK_SYS_RES_DBG_SUPPORT=1 -DCONFIG_DEVICE_MODULES_MTK_SMI=1
obj-m += mtk-lpm-dbg-common-v2.o
mtk-lpm-dbg-common-v2-objs := lpm_dbg_cpuidle_status.o mtk_cpupm_dbg.o lpm_dbg_cpuidle_control.o \\
  lpm_dbg_cpuidle_fs.o lpm_dbg_cpuidle_profile.o lpm_dbg_cpuidle_state.o lpm_dbg_fs_common.o \\
  lpm_dbg_fs.o lpm_dbg_init.o lpm_dbg_trace.o lpm_dbg_logger.o lpm_dbg_rc_fs.o lpm_dbg_timer.o \\
  lpm_dbg_pm.o lpm_dbg_spm_fs.o lpm_dbg_trace_event.o lpm_dbg_hwreq.o \\
  cpc/mtk_cpuidle_cpc.o sys_res/lpm_sys_res_fs.o sys_res/lpm_sys_res.o sys_res/lpm_sys_res_mbrain_dbg.o
KB
build_dir "mtk-lpm-dbg-common-v2"

# 15. mtk-lpm-plat-v2
w="$BDIR/mtk-lpm-plat-v2"; rm -rf "$w"; mkdir -p "$w"
cp -rs "$LPM_ROOT/modules/platform/v2/." "$w/"
rm -f "$w/Makefile"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I$LPM_ROOT/modules/include -I$LPM_ROOT/modules/platform/v2 -I$LPM_ROOT/modules/platform/v2/suspend -I$LPM_ROOT/inc $HDR_OVR $COMMON_INC -DMTK_LPM_MODE_MODULE -DCONFIG_MTK_LOW_POWER_MODULE=1 -DCONFIG_DEVICE_MODULES_MTK_SMI=1
obj-m += mtk-lpm-plat-v2.o
mtk-lpm-plat-v2-objs := lpm_plat.o lpm_plat_apmcu.o suspend/lpm_plat_suspend.o
KB
build_dir "mtk-lpm-plat-v2"

# 16. mtk_cg_peak_power_throttling
w="$BDIR/mtk_cg_peak_power_throttling"; rm -rf "$w"; mkdir -p "$w"
ln -sf "$SRC/drivers/misc/mediatek/cg_ppt/"*.c "$w/"
ln -sf "$SRC/drivers/misc/mediatek/cg_ppt/"*.h "$w/"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I$SRC/drivers/misc/mediatek/cg_ppt -I$SRC/drivers/misc/mediatek/pbm -I$SRC/drivers/gpu/mediatek/mt-plat $COMMON_INC -DCONFIG_MTK_CG_PEAK_POWER_THROTTLING=1
obj-m += mtk_cg_peak_power_throttling.o
mtk_cg_peak_power_throttling-objs := mtk_cg_peak_power_throttling_core.o mtk_cg_peak_power_throttling_table.o mtk_cg_peak_power_throttling_def.o
KB
build_dir "mtk_cg_peak_power_throttling"

# 17. mtk_cm_mgr_mt6991
w="$BDIR/mtk_cm_mgr_mt6991"; rm -rf "$w"; mkdir -p "$w"
ln -sf "$SRC/drivers/misc/mediatek/cm_mgr/mtk_cm_mgr_mt6991.c" "$w/"
ln -sf "$SRC/drivers/misc/mediatek/cm_mgr/"*.h "$w/"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I$SRC/drivers/misc/mediatek/cm_mgr -I$SRC/drivers/misc/mediatek/dramc -I$SRC/drivers/misc/mediatek/sspm -I$SRC/drivers/misc/mediatek/sspm/v3 -I$SRC/drivers/misc/mediatek/tinysys_scmi -I$SRC/drivers/misc/mediatek/qos -I$SRC/drivers/gpu/drm/mediatek/mediatek_v2 -I$SRC/drivers/thermal/mediatek -include $SRC/include/soc/mediatek/dramc.h -include $SRC/drivers/thermal/mediatek/thermal_interface.h $COMMON_INC -DCONFIG_MTK_CM_MGR=1 -DCONFIG_MTK_CM_MGR_MT6991=1 -DCONFIG_MTK_CM_IPI=1
obj-m += mtk_cm_mgr_mt6991.o
KB
build_dir "mtk_cm_mgr_mt6991"

# 18. powerhal_cpu_ctrl
w="$BDIR/powerhal_cpu_ctrl"; rm -rf "$w"; mkdir -p "$w"
ln -sf "$PERF_ROOT/powerhal_cpu_ctrl/"*.c "$w/"
ln -sf "$PERF_ROOT/powerhal_cpu_ctrl/"*.h "$w/" 2>/dev/null || true
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I$COMMON/kernel -I$PERF_ROOT/perf_ioctl -I$PERF_ROOT/include -I$PERF_ROOT/powerhal_cpu_ctrl -I$SRC/drivers/misc/mediatek/cpufreq_lite $COMMON_INC -DCONFIG_MTK_FPSGO_V3 -DCONFIG_MTK_PERFORMANCE_MODULE=1
obj-m += powerhal_cpu_ctrl.o
KB
build_dir "powerhal_cpu_ctrl"

# 19. mtk_perf_common
w="$BDIR/mtk_perf_common"; rm -rf "$w"; mkdir -p "$w"
ln -sf "$SRC/drivers/misc/mediatek/perf_common/"*.c "$w/"
ln -sf "$SRC/drivers/misc/mediatek/perf_common/"*.h "$w/"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -Wno-frame-address -I$SRC/drivers/misc/mediatek/qos -I$SCHED_ROOT -I$SRC/drivers/thermal/mediatek -I$SRC/drivers/ufs -I$COMMON/drivers/ufs -I$SRC/drivers/misc/mediatek/cpufreq_v2/inc $COMMON_INC -DCONFIG_MTK_PERF_COMMON=1 -DCONFIG_MTK_PERF_TRACKER=1
obj-m += mtk_perf_common.o
mtk_perf_common-y := perf_common.o perf_tracker.o perf_freq_tracker.o
KB
build_dir "mtk_perf_common"

# --- Wave 3 ---

# 20. mtk-lpm-dbg-mt6991
w="$BDIR/mtk-lpm-dbg-mt6991"; rm -rf "$w"; mkdir -p "$w"
ln -sf "$LPM_ROOT/modules/debug/mt6991/"*.c "$w/"
ln -sf "$LPM_ROOT/modules/debug/mt6991/"*.h "$w/" 2>/dev/null || true
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I$LPM_ROOT/mtk_lpm_fs -I$LPM_ROOT/inc -I$LPM_ROOT/inc/lpm_trace_event -I$LPM_ROOT/modules/include -I$LPM_ROOT/modules/common -I$LPM_ROOT/modules/debug/v2 -I$LPM_ROOT/modules/debug/v2/cpc -I$LPM_ROOT/modules/debug/mt6991 -I$LPM_ROOT/modules/include/mt6991 -I$LPM_ROOT/modules/debug/sys_res -I$SRC/drivers/misc/mediatek/swpm/inc $HDR_OVR $COMMON_INC -DMTK_LPM_MODE_MODULE -DCONFIG_MTK_LOW_POWER_MODULE=1 -DCONFIG_MTK_SYS_RES_DBG_SUPPORT=1 -DCONFIG_DEVICE_MODULES_MTK_SMI=1
obj-m += mtk-lpm-dbg-mt6991.o
mtk-lpm-dbg-mt6991-objs := lpm_logger.o lpm_sys_res_plat.o
KB
build_dir "mtk-lpm-dbg-mt6991"

# 21. scheduler
w="$BDIR/scheduler"; rm -rf "$w"; mkdir -p "$w/sugov"
ln -sf "$SCHED_ROOT/common.c" "$SCHED_ROOT/fair.c" "$w/"
ln -sf "$SCHED_ROOT/"*.h "$w/"
ln -sf "$SCHED_ROOT/sugov/"*.h "$w/sugov/"
cp -rs "$SCHED_ROOT/eas" "$w/eas"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I$COMMON/kernel -I$SRC/drivers/thermal/mediatek -I$SCHED_ROOT -I$SRC/drivers/cpufreq -I$SRC/drivers/misc/mediatek/include/upower -I$SRC/drivers/misc/mediatek/power_throttling $HDR_OVR $COMMON_INC
ccflags-y += -DCONFIG_DEVICE_MODULES_MTK_SMI=1 -DCONFIG_MAX_NR_CPUS=8 -DCONFIG_MTK_OPP_CAP_INFO=1 -DCONFIG_NONLINEAR_FREQ_CTL=1 -DCONFIG_MTK_CPUFREQ_SUGOV_EXT=1 -DCONFIG_UCLAMP_TASK_GROUP=1 -DCONFIG_MTK_SCHEDULER=1 -DCONFIG_MTK_GEARLESS_SUPPORT=1 -DCONFIG_MTK_CORE_PAUSE=1 -DCONFIG_MTK_SCHED_BIG_TASK_ROTATE=1 -DCONFIG_MTK_SCHED_VIP_TASK=1 -DCONFIG_MTK_SCHED_FAST_LOAD_TRACKING=1 -DCONFIG_MTK_SCHED_GROUP_AWARE=1 -DCONFIG_MTK_SCHED_UPDOWN_MIGRATE=1 -DCONFIG_MTK_THERMAL_AWARE_SCHEDULING=1 -DCONFIG_MTK_THERMAL_INTERFACE=1 -DCONFIG_MTK_EAS=1 -DCONFIG_MTK_NEWIDLE_BALANCE=1
obj-m += scheduler.o
scheduler-y := eas/sched_main.o eas/sched_sys_common.o eas/eas_plus.o eas/rt.o eas/topology.o eas/eas_adpf.o \\
  common.o fair.o eas/core_pause.o eas/rotate.o eas/vip.o eas/flt_init.o eas/flt_api.o eas/group.o \\
  eas/flt_utility_v2.o eas/flt_utility_v3.o eas/flt_utility_v4.o eas/flt_cal_build_utility.o
KB
build_dir "scheduler"

# --- Wave 4 ---

# 22. mtk_core_ctl
w="$BDIR/mtk_core_ctl"; rm -rf "$w"; mkdir -p "$w"
cp -rs "$SCHED_ROOT/core_ctl" "$w/core_ctl"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I$COMMON/kernel -I$SRC/drivers/thermal/mediatek -I$SCHED_ROOT -I$SRC/drivers/cpufreq -I$SRC/drivers/misc/mediatek/include/upower -I$SRC/drivers/misc/mediatek/power_throttling $HDR_OVR $COMMON_INC -DCONFIG_DEVICE_MODULES_MTK_SMI=1 -DCONFIG_MAX_NR_CPUS=8 -DCONFIG_MTK_OPP_CAP_INFO=1 -DCONFIG_NONLINEAR_FREQ_CTL=1 -DCONFIG_MTK_CPUFREQ_SUGOV_EXT=1 -DCONFIG_MTK_CORE_CTL=1 -DCONFIG_MTK_CORE_PAUSE=1 -DCONFIG_MTK_EAS=1
obj-m += mtk_core_ctl.o
mtk_core_ctl-y := core_ctl/sched_avg.o core_ctl/core_ctl.o
KB
build_dir "mtk_core_ctl"

# 23. mtk_c2ps (micode_mtk_dali)
C2PS_ROOT="$SRC/drivers/misc/mediatek/mtkcam/sched/c2ps"
w="$BDIR/mtk_c2ps"; rm -rf "$w"; mkdir -p "$w"
cp -rs "$C2PS_ROOT/." "$w/"
rm -f "$w/Kbuild" "$w/Makefile"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I$COMMON/kernel -I$SRC/kernel -I$SCHED_ROOT -I$C2PS_ROOT/common/include -I$C2PS_ROOT/monitor/include -I$C2PS_ROOT/regulator/include $COMMON_INC -DCONFIG_MAX_NR_CPUS=8 -DCONFIG_MTK_C2PS=1 -DNEW_C2PS_API_K66
obj-m += mtk_c2ps.o
mtk_c2ps-objs := c2ps_main.o common/src/c2ps_common.o common/src/c2ps_sysfs.o \\
  monitor/src/c2ps_monitor.o monitor/src/c2ps_stat_selector.o \\
  regulator/src/c2ps_regulator.o regulator/src/c2ps_regulator_policy.o
KB
build_dir "mtk_c2ps"

# 24. mtk_fpsgo
FPSGO_ROOT="$PERF_ROOT/fpsgo_v3"
w="$BDIR/mtk_fpsgo"; rm -rf "$w"; mkdir -p "$w"
cp -rs "$FPSGO_ROOT/." "$w/"
rm -f "$w/Makefile" "$w/Kconfig"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I$COMMON/kernel -I$PERF_ROOT/perf_ioctl -I$PERF_ROOT/include -I$PERF_ROOT/powerhal_cpu_ctrl
ccflags-y += -I$SRC/drivers/gpu/drm/mediatek/mediatek_v2 -I$SRC/drivers/gpu/mediatek/ged/include
ccflags-y += -I$FPSGO_ROOT/mt-plat -I$FPSGO_ROOT -I$FPSGO_ROOT/base/include -I$FPSGO_ROOT/fbt/include -I$FPSGO_ROOT/fstb -I$FPSGO_ROOT/composer/include
ccflags-y += -I$SCHED_ROOT -I$SRC/drivers/thermal/mediatek $HDR_OVR $COMMON_INC -DCONFIG_MTK_GPU_SUPPORT=1 -DCONFIG_DEVICE_MODULES_MTK_SMI=1 -DCONFIG_MAX_NR_CPUS=8 -DCONFIG_MTK_FPSGO_V3 -Wno-unused-variable -Wno-unused-label -Wno-unused-function
obj-m += mtk_fpsgo.o
mtk_fpsgo-objs := fpsgo_main.o \\
  base/src/fpsgo_base.o base/src/fpsgo_sysfs.o base/src/fpsgo_cpu_policy.o \\
  composer/src/fps_composer.o composer/src/fpsgo_adpf.o \\
  fbt/src/fbt_cpu.o fbt/src/fbt_cpu_ctrl.o fbt/src/fbt_cpu_ux.o fbt/src/xgf.o fbt/platform/fbt_cpu_platform.o fbt/src/mini_top.o \\
  fstb/fstb.o
KB
build_dir "mtk_fpsgo"

# 25. task_turbo
w="$BDIR/task_turbo"; rm -rf "$w"; mkdir -p "$w"
ln -sf "$SRC/drivers/misc/mediatek/task_turbo/"*.c "$w/"
ln -sf "$SRC/drivers/misc/mediatek/task_turbo/"*.h "$w/"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I$COMMON -I$SCHED_ROOT -I$FPSGO_ROOT/fstb $COMMON_INC -DCONFIG_MAX_NR_CPUS=8 -DCONFIG_MTK_TASK_TURBO=1
obj-m += task_turbo.o
KB
build_dir "task_turbo"

# 26. jank_detection_common_utils (micode_mtk_dali)
AFS_ROOT="$SRC/drivers/misc/mediatek/afs_common_utils"
w="$BDIR/jank_detection_common_utils"; rm -rf "$w"; mkdir -p "$w"
cp -rs "$AFS_ROOT/." "$w/"
rm -f "$w/Kbuild" "$w/Makefile"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I$AFS_ROOT/include $COMMON_INC
obj-m += jank_detection_common_utils.o
jank_detection_common_utils-y := src/jank_detection_common.o src/jank_detection_utils.o
KB
build_dir "jank_detection_common_utils"

echo ""
echo "=== BATCH 5E BUILD SUMMARY ==="
echo "  Modules OK  : $BUILT_OK .ko"
echo "  Groups FAIL : $BUILT_FAIL (${FAIL_LIST[*]:-none})"
echo "  Total .ko in $OUT : $(find "$OUT" -maxdepth 1 -name '*.ko' | wc -l)"
if (( BUILT_FAIL != 0 )); then exit 1; fi
