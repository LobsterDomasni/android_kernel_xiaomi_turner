#!/usr/bin/env bash
set -euo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
source "$SCRIPT_DIR/env.sh"

DIST="$TURNER_ROOT/out/dist"
PREP="$TURNER_ROOT/out/kbuild_prep"
BDIR="$TURNER_ROOT/out/modules/batch3_build"
OUT="$TURNER_ROOT/out/modules/batch3"
COMMON="$TURNER_AOSP/common"
SRC="$TURNER_ROOT"
AUDIT_VB="$TURNER_AUDIT/vendor_boot/ramdisk0/lib/modules"
STOCK_SYMVERS="$BDIR/stock_deps.symvers"
EXTRA_SYMVERS="$BDIR/extra.symvers"

if [ ! -f "$PREP/scripts/mod/modpost" ]; then
  echo "ERROR: $PREP not prepared. Run scripts/build_batch1_mainline.sh first."
  exit 1
fi

mkdir -p "$BDIR" "$OUT"
rm -f "$OUT"/*.ko

# 1. Generate stock dependency symvers (for yet-unported vendor_boot deps; gitignored under out/)
python3 "$SCRIPT_DIR/gen_stock_dep_symvers.py" --out "$STOCK_SYMVERS" \
  "$AUDIT_VB/mrdump.ko" \
  "$AUDIT_VB/irq-dbg.ko" \
  "$AUDIT_VB/rpmb.ko" \
  "$AUDIT_VB/mtk-ise-mailbox.ko" \
  "$AUDIT_VB/ise_lpm.ko" \
  "$AUDIT_VB/ufs-mediatek-dbg.ko"

cp -f "$DIST/kernel_aarch64_Module.symvers" "$PREP/Module.symvers"
ln -sf "$DIST/vmlinux" "$PREP/vmlinux"
cp -f "$STOCK_SYMVERS" "$EXTRA_SYMVERS"

# Helper to build a Kbuild dir
build_mod() {
  local name="$1"
  local work="$BDIR/$name"
  shift
  echo "=== Building $name ==="
  if make -C "$PREP" M="$work" \
      ARCH=arm64 LLVM=1 LLVM_IAS=1 \
      DEVICE_MODULES_PATH="$SRC" \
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
    echo "  [FAIL] $name (see $work/build.log)"
    tail -n 40 "$work/build.log"
    return 1
  fi
}

# 2. blocktag.ko (core + mictx + earaio + ufs + mmc + fuse-trace; no fscmd-trace/pm-trace in stock)
work="$BDIR/blocktag"; rm -rf "$work"; mkdir -p "$work"
for f in "$SRC/drivers/misc/mediatek/blocktag/"*.c "$SRC/drivers/misc/mediatek/blocktag/"*.h; do
  [ -f "$f" ] && ln -sf "$f" "$work/"
done
cat > "$work/Kbuild" <<KB
ccflags-y += -I\$(src) -I$SRC/drivers/misc/mediatek/blocktag -I$SRC/drivers/misc/mediatek/include -I$SRC/drivers/misc/mediatek/include/mt-plat -I$SRC/drivers/misc/mediatek/include/mt-plat -I$SRC/drivers/ufs -I$COMMON/include -I$COMMON/include/scsi -I$COMMON/include/ufs -I$COMMON/drivers/mmc/core -I$COMMON/drivers/ufs/core -I$COMMON/fs/fuse
ccflags-y += -DCONFIG_MTK_BLOCK_IO_TRACER=1 -DCONFIG_DEVICE_MODULES_SCSI_UFS_MEDIATEK=1 -DCONFIG_DEVICE_MODULES_MMC_MTK_PRO=1 -DCONFIG_MTK_FUSE_TRACER=1 -DCONFIG_MTK_AEE_IPANIC=1 -DCONFIG_MTK_AEE_FEATURE=1
obj-m += blocktag.o
blocktag-y := blocktag-mictx.o blocktag-core.o blocktag-earaio.o blocktag-ufs.o blocktag-mmc.o blocktag-fuse-trace.o
KB
build_mod "blocktag"

# 3. cqhci.ko (cqhci-core + cqhci-crypto, linked against newly built blocktag.ko symvers!)
work="$BDIR/cqhci"; rm -rf "$work"; mkdir -p "$work"
ln -sf "$SRC/drivers/mmc/host/cqhci-core.c" "$work/"
ln -sf "$SRC/drivers/mmc/host/cqhci-crypto.c" "$work/"
cat > "$work/Kbuild" <<KB
ccflags-y += -I$COMMON/drivers/mmc/host -I$SRC/drivers/misc/mediatek/include -I$SRC/drivers/misc/mediatek/include/mt-plat -I$SRC/drivers/misc/mediatek/blocktag -I$SRC/drivers/ufs -I$COMMON/include/ufs -I$COMMON/drivers/ufs/core
ccflags-y += -DCONFIG_DEVICE_MODULES_MMC_CQHCI=1 -DCONFIG_MMC_CRYPTO=1 -DCONFIG_MTK_BLOCK_IO_TRACER=1 -DCONFIG_DEVICE_MODULES_MMC_MTK_PRO=1 -DCONFIG_DEVICE_MODULES_SCSI_UFS_MEDIATEK=1
obj-m += cqhci.o
cqhci-y := cqhci-core.o cqhci-crypto.o
KB
build_mod "cqhci"

# 4. ufs-mediatek-mod-ise.ko (with Option 2 UFS devfreq -22 fix!)
work="$BDIR/ufs-mediatek-mod-ise"; rm -rf "$work"; mkdir -p "$work/vendor"
for f in "$SRC/drivers/ufs/"*.c "$SRC/drivers/ufs/"*.h; do
  [ -f "$f" ] && ln -sf "$f" "$work/"
done
for f in "$SRC/drivers/ufs/vendor/"*.c "$SRC/drivers/ufs/vendor/"*.h; do
  [ -f "$f" ] && ln -sf "$f" "$work/vendor/"
done
cat > "$work/Kbuild" <<KB
ccflags-y += -I$SRC/include -I$SRC/drivers/clk/mediatek -I$SRC/drivers/misc/mediatek/include -I$SRC/drivers/misc/mediatek/include/mt-plat -I$SRC/drivers/misc/mediatek/blocktag -I$SRC/drivers/misc/mediatek/power_throttling -I$SRC/drivers/misc/mediatek/include/mt-plat -I\$(src) -I\$(src)/vendor
ccflags-y += -I$COMMON/include/ufs -I$COMMON/include/scsi -I$COMMON/drivers/ufs -I$COMMON/drivers/ufs/core -I$COMMON/drivers/ufs/host -I$COMMON/drivers/devfreq -I$COMMON/drivers/scsi -I$COMMON/kernel -I$COMMON/block
ccflags-y += -DCONFIG_DEVICE_MODULES_SCSI_UFS_MEDIATEK=1 -DCONFIG_MTK_BLOCK_IO_TRACER=1 -DCONFIG_RPMB=1 -DCONFIG_MTK_AEE_FEATURE=1 -DCONFIG_MTK_AEE_IPANIC=1 -DCONFIG_SCSI_UFS_MEDIATEK_DBG=1 -DCONFIG_DEVICE_MODULES_MMC_MTK_PRO=1
obj-m += ufs-mediatek-mod-ise.o
ufs-mediatek-mod-ise-y := ufs-mediatek.o ufs-mediatek-sysfs.o ufs-mediatek-mimic.o ufs-mediatek-mbrain.o ufs-mediatek-btag.o ufs-mediatek-rpmb.o ufs-mediatek-ise.o
KB
build_mod "ufs-mediatek-mod-ise"

echo "=== SUMMARY OF BUILT BATCH 3 MODULES ($OUT) ==="
ls -lh "$OUT"
