// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// AT-D890UV panel and its bus (lcd_d890uv.c), for the application and the first stage
#ifndef LCD_D890UV_H
#define LCD_D890UV_H

#include "display/st7735/st7735.h"

#define D890UV_LCD_W	160u
#define D890UV_LCD_H	128u

extern const st7735_t d890uv_panel;
// The control lines as outputs, idle: chip select, D/C and the write strobe high, out of reset
void d890uv_lcd_pins(void);

#endif
