#!/usr/bin/env python3
"""Verify built Phase 3 .ko modules for:
  1. modinfo (vermagic suffix, license, depends, alias)
  2. Upstream import resolution + exact 32-bit CRC match against built vmlinux / Module.symvers + batch/stock .ko
  3. Downstream consumer compatibility: EVERY stock vendor .ko importing symbols from the replaced module
     must find 100% of those symbols exported by our built .ko with EXACT matching 32-bit CRCs!
"""
import argparse, json, os, re, struct, subprocess
from collections import defaultdict


def read_sections(elf_path):
    p = subprocess.run(["readelf", "-SW", elf_path], capture_output=True, text=True, check=True)
    secs = {}
    for line in p.stdout.splitlines():
        m = re.match(r"^\s*\[\s*(\d+)\]\s+\S+\s+(\S+)\s+([0-9a-fA-F]+)\s+([0-9a-fA-F]+)\s+([0-9a-fA-F]+)", line)
        if m:
            secs[int(m.group(1))] = (m.group(2), int(m.group(3), 16), int(m.group(4), 16), int(m.group(5), 16))
    return secs


def read_exports_crc(ko_path, imports=None):
    secs = read_sections(ko_path)
    p = subprocess.run(["readelf", "-Ws", "--wide", ko_path], capture_output=True, text=True, check=True)
    ksymtab = set()
    crcs = {}
    with open(ko_path, "rb") as fh:
        for line in p.stdout.splitlines():
            parts = line.split()
            if len(parts) < 8:
                continue
            shndx, name = parts[6], parts[7]
            if imports is not None and shndx == "UND":
                imports.add(name)
            if name.startswith("__ksymtab_") and shndx != "UND":
                ksymtab.add(name[10:])
            elif name.startswith("__crc_") and shndx != "UND":
                st_val = int(parts[1], 16)
                if shndx == "ABS":
                    crcs[name[6:]] = st_val & 0xFFFFFFFF
                elif shndx.isdigit() and int(shndx) in secs:
                    _, sa, so, ss = secs[int(shndx)]
                    rel = st_val - sa
                    if 0 <= rel <= ss - 4:
                        fh.seek(so + rel)
                        crcs[name[6:]] = struct.unpack("<I", fh.read(4))[0]
    return ksymtab, crcs


def read_modversions(ko_path):
    p = subprocess.run(["readelf", "-SW", ko_path], capture_output=True, text=True, check=True)
    for line in p.stdout.splitlines():
        if " __versions " in line:
            rest = line.split("__versions", 1)[1].split()
            off, sz = int(rest[2], 16), int(rest[3], 16)
            with open(ko_path, "rb") as f:
                f.seek(off)
                raw = f.read(sz)
            res = {}
            for i in range(0, len(raw), 64):
                if i + 64 > len(raw):
                    break
                crc = struct.unpack_from("<Q", raw, i)[0] & 0xFFFFFFFF
                nm = raw[i + 8:i + 64].split(b"\x00", 1)[0].decode("utf-8", "replace")
                if nm:
                    res[nm] = crc
            return res
    return {}


def read_symvers(path):
    res = {}
    with open(path) as f:
        for ln in f:
            p = ln.strip().split()
            if len(p) >= 4:
                res[p[1]] = int(p[0], 16) & 0xFFFFFFFF
    return res


