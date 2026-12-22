// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The BL2's screen (boot_gfx.h): a screen's icon, two lines of text and the progress bar, scaled to the
// board's panel (stage_board.h), in filled rectangles. Nothing here is kept in RAM: every call works from its arguments, the flash and the stack.
#include <stddef.h>
#include <stdbool.h>
#include "boot_gfx.h"
#include "stage_board.h"
#include "boot_glyphs.inc"

#define WHITE		0xFFFFu
#define BAR_COLOR	0x07E0u	// green
#define ART_W		48u	// an icon's pixels
#define ART_H		32u
// The layout, for a panel of at least 160 x 128: the icon, two lines, the bar, one block centered on the panel. The icon
// is scaled by s.icon (2 on 160 x 128), everything under it by s.text (1 there): the units below are unscaled
#define GAP		6u
#define LINE_H		(BOOT_FONT_H + 2u)
#define BAR_H		11u
#define BAR_MARGIN	16u
#define UNDER_H		(GAP + 2u * LINE_H + GAP + BAR_H)

typedef struct {
	uint32_t icon, text;	// scales
	uint32_t top;		// the block's first row
	uint32_t line, bar;	// the first line's and the bar's first row
} layout_t;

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

// The biggest icon that leaves a margin beside it and room under it, then the biggest text that still fits
static layout_t layout(const boot_panel_t *p)
{
	layout_t l;
	const uint32_t sw = p->width / (ART_W + 8u), sh = p->height / 60u;
	l.icon = sw < sh ? sw : sh;
	l.icon = l.icon != 0 ? l.icon : 1u;
	l.text = l.icon > 1u ? l.icon - 1u : 1u;
	while (l.text > 1u && ART_H * l.icon + UNDER_H * l.text > p->height) {
		l.text--;
	}
	const uint32_t h = ART_H * l.icon + UNDER_H * l.text;
	l.top = p->height > h ? (p->height - h) / 2u : 0u;
	l.line = l.top + ART_H * l.icon + GAP * l.text;
	l.bar = l.line + (2u * LINE_H + GAP) * l.text;
	return l;
}

static void fill(const boot_panel_t *p, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint16_t color)
{
	p->rect((uint16_t)x, (uint16_t)y, (uint16_t)w, (uint16_t)h, &color, true);
}

// Icon i of boot_glyphs, centered and scaled, on a cleared screen: each run a rectangle, cut at the row's end
static void icon(const boot_panel_t *p, uint32_t i)
{
	const uint8_t *img = boot_glyphs + boot_glyph_at[i], *end = boot_glyphs + boot_glyph_at[i + 1u];
	if (img == end) {
		return;	// left out of this build (BOOT_BATTERY)
	}
	const layout_t l = layout(p);
	const uint32_t n = img[0], w = img[1u + 2u * n], h = img[2u + 2u * n], s = l.icon;
	const uint32_t x = (p->width - w * s) / 2u;
	uint32_t j = 0, k = 0;
	for (const uint8_t *r = img + 3u + 2u * n; r < end && j < h; r++) {
		const uint32_t c = *r >> 5;
		const uint16_t color = c < n ? (uint16_t)(img[1u + 2u * c] | img[2u + 2u * c] << 8) : 0;
		for (uint32_t left = (*r & 31u) + 1u; left != 0 && j < h;) {
			const uint32_t run = left < w - k ? left : w - k;
			if (color != 0) {
				fill(p, x + k * s, l.top + j * s, run * s, s, color);
			}
			left -= run;
			k += run;
			if (k == w) {
				k = 0;
				j++;
			}
		}
	}
}

// Line 0 or 1: n characters, centered, at the layout's scale or the biggest smaller one the line fits at, cut at the
// screen's edge at scale 1; n = 0 clears the line
static void text(const boot_panel_t *p, uint32_t line, const uint8_t *t, uint32_t n)
{
	const layout_t l = layout(p);
	const uint32_t y = l.line + line * LINE_H * l.text;
	uint32_t s = l.text;
	fill(p, 0, y, p->width, BOOT_FONT_H * l.text, 0);
	while (s > 1u && n * BOOT_FONT_W * s > p->width) {
		s--;
	}
	if (n > p->width / BOOT_FONT_W) {
		n = p->width / BOOT_FONT_W;
	}
	const uint32_t x0 = (p->width - n * BOOT_FONT_W * s) / 2u;
	for (uint32_t i = 0; i < n * BOOT_FONT_W; i++) {
		const uint8_t ch = t[i / BOOT_FONT_W];
		const uint32_t col = boot_font[ch >= 0x20 && ch < 0x7F ? ch - 0x20 : '?' - 0x20][i % BOOT_FONT_W];
		for (uint32_t fy = 0; fy < BOOT_FONT_H; fy++) {
			const uint32_t from = fy;
			while (fy < BOOT_FONT_H && (col >> fy & 1u) != 0) {
				fy++;
			}
			if (fy != from) {
				fill(p, x0 + i * s, y + from * s, s, (fy - from) * s, WHITE);
			}
		}
	}
}

// A white frame, a black gap and the filled part. The gap is black already: the screen starts cleared, and hiding
// the bar clears its whole area
static void bar(const boot_panel_t *p, uint32_t percent)
{
	const layout_t l = layout(p);
	const uint32_t s = l.text, x = BAR_MARGIN * s, w = p->width - 2u * x, y = l.bar, h = BAR_H * s;
	if (percent > 100u) {
		fill(p, x, y, w, h, 0);
		return;
	}
	for (uint32_t i = 0; i < 2; i++) {
		fill(p, x, y + i * (h - s), w, s, WHITE);
		fill(p, x + i * (w - s), y, s, h, WHITE);
	}
	const uint32_t in = w - 4u * s, done = in * percent / 100u;
	fill(p, x + 2u * s, y + 2u * s, done, h - 4u * s, BAR_COLOR);
	fill(p, x + 2u * s + done, y + 2u * s, in - done, h - 4u * s, 0);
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
