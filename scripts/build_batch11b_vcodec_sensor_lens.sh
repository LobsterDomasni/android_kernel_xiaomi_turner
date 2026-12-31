#!/usr/bin/env bash
set -euo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
source "$SCRIPT_DIR/env.sh"

DIST="$TURNER_ROOT/out/dist"
PREP="$TURNER_ROOT/out/kbuild_prep"
BDIR="$TURNER_ROOT/out/modules/batch11b_build"
OUT="$TURNER_ROOT/out/modules/batch11b"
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

# 1. External unported stock provider .ko for Batch 11B (ONLY 3 providers)
DEPS=()
for name in mtk-i3c-i2c-wrap scheduler system_heap; do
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
VC_SRC="$SRC/drivers/media/platform/mtk-vcodec"
VC_INC="-I$VC_SRC -I$SRC/drivers/media/platform/mtk-vcu -I$SRC/drivers/misc/mediatek/sched/eas -I$SRC/drivers/misc/mediatek/trusted_mem -I$SRC/drivers/misc/mediatek/task_turbo $MM_INC $COMMON_INC"

# --- Wave 1 (16 independent 11B modules) ---

# 1. mtk-vcodec-common.ko (dev_goya — NOT klee!)
w="$BDIR/mtk-vcodec-common"; rm -rf "$w"; mkdir -p "$w"
ln -sf "$VC_SRC/"*.c "$VC_SRC/"*.h "$w/"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) $VC_INC -DCONFIG_MTK_TINYSYS_VCP_SUPPORT=1 -DCONFIG_MTK_SCHED_FAST_LOAD_TRACKING=1 -DCONFIG_MTK_SLBC=1 -DCONFIG_INTERCONNECT_MTK_EXTENSION=1 -DCONFIG_VIDEO_MEDIATEK_VCODEC_V2=1 -DCONFIG_DEVICE_MODULES_VIDEO_MEDIATEK_VCODEC=1
obj-m += mtk-vcodec-common.o
mtk-vcodec-common-y := mtk_vcodec_intr.o mtk_vcodec_util.o mtk_vcodec_fence.o
KB
build_dir "mtk-vcodec-common"

# 2. vdec-fmt.ko
w="$BDIR/vdec-fmt"; rm -rf "$w"; mkdir -p "$w"
ln -sf "$SRC/drivers/misc/mediatek/vdec_fmt/"*.c "$SRC/drivers/misc/mediatek/vdec_fmt/"*.h "$w/"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) $MM_INC $COMMON_INC -DCONFIG_MTK_CMDQ_MBOX_EXT=1
obj-m += vdec-fmt.o
vdec-fmt-y := vdec_fmt_driver.o vdec_fmt_pm.o vdec_fmt_dmabuf.o vdec_fmt_sync.o
KB
build_dir "vdec-fmt"

# 3. jpeg-driver.ko
w="$BDIR/jpeg-driver"; rm -rf "$w"; mkdir -p "$w"
ln -sf "$SRC/drivers/misc/mediatek/jpeg/"*.c "$SRC/drivers/misc/mediatek/jpeg/"*.h "$w/"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) $MM_INC $COMMON_INC
obj-m += jpeg-driver.o
jpeg-driver-y := jpeg_drv.o jpeg_dma_buf.o
KB
build_dir "jpeg-driver"

# 4. mtk_jpeg.ko
w="$BDIR/mtk_jpeg"; rm -rf "$w"; mkdir -p "$w"
ln -sf "$SRC/drivers/media/platform/mtk-jpeg/"*.c "$SRC/drivers/media/platform/mtk-jpeg/"*.h "$w/"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I$COMMON/drivers/media/platform/mtk-jpeg $MM_INC $COMMON_INC
obj-m += mtk_jpeg.o
mtk_jpeg-y := mtk_jpeg_core.o mtk_jpeg_dec_hw.o mtk_jpeg_dec_parse.o mtk_jpeg_enc_hw.o
KB
build_dir "mtk_jpeg"

