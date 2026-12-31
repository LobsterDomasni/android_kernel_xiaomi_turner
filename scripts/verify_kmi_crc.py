#!/usr/bin/env python3
"""Offline KMI / symbol / CONFIG_MODVERSIONS CRC verification for turner (MT6991).

Checks ALL symbols imported from vmlinux by:
  - vendor_boot   (277 .ko)
  - vendor_dlkm_a (262 .ko)
  - system_dlkm_a ( 78 .ko)
against freshly built AOSP GKI vmlinux / Module.symvers.
"""
import argparse
import json
import os
import struct
import subprocess
import sys
from collections import defaultdict


def read_module_symvers(path):
    """Parse Kbuild Module.symvers: <crc> <symbol> <module> <export_type> [namespace]"""
    syms = {}
    with open(path, "r", encoding="utf-8", errors="replace") as f:
        for line in f:
            parts = line.strip().split()
            if len(parts) < 4:
                continue
            crc = int(parts[0], 16) & 0xFFFFFFFF
            name = parts[1]
            owner = parts[2]
            exp_type = parts[3]
            syms[name] = (crc, owner, exp_type)
    return syms


def _read_elf_section_bytes_by_idx(elf_path):
    """Map section index -> (sh_type, sh_addr, sh_offset, sh_size) using readelf -SW."""
    p = subprocess.run(["readelf", "-SW", elf_path], capture_output=True, text=True, check=True)
    secs = {}
    import re
    for line in p.stdout.splitlines():
        m = re.match(r"^\s*\[\s*(\d+)\]\s+\S+\s+(\S+)\s+([0-9a-fA-F]+)\s+([0-9a-fA-F]+)\s+([0-9a-fA-F]+)", line)
        if m:
            idx = int(m.group(1))
            secs[idx] = (m.group(2), int(m.group(3), 16), int(m.group(4), 16), int(m.group(5), 16))
    return secs


def _extract_crc_sym_value(fh, secs, shndx, st_value):
    """Extract actual 32-bit modversions CRC from either ABS symbol or __kcrctab section bytes."""
    if shndx == "ABS":
        return st_value & 0xFFFFFFFF
    if shndx.isdigit():
        sec = secs.get(int(shndx))
        if sec:
            _, sh_addr, sh_offset, sh_size = sec
            rel_off = st_value - sh_addr
            if 0 <= rel_off <= sh_size - 4:
                fh.seek(sh_offset + rel_off)
                return struct.unpack("<I", fh.read(4))[0]
    return None


def read_vmlinux_crcs(vmlinux_path):
    """Cross-verify __crc_* symbols directly from vmlinux ELF (supports CONFIG_ASM_MODVERSIONS)."""
    secs = _read_elf_section_bytes_by_idx(vmlinux_path)
    p = subprocess.run(
        ["readelf", "-Ws", "--wide", vmlinux_path],
        capture_output=True, text=True, check=True,
    )
    crcs = {}
    with open(vmlinux_path, "rb") as fh:
        for line in p.stdout.splitlines():
            parts = line.split()
            if len(parts) < 8:
                continue
            sym_name = parts[7]
            if sym_name.startswith("__crc_") and parts[6] != "UND":
                val = _extract_crc_sym_value(fh, secs, parts[6], int(parts[1], 16))
                if val is not None:
                    crcs[sym_name[6:]] = val
    return crcs


def read_ko_exports(ko_path):
    """Read exported kernel symbols and real 32-bit CRCs from a .ko (supports CONFIG_ASM_MODVERSIONS)."""
    secs = _read_elf_section_bytes_by_idx(ko_path)
    p = subprocess.run(
        ["readelf", "-Ws", "--wide", ko_path],
        capture_output=True, text=True, check=True,
    )
    ksymtab = set()
    crcs = {}
    with open(ko_path, "rb") as fh:
        for line in p.stdout.splitlines():
            parts = line.split()
            if len(parts) < 8:
                continue
            sym_ndx = parts[6]
            sym_name = parts[7]
            if sym_name.startswith("__ksymtab_") and sym_ndx != "UND":
                ksymtab.add(sym_name[10:])
            elif sym_name.startswith("__crc_") and sym_ndx != "UND":
                val = _extract_crc_sym_value(fh, secs, sym_ndx, int(parts[1], 16))
                if val is not None:
                    crcs[sym_name[6:]] = val
    return ksymtab, crcs


