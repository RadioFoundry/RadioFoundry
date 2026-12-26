// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// AT-D168UV steps in the FOTA first stage (boot/stage_board.h): the application's clock for the install's hashing, the
// power hold (PC3, power_d168uv.c) dropped when there is no application to start or the battery is flat, the knob's
// power switch (PA0) and the charger's status (PC13) for the charging screen while off, the battery
// reading, the RGB LED, the NAND the application stages the image in (nand_d168uv.c board_nand_fota), read through
// the shared driver with the chip's ECC checked, and the panel (lcd_d168uv.c) with the backlight on. Nothing here
// programs or erases the NAND
#include <stddef.h>
#include "stage_board.h"
#include "pins.h"
#include "flash/nand_fota/nand_fota.h"
#include "bus/spi_gpio/spi_gpio.h"
#include "lcd_d168uv.h"

// As power_d168uv.c reads the volume knob's switch
static bool switch_off(void)
{
	mcu_pin_in(PIN_POWER_SWITCH, MCU_PULL_UP);
	return mcu_pin_read(PIN_POWER_SWITCH) != POWER_SWITCH_ON;
}

// The transmitter off: both TX path enables and the PA's DAC pin low
static void safe(void)
{
	mcu_pin_out(PIN_TX_EN_C4, false, false);
	mcu_pin_out(PIN_TX_EN_E6, false, false);
	mcu_pin_out(PIN_PA_DAC, false, false);
}

static uint32_t clock(void)
{
	return mcu_clock_init(D168UV_CRYSTAL_HZ, D168UV_CORE_HZ) ? D168UV_CORE_HZ : 0u;
}

// LEDs off, then the hold released: low, and an output
static void power_off(void)
{
	mcu_pin_out(PIN_LED_RED, false, false);
	mcu_pin_out(PIN_LED_BLUE, false, false);
	mcu_pin_out(PIN_POWER_HOLD, false, false);
}

// As power_d168uv.c reads the battery
static uint16_t battery_mv(void)
{
	mcu_pin_analog(PIN_BATTERY);
	mcu_adc_init();
	uint32_t sum = 0;
	for (int i = 0; i < 4; i++) {
		sum += mcu_adc_read(ADC_BATTERY);
	}
	return (uint16_t)(sum * BATTERY_NUM / (BATTERY_DEN * 4u));
}

// As power_d168uv.c reads the charger's status: low while charging
static bool charging(void)
{
	mcu_pin_in(PIN_CHARGER, MCU_PULL_UP);
	return !mcu_pin_read(PIN_CHARGER);
}

// Red and blue off, before the stage's loader
static void leds_off(void)
{
	mcu_pin_out(PIN_LED_RED, false, false);
	mcu_pin_out(PIN_LED_BLUE, false, false);
}

// Purple: red with blue
static void led_no_app(bool on)
{
	mcu_pin_out(PIN_LED_RED, on, false);
	mcu_pin_out(PIN_LED_BLUE, on, false);
}

static void chip_select(bool active)
{
	mcu_pin_write(PIN_NAND_CS, !active);
}

#define NAND_CLK(v)	mcu_pin_write(PIN_NAND_CLK, v)
#define NAND_MOSI(v)	mcu_pin_write(PIN_NAND_MOSI, v)
#define NAND_MISO()	mcu_pin_read(PIN_NAND_MISO)
SPI_GPIO_XFER(xfer, NAND_CLK, NAND_MOSI, NAND_MISO)

static const spi_bus_t bus = { .select = chip_select, .xfer = xfer };
// Filled in at run time: the stage has no initialized data
static spi_nand_t nand;

// PA15 (MISO) is JTDI out of reset: freed from JTAG first, keeping SWD
static const fota_flash_t *image(void)
{
	mcu_jtag_release();
	mcu_pin_out(PIN_NAND_CS, true, false);
	mcu_pin_out(PIN_NAND_CLK, false, false);
	mcu_pin_out(PIN_NAND_MOSI, false, false);
	mcu_pin_in(PIN_NAND_MISO, MCU_PULL_UP);
	nand.bus = &bus;
	nand.page_size = NAND_PAGE_SIZE;
	nand.spare_size = NAND_SPARE_SIZE;
	nand.pages_per_block = NAND_PAGES_PER_BLOCK;
	nand.blocks = NAND_BLOCKS;
	nand.config = NAND_CONFIG;
	nand.lock_all = NAND_LOCK_ALL;
	return nand_fota_stage_flash(&nand);
}

static void panel_light(bool on)
{
	mcu_pin_out(PIN_BACKLIGHT, on, false);
}

static void panel_start(void)
{
	d168uv_lcd_pins();
	st7735_init(&d168uv_panel);	// with the reset pulse: a transfer the restart cut short leaves the panel misreading
					// the first commands. START turns the backlight off first, so its white doesn't show
	panel_light(true);
}

static void panel_rect(uint16_t x, uint16_t y, uint16_t w, uint16_t h, const uint16_t *px, bool fill)
{
	st7735_rect(&d168uv_panel, x, y, w, h, px, fill);
}

static const boot_panel_t panel = {
	.width = D168UV_LCD_W,
	.height = D168UV_LCD_H,
	.start = panel_start,
	.rect = panel_rect,
	.light = panel_light,
};

const stage_board_t stage_board = {
	.safe = safe,
	.clock = clock,
	.power_off = power_off,
	.switch_off = switch_off,
	.battery_mv = battery_mv,
	.battery_empty_mv = BATTERY_EMPTY_MV,
	.battery_full_mv = BATTERY_FULL_MV,
	.charging = charging,
	.leds_off = leds_off,
	.led_no_app = led_no_app,
	.image = image,
	.panel = &panel,
};
