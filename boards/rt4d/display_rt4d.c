// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// RT-4D display: 128x64 UC1701/ST7565-class LCD on a write-only serial bus bit-banged on port B (clock PB3, data PB5,
// command/data PB4), chip select PA15, reset PF6, backlight PA3. The stock init, the COM direction and the bottom-up
// page addressing (0xB7 - page) are reproduced exactly; the frame buffer transposition comes from
// drivers/display/st7567 (hardware-rt4d.md, "Display").
#include <stddef.h>
#include "pins.h"
#include "platform.h"
#include "config.h"
#include "hal_time.h"
#include "hal_display.h"
#include "display/st7567/st7567.h"
#include "rt4d_math.h"

#define CLK	AT32_PIN(3)	// PB3, idles high
#define DAT	AT32_PIN(5)	// PB5, MSB first
#define CD	AT32_PIN(4)	// PB4, low = command
#define CS	AT32_PIN(15)	// PA15, low = selected
#define RST	AT32_PIN(6)	// PF6, low = in reset
#define BL	AT32_PIN(3)	// PA3

static bool ready;
static void backlight_init(void);

// Data is set while the clock is low and taken on the rising edge (UC1701/ST7565 serial timing). Port B's other pins are written
// with interrupts off, so a task or handler that drives them cannot lose its write to this read-modify-write
static void send_byte(uint8_t v)
{
	uint32_t s = __get_PRIMASK();
	__disable_irq();
	for (uint8_t m = 0x80; m != 0; m >>= 1) {
		at32_pin_write(GPIOB, CLK, false);
		at32_pin_write(GPIOB, DAT, (v & m) != 0);
		at32_pin_write(GPIOB, CLK, true);
	}
	__set_PRIMASK(s);
}

static void cmd(uint8_t c)
{
	at32_pin_write(GPIOB, CD, false);
	send_byte(c);
}

static void data(const uint8_t *d, uint32_t n)
{
	at32_pin_write(GPIOB, CD, true);
	while (n-- != 0) {
		send_byte(*d++);
	}
}

// The frame buffer's rows to the controller's page bytes. The panel runs with its COM scan reversed (C8) and pages
// addressed from the bottom (0xB7 - page), which puts a page's first row in the byte's most significant bit; the
// generic ST7567 helper puts it in bit 0, so this builds the page with the reversed bit order.
static void page_bytes(const uint8_t *fb, uint8_t page, uint8_t out[ST7567_WIDTH])
{
	const uint8_t *rows = fb + (uint32_t)page * 8u * (ST7567_WIDTH / 8u);
	for (uint8_t x = 0; x < ST7567_WIDTH; x++) {
		uint8_t b = 0;
		for (uint8_t r = 0; r < 8; r++) {
			if (rows[r * (ST7567_WIDTH / 8u) + (x >> 3)] & (0x80u >> (x & 7u))) {
				b |= (uint8_t)(1u << (7u - r));
			}
		}
		out[x] = b;
	}
}

// One page's byte column address: the page command counts from the bottom (0xB7 - page) because the panel runs with
// its COM scan reversed (0xC8), then the column's high and low nibbles
static void goto_page(uint8_t page)
{
	cmd((uint8_t)(0xB7u - page));
	cmd(0x10u);
	cmd(0x00u);
}

static void init(void)
{
	at32_pin_out(GPIOA, CS, true, false);
	at32_pin_out(GPIOB, CLK, true, false);
	at32_pin_out(GPIOB, CD, false, false);
	at32_pin_out(GPIOB, DAT, false, false);
	at32_pin_out(GPIOF, RST, true, false);
	at32_pin_out(GPIOA, BL, false, false);
	at32_pin_write(GPIOA, BL, true);

	at32_pin_write(GPIOF, RST, false);
	hal_delay_ms(10);
	at32_pin_write(GPIOF, RST, true);
	hal_delay_ms(10);

	at32_pin_write(GPIOA, CS, false);
	cmd(0xE2);	// reset
	hal_delay_ms(1);
	cmd(0x2C);	// booster, then regulator and follower, each with its settling time
	hal_delay_ms(5);
	cmd(0x2E);
	hal_delay_ms(5);
	cmd(0x2F);
	hal_delay_ms(5);
	cmd(0x25);	// V0 resistor ratio
	cmd(0x81);	// electronic volume
	cmd(0x1A);	// contrast, the panel's measured default
	cmd(0xA2);	// 1/9 bias
	cmd(0xC8);	// COM scan reversed
	cmd(0xA0);	// SEG normal
	cmd(0x40);	// start line 0
	cmd(0xB0);	// page 0
	cmd(0xA6);	// normal display
	cmd(0xAF);	// display on

	static const uint8_t zero[ST7567_WIDTH];
	for (uint8_t pg = 0; pg < ST7567_PAGES; pg++) {
		goto_page(pg);
		data(zero, ST7567_WIDTH);
	}
	at32_pin_write(GPIOA, CS, true);
	ready = true;
}

