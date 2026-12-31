// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// DB25-D PRO SPI NAND: Kioxia TC58CVG1S3HRAIJ (2 Gbit) on SPI0, chip select PTA18 by GPIO, set up as the stock firmware
// does (docs/spec/hardware-db25d.md 3.2, 6.5). The factory calibration copy is read at boot; with CONFIG_NAND_STORAGE
// the core's storage and the ID database live in RadioFoundry's own block ranges (6.6), the only blocks the driver will
// program or erase. The locking and the storage are shared (drivers/flash/nand_store); this file is the wiring, the
// geometry and the map.
#include "db25d.h"
#include "config.h"
#include "pins.h"
#include "platform.h"

#define DIPLEX1_SPI0		(0x3Fu << 3)	// SPI0 SCLK / MOSI / MISO to the SPI master (0 = peripheral)
#define SPI0_BAUDR		4u		// APB / 4: 21 MHz at RadioFoundry's 84 MHz, 9 MHz at the loader's 36 (the chip takes 133)

static void chip_select(bool active)
{
	hrc_ssi_select(SPI0_BASE, active);
	hrc_pin_write(PIN_NAND_CS, !active);
}

static bool xfer(const uint8_t *tx, uint8_t *rx, uint32_t len)
{
	return hrc_ssi_xfer(SPI0_BASE, tx, rx, len);
}

static const spi_bus_t bus = { .select = chip_select, .xfer = xfer };
// 2 KB pages with 64 spare bytes while the on-die ECC is on (its default), 64 pages per block. The radios carry
// either a 1 Gbit NAND (1024 blocks, the 98 C2 seen on the owner's radio) or a 2 Gbit one (2048), so the count here
// is the smaller: spi_nand_blocks_of raises it for a part it knows, and a part it doesn't keeps the safe figure
// rather than one that would put our block range past the end of the chip (db25d.h, hardware-db25d.md 6.6)
static spi_nand_t nand = {
	.bus = &bus,
	.page_size = 2048,
	.spare_size = 64,
	.pages_per_block = 64,
	.blocks = 1024,
#if CONFIG_NAND_STORAGE
	// Feature 0xB0: ECC on, high speed read off (the internal data move needs it off, and random page reads are
	// faster without it), block protection commands off. Every block locked (0xA0 = 0x38) except during a program
	// or erase. Writes only in RadioFoundry's range
	.config = 0x10,
	.lock_all = 0x38,
	.write_from_top = DB25D_NAND_FROM_TOP,	// the store sets write_first from the part fitted (db25d.h)
	.write_blocks = DB25D_NAND_IDDB_BLOCKS + DB25D_NAND_RFOUNDRY_BLOCKS,
#endif
};

#if CONFIG_NAND_STORAGE
// The logical device (hardware-db25d.md 6.6), laid out as the STM32 radios' SPI NOR so the open-firmware codeplug
// images sit at the addresses the core's defaults use: the 64 KB "EEPROM" image at 0, the settings ring and the
// sector journal in the gap after it, the 1 MB "flash" image at 0x20000 and the ID database's range right after it (the
// image's end), then the native codeplug and the staging area. The sector layer holds all but the ID database's range:
// its addresses from 0x120000 show above that range (EXT_END), so what it held before the range existed stays where it
// was. The factory calibration is read only (it stays in its factory NAND page), so there is no calibration window
#define SECTORS		(0x260000u / NAND_SECTORS_SECTOR)
#define EXT		0x120000u					// where the ID database's range starts
#define EXT_SIZE	((uint32_t)DB25D_NAND_IDDB_LOGICAL * 64u * NAND_BLOCKS_PAGE)
#define EXT_END		(EXT + EXT_SIZE)

// Without the ID database's range (it didn't mount) nand_store ends the image at EXT
static const hal_flash_map_t map = {
	.settings_addr = 0x011000u,
	.settings_size = 0x008000u,	// 8 sectors
	.journal_addr = 0x019000u,	// 2 sectors
	.openfw_eeprom = 0x000000u,
	.openfw_flash = 0x020000u,
	.openfw_end = 0x1120000u,	// EXT_END
	.calibration_addr = 0,
	.calibration_size = 0,
	.native_addr = 0x1120000u,	// the sector layer's 0x120000
	.native_size = 0x100000u,
	.staging_addr = 0x1220000u,	// its 0x220000
	.staging_size = CONFIG_SATELLITE_TLE ? 0x03D000u : 0x040000u,
	.satellite_addr = CONFIG_SATELLITE_TLE ? 0x125D000u : 0u,	// its 0x25D000: 3 sectors, from staging's end
	.satellite_size = CONFIG_SATELLITE_TLE ? 0x003000u : 0u,
};
_Static_assert(EXT_END == 0x1120000u, "the map's literals (tools/boards.py reads them) follow EXT_END");
_Static_assert(0x1120000u == EXT_END && 0x1220000u == EXT_END + 0x100000u && 0x125D000u == EXT_END + 0x13D000u,
	       "native, staging and satellite sit at the sector layer's 0x120000, 0x220000 and 0x25D000, shifted by the range");

// The sector layer's RAM: 2 bytes per sector, 6 per block (1408 bytes)
static uint16_t sector_map[SECTORS];
static uint8_t block_live[DB25D_NAND_RFOUNDRY_BLOCKS];
static uint8_t block_flags[DB25D_NAND_RFOUNDRY_BLOCKS];
static uint32_t block_order[DB25D_NAND_RFOUNDRY_BLOCKS];
// The ID database's: 2 bytes per logical block, 1 per physical
static uint16_t ext_map[DB25D_NAND_IDDB_LOGICAL];
static uint8_t ext_flags[DB25D_NAND_IDDB_BLOCKS];
// A database sent in pieces smaller than a page (TFTP: 512 bytes) fills a page here, not one block copy per piece
static uint8_t ext_page[NAND_BLOCKS_PAGE];
#endif

static const nand_store_cfg_t store = {
	.nand = &nand,
#if CONFIG_NAND_STORAGE
	.map = &map,
	.sectors = SECTORS,
	.sector_map = sector_map,
	.block_live = block_live,
	.block_flags = block_flags,
	.block_order = block_order,
	.ext_blocks = DB25D_NAND_IDDB_BLOCKS,
	.ext_logical = DB25D_NAND_IDDB_LOGICAL,
	.ext_addr = EXT,
	.ext_map = ext_map,
	.ext_flags = ext_flags,
	.ext_page_buf = ext_page,
#endif
};

bool db25d_nand_init(void)
{
	hrc_pin_out(PIN_NAND_CS, true);
	IO_DIPLEX1 &= ~DIPLEX1_SPI0;
	hrc_ssi_init(SPI0_BASE, SPI0_BAUDR);
	// The IAP loader has run long past the chip's power-up; the probe resets it and waits until it's ready
	bool ready = nand_store_init(&store);
	uint8_t id[SPI_NAND_UID_LEN];
	nand_store_lock();
	if (ready && spi_nand_read_uid(&nand, id)) {
		hrc_chip_set_uid(id, sizeof(id));	// the radio's UID (INFO_CHIP): the SoC has none we can read
	}
	nand_store_unlock();
	return ready;
}

uint16_t db25d_nand_first_block(void)
{
	return nand.write_first;
}

uint32_t db25d_nand_corrected(void)
{
	return nand.corrected;
}

bool db25d_nand_read_factory(uint32_t addr, void *buf, uint32_t len)
{
	// A radio without the map keeps its calibration page at the plain address (hardware-db25d.md 6.5)
	return nand_store_read_lut(addr, buf, len, true);
}
