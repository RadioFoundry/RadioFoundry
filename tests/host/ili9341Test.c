// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// ILI9341-class driver (drivers/display/ili9341): each variant's init stream is well formed and goes out between bus
// begin / end with the reset pulses first, the window commands of both styles, a 16-color row through the palette, and
// the ID read
#include <stdio.h>
#include <string.h>
#include "display/ili9341/ili9341.h"

static int failures;

#define CHECK(cond) do { if (!(cond)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); failures++; } } while (0)

static uint16_t words[200000];
static uint32_t n_words;
static int depth, resets, lows;
static uint32_t px_total;
static uint16_t last_px[320];

static void put(uint16_t w)
{
	if (n_words < sizeof(words) / sizeof(words[0])) {
		words[n_words] = w;
	}
	n_words++;
}
static void f_begin(void) { depth++; }
static void f_end(void) { depth--; }
static void f_cmd(uint8_t c)
{
	if (depth != 1) {
		failures++;
		printf("FAIL command 0x%02X outside begin / end\n", c);
	}
	put((uint16_t)(0x100u | c));
}
static void f_data(const uint8_t *d, uint32_t n)
{
	for (uint32_t i = 0; i < n; i++) {
		put(d[i]);
	}
}
static void f_pixels(const uint16_t *px, uint32_t n)
{
	px_total += n;
	if (n <= 320) {
		memcpy(last_px, px, n * sizeof(px[0]));
	}
}
static void f_reset(bool level) { resets++; if (!level) lows++; }
static void f_delay(uint32_t ms) { (void)ms; }

static const ili9341_bus_t bus = {
	.begin = f_begin, .end = f_end, .cmd = f_cmd, .data = f_data, .pixels = f_pixels, .reset = f_reset,
	.delay_ms = f_delay,
};

static void clear(void)
{
	n_words = 0;
	depth = resets = lows = 0;
	px_total = 0;
}

// The position of the command c (0x100 | c) at or after from, or -1
static int find_cmd(uint8_t c, uint32_t from)
{
	for (uint32_t i = from; i < n_words; i++) {
		if (words[i] == (0x100u | c)) {
			return (int)i;
		}
	}
	return -1;
}

static void test_command_variants(void)
{
	static const uint8_t vs[] = { ILI9341_VARIANT_0, ILI9341_VARIANT_2, ILI9341_VARIANT_3 };
	const uint8_t *gamma[2][2] = { { NULL, NULL }, { NULL, NULL } };	// variants 0 and 2: 0xE0, 0xE1
	for (unsigned k = 0; k < sizeof(vs); k++) {
		const uint8_t *s = ili9341_init_seq(vs[k]);
		CHECK(s != NULL);
		unsigned n = 0, madctl = 0, inv_on = 0, inv_off = 0;
		for (; s[0] != 0; s += 2 + s[1]) {
			CHECK(s[1] <= 15);
			if (s[0] == 0x36) {
				madctl = s[2];
			}
			if (k < 2 && (s[0] == 0xE0 || s[0] == 0xE1) && s[1] == 15) {
				gamma[k][s[0] - 0xE0] = &s[2];
			}
			inv_on += s[0] == 0x21;
			inv_off += s[0] == 0x20;
			n++;
		}
		CHECK(n > 10);
		CHECK(madctl == (vs[k] == ILI9341_VARIANT_0 ? 0x48u : 0xC8u));
		// Variant 0's panel is the one that needs inversion off
		CHECK(inv_on == (vs[k] == ILI9341_VARIANT_0 ? 0u : 1u));
		CHECK(inv_off == (vs[k] == ILI9341_VARIANT_0 ? 1u : 0u));
		ili9341_t p = { .bus = &bus, .width = 320, .height = 240, .variant = vs[k] };
		clear();
		ili9341_init(&p);
		CHECK(depth == 0);
		CHECK(lows == 2 && resets == 4);
		int slp = find_cmd(0x11, 0);
		int on = find_cmd(0x29, 0);
		CHECK(slp == 0);
		CHECK(on > slp);
		CHECK(px_total == 320u * 240u);		// cleared to black
		CHECK(last_px[0] == 0 && last_px[319] == 0);
	}
	// The two small-glass command sets send the same positive and negative gamma tables
	for (unsigned t = 0; t < 2; t++) {
		CHECK(gamma[0][t] != NULL && gamma[1][t] != NULL);
		CHECK(gamma[0][t] == NULL || gamma[1][t] == NULL || memcmp(gamma[0][t], gamma[1][t], 15) == 0);
	}
	CHECK(ili9341_init_seq(ILI9341_VARIANT_REG) == NULL);
	CHECK(ili9341_init_seq(7) == NULL);
}

