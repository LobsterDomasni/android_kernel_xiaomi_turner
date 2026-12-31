#!/usr/bin/env bash
set -euo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
source "$SCRIPT_DIR/env.sh"

DIST="$TURNER_ROOT/out/dist"
PREP="$TURNER_ROOT/out/kbuild_prep"
BDIR="$TURNER_ROOT/out/modules/batch10a_build"
OUT="$TURNER_ROOT/out/modules/batch10a"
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

# 1. External unported stock provider .ko for Batch 10A (ONLY 3 providers)
DEPS=()
for name in mediatek-drm miev; do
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
      "$TURNER_ROOT/out/modules/batch10a_build" \
      "$TURNER_ROOT/out/modules/batch9_build" \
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
  local mpath="${2:-$work}"
  shift || true
  [ $# -gt 0 ] && shift || true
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

COMMON_INC="-I$SRC/include -I$SRC/drivers/misc/mediatek/include -I$SRC/drivers/misc/mediatek/include/mt-plat -Wno-macro-redefined -Wno-unused-variable -Wno-unused-function -Wno-unused-but-set-variable -Wno-unused-label"
PSU="$SRC/drivers/power/supply"
MCA="$SRC/drivers/power/mca"
TCPC="$SRC/drivers/misc/mediatek/typec/tcpc"
MUX="$SRC/drivers/misc/mediatek/typec/mux"
PSU_INC="-I$PSU -I$PSU/ufcs -I$PSU/wireless_chg -I$TCPC/inc -I$SRC/drivers/misc/mediatek/usb/usb20 -I$SRC/drivers/misc/mediatek/power_throttling -I$SRC/drivers/thermal/mediatek $COMMON_INC"
TCPC_FLAGS="-DCONFIG_RT_REGMAP -DCONFIG_TCPC_CLASS=1 -DCONFIG_USB_POWER_DELIVERY=1 -DCONFIG_PD_DBG_INFO=1 -DCONFIG_CABLE_TYPE_DETECTION=1 -DCONFIG_MTK_TYPEC_WATER_DETECT=1 -DCONFIG_SUPPORT_SOUTHCHIP_PDPHY=1"

# --- Wave 1 (11 root modules) ---

for mod in adapter_class charger_class fuelgauge_class mtk_charger_algorithm_class; do
  w="$BDIR/$mod"; rm -rf "$w"; mkdir -p "$w"
  ln -sf "$PSU/${mod}.c" "$w/"
  for f in "$PSU/"*.h; do [ -f "$f" ] && ln -sf "$f" "$w/"; done
  EF=""
  [ "$mod" = "charger_class" ] && EF="-DCONFIG_RUST_DETECTION=1"
  [ "$mod" = "adapter_class" ] && EF="$TCPC_FLAGS -include $TCPC/inc/tcpci_config.h"
  cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) $PSU_INC $EF
obj-m += ${mod}.o
KB
  build_dir "$mod"
done

w="$BDIR/extdev_io_class"; rm -rf "$w"; mkdir -p "$w"
ln -sf "$SRC/drivers/misc/mediatek/subpmic/extdev_io_class.c" "$w/"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) $COMMON_INC
obj-m += extdev_io_class.o
KB
build_dir "extdev_io_class"

w="$BDIR/ufcs_class"; rm -rf "$w"; mkdir -p "$w"
ln -sf "$PSU/ufcs/ufcs_class.c" "$PSU/ufcs/"*.h "$w/"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) $PSU_INC -DCONFIG_UFCS_CLASS=1
obj-m += ufcs_class.o
KB
build_dir "ufcs_class"

w="$BDIR/wireless_charger_class"; rm -rf "$w"; mkdir -p "$w"
ln -sf "$PSU/wireless_chg/wireless_charger_class.c" "$PSU/wireless_chg/"*.h "$w/"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) $PSU_INC
obj-m += wireless_charger_class.o
KB
build_dir "wireless_charger_class"

w="$BDIR/mca_sysfs"; rm -rf "$w"; mkdir -p "$w"
ln -sf "$MCA/mca_sysfs.c" "$w/"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) $COMMON_INC
obj-m += mca_sysfs.o
KB
build_dir "mca_sysfs"

