#!/usr/bin/env bash
set -euo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
source "$SCRIPT_DIR/env.sh"

DIST="$TURNER_ROOT/out/dist"
PREP="$TURNER_ROOT/out/kbuild_prep"
BDIR="$TURNER_ROOT/out/modules/batch9_build"
OUT="$TURNER_ROOT/out/modules/batch9"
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

# 1. External unported stock provider .ko for Batch 9 (ONLY 3 providers)
DEPS=()
for name in flashlight miev mtk-pwm; do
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

# --- Wave 1 (12 independent / root modules) ---

for adc in mt6375-auxadc mt6379-adc mt6681-auxadc mtk-spmi-pmic-adc; do
  w="$BDIR/$adc"; rm -rf "$w"; mkdir -p "$w"
  ln -sf "$SRC/drivers/iio/adc/${adc}.c" "$w/"
  for f in "$SRC/drivers/iio/adc/"*.h; do [ -f "$f" ] && ln -sf "$f" "$w/"; done
  EXTRA_F=""
  [ "$adc" = "mt6681-auxadc" ] && EXTRA_F="-DCONFIG_REGULATOR_MT6681=1"
  cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) $COMMON_INC $EXTRA_F
obj-m += ${adc}.o
KB
  build_dir "$adc"
done

w="$BDIR/rtc-mt6685"; rm -rf "$w"; mkdir -p "$w"
ln -sf "$SRC/drivers/rtc/rtc-mt6685.c" "$w/"
for f in "$SRC/drivers/rtc/"*.h; do [ -f "$f" ] && ln -sf "$f" "$w/"; done
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I$SRC/drivers/misc/mediatek/aee/aed $COMMON_INC -DCONFIG_MTK_AEE_FEATURE=1 -DCONFIG_MTK_AEE_AED=1
obj-m += rtc-mt6685.o
KB
build_dir "rtc-mt6685"

w="$BDIR/hf_manager"; rm -rf "$w"; mkdir -p "$w"
ln -sf "$SRC/drivers/misc/mediatek/sensor/2.0/core/"*.c "$SRC/drivers/misc/mediatek/sensor/2.0/core/"*.h "$w/"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) $COMMON_INC
obj-m += hf_manager.o
KB
build_dir "hf_manager"

w="$BDIR/mtk-pmic-keys"; rm -rf "$w"; mkdir -p "$w"
ln -sf "$SRC/drivers/input/keyboard/mtk-pmic-keys.c" "$w/"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -include $SRC/include/linux/mfd/mt6357/registers.h -include $SRC/include/linux/mfd/mt6359p/registers.h $COMMON_INC
obj-m += mtk-pmic-keys.o
KB
build_dir "mtk-pmic-keys"

w="$BDIR/aw8693x_vibrator"; rm -rf "$w"; mkdir -p "$w"
ln -sf "$SRC/drivers/input/misc/aw8693x_haptic/"*.c "$SRC/drivers/input/misc/aw8693x_haptic/"*.h "$w/"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) $COMMON_INC -DCONFIG_MIEV=1
obj-m += aw8693x_vibrator.o
aw8693x_vibrator-y := aw8693x.o haptic_hv.o ringbuffer.o
KB
build_dir "aw8693x_vibrator"

FLASH_FLAGS="-I$SRC/drivers/misc/mediatek/flashlight -DCONFIG_MTK_FLASHLIGHT=1 -DCONFIG_MTK_FLASHLIGHT_PT=1 -DCONFIG_MTK_FLASHLIGHT_DLPT=1 -DCONFIG_MTK_FLASHLIGHT_THERMAL=1 -DCONFIG_V4L2_FLASH_LED_CLASS=1"
for led in leds-mt6379 leds-mt6379pmic; do
  w="$BDIR/$led"; rm -rf "$w"; mkdir -p "$w"
  ln -sf "$SRC/drivers/leds/flash/${led}.c" "$w/"
  for f in "$SRC/drivers/leds/flash/"*.h; do [ -f "$f" ] && ln -sf "$f" "$w/"; done
  cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) $COMMON_INC $FLASH_FLAGS
obj-m += ${led}.o
KB
  build_dir "$led"
done

w="$BDIR/mtk_irtx_pwm"; rm -rf "$w"; mkdir -p "$w"
ln -sf "$SRC/drivers/misc/mediatek/irtx/"*.c "$SRC/drivers/misc/mediatek/irtx/"*.h "$w/"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) $COMMON_INC
obj-m += mtk_irtx_pwm.o
KB
build_dir "mtk_irtx_pwm"

w="$BDIR/mtk_ioctl_touch_boost"; rm -rf "$w"; mkdir -p "$w"
ln -sf "$SRC/drivers/misc/mediatek/performance/perf_ioctl/ioctl_touch_boost.c" \
       "$SRC/drivers/misc/mediatek/performance/perf_ioctl/ioctl_touch_boost.h" "$w/"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I$SRC/drivers/misc/mediatek/performance/perf_ioctl -I$SRC/drivers/misc/mediatek/performance/include -I$COMMON/kernel $COMMON_INC
obj-m += mtk_ioctl_touch_boost.o
mtk_ioctl_touch_boost-y := ioctl_touch_boost.o
KB
build_dir "mtk_ioctl_touch_boost"

echo "--- Re-merging symvers after Wave 1 ---"
merge_all_symvers

# --- Wave 2 (2 consumer modules: sensorhub, touch_boost) ---

w="$BDIR/sensorhub"; rm -rf "$w"; mkdir -p "$w"
ln -sf "$SRC/drivers/misc/mediatek/sensor/2.0/sensorhub/"*.c "$SRC/drivers/misc/mediatek/sensor/2.0/sensorhub/"*.h "$w/"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I$SRC/drivers/misc/mediatek/sensor/2.0/core -I$SRC/drivers/misc/mediatek/sensor/2.0/sensorhub -I$SRC/drivers/misc/mediatek/scp/include $COMMON_INC -DCONFIG_MTK_TINYSYS_SAP_SUPPORT=1
obj-m += sensorhub.o
sensorhub-y := tiny_crc8.o ready.o ipi_comm.o sensor_comm.o sensor_list.o transceiver.o share_memory.o timesync.o debug.o custom_cmd.o sensor_freq.o sap_custom_cmd.o
KB
build_dir "sensorhub"

w="$BDIR/touch_boost"; rm -rf "$w"; mkdir -p "$w"
ln -sf "$SRC/drivers/misc/mediatek/performance/touch_boost/"*.c "$SRC/drivers/misc/mediatek/performance/touch_boost/"*.h "$w/"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I$SRC/drivers/misc/mediatek/performance/perf_ioctl -I$SRC/drivers/misc/mediatek/performance/include -I$SRC/drivers/misc/mediatek/performance/touch_boost -I$COMMON/kernel $COMMON_INC
obj-m += touch_boost.o
KB
build_dir "touch_boost"

echo ""
echo "=== BATCH 9 (Sensors/Sensorhub + Keys/Haptic/LED/IR + Touch Boost) BUILD SUMMARY ==="
echo "  Modules OK  : $BUILT_OK .ko"
echo "  Groups FAIL : $BUILT_FAIL (${FAIL_LIST[*]:-none})"
echo "  Total .ko in $OUT : $(find "$OUT" -maxdepth 1 -name '*.ko' | wc -l)"
if (( BUILT_FAIL != 0 )); then exit 1; fi
