#!/usr/bin/env bash
set -euo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
source "$SCRIPT_DIR/env.sh"

DIST="$TURNER_ROOT/out/dist"
PREP="$TURNER_ROOT/out/kbuild_prep"
BDIR="$TURNER_ROOT/out/modules/batch7b_build"
OUT="$TURNER_ROOT/out/modules/batch7b"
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

# 1. External unported stock provider .ko for Batch 7B (2 providers)
DEPS=()
for name in system_heap ufs-mediatek-mod-ise; do
  if [ -f "$AUDIT_VB/${name}.ko" ]; then
    DEPS+=("$AUDIT_VB/${name}.ko")
  elif [ -f "$AUDIT_VD/${name}.ko" ]; then
    DEPS+=("$AUDIT_VD/${name}.ko")
  else
    echo "WARN: stock dep ${name}.ko not found"
  fi
done
python3 "$SCRIPT_DIR/gen_stock_dep_symvers.py" --out "$STOCK_SYMVERS" "${DEPS[@]}"

# 2. Merge ported Module.symvers (Batches 1..7A; excluding all 8 STOCK_PREBUILT ref builds)
python3 "$SCRIPT_DIR/merge_symvers.py" \
  --ported-dirs \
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
  --exclude-dirs \
    ufs-mediatek-mod-ise system_heap mtk-dvfsrc-devfreq \
    mdp_drv_mt6991 mtk-mml \
    cpufreq_sugov_ext scheduler mtk_fpsgo \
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
  local mpath="$work"
  echo "=== [$name] ==="
  if [[ ${prepare_global17:-0} == 1 ]]; then
    record_global17 "$name" "$mpath" "$@"
    return
  fi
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
    grep -E "error:|undefined|ERROR:" "$work/build.log" | head -n 18 | sed 's/^/    /' || tail -n 20 "$work/build.log" | sed 's/^/    /'
    BUILT_FAIL=$((BUILT_FAIL + 1))
    FAIL_LIST+=("$name")
  fi
}

COMMON_INC="-I$SRC/include -I$SRC/drivers/misc/mediatek/include -I$SRC/drivers/misc/mediatek/include/mt-plat -Wno-macro-redefined -Wno-unused-variable -Wno-unused-function -Wno-unused-but-set-variable"
HDR_OVR="-include $SRC/include/linux/soc/mediatek/mtk_sip_svc.h"
TMEM_ROOT="$SRC/drivers/misc/mediatek/trusted_mem"
GZ_ROOT="$SRC/drivers/misc/mediatek/geniezone"
MKP_ROOT="$SRC/drivers/misc/mediatek/mkp"
MASP_ROOT="$SRC/drivers/misc/mediatek/masp"
AEE_ROOT="$SRC/drivers/misc/mediatek/aee"

# --- Wave 1 (12 modules) ---

w="$BDIR/ffa_v11"; rm -rf "$w"; mkdir -p "$w/ffa_v11"
cp -rs "$TMEM_ROOT/ffa_v11/." "$w/ffa_v11/"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I$TMEM_ROOT -I$TMEM_ROOT/public $COMMON_INC -DCONFIG_ARM_FFA_TRANSPORT=1 -DCONFIG_ARM_FFA_SMCCC=1
obj-m += ffa_v11.o
ffa_v11-y := ffa_v11/bus.o ffa_v11/driver.o ffa_v11/smccc.o
KB
build_dir "ffa_v11"

w="$BDIR/mkp"; rm -rf "$w"; mkdir -p "$w"
cp -rs "$MKP_ROOT/." "$w/"
rm -f "$w/Makefile" "$w/Kconfig"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I$MKP_ROOT -I$GZ_ROOT/public -I$AEE_ROOT/mrdump -I$COMMON/drivers/android -I$COMMON/security/selinux/include -DTEXT_OFFSET=0x0 -DDEMO_MKP -DDEBUG_MKP_ENABLED $COMMON_INC
obj-m += mkp.o
mkp-y := mkp_main.o policy.o mkp_hvc.o mkp_api.o ksym.o mkp_demo.o mkp_rbtree.o helper.o mkp_module.o ext/mkp_pcpu.o
KB
build_dir "mkp"

