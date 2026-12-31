#!/usr/bin/env bash
set -euo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
source "$SCRIPT_DIR/env.sh"

CLEAN=0
SKIP_GKI=0
while [ $# -gt 0 ]; do
  case "$1" in
    --clean)
      CLEAN=1
      ;;
    --skip-gki)
      SKIP_GKI=1
      ;;
    --jobs)
      shift
      export JOBS="${1:?--jobs requires a number}"
      ;;
    --jobs=*)
      export JOBS="${1#--jobs=}"
      ;;
    -h|--help)
      cat <<USAGE
Usage: $(basename "$0") [--clean] [--skip-gki] [--jobs N]
  (default)   Run build_gki.sh only if out/dist/vmlinux or symvers is missing,
              then rebuild all 23 module batches in topological order and run
              combined phase3_all_verify (must pass 481/481).
  --clean     Remove out/dist, out/kbuild_prep, and out/modules before building
              everything from scratch (including build_gki.sh unless --skip-gki).
  --skip-gki  Skip build_gki.sh (fails if out/dist/vmlinux or symvers missing).
  --jobs N    Override parallel build jobs (default: ${JOBS:-6}).
USAGE
      exit 0
      ;;
    *)
      echo "Unknown option: $1" >&2
      exit 2
      ;;
  esac
  shift
done

export JOBS="${JOBS:-6}"
T_START=$(date +%s)
DIST="$TURNER_ROOT/out/dist"
PREP="$TURNER_ROOT/out/kbuild_prep"
MODS="$TURNER_ROOT/out/modules"
REPORTS="$TURNER_ROOT/out/reports"
mkdir -p "$REPORTS"

if [ "$CLEAN" -eq 1 ]; then
  echo "=== [--clean] Removing out/modules and out/kbuild_prep ==="
  rm -rf "$MODS" "$PREP"
  if [ "$SKIP_GKI" -eq 0 ]; then
    rm -rf "$DIST"
  fi
else
  # Always clean out/modules before a full 23-batch pass so stale Module.symvers
  # never cause modpost "exported twice" errors on re-runs.
  echo "=== [MODULES] Cleaning out/modules for deterministic 23-batch build ==="
  rm -rf "$MODS"
fi

# 1. Base AOSP GKI kernel (vmlinux + kernel_aarch64_Module.symvers)
if [ "$SKIP_GKI" -eq 1 ]; then
  if [ ! -f "$DIST/vmlinux" ] || [ ! -f "$DIST/kernel_aarch64_Module.symvers" ]; then
    echo "ERROR: --skip-gki requested but $DIST/vmlinux or symvers is missing!" >&2
    exit 1
  fi
  echo "=== [GKI] Skipping build_gki.sh (reusing existing out/dist/vmlinux) ==="
elif [ ! -f "$DIST/vmlinux" ] || [ ! -f "$DIST/kernel_aarch64_Module.symvers" ] || [ "$CLEAN" -eq 1 ]; then
  echo "=== [GKI] Running build_gki.sh ==="
  bash "$SCRIPT_DIR/build_gki.sh"
else
  echo "=== [GKI] Existing out/dist/vmlinux found, skipping build_gki.sh ==="
fi

# 2. All 23 module batch scripts in strict topological order
BATCH_SCRIPTS=(
  "build_batch1_mainline.sh"
  "build_batch3_storage.sh"
  "build_batch4_platform.sh"
  "build_batch5b_dvfsrc_emi_swpm.sh"
  "build_batch5a_smi_iommu.sh"
  "build_batch5c_cmdq_mmdvfs_vcp_mml.sh"
  "build_batch5d_tinysys_apusys_scpsys.sh"
  "build_batch5e_sched_lpm_perf.sh"
  "build_batch6a_gpu_mali.sh"
  "build_batch6b_audio_dsp.sh"
  "build_batch7a_soc_debug.sh"
  "build_batch7b_tee_security.sh"
  "build_batch8_display_drm.sh"
  "build_batch9_sensors_haptic_touch.sh"
  "build_batch10a_charging_base.sh"
  "build_batch10b_charging_ic.sh"
  "build_batch11a_isp_cam_mae.sh"
  "build_batch11b_vcodec_sensor_lens.sh"
  "build_batch12_connectivity.sh"
  "build_batch13a_usb_pcie_uart_phy.sh"
  "build_batch13b_storage_usbext_xiaomi.sh"
  "build_batch14a_soc_core.sh"
  "build_batch14b_soc_met_mbraink.sh"
)

