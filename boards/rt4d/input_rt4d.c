// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// RT-4D keypad: a 4x4 matrix, one column driven low at a time (PA0 / PA1 / PF0 / PB0) and the four rows read
// (PF1 / PA8 / PA9 / PB11) with pull-ups. Keys are numbered column * 4 + row.
// The map is no longer provisional: sheet 2 of the RT4DDLT01 V2.1 schematic prints the 16 keys S501-S516 in their
// positions, and the net names there are KEYOUT1-4 (columns) and KEYIN1-4 (rows). Three side keys sit outside the
// matrix, each joining a KEYIN line to ground; S517 does this on KEYIN1 and is drawn on the same sheet. See
// docs/spec/rt4d-completion.md for the fact sheet and its provenance.
// PTT is PA12, which the K1 host link shares.
#include "rt4d.h"
#include "pins.h"
#include "platform.h"
#include "hal_time.h"
#include "host_link.h"
#include "input/keymatrix/keymatrix.h"

#if defined(RT4D_KEY_PROBE)
// One-shot bring-up aid: print the matrix bit (column * 4 + row) of each key as it goes down on USART6, 115200 8N1,
// so pressing every button once gives the physical map. TX only (PA11), leaving PA12 free for PTT
static void probe_key(uint32_t down)
{
	static const char hex[] = "0123456789abcdef";
	for (uint8_t b = 0; b < KEY_COUNT; b++) {
		if ((down & (1u << b)) != 0) {
			at32_uart_put(USART6, 'K');
			at32_uart_put(USART6, ' ');
			at32_uart_put(USART6, hex[(b >> 4) & 0x0F]);
			at32_uart_put(USART6, hex[b & 0x0F]);
			at32_uart_put(USART6, '\n');
		}
	}
}

static void probe_init(void)
{
	at32_pin_af(GPIOA, AT32_PIN(11), RT4D_AF_USART6, false);
	at32_uart_start(USART6, 115200, true);
}
#endif

#define N	KEYMATRIX_NONE

// Indexed [column][row]. Confirmed against the schematic's printed key legends:
//   column 0 (KEYOUT1): green, 1, 4, 7      column 1: up, 2, 5, 8
//   column 2 (KEYOUT3): down, 3, 6, 9       column 3: orange, *, 0, #
static const uint8_t map[KEY_COLS * KEY_ROWS] = {
	KEY_MENU, KEY_1, KEY_4, KEY_7,		// column 0: green, 1, 4, 7
	KEY_UP, KEY_2, KEY_5, KEY_8,		// column 1: up, 2, 5, 8
	KEY_DOWN, KEY_3, KEY_6, KEY_9,		// column 2: down, 3, 6, 9
	KEY_EXIT, KEY_STAR, KEY_0, KEY_HASH,	// column 3: orange, *, 0, #
};
// Direct/side keys, indexed by the KEYIN line they ground. Bench-verified with RT4D_KEY_PROBE (2026-12-16):
//   KEYIN1 / PF1 -> KEY_F2: four-squares/menu-icon key above the green MENU/OK key (probe "K 10")
//   KEYIN2 / PA8 -> KEY_F1: upper side key below PTT (probe "K 11")
//   KEYIN3 / PA9 -> KEY_MONI: lower side key below PTT (probe "K 12")
// KEYIN4 / PB11 has no direct key. Normal builds leave the three direct keys unmapped until assigned actions.
#if defined(RT4D_KEY_PROBE)
// Key probe build: report the three direct/side KEYIN lines as their key bits so the physical map can be confirmed
static const uint8_t direct[KEY_ROWS] = { KEY_F2, KEY_F1, KEY_MONI, N };
#else
static const uint8_t direct[KEY_ROWS] = { N, N, N, N };
#endif
// Rows here are the driven lines and columns the read ones: the matrix helper's names, not the panel's
static const keymatrix_t matrix = { .rows = KEY_COLS, .cols = KEY_ROWS, .map = map, .direct = direct };

static uint32_t last_raw, stable;

static void col_set(uint8_t c, bool level)
{
	switch (c) {
	case 0:  at32_pin_write(GPIOA, AT32_PIN(0), level); break;
	case 1:  at32_pin_write(GPIOA, AT32_PIN(1), level); break;
	case 2:  at32_pin_write(GPIOF, AT32_PIN(0), level); break;
	default: at32_pin_write(GPIOB, AT32_PIN(0), level); break;
	}
}

static uint8_t read_rows_low(void)
{
	uint8_t low = 0;
	if (!at32_pin_read(GPIOF, AT32_PIN(1))) {
		low |= 1u;
	}
	if (!at32_pin_read(GPIOA, AT32_PIN(8))) {
		low |= 2u;
	}
	if (!at32_pin_read(GPIOA, AT32_PIN(9))) {
		low |= 4u;
	}
	if (!at32_pin_read(GPIOB, AT32_PIN(11))) {
		low |= 8u;
	}
	return low;
}

static void init(void)
{
	at32_pin_out(GPIOA, AT32_PIN(0) | AT32_PIN(1), true, false);
	at32_pin_out(GPIOF, AT32_PIN(0), true, false);
	at32_pin_out(GPIOB, AT32_PIN(0), true, false);
	at32_pin_in(GPIOF, AT32_PIN(1), AT32_PULL_UP);
	at32_pin_in(GPIOA, AT32_PIN(8) | AT32_PIN(9), AT32_PULL_UP);
	at32_pin_in(GPIOB, AT32_PIN(11), AT32_PULL_UP);
	// PTT shares PA12 with USART6_RX. While the host link owns the pin it must stay in USART6 alternate
	// function; reconfiguring it as a GPIO here would cut the K1 receive line.
	if (!rt4d_host_enabled()) {
		at32_pin_in(GPIOA, AT32_PIN(12), AT32_PULL_UP);
	}
#if defined(RT4D_KEY_PROBE)
	probe_init();
#endif
}

static uint32_t scan(void)
{
	// The K1 link must be serviced even when the radio task is off/saving or the 5 ms host task
	// could not be allocated. The keypad scan always runs.
	if (rt4d_host_enabled()) {
		rt4d_host_poll();
	}
	uint8_t row_low[KEY_COLS];

	for (uint8_t c = 0; c < KEY_COLS; c++) {
		col_set(c, true);
	}
	// 20 us: a 47 k pull-up and the ribbon's capacitance need more than the 5 us
	// that was here. A side key grounds its line whatever the columns do.
	hal_delay_us(20);
	uint8_t side_low = read_rows_low();
	for (uint8_t c = 0; c < KEY_COLS; c++) {
		col_set(c, false);
		hal_delay_us(20);
		// A held side key would otherwise look like the whole row of the matrix:
		// one press reported as four. Clear that line for this pass.
		row_low[c] = read_rows_low() & (uint8_t)~side_low;
		col_set(c, true);
	}
	uint32_t raw = keymatrix_decode(&matrix, side_low, row_low);
	if (!rt4d_host_enabled() && !at32_pin_read(GPIOA, AT32_PIN(12))) {
		raw |= 1u << KEY_PTT;
	}
#if defined(RT4D_KEY_PROBE)
	probe_key(raw & ~last_raw);
#endif
	if (raw == last_raw) {
		stable = raw;
	}
	last_raw = raw;
	return stable;
}

const hal_input_t rt4d_input = {
	.init = init,
	.scan = scan,
};