w="$BDIR/pd_dbg_info"; rm -rf "$w"; mkdir -p "$w/inc"
ln -sf "$TCPC/pd_dbg_info.c" "$w/"
ln -sf "$TCPC/inc/"*.h "$w/inc/"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I$TCPC/inc $PSU_INC $TCPC_FLAGS
obj-m += pd_dbg_info.o
KB
build_dir "pd_dbg_info"

w="$BDIR/mux_switch"; rm -rf "$w"; mkdir -p "$w"
ln -sf "$MUX/mux_switch.c" "$MUX/"*.h "$w/"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I$COMMON/drivers/usb/typec -I$TCPC/inc $COMMON_INC
obj-m += mux_switch.o
KB
build_dir "mux_switch"

w="$BDIR/usb_dp_selector"; rm -rf "$w"; mkdir -p "$w"
ln -sf "$MUX/usb_dp_selector.c" "$MUX/"*.h "$w/"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I$COMMON/drivers/usb/typec -I$TCPC/inc $COMMON_INC -DCONFIG_MTK_USB_TYPEC_MUX=1 -DCONFIG_DEVICE_MODULES_DRM_MEDIATEK=1 -DCONFIG_MI_DP_AUX_PN_SWAP=1
obj-m += usb_dp_selector.o
KB
build_dir "usb_dp_selector"

echo "--- Re-merging symvers after Wave 1 ---"
merge_all_symvers

# --- Wave 2 (4 mid-tier modules) ---

w="$BDIR/mca_event"; rm -rf "$w"; mkdir -p "$w"
ln -sf "$MCA/mca_event.c" "$w/"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) $COMMON_INC
obj-m += mca_event.o
KB
build_dir "mca_event"

w="$BDIR/tcpc_class"; rm -rf "$w"; mkdir -p "$w"
TCPC_OBJS="tcpci_core.o tcpci_typec.o tcpci_timer.o tcpm.o tcpci.o tcpci_alert.o rt-regmap.o tcpci_event.o pd_core.o pd_policy_engine.o pd_process_evt.o pd_dpm_core.o pd_dpm_alt_mode_dp.o pd_dpm_pdo_select.o pd_dpm_reaction.o pd_process_evt_snk.o pd_process_evt_src.o pd_process_evt_vdm.o pd_process_evt_drs.o pd_process_evt_prs.o pd_process_evt_vcs.o pd_process_evt_dbg.o pd_process_evt_tcp.o pd_process_evt_com.o pd_policy_engine_src.o pd_policy_engine_snk.o pd_policy_engine_ufp.o pd_policy_engine_vcs.o pd_policy_engine_dfp.o pd_policy_engine_dr.o pd_policy_engine_drs.o pd_policy_engine_prs.o pd_policy_engine_dbg.o pd_policy_engine_com.o"
for o in $TCPC_OBJS; do ln -sf "$TCPC/${o%.o}.c" "$w/"; done
mkdir -p "$w/inc"
ln -sf "$TCPC/inc/"*.h "$w/inc/"
for f in "$TCPC/"*.h; do [ -f "$f" ] && ln -sf "$f" "$w/"; done
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I\$(src)/inc $PSU_INC -I$SRC/drivers/mfd $TCPC_FLAGS
obj-m += tcpc_class.o
tcpc_class-y := $TCPC_OBJS
KB
build_dir "tcpc_class"

w="$BDIR/ufcs_mt6379"; rm -rf "$w"; mkdir -p "$w"
ln -sf "$PSU/ufcs/ufcs_mt6379.c" "$PSU/ufcs/"*.h "$w/"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) $PSU_INC -DCONFIG_UFCS_CLASS=1
obj-m += ufcs_mt6379.o
KB
build_dir "ufcs_mt6379"

w="$BDIR/ps5170"; rm -rf "$w"; mkdir -p "$w"
ln -sf "$MUX/ps5170.c" "$MUX/"*.h "$w/"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -include $SRC/include/linux/soc/mediatek/mtk_sip_svc.h -I$COMMON/drivers/usb/typec -I$TCPC/inc $COMMON_INC -DCONFIG_MTK_USB_TYPEC_MUX=1 -DCONFIG_DEVICE_MODULES_DRM_MEDIATEK=1
obj-m += ps5170.o
KB
build_dir "ps5170"