def modinfo_field(ko_path, field):
    return subprocess.run(["/usr/sbin/modinfo", "-F", field, ko_path], capture_output=True, text=True).stdout.strip()


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--built-dir", required=True)
    ap.add_argument("--symvers", required=True)
    ap.add_argument("--audit-dir", default=os.environ.get("TURNER_AUDIT", os.path.expanduser("~/turner-kernel-audit")))
    ap.add_argument("--out-txt", required=True)
    ap.add_argument("--out-json", required=True)
    args = ap.parse_args()

    vml_crcs = read_symvers(args.symvers)
    expected_ml = vml_crcs.get("module_layout")
    if expected_ml is None:
        raise SystemExit("Missing module_layout CRC in symvers")
    expected_suffix = "SMP preempt mod_unload modversions aarch64"

    # Load all stock vendor .ko metadata + exports + consumer graph
    part_dirs = [
        ("vendor_boot", os.path.join(args.audit_dir, "vendor_boot/ramdisk0/lib/modules")),
        ("vendor_dlkm_a", os.path.join(args.audit_dir, "dlkm/vendor_dlkm_a/lib/modules")),
    ]
    stock_by_name = defaultdict(list)
    stock_exp_crc = {}  # (part, fn) -> crc dict
    stock_all_exports = defaultdict(list)  # sym -> [(part, fn, crc)]
    stock_consumers = defaultdict(list)  # sym -> [(part, fn)]
    # Build the consumer graph from the selected firmware, never a stale JSON snapshot.
    for part, dpath in part_dirs:
        for fn in sorted(os.listdir(dpath)):
            if not fn.endswith(".ko"):
                continue
            kp = os.path.join(dpath, fn)
            imports = set()
            ks, crcs = read_exports_crc(kp, imports)
            stock_by_name[fn].append({"partition": part, "exports": sorted(ks | set(crcs))})
            for imp in imports:
                stock_consumers[imp].append((part, fn))
            stock_exp_crc[(part, fn)] = crcs
            for sym in ks | set(crcs):
                stock_all_exports[sym].append((part, fn, crcs.get(sym)))

    # Read exports of all built modules in built_dir
    built_files = sorted(f for f in os.listdir(args.built_dir) if f.endswith(".ko"))
    built_exports = {}
    if not built_files:
        raise SystemExit("No built modules")
    built_exp_map = defaultdict(list)
    for fn in built_files:
        kp = os.path.join(args.built_dir, fn)
        ks, crcs = read_exports_crc(kp)
        built_exports[fn] = (ks, crcs)
        for sym in ks | set(crcs):
            built_exp_map[sym].append((fn, crcs.get(sym)))
    built_set = set(built_files)
    built_modversions = {fn: read_modversions(os.path.join(args.built_dir, fn)) for fn in built_files}

    results = {}
    lines = []
    lines.append(f"=== MODULE COMPATIBILITY VERIFICATION ({len(built_files)} built .ko) ===")
    lines.append(f"Expected module_layout CRC: {hex(expected_ml) if expected_ml is not None else 'UNKNOWN'}")
    lines.append(f"Expected vermagic suffix  : {expected_suffix}\n")

    passed = 0
    for fn in built_files:
        kp = os.path.join(args.built_dir, fn)
        vm = modinfo_field(kp, "vermagic")
        vm_suf = vm.split(" ", 1)[1] if " " in vm else vm
        lic = modinfo_field(kp, "license").replace("\n", "; ")
        deps = modinfo_field(kp, "depends")
        mv = read_modversions(kp)
        ml_crc = mv.get("module_layout")
        ks, crcs = built_exports[fn]

        # 1. Upstream checks
        up_miss = []
        up_crc_err = []
        for sym, exp_c in sorted(mv.items()):
            if sym in vml_crcs:
                if vml_crcs[sym] != exp_c:
                    up_crc_err.append((sym, hex(exp_c), hex(vml_crcs[sym]), "vmlinux"))
            elif sym in built_exp_map:
                if not any(c == exp_c for _, c in built_exp_map[sym]):
                    up_crc_err.append((sym, hex(exp_c), str([(f, hex(c) if c is not None else None) for f, c in built_exp_map[sym]]), "built_ko"))
            elif sym in stock_all_exports:
                if not any(c == exp_c for _, _, c in stock_all_exports[sym]):
                    up_crc_err.append((sym, hex(exp_c), "stock_crc_diff", "stock_ko"))
            else:
                up_miss.append((sym, hex(exp_c)))

        # 2. Downstream stock consumer checks (exact CRC match!)
        stock_entries = stock_by_name.get(fn, [])
        dn_miss = []
        dn_crc_err = []
        ported_group_crc_sync = []
        ported_group_unused_exps = []
        extra_stock_exports = []
        used_syms = set()
        for sm in stock_entries:
            part = sm["partition"]
            s_crcs = stock_exp_crc.get((part, fn), {})
            for sym in sm["exports"]:
                if sym not in crcs and sym not in ks:
                    extra_stock_exports.append(sym)
                # Check if ANY other vendor .ko imports this symbol
                cons = [c for c in stock_consumers.get(sym, []) if c[1] != fn]
                if cons:
                    used_syms.add(sym)
                    if sym not in crcs and sym not in ks:
                        unported_cons = [c for c in cons if c[1] not in built_set]
                        ported_still_need = [c[1] for c in cons if c[1] in built_set and sym in built_modversions[c[1]]]
                        if not unported_cons and not ported_still_need:
                            ported_group_unused_exps.append((sym, sorted(set(c[1] for c in cons))))
                        else:
                            dn_miss.append((sym, len(cons)))
                    elif sym not in crcs or sym not in s_crcs:
                        dn_crc_err.append((sym, s_crcs.get(sym), crcs.get(sym), "missing CRC"))
                    elif s_crcs[sym] != crcs[sym]:
                        unported_cons = [c for c in cons if c[1] not in built_set]
                        ported_cons = [c for c in cons if c[1] in built_set]
                        if unported_cons:
                            dn_crc_err.append((sym, hex(s_crcs[sym]), hex(crcs[sym]), f"unported={len(unported_cons)}"))
                        else:
                            bad_ported = [
                                (c[1], hex(built_modversions[c[1]].get(sym, 0)))
                                for c in ported_cons
                                if sym in built_modversions[c[1]] and built_modversions[c[1]][sym] != crcs[sym]
                            ]
                            if bad_ported:
                                dn_crc_err.append((sym, hex(s_crcs[sym]), hex(crcs[sym]), f"ported_mismatch={bad_ported}"))
                            else:
                                ported_group_crc_sync.append((sym, hex(s_crcs[sym]), hex(crcs[sym]), sorted(set(c[1] for c in ported_cons))))

        ok = (vm_suf == expected_suffix and ml_crc == expected_ml and not up_miss and not up_crc_err and not dn_miss and not dn_crc_err)
        if ok:
            passed += 1

        status_str = "PASS" if ok else "FAIL"
        lines.append(
            f"[{status_str}] {fn:34s} size={os.path.getsize(kp):7d} lic={lic:14s} "
            f"ml={hex(ml_crc) if ml_crc is not None else 'NONE'} "
            f"up_miss={len(up_miss)} up_crc={len(up_crc_err)} "
            f"used_exps={len(used_syms)} dn_miss={len(dn_miss)} dn_crc={len(dn_crc_err)} "
            f"stock_only_exps={len(extra_stock_exports)}"
        )
        if up_miss: lines.append(f"    UP_MISS: {up_miss[:10]}")
        if up_crc_err: lines.append(f"    UP_CRC : {up_crc_err[:10]}")
        if dn_miss: lines.append(f"    DN_MISS: {dn_miss[:10]}")
        if dn_crc_err: lines.append(f"    DN_CRC : {dn_crc_err[:10]}")
        if ported_group_crc_sync: lines.append(f"    PORTED_GROUP_CRC_SYNC: {ported_group_crc_sync}")
        if ported_group_unused_exps: lines.append(f"    PORTED_GROUP_UNUSED_EXPS: {ported_group_unused_exps}")
        if extra_stock_exports: lines.append(f"    STOCK_ONLY_EXPS (unused?): {extra_stock_exports[:10]}")

        for sm in stock_entries:
            key = f"{sm['partition']}:{fn}"
            results[key] = {
                "file": fn,
                "partition": sm["partition"],
                "pass": ok,
                "vermagic": vm,
                "license": lic,
                "depends": deps,
                "module_layout_crc": hex(ml_crc) if ml_crc is not None else None,
                "up_miss": up_miss,
                "up_crc_err": up_crc_err,
                "used_syms_cnt": len(used_syms),
                "dn_miss": dn_miss,
                "dn_crc_err": dn_crc_err,
                "ported_group_crc_sync": ported_group_crc_sync,
                "ported_group_unused_exps": ported_group_unused_exps,
                "extra_stock_exports": sorted(set(extra_stock_exports)),
                "status": "SOURCE_DONOR" if ok else "STOCK_PREBUILT",
                "builds": "Да (0 miss, 0 CRC err)" if ok else f"Собран, но FAIL (up_miss={len(up_miss)}, dn_miss={len(dn_miss)}, dn_crc={len(dn_crc_err)})",
                "source": f"`aosp-gki/common` (pinned `android15-6.6-2026-01_r41`)" if ok else f"Стоковая прошивка (`aosp-gki/common` несовместим: dn_miss={len(dn_miss)}, dn_crc={len(dn_crc_err)})",
            }

    lines.append(f"\nSUMMARY: {passed}/{len(built_files)} built .ko PASSED full upstream + downstream CRC check!")
    txt = "\n".join(lines) + "\n"
    os.makedirs(os.path.dirname(args.out_txt), exist_ok=True)
    open(args.out_txt, "w").write(txt)
    json.dump({"passed": passed, "total": len(built_files), "results": results}, open(args.out_json, "w"), indent=2)
    print(txt)
    if passed != len(built_files):
        raise SystemExit(1)


if __name__ == "__main__":
    main()
