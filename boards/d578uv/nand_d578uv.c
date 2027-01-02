// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// AT-D578UV SPI NAND: Kioxia TC58CVG1S3HRAIG-class (2 Gbit) or a GigaDevice part (manufacturer 0x98 or 0xC8), on GPIO
// pins, bit-banged, shared through drivers/flash/nand_store. The factory calibration is read from it; with
// CONFIG_NAND_STORAGE the core's storage lives in RadioFoundry's own block range (6.3), the only blocks the driver will
// program or erase.
#include "d578uv.h"
#include "config.h"
#include "pins.h"
#include "mcu_io.h"
#include "flash/nand_store/nand_store.h"
#include "bus/spi_gpio/spi_gpio.h"

static void chip_select(bool active)
{
	mcu_pin_write(PIN_NAND_CS, !active);
}

// Mode 0 through the shared bit-banged SPI (bus/spi_gpio). GPIO stores at 120 MHz keep each half period well above
// the chip's 7.5 ns minimum
#define NAND_CLK(v)	mcu_pin_write(PIN_NAND_CLK, v)
#define NAND_MOSI(v)	mcu_pin_write(PIN_NAND_MOSI, v)
#define NAND_MISO()	mcu_pin_read(PIN_NAND_MISO)
SPI_GPIO_XFER(xfer, NAND_CLK, NAND_MOSI, NAND_MISO)

static const spi_bus_t bus = { .select = chip_select, .xfer = xfer };
#define PPB	NAND_PAGES_PER_BLOCK
static spi_nand_t nand = {
	.bus = &bus,
	.page_size = NAND_PAGE_SIZE,
	.spare_size = NAND_SPARE_SIZE,
	.pages_per_block = PPB,
	.blocks = NAND_BLOCKS,
#if CONFIG_NAND_STORAGE
	// Writes only in RadioFoundry's ranges: the ID database's and the sectors' right after it, and the FOTA image's
	// (CONFIG_FOTA) in the second window
	.config = NAND_CONFIG,
	.lock_all = NAND_LOCK_ALL,
	.write_first = D578UV_NAND_IDDB_FIRST,
	.write_blocks = D578UV_NAND_IDDB_BLOCKS + D578UV_NAND_RFOUNDRY_BLOCKS,
#if CONFIG_FOTA
	.write2_first = D578UV_NAND_FOTA_FIRST,
	.write2_blocks = D578UV_NAND_FOTA_BLOCKS,
#endif
#endif
};
#if CONFIG_FOTA && !CONFIG_NAND_STORAGE
#error "FOTA on this radio stages in the NAND through the storage's block layer: CONFIG_FOTA needs CONFIG_NAND_STORAGE"
#endif
_Static_assert(D578UV_NAND_FOTA_FIRST + D578UV_NAND_FOTA_BLOCKS <= 127u,
	       "the FOTA image's range stays in blocks 65-126, which the radio's own data doesn't use");
#if CONFIG_NAND_STORAGE
_Static_assert(D578UV_NAND_IDDB_FIRST + D578UV_NAND_IDDB_BLOCKS == D578UV_NAND_RFOUNDRY_FIRST,
	       "the write window is one run of blocks: the ID database's range right below the sectors'");

// The core's data flash, laid out as the SPI NOR radios' so the open-firmware codeplug images sit at the addresses the
// core's defaults use: the 64 KB "EEPROM" image at 0, the settings ring and the sector journal in the gap after it, the
// 1 MB "flash" image at 0x20000 and the ID database's 24 MB right after it (the image's end), then the native codeplug,
// the staging area and the satellite store. The sector layer holds all but the 24 MB: its addresses from 0x120000 show
// above the ID database's (EXT_END). The factory calibration stays in the factory NAND blocks, read only, so there is
// no calibration window
#define SECTORS		(0x260000u / NAND_SECTORS_SECTOR)
#define EXT		0x120000u					// where the ID database's range starts
#define EXT_SIZE	((uint32_t)D578UV_NAND_IDDB_LOGICAL * PPB * NAND_PAGE_SIZE)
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
	.staging_size = CONFIG_SATELLITE_TLE ? 0x03D000u : 0x040000u,
	.satellite_addr = CONFIG_SATELLITE_TLE ? 0x1A5D000u : 0u,	// its 0x25D000: 3 sectors, from staging's end
	.satellite_size = CONFIG_SATELLITE_TLE ? 0x003000u : 0u,
};
_Static_assert(EXT_END == 0x1920000u, "the map's literals (tools/boards.py reads them) follow EXT_END");

