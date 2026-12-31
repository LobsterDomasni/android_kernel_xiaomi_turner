"""Offline Global17 candidate staging. Never writes images or accesses a device."""
import argparse
import hashlib
from pathlib import Path
import shutil
import subprocess as sp
import tempfile
import re

parts = {'vb':'vendor_boot/ramdisk0/lib/modules', 'vd':'dlkm/vendor_dlkm_a/lib/modules'}
prefix = {'vb':'/lib/modules/', 'vd':'/vendor_dlkm/lib/modules/'}
scripts = Path(__file__).resolve().parents[2] / 'scripts'

def digest(f):
    return hashlib.sha256(f.read_bytes()).hexdigest()

def btf(f):
    return f.exists() and bool(re.search(r'\s\.BTF\s', sp.check_output(['readelf','-SW',f],text=True)))

def metadata(folder, stock, part, release):
    for load in stock.glob('modules.load*'):
        for line in load.read_text().splitlines():
            if line.strip() and not (folder/line.strip()).is_file():
                raise ValueError(f'{load}: missing {line}')
        shutil.copyfile(load, folder/load.name)
    with tempfile.TemporaryDirectory(dir=folder.parent) as tmp:
        modules = Path(tmp)/'lib/modules'/release
        modules.mkdir(parents=True)
        for f in folder.glob('*.ko'):
            (modules/f.name).hardlink_to(f)
        for name in ['modules.order','modules.builtin','modules.builtin.modinfo']:
            (modules/name).touch()
        sp.run(['depmod','-b',tmp,'-a',release],check=True)
        for name in ['modules.alias','modules.softdep']:
            shutil.copyfile(modules/name,folder/name)
        lines = []
        seen = set()
        for row in (modules/'modules.dep').read_text().splitlines():
            name, deps = row.split(':',1)
            seen.add(name)
            lines.append(prefix[part]+name+':'+''.join(' '+prefix[part]+v for v in deps.split()))
        if seen != {f.name for f in folder.glob('*.ko')}:
            raise ValueError(f'{part}: incomplete modules.dep')
        (folder/'modules.dep').write_text('\n'.join(lines)+'\n')

def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ['base','audit','dist','out']:
        parser.add_argument(name, type=Path)
    parser.add_argument('replacement', type=Path, nargs='+')
    args=parser.parse_args()
    new = {m.name:m for m in args.replacement}
    if len(new)!=len(args.replacement):
        parser.error('duplicate input')
    pair = {'nt36536e_touch_turner.ko','xiaomi_touch_turner.ko'}
    if pair.intersection(new) and not pair.issubset(new):
        parser.error('replace both touch modules together')
    stock = {p:args.audit/d for p,d in parts.items()}
    new['zram.ko']=stock['vb']/'zram.ko'
    args.out.mkdir(exist_ok=False)
    touched=set()
    manifest=[]
    release=None
    for part in parts:
        dst=args.out/part
        dst.mkdir()
        sources = sorted((args.base/part).glob('*.ko'))
        missing = {x.name for x in stock[part].glob('*.ko')} - {x.name for x in sources}
        if missing or not sources:
            raise ValueError(f'{part} missing {missing}')
        for f in sources:
            src=new.get(f.name,f)
            ref=stock[part]/f.name
            out=dst/f.name
            if f.name in new:
                print(part,f.name,flush=True)
                touched.add(f.name)
            keep=btf(ref)
            if src == ref or (src==f and keep==btf(f)):
                shutil.copyfile(src,out)
            else:
                flags=[] if keep else ['--remove-section=.BTF','--remove-section=.BTF.ext']
                if src.read_bytes().endswith(b'~Module signature appended~\n'):
                    raise ValueError(f'Cannot strip signed module {src}')
                sp.run(['llvm-strip','--strip-debug',*flags,'-o',out,src],check=True)
            if btf(out)!=keep:
                raise ValueError(f'{out}: BTF differs from Global17')
            # CONFIG_MODVERSIONS checks encoded ABI and the vermagic suffix.
            vm = re.search(rb'vermagic=([^\0]+)',out.read_bytes())[1].decode().strip()
            tag, suffix = vm.split(' ',1)
            if not tag.startswith('6.6.118-') or suffix != 'SMP preempt mod_unload modversions aarch64':
                raise ValueError(f'{out}: incompatible vermagic {vm}')
            if release is None:
                release=tag
            manifest.append(f'{digest(out)}  {part}/{out.name}')
        metadata(dst, stock[part], part, release)
    if touched != set(new):
        raise ValueError(f'unused candidates: {set(new)-touched}')
    print(f'{len(manifest)} entries, {len(touched)} distinct overrides including stock ZRAM',flush=True)
    sp.run(['python3',scripts/'check_zram_pair.py',stock['vb'],args.out/'vb'],check=True)
    sp.run(['python3',scripts/'check_module_set.py',args.dist/'vmlinux.symvers',args.out/'vb',args.out/'vd',args.audit/'dlkm/system_dlkm_a/lib/modules'],check=True)
    (args.out/'manifest.sha256').write_text('\n'.join(manifest)+'\n')

if __name__ == '__main__':
    main()
