#!/usr/bin/env python3
"""Check real symbol imports behind stock /proc/modules holder edges (one partition)."""
import argparse
import csv
from pathlib import Path
import subprocess
from check_live_deps import norm
from verify_kmi_crc import read_ko_exports, read_ko_modversions


def index(dirname):
    result = {}
    for path in sorted(dirname.glob('*.ko')):
        name = norm(path.stem)
        if name in result:
            raise ValueError(f'duplicate module {name}')
        result[name] = path
    if not result:
        raise ValueError(f'No modules under {dirname}')
    return result


class Inventory:
    def __init__(self, path):
        self.files = index(path)
        self.ins = {}
        self.outs = {}

    def imports(self, name):
        if name not in self.ins:
            file = self.files[name]
            undefined = subprocess.check_output(['nm', '-u', str(file)], text=True)
            imports = {line.split()[-1] for line in undefined.splitlines() if line.strip()}
            self.ins[name] = {k: v for k, v in read_ko_modversions(file).items() if k in imports}
        return self.ins[name]

    def exports(self, name):
        if name not in self.outs:
            symbols, versions = read_ko_exports(self.files[name])
            self.outs[name] = {k: v for k, v in versions.items() if k in symbols}
        return self.outs[name]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('holders', type=Path)
    parser.add_argument('stock', type=Path)
    parser.add_argument('candidate', type=Path)
    parser.add_argument('report', type=Path)
    args = parser.parse_args()
    stock = Inventory(args.stock)
    new = Inventory(args.candidate)
    edges = set()
    for line in args.holders.read_text(encoding='utf-8-sig').splitlines():
        provider, users = line.split()
        for user in users.split(','):
            if user in stock.files and provider in stock.files:
                edges.add((user, provider))
    bad = count = total = 0
    with args.report.open('w', newline='') as fp:
        out = csv.writer(fp, delimiter='\t')
        out.writerow(['consumer', 'provider', 'expected', 'missing', 'wrong_crc', 'symbols'])
        for user, provider in sorted(edges):
            imports = stock.imports(user)
            exports = stock.exports(provider)
            names = sorted(imports.keys() & exports.keys())
            if not names:
                continue
            if any(imports[n] != exports[n] for n in names):
                raise ValueError(f'inconsistent reference {user} -> {provider}')
            current = new.imports(user)
            offered = new.exports(provider)
            lost = [n for n in names if n not in current or n not in offered]
            wrong = [n for n in names if n not in lost and not (current[n] == offered[n] == imports[n])]
            out.writerow([user, provider, len(names), ','.join(lost), ','.join(wrong), ','.join(names)])
            bad += bool(lost or wrong)
            count += 1
            total += len(names)
    if not count:
        raise ValueError('No matching stock symbols')
    print(f'{count} live edges, {total} versioned imports, {bad} incomplete or incompatible edges')
    return int(bool(bad))


if __name__ == '__main__':
    raise SystemExit(main())
