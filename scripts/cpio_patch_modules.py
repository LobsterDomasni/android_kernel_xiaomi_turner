#!/usr/bin/env python3
"""Patch lib/modules/* inside a raw SVR4 newc CPIO archive without sudo.

Preserves every non-module entry bit-for-bit (mode, uid, gid, mtime, ino, rdev,
symlinks, file payloads). Replaces lib/modules/* with files from --modules-dir
using deterministic mode=0100644, uid=0, gid=0, mtime=0.
"""
import argparse
import os
import sys


def align4(n):
    return (n + 3) & ~3


def parse_cpio(data):
    entries = []
    off = 0
    n = len(data)
    while off + 110 <= n:
        magic = data[off:off + 6]
        if magic not in (b"070701", b"070702"):
            if data[off] == 0:
                off += 1
                continue
            raise ValueError(f"Unexpected CPIO magic at offset {off}: {magic!r}")
        fields = [int(data[off + 6 + i * 8:off + 14 + i * 8], 16) for i in range(13)]
        ino, mode, uid, gid, nlink, mtime, filesize, devmaj, devmin, rdevmaj, rdevmin, namesize, check = fields
        name_raw = data[off + 110:off + 110 + namesize]
        name = name_raw[:-1].decode("utf-8", "surrogateescape")
        data_off = align4(off + 110 + namesize)
        payload = data[data_off:data_off + filesize]
        off = align4(data_off + filesize)
        if name == "TRAILER!!!":
            break
        entries.append({
            "magic": magic,
            "ino": ino, "mode": mode, "uid": uid, "gid": gid,
            "nlink": nlink, "mtime": mtime,
            "devmaj": devmaj, "devmin": devmin,
            "rdevmaj": rdevmaj, "rdevmin": rdevmin,
            "check": check, "name": name, "payload": payload,
        })
    return entries


def build_entry(e):
    name_b = e["name"].encode("utf-8", "surrogateescape") + b"\x00"
    payload = e["payload"]
    hdr = (
        e["magic"]
        + (
            f"{e['ino']:08x}{e['mode']:08x}{e['uid']:08x}{e['gid']:08x}"
            f"{e['nlink']:08x}{e['mtime']:08x}{len(payload):08x}"
            f"{e['devmaj']:08x}{e['devmin']:08x}{e['rdevmaj']:08x}{e['rdevmin']:08x}"
            f"{len(name_b):08x}{e['check']:08x}"
        ).encode("ascii")
    )
    out = bytearray()
    out += hdr
    out += name_b
    pad_n = align4(len(out)) - len(out)
    if pad_n:
        out += b"\x00" * pad_n
    out += payload
    pad_p = align4(len(payload)) - len(payload)
    if pad_p:
        out += b"\x00" * pad_p
    return bytes(out)


def build_cpio(entries):
    out = bytearray()
    for e in entries:
        out += build_entry(e)
    trailer = {
        "magic": b"070701", "ino": 0, "mode": 0, "uid": 0, "gid": 0,
        "nlink": 1, "mtime": 0, "devmaj": 0, "devmin": 0,
        "rdevmaj": 0, "rdevmin": 0, "check": 0,
        "name": "TRAILER!!!", "payload": b"",
    }
    out += build_entry(trailer)
    # Pad archive to 512-byte boundary (standard cpio/initramfs convention)
    rem = len(out) % 512
    if rem:
        out += b"\x00" * (512 - rem)
    return bytes(out)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--in-cpio", required=True)
    ap.add_argument("--modules-dir", required=True)
    ap.add_argument("--out-cpio", required=True)
    args = ap.parse_args()

    raw = open(args.in_cpio, "rb").read()
    entries = parse_cpio(raw)

    # Keep all non-lib/modules/<file> entries untouched (keep the directory entry lib/modules itself!)
    kept = []
    removed_mod_files = 0
    max_ino = 0
    has_mod_dir = False
    for e in entries:
        max_ino = max(max_ino, e["ino"])
        if e["name"] == "lib/modules":
            has_mod_dir = True
            kept.append(e)
        elif e["name"].startswith("lib/modules/"):
            removed_mod_files += 1
        else:
            kept.append(e)

    if not has_mod_dir:
        raise SystemExit("ERROR: stock CPIO missing lib/modules directory entry!")

    next_ino = max_ino + 1
    added_files = 0
    for fn in sorted(os.listdir(args.modules_dir)):
        fp = os.path.join(args.modules_dir, fn)
        if not os.path.isfile(fp):
            continue
        payload = open(fp, "rb").read()
        kept.append({
            "magic": b"070701",
            "ino": next_ino,
            "mode": 0o100644,
            "uid": 0,
            "gid": 0,
            "nlink": 1,
            "mtime": 0,
            "devmaj": 0, "devmin": 0,
            "rdevmaj": 0, "rdevmin": 0,
            "check": 0,
            "name": f"lib/modules/{fn}",
            "payload": payload,
        })
        next_ino += 1
        added_files += 1

    out_bytes = build_cpio(kept)
    with open(args.out_cpio, "wb") as f:
        f.write(out_bytes)

    print(
        f"Patched CPIO: kept={len(kept)-added_files} non-module entries, "
        f"replaced {removed_mod_files} -> {added_files} lib/modules/* files, "
        f"out_size={len(out_bytes):,} B"
    )


if __name__ == "__main__":
    main()
