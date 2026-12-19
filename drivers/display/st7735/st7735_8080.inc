// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// An ST7735's 8-bit 8080 bus on GPIO, included by a board's panel file after its pins.h: data on LCD_DATA_PORT from
// bit LCD_DATA_SHIFT (LCD_DATA_MASK), the write strobe LCD_WR_PORT / LCD_WR_BIT (PIN_LCD_WR), D/C PIN_LCD_RS, chip
// select PIN_LCD_CS, reset PIN_LCD_RESET, no read strobe. Defines st7735_8080_bus and st7735_8080_pins(). The board may
// define ST7735_8080_LOCK / ST7735_8080_UNLOCK, taken around each transfer (data lines shared with a key scan), and,
// for its first stage, ST7735_8080_CORE_HZ, the core clock the stage and a flash stub draw at. Keeps nothing in RAM: a
// flash stub draws through the first stage's copy (boot/boot_gfx.h).
#include "display/st7735/st7735.h"
#include "mcu_io.h"
#ifndef BOOT_STAGE
#include "hal_time.h"
#endif

// One byte: the data lines in one store, then WR low and high. The panel takes the byte on WR's rising edge; WR low is
// held for three stores, above the 15 ns minimum at 120 MHz, and the whole cycle stays over the 66 ns write cycle
static inline void st7735_8080_put(uint8_t v)
{
	mcu_port_put(LCD_DATA_PORT, (uint16_t)(v << LCD_DATA_SHIFT), (uint16_t)((uint8_t)~v << LCD_DATA_SHIFT));
	mcu_pin_write(LCD_WR_PORT, LCD_WR_BIT, false);
	mcu_pin_write(LCD_WR_PORT, LCD_WR_BIT, false);
	mcu_pin_write(LCD_WR_PORT, LCD_WR_BIT, false);
	mcu_pin_write(LCD_WR_PORT, LCD_WR_BIT, true);
	mcu_pin_write(LCD_WR_PORT, LCD_WR_BIT, true);
}

// The data lines are outputs only while the panel is selected: a key scan may drive them its own way in between. The
// first stage scans no keys and has no lock
static void st7735_8080_begin(void)
{
#if defined(ST7735_8080_LOCK) && !defined(BOOT_STAGE)
	ST7735_8080_LOCK();
#endif
	mcu_pin_out(LCD_DATA_PORT, LCD_DATA_MASK, false, false);
	mcu_pin_write(PIN_LCD_CS, false);
}

static void st7735_8080_end(void)
{
	mcu_pin_write(PIN_LCD_CS, true);
#if defined(ST7735_8080_UNLOCK) && !defined(BOOT_STAGE)
	ST7735_8080_UNLOCK();
#endif
}

static void st7735_8080_cmd(uint8_t c)
{
	mcu_pin_write(PIN_LCD_RS, false);
	st7735_8080_put(c);
	mcu_pin_write(PIN_LCD_RS, true);
}

static void st7735_8080_data(const uint8_t *d, uint32_t n)
{
	for (uint32_t i = 0; i < n; i++) {
		st7735_8080_put(d[i]);
	}
}

static void st7735_8080_pixels(const uint16_t *px, uint32_t n, bool swap_rb)
{
	for (uint32_t i = 0; i < n; i++) {
		uint16_t v = px[i];
		if (swap_rb) {
			v = (uint16_t)((v & 0x07E0) | (v >> 11) | (v << 11));
		}
		st7735_8080_put((uint8_t)(v >> 8));
		st7735_8080_put((uint8_t)v);
	}
}

static void st7735_8080_reset(bool level)
{
	mcu_pin_write(PIN_LCD_RESET, level);
}

#ifdef BOOT_STAGE
// No tick in the first stage, and nothing kept in RAM: a loop of at least 3 cycles a pass at the core clock the stage
// and the stub run at, so never shorter than asked
static void st7735_8080_delay_ms(uint32_t ms)
{
	uint32_t n = ms * (ST7735_8080_CORE_HZ / 3000u);
	__asm volatile("1: subs %0, %0, #1\n\tbne 1b" : "+r"(n) : : "cc");
}
#else
#define st7735_8080_delay_ms hal_delay_ms
#endif

static const st7735_bus_t st7735_8080_bus = {
	.begin = st7735_8080_begin,
	.end = st7735_8080_end,
	.cmd = st7735_8080_cmd,
	.data = st7735_8080_data,
	.pixels = st7735_8080_pixels,
	.reset = st7735_8080_reset,
	.delay_ms = st7735_8080_delay_ms,
};

// The control lines as outputs, idle: chip select, D/C and the write strobe high, out of reset
static inline void st7735_8080_pins(void)
{
	mcu_pin_out(PIN_LCD_CS, true, false);
	mcu_pin_out(PIN_LCD_RS, true, false);
	mcu_pin_out(PIN_LCD_WR, true, false);
	mcu_pin_out(PIN_LCD_RESET, true, false);
}
