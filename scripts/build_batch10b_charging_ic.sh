#!/usr/bin/env bash
set -euo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
source "$SCRIPT_DIR/env.sh"

DIST="$TURNER_ROOT/out/dist"
PREP="$TURNER_ROOT/out/kbuild_prep"
BDIR="$TURNER_ROOT/out/modules/batch10b_build"
OUT="$TURNER_ROOT/out/modules/batch10b"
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

# 1. External unported stock provider .ko for Batch 10B (2 providers)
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
      "$TURNER_ROOT/out/modules/batch10b_build" \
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
    grep -E "error:|undefined|ERROR:" "$work/build.log" | head -n 20 | sed 's/^/    /' || tail -n 20 "$work/build.log" | sed 's/^/    /'
    BUILT_FAIL=$((BUILT_FAIL + 1))
    FAIL_LIST+=("$name")
  fi
}

# MiCode bsp-lhasa-x-oss with the Turner HWID interface.
w="$BDIR/hwid"; rm -rf "$w"; mkdir -p "$w"
ln -s "$SRC/drivers/xiaomi/hwid/"hwid.[ch] "$w/"
echo 'obj-m += hwid.o' > "$w/Kbuild"
build_dir "hwid"
merge_all_symvers

COMMON_INC="-I$SRC/include -I$SRC/drivers/misc/mediatek/include -I$SRC/drivers/misc/mediatek/include/mt-plat -Wno-macro-redefined -Wno-unused-variable -Wno-unused-function -Wno-unused-but-set-variable -Wno-unused-label"
PSU="$SRC/drivers/power/supply"
TCPC="$SRC/drivers/misc/mediatek/typec/tcpc"
PSU_INC="-I$PSU -I$PSU/ufcs -I$PSU/wireless_chg -I$TCPC/inc -I$SRC/drivers/misc/mediatek/usb/usb20 -I$SRC/drivers/misc/mediatek/power_throttling -I$SRC/drivers/thermal/mediatek -I$COMMON/drivers/scsi -DCONFIG_SUPPORT_DUAL_BATTERY=1 $COMMON_INC"
TCPC_FLAGS="-DCONFIG_RT_REGMAP -DCONFIG_TCPC_CLASS=1 -DCONFIG_USB_POWER_DELIVERY=1 -DCONFIG_PD_DBG_INFO=1 -DCONFIG_CABLE_TYPE_DETECTION=1 -DCONFIG_MTK_TYPEC_WATER_DETECT=1 -DCONFIG_SUPPORT_SOUTHCHIP_PDPHY=1 -include $TCPC/inc/tcpci_config.h"

link_psu_hdrs() {
  local w="$1"
  for f in "$PSU/"*.h; do [ -f "$f" ] && ln -sf "$f" "$w/"; done
}

# --- Wave 1 (7 independent 10B modules incl. linked mpc8011b) ---

w="$BDIR/mpc8011b"; rm -rf "$w"; mkdir -p "$w"
ln -sf "$PSU/mpc8011b.c" "$w/"; link_psu_hdrs "$w"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) $PSU_INC
obj-m += mpc8011b.o
KB
build_dir "mpc8011b"

for mod in sc2201 sc7601 mtk_2p_charger mtk_ufcs_adapter; do
  w="$BDIR/$mod"; rm -rf "$w"; mkdir -p "$w"
  ln -sf "$PSU/${mod}.c" "$w/"; link_psu_hdrs "$w"
  EF=""
  [ "$mod" = "sc2201" ] && EF="$TCPC_FLAGS"
  [ "$mod" = "mtk_ufcs_adapter" ] && EF="-DCONFIG_UFCS_CLASS=1"
  cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) $PSU_INC $EF
obj-m += ${mod}.o
KB
  build_dir "$mod"
done

w="$BDIR/sc96231"; rm -rf "$w"; mkdir -p "$w"
ln -sf "$PSU/wireless_chg/sc96231_tx.c" "$PSU/wireless_chg/sc96231_mtp_program.c" "$PSU/wireless_chg/"*.h "$w/"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) $PSU_INC
obj-m += sc96231.o
sc96231-y := sc96231_tx.o sc96231_mtp_program.o
KB
build_dir "sc96231"

w="$BDIR/richtek_spm_cls"; rm -rf "$w"; mkdir -p "$w"
ln -sf "$SRC/sound/soc/codecs/richtek/richtek_spm_cls.c" "$SRC/sound/soc/codecs/richtek/"*.h "$w/"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I$SRC/sound/soc/mediatek/audio_dsp -I$SRC/sound/soc/mediatek/common -I$SRC/drivers/misc/mediatek/audio_ipi/include -I$COMMON/drivers/base $COMMON_INC
obj-m += richtek_spm_cls.o
KB
build_dir "richtek_spm_cls"

echo "--- Re-merging symvers after Wave 1 ---"
merge_all_symvers

# --- Wave 2 (1 core framework: mtk_charger_framework, linked against ported mpc8011b) ---

