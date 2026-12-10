// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// GD-77 storage map (storage_gd77.h, docs/spec/hardware-gd77.md 6.2, 6.3)
#include <stddef.h>
#include "storage_gd77.h"

#define GD77_INPLACE_SECTOR	0x1000u
static bool writes;		// codeplug writes in place (gd77_inplace_set_writes)

// A 2 MB part: the open-firmware images, the settings ring and the journal. No native codeplug and no staging area:
// the second megabyte is full
static const hal_flash_map_t map_2mb = {
	.settings_addr = GD77_RFOUNDRY_SETTINGS,
	.settings_size = GD77_RFOUNDRY_SETTINGS_SIZE,
	.journal_addr = GD77_RFOUNDRY_JOURNAL,
	.openfw_eeprom = GD77_RFOUNDRY_EEPROM_IMAGE,
	.openfw_flash = GD77_RFOUNDRY_FLASH_IMAGE,
	.openfw_end = GD77_RFOUNDRY_FLASH_END,
	.calibration_addr = 0,		// the factory calibration is in the EEPROM, read only (6.4)
	.calibration_size = 0,
	.native_addr = 0,
	.native_size = 0,
	.staging_addr = 0,
	.staging_size = 0,
};

// 4 MB and up: the same, plus the native codeplug and the staging area in the third and fourth megabytes
static const hal_flash_map_t map_4mb = {
	.settings_addr = GD77_RFOUNDRY_SETTINGS,
	.settings_size = GD77_RFOUNDRY_SETTINGS_SIZE,
	.journal_addr = GD77_RFOUNDRY_JOURNAL,
	.openfw_eeprom = GD77_RFOUNDRY_EEPROM_IMAGE,
	.openfw_flash = GD77_RFOUNDRY_FLASH_IMAGE,
	.openfw_end = GD77_RFOUNDRY_FLASH_END,
	.calibration_addr = 0,
	.calibration_size = 0,
	.native_addr = GD77_RFOUNDRY_NATIVE,
	.native_size = GD77_RFOUNDRY_NATIVE_SIZE,
	.staging_addr = GD77_RFOUNDRY_STAGING,
	.staging_size = GD77_RFOUNDRY_STAGING_SIZE,
};

// A 1 MB part: the window over the open firmware's codeplug (storage_gd77.h). The journal's place reads as erased; the
// settings ring is in the EEPROM
static const hal_flash_map_t map_inplace = {
	.settings_addr = GD77_INPLACE_SETTINGS,
	.settings_size = GD77_INPLACE_SETTINGS_SIZE,
	.journal_addr = GD77_INPLACE_JOURNAL,
	.openfw_eeprom = GD77_INPLACE_EEPROM,
	.openfw_flash = GD77_INPLACE_FLASH,
	.openfw_end = GD77_INPLACE_END,
	.calibration_addr = 0,
	.calibration_size = 0,
	.native_addr = 0,
	.native_size = 0,
	.staging_addr = 0,
	.staging_size = 0,
};

// The map for a part too small for the others, named as the STM32 radios' spi_flash_board_t names it (small_map), so the
// board's map in the registry is the full one (tools/boards.py flash_map)
static const struct {
	const hal_flash_map_t *small_map;
} sizes = { .small_map = &map_inplace };

const hal_flash_map_t *gd77_storage_map(uint32_t nor_size)
{
	if (nor_size >= GD77_RFOUNDRY_STAGING + GD77_RFOUNDRY_STAGING_SIZE) {
		return &map_4mb;
	}
	if (nor_size >= GD77_NOR_MIN_SIZE) {
		return &map_2mb;
	}
	return nor_size >= GD77_INPLACE_MIN_SIZE ? sizes.small_map : NULL;
}

bool gd77_storage_inplace(const hal_flash_map_t *m)
{
	return m != NULL && m == sizes.small_map;
}

bool gd77_inplace_piece(uint32_t addr, uint32_t len, uint32_t nor_size, gd77_inplace_piece_t *out)
{
	out->kind = GD77_INPLACE_NONE;
	uint32_t nor_end = GD77_INPLACE_FLASH + (nor_size < GD77_INPLACE_MIN_SIZE ? 0u : GD77_INPLACE_MIN_SIZE);
	if (len == 0 || addr < GD77_INPLACE_EEPROM || addr >= nor_end) {
		return false;
	}
	uint32_t base, end;
	if (addr < GD77_INPLACE_BLANK) {
		out->kind = GD77_INPLACE_IS_EEPROM;
		base = GD77_INPLACE_EEPROM;
		end = GD77_INPLACE_BLANK;
	} else if (addr < GD77_INPLACE_SETTINGS && writes) {
		bool j0 = addr < GD77_INPLACE_JOURNAL + GD77_INPLACE_SECTOR;
		out->kind = j0 ? GD77_INPLACE_IS_JOURNAL0 : GD77_INPLACE_IS_JOURNAL1;
		base = j0 ? GD77_INPLACE_JOURNAL : GD77_INPLACE_JOURNAL + GD77_INPLACE_SECTOR;
		end = base + GD77_INPLACE_SECTOR;
		out->addr = addr - base + (j0 ? GD77_EEPROM_JOURNAL : GD77_REWRITE_SCRATCH);
		out->len = len < end - addr ? len : end - addr;
		return true;
	} else if (addr < GD77_INPLACE_SETTINGS) {
		out->kind = GD77_INPLACE_IS_BLANK;
		base = GD77_INPLACE_BLANK;
		end = GD77_INPLACE_SETTINGS;
	} else if (addr < GD77_INPLACE_SETTINGS + GD77_INPLACE_SETTINGS_SIZE) {
		out->kind = GD77_INPLACE_IS_SETTINGS;
		out->addr = addr - GD77_INPLACE_SETTINGS + GD77_EEPROM_SETTINGS;
		end = GD77_INPLACE_SETTINGS + GD77_INPLACE_SETTINGS_SIZE;
		out->len = len < end - addr ? len : end - addr;
		return true;
	} else if (addr < GD77_INPLACE_FLASH) {
		out->kind = GD77_INPLACE_IS_BLANK;
		base = GD77_INPLACE_BLANK;
		end = GD77_INPLACE_FLASH;
	} else {
		out->kind = GD77_INPLACE_IS_NOR;
		base = GD77_INPLACE_FLASH;
		end = nor_end;
	}
	out->addr = addr - base;
	out->len = len < end - addr ? len : end - addr;
	return true;
}

