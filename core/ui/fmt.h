// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Small text builders for the UI (no printf: less flash and stack)
#ifndef UI_FMT_H
#define UI_FMT_H

#include <stdint.h>
#include <stddef.h>
#include "hal_radio.h"

// Appends to a fixed buffer, always terminated, silently truncated
typedef struct {
	char *p;
	char *end;	// last usable byte (for the terminator)
} sbuf_t;

void sb_init(sbuf_t *b, char *buf, size_t len);
// Copies src into a buffer of cap bytes, truncated and always terminated: for text that may be a translation
// (i18n.h), whose length isn't known when the code is written
void str_copy(char *dst, size_t cap, const char *src);
void sb_str(sbuf_t *b, const char *s);
void sb_chr(sbuf_t *b, char c);
// Unsigned decimal with at least min_digits digits (zero padded)
void sb_u32(sbuf_t *b, uint32_t v, int min_digits);
void sb_i32(sbuf_t *b, int32_t v);
// Upper-case hex, exactly digits digits (a P25 NAC: 293, F7E)
void sb_hex(sbuf_t *b, uint32_t v, int digits);
// A P25 NAC as the chips say it: "NAC 293"
void sb_nac(sbuf_t *b, uint16_t nac);
// An NXDN RAN and rate as the chips say it: "RAN 1 9600"
void sb_ran(sbuf_t *b, uint8_t ran, bool rate9600);
// MHz with 3 decimals, more (up to 5) when the frequency needs them: 146.520, 446.00625
void sb_freq(sbuf_t *b, uint32_t hz);
// CTCSS 100.0, DCS D023N / D023I, empty for none
void sb_tone(sbuf_t *b, const subtone_t *t);
// Preset offsets for the RX band, smallest first. Returns the number stored.
uint8_t ui_split_offsets(uint32_t rx, uint32_t off[3]);
// Signed one-based preset index, or zero for simplex or a custom split.
int ui_split_index(uint32_t rx, uint32_t tx, const uint32_t *off, uint8_t count);
// TX against RX: "Off" when they are the same, else the signed offset, "+600k", "-5M", "+7.6M"
void sb_split(sbuf_t *b, uint32_t rx_hz, uint32_t tx_hz);
// m:ss
void sb_mmss(sbuf_t *b, uint32_t seconds);
// Elapsed time as a short age: 45s, 14m, 3h, 2d
void sb_age(sbuf_t *b, uint32_t ms);		// text alternates, longest first (font.h)
void sb_age_long(sbuf_t *b, uint32_t ms);	// "14m ago", no alternates (for wrapped text)
// Degrees from 1e-7 degree units with 4 decimals: -84.3880
void sb_degrees(sbuf_t *b, int32_t e7);
// A latitude or longitude with 6 decimals (0.1 m) and its hemisphere: "33.990512 N"
void sb_coord(sbuf_t *b, int32_t e7, char pos, char neg);
// Degrees, minutes and seconds to a tenth: 42 21'36.4"N
void sb_dms(sbuf_t *b, int32_t e7, char pos, char neg);
// Degrees and minutes to 4 decimals (0.2 m): 33 02.4720'S
void sb_ddm(sbuf_t *b, int32_t e7, char pos, char neg);
// Settings > Location > Position format (settings_t.pos_format), for one latitude or longitude. Grid names a square,
// not a coordinate: it shows degrees
enum { POS_FMT_DEGREES, POS_FMT_DMS, POS_FMT_GRID, POS_FMT_DDM, POS_FMT_COUNT };
void sb_position(sbuf_t *b, int32_t e7, char pos, char neg, uint8_t format);
// The nearest of the 8 compass points to a bearing in degrees: "NE"
void sb_compass(sbuf_t *b, uint16_t bearing);
// A distance and a compass point: "850 m NE", "12.3 km S", "240 km W"
void sb_range(sbuf_t *b, uint32_t meters, uint16_t bearing);
// A string's display width in cells, for truncation that never splits a character: a CJK glyph (code point > 0xFF) is
// two cells, matching the room math ((w - x) / f->w) the talk line uses; ASCII, Latin-1 and font glyph bytes are one
size_t ui_text_cells(const char *s);
// Append up to max_cells of s to b, stopping at a character boundary (a CJK character is two cells); the caller adds the
// ellipsis. Never writes a cut-off character, so a Chinese name stays whole or drops whole
void sb_cut_text(sbuf_t *b, const char *s, size_t max_cells);

#endif
