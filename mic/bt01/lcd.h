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

// The colors, from the theme in use (lcd_theme): RadioFoundry's dark theme (core/ui/ui_screens.c, ui_theme_set) first
typedef struct {
	color_t bg, fg, dim, line, tx, rx, warn, idle, focus, hint_bg, priv, strip, amber, orange;
} theme_t;
enum { THEME_DARK, THEME_LIGHT, THEME_NIGHT, THEME_CONTRAST, THEME_N };
extern const theme_t *th;
extern const char *const theme_name[THEME_N];
void lcd_theme(unsigned t);
#define C_BG		(th->bg)
#define C_FG		(th->fg)
#define C_DIM		(th->dim)
#define C_LINE		(th->line)
#define C_TX		(th->tx)
#define C_RX		(th->rx)
#define C_WARN		(th->warn)
#define C_IDLE		(th->idle)
#define C_FOCUS		(th->focus)
#define C_HINT_BG	(th->hint_bg)
#define C_PRIV		(th->priv)
#define C_STRIP		(th->strip)
#define C_AMBER		(th->amber)
#define C_ORANGE	(th->orange)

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
// Text in cells of f->w x f->h on a plain background, clipped at maxw pixels (0: the screen's edge); the width drawn
int lcd_text(const font_t *f, int x, int y, const char *s, color_t fg, color_t bg, int maxw);
// The same, padded with background to exactly w pixels (a field that is redrawn in place)
void lcd_field(const font_t *f, int x, int y, int w, const char *s, color_t fg, color_t bg);
int lcd_text_w(const font_t *f, const char *s);
// A pill: a rounded box of height h with the text centered in it; its width
int lcd_pill(const font_t *f, int x, int y, int h, int pad, const char *s, color_t fg, color_t bg, color_t under);

#endif
