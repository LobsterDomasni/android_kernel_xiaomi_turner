"""Global17-only checks. Touch modules must always travel as a pair."""
from pathlib import Path
import subprocess
import sys
import tempfile
from verify_kmi_crc import read_ko_modversions
from verify_module_compat import read_exports_crc
from compare_module_elf import differences

stock = Path(sys.argv[1])
touch = 'xiaomi_touch_turner'
nvt = 'nt36536e_touch_turner'
edge = 'add_common_data_to_buf'
sched = 'mi_schedule'
sched_delta = {'mi_runqueues', 'get_mi_task_struct', 'get_mi_task_struct_unsafe'}


def kcfi(path):
    result = {}
    for line in subprocess.check_output(['readelf', '-Ws', str(path)], text=True).splitlines():
        fields = line.split()
        if len(fields) == 8 and fields[-1].startswith('__kcfi_typeid_') and fields[6] != 'UND':
            result[fields[7]] = int(fields[1], 16)
    return result


def exports(path):
    return read_exports_crc(path)[1]


def changed(a, b):
    if a.keys() != b.keys():
        raise ValueError(f'names differ: {a.keys() ^ b.keys()}')
    return {k for k in a if b[k] != a[k]}


expected = {
    'lb': ({'remove_proc_subtree'}, set()),
    touch: ({'__msecs_to_jiffies', '__pskb_pull_tail', 'destroy_workqueue',
             'power_supply_put', 'schedule_timeout', 'scnprintf'},
            {'__warn_printk', 'kfree_skb_reason', 'msleep',
             'refcount_warn_saturate', 'synchronize_rcu'}),
    nvt: ({'debugfs_remove', 'memdup_user', 'simple_read_from_buffer',
           'strcspn', 'strlen'}, set()),
}
for name in ['lb', touch, nvt, sched]:
    if name == sched and not Path('mi_schedule/mi_sched').is_dir():
        continue
    path = Path(name if name != sched else 'mi_schedule/mi_sched') / (name + '.ko')
    ref = stock / path.name
    if kcfi(ref) != kcfi(path):
        raise ValueError(f'KCFI type symbols differ: {name}')
    imports = read_ko_modversions(path)
    provided = exports(path)
    old = read_ko_modversions(ref)
    delta = (imports.keys() - old.keys(), old.keys() - imports.keys())
    if delta != expected.get(name, (set(), set())):
        raise ValueError(f'{name} unexpected imports (+/-): {delta}')
    di = {k for k in old.keys() & imports.keys() if old[k] != imports[k]}
    de = changed(exports(ref), provided)
    print(name, len(imports), 'imports', len(provided), 'exports',
          'import CRC delta', sorted(di), 'export CRC delta', sorted(de))
    if di != ({edge} if name == nvt else set()):
        raise ValueError(name)
    if de != {touch: {edge}, sched: sched_delta}.get(name, set()):
        raise ValueError(name)
    if name == touch:
        pair_crc = provided[edge]
    if name == nvt and imports[edge] != pair_crc:
        raise ValueError('incompatible touch pair')
    if name == sched and differences(ref, path) != ['__kcrctab_gpl']:
        raise ValueError('unexpected scheduler ELF change')


def callbacks(path):
    # The eight callbacks are leaf functions without relocations.
    with tempfile.TemporaryDirectory() as work:
        out = Path(work)
        subprocess.run(['llvm-objcopy', '--dump-section', '.text=' + str(out/'code'),
                        str(path), str(out/'copy')], check=True)
        text = (out/'code').read_bytes()
    syms = subprocess.check_output(['llvm-nm', '-S', str(path)], text=True)
    table = {}
    for line in syms.splitlines():
        fields = line.split()
        if len(fields) == 4 and fields[2] == 't':
            start, size = (int(x, 16) for x in fields[:2])
            table[fields[3]] = text[start-4:start+size]
    return table


part = callbacks(Path('matt/cc.o'))
original = callbacks(stock/'matt.ko')
for name, code in part.items():
    if len(code) < 8 or original.get(name) != code:
        raise ValueError(f'MATT code/KCFI differs: {name}')
if len(part) != 8:
    raise ValueError('expected eight MATT callbacks')
print('MATT object only, matching code + KCFI:', ', '.join(sorted(part)))
