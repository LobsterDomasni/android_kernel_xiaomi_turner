#!/usr/bin/env python3
"""Check Global17 Binder and power changes. Reference build stays in a temporary directory."""
import argparse
import csv
from pathlib import Path
import shutil
import subprocess
import tempfile
from compare_module_elf import differences
from verify_kmi_crc import read_ko_modversions


def sizes(path):
    data = subprocess.check_output(['llvm-nm', '-S', path], text=True)
    return {f[3]: int(f[1], 16) for line in data.splitlines()
            if len(f := line.split()) == 4 and f[2] in ('T', 't')}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('audit', type=Path)
    parser.add_argument('out', type=Path)
    parser.add_argument('report', type=Path)
    a = parser.parse_args()
    stock = a.audit / 'dlkm/vendor_dlkm_a/lib/modules'
    stage = a.out / 'staging/vendor_dlkm/lib/modules'
    build = a.out / 'modules/batch14b'
    deps = {Path(k).name: {Path(x).name for x in v.split()} for k, v in
            (line.split(':', 1) for line in (stage / 'modules.dep').read_text().splitlines())}
    if 'binder_gki.ko' not in deps['millet_binder.ko'] or 'millet_core.ko' not in deps['binder_gki.ko']:
        raise SystemExit('Missing Millet dependency')
    with tempfile.TemporaryDirectory() as tmp, a.report.open('w', newline='') as stream:
        writer = csv.writer(stream, delimiter='\t')
        writer.writerow(['module', 'stage', 'ELF differences', 'CRC map'])
        tmp = Path(tmp)
        for suffix in ('c', 'h'):
            shutil.copy(Path(__file__).resolve().parents[1] / 'drivers/power/xm_power' /
                        ('xm_power.' + suffix), tmp)
        (tmp / 'Kbuild').write_text('obj-m += xm_power.o\nccflags-y += -DTURNER_XM_POWER_REFERENCE_ONLY\n')
        subprocess.run(['make', '-s', '-C', a.out / 'kbuild_prep', f'M={tmp}', 'ARCH=arm64',
                        'LLVM=1', 'LLVM_IAS=1', 'modules'], check=True)
        for name in ('binder_gki.ko', 'millet_binder.ko', 'xm_power.ko'):
            ref = stock / name
            paths = [('raw', build), ('staged', stage)]
            if name == 'xm_power.ko':
                paths.append(('offline-reference', tmp))
            for label, base in paths:
                dst = base / name
                delta = differences(ref, dst)
                expected = []
                if name == 'xm_power.ko' and base != tmp:
                    expected = ['.init.eh_frame', '.rela.data', '.rela.eh_frame', '.rela.text', '.text']
                    old, new = sizes(ref), sizes(dst)
                    if {k for k in old.keys() | new.keys() if old.get(k) != new.get(k)} != {'power_info_dump_func'}:
                        raise SystemExit(f'Unexpected function size changes: {dst}')
                versions = read_ko_modversions(ref)
                if delta != expected or not versions or versions != read_ko_modversions(dst):
                    raise SystemExit(f'Unexpected ELF or CRC differences: {dst} {delta}')
                writer.writerow([name, label, ','.join(delta) or 'none', 'MATCH'])
            if differences(build / name, stage / name):
                raise SystemExit(f'Stripping changed {name}')
    print('Binder, Millet, power: 7 comparisons passed including expected iterator differences')


if __name__ == '__main__':
    main()
