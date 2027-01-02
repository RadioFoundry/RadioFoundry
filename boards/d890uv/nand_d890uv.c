// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// AnyTone AT-D890UV SPI NAND: Kioxia TC58CVG2S0H (4 Gbit: 4 KB pages, 64 pages a block, 2048 blocks) on GPIO pins,
// bit-banged, shared through drivers/flash/nand_store. The factory calibration is read from it, and with
// CONFIG_NAND_STORAGE the core's storage lives in RadioFoundry's own ranges (d890uv.h). The driver's write window is
// those ranges only, so no program or erase can reach the radio's own data. Update mode (stage_*) writes the
// application's staged copy and nothing else.
#include <string.h>
#include "d890uv.h"
#include "config.h"
#include "pins.h"
#include "mcu_io.h"
#include "flash/spi_nand/spi_nand.h"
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
#define SPARE	NAND_SPARE_SIZE
static spi_nand_t nand = {
	.bus = &bus,
	.page_size = NAND_PAGE_SIZE,
	.spare_size = SPARE,
	.pages_per_block = PPB,
	.blocks = NAND_BLOCKS,
	.config = NAND_CONFIG,
	.lock_all = NAND_LOCK_ALL,
#if CONFIG_NAND_STORAGE
	// Writes only in RadioFoundry's blocks, one span: the ID database's range, the sectors' and their reserve, the
	// FOTA image's. Update mode moves the window to its staging blocks instead (stage_begin)
	.write_first = D890UV_NAND_IDDB_FIRST,
	.write_blocks = D890UV_NAND_RFOUNDRY_END - D890UV_NAND_IDDB_FIRST,
#endif
};
_Static_assert(D890UV_NAND_IDDB_FIRST + D890UV_NAND_IDDB_BLOCKS == D890UV_NAND_RFOUNDRY_FIRST,
	       "the sectors' range follows the ID database's");
_Static_assert(D890UV_NAND_RFOUNDRY_FIRST + D890UV_NAND_RFOUNDRY_BLOCKS <= D890UV_NAND_FOTA_FIRST &&
		       D890UV_NAND_FOTA_FIRST + D890UV_NAND_FOTA_BLOCKS == D890UV_NAND_RFOUNDRY_END,
	       "the sectors' range, its reserve, then the FOTA image's range, to the end of RadioFoundry's blocks");
#if CONFIG_FOTA && !CONFIG_NAND_STORAGE
#error "FOTA on this radio stages in the NAND through the storage's block layer: CONFIG_FOTA needs CONFIG_NAND_STORAGE"
#endif
#if CONFIG_NAND_STORAGE
// The core's data flash, laid out as the SPI NOR radios' so the open-firmware codeplug images sit at the addresses the
// core's defaults use: the 64 KB "EEPROM" image at 0, the settings ring and the sector journal in the gap after it, the
// 1 MB "flash" image at 0x20000 and the ID database's 24 MB right after it (the image's end), then the native codeplug,
// the staging area and the satellite store. The sector layer holds all but the 24 MB: its addresses from 0x120000 show
// above the ID database's (EXT_END). The factory calibration stays in the factory NAND blocks, read only, so there is
// no calibration window
#define SECTORS		(0x260000u / NAND_SECTORS_SECTOR)
#define EXT		0x120000u					// where the ID database's range starts
#define EXT_SIZE	((uint32_t)D890UV_NAND_IDDB_LOGICAL * 64u * 4096u)	// 64 pages of 4 KB a block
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

// The factory's block test leaves its mark on each block's first page (read on a radio, in RadioFoundry's range too;
// the second page carries bytes 00-09, which neither layer looks at): blank to both layers
static const uint8_t factory_mark[] = NAND_FACTORY_MARK_55;

// The sector layer's RAM: 2 bytes per sector, 6 per block (1408 bytes); the ID database's: 2 bytes per logical block,
// 1 per physical (304 bytes)
static uint16_t sector_map[SECTORS];
static uint8_t block_live[D890UV_NAND_RFOUNDRY_BLOCKS];
static uint8_t block_flags[D890UV_NAND_RFOUNDRY_BLOCKS];
static uint32_t block_order[D890UV_NAND_RFOUNDRY_BLOCKS];
static uint16_t ext_map[D890UV_NAND_IDDB_LOGICAL];
static uint8_t ext_flags[D890UV_NAND_IDDB_BLOCKS];
#endif

static const nand_store_cfg_t store = {
	.nand = &nand,
#if CONFIG_NAND_STORAGE
	.map = &map,
	.sectors = SECTORS,
	.sector_blocks = D890UV_NAND_RFOUNDRY_BLOCKS,	// the window runs on to the reserve and the FOTA image's range
	.sector_map = sector_map,
	.block_live = block_live,
	.block_flags = block_flags,
	.block_order = block_order,
	.factory_mark = factory_mark,
	.factory_mark_len = sizeof(factory_mark),
	.ext_blocks = D890UV_NAND_IDDB_BLOCKS,
	.ext_logical = D890UV_NAND_IDDB_LOGICAL,
	.ext_addr = EXT,
	.ext_map = ext_map,
	.ext_flags = ext_flags,
#endif
};

