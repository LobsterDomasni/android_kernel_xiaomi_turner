#!/usr/bin/env bash
set -euo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
source "$SCRIPT_DIR/env.sh"

DIST="$TURNER_ROOT/out/dist"
PREP="$TURNER_ROOT/out/kbuild_prep"
BDIR="$TURNER_ROOT/out/modules/batch11a_build"
OUT="$TURNER_ROOT/out/modules/batch11a"
COMMON="$TURNER_AOSP/common"
SRC="$TURNER_ROOT"
MC="$SRC/drivers/misc/mediatek/mtkcam"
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

# 1. External unported stock provider .ko for Batch 11A (ONLY 2 providers)
DEPS=()
for name in mtk_printk_ctrl system_heap; do
  if [ -f "$AUDIT_VB/${name}.ko" ]; then
    DEPS+=("$AUDIT_VB/${name}.ko")
  elif [ -f "$AUDIT_VD/${name}.ko" ]; then
    DEPS+=("$AUDIT_VD/${name}.ko")
  else
    echo "WARN: stock dep ${name}.ko not found"
  fi
done
python3 "$SCRIPT_DIR/gen_stock_dep_symvers.py" --out "$STOCK_SYMVERS" "${DEPS[@]}"

merge_all_symvers() {
  python3 "$SCRIPT_DIR/merge_symvers.py" \
    --ported-dirs \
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
    --stock "$STOCK_SYMVERS" \
    --out "$EXTRA_SYMVERS"
}

merge_all_symvers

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
    grep -E "error:|undefined|ERROR:" "$work/build.log" | head -n 25 | sed 's/^/    /' || tail -n 25 "$work/build.log" | sed 's/^/    /'
    BUILT_FAIL=$((BUILT_FAIL + 1))
    FAIL_LIST+=("$name")
  fi
}

patch_trace_hdr() {
  local src_hdr="$1" dst_hdr="$2" inc_dir="$3"
  rm -f "$dst_hdr"
  sed "s|^#define TRACE_INCLUDE_PATH .*|#define TRACE_INCLUDE_PATH $inc_dir|" "$src_hdr" > "$dst_hdr"
}

HDR_OVR="-DCONFIG_DEVICE_MODULES_MTK_SMI=1 -include $SRC/include/soc/mediatek/smi.h -include $SRC/include/linux/soc/mediatek/mtk_sip_svc.h -include $SRC/include/dt-bindings/memory/mtk-memory-port.h -include $SRC/include/dt-bindings/memory/mtk-smi-larb-port.h"
COMMON_INC="$HDR_OVR -I$SRC/include -I$SRC/include/soc/mediatek -I$SRC/drivers/misc/mediatek/include -I$SRC/drivers/misc/mediatek/include/mt-plat -I$SRC/include/dt-bindings/memory -Wno-macro-redefined -Wno-unused-variable -Wno-unused-function -Wno-unused-but-set-variable -Wno-unused-label -Wno-format -Wno-pointer-sign -Wno-unknown-attributes"
MM_INC="-I$SRC/drivers/misc/mediatek/smi -I$SRC/drivers/misc/mediatek/mmdvfs -I$SRC/drivers/misc/mediatek/mtk-interconnect -I$SRC/drivers/interconnect/mediatek -I$SRC/drivers/misc/mediatek/cmdq/mailbox -I$SRC/drivers/misc/mediatek/iommu -I$SRC/drivers/iommu -I$SRC/drivers/iommu/arm/arm-smmu-v3 -I$SRC/drivers/dma-buf/heaps -I$SRC/drivers/misc/mediatek/slbc -I$SRC/drivers/misc/mediatek/vcp/include -I$SRC/drivers/misc/mediatek/vcp/rv_v2 -I$SRC/drivers/misc/mediatek/aee/aed -I$SRC/drivers/clk/mediatek"

# --- Wave 1 (8 independent 11A modules) ---

