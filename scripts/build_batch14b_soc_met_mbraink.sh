#!/usr/bin/env bash
set -euo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
source "$SCRIPT_DIR/env.sh"

DIST="$TURNER_ROOT/out/dist"
PREP="$TURNER_ROOT/out/kbuild_prep"
BDIR="$TURNER_ROOT/out/modules/batch14b_build"
OUT="$TURNER_ROOT/out/modules/batch14b"
COMMON="$TURNER_AOSP/common"
SRC="$TURNER_ROOT"
AUDIT_VB="$TURNER_AUDIT/vendor_boot/ramdisk0/lib/modules"
AUDIT_DL="$TURNER_AUDIT/dlkm/vendor_dlkm_a/lib/modules"
STOCK_SYMVERS="$BDIR/stock_deps.symvers"
EXTRA_SYMVERS="$BDIR/extra.symvers"
TOP_DIR="$BDIR/_top"

if [ ! -f "$PREP/scripts/mod/modpost" ]; then
  echo "ERROR: $PREP not prepared."
  exit 1
fi

rm -rf "$BDIR" "$OUT"
mkdir -p "$BDIR" "$OUT" "$TOP_DIR"

# Upstream stock providers needed by Batch 14B:
#   mtk_fpsgo.ko       -> frs.ko (5)
#   system_heap.ko     -> mtk_heap_debug.ko (10)
#   mtk_heap_refill.ko -> mtk_heap_debug.ko (2)
#   ufs-mediatek-mod-ise -> mtk_mbraink_v6991 (ufs_mb_* APIs)
python3 "$SCRIPT_DIR/gen_stock_dep_symvers.py" --out "$STOCK_SYMVERS" \
  "$AUDIT_VB/ufs-mediatek-mod-ise.ko" \
  "$AUDIT_DL/mi_schedule.ko" \
  "$AUDIT_DL/metis.ko" \
  "$AUDIT_DL/mtk_fpsgo.ko" \
  "$AUDIT_VB/system_heap.ko" \
  "$AUDIT_DL/mtk_heap_refill.ko"

merge_all_symvers() {
  python3 "$SCRIPT_DIR/merge_symvers.py" \
    --ported-dirs \
      "$TURNER_ROOT/out/modules/batch14a_build" \
      "$TURNER_ROOT/out/modules/batch13b_build" \
      "$TURNER_ROOT/out/modules/batch13a_build" \
      "$TURNER_ROOT/out/modules/batch12_build" \
      "$TURNER_ROOT/out/modules/batch11b_build" \
      "$TURNER_ROOT/out/modules/batch11a_build" \
      "$TURNER_ROOT/out/modules/batch10b_build" \
      "$TURNER_ROOT/out/modules/batch10a_build" \
      "$TURNER_ROOT/out/modules/batch9_build" \
      "$TURNER_ROOT/out/modules/batch8_build" \
      "$TURNER_ROOT/out/modules/batch7b_build" \
      "$TURNER_ROOT/out/modules/batch7a_build" \
      "$TURNER_ROOT/out/modules/batch6b_build" \
      "$TURNER_ROOT/out/modules/batch6a_build" \
      "$TURNER_ROOT/out/modules/batch5e_build" \
      "$TURNER_ROOT/out/modules/batch5d_build" \
      "$TURNER_ROOT/out/modules/batch5c_build" \
      "$TURNER_ROOT/out/modules/batch5b_build" \
      "$TURNER_ROOT/out/modules/batch5a_build" \
      "$TURNER_ROOT/out/modules/batch4_build" \
      "$TURNER_ROOT/out/modules/batch3_build" \
      "$TURNER_ROOT/out/modules/batch1_build" \
    --exclude-dirs \
      ufs-mediatek-mod-ise system_heap mtk-dvfsrc-devfreq \
      mdp_drv_mt6991 mtk-mml \
      cpufreq_sugov_ext scheduler mtk_fpsgo \
      mediatek-drm mtk_disp_sec \
      ufs-mediatek-dbg mi_locking mtk_heap_refill \
    --stock "$STOCK_SYMVERS" \
    --out "$EXTRA_SYMVERS"
}

