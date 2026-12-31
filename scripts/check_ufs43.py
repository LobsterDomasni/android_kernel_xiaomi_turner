#!/usr/bin/env python3
"""Check the Turner UFS tracepoint provider against the active storage driver."""
import csv
import sys
from pathlib import Path
from compare_module_elf import differences
from verify_module_compat import read_exports_crc
from verify_kmi_crc import read_ko_modversions

audit, out, report = map(Path, sys.argv[1:])
stock = audit / 'vendor_boot/ramdisk0/lib/modules'
stage = out / 'staging/vendor_boot_modules'
name = 'ufs-mediatek-dbg.ko'
client = 'ufs-mediatek-mod-ise.ko'
expected = read_exports_crc(stock / name)[1]
imports = read_ko_modversions(stock / name)
needed = read_ko_modversions(stage / client)
hooks = {prefix + op for prefix in ('__ufs_mtk_dbg_tp_', 'vh_for_xiaomi_ufs_tracepoint_')
         for op in ('register', 'unregister')}
used = expected.keys() & needed.keys()
if not hooks <= used or not imports or any(expected[k] != needed[k] for k in used):
    sys.exit('UFS client and debug provider disagree on tracepoints or versions')
deps = (stage / 'modules.dep').read_text().splitlines()
if not any(Path(line.partition(':')[0]).name == client and
           name in {Path(x).name for x in line.partition(':')[2].split()} for line in deps):
    sys.exit('Missing dependency from UFS client to debug provider')
for ko in (out / 'modules/batch14b' / name, stage / name):
    diff = differences(stock / name, ko)
    if diff or read_exports_crc(ko)[1] != expected or read_ko_modversions(ko) != imports:
        sys.exit(f'{ko}: UFS debug provider mismatch {diff}')
with report.open('w') as stream:
    writer = csv.writer(stream, delimiter='\t')
    writer.writerow(['export', 'reference', 'built', 'staged', 'client'])
    for k in sorted(expected):
        writer.writerow([k, hex(expected[k]), 'match', 'match', hex(needed[k]) if k in used else '-'])
print(f'UFS debug: {len(expected)} exports, {len(imports)} imports, {len(used)} used by UFS, ELF matches twice')
