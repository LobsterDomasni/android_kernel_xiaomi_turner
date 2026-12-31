#!/usr/bin/env python3
"""Compare all undefined symbol names for the rebuilt subset, including GKI calls."""
import argparse
from pathlib import Path
import subprocess

from rebuild_global17 import read_profile


def index(folders, targets):
    result = {}
    for folder in folders:
        for path in folder.glob('*.ko'):
            name = path.stem.replace('-', '_')
            if name in targets:
                if name in result:
                    raise ValueError(f'duplicate module {name} in comparison set')
                result[name] = path
    if targets - result.keys():
        raise ValueError(f'missing modules {sorted(targets - result.keys())}')
    return result


def undefined(ko):
    output = subprocess.check_output(['llvm-nm', '-u', ko], text=True)
    return {line.split()[-1] for line in output.splitlines() if line.strip()}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--reference', type=Path, required=True, nargs=2,
                        metavar=('VENDOR_BOOT', 'VENDOR_DLKM'))
    parser.add_argument('--candidate', type=Path, required=True)
    args = parser.parse_args()
    targets = set(read_profile())
    reference = index(args.reference, targets)
    rebuilt = index([args.candidate / 'vb', args.candidate / 'vd'], targets)
    print('module', 'missing', 'added', sep='\t')
    for name in sorted(targets):
        a, b = undefined(reference[name]), undefined(rebuilt[name])
        if a != b:
            print(name, ','.join(sorted(a - b)) or '-', ','.join(sorted(b - a)) or '-',
                  sep='\t')


if __name__ == '__main__':
    main()
