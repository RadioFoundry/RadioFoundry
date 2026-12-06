// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// DM-1702 keypad and PTT (hardware-dm1702.md 7, 14.5).
//
// The keypad's return lines are the LCD data lines D0-D5, read with pull-ups (a closed key reads low); the strobes
// drive a column low. The shared scan (platform/stm32f4/fsmc_keypad, active low) borrows the lines under the LCD bus
// lock: one read with no strobe driven, then one with each of PA6, PD2 and PD3 driven low. drivers/input/keymatrix
// decodes. Between scans the strobes are inputs with pull-ups, so no strobe is low while the LCD drives the data lines.
//
// The bootloader leaves PA6 (strobe A) output low; init takes it over as a strobe (pins.h). A line already low with no
// strobe driven (no key wired that way is known) is skipped by keymatrix rather than read as a key. Three keys held in
// a rectangle can still show a fourth: the matrix has no diodes, as on any such keypad.
//
// The orange top key on PB10, active low (pins.h).
//
// PTT on PE12 and PE11, each active low with the internal pull-up, either one pressed being PTT, as the stock firmware
// reads it (15.15). PE11 left without its pull-up floats and can't be read, and on the owner's radio the side PTT is
// the one that pulls PE11 low (pins.h). The default image's bands are receive only (board.c), so PTT keys nothing there.
#include "dm1702.h"
#include "pins.h"
#include "fsmc_keypad/fsmc_keypad.h"
#include "input/keymatrix/keymatrix.h"

#define NO_KEY		KEYMATRIX_NONE
#define STROBES		3

static const stm32_fsmc_keypad_cfg_t keypad = {
	.row_port = { PIN_PORT(PIN_KEY_STROBE_A), PIN_PORT(PIN_KEY_STROBE_B), PIN_PORT(PIN_KEY_STROBE_C) },
	.row_pin = { PIN_MASK(PIN_KEY_STROBE_A), PIN_MASK(PIN_KEY_STROBE_B), PIN_MASK(PIN_KEY_STROBE_C) },
	.rows = STROBES,
	.lock = dm1702_lcdbus_lock,
	.unlock = dm1702_lcdbus_unlock,
	.active_low = true,
};

// [strobe][D0..D7] (14.5). Measured: 1, 4, 7, *, up, MENU on PA6; 2, down, BACK on PD2; 3, #, and the side keys under
// PTT (SK1 the upper arrow on D5, SK2 the lower on D7) on PD3. 5, 8, 0, 6 and 9 follow the keypad's layout (a column
// per strobe, a row per return line) and weren't pressed in a measurement; BACK is the second menu-type key
static const uint8_t matrix[STROBES][8] = {
	{ KEY_1, KEY_4, KEY_7, KEY_STAR, KEY_UP, KEY_MENU, NO_KEY, NO_KEY },	// PA6
	{ KEY_2, KEY_5, KEY_8, KEY_0, KEY_DOWN, KEY_BACK, NO_KEY, NO_KEY },	// PD2
	{ KEY_3, KEY_6, KEY_9, KEY_HASH, NO_KEY, KEY_SK1, NO_KEY, KEY_SK2 },	// PD3
};

static const keymatrix_t decode = {
	.rows = STROBES,
	.cols = 8,
	.map = &matrix[0][0],
	.direct = NULL,
};

static uint8_t raw_idle, raw_rows[STROBES];
static uint32_t last_raw;
static uint32_t stable;

static void init(void)
{
	stm32_fsmc_keypad_init(&keypad);
	stm32_pin_in(PIN_PORT(PIN_PTT), PIN_MASK(PIN_PTT), GPIO_PULLUP);
	stm32_pin_in(PIN_PORT(PIN_PTT2), PIN_MASK(PIN_PTT2), GPIO_PULLUP);
	stm32_pin_in(PIN_PORT(PIN_KEY_TOP), PIN_MASK(PIN_KEY_TOP), GPIO_PULLUP);
}

// Called every 10 ms: a change is reported once two scans in a row agree
static uint32_t scan(void)
{
	uint8_t idle, rows[STROBES];
	stm32_fsmc_keypad_read(&keypad, &idle, rows);
	raw_idle = idle;
	for (int r = 0; r < STROBES; r++) {
		raw_rows[r] = rows[r];
	}
	uint32_t raw = keymatrix_decode(&decode, idle, rows);
	if (!PIN_READ(PIN_PTT) || !PIN_READ(PIN_PTT2)) {
		raw |= 1u << KEY_PTT;
	}
	if (!PIN_READ(PIN_KEY_TOP)) {
		raw |= 1u << KEY_TOP;
	}
	if (raw == last_raw) {
		stable = raw;
	}
	last_raw = raw;
	return stable;
}

// No encoder: the volume knob is a pot (PA0, power_dm1702.c), and PB10, once thought an encoder line, is the top key
static int8_t encoder(void)
{
	return 0;
}

void dm1702_keypad_raw(uint8_t *idle, uint8_t *a, uint8_t *b, uint8_t *c)
{
	*idle = raw_idle;
	*a = raw_rows[0];
	*b = raw_rows[1];
	*c = raw_rows[2];
}

const hal_input_t dm1702_input = { .init = init, .scan = scan, .encoder = encoder };
