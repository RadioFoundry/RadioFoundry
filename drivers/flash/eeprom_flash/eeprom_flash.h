// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// A window of a byte-wide EEPROM behind NOR flash semantics, for the settings store on a radio whose data flash has no
// room (docs/spec/settings-store.md 7). Offset 0 is the window's start: nothing outside the window can be addressed.
// Reads come from a copy of the window in memory the caller gives, read from the part once. An erase unit is written
// back to 0xFF page by page, skipping pages that hold only 0xFF already, so it costs little wear.
#ifndef RFOUNDRY_EEPROM_FLASH_H
#define RFOUNDRY_EEPROM_FLASH_H

#include <stdint.h>
#include <stdbool.h>

#define EEPROM_FLASH_PAGE_MAX	128u

typedef struct {
	// The part, by its own addresses. write is given at most one page at a time, never across a page end
	bool (*read)(uint32_t addr, void *buf, uint32_t len);
	bool (*write)(uint32_t addr, const void *buf, uint32_t len);
	uint32_t base;		// the window, whole pages
	uint32_t size;
	uint16_t page;		// a power of two up to EEPROM_FLASH_PAGE_MAX
	uint16_t unit;		// the erase unit: whole pages, size a multiple of it
} eeprom_flash_cfg_t;

typedef struct {
	const eeprom_flash_cfg_t *cfg;
	uint8_t *copy;		// cfg->size bytes, NULL until attached
} eeprom_flash_t;

// Read the window into mem (len >= cfg->size bytes, the driver's from here on). False: too small, or the part didn't answer
bool eeprom_flash_attach(eeprom_flash_t *f, void *mem, uint32_t len);
bool eeprom_flash_read(const eeprom_flash_t *f, uint32_t off, void *buf, uint32_t len);
// Each page is read back: the copy holds what the part holds, and false says it isn't what was asked for
bool eeprom_flash_write(eeprom_flash_t *f, uint32_t off, const void *buf, uint32_t len);
bool eeprom_flash_erase(eeprom_flash_t *f, uint32_t off);

#endif
