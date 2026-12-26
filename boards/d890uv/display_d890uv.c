// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// AnyTone AT-D890UV display: the 160x128 ST7735S on its GPIO bus (lcd_d890uv.c), 16 colors from a 4 bpp frame buffer,
// as on the other 160x128 radios. The backlight is TIM3 channel 3's PWM on PB0.
#include "d890uv.h"
#include "config.h"
#include "pins.h"
#include "mcu_io.h"
#include "lcd_d890uv.h"

#define LCD_W		D890UV_LCD_W
#define LCD_H		D890UV_LCD_H
// TIM3 channel 3: 4096 steps at 7.3 kHz, the backlight driver's rate. Its range runs from 62 % duty (the dimmest the
// radio's own levels go) to full
#define BL_TIM		3u
#define BL_CH		3u
#define BL_HZ		7324u
#define BL_STEPS	4096u
#define BL_MIN_ON	0x9F6u

static bool ready;

void d890uv_backlight(uint8_t percent)
{
	if (percent > 100u) {
		percent = 100u;
	}
	uint32_t duty = percent == 0 ? 0 : BL_MIN_ON + (uint32_t)percent * (BL_STEPS - BL_MIN_ON) / 100u;
	mcu_pwm_set(BL_TIM, BL_CH, (uint16_t)duty);
}

static void init(void)
{
	d890uv_lcd_pins();
	mcu_pwm_init(BL_TIM, BL_CH, BL_HZ, BL_STEPS);
	mcu_pin_af(PIN_BACKLIGHT, BACKLIGHT_AF, false);
	st7735_init(&d890uv_panel);
	ready = true;
}

static void flush(const void *fb, const uint16_t *palette, uint16_t y0, uint16_t y1)
{
	if (ready) {
		st7735_write_rows_indexed(&d890uv_panel, (const uint8_t *)fb, palette, y0, y1);
	}
}

const hal_display_t d890uv_display = {
	.width = LCD_W,
	.height = LCD_H,
	.bpp = 4,
	.inset_top = DISPLAY_INSET_TOP,
	.inset_bottom = DISPLAY_INSET_BOTTOM,
	.inset_left = DISPLAY_INSET_LEFT,
	.inset_right = DISPLAY_INSET_RIGHT,
	.init = init,
	.flush_indexed = flush,
	.set_backlight = d890uv_backlight,
};
