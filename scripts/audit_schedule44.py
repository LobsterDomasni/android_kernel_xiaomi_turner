#!/usr/bin/env python3
"""Compare experimental providers with Global17 and list affected stock consumers."""
import csv
import sys
from pathlib import Path
from compare_module_elf import differences
from verify_kmi_crc import read_ko_modversions
from verify_module_compat import read_exports_crc

audit, schedule, ufs, report, *others = map(Path, sys.argv[1:])
vb = audit / 'vendor_boot/ramdisk0/lib/modules'
vd = audit / 'dlkm/vendor_dlkm_a/lib/modules'
users = {}
for part in (vb, vd):
    for ko in part.glob('*.ko'):
        for symbol in read_ko_modversions(ko):
            users.setdefault(symbol, set()).add(ko.name)
with report.open('w') as stream:
    writer = csv.writer(stream, delimiter='\t')
    writer.writerow(['provider', 'export', 'stock', 'candidate', 'consumers'])
    for part, trial in [(vd, schedule), (vb, ufs)] + [(vb, x) for x in others]:
        ref = part / trial.name
        a, b = [read_exports_crc(path)[1] for path in (ref, trial)]
        if not a:
            sys.exit(f'No reference exports for {ref}')
        bad = {k for k in a if b.get(k) != a[k]}
        print(ref.name, len(a), 'stock exports, missing or different:', sorted(bad),
              'extra:', len(b.keys() - a.keys()), 'same imports:',
              read_ko_modversions(ref) == read_ko_modversions(trial))
        ia, ib = [read_ko_modversions(path) for path in (ref, trial)]
        print('Matching imports:', sum(ib.get(k) == v for k, v in ia.items()), 'of', len(ia))
        if ref.name == 'mpbe.ko':
            print('Missing MPBE imports:', sorted(ia.keys() - ib.keys()))
        print('ELF:', differences(ref, trial)[:8])
        for k in sorted(a.keys() | b.keys()):
            writer.writerow([ref.name, k, *(hex(d[k]) if k in d else '-' for d in (a, b)),
                             ','.join(sorted(users.get(k, [])))])
