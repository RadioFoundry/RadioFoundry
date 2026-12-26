// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// AT-D168UV SPI NAND: Kioxia TC58CVG1S3H-class (2 Gbit: 2 KB pages, 64 pages a block, 2048 blocks) on GPIO pins,
// bit-banged, shared through drivers/flash/nand_store. The factory calibration is read from it, and with
// CONFIG_NAND_STORAGE the core's storage lives in RadioFoundry's own block ranges (d168uv.h). The driver's write
// windows are those ranges only, so no program or erase can reach the radio's own data.
#include "d168uv.h"
#include "config.h"
#include "pins.h"
#include "mcu_io.h"
#include "flash/spi_nand/spi_nand.h"
#include "bus/spi_gpio/spi_gpio.h"

static void chip_select(bool active)
{
	mcu_pin_write(PIN_NAND_CS, !active);
}

// Mode 0 through the shared bit-banged SPI (bus/spi_gpio). A GPIO access takes at least one 96 MHz bus clock, so each
// half period is longer than the chip's 7.5 ns minimum
#define NAND_CLK(v)	mcu_pin_write(PIN_NAND_CLK, v)
#define NAND_MOSI(v)	mcu_pin_write(PIN_NAND_MOSI, v)
#define NAND_MISO()	mcu_pin_read(PIN_NAND_MISO)
SPI_GPIO_XFER(xfer, NAND_CLK, NAND_MOSI, NAND_MISO)

static const spi_bus_t bus = { .select = chip_select, .xfer = xfer };
// The geometry and setup in pins.h
#define PPB	NAND_PAGES_PER_BLOCK
static spi_nand_t nand = {
	.bus = &bus,
	.page_size = NAND_PAGE_SIZE,
	.spare_size = NAND_SPARE_SIZE,
	.pages_per_block = PPB,
	.blocks = NAND_BLOCKS,
#if CONFIG_NAND_STORAGE
	// Writes only in RadioFoundry's ranges: the sectors' (the top 32 blocks), and below them the ID database's and the
	// FOTA image's, one run of blocks
	.config = NAND_CONFIG,
	.lock_all = NAND_LOCK_ALL,
	.write_first = D168UV_NAND_RFOUNDRY_FIRST,
	.write_blocks = D168UV_NAND_RFOUNDRY_BLOCKS,
	.write2_first = D168UV_NAND_IDDB_FIRST,
	.write2_blocks = D168UV_NAND_IDDB_BLOCKS + D168UV_NAND_FOTA_BLOCKS,
#endif
};
#if CONFIG_NAND_STORAGE
_Static_assert(D168UV_NAND_IDDB_FIRST + D168UV_NAND_IDDB_BLOCKS == D168UV_NAND_FOTA_FIRST &&
		       D168UV_NAND_FOTA_FIRST + D168UV_NAND_FOTA_BLOCKS == D168UV_NAND_RFOUNDRY_FIRST,
	       "the ID database's range, the FOTA image's, then the sectors'");

// The core's data flash, laid out as the SPI NOR radios' so the open-firmware codeplug images sit at the addresses the
// core's defaults use: the 64 KB "EEPROM" image at 0, the settings ring and the sector journal in the gap after it, the
// 1 MB "flash" image at 0x20000 and the ID database's 24 MB right after it (the image's end), then the native codeplug
// and the staging area. The sector layer holds all but the 24 MB: its addresses from 0x120000 show above the ID
// database's (EXT_END). The factory calibration stays in the factory NAND blocks, read only, so there is no
// calibration window
#define SECTORS		(0x260000u / NAND_SECTORS_SECTOR)
#define EXT		0x120000u					// where the ID database's range starts
#define EXT_SIZE	((uint32_t)D168UV_NAND_IDDB_LOGICAL * 64u * 2048u)	// 64 pages of 2 KB a block
#define EXT_END		(EXT + EXT_SIZE)

static const hal_flash_map_t map = {
	.settings_addr = 0x011000u,
	.settings_size = 0x008000u,	// 8 sectors
	.journal_addr = 0x019000u,	// 2 sectors
	.openfw_eeprom = 0x000000u,
	.openfw_flash = 0x020000u,
	.openfw_end = 0x1920000u,	// EXT_END
	.calibration_addr = 0,
	.calibration_size = 0,
	.native_addr = 0x1920000u,	// the sector layer's 0x120000
	.native_size = 0x100000u,
	.staging_addr = 0x1A20000u,	// its 0x220000
	.staging_size = 0x040000u,
};
_Static_assert(EXT_END == 0x1920000u, "the map's literals (tools/boards.py reads them) follow EXT_END");

