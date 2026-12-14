#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
# Packs a BT01 mic image into the three files the mic's update mode takes (the layout of AnyTone's own BT01 files,
# bt01-mic-firmware-feasibility.md 1):
#   .CDD  the raw image, loaded at 0x08004000
#   .CDI  one 278-byte entry: a 256-byte name (zero-ended, space-padded), then little-endian load address, length,
#         six zero bytes, a flag word 0x0001, six zero bytes
#   .spi  a 14-byte header (chunk 32, one block, the length, zero), then the model "BT-MIC" and version "V100" that the
#         updater checks against the mic in update mode
# Usage: mkupdate.py image.bin out/BASENAME   (writes BASENAME.CDD, .CDI, .spi)
import os
import struct
import sys

BASE = 0x08004000
LIMIT = 0x08100000  # 1 MB part


def main():
    src, out = sys.argv[1], sys.argv[2]
    img = open(src, 'rb').read()
    if len(img) < 8:
        sys.exit('image too small')
    sp, reset = struct.unpack_from('<II', img, 0)
    if sp & 0x2FFE0000 != 0x20000000 or not BASE <= (reset & ~1) < BASE + len(img):
        sys.exit('not an image for 0x08004000: SP %08x reset %08x' % (sp, reset))
    img += b'\xff' * (-len(img) % 32)
    if BASE + len(img) > LIMIT:
        sys.exit('image too large')
    n = len(img)
    os.makedirs(os.path.dirname(out) or '.', exist_ok=True)
    name = b'HSBT.bin\0'.ljust(256, b' ')
    cdi = name + struct.pack('<II', BASE, n) + bytes(6) + struct.pack('<H', 1) + bytes(6)
    assert len(cdi) == 278
    spi = struct.pack('<IHII', 32, 1, n, 0) + b'BT-MIC  V100' + b'BT-MIC'.ljust(16) + b'V100    \0'
    assert len(spi) == 51
    with open(out + '.CDD', 'wb') as f:
        f.write(img)
    with open(out + '.CDI', 'wb') as f:
        f.write(cdi)
    with open(out + '.spi', 'wb') as f:
        f.write(spi)
    print('%s.CDD %d bytes (0x%08X-0x%08X), .CDI, .spi (%d bytes)' % (out, n, BASE, BASE + n - 1, len(spi)))


if __name__ == '__main__':
    main()
