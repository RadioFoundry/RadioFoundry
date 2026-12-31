// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// RadioFoundry BT01 mic firmware: drawing on the panel (drivers/display/st7789 on the bus in panel.c)
#include <string.h>
#include "pins.h"
#include "panel.h"
#include "hw.h"
#include "lcd.h"

// The themes. The pill colors keep their meaning in each (TX red, RX green or amber, a warning orange or yellow), and
// text on them stays readable: RX and NO LINK draw in the background color, IDLE and TX in the text color
#define T(bg, fg, dim, line, tx, rx, warn, idle, focus, hint, priv, strip, amber, orange) 	{bg, fg, dim, line, tx, rx, warn, idle, focus, hint, priv, strip, amber, orange}
static const theme_t themes[THEME_N] = {
	// RadioFoundry dark
	T(RGB565(0, 0, 0), RGB565(255, 255, 255), RGB565(168, 168, 168), RGB565(72, 72, 72), RGB565(224, 32, 32),
	  RGB565(40, 184, 72), RGB565(240, 168, 0), RGB565(96, 96, 96), RGB565(32, 96, 200), RGB565(32, 32, 32),
	  RGB565(64, 140, 255), RGB565(216, 216, 216), RGB565(255, 179, 71), RGB565(242, 96, 31)),
	// Light, for daylight
	T(RGB565(255, 255, 255), RGB565(0, 0, 0), RGB565(88, 88, 88), RGB565(190, 190, 190), RGB565(200, 0, 0),
	  RGB565(0, 128, 40), RGB565(200, 110, 0), RGB565(150, 150, 150), RGB565(150, 190, 255), RGB565(224, 224, 224),
	  RGB565(0, 80, 200), RGB565(40, 40, 40), RGB565(190, 90, 0), RGB565(210, 70, 10)),
	// Night: red on black, nothing bright
	T(RGB565(0, 0, 0), RGB565(230, 50, 30), RGB565(140, 30, 20), RGB565(60, 0, 0), RGB565(255, 0, 0),
	  RGB565(200, 110, 0), RGB565(230, 140, 0), RGB565(80, 16, 8), RGB565(100, 0, 0), RGB565(24, 0, 0),
	  RGB565(150, 40, 80), RGB565(180, 40, 20), RGB565(220, 90, 20), RGB565(200, 50, 10)),
	// High contrast
	T(RGB565(0, 0, 0), RGB565(255, 255, 255), RGB565(230, 230, 230), RGB565(255, 255, 255), RGB565(255, 0, 0),
	  RGB565(0, 255, 0), RGB565(255, 255, 0), RGB565(0, 0, 220), RGB565(0, 0, 220), RGB565(0, 0, 0),
	  RGB565(0, 200, 255), RGB565(255, 255, 255), RGB565(255, 255, 0), RGB565(255, 140, 0)),
};
#undef T
const theme_t *th = &themes[THEME_DARK];
const char *const theme_name[THEME_N] = {"Dark", "Light", "Night", "Contrast"};

void lcd_theme(unsigned t)
{
	th = &themes[t < THEME_N ? t : THEME_DARK];
}

// The fonts: RadioFoundry's JetBrains Mono Bold, 2 bits a pixel (core/ui/fonts, OFL-1.1, LICENSES/OFL-1.1.txt). ASCII only
#define FONT_LATIN1 0
#include "ui/fonts/jbmono_8x16.inc"
#include "ui/fonts/jbmono_12x24.inc"
#include "ui/fonts/jbmono_16x32.inc"
const font_t font_8x16 = {JBMONO_8X16_W, JBMONO_8X16_H, JBMONO_8X16_ASCENT, 2, jbmono_8x16_bits, jbmono_8x16_index};
const font_t font_12x24 = {JBMONO_12X24_W, JBMONO_12X24_H, JBMONO_12X24_ASCENT, 2, jbmono_12x24_bits,
			   jbmono_12x24_index};
