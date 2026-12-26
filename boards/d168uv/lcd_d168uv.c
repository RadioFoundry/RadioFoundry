// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// AT-D168UV panel, shared by the application (display_d168uv.c) and the first stage's screen (stage_d168uv.c): a 1.77"
// 160x128 ST7735S-class TFT on the shared 8080 GPIO bus (st7735_8080.inc, pins.h). The data lines are also the keypad's
// drive lines, so in the application every transfer holds the board's bus lock.
#include "lcd_d168uv.h"
#include "pins.h"
#ifndef BOOT_STAGE
#include "d168uv.h"
#define ST7735_8080_LOCK	d168uv_bus_lock
#define ST7735_8080_UNLOCK	d168uv_bus_unlock
#endif
#define ST7735_8080_CORE_HZ	D168UV_CORE_HZ
#include "display/st7735/st7735_8080.inc"

// The panel is 128 columns by 160 rows, BGR, mounted portrait with both axes reversed (MADCTL 0xC8: the type's
// 0xA0 without MV, plus MY and BGR). 0x40 and 0x80 in madctl_xor flip the axes if the picture is upside down
const st7735_t d168uv_panel = {
	.bus = &st7735_8080_bus,
	.type = 0,
	.madctl_xor = 0x68,
	.width = D168UV_LCD_W,
	.height = D168UV_LCD_H,
};

void d168uv_lcd_pins(void)
{
	st7735_8080_pins();
}
