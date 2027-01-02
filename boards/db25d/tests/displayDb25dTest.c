// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The DB25-D's display bus (boards/db25d/display_db25d.c, platform/hrc7000/ssi.c) against a simulated SPI controller
// with a small FIFO and a panel that samples D/C and CS with every byte: the panel gets the same bytes over SPI2 as
// over the bit-banged bus, D/C and CS never change with a byte still going out, and the FIFO is kept filled.
#include <stdint.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#define PLATFORM_HRC7000_H	// the parts of these headers the two files use, below
#define DB25D_H
#define CONFIG_BACKLIGHT_TEST	0
#define HRC_APB_HZ		84000000u
#define GPIOC_BASE		0x14110000u
#define GPIO_DR			0x00u
#define SYS_BASE		0x11000000u
#define SPI2_BASE		0x140E0000u
#define IO_DIPLEX2		REG32(SYS_BASE + 0x3Cu)
#define REG32(a)		(*reg(a))
#include "clock_math.h"
#include "hal_display.h"
#include "pins.h"

typedef struct { uint8_t ch; uint32_t cfg, rpt, period; } hrc_backlight_t;
static void hrc_backlight_pwm(const hrc_backlight_t *bl, uint8_t percent) { (void)bl; (void)percent; }
static uint32_t hrc_gpio_bit(uint8_t pin) { return 1u << (pin & 31u); }
static uint32_t hrc_irq_save(void) { return 0; }
static void hrc_irq_restore(uint32_t s) { (void)s; }
static uint16_t strap;
static uint16_t hrc_adc_read(uint8_t ch) { (void)ch; return strap; }
void hal_delay_ms(uint32_t ms) { (void)ms; }
void hrc_ssi_init(uint32_t base, uint16_t baudr);
void hrc_ssi_select(uint32_t base, bool active);
bool hrc_ssi_xfer(uint32_t base, const uint8_t *tx, uint8_t *rx, uint32_t len);
bool hrc_ssi_write(uint32_t base, const uint8_t *tx, uint32_t len);
bool hrc_ssi_drain(uint32_t base);

static int failures;
#define CHECK(cond) do { if (!(cond)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); failures++; } } while (0)

// The panel: every byte with CS low, bit 8 = D/C
static uint16_t got[2][60000];
static uint32_t n_got[2];
static int run;
static bool cs = true, dc, scl;
static void panel_byte(uint8_t v)
{
	CHECK(!cs);
	if (n_got[run] < 60000u) {
		got[run][n_got[run]++] = (uint16_t)(v | (dc ? 0x100u : 0u));
	}
}

// The controller: DEPTH bytes in each FIFO, a byte in the shifter for SHIFT register accesses. rx_n stops at DEPTH as
// the real one does (more is dropped)
#define DEPTH		4u
#define SHIFT		5u
#define UNWRITTEN	0xFFFFFFFFu
static uint8_t fifo[DEPTH], shifter;
static uint32_t tx_n, rx_n, left, idle_gaps, busy_changes, stuck;
static uint32_t slot, slot_reg, ser, other;
static uint32_t dr_c;
static uint8_t bb_byte, bb_n;

static void step(void)
{
	if (left != 0 && stuck == 0 && --left == 0) {
		panel_byte(shifter);
		rx_n += rx_n < DEPTH;
		if (tx_n == 0) {
			idle_gaps++;
		}
	}
	if (left == 0 && tx_n != 0 && ser != 0) {
		shifter = fifo[0];
		memmove(fifo, fifo + 1, --tx_n);
		left = SHIFT;
	}
}

// What the last access wrote: known only at the next one
static void settle(void)
{
	if (slot_reg == SPI2_BASE + 0x60u && slot != UNWRITTEN) {
		CHECK(tx_n < DEPTH);
		if (tx_n < DEPTH) {
			fifo[tx_n++] = (uint8_t)slot;
		}
	} else if (slot_reg == SPI2_BASE + 0x60u) {
		rx_n -= rx_n != 0;
	} else if (slot_reg == SPI2_BASE + 0x10u) {
		CHECK(slot == 1u || (tx_n == 0 && left == 0));
		ser = slot;
	} else if (slot_reg == GPIOC_BASE + GPIO_DR) {
		bool clk = (slot & hrc_gpio_bit(PIN_LCD_SCL)) != 0;
		if (clk && !scl) {
			bb_byte = (uint8_t)((bb_byte << 1) | ((slot & hrc_gpio_bit(PIN_LCD_SDA)) ? 1u : 0u));
			if (++bb_n == 8u) {
				panel_byte(bb_byte);
				bb_n = 0;
			}
		}
		scl = clk;
		dr_c = slot;
	}
	slot_reg = 0;
}

