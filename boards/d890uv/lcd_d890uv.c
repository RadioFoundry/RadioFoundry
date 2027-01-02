// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// AT-D890UV panel, shared by the application (display_d890uv.c) and the first stage's screen (stage_d890uv.c): a 1.77"
// 160x128 ST7735S on the shared 8080 GPIO bus (st7735_8080.inc, pins.h). The data lines are also the keypad's drive
// lines, so in the application every transfer holds the board's bus lock.
#include "lcd_d890uv.h"
#include "pins.h"
#ifndef BOOT_STAGE
#include "d890uv.h"
#define ST7735_8080_LOCK	d890uv_bus_lock
#define ST7735_8080_UNLOCK	d890uv_bus_unlock
#endif
#define ST7735_8080_CORE_HZ	D890UV_CORE_HZ
#include "display/st7735/st7735_8080.inc"

// The panel is 128 columns by 160 rows, no offsets, BGR. The landscape frame is rows and columns exchanged (MV) with
// the row order reversed (MY): MADCTL 0xA8, the type's 0xA0 plus BGR. Which way up and left to right is to be checked
// on the radio (0x40 and 0x80 in madctl_xor flip the axes)
const st7735_t d890uv_panel = {
	.bus = &st7735_8080_bus,
	.type = 0,
	.madctl_xor = 0x08,
	.width = D890UV_LCD_W,
	.height = D890UV_LCD_H,
};

void d890uv_lcd_pins(void)
{
	st7735_8080_pins();
}
