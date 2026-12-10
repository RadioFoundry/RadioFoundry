// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// GD-77 data flash: an SPI NOR chip on PTE4 (MOSI), PTE5 (SCK), PTE6 (MISO) with its chip select on PTA19, reached
// through gd77_nor_bus (docs/spec/hardware-gd77.md 6.2). The core gets the chip with the map of storage_gd77.c: RadioFoundry's
// settings, journal and codeplug images from the second megabyte up, or on a 1 MB part a window over the open
// firmware's codeplug in the EEPROM and the NOR, read only but for the settings ring in the EEPROM's top (storage_gd77.h),
// unless built with codeplug writes in place. Every erase and program of the NOR below 1 MB is refused here, whatever
// asks for it (with codeplug writes in place: but for J1 and the codeplug's sectors), so the radio's own data and
// factory header stay as they are. One mutex serializes every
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
	gd77_inplace_set_writes(false);		// gd77_flash_late_init decides, once the EEPROM is up
	gd77_flash.write = inplace ? wr_inplace : wr;
	gd77_flash.erase = inplace ? er_inplace : er;
	gd77_flash.map = m;
	return m != NULL;
}

uint32_t gd77_flash_jedec(void)
{
	return probed ? ((uint32_t)nor.manufacturer << 16) | nor.device : 0;
}