w="$BDIR/mtk_charger_framework"; rm -rf "$w"; mkdir -p "$w"
FW_OBJS="mtk_charger.o mtk_charger_intf.o mtk_basic_charger.o mtk_pulse_charger.o mtk_adapter_switch.o pmic_voter.o step_jeita_charge.o charger_partition.o"
for o in $FW_OBJS; do ln -sf "$PSU/${o%.o}.c" "$w/"; done
link_psu_hdrs "$w"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) $PSU_INC $TCPC_FLAGS -I$SRC/drivers/gpu/drm/mediatek/mediatek_v2/mi_disp -DCONFIG_MTK_CHARGER=1 -DCONFIG_RUST_DETECTION=1 -DCONFIG_MIEV=1 -DCONFIG_MI_DISP=1 -DCONFIG_XM_WLS_CHG_CLASS_INTF=1
obj-m += mtk_charger_framework.o
mtk_charger_framework-y := $FW_OBJS
KB
build_dir "mtk_charger_framework"

echo "--- Re-merging symvers after Wave 2 ---"
merge_all_symvers

# --- Wave 3 (13 consumers of mtk_charger_framework / sc2201 / mpc8011b) ---

w="$BDIR/mt6379-chg"; rm -rf "$w"; mkdir -p "$w"
ln -sf "$PSU/mt6379-charger.c" "$PSU/mt6379-chgdev.c" "$w/"; link_psu_hdrs "$w"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) $PSU_INC $TCPC_FLAGS -DCONFIG_UFCS_CLASS=1
obj-m += mt6379-chg.o
mt6379-chg-y := mt6379-charger.o mt6379-chgdev.o
KB
build_dir "mt6379-chg"

w="$BDIR/mt6379-battery"; rm -rf "$w"; mkdir -p "$w"
BAT_OBJS="mt6379-gauge.o mtk_battery_coulomb_service.o mtk_battery.o mtk_battery_algo.o mtk_battery_daemon.o mtk_battery_interface.o"
for o in $BAT_OBJS; do ln -sf "$PSU/${o%.o}.c" "$w/"; done
link_psu_hdrs "$w"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) $PSU_INC -I$SRC/drivers/misc/mediatek/aee/aed -I$SRC/drivers/misc/mediatek/pbm -DCONFIG_XM_SOH_SN=1 -DCONFIG_MTK_AEE_FEATURE=1 -DCONFIG_MTK_ADDITIONAL_BATTERY_TABLE=1 -DCONFIG_RUST_DETECTION=1 -DCONFIG_MTK_AEE_AED=1 -DCONFIG_PMIC_LBAT_SERVICE=1
obj-m += mt6379-battery.o
mt6379-battery-y := $BAT_OBJS
KB
build_dir "mt6379-battery"

w="$BDIR/mtk_battery_manager"; rm -rf "$w"; mkdir -p "$w"
ln -sf "$PSU/mtk-battery-manager.c" "$PSU/mtk_battery_interface.c" "$w/"; link_psu_hdrs "$w"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) $PSU_INC
obj-m += mtk_battery_manager.o
mtk_battery_manager-y := mtk-battery-manager.o mtk_battery_interface.o
KB
build_dir "mtk_battery_manager"

for mod in mtk_chg_type_det mtk_pd_adapter pd_single_cp_manager sc8541_charger; do
  w="$BDIR/$mod"; rm -rf "$w"; mkdir -p "$w"
  ln -sf "$PSU/${mod}.c" "$w/"; link_psu_hdrs "$w"
  EF=""
  [ "$mod" = "mtk_chg_type_det" ] && EF="-DCONFIG_MTK_CHARGER=1"
  cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) $PSU_INC $TCPC_FLAGS $EF
obj-m += ${mod}.o
KB
  build_dir "$mod"
done

build_pair() {
  local mod="$1" o1="$2" o2="$3"
  local w="$BDIR/$mod"; rm -rf "$w"; mkdir -p "$w"
  ln -sf "$PSU/${o1}.c" "$PSU/${o2}.c" "$w/"; link_psu_hdrs "$w"
  cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) $PSU_INC $TCPC_FLAGS
obj-m += ${mod}.o
${mod}-y := ${o1}.o ${o2}.o
KB
  build_dir "$mod"
}

build_pair mtk_pd_charging mtk_pd mtk_pd_hal
build_pair mtk_pep mtk_pe mtk_pe_hal
build_pair mtk_pep20 mtk_pe2 mtk_pe2_hal
build_pair mtk_pep40 mtk_pe4 mtk_pe4_hal
build_pair mtk_pep45 mtk_pe4_5 mtk_pe4_5_hal

w="$BDIR/rt_pd_manager"; rm -rf "$w"; mkdir -p "$w/inc"
ln -sf "$TCPC/rt_pd_manager.c" "$w/"
ln -sf "$TCPC/inc/"*.h "$w/inc/"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I\$(src)/inc $PSU_INC $TCPC_FLAGS
obj-m += rt_pd_manager.o
KB
build_dir "rt_pd_manager"

echo ""
echo "=== BATCH 10B (Charging framework, PD/PEP/UFCS, IC drivers & linked mpc8011b) BUILD SUMMARY ==="
echo "  Modules OK  : $BUILT_OK .ko"
echo "  Groups FAIL : $BUILT_FAIL (${FAIL_LIST[*]:-none})"
echo "  Total .ko in $OUT : $(find "$OUT" -maxdepth 1 -name '*.ko' | wc -l)"
if (( BUILT_FAIL != 0 )); then exit 1; fi