def read_ko_modversions(ko_path):
    """Parse ELF __versions section: array of struct modversion_info { u64 crc; char name[56]; }."""
    p = subprocess.run(
        ["readelf", "-SW", ko_path],
        capture_output=True, text=True, check=True,
    )
    for line in p.stdout.splitlines():
        if " __versions " not in line:
            continue
        rest = line.split("__versions", 1)[1].split()
        off = int(rest[2], 16)
        sz = int(rest[3], 16)
        with open(ko_path, "rb") as f:
            f.seek(off)
            raw = f.read(sz)
        entries = {}
        for i in range(0, len(raw), 64):
            if i + 64 > len(raw):
                break
            crc = struct.unpack_from("<Q", raw, i)[0] & 0xFFFFFFFF
            name = raw[i + 8:i + 64].split(b"\x00", 1)[0].decode("utf-8", "replace")
            if name:
                entries[name] = crc
        return entries
    return {}


def read_ko_imports(ko_path):
    """Read undefined symbols and binding (GLOBAL vs WEAK) from readelf -Ws."""
    p = subprocess.run(
        ["readelf", "-Ws", "--wide", ko_path],
        capture_output=True, text=True, check=True,
    )
    imports = {}
    for line in p.stdout.splitlines():
        parts = line.split()
        if len(parts) < 8 or parts[6] != "UND":
            continue
        bind = parts[4]
        sym = parts[7]
        if sym:
            imports[sym] = bind
    return imports


