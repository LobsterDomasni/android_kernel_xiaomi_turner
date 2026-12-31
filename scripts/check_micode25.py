#!/usr/bin/env python3
"""Compare the seven Xiaomi ports with locally extracted Global17 originals."""
import argparse
import csv
from pathlib import Path
from compare_module_elf import differences
from verify_kmi_crc import read_ko_modversions

MODULES = {
    'vendor_boot': ('hwid', 'miwill_mode_redudancy'),
    'vendor_dlkm_a': ('hardwareinfo', 'miwill_mode_redudancy', 'millet_binder',
                      'millet_hs', 'millet_pkg', 'millet_sig'),
}
EXIT_DELTA = {'.init.eh_frame', '.exit.text', '.rela.exit.data', '.rela.exit.text',
              '.rela.gnu.linkonce.this_module', '__versions'}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('audit', type=Path)
    parser.add_argument('built', type=Path)
    parser.add_argument('report', type=Path)
    args = parser.parse_args()
    errors = 0
    with args.report.open('w', newline='') as stream:
        writer = csv.writer(stream, delimiter='\t')
        writer.writerow(['partition', 'module', 'ELF', 'version_map', 'sections'])
        for partition, modules in MODULES.items():
            for module in modules:
                name = module + '.ko'
                stock = args.audit / partition / 'lib/modules' / name
                candidate = args.built / name
                diff = differences(stock, candidate)
                versions = read_ko_modversions(stock)
                crc_ok = bool(versions) and versions == read_ko_modversions(candidate)
                result = 'DIFFERENT' if diff else 'MATCH'
                if not crc_ok or (diff and not (module == 'hardwareinfo' and
                                                set(diff) == EXIT_DELTA)):
                    errors += 1
                writer.writerow([partition, name, result, 'MATCH' if crc_ok else 'FAIL',
                                 ','.join(diff)])
                print(partition, name, result)
    if errors:
        raise SystemExit(f'Unexpected differences in {errors} comparisons')


if __name__ == '__main__':
    main()
