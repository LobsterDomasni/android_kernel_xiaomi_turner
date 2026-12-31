#!/usr/bin/env bash
set -euo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
source "$SCRIPT_DIR/env.sh"

# The turner allocator can serve the stock group-aware ZRAM client. The
# experimental open group path requires a second, runtime lab opt-in.
case "${TURNER_GROUP_WB:-0}" in
  0) GROUP_FLAGS="" ;;
  1) GROUP_FLAGS="-DCONFIG_TURNER_GROUP_WB=1" ;;
  packed) GROUP_FLAGS="-DCONFIG_TURNER_GROUP_WB=1 -DCONFIG_TURNER_PACKED=1" ;;
  *) echo "TURNER_GROUP_WB must be 0, 1 or packed" >&2; exit 2 ;;
esac
case "${TURNER_ZRAM_API:-turner}" in
  standard) ZS_FLAGS="" ;;
  turner|mi-pair) ZS_FLAGS="-DCONFIG_TURNER_ZS_ALLOC=1 -include linux/atomic.h -include $TURNER_ROOT/include/linux/zsmalloc.h" ;;
  *) echo "TURNER_ZRAM_API must be turner, mi-pair or standard" >&2; exit 2 ;;
esac
DIST="$TURNER_ROOT/out/dist"
PREP="$TURNER_ROOT/out/kbuild_prep"
BDIR="$TURNER_ROOT/out/modules/batch14a_build"
OUT="$TURNER_ROOT/out/modules/batch14a"
COMMON="$TURNER_AOSP/common"
SRC="$TURNER_ROOT"
STOCK_SYMVERS="$BDIR/stock_deps.symvers"
EXTRA_SYMVERS="$BDIR/extra.symvers"
TOP_DIR="$BDIR/_top"

if [ ! -f "$PREP/scripts/mod/modpost" ]; then
  echo "ERROR: $PREP not prepared."
  exit 1
fi

rm -rf "$BDIR" "$OUT"
mkdir -p "$BDIR" "$OUT" "$TOP_DIR"

# Batch 14A has ZERO unported upstream stock dependencies!
: > "$STOCK_SYMVERS"

merge_all_symvers() {
  python3 "$SCRIPT_DIR/merge_symvers.py" \
    --ported-dirs \
      "$TURNER_ROOT/out/modules/batch13b_build" \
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
      ufs-mediatek-dbg mi_locking mtk_heap_refill \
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

# 1. bootprof.ko (Condition 1: closed bootmonitor.ko 3/3 + Batch 13B usb_meta.ko 1/1)
w="$BDIR/bootprof"; symlink_tree "$SRC/drivers/misc/mediatek/mtprof" "$w"
rm -f "$w/Makefile"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I$COMMON/include/trace/events -I$COMMON/include/kernel $COMMON_INC -DCONFIG_MTPROF=1
obj-m += bootprof.o
KB
build_dir "bootprof"

# 2. dbg_error_flag.ko, bus-parity.ko, cache-parity.ko, gic-ram-parity.ko, last_bus.ko
w="$BDIR/sda_parity"; symlink_tree "$SRC/drivers/misc/mediatek/sda" "$w"
rm -f "$w/Makefile"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I\$(src)/include -I$SRC/drivers/misc/mediatek/aee/aed -I$COMMON/kernel $COMMON_INC -include $SRC/include/linux/soc/mediatek/mtk_sip_svc.h -DCONFIG_MTK_AEE_FEATURE=1 -DCONFIG_MTK_AEE_AED=1 -DCONFIG_MTK_CACHE_PARITY_CHECK=1 -DCONFIG_MTK_GIC_RAM_PARITY_CHECK=1 -DCONFIG_MTK_BUS_PARITY_CHECK=1 -DCONFIG_MTK_LAST_BUS=1
obj-m += dbg_error_flag.o cache-parity.o gic-ram-parity.o bus-parity.o last_bus.o
KB
build_dir "sda_parity"

# 3. log_store.ko
w="$BDIR/log_store"; symlink_tree "$SRC/drivers/misc/mediatek/log_store" "$w"
rm -f "$w/Makefile"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I$SRC/drivers/misc/mediatek/aee/mrdump -I$SRC/drivers/misc/mediatek/mtprof $COMMON_INC -DCONFIG_MTK_DRAM_LOG_STORE=1 -DCONFIG_MTK_DRAM_LOG_STORE_SIZE=0x100
obj-m += log_store.o
KB
build_dir "log_store"

# 4. mm-fake-engine.ko
w="$BDIR/mm-fake-engine"; symlink_tree "$SRC/drivers/misc/mediatek/mminfra" "$w"
rm -f "$w/Makefile"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I$SRC/drivers/misc/mediatek/smi -I$SRC/drivers/misc/mediatek/cmdq/mailbox -I$SRC/drivers/misc/mediatek/tinysys_scmi -I$SRC/drivers/misc/mediatek/slbc -I$SRC/drivers/misc/mediatek/iommu -I$SRC/drivers/misc/mediatek/vcp/rv -I$SRC/drivers/misc/mediatek/vcp/include -I$SRC/drivers/clk/mediatek -I$SRC/drivers/misc/mediatek/hw_sem -I$SRC/drivers/iommu $COMMON_INC -DCONFIG_MTK_MMINFRA=1
obj-m += mm-fake-engine.o
KB
build_dir "mm-fake-engine"

# 5. monitor_hang.ko
w="$BDIR/monitor_hang"; symlink_tree "$SRC/drivers/misc/mediatek/monitor_hang" "$w"
rm -f "$w/Makefile"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I$SRC/drivers/misc/mediatek/aee -I$COMMON/arch/arm64/include -I$COMMON/kernel -I$COMMON/include $COMMON_INC -DCONFIG_MTK_HANG_DETECT=1 -DCONFIG_MTK_AEE_FEATURE=1 -DCONFIG_MTK_AEE_AED=1 -DCONFIG_MTK_AEE_IPANIC=1 -DCONFIG_MTK_HANG_DETECT_DB=1 -DCONFIG_MTK_HANG_PROC=1
obj-m += monitor_hang.o
monitor_hang-objs := hang_detect.o hang_unwind.o
KB
build_dir "monitor_hang"

# 6. mtk_dcm.ko + mt6991_dcm.ko
w="$BDIR/dcm"; symlink_tree "$SRC/drivers/misc/mediatek/dcm" "$w"
rm -f "$w/Makefile"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src)/include $COMMON_INC -include $SRC/include/linux/soc/mediatek/mtk_sip_svc.h -DCONFIG_MTK_DCM_COMMON=1 -DCONFIG_MTK_DCM_MT6991=1
obj-m += mtk_dcm.o mt6991_dcm.o
mt6991_dcm-objs := mt6991_dcm_internal.o mt6991_dcm_autogen.o
KB
build_dir "dcm"

