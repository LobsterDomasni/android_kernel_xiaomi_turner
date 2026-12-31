#!/usr/bin/env python3
"""Check ZRAM allocator imports against both allocators. No claims about writeback support."""
import argparse
from pathlib import Path
from check_live_symbols import Inventory
from verify_kmi_crc import read_ko_imports


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('stock', type=Path)
    parser.add_argument('built', type=Path)
    parser.add_argument('--require-stock-client', action=argparse.BooleanOptionalAction, default=True,
                        help='require stock zram to work with the new allocator (default)')
    args = parser.parse_args()
    stock, built = Inventory(args.stock), Inventory(args.built)
    failed = False
    for user in (stock, built):
        required = {n for n in read_ko_imports(user.files['zram']) if n.startswith('zs_')}
        if not required or not required.intersection({'zs_malloc', 'zs_malloc_mi'}):
            raise ValueError('Missing allocator imports')
        versions = user.imports('zram')
        for provider in (stock, built):
            offered = provider.exports('zsmalloc')
            bad = sorted(n for n in required if n not in versions or versions[n] != offered.get(n))
            print('stock' if user is stock else 'built', 'zram ->',
                  'stock' if provider is stock else 'built', 'zsmalloc',
                  f'{len(required)-len(bad)}/{len(required)}', ','.join(bad))
            if bad and (args.require_stock_client or user is built or provider is stock):
                failed = True
    return int(failed)


if __name__ == '__main__':
    raise SystemExit(main())
