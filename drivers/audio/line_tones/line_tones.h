// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// FM transmit's tones through a line input (hal_radio.h tx_tone, tx_tone_key, tx_dtmf): a board that plays them from
// an MCU pin switches its line input in place of the microphone and plays the pair or the tone on the pin (a sample
// tap). The board checks that it is keyed in FM before each call
#ifndef LINE_TONES_H
#define LINE_TONES_H

#include <stdbool.h>
#include <stdint.h>

typedef struct {
	bool (*line_in)(bool on);	// the line input in place of the microphone; false: not now
	bool (*play)(uint16_t f1, uint8_t a1, uint16_t f2, uint8_t a2);	// f1 at peak a1 plus f2 at a2, phase continuous
	void (*stop)(void);		// the pin quiet
	uint8_t tone_amp;		// one tone's peak (the 1750 Hz burst, a roger beep)
	uint8_t dtmf_low, dtmf_high;	// DTMF's low and high group peaks: their ratio is the twist
} line_tones_t;

// One tone at hz, or 0: the microphone back
bool line_tones_tone(const line_tones_t *t, uint16_t hz);
// The tone from line_tones_tone keyed: down at its peak, up at peak 0 (a silent carrier, the phase kept)
bool line_tones_key(const line_tones_t *t, bool down);
// A DTMF digit (a new one changes only the pair), or 0: the microphone back
bool line_tones_dtmf(const line_tones_t *t, char digit);
// The microphone back if the tones had the line (unkeying, a mode change); nothing otherwise
void line_tones_off(const line_tones_t *t);

#endif
