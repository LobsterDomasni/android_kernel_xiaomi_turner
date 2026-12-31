#!/usr/bin/env bash
set -euo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
source "$SCRIPT_DIR/env.sh"

DIST="$TURNER_ROOT/out/dist"
PREP="$TURNER_ROOT/out/kbuild_prep"
BDIR="$TURNER_ROOT/out/modules/batch12_build"
OUT="$TURNER_ROOT/out/modules/batch12"
COMMON="$TURNER_AOSP/common"
SRC="$TURNER_ROOT"
CM="$SRC/drivers/misc/mediatek/conn_modules"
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

# Symlink topology so native upstream Kbuilds using $(TOP)/vendor/mediatek/kernel_modules/connectivity/... work cleanly
mkdir -p "$BDIR/_top/vendor/mediatek/kernel_modules"
ln -sfn "$CM" "$BDIR/_top/vendor/mediatek/kernel_modules/connectivity"
TOP_DIR="$BDIR/_top"

# 1. External unported stock provider .ko for Batch 12 (ONLY 3 providers)
DEPS=()
for name in 8250_mtk mtk_mbraink_bridge pcie-mediatek-gen3; do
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

# Copy directory as symlink tree of files (keeping build outputs inside $BDIR)
symlink_tree() {
  local src_d="$1" dst_d="$2"
  rm -rf "$dst_d"
  mkdir -p "$dst_d"
  cp -rs "$src_d/." "$dst_d/"
}

NOWARN="-Wno-error -Wno-macro-redefined -Wno-unused-variable -Wno-unused-function -Wno-unused-but-set-variable -Wno-unused-label -Wno-format -Wno-format-extra-args -Wno-pointer-sign -Wno-unknown-attributes -Wno-implicit-fallthrough -Wno-misleading-indentation -Wno-frame-larger-than -Wno-enum-conversion"
COMMON_INC="-I$SRC/include -I$SRC/include/soc/mediatek -I$SRC/include/linux/soc/mediatek -I$SRC/drivers/misc/mediatek/include -I$SRC/drivers/misc/mediatek/include/mt-plat $NOWARN"

# --- Wave 1 (4 independent 12 modules) ---

# 1. connadp.ko
w="$BDIR/connadp"; symlink_tree "$SRC/drivers/misc/mediatek/connectivity" "$w"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I$SRC/drivers/misc/mediatek/power_throttling -I$SRC/drivers/misc/mediatek/clkbuf/src -I$SRC/drivers/clk/mediatek -I$SRC/drivers/pinctrl/mediatek -I$COMMON -I$COMMON/drivers/mmc/core $COMMON_INC -DCONFIG_MTK_LOW_BATTERY_POWER_THROTTLING=1 -DCONFIG_CONN_PWR_DEBUG=0
obj-m += connadp.o
connadp-y := common/connectivity_build_in_adapter.o common/wmt_build_in_adapter.o power_throttling/adapter.o power_throttling/core.o
KB
build_dir "connadp"

# 2. connfem.ko
w="$BDIR/connfem"; symlink_tree "$CM/connfem" "$w"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src)/include $COMMON_INC -DCONNFEM_DBG=0 -DCONNFEM_TEST_ENABLED=0
obj-m += connfem.o
connfem-y := connfem_module.o connfem_api.o connfem_container.o connfem_dt_parser.o connfem_epaelna.o connfem_subsys_bt.o connfem_subsys_wifi.o connfem_subsys_common.o connfem_cfg.o connfem_sku.o
KB
build_dir "connfem"

# 3. uarthub_drv.ko (covers both vendor_boot and vendor_dlkm_a)
w="$BDIR/uarthub_drv"; symlink_tree "$SRC/drivers/misc/mediatek/uarthub" "$w"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I\$(src)/common -I$SRC/drivers/tty/serial/8250 -I$SRC/drivers/gpu/drm/mediatek/mediatek_v2 -I$SRC/drivers/clk/mediatek -I$SRC/drivers/pinctrl/mediatek $COMMON_INC -DCONFIG_MTK_DISP_NOTIFY=1 -DCONFIG_DEVICE_MODULES_DRM_MEDIATEK=1
obj-m += uarthub_drv.o
uarthub_drv-y := common/uarthub_drv_core.o common/uarthub_drv_debug.o common/uarthub_drv_ut_test.o common/uarthub_drv_export.o common/platform/6991/mt6991.o common/platform/6991/mt6991_debug.o
KB
build_dir "uarthub_drv"

