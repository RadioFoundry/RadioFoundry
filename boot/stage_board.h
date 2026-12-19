// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// A board's optional steps in its platform's first stage (boot/README.md): boards/<b>/stage_<b>.c defines stage_board
// with the steps it needs, a NULL step is skipped, a board without the file has none. Facts only from the board's
// own wiring (pins.h), as in its application code.
#ifndef STAGE_BOARD_H
#define STAGE_BOARD_H

#include <stdint.h>
#include <stdbool.h>
#include "hal_fota.h"

// The board's panel for the stage's screen (boot/boot_gfx.h). Keeps nothing in RAM: a flash stub draws through it too
typedef struct {
	uint16_t width, height;
	// Pins, reset, the panel on and cleared to black, the backlight on
	void (*start)(void);
	// w x h pixels at (x, y), rows first (RGB565); with fill, all of them px[0]
	void (*rect)(uint16_t x, uint16_t y, uint16_t w, uint16_t h, const uint16_t *px, bool fill);
	// The backlight; works before start (its pin alone): START turns it off before start
	void (*light)(bool on);
} boot_panel_t;

typedef struct {
	// First on every start, before the stage sets up its data, so it uses no variable: the transmitter off. A reset in the middle of a transmission, or pins that come out of
	// reset pulled up, would otherwise leave it keyed until the application sets its pins
	void (*safe)(void);
	// The application's core clock, set up before the install hashes; returns its frequency, 0 when it failed
	uint32_t (*clock)(void);
	// Nothing to start: turn the radio off. Returns when the radio stays on anyway (on external power)
	void (*power_off)(void);
	// The power switch reads off: external power (a charger, a computer) alone runs the radio. The stage shows the
	// charging screen until the switch reads on, then starts over. NULL: no switch the stage reads
	bool (*switch_off)(void);
	// One battery reading in mV (0 = none), and the level the radio can't run on (board_t.battery_empty_mv). Below
	// it plus the start margin (batt_can_start) the stage leaves a pending install for a later start and starts
	// the application. NULL: no check
	uint16_t (*battery_mv)(void);
	uint16_t battery_empty_mv;
	// The charging screen's level: linear from battery_empty_mv to this (the application's battery_pct curve). 0: the
	// screen shows no level
	uint16_t battery_full_mv;
	// The charger is charging now (hal_power_t.charging): the charging screen says "Charging", else "Charged". NULL:
	// always "Charging"
	bool (*charging)(void);
	// Every LED of the radio off, whatever the radio's bootloader left lit: called once before the loader. NULL: the
	// stage can't switch the LEDs
	void (*leds_off)(void);
	// The LED that says no application is present and the loader waits for a computer, flashed Morse U: a color the
	// radio shows for nothing else where it has one (red alone reads as transmit). NULL: none
	void (*led_no_app)(bool on);
	// The external flash the application stages the image in (hal_fota.h fota_image_t), read only and addressed as the
	// chip's whole linear space: the plan's map names its blocks. Called only when an install needs it, so a normal
	// start never touches the chip. NULL (or a NULL step): the chip didn't answer: a pending install the plan stages
	// there is refused and the running app starts; one under way waits for a start where it answers
	const fota_flash_t *(*image)(void);
	// The platform stub's power word (stm32u5: U5STUB_POWER, stub/stm32u5/u5stub_header.h): the stub the stage starts
	// with no application holds the radio on and lets the power switch turn it off. NULL or 0: the stub leaves both
	uint32_t (*stub_power)(void);
	// The USB D+ pull-up on, for a board that switches it on a pin: a host sees the port only then. Called once the
	// loader's USB device is ready; it stays on, also while the stage sleeps until a computer is plugged in (its bus
	// reset takes D+ low, which wakes the stage). NULL: the pull-up is fixed or the USB core's own
	void (*usb_attach)(void);
	// The panel, NULL for none: the stage shows its icons there (boot/boot_gfx.h)
	const boot_panel_t *panel;
} stage_board_t;

extern const stage_board_t stage_board __attribute__((weak));

#endif