bool d890uv_nand_init(void)
{
	mcu_pin_out(PIN_NAND_CS, true, false);
	mcu_pin_out(PIN_NAND_CLK, false, false);
	mcu_pin_out(PIN_NAND_MOSI, false, false);
	mcu_pin_in(PIN_NAND_MISO, MCU_PULL_UP);
	return nand_store_init(&store);
}

#if CONFIG_FOTA
// The FOTA image (drivers/flash/nand_fota): the block layer over the FOTA range. The first stage reads the blocks the
// plan names raw (stage_d890uv.c)
#include "flash/nand_fota/nand_fota.h"

static nand_store_span_t fota_range = { .first = D890UV_NAND_FOTA_FIRST, .blocks = D890UV_NAND_FOTA_BLOCKS };
static const nand_dev_t fota_dev = {
	.ctx = &fota_range,
	.pages_per_block = PPB,
	.blocks = D890UV_NAND_FOTA_BLOCKS,
	.spare_size = SPARE,
	.page_size = 4096,
	NAND_STORE_DEV_OPS,
	.factory_mark = factory_mark,
	.factory_mark_len = sizeof(factory_mark),
};
static uint16_t fota_map[D890UV_NAND_FOTA_LOGICAL];
static uint8_t fota_flags[D890UV_NAND_FOTA_BLOCKS];
static nand_blocks_t fota_nb = { .dev = &fota_dev, .blocks = D890UV_NAND_FOTA_LOGICAL, .map = fota_map, .flags = fota_flags };

const nand_fota_t board_nand_fota = { &fota_nb, D890UV_NAND_FOTA_FIRST, nand_store_ready, nand_store_lock,
				      nand_store_unlock };
NAND_FOTA_IMAGE(D890UV_NAND_FOTA_LOGICAL, 4096u * PPB, 18u);
#endif

#if RFOUNDRY_APP_UPDATE
#define BLOCK_BYTES	(4096u * PPB)
_Static_assert(D890UV_NAND_STAGE_FIRST / BLOCK_BYTES == 512u && (D890UV_NAND_STAGE_END - 1u) / BLOCK_BYTES == 519u,
	       "the staging window is blocks 512-519");
_Static_assert(D890UV_NAND_STAGE_END / BLOCK_BYTES <= D890UV_NAND_IDDB_FIRST, "staging stays clear of RadioFoundry's blocks");
static uint8_t stage_page[4096];

// The model the radio's identity names, as its factory settings record holds it (the same unit ships as several
// models): up to 7 characters of A-Z, 0-9 and '-', NUL ended, else the DA-7X2's
static char model[8] = "DMR-7X2";

static void read_model(void)
{
	char m[8];

	if (!nand_store_read(D890UV_NAND_SETTINGS_A + D890UV_SETTINGS_MODEL, m, sizeof(m))) {
		return;
	}
	unsigned n = 0;
	while (n < 7u && ((m[n] >= 'A' && m[n] <= 'Z') || (m[n] >= '0' && m[n] <= '9') || m[n] == '-')) {
		n++;
	}
	if (n > 0u && m[n] == '\0') {
		memcpy(model, m, n + 1u);
	}
}

// Update mode runs before the storage mounts: the write window becomes the staging blocks for the rest of this power-on
static bool stage_begin(void)
{
	read_model();
	nand_store_lock();
	nand.write_first = (uint16_t)(D890UV_NAND_STAGE_FIRST / BLOCK_BYTES);
	nand.write_blocks = (uint16_t)((D890UV_NAND_STAGE_END + BLOCK_BYTES - 1u) / BLOCK_BYTES - nand.write_first);
	nand_store_unlock();
	return nand_store_ready();
}

// A block with the factory's bad mark is refused before the erase would hide the mark
static bool stage_erase(uint32_t addr)
{
	bool bad = true;

	nand_store_lock();
	bool ok = nand_store_ready() && spi_nand_block_bad(&nand, addr / BLOCK_BYTES, &bad) && !bad &&
		  spi_nand_erase(&nand, addr / BLOCK_BYTES) == SPI_NAND_DONE;
	nand_store_unlock();
	return ok;
}

static bool stage_program(uint32_t addr, const uint8_t *data)
{
	const spi_nand_chunk_t chunk = { 0, 4096, data };

	nand_store_lock();
	bool ok = nand_store_ready() && spi_nand_program(&nand, addr / 4096u, SPI_NAND_NO_PAGE, &chunk, 1) == SPI_NAND_DONE;
	nand_store_unlock();
	return ok;
}

// PTT and PF3 at power-on, the radio's documented update keys. The identity is the one the radio's update tools
// expect
const hal_app_update_t d890uv_app_update = {
	.keys = 1u << KEY_PTT | 1u << KEY_PF3,
	.model = model,
	.version = "V100",
	.first = D890UV_NAND_STAGE_FIRST,
	.end = D890UV_NAND_STAGE_END,
	.block_size = BLOCK_BYTES,
	.page_size = 4096,
	.page_buf = stage_page,
	.begin = stage_begin,
	.erase = stage_erase,
	.program = stage_program,
};
#endif