# 4. wmt_chrdev_wifi_connac3.ko
w="$BDIR/wmt_chrdev_wifi_connac3"; symlink_tree "$CM/wlan/adaptor" "$w"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) $COMMON_INC -DCFG_ANDORID_CONNINFRA_SUPPORT=0 -DCFG_ANDORID_CONNINFRA_COREDUMP_SUPPORT=0 -DCFG_SUPPORT_CONNAC3X=1 -DWMT_IDC_SUPPORT=0 -DMTK_WCN_WMT_STP_EXP_SYMBOL_ABSTRACT -DCREATE_NODE_DYNAMIC=1
obj-m += wmt_chrdev_wifi_connac3.o
wmt_chrdev_wifi_connac3-y := wmt_cdev_wifi.o wifi_pwr_on.o
KB
build_dir "wmt_chrdev_wifi_connac3"

echo "--- Re-merging symvers after Wave 1 ---"
merge_all_symvers

# --- Wave 2 (4 modules) ---

# 5. conninfra.ko (native Kbuild with real MT6991 + MT6653 connv2/connv3 flags)
w="$BDIR/conninfra"; symlink_tree "$CM/conninfra" "$w"
rm -f "$w/Kbuild"
sed 's/ccflags-y += -Werror/# -Werror stripped/' "$CM/conninfra/Kbuild" > "$w/Kbuild"
build_dir "conninfra" \
  CONFIG_ARCH_MEDIATEK=y \
  CONFIG_MTK_COMBO_CHIP_CONSYS_6991=y \
  CONFIG_MTK_AEE_FEATURE=y \
  CONFIG_MTK_AEE_AED=y \
  CONFIG_DEVICE_MODULES_MTK_DEVAPC=y \
  CONFIG_MTK_DISP_NOTIFY=y \
  EXTRA_CFLAGS="$COMMON_INC -include $SRC/include/linux/soc/mediatek/mtk_sip_svc.h -DCONFIG_MTK_AEE_FEATURE=1 -DCONFIG_MTK_AEE_AED=1 -DCONFIG_DEVICE_MODULES_MTK_DEVAPC=1 -DCONFIG_MTK_DISP_NOTIFY=1 -DCONFIG_DEVICE_MODULES_DRM_MEDIATEK=1"

# 6. connscp.ko
w="$BDIR/connscp"; symlink_tree "$SRC/drivers/misc/mediatek/conn_scp" "$w"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I\$(src)/conap_scp -I\$(src)/aolserv -I$SRC/drivers/misc/mediatek/scp/include -I$SRC/drivers/misc/mediatek/connectivity/common $COMMON_INC -DCONFIG_MTK_TINYSYS_SCP_SUPPORT=1
obj-m += connscp.o
connscp-y := conap_scp/msg_thread.o conap_scp/conap_scp_core.o conap_scp/conap_scp_ipi.o conap_scp/conap_platform_data.o conn_scp.o aolserv/aol_buf_list.o aolserv/aol_flp.o aolserv/aol_geofence.o
KB
build_dir "connscp"

# 7. gps_pwr.ko
w="$BDIR/gps_pwr"; symlink_tree "$CM/gps/gps_pwr" "$w"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I$SRC/drivers/misc/mediatek/connectivity/power_throttling $COMMON_INC
obj-m += gps_pwr.o
gps_pwr-y := gpspwr.o
KB
build_dir "gps_pwr"

# 8. mi_gps_pwr.ko
w="$BDIR/mi_gps_pwr"; symlink_tree "$CM/gps/mi_gps_pwr" "$w"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I$SRC/drivers/misc/mediatek/connectivity/power_throttling $COMMON_INC
obj-m += mi_gps_pwr.o
mi_gps_pwr-y := migpspwr.o
KB
build_dir "mi_gps_pwr"

echo "--- Re-merging symvers after Wave 2 ---"
merge_all_symvers

# --- Wave 3 (4 modules) ---

# 9. gps_scp.ko
w="$BDIR/gps_scp"; symlink_tree "$CM/gps/gps_scp" "$w"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I$SRC/drivers/misc/mediatek/conn_scp/conap_scp $COMMON_INC
obj-m += gps_scp.o
gps_scp-y := gps2scp.o
KB
build_dir "gps_scp"

# 10. gps_drv_dl_v062.ko (native plat/v062/Kbuild via symlink tree)
w="$BDIR/gps_drv_dl_v062"; symlink_tree "$CM/gps/data_link/plat/v062" "$w"
# Note: plat/v062/Kbuild uses KO_PATH/../../../.. -> $CM/conninfra, so symlink inside _gps_tree!
rm -rf "$BDIR/_gps_tree"
mkdir -p "$BDIR/_gps_tree"
cp -rs "$CM/gps/." "$BDIR/_gps_tree/"
# Also symlink conninfra at $BDIR/_gps_tree/../conninfra -> $CM/conninfra (already at $BDIR/_gps_tree/../?)
ln -sfn "$CM/conninfra" "$BDIR/conninfra_ref"
w="$BDIR/_gps_tree/data_link/plat/v062"
ln -sfn "$CM/conninfra" "$BDIR/_gps_tree/../conninfra"
# Populate symlink trees (never direct dir symlinks) so .o/.cmd stay strictly in $BDIR
for sub in gps_mcudl fw_log; do
  rm -rf "$w/$sub"; mkdir -p "$w/$sub"; cp -rs "$CM/gps/$sub/." "$w/$sub/"
