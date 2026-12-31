#!/usr/bin/env bash
set -euo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
source "$SCRIPT_DIR/env.sh"

DIST="$TURNER_ROOT/out/dist"
PREP="$TURNER_ROOT/out/kbuild_prep"
BDIR="$TURNER_ROOT/out/modules/batch5c_build"
OUT="$TURNER_ROOT/out/modules/batch5c"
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

# 1. Exact 16 still-unported external stock provider .ko (from vendor_boot/vendor_dlkm_a audit)
DEPS=()
for name in aee_aed device-apc-common gz_tz_system irq-dbg mmprofile mrdump mtk-hw-semaphore mtk-mbox mtk_ccuv mtk_img_frm_sync mtk_imgsys_v4l2 mtk_mbraink_bridge mtk_sync mtk_tinysys_ipi system_heap tinysys-scmi; do
  if [ -f "$AUDIT_VB/${name}.ko" ]; then
    DEPS+=("$AUDIT_VB/${name}.ko")
  elif [ -f "$AUDIT_VD/${name}.ko" ]; then
    DEPS+=("$AUDIT_VD/${name}.ko")
  else
    echo "WARN: stock dep ${name}.ko not found"
  fi
done
python3 "$SCRIPT_DIR/gen_stock_dep_symvers.py" --out "$STOCK_SYMVERS" "${DEPS[@]}"

# 2. Merge ported Module.symvers (Batches 1, 3, 4, 5B, 5A; excluding STOCK_PREBUILT ref builds)
python3 "$SCRIPT_DIR/merge_symvers.py" \
  --ported-dirs \
    "$TURNER_ROOT/out/modules/batch1_build" \
    "$TURNER_ROOT/out/modules/batch3_build" \
    "$TURNER_ROOT/out/modules/batch4_build" \
    "$TURNER_ROOT/out/modules/batch5b_build" \
    "$TURNER_ROOT/out/modules/batch5a_build" \
  --exclude-dirs ufs-mediatek-mod-ise system_heap mtk-dvfsrc-devfreq \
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

COMMON_INC="-I$SRC/include -I$SRC/drivers/misc/mediatek/include -I$SRC/drivers/misc/mediatek/include/mt-plat -Wno-macro-redefined"
HDR_OVR="-include $SRC/include/soc/mediatek/smi.h -include $SRC/include/linux/soc/mediatek/mtk_sip_svc.h -include $SRC/include/dt-bindings/memory/mtk-memory-port.h -include $SRC/include/dt-bindings/memory/mtk-smi-larb-port.h"

# --- Stage 1: Roots (mtk-icc-core, vcp_status_v2, mtk-mmdvfs-ftrace, mtk-vmm-notifier-mt6991, mtk-vmm-isp71-regulator, mtk_mdpm, mtk-mmdvfs) ---
w="$BDIR/mtk-icc-core"; rm -rf "$w"; mkdir -p "$w"
ln -sf "$SRC/drivers/misc/mediatek/mtk-interconnect/"*.c "$w/"
ln -sf "$SRC/drivers/misc/mediatek/mtk-interconnect/"*.h "$w/" 2>/dev/null || true
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I$COMMON/drivers/interconnect $COMMON_INC -DCONFIG_INTERCONNECT_MTK_EXTENSION=1
obj-m += mtk-icc-core.o
mtk-icc-core-y := core.o
KB
build_dir "mtk-icc-core"

w="$BDIR/vcp_status_v2"; rm -rf "$w"; mkdir -p "$w"
ln -sf "$SRC/drivers/misc/mediatek/vcp/rv_v2/vcp_status.c" "$w/"
for f in "$SRC/drivers/misc/mediatek/vcp/rv_v2/"*.h; do [ -f "$f" ] && ln -sf "$f" "$w/"; done
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I$SRC/drivers/misc/mediatek/vcp/include $COMMON_INC -DCONFIG_MTK_TINYSYS_VCP_V2_SUPPORT=1
obj-m += vcp_status_v2.o
vcp_status_v2-y := vcp_status.o
KB
build_dir "vcp_status_v2"

w="$BDIR/mtk-mmdvfs-ftrace"; rm -rf "$w"; mkdir -p "$w"
for f in "$SRC/drivers/misc/mediatek/mmdvfs/"*.h; do [ -f "$f" ] && ln -sf "$f" "$w/"; done
ln -sf "$SRC/drivers/misc/mediatek/mmdvfs/mtk-mmdvfs-ftrace.c" "$w/"
# Fix TRACE_INCLUDE_PATH if present
for th in "$w/"*.h; do
  if grep -q "^#define TRACE_INCLUDE_PATH" "$th"; then
    base="$(basename "$th")"
    rm -f "$th"
    sed "s|^#define TRACE_INCLUDE_PATH .*|#define TRACE_INCLUDE_PATH $w|" "$SRC/drivers/misc/mediatek/mmdvfs/$base" > "$th"
  fi