static bool within(uint32_t addr, uint32_t len, uint32_t base, uint32_t end)
{
	return len != 0 && addr >= base && addr < end && len <= end - addr;
}

void gd77_inplace_set_writes(bool on)
{
	writes = on;
}

bool gd77_inplace_writes(void)
{
	return writes;
}

gd77_read_from_t gd77_inplace_read_from(const gd77_inplace_piece_t *piece)
{
	switch (piece->kind) {
	case GD77_INPLACE_IS_EEPROM:
	case GD77_INPLACE_IS_SETTINGS:
	case GD77_INPLACE_IS_JOURNAL0: return GD77_READ_EEPROM;
	case GD77_INPLACE_IS_NOR:
	case GD77_INPLACE_IS_JOURNAL1: return GD77_READ_NOR;
	default: return GD77_READ_BLANK;
	}
}

bool gd77_eeprom_codeplug_byte(uint32_t ee)
{
	return (ee < GD77_LOGICAL_EEPROM_END && !(ee >= GD77_EEPROM_CAL && ee < GD77_EEPROM_CAL_END)) ||
	       (ee >= GD77_EEPROM_KV && ee < GD77_EEPROM_KV + GD77_INPLACE_SECTOR);
}

bool gd77_eeprom_writable(uint32_t ee, uint32_t len)
{
	if (within(ee, len, GD77_EEPROM_SETTINGS, GD77_EEPROM_SETTINGS + GD77_INPLACE_SETTINGS_SIZE)) {
		return true;
	}
	if (!writes || !within(ee, len, 0, GD77_EEPROM_SIZE)) {
		return false;
	}
	if (within(ee, len, GD77_EEPROM_JOURNAL, GD77_EEPROM_JOURNAL + GD77_INPLACE_SECTOR)) {
		return true;
	}
	for (uint32_t i = 0; i < len; i++) {
		if (!gd77_eeprom_codeplug_byte(ee + i)) {
			return false;
		}
	}
	return true;
}

bool gd77_nor_inplace_writable(uint32_t nor, uint32_t len)
{
	return writes && (within(nor, len, GD77_REWRITE_SCRATCH, GD77_REWRITE_SCRATCH + GD77_INPLACE_SECTOR) ||
			  within(nor, len, GD77_NOR_CODEPLUG, GD77_NOR_CODEPLUG_END));
}

bool gd77_inplace_writable(uint32_t addr, uint32_t len)
{
	if (within(addr, len, GD77_INPLACE_SETTINGS, GD77_INPLACE_SETTINGS + GD77_INPLACE_SETTINGS_SIZE)) {
		return true;
	}
	if (!writes) {
		return false;
	}
	if (within(addr, len, GD77_INPLACE_JOURNAL, GD77_INPLACE_SETTINGS)) {
		return true;
	}
	// An EEPROM image range inside the codeplug's sectors (0x0000-0xBFFF) or the codeplug settings area
	if (within(addr, len, GD77_INPLACE_EEPROM, GD77_INPLACE_EEPROM + GD77_EEPROM_SETTINGS) ||
	    within(addr, len, GD77_INPLACE_EEPROM + GD77_EEPROM_KV, GD77_INPLACE_EEPROM + GD77_EEPROM_KV + GD77_INPLACE_SECTOR)) {
		return true;
	}
	return within(addr, len, GD77_INPLACE_FLASH + GD77_NOR_CODEPLUG, GD77_INPLACE_FLASH + GD77_NOR_CODEPLUG_END);
}

bool gd77_storage_writable(uint32_t addr, uint32_t len, uint32_t nor_size)
{
	return nor_size >= GD77_NOR_MIN_SIZE && addr >= GD77_NOR_FACTORY_END && addr < nor_size &&
	       len <= nor_size - addr;
}

bool gd77_logical_piece(uint32_t logical, uint32_t len, gd77_logical_piece_t *out)
{
	if (len == 0 || logical >= GD77_LOGICAL_SIZE || len > GD77_LOGICAL_SIZE - logical) {
		return false;
	}
	if (logical < GD77_LOGICAL_EEPROM_END) {
		uint32_t room = GD77_LOGICAL_EEPROM_END - logical;
		out->eeprom = true;
		out->addr = logical;
		out->len = len < room ? len : room;
	} else {
		out->eeprom = false;
		out->addr = logical + GD77_LOGICAL_NOR_OFFSET;
		out->len = len;
	}
	return true;
}
