#!/usr/bin/env bash
set -euo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
source "$SCRIPT_DIR/env.sh"

DIST="$TURNER_ROOT/out/dist"
PREP="$TURNER_ROOT/out/kbuild_prep"
BDIR="$TURNER_ROOT/out/modules/batch6b_build"
OUT="$TURNER_ROOT/out/modules/batch6b"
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

# 1. External unported stock provider .ko for Batch 6B (6 providers)
DEPS=()
for name in \
  aee_aed i2c-mt65xx miev mtk_bp_thl richtek_spm_cls scheduler; do
  if [ -f "$AUDIT_VB/${name}.ko" ]; then
    DEPS+=("$AUDIT_VB/${name}.ko")
  elif [ -f "$AUDIT_VD/${name}.ko" ]; then
    DEPS+=("$AUDIT_VD/${name}.ko")
  else
    echo "WARN: stock dep ${name}.ko not found"
  fi
done
python3 "$SCRIPT_DIR/gen_stock_dep_symvers.py" --out "$STOCK_SYMVERS" "${DEPS[@]}"

# 2. Merge ported Module.symvers (Batches 1..6A; excluding all 8 STOCK_PREBUILT ref builds)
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
  local subdir=""
  if [ "${1:-}" = "--subdir" ]; then
    subdir="$2"
    shift 2
  fi
  local mpath="$work"
  [ -n "$subdir" ] && mpath="$work/$subdir"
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

SND_MTK="$SRC/sound/soc/mediatek"
SND_CODECS="$SRC/sound/soc/codecs"
AUDIO_IPI="$SRC/drivers/misc/mediatek/audio_ipi"
ADSP_INC="$SRC/drivers/misc/mediatek/adsp/include"
SCP_INC="$SRC/drivers/misc/mediatek/scp/include"
SCP_RV="$SRC/drivers/misc/mediatek/scp/rv"
VOW_ROOT="$SRC/drivers/misc/mediatek/vow"

COMMON_INC="-I$SRC/include -I$SRC/drivers/misc/mediatek/include -I$SRC/drivers/misc/mediatek/include/mt-plat -Wno-macro-redefined -Wno-unused-variable -Wno-unused-function -Wno-unused-but-set-variable -Wno-format"
HDR_OVR="-include $SRC/include/linux/soc/mediatek/mtk_sip_svc.h"
AUDIO_INC="-I$SRC/drivers/misc/mediatek/slbc -I$SND_MTK/common -I$SND_MTK/audio_dsp -I$SND_MTK/audio_scp -I$AUDIO_IPI/include -I$ADSP_INC -I$SCP_INC -I$SCP_RV"

# --- Wave 1: mtk-afe-external, audio_ipi, mt6681-accdet, mtk-vow ---

w="$BDIR/mtk-afe-external"; rm -rf "$w"; mkdir -p "$w"
ln -sf "$SND_MTK/common/mtk-afe-external.c" "$w/"
ln -sf "$SND_MTK/common/"*.h "$w/" 2>/dev/null || true
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) $AUDIO_INC $COMMON_INC
obj-m += mtk-afe-external.o
KB
build_dir "mtk-afe-external"

w="$BDIR/audio_ipi"; rm -rf "$w"; mkdir -p "$w/common" "$w/v4"
ln -sf "$AUDIO_IPI/common/"*.c "$w/common/"
ln -sf "$AUDIO_IPI/v4/"*.c "$w/v4/"
ln -sf "$AUDIO_IPI/v4/"*.h "$w/v4/" 2>/dev/null || true
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I$AUDIO_IPI/include $AUDIO_INC $COMMON_INC $HDR_OVR -DCONFIG_MTK_AUDIODSP_SUPPORT=1
obj-m += audio_ipi.o
audio_ipi-y := common/audio_ipi.o common/audio_task_manager.o common/audio_messenger_ipi.o common/audio_ipi_queue.o common/adsp_ipi_queue.o common/audio_ipi_dma.o common/audio_ringbuf.o common/audio_ipi_platform_common.o common/audio_ipi_auto.o v4/audio_ipi_platform.o
KB
build_dir "audio_ipi"

