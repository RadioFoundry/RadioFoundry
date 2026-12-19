// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// AT-D578UV panel and its bus (lcd_d578uv.c), for the application and the first stage
#ifndef LCD_D578UV_H
#define LCD_D578UV_H

#include "display/st7735/st7735.h"

#define D578UV_LCD_W	160u
#define D578UV_LCD_H	128u

extern const st7735_t d578uv_panel;
// The control lines as outputs, idle: chip select, D/C, the write and read strobes high, out of reset
void d578uv_lcd_pins(void);

#endif
