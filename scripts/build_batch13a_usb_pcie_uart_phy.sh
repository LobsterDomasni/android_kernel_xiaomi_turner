#!/usr/bin/env bash
set -euo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
source "$SCRIPT_DIR/env.sh"

DIST="$TURNER_ROOT/out/dist"
PREP="$TURNER_ROOT/out/kbuild_prep"
BDIR="$TURNER_ROOT/out/modules/batch13a_build"
OUT="$TURNER_ROOT/out/modules/batch13a"
COMMON="$TURNER_AOSP/common"
SRC="$TURNER_ROOT"
EXTRA_SYMVERS="$BDIR/extra.symvers"
TOP_DIR="$BDIR/_top"

if [ ! -f "$PREP/scripts/mod/modpost" ]; then
  echo "ERROR: $PREP not prepared."
  exit 1
fi

mkdir -p "$BDIR" "$OUT" "$TOP_DIR"
rm -f "$OUT"/*.ko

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
      ufs-mediatek-dbg mi_locking \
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

# 1. mtk-uart-apdma.ko (needs ../virt-dma.h, ../dmaengine.h, ../../tty/serial/8250/8250.h)
mkdir -p "$BDIR/_dma_tree/drivers/dma" "$BDIR/_dma_tree/drivers/tty/serial"
ln -sf "$COMMON/drivers/dma/virt-dma.h" "$BDIR/_dma_tree/drivers/dma/virt-dma.h"
ln -sf "$COMMON/drivers/dma/dmaengine.h" "$BDIR/_dma_tree/drivers/dma/dmaengine.h"
ln -sfn "$COMMON/drivers/tty/serial/8250" "$BDIR/_dma_tree/drivers/tty/serial/8250"
w="$BDIR/_dma_tree/drivers/dma/mediatek"; symlink_tree "$SRC/drivers/dma/mediatek" "$w"
rm -f "$w/Makefile"
printf "ccflags-y += -I\$(src)\nobj-\$(CONFIG_DEVICE_MODULES_MTK_UART_APDMA) += mtk-uart-apdma.o\n" > "$w/Makefile"
build_dir "_dma_tree/drivers/dma/mediatek" \
  CONFIG_DEVICE_MODULES_MTK_UART_APDMA=m \
  CONFIG_MTK_UARTHUB=m \
  EXTRA_CFLAGS="$COMMON_INC -DCONFIG_MTK_UARTHUB=1"

# 2. 8250_mtk.ko (depends on mtk-uart-apdma)
w="$BDIR/8250_mtk"; symlink_tree "$SRC/drivers/tty/serial/8250" "$w"
rm -f "$w/Makefile"
printf "ccflags-y += -I\$(src)\nobj-\$(CONFIG_DEVICE_MODULES_SERIAL_8250_MT6577) += 8250_mtk.o\n" > "$w/Makefile"
build_dir "8250_mtk" \
  CONFIG_DEVICE_MODULES_SERIAL_8250_MT6577=m \
  CONFIG_SERIAL_8250_DMA=y \
  CONFIG_MTK_UARTHUB=m \
  EXTRA_CFLAGS="$COMMON_INC -I$COMMON/drivers/tty/serial/8250 -I$COMMON/drivers/tty/serial -I$SRC/drivers/dma/mediatek -DCONFIG_SERIAL_8250_DMA=1 -DCONFIG_MTK_UARTHUB=1"

# 3. pcie-mediatek-gen3.ko (needs ../pci.h and ../../misc/mediatek/clkbuf/src/clkbuf-ctrl.h)
mkdir -p "$BDIR/_pcie_tree/drivers/pci" "$BDIR/_pcie_tree/drivers/misc/mediatek"
ln -sf "$COMMON/drivers/pci/pci.h" "$BDIR/_pcie_tree/drivers/pci/pci.h"
ln -sfn "$SRC/drivers/misc/mediatek/clkbuf" "$BDIR/_pcie_tree/drivers/misc/mediatek/clkbuf"
w="$BDIR/_pcie_tree/drivers/pci/controller"; symlink_tree "$SRC/drivers/pci/controller" "$w"
rm -f "$w/Makefile"
sed 's|$(srctree)/drivers/pci/controller/|$(src)/|g' "$SRC/drivers/pci/controller/Makefile" > "$w/Makefile"
build_dir "_pcie_tree/drivers/pci/controller" \
  CONFIG_DEVICE_MODULES_PCIE_MEDIATEK_GEN3=m \
  CONFIG_MTK_SRCLKEN_RC_V1=y \
  EXTRA_CFLAGS="$COMMON_INC -I$COMMON/drivers/pci -I$SRC/drivers/misc/mediatek/clkbuf/src -include $SRC/include/linux/soc/mediatek/mtk_sip_svc.h"

# 4. phy-mtk-*.ko (5 modules)
w="$BDIR/phy-mtk"; symlink_tree "$SRC/drivers/phy/mediatek" "$w"
build_dir "phy-mtk" \
  CONFIG_DEVICE_MODULES_PHY_MTK_PCIE=m \
  CONFIG_DEVICE_MODULES_PHY_MTK_UFS=m \
  CONFIG_DEVICE_MODULES_PHY_MTK_XSPHY=m \
  CONFIG_PHY_MTK_NXP_EUSB2_REPEATER=m \
  CONFIG_PHY_MTK_MT6379_EUSB2_REPEATER=m \
  EXTRA_CFLAGS="$COMMON_INC -DCONFIG_UFS_MEDIATEK_INTERNAL=1"

# 5. extcon-mtk-usb.ko (depends on charger_class, tcpc_class, mtk_charger_framework, mca_log)
w="$BDIR/extcon-mtk-usb"; symlink_tree "$SRC/drivers/misc/mediatek/extcon" "$w"
build_dir "extcon-mtk-usb" \
  CONFIG_EXTCON_MTK_USB=m \
  CONFIG_TCPC_CLASS=m \
  EXTRA_CFLAGS="$COMMON_INC -I$SRC/drivers/power/supply -I$SRC/drivers/misc/mediatek/typec/tcpc/inc -DCONFIG_TCPC_CLASS=1 -DCONFIG_SUPPORT_SOUTHCHIP_PDPHY=1"

# 6. mtu3.ko (from dev_klee)
w="$BDIR/mtu3"; symlink_tree "$SRC/drivers/usb/mtu3" "$w"
rm -f "$w/Makefile"
sed 's|$(srctree)/$(src)|$(src)|g' "$SRC/drivers/usb/mtu3/Makefile" > "$w/Makefile"
build_dir "mtu3" \
  CONFIG_DEVICE_MODULES_USB_MTU3=m \
  CONFIG_DEVICE_MODULES_USB_MTU3_DUAL_ROLE=y \
  CONFIG_TRACING=y \
  CONFIG_DEBUG_FS=y \
  EXTRA_CFLAGS="$COMMON_INC -I$COMMON/drivers/usb/gadget -I$COMMON/drivers/usb/gadget/function -I$COMMON/drivers/usb/typec -include $SRC/include/linux/soc/mediatek/mtk_sip_svc.h -DCONFIG_DEVICE_MODULES_USB_MTU3_DUAL_ROLE=1 -DCONFIG_DEVICE_MODULES_USB_MTU3_HOST=0 -DCONFIG_DEVICE_MODULES_USB_MTU3_GADGET=0 -DCONFIG_DEBUG_FS=1 -DCONFIG_TRACING=1 -DCONFIG_PDTEST_MODE=1 -ffile-prefix-map=$w=../kernel_device_modules-6.6/drivers/usb/mtu3"

# 7. xhci-mtk-hcd-v2.ko (from dev_klee; do NOT add -I$COMMON/drivers/usb/host which shadows xhci-trace.h!)
w="$BDIR/xhci-mtk-hcd-v2"; symlink_tree "$SRC/drivers/misc/mediatek/usb/usb_xhci" "$w"
rm -f "$w/Makefile"
sed 's|$(srctree)/$(src)|$(src)|g' "$SRC/drivers/misc/mediatek/usb/usb_xhci/Makefile" > "$w/Makefile"
build_dir "xhci-mtk-hcd-v2" \
  CONFIG_DEVICE_MODULES_USB_XHCI_MTK=m \
  CONFIG_DEBUG_FS=y \
  CONFIG_SND_USB_AUDIO=y \
  CONFIG_MTK_USB_OFFLOAD=m \
  EXTRA_CFLAGS="$COMMON_INC -I$w -I$SRC/drivers/misc/mediatek/usb/usb_offload -I$COMMON/sound/usb -DCONFIG_MTK_USB_OFFLOAD=1 -DCONFIG_SND_USB_AUDIO=1 -DCONFIG_DEBUG_FS=1"

# 8. usb_rndis (mtk_u_ether.ko + mtk_usb_f_rndis.ko)
w="$BDIR/usb_rndis"; symlink_tree "$SRC/drivers/misc/mediatek/usb/usb_rndis" "$w"
build_dir "usb_rndis" \
  CONFIG_MTK_USB_U_ETHER=m \
  CONFIG_MTK_USB_F_RNDIS=m \
  EXTRA_CFLAGS="$COMMON_INC -I$COMMON/drivers/usb/gadget -I$COMMON/drivers/usb/gadget/udc -I$SRC/drivers/misc/mediatek/rps -DCONFIG_MTK_NET_RPS=1"

echo ""
echo "=== BATCH 13A (USB / PCIe / UART / PHY) BUILD SUMMARY ==="
echo "  Modules OK  : $BUILT_OK .ko"
echo "  Groups FAIL : $BUILT_FAIL (${FAIL_LIST[*]:-none})"
echo "  Total .ko in $OUT : $(find "$OUT" -maxdepth 1 -name '*.ko' | wc -l)"
if (( BUILT_FAIL != 0 )); then exit 1; fi