TOTAL_BATCHES="${#BATCH_SCRIPTS[@]}"
IDX=0
for sc in "${BATCH_SCRIPTS[@]}"; do
  IDX=$((IDX + 1))
  BT0=$(date +%s)
  echo ""
  echo ">>> [$IDX/$TOTAL_BATCHES] $sc"
  bash "$SCRIPT_DIR/$sc"
  BT1=$(date +%s)
  echo "<<< [$IDX/$TOTAL_BATCHES] $sc finished in $((BT1 - BT0))s"
done

# 3. Rebuild combined _all_check/ and run full phase3_all_verify
echo ""
echo "=== [VERIFY] Staging all 23 batches into out/modules/_all_check/ ==="
ALL_DIR="$MODS/_all_check"
rm -rf "$ALL_DIR"
mkdir -p "$ALL_DIR"

python3 - "$MODS" "$ALL_DIR" <<'PY'
import os, shutil, sys
mods, all_dir = sys.argv[1], sys.argv[2]
batches = [
    "batch1", "batch3", "batch4", "batch5a", "batch5b", "batch5c", "batch5d", "batch5e",
    "batch6a", "batch6b", "batch7a", "batch7b", "batch8", "batch9",
    "batch10a", "batch10b", "batch11a", "batch11b", "batch12", "batch13a", "batch13b",
    "batch14a", "batch14b",
]
skip_refs = {
    "ufs-mediatek-mod-ise.ko", "system_heap.ko", "mtk-dvfsrc-devfreq.ko",
    "cpufreq_sugov_ext.ko", "scheduler.ko", "mtk_fpsgo.ko",
    "mediatek-drm.ko",
    "mtk_heap_refill.ko",
}
copied = 0
for b in batches:
    bd = os.path.join(mods, b)
    if not os.path.isdir(bd):
        raise SystemExit(f"ERROR: missing batch dir {bd}")
    for fn in sorted(os.listdir(bd)):
        if not fn.endswith(".ko") or fn in skip_refs:
            continue
        if b == "batch5c" and fn in ("mdp_drv_mt6991.ko", "mtk-mml.ko"):
            continue
        shutil.copy2(os.path.join(bd, fn), os.path.join(all_dir, fn))
        copied += 1
print(f"Staged {copied} unique .ko into {all_dir}")
PY

# Combine vmlinux + all ported Module.symvers + batch14b stock_deps.symvers
PORTED_BUILD_DIRS=()
for b in batch1 batch3 batch4 batch5a batch5b batch5c batch5d batch5e \
         batch6a batch6b batch7a batch7b batch8 batch9 \
         batch10a batch10b batch11a batch11b batch12 batch13a batch13b \
         batch14a batch14b; do
  PORTED_BUILD_DIRS+=("$MODS/${b}_build")
done

python3 "$SCRIPT_DIR/merge_symvers.py" \
  --ported-dirs "${PORTED_BUILD_DIRS[@]}" \
  --exclude-dirs \
    ufs-mediatek-mod-ise system_heap mtk-dvfsrc-devfreq \
    mdp_drv_mt6991 mtk-mml \
    cpufreq_sugov_ext scheduler mtk_fpsgo \
    mediatek-drm \
    mtk_heap_refill \
  --stock "$MODS/batch14b_build/stock_deps.symvers" \
  --out "$ALL_DIR/extra.symvers"

cat "$DIST/kernel_aarch64_Module.symvers" "$ALL_DIR/extra.symvers" > "$ALL_DIR/combined.symvers"

python3 "$SCRIPT_DIR/verify_module_compat.py" \
  --built-dir "$ALL_DIR" \
  --symvers "$ALL_DIR/combined.symvers" \
  --out-txt "$REPORTS/phase3_all_verify.txt" \
  --out-json "$REPORTS/phase3_all_verify.json"

python3 - "$REPORTS/phase3_all_verify.json" <<'PY'
import json, sys
d = json.load(open(sys.argv[1]))
passed, total = d["passed"], d["total"]
print(f"FINAL GATE: {passed}/{total} PASS")
if passed != total or total != 481:
    raise SystemExit(f"ERROR: expected 481/481 PASS, got {passed}/{total}")
PY

T_END=$(date +%s)
echo ""
echo "=== BUILD_ALL COMPLETE: 481/481 PASS in $((T_END - T_START))s ==="
