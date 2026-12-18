// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The first stage's screen (boot/boot_gfx.c) on a fake 160 x 128 panel: every icon decodes to the whole 48 x 32 image
// drawn doubled, each screen its icon alone, the factory screen's lines and bar, and the command parser's refusals.
// Built again with BOOT_BATTERY=0 (bootGfxNoBatteryTest): the battery's icons left out, their screens blank
#include <stdio.h>
#include <string.h>
#define BOOT_GFX_END	0u
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Waddress"	// stage_board is weak only on the radio
#include "../../boot/boot_gfx.c"
#pragma GCC diagnostic pop

const uint8_t _boot_end[1];

#define PW	160u
#define PH	128u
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

#define T	((PH - BLOCK_H) / 2u)	// the block's top: centered on the panel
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

// Each screen: its icon doubled into the 96 x 64 area centered at the block's top, nothing else
static void screens(void)
{
	const uint8_t start[] = { BOOT_GFX_CMD_START };
	CHECK(run(start, sizeof start) == 0 && started == 1);
	const uint32_t x0 = (PW - 96u) / 2u;
	for (uint8_t id = 1; id < BOOT_SCREEN_COUNT; id++) {
		const uint8_t req[] = { BOOT_GFX_CMD_SCREEN, id };
		CHECK(run(req, sizeof req) == 0);
		if (!BOOT_BATTERY && (id == BOOT_SCREEN_BATTERY_EMPTY || id == BOOT_SCREEN_CHARGING)) {
			CHECK(lit_in(0, 0, PW, PH) == 0);
			continue;
		}
		int blocks_ok = 1;
		for (uint32_t y = 0; y < 64; y += 2) {
			for (uint32_t x = 0; x < 96; x += 2) {
				const uint16_t v = fb[T + y][x0 + x];
				blocks_ok &= fb[T + y][x0 + x + 1] == v && fb[T + y + 1][x0 + x] == v && fb[T + y + 1][x0 + x + 1] == v;
			}
		}
		CHECK(blocks_ok);
		CHECK(lit_in(x0, T, 96, 64) > 200);
		CHECK(lit_in(0, 0, PW, PH) == lit_in(x0, T, 96, 64));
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
	CHECK(lit_in(0, T + LINE_Y, PW, BOOT_FONT_H) > 20 && lit_in(0, T + LINE_Y + LINE_H, PW, BOOT_FONT_H) > 5);
	// Centered: 8 characters of 5 columns from (PW - 40) / 2; nothing lit outside them
	CHECK(lit_in(0, T + LINE_Y, (PW - 40u) / 2u, BOOT_FONT_H) == 0 && lit_in((PW + 40u) / 2u, T + LINE_Y, (PW - 40u) / 2u, BOOT_FONT_H) == 0);
	const uint32_t in = PW - 2u * BAR_MARGIN - 4u;
	uint32_t green = 0;
	for (uint32_t x = 0; x < PW; x++) {
		green += fb[T + BAR_Y + 3][x] == BAR_COLOR;
	}
	CHECK(green == in / 2u);
	CHECK(fb[T + BAR_Y][BAR_MARGIN] == WHITE);
	// A line cleared by n = 0; a line longer than the screen cut at its edge
	const uint8_t clear1[] = { BOOT_GFX_CMD_TEXT, 1, 0 };
	CHECK(run(clear1, sizeof clear1) == 0 && lit_in(0, T + LINE_Y + LINE_H, PW, BOOT_FONT_H) == 0);
	uint8_t longl[3 + 40] = { BOOT_GFX_CMD_TEXT, 1, 40 };
	memset(longl + 3, 'M', 40);
	CHECK(run(longl, sizeof longl) == 0 && lit_in(0, T + LINE_Y + LINE_H, PW, BOOT_FONT_H) > 0);
	const uint8_t hide[] = { BOOT_GFX_CMD_BAR, 101 };
	CHECK(run(hide, sizeof hide) == 0 && lit_in(0, T + BAR_Y, PW, BAR_H) == 0);
	// A new screen drops the lines and the bar
	const uint8_t bar[] = { BOOT_GFX_CMD_BAR, 30 }, other[] = { BOOT_GFX_CMD_SCREEN, BOOT_SCREEN_NO_APP };
	CHECK(run(bar, sizeof bar) == 0 && run(other, sizeof other) == 0);
	CHECK(lit_in(0, T + 64u, PW, PH - T - 64u) == 0);
	const uint8_t light[] = { BOOT_GFX_CMD_LIGHT, 1 };
	CHECK(run(light, sizeof light) == 0 && lit);
	CHECK(bad_rect == 0);
}

// The no-application screen with a reason (boot/stage.c): the icon whole, two lines under it
static void no_app_text(void)
{
	const uint8_t icon_only[] = { BOOT_GFX_CMD_SCREEN, BOOT_SCREEN_NO_APP };
	CHECK(run(icon_only, sizeof icon_only) == 0);
	const uint32_t icon_lit = lit_in(0, T, PW, 64);
	const uint8_t why[] = { BOOT_GFX_CMD_TEXT, 0, 16, 'I', 'n', 'v', 'a', 'l', 'i', 'd', ' ', 'F', 'i', 'r', 'm', 'w', 'a',
				'r', 'e', BOOT_GFX_CMD_TEXT, 1, 9, 'T', 'o', 'o', ' ', 'L', 'a', 'r', 'g', 'e' };
	CHECK(run(why, sizeof why) == 0);
	CHECK(lit_in(0, T, PW, 64) == icon_lit);
	CHECK(lit_in(0, T + LINE_Y, PW, BOOT_FONT_H) > 20 && lit_in(0, T + LINE_Y + LINE_H, PW, BOOT_FONT_H) > 20);
	CHECK(bad_rect == 0);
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

int main(void)
{
	icons();
	screens();
	factory_text_bar();
	no_app_text();
	refusals();
	if (fails) {
		printf("bootGfxTest (BOOT_BATTERY=%d): %d failed\n", BOOT_BATTERY, fails);
		return 1;
	}
	printf("bootGfxTest (BOOT_BATTERY=%d): passed\n", BOOT_BATTERY);
	return 0;
}
