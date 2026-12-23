// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// DM-32UV keypad, side keys, PTT and encoder (docs/spec/hardware-dm32.md 6.1-6.3).
// The keypad rows are LCD DB0-DB4: a scan takes them back from the LCD controller under the LCD bus lock. SK1 / SK2
// pull columns 3 / 4 low with no row driven (keymatrix.h).
#include "dm32.h"
#include <pins.h>
#include "platform.h"
#include "hal_time.h"
#include "input/keymatrix/keymatrix.h"
#include "input/quadrature/quadrature.h"
#include "input/sharedptt/shared_ptt.h"

#define DIPLEX2_DB0_DB6_GPIO	(0x7Fu << 9)	// IO_DIPLEX2 bits 9-15: DB0-DB6 as GPIOs
#define N			KEYMATRIX_NONE

// [row][column 1..4] (6.1); a board on these sources with its keys elsewhere on the same matrix gives BOARD_KEY_MAP
static const uint8_t map[KEY_ROWS * KEY_COLS] =
#ifdef BOARD_KEY_MAP
	BOARD_KEY_MAP;
#else
{
	KEY_GREEN, KEY_3, KEY_2, KEY_1,
	KEY_LEFT, KEY_6, KEY_5, KEY_4,
	KEY_RIGHT, KEY_9, KEY_8, KEY_7,
	KEY_RED, KEY_HASH, KEY_0, KEY_STAR,
	KEY_UP, KEY_DOWN, N, N,
};
#endif
#ifdef PIN_SK1
static const uint8_t direct[KEY_COLS] = { N, N, N, N };	// the side keys have their own pins (scan())
#else
static const uint8_t direct[KEY_COLS] = { N, N, KEY_SK1, KEY_SK2 };
#endif
static const keymatrix_t matrix = { .rows = KEY_ROWS, .cols = KEY_COLS, .map = map, .direct = direct };

static uint32_t last_raw, stable;
static shared_ptt_t ptt_gate;	// the PTT pin is also the cable's serial line (6.2)
#if CONFIG_DEBUGLINK && CONFIG_BENCH_DIAG
static shared_ptt_log_t ptt_log;	// what the gate saw, read back with the cable in (board.ptt_*)
#endif

// Encoder (6.3): both lines on both edges into the table decoder, two steps per detent resting where A == B (as on
// the STM32 radios; "one count per B edge" in the stock firmware means the same detent). The interrupt is the only writer
#define ENC_STEPS	2
static quad_dec_t enc;
static int32_t enc_taken;

static uint8_t read_columns_low(void)
{
	uint8_t low = 0;
	for (uint8_t c = 0; c < KEY_COLS; c++) {
		if (!hrc_pin_read((uint8_t)(PIN_KEY_COL1 + c))) {
			low |= (uint8_t)(1u << c);
		}
	}
	return low;
}

static uint32_t scan_matrix(void)
{
	uint8_t row_low[KEY_ROWS];
	dm32_lcdbus_lock();
	uint32_t s = hrc_irq_save();
	uint32_t saved = IO_DIPLEX2;
	IO_DIPLEX2 = saved | DIPLEX2_DB0_DB6_GPIO;
	hrc_irq_restore(s);
	for (uint8_t r = 0; r < KEY_ROWS; r++) {
		hrc_pin_out((uint8_t)(PIN_KEY_ROW0 + r), true);
	}
	hal_delay_us(5);
	uint8_t idle_low = read_columns_low();
	for (uint8_t r = 0; r < KEY_ROWS; r++) {
		hrc_pin_write((uint8_t)(PIN_KEY_ROW0 + r), false);
		hal_delay_us(5);
		row_low[r] = read_columns_low();
		hrc_pin_write((uint8_t)(PIN_KEY_ROW0 + r), true);
	}
	s = hrc_irq_save();
	IO_DIPLEX2 = saved;
	hrc_irq_restore(s);
	dm32_lcdbus_unlock();
	return keymatrix_decode(&matrix, idle_low, row_low);
}

// GPIO B bank interrupt: only the encoder's two lines have their interrupts on. Acked before the lines are read, so
// an edge during the read raises it again
static void gpiob_isr(void)
{
	uint32_t pending = hrc_gpio_pending(GPIOB_BASE);
	hrc_gpio_ack(GPIOB_BASE, pending);
	if (pending & (hrc_gpio_bit(PIN_ENC_A) | hrc_gpio_bit(PIN_ENC_B))) {
		quad_sample(&enc, QUAD_AB(hrc_pin_read(PIN_ENC_A), hrc_pin_read(PIN_ENC_B)));
	}
}