merge_all_symvers

cp -f "$DIST/kernel_aarch64_Module.symvers" "$PREP/Module.symvers"
ln -sf "$DIST/vmlinux" "$PREP/vmlinux"

BUILT_OK=0
BUILT_FAIL=0
FAIL_LIST=()

build_dir() {
  local name="$1"
  local work="$BDIR/$name"
  shift
  echo "=== [$name] ==="
  if make -C "$PREP" M="$work" \
      ARCH=arm64 LLVM=1 LLVM_IAS=1 \
      DEVICE_MODULES_PATH="$SRC" \
      TOP="$TOP_DIR" \
      KBUILD_EXTRA_SYMBOLS="$EXTRA_SYMVERS" \
      "$@" \
      -j"${JOBS:-6}" modules > "$work/build.log" 2>&1; then
    local found=0
    for ko in "$work"/*.ko; do
      [ -f "$ko" ] || continue
      cp -f "$ko" "$OUT/$(basename "$ko")"
      echo "  [OK] $(basename "$ko") ($(stat -c%s "$ko") B)"
      BUILT_OK=$((BUILT_OK + 1))
      found=1
    done
    if [ "$found" -eq 0 ]; then
      echo "  [FAIL] $name (no .ko produced)"
      tail -n 20 "$work/build.log" | sed 's/^/    /'
      BUILT_FAIL=$((BUILT_FAIL + 1))
      FAIL_LIST+=("$name")
      return
    fi
    if [ -f "$work/Module.symvers" ] && [ -s "$work/Module.symvers" ]; then
      cat "$work/Module.symvers" >> "$EXTRA_SYMVERS"
    fi
  else
    echo "  [FAIL] $name"
    grep -E "error:|undefined|ERROR:" "$work/build.log" | head -n 25 | sed 's/^/    /' || tail -n 25 "$work/build.log" | sed 's/^/    /'
    BUILT_FAIL=$((BUILT_FAIL + 1))
    FAIL_LIST+=("$name")
  fi
}

symlink_tree() {
  local src_d="$1" dst_d="$2"
  rm -rf "$dst_d"
  mkdir -p "$dst_d"
  cp -rs "$src_d/." "$dst_d/"
}

NOWARN="-Wno-error -Wno-macro-redefined -Wno-unused-variable -Wno-unused-function -Wno-unused-but-set-variable -Wno-unused-label -Wno-format -Wno-format-extra-args -Wno-pointer-sign -Wno-unknown-attributes -Wno-implicit-fallthrough -Wno-misleading-indentation -Wno-frame-larger-than -Wno-enum-conversion"
COMMON_INC="-I$SRC/include -I$SRC/include/soc/mediatek -I$SRC/include/linux/soc/mediatek -I$SRC/drivers/misc/mediatek/include -I$SRC/drivers/misc/mediatek/include/mt-plat $NOWARN"

# 1. atf_logger.ko
w="$BDIR/atf_logger"; symlink_tree "$SRC/drivers/misc/mediatek/atf" "$w"
rm -f "$w/Makefile"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) $COMMON_INC -include $SRC/include/linux/soc/mediatek/mtk_sip_svc.h -DCONFIG_MTK_ATF_LOGGER=1
obj-m += atf_logger.o
atf_logger-y := tfa_debug.o atf_log.o
KB
build_dir "atf_logger"

# 2. fhctl.ko (from dev_klee; clk-fhctl*)
w="$BDIR/fhctl"; symlink_tree "$SRC/drivers/clk/mediatek" "$w"
rm -f "$w/Makefile"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I$SRC/drivers/misc/mediatek/mcupm -I$SRC/drivers/misc/mediatek/mcupm/include -I$SRC/drivers/misc/mediatek/sspm/v3 -I$SRC/drivers/misc/mediatek/sspm/v2 -I$SRC/drivers/gpu/mediatek/gpueb -I$SRC/drivers/gpu/mediatek/gpueb/include -I$SRC/drivers/misc/mediatek/vcp/include $COMMON_INC -DCONFIG_MTK_AEE_FEATURE=1 -DCONFIG_MTK_AEE_AED=1 -DCONFIG_MTK_TINYSYS_MCUPM_SUPPORT=1 -DCONFIG_MTK_TINYSYS_SSPM_SUPPORT=1 -DCONFIG_MTK_TINYSYS_SSPM_V3=1 -DCONFIG_MTK_GPU_SUPPORT=1 -DCONFIG_COMMON_CLK_MTK_FREQ_HOPPING=1 -DCONFIG_COMMON_CLK_MTK_FREQ_HOPPING_MCUPM=1 -DCONFIG_COMMON_CLK_MTK_FREQ_HOPPING_GPUEB=1 -DCONFIG_COMMON_CLK_MTK_FREQ_HOPPING_DEBUG=1
obj-m += fhctl.o
fhctl-y := clk-fhctl.o clk-fhctl-pll.o clk-fhctl-ap.o clk-fhctl-debug.o clk-fhctl-mcupm.o clk-fhctl-gpueb.o
KB
build_dir "fhctl"

# 3. frs.ko
w="$BDIR/frs"; symlink_tree "$SRC/drivers/misc/mediatek/performance/frs" "$w"
rm -f "$w/Makefile"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I$SRC/drivers/misc/mediatek/performance/fpsgo_v3 -I$SRC/drivers/misc/mediatek/performance/fpsgo_v3/mt-plat -I$SRC/drivers/misc/mediatek/performance/fpsgo_v3/fstb -I$SRC/drivers/misc/mediatek/performance/fpsgo_v3/fbt/include -I$SRC/drivers/misc/mediatek/performance/fpsgo_v3/base/include $COMMON_INC -DCONFIG_MTK_FRS=1 -DCONFIG_MTK_FPSGO_V3=1
obj-m += frs.o
KB
build_dir "frs"

# 4. mtk-pm-domain-disable-unused.ko
w="$BDIR/mtk-pm-domain-disable-unused"; rm -rf "$w"; mkdir -p "$w"
ln -sf "$SRC/drivers/soc/mediatek/mtk-pm-domain-disable-unused.c" "$w/mtk-pm-domain-disable-unused.c"
cat > "$w/Kbuild" <<KB
ccflags-y += $COMMON_INC
obj-m += mtk-pm-domain-disable-unused.o
KB
build_dir "mtk-pm-domain-disable-unused"

# 5. mtk-pwm.ko
w="$BDIR/mtk-pwm"; symlink_tree "$SRC/drivers/misc/mediatek/pwm" "$w"
rm -f "$w/Makefile"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I\$(src)/pwm_v2/include $COMMON_INC -DCONFIG_MTK_PWM=1
obj-m += mtk-pwm.o
mtk-pwm-y := mtk_pwm.o pwm_v2/mtk_pwm_hal.o
KB
build_dir "mtk-pwm"

# 6. mtk-soc-offload-common.ko
w="$BDIR/mtk-soc-offload-common"; symlink_tree "$SRC/sound/soc/mediatek/audio_dsp" "$w"
rm -f "$w/Makefile"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I$SRC/sound/soc/mediatek/common -I$SRC/drivers/misc/mediatek/audio_ipi/include -I$SRC/drivers/misc/mediatek/adsp/include $COMMON_INC -I$SRC/drivers/misc/mediatek/slbc -DCONFIG_MTK_AUDIODSP_SUPPORT=1 -DCONFIG_SND_SOC_MTK_AUDIO_DSP=1 -DCONFIG_MTK_SLBC=1
obj-m += mtk-soc-offload-common.o
KB
build_dir "mtk-soc-offload-common"

# 7. mtk-ssc.ko + mtk-ssc-dbg-v2.ko
w="$BDIR/mtk-ssc"; symlink_tree "$SRC/drivers/misc/mediatek/ssc" "$w"
rm -f "$w/Makefile"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src)/inc -I$SRC/drivers/misc/mediatek/tinysys_scmi -I$SRC/drivers/gpu/mediatek/gpufreq/v2/include $COMMON_INC -include $SRC/include/linux/soc/mediatek/mtk_sip_svc.h -DCONFIG_MTK_AEE_FEATURE=1 -DCONFIG_MTK_AEE_AED=1 -DCONFIG_MTK_SSC_MODULE=1 -DCONFIG_MTK_SSC_DBG_V2=1
obj-m += mtk-ssc.o mtk-ssc-dbg-v2.o
mtk-ssc-y := ssc_module.o
mtk-ssc-dbg-v2-y := debug/v2/ssc_dbg_v2.o
KB
build_dir "mtk-ssc"

# 8. mtk_heap_debug.ko (from dev_klee; paired with held system_heap + mtk_heap_refill)
w="$BDIR/mtk_heap_debug"; symlink_tree "$SRC/drivers/dma-buf/heaps" "$w"
rm -f "$w/Makefile" "$w/mtk_heap.h"
ln -sf "$SRC/drivers/dma-buf/heaps/mtk_heap_klee.h" "$w/mtk_heap.h"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I$COMMON/drivers/dma-buf/heaps -I$SRC/drivers/iommu -I$SRC/drivers/misc/mediatek/monitor_hang $COMMON_INC -DCONFIG_DEVICE_MODULES_MTK_SMI=1 -include linux/types.h -include $SRC/include/soc/mediatek/smi.h -include $SRC/include/dt-bindings/memory/mtk-memory-port.h -include $SRC/drivers/iommu/mtk_iommu.h -DCONFIG_MTK_AEE_IPANIC=1 -DCONFIG_MTK_HANG_DETECT=1 -DCONFIG_MTK_HANG_DETECT_DB=1 -DCONFIG_MTK_TRUSTED_MEMORY_SUBSYSTEM=1
obj-m += mtk_heap_debug.o
KB
build_dir "mtk_heap_debug"

# 9. mtk_pcie_smt.ko
w="$BDIR/mtk_pcie_smt"; symlink_tree "$SRC/drivers/misc/mediatek/pcie" "$w"
rm -f "$w/Makefile"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) $COMMON_INC -DCONFIG_DEVICE_MODULES_PCIE_MEDIATEK_SMT=1
obj-m += mtk_pcie_smt.o
mtk_pcie_smt-y := mtk_pcie_lib.o mtk_pcie_main.o
KB
build_dir "mtk_pcie_smt"

# 10. pmsr_v3.ko
w="$BDIR/pmsr_v3"; symlink_tree "$SRC/drivers/misc/mediatek/pmsr/v3" "$w"
rm -f "$w/Makefile"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I$SRC/drivers/misc/mediatek/tinysys_scmi -I$SRC/drivers/misc/mediatek/sspm/v3 $COMMON_INC -DCONFIG_MTK_TINYSYS_SCMI=1 -DCONFIG_MTK_TINYSYS_SSPM_SUPPORT=1 -DCONFIG_MTK_TINYSYS_SSPM_V3=1 -DCONFIG_MTK_PMSR=1
obj-m += pmsr_v3.o
KB
build_dir "pmsr_v3"

# 11. trace_mmstat.ko
w="$BDIR/trace_mmstat"; symlink_tree "$SRC/drivers/misc/mediatek/mmstat" "$w"
rm -f "$w/Makefile"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) $COMMON_INC -DCONFIG_MMSTAT_TRACER=1 -DCONFIG_MTK_GPU_SUPPORT=1 -DCONFIG_ZSMALLOC=1
obj-m += trace_mmstat.o
KB
build_dir "trace_mmstat"

# 12. wla-v1.ko + wla-v1-dbg.ko
w="$BDIR/wla"; symlink_tree "$SRC/drivers/misc/mediatek/wla" "$w"
rm -f "$w/Makefile"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I\$(src)/inc -I\$(src)/version/v1 -I\$(src)/wla_fs $COMMON_INC -DCONFIG_MTK_WLA=1
obj-m += wla-v1.o wla-v1-dbg.o
wla-v1-y := version/v1/wla.o version/v1/wla_mon.o
wla-v1-dbg-y := version/v1/wla_dbg_fs.o wla_fs/wla_dbg_sysfs.o wla_fs/wla_dbg_sysfs_procfs.o
KB
# Use actual filenames from wla_fs/Makefile
python3 -c '
import os, re
p = os.path.join("'"$SRC"'", "drivers/misc/mediatek/wla/wla_fs/Makefile")
txt = open(p).read()
objs = re.findall(r"([A-Za-z0-9_-]+\.o)", txt)
objs = ["wla_fs/" + o for o in objs]
kb = open("'"$w"'/Kbuild").read()
kb = kb.replace("wla_fs/wla_dbg_sysfs.o wla_fs/wla_dbg_sysfs_procfs.o", " ".join(objs))
open("'"$w"'/Kbuild", "w").write(kb)
'
build_dir "wla"

# 13. mtk_mbraink.ko (core)
w="$BDIR/mtk_mbraink"; symlink_tree "$SRC/drivers/misc/mediatek/mbraink" "$w"
rm -f "$w/Makefile"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I\$(src)/bridge -I\$(src)/mbraink_auto -I$COMMON/drivers/android -I$SRC/drivers/misc/mediatek/qos -I$SRC/drivers/misc/mediatek/slbc -I$SRC/drivers/misc/mediatek/swpm/inc -I$SRC/drivers/misc/mediatek/power_throttling -I$SRC/drivers/misc/mediatek/lpm/modules/debug/v2 -I$SRC/drivers/misc/mediatek/lpm/modules/include -I$SRC/drivers/media/platform/mtk-vcodec -I$SRC/drivers/misc/mediatek/videocodec/include -I$COMMON/sound/usb -I$SRC/drivers/misc/mediatek/usb $COMMON_INC -DCONFIG_MTK_MBRAINK=1 -DCONFIG_MTK_LOW_POWER_MODULE=1 -DCONFIG_DEVICE_MODULES_VIDEO_MEDIATEK_VCODEC=1
obj-m += mtk_mbraink.o
mtk_mbraink-y := mbraink_power.o mbraink_video.o mbraink_process.o mbraink.o mbraink_memory.o mbraink_gpu.o mbraink_audio.o mbraink_cpufreq.o mbraink_battery.o mbraink_pmu.o mbraink_gps.o mbraink_wifi.o mbraink_usb.o
KB
build_dir "mtk_mbraink"

# Turner MT6991 telemetry. The SPMI provider is built in batch 4.
w="$BDIR/mtk_mbraink_v6991"
symlink_tree "$SRC/drivers/misc/mediatek/mbraink/modules/v6991" "$w"
cat > "$w/Kbuild" <<'KB'
include $(src)/Makefile
ccflags-y += -I$(DEVICE_MODULES_PATH)/include -I$(DEVICE_MODULES_PATH)/drivers/misc/mediatek/include -I$(DEVICE_MODULES_PATH)/drivers/misc/mediatek/include/mt-plat
ccflags-y += -DCONFIG_DEVICE_MODULES_SPMI_MTK_PMIF=1 -DCONFIG_MFD_MTK_SPMI_PMIC=1 -DCONFIG_MTK_FPSGO_V3=1 -DCONFIG_MTK_GPU_SUPPORT=1 -DCONFIG_MTK_LOW_POWER_MODULE=1 -DCONFIG_MTK_SWPM_MODULE=1 -DCONFIG_MTK_MBRAINK=1
ccflags-y += -DCONFIG_MTK_LOW_BATTERY_POWER_THROTTLING=1 -DCONFIG_MTK_BATTERY_OC_POWER_THROTTLING=1 -DCONFIG_DEVICE_MODULES_SCSI_UFS_MEDIATEK=1
KB
build_dir "mtk_mbraink_v6991" CONFIG_MTK_MBRAINK_MT6991=m CONFIG_MTK_SWPM_MODULE=m \
  CONFIG_MTK_GPU_SUPPORT=m CONFIG_MTK_FPSGO_V3=m CONFIG_MTK_SYS_RES_DBG_SUPPORT=m \
  CONFIG_MTK_DVFSRC_MB=m CONFIG_DEVICE_MODULES_SCSI_UFS_MEDIATEK=m


# 15. met.ko (from mod_goya/met_drv_v3; 0 .o_shipped)
w="$BDIR/met"; symlink_tree "$SRC/drivers/misc/mediatek/met_drv_v3" "$w"
build_dir "met" \
  CONFIG_MTK_MET=m \
  CONFIG_MTK_TINYSYS_SSPM_SUPPORT=m \
  CONFIG_MTK_TINYSYS_SSPM_V3=y \
  CONFIG_MTK_TINYSYS_SCMI=m \
  CONFIG_MTK_TINYSYS_MCUPM_SUPPORT=m \
  CONFIG_MTK_GPU_SUPPORT=m \
  CONFIG_MTK_EMI=m \
  CONFIG_MTK_SMMU=m \
  CONFIG_MTK_DRAMC=m \
  CONFIG_MTK_DVFSRC_MET=m \
  CONFIG_MTK_DVFSRC_HELPER=m \
  EXTRA_CFLAGS="$COMMON_INC -DCONFIG_DEVICE_MODULES_MTK_SMI=1 -DCONFIG_MTK_DRAMC=1 -DCONFIG_MTK_DVFSRC_MET=1 -DCONFIG_MTK_DVFSRC_HELPER=1 -include $SRC/include/soc/mediatek/smi.h"

# 16. met_ipi_api.ko, met_scmi_api.ko, met_vcore_api.ko
for api in met_ipi_api met_scmi_api met_vcore_api; do
  w="$BDIR/$api"; symlink_tree "$SRC/drivers/misc/mediatek/met_drv_v3" "$w"
  rm -f "$w/Kbuild" "$w/Makefile"
  cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src)/common -I\$(src)/met_api -I\$(src)/met_api/$api -I$SRC/drivers/misc/mediatek/tinysys_scmi -I$SRC/drivers/misc/mediatek/dvfsrc $COMMON_INC -DCONFIG_MET_MODULE -DMET_PLF_USE -DMET_SSPM -DMET_SCMI -DMET_MCUPM -DMET_GPUEB -DMET_VCOREDVFS -DCONFIG_MTK_DVFSRC_MET=1 -DCONFIG_MTK_DVFSRC_HELPER=1 -DCONFIG_MTK_TINYSYS_SSPM_SUPPORT=1 -DCONFIG_MTK_TINYSYS_SCMI=1
obj-m += $api.o
$api-y := met_api/$api/$api.o
KB
  build_dir "$api"
done

echo ""
# MiCode/Xiaomi_Kernel_OpenSource dijun-v-oss @ 0b426219a9a2
w="$BDIR/millet"; symlink_tree "$SRC/drivers/mihw/millet" "$w"
printf '%s\n' 'ccflags-y += -I$(srctree)/drivers/net/ethernet/intel' 'obj-m += millet_core.o binder_gki.o millet_binder.o millet_hs.o millet_pkg.o millet_sig.o millet_oem_cgroup.o' 'millet_oem_cgroup-y := oem_cgroup.o' > "$w/Kbuild"
build_dir "millet"

# MiCode/Xiaomi_Kernel_OpenSource bixi-v-oss @ 56295df675b9
w="$BDIR/unionpower"; symlink_tree "$SRC/drivers/mihw/unionpower" "$w"
printf '%s\n' 'obj-m += unionpower.o' 'unionpower-y := unionpower_main.o frame_load_monitor.o union_power_ioctl.o' > "$w/Kbuild"
build_dir "unionpower"

w="$BDIR/miwillp"; symlink_tree "$SRC/drivers/mi_net/miwillp" "$w"
# Stable path for FORTIFY diagnostics across checkouts.
cat > "$w/Kbuild" <<'EOF'
ccflags-y += -I$(src) -I$(src)/include -fmacro-prefix-map=$(src)=../vendor/xiaomi/proprietary/miwillp/engine
obj-m += miwill.o miwill_mode_redudancy.o
miwill-y := miwill_core.o miwill_netlink.o minet/minet_core.o
EOF
build_dir "miwillp"

# MiCode dijun-v-oss, slm/stats.c builds sla.ko
w="$BDIR/slm"; symlink_tree "$SRC/drivers/mi_net/slm" "$w"
build_dir "slm"

# MediaTek idle governor, MiCode bsp-goya-v-oss @ 9d0b78972cd4.
w="$BDIR/mhsp"; symlink_tree "$SRC/drivers/misc/mediatek/lpm/governors/MHSP" "$w"
cat > "$w/Kbuild" <<'EOF'
ccflags-y += -I$(src) -I$(DEVICE_MODULES_PATH)/drivers/misc/mediatek/lpm/inc -I$(DEVICE_MODULES_PATH)/include -I$(DEVICE_MODULES_PATH)/include/linux/soc/mediatek -I$(DEVICE_MODULES_PATH)/drivers/misc/mediatek/lpm/modules/include
obj-m += lpm-gov-MHSP.o
lpm-gov-MHSP-y := lpm-mhsp.o
EOF
build_dir "mhsp"

# MiCode shennong-u-oss @ 317e609aa4fb. Use the GKI process/thread iterator.
w="$BDIR/xm_power"; symlink_tree "$SRC/drivers/power/xm_power" "$w"
echo 'obj-m += xm_power.o' > "$w/Kbuild"
build_dir "xm_power"

# Turner uses both standard and Xiaomi UFS tracepoints.
w="$BDIR/ufs-mediatek-dbg"
mkdir -p "$w/vendor"
ln -s "$SRC/drivers/ufs/ufs-mediatek-dbg.c" "$SRC/drivers/ufs/"*.h "$w/"
cat > "$w/Kbuild" <<KB
ccflags-y += -I$SRC/include -I$SRC/drivers/clk/mediatek -I$SRC/drivers/misc/mediatek/include -I$SRC/drivers/misc/mediatek/include/mt-plat -I$SRC/drivers/misc/mediatek/blocktag -I$SRC/drivers/misc/mediatek/power_throttling -I$SRC/drivers/misc/mediatek/include/mt-plat -I\$(src) -I\$(src)/vendor
ccflags-y += -I$COMMON/include/ufs -I$COMMON/include/scsi -I$COMMON/drivers/ufs -I$COMMON/drivers/ufs/core -I$COMMON/drivers/ufs/host -I$COMMON/drivers/devfreq -I$COMMON/drivers/scsi -I$COMMON/kernel -I$COMMON/block
ccflags-y += -DCONFIG_DEVICE_MODULES_SCSI_UFS_MEDIATEK=1 -DCONFIG_MTK_BLOCK_IO_TRACER=1 -DCONFIG_RPMB=1 -DCONFIG_MTK_AEE_FEATURE=1 -DCONFIG_MTK_AEE_IPANIC=1 -DCONFIG_SCSI_UFS_MEDIATEK_DBG=1 -DCONFIG_DEVICE_MODULES_MMC_MTK_PRO=1
ccflags-y += -DCONFIG_MTK_AEE_AED=1 -fmacro-prefix-map=\$(src)=../kernel_device_modules-6.6/drivers/ufs
obj-m += ufs-mediatek-dbg.o
KB
build_dir "ufs-mediatek-dbg"

# MiCode bsp-goya-v-oss. This consumer uses the Global17 scheduler layout.
w="$BDIR/mi_locking"; symlink_tree "$SRC/drivers/misc/xiaomi/mi_locking" "$w"
cat > "$w/Kbuild" <<'EOF'
ccflags-y += -I$(src) -I$(srctree)
ccflags-y += -fmacro-prefix-map=$(src)=../kernel_device_modules-6.6/drivers/misc/xiaomi/mi_locking
obj-m += mi_locking.o
mi_locking-y := locking_main.o holdlock.o holdlock_proc.o waitlock.o waitlock_sort.o
EOF
build_dir "mi_locking"

# MiCode malachite + tanzanite + erhu. The context view is for Turner Global17.
w="$BDIR/mi_memory"; symlink_tree "$SRC/drivers/misc/xiaomi/mi_memory" "$w"
cat > "$w/Kbuild" <<'EOF'
obj-m += mi_memory.o
mi_memory-y := mi_memory_sysfs.o dram_info.o ufs_info.o
ccflags-y += -I$(srctree)/drivers/ufs/core -I$(src) -DCONFIG_MI_ERROR_STATE=1
ccflags-y += -fmacro-prefix-map=$(src)=../kernel_device_modules-6.6/drivers/misc/xiaomi/mi_memory
EOF
build_dir "mi_memory"

# MiCode bixi-v-oss @ 56295df675b9, Turner APP_UX and shrink_slab hook
w="$BDIR/mi_unfairmem"; symlink_tree "$SRC/drivers/staging/mi_mem_engine" "$w"
printf '%s\n' 'obj-m += mi_unfairmem.o' 'mi_unfairmem-y := unfairmem.o' > "$w/Kbuild"
build_dir "mi_unfairmem"

# MiCode/Xiaomi_Kernel_OpenSource bsp-lhasa-x-oss @ b0fd01e5735d
w="$BDIR/minet"; symlink_tree "$SRC/drivers/mi_net/minet" "$w"
printf '%s\n' 'ccflags-y += -I$(src)' 'obj-m += minet.o' 'minet-y := minet_core.o minet_nl.o minet_idletimer.o minet_tc_limiter.o' > "$w/Kbuild"
build_dir "minet"

w="$BDIR/hardwareinfo"; symlink_tree "$SRC/drivers/xiaomi/hardwareinfo" "$w"
echo 'obj-m += hardwareinfo.o' > "$w/Kbuild"
build_dir "hardwareinfo"
# Turner Global17 MPBE from pinned BlockTag sources. Verify the classifier
# against the matching audit before accepting a new compiler or donor.
w="$BDIR/mpbe"
mkdir -p "$w"
recipe="$SRC/experiments/mpbe_turner"
python3 "$recipe/prepare.py" "$w"
patch -s -d "$w" -p1 < "$recipe/turner.diff"
cp "$recipe/Kbuild" "$w/"
build_dir "mpbe"
test -s "$OUT/mpbe.ko"

# MiCode mist-w-oss 828fe3bef1d1 with the Turner fault_around UID bitmap.
w="$BDIR/dynamic_readahead"
mkdir -p "$w"
ln -s "$SRC/mm/dynamic_readahead/dynamic_readahead.c" "$w/"
echo 'obj-m += dynamic_readahead.o' > "$w/Kbuild"
build_dir "dynamic_readahead"
test -s "$OUT/dynamic_readahead.ko"

# Turner Global17. Keep binder_prio after Metis and bind workqueue callbacks later.
for entry in staging/binder_prio misc/xiaomi/scene_swappiness misc/xiaomi/mi_wq_dynamic_priority; do
  name="${entry##*/}"
  w="$BDIR/$name"
  mkdir -p "$w"
  cp "$SRC/drivers/$entry/Kbuild" "$w/"
  find "$SRC/drivers/$entry" -maxdepth 1 -type f \( -name '*.c' -o -name '*.h' \) -exec cp {} "$w/" \;
  build_dir "$name"
done
for name in binder_prio mi_scene_swappiness mi_wq_dynamic_priority; do
  test -s "$OUT/$name.ko"
done

# TURNER_PERF

# Global17 perf_helper (Flare and Tanzanite) and the Turner crash mailbox.
for name in perf_helper crash_module; do
  w="$BDIR/$name"
  mkdir -p "$w"
  cp "$SRC/drivers/misc/xiaomi/$name/"{Kbuild,"$name.c"} "$w/"
  if [[ "$name" == perf_helper ]]; then
    cp "$SRC/drivers/misc/xiaomi/$name/perf_helper.h" "$w/"
  fi
  build_dir "$name"
  test -s "$OUT/$name.ko"
done
echo "=== BATCH 14B (SoC ATF / FHCTL / MET / MBrainK / PWM / WLA / HeapDbg) BUILD SUMMARY ==="
echo "  Modules OK  : $BUILT_OK .ko"
echo "  Groups FAIL : $BUILT_FAIL (${FAIL_LIST[*]:-none})"
echo "  Total .ko in $OUT : $(find "$OUT" -maxdepth 1 -name '*.ko' | wc -l)"
if (( BUILT_FAIL != 0 )); then exit 1; fi
