#!/usr/bin/env python3
"""Check all mandatory imports using only the kernel and actual modules to be deployed."""
import argparse
from collections import defaultdict
from pathlib import Path
from verify_kmi_crc import read_ko_exports, read_ko_imports, read_ko_modversions


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('symvers', type=Path, help='vmlinux.symvers from the target GKI build')
    parser.add_argument('directories', nargs='+', type=Path, help='directories containing .ko files')
    args = parser.parse_args()
    providers = defaultdict(set)
    for line in args.symvers.read_text().splitlines():
        crc, name, owner, *_ = line.split()
        if owner == 'vmlinux':
            providers[name].add((owner, int(crc, 16)))
    if 'module_layout' not in providers:
        raise ValueError('Missing kernel module_layout')
    files = []
    for directory in args.directories:
        found = sorted(directory.glob('*.ko'))
        if not found:
            raise ValueError(f'No modules in {directory}')
        files.extend(found)
    for path in files:
        exports, versions = read_ko_exports(path)
        for name in exports - {'strings', 'gpl'}:
            providers[name].add((path.name, versions[name]))
    checked = failed = 0
    for path in files:
        imports = read_ko_imports(path)
        versions = read_ko_modversions(path)
        need = {k for k, bind in imports.items() if bind != 'WEAK' or k in providers}
        for name in sorted(need | {'module_layout'}):
            choices = providers.get(name, set())
            checked += 1
            if len(choices) != 1 or versions.get(name) not in {crc for _, crc in choices}:
                failed += 1
                print(path.name, name, versions.get(name), sorted(choices))
    print(f'{len(files)} modules, {checked} imports including module_layout, {failed} errors')
    return int(bool(failed))


if __name__ == '__main__':
    raise SystemExit(main())
