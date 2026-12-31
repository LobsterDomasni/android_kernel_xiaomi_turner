"""Compare live /proc/modules holder edges with vendor_boot modinfo dependencies."""
import argparse
from pathlib import Path
import subprocess
import re


def norm(name):
    return name.replace('-', '_')


def graph(directory):
    deps = {}
    files = sorted(directory.glob('*.ko'))
    if not files:
        raise ValueError(f'No modules in {directory}')
    for f in files:
        data = subprocess.check_output(['modinfo', str(f)], text=True)
        fields = dict(re.findall(r'^(name|depends):[ \t]*(.*)$', data, re.M))
        deps[norm(fields.get('name', f.stem))] = {norm(x) for x in fields['depends'].split(',') if x}
    return deps


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('holders', type=Path, help='adb shell cat /proc/modules, columns 1 and 4')
    parser.add_argument('stock', type=Path)
    parser.add_argument('candidate', type=Path)
    args = parser.parse_args()
    stock = graph(args.stock)
    candidate = graph(args.candidate)
    live = set()
    for line in args.holders.read_text(encoding='utf-8-sig').splitlines():
        provider, users = line.split()
        for user in users.split(','):
            if user and provider in stock.get(user, set()):
                live.add((user, provider))
    if not live:
        raise ValueError('No matching live edges')
    lost = sorted((u, p) for u, p in live if p not in candidate.get(u, set()))
    print(f'Confirmed stock dependencies {len(live)}, absent from candidate {len(lost)}')
    for u, p in lost:
        print(f'{u} -> {p}')
    return int(bool(lost))


if __name__ == '__main__':
    raise SystemExit(main())
