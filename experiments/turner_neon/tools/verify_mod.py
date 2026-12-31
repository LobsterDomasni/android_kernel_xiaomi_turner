#!/usr/bin/env python3
"""Comprehensive module verification against Pack32 base & Global17 stock .ko."""
import argparse, json, os, re, shutil, struct, subprocess, sys, difflib
from pathlib import Path

B = Path((Path(__file__).resolve().parents[3] / "out/reconcile/pack32-latest").read_text().strip())
sys.path.insert(0, str(B / "scripts"))

from compare_module_elf import differences as elf_differences
from verify_kmi_crc import read_ko_modversions
from verify_module_compat import read_exports_crc, read_symvers, modinfo_field

VB_DIR = (B / "global-audit/vendor_boot/ramdisk0/lib/modules").resolve()
VD_DIR = (B / "global-audit/dlkm/vendor_dlkm_a/lib/modules").resolve()
COMBINED_SYMVERS = B / "out/modules/_all_check/combined.symvers"
STOCK_DEPS_SYMVERS = B / "out/modules/batch14b_build/stock_deps.symvers"


def get_kcfi_hashes(ko_path: Path):
    """Extract __kcfi_typeid_* symbols (exported & undefined) if present."""
    out = subprocess.check_output(["readelf", "-Ws", "--wide", str(ko_path)], text=True, errors="replace")
    defined = {}
    undef = set()
    for line in out.splitlines():
        parts = line.split()
        if len(parts) < 8:
            continue
        shndx, name = parts[6], parts[7]
        if name.startswith("__kcfi_typeid_"):
            sym = name[len("__kcfi_typeid_"):]
            if shndx == "UND":
                undef.add(sym)
            else:
                defined[sym] = int(parts[1], 16) & 0xFFFFFFFF
    return defined, undef


def disasm_funcs(ko_path: Path):
    s = subprocess.check_output(["llvm-objdump", "-dr", "--no-show-raw-insn", str(ko_path)], text=True, errors="replace")
    d = {}
    k = None
    for l in s.splitlines():
        if l.endswith(">:"):
            k = l.split("<", 1)[1][:-2]
            d[k] = []
            continue
        if k is None or not re.match(r"^\s*[0-9a-f]+:", l):
            continue
        z = l.split(":", 1)[1].strip().split("//")[0].strip()
        z = re.sub(r"0x[0-9a-f]+ <.*?>", "branch", z)
        z = re.sub(r"\.rodata\.str1\.1\+0x[0-9a-f]+", "str", z)
        if z.startswith("R_AARCH64_"):
            z = z.split()[-1]
        if ".word" not in z:
            d[k].append(z)
    return d