// Variant 3 is the full panel; the 220 x 176 panels sit at column 10, the command-style ones (0, 2) at row 72 too
static void test_glass(void)
{
	ili9341_glass_t g = ili9341_glass(ILI9341_VARIANT_3);
	CHECK(g.width == 320 && g.height == 240 && g.x_off == 0 && g.y_off == 0);
	g = ili9341_glass(ILI9341_VARIANT_REG);
	CHECK(g.width == 220 && g.height == 176 && g.x_off == 10 && g.y_off == 0);
	for (uint8_t v = ILI9341_VARIANT_0; v <= ILI9341_VARIANT_2; v += 2) {
		g = ili9341_glass(v);
		CHECK(g.width == 220 && g.height == 176 && g.x_off == 10 && g.y_off == 72);
	}
	// Every glass fits the controller's 240 x 320 frame memory and the longest line
	for (uint8_t v = 0; v < ILI9341_VARIANTS; v++) {
		g = ili9341_glass(v);
		CHECK(g.width <= ILI9341_MAX_LINE && g.x_off + g.width <= 320 && g.y_off + g.height <= 320);
	}
}

static void test_register_variant(void)
{
	ili9341_t p = { .bus = &bus, .width = 320, .height = 240, .variant = ILI9341_VARIANT_REG };
	clear();
	ili9341_init(&p);
	CHECK(depth == 0);
	CHECK(px_total == 320u * 240u);
	// Every register write is index 0x00, reg (both as commands) and two data bytes: R60 = 0x2700 is in there
	bool r60 = false;
	for (uint32_t i = 0; i + 3 < n_words; i++) {
		if (words[i] == 0x100 && words[i + 1] == 0x160 && words[i + 2] == 0x27 && words[i + 3] == 0x00) {
			r60 = true;
		}
	}
	CHECK(r60);
	// R03 (entry mode) has AM clear: x is on R20, so the address steps along x and a row goes out in one run
	int r03 = -1;
	for (uint32_t i = 0; i + 3 < n_words; i++) {
		if (words[i] == 0x100 && words[i + 1] == 0x103) {
			r03 = words[i + 3] & 0x08u;
		}
	}
	CHECK(r03 == 0);
	// A row write: window registers, then the frame memory index 0x22
	static uint8_t fb[160 * 240];
	static const uint16_t pal[16] = { 0x0000, 0xF800 };
	memset(fb, 0x01, sizeof(fb));
	clear();
	ili9341_write_rows_indexed(&p, fb, pal, 10, 12);
	CHECK(find_cmd(0x22, 0) > 0);
	CHECK(px_total == 2u * 320u);
	CHECK(last_px[0] == 0x0000 && last_px[1] == 0xF800);
	// x on R50 / R51 / R20 from the glass's offset, y on R52 / R53 / R21: a 220-wide glass at x 10, rows 10 and 11
	p.width = 220;
	p.height = 176;
	p.x_off = 10;
	clear();
	ili9341_write_rows_indexed(&p, fb, pal, 10, 12);
	CHECK(px_total == 2u * 220u);
	static const uint16_t want[][2] = { { 0x50, 10 }, { 0x51, 229 }, { 0x52, 10 }, { 0x53, 11 }, { 0x20, 10 }, { 0x21, 10 } };
	for (unsigned k = 0; k < sizeof want / sizeof want[0]; k++) {
		bool seen = false;
		for (uint32_t i = 0; i + 3 < n_words; i++) {
			if (words[i] == 0x100 && words[i + 1] == (0x100u | want[k][0])) {
				seen = (uint16_t)(words[i + 2] << 8 | words[i + 3]) == want[k][1];
			}
		}
		CHECK(seen);
	}
}

static void test_rows(void)
{
	ili9341_t p = { .bus = &bus, .width = 320, .height = 240, .variant = ILI9341_VARIANT_3 };
	static uint8_t fb[160 * 240];
	static const uint16_t pal[16] = { 0x1111, 0x2222, [15] = 0xFFFF };
	memset(fb, 0xF1, sizeof(fb));
	clear();
	ili9341_write_rows_indexed(&p, fb, pal, 230, 300);	// clipped at the bottom
	CHECK(depth == 0);
	CHECK(px_total == 10u * 320u);
	CHECK(last_px[0] == 0xFFFF && last_px[1] == 0x2222);
	int ca = find_cmd(0x2A, 0), ra = find_cmd(0x2B, 0);
	CHECK(ca >= 0 && words[ca + 3] == 0x01 && words[ca + 4] == 0x3F);	// columns to 319
	CHECK(ra >= 0 && words[ra + 2] == 230 && words[ra + 4] == 239);
	CHECK(find_cmd(0x2C, 0) > ra);
	clear();
	ili9341_write_rows_indexed(&p, fb, pal, 240, 241);
	CHECK(n_words == 0 && px_total == 0);
}