# 1. ccd_rpmsg.ko
w="$BDIR/ccd_rpmsg"; rm -rf "$w"; mkdir -p "$w"
ln -sf "$MC/camsys/rpmsg/"*.c "$MC/camsys/rpmsg/"*.h "$w/"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I$COMMON/drivers/rpmsg -I$MC/include $COMMON_INC
obj-m += ccd_rpmsg.o
ccd_rpmsg-y := mtk_ccd_rpmsg.o mtk_ccd_rpmsg_ipi.o
KB
build_dir "ccd_rpmsg"

# 2. mtk_hcp_isp8.ko
w="$BDIR/mtk_hcp_isp8"; rm -rf "$w"; mkdir -p "$w"
ln -sf "$MC/mtk-hcp/isp8/"*.c "$MC/mtk-hcp/isp8/"*.h "$w/"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I$MC/imgsys/imgsys/isp8 -I$MC/imgsys/common -I$MC/imgsys -I$COMMON/include/media $MM_INC $COMMON_INC -DHCP_NEW_DMA_BUF_API
obj-m += mtk_hcp_isp8.o
mtk_hcp_isp8-y := mtk-hcp.o mtk-hcp_isp8.o
KB
build_dir "mtk_hcp_isp8"

# 3. mtk_img_frm_sync.ko
w="$BDIR/mtk_img_frm_sync"; rm -rf "$w"; mkdir -p "$w"
ln -sf "$MC/img_frm_sync/"*.c "$MC/img_frm_sync/"*.h "$w/"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I$MC/imgsys/imgsys/isp8 -I$MC/imgsys/common $MM_INC $COMMON_INC -DNEW_KERNEL_API -DCONFIG_MTK_AEE_FEATURE=1
obj-m += mtk_img_frm_sync.o
mtk_img_frm_sync-y := mtk_imgsys_frm_sync.o mtk_imgsys_frm_sync_isp8.o
KB
build_dir "mtk_img_frm_sync"

# 4. mtk_imgsys_v4l2.ko
w="$BDIR/mtk_imgsys_v4l2"; rm -rf "$w"; mkdir -p "$w"
ln -sf "$MC/imgsys/common/"*.c "$MC/imgsys/common/"*.h "$w/"
patch_trace_hdr "$MC/imgsys/common/mtk_imgsys-trace.h" "$w/mtk_imgsys-trace.h" "$w"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I$MC/mtk-hcp/isp8 -I$MC/imgsys/imgsys/isp8 $MM_INC $COMMON_INC -DMTK_IOVA_SINK2KERNEL -DCONFIG_TRACING=1
obj-m += mtk_imgsys_v4l2.o
mtk_imgsys_v4l2-y := mtk_imgsys-of.o mtk_imgsys-worker.o mtk_imgsys-trace.o mtk_imgsys-v4l2.o
KB
build_dir "mtk_imgsys_v4l2"

# 5. mtk-ipesys-me.ko
w="$BDIR/mtk-ipesys-me"; rm -rf "$w"; mkdir -p "$w"
ln -sf "$MC/mtk-ipesys-me/"*.c "$MC/mtk-ipesys-me/"*.h "$w/"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I$MC/mtk-hcp/isp8 -I$MC/imgsys/common -I$MC/imgsys/imgsys/isp71 $MM_INC $COMMON_INC
obj-m += mtk-ipesys-me.o
KB
build_dir "mtk-ipesys-me"

# 6. mtk-ips-helper.ko
w="$BDIR/mtk-ips-helper"; rm -rf "$w"; mkdir -p "$w"
ln -sf "$SRC/drivers/misc/mediatek/ips/"*.c "$SRC/drivers/misc/mediatek/ips/"*.h "$w/"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) $COMMON_INC
obj-m += mtk-ips-helper.o
mtk-ips-helper-y := ips-helper.o ips-sysfs.o
KB
build_dir "mtk-ips-helper"

# 7. mtk_mae.ko
w="$BDIR/mtk_mae"; rm -rf "$w"; mkdir -p "$w"
ln -sf "$MC/mtk-mae/mtk-mae.c" "$MC/mtk-mae/"*.h "$w/"
for sd in "$MC/mtk-mae/"*/; do [ -d "$sd" ] && ln -sfn "$sd" "$w/$(basename "$sd")"; done
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I$MC/include $MM_INC $COMMON_INC -DMAE_DMA_BUF_UNLOCK_API -DMAE_TF_DUMP_8 -DCONFIG_MTK_CMDQ_MBOX_EXT=1 -DCMDQ_SECURE_SUPPORT -DCMDQ_SECURE_MTEE_SUPPORT
obj-m += mtk_mae.o
mtk_mae-y := mtk-mae.o
KB
build_dir "mtk_mae"

