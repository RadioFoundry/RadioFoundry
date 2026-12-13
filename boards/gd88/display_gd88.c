// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// GD-88 display: an ILI9341-class TFT on the SoC's i8080 LCD controller, backlight PWM0 on PTA15. Panel variant 3 is
// 320x240; the others are 220x176, at the offsets ili9341_glass() gives. Full resolution in 16 colors, as in
// hardware-dm32.md: the core's frame buffer holds a palette index per pixel (37.5 KB at 320x240) and each row goes out
// as RGB565.
//
// Which controller is fitted: a panel that answers ID 0xC505 to command 0xD3 is the register-style one (type 1); else a
// radio whose factory loader carries the build date "Oct 11 2022" at 0x0300642C has the 220x176 type 0 panel; else
// the panel record in program flash at 0x031FD000 gives the type ("lcd" and 0..3), else type 3.
#include "gd88.h"
#include "config.h"
#include "pins.h"
#include "platform.h"
#include "hal_time.h"
#include "display/ili9341/ili9341.h"

// IO_DIPLEX2 bits cleared: the bus pins to the LCD controller
#define LCDC_PINS		0x7FFF8u

// The largest glass, until init reads which one is fitted
#define PANEL_W			320u
#define PANEL_H			240u
#define PANEL_RECORD		0x031FD000u
// The record is four bytes, "lcd" and the type 0..3 (an ASCII digit is taken too)
#define PANEL_DEFAULT		ILI9341_VARIANT_3
// The factory loader's build date on the radios with the type 0 panel (never written: below 0x0300C000)
#define LOADER_DATE		0x0300642Cu
static const char loader_date_t0[] = "Oct 11 2022";

static bool ready;
static ili9341_t panel;

static void bus_begin(void)
{
}

static void bus_reset(bool level)
{
	hrc_pin_write(PIN_LCD_RESET, level);
}

static const ili9341_bus_t bus = {
	.begin = bus_begin,
	.end = hrc_lcdc_drain,
	.cmd = hrc_lcdc_cmd,
	.data = hrc_lcdc_data,
	.pixels = hrc_lcdc_pixels,
	.pixels4 = hrc_lcdc_pixels4,
	.reset = bus_reset,
	.delay_ms = hal_delay_ms,
	.read = hrc_lcdc_read,
};

static const char *source = "dflt";
static const char *support_source = "default";	// the same in the support info's words (hal_display.h)
static uint16_t panel_id;
static int16_t record = -1;	// the panel record's type byte as stored, -1: no record
static hal_display_panel_t dcs;	// the MIPI IDs, for the support info

static uint8_t panel_variant(void)
{
	panel_id = ili9341_read_id(&panel);
	dcs.id_read = ili9341_read_dcs_ids(&panel, dcs.id, dcs.id_reg);
	const volatile uint8_t *r = (const volatile uint8_t *)PANEL_RECORD;
	if (r[0] == 'l' && r[1] == 'c' && r[2] == 'd') {
		record = r[3];
	}
	if (panel_id == ILI9341_ID_REG) {
		source = "read";
		support_source = "id";
		return ILI9341_VARIANT_REG;
	}
	const volatile char *d = (const volatile char *)LOADER_DATE;
	bool date_match = true;
	for (unsigned i = 0; i < sizeof loader_date_t0 - 1u; i++) {
		date_match = date_match && d[i] == loader_date_t0[i];
	}
	if (date_match) {
		source = "boot";
		support_source = "factory";
		return ILI9341_VARIANT_0;
	}
	if (record < 0) {
		return PANEL_DEFAULT;
	}
	uint8_t t = (uint8_t)record;
	if (t >= '0' && t <= '9') {
		t = (uint8_t)(t - '0');
	}
	if (t >= ILI9341_VARIANTS) {
		return PANEL_DEFAULT;
	}
	source = "rec";
	support_source = "factory";
	return t;
}

uint8_t gd88_panel_variant(void)
{
	return panel.variant;
}

const char *gd88_panel_source(void)
{
	return source;
}

uint16_t gd88_panel_id(void)
{
	return panel_id;
}

// The support info's display line: which init set runs, what chose it, the record byte and the controller's IDs, so a
// report from a radio with a panel no set fits names the controller
static void panel_info(hal_display_panel_t *p)
{
	*p = dcs;
	p->factory = record;
	p->type = panel.variant;
	p->controller = panel.variant == ILI9341_VARIANT_REG ? "ili932x" : "ili9341";
	p->source = support_source;
}

static void lcdc_init(void)
{
	uint32_t s = hrc_irq_save();
	IO_DIPLEX2 &= ~LCDC_PINS;
	hrc_irq_restore(s);
	hrc_pin_out(PIN_LCD_RESET, true);
	hrc_lcdc_start();
}

static void init(void)
{
	lcdc_init();
	panel.bus = &bus;
	panel.variant = panel_variant();
	// Before the UI starts (app.c: displays first), so the UI lays out for the glass this variant has
	ili9341_glass_t g = ili9341_glass(panel.variant);
	panel.width = gd88_display.width = g.width;
	panel.height = gd88_display.height = g.height;
	panel.x_off = g.x_off;
	panel.y_off = g.y_off;
	if (panel.variant != ILI9341_VARIANT_3) {
		// The bezel insets were set on the full 320x240 panel; the small glass's window already sits on what shows
		gd88_display.inset_right = 0;
	}
	hrc_pin_out(PIN_KEY_LIGHT, false);
	ili9341_init(&panel);
	ready = true;
}

static void flush(const void *fb, const uint16_t *palette, uint16_t y0, uint16_t y1)
{
	if (!ready || fb == NULL) {
		return;
	}
	ili9341_write_rows_indexed(&panel, (const uint8_t *)fb, palette, y0, y1);
}

static void set_backlight(uint8_t percent)
{
	hrc_backlight(percent);
}

static void set_key_light(bool on)
{
	hrc_pin_write(PIN_KEY_LIGHT, on);
}

hal_display_t gd88_display = {	// not const: the panel found at init sets the size
	.inset_top = CONFIG_DISPLAY_INSET_TOP, .inset_bottom = CONFIG_DISPLAY_INSET_BOTTOM,
	.inset_left = CONFIG_DISPLAY_INSET_LEFT, .inset_right = CONFIG_DISPLAY_INSET_RIGHT,
	.width = PANEL_W,
	.height = PANEL_H,
	.bpp = 4,
	.init = init,
	.flush_indexed = flush,
	.set_backlight = set_backlight,
	.set_key_light = set_key_light,
	.panel = panel_info,
};