w="$BDIR/mt6681-accdet"; rm -rf "$w"; mkdir -p "$w"
ln -sf "$SND_CODECS/mt6681-accdet.c" "$w/"
ln -sf "$SND_CODECS/mt6681"*.h "$w/"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) $AUDIO_INC $COMMON_INC
ccflags-y += -I$SND_CODECS
obj-m += mt6681-accdet.o
KB
build_dir "mt6681-accdet"

w="$BDIR/mtk-vow"; rm -rf "$w"; mkdir -p "$w"
ln -sf "$VOW_ROOT/ver02/"*.c "$w/"
ln -sf "$VOW_ROOT/ver02/"*.h "$w/" 2>/dev/null || true
ln -sf "$VOW_ROOT/"*.h "$w/" 2>/dev/null || true
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I$VOW_ROOT -I$VOW_ROOT/ver02 $AUDIO_INC $COMMON_INC -DCONFIG_MTK_TINYSYS_SCP_SUPPORT=1
obj-m += mtk-vow.o
mtk-vow-y := vow.o vow_scp.o
KB
build_dir "mtk-vow"

# --- Wave 2: mtk-scp-ultra, mtk-scp-vow, snd-soc-audiodsp-common, snd-soc-mt6681 ---

w="$BDIR/mtk-scp-ultra"; rm -rf "$w"; mkdir -p "$w"
ln -sf "$SND_MTK/ultrasound/ultra_common/"*.c "$w/"
ln -sf "$SND_MTK/ultrasound/ultra_common/"*.h "$w/" 2>/dev/null || true
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I$SND_MTK/ultrasound/ultra_common $AUDIO_INC $COMMON_INC
obj-m += mtk-scp-ultra.o
KB
build_dir "mtk-scp-ultra"

w="$BDIR/mtk-scp-vow"; rm -rf "$w"; mkdir -p "$w"
ln -sf "$SND_MTK/vow/"*.c "$w/"
ln -sf "$SND_MTK/vow/"*.h "$w/" 2>/dev/null || true
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I$SND_MTK/vow -I$VOW_ROOT -I$VOW_ROOT/ver02 $AUDIO_INC $COMMON_INC -DCONFIG_MTK_TINYSYS_SCP_SUPPORT=1
obj-m += mtk-scp-vow.o
KB
build_dir "mtk-scp-vow"

w="$BDIR/snd-soc-audiodsp-common"; rm -rf "$w"; mkdir -p "$w"
ln -sf "$SND_MTK/audio_dsp/"*.c "$w/"
ln -sf "$SND_MTK/audio_dsp/"*.h "$w/" 2>/dev/null || true
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) $AUDIO_INC -I$SRC/drivers/misc/mediatek/base/power/include $COMMON_INC -DCONFIG_MTK_AUDIODSP_SUPPORT=1 -DCONFIG_MTK_SLBC=1
obj-m += snd-soc-audiodsp-common.o
snd-soc-audiodsp-common-y := audio_buf.o mtk-dsp-dai.o mtk-dsp-pcm.o mtk-dsp-common.o mtk-dsp-platform-driver.o mtk-dsp-mem-control.o mtk-dsp-platform-driver-auto.o
KB
build_dir "snd-soc-audiodsp-common"

w="$BDIR/snd-soc-mt6681"; rm -rf "$w"; mkdir -p "$w"
ln -sf "$SND_CODECS/mt6681.c" "$w/"
ln -sf "$SND_CODECS/mt6681"*.h "$w/"
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) $AUDIO_INC $COMMON_INC -DCONFIG_SND_SOC_MT6681_ACCDET=1 -DCONFIG_MT6685_AUDCLK=1
obj-m += snd-soc-mt6681.o
snd-soc-mt6681-y := mt6681.o
KB
build_dir "snd-soc-mt6681"

# --- Wave 3: mtk-sp-spk-amp, snd-soc-mtk-common, snd-soc-mtk-scp-ultra ---