bool gd77_flash_status(uint8_t *s1, uint8_t *s2)
{
	if (!probed) {
		return false;
	}
	take();
	bool ok = spi_nor_status(&nor, 1, s1) && spi_nor_status(&nor, 2, s2);
	give();
	return ok;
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
		// The journal too (writes on): J0 from the EEPROM, J1 from the NOR. Read as erased, J1's copy failed its
		// check after every program and no codeplug write got through (radio, 2026-12-10)
		bool ok = true;
		switch (gd77_inplace_read_from(&piece)) {
		case GD77_READ_EEPROM: ok = gd77_eeprom_read(piece.addr, p, piece.len); break;
		case GD77_READ_NOR: ok = gd77_flash_raw_read(piece.addr, p, piece.len); break;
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

// A codeplug range of the EEPROM image takes new bytes: only those that change are written, in runs, and every one of
// them must be a codeplug byte (else nothing more is written). No erase needed: an EEPROM takes any bits
static bool eeprom_merge(uint32_t ee, const uint8_t *p, uint32_t len)
{
	uint8_t old[GD77_EEPROM_PAGE];
	for (uint32_t off = 0; off < len; off += GD77_EEPROM_PAGE) {
		uint32_t n = len - off < GD77_EEPROM_PAGE ? len - off : GD77_EEPROM_PAGE;
		if (!gd77_eeprom_read(ee + off, old, n)) {
			return false;
		}
		for (uint32_t i = 0; i < n; i++) {
			if (old[i] != p[off + i] && !gd77_eeprom_codeplug_byte(ee + off + i)) {
				refusals++;
				return false;
			}
		}
		for (uint32_t i = 0; i < n; ) {
			if (old[i] == p[off + i]) {
				i++;
				continue;
			}
			uint32_t k = i;
			while (k < n && old[k] != p[off + k]) {
				k++;
			}
			if (!gd77_eeprom_write(ee + off + i, p + off + i, k - i)) {
				return false;
			}
			i = k;
		}
	}
	return true;
}

static bool nor_program(uint32_t a, const void *buf, uint32_t len)
{
	if (!gd77_nor_inplace_writable(a, len)) {
		refusals++;
		return false;
	}
	take();
	bool ok = spi_nor_program(&nor, a, buf, len);
	give();
	return ok;
}

static bool nor_erase(uint32_t a)
{
	if (!gd77_nor_inplace_writable(a, SPI_NOR_SECTOR_SIZE)) {
		refusals++;
		return false;
	}
	take();
	bool ok = spi_nor_erase_sector(&nor, a);
	give();
	return ok;
}

// The window's writable pieces (storage_gd77.h): the settings ring and J0 are EEPROM, a program writes the bytes as
// given (the core only programs erased bytes there), an erase writes 0xFF over the sector. The EEPROM driver writes
// page by page and lets go of the bus between pages, so the AT1846S on the same bus waits at most one page cycle
// (about 5 ms). With codeplug writes on, the codeplug in the EEPROM takes the changed bytes (eeprom_merge) and its
// erase leaves it as it is; J1 and the codeplug in the NOR are erased and programmed as NOR
static bool wr_inplace(uint32_t addr, const void *buf, uint32_t len)
{
	gd77_inplace_piece_t piece;
	if (gd77_flash.size == 0 || !gd77_inplace_writable(addr, len) ||
	    !gd77_inplace_piece(addr, len, nor.size, &piece) || piece.len != len) {
		refusals++;
		return false;
	}
	switch (piece.kind) {
	case GD77_INPLACE_IS_SETTINGS:
	case GD77_INPLACE_IS_JOURNAL0: return gd77_eeprom_write(piece.addr, buf, len);
	case GD77_INPLACE_IS_EEPROM: return eeprom_merge(piece.addr, buf, len);
	case GD77_INPLACE_IS_JOURNAL1:
	case GD77_INPLACE_IS_NOR: return nor_program(piece.addr, buf, len);
	default: refusals++; return false;
	}
}

static bool er_inplace(uint32_t addr)
{
	uint8_t erased[GD77_EEPROM_PAGE];
	uint32_t base = addr & ~(SPI_NOR_SECTOR_SIZE - 1u);
	gd77_inplace_piece_t piece;
	if (!gd77_inplace_writable(base, SPI_NOR_SECTOR_SIZE) ||
	    !gd77_inplace_piece(base, SPI_NOR_SECTOR_SIZE, nor.size, &piece) || piece.len != SPI_NOR_SECTOR_SIZE) {
		refusals++;
		return false;
	}
	switch (piece.kind) {
	case GD77_INPLACE_IS_EEPROM: return true;
	case GD77_INPLACE_IS_JOURNAL1:
	case GD77_INPLACE_IS_NOR: return nor_erase(piece.addr);
	case GD77_INPLACE_IS_SETTINGS:
	case GD77_INPLACE_IS_JOURNAL0: break;
	default: refusals++; return false;
	}
	memset(erased, 0xFF, sizeof(erased));
	bool ok = true;
	for (uint32_t a = 0; ok && a < SPI_NOR_SECTOR_SIZE; a += GD77_EEPROM_PAGE) {
		ok = gd77_eeprom_write(piece.addr + a, erased, GD77_EEPROM_PAGE);
	}
	return ok;
}

#if CONFIG_GD77_CODEPLUG_WRITE
static uint32_t le32(const uint8_t *b)
{
	return (uint32_t)b[0] | ((uint32_t)b[1] << 8) | ((uint32_t)b[2] << 16) | ((uint32_t)b[3] << 24);
}
#endif

// After the EEPROM is up, before storage_init: codeplug writes in place go on (CONFIG_GD77_CODEPLUG_WRITE) only with
// no open-firmware rewrite pending (its copy at NOR 0x00D000 is J1's place) and J0 erased or holding the core's
// journal (else someone else's data is there)
void gd77_flash_late_init(void)
{
	gd77_inplace_set_writes(false);
#if CONFIG_GD77_CODEPLUG_WRITE
#if defined(K22F_BOOT_GUARD)
	if (k22f_reset_cause() & ((1u << 5) | (1u << 9) | (1u << 10))) {
		return;		// bench build: see platform/k22f/main.c
	}
#endif
	uint8_t b[GD77_EEPROM_PAGE];
	if (!gd77_storage_inplace(gd77_flash.map) || !gd77_eeprom_present() ||
	    !gd77_eeprom_read(GD77_REWRITE_PTR, b, 4) || (le32(b) != 0 && le32(b) != 0xFFFFFFFFu) ||
	    !gd77_eeprom_read(GD77_EEPROM_JOURNAL, b, sizeof(b))) {
		return;
	}
	bool ours = le32(b) == 0x4C4E4A4Fu || le32(b) == 0x324E4A4Fu;	// "OJNL", "OJN2" (core/storage/storage.c)
	for (uint32_t a = 0; !ours && a < SPI_NOR_SECTOR_SIZE; a += sizeof(b)) {
		if (!gd77_eeprom_read(GD77_EEPROM_JOURNAL + a, b, sizeof(b))) {
			return;
		}
		for (unsigned i = 0; i < sizeof(b); i++) {
			if (b[i] != 0xFF) {
				return;
			}
		}
	}
	gd77_inplace_set_writes(true);
#endif
}

bool gd77_flash_codeplug_writes(void)
{
	return gd77_inplace_writes();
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
