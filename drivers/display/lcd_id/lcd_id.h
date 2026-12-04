// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Identification reads of 8080-bus TFT controllers, for bring-up: which controller answers, and on which command/data
// line. The registers are the read commands the public datasheets of ST7735/ST7735S-, ILI9163-, HX8353- and
// ILI9341-class controllers share: read display ID (0x04), read display status (0x09), ID1-ID3 (0xDA-0xDC) and the
// ILI-style ID4 (0xD3). An 8080 read answers a dummy byte first; the raw bytes keep it. Generic: the board supplies the
// bus and knows the pins.
#ifndef LCD_ID_H
#define LCD_ID_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

#define LCD_ID_REGS	6
#define LCD_ID_BYTES	19	// every register's bytes, dummies included (lcd_id.c)
// lcd_id_fmt's text: "04:" and two hex digits a byte per register, comma separated, and the NUL
#define LCD_ID_TEXT	(LCD_ID_BYTES * 2 + LCD_ID_REGS * 4)

typedef struct {
	void (*cmd)(uint8_t c);		// one byte with D/C low; the bus has settled when it returns
	uint8_t (*read)(void);		// one read strobe with D/C high
	void (*delay_ms)(uint32_t ms);
} lcd_id_bus_t;

typedef struct {
	uint8_t raw[LCD_ID_BYTES];
} lcd_id_t;

// Every register, in order, with its dummy byte. Reads only: no command here changes the controller's state
void lcd_id_read(const lcd_id_bus_t *bus, lcd_id_t *id);
// Software reset (0x01) and sleep out (0x11), each with the datasheets' 120 ms wait: for a controller that answers
// nothing cold. The only writes of this file
void lcd_id_wake(const lcd_id_bus_t *bus);
// Every byte 0xFF: nothing drove a bus that rests pulled up
bool lcd_id_silent(const lcd_id_t *id);
bool lcd_id_equal(const lcd_id_t *a, const lcd_id_t *b);
// Every byte the same (a bus held at one level): true, with the byte in *v
bool lcd_id_uniform(const lcd_id_t *id, uint8_t *v);
// "04:xxxxxxxx,09:xxxxxxxxxx,da:xxxx,db:xxxx,dc:xxxx,d3:xxxxxxxx" (the dummy byte first). Returns the characters
// written; nothing (an empty string) when cap is below LCD_ID_TEXT
size_t lcd_id_fmt(const lcd_id_t *id, char *buf, size_t cap);
// The bytes alone, two hex digits each in the same order (LCD_ID_HEX with the NUL); empty when cap is below LCD_ID_HEX
#define LCD_ID_HEX	(LCD_ID_BYTES * 2 + 1)
size_t lcd_id_hex(const lcd_id_t *id, char *buf, size_t cap);

#endif
