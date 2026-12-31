#!/usr/bin/env bash
set -euo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
source "$SCRIPT_DIR/env.sh"

DIST="$TURNER_ROOT/out/dist"
PREP="$TURNER_ROOT/out/kbuild_prep"
BDIR="$TURNER_ROOT/out/modules/batch5a_build"
OUT="$TURNER_ROOT/out/modules/batch5a"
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

# 1. Generate stock_deps.symvers ONLY for unported external dependencies (emi comes from Batch 5B!)
DEPS=()
for name in aee_aed mrdump; do
  if [ -f "$AUDIT_VB/${name}.ko" ]; then
    DEPS+=("$AUDIT_VB/${name}.ko")
  elif [ -f "$AUDIT_VD/${name}.ko" ]; then
    DEPS+=("$AUDIT_VD/${name}.ko")
  else
    echo "WARN: stock dep ${name}.ko not found"
  fi
done
python3 "$SCRIPT_DIR/gen_stock_dep_symvers.py" --out "$STOCK_SYMVERS" "${DEPS[@]}"

# 2. Merge ported Module.symvers (Batches 1, 3, 4, 5B; excluding STOCK_PREBUILT build dirs)
python3 "$SCRIPT_DIR/merge_symvers.py" \
  --ported-dirs \
    "$TURNER_ROOT/out/modules/batch1_build" \
    "$TURNER_ROOT/out/modules/batch3_build" \
    "$TURNER_ROOT/out/modules/batch4_build" \
    "$TURNER_ROOT/out/modules/batch5b_build" \
  --exclude-dirs ufs-mediatek-mod-ise system_heap mtk-dvfsrc-devfreq \
  --stock "$STOCK_SYMVERS" \
  --out "$EXTRA_SYMVERS"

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
    grep -E "error:|undefined|ERROR:" "$work/build.log" | head -n 15 | sed 's/^/    /' || tail -n 20 "$work/build.log" | sed 's/^/    /'
    BUILT_FAIL=$((BUILT_FAIL + 1))
    FAIL_LIST+=("$name")
  fi
}

COMMON_INC="-I$SRC/include -I$SRC/drivers/misc/mediatek/include -I$SRC/drivers/misc/mediatek/include/mt-plat"
SMI_INC="-I$SRC/drivers/memory -I$SRC/drivers/clk/mediatek -I$SRC/drivers/iommu -I$SRC/drivers/iommu/arm/arm-smmu-v3 -I$SRC/include/soc/mediatek -I$SRC/drivers/misc/mediatek/hw_sem -include $SRC/include/soc/mediatek/smi.h -include $SRC/include/dt-bindings/memory/mtk-memory-port.h -include $SRC/include/dt-bindings/memory/mtk-smi-larb-port.h -include $SRC/include/linux/soc/mediatek/mtk_sip_svc.h -Wno-macro-redefined"
IOMMU_INC="-I$SRC/drivers/misc/mediatek/iommu -I$SRC/drivers/iommu -I$SRC/drivers/iommu/arm/arm-smmu-v3 -I$SRC/drivers/dma-buf/heaps -I$SRC/drivers/misc/mediatek/trusted_mem -I$COMMON/drivers/iommu -include $SRC/include/soc/mediatek/smi.h -include $SRC/include/dt-bindings/memory/mtk-memory-port.h -include $SRC/include/dt-bindings/memory/mtk-smi-larb-port.h -Wno-macro-redefined -include $SRC/include/linux/soc/mediatek/mtk_sip_svc.h"

# --- Stage 1: mtk-smi, mtk_iommu_util, iommu_debug, iommu_engine, iommu_test, smmu_secure, mtk_gpu_iommu_mt6991, pkvm_smmu ---
w="$BDIR/mtk-smi"; rm -rf "$w"; mkdir -p "$w"
ln -sf "$SRC/drivers/memory/mtk-smi.c" "$w/"
cat > "$w/Kbuild" <<KB
ccflags-y += $SMI_INC $COMMON_INC -DCONFIG_MTK_AEE_FEATURE=1 -DCONFIG_DEVICE_MODULES_MTK_SMI=1 -DCONFIG_MTK_AEE_AED=1
obj-m += mtk-smi.o
KB
build_dir "mtk-smi"

w="$BDIR/mtk_iommu_util"; rm -rf "$w"; mkdir -p "$w"
ln -sf "$SRC/drivers/misc/mediatek/iommu/mtk-iommu-util.c" "$w/"
for f in "$SRC/drivers/misc/mediatek/iommu/"*.h; do [ -f "$f" ] && ln -sf "$f" "$w/"; done
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) $IOMMU_INC $COMMON_INC -DCONFIG_MTK_IOMMU_MISC=1 -DCONFIG_DEVICE_MODULES_MTK_IOMMU=1 -DCONFIG_DEVICE_MODULES_ARM_SMMU_V3=1 -DCONFIG_DEVICE_MODULES_MTK_SMI=1
obj-m += mtk_iommu_util.o
mtk_iommu_util-y := mtk-iommu-util.o
KB
build_dir "mtk_iommu_util"

