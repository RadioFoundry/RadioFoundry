// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// AT-D578UV display: the 160x128 ST7735S-class TFT on its GPIO bus (lcd_d578uv.c), 16 colors from a 4 bpp frame
// buffer. The backlight is on the RF bus (radio_d578uv.c).
#include "d578uv.h"
#include "config.h"
#include "pins.h"
#include "mcu_io.h"
#include "lcd_d578uv.h"

#define LCD_W		D578UV_LCD_W
#define LCD_H		D578UV_LCD_H

static bool ready;

static void init(void)
{
	d578uv_lcd_pins();
	st7735_init(&d578uv_panel);
	ready = true;
}

static void flush(const void *fb, const uint16_t *palette, uint16_t y0, uint16_t y1)
{
	if (ready) {
		st7735_write_rows_indexed(&d578uv_panel, (const uint8_t *)fb, palette, y0, y1);
	}
}

static void set_backlight(uint8_t percent)
{
	d578uv_backlight(percent);
}

const hal_display_t d578uv_display = {
	.width = LCD_W,
	.height = LCD_H,
	.bpp = 4,
	.inset_top = DISPLAY_INSET_TOP,
	.inset_bottom = DISPLAY_INSET_BOTTOM,
	.inset_left = DISPLAY_INSET_LEFT,
	.inset_right = DISPLAY_INSET_RIGHT,
	.init = init,
	.flush_indexed = flush,
	.set_backlight = set_backlight,
};