# 7. mtk-i3c-master-mt69xx.ko
w="$BDIR/i3c_master"; symlink_tree "$SRC/drivers/i3c/master" "$w"
rm -f "$w/Makefile"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) $COMMON_INC -DCONFIG_DEVICE_MODULES_MTK_I3C_MASTER_MT69XX=1
obj-m += mtk-i3c-master-mt69xx.o
KB
build_dir "i3c_master"

# 8. mtk-i3c-i2c-wrap.ko
w="$BDIR/i3c_i2c_wrap"; symlink_tree "$SRC/drivers/misc/mediatek/i3c_i2c_wrap" "$w"
rm -f "$w/Makefile"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I$SRC/drivers/i3c/master $COMMON_INC -DCONFIG_MTK_I3C_I2C_WRAP=1 -DCONFIG_DEVICE_MODULES_MTK_I3C_MASTER_MT69XX=1
obj-m += mtk-i3c-i2c-wrap.o
KB
build_dir "i3c_i2c_wrap"

# 9. mtk-socinfo.ko
w="$BDIR/mtk-socinfo"; rm -rf "$w"; mkdir -p "$w"
ln -sf "$SRC/drivers/soc/mediatek/mtk-socinfo.c" "$w/mtk-socinfo.c"
cat > "$w/Kbuild" <<KB
ccflags-y += $COMMON_INC
obj-m += mtk-socinfo.o
KB
build_dir "mtk-socinfo"

# 10. mtk_et.ko (dual-partition byte-identical)
w="$BDIR/mtk_et"; symlink_tree "$SRC/drivers/misc/mediatek/et" "$w"
rm -f "$w/Makefile"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I$SRC/drivers/misc/mediatek/mcupm/include $COMMON_INC -DCONFIG_MTK_ET=1
obj-m += mtk_et.o
KB
build_dir "mtk_et"

# 11. mtk_mbraink_bridge.ko (dual-partition byte-identical)
w="$BDIR/mtk_mbraink_bridge"; symlink_tree "$SRC/drivers/misc/mediatek/mbraink/bridge" "$w"
rm -f "$w/Makefile"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) $COMMON_INC -DCONFIG_MTK_MBRAINK_BRIDGE=1
obj-m += mtk_mbraink_bridge.o
mtk_mbraink_bridge-objs := mbraink_bridge.o mbraink_bridge_gps.o mbraink_bridge_wifi.o mbraink_bridge_camera.o
KB
build_dir "mtk_mbraink_bridge"