static void flush(const void *fb, uint16_t y0, uint16_t y1)
{
	if (!ready || fb == NULL) {
		return;
	}
	if (y1 > ST7567_HEIGHT) {
		y1 = ST7567_HEIGHT;
	}
	if (y0 >= y1) {
		return;
	}
	uint8_t line[ST7567_WIDTH];
	at32_pin_write(GPIOA, CS, false);
	for (uint8_t pg = (uint8_t)(y0 / 8u); pg <= (uint8_t)((y1 - 1u) / 8u); pg++) {
		page_bytes((const uint8_t *)fb, pg, line);
		goto_page(pg);
		data(line, ST7567_WIDTH);
	}
	at32_pin_write(GPIOA, CS, true);
}

// PA3 is TMR9_CH2 on MUX2 (AT32F423 RM table 6-1). TMR9 sits on APB2 (144 MHz), so a 720-count
// period gives a 200 kHz PWM with 1 % steps: C2DT = percent * 720 / 100. The earlier dark-panel
// attempt configured the pin before the display init, whose plain GPIO set-up then put PA3 back in
// output mode and disconnected the timer; the pin is configured here instead, and init() no longer
// writes it as a GPIO.
#define TMR9_BASE	0x40014000u
#define TMR9_CTRL1	(*(volatile uint32_t *)(TMR9_BASE + 0x00u))
#define TMR9_CCM1	(*(volatile uint32_t *)(TMR9_BASE + 0x18u))
#define TMR9_CCER	(*(volatile uint32_t *)(TMR9_BASE + 0x20u))
#define TMR9_DIV	(*(volatile uint32_t *)(TMR9_BASE + 0x28u))
#define TMR9_PR		(*(volatile uint32_t *)(TMR9_BASE + 0x2Cu))
#define TMR9_C2DT	(*(volatile uint32_t *)(TMR9_BASE + 0x38u))
#define TMR9_BRK	(*(volatile uint32_t *)(TMR9_BASE + 0x44u))
#define TMR9_EVEG	(*(volatile uint32_t *)(TMR9_BASE + 0x14u))

static void backlight_init(void)
{
	CRM_APB2EN |= (1u << 16);		// TMR9EN
	(void)CRM_APB2EN;
	at32_pin_af(GPIOA, BL, 2, false);	// PA3 = TMR9_CH2, MUX2
	TMR9_CTRL1 = 0;
	TMR9_CCM1 = (6u << 12);			// C2OCTRL = PWM mode A, C2C = 0 (output)
	TMR9_CCM1 |= (1u << 11);		// C2OBEN
	TMR9_CCER = (1u << 4);			// C2EN, active high
	TMR9_DIV = 0;
	TMR9_PR = RT4D_BACKLIGHT_PERIOD - 1u;
	TMR9_C2DT = RT4D_BACKLIGHT_PERIOD;	// full on until the first set_backlight
	TMR9_BRK = (1u << 15);			// OEN: the advanced timer's main output enable
	TMR9_EVEG = 1u;				// load PR/DIV now
	TMR9_CTRL1 = (1u << 0);			// TMREN
}

static void set_backlight(uint8_t percent)
{
	(void)percent;
	at32_pin_write(GPIOA, BL, true);	// recovery: PA3 plain GPIO on, the known-lit path
}

const hal_display_t rt4d_display = {
	.width = ST7567_WIDTH,
	.height = ST7567_HEIGHT,
	.bpp = 1,
	.init = init,
	.flush = flush,
	.set_backlight = set_backlight,
};
