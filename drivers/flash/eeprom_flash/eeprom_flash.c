// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// An EEPROM window with NOR flash semantics (eeprom_flash.h)
#include <string.h>
#include "eeprom_flash.h"

static bool inside(const eeprom_flash_t *f, uint32_t off, uint32_t len)
{
	return f->copy != NULL && off <= f->cfg->size && len <= f->cfg->size - off;
}

bool eeprom_flash_attach(eeprom_flash_t *f, void *mem, uint32_t len)
{
	f->copy = NULL;
	if (mem == NULL || len < f->cfg->size || !f->cfg->read(f->cfg->base, mem, f->cfg->size)) {
		return false;
	}
	f->copy = mem;
	return true;
}

bool eeprom_flash_read(const eeprom_flash_t *f, uint32_t off, void *buf, uint32_t len)
{
	if (!inside(f, off, len)) {
		return false;
	}
	memcpy(buf, f->copy + off, len);
	return true;
}

// Within one page. After a failure the part may hold the old bytes, the new ones or neither: the copy takes what it holds
static bool put(eeprom_flash_t *f, uint32_t off, const uint8_t *data, uint32_t n)
{
	bool ok = f->cfg->write(f->cfg->base + off, data, n);
	uint8_t back[EEPROM_FLASH_PAGE_MAX];
	if (!f->cfg->read(f->cfg->base + off, back, n)) {
		memset(f->copy + off, 0, n);	// unknown: neither free nor a valid record
		return false;
	}
	memcpy(f->copy + off, back, n);
	return ok && memcmp(back, data, n) == 0;
}

bool eeprom_flash_write(eeprom_flash_t *f, uint32_t off, const void *buf, uint32_t len)
{
	const uint8_t *p = buf;
	if (!inside(f, off, len)) {
		return false;
	}
	while (len > 0) {
		uint32_t room = f->cfg->page - (off & (f->cfg->page - 1u));
		uint32_t n = len < room ? len : room;
		if (!put(f, off, p, n)) {
			return false;
		}
		off += n;
		p += n;
		len -= n;
	}
	return true;
}

bool eeprom_flash_erase(eeprom_flash_t *f, uint32_t off)
{
	uint8_t ff[EEPROM_FLASH_PAGE_MAX];
	uint32_t page = f->cfg->page;

	off -= off % f->cfg->unit;
	if (!inside(f, off, f->cfg->unit)) {
		return false;
	}
	memset(ff, 0xFF, sizeof(ff));
	for (uint32_t end = off + f->cfg->unit; off < end; off += page) {
		if (memcmp(f->copy + off, ff, page) != 0 && !put(f, off, ff, page)) {
			return false;
		}
	}
	return true;
}
