// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// GD-77 data flash: an SPI NOR chip on PTE4 (MOSI), PTE5 (SCK), PTE6 (MISO) with its chip select on PTA19, reached
// through gd77_nor_bus (docs/spec/hardware-gd77.md 6.2). The core gets the chip with the map of storage_gd77.c: RadioFoundry's
// settings, journal and codeplug images from the second megabyte up. Every erase and program below 1 MB is refused
// here, whatever asks for it, so the radio's own data and factory header stay as they are. One mutex serializes every
// transaction once the scheduler runs.
#include "gd77.h"
#include "storage_gd77.h"
#include "flash/spi_nor/spi_nor.h"
#include "FreeRTOS.h"
#include "semphr.h"
#include "task.h"
#include <string.h>

static spi_nor_t nor = { .bus = &gd77_nor_bus, .fast_read = true };
static SemaphoreHandle_t lock;
static bool probed;
static uint32_t refusals;
static bool one_mb;	// a 1 MB part: the codeplug in the radio's own places, the EEPROM in the flash space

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

static void first_start(void);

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
	one_mb = probed && m == NULL && nor.size == GD77_1MB_NOR_SIZE;
	if (one_mb) {
		m = gd77_storage_map_1mb();
	}
	gd77_flash.size = m == NULL ? 0 : one_mb ? GD77_1MB_SIZE : nor.size;
	gd77_flash.map = m;
	gd77_flash.first_start = one_mb ? first_start : NULL;	// a larger part's areas are RadioFoundry's own
	return m != NULL;
}

bool gd77_flash_one_mb(void)
{
	return one_mb;
}

// The CPS's EEPROM writes (board.c), straight to the EEPROM as the open firmware writes it: anywhere but RadioFoundry's
// codeplug settings area, which only the core writes (through the journal, codeplug-settings.md)
bool gd77_cps_eeprom_write(uint32_t addr, const void *buf, uint32_t len)
{
	if (!one_mb || len == 0 || addr >= GD77_EEPROM_SIZE || len > GD77_EEPROM_SIZE - addr ||
	    (addr < GD77_EE_KV_AREA + 0x1000u && GD77_EE_KV_AREA < addr + len)) {
		return false;
	}
	return gd77_eeprom_write(addr, buf, len);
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

static bool rd(uint32_t addr, void *buf, uint32_t len)
{
	if (gd77_flash.size == 0) {
		return false;
	}
	if (!one_mb) {
		return gd77_flash_raw_read(addr, buf, len);
	}
	// The 1 MB space: NOR below the window, EEPROM above it; a read across the boundary in two pieces
	uint8_t *p = buf;
	if (addr < GD77_1MB_EE_WINDOW && len > GD77_1MB_EE_WINDOW - addr) {
		uint32_t n = GD77_1MB_EE_WINDOW - addr;
		if (!gd77_flash_raw_read(addr, p, n)) {
			return false;
		}
		addr += n;
		p += n;
		len -= n;
	}
	if (addr < GD77_1MB_EE_WINDOW) {
		return gd77_flash_raw_read(addr, p, len);
	}
	return addr + len <= GD77_1MB_SIZE && gd77_eeprom_read(addr - GD77_1MB_EE_WINDOW, p, len);
}

static bool writable(uint32_t addr, uint32_t len)
{
	bool ok = one_mb ? gd77_storage_writable_1mb(addr, len) : gd77_storage_writable(addr, len, nor.size);
	if (gd77_flash.size == 0 || !ok) {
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
	if (one_mb && addr >= GD77_1MB_EE_WINDOW) {
		return gd77_eeprom_write(addr - GD77_1MB_EE_WINDOW, buf, len);
	}
	take();
	bool ok = spi_nor_program(&nor, addr, buf, len);
	give();
	return ok;
}

static bool er(uint32_t addr)
{
	addr &= ~(SPI_NOR_SECTOR_SIZE - 1u);
	if (!writable(addr, SPI_NOR_SECTOR_SIZE)) {
		return false;
	}
	if (one_mb && addr >= GD77_1MB_EE_WINDOW) {
		// The EEPROM has no erase: 0xFF written over the sector, a page at a time, the pages already blank skipped
		static uint8_t page[GD77_EEPROM_PAGE];
		uint32_t ee = addr - GD77_1MB_EE_WINDOW;
		for (uint32_t o = 0; o < SPI_NOR_SECTOR_SIZE; o += GD77_EEPROM_PAGE) {
			if (!gd77_eeprom_read(ee + o, page, sizeof(page))) {
				return false;
			}
			bool blank = true;
			for (uint32_t i = 0; i < sizeof(page); i++) {
				blank = blank && page[i] == 0xFFu;
			}
			if (!blank) {
				memset(page, 0xFF, sizeof(page));
				if (!gd77_eeprom_write(ee + o, page, sizeof(page))) {
					return false;
				}
			}
		}
		return true;
	}
	take();
	bool ok = spi_nor_erase_sector(&nor, addr);
	give();
	return ok;
}

// RadioFoundry's first start on a 1 MB part (hal_flash_t.first_start; storage_gd77.h): what it doesn't read set blank,
// NOR sector by sector and the EEPROM page by page, the parts already blank skipped. The green LED blinks meanwhile (a
// radio as it came takes some 20 s, with the screen still empty). The writable guard keeps the calibration whatever
static void blink(void)
{
	static bool on;
	on = !on;
	board.power->led(LED_GREEN, on);
}

static bool nor_blank(uint32_t addr, uint32_t len)
{
	static uint8_t buf[256];
	for (uint32_t o = 0; o < len; o += sizeof(buf)) {
		if (!gd77_flash_raw_read(addr + o, buf, sizeof(buf))) {
			return false;
		}
		for (uint32_t i = 0; i < sizeof(buf); i++) {
			if (buf[i] != 0xFFu) {
				return false;
			}
		}
	}
	return true;
}

static void first_start(void)
{
	uint8_t h[3];
	gd77_iddb_kind_t iddb = gd77_flash_raw_read(GD77_1MB_IDDB1, h, sizeof(h)) ? gd77_iddb_kind(h) : GD77_IDDB_NONE;
	for (uint32_t a = 0; a < GD77_1MB_NOR_SIZE; a += SPI_NOR_SECTOR_SIZE) {
		if (!gd77_first_start_keeps_sector(a, iddb) && !nor_blank(a, SPI_NOR_SECTOR_SIZE)) {
			blink();
			(void)er(a);
		}
	}
	static uint8_t page[GD77_EEPROM_PAGE], ff[GD77_EEPROM_PAGE];
	memset(ff, 0xFF, sizeof(ff));
	uint32_t s, e;
	for (uint8_t i = 0; gd77_first_start_ee_range(i, &s, &e); i++) {
		while (s < e) {
			// To the page's end or the range's: a write stays within one page
			uint32_t n = GD77_EEPROM_PAGE - (s % GD77_EEPROM_PAGE);
			n = n < e - s ? n : e - s;
			if (gd77_eeprom_read(s, page, n) && memcmp(page, ff, n) != 0) {
				blink();
				(void)gd77_eeprom_write(s, ff, n);
			}
			s += n;
		}
	}
	board.power->led(LED_GREEN, false);
}

hal_flash_t gd77_flash = {
	.init = init,
	.size = 0,		// set by init: the part's size when RadioFoundry's areas fit, else 0
	.erase_size = SPI_NOR_SECTOR_SIZE,
	.read = rd,
	.write = wr,
	.erase = er,
	.map = NULL,		// set by init (storage_gd77.c)
	.first_start = NULL,	// set by init: a 1 MB part only
};
