// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// GD-88 SPI NAND: a TC58-family chip on SPI0 of each SoC, chip select PTA18 by GPIO.
// The factory data (the calibration page) is read through the block map in block 0 (spi-nand-lut.md).
// The factory calibration copy is read at boot; with CONFIG_NAND_STORAGE the core's storage lives in RadioFoundry's own block
// range (GD88_NAND_IDDB_FIRST on), the only blocks the driver will program or erase. The locking and the storage are
// shared (drivers/flash/nand_store); this file is the wiring and the geometry, and SoC A's flash_gd88.c the storage's map.
// The geometry is the TC58CVG1S3HRAIJ's (2 Gbit, 2 KB pages, 64 pages a block), as in hardware-db25d.md: A's chip
// answers ID 98 EB, that part, and keeps the settings.
#include "gd88_rf.h"
#include "config.h"
#include "platform.h"
#include "flash/spi_nand/spi_nand_lut.h"

#define DIPLEX1_SPI0		(0x3Fu << 3)	// SPI0 SCLK / MOSI / MISO to the SPI master (0 = peripheral)
#define GD88_NAND_BLOCKS	2048u
#define SPI0_BAUDR		4u		// APB / 4: 21 MHz at RadioFoundry's 84 MHz, 9 MHz at the loader's 36 (the chip takes 133)

static void chip_select(bool active)
{
	hrc_ssi_select(SPI0_BASE, active);
	hrc_pin_write(GD88_PIN_NAND_CS, !active);
}

static bool xfer(const uint8_t *tx, uint8_t *rx, uint32_t len)
{
	return hrc_ssi_xfer(SPI0_BASE, tx, rx, len);
}

static const spi_bus_t bus = { .select = chip_select, .xfer = xfer };
// 2 KB pages with 64 spare bytes while the on-die ECC is on (its default), 64 pages per block, 2048 blocks
spi_nand_t gd88_nand = {
	.bus = &bus,
	.page_size = 2048,
	.spare_size = 64,
	.pages_per_block = 64,
	.blocks = 2048,			// GD88_NAND_BLOCKS, a literal for tools/boards.py (the NAND's size)
#if CONFIG_NAND_STORAGE
	// Feature 0xB0: ECC on, high speed read off (the internal data move needs it off, and random page reads are
	// faster without it), block protection commands off. Every block locked (0xA0 = 0x38) except during a program
	// or erase. Writes only in RadioFoundry's ranges: the ID database's, and the sectors' right after it
	.config = 0x10,
	.lock_all = 0x38,
	.write_first = GD88_NAND_IDDB_FIRST,
	.write_blocks = GD88_NAND_IDDB_BLOCKS + GD88_NAND_RFOUNDRY_BLOCKS,
#endif
};
#if CONFIG_NAND_STORAGE
_Static_assert(GD88_NAND_IDDB_FIRST + GD88_NAND_IDDB_BLOCKS == GD88_NAND_RFOUNDRY_FIRST,
	       "the write window is one run of blocks: the ID database's range right below the sectors'");
#endif

bool gd88_nand_init(const nand_store_cfg_t *store)
{
	hrc_pin_out(GD88_PIN_NAND_CS, true);
	IO_DIPLEX1 &= ~DIPLEX1_SPI0;
	hrc_ssi_init(SPI0_BASE, SPI0_BAUDR);
	// The IAP loader has run long past the chip's power-up; the probe resets it and waits until it's ready
	bool ready = nand_store_init(store);
	uint8_t id[SPI_NAND_UID_LEN];
	nand_store_lock();
	if (ready && spi_nand_read_uid(&gd88_nand, id)) {
		hrc_chip_set_uid(id, sizeof(id));	// the radio's UID (INFO_CHIP, the reboot token): the SoC has none we can read
	}
	nand_store_unlock();
	return ready;
}

uint32_t gd88_nand_corrected(void)
{
	return gd88_nand.corrected;
}

bool gd88_nand_read_factory(uint32_t addr, void *buf, uint32_t len)
{
	// Sized for the largest part spi_nand_blocks_of knows: the chip's block count comes from its ID at start-up
	static uint8_t table[SPI_NAND_LUT_LEN(4096u)];
	const uint32_t block = (uint32_t)gd88_nand.page_size * gd88_nand.pages_per_block;
	const uint32_t n = SPI_NAND_LUT_LEN(gd88_nand.blocks);
	uint32_t phys;
	if (addr % block + len > block || n > sizeof table || !nand_store_read(0, table, n)
	    || !spi_nand_lut_map(table, n, gd88_nand.blocks, addr / block, &phys)) {
		return false;
	}
	return nand_store_read(phys * block + addr % block, buf, len);
}
