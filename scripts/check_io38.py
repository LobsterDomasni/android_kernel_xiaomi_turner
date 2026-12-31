"""Turner Global17 IO batch verification before and after stripping."""
from pathlib import Path
import csv
import subprocess
import sys
from compare_module_elf import differences
from verify_module_compat import read_exports_crc
from verify_kmi_crc import read_ko_modversions

audit, out, report = map(Path, sys.argv[1:])
classifier = Path(__file__).resolve().parents[1] / 'experiments/mpbe_turner/check_classifier.py'
stock = audit / 'vendor_boot/ramdisk0/lib/modules'
with report.open('w') as stream:
    writer = csv.writer(stream, delimiter='\t')
    writer.writerow(['module', 'stage', 'stock_imports', 'exports', 'additional_imports', 'ELF_differences'])
    for name, count, exports in [('mpbe.ko', 88, 12), ('dynamic_readahead.ko', 16, 0)]:
        ref = stock / name
        expected = read_ko_modversions(ref)
        provided = read_exports_crc(ref)[1]
        if len(expected) != count or len(provided) != exports:
            sys.exit(f'{name}: unexpected stock profile')
        extra = {'destroy_workqueue', 'tracepoint_srcu', 'synchronize_srcu'} if exports else set()
        for label, directory in [('raw', 'modules/batch14b'), ('stripped', 'staging/vendor_boot_modules')]:
            path = out / directory / name
            actual = read_ko_modversions(path)
            if actual.keys() - expected.keys() != extra or not expected.items() <= actual.items():
                sys.exit(f'{label} {name}: import mismatch')
            if provided != read_exports_crc(path)[1]:
                sys.exit(f'{label} {name}: export mismatch')
            if exports:
                subprocess.run([sys.executable, classifier, ref, path], check=True)
            diff = differences(ref, path)
            if not exports and {'.modinfo', '__param', '.rela__param'} & set(diff):
                sys.exit(f'{label} {name}: parameter mismatch')
            writer.writerow([name, label, count, exports, ','.join(sorted(extra)), ','.join(diff)])
        print(f'{name}: {count} original imports, {exports} exports verified twice')
