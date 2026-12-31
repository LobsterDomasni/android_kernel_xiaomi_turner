#!/usr/bin/env python3
"""Verify the two consumers of firmware-private layouts before packaging."""
import csv
import sys
from pathlib import Path
from compare_module_elf import differences
from verify_kmi_crc import read_ko_modversions

audit, out, report = map(Path, sys.argv[1:])
pairs = [
    ('mi_memory.ko', audit / 'vendor_boot/ramdisk0/lib/modules',
     out / 'staging/vendor_boot_modules', ['ufs-mediatek-mod-ise.ko']),
    ('mi_locking.ko', audit / 'dlkm/vendor_dlkm_a/lib/modules',
     out / 'staging/vendor_dlkm/lib/modules', ['mi_schedule.ko', 'metis.ko']),
]
rows = []
for name, stock, stage, providers in pairs:
    ref = stock / name
    versions = read_ko_modversions(ref)
    for candidate in (out / 'modules/batch14b' / name, stage / name):
        diff = differences(ref, candidate)
        if diff or not versions or versions != read_ko_modversions(candidate):
            sys.exit(f'{candidate}: incompatible with private ABI of {ref}: {diff}')
    deps = []
    for line in (stage / 'modules.dep').read_text().splitlines():
        lhs, sep, rhs = line.partition(':')
        if sep and Path(lhs).name == name:
            deps.append(rhs.split())
    if len(deps) != 1 or not set(providers) <= {Path(x).name for x in deps[0]}:
        sys.exit(f'{name}: unexpected dependency list {deps}')
    for provider in providers:
        if differences(stock / provider, stage / provider):
            sys.exit(f'{name}: revalidate layout for changed {provider}')
    rows.append([name, len(versions), 'match', 'match', ','.join(providers)])
with report.open('w') as stream:
    writer = csv.writer(stream, delimiter='\t')
    writer.writerow(['module', 'versions', 'raw', 'staged', 'providers'])
    writer.writerows(rows)
print('Private layouts: both consumers match stock before and after stripping')
