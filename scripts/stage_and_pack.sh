#!/usr/bin/env bash
set -euo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
source "$SCRIPT_DIR/env.sh"

MODS_ALL="$TURNER_ROOT/out/modules/_all_check"
STAGE="$TURNER_ROOT/out/staging"
STAGE_VB="$STAGE/vendor_boot_modules"
STAGE_VD="$STAGE/vendor_dlkm"
STAGE_VD_MOD="$STAGE_VD/lib/modules"
IMAGES="$TURNER_ROOT/out/images"
REPORTS="$TURNER_ROOT/out/reports"
TMP="$STAGE/_tmp"

STOCK_VB_MOD="$TURNER_AUDIT/vendor_boot/ramdisk0/lib/modules"
STOCK_VD="$TURNER_AUDIT/dlkm/vendor_dlkm_a"
STOCK_VD_MOD="$STOCK_VD/lib/modules"
STOCK_VB_IMG="$TURNER_STOCK_IMAGES/vendor_boot.img"

KREL="6.6.118-android15-8-g54a15cf3acba-4k"
VB_PART_SIZE=67108864
STOCK_VD_IMG="${TURNER_STOCK_VD_IMG:-$(realpath -e "$STOCK_VD").img}"
layout=$(python3 "$SCRIPT_DIR/stock_erofs.py" "$STOCK_VD_IMG")
read -r VD_MAX_SIZE VD_UUID VD_STOCK_RAW <<< "$layout"
BOOT_PART_SIZE=67108864

LLVM_STRIP="$(command -v llvm-strip)"
DEPMOD="$(command -v depmod)"
[ -d "$MODS_ALL" ] || { echo "ERROR: missing $MODS_ALL (run build_all.sh first)"; exit 1; }


# Read all three descriptors before replacing previous output.
stock_props=$(python3 "$SCRIPT_DIR/stock_avb_props.py" "$TURNER_STOCK_IMAGES/boot.img" \
  "$STOCK_VB_IMG" "$STOCK_VD_IMG")
