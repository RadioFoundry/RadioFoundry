// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The receive tap's memory lent to a half-duplex transmit side (tap_lend.h)
#include "config.h"
#include "tap_lend.h"
#include "sample_tap.h"

static const tap_lend_cfg_t *lend;
static uint32_t rx_hz;		// the receive tap runs at this rate, 0 stopped
static bool lent;		// the transmit side holds the memory
static bool pin_ready;

void tap_lend_setup(const tap_lend_cfg_t *c)
{
	lend = c;
}

bool tap_lend_rx_start(uint32_t hz)
{
	if (rx_hz != 0) {
		return rx_hz == hz;
	}
	if (lend == NULL || lent) {
		return false;
	}
	if (!pin_ready) {
		mcu_pin_analog(lend->pin.port, lend->pin.mask);
		pin_ready = true;
	}
	if (!sample_tap_rx_start(lend->adc_ch, hz, lend->ring, lend->len)) {
		return false;
	}
	rx_hz = hz;
	return true;
}

void tap_lend_rx_stop(void)
{
	if (rx_hz != 0) {
		rx_hz = 0;
		sample_tap_rx_stop();
	}
}

bool tap_lend_rx_on(void)
{
	return rx_hz != 0;
}

__attribute__((hot)) uint16_t tap_lend_rx_read(int16_t *buf, uint16_t max, bool ok)
{
	if (rx_hz == 0) {
		return 0;
	}
	if (!ok) {
		sample_tap_rx_flush();
		return 0;
	}
	return sample_tap_rx_read(buf, max);
}

bool tap_lend_take(void)
{
	if (rx_hz != 0 || sample_tap_rx_running()) {
		return false;
	}
	lent = true;
	return true;
}

void tap_lend_give(void)
{
	lent = false;
}
