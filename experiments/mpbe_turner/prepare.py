"""Generate a private BlockTag copy for offline MPBE comparison."""
from pathlib import Path
import hashlib
import sys

root = Path(__file__).resolve().parents[2]
target = Path(sys.argv[1])
base = root / 'drivers/misc/mediatek'
files = {p.name: p for p in (base / 'blocktag').iterdir() if p.suffix in ('.h', '.c')}
files['mtk_blocktag.h'] = base / 'include/mt-plat/mtk_blocktag.h'
files['mpbe-host.c'] = root / 'drivers/ufs/ufs-mediatek-btag.c'
manifest = Path(__file__).with_name('sources.sha256')
for line in manifest.read_text().splitlines():
    digest, name = line.split()
    data = files[name].read_bytes()
    if hashlib.sha256(data).hexdigest() != digest:
        sys.exit(f'{name} has changed, review MPBE adaptations')
    s = data.decode()
    if name != 'mpbe-host.c':
        for old, new in [('mtk_btag', 'mpbe'), ('MTK_BTAG', 'MPBE'),
                         ('BTAG_STORAGE_', 'MPBE_STORAGE_'), ('struct mtk_blocktag', 'struct mpbe'),
                         ('trace_blocktag_', 'trace_mpbe_'), ('TRACE_EVENT(blocktag_', 'TRACE_EVENT(mpbe_'),
                         ('TRACE_SYSTEM blocktag', 'TRACE_SYSTEM mpbe')]:
            s = s.replace(old, new)
    (target / name).write_text(s)
