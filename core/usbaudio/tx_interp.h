// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Host transmit audio (8 kHz, from audio_tap_pull_t) played by linear interpolation at three times the rate, one output
// a call (a board whose transmit audio is a sample interrupt of its own), or at the same rate in blocks of any size (the
// matched pull a board hands its PWM refill, audio_mux_fm_pull_matched). No division and no RTOS call, so it can run in
// an interrupt. The pull is always a whole block: the jitter buffer behind it
// (pcm_slip) slips a sample per pull, which one-sample pulls would turn into dropping about every other sample
#ifndef RFOUNDRY_TX_INTERP_H
#define RFOUNDRY_TX_INTERP_H

#include <stdbool.h>
#include <stdint.h>
#include "hal_audio_tap.h"

#define TX_INTERP_BLOCK	160u	// samples a pull (20 ms), the audio mux's block

typedef uint32_t (*tx_interp_fill_t)(void);

typedef struct {
	audio_tap_pull_t pull;
	int16_t blk[TX_INTERP_BLOCK];
	uint16_t at;		// next sample of blk; TX_INTERP_BLOCK: pull another block
	int16_t prev, cur;
	uint32_t frac;		// Q24: where the next output sits between prev (0) and cur (1)
	int32_t base;		// Q24: how far an output moves with no trim: a third (three outputs an input), or one
	int32_t step;		// base plus the rate match's trim
	int32_t trim_mult;	// the trim's size relative to a third's: 1, or 3 where the step is one
	bool started;
	int32_t e1, e2;		// tx_interp_next_steps: the last two rounding errors, in 1/32768 of a step
	tx_interp_fill_t fill;	// the buffer's fill, for the rate match (NULL: none)
	uint16_t target;
	int32_t avg_x16;	// smoothed fill at block time, x16
} tx_interp_t;

void tx_interp_start(tx_interp_t *t, audio_tap_pull_t pull);
// The same with one output an input: a board that wants its 8 kHz samples back at the same rate, kept in step with the
// buffer by the rate match (tx_interp_fill)
void tx_interp_start_1x(tx_interp_t *t, audio_tap_pull_t pull);
// n outputs, for a one-an-input interpolator
void tx_interp_fill(tx_interp_t *t, int16_t *out, uint16_t n);
// Keep the buffer's fill near target (samples) by speeding up or slowing down how fast the outputs move through the input,
// by up to about 1000 ppm, steered by the smoothed fill each block. The two 8 kHz clocks differ by a few hundred ppm; a
// buffer that drops or repeats a sample to follow them puts a step in the audio (a 1 kHz tone: 45 degrees) a few times a
// second, which was heard as crackle and measured as noise around the tone. This moves the same amount of audio by a
// continuous time stretch instead
void tx_interp_rate_match(tx_interp_t *t, tx_interp_fill_t fill, uint16_t target);
// The next output sample at three times the pull's rate
int32_t tx_interp_next(tx_interp_t *t);
// The same, as whole steps of an output with peak steps at full scale (32768), clamped to +-peak. The rounding error is
// shaped by a second-order filter: it moves out of the voice band, into the 3-12 kHz where the radio's own audio filter
// takes it (about 10 dB less noise at 300-3000 Hz than plain rounding at the 125 or 76 steps the PWM gives)
int32_t tx_interp_next_steps(tx_interp_t *t, int32_t peak);

#endif
