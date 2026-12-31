#!/usr/bin/env bash
set -euo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
source "$SCRIPT_DIR/env.sh"

DIST="$TURNER_ROOT/out/dist"
PREP="$TURNER_ROOT/out/kbuild_prep"
BDIR="$TURNER_ROOT/out/modules/batch5d_build"
OUT="$TURNER_ROOT/out/modules/batch5d"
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

# 1. Exact 8 still-unported external stock provider .ko (from vendor_boot/vendor_dlkm_a audit)
DEPS=()
for name in aee_aed device-apc-common irq-dbg met mrdump mtk-afe-external mtk_peak_power_budget system_heap; do
  if [ -f "$AUDIT_VB/${name}.ko" ]; then
    DEPS+=("$AUDIT_VB/${name}.ko")
  elif [ -f "$AUDIT_VD/${name}.ko" ]; then
    DEPS+=("$AUDIT_VD/${name}.ko")
  else
    echo "WARN: stock dep ${name}.ko not found"
  fi
done
python3 "$SCRIPT_DIR/gen_stock_dep_symvers.py" --out "$STOCK_SYMVERS" "${DEPS[@]}"

# 2. Merge ported Module.symvers (Batches 1, 3, 4, 5B, 5A, 5C; excluding all 5 STOCK_PREBUILT ref builds)
python3 "$SCRIPT_DIR/merge_symvers.py" \
  --ported-dirs \
    "$TURNER_ROOT/out/modules/batch1_build" \
    "$TURNER_ROOT/out/modules/batch3_build" \
    "$TURNER_ROOT/out/modules/batch4_build" \
    "$TURNER_ROOT/out/modules/batch5b_build" \
    "$TURNER_ROOT/out/modules/batch5a_build" \
    "$TURNER_ROOT/out/modules/batch5c_build" \
  --exclude-dirs ufs-mediatek-mod-ise system_heap mtk-dvfsrc-devfreq mdp_drv_mt6991 mtk-mml \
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
    grep -E "error:|undefined|ERROR:" "$work/build.log" | head -n 18 | sed 's/^/    /' || tail -n 20 "$work/build.log" | sed 's/^/    /'
    BUILT_FAIL=$((BUILT_FAIL + 1))
    FAIL_LIST+=("$name")
  fi
}

COMMON_INC="-I$SRC/include -I$SRC/drivers/misc/mediatek/include -I$SRC/drivers/misc/mediatek/include/mt-plat -Wno-macro-redefined"
HDR_OVR="-include $SRC/include/soc/mediatek/smi.h -include $SRC/include/linux/soc/mediatek/mtk_sip_svc.h -include $SRC/include/dt-bindings/memory/mtk-memory-port.h -include $SRC/include/dt-bindings/memory/mtk-smi-larb-port.h"
RPMSG_OVR="-include $COMMON/include/linux/rpmsg.h -include $SRC/include/linux/rpmsg/mtk_rpmsg.h"

# --- Wave 1: Roots (mtk-hw-semaphore, mtk-mbox, mtk-mbox-mailbox, mtk-scpsys, tinysys-scmi, apu_top, mtk_ccuv) ---

w="$BDIR/mtk-hw-semaphore"; rm -rf "$w"; mkdir -p "$w"
ln -sf "$SRC/drivers/misc/mediatek/hw_sem/"*.c "$w/"
ln -sf "$SRC/drivers/misc/mediatek/hw_sem/"*.h "$w/"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I$SRC/drivers/misc/mediatek/smi $COMMON_INC -DCONFIG_MTK_HW_SEMAPHORE=1 -DCONFIG_DEVICE_MODULES_MTK_SMI=1 -DCONFIG_MTK_SMI_DEBUG=1
obj-m += mtk-hw-semaphore.o
KB
build_dir "mtk-hw-semaphore"

w="$BDIR/mtk-mbox"; rm -rf "$w"; mkdir -p "$w"
ln -sf "$SRC/drivers/soc/mediatek/mtk-mbox.c" "$w/"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I$SRC/drivers/soc/mediatek $COMMON_INC -DCONFIG_MTK_MBOX=1
obj-m += mtk-mbox.o
KB
build_dir "mtk-mbox"

