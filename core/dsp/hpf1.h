// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// A one-pole high-pass (a DC blocker with unity passband gain) for a PCM block, 32-bit only:
//
//   y[n] = b (x[n] - x[n-1]) + a y[n-1],  a = 1 - k / 4096,  b = (1 + a) / 2
//
// k is the pole's distance from 1 in Q12, about 2 pi fc / rate: HPF1_K12(120, 8000) = 386 puts the -3 dB point near
// 117 Hz (-0.06 dB at 1 kHz, -16 dB at 20 Hz, DC removed). The state is y in Q4, as core/mbe/mbe_est.c's blocker,
// and what is taken off y is rounded away from zero, so y runs out to zero after the input does. Bounds: |y| is at
// most 2b x 32768 (the impulse response's L1 norm), so y in Q4 times k stays within 32 bits for k up to 2000.
#ifndef RFOUNDRY_DSP_HPF1_H
#define RFOUNDRY_DSP_HPF1_H

#include <stdint.h>
#include "fxp.h"

// The Q12 coefficient of a corner (hz) at a sample rate, rounded: 2 pi = 25736 / 4096
#define HPF1_K12(hz, rate)	((uint16_t)(((uint32_t)(hz) * 25736u + (rate) / 2u) / (rate)))

typedef struct {
	int32_t y;	// the last output, Q4
	int16_t x1;	// the last input
} hpf1_t;

// x0: the first input to come, so a stream that starts on a DC level starts at 0 rather than with a step
static inline void hpf1_reset(hpf1_t *f, int16_t x0)
{
	f->y = 0;
	f->x1 = x0;
}

// out[i] = the filtered in[i] (in and out may be the same buffer)
static inline void hpf1_block(hpf1_t *f, uint16_t k12, const int16_t *in, int16_t *out, unsigned n)
{
	int32_t y = f->y, k = k12;
	int x1 = f->x1;

	for (unsigned i = 0; i < n; i++) {
		int x = in[i], d = x - x1;

		y = y - ((y * k + (y > 0 ? 4095 : 0)) >> 12) + d * 16 - ((d * k) >> 9);
		x1 = x;
		out[i] = fxp_sat16((y + 8) >> 4);
	}
	f->y = y;
	f->x1 = (int16_t)x1;
}

#endif
