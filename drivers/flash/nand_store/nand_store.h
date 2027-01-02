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
	const hal_flash_map_t *small_map;	// optional map when NAND_STORE_BLOCKS is 0 (no ext range)
	uint32_t sectors;			// logical 4 KB sectors (NAND_SECTORS_SECTOR)
	// The sector layer's blocks, right after the ID database's range. 0: the rest of the window. A board whose window
	// also holds other ranges (a FOTA image's, nand_store_span_t) gives it
	uint16_t sector_blocks;
	// The sector layer's RAM, sized by the board: sectors entries, and write_blocks for the three per block
	uint16_t *sector_map;
	uint8_t *block_live;
	uint8_t *block_flags;
	uint32_t *block_order;
	// What a factory test leaves at the start of a blank block (NULL: nothing), which the sector layer takes as blank
	const uint8_t *factory_mark;
	uint8_t factory_mark_len;
	// Optional (0: none): pages at the end of each block never programmed (kept 0xFF)
	uint8_t tail_reserved;
	// Optional (false: refuse foreign data): blocks in the sector range without our valid tag count as free
	bool claimed;
	// Optional: the chip carries a bad-block table in block 0 (docs/spec/spi-nand-bbt.md). Reads at a byte address go
	// through it, and the blocks it lists, bad or spare, count as bad in every range. While a table on the chip can't
	// be read, the storage doesn't mount and no block is programmed or erased
	bool bbt;
	// Optional (NAND_STORE_BLOCKS builds, whose board lists drivers/flash/nand_blocks): the ID database's block-mapped
	// range (docs/spec/nand-blocks.md). When ext_first is 0, it is the window's first ext_blocks blocks and the sector
	// layer gets the rest. When ext_first is non-zero, it is ext_blocks blocks from ext_first (covered by write2_*)
	// and the sector layer gets all of write_*. Its ext_logical logical blocks show in the device at ext_addr, and
	// the sector layer's addresses from there on move up by their size. If it doesn't mount, the map's openfw_end
	// becomes ext_addr. 0: none
	uint16_t ext_first;
	uint16_t ext_blocks;
	uint16_t ext_logical;
	uint32_t ext_addr;
	uint16_t *ext_map;			// ext_logical entries
	uint8_t *ext_flags;			// ext_blocks entries
	uint8_t *ext_page_buf;			// one page (the chip's page_size) or NULL: nand_blocks_t.page_buf
	// Optional: pages at the end of each of its blocks never programmed, and foreign blocks taken as free (as
	// tail_reserved and claimed for the sector layer)
	uint8_t ext_tail_reserved;
	bool ext_claimed;
} nand_store_cfg_t;

// Probe the chip (the board has set its pins up): its size from the ID where the part is known, then ready. Once,
// from board_init. False: no chip answered; every call below then fails
bool nand_store_init(const nand_store_cfg_t *cfg);
bool nand_store_ready(void);
// The chip answered, the last mount could read its bad-block table (bbt) and no lookup in it has failed since: the
// ranges may be programmed and erased
bool nand_store_writable(void);
uint16_t nand_store_id(void);			// manufacturer << 8 | device, 0 if nothing answered
uint32_t nand_store_blocks(void);		// the chip's blocks as in use (from the ID, else the board's)
// The main areas as one linear space, through the mutex (spi_nand_read) and the bad-block table (bbt)
bool nand_store_read(uint32_t addr, void *buf, uint32_t len);
// The same with a page whose ECC failed passed on and counted (spi_nand_read_any)
bool nand_store_read_any(uint32_t addr, void *buf, uint32_t len, uint32_t *ecc_failed);
// Factory data at a logical address of the chip's factory block map (docs/spec/spi-nand-lut.md), within one block.
// Without a map in block 0, or with a block 0 that can't be read: plain reads the address as its own, else false. A
// map that can't place it: false
bool nand_store_read_lut(uint32_t addr, void *buf, uint32_t len, bool plain);
// The mutex (recursive): every call here takes it; a caller holds it around several
void nand_store_lock(void);
void nand_store_unlock(void);

#if CONFIG_NAND_STORAGE
// The core's data flash: 4 KB sectors with NOR semantics over the window. size is 0 until nand_store_mount
extern hal_flash_t nand_store_flash;
// Mount the sector layer (board.flash->init, which core/app calls after the boot splash), then the ID database's range.
// False: no chip, a window that can't hold the sector layer, foreign data in its range, or a bad-block table that can't
// be read (bbt)
bool nand_store_mount(void);
void nand_store_stats(nand_sectors_stats_t *st);

// Another range of the window's blocks as a device for a layer of its own (a FOTA image's block layer): the board's
// nand_dev_t takes NAND_STORE_DEV_OPS and .ctx pointing at its nand_store_span_t. Every call holds the mutex and fails
// until nand_store_init found the chip
typedef struct {
	uint16_t first;				// the range's first block on the chip
	uint16_t blocks;
	uint8_t tail_reserved;			// pages at the end of each block never programmed (0: none)
} nand_store_span_t;

bool nand_store_dev_read(void *ctx, uint32_t page, uint16_t column, void *buf, uint32_t len);
nand_result_t nand_store_dev_program(void *ctx, uint32_t page, uint32_t src, const nand_chunk_t *chunks, unsigned n);
nand_result_t nand_store_dev_erase(void *ctx, uint16_t block);
bool nand_store_dev_block_bad(void *ctx, uint16_t block, bool *bad);
void nand_store_dev_mark_bad(void *ctx, uint16_t block);
void nand_store_dev_busy(void *ctx);

#define NAND_STORE_DEV_OPS \
	.read = nand_store_dev_read, \
	.program = nand_store_dev_program, \
	.erase = nand_store_dev_erase, \
	.block_bad = nand_store_dev_block_bad, \
	.mark_bad = nand_store_dev_mark_bad, \
	.busy = nand_store_dev_busy
#if NAND_STORE_BLOCKS
#include "flash/nand_blocks/nand_blocks.h"
void nand_store_ext_stats(nand_blocks_stats_t *st);	// the ID database's range
extern const hal_flash_range_t nand_store_range;	// its claim, for board.flash_range (settings-store.md 5)
#endif
#endif

#endif
