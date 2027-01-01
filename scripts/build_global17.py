#!/usr/bin/env python3
"""Offline Turner Android 17 control and matched driver build. Source scripts/env.sh first."""
import argparse
import hashlib
from compare_module_elf import differences
import os
from pathlib import Path
import re
import shlex
import subprocess as sp
import sys
import tempfile
from cpio_patch_modules import parse_cpio, align4
import verify_kmi_crc as elf

root = Path(os.environ["TURNER_ROOT"])
tools = Path(os.environ["TURNER_AOSP"]) / "tools/mkbootimg"
cli = argparse.ArgumentParser(description=__doc__)
profiles = {
    'global17': ('OS4.0.3.0.XAOMIXM', 'b7b1a95dae5f1fb668dfafcc240cd4a54ecf3c09cce0af6687b9eeb28345053e'),
    'china17': ('OS4.0.3.0.XAOCNXM', '987a06d00de712b2dc14f1959d0cf0559ea2da1a1cb862b9262de85776b326e9'),
}
cli.add_argument('--profile', choices=profiles, default='global17')
cli.add_argument('stock', type=Path)
cli.add_argument('source', type=Path)
cli.add_argument('--matched', action='store_true', help='include only matching loadable sections and ABI')
cli.add_argument('--with-mtu3', action='store_true', help='require an exact MTU3 match in --matched')
cli.add_argument('--with-zsmalloc', action='store_true',
                 help='stock ZRAM plus checked Turner allocator')
opts = cli.parse_args()
if opts.with_zsmalloc and not (opts.matched and opts.with_mtu3):
    cli.error('--with-zsmalloc requires --matched --with-mtu3')
if opts.with_mtu3 and not opts.matched:
    cli.error('--with-mtu3 requires --matched')
stock = opts.stock.resolve()
source = opts.source.resolve()
version, expected = profiles[opts.profile]


def check(ok, message):
    if not ok:
        raise ValueError(message)


def sha(data):
    return hashlib.sha256(data).hexdigest()


def run(*args, data=None):
    return sp.check_output(args, input=data)


def unpack(img, dst):
    return shlex.split(run(sys.executable, tools/"unpack_bootimg.py", "--boot_img", img,
                           "--out", dst, "--format=mkbootimg").decode())


def pack(args, path):
    run(sys.executable, tools/"mkbootimg.py", *args, "--vendor_boot", path)
    run("avbtool", "add_hash_footer", "--image", path, "--partition_name", "vendor_boot",
        "--partition_size", str(stock.stat().st_size), "--hash_algorithm", "sha256",
        "--salt", salt, "--prop", "com.android.build.vendor_boot.fingerprint:" + fingerprint)
    alias = path.with_name("vendor_boot.img")
    alias.symlink_to(path)
    run("avbtool", "verify_image", "--image", path)
    alias.unlink()
    print(path.name, sha(path.read_bytes()))


def text_segment(path):
    return run("llvm-objcopy", "--dump-section", ".text=/dev/stdout", path, "/dev/null")


check(sha(stock.read_bytes()) == expected, f"Expected genuine {version} vendor_boot.img")
w = Path(tempfile.mkdtemp(prefix=opts.profile + "-", dir=root/"out"))
print(w, flush=True)
info = run("avbtool", "info_image", "--image", stock).decode()
salt = re.search(r"Salt:\s+([0-9a-f]+)", info)[1]
fingerprint = re.search(r"vendor_boot.fingerprint -> '([^']+)'", info)[1]
base = w/"stock"
original_args = unpack(stock, base)
args = original_args.copy()
control = w/"control.img"
pack(args, control)
check(control.read_bytes().replace(b"avbtool 1.3.0", b"avbtool 1.4.0", 1) == stock.read_bytes(), "Control does not reproduce stock")
rd = base/"vendor_ramdisk00"
raw = run("lz4", "-dc", rd)
entries = parse_cpio(raw)
mods = w/"modules"
mods.mkdir()
targets = {"mtk-dvfsrc-regulator.ko", "mtk-emi.ko"}
edits = {}
manifest = []
# Keep the entire linked controller, storage, display DPC and battery groups on stock drivers.
retain = set("""mtu3 usb_offload zram zsmalloc mtk-mmc mtk-mmc-dbg mtk_dpc_v2
mtk-mml mdp_drv_mt6991 mtk_vdisp_v2 mpc8011b mt6379-battery mtk_battery_manager
mtk_charger_framework pd_single_cp_manager mt6379-chg mtk_pd_adapter mtk_chg_type_det
ufs-mediatek-mod-ise ufs-mediatek-dbg""".split())
if opts.with_mtu3:
    retain.remove("mtu3")
    targets.add("mtu3.ko")