# 5. stmvl53l4.ko
w="$BDIR/stmvl53l4"; rm -rf "$w/vl53l4" "$w/core/src" "$w/core/inc"; mkdir -p "$w/vl53l4" "$w/core/src" "$w/core/inc"
TOF="$SRC/drivers/misc/mediatek/lens/tof"
ln -sf "$TOF/vl53l4/"*.c "$TOF/vl53l4/"*.h "$w/vl53l4/"
ln -sf "$TOF/core/src/"*.c "$TOF/core/src/"*.h "$w/core/src/"
ln -sf "$TOF/core/inc/"*.h "$w/core/inc/"
for f in "$TOF/core/"*.h; do [ -f "$f" ] && ln -sf "$f" "$w/core/"; done
TOF_OBJS="vl53l4/vl53l4.o core/src/vl53lx_api.o core/src/vl53lx_api_core.o core/src/vl53lx_core.o core/src/vl53lx_register_funcs.o core/src/vl53lx_api_preset_modes.o core/src/vl53lx_api_calibration.o core/src/vl53lx_silicon_core.o core/src/vl53lx_nvm.o core/src/vl53lx_api_debug.o core/src/vl53lx_core_support.o core/src/vl53lx_wait.o core/src/vl53lx_nvm_debug.o core/src/vl53lx_platform.o core/src/vl53lx_platform_init.o core/src/vl53lx_platform_ipp.o core/src/vl53lx_platform_log.o core/src/vl53lx_hist_funcs.o core/src/vl53lx_xtalk.o core/src/vl53lx_hist_core.o core/src/vl53lx_dmax.o core/src/vl53lx_hist_algos_gen3.o core/src/vl53lx_hist_algos_gen4.o core/src/vl53lx_hist_char.o core/src/vl53lx_sigma_estimate.o"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src)/core/inc -I\$(src)/core/src -I\$(src)/core -I\$(src)/vl53l4 $COMMON_INC
obj-m += stmvl53l4.o
stmvl53l4-y := $TOF_OBJS
KB
build_dir "stmvl53l4"

# 6. flashlight.ko
w="$BDIR/flashlight"; rm -rf "$w"; mkdir -p "$w"
ln -sf "$SRC/drivers/misc/mediatek/flashlight/"*.c "$SRC/drivers/misc/mediatek/flashlight/"*.h "$w/"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I$SRC/drivers/misc/mediatek/power_throttling -I$SRC/drivers/misc/mediatek/pbm $COMMON_INC -DCONFIG_MTK_FLASHLIGHT_PT -DCONFIG_MTK_FLASHLIGHT_DLPT -DCONFIG_MTK_FLASHLIGHT_PPB -DCONFIG_MTK_FLASHLIGHT_THERMAL -DCONFIG_MTK_LOW_BATTERY_POWER_THROTTLING=1 -DCONFIG_MTK_BATTERY_PERCENT_THROTTLING=1 -DCONFIG_MTK_BATTERY_OC_POWER_THROTTLING=1
obj-m += flashlight.o
flashlight-y := flashlight-core.o flashlight-device.o
KB
build_dir "flashlight"

# 7. camera_af_media.ko
w="$BDIR/camera_af_media"; rm -rf "$w"; mkdir -p "$w"
ln -sf "$SRC/drivers/misc/mediatek/lens/vcm/v4l2/media/"*.c "$SRC/drivers/misc/mediatek/lens/vcm/v4l2/media/"*.h "$w/"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) $COMMON_INC
obj-m += camera_af_media.o
camera_af_media-y := mtk-composite.o
KB
build_dir "camera_af_media"