const font_t font_16x32 = {JBMONO_16X32_W, JBMONO_16X32_H, JBMONO_16X32_ASCENT, 2, jbmono_16x32_bits,
			   jbmono_16x32_index};
#define FONT_W_MAX	JBMONO_16X32_W	// the widest of them

// The panel in its present orientation (lcd_orient); the picture's colors need its inversion on
static st7789_t panel = {
	.bus = &panel_bus,
	.width = LCD_PANEL_W,
	.height = LCD_PANEL_H,
	.invert = true,
	.scale = 1,
};

void panel_wait(uint32_t ms)
{
	delay_ms(ms);
}

static void window(int x, int y, int w, int h)
{
	st7789_open(&panel, (uint16_t)x, (uint16_t)y, (uint16_t)(x + w), (uint16_t)(y + h), false);
}

static void done(void)
{
	st7789_close(&panel);
}

// One byte from the panel: RD low, wait out the read access time (a frame memory read is the slowest, ~340 ns on the
// usual controllers), sample, RD high
static uint8_t rd(void)
{
	mcu_pin_write(PIN_LCD_RD, false);
	for (volatile int i = 0; i < 12; i++) {
	}
	uint8_t v = (uint8_t)GPIOB->ISTAT;
	mcu_pin_write(PIN_LCD_RD, true);
	for (volatile int i = 0; i < 4; i++) {
	}
	return v;
}

// The screenshot: n pixels from pixel number pos (row-major), read back from the panel's own memory (RAMRD, 0x2E) as
// RGB565 little endian into out. On an 8-bit bus the controller answers 3 bytes a pixel (6 bits of red, green, blue
// each, top-aligned) after a dummy byte. PB0-7 are inputs while it reads; the key rows (PB4-7) are only scanned between
// panel accesses, so nothing else drives them then
void lcd_read(unsigned pos, unsigned n, uint8_t *out)
{
	int y = (int)pos / LCD_W, x = (int)pos % LCD_W;
	st7789_open(&panel, 0, (uint16_t)y, panel.width, panel.height, true);
	uint32_t ctl0 = GPIOB->CTL0;
	GPIOB->CTL0 = 0x44444444u;	// PB0-7 floating inputs
	(void)rd();			// the dummy byte
	for (int i = 0; i < x; i++) {
		(void)rd();
		(void)rd();
		(void)rd();
	}
	for (unsigned i = 0; i < n; i++) {
		uint8_t r = rd(), g = rd(), b = rd();
		uint16_t c = (uint16_t)(((r & 0xF8u) << 8) | ((g & 0xFCu) << 3) | (b >> 3));
		out[2u * i] = (uint8_t)c;
		out[2u * i + 1u] = (uint8_t)(c >> 8);
	}
	GPIOB->CTL0 = ctl0;
	done();
}

void lcd_fill(int x, int y, int w, int h, color_t c)
{
	if (x < 0) {
		w += x;
		x = 0;
	}
	if (y < 0) {
		h += y;
		y = 0;
	}
	if (x + w > LCD_W) {
		w = LCD_W - x;
	}
	if (y + h > LCD_H) {
		h = LCD_H - y;
	}
	if (w <= 0 || h <= 0) {
		return;
	}
	st7789_fill(&panel, (uint16_t)x, (uint16_t)y, (uint16_t)(x + w), (uint16_t)(y + h), c);
}

// RadioFoundry's mark, as core/ui/ui_screens.c draws it (same project, MIT): a hexagon with a skyline behind a
// handheld radio, signal arcs either side of its antenna, from shapes on a 1024 grid, so no bitmap. Color panels only
static const color_t M_ORANGE = RGB565(242, 96, 31), M_SKY = RGB565(203, 74, 24), M_CREAM = RGB565(255, 243, 220),
	M_BROWN = RGB565(59, 23, 9), M_AMBER = RGB565(255, 179, 71), M_PEACH = RGB565(255, 217, 168);

