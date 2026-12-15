// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// AT-D168UV panel and its bus (lcd_d168uv.c), for the application and the first stage
#ifndef LCD_D168UV_H
#define LCD_D168UV_H

#include "display/st7735/st7735.h"

#define D168UV_LCD_W	128u
#define D168UV_LCD_H	160u

extern const st7735_t d168uv_panel;
// The control lines as outputs, idle: chip select, D/C and the write strobe high, out of reset
void d168uv_lcd_pins(void);

#endif