done
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I$SRC/drivers/clk/mediatek -I$SRC/drivers/misc/mediatek/mmdebug $COMMON_INC -DCONFIG_MTK_MMDVFS=1
obj-m += mtk-mmdvfs-ftrace.o
KB
build_dir "mtk-mmdvfs-ftrace"

w="$BDIR/mtk-vmm-notifier-mt6991"; rm -rf "$w"; mkdir -p "$w"
ln -sf "$SRC/drivers/misc/mediatek/vmm/mtk-vmm-notifier-mt6991.c" "$w/"
cat > "$w/Kbuild" <<KB
ccflags-y += $COMMON_INC -DCONFIG_MTK_VMM_NOTIFIER_MT6991=1
obj-m += mtk-vmm-notifier-mt6991.o
KB
build_dir "mtk-vmm-notifier-mt6991"

w="$BDIR/mtk-vmm-isp71-regulator"; rm -rf "$w"; mkdir -p "$w"
ln -sf "$SRC/drivers/regulator/mtk-vmm-isp71-regulator.c" "$w/"
for f in "$SRC/drivers/regulator/"*.h; do [ -f "$f" ] && ln -sf "$f" "$w/"; done
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I$COMMON/drivers/regulator -I$SRC/drivers/misc/mediatek/ccu/src/isp6s $COMMON_INC -DCONFIG_REGULATOR_MTK_VMM_ISP71=1
obj-m += mtk-vmm-isp71-regulator.o
KB
build_dir "mtk-vmm-isp71-regulator"

w="$BDIR/mtk_mdpm"; rm -rf "$w"; mkdir -p "$w"
ln -sf "$SRC/drivers/misc/mediatek/mdpm/mtk_mdpm.c" "$w/"
for f in "$SRC/drivers/misc/mediatek/mdpm/"*.h; do [ -f "$f" ] && ln -sf "$f" "$w/"; done
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I$SRC/drivers/misc/mediatek/pbm $COMMON_INC -DCONFIG_MTK_MDPM=1
obj-m += mtk_mdpm.o
KB
build_dir "mtk_mdpm"

w="$BDIR/mtk-mmdvfs"; rm -rf "$w"; mkdir -p "$w"
ln -sf "$SRC/drivers/soc/mediatek/mtk-mmdvfs.c" "$w/"
for f in "$SRC/drivers/soc/mediatek/"*.h; do [ -f "$f" ] && ln -sf "$f" "$w/"; done
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I$COMMON/drivers/soc/mediatek -I$SRC/drivers/misc/mediatek/mmdvfs -I$SRC/drivers/misc/mediatek/mmdebug -I$SRC/drivers/misc/mediatek/mmp -I$SRC/drivers/misc/mediatek/vcp/include -I$SRC/drivers/misc/mediatek/vcp/rv_v2 -I$SRC/drivers/clk/mediatek -I$SRC/drivers/iommu/arm/arm-smmu-v3 $HDR_OVR $COMMON_INC -DCONFIG_MTK_MMDVFS=1 -DCONFIG_DEVICE_MODULES_MTK_SMI=1 -DCONFIG_MMPROFILE=1
obj-m += mtk-mmdvfs.o
KB
build_dir "mtk-mmdvfs"

# --- Stage 2: Core (vcp_v2, mtk-mmdebug-vcp, mtk-cmdq-drv-ext, mtk-mmdvfs-v3, mtk-mmdvfs-debug) ---
w="$BDIR/vcp_v2"; rm -rf "$w"; mkdir -p "$w"
for f in vcp_helper.c vcp_excep.c vcp_irq.c vcp_logger.c vcp_vcpctl.c vcp_feature_table.c vcp_awake.c vcp_hwvoter_dbg.c mmup.c; do
  ln -sf "$SRC/drivers/misc/mediatek/vcp/rv_v2/$f" "$w/"
