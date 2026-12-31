#!/usr/bin/env bash
set -euo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
source "$SCRIPT_DIR/env.sh"

DIST="$TURNER_ROOT/out/dist"
PREP="$TURNER_ROOT/out/kbuild_prep"
BDIR="$TURNER_ROOT/out/modules/batch1_build"
OUT="$TURNER_ROOT/out/modules/batch1"
COMMON="$TURNER_AOSP/common"
EXTRA_SYMVERS="$BDIR/extra.symvers"

mkdir -p "$PREP" "$BDIR" "$OUT"

KBT="$TURNER_AOSP/prebuilts/kernel-build-tools/linux-x86"
if [ ! -f "$PREP/scripts/mod/modpost" ]; then
  echo "=== Preparing Kbuild tree in $PREP ==="
  # Match the GKI being built, even if the vendor audit contains no config.
  if [[ -s "$DIST/Image" ]]; then
    bash "$COMMON/scripts/extract-ikconfig" "$DIST/Image" > "$PREP/.config.turner"
    grep -qx CONFIG_ARM64=y "$PREP/.config.turner"
    mv "$PREP/.config.turner" "$PREP/.config"
  else
    cp "$TURNER_AUDIT/built_config.txt" "$PREP/.config"
  fi
  make -C "$COMMON" O="$PREP" ARCH=arm64 LLVM=1 LLVM_IAS=1 \
    HOSTCFLAGS="-I$KBT/include" \
    HOSTLDFLAGS="-L$KBT/lib64 -Wl,-rpath,$KBT/lib64" \
    olddefconfig > "$PREP/olddefconfig.log" 2>&1
  make -C "$COMMON" O="$PREP" ARCH=arm64 LLVM=1 LLVM_IAS=1 \
    HOSTCFLAGS="-I$KBT/include" \
    HOSTLDFLAGS="-L$KBT/lib64 -Wl,-rpath,$KBT/lib64" \
    -j"${JOBS:-6}" modules_prepare > "$PREP/modules_prepare.log" 2>&1
fi
ln -sf "$DIST/vmlinux" "$PREP/vmlinux"

