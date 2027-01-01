// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The flash parts RadioFoundry knows, NOR and NAND, for every radio (docs/spec/flash-parts.md). A NOR family is its
// JEDEC maker and memory type, with the size from the capacity code; a NAND part is its maker and device. A NOR
// part that isn't here is still used, without its block protection cleared (spi_nor_probe). A part found on a radio is
// added here, never in a board. tools/boards.py checks each board.toml flash_jedec against it
#ifndef FLASH_PARTS_H
#define FLASH_PARTS_H

#include <stdbool.h>
#include <stdint.h>

#define FLASH_PART_NOR		0u
#define FLASH_PART_NAND		1u

typedef struct {
	uint8_t kind;		// FLASH_PART_NOR / FLASH_PART_NAND
	uint8_t mfr;		// JEDEC manufacturer ID
	uint8_t id;		// NOR: memory type (the 0x9F reply's second byte); NAND: device ID
	uint16_t nand_blocks;	// NAND: 128 KB blocks (2 KB pages, 64 a block); NOR: 0
} flash_part_t;

#define FLASH_NOR(mfr, type)		{ FLASH_PART_NOR, (mfr), (type), 0u }
#define FLASH_NAND(mfr, dev, blocks)	{ FLASH_PART_NAND, (mfr), (dev), (blocks) }

// NOR, the families seen on radios: Winbond W25Q (EF 40), GigaDevice GD25Q (C8 40), Puya PY25Q (85 20), Boya BY25Q
// (68 40). NAND, from the makers' data sheets: Kioxia (0x98) TC58CVG0S3HRAIG / -RAIJ (1 Gbit), TC58CVG1S3HRAIG /
// -RAIJ (2 Gbit); GigaDevice (0xC8) GD5F1GQ4 / GD5F2GQ4 (1 and 2 Gbit); HeYangTek (0xC9) HYF1GQ4UDACAE (C9 21,
// 1 Gbit), HYF2GQ4UAACAE (C9 52, 2 Gbit). Only NAND parts with 2 KB pages and 64 pages per block: the driver
// addresses the chip with the board's page geometry, so a 4 KB-page part (Kioxia's 4 Gbit TC58CVG2S0, 98 CD / ED)
// isn't listed and keeps the board's size
#define FLASH_PARTS_TABLE { \
	FLASH_NOR(0xEF, 0x40), FLASH_NOR(0xC8, 0x40), FLASH_NOR(0x85, 0x20), FLASH_NOR(0x68, 0x40), \
	FLASH_NAND(0x98, 0xC2, 1024), FLASH_NAND(0x98, 0xE2, 1024), FLASH_NAND(0x98, 0xCB, 2048), \
	FLASH_NAND(0x98, 0xEB, 2048), FLASH_NAND(0xC8, 0xD1, 1024), FLASH_NAND(0xC8, 0xD2, 2048), \
	FLASH_NAND(0xC9, 0x21, 1024), FLASH_NAND(0xC9, 0x52, 2048), \
}

// The table's entry for a part, NULL if it isn't known. Header only, so each driver links it without a build change
static inline const flash_part_t *flash_part_find(uint8_t kind, uint8_t mfr, uint8_t id)
{
	static const flash_part_t parts[] = FLASH_PARTS_TABLE;
	for (unsigned i = 0; i < sizeof(parts) / sizeof(parts[0]); i++) {
		if (parts[i].kind == kind && parts[i].mfr == mfr && parts[i].id == id) {
			return &parts[i];
		}
	}
	return (const flash_part_t *)0;
}

#endif