w="$BDIR/mtk-mbox-mailbox"; rm -rf "$w"; mkdir -p "$w"
ln -sf "$SRC/drivers/mailbox/mtk-mbox-mailbox.c" "$w/"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) $HDR_OVR $COMMON_INC -DCONFIG_MTK_TINYSYS_MBOX=1 -DCONFIG_OF_RESERVED_MEM=1
obj-m += mtk-mbox-mailbox.o
KB
build_dir "mtk-mbox-mailbox"

w="$BDIR/mtk-scpsys"; rm -rf "$w"; mkdir -p "$w"
ln -sf "$SRC/drivers/soc/mediatek/mtk-scpsys.c" "$w/"
for f in "$SRC/drivers/soc/mediatek/"*.h; do [ -f "$f" ] && ln -sf "$f" "$w/"; done
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I$SRC/drivers/soc/mediatek -I$SRC/drivers/clk/mediatek -include $SRC/include/dt-bindings/power/mt8192-power.h $HDR_OVR $COMMON_INC -DCONFIG_DEVICE_MODULES_MTK_SCPSYS=1 -DCONFIG_PM=1
obj-m += mtk-scpsys.o
KB
build_dir "mtk-scpsys"

w="$BDIR/tinysys-scmi"; rm -rf "$w"; mkdir -p "$w"
ln -sf "$SRC/drivers/misc/mediatek/tinysys_scmi/"*.c "$w/"
ln -sf "$SRC/drivers/misc/mediatek/tinysys_scmi/"*.h "$w/"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I$COMMON/drivers/firmware/arm_scmi $COMMON_INC -DCONFIG_MTK_TINYSYS_SCMI=1 -DTINYSYS_SCMI_DEBUG
obj-m += tinysys-scmi.o
tinysys-scmi-y := tinysys-scmi-drv.o tinysys.o
KB
build_dir "tinysys-scmi"

# apu_top (apusys/power)
w="$BDIR/apu_top"; rm -rf "$w"; mkdir -p "$w"
cp -rs "$SRC/drivers/misc/mediatek/apusys/power/." "$w/"
rm -f "$w/Makefile" "$w/Kconfig"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I\$(src)/2.5/inc -I\$(src)/3.0/inc -I\$(src)/3.0/inc/platform
ccflags-y += -I$COMMON/drivers/devfreq -I$SRC/drivers/soc/mediatek
ccflags-y += -I$SRC/drivers/misc/mediatek/apusys/include -I$SRC/drivers/misc/mediatek/apusys/debug
ccflags-y += -I$SRC/drivers/misc/mediatek/aee/aed -I$SRC/include/linux/soc/mediatek
ccflags-y += $HDR_OVR $COMMON_INC -DCONFIG_DEVICE_MODULES_MTK_SMI=1 -DCONFIG_MTK_APUSYS_SUPPORT=1 -DCONFIG_MTK_AEE_FEATURE=1
ccflags-y += -DMT6899_PLAT_DATA -DMT6991_PLAT_DATA
obj-m += apu_top.o
apu_top-objs := \\
  2.5/common/apu-clk.o 2.5/common/apu-common.o 2.5/common/apu-regulator.o \\
  2.5/common/apu-rpc.o 2.5/common/apu-of.o 2.5/common/apu-plat.o \\
  2.5/common/apu-driver.o 2.5/common/apu-dbg.o 2.5/common/apu-trace.o \\
  2.5/governor/gov-apusys.o 2.5/governor/gov-user.o 2.5/governor/common.o \\
  2.5/governor/gov-constrain.o 2.5/governor/gov-apusys-pe.o \\
  2.5/devices/dev-freq-core.o 2.5/devices/dev-freq-conn.o 2.5/devices/dev-freq-vpu.o \\
  2.5/devices/dev-freq-mdla.o 2.5/devices/dev-cb.o 2.5/devices/dev-freq-iommu.o 2.5/devices/dev-vb.o \\
  2.5/backward_compatible/apu_power_table.o \\
  3.0/aputop_drv.o 3.0/aputop_rpmsg.o \\
  3.0/platform/mt6899_aputop.o 3.0/platform/mt6899_ao.o 3.0/platform/mt6899_pwr_func.o \\
  3.0/platform/mt6991_aputop.o 3.0/platform/mt6991_pwr_func.o \\
  apu_top_entry.o
KB
build_dir "apu_top"

