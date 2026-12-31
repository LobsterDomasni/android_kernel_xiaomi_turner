#!/usr/bin/env bash
set -euo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
source "$SCRIPT_DIR/env.sh"

DIST="$TURNER_ROOT/out/dist"
PREP="$TURNER_ROOT/out/kbuild_prep"
BDIR="$TURNER_ROOT/out/modules/batch13b_build"
OUT="$TURNER_ROOT/out/modules/batch13b"
COMMON="$TURNER_AOSP/common"
SRC="$TURNER_ROOT"
AUDIT_VB="$TURNER_AUDIT/vendor_boot/ramdisk0/lib/modules"
STOCK_SYMVERS="$BDIR/stock_deps.symvers"
EXTRA_SYMVERS="$BDIR/extra.symvers"
TOP_DIR="$BDIR/_top"

if [ ! -f "$PREP/scripts/mod/modpost" ]; then
  echo "ERROR: $PREP not prepared."
  exit 1
fi

mkdir -p "$BDIR" "$OUT" "$TOP_DIR"
rm -f "$OUT"/*.ko

# 1. ONLY unported stock provider needed by Batch 13B: bootprof.ko (Batch 14A) -> usb_meta.ko
python3 "$SCRIPT_DIR/gen_stock_dep_symvers.py" --out "$STOCK_SYMVERS" "$AUDIT_VB/bootprof.ko"

merge_all_symvers() {
  python3 "$SCRIPT_DIR/merge_symvers.py" \
    --ported-dirs \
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
      ufs-mediatek-dbg mi_locking \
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

# 1. mtk-mmc-dbg.ko
w="$BDIR/mtk-mmc-dbg"; symlink_tree "$SRC/drivers/mmc/host" "$w"
rm -f "$w/Makefile"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I$SRC/drivers/char/rpmb -I$SRC/drivers/misc/mediatek/blocktag -I$SRC/drivers/ufs -I$COMMON/drivers/ufs -I$COMMON/include/ufs -I$SRC/drivers/misc/mediatek/include -I$SRC/drivers/misc/mediatek/mrdump/include -I$SRC/drivers/pinctrl/mediatek -I$COMMON/drivers/mmc/host $COMMON_INC -DCONFIG_MTK_BLOCK_IO_TRACER=1 -DCONFIG_MTK_AEE_IPANIC=1 -DCONFIG_DEVICE_MODULES_MMC_DEBUG=1 -DCONFIG_DEVICE_MODULES_MMC_MTK_PRO=1 -DCONFIG_DEVICE_MODULES_MMC_CQHCI=1 -DCONFIG_DEVICE_MODULES_SCSI_UFS_MEDIATEK=1
obj-m += mtk-mmc-dbg.o
KB
build_dir "mtk-mmc-dbg"

# 2. mtk-mmc.ko (depends on mtk-mmc-dbg, blocktag, cqhci, pinctrl-mtk-common-v2_debug, rpmb-mtk)
w="$BDIR/mtk-mmc"; symlink_tree "$SRC/drivers/mmc/host" "$w"
rm -f "$w/Makefile"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I$SRC/drivers/char/rpmb -I$SRC/drivers/misc/mediatek/blocktag -I$SRC/drivers/ufs -I$COMMON/drivers/ufs -I$COMMON/include/ufs -I$COMMON/drivers/mmc/core -I$SRC/drivers/misc/mediatek/include -I$SRC/drivers/pinctrl/mediatek -I$COMMON/drivers/mmc/host $COMMON_INC -DCONFIG_MTK_BLOCK_IO_TRACER=1 -DCONFIG_DEVICE_MODULES_MMC_DEBUG=1 -DCONFIG_DEVICE_MODULES_MMC_MTK_PRO=1 -DCONFIG_DEVICE_MODULES_MMC_CQHCI=1 -DCONFIG_RPMB=1 -DCONFIG_MMC_CRYPTO=1 -DCONFIG_MTK_RPMB=1 -DCONFIG_DEVICE_MODULES_SCSI_UFS_MEDIATEK=1
obj-m += mtk-mmc.o
KB
build_dir "mtk-mmc"

# 3. mtdoops.ko (from aosp-gki/common without touching it)
w="$BDIR/mtdoops"; rm -rf "$w"; mkdir -p "$w"
ln -sf "$COMMON/drivers/mtd/mtdoops.c" "$w/mtdoops.c"
printf "ccflags-y += %s\nobj-m += mtdoops.o\n" "$NOWARN" > "$w/Kbuild"
build_dir "mtdoops"

# 4. usb_boost.ko
w="$BDIR/usb_boost"; symlink_tree "$SRC/drivers/misc/mediatek/usb/usb_boost" "$w"
rm -f "$w/Makefile"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I$SRC/drivers/misc/mediatek/include/mt-plat -I$SRC/drivers/misc/mediatek/usb/usb_xhci -I$SRC/drivers/usb/mtu3 -I$SRC/drivers/misc/mediatek/usb/usb20 $COMMON_INC -DCONFIG_DEVICE_MODULES_USB_XHCI_MTK=1 -DCONFIG_DEVICE_MODULES_USB_MTU3=1 -DCONFIG_MTK_DVFSRC=1 -DCONFIG_MTK_DVFSRC_HELPER=1 -DCONFIG_PDTEST_MODE=1
obj-m += usb_boost.o
usb_boost-y := usb_boost_common.o usb_boost_plat.o
KB
build_dir "usb_boost"

# 5. usb_meta.ko
w="$BDIR/usb_meta"; symlink_tree "$SRC/drivers/misc/mediatek/usb/usb_meta" "$w"
rm -f "$w/Makefile"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I$COMMON/drivers/usb/gadget -I$COMMON/drivers/usb/gadget/function $COMMON_INC -DCONFIG_MTK_BOOTPROF=1 -DCONFIG_MTPROF=1
obj-m += usb_meta.o
KB
build_dir "usb_meta"

# 6. usb_offload.ko (from dev_klee; linked against ported mtu3, xhci, usb_boost, adsp, audio_ipi, clk-common, snd-soc-mtk-common)
w="$BDIR/usb_offload"; symlink_tree "$SRC/drivers/misc/mediatek/usb/usb_offload" "$w"
rm -f "$w/Makefile"
cat > "$w/Kbuild" <<KB
CFLAGS_usb_offload_trace.o := -I\$(src)
ccflags-y += -I\$(src) -I$SRC/drivers/misc/mediatek/adsp/include -I$SRC/drivers/misc/mediatek/audio_ipi/include -I$SRC/drivers/misc/mediatek/scp/include -I$SRC/drivers/clk/mediatek -I$SRC/drivers/misc/mediatek/usb/usb_xhci -I$SRC/drivers/usb/mtu3 -I$SRC/drivers/misc/mediatek/usb/usb_boost -I$COMMON/sound/usb -I$SRC/sound/soc/mediatek/common $COMMON_INC -DCONFIG_MTK_AUDIODSP_SUPPORT=1 -DCONFIG_DEVICE_MODULES_USB_XHCI_MTK=1 -DCONFIG_DEVICE_MODULES_USB_MTU3=1 -DCONFIG_SND_USB_AUDIO=1 -include $SRC/include/linux/soc/mediatek/mtk_sip_svc.h -DCONFIG_MTK_USB_OFFLOAD=1 -DCONFIG_MTK_TINYSYS_SCP_SUPPORT=0 -DCONFIG_PDTEST_MODE=1
obj-m += usb_offload.o
usb_offload-y := usb_offload_common.o usb_offload_mem.o usb_offload_hid.o usb_offload_trace.o usb_offload_ipi.o
KB
build_dir "usb_offload"

# 7. miev.ko (exports 5 cdev_tevent_*; critical Condition 1 consumer audit!)
w="$BDIR/miev"; symlink_tree "$SRC/drivers/misc/xiaomi/miev" "$w"
rm -f "$w/Makefile"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I$SRC/include $COMMON_INC -DCONFIG_MIEV=1
obj-m += miev.o
miev-y := midevice.o mievent.o
KB
build_dir "miev"

# 8. hbt.ko (from mod_goya/hbt_driver — 100% open .c source)
w="$BDIR/hbt"; symlink_tree "$SRC/drivers/misc/mediatek/hbt_driver" "$w"
rm -f "$w/Makefile"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src)/src -I$SRC/include -I$SRC/drivers/misc/mediatek/include $COMMON_INC -DCONFIG_MTK_HBT=1
obj-m += hbt.o
hbt-y := src/hbt.o
KB
build_dir "hbt"

# 9. load_track.ko (covers both vendor_boot and vendor_dlkm_a)
w="$BDIR/load_track"; symlink_tree "$SRC/drivers/misc/mediatek/performance/load_track" "$w"
build_dir "load_track" \
  CONFIG_MTK_LOAD_TRACKER=m \
  EXTRA_CFLAGS="$COMMON_INC"

# 10. uload_ind.ko (depends on load_track; covers both vendor_boot and vendor_dlkm_a)
w="$BDIR/uload_ind"; symlink_tree "$SRC/drivers/misc/mediatek/performance/uload_ind" "$w"
build_dir "uload_ind" \
  CONFIG_MTK_LOAD_TRACKER=m \
  EXTRA_CFLAGS="$COMMON_INC -I$SRC/drivers/misc/mediatek/performance/include -DCONFIG_MTK_LOAD_TRACKER=1"

# 11. pidmap.ko
w="$BDIR/pidmap"; symlink_tree "$SRC/drivers/misc/mediatek/pidmap" "$w"
build_dir "pidmap" \
  CONFIG_MTK_PID_MAP=m \
  EXTRA_CFLAGS="$COMMON_INC -DCONFIG_MTK_PID_MAP=1"

# 12. powersave.ko (from dash-w-oss drivers/mihw/powersave/)
w="$BDIR/powersave"; symlink_tree "$SRC/drivers/mihw/powersave" "$w"
rm -f "$w/Makefile"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) $COMMON_INC -DCONFIG_MI_POWER_SAVE=1
obj-m += powersave.o
powersave-y := powersave_main.o soc_policy_control.o
KB
build_dir "powersave"

echo ""
echo "=== BATCH 13B (Storage / USB-ext / Xiaomi / Misc) BUILD SUMMARY ==="
echo "  Modules OK  : $BUILT_OK .ko"
echo "  Groups FAIL : $BUILT_FAIL (${FAIL_LIST[*]:-none})"
echo "  Total .ko in $OUT : $(find "$OUT" -maxdepth 1 -name '*.ko' | wc -l)"
if (( BUILT_FAIL != 0 )); then exit 1; fi
