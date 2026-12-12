// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// RadioFoundry BT01 mic test firmware: the panel. PB0-7 data, PB12 CS, PB13 RESET, PB14 D/C (low command), PB15 WR
// (data taken on its rising edge), PB8 RD held high. PB4-7 are the key rows too: the keys are scanned only between
// panel writes, with CS high
#include <string.h>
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

// The fonts: RadioFoundry's JetBrains Mono Bold, 2 bits a pixel (core/ui/fonts, OFL-1.1, fonts/OFL-1.1.txt). ASCII only
#define FONT_LATIN1 0
#include "fonts/jbmono_8x16.inc"
#include "fonts/jbmono_12x24.inc"
#include "fonts/jbmono_16x32.inc"
const font_t font_8x16 = {JBMONO_8X16_W, JBMONO_8X16_H, JBMONO_8X16_ASCENT, 2, jbmono_8x16_bits, jbmono_8x16_index};
const font_t font_12x24 = {JBMONO_12X24_W, JBMONO_12X24_H, JBMONO_12X24_ASCENT, 2, jbmono_12x24_bits,
			   jbmono_12x24_index};
const font_t font_16x32 = {JBMONO_16X32_W, JBMONO_16X32_H, JBMONO_16X32_ASCENT, 2, jbmono_16x32_bits,
			   jbmono_16x32_index};

#define CS	12u
#define RST	13u
#define DC	14u
#define WR	15u

static inline void bus(uint8_t b)
{
	GPIOB->ODR = (GPIOB->ODR & 0xFF00u) | b;
	GPIOB->BRR = 1u << WR;
	__asm volatile("nop");
	GPIOB->BSRR = 1u << WR;
}

static void cmd(uint8_t c)
{
	GPIOB->BRR = 1u << DC;
	bus(c);
	GPIOB->BSRR = 1u << DC;
}

static void cmd_data(uint8_t c, const uint8_t *d, unsigned n)
{
	GPIOB->BRR = 1u << CS;
	cmd(c);
	for (unsigned i = 0; i < n; i++) {
		bus(d[i]);
	}
	GPIOB->BSRR = 1u << CS;
}

static void window(int x, int y, int w, int h)
{
	uint16_t x1 = (uint16_t)(x + w - 1), y1 = (uint16_t)(y + h - 1);
	GPIOB->BRR = 1u << CS;
	cmd(0x2A);
	bus((uint8_t)(x >> 8));
	bus((uint8_t)x);
	bus((uint8_t)(x1 >> 8));
	bus((uint8_t)x1);
	cmd(0x2B);
	bus((uint8_t)(y >> 8));
	bus((uint8_t)y);
	bus((uint8_t)(y1 >> 8));
	bus((uint8_t)y1);
	cmd(0x2C);	// then pixels, CS still low
}

static inline void px(color_t c)
{
	bus((uint8_t)(c >> 8));
	bus((uint8_t)c);
}

static inline void done(void)
{
	GPIOB->BSRR = 1u << CS;
}

// One byte from the panel: RD low, wait out the read access time (a frame memory read is the slowest, ~340 ns on the
// usual controllers), sample, RD high
#define RD	8u
static uint8_t rd(void)
{
	GPIOB->BRR = 1u << RD;
	for (volatile int i = 0; i < 12; i++) {
	}
	uint8_t v = (uint8_t)GPIOB->IDR;
	GPIOB->BSRR = 1u << RD;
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
	unsigned y = pos / LCD_W, x = pos % LCD_W;
	GPIOB->BRR = 1u << CS;
	cmd(0x2A);
	bus(0);
	bus(0);
	bus((uint8_t)((LCD_W - 1) >> 8));
	bus((uint8_t)(LCD_W - 1));
	cmd(0x2B);
	bus((uint8_t)(y >> 8));
	bus((uint8_t)y);
	bus((uint8_t)((LCD_H - 1) >> 8));
	bus((uint8_t)(LCD_H - 1));
	cmd(0x2E);
	uint32_t crl = GPIOB->CRL;
	GPIOB->CRL = 0x44444444u;	// PB0-7 floating inputs
	(void)rd();			// the dummy byte
	for (unsigned i = 0; i < x; i++) {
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
	GPIOB->CRL = crl;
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
	window(x, y, w, h);
	uint8_t hi = (uint8_t)(c >> 8), lo = (uint8_t)c;
	uint32_t n = (uint32_t)w * (uint32_t)h;
	if (hi == lo) {		// one byte value: put it on the bus once, then only strobe
		GPIOB->ODR = (GPIOB->ODR & 0xFF00u) | hi;
		// The panel's write cycle is 66 ns at least. One nop each side was too fast: the panel missed a few strobes
		// a row, so the end of a black fill over the menu's blue bar stayed blue (bench, Alpha 27)
		for (uint32_t i = 0; i < 2u * n; i++) {
			GPIOB->BRR = 1u << WR;
			__asm volatile("nop\n nop\n nop");
			GPIOB->BSRR = 1u << WR;
			__asm volatile("nop\n nop\n nop");
		}
	} else {
		for (uint32_t i = 0; i < n; i++) {
			px(c);
		}
	}
	done();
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
		for (int dx = -r; dx < r; dx++) {
			int c = mark_color(512 + (2 * dx + 1) * 241 / r, 512 + (2 * dy + 1) * 241 / r);
			px(c >= 0 ? (color_t)c : bg);
		}
	}
	done();
}

