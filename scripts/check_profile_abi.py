#!/usr/bin/env python3
"""Compare vendor_boot exports against a firmware's DLKM consumers.
Place beside verify_kmi_crc.py. Read-only. Does not verify bootability.
"""
import argparse
from pathlib import Path
import verify_kmi_crc as elf


def modules(directory):
    files = sorted(directory.glob('*.ko'))
    if not files:
        raise SystemExit(f'No .ko files in {directory}')
    return files


def exports(directory):
    result = {}
    for path in modules(directory):
        names, crcs = elf.read_ko_exports(path)
        for name in names - {"strings", "gpl"}:
            if name not in crcs:
                raise SystemExit(f'No CRC for {path.name} {name}')
            result.setdefault(name, set()).add((path.name, crcs[name]))
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--candidate', type=Path, required=True, help='built vendor_boot module directory')
    parser.add_argument('--profile', nargs=3, action='append', required=True,
                        metavar=('NAME', 'STOCK_VB_MODULES', 'STOCK_DLKM_ROOT'))
    args = parser.parse_args()
    new = exports(args.candidate)
    failed = False
    for label, stock, dlkm in args.profile:
        old = exports(Path(stock))
        checked = errors = 0
        for partition in ('vendor_dlkm_a', 'system_dlkm_a'):
            for path in modules(Path(dlkm) / partition / 'lib/modules'):
                versions = elf.read_ko_modversions(path)
                if not versions:
                    raise SystemExit(f'No versions in {path}')
                for name, crc in versions.items():
                    if not any(value == crc for _, value in old.get(name, ())):
                        continue
                    checked += 1
                    providers = new.get(name, set())
                    if any(value == crc for _, value in providers):
                        continue
                    actual = ', '.join(f'{f} {v:#010x}' for f, v in sorted(providers))
                    print(f'{label} {partition}/{path.name} {name} needs {crc:#010x}, got {actual or "missing"}')
                    errors += 1
        if not checked:
            raise SystemExit(f'{label} no cross-partition imports found')
        print(f'{label} checked {checked} stock DLKM imports from vendor_boot, mismatches {errors}')
        failed |= bool(errors)
    return int(failed)


if __name__ == '__main__':
    raise SystemExit(main())
