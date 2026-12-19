#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
# Pad a first stage to its flash sector with 0xFF (erased flash) and check it starts with the signature its loader
# looks for before it starts an application (boot/README.md). Fails, and writes nothing, when either is wrong. Given
# the stage's address, fills in the CRC of the screen's table when the stage has one (boot/boot_gfx.h).
#   pad.py RAW OUT SIZE SIGNATURE_HEX [ADDRESS]
import struct
import sys
import zlib

GFX_OFFSET = 0x40	# boot_gfx.h BOOT_GFX_OFFSET; BOOT_GFX_MAGIC is "BGF" and the layout's digit
GFX_MAGIC = b"BGF"


def gfx_crc(data, base):
	"""The table's CRC field filled in: zlib's CRC-32 of the bytes from the table's end (the entry) to the image's end"""
	if len(data) < GFX_OFFSET + 16 or data[GFX_OFFSET:GFX_OFFSET + 3] != GFX_MAGIC:
		return data
	size, end = struct.unpack_from("<H", data, GFX_OFFSET + 6)[0], struct.unpack_from("<I", data, GFX_OFFSET + 8)[0]
	if end - base != len(data) or GFX_OFFSET + size > len(data):
		sys.exit(f"the screen's table ends the image at 0x{end:X}, the image ends at 0x{base + len(data):X}")
	out = bytearray(data)
	struct.pack_into("<I", out, GFX_OFFSET + 12, zlib.crc32(data[GFX_OFFSET + size:]))
	return bytes(out)


def main():
	raw, out, size, sig = sys.argv[1], sys.argv[2], int(sys.argv[3], 0), bytes.fromhex(sys.argv[4])
	data = open(raw, "rb").read()
	if len(sys.argv) > 5:
		data = gfx_crc(data, int(sys.argv[5], 0))
	if len(data) > size:
		sys.exit(f"{raw}: {len(data)} bytes, more than its {size}-byte sector")
	if not data.startswith(sig):
		sys.exit(f"{raw} does not start with {sig.hex(' ')}: the loader would not start it")
	open(out, "wb").write(data + b"\xff" * (size - len(data)))
	print(f"first stage {out}: {len(data)} of {size} bytes")


if __name__ == "__main__":
	main()