def find_stock_consumers(mod_name: str, export_names: set):
    consumers = []
    if not export_names:
        return consumers
    for part, d in [("vendor_boot", VB_DIR), ("vendor_dlkm", VD_DIR)]:
        for p in sorted(d.glob("*.ko")):
            if p.name == mod_name:
                continue
            imps = read_ko_modversions(p)
            used = sorted(export_names & imps.keys())
            if used:
                consumers.append((part, p.name, {u: imps[u] for u in used}))
    return consumers


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--part", choices=["vb", "vd", "both"], required=True)
    ap.add_argument("--built", type=Path, required=True)
    ap.add_argument("--extra-symvers", type=Path, default=None)
    ap.add_argument("--out", type=Path, required=True)
    args = ap.parse_args()

    mod_name = args.built.name
    stock_paths = []
    if args.part in ("vb", "both"):
        stock_paths.append(("vendor_boot", VB_DIR / mod_name))
    if args.part in ("vd", "both"):
        stock_paths.append(("vendor_dlkm", VD_DIR / mod_name))

    symvers = read_symvers(str(COMBINED_SYMVERS))
    pack32_extra = Path(__file__).resolve().with_name("pack32_extra.symvers")
    if pack32_extra.exists():
        for k, v in read_symvers(str(pack32_extra)).items():
            symvers.setdefault(k, v)
    if args.extra_symvers and args.extra_symvers.exists():
        symvers.update(read_symvers(str(args.extra_symvers)))

    # Strip test on copy
    stripped = args.built.with_suffix(".stripped.ko")
    shutil.copy2(args.built, stripped)
    subprocess.run(["llvm-strip", "--strip-debug", str(stripped)], check=True)
    strip_elf_diff = elf_differences(args.built, stripped)

    built_imp = read_ko_modversions(args.built)
    built_ks, built_exp = read_exports_crc(str(args.built))
    built_kcfi_def, built_kcfi_und = get_kcfi_hashes(args.built)

    # Check every built import resolves in combined.symvers with exact CRC
    unresolved_imp = sorted(k for k in built_imp if k not in symvers)
    crc_err_vs_symvers = sorted(
        f"{k}: built=0x{built_imp[k]:08x} vs symvers=0x{symvers[k]:08x}"
        for k in built_imp if k in symvers and built_imp[k] != symvers[k]
    )

    lines = []
    lines.append(f"Module: {mod_name}")
    lines.append(f"Built: {args.built} ({args.built.stat().st_size} bytes), stripped ({stripped.stat().st_size} bytes)")
    lines.append(f"Strip ELF loadable diff: {strip_elf_diff}")
    lines.append(f"Built modinfo vermagic: {modinfo_field(str(args.built), 'vermagic')}")
    lines.append(f"Built modinfo license:  {modinfo_field(str(args.built), 'license')}")
    lines.append(f"Built modinfo depends:  {modinfo_field(str(args.built), 'depends')}")
    lines.append(f"Built modinfo alias:    {modinfo_field(str(args.built), 'alias')}")
    lines.append(f"Combined symvers resolution: {len(built_imp) - len(unresolved_imp)}/{len(built_imp)} resolved, unresolved={unresolved_imp}, crc_err={crc_err_vs_symvers}")

    ok = (not strip_elf_diff) and (not unresolved_imp) and (not crc_err_vs_symvers)

    for label, stock_p in stock_paths:
        stock_imp = read_ko_modversions(stock_p)
        stock_ks, stock_exp = read_exports_crc(str(stock_p))
        stock_kcfi_def, stock_kcfi_und = get_kcfi_hashes(stock_p)

        missing_imp = sorted(stock_imp.keys() - built_imp.keys())
        extra_imp = sorted(built_imp.keys() - stock_imp.keys())
        imp_crc_diff = sorted(
            f"{k}: stock=0x{stock_imp[k]:08x} built=0x{built_imp[k]:08x}"
            for k in (stock_imp.keys() & built_imp.keys()) if stock_imp[k] != built_imp[k]
        )

        missing_exp = sorted(stock_exp.keys() - built_exp.keys())
        extra_exp = sorted(built_exp.keys() - stock_exp.keys())
        exp_crc_diff = sorted(
            f"{k}: stock=0x{stock_exp[k]:08x} built=0x{built_exp[k]:08x}"
            for k in (stock_exp.keys() & built_exp.keys()) if stock_exp[k] != built_exp[k]
        )
        kcfi_diff = sorted(
            f"{k}: stock=0x{stock_kcfi_def[k]:08x} built=0x{built_kcfi_def.get(k, -1):08x}"
            for k in stock_kcfi_def if built_kcfi_def.get(k) != stock_kcfi_def[k]
        )

        # Downstream consumers
        consumers = find_stock_consumers(mod_name, set(stock_exp.keys()))
        consumer_errs = []
        for cpart, cname, csyms in consumers:
            for s, scrc in csyms.items():
                if s not in built_exp:
                    consumer_errs.append(f"{cpart}/{cname} needs missing {s}")
                elif built_exp[s] != scrc:
                    consumer_errs.append(f"{cpart}/{cname} CRC mismatch on {s}: needs 0x{scrc:08x}, built=0x{built_exp[s]:08x}")

        elf_diff = elf_differences(stock_p, args.built)

        # Disassembly function comparison
        sd = disasm_funcs(stock_p)
        bd = disasm_funcs(args.built)
        fn_diffs = []
        for fn in sd:
            d = [l for l in difflib.unified_diff(sd.get(fn, []), bd.get(fn, []), n=0)
                 if l.startswith(("+", "-")) and not l.startswith(("---", "+++"))]
            if d:
                fn_diffs.append((fn, len(d), fn in bd))
        extra_fns = sorted(set(bd.keys()) - set(sd.keys()))

        lines.append("")
        lines.append(f"=== Compare vs STOCK ({label}: {stock_p}) ===")
        lines.append(f"Stock modinfo vermagic: {modinfo_field(str(stock_p), 'vermagic')}")
        lines.append(f"Stock modinfo license:  {modinfo_field(str(stock_p), 'license')}")
        lines.append(f"Stock modinfo depends:  {modinfo_field(str(stock_p), 'depends')}")
        lines.append(f"Stock modinfo alias:    {modinfo_field(str(stock_p), 'alias')}")
        lines.append(f"Imports: stock={len(stock_imp)}, built={len(built_imp)}, matched={len(stock_imp.keys() & built_imp.keys()) - len(imp_crc_diff)}/{len(stock_imp)}")
        lines.append(f"  missing_vs_stock ({len(missing_imp)}): {missing_imp}")
        lines.append(f"  extra_vs_stock   ({len(extra_imp)}): {extra_imp}")
        lines.append(f"  imp_crc_diff     ({len(imp_crc_diff)}): {imp_crc_diff}")
        lines.append(f"Exports: stock={len(stock_exp)}, built={len(built_exp)}, matched={len(stock_exp.keys() & built_exp.keys()) - len(exp_crc_diff)}/{len(stock_exp)}")
        lines.append(f"  missing_exp ({len(missing_exp)}): {missing_exp}")
        lines.append(f"  extra_exp   ({len(extra_exp)}): {extra_exp}")
        lines.append(f"  exp_crc_diff({len(exp_crc_diff)}): {exp_crc_diff}")
        lines.append(f"  kcfi_diff   ({len(kcfi_diff)}): {kcfi_diff}")
        lines.append(f"Downstream stock consumers ({len(consumers)}): errors={len(consumer_errs)}")
        for ce in consumer_errs:
            lines.append(f"  ERR: {ce}")
        lines.append(f"ELF diff sections ({len(elf_diff)}): {elf_diff}")
        lines.append(f"Functions: stock={len(sd)}, built={len(bd)}, exact_asm_match={len(sd)-len(fn_diffs)}/{len(sd)}")
        for fn, cnt, present in fn_diffs:
            lines.append(f"  fn_diff: {fn} diff_lines={cnt} present_in_built={present}")
        if extra_fns:
            lines.append(f"  extra_fns_in_built: {extra_fns}")

        if imp_crc_diff or missing_exp or exp_crc_diff or consumer_errs:
            ok = False

    # Check protections in ELF (modversions, CFI, SCS/etc.)
    secs = subprocess.check_output(["readelf", "-SW", str(args.built)], text=True)
    has_kcfi = ".kcfi_traps" in secs or bool(built_kcfi_def or built_kcfi_und)
    has_modver = "__versions" in secs
    lines.append("")
    lines.append(f"Protections: modversions={has_modver}, kcfi_present={has_kcfi}")
    lines.append(f"OVERALL_COMPAT_PASS={ok}")

    text = "\n".join(lines) + "\n"
    args.out.write_text(text)
    print(text)
    sys.exit(0 if ok else 2)

if __name__ == "__main__":
    main()
