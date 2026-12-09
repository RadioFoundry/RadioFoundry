// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// GD-77 EEPROM: a 24C512-class part at 0x50 on I2C bus A, shared with the AT1846S (docs/spec/hardware-gd77.md 6.3).
// RadioFoundry reads the radio's own logical codeplug space and, if the data flash has none, the factory calibration (6.4). Reads go in 64-byte
// transactions so the AT1846S never waits long for the bus.
#include "gd77.h"
#include "storage_gd77.h"
#include "cal_blocks_gd77.h"
#include "flash/i2c_eeprom/i2c_eeprom.h"

static bool ee_bus_write(void *ctx, uint8_t addr7, const uint8_t *data, size_t n)
{
	(void)ctx;
	return i2c_a_write(addr7, data, (uint32_t)n);
}

static bool ee_bus_write_read(void *ctx, uint8_t addr7, const uint8_t *w, size_t wn, uint8_t *r, size_t rn)
{
	(void)ctx;
	return i2c_a_write_read(addr7, w, (uint32_t)wn, r, (uint32_t)rn);
}

static const i2c_bus_t bus = { .write = ee_bus_write, .write_read = ee_bus_write_read, .ctx = NULL };

static const i2c_eeprom_t eeprom = {
	.bus = &bus,
	.addr7 = GD77_EEPROM_ADDR7,
	.size = GD77_EEPROM_SIZE,
	.page = GD77_EEPROM_PAGE,
	.write_ms = GD77_EEPROM_WRITE_MS,
	.ack_poll = true,
	.read_chunk = 64,
};

static bool present;

bool gd77_eeprom_read(uint32_t addr, void *buf, uint32_t len)
{
	return i2c_eeprom_read(&eeprom, addr, buf, len);
}

// Only the 1 MB storage layout writes (flash_gd77.c): the codeplug's EEPROM image and the journal
bool gd77_eeprom_write(uint32_t addr, const void *buf, uint32_t len)
{
	return i2c_eeprom_write(&eeprom, addr, buf, len);
}

bool gd77_eeprom_present(void)
{
	return present;
}

// The blocks' addresses are the EEPROM's (GD77_CAL_*_ADDR); with ctx set (the sector's address) they are read at the
// same offsets from that data flash calibration sector instead (hardware-gd77.md 6.4)
static bool cal_read(void *ctx, uint32_t addr, void *buf, uint32_t len)
{
	if (ctx != NULL) {
		return gd77_flash_raw_read(*(const uint32_t *)ctx + (addr - GD77_CAL_UHF_ADDR), buf, len);
	}
	return gd77_eeprom_read(addr, buf, len);
}

static bool cal_none_ok(void)
{
	return gd77_cal_state(GD77_CAL_UHF) != CAL_BLOCK_OK && gd77_cal_state(GD77_CAL_VHF) != CAL_BLOCK_OK;
}

bool gd77_logical_read(uint32_t logical, void *buf, uint32_t len)
{
	uint8_t *p = buf;
	gd77_logical_piece_t piece;
	while (len > 0) {
		if (!gd77_logical_piece(logical, len, &piece)) {
			return false;
		}
		bool ok = piece.eeprom ? gd77_eeprom_read(piece.addr, p, piece.len) :
					 gd77_flash_raw_read(piece.addr, p, piece.len);
		if (!ok) {
			return false;
		}
		logical += piece.len;
		p += piece.len;
		len -= piece.len;
	}
	return true;
}

// After the bus lock exists; before the radio is set up, so it can apply the calibration from the start
void gd77_eeprom_init(void)
{
	present = i2c_eeprom_probe(&eeprom);
	// The data flash's calibration sectors first, where a GD-77 keeps its blocks: OpenGD77's working copy, then the
	// factory one (GD77_CAL_NOR_ADDR); the EEPROM's place if neither block is good in either
	static const uint32_t nor[] = { GD77_CAL_NOR_ADDR, GD77_CAL_NOR_ADDR2 };
	for (unsigned i = 0; i < sizeof nor / sizeof nor[0]; i++) {
		gd77_cal_load(cal_read, (void *)&nor[i]);
		if (!cal_none_ok()) {
			return;
		}
	}
	gd77_cal_load(cal_read, NULL);
}