# 12. mtk_printk_ctrl.ko
w="$BDIR/mtk_printk_ctrl"; symlink_tree "$SRC/drivers/misc/mediatek/mtprintk" "$w"
rm -f "$w/Makefile"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I$COMMON/kernel $COMMON_INC -DCONFIG_MTK_PRINTK=1 -DCONFIG_MTK_PRINTK_UART_CONSOLE=1
obj-m += mtk_printk_ctrl.o
KB
build_dir "mtk_printk_ctrl"

# 13. slc-parity.ko, smpu.ko, smpu-hook-v1.ko
w="$BDIR/mem_parity"; symlink_tree "$SRC/drivers/memory/mediatek" "$w"
rm -f "$w/Makefile"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) $COMMON_INC -include $SRC/include/linux/soc/mediatek/mtk_sip_svc.h -DCONFIG_MTK_EMI=1 -DCONFIG_MTK_AEE_FEATURE=1 -DCONFIG_MTK_AEE_AED=1
obj-m += slc-parity.o smpu.o smpu-hook-v1.o
KB
build_dir "mem_parity"

# 14. smap-mt6991.ko
w="$BDIR/smap"; symlink_tree "$SRC/drivers/misc/mediatek/smap" "$w"
rm -f "$w/Makefile"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) $COMMON_INC -DCONFIG_MTK_SMAP_MT6991=1
obj-m += smap-mt6991.o
KB
build_dir "smap"

# 15. spi-mt65xx.ko (from dev_klee)
w="$BDIR/spi-mt65xx"; symlink_tree "$SRC/drivers/spi" "$w"
rm -f "$w/Makefile"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) $COMMON_INC -include linux/types.h -include $SRC/include/linux/platform_data/spi-mt65xx.h -include $SRC/include/linux/soc/mediatek/mtk_sip_svc.h -DCONFIG_DEVICE_MODULES_SPI_MT65XX=1
obj-m += spi-mt65xx.o
KB
build_dir "spi-mt65xx"

# 16. zsmalloc.ko (from dev_klee/mm/zsmalloc.c; Turner allocator, no group writeback)
w="$BDIR/zsmalloc"; rm -rf "$w"; mkdir -p "$w"
ln -sf "$SRC/mm/zsmalloc.c" "$w/zsmalloc.c"
cat > "$w/Kbuild" <<KB
ccflags-y += $COMMON_INC $ZS_FLAGS -DCONFIG_COMPACTION=1 -DCONFIG_ZSMALLOC_CHAIN_SIZE=8
obj-m += zsmalloc.o
KB
build_dir "zsmalloc"

# 17. zram.ko (from dev_goya/drivers/block/zram; ExtM 6.6 open ZRAM)
w="$BDIR/zram"; symlink_tree "$SRC/drivers/block/zram" "$w"
rm -f "$w/Makefile"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) $COMMON_INC $ZS_FLAGS $GROUP_FLAGS -DCONFIG_ZRAM_WRITEBACK=1 -DCONFIG_ZRAM_MULTI_COMP=1 -DCONFIG_ZRAM_DEF_COMP=\"lzo-rle\" -DCONFIG_CRYPTO_LZO=1 -DCONFIG_CRYPTO_LZ4=1 -DCONFIG_CRYPTO_ZSTD=1
obj-m += zram.o
zram-y := zcomp.o zram_drv.o
KB
build_dir "zram"

# MiCode/Xiaomi_Kernel_OpenSource byron-w-oss @ 3d7aea9f6afa
w="$BDIR/kshrink_slabd"; symlink_tree "$SRC/drivers/xiaomi/kshrink_slabd" "$w"
echo 'obj-m += kshrink_slabd.o' > "$w/Kbuild"
build_dir "kshrink_slabd"

# MiCode/Xiaomi_Kernel_OpenSource bixi-v-oss @ 56295df675b9
# Resolve the original relative Android Binder and scheduler includes in GKI.
w="$BDIR/mi_log"; symlink_tree "$SRC/drivers/staging/mi-log" "$w"
cat > "$w/Kbuild" <<'EOF'
ccflags-y += -I$(srctree)/drivers/staging/android
obj-m += mi_log.o
EOF
build_dir "mi_log"

echo ""
echo "=== BATCH 14A (SoC Core / Parity / DCM / I3C / SPI / ZRAM) BUILD SUMMARY ==="
echo "  Modules OK  : $BUILT_OK .ko"
echo "  Groups FAIL : $BUILT_FAIL (${FAIL_LIST[*]:-none})"
echo "  Total .ko in $OUT : $(find "$OUT" -maxdepth 1 -name '*.ko' | wc -l)"
if (( BUILT_FAIL != 0 )); then exit 1; fi
