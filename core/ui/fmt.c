// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Small text builders for the UI
#include "fmt.h"
#include "font.h"
#include "i18n.h"
#include "gfx.h"

// noinline: LTO would copy it into its many callers, which costs flash
void __attribute__((noinline)) sb_init(sbuf_t *b, char *buf, size_t len)
{
	b->p = buf;
	b->end = buf + (len ? len - 1 : 0);
	if (len)
		*buf = 0;
}

void str_copy(char *dst, size_t cap, const char *src)
{
	sbuf_t b;
	sb_init(&b, dst, cap);
	sb_str(&b, src);
}

void sb_chr(sbuf_t *b, char c)
{
	if (b->p < b->end) {
		*b->p++ = c;
		*b->p = 0;
	}
}

void sb_str(sbuf_t *b, const char *s)
{
#if CONFIG_LANG_ZH
	// A CJK catalog's text is UTF-8 (tools/i18n.py): when the buffer has no room for a whole character, drop it whole
	// rather than leave half of it for the text layer to draw as a box
	while (*s) {
		const uint8_t *p = (const uint8_t *)s;
		int seq = ((p[0] & 0xF0) == 0xE0 && (p[1] & 0xC0) == 0x80 && (p[2] & 0xC0) == 0x80) ? 3 : 1;
		if ((size_t)(b->end - b->p) < (size_t)seq)
			return;
		while (seq--)
			sb_chr(b, *s++);
	}
#else
	while (*s)
		sb_chr(b, *s++);
#endif
}

void sb_u32(sbuf_t *b, uint32_t v, int min_digits)
{
	char tmp[10];
	int n = 0;
	do {
		tmp[n++] = (char)('0' + v % 10u);
		v /= 10u;
	} while (v && n < 10);
	while (n < min_digits && n < 10)
		tmp[n++] = '0';
	while (n)
		sb_chr(b, tmp[--n]);
}

void sb_i32(sbuf_t *b, int32_t v)
{
	if (v < 0) {
		sb_chr(b, '-');
		sb_u32(b, (uint32_t)(-(int64_t)v), 1);
	} else {
		sb_u32(b, (uint32_t)v, 1);
	}
}

void sb_hex(sbuf_t *b, uint32_t v, int digits)
{
	for (int sh = 4 * (digits - 1); sh >= 0; sh -= 4)
		sb_chr(b, "0123456789ABCDEF"[(v >> sh) & 0xFu]);
}

void sb_nac(sbuf_t *b, uint16_t nac)
{
	sb_str(b, "NAC ");
	sb_hex(b, nac, 3);
}

void sb_ran(sbuf_t *b, uint8_t ran, bool rate9600)
{
	sb_str(b, "RAN ");
	sb_u32(b, ran, 1);
	sb_str(b, rate9600 ? " 9600" : " 4800");
}

void sb_freq(sbuf_t *b, uint32_t hz)
{
	sb_u32(b, hz / 1000000u, 1);
	sb_chr(b, '.');
	uint32_t frac = hz % 1000000u;	// Hz
	sb_u32(b, frac / 1000u, 3);
	uint32_t rest = (frac % 1000u) / 10u;	// 10 Hz units, two more decimals at most
	if (rest) {
		sb_chr(b, (char)('0' + rest / 10u));
		if (rest % 10u)
			sb_chr(b, (char)('0' + rest % 10u));
	}
}

void sb_tone(sbuf_t *b, const subtone_t *t)
{
	switch (t->type) {
	case TONE_CTCSS:
		sb_u32(b, t->value / 10u, 1);
		sb_chr(b, '.');
		sb_u32(b, t->value % 10u, 1);
		break;
	case TONE_DCS:
	case TONE_DCS_INV:
		sb_chr(b, 'D');
		sb_chr(b, (char)('0' + ((t->value >> 6) & 7u)));
		sb_chr(b, (char)('0' + ((t->value >> 3) & 7u)));
		sb_chr(b, (char)('0' + (t->value & 7u)));
		sb_chr(b, t->type == TONE_DCS_INV ? 'I' : 'N');
		break;
	default:
		break;
	}
}