# mtk_ccuv (micode_mtk_dali)
w="$BDIR/mtk_ccuv"; rm -rf "$w"; mkdir -p "$w"
ln -sf "$SRC/drivers/misc/mediatek/mtkcam/ccusys/"*.c "$w/"
ln -sf "$SRC/drivers/misc/mediatek/mtkcam/ccusys/"*.h "$w/"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I$COMMON/drivers/remoteproc
ccflags-y += -I$SRC/drivers/misc/mediatek/mtk-interconnect -I$SRC/drivers/misc/mediatek/iommu
ccflags-y += -I$SRC/drivers/misc/mediatek/smi -I$SRC/drivers/misc/mediatek/aee/aed
ccflags-y += -I$SRC/drivers/iommu/arm/arm-smmu-v3 -I$SRC/drivers/dma-buf/heaps
ccflags-y += $HDR_OVR $COMMON_INC -DCONFIG_MTK_CCU_RPROC=1 -DCONFIG_MTK_AEE_FEATURE=1 -DCONFIG_MTK_AEE_IPANIC=1 -DCONFIG_DEVICE_MODULES_MTK_SMI=1
obj-m += mtk_ccuv.o
mtk_ccuv-objs := mtk_ccu_isp71.o mtk_ccu_common.o mtk_ccu_ipi.o
KB
build_dir "mtk_ccuv"

# --- Wave 2: mtk_rpmsg_mbox, mtk-scpsys-mt6991-spm, sspm_v3, adsp, apusys ---

w="$BDIR/mtk_rpmsg_mbox"; rm -rf "$w"; mkdir -p "$w"
ln -sf "$SRC/drivers/rpmsg/mtk_rpmsg_mbox.c" "$w/"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I$COMMON/drivers/rpmsg $RPMSG_OVR $COMMON_INC -DCONFIG_RPMSG_MTK=1
obj-m += mtk_rpmsg_mbox.o
KB
build_dir "mtk_rpmsg_mbox"

w="$BDIR/mtk-scpsys-mt6991-spm"; rm -rf "$w"; mkdir -p "$w"
ln -sf "$SRC/drivers/soc/mediatek/mtk-scpsys-mt6991-spm.c" "$w/"
for f in "$SRC/drivers/soc/mediatek/"*.h; do [ -f "$f" ] && ln -sf "$f" "$w/"; done
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I$SRC/drivers/soc/mediatek $COMMON_INC -DCONFIG_DEVICE_MODULES_MTK_SCPSYS=1 -DCONFIG_PM=1
obj-m += mtk-scpsys-mt6991-spm.o
KB
build_dir "mtk-scpsys-mt6991-spm"

w="$BDIR/sspm_v3"; rm -rf "$w"; mkdir -p "$w"
ln -sf "$SRC/drivers/misc/mediatek/sspm/v3/"*.c "$w/"
ln -sf "$SRC/drivers/misc/mediatek/sspm/v3/"*.h "$w/"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I$SRC/drivers/misc/mediatek/tinysys_scmi $COMMON_INC
ccflags-y += -DCONFIG_MTK_TINYSYS_SSPM_SUPPORT=1 -DCONFIG_MTK_TINYSYS_SSPM_V3=1 -DCONFIG_MTK_TINYSYS_SSPM_LOGGER_SUPPORT=1 -DCONFIG_OF_RESERVED_MEM=1 -DCONFIG_PM=1
obj-m += sspm_v3.o
sspm_v3-y := sspm_sysfs.o sspm_helper.o sspm_plt.o sspm_logger_impl.o sspm_timesync.o sspm_reservedmem.o
KB
build_dir "sspm_v3"