for mod in iommu_debug iommu_engine iommu_test smmu_secure; do
  w="$BDIR/$mod"; rm -rf "$w"; mkdir -p "$w"
  ln -sf "$SRC/drivers/misc/mediatek/iommu/${mod}.c" "$w/"
  for f in "$SRC/drivers/misc/mediatek/iommu/"*.h; do [ -f "$f" ] && ln -sf "$f" "$w/"; done
  cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) $IOMMU_INC $COMMON_INC -DCONFIG_MTK_AEE_FEATURE=1 -DCONFIG_MTK_AEE_IPANIC=1 -DCONFIG_MTK_IOMMU_MISC=1 -DCONFIG_MTK_IOMMU_MISC_DBG_MODULE=1 -DCONFIG_MTK_IOMMU_MISC_SECURE=1 -DCONFIG_MTK_IOMMU_MISC_TEST=1 -DCONFIG_DEVICE_MODULES_ARM_SMMU_V3=1 -DCONFIG_DEVICE_MODULES_MTK_SMI=1 -DCONFIG_MTK_AEE_AED=1
obj-m += ${mod}.o
KB
  build_dir "$mod"
done

w="$BDIR/mtk_gpu_iommu_mt6991"; rm -rf "$w"; mkdir -p "$w"
ln -sf "$SRC/drivers/gpu/mediatek/gpu_iommu/gpu_iommu_mt6991.c" "$w/"
cat > "$w/Kbuild" <<KB
ccflags-y += -I$SRC/drivers/gpu/mediatek/gpufreq/v2/include -I$SRC/drivers/gpu/mediatek/ged/include -I$SRC/drivers/gpu/mediatek/gpueb/include -I$SRC/drivers/gpu/mediatek/mt-plat $COMMON_INC -Wno-unused-variable -Wno-unused-function -DCONFIG_MTK_GPU_MT6991_SUPPORT=1
obj-m += mtk_gpu_iommu_mt6991.o
mtk_gpu_iommu_mt6991-y := gpu_iommu_mt6991.o
KB
build_dir "mtk_gpu_iommu_mt6991"

# pkvm_smmu (use real copies in hyp/ for recursive Makefile.module build)
w="$BDIR/pkvm_smmu"; rm -rf "$w"; mkdir -p "$w"
cp -r "$SRC/drivers/misc/mediatek/pkvm_smmu/." "$w/"
ln -sfn "$SRC/drivers/misc/mediatek/include" "$BDIR/include"
cat > "$w/Makefile" <<MK
obj-m += pkvm_smmu.o
\$(obj)/hyp/kvm_nvhe.o: FORCE
	\$(Q)\$(MAKE) \$(build)=\$(obj)/hyp \$(obj)/hyp/kvm_nvhe.o
clean-files := hyp/hyp.lds hyp/hyp-reloc.S
ccflags-y += -I\$(src) -I$SRC/drivers/misc/mediatek/include
pkvm_smmu-objs += pkvm_smmu_host.o hyp/kvm_nvhe.o
MK
build_dir "pkvm_smmu"

# --- Stage 2: mtk-smi-dbg, mtk_smmu_qos, arm_smmu_v3, mtk-smmuv3-lmu, mtk-smmuv3-mpam-mon ---
w="$BDIR/mtk-smi-dbg"; rm -rf "$w"; mkdir -p "$w"
ln -sf "$SRC/drivers/misc/mediatek/smi/mtk-smi-dbg.c" "$w/"
for f in "$SRC/drivers/misc/mediatek/smi/"*.h; do [ -f "$f" ] && ln -sf "$f" "$w/"; done
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) $SMI_INC $COMMON_INC -DCONFIG_MTK_AEE_FEATURE=1 -DCONFIG_DEVICE_MODULES_MTK_SMI=1 -DCONFIG_MTK_EMI=1 -DCONFIG_DEVICE_MODULES_ARM_SMMU_V3=1 -DCONFIG_MTK_SMI_DEBUG=1
obj-m += mtk-smi-dbg.o
KB
build_dir "mtk-smi-dbg"

w="$BDIR/mtk_smmu_qos"; rm -rf "$w"; mkdir -p "$w"
ln -sf "$SRC/drivers/misc/mediatek/iommu/mtk_smmu_qos.c" "$w/"
for f in "$SRC/drivers/misc/mediatek/iommu/"*.h; do [ -f "$f" ] && ln -sf "$f" "$w/"; done
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) $IOMMU_INC $COMMON_INC -DCONFIG_DEVICE_MODULES_MTK_SMMU_QOS=1 -DCONFIG_DEVICE_MODULES_ARM_SMMU_V3=1 -DCONFIG_DEVICE_MODULES_MTK_SMI=1
obj-m += mtk_smmu_qos.o
KB
build_dir "mtk_smmu_qos"

