// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// AT-D578UV panel, shared by the application (display_d578uv.c) and the first stage's screen (stage_d578uv.c): a 1.77"
// 160x128 ST7735S-class TFT on the shared 8080 GPIO bus (st7735_8080.inc, pins.h), RD held high. No other circuit
// shares its lines, so the bus takes no lock.
#include "lcd_d578uv.h"
#include "pins.h"
#define ST7735_8080_CORE_HZ	D578UV_CORE_HZ
#include "display/st7735/st7735_8080.inc"

// The panel is mounted for a portrait 128x160 frame. Measured on a radio: the type's landscape is upside down (both
// axes flipped, 0xC0) and red and blue swapped (BGR, 0x08)
const st7735_t d578uv_panel = {
	.bus = &st7735_8080_bus,
	.type = 0,
	.madctl_xor = 0xC8,
	.width = D578UV_LCD_W,
	.height = D578UV_LCD_H,
};

void d578uv_lcd_pins(void)
{
	st7735_8080_pins();
	mcu_pin_out(PIN_LCD_RD, true, false);
}