w="$BDIR/adsp"; rm -rf "$w"; mkdir -p "$w"
ln -sf "$SRC/drivers/misc/mediatek/adsp/"*.c "$w/"
ln -sf "$SRC/drivers/misc/mediatek/adsp/"*.h "$w/"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I$SRC/drivers/misc/mediatek/adsp/include
ccflags-y += -I$SRC/drivers/misc/mediatek/slbc -I$SRC/drivers/clk/mediatek
ccflags-y += -I$SRC/drivers/misc/mediatek/aee/aed -I$SRC/drivers/misc/mediatek/emi/common
ccflags-y += -I$SRC/include/soc/mediatek -I$SRC/include/linux/soc/mediatek
ccflags-y += $HDR_OVR $COMMON_INC -Wformat
ccflags-y += -DCONFIG_DEVICE_MODULES_MTK_SMI=1 -DCONFIG_MTK_AUDIODSP_SUPPORT=1 -DCONFIG_MTK_AUDIODSP_DEBUG_SUPPORT=1 -DCONFIG_MTK_ADSP_V2=1 -DCONFIG_MTK_USB_OFFLOAD=1
ccflags-y += -DCONFIG_MTK_AEE_FEATURE=1 -DCONFIG_MTK_AEE_IPANIC=1 -DCONFIG_MTK_EMI=1 -DCONFIG_MTK_IRQ_DBG=1 -DCONFIG_DEVAPC_ARCH_MULTI=1 -DCONFIG_MTK_SLBC=1 -DCONFIG_MTK_AEE_AED=1
ccflags-y += -DCONFIG_OF=1 -DCONFIG_OF_RESERVED_MEM=1 -DCONFIG_PM=1 -DCONFIG_PM_WAKELOCKS=1 -DCONFIG_DEBUG_FS=1 -DCONFIG_COMPAT=1
obj-m += adsp.o
adsp-objs := adsp_core.o adsp_fs.o adsp_semaphore.o adsp_logger.o adsp_feature_table.o adsp_timesync.o adsp_awake.o adsp_reserved_mem.o adsp_platform.o adsp_mbox.o adsp_platform_driver.o adsp_excep.o adsp_qos.o adsp_bus_monitor.o adsp_ipic.o adsp_dbg_dump.o adsp_dbg.o
KB
build_dir "adsp"

# apusys (main driver; excludes power/, sapu/, aov/)
APU_ROOT="$SRC/drivers/misc/mediatek/apusys"
w="$BDIR/apusys"; rm -rf "$w"; mkdir -p "$w"
for sub in aps apu_mem apusys_ce apusys_rv core debug devapc edma hw_logger include ipi mdla midware mnoc mvpu pbm secure_mem sw_logger util vpu; do
  cp -rs "$APU_ROOT/$sub" "$w/$sub"
done
# Also symlink power/{2.5,3.0} headers & apu-tag.c only
mkdir -p "$w/power/2.5/common" "$w/power/2.5/inc" "$w/power/3.0/inc"
ln -sf "$APU_ROOT/power/2.5/common/apu-tag.c" "$w/power/2.5/common/apu-tag.c"
cp -rs "$APU_ROOT/power/2.5/inc/." "$w/power/2.5/inc/"
cp -rs "$APU_ROOT/power/3.0/inc/." "$w/power/3.0/inc/"

MDLA_OBJS="$(cd "$APU_ROOT" && find mdla -name '*.c' | sort | sed 's/\.c$/.o/' | tr '\n' ' ')"
cat > "$w/Kbuild" <<KB
APUSYS_VERSION_MIDWARE := 2.0
APUSYS_VERSION_DEBUG := 1.0
APUSYS_VERSION_MNOC := 1.5
APUSYS_VERSION_VPU := 4.5
APUSYS_VERSION_REVISER := 2.0

