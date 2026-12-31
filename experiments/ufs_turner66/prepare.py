"""Combine the configured Android 6.6 UFS core with pinned MiCode additions."""
import hashlib
from pathlib import Path
import re
import shutil
import sys

here = Path(__file__).resolve().parent
root = here.parents[1]
common = root / 'aosp-gki/common/drivers'
ufs = common / 'ufs'
donor, work = map(Path, sys.argv[1:])
src = donor / 'mi_ufs/core/mi_ufshcd.c'
if hashlib.sha256(src.read_bytes()).hexdigest() != '211ab015f58abd512c79774b3cd1def5414eac411ca6c43970d0d5e078c9e4fe':
    sys.exit('Expected MiCode tanzanite-w-oss aca93549aa3b mi_ufshcd.c')
mi = src.read_text()
scsi = (common / 'scsi/scsi_lib.c').read_text()


def section(text, first, last):
    index = text.index(first)
    return text[index:text.index(last, index)]


def insert(text, anchor, replacement):
    if text.count(anchor) != 1:
        sys.exit(f'Unexpected upstream source near {anchor}')
    return text.replace(anchor, replacement)


for file in [*(ufs / 'core').glob('*.[ch]'), *(ufs / 'host').glob('ufshcd-pltfrm.[ch]')]:
    dest = work / file.parent.name / file.name
    dest.parent.mkdir(exist_ok=True)
    s = file.read_text()
    if file.name == 'ufshcd.c':
        # The platform module owns driver registration. Do not export GKI symbols twice.
        s = s[:s.index('static int __init ufshcd_core_init')] + mi[mi.index('void xm_scsi_register('):]
        s = s.replace('EXPORT_TRACEPOINT_SYMBOL_GPL(ufshcd_command);', '')
        s = s.replace('static int __ufshcd_query_descriptor(', 'int __ufshcd_query_descriptor(')
        cmd = section(scsi, 'int scsi_execute_cmd(', '\n}') + '\n}'
        extra = ('#include "mi_ufsctx.h"\n#include "miev/mievent.h"\n'
                 '#define DFX_ID_MEMORY_FAIL 910013002\n'
                 + cmd.replace('int scsi_execute_cmd(', 'int mi_scsi_execute_cmd(')
                 + '\nEXPORT_SYMBOL_GPL(mi_scsi_execute_cmd);\n\n'
                 + section(mi, 'static struct ufs_xiaomi_ctx ufs_xiaomi', 'void ufshcd_enable_irq('))
        anchor = 'static void ufshcd_async_scan(void *data, async_cookie_t cookie);'
        s = insert(s, anchor, extra + '\n' + anchor)
        functions = []
        for name in ('ufshcd_query_descriptor_retry_xm', 'ufshcd_read_desc_param_sel'):
            end = 'EXPORT_SYMBOL_GPL(' + name + ');'
            functions.append(section(mi, 'int ' + name + '(', end) + end)
        s = insert(s, 'EXPORT_SYMBOL_GPL(ufshcd_query_descriptor_retry);', '\n'.join(functions))
        s = insert(s, 'err = ufshcd_hba_init(hba);', 'xm_scsi_register(hba);\n\terr = ufshcd_hba_init(hba);')
        s = insert(s, 'ufs_bsg_remove(hba);', 'ufs_bsg_remove(hba);\n\txm_scsi_unregister();')
        s = insert(s, 'ufs_debugfs_hba_init(hba);', 'ufs_debugfs_hba_init(hba);\n\tufs_xiaomi.hba = hba;')
        s = insert(s, 'ret = ufshcd_add_lus(hba);\n\nout:',
                   'ret = ufshcd_add_lus(hba);\n\tcomplete(&ufs_xiaomi.ufslink_comp);\n\nout:')
    s = re.sub(r'^EXPORT_SYMBOL.*?\((?!get_ufs_xiaomi|ufshcd_query_descriptor_retry_xm|ufshcd_read_desc_param_sel|mi_scsi_execute_cmd).*?;\s*$', '', s, flags=re.M)
    s = s.replace('void __init ufs_debugfs_init(', 'void ufs_debugfs_init(')
    dest.write_text(s)

ctx = (root / 'drivers/misc/xiaomi/mi_memory/ufsctx.h').read_text()
(work / 'mi_ufs/core').mkdir(parents=True)
(work / 'mi_ufs/core/mi_ufsctx.h').write_text(ctx)
for file in (root / 'drivers/ufs').glob('*.[ch]'):
    shutil.copy(file, work)
shutil.copytree(root / 'drivers/ufs/vendor', work / 'vendor')

# Compare CLD without activating its sysfs or its device callbacks.
cld = Path('mi_ufs/feature/cld')
(work / cld).mkdir(parents=True)
for line in (here / 'cld.sha256').read_text().splitlines():
    digest, name = line.split()
    data = (donor / cld / name).read_bytes()
    if hashlib.sha256(data).hexdigest() != digest:
        sys.exit(f'Unexpected MiCode CLD source: {name}')
    s = data.decode().replace('"../../include/mi_ufshcd.h"', '<ufs/ufshcd.h>')
    s = s.replace('"../../core/mi_ufshcd-priv.h"', '"ufshcd-priv.h"')
    if name == 'ufscld.c':
        for arg in ('hba', 'cld->hba'):
            s = s.replace(f'ufshcd_rpm_put_noidle({arg})',
                          f'pm_runtime_put_noidle(&{arg}->ufs_device_wlun->sdev_gendev)')
        s = insert(s, 'cld->hba = hba;', 'if (!cld)\n\t\treturn;\n\tcld->hba = hba;')
        s = s.replace('kfree(cld);', 'kfree(cld);\n\tcld = NULL;')
        s = insert(s, 'ERR_MSG("CLD get cld ops fail.\\n");',
                   'ERR_MSG("CLD get cld ops fail.\\n");\n\t\tkfree(cld);\n\t\tcld = NULL;')
    elif name == 'hid.c':
        s += '\n' + (here / 'hid_size.inc').read_text()
    (work / cld / name).write_text(s)

core = work / 'core/ufshcd.c'
s = core.read_text()
for decl in ('void ufshcd_scsi_unblock_requests', 'void ufshcd_scsi_block_requests',
             'int ufshcd_wait_for_doorbell_clr'):
    s = insert(s, 'static ' + decl + '(', decl + '(')
core.write_text(s)