mapfile -t props <<< "$stock_props"
[[ ${#props[@]} == 6 ]] || exit 1

rm -rf "$STAGE"
if [[ "${1:-}" != "--modules-only" ]]; then
  rm -rf "$IMAGES"
fi
mkdir -p "$STAGE_VB" "$STAGE_VD_MOD" "$IMAGES" "$REPORTS" "$TMP"

echo "=== [1/6] Staging 540 .ko (508 built + 32 stock) and safe llvm-strip ==="
python3 - "$MODS_ALL" "$STOCK_VB_MOD" "$STOCK_VD_MOD" "$STOCK_VD" "$STAGE_VB" "$STAGE_VD" "$LLVM_STRIP" "$REPORTS/phase4a_staging_stats.json" <<'PY'
import hashlib, json, os, shutil, subprocess, sys

mods_all, stock_vb, stock_vd, stock_vd_root, stage_vb, stage_vd, llvm_strip, stats_out = sys.argv[1:9]
stage_vd_mod = os.path.join(stage_vd, "lib/modules")

built_files = sorted(f for f in os.listdir(mods_all) if f.endswith(".ko"))
built_set = set(built_files)
if len(built_files) != 481:
    raise SystemExit(f"ERROR: expected 481 unique built .ko in {mods_all}, got {len(built_files)}")

# Exact 16 stock .ko carrying .BTF (keep .BTF on them, strip .BTF on the remaining modules to match stock 1:1)
btf_keep = {
    ("vendor_boot", "arm_dsu_pmu.ko"),
    ("vendor_boot", "drm_display_helper.ko"),
    ("vendor_boot", "drm_dma_helper.ko"),
    ("vendor_boot", "industrialio-triggered-buffer.ko"),
    ("vendor_boot", "kfifo_buf.ko"),
    ("vendor_boot", "libarc4.ko"),
    ("vendor_boot", "reboot-mode.ko"),
    ("vendor_boot", "rfkill.ko"),
    ("vendor_boot", "syscon-reboot-mode.ko"),
    ("vendor_boot", "v4l2-flash-led-class.ko"),
    ("vendor_dlkm_a", "bluetooth.ko"),
    ("vendor_dlkm_a", "cfg80211.ko"),
    ("vendor_dlkm_a", "mac80211.ko"),
    ("vendor_dlkm_a", "reboot-mode.ko"),
    ("vendor_dlkm_a", "syscon-reboot-mode.ko"),
    ("vendor_dlkm_a", "thermal-generic-adc.ko"),
}

heavy_names = {
    "wlan_drv_gen4m_6991_6653_triband.ko",
    "mali_kbase_mt6991_r49.ko",
    "apusys.ko",
    "mtk-cam-isp8.ko",
    "met.ko",
    "bootprof.ko",
    "zram.ko",
    "mtk_mbraink.ko",
    "vcp_v2.ko",
}
heavy_stats = {}
part_stats = {}

def sha256_file(p):
    h = hashlib.sha256()
    with open(p, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()

for part, src_d, dst_d in [
    ("vendor_boot", stock_vb, stage_vb),
    ("vendor_dlkm_a", stock_vd, stage_vd_mod),
]:
    n_built = n_stock = raw_built_sum = stripped_built_sum = stock_sum = total_staged_sum = 0
    names = set(os.listdir(src_d))
    if part == "vendor_dlkm_a":
        names.add("mtk-spmi-pmic-debug.ko")
    for fn in sorted(names):
        sp = os.path.join(src_d, fn)
        extra = part == "vendor_dlkm_a" and fn == "mtk-spmi-pmic-debug.ko"
        if extra and fn not in built_set:
            raise SystemExit("Missing SPMI provider from batch 4")
        if not os.path.isfile(sp) and not extra:
            continue
        dp = os.path.join(dst_d, fn)
        if not fn.endswith(".ko"):
            # Copy stock metadata files (modules.load, modules.load.recovery preserved byte-for-byte)
            shutil.copy2(sp, dp)
            os.chmod(dp, 0o644)
            continue
        s_sz = os.path.getsize(sp) if os.path.isfile(sp) else 0
        stock_sum += s_sz
        if fn in built_set:
            bp = os.path.join(mods_all, fn)
            b_raw_sz = os.path.getsize(bp)
            raw_built_sum += b_raw_sz
            shutil.copy2(bp, dp)
            os.chmod(dp, 0o644)
            flags = ["--strip-debug"]
            keep_btf = (part, fn) in btf_keep
            if not keep_btf:
                flags.append("--remove-section=.BTF")
            subprocess.check_call([llvm_strip] + flags + [dp])
            b_str_sz = os.path.getsize(dp)
            stripped_built_sum += b_str_sz
            total_staged_sum += b_str_sz
            n_built += 1
            if fn in heavy_names:
                heavy_stats[f"{part}:{fn}"] = {
                    "stock_bytes": s_sz,
                    "built_raw_bytes": b_raw_sz,
                    "built_stripped_bytes": b_str_sz,
                    "keep_btf": keep_btf,
                    "delta_bytes": b_str_sz - s_sz,
                }
        else:
            # STOCK_PREBUILT: keep bit-for-bit untouched
            shutil.copy2(sp, dp)
            os.chmod(dp, 0o644)
            total_staged_sum += s_sz
            n_stock += 1

    if part == "vendor_dlkm_a":
        path = os.path.join(dst_d, "modules.load")
        provider, client = "mtk-spmi-pmic-debug.ko", "mtk_mbraink_v6991.ko"
        entries = [s for s in open(path).read().splitlines() if s.strip() != provider]
        if entries.count(client) != 1:
            raise SystemExit("Expected one mbraink v6991 client in modules.load")
        entries.insert(entries.index(client), provider)
        with open(path, "w") as stream:
            stream.write("\n".join(entries) + "\n")

    part_stats[part] = {
        "built_count": n_built,
        "stock_count": n_stock,
        "total_ko": n_built + n_stock,
        "stock_total_ko_bytes": stock_sum,
        "staged_total_ko_bytes": total_staged_sum,
        "raw_built_ko_bytes": raw_built_sum,
        "stripped_built_ko_bytes": stripped_built_sum,
        "delta_ko_bytes": total_staged_sum - stock_sum,
    }
    print(
        f"  [{part:13s}] built={n_built} stock={n_stock} total={n_built+n_stock} "
        f"| stock={stock_sum/1048576:.2f} MiB staged={total_staged_sum/1048576:.2f} MiB "
        f"(delta={(total_staged_sum-stock_sum)/1048576:+.2f} MiB)"
    )

# Copy stock vendor_dlkm/etc/*
src_etc = os.path.join(stock_vd_root, "etc")
dst_etc = os.path.join(stage_vd, "etc")
shutil.copytree(src_etc, dst_etc)
for r, dirs, files in os.walk(stage_vd):
    os.chmod(r, 0o755)
    for f in files:
        os.chmod(os.path.join(r, f), 0o644)

tot_built = part_stats["vendor_boot"]["built_count"] + part_stats["vendor_dlkm_a"]["built_count"]
tot_stock = part_stats["vendor_boot"]["stock_count"] + part_stats["vendor_dlkm_a"]["stock_count"]
assert tot_built == 508, f"Expected 508 built entries, got {tot_built}"
assert tot_stock == 32, f"Expected 32 stock entries, got {tot_stock}"

# Verify no modules.blocklist on stock & every modules.load* entry exists in staged dir
for part, dst_d in [("vendor_boot", stage_vb), ("vendor_dlkm_a", stage_vd_mod)]:
    bl = os.path.join(dst_d, "modules.blocklist")
    part_stats[part]["has_blocklist"] = os.path.isfile(bl)
    for ml in ("modules.load", "modules.load.recovery"):
        mp = os.path.join(dst_d, ml)
        if not os.path.isfile(mp):
            continue
        entries = [l.strip() for l in open(mp) if l.strip()]
        missing = [e for e in entries if not os.path.isfile(os.path.join(dst_d, e))]
        if missing:
            raise SystemExit(f"ERROR: {part}/{ml} missing .ko files: {missing}")
        part_stats[part][f"{ml}_count"] = len(entries)

stats = {"partitions": part_stats, "heavy_modules": heavy_stats, "btf_kept_count": len(btf_keep)}
with open(stats_out, "w") as f:
    json.dump(stats, f, indent=2)
PY

echo ""
echo "=== [2/6] Regenerating depmod metadata (modules.dep, modules.alias, modules.softdep) ==="
run_depmod() {
  local name="$1"
  local src_mod_dir="$2"
  local prefix="$3"
  local work="$TMP/depmod_$name"
  rm -rf "$work"
  mkdir -p "$work/lib/modules/$KREL"
  cp -f "$src_mod_dir"/*.ko "$work/lib/modules/$KREL/"
  "$DEPMOD" -b "$work" -a "$KREL"
  local gen="$work/lib/modules/$KREL"

  # Reformat modules.dep to match exact stock prefix (/lib/modules/<fn> or /vendor_dlkm/lib/modules/<fn>)
  python3 - "$gen/modules.dep" "$src_mod_dir/modules.dep" "$prefix" <<'PY'
import sys
gen_dep, out_dep, prefix = sys.argv[1:4]
lines = []
for raw in open(gen_dep):
    s = raw.strip()
    if not s:
        continue
    lhs, _, rhs = s.partition(":")
    lhs_out = f"{prefix}/{lhs.strip()}"
    deps = [f"{prefix}/{d.strip()}" for d in rhs.split() if d.strip()]
    if deps:
        lines.append(f"{lhs_out}: {' '.join(deps)}")
    else:
        lines.append(f"{lhs_out}:")
with open(out_dep, "w", newline="\n") as f:
    f.write("\n".join(lines) + "\n")
print(f"  [{prefix}] wrote {len(lines)} lines -> {out_dep}")
PY
  cp -f "$gen/modules.alias" "$src_mod_dir/modules.alias"
  cp -f "$gen/modules.softdep" "$src_mod_dir/modules.softdep"
  # Ensure ONLY stock metadata files exist (no modules.*.bin / symbols / devname / builtin)
  rm -f "$src_mod_dir"/modules.*.bin "$src_mod_dir"/modules.symbols* "$src_mod_dir"/modules.devname "$src_mod_dir"/modules.builtin* "$src_mod_dir"/modules.order
}

run_depmod "vb" "$STAGE_VB" "/lib/modules"
run_depmod "vd" "$STAGE_VD_MOD" "/vendor_dlkm/lib/modules"

# Compare depmod counts against stock
python3 - "$STOCK_VB_MOD" "$STAGE_VB" "$STOCK_VD_MOD" "$STAGE_VD_MOD" "$REPORTS/phase4a_staging_stats.json" <<'PY'
import json, os, sys
svb, dvb, svd, dvd, stats_p = sys.argv[1:6]
st = json.load(open(stats_p))
depmod_diff = {}
for name, sd, dd in [("vendor_boot", svb, dvb), ("vendor_dlkm_a", svd, dvd)]:
    if name == "vendor_dlkm_a":
        prefix = "/vendor_dlkm/lib/modules/"
        deps = dict(line.strip().split(":", 1) for line in open(os.path.join(dd, "modules.dep")))
        provider = prefix + "mtk-spmi-pmic-debug.ko"
        client = prefix + "mtk_mbraink_v6991.ko"
        if provider not in deps or provider not in deps[client].split():
            raise SystemExit("depmod did not connect mbraink v6991 to SPMI")
    depmod_diff[name] = {}
    for fn in ("modules.dep", "modules.alias", "modules.softdep"):
        sl = len(open(os.path.join(sd, fn)).read().splitlines())
        dl = len(open(os.path.join(dd, fn)).read().splitlines())
        depmod_diff[name][fn] = {"stock_lines": sl, "staged_lines": dl}
        print(f"  [{name:13s}] {fn:16s}: stock={sl:4d} lines -> staged={dl:4d} lines")
st["depmod"] = depmod_diff
json.dump(st, open(stats_p, "w"), indent=2)
PY

echo ""
echo "=== [3/6] Verifying FINAL STRIPPED staged trees (verify_kmi_crc + verify_module_compat) ==="
python3 "$SCRIPT_DIR/verify_kmi_crc.py" \
  --symvers "$TURNER_ROOT/out/dist/kernel_aarch64_Module.symvers" \
  --vmlinux "$TURNER_ROOT/out/dist/vmlinux" \
  --image "$TURNER_ROOT/out/dist/Image" \
  --audit-dir "$TURNER_AUDIT" \
  --vb-dir "$STAGE_VB" \
  --vd-dir "$STAGE_VD_MOD" \
  --out-txt "$REPORTS/phase4a_staged_kmi_crc.txt" \
  --out-json "$REPORTS/phase4a_staged_kmi_crc.json"

python3 - "$REPORTS/phase4a_staged_kmi_crc.json" <<'PY'
import json, sys
r = json.load(open(sys.argv[1]))
assert len(r["crc_mismatch_vml"]) == 0, f"VML CRC mismatch: {r['crc_mismatch_vml']}"
assert len(r["crc_mismatch_ko"]) == 0, f"KO CRC mismatch: {r['crc_mismatch_ko']}"
assert len(r["vermagic_mismatch"]) == 0, f"Vermagic mismatch: {r['vermagic_mismatch']}"
if r["missing_vml_strong"]:
    raise SystemExit(f"Unresolved strong symbols: {r['missing_vml_strong']}")
print("  [OK] No strong missing symbols, CRC or vermagic errors")
PY

STRIP_ALL="$TMP/stripped_all_481"
rm -rf "$STRIP_ALL"; mkdir -p "$STRIP_ALL"
python3 - "$MODS_ALL" "$STAGE_VB" "$STAGE_VD_MOD" "$STRIP_ALL" <<'PY'
import os, shutil, sys
mods_all, svb, svd, out = sys.argv[1:5]
for fn in sorted(os.listdir(mods_all)):
    if not fn.endswith(".ko"): continue
    for d in (svb, svd):
        p = os.path.join(d, fn)
        if os.path.isfile(p):
            shutil.copy2(p, os.path.join(out, fn))
            break
    else:
        raise SystemExit(f"ERROR: built {fn} missing from staged dirs!")
print(f"  Collected {len(os.listdir(out))} unique stripped .ko for verify_module_compat.py")
PY

python3 "$SCRIPT_DIR/verify_module_compat.py" \
  --built-dir "$STRIP_ALL" \
  --symvers "$MODS_ALL/combined.symvers" \
  --out-txt "$REPORTS/phase4a_stripped_verify.txt" \
  --out-json "$REPORTS/phase4a_stripped_verify.json" | tail -n 5

python3 - "$REPORTS/phase4a_stripped_verify.json" <<'PY'
import json, sys
d = json.load(open(sys.argv[1]))
if d["passed"] != 481 or d["total"] != 481:
    raise SystemExit(f"ERROR: stripped verify failed: {d['passed']}/{d['total']}")
print("  [OK] verify_module_compat.py on 481 STRIPPED .ko: 481/481 PASS!")
PY

echo ""
python3 "$SCRIPT_DIR/check_locking44.py" "$TURNER_AUDIT" "$TURNER_ROOT/out" "$REPORTS/locking44.tsv"
python3 "$SCRIPT_DIR/check_ufs43.py" "$TURNER_AUDIT" "$TURNER_ROOT/out" "$REPORTS/ufs43.tsv"
python3 "$SCRIPT_DIR/check_io38.py" "$TURNER_AUDIT" "$TURNER_ROOT/out" "$REPORTS/io38.tsv"
python3 "$SCRIPT_DIR/check_turner34.py" "$TURNER_AUDIT" "$TURNER_ROOT/out" "$REPORTS/turner34.tsv"
python3 "$SCRIPT_DIR/check_turner32.py" "$TURNER_AUDIT" "$TURNER_ROOT/out" "$REPORTS/turner32.tsv"
python3 "$SCRIPT_DIR/check_zram_pair.py" "$STOCK_VB_MOD" "$STAGE_VB"
python3 "$SCRIPT_DIR/check_module_set.py" "$TURNER_ROOT/out/dist/vmlinux.symvers" \
  "$STAGE_VB" "$STAGE_VD_MOD" "$TURNER_AUDIT/dlkm/system_dlkm_a/lib/modules"
if [[ "${1:-}" == "--modules-only" ]]; then
  echo "Staged modules verified; no images requested."
  exit 0
fi
MKBOOTIMG="$TURNER_AOSP/tools/mkbootimg/mkbootimg.py"
UNPACK_BOOTIMG="$TURNER_AOSP/tools/mkbootimg/unpack_bootimg.py"
AVBTOOL="$(command -v avbtool)"
MKFS_EROFS="$(command -v mkfs.erofs)"
FSCK_EROFS="$(command -v fsck.erofs)"
LZ4="$(command -v lz4)"

[ -f "$STOCK_VB_IMG" ] || { echo "ERROR: missing $STOCK_VB_IMG"; exit 1; }
[ -f "$TURNER_ROOT/out/dist/Image.lz4-legacy" ] || { echo "ERROR: missing out/dist/Image.lz4-legacy"; exit 1; }
echo "=== [4/6] Packing vendor_boot-turner-phase4a.img ==="
VB_UNPACK="$TMP/vb_stock_unpack"
rm -rf "$VB_UNPACK"; mkdir -p "$VB_UNPACK"
python3 "$UNPACK_BOOTIMG" --boot_img "$STOCK_VB_IMG" --out "$VB_UNPACK" > "$TMP/vb_unpack.txt"
"$LZ4" -dc "$VB_UNPACK/vendor_ramdisk00" > "$TMP/rd00_stock.cpio"
python3 "$SCRIPT_DIR/cpio_patch_modules.py" \
  --in-cpio "$TMP/rd00_stock.cpio" \
  --modules-dir "$STAGE_VB" \
  --out-cpio "$TMP/rd00_patched.cpio"
"$LZ4" -l -12 -f "$TMP/rd00_patched.cpio" "$TMP/rd00_patched.lz4"

VB_IMG="$IMAGES/vendor_boot-turner-phase4a.img"
python3 "$MKBOOTIMG" \
  --header_version 4 \
  --pagesize 0x1000 \
  --base 0x0 \
  --kernel_offset 0x80000000 \
  --ramdisk_offset 0xa6f00000 \
  --tags_offset 0x87c80000 \
  --dtb_offset 0x87c80000 \
  --vendor_cmdline "bootopt=64S3,32N2,64N2 erofs.reserved_pages=64" \
  --dtb "$VB_UNPACK/dtb" \
  --ramdisk_type platform --ramdisk_name "" --vendor_ramdisk_fragment "$TMP/rd00_patched.lz4" \
  --ramdisk_type recovery --ramdisk_name recovery --vendor_ramdisk_fragment "$VB_UNPACK/vendor_ramdisk01" \
  --vendor_boot "$VB_IMG"

VB_RAW_SZ=$(stat -c%s "$VB_IMG")
echo "  vendor_boot raw packed size: $VB_RAW_SZ B (limit: $((VB_PART_SIZE - 4096)) B)"
if [ "$VB_RAW_SZ" -ge $((VB_PART_SIZE - 4096)) ]; then
  echo "ERROR: vendor_boot exceeds 64 MiB partition limit!" >&2
  exit 1
fi
"$AVBTOOL" add_hash_footer \
  --image "$VB_IMG" \
  --partition_name vendor_boot \
  --partition_size "$VB_PART_SIZE" \
  --hash_algorithm sha256 \
  --prop "${props[3]}"
echo "  [OK] $VB_IMG ($(stat -c%s "$VB_IMG") B)"

echo ""
echo "=== [5/6] Packing vendor_dlkm-turner-phase4a.img (EROFS + AVB hashtree/FEC) ==="
cat > "$TMP/vd_file_contexts" <<FC
/vendor_dlkm(/.*)? u:object_r:vendor_file:s0
/vendor_dlkm/etc(/.*)? u:object_r:vendor_configs_file:s0
FC
VD_IMG="$IMAGES/vendor_dlkm-turner-phase4a.img"
"$MKFS_EROFS" \
  -z lz4hc,9 \
  -T 1230768000 \
  -U "$VD_UUID" \
  --mount-point=/vendor_dlkm \
  --file-contexts="$TMP/vd_file_contexts" \
  --force-uid=0 --force-gid=0 \
  --quiet \
  "$VD_IMG" "$STAGE_VD"
VD_RAW_SZ=$(stat -c%s "$VD_IMG")
echo "  vendor_dlkm raw EROFS size: $VD_RAW_SZ B (stock raw: $VD_STOCK_RAW B)"

"$AVBTOOL" add_hashtree_footer \
  --image "$VD_IMG" \
  --partition_name vendor_dlkm \
  --hash_algorithm sha256 \
  --fec_num_roots 2 \
  --prop "${props[5]}" \
  --prop "${props[4]}"
VD_FINAL_SZ=$(stat -c%s "$VD_IMG")
echo "  [OK] $VD_IMG ($VD_FINAL_SZ B; stock limit: $VD_MAX_SIZE B)"
if [ "$VD_FINAL_SZ" -gt "$VD_MAX_SIZE" ]; then
  echo "ERROR: vendor_dlkm exceeds stock logical partition size ($VD_MAX_SIZE B)!" >&2
  exit 1
fi

echo ""
echo "=== [5b/6] Packing boot-turner-phase4a.img (AOSP GKI Image.lz4-legacy + AVB) ==="
BOOT_IMG="$IMAGES/boot-turner-phase4a.img"
python3 "$MKBOOTIMG" \
  --header_version 4 \
  --kernel "$TURNER_ROOT/out/dist/Image.lz4-legacy" \
  --cmdline "" \
  --output "$BOOT_IMG"
"$AVBTOOL" add_hash_footer \
  --image "$BOOT_IMG" \
  --partition_name boot \
  --partition_size "$BOOT_PART_SIZE" \
  --hash_algorithm sha256 \
  --prop "${props[1]}" \
  --prop "${props[0]}" \
  --prop "${props[2]}"
echo "  [OK] $BOOT_IMG ($(stat -c%s "$BOOT_IMG") B)"

echo ""
echo "=== [6/6] Mandatory offline roundtrip unpack verification ==="
for image in "$VB_IMG" "$VD_IMG" "$BOOT_IMG"; do
  "$AVBTOOL" verify_image --image "$image"
done
export VD_MAX_SIZE VD_STOCK_RAW VB_RAW_SZ
python3 - "$VB_IMG" "$VD_IMG" "$BOOT_IMG" "$VB_UNPACK" "$STAGE_VB" "$STAGE_VD" \
  "$TURNER_ROOT/out/dist/Image.lz4-legacy" "$UNPACK_BOOTIMG" "$LZ4" "$FSCK_EROFS" "$AVBTOOL" "$TMP" \
  "$REPORTS/phase4a_staging_stats.json" <<'PY'
import hashlib, json, os, re, shutil, struct, subprocess, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(os.environ.get("SCRIPT_SELF", __file__))))
(vb_img, vd_img, boot_img, stock_vb_unp, stage_vb, stage_vd,
 kern_lz4, unpack_py, lz4, fsck_erofs, avbtool, tmp, stats_p) = sys.argv[1:14]

def sha256(p):
    h = hashlib.sha256()
    with open(p, "rb") as f:
        for c in iter(lambda: f.read(1 << 20), b""): h.update(c)
    return h.hexdigest()

def parse_cpio(data):
    ents = []
    off = 0
    n = len(data)
    while off + 110 <= n:
        magic = data[off:off+6]
        if magic not in (b"070701", b"070702"):
            if data[off] == 0:
                off += 1; continue
            raise ValueError(f"Bad CPIO magic at {off}: {magic!r}")
        f = [int(data[off+6+i*8:off+14+i*8], 16) for i in range(13)]
        mode, uid, gid, fsz, nsz = f[1], f[2], f[3], f[6], f[11]
        name = data[off+110:off+110+nsz-1].decode("utf-8", "surrogateescape")
        doff = (off + 110 + nsz + 3) & ~3
        payload = data[doff:doff+fsz]
        off = (doff + fsz + 3) & ~3
        if name == "TRAILER!!!": break
        ents.append((name, mode, uid, gid, payload))
    return ents

# 1. Roundtrip vendor_boot
rt_vb = os.path.join(tmp, "rt_vb"); shutil.rmtree(rt_vb, True); os.makedirs(rt_vb)
subprocess.check_call(["python3", unpack_py, "--boot_img", vb_img, "--out", rt_vb], stdout=subprocess.DEVNULL)
vb_avb = subprocess.check_output([avbtool, "info_image", "--image", vb_img], text=True)
assert sha256(os.path.join(rt_vb, "dtb")) == sha256(os.path.join(stock_vb_unp, "dtb")), "DTB mismatch!"
assert sha256(os.path.join(rt_vb, "vendor_ramdisk01")) == sha256(os.path.join(stock_vb_unp, "vendor_ramdisk01")), "recovery ramdisk mismatch!"
stock_cpio = parse_cpio(open(os.path.join(tmp, "rd00_stock.cpio"), "rb").read())
rt_raw = subprocess.check_output([lz4, "-dc", os.path.join(rt_vb, "vendor_ramdisk00")])
rt_cpio = parse_cpio(rt_raw)
stock_nonmod = [e for e in stock_cpio if not e[0].startswith("lib/modules/")]
rt_nonmod = [e for e in rt_cpio if not e[0].startswith("lib/modules/")]
assert stock_nonmod == rt_nonmod, "Non-module entries differ in vendor_boot ramdisk00!"
rt_mods = {e[0][12:]: e for e in rt_cpio if e[0].startswith("lib/modules/")}
rt_kos = [k for k in rt_mods if k.endswith(".ko")]
assert len(rt_kos) == 277, f"Expected 277 .ko in vendor_boot, got {len(rt_kos)}"
assert len(rt_mods) == 282, f"Expected 282 files in vendor_boot/lib/modules, got {len(rt_mods)}"
for fn, (_, mode, uid, gid, payload) in rt_mods.items():
    assert mode == 0o100644 and uid == 0 and gid == 0, f"Bad perms on {fn}: {oct(mode)} {uid}:{gid}"
    assert hashlib.sha256(payload).hexdigest() == sha256(os.path.join(stage_vb, fn)), f"SHA mismatch {fn}"
print(f"  [OK] vendor_boot roundtrip: 277 .ko + 5 modules.* OK, {len(rt_nonmod)} non-mod entries identical, dtb & rd01 bit-identical")

# 2. Roundtrip vendor_dlkm (EROFS)
rt_vd = os.path.join(tmp, "rt_vd"); shutil.rmtree(rt_vd, True); os.makedirs(rt_vd)
subprocess.check_call([fsck_erofs, f"--extract={rt_vd}", vd_img], stdout=subprocess.DEVNULL)
vd_avb = subprocess.check_output([avbtool, "info_image", "--image", vd_img], text=True)
vd_raw = open(vd_img, "rb").read()
sb = vd_raw[1024:1024+128]
magic = struct.unpack_from("<I", sb, 0)[0]
root_nid = struct.unpack_from("<H", sb, 14)[0]
meta_blkaddr = struct.unpack_from("<I", sb, 40)[0]
off = meta_blkaddr * 4096 + root_nid * 32
_, _, i_mode, _, _, _, _, _, i_uid, i_gid, _ = struct.unpack_from("<HHHHIIIIHHI", vd_raw, off)
assert magic == 0xe0f5e1e2, f"Bad EROFS magic {hex(magic)}"
assert i_mode == 0o40755 and i_uid == 0 and i_gid == 0, f"Bad EROFS root inode: {oct(i_mode)} {i_uid}:{i_gid}"
ctxs = sorted(set(c.decode() for c in re.findall(rb"u:object_r:[a-zA-Z0-9_]+:s0", vd_raw)))
assert "u:object_r:vendor_file:s0" in ctxs and "u:object_r:vendor_configs_file:s0" in ctxs, f"Missing SELinux ctxs: {ctxs}"
rt_vd_mod = os.path.join(rt_vd, "lib/modules")
rt_vd_files = sorted(os.listdir(rt_vd_mod))
assert sum(1 for f in rt_vd_files if f.endswith(".ko")) == 263, "Expected 263 .ko in vendor_dlkm"
assert len(rt_vd_files) == 267, f"Expected 267 files in vendor_dlkm/lib/modules, got {len(rt_vd_files)}"
for fn in rt_vd_files:
    assert sha256(os.path.join(rt_vd_mod, fn)) == sha256(os.path.join(stage_vd, "lib/modules", fn)), f"SHA mismatch vd/{fn}"
for fn in os.listdir(os.path.join(stage_vd, "etc")):
    assert sha256(os.path.join(rt_vd, "etc", fn)) == sha256(os.path.join(stage_vd, "etc", fn)), f"SHA mismatch etc/{fn}"
print(f"  [OK] vendor_dlkm roundtrip: 263 .ko + 4 modules.* + etc/* OK, EROFS root 0755 0:0, SELinux={ctxs}")

# 3. Roundtrip boot.img
rt_b = os.path.join(tmp, "rt_b"); shutil.rmtree(rt_b, True); os.makedirs(rt_b)
subprocess.check_call(["python3", unpack_py, "--boot_img", boot_img, "--out", rt_b], stdout=subprocess.DEVNULL)
b_avb = subprocess.check_output([avbtool, "info_image", "--image", boot_img], text=True)
assert sha256(os.path.join(rt_b, "kernel")) == sha256(kern_lz4), "boot kernel SHA mismatch!"
print("  [OK] boot.img roundtrip: kernel SHA matches Image.lz4-legacy, AVB footer valid")

# Save image metadata & SHA256s
st = json.load(open(stats_p))
st["images"] = {
    "vendor_boot": {
        "path": vb_img, "size_bytes": os.path.getsize(vb_img),
        "raw_packed_bytes": int(os.environ["VB_RAW_SZ"]),
        "rd00_cpio_bytes": os.path.getsize(os.path.join(tmp, "rd00_patched.cpio")),
        "sha256": sha256(vb_img),
        "stock_limit_bytes": 67108864,
        "stock_original_bytes": 63668224,
    },
    "vendor_dlkm": {
        "path": vd_img, "size_bytes": os.path.getsize(vd_img),
        "sha256": sha256(vd_img),
        "stock_limit_bytes": int(os.environ["VD_MAX_SIZE"]),
        "stock_original_erofs_bytes": int(os.environ["VD_STOCK_RAW"]),
        "selinux_contexts": ctxs,
    },
    "boot": {
        "path": boot_img, "size_bytes": os.path.getsize(boot_img),
        "kernel_lz4_bytes": os.path.getsize(kern_lz4),
        "sha256": sha256(boot_img),
        "stock_limit_bytes": 67108864,
    },
}
json.dump(st, open(stats_p, "w"), indent=2)
print(f"\nSaved staging stats -> {stats_p}")
PY

echo ""
echo "=== STAGE_AND_PACK COMPLETE ==="
ls -lh "$IMAGES"