def read_ko_vermagic(ko_path):
    p = subprocess.run(["/usr/sbin/modinfo", "-F", "vermagic", ko_path], capture_output=True, text=True)
    return p.stdout.strip()


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--symvers", required=True)
    ap.add_argument("--vmlinux", required=True)
    ap.add_argument("--image", required=True)
    ap.add_argument("--audit-dir", default=os.path.expanduser("~/turner-kernel-audit"))
    ap.add_argument("--vb-dir", default="")
    ap.add_argument("--vd-dir", default="")
    ap.add_argument("--out-txt", required=True)
    ap.add_argument("--out-json", required=True)
    args = ap.parse_args()

    print(f"Loading built Module.symvers: {args.symvers}")
    symvers = read_module_symvers(args.symvers)
    vml_symvers = {k: v[0] for k, v in symvers.items() if v[1] == "vmlinux"}
    print(f"  Total entries={len(symvers)}, vmlinux exports={len(vml_symvers)}")

    print(f"Cross-checking built vmlinux __crc_*: {args.vmlinux}")
    vml_elf_crcs = read_vmlinux_crcs(args.vmlinux)
    print(f"  vmlinux ELF __crc_* symbols={len(vml_elf_crcs)}")
    # Compare symvers vs vmlinux ELF (note: absolute __crc_* symbols match symvers)
    crc_disagreements_self = [
        k for k in (set(vml_symvers) & set(vml_elf_crcs))
        if vml_symvers[k] != vml_elf_crcs[k]
    ]
    print(f"  symvers vs vmlinux ELF CRC disagreements={len(crc_disagreements_self)}")
    # Authoritative vmlinux export map
    vml_crcs = dict(vml_elf_crcs)
    for k, c in vml_symvers.items():
        vml_crcs.setdefault(k, c)

    # Built Image vermagic suffix check
    img_bytes = open(args.image, "rb").read()
    import re
    vm_hits = [m.group(0).decode("utf-8", "replace") for m in re.finditer(rb"6\.6\.118[^\x00\n]{0,100}aarch64", img_bytes)]
    built_vermagic = vm_hits[0] if vm_hits else "UNKNOWN"
    built_suffix = built_vermagic.split(" ", 1)[1] if " " in built_vermagic else built_vermagic
    print(f"Built Image vermagic: {built_vermagic!r} (suffix={built_suffix!r})")

    part_dirs = [
        ("vendor_boot", args.vb_dir or os.path.join(args.audit_dir, "vendor_boot/ramdisk0/lib/modules")),
        ("vendor_dlkm_a", args.vd_dir or os.path.join(args.audit_dir, "dlkm/vendor_dlkm_a/lib/modules")),
        ("system_dlkm_a", os.path.join(args.audit_dir, "dlkm/system_dlkm_a/lib/modules")),
    ]

    # Pass 1: gather all stock .ko exports across partitions
    stock_ko_files = []
    ko_exports = defaultdict(list)  # sym -> [(part, file, crc)]
    ko_exp_by_scope = {
        "vendor": defaultdict(list),
        "system": defaultdict(list),
    }
    for part, dpath in part_dirs:
        scope = "system" if part == "system_dlkm_a" else "vendor"
        for fn in sorted(os.listdir(dpath)):
            if not fn.endswith(".ko"):
                continue
            kp = os.path.join(dpath, fn)
            stock_ko_files.append((part, fn, kp))
            ksymtab, crcs = read_ko_exports(kp)
            for sym in ksymtab | set(crcs):
                c = crcs.get(sym)
                ko_exports[sym].append((part, fn, c))
                ko_exp_by_scope[scope][sym].append((part, fn, c))

    print(f"Collected stock exports from {len(stock_ko_files)} .ko files: {len(ko_exports)} unique symbols")

    # Pass 2: verify every single .ko against built vmlinux + stock .ko graph
    missing_vml_strong = []
    missing_vml_weak = []
    crc_mismatch_vml = []
    crc_mismatch_ko = []
    vermagic_mismatch = []
    module_layout_crcs = defaultdict(list)
    stats = defaultdict(lambda: {
        "ko_count": 0, "total_imports": 0, "vmlinux_syms_ok": 0,
        "ko_syms_ok": 0, "weak_missing": 0, "strong_missing": 0,
        "crc_mismatch_vml": 0, "crc_mismatch_ko": 0, "vermagic_mismatch": 0,
        "no_versions_section": 0,
    })

    for part, fn, kp in stock_ko_files:
        st = stats[part]
        st["ko_count"] += 1
        vm = read_ko_vermagic(kp)
        vm_suffix = vm.split(" ", 1)[1] if " " in vm else vm
        if vm_suffix != built_suffix:
            st["vermagic_mismatch"] += 1
            vermagic_mismatch.append((part, fn, vm, built_vermagic))

        mv = read_ko_modversions(kp)
        if not mv:
            st["no_versions_section"] += 1
        if "module_layout" in mv:
            module_layout_crcs[hex(mv["module_layout"])].append(f"{part}:{fn}")

        imports = read_ko_imports(kp)
        all_req = set(imports) | (set(mv) - {"module_layout"})
        # Check module_layout explicitly
        if "module_layout" in mv:
            exp_c = mv["module_layout"]
            if "module_layout" in vml_crcs:
                if vml_crcs["module_layout"] != exp_c:
                    st["crc_mismatch_vml"] += 1
                    crc_mismatch_vml.append({
                        "partition": part, "file": fn, "symbol": "module_layout",
                        "expected_crc": hex(exp_c), "built_crc": hex(vml_crcs["module_layout"]),
                    })
            else:
                st["strong_missing"] += 1
                missing_vml_strong.append({
                    "partition": part, "file": fn, "symbol": "module_layout",
                    "expected_crc": hex(exp_c),
                })

        for sym in sorted(all_req):
            st["total_imports"] += 1
            bind = imports.get(sym, "GLOBAL")
            exp_c = mv.get(sym)
            if sym in vml_crcs:
                built_c = vml_crcs[sym]
                if exp_c is not None and built_c != exp_c:
                    st["crc_mismatch_vml"] += 1
                    crc_mismatch_vml.append({
                        "partition": part, "file": fn, "symbol": sym,
                        "expected_crc": hex(exp_c), "built_crc": hex(built_c),
                    })
                else:
                    st["vmlinux_syms_ok"] += 1
            elif sym in ko_exports:
                # Check if at least one stock provider matches expected CRC
                providers = ko_exports[sym]
                if exp_c is None or any(c == exp_c or c is None for _, _, c in providers):
                    st["ko_syms_ok"] += 1
                else:
                    st["crc_mismatch_ko"] += 1
                    crc_mismatch_ko.append({
                        "partition": part, "file": fn, "symbol": sym,
                        "expected_crc": hex(exp_c),
                        "providers": [(p, f, hex(c) if c is not None else None) for p, f, c in providers],
                    })
            else:
                if bind == "WEAK":
                    st["weak_missing"] += 1
                    missing_vml_weak.append({
                        "partition": part, "file": fn, "symbol": sym,
                        "expected_crc": hex(exp_c) if exp_c is not None else None,
                    })
                else:
                    st["strong_missing"] += 1
                    missing_vml_strong.append({
                        "partition": part, "file": fn, "symbol": sym,
                        "expected_crc": hex(exp_c) if exp_c is not None else None,
                    })

    # Write report
    built_ml_crc = hex(vml_crcs["module_layout"]) if "module_layout" in vml_crcs else "MISSING"
    report = {
        "built_vermagic": built_vermagic,
        "built_vermagic_suffix": built_suffix,
        "built_vmlinux_exports": len(vml_crcs),
        "built_module_layout_crc": built_ml_crc,
        "stock_module_layout_crcs": {k: len(v) for k, v in module_layout_crcs.items()},
        "symvers_vs_vmlinux_self_diff": crc_disagreements_self,
        "stats_by_partition": dict(stats),
        "missing_vml_strong": missing_vml_strong,
        "missing_vml_weak": missing_vml_weak,
        "crc_mismatch_vml": crc_mismatch_vml,
        "crc_mismatch_ko": crc_mismatch_ko,
        "vermagic_mismatch": vermagic_mismatch,
    }
    os.makedirs(os.path.dirname(args.out_json), exist_ok=True)
    with open(args.out_json, "w") as f:
        json.dump(report, f, indent=2)

    lines = []
    lines.append("=== PHASE 2 OFFLINE KMI / SYMBOL / CRC VERIFICATION REPORT ===")
    lines.append(f"Built Image vermagic        : {built_vermagic}")
    lines.append(f"Built vmlinux export count  : {len(vml_crcs)}")
    lines.append(f"Built module_layout CRC     : {built_ml_crc}")
    lines.append(f"Stock module_layout CRCs    : { {k: len(v) for k, v in module_layout_crcs.items()} }")
    lines.append(f"symvers vs vmlinux self-diff: {len(crc_disagreements_self)}")
    lines.append("")
    for part in ("vendor_boot", "vendor_dlkm_a", "system_dlkm_a"):
        s = stats[part]
        lines.append(
            f"[{part:13s}] ko={s['ko_count']:3d} imports={s['total_imports']:5d} "
            f"vml_ok={s['vmlinux_syms_ok']:5d} ko_ok={s['ko_syms_ok']:4d} "
            f"strong_miss={s['strong_missing']} weak_miss={s['weak_missing']} "
            f"crc_miss_vml={s['crc_mismatch_vml']} crc_miss_ko={s['crc_mismatch_ko']} "
            f"vermagic_miss={s['vermagic_mismatch']} no_vers={s['no_versions_section']}"
        )
    lines.append("")
    lines.append(f"STRONG MISSING SYMBOLS ({len(missing_vml_strong)}):")
    for x in missing_vml_strong:
        lines.append(f"  [{x['partition']}] {x['file']} -> {x['symbol']} (expected CRC={x['expected_crc']})")
    lines.append("")
    lines.append(f"WEAK MISSING SYMBOLS ({len(missing_vml_weak)}):")
    for x in missing_vml_weak:
        lines.append(f"  [{x['partition']}] {x['file']} -> {x['symbol']} (expected CRC={x['expected_crc']})")
    lines.append("")
    lines.append(f"VMLINUX CRC MISMATCHES ({len(crc_mismatch_vml)}):")
    for x in crc_mismatch_vml:
        lines.append(f"  [{x['partition']}] {x['file']} -> {x['symbol']}: expected={x['expected_crc']} built={x['built_crc']}")
    lines.append("")
    lines.append(f"KO->KO CRC MISMATCHES ({len(crc_mismatch_ko)}):")
    for x in crc_mismatch_ko:
        lines.append(f"  [{x['partition']}] {x['file']} -> {x['symbol']}: expected={x['expected_crc']} providers={x['providers']}")
    lines.append("")
    lines.append(f"VERMAGIC SUFFIX MISMATCHES ({len(vermagic_mismatch)}):")
    for x in vermagic_mismatch:
        lines.append(f"  [{x[0]}] {x[1]}: stock={x[2]!r} vs built={x[3]!r}")

    txt = "\n".join(lines) + "\n"
    with open(args.out_txt, "w") as f:
        f.write(txt)
    print(txt)


if __name__ == "__main__":
    main()