# PREP/Module.symvers holds vmlinux + built-in GKI exports (loaded automatically by modpost!).
# EXTRA_SYMVERS starts EMPTY and accumulates ONLY newly built Batch 1 module exports.
cp -f "$DIST/kernel_aarch64_Module.symvers" "$PREP/Module.symvers"
: > "$EXTRA_SYMVERS"
rm -f "$OUT"/*.ko

# 1. Copy already-built pure GKI modules from out/dist/ (excluding Xiaomi-customized zram.ko and zsmalloc.ko!)
for gki_ko in libarc4.ko rfkill.ko bluetooth.ko; do
  if [ -f "$DIST/$gki_ko" ]; then
    cp -f "$DIST/$gki_ko" "$OUT/$gki_ko"
    echo "[DIST] copied $gki_ko ($(stat -c%s "$OUT/$gki_ko") B)"
  fi
done

build_kbuild_dir() {
  local subname="$1"
  local work="$BDIR/$subname"
  shift
  echo "=== Building $subname ==="
  if make -C "$PREP" M="$work" \
      ARCH=arm64 LLVM=1 LLVM_IAS=1 \
      KBUILD_EXTRA_SYMBOLS="$EXTRA_SYMVERS" \
      "$@" \
      -j"${JOBS:-6}" modules > "$work/build.log" 2>&1; then
    if ! compgen -G "$work/*.ko" >/dev/null; then
      echo "No module produced in $work" >&2
      return 1
    fi
    for ko in "$work"/*.ko; do
      [ -f "$ko" ] || continue
      cp -f "$ko" "$OUT/$(basename "$ko")"
      echo "  [OK] $(basename "$ko") ($(stat -c%s "$ko") B)"
    done
    if [ -f "$work/Module.symvers" ] && [ -s "$work/Module.symvers" ]; then
      cat "$work/Module.symvers" >> "$EXTRA_SYMVERS"
    fi
  else
    echo "  [FAIL] $subname (see $work/build.log)"
    tail -n 25 "$work/build.log"
    return 1
  fi
}

build_single() {
  local subname="$1"
  local relsrc="$2"
  local obj="${3:-$(basename "${relsrc%.c}").o}"
  local work="$BDIR/$subname"
  rm -rf "$work"; mkdir -p "$work"
  ln -sf "$COMMON/$relsrc" "$work/$(basename "$relsrc")"
  echo "obj-m += $obj" > "$work/Kbuild"
  build_kbuild_dir "$subname"
}

build_single "arm_dsu_pmu" "drivers/perf/arm_dsu_pmu.c"
build_single "kfifo_buf" "drivers/iio/buffer/kfifo_buf.c"
build_single "industrialio-triggered-buffer" "drivers/iio/buffer/industrialio-triggered-buffer.c"
build_single "reboot-mode" "drivers/power/reset/reboot-mode.c"
build_single "syscon-reboot-mode" "drivers/power/reset/syscon-reboot-mode.c"
work="$BDIR/thermal-generic-adc"; rm -rf "$work"; mkdir -p "$work"
ln -sf "$COMMON/drivers/thermal/thermal-generic-adc.c" "$work/"
printf "ccflags-y += -I\$(srctree)/drivers/thermal\nobj-m += thermal-generic-adc.o\n" > "$work/Kbuild"
build_kbuild_dir "thermal-generic-adc"
work="$BDIR/v4l2-flash-led-class"; rm -rf "$work"; mkdir -p "$work"
ln -sf "$COMMON/drivers/media/v4l2-core/v4l2-flash-led-class.c" "$work/"
printf "ccflags-y += -DCONFIG_V4L2_FLASH_LED_CLASS_MODULE=1\nobj-m += v4l2-flash-led-class.o\n" > "$work/Kbuild"
build_kbuild_dir "v4l2-flash-led-class"
build_single "reset-ti-syscon" "drivers/reset/reset-ti-syscon.c"
build_single "rt4803" "drivers/regulator/rt4803.c"

# drm_dma_helper
work="$BDIR/drm_dma_helper"; rm -rf "$work"; mkdir -p "$work"
ln -sf "$COMMON/drivers/gpu/drm/drm_gem_dma_helper.c" "$work/"
ln -sf "$COMMON/drivers/gpu/drm/drm_fb_dma_helper.c" "$work/"
cat > "$work/Kbuild" <<'KB'
obj-m += drm_dma_helper.o
drm_dma_helper-y := drm_gem_dma_helper.o drm_fb_dma_helper.o
KB
build_kbuild_dir "drm_dma_helper"

# drm_display_helper (DP + HDMI + HDCP + AUX matching stock exports)
work="$BDIR/drm_display_helper"; rm -rf "$work"; mkdir -p "$work"
for f in "$COMMON/drivers/gpu/drm/display/"*.c "$COMMON/drivers/gpu/drm/display/"*.h; do
  [ -f "$f" ] && ln -sf "$f" "$work/"
done
cat > "$work/Kbuild" <<'KB'
ccflags-y += -I$(src) -DCONFIG_DRM_DISPLAY_DP_HELPER=1 -DCONFIG_DRM_DISPLAY_HDMI_HELPER=1 -DCONFIG_DRM_DISPLAY_HDCP_HELPER=1 -DCONFIG_DRM_DP_AUX_CHARDEV=1
obj-m += drm_display_helper.o
drm_display_helper-y := drm_display_helper_mod.o drm_dp_dual_mode_helper.o drm_dp_helper.o drm_dp_mst_topology.o drm_dsc_helper.o drm_hdcp_helper.o drm_hdmi_helper.o drm_dp_aux_dev.o
KB
build_kbuild_dir "drm_display_helper"

# MTD stack (mtd, chipreg, mtd_blkdevs, mtdblock, block2mtd, ofpart — excluding Xiaomi-customized mtdoops!)
work="$BDIR/mtd_stack"; rm -rf "$work"; mkdir -p "$work"
for f in mtdcore.c mtdsuper.c mtdconcat.c mtdpart.c mtdchar.c mtdcore.h mtd_blkdevs.c mtdblock.c; do
  [ -f "$COMMON/drivers/mtd/$f" ] && ln -sf "$COMMON/drivers/mtd/$f" "$work/"
done
ln -sf "$COMMON/drivers/mtd/chips/chipreg.c" "$work/"
ln -sf "$COMMON/drivers/mtd/devices/block2mtd.c" "$work/"
for f in "$COMMON/drivers/mtd/parsers/"ofpart*; do
  [ -f "$f" ] && ln -sf "$f" "$work/"
done
cat > "$work/Kbuild" <<'KB'
ccflags-y += -I$(src) -I$(srctree)/drivers/mtd
obj-m += mtd.o chipreg.o mtd_blkdevs.o mtdblock.o block2mtd.o ofpart.o
mtd-y := mtdcore.o mtdsuper.o mtdconcat.o mtdpart.o mtdchar.o
ofpart-y := ofpart_core.o
KB
build_kbuild_dir "mtd_stack"

# cfg80211
work="$BDIR/cfg80211"; rm -rf "$work"; mkdir -p "$work"
cp -a "$COMMON/net/wireless/." "$work/"
cat >> "$work/Makefile" <<'KB'
ccflags-y += -DCONFIG_CFG80211_MODULE=1 -DCONFIG_CFG80211_DEFAULT_PS=1 -DCONFIG_NL80211_TESTMODE=1
KB
build_kbuild_dir "cfg80211" CONFIG_CFG80211=m CONFIG_CFG80211_DEFAULT_PS=y CONFIG_CFG80211_CRDA_SUPPORT=y CONFIG_NL80211_TESTMODE=y

# mac80211 (only if cfg80211 succeeded)
if [ -f "$OUT/cfg80211.ko" ]; then
  work="$BDIR/mac80211"; rm -rf "$work"; mkdir -p "$work"
  cp -a "$COMMON/net/mac80211/." "$work/"
  cat >> "$work/Makefile" <<'KB'
ccflags-y += -DCONFIG_CFG80211_MODULE=1 -DCONFIG_MAC80211_MODULE=1 -DCONFIG_MAC80211_RC_MINSTREL=1 -DCONFIG_MAC80211_RC_DEFAULT_MINSTREL=1 -DCONFIG_MAC80211_MESH=1 -DCONFIG_MAC80211_HAS_RC=1 -DCONFIG_MAC80211_STA_HASH_MAX_SIZE=0 -DCONFIG_MAC80211_RC_DEFAULT=\"minstrel_ht\"
KB
  build_kbuild_dir "mac80211" CONFIG_MAC80211=m CONFIG_MAC80211_RC_MINSTREL=y CONFIG_MAC80211_RC_DEFAULT_MINSTREL=y CONFIG_MAC80211_MESH=y CONFIG_MAC80211_HAS_RC=y CONFIG_MAC80211_STA_HASH_MAX_SIZE=0
fi

echo "=== SUMMARY OF BUILT BATCH 1 MODULES ($OUT) ==="
ls -lh "$OUT"
echo "Total .ko built: $(find "$OUT" -maxdepth 1 -name '*.ko' | wc -l)"
