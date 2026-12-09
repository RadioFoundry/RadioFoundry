// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// GD-77 storage map (storage_gd77.h, docs/spec/hardware-gd77.md 6.2, 6.3)
#include <stddef.h>
#include "storage_gd77.h"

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

// A 1 MB part (storage_gd77.h): the radio's own codeplug places, the settings ring and journal in the vendor data's place. Through a
// typedef so tools/boards.py's registry, which describes the layout of the larger parts, keeps reading only those maps
// (the way it leaves the STM32 boards' .small_map out)
typedef hal_flash_map_t gd77_small_map_t;
static const gd77_small_map_t map_1mb = {
	.settings_addr = GD77_1MB_SETTINGS,
	.settings_size = GD77_1MB_SETTINGS_SIZE,
	.journal_addr = GD77_1MB_JOURNAL,
	.openfw_eeprom = GD77_1MB_EE_WINDOW,
	.openfw_flash = 0,
	.openfw_end = GD77_1MB_NOR_SIZE,
	.calibration_addr = 0,
	.calibration_size = 0,
	.native_addr = 0,
	.native_size = 0,
	.staging_addr = 0,
	.staging_size = 0,
};

const hal_flash_map_t *gd77_storage_map_1mb(void)
{
	return &map_1mb;
}

bool gd77_storage_writable_1mb(uint32_t addr, uint32_t len)
{
	if (len == 0 || addr + len < addr) {
		return false;
	}
	if (addr >= GD77_1MB_EE_WINDOW) {
		return addr + len <= GD77_1MB_SIZE;
	}
	if (addr + len > GD77_1MB_NOR_SIZE) {
		return false;
	}
	return !(addr < GD77_1MB_CAL_WORK + 0x1000u && GD77_1MB_CAL_WORK < addr + len) &&
	       !(addr < GD77_1MB_CAL_FACTORY + 0x1000u && GD77_1MB_CAL_FACTORY < addr + len);
}

gd77_iddb_kind_t gd77_iddb_kind(const uint8_t header[3])
{
	if (header[0] != 'I' || header[1] != 'd') {
		return GD77_IDDB_NONE;
	}
	return header[2] == 'n' ? GD77_IDDB_VP : GD77_IDDB_AREAS;
}

static bool in(uint32_t a, uint32_t lo, uint32_t hi)
{
	return a >= lo && a < hi;
}

bool gd77_first_start_keeps_sector(uint32_t addr, gd77_iddb_kind_t iddb)
{
	if (addr == GD77_1MB_CAL_WORK || addr == GD77_1MB_CAL_FACTORY ||
	    in(addr, GD77_1MB_SETTINGS, GD77_1MB_JOURNAL + 0x2000u) ||
	    in(addr, GD77_1MB_CODEPLUG, GD77_1MB_CODEPLUG_END)) {
		return true;
	}
	switch (iddb) {
	case GD77_IDDB_AREAS:
		return in(addr, GD77_1MB_IDDB1, GD77_1MB_IDDB1_END) || in(addr, GD77_1MB_IDDB2, GD77_1MB_NOR_SIZE);
	case GD77_IDDB_VP:
		return in(addr, GD77_1MB_IDDB1, GD77_1MB_IDDB1_END) || in(addr, GD77_1MB_IDDB2_VP, GD77_1MB_NOR_SIZE);
	default:
		return false;
	}
}

bool gd77_first_start_ee_range(uint8_t i, uint32_t *start, uint32_t *end)
{
	// Between the codeplug's two parts and RadioFoundry's codeplug settings area
	static const uint32_t r[][2] = {
		{ 0, GD77_EE_CP1 },
		{ GD77_EE_CP1_END, GD77_EE_CP2 },
		{ GD77_EE_CP2_END, GD77_EE_KV_AREA },
		{ GD77_EE_KV_AREA + 0x1000u, GD77_EEPROM_SIZE },
	};
	if (i >= sizeof(r) / sizeof(r[0])) {
		return false;
	}
	*start = r[i][0];
	*end = r[i][1];
	return true;
}

const hal_flash_map_t *gd77_storage_map(uint32_t nor_size)
{
	if (nor_size >= GD77_RFOUNDRY_STAGING + GD77_RFOUNDRY_STAGING_SIZE) {
		return &map_4mb;
	}
	return nor_size >= GD77_NOR_MIN_SIZE ? &map_2mb : NULL;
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
