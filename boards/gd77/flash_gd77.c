// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// GD-77 data flash: an SPI NOR chip on PTE4 (MOSI), PTE5 (SCK), PTE6 (MISO) with its chip select on PTA19, reached
// through gd77_nor_bus (docs/spec/hardware-gd77.md 6.2). The core gets the chip with the map of storage_gd77.c: RadioFoundry's
// settings, journal and codeplug images from the second megabyte up, or on a 1 MB part a window over the open
// firmware's codeplug in the EEPROM and the NOR, read only but for the settings ring in the EEPROM's top (storage_gd77.h).
// Every erase and program of the NOR below 1 MB is refused
// here, whatever asks for it, so the radio's own data and factory header stay as they are. One mutex serializes every
// transaction once the scheduler runs.
#include <string.h>
#include "gd77.h"
#include "storage_gd77.h"
#include "flash/spi_nor/spi_nor.h"
#include "FreeRTOS.h"
#include "semphr.h"
#include "task.h"

static spi_nor_t nor = { .bus = &gd77_nor_bus, .fast_read = true };
static SemaphoreHandle_t lock;
static bool probed;
static uint32_t refusals;
static bool wr(uint32_t addr, const void *buf, uint32_t len);
static bool er(uint32_t addr);
static bool wr_inplace(uint32_t addr, const void *buf, uint32_t len);
static bool er_inplace(uint32_t addr);

static void take(void)
{
	if (lock != NULL && xTaskGetSchedulerState() == taskSCHEDULER_RUNNING) {
		xSemaphoreTake(lock, portMAX_DELAY);
	}
}

static void give(void)
{
	if (lock != NULL && xTaskGetSchedulerState() == taskSCHEDULER_RUNNING) {
		xSemaphoreGive(lock);
	}
}

// A part too small for RadioFoundry's areas (or of unknown size) is still read for the diagnostics, but the core sees no flash
static bool init(void)
{
	if (lock == NULL) {
		lock = xSemaphoreCreateMutex();
	}
	take();
	probed = spi_nor_probe(&nor);
	give();
	const hal_flash_map_t *m = probed ? gd77_storage_map(nor.size) : NULL;
	bool inplace = gd77_storage_inplace(m);
	gd77_flash.size = m == NULL ? 0 : inplace ? GD77_INPLACE_END : nor.size;
	// The window writes only its settings ring (in the EEPROM); the codeplug in it stays read only
	gd77_flash.write = inplace ? wr_inplace : wr;
	gd77_flash.erase = inplace ? er_inplace : er;
	gd77_flash.map = m;
	return m != NULL;
}

uint32_t gd77_flash_jedec(void)
{
	return probed ? ((uint32_t)nor.manufacturer << 16) | nor.device : 0;
}

uint32_t gd77_flash_refusals(void)
{
	return refusals;
}

bool gd77_flash_raw_read(uint32_t addr, void *buf, uint32_t len)
{
	if (!probed || nor.size == 0 || addr >= nor.size || len > nor.size - addr) {
		return false;
	}
	take();
	bool ok = spi_nor_read(&nor, addr, buf, len);
	give();
	return ok;
}

// On a 1 MB part the core's addresses are the read-only window over the open firmware's codeplug (storage_gd77.h)
static bool rd_inplace(uint32_t addr, void *buf, uint32_t len)
{
	uint8_t *p = buf;
	gd77_inplace_piece_t piece;
	while (len > 0) {
		if (!gd77_inplace_piece(addr, len, nor.size, &piece)) {
			return false;
		}
		bool ok = true;
		switch (piece.kind) {
		case GD77_INPLACE_IS_EEPROM:
		case GD77_INPLACE_IS_SETTINGS: ok = gd77_eeprom_read(piece.addr, p, piece.len); break;
		case GD77_INPLACE_IS_NOR: ok = gd77_flash_raw_read(piece.addr, p, piece.len); break;
		default: memset(p, 0xFF, piece.len); break;
		}
		if (!ok) {
			return false;
		}
		addr += piece.len;
		p += piece.len;
		len -= piece.len;
	}
	return true;
}

static bool rd(uint32_t addr, void *buf, uint32_t len)
{
	if (gd77_flash.size == 0) {
		return false;
	}
	return gd77_storage_inplace(gd77_flash.map) ? rd_inplace(addr, buf, len) : gd77_flash_raw_read(addr, buf, len);
}

static bool writable(uint32_t addr, uint32_t len)
{
	if (gd77_flash.size == 0 || !gd77_storage_writable(addr, len, nor.size)) {
		refusals++;
		return false;
	}
	return true;
}

static bool wr(uint32_t addr, const void *buf, uint32_t len)
{
	if (!writable(addr, len)) {
		return false;
	}
	take();
	bool ok = spi_nor_program(&nor, addr, buf, len);
	give();
	return ok;
}

static bool er(uint32_t addr)
{
	if (!writable(addr & ~(SPI_NOR_SECTOR_SIZE - 1u), SPI_NOR_SECTOR_SIZE)) {
		return false;
	}
	take();
	bool ok = spi_nor_erase_sector(&nor, addr);
	give();
	return ok;
}

// The window's settings ring is EEPROM: a program writes the bytes as given (the core only programs erased slots), an
// erase writes 0xFF over the sector. The EEPROM driver writes page by page and lets go of the bus between pages, so the
// AT1846S on the same bus waits at most one page cycle (about 5 ms) during a save
static bool wr_inplace(uint32_t addr, const void *buf, uint32_t len)
{
	gd77_inplace_piece_t piece;
	if (gd77_flash.size == 0 || !gd77_inplace_writable(addr, len) ||
	    !gd77_inplace_piece(addr, len, nor.size, &piece) || piece.kind != GD77_INPLACE_IS_SETTINGS ||
	    piece.len != len) {
		refusals++;
		return false;
	}
	return gd77_eeprom_write(piece.addr, buf, len);
}

static bool er_inplace(uint32_t addr)
{
	uint8_t erased[GD77_EEPROM_PAGE];
	memset(erased, 0xFF, sizeof(erased));
	uint32_t base = addr & ~(SPI_NOR_SECTOR_SIZE - 1u);
	if (!gd77_inplace_writable(base, SPI_NOR_SECTOR_SIZE)) {
		refusals++;
		return false;
	}
	bool ok = true;
	for (uint32_t a = base; ok && a < base + SPI_NOR_SECTOR_SIZE; a += GD77_EEPROM_PAGE) {
		ok = wr_inplace(a, erased, GD77_EEPROM_PAGE);
	}
	return ok;
}

hal_flash_t gd77_flash = {
	.init = init,
	.size = 0,		// set by init: the part's size when RadioFoundry's areas fit, else 0
	.erase_size = SPI_NOR_SECTOR_SIZE,
	.read = rd,
	.write = wr,
	.erase = er,
	.map = NULL,		// set by init (storage_gd77.c)
};