static bool in_rrect(int px_, int py, int x, int y, int w, int h, int r)
{
	if (px_ < x || px_ >= x + w || py < y || py >= y + h) {
		return false;
	}
	int cx = px_ < x + r ? x + r : px_ >= x + w - r ? x + w - r - 1 : px_;
	int cy = py < y + r ? y + r : py >= y + h - r ? y + h - r - 1 : py;
	return (px_ - cx) * (px_ - cx) + (py - cy) * (py - cy) <= r * r;
}

// The color at one point of the 1024 grid, or -1 outside the hexagon
static int mark_color(int X, int Y)
{
	int ax = X > 512 ? X - 512 : 512 - X, ay = Y > 512 ? Y - 512 : 512 - Y;
	if (ay * 1000 + ax * 577 > 482000 || ax > 417) {
		return -1;
	}
	if (in_rrect(X, Y, 434, 193, 37, 311, 18) || in_rrect(X, Y, 553, 441, 46, 74, 14) ||
	    in_rrect(X, Y, 397, 482, 230, 370, 46)) {
		if (in_rrect(X, Y, 448, 532, 129, 63, 7)) {
			return M_AMBER;
		}
		if (in_rrect(X, Y, 436, 519, 152, 89, 11)) {
			return M_BROWN;
		}
		for (int i = 0; i < 3; i++) {
			if (in_rrect(X, Y, 436, 652 + 37 * i, 152, 15, 7)) {
				return M_BROWN;
			}
		}
		if ((X - 512) * (X - 512) + (Y - 800) * (Y - 800) <= 23 * 23) {
			return M_BROWN;
		}
		return M_CREAM;
	}
	static const short ring[3][2] = {{76, 22}, {122, 20}, {168, 18}};
	int dx = X - 452, dy = Y - 286, d2 = dx * dx + dy * dy, ady = dy < 0 ? -dy : dy, adx = dx < 0 ? -dx : dx;
	if (ady * 100 <= adx * 90) {
		for (int i = 0; i < 3; i++) {
			int r = ring[i][0], hw = ring[i][1] / 2;
			if (d2 >= (r - hw) * (r - hw) && d2 <= (r + hw) * (r + hw)) {
				return M_PEACH;
			}
		}
	}
	if (X >= 30 && X < 994) {
		int roof = 490 - 120 * ((X - 30) % 241) / 241;
		if (Y >= roof || (X >= 678 && X < 762 && Y >= 230 && Y < 260) || (X >= 690 && X < 750 && Y >= 250) ||
		    (X >= 223 && X < 267 && Y >= 270)) {
			return M_SKY;
		}
	}
	return M_ORANGE;
}

// The mark, r = the hexagon's radius in pixels (1.73 r wide, 2 r tall), centered on cx, cy: one window, streamed
void lcd_mark(int cx, int cy, int r, color_t bg)
{
	window(cx - r, cy - r, 2 * r, 2 * r);
	for (int dy = -r; dy < r; dy++) {
		color_t px[16];
		unsigned n = 0;
		for (int dx = -r; dx < r; dx++) {
			int c = mark_color(512 + (2 * dx + 1) * 241 / r, 512 + (2 * dy + 1) * 241 / r);
			px[n++] = c >= 0 ? (color_t)c : bg;
			if (n == 16u || dx == r - 1) {
				panel_bus.pixels(px, n);
				n = 0;
			}
		}
	}
	done();
}

int lcd_w = LCD_PANEL_W, lcd_h = LCD_PANEL_H;
static unsigned orient;
const char *const orient_name[ORIENT_N] = {"upright", "sideways left", "sideways right", "upside down"};

// MADCTL for each way: the panel's own portrait; rows and columns swapped plus one mirror, a quarter turn either way
// (the swap alone, 0x20, shows the picture mirrored across its diagonal: build 9); both mirrors, a half turn
void lcd_orient(unsigned o)
{
	static const uint8_t madctl[ORIENT_N] = {0x00, 0x60, 0xA0, 0xC0};
	orient = o < ORIENT_N ? o : 0u;
	bool wide = orient == ORIENT_LEFT || orient == ORIENT_RIGHT;
	panel.width = wide ? LCD_PANEL_H : LCD_PANEL_W;
	panel.height = wide ? LCD_PANEL_W : LCD_PANEL_H;
	panel.madctl = madctl[orient];
	lcd_w = panel.width;
	lcd_h = panel.height;
	st7789_orient(&panel);
}