ccflags-y += -I$APU_ROOT/include -I$APU_ROOT/geniezone/public -I$SRC/drivers/misc/mediatek/geniezone/public
ccflags-y += -I$SRC/include/linux/soc/mediatek -I$SRC/drivers/misc/mediatek/iommu -I$SRC/drivers/misc/mediatek/slbc
ccflags-y += -I$APU_ROOT/debug -I$APU_ROOT/midware/2.0 -I$APU_ROOT/midware/2.0/ap -I$APU_ROOT/midware/2.0/ap/sample
ccflags-y += -I$APU_ROOT/midware/2.0/rv -I$APU_ROOT/midware/2.0/ext -I$APU_ROOT/midware/2.0/cmd -I$APU_ROOT/util
ccflags-y += -I$APU_ROOT/apu_mem -I$APU_ROOT/apu_mem/reviser/2.0/platform -I$APU_ROOT/apu_mem/reviser/2.0/common -I$APU_ROOT/apu_mem/reviser/2.0/platform/v_1_0
ccflags-y += -I$APU_ROOT/apu_mem/apummu/platform -I$APU_ROOT/apu_mem/apummu/common
ccflags-y += -I$APU_ROOT/mnoc/1.5/common -I$APU_ROOT/mnoc/1.5/platform -I$APU_ROOT/mnoc/1.5/utilities -I$APU_ROOT/mnoc/1.5/interface
ccflags-y += -I$SRC/drivers/misc/mediatek/qos
ccflags-y += -I$APU_ROOT/debug/1.0/common -I$APU_ROOT/debug/1.0/interface -I$APU_ROOT/debug/1.0/platform
ccflags-y += -I$APU_ROOT/power/2.5/inc -I$APU_ROOT/power/3.0/inc -I$APU_ROOT/power/3.0/inc/platform
ccflags-y += -I$SRC/drivers/misc/mediatek/pbm -I$APU_ROOT/pbm -I\$(src)/mdla -I\$(src)/vpu/4.5
ccflags-y += -I$APU_ROOT/apusys_rv -I$APU_ROOT/apusys_ce -I$APU_ROOT/apusys_ce/1.0
ccflags-y += -I$APU_ROOT/ipi -I$COMMON/drivers/rpmsg -I$APU_ROOT/sw_logger
ccflags-y += -I$APU_ROOT/mvpu/common -I$APU_ROOT/mvpu/platform/v2 -I$APU_ROOT/mvpu/platform/v2/2.0 -I$APU_ROOT/mvpu/platform/v2/2.5
ccflags-y += -I$APU_ROOT/aps -I$APU_ROOT/hw_logger -I$SRC/drivers/misc/mediatek/aee/aed -I$SRC/drivers/misc/mediatek/scp/include
ccflags-y += $HDR_OVR $COMMON_INC
ccflags-y += -DCONFIG_DEVICE_MODULES_MTK_SMI=1 -DCONFIG_MTK_APUSYS_SUPPORT=1 -DCONFIG_MTK_APUSYS_DEBUG=1 -DCONFIG_MTK_APUSYS_RT_SUPPORT=1
ccflags-y += -DCONFIG_MTK_APUSYS_MDLA_SUPPORT=1 -DCONFIG_MTK_APUSYS_VPU=1 -DCONFIG_MTK_APUSYS_VPU_DEBUG=1 -DCONFIG_MTK_APUSYS_EDMA_SUPPORT=1
ccflags-y += -DCONFIG_MTK_QOS_FRAMEWORK=1 -DCONFIG_FTRACE=1 -DCONFIG_MTK_AEE_FEATURE=1 -DCONFIG_MTK_AEE_IPANIC=1
ccflags-y += -DMT6893_APUSYS_RV_PLAT_DATA -DMT6899_APUSYS_RV_PLAT_DATA -DMT6991_APUSYS_RV_PLAT_DATA
ccflags-y += -DMVPU_V20_PLAT_DATA -DMVPU_V25_PLAT_DATA