if opts.with_zsmalloc:
    from check_turner_zsmalloc import verify as verify_allocator
    retain.remove("zsmalloc")
    targets.add("zsmalloc.ko")
for entry in entries:
    name = entry["name"]
    if not name.startswith("lib/modules/") or not name.endswith(".ko"):
        continue
    f = mods/Path(name).name
    check(not f.exists(), "Duplicate module")
    f.write_bytes(entry["payload"])
    allocator = opts.with_zsmalloc and f.name == 'zsmalloc.ko'
    if allocator:
        verify_allocator(f, source/f.name)
    elif opts.matched:
        if f.stem in retain or not (source/f.name).is_file():
            manifest.append((f.name, "stock", "retained"))
            continue
        try:
            diff = differences(f, source/f.name)
            if not diff and not text_segment(f):
                diff = ["no executable text"]
        except ValueError as exc:
            diff = [str(exc)]
        if diff:
            manifest.append((f.name, "stock", ",".join(diff)))
            continue
    elif f.name not in targets:
        continue
    original = w/f.name
    f.rename(original)
    run("llvm-strip", "--strip-debug", "--remove-section=.BTF", "-o", f, source/f.name)
    if allocator:
        verify_allocator(original, f)
        manifest.append((f.name, "built", "shared code and ABI checked, no zs_huge_class_size_extent"))
    else:
        check(not differences(original, f), f"ELF mismatch after strip: {f.name}")
        manifest.append((f.name, "built", "verified"))
    versions = elf.read_ko_modversions(f)
    check(versions and versions == elf.read_ko_modversions(original), "Import mismatch")
    code = text_segment(f)
    if not allocator:
        check(elf.read_ko_exports(f) == elf.read_ko_exports(original), "Export mismatch")
        check(code and code == text_segment(original), "Machine code mismatch")
    for field in ("depends", "alias", "firmware", "license"):
        check(run("modinfo", "-F", field, f) == run("modinfo", "-F", field, original), field)
    print(f.name, len(versions), "CRCs, .text", sha(code))
    edits[name] = f.read_bytes()
    entry["payload"] = edits[name]
missing = targets - {Path(k).name for k in edits}
check(not missing, "Missing or incompatible required modules: " + ", ".join(sorted(missing)))
check(len(list(mods.glob("*.ko"))) == 277, "Unexpected module inventory")
# Preserve original CPIO bytes including metadata, trailer and file ordering.
out = bytearray()
i = 0
while raw[i:i+6] == b"070701":
    size = int(raw[i+54:i+62],16)
    n = int(raw[i+94:i+102],16)
    name = raw[i+110:i+109+n].decode()
    start = align4(i+110+n)
    end = align4(start+size)
    if name in edits:
        b = edits[name]
        out.extend(raw[i:i+54] + f"{len(b):08x}".encode() + raw[i+62:start] + b)
        out.extend(bytes((-len(out))%4))
    else:
        out.extend(raw[i:end])
    i = end
    if name == "TRAILER!!!":
        break
out.extend(raw[i:])
out.extend(bytes((-len(out))%512))
patched = w/"platform.lz4"
patched.write_bytes(run("lz4", "-l", "-12", "-c", data=out))
args[args.index(str(rd))] = str(patched)
variant = "matched" if opts.matched else "dvfsrc"
img = w/f"vendor_boot-{opts.profile}-{variant}.img"
pack(args, img)
dest = w/"verified"
params = unpack(img, dest)
check([a.replace(str(dest), str(base)) for a in params] == original_args, "Header mismatch")
for name in ("vendor_ramdisk01", "dtb", "bootconfig"):
    check((dest/name).read_bytes() == (base/name).read_bytes(), name)
check(parse_cpio(run("lz4", "-dc", dest/"vendor_ramdisk00")) == entries, "CPIO mismatch")
(w/"manifest.tsv").write_text("module\tsource\tnote\n" + "".join("\t".join(row)+"\n" for row in sorted(manifest)))
print(f"PASS: {version} control checked, {len(edits)} built, {277-len(edits)} original. Offline only.")
