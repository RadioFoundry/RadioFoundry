// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The BT01's panel on its bus: an ST7789V, 240x320, 8 data lines on PB0-7, written by the program. Shared by the
// firmware (lcd.c) and the BL2's screen (stage_bt01.c), which keeps nothing in RAM. PB4-7 are the key rows too: the
// keys are scanned only between panel accesses, with the panel's select high
#ifndef LCD_BUS_H
#define LCD_BUS_H

#include <stddef.h>
#include "pins.h"

#define LCD_PANEL_W	240u
#define LCD_PANEL_H	320u

static inline __attribute__((always_inline)) void lcd_bus(uint8_t b)
{
	GPIOB->OCTL = (GPIOB->OCTL & 0xFF00u) | b;
	mcu_pin_write(PIN_LCD_WR, false);
	__NOP();
	mcu_pin_write(PIN_LCD_WR, true);
}

static inline void lcd_cmd(uint8_t c)
{
	mcu_pin_write(PIN_LCD_DC, false);
	lcd_bus(c);
	mcu_pin_write(PIN_LCD_DC, true);
}

static inline void lcd_cmd_data(uint8_t c, const uint8_t *d, unsigned n)
{
	mcu_pin_write(PIN_LCD_CS, false);
	lcd_cmd(c);
	for (unsigned i = 0; i < n; i++) {
		lcd_bus(d[i]);
	}
	mcu_pin_write(PIN_LCD_CS, true);
}

// The window's columns and rows, then the memory command given (0x2C write, 0x2E read): the select stays low
static inline void lcd_window(int x, int y, int w, int h, uint8_t mem)
{
	uint16_t x1 = (uint16_t)(x + w - 1), y1 = (uint16_t)(y + h - 1);
	mcu_pin_write(PIN_LCD_CS, false);
	lcd_cmd(0x2A);
	lcd_bus((uint8_t)(x >> 8));
	lcd_bus((uint8_t)x);
	lcd_bus((uint8_t)(x1 >> 8));
	lcd_bus((uint8_t)x1);
	lcd_cmd(0x2B);
	lcd_bus((uint8_t)(y >> 8));
	lcd_bus((uint8_t)y);
	lcd_bus((uint8_t)(y1 >> 8));
	lcd_bus((uint8_t)y1);
	lcd_cmd(mem);
}

static inline void lcd_done(void)
{
	mcu_pin_write(PIN_LCD_CS, true);
}

static inline __attribute__((always_inline)) void lcd_px(uint16_t c)
{
	lcd_bus((uint8_t)(c >> 8));
	lcd_bus((uint8_t)c);
}

static inline void lcd_bus_pins(void)
{
	mcu_pin_out(GPIOB, 0x00F0u, true, false);	// the key rows idle high
	mcu_pin_out(GPIOB, 0x000Fu, false, false);
	mcu_pin_out(PIN_LCD_RD, true, false);
	mcu_pin_out(PIN_LCD_CS, true, false);
	mcu_pin_out(PIN_LCD_RESET, true, false);
	mcu_pin_out(PIN_LCD_DC, true, false);
	mcu_pin_out(PIN_LCD_WR, true, false);
}

// The panel's start-up: its reset, sleep out, portrait, 16 bits a pixel, inverted (an IPS panel), its voltage and gamma
// settings, its memory cleared to color, display on. wait: at least so many ms
static inline void lcd_panel_start(void (*wait)(uint32_t ms), uint16_t color)
{
	static const uint8_t porch[] = { 0x0C, 0x0C, 0x00, 0x33, 0x33 };
	static const uint8_t gp[] = { 0xD0, 0x08, 0x0E, 0x0A, 0x0A, 0x06, 0x38, 0x44, 0x50, 0x29, 0x15, 0x16, 0x33, 0x36 };
	static const uint8_t gn[] = { 0xD0, 0x07, 0x0D, 0x09, 0x08, 0x06, 0x33, 0x33, 0x4D, 0x28, 0x16, 0x15, 0x33, 0x35 };
	// One byte each: the register and its value
	static const uint8_t one[][2] = {
		{ 0xB7, 0x71 }, { 0xBB, 0x25 }, { 0xC0, 0x2C }, { 0xC2, 0x01 }, { 0xC3, 0x14 }, { 0xC4, 0x20 },
		{ 0xC6, 0x0F }, { 0x36, 0x00 }, { 0x3A, 0x55 },
	};
	static const uint8_t d0[] = { 0xA4, 0xA1 };

	mcu_pin_write(PIN_LCD_RESET, true);
	wait(5);
	mcu_pin_write(PIN_LCD_RESET, false);
	wait(20);
	mcu_pin_write(PIN_LCD_RESET, true);
	wait(120);
	lcd_cmd_data(0x11, NULL, 0);	// sleep out
	wait(120);
	lcd_cmd_data(0xB2, porch, sizeof porch);
	for (unsigned i = 0; i < sizeof one / sizeof one[0]; i++) {
		lcd_cmd_data(one[i][0], &one[i][1], 1);
	}
	lcd_cmd_data(0xD0, d0, sizeof d0);
	lcd_cmd_data(0xE0, gp, sizeof gp);
	lcd_cmd_data(0xE1, gn, sizeof gn);
	lcd_cmd_data(0x21, NULL, 0);	// inversion on
	lcd_window(0, 0, LCD_PANEL_W, LCD_PANEL_H, 0x2C);
	for (uint32_t i = 0; i < LCD_PANEL_W * LCD_PANEL_H; i++) {
		lcd_px(color);
	}
	lcd_done();
	lcd_cmd_data(0x29, NULL, 0);	// display on
}

#endif