done
for f in "$SRC/drivers/misc/mediatek/vcp/rv_v2/"*.h; do [ -f "$f" ] && ln -sf "$f" "$w/"; done
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I$SRC/drivers/misc/mediatek/vcp/include -I$SRC/drivers/clk/mediatek -I$SRC/drivers/iommu/arm/arm-smmu-v3 -I$SRC/drivers/dma-buf/heaps -I$SRC/drivers/misc/mediatek/smi -I$SRC/drivers/misc/mediatek/devapc -I$SRC/include/linux/soc/mediatek $HDR_OVR $COMMON_INC -DDEBUG_DO -DCONFIG_MTK_TINYSYS_VCP_V2_SUPPORT=1 -DCONFIG_MTK_AEE_FEATURE=1 -DCONFIG_MTK_AEE_IPANIC=1 -DCONFIG_DEVICE_MODULES_MTK_SMI=1 -DCONFIG_DEVICE_MODULES_MTK_DEVAPC=1 -DCONFIG_MTK_AEE_AED=1 -DCONFIG_DEVAPC_ARCH_MULTI=1
obj-m += vcp_v2.o
vcp_v2-y := vcp_helper.o vcp_excep.o vcp_irq.o vcp_logger.o vcp_vcpctl.o vcp_feature_table.o vcp_awake.o vcp_hwvoter_dbg.o mmup.o
KB
build_dir "vcp_v2"

w="$BDIR/mtk-mmdebug-vcp"; rm -rf "$w"; mkdir -p "$w"
ln -sf "$SRC/drivers/misc/mediatek/mmdebug/mtk-mmdebug-vcp.c" "$w/"
ln -sf "$SRC/drivers/misc/mediatek/mmdebug/mtk-mmdebug-vcp.h" "$w/"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I$SRC/drivers/misc/mediatek/vcp/include -I$SRC/drivers/misc/mediatek/vcp/rv_v2 -I$SRC/drivers/misc/mediatek/vcp/rv -I$SRC/drivers/misc/mediatek/smi $HDR_OVR $COMMON_INC -include $SRC/drivers/misc/mediatek/vcp/rv/vcp_feature_define.h -include $COMMON/include/linux/rpmsg.h -include $SRC/include/linux/rpmsg/mtk_rpmsg.h -DCONFIG_MTK_MMDEBUG=1 -DCONFIG_MTK_TINYSYS_VCP_SUPPORT=1 -DCONFIG_MTK_TINYSYS_VCP_V2_SUPPORT=1 -DCONFIG_MTK_AEE_FEATURE=1 -DCONFIG_DEVICE_MODULES_MTK_SMI=1 -DCONFIG_MTK_AEE_AED=1
obj-m += mtk-mmdebug-vcp.o
KB
build_dir "mtk-mmdebug-vcp"

CMDQ_INC="-I$SRC/drivers/misc/mediatek/cmdq/mailbox -I$SRC/drivers/misc/mediatek/cmdq/virtio -I$SRC/drivers/iommu -I$SRC/drivers/misc/mediatek/iommu -I$SRC/drivers/misc/mediatek/mmp -I$SRC/drivers/misc/mediatek/smi -I$SRC/drivers/iommu/arm/arm-smmu-v3 -I$SRC/drivers/misc/mediatek/vcp/rv_v2 -I$SRC/drivers/misc/mediatek/vcp/include -I$SRC/drivers/misc/mediatek/geniezone/public -I$SRC/drivers/misc/mediatek/geniezone/public/kree -I$SRC/drivers/misc/mediatek/geniezone/public/tz_cross -I$SRC/drivers/misc/mediatek/devapc -I$SRC/include/linux/soc/mediatek $HDR_OVR $COMMON_INC -DCMDQ_DCACHE_INVAL -DCONFIG_MTK_CMDQ_MBOX_EXT=1 -DCONFIG_CMDQ_MMPROFILE_SUPPORT -DCONFIG_MMPROFILE=1 -DCONFIG_MTK_AEE_FEATURE=1 -DCONFIG_MTK_AEE_IPANIC=1 -DCONFIG_DEVICE_MODULES_MTK_SMI=1 -DCONFIG_DEVICE_MODULES_ARM_SMMU_V3=1 -DCONFIG_DEVICE_MODULES_MTK_DEVAPC=1 -DCONFIG_MTK_TINYSYS_VCP_V2_SUPPORT=1 -DCONFIG_MTK_GZ_TZ_SYSTEM=1 -DCONFIG_MTK_GZ_KREE=1 -DCONFIG_MTK_ENABLE_GENIEZONE=1 -DCMDQ_SECURE_SUPPORT -DCMDQ_SECURE_MTEE_SUPPORT -DCMDQ_SECURE_CPR_SUPPORT -DCONFIG_MTK_TINYSYS_VCP_SUPPORT=1"

w="$BDIR/mtk-cmdq-drv-ext"; rm -rf "$w"; mkdir -p "$w"
for f in mtk-cmdq-mailbox-ext.c mtk-cmdq-helper-ext.c cmdq-util.c; do
  ln -sf "$SRC/drivers/misc/mediatek/cmdq/mailbox/$f" "$w/"
