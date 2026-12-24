// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// AT-D578UV steps in the FOTA BL2 (boot/stage_board.h): the application's clock for the install's hashing, the
// power hold (PC3, power_d578uv.c) dropped when there is no application to start, the NAND the application stages the
// image in (nand_d578uv.c board_nand_fota), read through the shared driver with the chip's ECC checked, and the panel
// (lcd_d578uv.c). A mobile: no battery to check, and its one LED is an RF chip's output, so the stage has none. The
// panel's backlight and the RF chips share the switched rail; the transmitter's lines are held off before the rail
// comes up, and the backlight is the RF bus's serial device (radio_d578uv.c aux_write). Nothing here programs or erases
// the NAND
#include <stddef.h>
#include "stage_board.h"
#include "hal_time.h"
#include "pins.h"
#include "front_io.h"
#include "flash/nand_fota/nand_fota.h"
#include "bus/spi_gpio/spi_gpio.h"
#include "lcd_d578uv.h"

#define RAIL_SETTLE_MS	150u	// as board_init waits

// The transmitter off: PE6 (TX enable) and the PA's DAC pin low. Then the baseband off: its supply enable floats from
// the reset and could leave the chip running. The application turns the chip on. The speaker amplifier muted: its line
// floats too, and an unmuted amplifier pops when the rail comes up
static void safe(void)
{
	mcu_pin_out(PIN_TX_ENABLE, false, false);
	mcu_pin_out(PIN_PA_DAC, false, false);
	mcu_pin_out(PIN_SCT_ENABLE, false, false);
	mcu_pin_out(PIN_SPK_MUTE, true, false);
}

static uint32_t clock(void)
{
	return mcu_clock_init(D578UV_CRYSTAL_HZ, D578UV_CORE_HZ) ? D578UV_CORE_HZ : 0u;
}

// The switched rail down, the chip selects on it low, then the hold released. The baseband is off since safe, and the
// speaker stays muted, as in the application's standby. A mobile's supply stays on: the stage carries on when this
// returns
static void power_off(void)
{
	mcu_pin_out(PIN_RAIL, false, false);
	mcu_pin_out(PIN_RF_CS0, false, false);
	mcu_pin_out(PIN_RF_CS1, false, false);
	mcu_pin_out(PIN_RF_CS2, false, false);
	mcu_pin_out(PIN_RF_CS3, false, false);
	mcu_pin_out(PIN_AUX_CS, false, false);
	mcu_pin_out(PIN_POWER_LATCH, false, false);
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

// PA15 (MISO), PB3 and PB4 (the RF bus) are JTAG's out of reset: freed first, keeping SWD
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

// No tick and nothing kept in RAM: a flash stub draws through the panel with the stage's RAM overwritten. A loop of at
// least 3 cycles a pass at the core clock, so never shorter than asked
static void wait_cycles(uint32_t n)
{
	n = n / 3u + 1u;
	__asm volatile("1: subs %0, %0, #1\n\tbne 1b" : "+r"(n) : : "cc");
}

#define wait_us(us)	wait_cycles((us) * (D578UV_CORE_HZ / 1000000u))
#define wait_ms(ms)	wait_cycles((ms) * (D578UV_CORE_HZ / 1000u))

// The serial device on the RF bus: 4-bit address then 8 data bits, MSB first, data set while the clock is low
static void aux_write(uint8_t addr, uint8_t val)
{
	const uint16_t frame = (uint16_t)((addr & 0xFu) << 8 | val);
	mcu_pin_write(PIN_AUX_CS, false);
	wait_us(1);
	for (int i = 11; i >= 0; i--) {
		mcu_pin_write(PIN_RF_SCLK, false);
		mcu_pin_write(PIN_RF_SDIO, ((frame >> i) & 1u) != 0);
		wait_us(1);
		mcu_pin_write(PIN_RF_SCLK, true);
		wait_us(1);
	}
	mcu_pin_write(PIN_RF_SCLK, false);
	wait_us(1);
	mcu_pin_write(PIN_AUX_CS, true);
}

// Only with the rail up: the serial device is on it
static void panel_light(bool on)
{
	if (mcu_pin_read(PIN_RAIL)) {
		aux_write(AUX_BACKLIGHT, backlight_code(on ? 100u : 0u));
	}
}

static void usb_attach(void)
{
	mcu_pin_out(PIN_USB_PULLUP, true, false);
}

// The speaker muted and every RF chip deselected (the transmitter is off since safe), then the rail up for the panel's
// backlight. The chips power up idle on it
static void panel_start(void)
{
	mcu_jtag_release();
	mcu_pin_out(PIN_SPK_MUTE, true, false);
	mcu_pin_out(PIN_RF_CS0, true, false);
	mcu_pin_out(PIN_RF_CS1, true, false);
	mcu_pin_out(PIN_RF_CS2, true, false);
	mcu_pin_out(PIN_RF_CS3, true, false);
	mcu_pin_out(PIN_AUX_CS, true, false);
	mcu_pin_out(PIN_RF_SCLK, false, false);
	mcu_pin_out(PIN_RF_SDIO, false, false);
	mcu_pin_out(PIN_POWER_LATCH, true, false);
	mcu_pin_out(PIN_RAIL, true, false);
	wait_ms(RAIL_SETTLE_MS);
	d578uv_lcd_pins();
	aux_start(aux_write);
	st7735_restart(&d578uv_panel);	// no reset pulse: no white between the application's screen and ours
	panel_light(true);
}

static void panel_rect(uint16_t x, uint16_t y, uint16_t w, uint16_t h, const uint16_t *px, bool fill)
{
	st7735_rect(&d578uv_panel, x, y, w, h, px, fill);
}

static const boot_panel_t panel = {
	.width = D578UV_LCD_W,
	.height = D578UV_LCD_H,
	.start = panel_start,
	.rect = panel_rect,
	.light = panel_light,
};

const stage_board_t stage_board = {
	.safe = safe,
	.clock = clock,
	.power_off = power_off,
	.image = image,
	.usb_attach = usb_attach,
	.panel = &panel,
};
