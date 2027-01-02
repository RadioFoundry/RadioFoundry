// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The FOTA image staged in SPI NAND (hal_fota.h fota_image_t, docs/spec/fota.md 3). In the application: the block layer
// (drivers/flash/nand_blocks) over the board's FOTA range, each 4 KB unit replaced whole; the plan freezes where each
// logical block's current copy is. In the BL2: the chip read raw through the shared driver, its ECC checked.
// The board gives its range (board_nand_fota) and the image (NAND_FOTA_IMAGE); one image per radio.
#ifndef NAND_FOTA_H
#define NAND_FOTA_H

#include <stdbool.h>
#include <stdint.h>
#include "hal_fota.h"

#ifndef BOOT_STAGE
#include "flash/nand_blocks/nand_blocks.h"

typedef struct {
	nand_blocks_t *nb;	// the layer over the FOTA range: its device, logical blocks, map and flags (the board's)
	uint16_t first;		// the range's first physical block
	bool (*ready)(void);	// the range may be used: the chip answered and its bad-block table reads
	void (*lock)(void);	// the NAND's mutex, taken around each call
	void (*unlock)(void);
} nand_fota_t;

extern const nand_fota_t board_nand_fota;

bool nand_fota_read(void *ctx, uint32_t off, void *dst, uint32_t len);
bool nand_fota_erase(void *ctx, uint32_t off);
bool nand_fota_program(void *ctx, uint32_t off, const void *src, uint32_t len);
bool nand_fota_block(uint32_t b, uint16_t *phys);
bool nand_fota_ready(void);

// The board's image: logical blocks of block_bytes (a power of two, 1 << shift)
#define NAND_FOTA_IMAGE(logical, block_bytes, shift)                                                                   \
	_Static_assert((block_bytes) == 1u << (shift), "a NAND block is 1 << shift bytes");                           \
	const fota_image_t board_fota_image = {                                                                       \
		{ NULL, (logical) * (block_bytes), NAND_BLOCKS_SECTOR, NAND_BLOCKS_SECTOR, nand_fota_read,            \
		  nand_fota_erase, nand_fota_program },                                                               \
		(shift),                                                                                              \
		nand_fota_block,                                                                                      \
		nand_fota_ready,                                                                                      \
	}
#else
#include "flash/spi_nand/spi_nand.h"

// The BL2: probe the chip the board set up (bus and geometry filled in), then read it raw. NULL: no chip
const fota_flash_t *nand_fota_stage_flash(spi_nand_t *nand);
#endif

#endif