# 8. isp_pspm_ioctl.ko
w="$BDIR/isp_pspm_ioctl"; rm -rf "$w"; mkdir -p "$w"
ln -sf "$MC/isp_pspm/isp_pspm_ioctl/"*.c "$MC/isp_pspm/isp_pspm_ioctl/"*.h "$w/"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I$SRC/drivers/misc/mediatek/swpm/modules/debug/v1/subsys $COMMON_INC -DISP_CSI_PSPM_SUPPORT
obj-m += isp_pspm_ioctl.o
KB
build_dir "isp_pspm_ioctl"

echo "--- Re-merging symvers after Wave 1 ---"
merge_all_symvers

# --- Wave 2 (4 modules) ---

# 9. mtk_ccd_remoteproc.ko
w="$BDIR/mtk_ccd_remoteproc"; rm -rf "$w"; mkdir -p "$w"
ln -sf "$MC/camsys/remoteproc/"*.c "$MC/camsys/remoteproc/"*.h "$w/"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I$COMMON/drivers/remoteproc -I$MC/include -I$MC/camsys/rpmsg $MM_INC $COMMON_INC
obj-m += mtk_ccd_remoteproc.o
mtk_ccd_remoteproc-y := mtk_ccd.o mtk_ccd_mem.o
KB
build_dir "mtk_ccd_remoteproc"

# 10. mtk-cam-isp8.ko
w="$BDIR/mtk-cam-isp8"; rm -rf "$w/mtk_csi_phy_3_0"; mkdir -p "$w/mtk_csi_phy_3_0"
CAM_SRC="$MC/camsys/isp8/cam"
for f in "$CAM_SRC/"*.c "$CAM_SRC/"*.h; do [ -f "$f" ] && ln -sf "$f" "$w/"; done
for f in "$CAM_SRC/mtk_csi_phy_3_0/"*.c "$CAM_SRC/mtk_csi_phy_3_0/"*.h; do [ -f "$f" ] && ln -sf "$f" "$w/mtk_csi_phy_3_0/"; done
patch_trace_hdr "$CAM_SRC/mtk_cam-trace.h" "$w/mtk_cam-trace.h" "$w"
CAM_OBJS="mtk_cam.o mtk_cam-request.o mtk_cam-larb.o mtk_cam-pool.o mtk_cam-job-stagger.o mtk_cam-job.o mtk_cam-job_state.o mtk_cam-job_state_basic.o mtk_cam-job_state_m2m.o mtk_cam-job_state_subsample.o mtk_cam-job_state_mstream.o mtk_cam-job_state_extisp.o mtk_cam-job_state_timeshare.o mtk_cam-job_utils.o mtk_cam-job-subsample.o mtk_cam-job-extisp.o mtk_cam-video.o mtk_cam-fmt_utils.o mtk_cam_vb2-dma-contig.o mtk_cam-seninf-route.o mtk_cam-seninf-drv.o mtk_cam-seninf-event-handle.o mtk_cam-seninf-rproc-ctrl.o mtk_cam-seninf-tsrec-regs.o mtk_cam-seninf-tsrec.o mtk_cam-seninf-ca.o mtk_cam-seninf-pkvm.o mtk_cam-seninf-sentest-ctrl.o mtk_cam-seninf-sentest-ioctrl.o mtk_cam-timesync.o mtk_cam-plat.o mtk_cam-raw.o mtk_cam-qof.o mtk_cam-raw_debug.o mtk_cam-raw_pipeline.o mtk_cam-sv.o mtk_cam-sv_pipeline.o mtk_cam-mraw.o mtk_cam-mraw_pipeline.o mtk_cam-tg-flash.o mtk_cam-ctrl.o mtk_cam-dvfs_qos.o mtk_cam-debug_option.o mtk_cam-debug.o mtk_cam-hsf.o mtk_cam-bwr.o mtk_cam-tuning.o mtk_cam-trace.o mtk_csi_phy_3_0/mtk_cam-seninf-hw_phy_3_0.o mtk_cam-plat-mt6991.o mtk_cam-plat-mt6899.o"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I\$(src)/mtk_csi_phy_3_0 -I$MC -I$MC/include -I$MC/imgsensor/inc -I$MC/imgsensor/src-isp8/frame-sync -I$SRC/drivers/misc/mediatek/imgsensor/inc -I$SRC/drivers/misc/mediatek/swpm/modules/debug/v1 -I$SRC/drivers/misc/mediatek/geniezone/public -I$SRC/drivers/misc/mediatek/trusted_mem -I$SRC/drivers/misc/mediatek/trusted_mem/public -I$SRC/drivers/misc/mediatek/ccu/inc $MM_INC $COMMON_INC -D__XIAOMI_CAMERA__ -DSENSOR_SECURE_MTEE_SUPPORT -DCONFIG_MTK_ENABLE_GENIEZONE=1 -DMTK_CAM_TRACE_SUPPORT -DMTK_CAM_HSF_SUPPORT -DCAMSYS_ISP8_MT6991 -DCAMSYS_ISP8_MT6899 -DMTK_ISP_DYNAMIC_RAW_SUPPORT -DCONFIG_MTK_PRINTK=1 -DCONFIG_MTK_AEE_FEATURE=1 -DCONFIG_MTK_CMDQ_MBOX_EXT=1 -DCONFIG_DEVICE_MODULES_MTK_SMI=1 -DCONFIG_MTK_MMDVFS=1 -DCONFIG_MTK_TRUSTED_MEMORY_SUBSYSTEM=1 -DCONFIG_TRACING=1
obj-m += mtk-cam-isp8.o
mtk-cam-isp8-y := $CAM_OBJS
KB
build_dir "mtk-cam-isp8"

