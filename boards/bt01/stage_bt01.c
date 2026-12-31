// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// AnyTone BT01 steps in the BL2 (boot/stage_board.h): the power latch first (the mic runs only while it or the power
// key holds the supply), the application's clock, the LED and the panel for a mic with no application, the USBD core's
// own D+ pull-up. No battery check and no charging screen: the stage starts the application, which has both
#include "stage_board.h"
#include "pins.h"
#include "panel.h"

// The latch before the power key is let go, the speaker amplifier off
static void safe(void)
{
	mcu_jtag_release();
	mcu_pin_out(PIN_POWER_LATCH, true, false);
	mcu_pin_out(PIN_AMP_OFF, true, false);
}

static uint32_t clock(void)
{
	return mcu_clock_init(BT01_CRYSTAL_HZ, BT01_CORE_HZ) ? BT01_CORE_HZ : 0u;
}

// On USB power the mic carries on, and this returns
static void power_off(void)
{
	mcu_pin_out(PIN_POWER_LATCH, false, false);
}

static void leds_off(void)
{
	mcu_pin_in(PIN_LED, MCU_PULL_NONE);
}

// Green: the mic's own update mode blinks red
static void led_no_app(bool on)
{
	if (on) {
		mcu_pin_out(PIN_LED, false, false);
	} else {
		leds_off();
	}
}

static void usb_attach(void)
{
	USB_CFG &= ~USB_CFG_PULLUP_OFF;
}

// No tick and nothing kept in RAM: a flash stub draws through the panel with the stage's RAM overwritten. A loop of at
// least 3 cycles a pass at the core clock, so never shorter than asked
void panel_wait(uint32_t ms)
{
	uint32_t n = ms * (BT01_CORE_HZ / 3000u) + 1u;
	__asm volatile("1: subs %0, %0, #1\n\tbne 1b" : "+r"(n) : : "cc");
}

static void panel_light(bool on)
{
	mcu_dac_init(DAC_BACKLIGHT);
	mcu_dac_write(DAC_BACKLIGHT, on ? 200u << 4 : 0u);
}

static const st7789_t lcd = {
	.bus = &panel_bus,
	.width = LCD_PANEL_W,
	.height = LCD_PANEL_H,
	.invert = true,
	.scale = 1,
};

static void panel_start(void)
{
	mcu_jtag_release();		// PB3 and PB4 are data lines
	panel_pins();
	st7789_init(&lcd);
	panel_light(true);
}

static void panel_rect(uint16_t x, uint16_t y, uint16_t w, uint16_t h, const uint16_t *px, bool fill)
{
	if (fill) {
		st7789_fill(&lcd, x, y, (uint16_t)(x + w), (uint16_t)(y + h), px[0]);
		return;
	}
	st7789_open(&lcd, x, y, (uint16_t)(x + w), (uint16_t)(y + h), false);
	panel_bus.pixels(px, (uint32_t)w * h);
	st7789_close(&lcd);
}

static const boot_panel_t panel = {
	.width = LCD_PANEL_W,
	.height = LCD_PANEL_H,
	.start = panel_start,
	.rect = panel_rect,
	.light = panel_light,
};

const stage_board_t stage_board = {
	.safe = safe,
	.clock = clock,
	.power_off = power_off,
	.leds_off = leds_off,
	.led_no_app = led_no_app,
	.usb_attach = usb_attach,
	.panel = &panel,
};