# 8. camera_eeprom_v4l2.ko (native -DTURNER_CAM, all 39 layouts)
w="$BDIR/camera_eeprom_v4l2"; rm -rf "$w"; mkdir -p "$w/common/v2" "$w/custom/layout"
CC_SRC="$MC/cam_cal/src_v4l2"
ln -sf "$CC_SRC/common/v2/"*.c "$CC_SRC/common/v2/"*.h "$w/common/v2/"
ln -sf "$CC_SRC/custom/"*.c "$CC_SRC/custom/"*.h "$w/custom/"
ln -sf "$CC_SRC/custom/layout/"*.c "$w/custom/layout/"
CC_LAYOUT_OBJS=""
CC_LIST=""
for cf in "$CC_SRC/custom/layout/"*.c; do
  bn="$(basename "$cf" .c)"
  CC_LAYOUT_OBJS+=" custom/layout/${bn}.o"
  if [ -z "$CC_LIST" ]; then
    CC_LIST="E(${bn})"
  else
    CC_LIST+=",E(${bn})"
  fi
done
cat > "$w/Kbuild" <<KB
ccflags-y += -I$SRC/drivers/misc/mediatek/imgsensor/inc -I$MC/cam_cal/inc -I\$(src)/custom -I\$(src)/common/v2 $COMMON_INC -D__XIAOMI_CAMERA__ -DTURNER_CAM -D'CAM_CAL_CONFIG_LIST=$CC_LIST'
obj-m += camera_eeprom_v4l2.o
camera_eeprom_v4l2-y := common/v2/eeprom_driver.o common/v2/eeprom_i2c_common_driver.o common/v2/eeprom_utils.o custom/eeprom_i2c_custom_driver.o custom/cam_cal_list.o custom/xiaomi_cam_cal_config.o custom/cam_cal_config.o $CC_LAYOUT_OBJS
KB
build_dir "camera_eeprom_v4l2"

# 9. imgsensor-glue_isp8.ko
w="$BDIR/imgsensor-glue_isp8"; rm -rf "$w"; mkdir -p "$w"
IS_SRC="$MC/imgsensor/src-isp8"
ln -sf "$IS_SRC/imgsensor-glue/"*.c "$IS_SRC/imgsensor-glue/"*.h "$w/"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I$IS_SRC -I$MC/include -I$MC/imgsensor/inc -I$SRC/drivers/misc/mediatek/imgsensor/inc -I$SRC/drivers/misc/mediatek/i3c_i2c_wrap -I$SRC/drivers/i3c/master $COMMON_INC
obj-m += imgsensor-glue_isp8.o
imgsensor-glue_isp8-y := imgsensor-glue.o
KB
build_dir "imgsensor-glue_isp8"

# 10. dw9781c.ko
w="$BDIR/dw9781c"; rm -rf "$w"; mkdir -p "$w"
ln -sf "$SRC/drivers/misc/mediatek/lens/ois/dw9781c/"*.c "$SRC/drivers/misc/mediatek/lens/ois/dw9781c/"*.h "$w/" 2>/dev/null || ln -sf "$SRC/drivers/misc/mediatek/lens/ois/dw9781c/"*.c "$w/"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I$SRC/drivers/misc/mediatek/sensor/2.0/core $COMMON_INC
obj-m += dw9781c.o
KB
build_dir "dw9781c"

# 11. dw9781d.ko
w="$BDIR/dw9781d"; rm -rf "$w"; mkdir -p "$w"
ln -sf "$SRC/drivers/misc/mediatek/lens/ois/dw9781d/"*.c "$SRC/drivers/misc/mediatek/lens/ois/dw9781d/"*.h "$w/"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I$SRC/drivers/misc/mediatek/sensor/2.0/core -I$SRC/drivers/misc/mediatek/aee/aed $COMMON_INC -DCONFIG_MTK_AEE_FEATURE=1 -DCONFIG_MTK_AEE_AED=1
obj-m += dw9781d.o
KB
build_dir "dw9781d"

# 12-16. VCM modules
for vcm in main_vcm main2_vcm main3_vcm main4_vcm sub_vcm; do
  w="$BDIR/$vcm"; rm -rf "$w"; mkdir -p "$w"
  ln -sf "$SRC/drivers/misc/mediatek/lens/vcm/v4l2/$vcm/"*.c "$w/"
  cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) $COMMON_INC
obj-m += ${vcm}.o
KB
  build_dir "$vcm"
done

echo "--- Re-merging symvers after Wave 1 ---"
merge_all_symvers

# --- Wave 2 (3 modules) ---

