// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The first stage's screen (boot_gfx.h): a screen's icon, two lines of text and the progress bar, drawn a row at a time
// through the board's panel (stage_board.h). Nothing here is kept in RAM: every call works from its arguments, the flash and the stack.
#include <stddef.h>
#include <stdbool.h>
#include "boot_gfx.h"
#include "stage_board.h"
#include "boot_glyphs.inc"

#define ROW_MAX		160u	// widest row drawn: a line buffer on the stack
#define WHITE		0xFFFFu
#define BAR_COLOR	0x07E0u	// green
// The layout, for a panel of at least 160 x 128: the icon, two lines, the bar, one block centered on the panel's height
#define ICON_W		96u	// 48 x 32 doubled
#define ICON_H		64u
#define LINE_Y		(ICON_H + 6u)
#define LINE_H		(BOOT_FONT_H + 2u)
#define BAR_Y		(LINE_Y + 2u * LINE_H + 6u)
#define BAR_H		11u
#define BLOCK_H		(BAR_Y + BAR_H)
#define BAR_MARGIN	16u

extern const uint8_t _boot_end[];
#ifndef BOOT_GFX_END	// a host test has no stage to end
#define BOOT_GFX_END	((uint32_t)(uintptr_t)_boot_end)
#endif

static uint32_t draw(const uint8_t *req, uint32_t n);

// At BOOT_GFX_OFFSET (boot.ld); pad.py fills in the CRC
__attribute__((used, section(".boot_gfx"))) const boot_gfx_t boot_gfx = {
	.magic = BOOT_GFX_MAGIC,
	.layout = BOOT_GFX_LAYOUT,
	.size = sizeof(boot_gfx_t),
	.end = BOOT_GFX_END,
};

// The entry, right after the table (boot.ld). The CRC is read from flash: the compiler only knows the 0 the build
// starts with
__attribute__((used, section(".boot_gfx.entry"), noinline)) uint8_t boot_gfx_entry(const uint8_t *req, uint32_t n)
{
	const uint8_t *b = (const uint8_t *)(&boot_gfx + 1);
	uint32_t crc = ~0u;
	while (b < _boot_end) {
		crc ^= *b++;
		for (int k = 0; k < 8; k++) {
			crc = crc >> 1 ^ (0xEDB88320u & -(crc & 1u));
		}
	}
	return ~crc != *(const volatile uint32_t *)&boot_gfx.crc ? BOOT_GFX_CRC : draw(req, n) == 0 ? BOOT_GFX_OK : BOOT_GFX_BAD;
}

static const boot_panel_t *panel(void)
{
	return &stage_board != NULL ? stage_board.panel : NULL;
}

static uint32_t top(const boot_panel_t *p)
{
	return p->height > BLOCK_H ? (p->height - BLOCK_H) / 2u : 0u;
}

static uint16_t width(const boot_panel_t *p)
{
	return p->width < ROW_MAX ? p->width : ROW_MAX;
}

static void fill(const boot_panel_t *p, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint16_t color)
{
	p->rect((uint16_t)x, (uint16_t)y, (uint16_t)w, (uint16_t)h, &color, true);
}

// Icon i of boot_glyphs, centered in the icon area and doubled, on a cleared screen
static void icon(const boot_panel_t *p, uint32_t i)
{
	const uint32_t x0 = (width(p) - ICON_W) / 2u, y0 = top(p);
	const uint8_t *img = boot_glyphs + boot_glyph_at[i], *end = boot_glyphs + boot_glyph_at[i + 1u];
	if (img == end) {
		return;	// left out of this build (BOOT_BATTERY)
	}
	const uint32_t n = img[0], w = img[1u + 2u * n], h = img[2u + 2u * n];
	const uint32_t x = x0 + (ICON_W - w * 2u) / 2u, y = y0 + (ICON_H - h * 2u) / 2u;
	const uint8_t *r = img + 3u + 2u * n;
	uint16_t row[ICON_W];
	uint16_t color = 0;
	uint32_t left = 0;
	for (uint32_t j = 0; j < h; j++) {
		for (uint32_t k = 0; k < w; k++) {
			if (left == 0) {
				const uint32_t c = r < end ? *r >> 5 : n;
				left = r < end ? (*r++ & 31u) + 1u : UINT32_MAX;
				color = c < n ? (uint16_t)(img[1u + 2u * c] | img[2u + 2u * c] << 8) : 0;
			}
			left--;
			row[2u * k] = row[2u * k + 1u] = color;
		}
		for (uint32_t d = 0; d < 2u; d++) {
			p->rect((uint16_t)x, (uint16_t)(y + j * 2u + d), (uint16_t)(w * 2u), 1, row, false);
		}
	}
}