obj-m += apusys.o
apusys-objs := core/apusys_core.o \\
  midware/2.0/mdw_mem_drv.o midware/2.0/mdw_mem_rsc.o midware/2.0/mdw_drv.o midware/2.0/mdw_ctx.o \\
  midware/2.0/mdw_dev.o midware/2.0/mdw_ioctl.o midware/2.0/mdw_mem.o midware/2.0/mdw_mem_dma.o \\
  midware/2.0/mdw_mem_aram.o midware/2.0/mdw_mem_pool.o midware/2.0/mdw_cmd.o \\
  midware/2.0/cmd/mdw_cmd_v2.o midware/2.0/cmd/mdw_cmd_v3.o midware/2.0/cmd/mdw_cmd_v4.o midware/2.0/cmd/mdw_cmd_cmn.o \\
  midware/2.0/mdw_cmn.o midware/2.0/mdw_hs.o midware/2.0/mdw_sysfs.o midware/2.0/mdw_dbg.o midware/2.0/mdw_import.o midware/2.0/mdw_util.o \\
  midware/2.0/ap/mdw_ap.o midware/2.0/ap/mdw_ap_cmd.o midware/2.0/ap/mdw_ap_sched.o midware/2.0/ap/mdw_ap_dispr.o \\
  midware/2.0/ap/mdw_ap_queue.o midware/2.0/ap/mdw_ap_queue_deadline.o midware/2.0/ap/mdw_ap_queue_norm.o \\
  midware/2.0/ap/mdw_ap_rsc.o midware/2.0/ap/mdw_ap_tag.o midware/2.0/ap/sample/mdw_sample.o \\
  midware/2.0/rv/mdw_rv.o midware/2.0/rv/mdw_rv_cmd_v2.o midware/2.0/rv/mdw_rv_cmd_v3.o midware/2.0/rv/mdw_rv_cmd_v4.o \\
  midware/2.0/rv/mdw_rv_dev.o midware/2.0/rv/mdw_rv_tag.o midware/2.0/rv/mdw_rv_pb.o \\
  midware/2.0/ext/mdw_ext.o midware/2.0/ext/mdw_ext_ioctl.o midware/2.0/ext/mdw_ext_cmd.o midware/2.0/ext/mdw_ext_hs.o \\
  util/apusys_trace.o util/apu_bmap.o \\
  edma/edma_driver.o edma/edma_dbgfs.o edma/edma_cmd_hnd.o edma/edma_plat_device.o edma/edma_v20.o edma/edma_v30.o edma/edma_rv.o \\
  apu_mem/apu_mem_export.o \\
  apu_mem/reviser/2.0/common/reviser_drv.o apu_mem/reviser/2.0/common/reviser_dbg.o apu_mem/reviser/2.0/common/reviser_export.o \\
  apu_mem/reviser/2.0/common/reviser_import.o apu_mem/reviser/2.0/common/reviser_hw_mgt.o apu_mem/reviser/2.0/common/reviser_mem.o \\
  apu_mem/reviser/2.0/common/reviser_power.o apu_mem/reviser/2.0/common/reviser_table_mgt.o apu_mem/reviser/2.0/common/reviser_remote.o apu_mem/reviser/2.0/common/reviser_remote_cmd.o \\
  apu_mem/reviser/2.0/platform/reviser_device.o apu_mem/reviser/2.0/platform/reviser_plat.o \\
  apu_mem/reviser/2.0/platform/v_1_0/reviser_hw_v1_0.o apu_mem/reviser/2.0/platform/v_1_0/reviser_plat_v1_0.o apu_mem/reviser/2.0/platform/v_1_0/reviser_reg_v1_0.o \\
  apu_mem/reviser/2.0/platform/v_rv/reviser_hw_vrv.o apu_mem/reviser/2.0/platform/v_rv/reviser_plat_vrv.o \\
  apu_mem/apummu/common/apummu_boot.o apu_mem/apummu/common/apummu_rvbt.o apu_mem/apummu/common/apummu_drv.o \\
  apu_mem/apummu/common/apummu_dbg.o apu_mem/apummu/common/apummu_export.o apu_mem/apummu/common/apummu_import.o \\
  apu_mem/apummu/common/apummu_mem.o apu_mem/apummu/common/apummu_remote.o apu_mem/apummu/common/apummu_remote_cmd.o apu_mem/apummu/common/apummu_mgt.o \\
  apu_mem/apummu/platform/apummu_device.o apu_mem/apummu/platform/apummu_plat.o \\
  mnoc/1.5/common/mnoc_drv.o mnoc/1.5/common/mnoc_pmu.o mnoc/1.5/common/mnoc_tag.o mnoc/1.5/common/mnoc_rv.o \\
  mnoc/1.5/platform/mnoc_plat_device.o mnoc/1.5/platform/v1_50/mnoc_hw_v1_50.o mnoc/1.5/platform/v1_51/mnoc_hw_v1_51.o mnoc/1.5/platform/v1_52/mnoc_hw_v1_52.o \\
  mnoc/1.5/utilities/mnoc_util.o mnoc/1.5/common/mnoc_dbg.o mnoc/1.5/common/mnoc_qos.o mnoc/1.5/common/mnoc_qos_sys.o \\
  debug/apu_tags.o debug/apu_tp.o debug/1.0/common/debug_drv.o debug/1.0/platform/debug_plat_device.o debug/1.0/platform/debug_platform.o \\
  power/2.5/common/apu-tag.o pbm/apu_power_budget.o \\
  $MDLA_OBJS \\
  vpu/4.5/vpu_tag.o vpu/4.5/vpu_met.o vpu/4.5/vpu_main.o vpu/4.5/vpu_algo.o vpu/4.5/vpu_cmd.o vpu/4.5/vpu_hw.o \\
  vpu/4.5/vpu_mem.o vpu/4.5/vpu_power.o vpu/4.5/vpu_cfg.o vpu/4.5/vpu_debug.o vpu/4.5/vpu_dump.o \\
  devapc/dapc.o devapc/dapc_cfg.o \\
  apusys_rv/apu_config.o apusys_rv/apu_coredump.o apusys_rv/apu_excep.o apusys_rv/apu_ipi.o apusys_rv/apu_mbox.o \\
  apusys_rv/apu_mem.o apusys_rv/apu_rproc.o apusys_rv/apu_procfs.o apusys_rv/apu_timesync.o apusys_rv/apu_deepidle.o \\
  apusys_rv/apu_regdump.o apusys_rv/apu_debug.o apusys_rv/apusys_rv_tag.o apusys_rv/aov_recovery.o \\
  apusys_rv/1.0/mt6893_plat.o apusys_rv/2.0/mt6899_plat.o apusys_rv/3.0/mt6991_plat.o \\
  apusys_ce/apu_ce_excep.o apusys_ce/1.0/apu_ce_excep_v1.o \\
  ipi/mtk_apu_rpmsg.o sw_logger/sw_logger.o \\
  mvpu/common/mvpu_driver.o mvpu/common/mvpu_plat.o mvpu/common/mvpu_sysfs.o mvpu/common/mvpu_config.o \\
  mvpu/platform/v2/2.0/mvpu20_ipi.o mvpu/platform/v2/2.0/mvpu20_sec.o mvpu/platform/v2/2.0/mvpu20_platdata.o mvpu/platform/v2/2.0/mvpu20_valid.o mvpu/platform/v2/2.0/mvpu20_handler.o \\
  mvpu/platform/v2/2.5/mvpu25_ipi.o mvpu/platform/v2/2.5/mvpu25_sec.o mvpu/platform/v2/2.5/mvpu25_platdata.o mvpu/platform/v2/2.5/mvpu25_valid.o mvpu/platform/v2/2.5/mvpu25_handler.o \\
  aps/aps_driver.o aps/aps_ipi.o aps/aps_sysfs.o \\
  hw_logger/hw_logger.o secure_mem/smmu_device.o
