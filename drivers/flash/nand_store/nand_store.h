// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// One SPI NAND shared by the radio's tasks, and the core's storage in a window of its blocks (docs/spec/nand-sectors.md).
// The board gives the chip (spi_nand_t: its bus, geometry, feature settings and the write window, the only blocks
// RadioFoundry may program or erase), the storage's logical map and the sector layer's RAM. This module serializes
// every NAND transaction with one recursive mutex once the scheduler runs (the storage holds it across a whole
// read-modify-program sequence, which uses the chip's page buffer), takes the size from the chip's ID, presents the
// window to drivers/flash/nand_sectors (nand_dev_t) and the sector layer to the core (hal_flash_t), with an optional
// block-mapped range for the ID database (drivers/flash/nand_blocks) in the same device.
#ifndef NAND_STORE_H
#define NAND_STORE_H

#include <stdint.h>
#include <stdbool.h>
#include "config.h"
#include "hal_flash.h"
#include "flash/spi_nand/spi_nand.h"
#include "flash/nand_sectors/nand_sectors.h"

// 1 when the board builds drivers/flash/nand_blocks (the Makefile sets it from BOARD_NAND_DIRS)
#ifndef NAND_STORE_BLOCKS
#define NAND_STORE_BLOCKS 0
#endif

typedef struct {
	spi_nand_t *nand;			// the board's chip; write_first / write_blocks are the storage window
	const hal_flash_map_t *map;		// the core's areas in the logical device
	uint32_t sectors;			// logical 4 KB sectors (NAND_SECTORS_SECTOR)
	// The sector layer's RAM, sized by the board: sectors entries, and write_blocks for the three per block
	uint16_t *sector_map;
	uint8_t *block_live;
	uint8_t *block_flags;
	uint32_t *block_order;
	// What a factory test leaves at the start of a blank block (NULL: nothing), which the sector layer takes as blank
	const uint8_t *factory_mark;
	uint8_t factory_mark_len;
	// Optional (NAND_STORE_BLOCKS builds, whose board lists drivers/flash/nand_blocks): the ID database's block-mapped
	// range (docs/spec/nand-blocks.md), the window's first ext_blocks blocks; the sector layer gets the rest. Its
	// ext_logical logical blocks show in the device at ext_addr, and the sector layer's addresses from there on move up
	// by their size. If it doesn't mount, the map's openfw_end becomes ext_addr. 0: none
	uint16_t ext_blocks;
	uint16_t ext_logical;
	uint32_t ext_addr;
	uint16_t *ext_map;			// ext_logical entries
	uint8_t *ext_flags;			// ext_blocks entries
	uint8_t *ext_page_buf;			// one page (2 KB) or NULL: nand_blocks_t.page_buf
} nand_store_cfg_t;

// Probe the chip (the board has set its pins up): its size from the ID where the part is known, then ready. Once,
// from board_init. False: no chip answered; every call below then fails
bool nand_store_init(const nand_store_cfg_t *cfg);
bool nand_store_ready(void);
uint16_t nand_store_id(void);			// manufacturer << 8 | device, 0 if nothing answered
uint32_t nand_store_blocks(void);		// the chip's blocks as in use (from the ID, else the board's)
// The main areas as one linear space, through the mutex (spi_nand_read)
bool nand_store_read(uint32_t addr, void *buf, uint32_t len);
// The same with a page whose ECC failed passed on and counted (spi_nand_read_any)
bool nand_store_read_any(uint32_t addr, void *buf, uint32_t len, uint32_t *ecc_failed);
// The mutex (recursive): every call here takes it; a caller holds it around several
void nand_store_lock(void);
void nand_store_unlock(void);

#if CONFIG_NAND_STORAGE
// The core's data flash: 4 KB sectors with NOR semantics over the window. size is 0 until nand_store_mount
extern hal_flash_t nand_store_flash;
// Mount the sector layer (its init, which board.flash->init calls), then the ID database's range. False: no chip, or
// the window can't hold the sector layer
bool nand_store_mount(void);
void nand_store_stats(nand_sectors_stats_t *st);
#if NAND_STORE_BLOCKS
#include "flash/nand_blocks/nand_blocks.h"
void nand_store_ext_stats(nand_blocks_stats_t *st);	// the ID database's range
extern const hal_flash_range_t nand_store_range;	// its claim, for board.flash_range (settings-store.md 5)
#endif
#endif

#endif
