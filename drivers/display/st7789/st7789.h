// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// ST7789-class 240x320 color TFT controller on an 8-bit 8080 bus (docs/spec/hardware-dm32.md 7). Generic: the board
// supplies the bus and the panel's orientation. The frame buffer is RGB565 or 16 colors (4 bits a pixel, with a
// palette), and may be smaller than the panel by an integer factor: every pixel is then sent as a scale x scale block.
// A board without the RAM for a frame buffer draws through a window instead (st7789_open).
#ifndef ST7789_H
#define ST7789_H

#include <stdint.h>
#include <stdbool.h>

typedef struct {
	void (*begin)(void);			// take the bus
	void (*end)(void);
	void (*cmd)(uint8_t c);			// one byte with D/C low
	void (*data)(const uint8_t *d, uint32_t n);	// bytes with D/C high
	void (*pixels)(const uint16_t *px, uint32_t n);	// RGB565, each sent high byte first
	void (*reset)(bool level);		// reset pin level (low = in reset)
	void (*delay_ms)(uint32_t ms);
	// Optional (NULL: rows go through pixels): n pixels of a 16-color row (two a byte, high nibble left) through the
	// palette, sent as pixels would. Spares the bus a line buffer pass where a pixel costs the CPU most
	void (*pixels4)(const uint8_t *row, const uint16_t *palette, uint32_t n);
} st7789_bus_t;

#define ST7789_MAX_LINE		320u	// longest panel row in pixels

typedef struct {
	const st7789_bus_t *bus;
	uint16_t width, height;		// panel pixels in the chosen orientation (240 x 320 portrait, 320 x 240 landscape)
	uint8_t madctl;			// memory access control (0xC0: portrait turned 180 degrees)
	bool invert;			// display inversion for normal colors (some panels need it)
	uint8_t scale;			// frame buffer pixel -> scale x scale panel pixels (1 or more)
} st7789_t;

// Reset, init table, clear the frame memory to black, display on
void st7789_init(const st7789_t *p);
// Send frame buffer rows y0 .. y1-1 of a (width / scale) x (height / scale) RGB565 buffer (native uint16 order)
void st7789_write_rows(const st7789_t *p, const uint16_t *fb, uint16_t y0, uint16_t y1);
// The same from a 16-color frame buffer: two pixels a byte (high nibble left), palette of 16 RGB565 colors
void st7789_write_rows_indexed(const st7789_t *p, const uint8_t *fb, const uint16_t *palette, uint16_t y0, uint16_t y1);
// Rows y0 .. y1-1 of a 16-color frame buffer of w pixels a row (stride (w + 1) / 2) that covers a part of the panel
// from (x, y) (hal_display_t fb_safe_area: the safe area inside the insets), at scale 1. Clipped to the panel
void st7789_write_window_indexed(const st7789_t *p, const uint8_t *fb, const uint16_t *palette, uint16_t x, uint16_t y,
				 uint16_t w, uint16_t y0, uint16_t y1);
// x0 .. x1-1, y0 .. y1-1 in one color. Uses no RAM but the stack
void st7789_fill(const st7789_t *p, uint16_t x0, uint16_t y0, uint16_t x1, uint16_t y1, uint16_t color);
// Drawing without a frame buffer: take the bus and open the window x0 .. x1-1, y0 .. y1-1 for its pixels, row by row
// (bus->pixels, any number at a time), or with read for reading the panel's memory back, which the board does itself.
// st7789_close gives the bus back
void st7789_open(const st7789_t *p, uint16_t x0, uint16_t y0, uint16_t x1, uint16_t y1, bool read);
void st7789_close(const st7789_t *p);
// Send the panel p's madctl again: the board turned the picture (and set width and height to match)
void st7789_orient(const st7789_t *p);
void st7789_invert(const st7789_t *p, bool on);
void st7789_display_on(const st7789_t *p, bool on);

// The init command stream (for tests): bytes as { cmd, n, data[n] } entries, ended by cmd 0
extern const uint8_t st7789_init_seq[];

#endif
