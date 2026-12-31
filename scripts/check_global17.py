#!/usr/bin/env python3
"""Compare versioned imports on observed Global 17 provider edges."""
import argparse
import csv
from collections import defaultdict
from pathlib import Path

from verify_kmi_crc import read_ko_exports, read_ko_imports, read_ko_modversions

ROOT = Path(__file__).resolve().parents[1]
REFERENCE = ROOT / 'configs/turner_global17_imports.tsv'
REMAINING = ROOT / 'docs/global17-remaining.tsv'


def symbols(value):
    return set() if value in ('-', '') else set(value.split(','))


def rows(path):
    with path.open() as fp:
        return list(csv.DictReader(fp, delimiter='\t'))


def compare(directories, output):
    reference = {(row['consumer'], row['provider']): symbols(row['symbols'])
                 for row in rows(REFERENCE)}
    allowed = {(row['consumer'], row['provider']): symbols(row['lost'])
               for row in rows(REMAINING)}
    consumers, providers = map(set, zip(*reference))
    exports = defaultdict(set)
    imports = defaultdict(set)
    for folder in directories:
        for ko in sorted(folder.glob('*.ko')):
            name = ko.stem.replace('-', '_')
            if name in providers:
                names, versions = read_ko_exports(ko)
                exports[name].update((s, versions[s]) for s in names if s in versions)
            if name in consumers:
                versions = read_ko_modversions(ko)
                imports[name].update((s, versions[s]) for s in read_ko_imports(ko)
                                     if s in versions)
    matched = lost_count = unexpected = 0
    with output.open('w') as fp:
        print('consumer', 'provider', 'lost', 'added', sep='\t', file=fp)
        for (u, p), expected in sorted(reference.items()):
            actual = {s for s, crc in imports[u] & exports[p]}
            matched += bool(actual)
            lost, added = expected - actual, actual - expected
            if lost or added:
                print(u, p, ','.join(sorted(lost)) or '-', ','.join(sorted(added)) or '-',
                      sep='\t', file=fp)
            lost_count += len(lost)
            unexpected += len(lost - allowed.get((u, p), set()))
    print(f'{matched}/{len(reference)} observed edges, {lost_count} missing imports, '
          f'{unexpected} unexpected losses')
    return int(bool(unexpected or matched != len(reference)))


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--output', type=Path, required=True)
    parser.add_argument('directories', nargs='+', type=Path)
    args = parser.parse_args()
    raise SystemExit(compare(args.directories, args.output))
