// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// AT-D890UV steps in the FOTA first stage (boot/stage_board.h): the application's clock for the install's hashing, the
// power hold (PC3, power_d890uv.c) dropped when there is no application to start or the battery is flat, the battery
// reading, the LEDs, the NAND the application stages the image in (nand_d890uv.c board_fota_image), read through
// the shared driver with the chip's ECC checked, and the panel (lcd_d890uv.c) with the backlight full on. Nothing here
// programs or erases the NAND
#include <stddef.h>
#include "stage_board.h"
#include "pins.h"
#include "flash/nand_fota/nand_fota.h"
#include "bus/spi_gpio/spi_gpio.h"
#include "u5stub_header.h"
#include "lcd_d890uv.h"

// The transmitter off: the PA enable (PA15, pulled up out of reset as JTDI) and the TX gate low
static void safe(void)
{
	mcu_pin_out(PIN_PA_ENABLE, false, false);
	mcu_pin_out(PIN_TX_GATE, false, false);
}

static uint32_t clock(void)
{
	return u5_clock_init(D890UV_CRYSTAL_HZ, D890UV_CORE_HZ) ? D890UV_CORE_HZ : 0u;
}

static void leds_off(void)
{
	u5_pin_out(PIN_LED_RED, false, false);
	u5_pin_out(PIN_LED_E3, false, false);
	u5_pin_out(PIN_LED_E4, false, false);
}

// LEDs off, then the hold released: low, and an output (the loader leaves it one, driven high)
static void power_off(void)
{
	leds_off();
	u5_pin_out(PIN_POWER_HOLD, false, false);
}

// As power_d890uv.c reads the battery, without the factory calibration's offset: that lives in the NAND
static uint16_t battery_mv(void)
{
	u5_pin_analog(PIN_BATTERY);
	u5_adc_init();
	uint32_t sum = 0;
	for (int i = 0; i < 4; i++) {
		sum += u5_adc_read(ADC_BATTERY);
	}
	return (uint16_t)(sum * BATTERY_NUM / (BATTERY_DEN * 4u));
}

// Purple: red with blue (PE3, radio_d890uv.c d890uv_led)
static void led_no_app(bool on)
{
	u5_pin_out(PIN_LED_RED, on, false);
	u5_pin_out(PIN_LED_E3, on, false);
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

static const fota_flash_t *image(void)
{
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

// The power hold and switch for the stub the stage starts with no application (U5STUB_POWER): the switch reads high
// when off, on its pull-up (power_d890uv.c)
static uint32_t port_no(const GPIO_TypeDef *g)
{
	return ((uint32_t)(uintptr_t)g - GPIOA_BASE) / (GPIOB_BASE - GPIOA_BASE);
}

#define POWER_WORD(hold, sw)			POWER_WORD_(hold, sw)
#define POWER_WORD_(hp, hm, sp, sm)		U5STUB_POWER(port_no(hp), __builtin_ctz(hm), port_no(sp), __builtin_ctz(sm), true, true)

static uint32_t stub_power(void)
{
	return POWER_WORD(PIN_POWER_HOLD, PIN_POWER_SWITCH);
}

// The backlight's pin as a plain output (the application drives it from TIM3's PWM)
static void panel_light(bool on)
{
	mcu_pin_out(PIN_BACKLIGHT, on, false);
}

static void panel_start(void)
{
	d890uv_lcd_pins();
	st7735_restart(&d890uv_panel);	// no reset pulse: no white between the application's screen and ours
	panel_light(true);
}

static void panel_rect(uint16_t x, uint16_t y, uint16_t w, uint16_t h, const uint16_t *px, bool fill)
{
	st7735_rect(&d890uv_panel, x, y, w, h, px, fill);
}

static const boot_panel_t panel = {
	.width = D890UV_LCD_W,
	.height = D890UV_LCD_H,
	.start = panel_start,
	.rect = panel_rect,
	.light = panel_light,
};

const stage_board_t stage_board = {
	.safe = safe,
	.clock = clock,
	.power_off = power_off,
	.battery_mv = battery_mv,
	.battery_empty_mv = BATTERY_EMPTY_MV_D890,
	.leds_off = leds_off,
	.led_no_app = led_no_app,
	.image = image,
	.stub_power = stub_power,
	.panel = &panel,
};
