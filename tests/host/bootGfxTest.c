// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The BL2's screen (boot/boot_gfx.c) on a fake panel, 160 x 128 and (bootGfxLargeTest) 240 x 320: every icon decodes
// to the whole 48 x 32 image, scaled to the panel, each screen its icon alone, the factory screen's lines and bar, and the command parser's refusals.
// Built again with BOOT_BATTERY=0 (bootGfxNoBatteryTest): the battery's icons left out, their screens blank
#include <stdio.h>
#include <string.h>
#define BOOT_GFX_END	0u
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Waddress"	// stage_board is weak only on the radio
#include "../../boot/boot_gfx.c"
#pragma GCC diagnostic pop

const uint8_t _boot_end[1];

#ifndef PW
#define PW	160u
#define PH	128u
#define ICON_S	2u	// the scales the layout must pick
#define TEXT_S	1u
#endif
static uint16_t fb[PH][PW];
static int started, lit, bad_rect;

static void p_start(void)
{
	started++;
	memset(fb, 0, sizeof fb);
}

static void p_rect(uint16_t x, uint16_t y, uint16_t w, uint16_t h, const uint16_t *px, bool fill_)
{
	if ((uint32_t)x + w > PW || (uint32_t)y + h > PH) {
		bad_rect++;
		return;
	}
	for (uint32_t j = 0; j < h; j++) {
		for (uint32_t i = 0; i < w; i++) {
			fb[y + j][x + i] = fill_ ? px[0] : px[j * w + i];
		}
	}
}

static void p_light(bool on)
{
	lit = on;
}

#define IW	(48u * ICON_S)
#define IH	(32u * ICON_S)
#define T	((PH - IH - UNDER_H * TEXT_S) / 2u)	// the block's top: centered on the panel
#define LY	(T + IH + GAP * TEXT_S)			// the first line
#define LH	(LINE_H * TEXT_S)
#define FH	(BOOT_FONT_H * TEXT_S)
#define BY	(LY + 2u * LH + GAP * TEXT_S)		// the bar
#define BH	(BAR_H * TEXT_S)
#define BM	(BAR_MARGIN * TEXT_S)
static const boot_panel_t fake = { PW, PH, p_start, p_rect, p_light };
const stage_board_t stage_board = { .panel = &fake };

static int fails;
#define CHECK(c)	do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

static uint32_t run(const uint8_t *req, uint32_t n)
{
	return draw(req, n);
}

// Pixels lit (not black) inside the rectangle
static uint32_t lit_in(uint32_t x, uint32_t y, uint32_t w, uint32_t h)
{
	uint32_t c = 0;
	for (uint32_t j = y; j < y + h; j++) {
		for (uint32_t i = x; i < x + w; i++) {
			c += fb[j][i] != 0;
		}
	}
	return c;
}

// Every icon's runs cover its 48 x 32 pixels exactly, in at most 8 colors
static void icons(void)
{
	for (uint32_t g = 0; g + 1u < sizeof boot_glyph_at / sizeof boot_glyph_at[0]; g++) {
		const uint8_t *img = boot_glyphs + boot_glyph_at[g];
		const uint32_t len = boot_glyph_at[g + 1u] - boot_glyph_at[g], k = img[0];
		if (!BOOT_BATTERY && (g + 1u == BOOT_SCREEN_BATTERY_EMPTY || g + 1u == BOOT_SCREEN_CHARGING)) {
			CHECK(len == 0);
			continue;
		}
		CHECK(k >= 1 && k <= 8 && img[1 + 2 * k] == 48 && img[2 + 2 * k] == 32);
		uint32_t px = 0;
		for (uint32_t i = 3 + 2 * k; i < len; i++) {
			CHECK((img[i] >> 5) < k);
			px += (img[i] & 31u) + 1u;
		}
		CHECK(px == 48u * 32u);
	}
}

