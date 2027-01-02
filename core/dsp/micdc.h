// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Takes the constant offset off a microphone's samples: a first-order high-pass at 40 Hz (8 kHz samples). For a board
// whose codec ADC doesn't sit on zero: the offset takes the room a gain needs (the peak limiter then holds the speech
// down for it) and clicks where the sound sets in. docs/spec/radio-features.md 3.6.
//
// Header only and allocation free: an audio task runs it on its own blocks.
#ifndef MICDC_H
#define MICDC_H

#include <stdbool.h>
#include <stdint.h>

#define MICDC_SHIFT	5	// the time constant, 2^5 samples = 4 ms

typedef struct {
	int32_t dc;	// the offset, Q8
	bool run;	// false: the next block sets it
} micdc_t;

// In place. The first block after a reset starts at its own mean, so the offset doesn't come out as a step
static inline void micdc_block(micdc_t *m, int16_t *pcm, int n)
{
	if (!m->run && n > 0) {
		int32_t sum = 0;

		for (int i = 0; i < n; i++) {
			sum += pcm[i];
		}
		m->dc = sum / n * 256;
		m->run = true;
	}
	for (int i = 0; i < n; i++) {
		int32_t x = pcm[i], y = x - (m->dc >> 8);

		m->dc += (x * 256 - m->dc) >> MICDC_SHIFT;
		pcm[i] = (int16_t)(y > INT16_MAX ? INT16_MAX : y < INT16_MIN ? INT16_MIN : y);
	}
}

#endif