// The usual repeater offsets of rx's band, smallest first (ARRL, IARU Region 1, RSGB, WIA and NZART band plans):
// 2 m 600 kHz, then 1 MHz (some DMR repeaters, QST 2026-10); 1.25 m 1.6 MHz; 70 cm 1.6, 5, and 7.6 MHz.
// Other splits are typed as a TX frequency
uint8_t ui_split_offsets(uint32_t rx, uint32_t off[3])
{
	if (rx < 200000000u) {
		off[0] = 600000u;
		off[1] = 1000000u;
		return 2;
	}
	if (rx < 300000000u) {
		off[0] = 1600000u;
		return 1;
	}
	off[0] = 1600000u;
	off[1] = 5000000u;
	off[2] = 7600000u;
	return 3;
}

int ui_split_index(uint32_t rx, uint32_t tx, const uint32_t *off, uint8_t count)
{
	uint32_t delta = tx > rx ? tx - rx : rx - tx;
	for (int i = 0; i < count; i++) {
		if (off[i] == delta)
			return tx > rx ? i + 1 : -(i + 1);
	}
	return 0;
}

void sb_split(sbuf_t *b, uint32_t rx_hz, uint32_t tx_hz)
{
	if (tx_hz == rx_hz) {
		sb_str(b, TR(VALUE_OFF, "Off"));
		return;
	}
	sb_chr(b, tx_hz > rx_hz ? '+' : '-');
	uint32_t d = tx_hz > rx_hz ? tx_hz - rx_hz : rx_hz - tx_hz;
	// Below 1 MHz in kHz, else in MHz; three decimals at most, trailing zeros dropped: "+600k", "+12.5k", "-7.6M"
	bool mhz = d >= 1000000u;
	uint32_t unit = mhz ? 1000000u : 1000u;
	sb_u32(b, d / unit, 1);
	uint32_t frac = d % unit / (unit / 1000u);
	if (frac != 0) {
		sb_chr(b, '.');
		for (uint32_t div = 100u; frac != 0; div /= 10u) {
			sb_chr(b, (char)('0' + frac / div));
			frac %= div;
		}
	}
	sb_chr(b, mhz ? 'M' : 'k');
}

void sb_mmss(sbuf_t *b, uint32_t seconds)
{
	sb_u32(b, seconds / 60u, 1);
	sb_chr(b, ':');
	sb_u32(b, seconds % 60u, 2);
}

// The age's number and unit letter: 45 's', 14 'm', 3 'h', 2 'd'
static uint32_t age_unit(uint32_t ms, char *unit)
{
	uint32_t s = ms / 1000u;
	if (s < 60u) {
		*unit = 's';
		return s;
	}
	if (s < 3600u) {
		*unit = 'm';
		return s / 60u;
	}
	if (s < 86400u) {
		*unit = 'h';
		return s / 3600u;
	}
	*unit = 'd';
	return s / 86400u;
}

void sb_age_long(sbuf_t *b, uint32_t ms)
{
	char unit;
	sb_u32(b, age_unit(ms, &unit), 1);
	sb_chr(b, unit);
	sb_str(b, TR(PART_AGO, " ago"));
}

// "14m ago", "14m" as text alternates: the drawing keeps the longest that fits (font.h). One unit style everywhere,
// so two ages on one screen always read alike
void sb_age(sbuf_t *b, uint32_t ms)
{
	char unit;
	uint32_t v = age_unit(ms, &unit);
	sb_str(b, TEXT_ALT_OPEN);
	sb_u32(b, v, 1);
	sb_chr(b, unit);
	sb_str(b, TR(PART_AGO, " ago"));
	sb_str(b, TEXT_ALT_NEXT);
	sb_u32(b, v, 1);
	sb_chr(b, unit);
	sb_str(b, TEXT_ALT_CLOSE);
}

void sb_degrees(sbuf_t *b, int32_t e7)
{
	uint32_t v = (uint32_t)(e7 < 0 ? -(int64_t)e7 : e7);
	v = (v + 500u) / 1000u;	// 1e-4 degree
	if (e7 < 0)
		sb_chr(b, '-');
	sb_u32(b, v / 10000u, 1);
	sb_chr(b, '.');
	sb_u32(b, v % 10000u, 4);
}

void sb_coord(sbuf_t *b, int32_t e7, char pos, char neg)
{
	uint32_t v = (uint32_t)(e7 < 0 ? -(int64_t)e7 : e7);
	v = (v + 5u) / 10u;	// 1e-6 degree
	sb_u32(b, v / 1000000u, 1);
	sb_chr(b, '.');
	sb_u32(b, v % 1000000u, 6);
	sb_chr(b, ' ');
	sb_chr(b, e7 < 0 ? neg : pos);
}

