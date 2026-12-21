// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// FM receive audio from a 16 kHz receive tap to the 8 kHz PCM stream (tap_stream.h): a half-band low-pass that halves
// the rate (flat to 3 kHz, -54 dB from 5 kHz, so the noise above the voice band doesn't fold into it), the 750 us
// de-emphasis where the tap carries the discriminator, a 300 Hz high-pass (the sub-audio tone and the tap's offset out)
// and the board's gain. Pure and allocation free: the host tests run it
#ifndef TAP_STREAM_DSP_H
#define TAP_STREAM_DSP_H

#include <stdbool.h>
#include <stdint.h>

#define TAP_STREAM_IN_HZ	16000u
#define TAP_STREAM_HB_TAPS	39u

typedef struct {
	int16_t hist[TAP_STREAM_HB_TAPS];	// the last inputs, newest at pos - 1
	uint8_t pos;
	bool odd;			// the next input completes an output
	int32_t de;			// de-emphasis state, Q8
	int32_t x1, x2, y1, y2;		// high-pass state, Q8
	bool deemph;
	bool invert;
	int32_t gain_q8;		// output units per input unit, Q8
} tap_stream_dsp_t;

void tap_stream_dsp_init(tap_stream_dsp_t *d, bool deemph, bool invert, int32_t gain_q8);
// n inputs at 16 kHz in, up to n / 2 + 1 outputs at 8 kHz; returns how many
uint16_t tap_stream_dsp_run(tap_stream_dsp_t *d, const int16_t *in, uint16_t n, int16_t *out);

#endif