unsigned lcd_orientation(void)
{
	return orient;
}

void lcd_init(void)
{
	st7789_init(&panel);	// upright, cleared to black
}

// ---- text ----
static const uint8_t *glyph(const font_t *f, char ch, int *top, int *rows)
{
	uint8_t c = (uint8_t)ch;
	if (c < 0x20u || c > 0x7Eu) {
		c = '?';
	}
	const uint8_t *g = f->bits + f->index[c - 0x20u];
	*top = g[0];
	*rows = g[1];
	return g + 2;
}

static color_t blend(color_t fg, color_t bg, unsigned a)	// a of 3
{
	unsigned r = (((fg >> 11) & 31u) * a + ((bg >> 11) & 31u) * (3u - a)) / 3u;
	unsigned g = (((fg >> 5) & 63u) * a + ((bg >> 5) & 63u) * (3u - a)) / 3u;
	unsigned b = ((fg & 31u) * a + (bg & 31u) * (3u - a)) / 3u;
	return (color_t)((r << 11) | (g << 5) | b);
}

int lcd_text_w(const font_t *f, const char *s)
{
	return (int)strlen(s) * f->w;
}

int lcd_text(const font_t *f, int x, int y, const char *s, color_t fg, color_t bg, int maxw)
{
	color_t c[4] = {bg, blend(fg, bg, 1), blend(fg, bg, 2), fg};
	int lim = maxw > 0 && x + maxw < LCD_W ? x + maxw : LCD_W;
	int x0 = x, stride = (f->w * f->bpp + 7) / 8;
	for (; *s != '\0' && x + f->w <= lim; s++, x += f->w) {
		int top, rows;
		const uint8_t *g = glyph(f, *s, &top, &rows);
		window(x, y, f->w, f->h);
		for (int r = 0; r < f->h; r++) {
			const uint8_t *row = r >= top && r < top + rows ? g + (r - top) * stride : NULL;
			color_t px[FONT_W_MAX];
			for (int i = 0; i < f->w; i++) {
				px[i] = row != NULL ? c[(row[i >> 2] >> (6 - 2 * (i & 3))) & 3u] : bg;
			}
			panel_bus.pixels(px, f->w);
		}
		done();
	}
	return x - x0;
}

void lcd_field(const font_t *f, int x, int y, int w, const char *s, color_t fg, color_t bg)
{
	int d = lcd_text(f, x, y, s, fg, bg, w);
	if (d < w) {
		lcd_fill(x + d, y, w - d, f->h, bg);
	}
}

int lcd_pill(const font_t *f, int x, int y, int h, int pad, const char *s, color_t fg, color_t bg, color_t under)
{
	int w = lcd_text_w(f, s) + 2 * pad;
	lcd_fill(x + 2, y, w - 4, h, bg);
	lcd_fill(x, y + 2, 2, h - 4, bg);
	lcd_fill(x + w - 2, y + 2, 2, h - 4, bg);
	lcd_fill(x, y, 2, 2, under);		// the corners: rounded by one pixel
	lcd_fill(x, y + h - 2, 2, 2, under);
	lcd_fill(x + w - 2, y, 2, 2, under);
	lcd_fill(x + w - 2, y + h - 2, 2, 2, under);
	lcd_fill(x + 1, y + 1, 1, 1, bg);
	lcd_fill(x + 1, y + h - 2, 1, 1, bg);
	lcd_fill(x + w - 2, y + 1, 1, 1, bg);
	lcd_fill(x + w - 2, y + h - 2, 1, 1, bg);
	lcd_text(f, x + pad, y + (h - f->h) / 2, s, fg, bg, 0);
	return w;
}
