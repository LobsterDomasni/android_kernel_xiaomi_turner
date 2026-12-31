"""Verify both instances of perf_helper and the early crash mailbox."""
import csv
from pathlib import Path
import sys
from compare_module_elf import differences
from verify_kmi_crc import read_ko_modversions
from verify_module_compat import read_exports_crc

audit, out, report = map(Path, sys.argv[1:])
boot = 'vendor_boot/ramdisk0/lib/modules', 'vendor_boot_modules'
disk = 'dlkm/vendor_dlkm_a/lib/modules', 'vendor_dlkm/lib/modules'
perf = {'__put_task_struct', 'cgroup_rm_cftypes', 'nr_cpu_ids', 'refcount_warn_saturate',
        'strscpy', 'synchronize_rcu', 'synchronize_srcu', 'tracepoint_probe_unregister', 'tracepoint_srcu'}
crash = {'__stack_chk_fail', '_raw_spin_lock', '_raw_spin_unlock', 'memcpy'}
with report.open('w') as stream:
    writer = csv.writer(stream, delimiter='\t')
    writer.writerow(['module', 'partition', 'stage', 'stock_imports', 'extra_imports', 'elf_differences'])
    for name, count, extra, partitions in [('perf_helper.ko', 70, perf, (boot, disk)),
                                            ('crash_module.ko', 10, crash, (boot,))]:
        for src, dest in partitions:
            ref = audit / src / name
            expected = read_ko_modversions(ref)
            raw = out / 'modules/batch14b' / name
            for label, path in [('built', raw), ('stripped', out / 'staging' / dest / name)]:
                actual = read_ko_modversions(path)
                if len(expected) != count or not expected.items() <= actual.items():
                    sys.exit(f'{name} {label}: stock imports differ')
                if actual.keys() - expected.keys() != extra:
                    sys.exit(f'{name} {label}: unexpected dependencies')
                if read_exports_crc(path)[1] != read_exports_crc(ref)[1]:
                    sys.exit(f'{name} {label}: export mismatch')
                if label == 'stripped' and differences(raw, path):
                    sys.exit(f'{name}: loaded sections changed during strip')
                writer.writerow([name, dest, label, count, ','.join(sorted(extra)),
                                 ','.join(differences(ref, path))])
            print(name, dest, count, 'stock imports verified twice,', len(extra), 'additional')
