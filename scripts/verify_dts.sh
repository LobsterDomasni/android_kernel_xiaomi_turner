#!/usr/bin/env bash
set -euo pipefail
source "$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)/env.sh"

OUT_DTS="$TURNER_ROOT/out/dts"
mkdir -p "$OUT_DTS"

BASE_DTS="$TURNER_ROOT/dts/base/mt6991-turner.dts"
OVL_DTS="$TURNER_ROOT/dts/overlays/turner/turner-dtbo.dts"

echo "=== [1] Recompile base DTS ==="
dtc -I dts -O dtb -@ -o "$OUT_DTS/mt6991-turner.dtb" "$BASE_DTS" 2> "$OUT_DTS/base_compile.stderr"
echo "base compile rc=0, size=$(stat -c%s "$OUT_DTS/mt6991-turner.dtb") B, warnings=$(wc -l < "$OUT_DTS/base_compile.stderr")"

echo "=== [2] Recompile overlay DTBO ==="
dtc -I dts -O dtb -@ -o "$OUT_DTS/turner-dtbo.dtbo" "$OVL_DTS" 2> "$OUT_DTS/ovl_compile.stderr"
echo "overlay compile rc=0, size=$(stat -c%s "$OUT_DTS/turner-dtbo.dtbo") B, warnings=$(wc -l < "$OUT_DTS/ovl_compile.stderr")"

echo "=== [3] Round-trip decompile & diff ==="
dtc -I dtb -O dts -o "$OUT_DTS/mt6991-turner.rt.dts" "$OUT_DTS/mt6991-turner.dtb" 2> "$OUT_DTS/base_rt.stderr"
dtc -I dtb -O dts -o "$OUT_DTS/turner-dtbo.rt.dts" "$OUT_DTS/turner-dtbo.dtbo" 2> "$OUT_DTS/ovl_rt.stderr"

BASE_DIFF=$(diff -u "$BASE_DTS" "$OUT_DTS/mt6991-turner.rt.dts" | wc -l || true)
OVL_DIFF=$(diff -u "$OVL_DTS" "$OUT_DTS/turner-dtbo.rt.dts" | wc -l || true)
echo "round-trip diff lines: base=$BASE_DIFF, overlay=$OVL_DIFF"
if [ "$BASE_DIFF" -gt 0 ]; then
  diff -u "$BASE_DTS" "$OUT_DTS/mt6991-turner.rt.dts" | head -n 40 || true
fi
if [ "$OVL_DIFF" -gt 0 ]; then
  diff -u "$OVL_DTS" "$OUT_DTS/turner-dtbo.rt.dts" | head -n 40 || true
fi

echo "=== [4] Test fdtoverlay (rebuilt and stock) ==="
set +e
fdtoverlay -i "$OUT_DTS/mt6991-turner.dtb" -o "$OUT_DTS/merged-rebuilt.dtb" "$OUT_DTS/turner-dtbo.dtbo" 2>&1
RC_RB=$?
echo "fdtoverlay rebuilt rc=$RC_RB"

if [ -f "$TURNER_AUDIT/dts/vendor_boot_0.dtb" ] && [ -f "$TURNER_AUDIT/dts/dtbo_0.dtbo" ]; then
  fdtoverlay -i "$TURNER_AUDIT/dts/vendor_boot_0.dtb" -o "$OUT_DTS/merged-stock.dtb" "$TURNER_AUDIT/dts/dtbo_0.dtbo" 2>&1
  RC_ST=$?
  echo "fdtoverlay stock rc=$RC_ST"
fi
set -e
if [ -f "$OUT_DTS/merged-rebuilt.dtb" ]; then
  echo "merged-rebuilt.dtb size=$(stat -c%s "$OUT_DTS/merged-rebuilt.dtb") B"
fi

echo "=== [5] Categorize dtc warnings & inspect fragments/fixups/phandles ==="
python3 - <<'PY'
import re, os
from collections import Counter

out = os.path.expanduser("~/turner-kernel/out/dts")
root = os.path.expanduser("~/turner-kernel/dts")

for label, fn in [("base_compile.stderr", "base_compile.stderr"), ("ovl_compile.stderr", "ovl_compile.stderr")]:
    lines = [l.strip() for l in open(os.path.join(out, fn)) if l.strip()]
    cats = Counter()
    for l in lines:
        m = re.search(r"Warning \(([^)]+)\):", l)
        cats[m.group(1) if m else "other"] += 1
    print(f"{label}: total={len(lines)} -> {dict(cats.most_common())}")

# Inspect overlay fragments, __fixups__, __local_fixups__, phandles
ovl = open(os.path.join(root, "overlays/turner/turner-dtbo.dts")).read()
frags = re.findall(r"^\tfragment@(\d+)\s*\{", ovl, re.M)
raw_targets = re.findall(r"target\s*=\s*<0xffffffff>;", ovl)
path_targets = re.findall(r'target-path\s*=\s*"([^"]+)";', ovl)
has_sym_base = "__symbols__" in open(os.path.join(root, "base/mt6991-turner.dts")).read()
has_fixups = "__fixups__" in ovl
has_lfixups = "__local_fixups__" in ovl
phandle_base = len(re.findall(r"\bphandle\s*=\s*<0x[0-9a-fA-F]+>;", open(os.path.join(root, "base/mt6991-turner.dts")).read()))
phandle_ovl = len(re.findall(r"\bphandle\s*=\s*<0x[0-9a-fA-F]+>;", ovl))
print(f"base has __symbols__: {has_sym_base}, explicit phandles: {phandle_base}")
print(f"overlay fragments: {len(frags)} (0..{max(map(int, frags)) if frags else '?'})")
print(f"overlay target=<0xffffffff>: {len(raw_targets)}, target-path: {len(path_targets)} ({path_targets[:8]})")
print(f"overlay has __fixups__: {has_fixups}, __local_fixups__: {has_lfixups}, explicit phandles: {phandle_ovl}")

# Count unique __fixups__ entries
m = re.search(r"\n\t__fixups__\s*\{(.*?)\n\t\};", ovl, re.S)
if m:
    fnames = re.findall(r"^\t\t([A-Za-z0-9_,-]+)\s*=", m.group(1), re.M)
    print(f"overlay __fixups__ symbols count: {len(fnames)}, sample: {fnames[:15]}")
    # Save list
    with open(os.path.join(out, "overlay_fixups.txt"), "w") as f:
        f.write("\n".join(fnames) + "\n")
    # Cross-check against base __symbols__
    base = open(os.path.join(root, "base/mt6991-turner.dts")).read()
    mb = re.search(r"\n\t__symbols__\s*\{(.*?)\n\t\};", base, re.S)
    bsym = set(re.findall(r"^\t\t([A-Za-z0-9_,-]+)\s*=", mb.group(1), re.M)) if mb else set()
    missing = sorted(set(fnames) - bsym)
    print(f"base __symbols__ count: {len(bsym)}, overlay fixups MISSING from base __symbols__: {len(missing)} -> {missing[:20]}")
PY
