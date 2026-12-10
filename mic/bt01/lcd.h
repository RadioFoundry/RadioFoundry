// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// RadioFoundry BT01 mic test firmware: the 240x320 ST7789V panel (portrait as mounted; turned to any of four ways) on an 8-bit bus, drawn straight to the panel (no
// frame buffer), text in RadioFoundry's fonts (JetBrains Mono Bold, anti-aliased) and colors (its dark theme)
#ifndef BT01_LCD_H
#define BT01_LCD_H

#include <stdint.h>
#include <stdbool.h>

// The screen's size as turned now: 240x320 upright or upside down, 320x240 sideways
extern int lcd_w, lcd_h;
#define LCD_W	lcd_w
#define LCD_H	lcd_h
enum { ORIENT_UPRIGHT, ORIENT_LEFT, ORIENT_RIGHT, ORIENT_FLIPPED, ORIENT_N };
extern const char *const orient_name[ORIENT_N];

typedef uint16_t color_t;
#define RGB565(r, g, b)	((color_t)((((r) & 0xF8u) << 8) | (((g) & 0xFCu) << 3) | ((b) >> 3)))

// RadioFoundry's dark theme (core/ui/ui_screens.c, ui_theme_set)
#define C_BG		RGB565(0, 0, 0)
#define C_FG		RGB565(255, 255, 255)
#define C_DIM		RGB565(168, 168, 168)
#define C_LINE		RGB565(72, 72, 72)
#define C_TX		RGB565(224, 32, 32)
#define C_RX		RGB565(40, 184, 72)
#define C_WARN		RGB565(240, 168, 0)
#define C_IDLE		RGB565(96, 96, 96)
#define C_FOCUS		RGB565(32, 96, 200)
#define C_HINT_BG	RGB565(32, 32, 32)
#define C_PRIV		RGB565(64, 140, 255)
#define C_STRIP		RGB565(216, 216, 216)

typedef struct {
	uint8_t w, h, ascent, bpp;
	const uint8_t *bits;
	const uint16_t *index;
} font_t;
extern const font_t font_8x16, font_12x24, font_16x32;

void lcd_init(void);
void lcd_orient(unsigned o);	// turn the picture (the caller redraws)
unsigned lcd_orientation(void);
void lcd_read(unsigned pos, unsigned n, uint8_t *out);	// the screenshot: n pixels from pos, RGB565 LE
void lcd_fill(int x, int y, int w, int h, color_t c);
void lcd_mark(int cx, int cy, int r, color_t bg);	// RadioFoundry's mark (the orange hexagon), radius r
#define C_AMBER		RGB565(255, 179, 71)
#define C_ORANGE	RGB565(242, 96, 31)
// Text in cells of f->w x f->h on a plain background, clipped at maxw pixels (0: the screen's edge); the width drawn
int lcd_text(const font_t *f, int x, int y, const char *s, color_t fg, color_t bg, int maxw);
// The same, padded with background to exactly w pixels (a field that is redrawn in place)
void lcd_field(const font_t *f, int x, int y, int w, const char *s, color_t fg, color_t bg);
int lcd_text_w(const font_t *f, const char *s);
// A pill: a rounded box of height h with the text centred in it; its width
int lcd_pill(const font_t *f, int x, int y, int h, int pad, const char *s, color_t fg, color_t bg, color_t under);

#endif
