// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The BT01's panel on its bus, for drivers/display/st7789: 240x320, 8 data lines on PB0-7, written by the program.
// Shared by the firmware (lcd.c) and the BL2's screen (stage_bt01.c), so nothing here is kept in RAM. PB4-7 are the key
// rows too: the keys are scanned only between panel accesses, with the panel's select high
#ifndef BT01_PANEL_H
#define BT01_PANEL_H

#include "display/st7789/st7789.h"

#define LCD_PANEL_W	240u
#define LCD_PANEL_H	320u

extern const st7789_bus_t panel_bus;
void panel_pins(void);
// At least so many ms: the firmware's (lcd.c) and the BL2's (stage_bt01.c) own, for the panel's start-up
void panel_wait(uint32_t ms);

#endif
