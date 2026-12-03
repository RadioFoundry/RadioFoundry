// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The CJK face (CONFIG_LANG_ZH): a 16x16 one-bit glyph for every character core/ui/lang/zh.po uses, which
// tools/cjkfont.py rasterizes from an outline font into cjk_font_data.c. Channel and zone name characters the
// catalogs don't use are in cjk_font_names.c, which only a build without the data flash face compiles
// (CONFIG_CJK_FONT_FLASH, below); a board with the face reads them there instead. The Latin fonts have no glyph for
// Chinese, so text is UTF-8 and the text layer (gfx.c) looks each character up here. The cell is 16 pixels square, the
// height of the 8x16 font, so a line with Chinese keeps that height (docs/spec/ui.md 2.5).
//
// With CONFIG_CJK_FONT_FLASH the lookup also reads a wider face from the data flash (hal_flash_map_t.cjk_font_*):
// the image tools/cjkfont.py --out-bin writes, delivered by TFTP cjkfont.bin (core/net/tftp_cjkfont.c,
// docs/spec/tftp.md 5.3). The built-in table answers first, so menus and punctuation cost nothing; a miss falls
// through to the flash face, whose glyph comes from a small cache. A board without the area, or a radio without a
// stored image, keeps drawing exactly what the built-in table has.
#ifndef UI_CJK_FONT_H
#define UI_CJK_FONT_H

#include <stdint.h>
#include <stdbool.h>
#include "config.h"

#define CJK_FONT_W		16
#define CJK_FONT_H		16
#define CJK_FONT_ROW_BYTES	2
#define CJK_FONT_BYTES		(CJK_FONT_H * CJK_FONT_ROW_BYTES)

// The glyph of a code point: CJK_FONT_H rows of CJK_FONT_ROW_BYTES bytes, MSB the left of the 16, or NULL when the
// font has none (the text layer draws a box). Built only with CONFIG_CJK_GLYPHS; without it the call returns NULL.
// With CONFIG_CJK_FONT_FLASH a character the built-in table lacks may come from the flash face: the pointer is then
// into the face's cache, good until the next miss draws another character (the text layer draws one at a time).
const uint8_t *cjk_font_glyph(uint32_t cp);

// The flash face's image (docs/spec/ui.md 2.5): a 32-byte header, then count glyphs of CJK_FONT_BYTES bytes at
// (cp - start_cp) * CJK_FONT_BYTES, a blank slot all zero. The writer (TFTP) and the reader share these.
#define CJK_FONT_FLASH_MAGIC	0x314B4A43u	// "CJK1" little-endian
#define CJK_FONT_FLASH_VERSION	1u
#define CJK_FONT_FLASH_HEADER	32u		// bytes before the first glyph slot

typedef struct {
	uint32_t magic;
	uint16_t start_cp;
	uint16_t count;		// slots
	uint16_t glyph_bytes;	// CJK_FONT_BYTES
	uint16_t version;
	uint32_t crc;		// CRC-32 of the glyph bytes: the writer checks it, the radio does not read the face at boot
	uint32_t reserved[4];
} cjk_font_flash_hdr_t;

_Static_assert(sizeof(cjk_font_flash_hdr_t) == CJK_FONT_FLASH_HEADER, "the flash face header is 32 bytes");

// With CONFIG_CJK_FONT_FLASH: read the stored header. True when the area holds a valid image; its start and slot
// count come out (either may be NULL). The result is cached: cheap to call, and cjk_font_flash_reset() re-reads it.
bool cjk_font_flash_load(uint32_t *start_cp, uint32_t *count);

// A stored image was written (or erased): drop the cached header and glyph cache so the next lookup re-reads them
void cjk_font_flash_reset(void);

#endif
