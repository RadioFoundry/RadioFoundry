// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// AnyTone AT-D168UV display: the 160x128 panel on its GPIO bus (lcd_d168uv.c), 16 colors from a 4 bpp frame buffer, as
// on the other 160x128 radios. The backlight's level is PWM on PB0 (TIM3 CH3).
#include "d168uv.h"
#include "config.h"
#include "pins.h"
#include "mcu_io.h"
#include "lcd_d168uv.h"

#define BL_TIM		3u
#define BL_CH		3u
#define BL_HZ		10000u	// well above flicker, within what the backlight's switch follows
#define BL_STEPS	1000u
// Duty per 10 % of brightness. The light starts near 170 and looks almost full by 350, so 10-90 % rise by one factor
// a step over that (the eye sees the light by ratio): 10 % at 210, the least a user wants, 90 % at 350. 100 % is full.
// Below 10 % (the idle dim) down to 180, the least that reads
#define BL_FLOOR	180u
static const uint16_t bl_steps[10] = { 210, 218, 228, 240, 255, 272, 294, 319, 350, BL_STEPS };

static bool ready;
static bool bl_pwm;	// the timer took the pin: else the level is only on or off
static uint16_t bl_duty;

static void bl_raw(uint16_t v)
{
	bl_duty = v > BL_STEPS ? BL_STEPS : v;
	if (bl_pwm) {
		mcu_pwm_set(BL_TIM, BL_CH, bl_duty);
	} else {
		mcu_pin_write(PIN_BACKLIGHT, bl_duty != 0);
	}
}

static uint16_t bl_raw_now(void) { return bl_duty; }

static uint16_t bl_duty_of(uint8_t pct)
{
	if (pct == 0u) {
		return 0;
	}
	if (pct > 100u) {
		pct = 100u;
	}
	if (pct <= 10u) {
		return (uint16_t)(BL_FLOOR + (bl_steps[0] - BL_FLOOR) * (pct - 1u) / 9u);
	}
	uint8_t i = (uint8_t)(pct / 10u - 1u), r = (uint8_t)(pct % 10u);
	return r == 0u ? bl_steps[i] : (uint16_t)(bl_steps[i] + (bl_steps[i + 1u] - bl_steps[i]) * r / 10u);
}

void d168uv_backlight(uint8_t percent)
{
	bl_raw(bl_duty_of(percent));
}

static void init(void)
{
	d168uv_lcd_pins();
	mcu_pin_out(PIN_BACKLIGHT, false, false);
	bl_pwm = mcu_pwm_init(BL_TIM, BL_CH, BL_HZ, BL_STEPS);
	if (bl_pwm) {
		mcu_pin_af(PIN_BACKLIGHT, 0, false);
	}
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
	.backlight_raw_max = BL_STEPS,
	.set_backlight_raw = bl_raw,
	.backlight_raw = bl_raw_now,
};