# 17. mtk-vcodec-dec-v2.ko
w="$BDIR/mtk-vcodec-dec-v2"; rm -rf "$w"; mkdir -p "$w/vdec" "$w/v2"
ln -sf "$VC_SRC/"*.c "$VC_SRC/"*.h "$w/"
ln -sf "$VC_SRC/vdec/"*.c "$VC_SRC/vdec/"*.h "$w/vdec/"
ln -sf "$VC_SRC/v2/"*.c "$VC_SRC/v2/"*.h "$w/v2/"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I\$(src)/vdec -I\$(src)/v2 $VC_INC -DCONFIG_MTK_TINYSYS_VCP_SUPPORT=1 -DCONFIG_MTK_TINYSYS_VCP_V2_SUPPORT=1 -DCONFIG_VIDEO_MEDIATEK_VCODEC_V2=1 -DCONFIG_DEVICE_MODULES_VIDEO_MEDIATEK_VCODEC=1 -DCONFIG_DEVICE_MODULES_MTK_IOMMU=1 -DCONFIG_DEVICE_MODULES_ARM_SMMU_V3=1 -DCONFIG_MTK_SLBC=1 -DCONFIG_INTERCONNECT_MTK_EXTENSION=1 -DCONFIG_MTK_IOMMU_MISC_DBG=1 -include $SRC/drivers/misc/mediatek/vcp/rv_v2/vcp_helper.h -DCONFIG_MTK_EMI=1 -DCONFIG_MTK_MMDVFS=1
obj-m += mtk-vcodec-dec-v2.o
mtk-vcodec-dec-v2-y := ${global17_vdec_objects:-} vdec/vdec_vcp_if.o mtk_vcodec_dec_drv.o vdec_drv_if.o mtk_vcodec_dec.o mtk_vcodec_dec_pm.o mtk_vcodec_dec_slc.o v2/mtk_vcodec_dec_pm_plat.o v2/vcodec_dvfs.o
KB
build_dir "mtk-vcodec-dec-v2"

# 18. mtk-vcodec-enc-v2.ko
w="$BDIR/mtk-vcodec-enc-v2"; rm -rf "$w"; mkdir -p "$w/venc" "$w/v2"
ln -sf "$VC_SRC/"*.c "$VC_SRC/"*.h "$w/"
ln -sf "$VC_SRC/venc/"*.c "$VC_SRC/venc/"*.h "$w/venc/"
ln -sf "$VC_SRC/v2/"*.c "$VC_SRC/v2/"*.h "$w/v2/"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I\$(src)/venc -I\$(src)/v2 $VC_INC -DCONFIG_MTK_TINYSYS_VCP_SUPPORT=1 -DCONFIG_MTK_TINYSYS_VCP_V2_SUPPORT=1 -DCONFIG_VIDEO_MEDIATEK_VCODEC_V2=1 -DCONFIG_DEVICE_MODULES_VIDEO_MEDIATEK_VCODEC=1 -DCONFIG_DEVICE_MODULES_MTK_IOMMU=1 -DCONFIG_DEVICE_MODULES_ARM_SMMU_V3=1 -DCONFIG_MTK_SLBC=1 -DCONFIG_INTERCONNECT_MTK_EXTENSION=1 -DCONFIG_MTK_IOMMU_MISC_DBG=1 -include $SRC/drivers/misc/mediatek/vcp/rv_v2/vcp_helper.h -DCONFIG_MTK_EMI=1 -DCONFIG_MTK_MMDVFS=1 -DCONFIG_MTK_TRUSTED_MEMORY_SUBSYSTEM=1
obj-m += mtk-vcodec-enc-v2.o
mtk-vcodec-enc-v2-y := ${global17_venc_objects:-} venc/venc_vcp_if.o mtk_vcodec_enc_drv.o venc_drv_if.o mtk_vcodec_enc.o mtk_vcodec_enc_pm.o v2/mtk_vcodec_enc_pm_plat.o v2/vcodec_dvfs.o
KB
build_dir "mtk-vcodec-enc-v2"