w="$BDIR/mtk-sp-spk-amp"; rm -rf "$w"; mkdir -p "$w"
ln -sf "$SND_MTK/common/mtk-sp-spk-amp.c" "$w/"
ln -sf "$SND_MTK/common/"*.h "$w/" 2>/dev/null || true
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) $AUDIO_INC $COMMON_INC -DCONFIG_MTK_AUDIODSP_SUPPORT=1 -DCONFIG_MTK_BATTERY_PERCENT_THROTTLING=1
obj-m += mtk-sp-spk-amp.o
KB
build_dir "mtk-sp-spk-amp"

w="$BDIR/snd-soc-mtk-common"; rm -rf "$w"; mkdir -p "$w"
ln -sf "$SND_MTK/common/"*.c "$w/"
ln -sf "$SND_MTK/common/"*.h "$w/" 2>/dev/null || true
# Global 17 uses modular ADSP. IS_ENABLED still sees the DSP interfaces.
afe_adsp_flag=-DCONFIG_MTK_AUDIODSP_SUPPORT=1
if [[ $prepare_global17 == 1 ]]; then
  afe_adsp_flag=-DCONFIG_MTK_AUDIODSP_SUPPORT_MODULE=1
fi
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) $AUDIO_INC $COMMON_INC -DCONFIG_SND_SOC_MTK_SRAM=1 -DCONFIG_SND_SOC_MTK_SMART_PHONE=1 $afe_adsp_flag
obj-m += snd-soc-mtk-common.o
snd-soc-mtk-common-y := mtk-afe-platform-driver.o mtk-afe-fe-dai.o mtk-mmap-ion.o mtk-usb-offload-ops.o mtk-sram-manager.o mtk-sp-pcm-ops.o mtk-afe-debug.o
KB
build_dir "snd-soc-mtk-common"

w="$BDIR/snd-soc-mtk-scp-ultra"; rm -rf "$w"; mkdir -p "$w"
ln -sf "$SND_MTK/ultrasound/ultra_scp/"*.c "$w/"
ln -sf "$SND_MTK/ultrasound/ultra_scp/"*.h "$w/" 2>/dev/null || true
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I$SND_MTK/ultrasound/ultra_common $AUDIO_INC $COMMON_INC -DCONFIG_MTK_TINYSYS_SCP_SUPPORT=1
obj-m += snd-soc-mtk-scp-ultra.o
snd-soc-mtk-scp-ultra-y := mtk-scp-ultra-pcm.o mtk-scp-ultra-mem-control.o mtk-scp-ultra-platform-driver.o mtk-scp-ultra-common.o ultra_ipi.o
KB
build_dir "snd-soc-mtk-scp-ultra"

# --- Wave 4: snd-soc-mt6991-afe, snd-soc-rt5512, snd-soc-tfa98xx ---

w="$BDIR/snd-soc-mt6991-afe"; rm -rf "$w"; mkdir -p "$w"
ln -sf "$SND_MTK/mt6991/"*.c "$w/"
ln -sf "$SND_MTK/mt6991/"*.h "$w/" 2>/dev/null || true
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) $AUDIO_INC -I$SRC/drivers/misc/mediatek/base/power/include -I$SRC/drivers/misc/mediatek/pbm -I$SRC/drivers/misc/mediatek/power_throttling -I$SRC/drivers/misc/mediatek/sched/eas -I$COMMON/kernel/sched -I$SND_MTK/ultrasound/ultra_common $COMMON_INC -DCONFIG_MTK_AUDIODSP_SUPPORT=1 -DCONFIG_SND_SOC_MTK_SMART_PHONE=1 -DCONFIG_SND_SOC_MTK_SRAM=1 -DCONFIG_MTK_ULTRASND_PROXIMITY=1 $HDR_OVR -DCONFIG_MTK_VOW_SUPPORT=1
obj-m += snd-soc-mt6991-afe.o
snd-soc-mt6991-afe-y := mt6991-afe-pcm.o mt6991-afe-clk.o mt6991-afe-gpio.o mt6991-dai-adda.o mt6991-afe-control.o mt6991-dai-i2s.o mt6991-dai-hw-gain.o mt6991-dai-src.o mt6991-dai-pcm.o mt6991-dai-hostless.o mt6991-misc-control.o mt6991-dai-tdm.o mt6991-afe-cm.o
KB
build_dir "snd-soc-mt6991-afe"