w="$BDIR/mtk-ise-mailbox"; rm -rf "$w"; mkdir -p "$w"
ln -sf "$SRC/drivers/mailbox/mtk-ise-mailbox.c" "$SRC/drivers/mailbox/mtk-ise-mailbox.h" "$w/"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) $COMMON_INC $HDR_OVR
obj-m += mtk-ise-mailbox.o
KB
build_dir "mtk-ise-mailbox"

# pKVM modules require real copies for recursive hyp/Makefile.module build
w="$BDIR/pkvm_mgmt"; rm -rf "$w"; mkdir -p "$w"
cp -r "$SRC/drivers/misc/mediatek/pkvm_mgmt/." "$w/"
ln -sfn "$SRC/drivers/misc/mediatek/include" "$BDIR/include"
echo "ccflags-y += -include $SRC/include/linux/soc/mediatek/mtk_sip_svc.h" >> "$w/hyp/Makefile"
cat > "$w/Makefile" <<MK
obj-m += pkvm_mgmt.o
\$(obj)/hyp/kvm_nvhe.o: FORCE
	\$(Q)\$(MAKE) \$(build)=\$(obj)/hyp \$(obj)/hyp/kvm_nvhe.o
clean-files := hyp/hyp.lds hyp/hyp-reloc.S
ccflags-y += -I\$(src) -I$SRC/drivers/misc/mediatek/include -I$SRC/include
pkvm_mgmt-objs += pkvm_mgmt_host.o hyp/kvm_nvhe.o
MK
build_dir "pkvm_mgmt"

w="$BDIR/pkvm_mkp"; rm -rf "$w"; mkdir -p "$w"
cp -r "$SRC/drivers/misc/mediatek/pkvm_mkp/." "$w/"
cat > "$w/Makefile" <<MK
obj-m += pkvm_mkp.o
\$(obj)/hyp/kvm_nvhe.o: FORCE
	\$(Q)\$(MAKE) \$(build)=\$(obj)/hyp \$(obj)/hyp/kvm_nvhe.o
clean-files := hyp/hyp.lds hyp/hyp-reloc.S
ccflags-y += -I\$(src) -I$GZ_ROOT/public -I$MKP_ROOT -I$AEE_ROOT/mrdump -I$COMMON/drivers/android -I$COMMON/security/selinux/include -I$SRC/drivers/misc/mediatek/include -I$SRC/include -DTEXT_OFFSET=0x0 -DDEMO_MKP -DDEBUG_MKP_ENABLED -Wno-unused-but-set-variable
pkvm_mkp-objs := mkp_main.o policy.o mkp_hvc.o mkp_api.o ksym.o hyp/kvm_nvhe.o mkp_demo.o mkp_rbtree.o helper.o mkp_module.o ext/mkp_pcpu.o
MK
build_dir "pkvm_mkp"

w="$BDIR/pkvm_tmem"; rm -rf "$w"; mkdir -p "$w"
cp -r "$SRC/drivers/misc/mediatek/pkvm_tmem/." "$w/"
cat > "$w/Makefile" <<MK
obj-m += pkvm_tmem.o
\$(obj)/hyp/kvm_nvhe.o: FORCE
	\$(Q)\$(MAKE) \$(build)=\$(obj)/hyp \$(obj)/hyp/kvm_nvhe.o
clean-files := hyp/hyp.lds hyp/hyp-reloc.S
ccflags-y += -I\$(src) -I$SRC/drivers/misc/mediatek/include -I$SRC/include
pkvm_tmem-objs += pkvm_tmem_host.o hyp/kvm_nvhe.o
MK
build_dir "pkvm_tmem"

