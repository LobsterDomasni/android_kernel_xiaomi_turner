"""Global17 compatibility checks for the four additions since IO38."""
import csv
from pathlib import Path
import re
import subprocess
import sys
from compare_module_elf import differences
from verify_kmi_crc import read_ko_modversions
from verify_module_compat import read_exports_crc

audit, out, report = map(Path, sys.argv[1:])
vb = audit / 'vendor_boot/ramdisk0/lib/modules'
vd = audit / 'dlkm/vendor_dlkm_a/lib/modules'
boot = out / 'staging/vendor_boot_modules'
dlkm = out / 'staging/vendor_dlkm/lib/modules'
wq = 'mi_wq_dynamic_priority'
extra = {'__rcu_read_lock', '__rcu_read_unlock', 'kfree', 'kmalloc_caches',
         'kmalloc_trace', 'register_module_notifier', 'strcmp', 'unregister_module_notifier'}
tests = [('binder_prio', vd, dlkm, 36, True), ('mtk_disp_sec', vd, dlkm, 33, True),
         ('mi_scene_swappiness', vb, boot, 29, False), ('mi_scene_swappiness', vd, dlkm, 29, False),
         (wq, vb, boot, 38, False)]
with report.open('w') as stream:
    writer = csv.writer(stream, delimiter='\t')
    writer.writerow(['module', 'partition', 'stage', 'stock_imports', 'extra_imports', 'elf_differences'])
    for name, stock, stage, count, exact in tests:
        ko = name + '.ko'
        ref = stock / ko
        batch = 'batch8' if name == 'mtk_disp_sec' else 'batch14b'
        base = read_ko_modversions(ref)
        for label, path in [('built', out / 'modules' / batch / ko), ('stripped', stage / ko)]:
            actual = read_ko_modversions(path)
            added = actual.keys() - base.keys()
            if len(base) != count or not base.items() <= actual.items() or added != (extra if name == wq else set()):
                sys.exit(f'{ko} {label}: unexpected imports')
            if read_exports_crc(ref)[1] != read_exports_crc(path)[1]:
                sys.exit(f'{ko} {label}: export mismatch')
            diff = differences(ref, path)
            if exact and diff:
                sys.exit(f'{ko} {label}: ELF differences {diff}')
            writer.writerow([ko, 'VB' if stock == vb else 'VD', label, count, ','.join(sorted(added)), ','.join(diff)])
        print(ko, count, 'stock imports verified twice', 'ELF matches' if exact else 'adapted')

provider = dlkm / 'metis.ko'
versions = read_exports_crc(provider)[1]
source = Path(__file__).resolve().parents[1] / 'drivers/misc/xiaomi' / wq / (wq + '.c')
callbacks = re.findall(r'metis_export\(mod, "(\w+)", (0x[0-9a-f]+)\)', source.read_text())
if len(set(callbacks)) != 4:
    sys.exit('Incomplete callback list')
dump = subprocess.check_output(['llvm-objdump', '-d', provider], text=True)
for name, crc in callbacks:
    if versions.get(name) != int(crc, 16) or not re.search(
            r'\.word\s+0x26f27c13\s+[0-9a-f]+ <' + name + '>:', dump):
        sys.exit(f'Metis callback mismatch: {name}')
order = (dlkm / 'modules.load').read_text().splitlines()
if order.index('metis.ko') >= order.index('binder_prio.ko'):
    sys.exit('Metis must load before binder_prio')
print('Metis: four callback versions and KCFI types verified, Binder order OK')
