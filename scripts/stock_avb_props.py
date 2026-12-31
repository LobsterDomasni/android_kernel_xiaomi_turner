"""Read the selected Turner's partition properties before touching staging."""
import re
import subprocess
import sys


def properties(img, part, names):
    info = subprocess.check_output(['avbtool', 'info_image', '--image', img], text=True)
    if not re.search(r'^\s*Partition Name:\s*' + part + r'\s*$', info, re.M):
        raise SystemExit(f'{img}: expected {part}')
    result = []
    for name in names:
        key = f'com.android.build.{part}.{name}'
        values = re.findall(r"^\s*Prop: " + re.escape(key) + r" -> '([^'\r\n]+)'\s*$", info, re.M)
        if len(values) != 1:
            raise SystemExit(f'{img}: expected one {key}')
        result.append(key + ':' + values[0])
    return result


if __name__ == '__main__':
    boot, vb, vd = sys.argv[1:]
    props = (properties(boot, 'boot', ['fingerprint', 'os_version', 'security_patch'])
             + properties(vb, 'vendor_boot', ['fingerprint'])
             + properties(vd, 'vendor_dlkm', ['fingerprint', 'os_version']))
    if len({props[i].split(':', 1)[1] for i in (0, 3, 4)}) != 1:
        raise SystemExit('Mixed Turner stock fingerprints. Check selected images.')
    print(*props, sep='\n')
