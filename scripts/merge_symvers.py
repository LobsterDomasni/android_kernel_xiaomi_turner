#!/usr/bin/env python3
"""Merge Module.symvers from already-ported verified modules with unported stock_deps.symvers.

Ported symbols take strict priority over stock_deps.symvers; failed/STOCK_PREBUILT
build directories can be excluded explicitly via --exclude-dirs.
"""
import argparse, os


def parse_symvers(path):
    rows = []
    if not path or not os.path.isfile(path):
        return rows
    with open(path, "r", encoding="utf-8", errors="ignore") as f:
        for line in f:
            s = line.rstrip("\r\n")
            if not s:
                continue
            parts = s.split("\t")
            if len(parts) < 4:
                parts = s.split()
            if len(parts) < 4:
                continue
            while len(parts) < 5:
                parts.append("")
            rows.append((parts[1], "\t".join(parts[:5])))
    return rows


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--ported-dirs", nargs="*", default=[])
    ap.add_argument("--exclude-dirs", nargs="*", default=[])
    ap.add_argument("--stock", default="")
    ap.add_argument("--out", required=True)
    args = ap.parse_args()

    exclude = set(args.exclude_dirs)
    ported = {}
    files_used = 0

    for d in args.ported_dirs:
        if not os.path.isdir(d):
            continue
        for root, _, files in os.walk(d):
            if "Module.symvers" not in files:
                continue
            if os.path.basename(root) in exclude:
                continue
            mp = os.path.join(root, "Module.symvers")
            rows = parse_symvers(mp)
            if not rows:
                continue
            files_used += 1
            for sym, raw in rows:
                if sym not in ported:
                    ported[sym] = raw

    stock_kept = []
    stock_skipped = 0
    for sym, raw in parse_symvers(args.stock):
        if sym in ported:
            stock_skipped += 1
        else:
            stock_kept.append(raw)

    os.makedirs(os.path.dirname(os.path.abspath(args.out)), exist_ok=True)
    with open(args.out, "w", encoding="utf-8") as f:
        for raw in ported.values():
            f.write(raw + "\n")
        for raw in stock_kept:
            f.write(raw + "\n")

    print(
        f"Merged symvers -> {args.out}: {len(ported)} ported symbols "
        f"(from {files_used} Module.symvers) + {len(stock_kept)} unported stock dep symbols "
        f"({stock_skipped} skipped as superseded by ported)"
    )


if __name__ == "__main__":
    main()
