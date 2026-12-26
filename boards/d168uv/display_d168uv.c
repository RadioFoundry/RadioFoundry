// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// AnyTone AT-D168UV display: the 160x128 panel on its GPIO bus (lcd_d168uv.c), 16 colors from a 4 bpp frame buffer, as
// on the other 160x128 radios. The backlight is on or off on PB0 for now.
#include "d168uv.h"
#include "config.h"
#include "pins.h"
#include "mcu_io.h"
#include "lcd_d168uv.h"

static bool ready;

void d168uv_backlight(uint8_t percent)
{
	mcu_pin_write(PIN_BACKLIGHT, percent != 0);
}

static void init(void)
{
	d168uv_lcd_pins();
	mcu_pin_out(PIN_BACKLIGHT, false, false);
	st7735_init(&d168uv_panel);
	ready = true;
}

static void flush(const void *fb, const uint16_t *palette, uint16_t y0, uint16_t y1)
{
	if (ready) {
		st7735_write_rows_indexed(&d168uv_panel, (const uint8_t *)fb, palette, y0, y1);
	}
}

const hal_display_t d168uv_display = {
	.width = D168UV_LCD_W,
	.height = D168UV_LCD_H,
	.bpp = 4,
	.inset_top = DISPLAY_INSET_TOP,
	.inset_bottom = DISPLAY_INSET_BOTTOM,
	.inset_left = DISPLAY_INSET_LEFT,
	.inset_right = DISPLAY_INSET_RIGHT,
	.init = init,
	.flush_indexed = flush,
	.set_backlight = d168uv_backlight,
};