// The interrupt watch serves the bank from the scan if the interrupt is ever lost (hardware-dm32.md 6.3)
static const hrc_gpio_watch_t enc_watch = {
	.bank = GPIOB_BASE,
	.bits = (1u << (PIN_ENC_A & 31u)) | (1u << (PIN_ENC_B & 31u)),
	.isr = gpiob_isr,
	.source = IRQ_GPIOB,
};

static void init(void)
{
	hrc_pin_in(PIN_PTT);
	hrc_pin_in(PIN_ENC_A);
	hrc_pin_in(PIN_ENC_B);
	quad_init(&enc, ENC_STEPS, QUAD_REST_EQUAL, QUAD_AB(hrc_pin_read(PIN_ENC_A), hrc_pin_read(PIN_ENC_B)));
	enc_taken = 0;
	hrc_gpio_watch_register(&enc_watch);
	hrc_pin_irq(PIN_ENC_A, true, true, false);
	hrc_pin_irq(PIN_ENC_B, true, true, false);
	hrc_irq_enable(IRQ_GPIOB, true);
}

// Called every 10 ms: a change is reported once two scans in a row agree
static uint32_t scan(void)
{
	hrc_gpio_watch_scan();
	uint32_t raw = scan_matrix();
#ifdef PIN_SK1
	raw |= (hrc_pin_read(PIN_SK1) ? 0u : 1u << KEY_SK1) | (hrc_pin_read(PIN_SK2) ? 0u : 1u << KEY_SK2);	// low = pressed
#endif
	// The radio's own sound reaches the PTT line on a hand mic in the K1 jack (issue #1764). Received audio doesn't
	// count: it would hold a refused press, released or not, until the call ends
	shared_ptt_line_t line = { .flagged = hrc_host_uart_line_errors(), .keyed = dm32_radio_transmitting(),
				   .sound = dm32_amp_own_sound() };
	line.rx_seen = hrc_host_uart_last_rx(&line.rx_ms);
	line.tx_seen = hrc_host_uart_last_tx(&line.tx_ms);
	bool low = !hrc_pin_read(PIN_PTT);
	uint32_t now = hal_millis();
	bool ptt = shared_ptt_pressed(&ptt_gate, low, &line, now);
#if CONFIG_DEBUGLINK && CONFIG_BENCH_DIAG
	shared_ptt_log(&ptt_log, &ptt_gate, low, &line, ptt, now);
#endif
	if (ptt) {
		raw |= 1u << KEY_PTT;
	}
	if (raw == last_raw) {
		stable = raw;
	}
	last_raw = raw;
	return stable;
}

static int8_t encoder(void)
{
	return quad_take(&enc, &enc_taken);
}

static void encoder_stats(hal_encoder_stats_t *st)
{
	st->detents = enc.detents;
	st->transitions = enc.transitions;
	st->illegal = enc.illegal;
	st->reversals = enc.reversals;
	st->steps_per_detent = ENC_STEPS;
	hrc_gpio_watch_stats(st);
}

static bool ptt_line_stuck(void)
{
	return shared_ptt_stuck(&ptt_gate, hal_millis());
}

const hal_input_t dm32_input = {
	.ptt_line_stuck = ptt_line_stuck,
	.init = init,
	.scan = scan,
	.encoder = encoder,
	.encoder_stats = encoder_stats,
};

// Key scans with the PTT pin low that the shared-line gate took for host data (diag line)
uint32_t dm32_input_ptt_ignored(void)
{
	return ptt_gate.ignored;
}

// The gate's state (SHARED_PTT_*) and the held presses a flagged character ended (diag line)
void dm32_input_ptt_gate(uint8_t *state, uint8_t *noise_releases)
{
	*state = ptt_gate.state;
	*noise_releases = ptt_gate.noise_releases;
}

#if CONFIG_DEBUGLINK && CONFIG_BENCH_DIAG
bool dm32_input_ptt_log_line(uint8_t i, char *buf, uint8_t len)
{
	return shared_ptt_log_line(&ptt_log, i, buf, len);
}
#endif