// Each screen: its icon scaled into the area centered at the block's top, nothing else
static void screens(void)
{
	const uint8_t start[] = { BOOT_GFX_CMD_START };
	CHECK(run(start, sizeof start) == 0 && started == 1);
	const uint32_t x0 = (PW - IW) / 2u;
	for (uint8_t id = 1; id < BOOT_SCREEN_COUNT; id++) {
		const uint8_t req[] = { BOOT_GFX_CMD_SCREEN, id };
		CHECK(run(req, sizeof req) == 0);
		if (!BOOT_BATTERY && (id == BOOT_SCREEN_BATTERY_EMPTY || id == BOOT_SCREEN_CHARGING)) {
			CHECK(lit_in(0, 0, PW, PH) == 0);
			continue;
		}
		int blocks_ok = 1;
		for (uint32_t y = 0; y < IH; y++) {
			for (uint32_t x = 0; x < IW; x++) {
				blocks_ok &= fb[T + y][x0 + x] == fb[T + y - y % ICON_S][x0 + x - x % ICON_S];
			}
		}
		CHECK(blocks_ok);
		CHECK(lit_in(x0, T, IW, IH) > 200);
		CHECK(lit_in(0, 0, PW, PH) == lit_in(x0, T, IW, IH));
		// The icon's first pixel is its first run's color
		const uint8_t *img = boot_glyphs + boot_glyph_at[id - 1u];
		const uint32_t k = img[0], c = img[3 + 2 * k] >> 5;
		CHECK(fb[T][x0] == (uint16_t)(img[1 + 2 * c] | img[2 + 2 * c] << 8));
	}
	const uint8_t none[] = { BOOT_GFX_CMD_SCREEN, BOOT_SCREEN_NONE };
	CHECK(run(none, sizeof none) == 0 && lit_in(0, 0, PW, PH) == 0);
	CHECK(bad_rect == 0);
}

// The factory screen's two lines and its bar, then a new screen: starts bare
static void factory_text_bar(void)
{
	const uint8_t req[] = { BOOT_GFX_CMD_CLEAR, BOOT_GFX_CMD_SCREEN, BOOT_SCREEN_FACTORY, BOOT_GFX_CMD_TEXT, 0, 8,
				'U', 'p', 'd', 'a', 't', 'i', 'n', 'g', BOOT_GFX_CMD_TEXT, 1, 2, 'O', '\x01', BOOT_GFX_CMD_BAR, 50 };
	CHECK(run(req, sizeof req) == 0);
	CHECK(lit_in(0, LY, PW, FH) > 20 && lit_in(0, LY + LH, PW, FH) > 5);
	// Centered: 8 characters of 5 columns from the middle; nothing lit outside them
	CHECK(lit_in(0, LY, (PW - 40u * TEXT_S) / 2u, FH) == 0 && lit_in((PW + 40u * TEXT_S) / 2u, LY, (PW - 40u * TEXT_S) / 2u, FH) == 0);
	const uint32_t in = PW - 2u * BM - 4u * TEXT_S;
	uint32_t green = 0;
	for (uint32_t x = 0; x < PW; x++) {
		green += fb[BY + 3u * TEXT_S][x] == BAR_COLOR;
	}
	CHECK(green == in / 2u);
	CHECK(fb[BY][BM] == WHITE);
	// A line cleared by n = 0; a line longer than the screen cut at its edge
	const uint8_t clear1[] = { BOOT_GFX_CMD_TEXT, 1, 0 };
	CHECK(run(clear1, sizeof clear1) == 0 && lit_in(0, LY + LH, PW, FH) == 0);
	uint8_t longl[3 + 40] = { BOOT_GFX_CMD_TEXT, 1, 40 };
	memset(longl + 3, 'M', 40);
	CHECK(run(longl, sizeof longl) == 0 && lit_in(0, LY + LH, PW, FH) > 0);
	const uint8_t hide[] = { BOOT_GFX_CMD_BAR, 101 };
	CHECK(run(hide, sizeof hide) == 0 && lit_in(0, BY, PW, BH) == 0);
	// A new screen drops the lines and the bar
	const uint8_t bar[] = { BOOT_GFX_CMD_BAR, 30 }, other[] = { BOOT_GFX_CMD_SCREEN, BOOT_SCREEN_NO_APP };
	CHECK(run(bar, sizeof bar) == 0 && run(other, sizeof other) == 0);
	CHECK(lit_in(0, T + IH, PW, PH - T - IH) == 0);
	const uint8_t light[] = { BOOT_GFX_CMD_LIGHT, 1 };
	CHECK(run(light, sizeof light) == 0 && lit);
	CHECK(bad_rect == 0);
}

