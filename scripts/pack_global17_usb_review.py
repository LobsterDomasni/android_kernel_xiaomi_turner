"""Repack the device-tested ZPool image with only the reviewed MTU3 replacement."""
from pathlib import Path
import hashlib, os, re, shlex, subprocess as sp, sys
from cpio_patch_modules import parse_cpio, align4
from verify_kmi_crc import read_ko_exports, read_ko_modversions

base, w = (Path(arg).resolve() for arg in sys.argv[1:])
tools = Path(os.environ["TURNER_AOSP"])/"tools/mkbootimg"
def check(ok, msg):
    if not ok:
        raise ValueError(msg)
def sha(f):
    return hashlib.sha256(f.read_bytes()).hexdigest()
def run(*args, data=None):
    return sp.check_output(args, input=data)
def unpack(f, dest):
    return shlex.split(run(sys.executable, tools/'unpack_bootimg.py','--boot_img', f, '--out',dest,'--format=mkbootimg').decode())
check(sha(base)=='b424e22dcb3349bb056a222e1e35c3972c2b96d89fd2fd43d4e65c28597e8bdc','wrong baseline')
module=w/'mtu3.ko'
check(sha(module)=='0aff10118ea7892f27cbfdd9ae3d5664db5e571eeb89b6e930010a4cd9474eb1','unexpected build')
run('avbtool','verify_image','--image',base)
info=run('avbtool','info_image','--image',base).decode()
salt=re.search(r'Salt:\s+([0-9a-f]+)',info)[1]
prop=re.search(r"Prop: (com.android.build.vendor_boot.fingerprint) -> '([^']+)'",info)
orig=w/'original'
params=unpack(base,orig)
rd=orig/'vendor_ramdisk00'
raw=run('lz4','-dc',rd)
entries=parse_cpio(raw)
mods=w/'test_modules'
mods.mkdir(exist_ok=True)
i=0
changed=[]
for e in entries:
    j=align4(i+110+int(raw[i+94:i+102],16))
    end=align4(j+len(e['payload']))
    if e['name'].startswith('lib/modules/') and e['name'].endswith('.ko'):
        f=mods/Path(e['name']).name
        if f.name=='mtu3.ko':
            old=w/'baseline.ko'
            old.write_bytes(e['payload'])
            a,b=map(read_ko_modversions,(old,module))
            print('Import additions',b.keys()-a.keys(),'removed',a.keys()-b.keys())
            check(all(a[k]==b[k] for k in a.keys() & b.keys()),'CRC drift')
            check(read_ko_exports(old)==read_ko_exports(module),'exports changed')
            for field in ('depends','alias','license','firmware'):
                check(run('modinfo','-F',field,old)==run('modinfo','-F',field,module),field)
            print('Old/new vermagic',*[run('modinfo','-F','vermagic',k).decode().strip() for k in (old,module)])
            payload=module.read_bytes()
            e['payload']=payload
            out=raw[:i+54]+f'{len(payload):08x}'.encode()+raw[i+62:j]+payload+bytes(-len(payload)%4)+raw[end:]
            changed.append(f.name)
        f.write_bytes(e['payload'])
    i=end
check(changed==['mtu3.ko'] and len(list(mods.glob('*.ko')))==277,'inventory')
patch=w/'ramdisk.lz4'
patch.write_bytes(run('lz4','-l','-12','-c',data=out+bytes(-len(out)%512)))
args=params.copy()
args[args.index(str(rd))]=str(patch)
img=w/'vendor_boot.img'
run(sys.executable,tools/'mkbootimg.py',*args,'--vendor_boot',img)
run('avbtool','add_hash_footer','--image',img,'--partition_name','vendor_boot','--partition_size',str(base.stat().st_size),'--hash_algorithm','sha256','--salt',salt,'--prop',prop[1]+':'+prop[2])
run('avbtool','verify_image','--image',img)
dest=w/'verify'
check([a.replace(str(dest),str(orig)) for a in unpack(img,dest)]==params,'header')
for f in orig.iterdir():
    if f!=rd and f.is_file():
        check(f.read_bytes()==(dest/f.name).read_bytes(),f.name)
check(parse_cpio(run('lz4','-dc',dest/rd.name))==entries,'ramdisk')
check(img.stat().st_size==67108864,'size')
print('PASS: 1/277 replaced, headers, ramdisk, DTB, AVB verified',sha(img))
