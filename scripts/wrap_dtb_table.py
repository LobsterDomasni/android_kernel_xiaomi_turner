#!/usr/bin/env python3
"""Wrap a single DTB/DTBO into the 64-byte 0xd7b7ab1e DTBO-style table header
used by vendor_boot.img (dtb blob) and dtbo.img on Redmi K Pad (turner, MT6991)."""
import struct, sys

def wrap(src_path, dst_path, page_size=2048, dt_id=0, dt_rev=0):
    blob = open(src_path, "rb").read()
    assert blob[:4] == b"\xd0\x0d\xfe\xed", f"{src_path} is not a valid FDT/DTB"
    hdr_sz = 32
    ent_sz = 32
    ent_cnt = 1
    ent_off = 32
    data_off = hdr_sz + ent_sz
    total_sz = data_off + len(blob)
    hdr = struct.pack(">8I", 0xd7b7ab1e, total_sz, hdr_sz, ent_sz, ent_cnt, ent_off, page_size, 0)
    ent = struct.pack(">8I", len(blob), data_off, dt_id, dt_rev, 0, 0, 0, 0)
    with open(dst_path, "wb") as f:
        f.write(hdr + ent + blob)
    print(f"Wrapped {src_path} ({len(blob)} B) -> {dst_path} ({total_sz} B, page_size={page_size})")

if __name__ == "__main__":
    if len(sys.argv) < 3:
        sys.exit("Usage: wrap_dtb_table.py <in.dtb> <out.bin> [page_size=2048]")
    wrap(sys.argv[1], sys.argv[2], int(sys.argv[3]) if len(sys.argv) > 3 else 2048)