w="$BDIR/rpmb"; rm -rf "$w"; mkdir -p "$w"
cp -rs "$SRC/drivers/char/rpmb/." "$w/"
rm -f "$w/Makefile" "$w/Kconfig"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -D__CHECK_ENDIAN $COMMON_INC -DCONFIG_RPMB=1
obj-m += rpmb.o
rpmb-y := core.o
KB
build_dir "rpmb"

w="$BDIR/sec-rng"; rm -rf "$w"; mkdir -p "$w"
ln -sf "$SRC/drivers/char/hw_random/sec-rng.c" "$w/"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) $COMMON_INC
obj-m += sec-rng.o
KB
build_dir "sec-rng"

w="$BDIR/sec"; rm -rf "$w"; mkdir -p "$w"
cp -rs "$MASP_ROOT/." "$w/"
rm -f "$w/Makefile" "$w/Kconfig"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I$MASP_ROOT/asfv3/inc $COMMON_INC
obj-m += sec.o
sec-y := asfv3/sec/sec_boot_core.o asfv3/sec/sec_mod_core.o asfv3/sec/sec_osal.o asfv3/sec/sec_mod.o asfv3/sec/sec_lib.o asfv3/sec/sec_ao.o
KB
build_dir "sec"

w="$BDIR/teeperf"; rm -rf "$w"; mkdir -p "$w"
cp -rs "$SRC/drivers/tee/teeperf/." "$w/"
rm -f "$w/Makefile" "$w/Kconfig"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) $COMMON_INC
obj-m += teeperf.o
teeperf-y := main.o user.o
KB
build_dir "teeperf"

w="$BDIR/tui-common"; rm -rf "$w"; mkdir -p "$w"
ln -sf "$SRC/drivers/input/touchscreen/tui-common.c" "$SRC/drivers/input/touchscreen/tui-common.h" "$w/"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) $COMMON_INC
obj-m += tui-common.o
KB
build_dir "tui-common"

w="$BDIR/gz_trusty_mod"; rm -rf "$w"; mkdir -p "$w"
cp -rs "$GZ_ROOT/gz-trusty/." "$w/"
rm -f "$w/Makefile" "$w/Kconfig"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I$GZ_ROOT/public -I$GZ_ROOT/include $COMMON_INC -DCONFIG_MTK_ENABLE_GENIEZONE=1
obj-m += gz_trusty_mod.o
gz_trusty_mod-y := trusty.o smcnr-table.o
KB
build_dir "gz_trusty_mod"

# --- Wave 2 (5 modules) ---

w="$BDIR/rpmb-mtk"; rm -rf "$w"; mkdir -p "$w"
cp -rs "$SRC/drivers/char/rpmb/." "$w/"
rm -f "$w/Makefile" "$w/Kconfig"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I$SRC/drivers/ufs -I$SRC/drivers/mmc/host -I$SRC/drivers/mmc/core -I$COMMON/drivers/ufs -I$COMMON/drivers/mmc/host -I$COMMON/drivers/mmc/core -D__CHECK_ENDIAN $COMMON_INC -DCONFIG_RPMB=1 -DCONFIG_DEVICE_MODULES_SCSI_UFS_MEDIATEK=1 -DCONFIG_DEVICE_MODULES_MMC_MTK_PRO=1 -DCONFIG_DEVICE_MODULES_MMC_DEBUG=1
obj-m += rpmb-mtk.o
KB
build_dir "rpmb-mtk"

for spec in "gz_ipc_mod:trusty-ipc.o" "gz_irq_mod:trusty-irq.o" "gz_log_mod:gz-log.o" "gz_virtio_mod:trusty-virtio.o trusty-mem.o"; do
  mod="${spec%%:*}"
  objs="${spec#*:}"
  w="$BDIR/$mod"; rm -rf "$w"; mkdir -p "$w"
  cp -rs "$GZ_ROOT/gz-trusty/." "$w/"
  rm -f "$w/Makefile" "$w/Kconfig"
  cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I$GZ_ROOT/public -I$GZ_ROOT/include $COMMON_INC -DCONFIG_MTK_ENABLE_GENIEZONE=1 -DCONFIG_MTK_GZ_IRQ=1 -DCONFIG_MTK_GZ_VIRTIO=1 -DCONFIG_MTK_GZ_VIRTIO_IPC=1 -DCONFIG_MTK_GZ_LOG=1