KB
build_dir "apusys"

# --- Wave 3: mtk_tinysys_ipi, mtk-scpsys-mt6991-mmpc, met_sspm_api, adsp-v2 ---

w="$BDIR/mtk_tinysys_ipi"; rm -rf "$w"; mkdir -p "$w"
ln -sf "$SRC/drivers/soc/mediatek/mtk_tinysys_ipi.c" "$w/"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I$SRC/drivers/soc/mediatek $RPMSG_OVR $COMMON_INC -DCONFIG_MTK_IPI=1
obj-m += mtk_tinysys_ipi.o
KB
build_dir "mtk_tinysys_ipi"

w="$BDIR/mtk-scpsys-mt6991-mmpc"; rm -rf "$w"; mkdir -p "$w"
ln -sf "$SRC/drivers/soc/mediatek/mtk-scpsys-mt6991-mmpc.c" "$w/"
for f in "$SRC/drivers/soc/mediatek/"*.h; do [ -f "$f" ] && ln -sf "$f" "$w/"; done
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I$SRC/drivers/soc/mediatek $COMMON_INC -DCONFIG_DEVICE_MODULES_MTK_SCPSYS=1 -DCONFIG_PM=1
obj-m += mtk-scpsys-mt6991-mmpc.o
KB
build_dir "mtk-scpsys-mt6991-mmpc"

MET_DIR="$SRC/drivers/misc/mediatek/met_drv_v3"
w="$BDIR/met_sspm_api"; rm -rf "$w"; mkdir -p "$w"
ln -sf "$MET_DIR/met_api/met_sspm_api/met_sspm_api.c" "$w/"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I$MET_DIR/common -I$MET_DIR/met_api -I$SRC/drivers/misc/mediatek/sspm/v3 -DMET_SSPM $COMMON_INC
obj-m += met_sspm_api.o
KB
build_dir "met_sspm_api"