done
for f in "$SRC/drivers/misc/mediatek/cmdq/mailbox/"*.h; do [ -f "$f" ] && ln -sf "$f" "$w/"; done
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) $CMDQ_INC -DCONFIG_MTK_AEE_AED=1
obj-m += mtk-cmdq-drv-ext.o
mtk-cmdq-drv-ext-y := mtk-cmdq-mailbox-ext.o mtk-cmdq-helper-ext.o cmdq-util.o
KB
build_dir "mtk-cmdq-drv-ext"

w="$BDIR/mtk-mmdvfs-v3"; rm -rf "$w"; mkdir -p "$w"
ln -sf "$SRC/drivers/soc/mediatek/mtk-mmdvfs-v3.c" "$w/"
for f in "$SRC/drivers/soc/mediatek/"*.h; do [ -f "$f" ] && ln -sf "$f" "$w/"; done
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I$COMMON/drivers/soc/mediatek -I$SRC/drivers/misc/mediatek/mmdvfs -I$SRC/drivers/misc/mediatek/mmdebug -I$SRC/drivers/misc/mediatek/smi -I$SRC/drivers/misc/mediatek/vcp/include -I$SRC/drivers/misc/mediatek/vcp/rv_v2 -I$SRC/drivers/clk/mediatek -I$SRC/drivers/iommu/arm/arm-smmu-v3 $HDR_OVR $COMMON_INC -DCONFIG_MTK_MMDVFS=1 -DCONFIG_MTK_TINYSYS_VCP_V2_SUPPORT=1 -DCONFIG_DEVICE_MODULES_MTK_SMI=1 -include $SRC/drivers/misc/mediatek/vcp/rv/vcp_feature_define.h -include $COMMON/include/linux/rpmsg.h -include $SRC/include/linux/rpmsg/mtk_rpmsg.h -DCONFIG_DEVICE_MODULES_COMMON_CLK_MEDIATEK=1 -DCONFIG_MTK_TINYSYS_VCP_SUPPORT=1 -DCONFIG_MTK_DISP_MMDVFS_INIT_SEQUENCE=1 -DCONFIG_MTK_MMDEBUG=1 -DCONFIG_DEVICE_MODULES_ARM_SMMU_V3=1
obj-m += mtk-mmdvfs-v3.o
KB
build_dir "mtk-mmdvfs-v3"

w="$BDIR/mtk-mmdvfs-debug"; rm -rf "$w"; mkdir -p "$w"
ln -sf "$SRC/drivers/misc/mediatek/mmdvfs/mtk-mmdvfs-debug.c" "$w/"
for f in "$SRC/drivers/misc/mediatek/mmdvfs/"*.h; do [ -f "$f" ] && ln -sf "$f" "$w/"; done
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I$SRC/drivers/clk/mediatek -I$SRC/drivers/misc/mediatek/mmdebug -I$SRC/drivers/misc/mediatek/smi -I$SRC/drivers/misc/mediatek/vcp/include -I$SRC/drivers/misc/mediatek/vcp/rv_v2 -I$SRC/drivers/soc/mediatek $HDR_OVR $COMMON_INC -DCONFIG_MTK_MMDVFS=1 -DCONFIG_MTK_AEE_IPANIC=1 -DCONFIG_DEVICE_MODULES_MTK_SMI=1 -DCONFIG_MTK_TINYSYS_VCP_SUPPORT=1 -DCONFIG_MTK_MMDEBUG=1
obj-m += mtk-mmdvfs-debug.o
KB
build_dir "mtk-mmdvfs-debug"

# --- Stage 3: cmdq children, mminfra, mmqos, mmdvfs-v3-start ---
w="$BDIR/mtk-mmdvfs-v3-start"; rm -rf "$w"; mkdir -p "$w"
ln -sf "$SRC/drivers/misc/mediatek/mmdvfs/mtk-mmdvfs-v3-start.c" "$w/"
for f in "$SRC/drivers/misc/mediatek/mmdvfs/"*.h; do [ -f "$f" ] && ln -sf "$f" "$w/"; done
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I$SRC/drivers/clk/mediatek -I$SRC/drivers/misc/mediatek/mmdebug -I$SRC/drivers/misc/mediatek/smi -I$SRC/drivers/soc/mediatek $HDR_OVR $COMMON_INC -DCONFIG_MTK_MMDVFS=1 -DCONFIG_MTK_TINYSYS_VCP_SUPPORT=1
obj-m += mtk-mmdvfs-v3-start.o
KB
build_dir "mtk-mmdvfs-v3-start"

w="$BDIR/cmdq-platform-mt6991"; rm -rf "$w"; mkdir -p "$w"
ln -sf "$SRC/drivers/misc/mediatek/cmdq/mailbox/cmdq-platform-mt6991.c" "$w/"
for f in "$SRC/drivers/misc/mediatek/cmdq/mailbox/"*.h; do [ -f "$f" ] && ln -sf "$f" "$w/"; done
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) $CMDQ_INC
obj-m += cmdq-platform-mt6991.o
KB
build_dir "cmdq-platform-mt6991"

