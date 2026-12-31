// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The BT01's panel bus (panel.h)
#include "pins.h"
#include "panel.h"

static inline __attribute__((always_inline)) void put(uint8_t b)
{
	GPIOB->OCTL = (GPIOB->OCTL & 0xFF00u) | b;
	mcu_pin_write(PIN_LCD_WR, false);
	__NOP();
	mcu_pin_write(PIN_LCD_WR, true);
}

static void begin(void)
{
	mcu_pin_write(PIN_LCD_CS, false);
}

static void end(void)
{
	mcu_pin_write(PIN_LCD_CS, true);
}

static void cmd(uint8_t c)
{
	mcu_pin_write(PIN_LCD_DC, false);
	put(c);
	mcu_pin_write(PIN_LCD_DC, true);
}

static void data(const uint8_t *d, uint32_t n)
{
	while (n-- != 0u) {
		put(*d++);
	}
}

static void pixels(const uint16_t *px, uint32_t n)
{
	while (n-- != 0u) {
		uint16_t c = *px++;
		put((uint8_t)(c >> 8));
		put((uint8_t)c);
	}
}

static void reset(bool level)
{
	mcu_pin_write(PIN_LCD_RESET, level);
}

const st7789_bus_t panel_bus = {
	.begin = begin,
	.end = end,
	.cmd = cmd,
	.data = data,
	.pixels = pixels,
	.reset = reset,
	.delay_ms = panel_wait,
};

void panel_pins(void)
{
	mcu_pin_out(GPIOB, 0x00F0u, true, false);	// the key rows idle high
	mcu_pin_out(GPIOB, 0x000Fu, false, false);
	mcu_pin_out(PIN_LCD_RD, true, false);
	mcu_pin_out(PIN_LCD_CS, true, false);
	mcu_pin_out(PIN_LCD_RESET, true, false);
	mcu_pin_out(PIN_LCD_DC, true, false);
	mcu_pin_out(PIN_LCD_WR, true, false);
}
