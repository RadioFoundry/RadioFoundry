// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// AnyTone AT-D890UV keys and channel knob.
//
// The keypad is a matrix: eight drive lines (PE7-PE14, the LCD's data lines) and three sense lines (PC4, PB1, PB2)
// with pull-ups. A scan drives one line low at a time and reads which senses follow it. The drive lines are the
// panel's data bus, so a scan holds the board's bus lock (board.c) and leaves the lines high for the display. PTT
// (PA10), PF1 (PE2), PF2 (PA14) and PF3 (PA8) have lines of their own, low while pressed. The knob's lines are PC8 and
// PC9, sampled on every edge of either (EXTI 8 and 9).
#include "d890uv.h"
#include "pins.h"
#include "mcu_io.h"
#include "hal_time.h"
#include "input/keymatrix/keymatrix.h"
#include "input/quadrature/quadrature.h"

#define N		KEYMATRIX_NONE
#define SETTLE_US	20u	// a driven line's sense inputs settle through the pull-ups (2 us missed most PB1 keys)
#define ENC_LINES	((1u << 8) | (1u << 9))
#define ENC_IRQ_PRIORITY	6

// [drive][sense]: which key joins drive line d (PE7 + d) to sense line s (PC4, PB1, PB2), from a key test on the radio
static const uint8_t map[KEY_DRIVES * KEY_SENSES] = {
	KEY_1, KEY_MENU, KEY_P1,	// PE7
	KEY_2, KEY_UP, KEY_P2,		// PE8
	KEY_3, KEY_DOWN, N,		// PE9
	KEY_4, KEY_7, N,		// PE10
	KEY_5, KEY_8, N,		// PE11
	KEY_6, KEY_9, N,		// PE12
	KEY_0, KEY_HASH, N,		// PE13
	KEY_STAR, KEY_EXIT, N,		// PE14
};
static const uint8_t direct[KEY_SENSES] = { N, N, N };
static const keymatrix_t matrix = { .rows = KEY_DRIVES, .cols = KEY_SENSES, .map = map, .direct = direct };

static quad_dec_t enc;
static int32_t enc_taken;
static uint32_t key_raw;	// the last scan's positions, bit d * 3 + s (diagnostics)

static uint8_t senses_low(void)
{
	uint8_t low = 0;
	low |= mcu_pin_read(PIN_KEY_SENSE0) ? 0 : 1u;
	low |= mcu_pin_read(PIN_KEY_SENSE1) ? 0 : 2u;
	low |= mcu_pin_read(PIN_KEY_SENSE2) ? 0 : 4u;
	return low;
}

static uint8_t enc_ab(void)
{
	return QUAD_AB(mcu_pin_read(PIN_ENC_A), mcu_pin_read(PIN_ENC_B));
}

static void encoder_edge(void)
{
	mcu_exti_clear(ENC_LINES);
	quad_sample(&enc, enc_ab());
}

void EXTI8_IRQHandler(void);
void EXTI9_IRQHandler(void);
void EXTI8_IRQHandler(void)
{
	encoder_edge();
}

void EXTI9_IRQHandler(void)
{
	encoder_edge();
}

static void init(void)
{
	mcu_pin_in(PIN_KEY_SENSE0, MCU_PULL_UP);
	mcu_pin_in(PIN_KEY_SENSE1, MCU_PULL_UP);
	mcu_pin_in(PIN_KEY_SENSE2, MCU_PULL_UP);
	mcu_pin_in(PIN_PTT, MCU_PULL_UP);
	mcu_pin_in(PIN_KEY_PF1, MCU_PULL_UP);
	mcu_pin_in(PIN_KEY_PF3, MCU_PULL_UP);	// not PF2: the debug port's line (pins.h)
	mcu_pin_in(PIN_ENC_A, MCU_PULL_UP);
	mcu_pin_in(PIN_ENC_B, MCU_PULL_UP);
	// Two steps per detent, resting where the lines are equal (to be checked on the radio)
	quad_init(&enc, 2, QUAD_REST_EQUAL, enc_ab());
	mcu_exti_route(GPIOC, 8);
	mcu_exti_route(GPIOC, 9);
	mcu_exti_both_edges(ENC_LINES);
	mcu_exti_clear(ENC_LINES);
	mcu_exti_enable(ENC_LINES);
	NVIC_SetPriority(MCU_EXTI_IRQn(8), ENC_IRQ_PRIORITY);
	NVIC_SetPriority(MCU_EXTI_IRQn(9), ENC_IRQ_PRIORITY);
	NVIC_EnableIRQ(MCU_EXTI_IRQn(8));
	NVIC_EnableIRQ(MCU_EXTI_IRQn(9));
#if CONFIG_BT
	d890uv_bt_init();
#endif
}

// The matrix under the bus lock: the drive lines outputs, each driven low in turn. The panel stays deselected
// meanwhile, so the data lines' levels mean nothing to it
static uint32_t matrix_scan(void)
{
	uint8_t row_low[KEY_DRIVES];
	d890uv_bus_lock();
	mcu_pin_out(LCD_DATA_PORT, LCD_DATA_MASK, true, false);
	hal_delay_us(SETTLE_US);
	uint8_t idle = senses_low();
	uint32_t raw = 0;
	for (uint8_t d = 0; d < KEY_DRIVES; d++) {
		uint16_t line = (uint16_t)(1u << (LCD_DATA_SHIFT + d));
		mcu_port_put(LCD_DATA_PORT, (uint16_t)(LCD_DATA_MASK & ~line), line);
		hal_delay_us(SETTLE_US);
		row_low[d] = (uint8_t)(senses_low() & ~idle);
		raw |= (uint32_t)row_low[d] << (d * KEY_SENSES);
	}
	mcu_port_put(LCD_DATA_PORT, LCD_DATA_MASK, 0);
	d890uv_bus_unlock();
	key_raw = raw;
	return keymatrix_decode(&matrix, idle, row_low);
}

uint32_t d890uv_key_raw(void)
{
	return key_raw;
}

static uint32_t scan(void)
{
	uint32_t m = matrix_scan();
	if (!mcu_pin_read(PIN_KEY_PF1)) {
		m |= 1u << KEY_PF1;
	}
	if (!mcu_pin_read(PIN_KEY_PF2)) {
		m |= 1u << KEY_PF2;
	}
	if (!mcu_pin_read(PIN_KEY_PF3)) {
		m |= 1u << KEY_PF3;
	}
	if (!mcu_pin_read(PIN_PTT)) {
		m |= 1u << KEY_PTT;
	}
#if CONFIG_BT
	m |= d890uv_bt_scan();	// a linked PTT button, headset or speaker microphone
#endif
	return m;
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
	st->steps_per_detent = enc.steps;
}

const hal_input_t d890uv_input = {
	.init = init,
	.scan = scan,
	.encoder = encoder,
	.encoder_stats = encoder_stats,
};
