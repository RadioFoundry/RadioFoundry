// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// GD-77 APRS AFSK transmit (hal_afsk.h, docs/spec/aprs.md 5.2): the AT1846S FM TX tone generator as the voice source
// (as for the roger beep, radio_gd77.c), retuned at every symbol boundary from a PIT interrupt. One AT1846S register
// write per tone change (reg 0x35, about 0.4 ms on bus A at 100 kHz) out of an 833 us symbol; the radio code keeps bus
// A free meanwhile (status() returns its cached reading while AFSK runs).
//
// No receive path (rx_start NULL): the received FM audio isn't sampled on this radio yet.
//
// Unverified on the radio: whether the tone generator's phase stays continuous across a retune, the deviation the
// level gives, and the flatness of mark vs space (aprs.md 13 HIL steps).
#include "config.h"
#if CONFIG_APRS_AFSK
#include "gd77.h"
#include "platform.h"

#define AFSK_PIT	1u	// PIT channel 1 (channel 0 is left for the platform)
#define AFSK_IRQ_PRIORITY	5	// no RTOS calls from the handler; at the modem interrupt's level, which is idle in FM

static const uint8_t *volatile tones;
static volatile uint16_t nbits;
static volatile uint16_t pos;		// next symbol
static uint16_t mark_hz, space_hz;
static volatile uint16_t cur_hz;
static volatile bool busy;
static volatile uint32_t skipped;	// tone writes that didn't happen (bus busy): a corrupt frame

static bool symbol(uint16_t i)
{
	return ((tones[i >> 3] >> (i & 7u)) & 1u) != 0;
}

static void tick(void)
{
	uint16_t i = pos;
	if (i >= nbits) {
		k22f_pit_stop(AFSK_PIT);	// the last symbol has had its full time
		busy = false;
		return;
	}
	uint16_t hz = symbol(i) ? mark_hz : space_hz;
	if (hz != cur_hz) {
		if (gd77_afsk_tone(hz)) {
			cur_hz = hz;
		} else {
			skipped++;
		}
	}
	pos = (uint16_t)(i + 1u);
}

static bool tx_start(const uint8_t *t, uint16_t n, uint16_t baud, uint16_t mark, uint16_t space, uint8_t level)
{
	if (busy || n == 0 || baud == 0) {
		return false;
	}
	tones = t;
	nbits = n;
	mark_hz = mark;
	space_hz = space;
	cur_hz = symbol(0) ? mark : space;
	if (!gd77_afsk_begin(cur_hz, level)) {	// the first symbol's tone, at task level
		return false;
	}
	pos = 1;
	busy = true;
	// The period in whole microseconds: 833 us at 1200 baud is 1200.5 baud, well inside a demodulator's tolerance
	if (k22f_pit_start(AFSK_PIT, (1000000u + baud / 2u) / baud, tick, AFSK_IRQ_PRIORITY) != K22F_OK) {
		busy = false;
		gd77_afsk_end();
		return false;
	}
	return true;
}

static bool tx_busy(void)
{
	return busy;
}

static void tx_stop(void)
{
	k22f_pit_stop(AFSK_PIT);
	busy = false;
	gd77_afsk_end();
}

uint32_t gd77_afsk_skipped(void)
{
	return skipped;
}

const hal_afsk_t gd77_afsk = {
	.tx_start = tx_start,
	.tx_busy = tx_busy,
	.tx_stop = tx_stop,
};

#endif
