// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// ST7735 / HX8353-class 8080-bus color TFT controllers, and the variant that needs the 0xFE/0xEF inter-command
// unlock (docs/spec/hardware-dm1701.md 9.2, 9.3). Generic: the board supplies the bus and knows the pins.
#ifndef ST7735_H
#define ST7735_H

#include <stdint.h>
#include <stdbool.h>

// Bus operations. Every transfer happens between begin() and end(); the driver never sleeps inside a session
typedef struct {
	void (*begin)(void);			// take the bus and select the panel
	void (*end)(void);			// deselect the panel and release the bus
	void (*cmd)(uint8_t c);			// one byte with D/C low
	void (*data)(const uint8_t *d, uint32_t n);	// bytes with D/C high
	// RGB565 pixels with D/C high, each sent high byte first; swap_rb exchanges the red and blue fields
	void (*pixels)(const uint16_t *px, uint32_t n, bool swap_rb);
	void (*reset)(bool level);		// reset pin level (low = in reset)
	void (*delay_ms)(uint32_t ms);
} st7735_bus_t;

// A panel's own analog settings, for types 0 and 1
typedef struct {
	uint8_t vcom;
	uint8_t gamma_positive[16];
} st7735_color_t;

// Panel types as the factory stores them (low two bits):
//   0: ST7735-class, normal          1: ST7735-class, rotated 180 degrees
//   2: unlock variant, flipped, RGB   3: unlock variant, normal, BGR
typedef struct {
	const st7735_bus_t *bus;
	uint8_t type;
	uint16_t width, height;		// visible area
	uint16_t col_offset, row_offset;	// panel address of visible pixel (0, 0)
	uint8_t madctl_xor;			// board correction applied on top of the type's MADCTL (0x40: flip vertically in landscape, 0x80: horizontally)
	bool force_rgb;				// RGB order even for type 3 (which is BGR by default)
} st7735_t;

// Reset the panel, run the init table for its type, clear the whole panel (hidden rows included) and turn it on
void st7735_init(const st7735_t *p);
// The same with the panel's own color in place of the init table's. A call and not a field of st7735_t, which some boards
// keep in RAM
void st7735_init_color(const st7735_t *p, const st7735_color_t *color);
// The same without the reset pulse, for a panel that may be showing something (the BL2 after the
// application): a reset panel is clear, white, until cleared. The panel came out of its own reset at power-on, and
// every register the driver sets is set again
void st7735_restart(const st7735_t *p);

// Send rows y0 .. y1-1 of a width x height RGB565 frame buffer (native uint16 order)
void st7735_write_rows(const st7735_t *p, const uint16_t *fb, uint16_t y0, uint16_t y1);

// The same from a 16-color frame buffer (4 bits a pixel, two to a byte, high nibble left, rows of (width + 1) / 2
// bytes): palette holds the 16 RGB565 colors the indexes stand for. The rows are expanded a few pixels at a time, so
// the driver needs no line buffer
void st7735_write_rows_indexed(const st7735_t *p, const uint8_t *fb, const uint16_t *palette, uint16_t y0, uint16_t y1);

// w x h pixels at (x, y) of the visible area, px holding them rows first (RGB565, native order)
void st7735_write_rect(const st7735_t *p, uint16_t x, uint16_t y, uint16_t w, uint16_t h, const uint16_t *px);

// Fill a rectangle of panel addresses (offsets not applied: for clearing hidden rows); x1, y1 exclusive
void st7735_fill_raw(const st7735_t *p, uint16_t x0, uint16_t y0, uint16_t x1, uint16_t y1, uint16_t color);

// A rectangle of pixels, or with fill one color (px[0]) over it, in display coordinates: the BL2's panel
// (boot/stage_board.h boot_panel_t.rect)
void st7735_rect(const st7735_t *p, uint16_t x, uint16_t y, uint16_t w, uint16_t h, const uint16_t *px, bool fill);

void st7735_invert(const st7735_t *p, bool on);
void st7735_display_on(const st7735_t *p, bool on);

#endif