w="$BDIR/cmdq-sec-drv"; rm -rf "$w"; mkdir -p "$w"
for f in cmdq_sec_mtee.c cmdq_sec_pkvm.c cmdq-sec-mailbox.c cmdq-sec-helper.c; do
  ln -sf "$SRC/drivers/misc/mediatek/cmdq/mailbox/$f" "$w/"
done
for f in "$SRC/drivers/misc/mediatek/cmdq/mailbox/"*.h; do [ -f "$f" ] && ln -sf "$f" "$w/"; done
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) $CMDQ_INC -DCMDQ_SECURE_MTEE_SUPPORT -DCMDQ_SECURE_SUPPORT -DCMDQ_SECURE_CPR_SUPPORT -DCONFIG_MTK_GZ_TZ_SYSTEM=1
obj-m += cmdq-sec-drv.o
cmdq-sec-drv-y := cmdq_sec_mtee.o cmdq_sec_pkvm.o cmdq-sec-mailbox.o cmdq-sec-helper.o
KB
build_dir "cmdq-sec-drv"

w="$BDIR/cmdq-test"; rm -rf "$w"; mkdir -p "$w"
ln -sf "$SRC/drivers/misc/mediatek/cmdq/mailbox/cmdq-test.c" "$w/"
for f in "$SRC/drivers/misc/mediatek/cmdq/mailbox/"*.h; do [ -f "$f" ] && ln -sf "$f" "$w/"; done
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) $CMDQ_INC -DCMDQ_SECURE_MTEE_SUPPORT -DCMDQ_SECURE_SUPPORT -DCMDQ_SECURE_CPR_SUPPORT
obj-m += cmdq-test.o
KB
build_dir "cmdq-test"

w="$BDIR/cmdq_helper_inf"; rm -rf "$w"; mkdir -p "$w"
ln -sf "$SRC/drivers/misc/mediatek/mdp/cmdq_helper_inf.c" "$w/"
for f in "$SRC/drivers/misc/mediatek/mdp/"*.h; do [ -f "$f" ] && ln -sf "$f" "$w/"; done
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I$SRC/drivers/misc/mediatek/cmdq/mailbox -I$SRC/drivers/misc/mediatek/smi -I$SRC/drivers/misc/mediatek/mmdvfs -I$SRC/drivers/misc/mediatek/mtk-interconnect -I$SRC/drivers/misc/mediatek/mmp -I$SRC/drivers/iommu -I$SRC/drivers/misc/mediatek/iommu -I$SRC/drivers/iommu/arm/arm-smmu-v3 -I$SRC/drivers/gpu/drm/mediatek/dpc -I$SRC/drivers/dma-buf/heaps $HDR_OVR $COMMON_INC -DCONFIG_MTK_CMDQ_MBOX_EXT=1 -DCONFIG_MTK_MDP=1 -DCMDQ_AEE_READY -DMET_USER_EVENT_SUPPORT
obj-m += cmdq_helper_inf.o
KB
build_dir "cmdq_helper_inf"

MMINFRA_INC="-I$SRC/drivers/misc/mediatek/smi -I$SRC/drivers/misc/mediatek/cmdq/mailbox -I$SRC/drivers/misc/mediatek/tinysys_scmi -I$SRC/drivers/misc/mediatek/slbc -I$SRC/drivers/misc/mediatek/iommu -I$SRC/drivers/misc/mediatek/vcp/rv_v2 -I$SRC/drivers/misc/mediatek/vcp/include -I$SRC/drivers/clk/mediatek -I$SRC/drivers/misc/mediatek/hw_sem -I$SRC/drivers/iommu -I$SRC/drivers/misc/mediatek/devapc -I$SRC/include/linux/soc/mediatek $HDR_OVR $COMMON_INC -DCONFIG_MTK_MMINFRA=1 -DCONFIG_MTK_CMDQ_MBOX_EXT=1 -DCONFIG_MTK_AEE_FEATURE=1 -DCONFIG_DEVICE_MODULES_MTK_SMI=1 -DCONFIG_DEVICE_MODULES_MTK_DEVAPC=1 -DCONFIG_DEVICE_MODULES_MTK_IOMMU=1 -DCONFIG_MTK_TINYSYS_VCP_V2_SUPPORT=1 -DCONFIG_MTK_TINYSYS_SCMI=1 -DCONFIG_MTK_SLBC=1"
for mod in mtk-mminfra-debug mtk-mminfra-imax; do
  w="$BDIR/$mod"; rm -rf "$w"; mkdir -p "$w"
  ln -sf "$SRC/drivers/misc/mediatek/mminfra/${mod}.c" "$w/"
  for f in "$SRC/drivers/misc/mediatek/mminfra/"*.h; do [ -f "$f" ] && ln -sf "$f" "$w/"; done
  cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) $MMINFRA_INC -DCONFIG_MTK_AEE_AED=1 -DCONFIG_MTK_HW_SEMAPHORE=1 -DCONFIG_MTK_IOMMU_MISC=1 -DCONFIG_MTK_TINYSYS_VCP_SUPPORT=1
