#!/usr/bin/env python3
"""Copy a Zynq boot image and pad it to the length its own header announces.

U-Boot's mkimage puts the size of the whole file in the image length field, so
the BootROM is told to read past the end of the file by the size of the header.
On FAT with 512-byte clusters that runs off the cluster chain.

usage: pad_boot_bin.py <boot.bin> <BOOT.BIN>
"""
import struct
import sys

OCM_LIMIT = 192 * 1024  # UG585: largest first stage the BootROM loads


def main(src, dst):
    data = open(src, 'rb').read()
    width, name = data[0x20:0x24], data[0x24:0x28]
    if width != b'\x66\x55\x99\xaa' or name != b'XNLX':
        sys.exit(f'{src}: not a Zynq boot image')
    offset, length = struct.unpack_from('<II', data, 0x30)
    if length > OCM_LIMIT:
        sys.exit(f'{src}: first stage of {length} bytes, limit {OCM_LIMIT}')
    words = struct.unpack_from('<11I', data, 0x20)
    if words[10] != ~sum(words[:10]) & 0xffffffff:
        sys.exit(f'{src}: bad header checksum')
    data += b'\0' * max(0, offset + length - len(data))
    open(dst, 'wb').write(data)


if __name__ == '__main__':
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    main(*sys.argv[1:])
