// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The transmit line: the sample tap's samples as a PWM duty on a pin into the RF chip's line input, for the radios whose
// modulator takes the MCU's audio that way. FM's tones (DTMF, the burst, the roger beep), APRS's tones, and the air
// tap's transmit side (hal_baseband_t tx_start, tx_write, tx_stop: the soft modem's samples from a ring in the receive
// tap's lent memory, tap_lend.h).
//
// The PA of an air key-up stays dark while the line input settles: the board's tx() arms it (line_tap_pa_arm) and the
// first write after the dark time turns it on, only once samples flow, so a refused ring never keys a bare carrier.
// The board's rf_safe cancels it first (line_tap_pa_cancel). The arm and the turn-on run under the board's lock, so a
// cancel comes either before the turn-on or turns the PA off after it.
#ifndef LINE_TAP_H
#define LINE_TAP_H

#include <stdbool.h>
#include <stdint.h>
#include "../sample_tap/tap_lend.h"

typedef struct {
	tap_pin_t pin;			// the PWM output
	uint8_t tim, ch, af;
	volatile uint32_t *ccr;		// the channel's duty register
	uint16_t period;		// PWM steps at the core clock; a level step is 1/256 of it
	uint32_t hz;			// the sample rate
	bool air_invert;		// the line input inverts: a higher duty lowers the carrier
	uint16_t *duty;			// the air ring, in the lent memory: duty_bytes
	uint16_t duty_bytes;
	bool (*air_keyed)(void);	// the core's tx() keyed the transmitter for the air path
	bool (*afsk_line)(bool on);	// APRS: the line input into the modulator, and back; false refuses
	uint8_t afsk_amp;		// APRS's tones' peak at the core's level 50, in level steps
	bool pcm_preemph;		// PCM voice: the line input has no pre-emphasis of its own, so add it
	uint16_t dark_ms;		// the PA's dark time after an air key-up
	void (*pa_on)(uint16_t level);
	uint32_t (*lock)(void);		// masks every context that calls the PA functions
	void (*unlock)(uint32_t);
} line_tap_cfg_t;

void line_tap_setup(const line_tap_cfg_t *c);
// Everything off: the samples stopped, the pin back to analog
void line_tap_stop(void);
// The pin on the line's PWM (any user, until line_tap_stop): the board's beeps share the timer and leave it alone
bool line_tap_pin_taken(void);
// FM transmit's tones: f2 or a2 0 for one tone, both peaks 0 for a silent carrier with the phases kept. A call while
// tones play follows on phase continuous. False while another user has the line
bool line_tap_tones(uint16_t f1, uint8_t a1, uint16_t f2, uint8_t a2);
// hal_afsk.h's transmit: Bell 202 only, as the core sends
bool line_tap_afsk_start(const uint8_t *tones, uint16_t nbits, uint16_t baud, uint16_t mark_hz, uint16_t space_hz,
			 uint8_t level);
bool line_tap_afsk_busy(void);
void line_tap_afsk_stop(void);
// hal_audio_tap_t.fm_tx_inject's path: pull's 8 kHz samples, 3x interpolated (line->hz must be 24 kHz), from the
// timer's interrupt. The board has keyed FM and switched the line input in (afsk_line). VOICE adds pre-emphasis when
// pcm_preemph; FLAT never. A sample of 256 is one level step. False while another user has the line
bool line_tap_pcm_start(void (*pull)(int16_t *pcm, uint16_t n), bool voice);
void line_tap_pcm_stop(void);
// hal_baseband_t's transmit side
bool line_tap_tx_start(void);
uint16_t line_tap_tx_write(const int16_t *buf, uint16_t n);
void line_tap_tx_stop(void);
// tx(): the PA at level once dark_ms have passed and samples flow; level 0 never
void line_tap_pa_arm(uint16_t level);
// rf_safe(): first, before the PA is switched off
void line_tap_pa_cancel(void);

#endif