obj-m += ${mod}.o
KB
  build_dir "$mod"
done

MMQOS_INC="-I$COMMON/drivers/interconnect -I$SRC/drivers/iommu -I$SRC/drivers/misc/mediatek/mtk-interconnect -I$SRC/drivers/misc/mediatek/qos -I$SRC/drivers/misc/mediatek/vcp/include -I$SRC/drivers/misc/mediatek/vcp/rv_v2 -I$SRC/drivers/misc/mediatek/vcp/rv -I$SRC/drivers/misc/mediatek/mmdvfs -I$SRC/drivers/misc/mediatek/smi -I$SRC/drivers/memory/mediatek $HDR_OVR $COMMON_INC -DCONFIG_INTERCONNECT_MTK_MMQOS_COMMON=1 -DCONFIG_INTERCONNECT_MTK_MMQOS_MT6991=1 -include $SRC/drivers/misc/mediatek/vcp/rv/vcp_feature_define.h -include $COMMON/include/linux/rpmsg.h -include $SRC/include/linux/rpmsg/mtk_rpmsg.h -DCONFIG_MTK_MMQOS_VCP=1 -DCONFIG_MTK_TINYSYS_VCP_SUPPORT=1 -DCONFIG_MTK_TINYSYS_VCP_V2_SUPPORT=1 -DCONFIG_MTK_AEE_IPANIC=1 -DCONFIG_DEVICE_MODULES_MTK_SMI=1 -DCONFIG_MTK_DRAMC=1 -DCONFIG_MTK_EMI=1 -DCONFIG_MTK_MMDVFS=1"
w="$BDIR/mmqos-common"; rm -rf "$w"; mkdir -p "$w"
for f in mmqos-mtk.c mmqos-hrt.c mmqos-test.c mmqos-vcp.c; do
  ln -sf "$SRC/drivers/interconnect/mediatek/$f" "$w/"
done
for f in "$SRC/drivers/interconnect/mediatek/"mmqos*.h; do [ -f "$f" ] && ln -sf "$f" "$w/"; done
for th in "$w/"*events*.h; do
  [ -f "$th" ] || continue
  base="$(basename "$th")"
  if grep -q "^#define TRACE_INCLUDE_PATH" "$th"; then
    rm -f "$th"
    sed "s|^#define TRACE_INCLUDE_PATH .*|#define TRACE_INCLUDE_PATH $w|" "$SRC/drivers/interconnect/mediatek/$base" > "$th"
  fi
done
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) $MMQOS_INC -DCONFIG_INTERCONNECT_MTK_EXTENSION=1
obj-m += mmqos-common.o
mmqos-common-y := mmqos-mtk.o mmqos-hrt.o mmqos-test.o mmqos-vcp.o
KB
build_dir "mmqos-common"

w="$BDIR/mmqos-mt6991"; rm -rf "$w"; mkdir -p "$w"
ln -sf "$SRC/drivers/interconnect/mediatek/mmqos-mt6991.c" "$w/"
for f in "$SRC/drivers/interconnect/mediatek/"mmqos*.h; do [ -f "$f" ] && ln -sf "$f" "$w/"; done
for th in "$w/"*events*.h; do
  [ -f "$th" ] || continue
  base="$(basename "$th")"
  if grep -q "^#define TRACE_INCLUDE_PATH" "$th"; then
    rm -f "$th"
    sed "s|^#define TRACE_INCLUDE_PATH .*|#define TRACE_INCLUDE_PATH $w|" "$SRC/drivers/interconnect/mediatek/$base" > "$th"
  fi
done
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) $MMQOS_INC
obj-m += mmqos-mt6991.o
KB
build_dir "mmqos-mt6991"

# --- Stage 4: mdp_drv_mt6991, mtk-mml, mtk-mml-mt6991, mtk_imgsys_cmdq_isp8 ---
w="$BDIR/mdp_drv_mt6991"; rm -rf "$w"; mkdir -p "$w"
for f in mdp_mt6991.c mdp_driver.c mdp_ioctl_ex.c mdp_common.c cmdq_record.c cmdq_virtual.c cmdq_device.c mdp_event_common.c cmdq_subsys_common.c cmdq_helper_ext.c cmdq_mmp.c mdp_fence.c mdp_dpc.c; do
  ln -sf "$SRC/drivers/misc/mediatek/mdp/$f" "$w/"