int lcd_w = 240, lcd_h = 320;
static unsigned orient;
const char *const orient_name[ORIENT_N] = {"upright", "sideways left", "sideways right", "upside down"};

// MADCTL for each way: the panel's own portrait; rows and columns swapped plus one mirror, a quarter turn either way
// (the swap alone, 0x20, shows the picture mirrored across its diagonal: build 9); both mirrors, a half turn
void lcd_orient(unsigned o)
{
	static const uint8_t madctl[ORIENT_N] = {0x00, 0x60, 0xA0, 0xC0};
	orient = o < ORIENT_N ? o : 0u;
	bool wide = orient == ORIENT_LEFT || orient == ORIENT_RIGHT;
	lcd_w = wide ? 320 : 240;
	lcd_h = wide ? 240 : 320;
	cmd_data(0x36, &madctl[orient], 1);
}

unsigned lcd_orientation(void)
{
	return orient;
}

// The panel's start-up: its own reset, sleep out, portrait 240x320, 16 bits a pixel,
// inverted (an IPS panel), then the panel's voltage and gamma settings as the mic sets them, and display on
void lcd_init(void)
{
	GPIOB->BSRR = (1u << CS) | (1u << WR) | (1u << 8);
	GPIOB->BSRR = 1u << RST;
	delay_ms(5);
	GPIOB->BRR = 1u << RST;
	delay_ms(20);
	GPIOB->BSRR = 1u << RST;
	delay_ms(120);
	cmd_data(0x11, NULL, 0);	// sleep out
	delay_ms(120);
	static const uint8_t porch[] = {0x0C, 0x0C, 0x00, 0x33, 0x33};
	static const uint8_t gp[] = {0xD0, 0x08, 0x0E, 0x0A, 0x0A, 0x06, 0x38, 0x44, 0x50, 0x29, 0x15, 0x16, 0x33, 0x36};
	static const uint8_t gn[] = {0xD0, 0x07, 0x0D, 0x09, 0x08, 0x06, 0x33, 0x33, 0x4D, 0x28, 0x16, 0x15, 0x33, 0x35};
	cmd_data(0xB2, porch, sizeof porch);
	cmd_data(0xB7, (const uint8_t[]){0x71}, 1);
	cmd_data(0xBB, (const uint8_t[]){0x25}, 1);
	cmd_data(0xC0, (const uint8_t[]){0x2C}, 1);
	cmd_data(0xC2, (const uint8_t[]){0x01}, 1);
	cmd_data(0xC3, (const uint8_t[]){0x14}, 1);
	cmd_data(0xC4, (const uint8_t[]){0x20}, 1);
	cmd_data(0xC6, (const uint8_t[]){0x0F}, 1);
	cmd_data(0xD0, (const uint8_t[]){0xA4, 0xA1}, 2);
	lcd_orient(ORIENT_UPRIGHT);
	cmd_data(0xE0, gp, sizeof gp);
	cmd_data(0xE1, gn, sizeof gn);
	cmd_data(0x3A, (const uint8_t[]){0x55}, 1);	// RGB565
	cmd_data(0x21, NULL, 0);			// inversion on
	lcd_fill(0, 0, LCD_W, LCD_H, C_BG);
	cmd_data(0x29, NULL, 0);			// display on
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
			if (r < top || r >= top + rows) {
				for (int i = 0; i < f->w; i++) {
					px(bg);
				}
				continue;
			}
			const uint8_t *row = g + (r - top) * stride;
			for (int i = 0; i < f->w; i++) {
				px(c[(row[i >> 2] >> (6 - 2 * (i & 3))) & 3u]);
			}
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