// The factory's block test leaves ten 0x55 bytes at the start of each block, the rest erased (read on a radio, in
// RadioFoundry's range too): blank to the sector layer
static const uint8_t factory_mark[] = NAND_FACTORY_MARK_55;

// The sector layer's RAM: 2 bytes per sector, 6 per block (1408 bytes); the ID database's: 2 bytes per logical block,
// 1 per physical (416 bytes)
static uint16_t sector_map[SECTORS];
static uint8_t block_live[D578UV_NAND_RFOUNDRY_BLOCKS];
static uint8_t block_flags[D578UV_NAND_RFOUNDRY_BLOCKS];
static uint32_t block_order[D578UV_NAND_RFOUNDRY_BLOCKS];
static uint16_t ext_map[D578UV_NAND_IDDB_LOGICAL];
static uint8_t ext_flags[D578UV_NAND_IDDB_BLOCKS];
#endif

static const nand_store_cfg_t store = {
	.nand = &nand,
	.bbt = true,	// the calibration and the other factory data are read through the chip's table
#if CONFIG_NAND_STORAGE
	.map = &map,
	.sectors = SECTORS,
	.sector_map = sector_map,
	.block_live = block_live,
	.block_flags = block_flags,
	.block_order = block_order,
	.factory_mark = factory_mark,
	.factory_mark_len = sizeof(factory_mark),
	.ext_blocks = D578UV_NAND_IDDB_BLOCKS,
	.ext_logical = D578UV_NAND_IDDB_LOGICAL,
	.ext_addr = EXT,
	.ext_map = ext_map,
	.ext_flags = ext_flags,
#endif
};

bool d578uv_nand_init(void)
{
	mcu_pin_out(PIN_NAND_CS, true, false);
	mcu_pin_out(PIN_NAND_CLK, false, false);
	mcu_pin_out(PIN_NAND_MOSI, false, false);
	mcu_pin_in(PIN_NAND_MISO, MCU_PULL_UP);
	return nand_store_init(&store);
}

#if CONFIG_FOTA
// The FOTA image (drivers/flash/nand_fota): the block layer over the FOTA range. The BL2 reads the blocks the
// plan names raw (stage_d578uv.c)
#include "flash/nand_fota/nand_fota.h"

static nand_store_span_t fota_range = { .first = D578UV_NAND_FOTA_FIRST, .blocks = D578UV_NAND_FOTA_BLOCKS };
static const nand_dev_t fota_dev = {
	.ctx = &fota_range,
	.pages_per_block = PPB,
	.blocks = D578UV_NAND_FOTA_BLOCKS,
	.spare_size = NAND_SPARE_SIZE,
	.page_size = NAND_PAGE_SIZE,
	NAND_STORE_DEV_OPS,
	.factory_mark = factory_mark,
	.factory_mark_len = sizeof(factory_mark),
};
static uint16_t fota_map[D578UV_NAND_FOTA_LOGICAL];
static uint8_t fota_flags[D578UV_NAND_FOTA_BLOCKS];
static nand_blocks_t fota_nb = { .dev = &fota_dev, .blocks = D578UV_NAND_FOTA_LOGICAL, .map = fota_map, .flags = fota_flags };

const nand_fota_t board_nand_fota = { &fota_nb, D578UV_NAND_FOTA_FIRST, nand_store_writable, nand_store_lock,
				      nand_store_unlock };
#define FOTA_BLOCK	(NAND_PAGE_SIZE * PPB)
NAND_FOTA_IMAGE(D578UV_NAND_FOTA_LOGICAL, FOTA_BLOCK, 17u);
// The new image, then the running one's copy from the next block (docs/spec/fota.md 3)
#define FOTA_APP_MAX	(FOTA_AREA_ADDR - FOTA_APP_ADDR)
_Static_assert((uint32_t)D578UV_NAND_FOTA_LOGICAL * FOTA_BLOCK >=
		       (FOTA_APP_MAX + FOTA_BLOCK - 1u) / FOTA_BLOCK * FOTA_BLOCK + FOTA_APP_MAX,
	       "the FOTA image's blocks hold the largest application and its copy");
#endif