echo "--- Re-merging symvers after Wave 2 ---"
merge_all_symvers

# --- Wave 3 (5 consumers) ---

w="$BDIR/mca_log"; rm -rf "$w"; mkdir -p "$w"
ln -sf "$MCA/mca_log.c" "$w/"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) $COMMON_INC
obj-m += mca_log.o
KB
build_dir "mca_log"

for mod in tcpc_mt6379 tcpc_sc2150 tcpci_late_sync; do
  w="$BDIR/$mod"; rm -rf "$w"; mkdir -p "$w"
  ln -sf "$TCPC/${mod}.c" "$w/"
  mkdir -p "$w/inc"
  ln -sf "$TCPC/inc/"*.h "$w/inc/"
  for f in "$TCPC/"*.h; do [ -f "$f" ] && ln -sf "$f" "$w/"; done
  cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I\$(src)/inc $PSU_INC -I$SRC/drivers/mfd $TCPC_FLAGS
obj-m += ${mod}.o
KB
  build_dir "$mod"
done

# et7480: mirror relative includes from sound/soc/codecs/et7480/
w="$BDIR/et7480"; rm -rf "$w"; mkdir -p "$w/sound/soc/codecs/et7480" "$w/sound/soc/codecs/typec/tcpc" "$w/sound/soc/drivers/misc/mediatek/typec" "$w/sound/soc/drivers/power"
ln -sf "$SRC/sound/soc/codecs/et7480/"* "$w/sound/soc/codecs/et7480/"
ln -sf "$SRC/drivers/misc/mediatek/typec/tcpc/inc" "$w/sound/soc/codecs/typec/tcpc/inc"
ln -sf "$SRC/drivers/misc/mediatek/typec/mux" "$w/sound/soc/drivers/misc/mediatek/typec/mux"
ln -sf "$SRC/drivers/power/supply" "$w/sound/soc/drivers/power/supply"
cat > "$w/sound/soc/codecs/et7480/Kbuild" <<KB
ccflags-y += -I\$(src) -I$SRC/drivers/misc/mediatek/typec -I$TCPC/inc -I$MUX -I$PSU -I$SRC/sound/soc/codecs -I$SRC/drivers/misc/mediatek/power_throttling -I$SRC/drivers/misc/mediatek/pbm $COMMON_INC $TCPC_FLAGS -include $TCPC/inc/tcpci_config.h -DCONFIG_RUST_DETECTION=1 -DCONFIG_MI_DP_AUX_PN_SWAP=1 -DCONFIG_MTK_USB_TYPEC_MUX=1
obj-m += et7480.o
KB
build_dir "et7480" "$w/sound/soc/codecs/et7480"

echo "--- Re-merging symvers after Wave 3 ---"
merge_all_symvers

# --- Wave 4 (2 mca_log consumers: mca_charge_mievent, fuelgauge_strategy; mpc8011b moved to 10B linked group) ---

w="$BDIR/mca_charge_mievent"; rm -rf "$w"; mkdir -p "$w"
ln -sf "$MCA/mca_charge_mievent.c" "$w/"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) $COMMON_INC -DCONFIG_MIEV=1
obj-m += mca_charge_mievent.o
KB
build_dir "mca_charge_mievent"

for mod in fuelgauge_strategy; do
  w="$BDIR/$mod"; rm -rf "$w"; mkdir -p "$w"
  ln -sf "$PSU/${mod}.c" "$w/"
  for f in "$PSU/"*.h; do [ -f "$f" ] && ln -sf "$f" "$w/"; done
  cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) $PSU_INC
obj-m += ${mod}.o
KB
  build_dir "$mod"
done

echo ""
echo "=== BATCH 10A (Charging classes, MCA, Type-C/TCPC, UFCS & USB mux) BUILD SUMMARY ==="
echo "  Modules OK  : $BUILT_OK .ko"
echo "  Groups FAIL : $BUILT_FAIL (${FAIL_LIST[*]:-none})"
echo "  Total .ko in $OUT : $(find "$OUT" -maxdepth 1 -name '*.ko' | wc -l)"
if (( BUILT_FAIL != 0 )); then exit 1; fi