done
for sub in context lib hal hw link linux; do
  if [ -d "$CM/gps/data_link/$sub" ]; then
    rm -rf "$w/$sub"; mkdir -p "$w/$sub"; cp -rs "$CM/gps/data_link/$sub/." "$w/$sub/"
  fi
done
for f in "$CM/gps/data_link/"*.c "$CM/gps/data_link/"*.h "$CM/gps/"*.c "$CM/gps/"*.h; do
  [ -f "$f" ] && ln -sf "$f" "$w/$(basename "$f")"
done
# Also ensure plat/v062/Kbuild doesn't fail on duplicate gps_mcudl_data_pkt_host_impl.o
# (already present in upstream Kbuild — Kbuild deduplicates or warns harmlessly)
cat > "$BDIR/gps_drv_dl_v062_dummy" <<EOF
EOF
# Use build_dir directly on the nested tree? Let's keep build_dir simple by symlinking log/ko back
echo "=== [gps_drv_dl_v062] ==="
gps_flags="$COMMON_INC -include $SRC/include/linux/soc/mediatek/mtk_sip_svc.h -I$SRC/drivers/misc/mediatek/mbraink/bridge -I$SRC/drivers/misc/mediatek/connectivity/power_throttling -I$CM/gps/data_link/plat/v062/hw/inc -I$CM/gps/gps_mcudl/plat/v062/hw/inc/mcudl"
if [[ ${prepare_global17:-0} == 1 ]]; then
  record_global17 gps_drv_dl_v062 "$w" TOP="$TOP_DIR" CONFIG_MTK_GPS_SUPPORT=y \
    CONFIG_MTK_MBRAINK_BRIDGE=m EXTRA_CFLAGS="$gps_flags"