# 11. mtk_imgsys_isp8.ko
w="$BDIR/mtk_imgsys_isp8"; rm -rf "$w/imgsys_modules"; mkdir -p "$w/imgsys_modules"
IMG8_SRC="$MC/imgsys/imgsys/isp8"
for f in "$IMG8_SRC/"*.c "$IMG8_SRC/"*.h; do [ -f "$f" ] && ln -sf "$f" "$w/"; done
for f in "$IMG8_SRC/imgsys_modules/"*.c "$IMG8_SRC/imgsys_modules/"*.h; do [ -f "$f" ] && ln -sf "$f" "$w/imgsys_modules/"; done
IMG8_OBJS="mtk_imgsys-v4l2.o mtk_imgsys-dev.o mtk_imgsys-sys.o mtk_imgsys-isp8.o mtk_imgsys-debug.o imgsys_modules/mtk_imgsys-dip.o imgsys_modules/mtk_imgsys-traw.o imgsys_modules/mtk_imgsys-pqdip.o imgsys_modules/mtk_imgsys-wpe.o imgsys_modules/mtk_imgsys-omc.o imgsys_modules/mtk_imgsys-me.o imgsys_modules/mtk_imgsys-adl.o"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I\$(src)/imgsys_modules -I$MC/mtk-hcp/isp8 -I$MC/imgsys/common -I$MC/imgsys/imgsys/cmdq/isp8 -I$MC/img_frm_sync $MM_INC $COMMON_INC -DNEW_DMA_BUF_API -DIMGSYS_TF_DUMP_8_L -DIMGSYS_TF_DUMP_8_P -DMTK_IOVA_SINK2KERNEL -DMTK_IOVA_NOTCHECK -DCONFIG_MTK_CMDQ_MBOX_EXT=1 -DCONFIG_DEVICE_MODULES_MTK_SMI=1 -DCONFIG_MTK_MMDVFS=1
obj-m += mtk_imgsys_isp8.o
mtk_imgsys_isp8-y := $IMG8_OBJS
KB
build_dir "mtk_imgsys_isp8"