w="$BDIR/arm_smmu_v3"; rm -rf "$w"; mkdir -p "$w"
for f in arm-smmu-v3.c arm-smmu-v3-common.c arm-smmu-v3-impl.c mtk-smmu-v3.c mtk-io-pgtable-arm.c io-pgtable-arm-common.c; do
  ln -sf "$SRC/drivers/iommu/arm/arm-smmu-v3/$f" "$w/"
done
for f in "$SRC/drivers/iommu/arm/arm-smmu-v3/"*.h; do [ -f "$f" ] && ln -sf "$f" "$w/"; done
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I$SRC/drivers/misc/mediatek/iommu -I$COMMON/drivers/iommu/arm/arm-smmu-v3 -I$COMMON/drivers/iommu -include $SRC/include/soc/mediatek/smi.h -include $SRC/include/dt-bindings/memory/mtk-memory-port.h -include $SRC/include/dt-bindings/memory/mtk-smi-larb-port.h $COMMON_INC -Wno-macro-redefined -DCONFIG_DEVICE_MODULES_ARM_SMMU_V3=1 -DCONFIG_DEVICE_MODULES_MTK_SMI=1 -DCONFIG_MTK_IOMMU_MISC=1 -DCONFIG_MTK_IOMMU_MISC_DBG=1 -DCONFIG_MTK_IOMMU_MISC_SECURE=1 -DCONFIG_MTK_PKVM_SMMU=1
obj-m += arm_smmu_v3.o
arm_smmu_v3-y := arm-smmu-v3.o arm-smmu-v3-common.o arm-smmu-v3-impl.o mtk-smmu-v3.o mtk-io-pgtable-arm.o io-pgtable-arm-common.o
KB
build_dir "arm_smmu_v3"

for mod in mtk-smmuv3-lmu mtk-smmuv3-mpam-mon; do
  w="$BDIR/$mod"; rm -rf "$w"; mkdir -p "$w"
  ln -sf "$SRC/drivers/iommu/arm/arm-smmu-v3/${mod}.c" "$w/"
  for f in "$SRC/drivers/iommu/arm/arm-smmu-v3/"*.h; do [ -f "$f" ] && ln -sf "$f" "$w/"; done
  cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I$SRC/drivers/misc/mediatek/iommu -I$COMMON/drivers/iommu/arm/arm-smmu-v3 -include $SRC/include/soc/mediatek/smi.h -include $SRC/include/dt-bindings/memory/mtk-memory-port.h -include $SRC/include/dt-bindings/memory/mtk-smi-larb-port.h $COMMON_INC -Wno-macro-redefined -DCONFIG_DEVICE_MODULES_ARM_SMMU_V3=1 -DCONFIG_DEVICE_MODULES_MTK_SMI=1
obj-m += ${mod}.o
KB
  build_dir "$mod"
done

# --- Stage 3: mtk-smmuv3-pmu (depends on arm_smmu_v3 + mtk_iommu_util) ---
w="$BDIR/mtk-smmuv3-pmu"; rm -rf "$w"; mkdir -p "$w"
ln -sf "$SRC/drivers/iommu/arm/arm-smmu-v3/mtk-smmuv3-pmu.c" "$w/"
for f in "$SRC/drivers/iommu/arm/arm-smmu-v3/"*.h; do [ -f "$f" ] && ln -sf "$f" "$w/"; done
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I$SRC/drivers/misc/mediatek/iommu -I$COMMON/drivers/iommu/arm/arm-smmu-v3 -include $SRC/include/soc/mediatek/smi.h -include $SRC/include/dt-bindings/memory/mtk-memory-port.h -include $SRC/include/dt-bindings/memory/mtk-smi-larb-port.h $COMMON_INC -Wno-macro-redefined -DCONFIG_DEVICE_MODULES_ARM_SMMU_V3=1 -DCONFIG_DEVICE_MODULES_MTK_SMI=1 -DCONFIG_DEVICE_MODULES_MTK_SMMU_V3_PMU=1
obj-m += mtk-smmuv3-pmu.o
KB
build_dir "mtk-smmuv3-pmu"

echo ""
echo "=== BATCH 5A BUILD SUMMARY ==="
echo "  Modules OK  : $BUILT_OK .ko"
echo "  Groups FAIL : $BUILT_FAIL (${FAIL_LIST[*]:-none})"
echo "  Total .ko in $OUT : $(find "$OUT" -maxdepth 1 -name '*.ko' | wc -l)"
if (( BUILT_FAIL != 0 )); then exit 1; fi
