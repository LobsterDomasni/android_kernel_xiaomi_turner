#!/usr/bin/env python3
"""Check the Turner Android 17 allocator excluding one unreferenced stock export."""
from pathlib import Path
import argparse
from hashlib import sha256
from compare_module_elf import inspect
from verify_kmi_crc import read_ko_exports, read_ko_modversions

MISSING = 'zs_huge_class_size_extent'
START, END = 0x54c, 0x564  # KCFI word and five instructions in this stock image
REFERENCES = {
    '7ea811a967b7a54d2a7c6cdbb9549939d6691434334b78b84151f20be35cfc7b',  # XAOMIXM
    '7ab6fed7dcab3644404b04da9447e19e6c26898567e8b10bdbb844873874fffa',  # XAOCNXM
}


def require(ok, label):
    if not ok:
        raise ValueError(f'zsmalloc: {label}')


def relative(offset):
    require(not START <= offset < END, 'reference into omitted code')
    return offset if offset < START else offset - (END - START)


def relocations(section, records):
    result = []
    for off, kind, add, dest, addr, size, bind, other, name in records:
        if section == '.rela.text':
            if START <= off < END:
                continue
            off = relative(off)
        if dest == '.text':
            if name:
                addr = relative(addr)
            else:
                add = relative(add)
        result.append((off, kind, add, dest, addr, size, bind, other, name))
    return result


def verify(stock, built):
    require(sha256(stock.read_bytes()).hexdigest() in REFERENCES, 'wrong reference')
    a, b = inspect(stock), inspect(built)
    require(a.keys() == b.keys(), 'section inventory')
    names, crcs = read_ko_exports(stock)
    other, values = read_ko_exports(built)
    require(names - {MISSING} == other and MISSING in names, 'export set')
    require({k: v for k, v in crcs.items() if k != MISSING} == values, 'export CRCs')
    require(read_ko_modversions(stock) == read_ko_modversions(built), 'imports')
    code = a['.text'][-1]
    require(code[:START] + code[END:] == b['.text'][-1], 'shared machine code')
    # Linker metadata and unwind tables change when an exported function is absent.
    skip = {'.init.eh_frame', '.rela.eh_frame', '__kcrctab_gpl', '__ksymtab_gpl',
            '__ksymtab_strings', '.rela___ksymtab_gpl+zs_lookup_class_index', '.text'}
    for key in a:
        if a[key] == b[key] or key in skip:
            continue
        if key.startswith('.rela'):
            require(a[key][0] == b[key][0] and
                    relocations(key, a[key][1]) == b[key][1], key)
        elif key == '.rodata.str':
            require(b[key][-1].endswith(b'/zsmalloc.c\0') and
                    b[key][-1].count(b'\0') == 1, 'source filename')
        elif key == '__bug_table':
            # 12-byte bug_entry, bytes 8 and 9 encode source line numbers.
            require(a[key][:-1] == b[key][:-1] and
                    all(x == y for i, (x, y) in enumerate(zip(a[key][-1], b[key][-1]))
                        if i % 12 not in (8, 9)), key)
        else:
            raise ValueError(f'zsmalloc: unexpected difference in {key}')


if __name__ == '__main__':
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument('stock', type=Path)
    cli.add_argument('built', type=Path)
    args = cli.parse_args()
    verify(args.stock, args.built)
    print('Shared .text, operational relocations and CRCs match. Omitted:', MISSING)
