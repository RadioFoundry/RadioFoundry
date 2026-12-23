// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// GD-77 EEPROM: a 24C512-class part at 0x50 on I2C bus A, shared with the AT1846S.
// The factory calibration and the radio's own logical codeplug space are only read. The free end takes RadioFoundry's
// settings on a radio whose data flash is too small for them. Transactions are 64 bytes, so the AT1846S never waits
// long for the bus.
#include "gd77.h"
#include "storage_gd77.h"
#include "cal_blocks_gd77.h"
#include "dmr_gd77.h"
#include "flash/i2c_eeprom/i2c_eeprom.h"
#include "flash/eeprom_flash/eeprom_flash.h"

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

// The only write to the EEPROM. Refused during a DMR transmission, whose bursts switch the AT1846S from an
// interrupt that can't wait for the bus: the save fails, the stored settings stay, and settings_poll saves again later
static bool ee_write(uint32_t addr, const void *buf, uint32_t len)
{
	return gd77_eeprom_writable(addr, len) && !gd77_dmr_tx_active() && i2c_eeprom_write(&eeprom, addr, buf, len);
}

static const eeprom_flash_cfg_t settings_cfg = {
	.read = gd77_eeprom_read,
	.write = ee_write,
	.base = GD77_EE_SETTINGS,
	.size = GD77_EE_SETTINGS_SIZE,
	.page = GD77_EEPROM_PAGE,
	.unit = GD77_EE_SETTINGS_UNIT,
};
static eeprom_flash_t settings_ee = { .cfg = &settings_cfg };

static bool st_attach(void *mem, uint32_t len) { return eeprom_flash_attach(&settings_ee, mem, len); }
static bool st_read(uint32_t off, void *buf, uint32_t len) { return eeprom_flash_read(&settings_ee, off, buf, len); }
static bool st_write(uint32_t off, const void *buf, uint32_t len)
{
	return eeprom_flash_write(&settings_ee, off, buf, len);
}
static bool st_erase(uint32_t off) { return eeprom_flash_erase(&settings_ee, off); }

static const hal_flash_t settings_mem = {
	.size = GD77_EE_SETTINGS_SIZE,
	.erase_size = GD77_EE_SETTINGS_UNIT,
	.read = st_read,
	.write = st_write,
	.erase = st_erase,
	// Unnamed: tools/boards.py reads the named maps as the data flash's
	.map = &(const hal_flash_map_t){ .settings_addr = 0, .settings_size = GD77_EE_SETTINGS_SIZE },
};
const hal_settings_flash_t gd77_settings_flash = { .flash = &settings_mem, .attach = st_attach };

bool gd77_eeprom_present(void)
{
	return present;
}

static bool cal_read(void *ctx, uint32_t addr, void *buf, uint32_t len)
{
	(void)ctx;
	return gd77_eeprom_read(addr, buf, len);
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
	gd77_cal_load(cal_read, NULL);
}