w="$BDIR/snd-soc-rt5512"; rm -rf "$w"; mkdir -p "$w"
ln -sf "$SND_CODECS/richtek/"*.c "$w/"
ln -sf "$SND_CODECS/richtek/"*.h "$w/" 2>/dev/null || true
cat > "$w/Kbuild" <<KB
ccflags-y += -I\$(src) -I$COMMON/drivers/base $AUDIO_INC $COMMON_INC
obj-m += snd-soc-rt5512.o
snd-soc-rt5512-y := rt5512.o
KB
build_dir "snd-soc-rt5512"

w="$BDIR/snd-soc-tfa98xx"; rm -rf "$w"; mkdir -p "$w/sound/soc/codecs/tfa98xx" "$w/sound/soc/mediatek"
ln -s "$SND_MTK/common" "$w/sound/soc/mediatek/common"
cp -rs "$SND_CODECS/tfa98xx/." "$w/sound/soc/codecs/tfa98xx/"
rm -f "$w/sound/soc/codecs/tfa98xx/Makefile" "$w/sound/soc/codecs/tfa98xx/Kconfig"
cat > "$w/sound/soc/codecs/tfa98xx/Kbuild" <<KB
ccflags-y += -I\$(src)/inc $AUDIO_INC $COMMON_INC -DTFA98XX_GIT_VERSIONS=\\"\\" -DTFA_NON_DSP_SOLUTION -DCONFIG_MIEV=1
obj-m += snd-soc-tfa98xx.o
snd-soc-tfa98xx-y := src/tfa98xx.o src/tfa_container.o src/tfa_dsp.o src/tfa_init.o
KB
build_dir "snd-soc-tfa98xx" --subdir "sound/soc/codecs/tfa98xx"

# --- Wave 5: mt6991-mt6681 ---

w="$BDIR/mt6991-mt6681"; rm -rf "$w"; mkdir -p "$w/sound/soc/mediatek/mt6991" "$w/sound/soc"
ln -s "$SND_CODECS" "$w/sound/soc/codecs"
ln -sf "$SND_MTK/mt6991/"*.c "$w/sound/soc/mediatek/mt6991/"
ln -sf "$SND_MTK/mt6991/"*.h "$w/sound/soc/mediatek/mt6991/" 2>/dev/null || true
cat > "$w/sound/soc/mediatek/mt6991/Kbuild" <<KB
ccflags-y += -I\$(src) -I$SND_CODECS $AUDIO_INC -I$SRC/drivers/misc/mediatek/base/power/include -I$SRC/drivers/misc/mediatek/pbm -I$SRC/drivers/misc/mediatek/power_throttling -I$SRC/drivers/misc/mediatek/sched/eas -I$COMMON/kernel/sched -I$SND_MTK/ultrasound/ultra_common $COMMON_INC -DCONFIG_MTK_AUDIODSP_SUPPORT=1 -DCONFIG_SND_SOC_MTK_SMART_PHONE=1 -DCONFIG_SND_SOC_MTK_SRAM=1 -DCONFIG_MTK_ULTRASND_PROXIMITY=1 -DCONFIG_MTK_VOW_SUPPORT=1 -DCONFIG_SND_SOC_MT6681_ACCDET=1 -DCONFIG_MTK_BATTERY_PERCENT_THROTTLING=1 -DCONFIG_MIEV=1
obj-m += mt6991-mt6681.o
KB
build_dir "mt6991-mt6681" --subdir "sound/soc/mediatek/mt6991"

echo ""
echo "=== BATCH 6B (Audio/DSP) BUILD SUMMARY ==="
echo "  Modules OK  : $BUILT_OK .ko"
echo "  Groups FAIL : $BUILT_FAIL (${FAIL_LIST[*]:-none})"
echo "  Total .ko in $OUT : $(find "$OUT" -maxdepth 1 -name '*.ko' | wc -l)"
if (( BUILT_FAIL != 0 )); then exit 1; fi