// A bus with the 16-color row hook: each row goes through it once, with the row's bytes, the palette and the width
static int rows4;
static const uint8_t *row4_first;
static void f_pixels4(const uint8_t *row, const uint16_t *palette, uint32_t n)
{
	uint16_t px[320];
	if (rows4++ == 0)
		row4_first = row;
	for (uint32_t x = 0; x < n; x++)
		px[x] = palette[(row[x >> 1] >> ((x & 1u) ? 0 : 4)) & 0x0Fu];
	f_pixels(px, n);
}

static void test_rows_pixels4(void)
{
	static const ili9341_bus_t bus4 = {
		.begin = f_begin, .end = f_end, .cmd = f_cmd, .data = f_data, .pixels = f_pixels, .reset = f_reset,
		.delay_ms = f_delay, .pixels4 = f_pixels4,
	};
	ili9341_t p = { .bus = &bus4, .width = 320, .height = 240, .variant = ILI9341_VARIANT_3 };
	static uint8_t fb[160 * 240];
	static const uint16_t pal[16] = { 0x1111, 0x2222, [15] = 0xFFFF };
	memset(fb, 0xF1, sizeof(fb));
	clear();
	rows4 = 0;
	ili9341_write_rows_indexed(&p, fb, pal, 230, 300);
	CHECK(rows4 == 10 && row4_first == fb + 230u * 160u && depth == 0);
	CHECK(px_total == 10u * 320u);
	CHECK(last_px[0] == 0xFFFF && last_px[1] == 0x2222);
}

static const uint8_t id_bytes[4] = { 0xAA, 0x00, 0xC5, 0x05 };
static unsigned id_reads;
static uint8_t f_read(void)
{
	return id_reads < 4 ? id_bytes[id_reads++] : 0xFF;
}

static void test_read_id(void)
{
	ili9341_t p = { .bus = &bus, .width = 320, .height = 240, .variant = ILI9341_VARIANT_3 };
	CHECK(ili9341_read_id(&p) == 0);	// no read on the bus
	static const ili9341_bus_t bus_rd = {
		.begin = f_begin, .end = f_end, .cmd = f_cmd, .data = f_data, .pixels = f_pixels, .reset = f_reset,
		.delay_ms = f_delay, .read = f_read,
	};
	p.bus = &bus_rd;
	clear();
	id_reads = 0;
	CHECK(ili9341_read_id(&p) == ILI9341_ID_REG);
	CHECK(id_reads == 4);
	CHECK(lows == 1 && depth == 0);		// a reset pulse first, the bus given back
	CHECK(n_words == 1 && words[0] == 0x1D3u);
}

// Each DCS read is the command, a dummy byte, then the answer; no reset (the ID read before it pulsed one)
static const uint8_t dcs_bytes[] = { 0xFF, 0x00, 0x93, 0x41, 0xFF, 0x00, 0xFF, 0x93, 0xFF, 0x41 };
static unsigned dcs_reads;
static uint8_t f_read_dcs(void)
{
	return dcs_reads < sizeof dcs_bytes ? dcs_bytes[dcs_reads++] : 0xEE;
}

static void test_read_dcs_ids(void)
{
	uint8_t id[3] = { 1, 2, 3 }, reg[3] = { 4, 5, 6 };
	ili9341_t p = { .bus = &bus, .width = 320, .height = 240, .variant = ILI9341_VARIANT_3 };
	CHECK(!ili9341_read_dcs_ids(&p, id, reg));	// no read on the bus
	CHECK(id[0] == 1 && reg[0] == 4);
	static const ili9341_bus_t bus_rd = {
		.begin = f_begin, .end = f_end, .cmd = f_cmd, .data = f_data, .pixels = f_pixels, .reset = f_reset,
		.delay_ms = f_delay, .read = f_read_dcs,
	};
	p.bus = &bus_rd;
	clear();
	dcs_reads = 0;
	CHECK(ili9341_read_dcs_ids(&p, id, reg));
	CHECK(dcs_reads == sizeof dcs_bytes);
	CHECK(id[0] == 0x00 && id[1] == 0x93 && id[2] == 0x41);
	CHECK(reg[0] == 0x00 && reg[1] == 0x93 && reg[2] == 0x41);
	CHECK(lows == 0 && depth == 0);
	CHECK(n_words == 4 && words[0] == 0x104u && words[1] == 0x1DAu && words[2] == 0x1DBu && words[3] == 0x1DCu);
}

int main(void)
{
	test_command_variants();
	test_glass();
	test_register_variant();
	test_rows();
	test_rows_pixels4();
	test_read_id();
	test_read_dcs_ids();
	if (failures) {
		printf("ili9341Test: %d failure(s)\n", failures);
		return 1;
	}
	printf("ili9341Test: all passed\n");
	return 0;
}