obj-m += ${mod}.o
${mod}-y := ${objs}
KB
  build_dir "$mod"
done

# --- Wave 3 (1 module): gz_tz_system (from bsp-warhol-w-oss) ---

w="$BDIR/gz_tz_system"; rm -rf "$w"; mkdir -p "$w"
cp -rs "$GZ_ROOT/." "$w/"
rm -f "$w/Makefile" "$w/Kconfig"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I$GZ_ROOT/include -I$GZ_ROOT/public -I$TMEM_ROOT/public -I$TMEM_ROOT/ssmr -I$SRC/drivers/dma-buf/heaps $COMMON_INC -DCONFIG_MTK_ENABLE_GENIEZONE=1 -DCONFIG_MTK_GZ_KREE=1 -DCONFIG_MTK_GZ_TZ_SYSTEM=1 -DCONFIG_ARM_FFA_TRANSPORT=1
obj-m += gz_tz_system.o
gz_tz_system-y := tz_system.o mtee-kree/tz_mmap.o mtee-kree/kree_mem.o
KB
build_dir "gz_tz_system"

# --- Wave 4 (1 module): tmem_ffa ---

w="$BDIR/tmem_ffa"; rm -rf "$w"; mkdir -p "$w"
cp -rs "$TMEM_ROOT/." "$w/"
rm -f "$w/Makefile" "$w/Kconfig"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I$TMEM_ROOT -I$TMEM_ROOT/public -I$TMEM_ROOT/ssmr -I$TMEM_ROOT/ssheap -I$GZ_ROOT/public -I$GZ_ROOT/include $COMMON_INC -DCONFIG_ARM_FFA_TRANSPORT=1 -DCONFIG_MTK_TRUSTED_MEMORY_SUBSYSTEM=1 -DCONFIG_MTK_ENABLE_GENIEZONE=1 -DCONFIG_MTK_GZ_KREE=1 -DMTEE_DEVICES_SUPPORT=1 -DCONFIG_MTK_SECURE_MEM_SUPPORT=1 -DTEE_DEVICES_SUPPORT=1 -DCONFIG_MTK_PROT_MEM_SSHEAP_V2=1
obj-m += tmem_ffa.o
tmem_ffa-y := dev_mgr.o entry.o region_mgr.o ssmr_mgr.o peer_mgr.o proc.o ssheap_proc.o alloc_api.o ssmr/memory_ssmr.o ssheap/ssheap_lib.o mtee_devices.o mtee_impl/mtee_ops.o mtee_impl/mtee_invoke.o mtee_impl/tmem_ffa.o tee_devices.o tee_impl/tee_invoke.o
KB
build_dir "tmem_ffa"

# --- Wave 5 (1 module): mtk_sec_heap ---

w="$BDIR/mtk_sec_heap"; rm -rf "$w"; mkdir -p "$w"
ln -sf "$SRC/drivers/dma-buf/heaps/"*.c "$SRC/drivers/dma-buf/heaps/"*.h "$w/"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I$SRC/drivers/iommu -I$SRC/drivers/misc/mediatek/iommu -I$SRC/drivers/iommu/arm/arm-smmu-v3 -I$TMEM_ROOT -I$TMEM_ROOT/public -I$SRC/drivers/misc/mediatek/monitor_hang $COMMON_INC -include $SRC/include/dt-bindings/memory/mtk-memory-port.h -include $SRC/include/soc/mediatek/smi.h -DCONFIG_DEVICE_MODULES_MTK_SMI=1 -DCONFIG_DEVICE_MODULES_ARM_SMMU_V3=1 -DCONFIG_MTK_PKVM_SMMU=1 -DCONFIG_MTK_PKVM_TMEM=1 -DCONFIG_MTK_PROT_MEM_SSHEAP_V2=1 -DCONFIG_MTK_TRUSTED_MEMORY_SUBSYSTEM=1 -DCONFIG_ARM_FFA_TRANSPORT=1
obj-m += mtk_sec_heap.o
KB
build_dir "mtk_sec_heap"

