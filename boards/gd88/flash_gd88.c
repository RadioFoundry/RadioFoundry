// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// GD-88 data flash for the core: the map and the RAM of drivers/flash/nand_store's two layers over RadioFoundry's NAND
// blocks (docs/spec/nand-sectors.md, docs/spec/nand-blocks.md). The store itself is board.flash (nand_store_flash).
#include "gd88.h"
#include "config.h"

#if CONFIG_NAND_STORAGE

// The device, laid out as the SPI NOR radios' so the open-firmware codeplug images sit at the addresses the core's
// defaults use: the 64 KB "EEPROM" image at 0, the settings ring and the sector journal in the gap after it, the 1 MB
// "flash" image at 0x20000 and the ID database's range right after it (the image's end), then the native codeplug, the
// staging area and the satellite store. The sector layer holds all but the ID database's range: its addresses from
// 0x120000 show above that range (EXT_END), so what it held before the range existed stays where it was. The factory
// calibration stays in its factory NAND page, read only, so there is no calibration window
#define SECTORS		(0x260000u / NAND_SECTORS_SECTOR)
#define EXT		0x120000u					// where the ID database's range starts
#define EXT_SIZE	((uint32_t)GD88_NAND_IDDB_LOGICAL * 64u * NAND_BLOCKS_PAGE)
#define EXT_END		(EXT + EXT_SIZE)

// Without the ID database's range (it didn't mount) nand_store ends the image at EXT
static const hal_flash_map_t map = {
	.settings_addr = 0x011000u,
	.settings_size = 0x008000u,	// 8 sectors
	.journal_addr = 0x019000u,	// 2 sectors
	.openfw_eeprom = 0x000000u,
	.openfw_flash = 0x020000u,
	.openfw_end = 0x2120000u,	// EXT_END
	.calibration_addr = 0,
	.calibration_size = 0,
	.native_addr = 0x2120000u,	// the sector layer's 0x120000
	.native_size = 0x100000u,
	.staging_addr = 0x2220000u,	// its 0x220000
	.staging_size = CONFIG_SATELLITE_TLE ? 0x03D000u : 0x040000u,
	.satellite_addr = CONFIG_SATELLITE_TLE ? 0x225D000u : 0u,	// its 0x25D000: 3 sectors, from staging's end
	.satellite_size = CONFIG_SATELLITE_TLE ? 0x003000u : 0u,
};
_Static_assert(EXT_END == 0x2120000u, "the map's literals (tools/boards.py reads them) follow EXT_END");

// The sector layer's RAM: 2 bytes per sector, 6 per block (1408 bytes)
static uint16_t sector_map[SECTORS];
static uint8_t block_live[GD88_NAND_RFOUNDRY_BLOCKS];
static uint8_t block_flags[GD88_NAND_RFOUNDRY_BLOCKS];
static uint32_t block_order[GD88_NAND_RFOUNDRY_BLOCKS];
// The ID database's: 2 bytes per logical block, 1 per physical
static uint16_t ext_map[GD88_NAND_IDDB_LOGICAL];
static uint8_t ext_flags[GD88_NAND_IDDB_BLOCKS];
// A database sent in pieces smaller than a page (TFTP: 512 bytes) fills a page here, not one block copy per piece
static uint8_t ext_page[NAND_BLOCKS_PAGE];
#endif

const nand_store_cfg_t gd88_store = {
	.nand = &gd88_nand,
#if CONFIG_NAND_STORAGE
	.map = &map,
	.sectors = SECTORS,
	.sector_map = sector_map,
	.block_live = block_live,
	.block_flags = block_flags,
	.block_order = block_order,
	.ext_blocks = GD88_NAND_IDDB_BLOCKS,
	.ext_logical = GD88_NAND_IDDB_LOGICAL,
	.ext_addr = EXT,
	.ext_map = ext_map,
	.ext_flags = ext_flags,
	.ext_page_buf = ext_page,
#endif
};