elif make -C "$PREP" M="$w" \
    ARCH=arm64 LLVM=1 LLVM_IAS=1 \
    DEVICE_MODULES_PATH="$SRC" \
    TOP="$TOP_DIR" \
    KBUILD_EXTRA_SYMBOLS="$EXTRA_SYMVERS" \
    CONFIG_MTK_GPS_SUPPORT=y \
    CONFIG_MTK_MBRAINK_BRIDGE=m \
    EXTRA_CFLAGS="$gps_flags" \
    -j"${JOBS:-6}" modules > "$BDIR/_gps_tree/build.log" 2>&1; then
  before_group=$BUILT_OK
  for ko in "$w"/*.ko; do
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
  [ -f "$w/Module.symvers" ] && [ -s "$w/Module.symvers" ] && cat "$w/Module.symvers" >> "$EXTRA_SYMVERS"
else
  echo "  [FAIL] gps_drv_dl_v062"
  grep -E "error:|undefined|ERROR:" "$BDIR/_gps_tree/build.log" | head -n 25 | sed 's/^/    /' || tail -n 25 "$BDIR/_gps_tree/build.log" | sed 's/^/    /'
  BUILT_FAIL=$((BUILT_FAIL + 1))
  FAIL_LIST+=("gps_drv_dl_v062")
fi

# 11. btmtk_uart_unify.ko (clean Kbuild mirroring bt/linux_v2/Makefile MTK_PROJ_TYPE=sp + uart_tty)
w="$BDIR/btmtk_uart_unify"; symlink_tree "$CM/bt/linux_v2" "$w"
BT_CFILES="uart/btmtktty.c btmtk_woble.c btmtk_chip_reset.c proj/btmtk_proj_sp.c proj/btmtk_proj_sp_debug.c btmtk_queue.c btmtk_char_dev.c btmtk_main.c btmtk_fw_log.c btmtk_buffer_mode.c chip/btmtk_chip_7902.c chip/btmtk_chip_common.c chip/btmtk_chip_7961.c chip/btmtk_chip_7922.c chip/btmtk_chip_66xx.c chip/btmtk_chip_connac3.c chip/btmtk_chip_6639.c"
BT_OBJS="${BT_CFILES//.c/.o}"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src)/include -I\$(src) -I\$(src)/include/uart/tty -I\$(src)/proj/include -I\$(src)/include/chip -I$COMMON/drivers/bluetooth -I$SRC/drivers/misc/mediatek/connectivity/power_throttling -I$SRC/drivers/misc/mediatek/connectivity/common -I$SRC/drivers/gpu/drm/mediatek/mediatek_v2 -I$CM/conninfra/include -I$CM/conninfra/conn_drv/connv3/debug_utility -I$CM/conninfra/conn_drv/connv3/debug_utility/include -I$CM/conninfra/conn_drv/connv3/debug_utility/connsyslog -I$CM/conninfra/conn_drv/connv3/debug_utility/coredump -I$CM/connfem/include $COMMON_INC -DCHIP_IF_UART_TTY -DBTMTK_PLAT_ALPS=1 -DUSE_DEVICE_NODE=1 -DSLEEP_ENABLE=1 -DCONFIG_SUPPORT_UARTDBG=1 -DCFG_MTK_BT_DFD_DUMP_SUPPORT=1 -DCFG_SUPPORT_BT_DL_WIFI_PATCH=1 -DCFG_SUPPORT_BT_DL_ZB_PATCH=1 -DCFG_SUPPORT_BLUEZ=0 -DCFG_SUPPORT_HW_DVT=0 -DCFG_SUPPORT_WAKEUP_IRQ=0 -DCFG_SUPPORT_DVT=0 -DCFG_SUPPORT_MULTI_DEV_NODE=0 -DCFG_SUPPORT_DEINT_IRQ=0 -DCFG_SUPPORT_LEAUDIO_CLK=0 -DCFG_SUPPORT_HOSTWAKE=0 -DCFG_SUPPORT_RHW_DBG_SOP=0 -DCFG_SUPPORT_RHW_DUMP=0 -DSTPBTFWLOG_ENABLE=1 -DBUILD_QA_DBG=0 -DBTMTK_LOG_LVL=0 -DCONFIG_MTK_AEE_FEATURE=1 -DCONFIG_MTK_AEE_AED=1 -DCONFIG_MTK_DISP_NOTIFY=1 -DCONFIG_MTK_UARTHUB=1 -DCONFIG_DRM_MEDIATEK_V2=1
obj-m += btmtk_uart_unify.o
btmtk_uart_unify-y := $BT_OBJS
KB
build_dir "btmtk_uart_unify"

# 12. wlan_drv_gen4m_6991_6653_triband.ko (native Kbuild.6991_6653_triband + Kbuild.main)
w="$BDIR/wlan_drv_gen4m_6991_6653_triband"; symlink_tree "$CM/wlan/core/gen4m" "$w"
rm -f "$w/Kbuild.main"
sed 's/-Werror //g; s/-Werror$//' "$CM/wlan/core/gen4m/Kbuild.main" > "$w/Kbuild.main"
build_dir "wlan_drv_gen4m_6991_6653_triband" \
  SEGMENT=SP \
  MODULE_NAME=wlan_drv_gen4m_6991_6653_triband \
  TARGET_BUILD_VARIANT=user \
  CONFIG_ARCH_MEDIATEK=y \
  CONFIG_MTK_MBRAINK_BRIDGE=m \
  CONFIG_PMIC_LBAT_SERVICE=m \
  CONFIG_DEVICE_MODULES_MTK_DEVAPC=m \
  CONFIG_MTK_AEE_FEATURE=y \
  CONFIG_PAGE_POOL=y \
  EXTRA_CFLAGS="$COMMON_INC -I$SRC/drivers/pci/controller -I$SRC/drivers/gpu/drm/mediatek/mediatek_v2 -I$SRC/drivers/misc/mediatek/mbraink/bridge -I$SRC/drivers/misc/mediatek/connectivity/common -I$SRC/drivers/misc/mediatek/connectivity/power_throttling -DCONFIG_MTK_AEE_AED=1 -DCONFIG_DEVICE_MODULES_MTK_DEVAPC=1 -DCONFIG_PMIC_LBAT_SERVICE=1 -DCONFIG_MTK_MBRAINK_BRIDGE=1 -DCONFIG_MTK_DISP_NOTIFY=1 -DCONFIG_DRM_MEDIATEK_V2=1 -DCONFIG_MTK_DVFSRC=1"

echo ""
echo "=== BATCH 12 (Wi-Fi 7 / BT UART / GNSS / ConnInfra / ConnFem / ConnSCP / UARTHub) BUILD SUMMARY ==="
echo "  Modules OK  : $BUILT_OK .ko"
echo "  Groups FAIL : $BUILT_FAIL (${FAIL_LIST[*]:-none})"
echo "  Total .ko in $OUT : $(find "$OUT" -maxdepth 1 -name '*.ko' | wc -l)"
if (( BUILT_FAIL != 0 )); then exit 1; fi
