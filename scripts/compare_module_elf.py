#!/usr/bin/env python3
"""Compare AArch64 ET_REL loadable sections and relocation targets for Global test builds."""
from pathlib import Path
import argparse
import struct
import csv


def cstr(table, off):
    end = table.index(b'\0', off)
    return table[off:end]


def inspect(path):
    data = path.read_bytes()
    if data[:6] != b'\x7fELF\x02\x01' or struct.unpack_from('<HH', data, 16) != (1, 183):
        raise ValueError(f'not an ELF64 little-endian AArch64 module: {path}')
    start = struct.unpack_from('<Q', data, 40)[0]
    stride, count, names = struct.unpack_from('<HHH', data, 58)
    if stride != 64 or not count:
        raise ValueError('unsupported ELF section header')
    sections = [struct.unpack_from('<IIQQQQIIQQ', data, start + i * stride) for i in range(count)]

    def payload(s):
        return b'' if s[1] == 8 else data[s[4]:s[4]+s[5]]

    names = payload(sections[names])
    labels = [cstr(names, s[0]).decode() for s in sections]
    values = {}
    for i, s in enumerate(sections):
        label = labels[i]
        if s[1] in (4, 9) and sections[s[7]][2] & 2:
            if s[1] != 4 or s[9] != 24:
                raise ValueError('unsupported relocation')
            syms = sections[s[6]]
            strings = payload(sections[syms[6]])
            records = []
            for off, info, addend in struct.iter_unpack('<QQq', payload(s)):
                name, kind, other, idx, addr, size = struct.unpack_from(
                    '<IBBHQQ', data, syms[4]+(info >> 32)*syms[9])
                target = labels[idx] if 0 < idx < count else idx
                records.append((off, info & 0xffffffff, addend, target, addr, size,
                                kind, other, cstr(strings, name)))
            value = (labels[s[7]], records)
        elif s[2] & 2 and label != '.note.gnu.build-id':
            if label == '.modinfo':
                # Only the release token may vary when full symbol versions are present.
                fields = []
                for item in payload(s).split(b'\0'):
                    if item.startswith(b'vermagic=') and '__versions' in labels:
                        item = b'vermagic=' + item.partition(b' ')[2]
                    if item:
                        fields.append(item)
                value = sorted(fields)
            else:
                value = (s[1], s[2], s[5], s[8], s[9], payload(s))
        else:
            continue
        if label in values:
            raise ValueError(f'duplicate section {label}')
        values[label] = value
    if not {'.text', '__versions', '.modinfo', '.gnu.linkonce.this_module'} <= values.keys():
        raise ValueError(f'missing required sections: {path}')
    return values


def differences(stock, built):
    a, b = inspect(stock), inspect(built)
    return sorted(k for k in a.keys() | b.keys() if a.get(k) != b.get(k))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ('stock', 'built', 'report'):
        parser.add_argument(name, type=Path)
    args = parser.parse_args()
    matches = total = 0
    with args.report.open('w', newline='') as fp:
        out = csv.writer(fp, delimiter='\t')
        out.writerow(['module', 'result', 'different sections'])
        for stock in sorted(args.stock.glob('*.ko')):
            built = args.built/stock.name
            if not built.is_file():
                out.writerow([stock.name, 'stock', ''])
                continue
            total += 1
            try:
                delta = differences(stock, built)
            except ValueError as exc:
                out.writerow([stock.name, "unsupported", str(exc)])
                continue
            matches += not delta
            out.writerow([stock.name, 'different' if delta else 'match', ','.join(delta)])
    if not total:
        raise SystemExit('No modules compared')
    print(f'{matches}/{total} module pairs match under the documented comparison')


if __name__ == '__main__':
    main()