done
for f in "$SRC/drivers/misc/mediatek/mdp/"*.h; do [ -f "$f" ] && ln -sf "$f" "$w/"; done
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I$SRC/drivers/misc/mediatek/smi -I$SRC/drivers/misc/mediatek/mmdvfs -I$SRC/drivers/misc/mediatek/mtk-interconnect -I$SRC/drivers/misc/mediatek/mmp -I$SRC/drivers/iommu -I$SRC/drivers/misc/mediatek/iommu -I$SRC/drivers/iommu/arm/arm-smmu-v3 -I$SRC/drivers/gpu/drm/mediatek/dpc -I$SRC/drivers/misc/mediatek/cmdq/mailbox -I$SRC/drivers/dma-buf/heaps -I$SRC/drivers/misc/mediatek/vcp/include -I$SRC/drivers/misc/mediatek/vcp/rv_v2 $HDR_OVR $COMMON_INC -DCONFIG_MTK_MDP=1 -DCONFIG_MTK_CMDQ_MBOX_EXT=1 -DCMDQ_AEE_READY -DMET_USER_EVENT_SUPPORT -DCMDQ_LARGE_MAX_FIRSTERROR_BUFFER -DCONFIG_MMPROFILE=1 -DCONFIG_MTK_AEE_FEATURE=1 -DCONFIG_DEVICE_MODULES_MTK_SMI=1 -DCONFIG_MTK_MMDVFS=1 -DCONFIG_MTK_AEE_AED=1 -DCONFIG_INTERCONNECT_MTK_EXTENSION=1 -DCONFIG_MTK_TINYSYS_VCP_SUPPORT=1 -DCONFIG_DEVICE_MODULES_ARM_SMMU_V3=1
obj-m += mdp_drv_mt6991.o
mdp_drv_mt6991-y := mdp_mt6991.o mdp_driver.o mdp_ioctl_ex.o mdp_common.o cmdq_record.o cmdq_virtual.o cmdq_device.o mdp_event_common.o cmdq_subsys_common.o cmdq_helper_ext.o cmdq_mmp.o mdp_fence.o mdp_dpc.o
KB
build_dir "mdp_drv_mt6991"

MML_INC="-I$SRC/drivers/gpu/drm/mediatek/mediatek_v2 -I$SRC/drivers/gpu/drm/mediatek/dpc -I$SRC/drivers/devfreq -I$SRC/drivers/dma-buf/heaps -I$SRC/drivers/misc/mediatek/mmdvfs -I$SRC/drivers/misc/mediatek/smi -I$SRC/drivers/iommu -I$SRC/drivers/misc/mediatek/mtk-interconnect -I$SRC/drivers/misc/mediatek/cmdq/mailbox -I$SRC/drivers/misc/mediatek/slbc -I$SRC/drivers/misc/mediatek/mmp -I$SRC/drivers/misc/mediatek/tinysys_scmi -I$SRC/drivers/iommu/arm/arm-smmu-v3 -I$SRC/drivers/media/platform/mtk-vcodec -I$SRC/drivers/misc/mediatek/sync -I$SRC/drivers/misc/mediatek/vcp/include -I$SRC/drivers/misc/mediatek/vcp/rv_v2 -I$SRC/drivers/misc/mediatek/mme $HDR_OVR $COMMON_INC -DMML_DL_SUPPORT -DMML_STASH_SUPPORT -DMML_IR_SUPPORT -DCONFIG_MTK_MML=1 -DCONFIG_MMPROFILE=1 -DCONFIG_MTK_CMDQ_MBOX_EXT=1 -DCONFIG_MTK_AEE_FEATURE=1 -DCONFIG_DEVICE_MODULES_MTK_SMI=1 -DCONFIG_MTK_SLBC=1 -DCONFIG_MTK_TINYSYS_SCMI=1 -DCONFIG_MTK_MMDVFS=1 -DCONFIG_MTK_AEE_AED=1 -DCONFIG_INTERCONNECT_MTK_EXTENSION=1 -DCONFIG_MTK_TINYSYS_VCP_SUPPORT=1 -DCONFIG_DEVICE_MODULES_ARM_SMMU_V3=1"
w="$BDIR/mtk-mml"; rm -rf "$w"; mkdir -p "$w"
MML_OBJS="mtk-mml-monitor.o mtk-mml-driver.o mtk-mml-core.o mtk-mml-tile.o mtk-mml-pq-core.o mtk-mml-adaptor.o mtk-mml-drm-adaptor.o mtk-mml-dle-adaptor.o mtk-mml-m2m-adaptor.o mtk-mml-buf.o mtk-mml-sys.o tile_core.o tile_mdp_func.o DpTileScaler.o mtk-mml-aal.o mtk-mml-color.o mtk-mml-fg.o mtk-mml-fg-fw.o mtk-mml-hdr.o mtk-mml-mutex.o mtk-mml-rdma.o mtk-mml-rsz.o mtk-mml-rsz-fw.o mtk-mml-pq-rdma.o mtk-mml-pq-birsz.o mtk-mml-pq-birsz-fw.o mtk-mml-tcc.o mtk-mml-tdshp.o mtk-mml-wrot.o mtk-mml-rrot.o mtk-mml-merge.o mtk-mml-c3d.o mtk-mml-dpc.o mtk-mml-scmi.o mtk-mml-mmp.o"
for o in $MML_OBJS; do
  ln -sf "$SRC/drivers/gpu/drm/mediatek/mml/${o%.o}.c" "$w/"
