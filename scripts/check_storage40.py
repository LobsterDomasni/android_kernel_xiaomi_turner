#!/usr/bin/env python3
"""Offline checks for the Global17 MPBE and UFS candidates. No installation."""
import csv
from pathlib import Path
import re
import subprocess
import sys
from verify_module_compat import read_exports_crc
from verify_kmi_crc import read_ko_modversions

audit, out, mp, ufs, reports = map(Path, sys.argv[1:])
stock = audit / 'vendor_boot/ramdisk0/lib/modules'
debug = out / 'modules/batch14b/ufs-mediatek-dbg.ko'
client = ufs / 'ufs-mediatek-mod-ise.ko'
tracer = mp / 'mpbe.ko'
reports.mkdir(exist_ok=True, parents=True)
known = {}
for line in (out / 'modules/_all_check/combined.symvers').read_text().splitlines():
    crc, name, *_ = line.split()
    known[name] = int(crc, 16)

with (reports / 'imports.tsv').open('w') as stream:
    writer = csv.writer(stream, delimiter='\t')
    writer.writerow(['module', 'symbol', 'stock', 'experimental', 'result'])
    for file in (tracer, client):
        base, trial = [read_ko_modversions(k) for k in (stock / file.name, file)]
        if not base or not trial:
            sys.exit('Empty symbol table')
        for k in sorted(base.keys() | trial.keys()):
            status = ('missing' if k not in trial else 'extra' if k not in base else
                      'match' if base[k] == trial[k] else 'changed')
            writer.writerow([file.name, k, *(hex(d[k]) if k in d else '-' for d in (base, trial)), status])
        changed = [k for k in base.keys() & trial.keys() if base[k] != trial[k]]
        extra = trial.keys() - base.keys()
        if changed or any(known.get(k) != trial[k] for k in extra):
            sys.exit(f'{file.name}: changed imports or unresolved extra imports')
        print(file.name, 'shared imports', len(base.keys() & trial.keys()),
              'missing', len(base.keys() - trial.keys()), 'additional', sorted(extra))

original, current = [read_ko_modversions(k) for k in (stock / client.name, client)]
for file in (debug, tracer):
    ref, trial = [read_exports_crc(k)[1] for k in (stock / file.name, file)]
    used = original.keys() & ref.keys()
    if not used or any(current.get(k) != original[k] or trial.get(k) != original[k] for k in used):
        sys.exit(f'{file.name}: UFS interface differs')
    print(file.name, len(used), 'stock UFS dependencies verified')

fields = ['ufs_version', 'priv', 'mcq_enabled', 'uhq']
expected = [5360, 156, 176, 5060, 5240]
files = [ufs / p for p in ('core/ufshcd.o', 'core/ufs-mcq.o', 'host/ufshcd-pltfrm.o',
                            'ufs-mediatek.o', 'ufs-mediatek-mbrain.o', 'ufs-mediatek-rpmb.o',
                            'ufs-mediatek-btag.o')]
files += sorted((ufs / 'mi_ufs/feature/cld').glob('*.o'))
files += [mp / 'mpbe-host.o', out / 'modules/batch14b_build/ufs-mediatek-dbg/ufs-mediatek-dbg.o',
          out / 'modules/batch14b_build/mi_memory/ufs_info.o']
with (reports / 'ufs-layout.tsv').open('w') as stream:
    writer = csv.writer(stream, delimiter='\t')
    writer.writerow(['object', 'size', *fields])
    for obj in files:
        desc = subprocess.check_output(['pahole', '-C', 'ufs_hba', obj], text=True,
                                       stderr=subprocess.DEVNULL)
        size = re.search(r'/\* size: (\d+), cachelines:', desc)
        offsets = [re.search(r'\b' + field + r';\s*/\*\s*(\d+)', desc) for field in fields]
        if not size or not all(offsets):
            sys.exit(f'{obj.name}: incomplete DWARF layout')
        row = [int(x[1]) for x in [size, *offsets]]
        writer.writerow([obj.name, *row])
        if row != expected:
            sys.exit(f'{obj.name}: differs from the Global17 GKI layout: {row}')
print('ufs_hba size and four offsets agree in', len(files), 'objects')


def type_words(path):
    dump = subprocess.check_output(['llvm-objdump', '-d', path], text=True)
    return {name: int(word, 16) for word, name in re.findall(
        r'\.word\s+0x([0-9a-f]+)\s+[0-9a-f]+ <([^>]+)>:', dump)}


with (reports / 'storage-types.tsv').open('w') as stream:
    writer = csv.writer(stream, delimiter='\t')
    writer.writerow(['module', 'symbol', 'stock_crc', 'trial_crc', 'stock_kcfi', 'trial_kcfi'])
    for file in (tracer, client):
        base = stock / file.name
        a, b = [read_exports_crc(path)[1] for path in (base, file)]
        left, right = map(type_words, (base, file))
        shared = a.keys() & b.keys()
        mismatch = []
        for name in sorted(a.keys() | b.keys()):
            fields = a.get(name), b.get(name), left.get(name), right.get(name)
            writer.writerow([file.name, name, *['-' if x is None else hex(x) for x in fields]])
            if name in shared and (name not in left or left[name] != right.get(name)):
                mismatch.append(name)
        print(file.name, 'shared exports', len(shared), 'KCFI differences or missing words', mismatch)
        if file == tracer and (len(a) != 12 or a != b or mismatch):
            sys.exit('MPBE export regression')
