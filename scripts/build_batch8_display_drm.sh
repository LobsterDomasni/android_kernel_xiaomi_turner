#!/usr/bin/env bash
set -euo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
source "$SCRIPT_DIR/env.sh"

DIST="$TURNER_ROOT/out/dist"
PREP="$TURNER_ROOT/out/kbuild_prep"
BDIR="$TURNER_ROOT/out/modules/batch8_build"
OUT="$TURNER_ROOT/out/modules/batch8"
COMMON="$TURNER_AOSP/common"
SRC="$TURNER_ROOT"
AUDIT_VB="$TURNER_AUDIT/vendor_boot/ramdisk0/lib/modules"
AUDIT_VD="$TURNER_AUDIT/dlkm/vendor_dlkm_a/lib/modules"
STOCK_SYMVERS="$BDIR/stock_deps.symvers"
EXTRA_SYMVERS="$BDIR/extra.symvers"

if [ ! -f "$PREP/scripts/mod/modpost" ]; then
  echo "ERROR: $PREP not prepared."
  exit 1
fi

mkdir -p "$BDIR" "$OUT"
rm -f "$OUT"/*.ko

# 1. External unported stock provider .ko for Batch 8 (ONLY 4 unported providers)
DEPS=()
for name in mediatek-drm system_heap met mtk_printk_ctrl; do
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
      "$TURNER_ROOT/out/modules/batch8_build" \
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
      "$TURNER_ROOT/out/modules/batch7a_build" \
      "$TURNER_ROOT/out/modules/batch7b_build" \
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

BUILT_OK=0
BUILT_FAIL=0
FAIL_LIST=()

build_dir() {
  local name="$1"
  local work="$BDIR/$name"
  shift
  local mpath="$work"
  echo "=== [$name] ==="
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
    grep -E "error:|undefined|ERROR:" "$work/build.log" | head -n 20 | sed 's/^/    /' || tail -n 20 "$work/build.log" | sed 's/^/    /'
    BUILT_FAIL=$((BUILT_FAIL + 1))
    FAIL_LIST+=("$name")
  fi
}

COMMON_INC="-I$SRC/include -I$SRC/drivers/misc/mediatek/include -I$SRC/drivers/misc/mediatek/include/mt-plat -Wno-macro-redefined -Wno-unused-variable -Wno-unused-function -Wno-unused-but-set-variable"
HDR_OVR="-include $SRC/include/soc/mediatek/smi.h -include $SRC/include/linux/soc/mediatek/mtk_sip_svc.h -include $SRC/include/dt-bindings/memory/mtk-memory-port.h -include $SRC/include/dt-bindings/memory/mtk-smi-larb-port.h"
PANEL_FLAGS="-DCONFIG_MI_DISP=1 -DCONFIG_MI_DISP_ESD_CHECK=1 -DCONFIG_MI_DISP_VDO_AOD=1 -DCONFIG_MTK_CMDQ_MBOX_EXT=1 -DCMDQ_SECURE_SUPPORT -DCMDQ_SECURE_MTEE_SUPPORT -DCMDQ_SECURE_CPR_SUPPORT -DCONFIG_MTK_TINYSYS_VCP_SUPPORT=1"
DISP_V2="$SRC/drivers/gpu/drm/mediatek/mediatek_v2"
DPC_DIR="$SRC/drivers/gpu/drm/mediatek/dpc"
DPC_V2="$DPC_DIR/dpc_v2"

# --- Wave 1 (7 root modules) ---

w="$BDIR/aw37004-regulator"; rm -rf "$w"; mkdir -p "$w"
ln -sf "$SRC/drivers/regulator/aw37004-regulator.c" "$w/"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) $COMMON_INC
obj-m += aw37004-regulator.o
KB
build_dir "aw37004-regulator"

w="$BDIR/leds-ktz8866"; rm -rf "$w"; mkdir -p "$w"
ln -sf "$SRC/drivers/gpu/drm/panel/leds-ktz8866.c" "$w/"
for f in "$SRC/drivers/gpu/drm/panel/"*.h; do [ -f "$f" ] && ln -sf "$f" "$w/"; done
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) $COMMON_INC
obj-m += leds-ktz8866.o
KB
build_dir "leds-ktz8866"

w="$BDIR/leds-mtk"; rm -rf "$w"; mkdir -p "$w"
ln -sf "$SRC/drivers/leds/leds-mtk.c" "$SRC/drivers/leds/leds-mtk.h" "$w/"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I$SRC/drivers/leds -I$SRC/drivers/misc/mediatek/power_throttling -I$SRC/drivers/misc/mediatek/flashlight -I$SRC/drivers/video/backlight -I$COMMON/drivers/power/supply $COMMON_INC -DCONFIG_LEDS_MT_BRIGHTNESS_HW_CHANGED=1 -DCONFIG_MTK_BATTERY_PERCENT_THROTTLING=1 -DCONFIG_MTK_CMDQ_MBOX_EXT=1
obj-m += leds-mtk.o
KB
build_dir "leds-mtk"

w="$BDIR/mtk_disp_notify"; rm -rf "$w"; mkdir -p "$w"
ln -sf "$DISP_V2/mtk_disp_notify.c" "$DISP_V2/mtk_disp_notify.h" "$DISP_V2/mtk_log.h" "$w/"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I$DISP_V2 $COMMON_INC
obj-m += mtk_disp_notify.o
KB
build_dir "mtk_disp_notify"

w="$BDIR/mtk_panel_ext"; rm -rf "$w"; mkdir -p "$w"
ln -sf "$DISP_V2/mtk_panel_ext.c" "$DISP_V2/mtk_panel_ext.h" "$w/"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I$DISP_V2 -I$DISP_V2/mi_disp $COMMON_INC $PANEL_FLAGS
obj-m += mtk_panel_ext.o
KB
build_dir "mtk_panel_ext"

w="$BDIR/pwm-mtk-disp"; rm -rf "$w"; mkdir -p "$w"
ln -sf "$SRC/drivers/pwm/pwm-mtk-disp.c" "$w/"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) $COMMON_INC
obj-m += pwm-mtk-disp.o
KB
build_dir "pwm-mtk-disp"

w="$BDIR/mtk-composite"; rm -rf "$w"; mkdir -p "$w"
ln -sf "$SRC/drivers/misc/mediatek/flashlight/mtk-composite.c" "$SRC/drivers/misc/mediatek/flashlight/"*.h "$w/"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I$SRC/drivers/misc/mediatek/power_throttling -I$SRC/drivers/misc/mediatek/pbm $COMMON_INC
obj-m += mtk-composite.o
KB
build_dir "mtk-composite"

echo "--- Re-merging symvers after Wave 1 ---"
merge_all_symvers

# --- Wave 2 (4 mid-tier & linked DPC provider modules) ---

w="$BDIR/rt4831a_drv"; rm -rf "$w"; mkdir -p "$w"
ln -sf "$SRC/drivers/misc/mediatek/gate_ic/rt4831a_drv.c" "$SRC/drivers/misc/mediatek/gate_ic/"*.h "$w/"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I$SRC/drivers/leds $COMMON_INC -DCONFIG_LEDS_MTK_MODULE=1
obj-m += rt4831a_drv.o
KB
build_dir "rt4831a_drv"

DPC_INC="-I$DPC_V2 -I$DPC_DIR -I$SRC/drivers/gpu/drm/mediatek/mml -I$SRC/drivers/misc/mediatek/mdp -I$DISP_V2 -I$SRC/drivers/misc/mediatek/cmdq/mailbox -I$SRC/drivers/misc/mediatek/mmp -I$SRC/drivers/misc/mediatek/mmdvfs -I$SRC/drivers/misc/mediatek/smi -I$SRC/drivers/soc/mediatek -I$SRC/drivers/clk/mediatek -I$SRC/drivers/misc/mediatek/vcp/rv_v2 -I$SRC/drivers/misc/mediatek/vcp/include -I$SRC/drivers/misc/mediatek/aee/aed -I$SRC/drivers/misc/mediatek/mme $COMMON_INC -DDISP_VIDLE_ENABLE -DCONFIG_MTK_CMDQ_MBOX_EXT=1 -DCONFIG_MTK_AEE_FEATURE=1 -DCONFIG_MMPROFILE=1 -DCONFIG_MTK_MMDVFS=1 -DCONFIG_DEVICE_MODULES_MTK_SMI=1 -DCONFIG_MTK_TINYSYS_VCP_SUPPORT=1 -DCONFIG_MTK_AEE_AED=1"

w="$BDIR/mtk_vdisp_v2"; rm -rf "$w"; mkdir -p "$w"
ln -sf "$DPC_V2/mtk_vdisp.c" "$DPC_V2/mtk_vdisp_avs.c" "$DPC_V2/"*.h "$w/"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) $DPC_INC -DCONFIG_MI_DISP=1 -I$DISP_V2/mi_disp
obj-m += mtk_vdisp_v2.o
mtk_vdisp_v2-y := mtk_vdisp.o mtk_vdisp_avs.o
KB
build_dir "mtk_vdisp_v2"

# NOTE: Named mdp_drv_mt6991-b8 and mtk-mml-b8 so --exclude-dirs excludes ONLY
# the stale batch5c_build/{mdp_drv_mt6991,mtk-mml} ref builds while keeping
# these fresh linked DPC providers in merge_symvers.py!
w="$BDIR/mdp_drv_mt6991-b8"; rm -rf "$w"; mkdir -p "$w"
for f in mdp_mt6991.c mdp_driver.c mdp_ioctl_ex.c mdp_common.c cmdq_record.c cmdq_virtual.c cmdq_device.c mdp_event_common.c cmdq_subsys_common.c cmdq_helper_ext.c cmdq_mmp.c mdp_fence.c mdp_dpc.c; do
  ln -sf "$SRC/drivers/misc/mediatek/mdp/$f" "$w/"
done
for f in "$SRC/drivers/misc/mediatek/mdp/"*.h; do [ -f "$f" ] && ln -sf "$f" "$w/"; done
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I$SRC/drivers/misc/mediatek/smi -I$SRC/drivers/misc/mediatek/mmdvfs -I$SRC/drivers/misc/mediatek/mtk-interconnect -I$SRC/drivers/misc/mediatek/mmp -I$SRC/drivers/iommu -I$SRC/drivers/misc/mediatek/iommu -I$SRC/drivers/iommu/arm/arm-smmu-v3 -I$DPC_DIR -I$SRC/drivers/misc/mediatek/cmdq/mailbox -I$SRC/drivers/dma-buf/heaps -I$SRC/drivers/misc/mediatek/vcp/include -I$SRC/drivers/misc/mediatek/vcp/rv_v2 $HDR_OVR $COMMON_INC -DCONFIG_MTK_MDP=1 -DCONFIG_MTK_CMDQ_MBOX_EXT=1 -DCMDQ_AEE_READY -DMET_USER_EVENT_SUPPORT -DCMDQ_LARGE_MAX_FIRSTERROR_BUFFER -DCONFIG_MMPROFILE=1 -DCONFIG_MTK_AEE_FEATURE=1 -DCONFIG_DEVICE_MODULES_MTK_SMI=1 -DCONFIG_MTK_MMDVFS=1 -DCONFIG_MTK_AEE_AED=1 -DCONFIG_INTERCONNECT_MTK_EXTENSION=1 -DCONFIG_MTK_TINYSYS_VCP_SUPPORT=1 -DCONFIG_DEVICE_MODULES_ARM_SMMU_V3=1
obj-m += mdp_drv_mt6991.o
mdp_drv_mt6991-y := mdp_mt6991.o mdp_driver.o mdp_ioctl_ex.o mdp_common.c cmdq_record.o cmdq_virtual.o cmdq_device.o mdp_event_common.o cmdq_subsys_common.o cmdq_helper_ext.o cmdq_mmp.o mdp_fence.o mdp_dpc.o
KB
sed -i 's/mdp_common\.c/mdp_common.o/' "$w/Kbuild"
build_dir "mdp_drv_mt6991-b8"

MML_INC="-I$DISP_V2 -I$DPC_DIR -I$SRC/drivers/devfreq -I$SRC/drivers/dma-buf/heaps -I$SRC/drivers/misc/mediatek/mmdvfs -I$SRC/drivers/misc/mediatek/smi -I$SRC/drivers/iommu -I$SRC/drivers/misc/mediatek/mtk-interconnect -I$SRC/drivers/misc/mediatek/cmdq/mailbox -I$SRC/drivers/misc/mediatek/slbc -I$SRC/drivers/misc/mediatek/mmp -I$SRC/drivers/misc/mediatek/tinysys_scmi -I$SRC/drivers/iommu/arm/arm-smmu-v3 -I$SRC/drivers/media/platform/mtk-vcodec -I$SRC/drivers/misc/mediatek/sync -I$SRC/drivers/misc/mediatek/vcp/include -I$SRC/drivers/misc/mediatek/vcp/rv_v2 -I$SRC/drivers/misc/mediatek/mme $HDR_OVR $COMMON_INC -DMML_DL_SUPPORT -DMML_STASH_SUPPORT -DMML_IR_SUPPORT -DCONFIG_MTK_MML=1 -DCONFIG_MMPROFILE=1 -DCONFIG_MTK_CMDQ_MBOX_EXT=1 -DCONFIG_MTK_AEE_FEATURE=1 -DCONFIG_DEVICE_MODULES_MTK_SMI=1 -DCONFIG_MTK_SLBC=1 -DCONFIG_MTK_TINYSYS_SCMI=1 -DCONFIG_MTK_MMDVFS=1 -DCONFIG_MTK_AEE_AED=1 -DCONFIG_INTERCONNECT_MTK_EXTENSION=1 -DCONFIG_MTK_TINYSYS_VCP_SUPPORT=1 -DCONFIG_DEVICE_MODULES_ARM_SMMU_V3=1"
w="$BDIR/mtk-mml-b8"; rm -rf "$w"; mkdir -p "$w"
MML_OBJS="mtk-mml-monitor.o mtk-mml-driver.o mtk-mml-core.o mtk-mml-tile.o mtk-mml-pq-core.o mtk-mml-adaptor.o mtk-mml-drm-adaptor.o mtk-mml-dle-adaptor.o mtk-mml-m2m-adaptor.o mtk-mml-buf.o mtk-mml-sys.o tile_core.o tile_mdp_func.o DpTileScaler.o mtk-mml-aal.o mtk-mml-color.o mtk-mml-fg.o mtk-mml-fg-fw.o mtk-mml-hdr.o mtk-mml-mutex.o mtk-mml-rdma.o mtk-mml-rsz.o mtk-mml-rsz-fw.o mtk-mml-pq-rdma.o mtk-mml-pq-birsz.o mtk-mml-pq-birsz-fw.o mtk-mml-tcc.o mtk-mml-tdshp.o mtk-mml-wrot.o mtk-mml-rrot.o mtk-mml-merge.o mtk-mml-c3d.o mtk-mml-dpc.o mtk-mml-scmi.o mtk-mml-mmp.o"
for o in $MML_OBJS; do
  ln -sf "$SRC/drivers/gpu/drm/mediatek/mml/${o%.o}.c" "$w/"
done
for f in "$SRC/drivers/gpu/drm/mediatek/mml/"*.h; do [ -f "$f" ] && ln -sf "$f" "$w/"; done
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) $MML_INC
obj-m += mtk-mml.o
mtk-mml-y := $MML_OBJS
KB
build_dir "mtk-mml-b8"

# MiCode bsp-goya-v-oss 9d0b78972cd4, Turner trusted-memory layout.
w="$BDIR/mtk_disp_sec"
rm -rf "$w"
mkdir -p "$w"
cp "$DISP_V2/mtk_disp_sec.c" "$w/"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) $MML_INC
obj-m += mtk_disp_sec.o
ccflags-y += -DCONFIG_MTK_TRUSTED_MEMORY_SUBSYSTEM=1
KB
build_dir "mtk_disp_sec"
test -s "$OUT/mtk_disp_sec.ko"

echo "--- Re-merging symvers after Wave 2 ---"
merge_all_symvers
echo "--- Verify DPC provider CRCs in extra.symvers ---"
grep -E "\b(mdp_dpc_register|mml_dpc_register|mtk_vdisp_dpc_register|mml_drm_racing_config_sync)\b" "$EXTRA_SYMVERS" || true

# --- Wave 3 (12 consumer modules & 8 open panels) ---

w="$BDIR/mtk_dpc_v2"; rm -rf "$w"; mkdir -p "$w"
ln -sf "$DPC_V2/mtk_dpc_driver.c" "$DPC_V2/mtk_dpc_mmp.c" "$DPC_V2/"*.h "$w/"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) $DPC_INC
obj-m += mtk_dpc_v2.o
mtk_dpc_v2-y := mtk_dpc_driver.o mtk_dpc_mmp.o
KB
build_dir "mtk_dpc_v2"

w="$BDIR/leds-mtk-disp"; rm -rf "$w"; mkdir -p "$w"
ln -sf "$SRC/drivers/leds/leds-mtk-disp.c" "$SRC/drivers/leds/leds-mtk.h" "$w/"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I$SRC/drivers/leds -I$DISP_V2 -I$SRC/drivers/video/backlight -I$COMMON/drivers/power/supply $COMMON_INC -DCONFIG_LEDS_MT_BRIGHTNESS_HW_CHANGED=1 -DCONFIG_MTK_BATTERY_PERCENT_THROTTLING=1 -DCONFIG_MTK_CMDQ_MBOX_EXT=1
obj-m += leds-mtk-disp.o
KB
build_dir "leds-mtk-disp"

w="$BDIR/leds-mtk-pwm"; rm -rf "$w"; mkdir -p "$w"
ln -sf "$SRC/drivers/leds/leds-mtk-pwm.c" "$SRC/drivers/leds/leds-mtk.h" "$w/"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I$SRC/drivers/leds -I$DISP_V2 -I$SRC/drivers/video/backlight -I$COMMON/drivers/power/supply $COMMON_INC -DCONFIG_LEDS_MT_BRIGHTNESS_HW_CHANGED=1 -DCONFIG_MTK_BATTERY_PERCENT_THROTTLING=1 -DCONFIG_MTK_CMDQ_MBOX_EXT=1
obj-m += leds-mtk-pwm.o
KB
build_dir "leds-mtk-pwm"

MET_DIR="$SRC/drivers/misc/mediatek/met_drv_v3"
w="$BDIR/met_backlight_api"; rm -rf "$w"; mkdir -p "$w/met_backlight_api"
ln -sf "$MET_DIR/met_api/met_backlight_api/met_backlight_api.c" "$w/"
ln -sf "$MET_DIR/met_api/met_backlight_api/met_backlight_api.h" "$w/met_backlight_api/"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I$MET_DIR/common -I$SRC/drivers/leds -DMET_BACKLIGHT $COMMON_INC
obj-m += met_backlight_api.o
KB
build_dir "met_backlight_api"

# 8 open panels: mirror relative dir layout for "../mediatek/..." and "../../../misc/mediatek/gate_ic/..."
PANELS=(
  panel-alpha-jdi-nt36672e-cphy-vdo
  panel-alpha-jdi-nt36672e-vdo-120hz
  panel-alpha-jdi-nt36672e-vdo-60hz
  panel-ili7838e-dv3-alpha-cmd
  panel-nt37801-cmd-fhd-plus
  panel-nt37801-cmd-fhd
  panel-truly-nt35595-cmd
  panel-truly-td4330-cmd
)
w="$BDIR/panels"; rm -rf "$w"; mkdir -p "$w/drivers/gpu/drm/panel" "$w/drivers/gpu/drm/mediatek" "$w/drivers/misc/mediatek"
ln -sf "$SRC/drivers/gpu/drm/mediatek/mediatek_v2" "$w/drivers/gpu/drm/mediatek/mediatek_v2"
ln -sf "$SRC/drivers/gpu/drm/mediatek/mediatek_v2/mtk_corner_pattern" "$w/drivers/gpu/drm/mediatek/mtk_corner_pattern"
ln -sf "$SRC/drivers/misc/mediatek/gate_ic" "$w/drivers/misc/mediatek/gate_ic"
for f in "$SRC/drivers/gpu/drm/panel/"*.h; do [ -f "$f" ] && ln -sf "$f" "$w/drivers/gpu/drm/panel/"; done
for p in "${PANELS[@]}"; do
  ln -sf "$SRC/drivers/gpu/drm/panel/${p}.c" "$w/drivers/gpu/drm/panel/"
done
{
  echo "ccflags-y += -I\$(src)/drivers/gpu/drm/panel -I$DISP_V2 -I$DISP_V2/mi_disp -I$SRC/drivers/gpu/drm/panel -I$SRC/drivers/misc/mediatek/gate_ic $COMMON_INC $PANEL_FLAGS -DCONFIG_RT4831A_I2C=1"
  for p in "${PANELS[@]}"; do
    echo "obj-m += ${p}.o"
  done
} > "$w/drivers/gpu/drm/panel/Kbuild"

# Build inside panels/drivers/gpu/drm/panel so relative includes resolve cleanly
echo "=== [panels (8 open panels)] ==="
if make -C "$PREP" M="$w/drivers/gpu/drm/panel" \
    ARCH=arm64 LLVM=1 LLVM_IAS=1 \
    DEVICE_MODULES_PATH="$SRC" \
    KBUILD_EXTRA_SYMBOLS="$EXTRA_SYMVERS" \
    -j"${JOBS:-6}" modules > "$w/build.log" 2>&1; then
  before_group=$BUILT_OK
  for ko in "$w/drivers/gpu/drm/panel/"*.ko; do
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
  if [ -f "$w/drivers/gpu/drm/panel/Module.symvers" ] && [ -s "$w/drivers/gpu/drm/panel/Module.symvers" ]; then
    cat "$w/drivers/gpu/drm/panel/Module.symvers" >> "$EXTRA_SYMVERS"
  fi
else
  echo "  [FAIL] panels"
  grep -E "error:|undefined|ERROR:" "$w/build.log" | head -n 25 | sed 's/^/    /' || tail -n 25 "$w/build.log" | sed 's/^/    /'
  BUILT_FAIL=$((BUILT_FAIL + 1))
  FAIL_LIST+=("panels")
fi

echo ""
echo "=== BATCH 8 (Display/Backlight/DRM + Linked DPC) BUILD SUMMARY ==="
echo "  Modules OK  : $BUILT_OK .ko"
echo "  Groups FAIL : $BUILT_FAIL (${FAIL_LIST[*]:-none})"
echo "  Total .ko in $OUT : $(find "$OUT" -maxdepth 1 -name '*.ko' | wc -l)"
if (( BUILT_FAIL != 0 )); then exit 1; fi