# --- Wave 6 (3 modules): gz_main_mod, sapu, widevine_driver ---

w="$BDIR/gz_main_mod"; rm -rf "$w"; mkdir -p "$w"
cp -rs "$GZ_ROOT/." "$w/"
rm -f "$w/Makefile" "$w/Kconfig"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I$GZ_ROOT/include -I$GZ_ROOT/public -I$TMEM_ROOT/public -I$TMEM_ROOT/ssmr -I$SRC/drivers/dma-buf/heaps $COMMON_INC -DCONFIG_MTK_ENABLE_GENIEZONE=1 -DCONFIG_MTK_GZ_KREE=1 -DCONFIG_MTK_GZ_MAIN=1 -DCONFIG_MTK_GZ_VIRTIO_IPC=1 -DCONFIG_MTK_GZ_VIRTIO=1 -DCONFIG_MTK_GZ_IRQ=1 -Dgz_trusty_fast_call32=trusty_fast_call32 -Dgz_trusty_std_call32=trusty_std_call32 -Dgz_trusty_adjust_task_attr=trusty_adjust_task_attr -Dgz_tipc_set_default_cpumask=tipc_set_default_cpumask -DCONFIG_MTK_TRUSTED_MEMORY_SUBSYSTEM=1 -DCONFIG_ARM_FFA_TRANSPORT=1 -include $GZ_ROOT/public/gz-trusty/trusty.h -include $GZ_ROOT/public/gz-trusty/trusty_ipc.h
obj-m += gz_main_mod.o
gz_main_mod-y := gz_main.o mtee_ut/gz_ut.o mtee_ut/gz_shmem_ut.o mtee_ut/gz_vreg_ut.o mtee_ut/gz_chmem_ut.o gz_ffa.o
KB
build_dir "gz_main_mod"

w="$BDIR/sapu"; rm -rf "$w"; mkdir -p "$w"
cp -rs "$SRC/drivers/misc/mediatek/apusys/sapu/." "$w/"
rm -f "$w/Makefile" "$w/Kconfig"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I$SRC/drivers/misc/mediatek/apusys/sapu/platform -I$SRC/drivers/dma-buf/heaps -I$GZ_ROOT/public -I$SRC/drivers/iommu/arm/arm-smmu-v3 $COMMON_INC -include $SRC/include/soc/mediatek/smi.h -DCONFIG_DEVICE_MODULES_MTK_SMI=1 -DCONFIG_MTK_ENABLE_GENIEZONE=1 -DCONFIG_MTK_GZ_KREE=1
obj-m += sapu.o
sapu-y := sapu_init.o sapu_driver.o platform/sapu_plat.o platform/sapu_cb/sapu_cb_common.o platform/sapu_cb/power/sapu_cb_pwr_ctrl_v1.o platform/sapu_cb/power/sapu_cb_pwr_ctrl_v2.o
KB
build_dir "sapu"

w="$BDIR/widevine_driver"; rm -rf "$w"; mkdir -p "$w"
cp -rs "$SRC/drivers/misc/mediatek/widevine_drm/." "$w/"
rm -f "$w/Makefile" "$w/Kconfig"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I$SRC/drivers/dma-buf/heaps $COMMON_INC
obj-m += widevine_driver.o
KB
build_dir "widevine_driver"

echo ""
echo "=== BATCH 7B (TEE/GenieZone/Security) BUILD SUMMARY ==="
echo "  Modules OK  : $BUILT_OK .ko"
echo "  Groups FAIL : $BUILT_FAIL (${FAIL_LIST[*]:-none})"
echo "  Total .ko in $OUT : $(find "$OUT" -maxdepth 1 -name '*.ko' | wc -l)"
if (( BUILT_FAIL != 0 )); then exit 1; fi
