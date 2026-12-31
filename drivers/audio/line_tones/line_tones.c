// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
#include "config.h"

#if CONFIG_DTMF || CONFIG_FM_TX_TONES
#include "line_tones.h"
#include "hal_dtmf.h"

static uint16_t tone_hz;	// the tone line_tones_key keys; 0: none
static bool on;			// the tones have the line

void line_tones_off(const line_tones_t *t)
{
	if (on) {
		t->stop();
		(void)t->line_in(false);
		on = false;
	}
	tone_hz = 0;
}

static bool play(const line_tones_t *t, uint16_t f1, uint8_t a1, uint16_t f2, uint8_t a2)
{
	on = true;
	if (!t->line_in(true) || !t->play(f1, a1, f2, a2)) {
		line_tones_off(t);
		return false;
	}
	return true;
}

bool line_tones_tone(const line_tones_t *t, uint16_t hz)
{
	if (hz == 0) {
		line_tones_off(t);
		return true;
	}
	if (!play(t, hz, t->tone_amp, 0, 0)) {
		return false;
	}
	tone_hz = hz;
	return true;
}

bool line_tones_key(const line_tones_t *t, bool down)
{
	return tone_hz != 0 && t->play(tone_hz, down ? t->tone_amp : 0u, 0, 0);
}

bool line_tones_dtmf(const line_tones_t *t, char digit)
{
	uint16_t lo, hi;

	if (digit == 0) {
		line_tones_off(t);
		return true;
	}
	if (!dtmf_pair(digit, &lo, &hi)) {
		return false;
	}
	tone_hz = 0;
	return play(t, lo, t->dtmf_low, hi, t->dtmf_high);
}
#endif
