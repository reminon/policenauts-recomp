#!/usr/bin/env python3
"""Unpack the files of a PC-98 FDI floppy image (a header, then a FAT12 disk).

usage: fdi.py DISK.fdi OUTPUT_DIR
"""
import os
import struct
import sys


def files(path):
    """Yield (name, bytes) for each file in the root directory."""
    with open(path, "rb") as handle:
        image = handle.read()
    header_size = struct.unpack_from("<I", image, 8)[0]
    disk = image[header_size:]
    (sector, per_cluster, reserved, fats, root_entries, _, _, per_fat) = struct.unpack_from("<HBHBHHBH", disk, 11)
    if sector not in (512, 1024) or not per_cluster or not fats:
        raise ValueError("no FAT boot sector after the FDI header")
    fat = disk[reserved * sector:(reserved + per_fat) * sector]
    root = (reserved + fats * per_fat) * sector
    data = root + (root_entries * 32 + sector - 1) // sector * sector
    cluster_bytes = per_cluster * sector

    for at in range(root, root + root_entries * 32, 32):
        entry = disk[at:at + 32]
        if entry[0] == 0:
            break
        if entry[0] == 0xE5 or entry[11] & 0x18:  # deleted, label or directory
            continue
        stem = entry[:8].decode("cp932").rstrip()
        extension = entry[8:11].decode("cp932").rstrip()
        name = stem + ("." + extension if extension else "")
        if not stem or any(c in name for c in "/\\\0") or name.startswith(".."):
            raise ValueError("unsafe file name on the disk: %r" % name)
        cluster, size = struct.unpack_from("<HI", entry, 26)
        content = bytearray()
        while 2 <= cluster < 0xFF8 and len(content) < size:
            start = data + (cluster - 2) * cluster_bytes
            content += disk[start:start + cluster_bytes]
            pair = struct.unpack_from("<H", fat, cluster * 3 // 2)[0]
            cluster = pair >> 4 if cluster & 1 else pair & 0xFFF
        if len(content) < size:
            raise ValueError("%s is cut short" % name)
        yield name, bytes(content[:size])


def main():
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    os.makedirs(sys.argv[2], exist_ok=True)
    count = 0
    for name, content in files(sys.argv[1]):
        with open(os.path.join(sys.argv[2], name), "wb") as handle:
            handle.write(content)
        count += 1
    print("%d files unpacked to %s" % (count, sys.argv[2]))


if __name__ == "__main__":
    main()
