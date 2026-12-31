"""Read the raw logical partition length and EROFS identity from the selected stock image."""
import pathlib
import struct
import sys
import uuid


def layout(image):
    size = image.stat().st_size
    with image.open('rb') as f:
        f.seek(1024)
        sb = f.read(64)
    if len(sb) != 64 or struct.unpack_from('<I', sb)[0] != 0xe0f5e1e2:
        raise ValueError(f'{image}: expected a raw EROFS vendor_dlkm image')
    blocks = struct.unpack_from('<I', sb, 36)[0]
    raw_size = blocks << sb[12]
    if sb[12] != 12 or not 0 < raw_size <= size or size % 4096:
        raise ValueError(f'{image}: invalid EROFS geometry')
    return size, uuid.UUID(bytes=sb[48:64]), raw_size


if __name__ == '__main__':
    print(*layout(pathlib.Path(sys.argv[1])))