void sb_dms(sbuf_t *b, int32_t e7, char pos, char neg)
{
	uint32_t a = (uint32_t)(e7 < 0 ? -(int64_t)e7 : e7);
	uint32_t m = (a % 10000000u) * 60u;	// minutes x 1e7
	uint32_t s10 = (m % 10000000u) * 3u / 50000u;	// x 600 / 1e7, reduced to fit 32 bits
	sb_u32(b, a / 10000000u, 1);
	sb_chr(b, ' ');
	sb_u32(b, m / 10000000u, 2);
	sb_chr(b, '\'');
	sb_u32(b, s10 / 10u, 2);
	sb_chr(b, '.');
	sb_u32(b, s10 % 10u, 1);
	sb_str(b, "\"");
	sb_chr(b, e7 < 0 ? neg : pos);
}

void sb_ddm(sbuf_t *b, int32_t e7, char pos, char neg)
{
	uint32_t a = (uint32_t)(e7 < 0 ? -(int64_t)e7 : e7);
	uint32_t deg = a / 10000000u;
	// minutes x 1e4, rounded: 59.99996' and up is the next degree
	uint32_t m4 = ((a % 10000000u) * 60u + 500u) / 1000u;
	if (m4 >= 600000u) {
		deg++;
		m4 -= 600000u;
	}
	sb_u32(b, deg, 1);
	sb_chr(b, ' ');
	sb_u32(b, m4 / 10000u, 2);
	sb_chr(b, '.');
	sb_u32(b, m4 % 10000u, 4);
	sb_chr(b, '\'');
	sb_chr(b, e7 < 0 ? neg : pos);
}

void sb_position(sbuf_t *b, int32_t e7, char pos, char neg, uint8_t format)
{
	switch (format) {
	case POS_FMT_DMS: sb_dms(b, e7, pos, neg); break;
	case POS_FMT_DDM: sb_ddm(b, e7, pos, neg); break;
	default: sb_coord(b, e7, pos, neg); break;
	}
}

void sb_compass(sbuf_t *b, uint16_t bearing)
{
	static const char *const points[] = { "N", "NE", "E", "SE", "S", "SW", "W", "NW" };
	sb_str(b, points[((bearing % 360u) * 2u + 45u) / 90u % 8u]);
}

void sb_range(sbuf_t *b, uint32_t meters, uint16_t bearing)
{
	if (meters < 1000u) {
		sb_u32(b, meters, 1);
		sb_str(b, " m ");
	} else if (meters < 100000u) {
		uint32_t h = (meters + 50u) / 100u;	// 0.1 km
		sb_u32(b, h / 10u, 1);
		sb_chr(b, '.');
		sb_u32(b, h % 10u, 1);
		sb_str(b, " km ");
	} else {
		sb_u32(b, (meters + 500u) / 1000u, 1);
		sb_str(b, " km ");
	}
	sb_compass(b, bearing);
}

// A string's display width in cells, for truncation that never splits a character: a CJK glyph (code point > 0xFF) is
// two cells, matching the room math ((w - x) / f->w) the talk line uses; ASCII, Latin-1 and font glyph bytes are one
size_t ui_text_cells(const char *s)
{
	size_t cells = 0;
	for (const char *p = s; *p; ) {
		int seq;
#if CONFIG_LANG_ZH
		uint32_t cp = gfx_utf8_next(p, &seq);
		cells += (cp > 0xFF) ? 2 : seq;
#else
		seq = 1;
		cells += 1;
#endif
		p += seq;
	}
	return cells;
}

// Append up to max_cells of s to b, stopping at a character boundary (a CJK character is two cells); the caller adds the
// ellipsis. Never writes a cut-off character, so a Chinese name stays whole or drops whole
void sb_cut_text(sbuf_t *b, const char *s, size_t max_cells)
{
	size_t cells = 0;
	for (const char *p = s; *p; ) {
		int seq;
		size_t cw;
#if CONFIG_LANG_ZH
		uint32_t cp = gfx_utf8_next(p, &seq);
		cw = (cp > 0xFF) ? 2 : seq;
#else
		seq = 1;
		cw = 1;
#endif
		if (cells + cw > max_cells)
			break;
		cells += cw;
		for (size_t k = 0; k < (size_t)seq; k++)
			sb_chr(b, p[k]);
		p += seq;
	}
}
