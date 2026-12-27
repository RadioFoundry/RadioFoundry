// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The receive tap's memory, lent to a half-duplex transmit side (the air tap's: its duties and the soft modem's
// transmitter) while the receive tap is stopped. Both ways are checked: a receive start fails while the memory is lent,
// and a take fails while the receive tap runs. One receive tap per radio; the board gives its pin, ADC channel and
// memory once (tap_lend_setup).
#ifndef TAP_LEND_H
#define TAP_LEND_H

#include <stdbool.h>
#include <stdint.h>
#include "mcu_io.h"

// A pin as the boards' pins.h names one: { PIN_X }
typedef struct {
	mcu_gpio_t *port;
	uint16_t mask;
} tap_pin_t;

typedef struct {
	tap_pin_t pin;		// the receive audio, set analog on the first start
	uint8_t adc_ch;
	uint16_t *ring;		// the receive memory (sample_tap_rx_start): len readings
	uint16_t len;
} tap_lend_cfg_t;

void tap_lend_setup(const tap_lend_cfg_t *c);
// True when the receive tap runs at hz, already or now; false at another rate, or while the memory is lent
bool tap_lend_rx_start(uint32_t hz);
void tap_lend_rx_stop(void);
bool tap_lend_rx_on(void);
// ok: the radio receives in the reader's mode. Otherwise what is held is dropped and the next read starts after the hole
uint16_t tap_lend_rx_read(int16_t *buf, uint16_t max, bool ok);
// The memory to the transmit side: false while the receive tap runs. Held until tap_lend_give
bool tap_lend_take(void);
void tap_lend_give(void);

#endif