# 12. mtk_mae_isp8.ko
w="$BDIR/mtk_mae_isp8"; rm -rf "$w/isp8"; mkdir -p "$w/isp8"
for f in "$MC/mtk-mae/"*.h; do [ -f "$f" ] && ln -sf "$f" "$w/"; done
for f in "$MC/mtk-mae/isp8/"*.c "$MC/mtk-mae/isp8/"*.h; do [ -f "$f" ] && ln -sf "$f" "$w/isp8/"; done
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I\$(src)/isp8 -I$MC/include $MM_INC $COMMON_INC -DMAE_DMA_BUF_UNLOCK_API -DMAE_TF_DUMP_8 -DCONFIG_MTK_CMDQ_MBOX_EXT=1 -DCMDQ_SECURE_SUPPORT -DCMDQ_SECURE_MTEE_SUPPORT
obj-m += mtk_mae_isp8.o
mtk_mae_isp8-y := isp8/mtk-mae-isp8.o
KB
build_dir "mtk_mae_isp8"

echo "--- Re-merging symvers after Wave 2 ---"
merge_all_symvers

# --- Wave 3 (2 modules) ---

# 13. mtk_aov.ko
w="$BDIR/mtk_aov"; rm -rf "$w/alloc/tlsf"; mkdir -p "$w/alloc/tlsf"
AOV_SRC="$MC/scpsys/mtk-aov"
for f in "$AOV_SRC/"*.c "$AOV_SRC/"*.h; do [ -f "$f" ] && ln -sf "$f" "$w/"; done
for f in "$AOV_SRC/alloc/tlsf/"*.c "$AOV_SRC/alloc/tlsf/"*.h; do [ -f "$f" ] && ln -sf "$f" "$w/alloc/tlsf/"; done
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I\$(src)/alloc/tlsf -I$MC/include -I$SRC/drivers/misc/mediatek/scp/include -I$SRC/drivers/misc/mediatek/geniezone/include -I$SRC/drivers/misc/mediatek/geniezone/public -I$SRC/drivers/misc/mediatek/memory-ssmr -I$SRC/drivers/misc/mediatek/trusted_mem/public -I$SRC/drivers/misc/mediatek/trusted_mem/ssmr $MM_INC $COMMON_INC -DNEW_DMA_BUF_API -DCONFIG_MTK_ENABLE_GENIEZONE=1 -DCONFIG_MTK_TRUSTED_MEMORY_SUBSYSTEM=1 -I$SRC/include/linux/soc/mediatek -DCONFIG_MTK_AEE_FEATURE=1 -DCONFIG_DEVICE_MODULES_MTK_SMI=1 -DCONFIG_TRACING=1
obj-m += mtk_aov.o
mtk_aov-y := mtk-aov-drv.o mtk-aov-core.o mtk-aov-trace.o mtk-aov-aee.o mtk-aov-queue.o mtk-aov-mtee.o mtk-aov-ulposc.o alloc/tlsf/tlsf_alloc.o
KB
build_dir "mtk_aov"

# 14. pda_drv_mt6991.ko
w="$BDIR/pda_drv_mt6991"; rm -rf "$w/isp_8"; mkdir -p "$w/isp_8"
for f in "$MC/mtk-pda/isp_8/"*.c "$MC/mtk-pda/isp_8/"*.h; do [ -f "$f" ] && ln -sf "$f" "$w/isp_8/"; done
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src)/isp_8 -I$MC/camsys/isp8/cam $MM_INC $COMMON_INC -DDMA_BUF_UNLOCKED_API
obj-m += pda_drv_mt6991.o
pda_drv_mt6991-y := isp_8/camera_pda.o isp_8/pda_mt6991.o
KB
build_dir "pda_drv_mt6991"

echo ""
echo "=== BATCH 11A (ISP / Camsys / Imgsys / HCP / MAE / PDA / AOV / CCD) BUILD SUMMARY ==="
echo "  Modules OK  : $BUILT_OK .ko"
echo "  Groups FAIL : $BUILT_FAIL (${FAIL_LIST[*]:-none})"
echo "  Total .ko in $OUT : $(find "$OUT" -maxdepth 1 -name '*.ko' | wc -l)"
if (( BUILT_FAIL != 0 )); then exit 1; fi
