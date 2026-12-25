// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
//
// SPI NAND sizes by chip ID, for every loader that reads one (f4stub.js, the C7000 stub in stub.js). parts is the
// firmware driver's table, data/flash-boards.json nand_parts: [maker, device, blocks of 128 KB]. As
// rfoundry.boards.nand_size.

export const NAND_BLOCK = 0x20000;

// The size of the NAND whose ID is jedec (hex: maker, first device byte): a part the table knows by the table, never past
// limit (what the loader can address); any other part by limit
export function nandSize(jedec, limit, parts) {
	const mfr = parseInt(jedec.slice(0, 2), 16), dev = parseInt(jedec.slice(2, 4), 16);
	const p = (parts || []).find(([m, d]) => m === mfr && d === dev);
	return p ? Math.min(p[2] * NAND_BLOCK, limit) : limit;
}