# 19. imgsensor_isp8.ko (native turnerov13b10wide + turnerov08f10front)
w="$BDIR/imgsensor_isp8"; rm -rf "$w"
mkdir -p "$w/frame-sync/custom" "$w/virt-sensor" "$w/imgsensor-glue" "$w/common/turnerov13b10wide_mipi_raw" "$w/common/turnerov08f10front_mipi_raw"
ln -sf "$IS_SRC/imgsensor-glue/"*.h "$w/imgsensor-glue/"
for f in "$IS_SRC/"*.c "$IS_SRC/"*.h; do [ -f "$f" ] && ln -sf "$f" "$w/"; done
patch_trace_hdr "$IS_SRC/adaptor-trace.h" "$w/adaptor-trace.h" "$w"
for f in "$IS_SRC/frame-sync/"*.c "$IS_SRC/frame-sync/"*.h; do [ -f "$f" ] && ln -sf "$f" "$w/frame-sync/"; done
for f in "$IS_SRC/frame-sync/custom/"*.c "$IS_SRC/frame-sync/custom/"*.h; do [ -f "$f" ] && ln -sf "$f" "$w/frame-sync/custom/"; done
for f in "$IS_SRC/virt-sensor/"*.c "$IS_SRC/virt-sensor/"*.h; do [ -f "$f" ] && ln -sf "$f" "$w/virt-sensor/"; done
for sdir in turnerov13b10wide_mipi_raw turnerov08f10front_mipi_raw; do
  for f in "$IS_SRC/common/$sdir/"*.c "$IS_SRC/common/$sdir/"*.h; do [ -f "$f" ] && ln -sf "$f" "$w/common/$sdir/"; done
done
IS_OBJS="adaptor-hw.o adaptor-drv.o adaptor-i2c.o adaptor-ctrls.o adaptor-sentest-ctrl.o adaptor-sentest-ioctrl.o adaptor-ioctl.o adaptor-command.o adaptor-common-ctrl.o adaptor-subdrv-ctrl.o adaptor-fsync-ctrls.o adaptor-trace.o adaptor-util.o frame-sync/frame_sync.o frame-sync/frame_sync_algo.o frame-sync/frame_monitor.o frame-sync/frame_sync_util.o frame-sync/frame_sync_console.o frame-sync/sensor_recorder.o frame-sync/hw_sensor_sync_algo.o frame-sync/custom/custom_hw_sync.o virt-sensor/virt-sensor-drv.o common/turnerov13b10wide_mipi_raw/turnerov13b10widemipiraw_Sensor.o common/turnerov08f10front_mipi_raw/turnerov08f10frontmipiraw_Sensor.o"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I\$(src)/frame-sync -I\$(src)/virt-sensor -I$MC -I$MC/include -I$MC/imgsensor/inc -I$SRC/drivers/misc/mediatek/imgsensor/inc -I$SRC/drivers/misc/mediatek/i3c_i2c_wrap -I$SRC/drivers/i3c/master -I$COMMON/drivers/thermal -I$SRC/drivers/misc/mediatek/aee/aed $COMMON_INC -D__XIAOMI_CAMERA__ -D'IMGSENSOR_SUBDRVS=E(turnerov13b10wide_mipi_raw),E(turnerov08f10front_mipi_raw)' -DCONFIG_MTK_AEE_FEATURE=1 -DCONFIG_TRACING=1
obj-m += imgsensor_isp8.o
imgsensor_isp8-y := $IS_OBJS
KB
build_dir "imgsensor_isp8"

echo ""
echo "=== BATCH 11B (VCodec v2 / JPEG / ToF / Flashlight / VCM / OIS / Turner imgsensor+EEPROM) BUILD SUMMARY ==="
echo "  Modules OK  : $BUILT_OK .ko"
echo "  Groups FAIL : $BUILT_FAIL (${FAIL_LIST[*]:-none})"
echo "  Total .ko in $OUT : $(find "$OUT" -maxdepth 1 -name '*.ko' | wc -l)"
if (( BUILT_FAIL != 0 )); then exit 1; fi
