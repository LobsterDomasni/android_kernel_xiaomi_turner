#!/usr/bin/env python3
"""Compare the four ports against Global17 before and after staging."""
import argparse
import csv
from pathlib import Path
from compare_module_elf import inspect, differences
from verify_kmi_crc import read_ko_modversions


def fields(path):
    return [s for s in inspect(path)['.modinfo'] if not s.startswith(b'srcversion=')]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('audit', type=Path)
    parser.add_argument('out', type=Path)
    parser.add_argument('report', type=Path)
    args = parser.parse_args()
    stage = args.out / 'staging'
    vd = stage / 'vendor_dlkm/lib/modules'
    provider, client = 'mtk-spmi-pmic-debug.ko', 'mtk_mbraink_v6991.ko'
    order = (vd / 'modules.load').read_text().splitlines()
    if not ((vd / provider).is_file() and order.count(provider) == order.count(client) == 1
            and order.index(provider) < order.index(client)):
        raise SystemExit('Incorrect SPMI load order')
    deps = dict(line.split(':', 1) for line in (vd / 'modules.dep').read_text().splitlines())
    prefix = '/vendor_dlkm/lib/modules/'
    if prefix + provider not in deps[prefix + client].split():
        raise SystemExit('Missing SPMI dependency')
    vb = args.audit / 'vendor_boot/ramdisk0/lib/modules'
    dl = args.audit / 'dlkm/vendor_dlkm_a/lib/modules'
    with args.report.open('w', newline='') as stream:
        writer = csv.writer(stream, delimiter='\t')
        writer.writerow(['partition', 'module', 'stage', 'different sections', 'CRC map'])
        for stock, staged, names in [
                (vb, stage / 'vendor_boot_modules', ['minet.ko']),
                (dl, vd, ['minet.ko', 'millet_oem_cgroup.ko', 'unionpower.ko', client])]:
            for name in names:
                src = stock / name
                versions = read_ko_modversions(src)
                for label, base in [('build', args.out / 'modules/batch14b'), ('staged', staged)]:
                    dst = base / name
                    delta = differences(src, dst)
                    if not versions or versions != read_ko_modversions(dst):
                        raise SystemExit(f'CRC mismatch in {dst}')
                    if delta and not (name in ('minet.ko', client) and
                                      delta == ['.modinfo'] and fields(src) == fields(dst)):
                        raise SystemExit(f'Unexpected differences in {dst}: {delta}')
                    writer.writerow([stock.parents[2 if stock == vb else 1].name,
                                     name, label, ','.join(delta) or 'none', 'MATCH'])
    print('SPMI order and dependency OK, 10/10 ELF checks passed')


if __name__ == '__main__':
    main()