// The factory's block test leaves ten 0x55 bytes at the start of each block, the rest erased (read on a radio, in
// RadioFoundry's range too): blank to both layers
static const uint8_t factory_mark[] = NAND_FACTORY_MARK_55;

// The sector layer's RAM: 2 bytes per sector, 6 per block (1408 bytes); the ID database's: 2 bytes per logical block,
// 1 per physical (588 bytes)
static uint16_t sector_map[SECTORS];
static uint8_t block_live[D168UV_NAND_RFOUNDRY_BLOCKS];
static uint8_t block_flags[D168UV_NAND_RFOUNDRY_BLOCKS];
static uint32_t block_order[D168UV_NAND_RFOUNDRY_BLOCKS];
static uint16_t ext_map[D168UV_NAND_IDDB_LOGICAL];
static uint8_t ext_flags[D168UV_NAND_IDDB_BLOCKS];
#endif

static const nand_store_cfg_t store = {
	.nand = &nand,
#if CONFIG_NAND_STORAGE
	.map = &map,
	.sectors = SECTORS,			// the whole first window
	.sector_map = sector_map,
	.block_live = block_live,
	.block_flags = block_flags,
	.block_order = block_order,
	.factory_mark = factory_mark,
	.factory_mark_len = sizeof(factory_mark),
	.ext_first = D168UV_NAND_IDDB_FIRST,	// in the second window, below the FOTA image's range
	.ext_blocks = D168UV_NAND_IDDB_BLOCKS,
	.ext_logical = D168UV_NAND_IDDB_LOGICAL,
	.ext_addr = EXT,
	.ext_map = ext_map,
	.ext_flags = ext_flags,
#endif
};

bool d168uv_nand_init(void)
{
	mcu_pin_out(PIN_NAND_CS, true, false);
	mcu_pin_out(PIN_NAND_CLK, false, false);
	mcu_pin_out(PIN_NAND_MOSI, false, false);
	mcu_pin_in(PIN_NAND_MISO, MCU_PULL_UP);
	return nand_store_init(&store);
}

#if CONFIG_FOTA
#if !CONFIG_NAND_STORAGE
#error "FOTA on this radio stages in the NAND through the storage's block layer: CONFIG_FOTA needs CONFIG_NAND_STORAGE"
#endif
// The FOTA image (drivers/flash/nand_fota): the block layer over the FOTA range. The first stage reads the blocks the
// plan names raw (stage_d168uv.c)
#include "flash/nand_fota/nand_fota.h"

static nand_store_span_t fota_range = { .first = D168UV_NAND_FOTA_FIRST, .blocks = D168UV_NAND_FOTA_BLOCKS };
static const nand_dev_t fota_dev = {
	.ctx = &fota_range,
	.pages_per_block = PPB,
	.blocks = D168UV_NAND_FOTA_BLOCKS,
	.spare_size = 64,
	.page_size = 2048,
	NAND_STORE_DEV_OPS,
	.factory_mark = factory_mark,
	.factory_mark_len = sizeof(factory_mark),
};
static uint16_t fota_map[D168UV_NAND_FOTA_LOGICAL];
static uint8_t fota_flags[D168UV_NAND_FOTA_BLOCKS];
static nand_blocks_t fota_nb = { .dev = &fota_dev, .blocks = D168UV_NAND_FOTA_LOGICAL, .map = fota_map, .flags = fota_flags };

const nand_fota_t board_nand_fota = { &fota_nb, D168UV_NAND_FOTA_FIRST, nand_store_ready, nand_store_lock,
				      nand_store_unlock };
NAND_FOTA_IMAGE(D168UV_NAND_FOTA_LOGICAL, NAND_PAGE_SIZE * PPB, 17u);
// The new image, then the running one's copy from the next block (docs/spec/fota.md 3)
#define FOTA_BLOCK	(NAND_PAGE_SIZE * PPB)
#define FOTA_APP_MAX	(FOTA_AREA_ADDR - FOTA_APP_ADDR)
_Static_assert((uint32_t)D168UV_NAND_FOTA_LOGICAL * FOTA_BLOCK >=
		       (FOTA_APP_MAX + FOTA_BLOCK - 1u) / FOTA_BLOCK * FOTA_BLOCK + FOTA_APP_MAX,
	       "the FOTA image's blocks hold the largest application and its copy");
#endif
