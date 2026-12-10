// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// DM-1702 display: a 160 x 128 Sitronix ST7735S (RDDID 7C 89 F0, measured) on FSMC bank 1, 8 bits, RS on A17, chip
// select PD6 as a GPIO (hardware-dm1702.md 6, 15; pins.h), through platform/stm32f4/fsmc_lcd and drivers/display/st7735.
// Backlight on PD8, on or off (no timer reaches PD8, so no dimming).
//
// The panel gets a hardware reset on PD13 (pins.h), then the software reset (0x01) and the datasheet's 120 ms before
// the ID reads and the driver's init (sleep out first). The data lines are the keypad's return lines: every burst holds the LCD bus lock
// (board.c), and they keep their pull-ups between bursts, as the bootloader leaves them.
//
// What the datasheet and the panel size can't settle is a build knob (board.mk), for the owner to set from what the
// screen shows:
//   LCD_MADCTL_XOR   bits flipped in MADCTL on top of the landscape default 0xA0 (MY | MV): 0x80 mirrors left-right,
//                    0x40 top-bottom, 0xC0 turns the picture 180 degrees, 0x08 swaps red and blue (the RGB/BGR bit)
//   LCD_INVERT       y: display inversion on (INVON), for a panel whose colors come out as a negative
//   LCD_COL_OFFSET,  the panel address of visible pixel (0, 0), for a controller strapped to its 132 x 162 memory (a
//   LCD_ROW_OFFSET   picture shifted with a line of noise along one edge)
#include "dm1702.h"
#include "config.h"
#include "pins.h"
#include "hal_time.h"
#include "fsmc_lcd/fsmc_lcd.h"
#if DM1702_LCD_PROBE
#include "fsmc_lcd_probe/fsmc_lcd_probe.h"
#endif

#ifndef DM1702_LCD_MADCTL_XOR
#define DM1702_LCD_MADCTL_XOR	0x00
#endif
#ifndef DM1702_LCD_INVERT
#define DM1702_LCD_INVERT	0
#endif
#ifndef DM1702_LCD_COL_OFFSET
#define DM1702_LCD_COL_OFFSET	0
#endif
#ifndef DM1702_LCD_ROW_OFFSET
#define DM1702_LCD_ROW_OFFSET	0
#endif

#define CMD_SWRESET	0x01
#define LCD_READY_MAX_MS	5000u	// the longest wait for the panel after power-on before it is driven anyway

#define LCD_HISTORY		8u	// the first tries' RDDID answers kept for the board view

static uint32_t lcd_wait_ms;
static uint8_t lcd_tries;
static uint8_t lcd_ids[LCD_HISTORY][3];

// The board view's lcd.wait_ms: how long the panel took to answer at start-up, and in how many resets
void dm1702_lcd_wait(uint32_t *ms, uint8_t *tries)
{
	*ms = lcd_wait_ms;
	*tries = lcd_tries;
}

// The board view's lcd.ids: RDDID as each of the first tries read it (n of them)
const uint8_t (*dm1702_lcd_ids(uint8_t *n))[3]
{
	*n = lcd_tries < LCD_HISTORY ? lcd_tries : (uint8_t)LCD_HISTORY;
	return lcd_ids;
}



// Write cycle in HCLK cycles (168 MHz, 5.95 ns): address set-up, data phase, turnaround (board.mk LCD_ADDSET,
// LCD_DATAST, LCD_BUSTURN). 6 + 9 + 2, about 100 ns a byte against the ST7735S's 66 ns minimum write cycle, draws on
// the radio (measured, once the panel gets its reset on PD13; the earlier white screen was the missing reset)
#ifndef DM1702_LCD_ADDSET
#define DM1702_LCD_ADDSET	6
#endif
#ifndef DM1702_LCD_DATAST
#define DM1702_LCD_DATAST	9
#endif
#ifndef DM1702_LCD_BUSTURN
#define DM1702_LCD_BUSTURN	2
#endif

static const stm32_fsmc_lcd_cfg_t bus_cfg = {
	.rs_line = LCD_RS_LINE,
	.rs_port = PIN_PORT(PIN_LCD_RS),
	.rs_pin = PIN_MASK(PIN_LCD_RS),
	.cs_port = PIN_PORT(PIN_LCD_CS),	// PD6; PD7, NE1's pin, is the SPI flash's select
	.cs_pin = PIN_MASK(PIN_LCD_CS),
	.rst_port = PIN_PORT(PIN_LCD_RST),
	.rst_pin = PIN_MASK(PIN_LCD_RST),
	.addset = DM1702_LCD_ADDSET,
	.datast = DM1702_LCD_DATAST,
	.busturn = DM1702_LCD_BUSTURN,
	.data_pull = GPIO_PULLUP,
	.lock = dm1702_lcdbus_lock,
	.unlock = dm1702_lcdbus_unlock,
};

static const st7735_t panel = {
	.bus = &stm32_fsmc_lcd_bus,
	.type = 0,		// ST7735-class, MADCTL 0xA0 before the xor
	.width = 160,
	.height = 128,
	.col_offset = DM1702_LCD_COL_OFFSET,
	.row_offset = DM1702_LCD_ROW_OFFSET,
	.madctl_xor = DM1702_LCD_MADCTL_XOR,
	.force_rgb = true,
};