done
ln -sf "$SRC/drivers/gpu/drm/mediatek/mml/mtk-mml-tp-mt6991.c" "$w/"
for f in "$SRC/drivers/gpu/drm/mediatek/mml/"*.h; do [ -f "$f" ] && ln -sf "$f" "$w/"; done
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) $MML_INC
obj-m += mtk-mml.o mtk-mml-mt6991.o
mtk-mml-y := $MML_OBJS
mtk-mml-mt6991-y := mtk-mml-tp-mt6991.o
KB
build_dir "mtk-mml"

# mtk_imgsys_cmdq_isp8 (micode_mtk_dali)
IMG_BASE="$SRC/drivers/misc/mediatek/mtkcam"
w="$BDIR/mtk_imgsys_cmdq_isp8"; rm -rf "$w"; mkdir -p "$w"
for f in mtk_imgsys-cmdq.c mtk_imgsys-cmdq-plat.c mtk_imgsys-cmdq-qof.c mtk_imgsys-cmdq-dvfs.c mtk_imgsys-cmdq-hwqos.c mtk_imgsys-cmdq-qos.c mtk_imgsys_cmdq_token.c; do
  ln -sf "$IMG_BASE/imgsys/imgsys/cmdq/isp8/$f" "$w/"
done
for f in "$IMG_BASE/imgsys/imgsys/cmdq/isp8/"*.h; do [ -f "$f" ] && ln -sf "$f" "$w/"; done
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I$IMG_BASE/mtk-hcp -I$IMG_BASE/img_frm_sync -I$IMG_BASE/imgsys/common -I$IMG_BASE/imgsys/imgsys/isp8 -I$SRC/drivers/misc/mediatek/cmdq/mailbox -I$SRC/drivers/misc/mediatek/mtk-interconnect -I$SRC/drivers/misc/mediatek/smi -I$SRC/drivers/iommu -I$SRC/drivers/misc/mediatek/iommu -I$SRC/include/soc/mediatek -I$SRC/drivers/misc/mediatek/vcp/include -I$SRC/drivers/misc/mediatek/vcp/rv_v2 -I$SRC/drivers/misc/mediatek/mbraink -I$SRC/drivers/misc/mediatek/mbraink/bridge -I$SRC/drivers/misc/mediatek/mmdvfs $HDR_OVR $COMMON_INC -DMTK_IOVA_SINK2KERNEL -DMTK_IOVA_NOTCHECK -DCFG_SUPPORT_MBRAIN=1 -DCONFIG_MTK_CMDQ_MBOX_EXT=1 -DCONFIG_MTK_AEE_FEATURE=1 -DCONFIG_DEVICE_MODULES_MTK_SMI=1 -DCONFIG_MTK_MMDVFS=1 -DCMDQ_SECURE_SUPPORT -DCMDQ_SECURE_MTEE_SUPPORT
obj-m += mtk_imgsys_cmdq_isp8.o
mtk_imgsys_cmdq_isp8-y := mtk_imgsys-cmdq.o mtk_imgsys-cmdq-plat.o mtk_imgsys-cmdq-qof.o mtk_imgsys-cmdq-dvfs.o mtk_imgsys-cmdq-hwqos.o mtk_imgsys-cmdq-qos.o mtk_imgsys_cmdq_token.o
KB
build_dir "mtk_imgsys_cmdq_isp8"

echo ""
echo "=== BATCH 5C BUILD SUMMARY ==="
echo "  Modules OK  : $BUILT_OK .ko"
echo "  Groups FAIL : $BUILT_FAIL (${FAIL_LIST[*]:-none})"
echo "  Total .ko in $OUT : $(find "$OUT" -maxdepth 1 -name '*.ko' | wc -l)"
if (( BUILT_FAIL != 0 )); then exit 1; fi