// The no-application screen with a reason (boot/stage.c): the icon whole, two lines under it
static void no_app_text(void)
{
	const uint8_t icon_only[] = { BOOT_GFX_CMD_SCREEN, BOOT_SCREEN_NO_APP };
	CHECK(run(icon_only, sizeof icon_only) == 0);
	const uint32_t icon_lit = lit_in(0, T, PW, IH);
	const uint8_t why[] = { BOOT_GFX_CMD_TEXT, 0, 16, 'I', 'n', 'v', 'a', 'l', 'i', 'd', ' ', 'F', 'i', 'r', 'm', 'w', 'a',
				'r', 'e', BOOT_GFX_CMD_TEXT, 1, 9, 'T', 'o', 'o', ' ', 'L', 'a', 'r', 'g', 'e' };
	CHECK(run(why, sizeof why) == 0);
	CHECK(lit_in(0, T, PW, IH) == icon_lit);
	CHECK(lit_in(0, LY, PW, FH) > 20 && lit_in(0, LY + LH, PW, FH) > 20);
	CHECK(bad_rect == 0);
}

// On every panel size: the icon area, a line and the bar centered across, the whole block centered down and on the panel
static void centered(void)
{
	static const uint16_t sizes[][2] = { { 128, 160 }, { 160, 128 }, { 240, 240 }, { 240, 320 }, { 320, 240 }, { 480, 320 } };
	for (uint32_t i = 0; i < sizeof sizes / sizeof sizes[0]; i++) {
		const boot_panel_t p = { sizes[i][0], sizes[i][1], p_start, p_rect, p_light };
		const layout_t l = layout(&p);
		const uint32_t h = ART_H * l.icon + UNDER_H * l.text, below = p.height - l.top - h;
		CHECK(l.icon >= 2u && l.text >= 1u && ART_W * l.icon <= p.width && h <= p.height);
		CHECK(below == l.top || below == l.top + 1u);
		CHECK(l.bar + BAR_H * l.text == l.top + h);
		CHECK(16u * BOOT_FONT_W * l.text <= p.width);	// "Invalid Firmware", the stage's longest line, uncut
	}
	// And as drawn: the same black margin left and right of the bar
	const uint8_t req[] = { BOOT_GFX_CMD_CLEAR, BOOT_GFX_CMD_BAR, 0 };
	CHECK(run(req, sizeof req) == 0);
	uint32_t left = 0, right = 0;
	while (left < PW && fb[BY][left] == 0) {
		left++;
	}
	while (right < PW && fb[BY][PW - 1u - right] == 0) {
		right++;
	}
	CHECK(left == right && left == BM);
}

static void refusals(void)
{
	// draw answers 1 + the offset of the first command it refuses; the ones before it ran
	const uint8_t unknown[] = { BOOT_GFX_CMD_LIGHT, 0, 0x99 };
	CHECK(run(unknown, sizeof unknown) == 3 && !lit);
	const uint8_t past[] = { BOOT_GFX_CMD_SCREEN, BOOT_SCREEN_COUNT };
	CHECK(run(past, sizeof past) == 1);
	const uint8_t cut[] = { BOOT_GFX_CMD_BAR };
	CHECK(run(cut, sizeof cut) == 1);
	const uint8_t line2[] = { BOOT_GFX_CMD_TEXT, 2, 0 };
	CHECK(run(line2, sizeof line2) == 1);
	const uint8_t text_cut[] = { BOOT_GFX_CMD_TEXT, 0, 3, 'a' };
	CHECK(run(text_cut, sizeof text_cut) == 1);
	const uint8_t icon_cmd[] = { 0x04, 1, 0 };	// a host's own icon: not a command
	CHECK(run(icon_cmd, sizeof icon_cmd) == 1);
	CHECK(bad_rect == 0);
}

#ifdef DUMP
// For looking at: each screen as a PPM on standard output
static void dump(void)
{
	printf("P6 %u %u 255\n", PW, PH);
	for (uint32_t i = 0; i < PW * PH; i++) {
		const uint16_t v = fb[i / PW][i % PW];
		putchar((v >> 11) << 3);
		putchar((v >> 5 & 63) << 2);
		putchar((v & 31) << 3);
	}
}
#endif

int main(void)
{
#ifdef DUMP
	const uint8_t a[] = { 3, DUMP, 5, 0, 14, 'W', 'a', 'i', 't', 'i', 'n', 'g', ' ', 'f', 'o', 'r', ' ', 'P', 'C', 6, 60 };
	(void)run(a, DUMP == 4 ? sizeof a : 2u);
	dump();
	return 0;
#endif
	icons();
	screens();
	factory_text_bar();
	no_app_text();
	centered();
	refusals();
	if (fails) {
		printf("bootGfxTest (BOOT_BATTERY=%d): %d failed\n", BOOT_BATTERY, fails);
		return 1;
	}
	printf("bootGfxTest (BOOT_BATTERY=%d): passed\n", BOOT_BATTERY);
	return 0;
}