w="$BDIR/adsp-v2"; rm -rf "$w"; mkdir -p "$w"
ln -sf "$SRC/drivers/misc/mediatek/adsp/v2/"*.c "$w/"
ln -sf "$SRC/drivers/misc/mediatek/adsp/v2/"*.h "$w/" 2>/dev/null || true
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I$SRC/sound/soc/mediatek/common -I$SRC/drivers/misc/mediatek/adsp -I$SRC/drivers/misc/mediatek/adsp/include -I$SRC/drivers/clk/mediatek $COMMON_INC -DCONFIG_MTK_ADSP_V2=1
obj-m += adsp-v2.o
adsp-v2-objs := adsp_driver_v2.o adsp_clk_audio.o
KB
build_dir "adsp-v2"

# --- Wave 4: scp ---
w="$BDIR/scp"; rm -rf "$w"; mkdir -p "$w"
ln -sf "$SRC/drivers/misc/mediatek/scp/rv/"*.c "$w/"
ln -sf "$SRC/drivers/misc/mediatek/scp/rv/"*.h "$w/"
cat > "$w/Kbuild" <<KB
ccflags-y += -DDEBUG_DO -I\$(src) -I$SRC/drivers/misc/mediatek/scp/include -I$SRC/drivers/misc/mediatek/aee/aed -I$SRC/drivers/clk/mediatek -I$SRC/sound/soc/mediatek/common $HDR_OVR $COMMON_INC
ccflags-y += -DCONFIG_DEVICE_MODULES_MTK_SMI=1 -DCONFIG_MTK_TINYSYS_SCP_SUPPORT=1 -DCONFIG_MTK_TINYSYS_SAP_SUPPORT=1 -DCONFIG_MTK_TINYSYS_SCP_LOGGER_SUPPORT=1 -DCONFIG_MTK_AEE_FEATURE=1 -DCONFIG_DEVICE_MODULES_MFD_MT6397=1
ccflags-y += -DCONFIG_OF=1 -DCONFIG_OF_RESERVED_MEM=1 -DCONFIG_PM=1 -DCONFIG_DEBUG_FS=1 -DCONFIG_PROC_FS=1
obj-m += scp.o
scp-y := scp_helper.o scp_excep.o scp_wrapper_ipi.o scp_irq.o scp_logger.o scp_l1c.o scp_scpctl.o scp_chre_manager.o scp_feature_table.o scp_awake.o scp_dvfs.o scp_hwvoter_dbg.o scp_low_pwr_dbg.o scp_mbrain_dbg.o sap.o
KB
build_dir "scp"

# --- Wave 5: apu_aov ---
w="$BDIR/apu_aov"; rm -rf "$w"; mkdir -p "$w"
cp -rs "$APU_ROOT/aov" "$w/aov"
cat > "$w/Kbuild" <<KB
ccflags-y += -I$APU_ROOT/aov -I$APU_ROOT/include -I$APU_ROOT/power/3.0/inc -I$APU_ROOT/ipi -I$APU_ROOT/midware/2.0 -I$APU_ROOT/apusys_rv -I$APU_ROOT/midware/2.0/rv -I$SRC/drivers/misc/mediatek/scp/include -I$SRC/drivers/misc/mediatek/slbc -I$SRC/drivers/iommu/arm/arm-smmu-v3 -I$SRC/include/linux/soc/mediatek $HDR_OVR $COMMON_INC
ccflags-y += -DCONFIG_DEVICE_MODULES_MTK_SMI=1 -DCONFIG_MTK_APUSYS_SUPPORT=1
obj-m += apu_aov.o
apu_aov-objs := aov/aov_init.o aov/plat/v1/aov_rpmsg_v1.o aov/plat/v1/aov_recovery_v1.o aov/plat/v2/aov_mem_service_v2.o aov/plat/v2/aov_recovery_v2.o aov/plat/aov_plat.o
KB
build_dir "apu_aov"

echo ""
echo "=== BATCH 5D BUILD SUMMARY ==="
echo "  Modules OK  : $BUILT_OK .ko"
echo "  Groups FAIL : $BUILT_FAIL (${FAIL_LIST[*]:-none})"
echo "  Total .ko in $OUT : $(find "$OUT" -maxdepth 1 -name '*.ko' | wc -l)"
if (( BUILT_FAIL != 0 )); then exit 1; fi