static bool ready;
static hal_display_panel_t panel_id;

#if DM1702_LCD_PROBE
// The probe image (board.mk LCD_PROBE=y) runs platform/stm32f4/fsmc_lcd_probe before the driver: every FSMC address
// line A16-A21 as RS, and PE3-PE5 each held low and high as a possible enable pin (hardware-dm1702.md 14.5). A22 (PE6)
// and A23 (PE2) read held high by something outside the MCU, so they aren't touched
static const stm32_lcd_pin_t lcd_rs[] = {
	{ "a16", GPIOD, GPIO_PIN_11, 16 },
	{ "a17", GPIOD, GPIO_PIN_12, 17 },
	{ "a18", GPIOD, GPIO_PIN_13, 18 },
	{ "a19", GPIOE, GPIO_PIN_3, 19 },
	{ "a20", GPIOE, GPIO_PIN_4, 20 },
	{ "a21", GPIOE, GPIO_PIN_5, 21 },
};

static const stm32_lcd_pin_t lcd_en[] = {
	{ "pe3", GPIOE, GPIO_PIN_3, 0 },
	{ "pe4", GPIOE, GPIO_PIN_4, 0 },
	{ "pe5", GPIOE, GPIO_PIN_5, 0 },
};

static const stm32_lcd_probe_cfg_t lcd_probe = {
	.rs = lcd_rs,
	.rs_count = sizeof(lcd_rs) / sizeof(lcd_rs[0]),
	.en = lcd_en,
	.en_count = sizeof(lcd_en) / sizeof(lcd_en[0]),
	.data_rest_pull = GPIO_PULLUP,
};
#endif

static void init(void)
{
	stm32_pin_out(PIN_PORT(PIN_FLASH_CS), PIN_MASK(PIN_FLASH_CS), true, false);	// the flash deselected
	stm32_pin_out(PIN_PORT(PIN_BACKLIGHT), PIN_MASK(PIN_BACKLIGHT), false, false);
#if DM1702_LCD_PROBE
	PIN_WRITE(PIN_BACKLIGHT, true);
	dm1702_lcdbus_lock();
	stm32_fsmc_lcd_probe(&lcd_probe);
	dm1702_lcdbus_unlock();
#endif
	stm32_fsmc_lcd_init(&bus_cfg);

	// Without its hardware reset the panel answers garbage (RDDID 54 5F 5F) and ignores its init (pins.h). Reset it
	// (PD13, then the software reset) and read RDDID until the controller's 7C answers, up to LCD_READY_MAX_MS: a
	// safety net while the reset line is being confirmed. The tries and the wait are in the board view (lcd.*)
	const st7735_bus_t *b = &stm32_fsmc_lcd_bus;
	uint32_t t0 = hal_millis();
	uint8_t tries = 0;
	do {
		b->reset(false);
		hal_delay_ms(20);
		b->reset(true);
		hal_delay_ms(120);
		b->begin();
		b->cmd(CMD_SWRESET);
		b->end();
		hal_delay_ms(120);
		stm32_fsmc_lcd_read(0x04, panel_id.id, 3);	// display ID: 7C 89 F0 on the ST7735S
		if (tries < LCD_HISTORY) {
			for (uint8_t k = 0; k < 3; k++) {
				lcd_ids[tries][k] = panel_id.id[k];
			}
		}
		tries++;
	} while (panel_id.id[0] != 0x7C && hal_millis() - t0 < LCD_READY_MAX_MS);
	lcd_wait_ms = hal_millis() - t0;
	lcd_tries = tries;

	// ID1-ID3 (0xDA-0xDC) as well, for the debug link's panel view
	for (uint8_t i = 0; i < 3; i++) {
		stm32_fsmc_lcd_read((uint8_t)(0xDA + i), &panel_id.id_reg[i], 1);
	}
	panel_id.id_read = true;
	panel_id.factory = -1;
	panel_id.type = panel.type;
	panel_id.controller = panel_id.id[0] == 0x7C ? "st7735" : "unknown";
	panel_id.source = "build";

	st7735_init(&panel);
	if (DM1702_LCD_INVERT) {
		st7735_invert(&panel, true);
	}
	ready = true;
}

static void flush(const void *fb, const uint16_t *palette, uint16_t y0, uint16_t y1)
{
	if (!ready || fb == NULL) {
		return;
	}
	st7735_write_rows_indexed(&panel, (const uint8_t *)fb, palette, y0, y1);
}

// On or off: PD8 has no timer channel
static void set_backlight(uint8_t percent)
{
	if (!ready) {
		return;
	}
	PIN_WRITE(PIN_BACKLIGHT, percent > 0);
}

static void panel_info(hal_display_panel_t *p)
{
	*p = panel_id;
}

const hal_display_t dm1702_display = {
	.width = 160,
	.height = 128,
	.bpp = 4,	// the 16-color frame buffer (board.mk MCU_DEFS)
	.inset_top = CONFIG_DISPLAY_INSET_TOP,
	.inset_bottom = CONFIG_DISPLAY_INSET_BOTTOM,
	.inset_left = CONFIG_DISPLAY_INSET_LEFT,
	.inset_right = CONFIG_DISPLAY_INSET_RIGHT,
	.init = init,
	.flush_indexed = flush,
	.set_backlight = set_backlight,
	.panel = panel_info,
};
