#!/usr/bin/env python3
"""Generate Kbuild Module.symvers from local stock .ko files (for out-of-tree
Batch builds against yet-unported stock vendor_boot dependencies).

Reads __kcrctab* and __ksymtab* sections directly (supports CONFIG_ASM_MODVERSIONS=y).
Output goes under out/ (gitignored) — NEVER commit stock symvers.
"""
import argparse, os, re, struct, subprocess

def parse_ko_exports(ko_path):
    out = subprocess.run(["readelf", "-SW", ko_path], capture_output=True, text=True, check=True).stdout
    secs = {}
    shnames = {}
    for ln in out.splitlines():
        m = re.match(r"\s*\[\s*(\d+)\]\s+(\S+)\s+\S+\s+[0-9a-f]+\s+([0-9a-f]+)\s+([0-9a-f]+)", ln)
        if m:
            idx, name, off, sz = int(m.group(1)), m.group(2), int(m.group(3), 16), int(m.group(4), 16)
            secs[name] = (off, sz)
            shnames[idx] = name
    data = open(ko_path, "rb").read()
    sout = subprocess.run(["readelf", "-sW", ko_path], capture_output=True, text=True, check=True).stdout
    crcs = {}
    gpl_map = {}
    for ln in sout.splitlines():
        p = ln.split()
        if len(p) < 8 or not p[0].rstrip(':').isdigit():
            continue
        sym_name = p[7]
        ndx = p[6]
        val = int(p[1], 16)
        if sym_name.startswith("__crc_"):
            base = sym_name[6:]
            if ndx == "ABS":
                crcs[base] = val & 0xffffffff
            elif ndx.isdigit():
                sname = shnames.get(int(ndx), "")
                if sname in secs:
                    off, _ = secs[sname]
                    crcs[base] = struct.unpack("<I", data[off + val:off + val + 4])[0]
        elif sym_name.startswith("__ksymtab_") and ndx.isdigit():
            base = sym_name[len("__ksymtab_"):]
            sname = shnames.get(int(ndx), "")
            gpl_map[base] = "EXPORT_SYMBOL_GPL" if "gpl" in sname else "EXPORT_SYMBOL"
    mod_name = os.path.basename(ko_path)[:-3]
    rows = []
    for sym in sorted(crcs):
        rows.append((crcs[sym], sym, mod_name, gpl_map.get(sym, "EXPORT_SYMBOL_GPL")))
    return rows

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", required=True)
    ap.add_argument("ko_files", nargs="+")
    args = ap.parse_args()
    os.makedirs(os.path.dirname(args.out), exist_ok=True)
    seen = {}
    lines = []
    for kp in args.ko_files:
        for crc, sym, mod, exp_type in parse_ko_exports(kp):
            if sym in seen:
                continue
            seen[sym] = (crc, mod)
            lines.append(f"0x{crc:08x}\t{sym}\t{mod}\t{exp_type}\t\n")
    with open(args.out, "w") as f:
        f.writelines(lines)
    print(f"Wrote {len(lines)} stock dep symbols from {len(args.ko_files)} .ko -> {args.out}")

if __name__ == "__main__":
    main()
