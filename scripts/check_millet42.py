#!/usr/bin/env python3
"""Compare the safe Millet build and a temporary offline reference to Global17."""
import csv
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
from compare_module_elf import differences
from verify_module_compat import read_exports_crc
from verify_kmi_crc import read_ko_modversions

audit, out, report = map(lambda arg: Path(arg).resolve(), sys.argv[1:])
src = Path(__file__).resolve().parents[1] / 'drivers/mihw/millet'
name = 'millet_core.ko'
stock = audit / 'dlkm/vendor_dlkm_a/lib/modules' / name
stage = out / 'staging/vendor_dlkm/lib/modules'
built = out / 'modules/batch14b' / name
versions = read_ko_modversions(stock)
exports = read_exports_crc(stock)[1]
rows = []
with tempfile.TemporaryDirectory() as work:
    tmp = Path(work)
    shutil.copy(src / 'millet.h', tmp)
    shutil.copytree(src / 'uapi', tmp / 'uapi')
    s = (src / 'millet_core.c').read_text()
    # Reference only, never staged. Compare the firmware's two early returns.
    start = s.index('if (!data || !sk || (unsigned int)data->owner')
    end = s.index('if (!MSG_VALID(data->msg_type))', start)
    s = s[:start] + s[end:].replace('if (!MSG_VALID(', 'if (!data || !MSG_VALID(', 1)
    start = s.index('if (!atomic_read(&sk->mod[monitor].has_init))')
    end = s.index('payload->monitor = monitor;', start)
    region = s[start:end]
    if region.count('kfree_skb(skb);') != 2:
        sys.exit('Millet cleanup changed, review before comparison')
    s = s[:start] + region.replace('kfree_skb(skb);', '') + s[end:]
    (tmp / 'millet_core.c').write_text(s)
    (tmp / 'Kbuild').write_text('obj-m += millet_core.o\n')
    subprocess.run(['make', '-s', '-C', out / 'kbuild_prep', f'M={tmp}',
                    'ARCH=arm64', 'LLVM=1', 'LLVM_IAS=1', 'modules'], check=True)
    for label, ko in [('reference', tmp / name), ('raw', built), ('staged', stage / name)]:
        diff = differences(stock, ko)
        if label == 'reference' and diff:
            sys.exit(f'Millet reference changed: {diff}')
        if label != 'reference' and not diff:
            sys.exit('Expected safe send path in production')
        if read_ko_modversions(ko) != versions or read_exports_crc(ko)[1] != exports:
            sys.exit(f'Millet {label} symbol mismatch')
        rows.append([label, len(versions), len(exports), ','.join(diff) or 'match'])
if differences(built, stage / name):
    sys.exit('Millet changed during strip')
with report.open('w') as stream:
    writer = csv.writer(stream, delimiter='\t')
    writer.writerow(['build', 'imports', 'exports', 'ELF differences vs Global17'])
    writer.writerows(rows)
print(f'Millet: reference matches, safe versions agree on {len(versions)} imports and {len(exports)} exports')
