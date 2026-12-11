// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Lookup in the generated CJK face: a sorted array of the code points it has, and a glyph per entry, so a character
// costs a binary search and no RAM. cjk_font_data.c is built by tools/cjkfont.py from the catalogs themselves; this
// file is the search, and stays small on purpose. cjk_font_names.c holds the channel and zone name characters the
// catalogs lack, and is only built without the data flash face below.
//
// With CONFIG_CJK_FONT_FLASH a character the built-in table lacks is looked up in the flash face (cjk_font.h): the
// area's image indexes a glyph by code point directly, so a character costs one CJK_FONT_BYTES read and no RAM
// beyond an eight-entry cache. The built-in table answers first, so the menus and the punctuation cost no bus time.
#include <stddef.h>
#include "cjk_font.h"

#if CONFIG_CJK_FONT_FLASH
#include "board.h"

#define CACHE_SLOTS	8u

static struct {
	bool checked;
	bool valid;
	uint32_t addr;		// the first glyph slot
	uint32_t start;
	uint32_t count;		// slots
} fh;

static struct {
	uint32_t cp;		// 0: empty
	uint8_t bits[CJK_FONT_BYTES];
} cache[CACHE_SLOTS];

static const hal_flash_map_t *flash_map(void)
{
	return (board.flash != NULL && board.flash->size != 0 && board.flash->map != NULL) ? board.flash->map : NULL;
}

static bool flash_rd(uint32_t addr, void *buf, uint32_t len)
{
	return board.flash != NULL && board.flash->size != 0 && board.flash->read(addr, buf, len);
}

static uint16_t get16(const uint8_t *p)
{
	return (uint16_t)((uint16_t)p[0] | (uint16_t)((uint16_t)p[1] << 8));
}

static uint32_t get32(const uint8_t *p)
{
	return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

bool cjk_font_flash_load(uint32_t *start_cp, uint32_t *count)
{
	if (!fh.checked) {
		const hal_flash_map_t *m = flash_map();
		uint8_t h[CJK_FONT_FLASH_HEADER];
		fh.checked = true;
		fh.valid = m != NULL && m->cjk_font_size >= CJK_FONT_FLASH_HEADER &&
			flash_rd(m->cjk_font_addr, h, sizeof(h)) &&
			get32(h) == CJK_FONT_FLASH_MAGIC && (uint32_t)get16(h + 10) == CJK_FONT_FLASH_VERSION &&
			get16(h + 8) == CJK_FONT_BYTES;
		if (fh.valid) {
			fh.start = get16(h + 4);
			fh.count = get16(h + 6);
			fh.addr = m->cjk_font_addr + CJK_FONT_FLASH_HEADER;
			// The slots must fit in the area, and the code points stay in the BMP (the search takes a uint16)
			fh.valid = fh.count > 0u && fh.start + fh.count <= 0x10000u &&
				fh.count * CJK_FONT_BYTES <= m->cjk_font_size - CJK_FONT_FLASH_HEADER;
		}
	}
	if (!fh.valid)
		return false;
	if (start_cp != NULL)
		*start_cp = fh.start;
	if (count != NULL)
		*count = fh.count;
	return true;
}

void cjk_font_flash_reset(void)
{
	fh.checked = false;
	fh.valid = false;
	for (unsigned i = 0; i < CACHE_SLOTS; i++)
		cache[i].cp = 0u;
}

// The flash face's glyph of a code point, or NULL. A hit answers from the cache; a miss reads the slot and keeps it
// (a blank slot is not kept: it costs a read, and a character drawn twice in a line is rare in a face this sparse)
static const uint8_t *flash_glyph(uint32_t cp)
{
	if (!cjk_font_flash_load(NULL, NULL) || cp < fh.start || cp - fh.start >= fh.count)
		return NULL;
	uint32_t slot = cp - fh.start;
	if (cache[slot % CACHE_SLOTS].cp == cp)
		return cache[slot % CACHE_SLOTS].bits;
	if (!flash_rd(fh.addr + slot * CJK_FONT_BYTES, cache[slot % CACHE_SLOTS].bits, CJK_FONT_BYTES))
		return NULL;
	const uint8_t *bits = cache[slot % CACHE_SLOTS].bits;
	bool blank = true;
	for (unsigned i = 0; i < CJK_FONT_BYTES; i++)
		blank = blank && bits[i] == 0u;
	if (blank)
		return NULL;			// a blank slot: the face has no glyph
	cache[slot % CACHE_SLOTS].cp = cp;
	return bits;
}
#else
bool cjk_font_flash_load(uint32_t *start_cp, uint32_t *count)
{
	(void)start_cp;
	(void)count;
	return false;
}

void cjk_font_flash_reset(void)
{
}
#endif

#if CONFIG_CJK_GLYPHS
// core/ui/cjk_font_data.c (the catalogs' characters) and cjk_font_names.c (channel and zone names, only without the
// data flash face), both built by tools/cjkfont.py
extern const uint16_t cjk_font_cp[];
extern const uint8_t cjk_font_bits[];
extern const uint16_t cjk_font_count;
#if !CONFIG_CJK_FONT_FLASH
extern const uint16_t cjk_font_names_cp[];
extern const uint8_t cjk_font_names_bits[];
extern const uint16_t cjk_font_names_count;
#endif

static const uint8_t *table_glyph(const uint16_t *cps, const uint8_t *bits, uint16_t count, uint32_t cp)
{
	if (cp > 0xFFFF)
		return NULL;			// the tables hold the BMP only: every CJK block is below it
	uint16_t lo = 0, hi = count;
	while (lo < hi) {
		uint16_t mid = (uint16_t)((lo + hi) / 2u);
		uint16_t at = cps[mid];
		if (at == (uint16_t)cp)
			return bits + (size_t)mid * CJK_FONT_BYTES;
		if (at < (uint16_t)cp)
			lo = (uint16_t)(mid + 1u);
		else
			hi = mid;
	}
	return NULL;
}
#endif

const uint8_t *cjk_font_glyph(uint32_t cp)
{
#if CONFIG_CJK_GLYPHS
	const uint8_t *g = table_glyph(cjk_font_cp, cjk_font_bits, cjk_font_count, cp);
	if (g != NULL)
		return g;
#if !CONFIG_CJK_FONT_FLASH
	// A board without the data flash face carries the channel and zone name characters as a second, small table.
	// The catalog's characters answer first, so the names table only sees a miss
	g = table_glyph(cjk_font_names_cp, cjk_font_names_bits, cjk_font_names_count, cp);
	if (g != NULL)
		return g;
#endif
#endif
#if CONFIG_CJK_FONT_FLASH
	return flash_glyph(cp);			// the built-in table's miss (or no table): try the flash face
#else
	(void)cp;
	return NULL;				// no table built (CONFIG_CJK_GLYPHS off): the text layer draws a box
#endif
}
