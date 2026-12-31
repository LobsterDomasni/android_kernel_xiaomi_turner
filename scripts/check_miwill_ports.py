#!/usr/bin/env python3
"""Compare the MiWill, SLA and memory ports with both factory copies."""
import argparse
import csv
from pathlib import Path
from compare_module_elf import differences
from verify_kmi_crc import read_ko_modversions


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('audit', type=Path)
    parser.add_argument('out', type=Path)
    parser.add_argument('report', type=Path)
    args = parser.parse_args()
    stage = args.out / 'staging'
    batch = args.out / 'modules/batch14b'
    parts = {
        'vendor_boot': (args.audit / 'vendor_boot/ramdisk0/lib/modules', stage / 'vendor_boot_modules'),
        'vendor_dlkm_a': (args.audit / 'dlkm/vendor_dlkm_a/lib/modules', stage / 'vendor_dlkm/lib/modules'),
    }
    names = ('miwill.ko', 'miwill_mode_redudancy.ko', 'mi_unfairmem.ko', 'sla.ko')
    checks = 0
    with args.report.open('w', newline='') as stream:
        writer = csv.writer(stream, delimiter='\t')
        writer.writerow(['partition', 'module', 'stage', 'ELF', 'version_map'])
        for part, (stock, staged) in parts.items():
            for name in names + (('lpm-gov-MHSP.ko',) if part == 'vendor_dlkm_a' else ()):
                src = stock / name
                versions = read_ko_modversions(src)
                for label, base in [('build', batch), ('staged', staged)]:
                    dst = base / name
                    delta = differences(src, dst)
                    if delta or not versions or versions != read_ko_modversions(dst):
                        raise SystemExit(f'{part}: {dst} differs in {delta or "CRC map"}')
                    writer.writerow([part, name, label, 'MATCH', 'MATCH'])
                    checks += 1
            deps = {Path(key).name: [Path(item).name for item in value.split()]
                    for key, value in (line.split(':', 1) for line in
                                       (staged / 'modules.dep').read_text().splitlines())}
            if 'miwill.ko' not in deps['miwill_mode_redudancy.ko']:
                raise SystemExit(f'{part}: missing MiWill dependency')
    print(f'{checks} ELF and CRC comparisons passed, both MiWill dependencies OK')


if __name__ == '__main__':
    main()