// Line 0 or 1: n characters, centered, cut at the screen's edge; n = 0 clears the line
static void text(const boot_panel_t *p, uint32_t line, const uint8_t *t, uint32_t n)
{
	const uint32_t y = top(p) + LINE_Y + line * LINE_H;
	uint16_t row[ROW_MAX];
	fill(p, 0, y, width(p), BOOT_FONT_H, 0);
	if (n > width(p) / BOOT_FONT_W) {
		n = width(p) / BOOT_FONT_W;
	}
	const uint32_t x0 = (width(p) - n * BOOT_FONT_W) / 2u;
	for (uint32_t fy = 0; fy < BOOT_FONT_H && n != 0; fy++) {
		for (uint32_t i = 0; i < n; i++) {
			const uint8_t *g = boot_font[t[i] >= 0x20 && t[i] < 0x7F ? t[i] - 0x20 : '?' - 0x20];
			for (uint32_t k = 0; k < BOOT_FONT_W; k++) {
				row[i * BOOT_FONT_W + k] = (g[k] >> fy & 1u) ? WHITE : 0;
			}
		}
		p->rect((uint16_t)x0, (uint16_t)(y + fy), (uint16_t)(n * BOOT_FONT_W), 1, row, false);
	}
}

// A white frame, a black gap and the filled part. The gap is black already: the screen starts cleared, and hiding
// the bar clears its whole area
static void bar(const boot_panel_t *p, uint32_t percent)
{
	const uint32_t x = BAR_MARGIN, w = width(p) - 2u * BAR_MARGIN, y = top(p) + BAR_Y;
	if (percent > 100u) {
		fill(p, x, y, w, BAR_H, 0);
		return;
	}
	for (uint32_t i = 0; i < 2; i++) {
		fill(p, x, y + i * (BAR_H - 1u), w, 1, WHITE);
		fill(p, x + i * (w - 1u), y, 1, BAR_H, WHITE);
	}
	const uint32_t in = w - 4u, done = in * percent / 100u;
	fill(p, x + 2u, y + 2u, done, BAR_H - 4u, BAR_COLOR);
	fill(p, x + 2u + done, y + 2u, in - done, BAR_H - 4u, 0);
}

// One command's length, 0 when it is not whole in left bytes or its argument is out of range
static uint32_t cmd_len(const uint8_t *c, uint32_t left)
{
	switch (c[0]) {
	case BOOT_GFX_CMD_START:
	case BOOT_GFX_CMD_CLEAR:
		return 1;
	case BOOT_GFX_CMD_SCREEN:
		return left >= 2 && c[1] < BOOT_SCREEN_COUNT ? 2 : 0;
	case BOOT_GFX_CMD_TEXT:
		return left >= 3 && c[1] < 2u && 3u + c[2] <= left ? 3u + c[2] : 0;
	case BOOT_GFX_CMD_BAR:
	case BOOT_GFX_CMD_LIGHT:
		return left >= 2 ? 2 : 0;
	default:
		return 0;
	}
}

static uint32_t draw(const uint8_t *req, uint32_t n)
{
	const boot_panel_t *p = panel();
	if (p == NULL) {
		return 1;
	}
	for (uint32_t i = 0; i < n;) {
		const uint8_t *c = req + i;
		const uint32_t len = cmd_len(c, n - i);
		if (len == 0) {
			return 1u + i;
		}
		switch (c[0]) {
		case BOOT_GFX_CMD_START:
			// Dark first: an application may have left the light on, and the panel shows white from its reset
			// until start() has cleared it
			p->light(false);
			p->start();
			break;
		case BOOT_GFX_CMD_CLEAR:
			fill(p, 0, 0, p->width, p->height, 0);
			break;
		case BOOT_GFX_CMD_SCREEN:	// a new state starts bare, whatever was on the panel: its icon alone
			fill(p, 0, 0, p->width, p->height, 0);
			if (c[1] != BOOT_SCREEN_NONE) {
				icon(p, c[1] - 1u);
			}
			break;
		case BOOT_GFX_CMD_TEXT:
			text(p, c[1], c + 3, c[2]);
			break;
		case BOOT_GFX_CMD_BAR:
			bar(p, c[1]);
			break;
		default:	// BOOT_GFX_CMD_LIGHT
			p->light(c[1] != 0);
			break;
		}
		i += len;
	}
	return 0;
}

void boot_gfx_cmd(uint8_t cmd, uint8_t arg)
{
	const uint8_t req[] = { cmd, arg };
	(void)draw(req, cmd == BOOT_GFX_CMD_START || cmd == BOOT_GFX_CMD_CLEAR ? 1u : 2u);
}

void boot_gfx_run(const uint8_t *req, uint32_t n)
{
	(void)draw(req, n);
}