static uint32_t *reg(uint32_t a)
{
	settle();
	step();
	slot_reg = a;
	if (a == SPI2_BASE + 0x28u) {
		slot = (tx_n != 0 || left != 0 ? 1u : 0u) | (tx_n < DEPTH ? 2u : 0u) | (tx_n == 0 ? 4u : 0u) |
			(rx_n != 0 ? 8u : 0u);
	} else if (a == SPI2_BASE + 0x60u) {
		slot = UNWRITTEN;
	} else if (a == GPIOC_BASE + GPIO_DR) {
		slot = dr_c;
	} else if (a == SPI2_BASE + 0x10u) {
		slot = ser;
	} else {
		return &other;
	}
	return &slot;
}

static void hrc_pin_write(uint8_t pin, bool level)
{
	settle();
	if (pin == PIN_LCD_CS || pin == PIN_LCD_DC) {
		busy_changes += tx_n != 0 || left != 0 || bb_n != 0;
	}
	if (pin == PIN_LCD_CS) {
		cs = level;
	} else if (pin == PIN_LCD_DC) {
		dc = level;
	}
}
static void hrc_pin_out(uint8_t pin, bool level) { hrc_pin_write(pin, level); }

#include "../../../platform/hrc7000/ssi.c"
#include "../display_db25d.c"

static uint8_t fb[LCD_W / 2u * LCD_H];
static uint16_t pal[16];

static bool panel_saw(const uint16_t *bytes, uint32_t len)
{
	for (uint32_t i = 0; i + len <= n_got[run]; i++) {
		if (memcmp(got[run] + i, bytes, len * sizeof *bytes) == 0)
			return true;
	}
	return false;
}

static void draw(uint16_t adc)
{
	strap = adc;
	n_got[run] = 0;
	db25d_display.init();
	static const uint16_t vcom[] = { 0xC5, 0x112 };
	static const uint16_t gamma[] = { 0xE0, 0x104, 0x122 };
	CHECK(panel_saw(vcom, sizeof vcom / sizeof vcom[0]));
	CHECK(panel_saw(gamma, sizeof gamma / sizeof gamma[0]));
	uint32_t n = n_got[run];
	db25d_display.flush_indexed(fb, pal, 0, 16);
	// Red, green, blue and yellow through indexed scanout, in panel wire order.
	static const uint16_t pixels[] = { 0x2C, 0x1F8, 0x100, 0x107, 0x1E0, 0x100, 0x11F, 0x1FF, 0x1E0 };
	CHECK(n_got[run] >= n + 10u + sizeof pixels / sizeof pixels[0] &&
	      memcmp(got[run] + n + 10u, pixels, sizeof pixels) == 0);
	db25d_display.flush_indexed(fb, pal, 124, 128);
	settle();
	CHECK(cs && dc && tx_n == 0 && left == 0);
}

int main(void)
{
	for (uint32_t i = 0; i < sizeof fb; i++) {
		fb[i] = (uint8_t)(i * 37u + 11u);
	}
	for (uint32_t i = 0; i < 16; i++) {
		pal[i] = (uint16_t)(0x1111u * i ^ 0x00F1u);	// high and low bytes differ
	}
	pal[0] = 0xF800;
	pal[1] = 0x07E0;
	pal[2] = 0x001F;
	pal[3] = 0xFFE0;
	fb[0] = 0x01;
	fb[1] = 0x23;
	run = 0;
	draw(100);		// bit-banged
	CHECK(bb_n == 0 && idle_gaps == 0);
	run = 1;
	draw(2);		// SPI2
	CHECK(n_got[0] > 2u * LCD_W * (LCD_H + 20u) && n_got[0] < 60000u);
	CHECK(n_got[1] == n_got[0] && memcmp(got[0], got[1], n_got[0] * sizeof got[0][0]) == 0);
	CHECK(busy_changes == 0);
	CHECK(rx_n == 0);

	// A row leaves without a gap between its bytes: the FIFO runs dry only around the window commands
	idle_gaps = 0;
	db25d_display.flush_indexed(fb, pal, 0, 16);
	settle();
	CHECK(idle_gaps < 40u);

	// xfer still answers one byte for one byte after a write
	uint8_t in[2] = { 0, 0 };
	cs = false;
	hrc_ssi_select(SPI2_BASE, true);
	CHECK(hrc_ssi_xfer(SPI2_BASE, in, in, 2));
	settle();
	CHECK(rx_n == 0);

	// A controller that stops: write and drain give up, they don't hang
	stuck = 1;
	uint8_t many[2u * DEPTH + 2u] = { 0 };
	CHECK(!hrc_ssi_write(SPI2_BASE, many, sizeof many));
	CHECK(!hrc_ssi_drain(SPI2_BASE));

	printf(failures ? "displayDb25dTest: %d FAILED\n" : "displayDb25dTest: OK\n", failures);
	return failures != 0;
}
