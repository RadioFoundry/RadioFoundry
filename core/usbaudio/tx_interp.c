// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
#include "usbaudio/tx_interp.h"

#define ONE		(1u << 24)
#define THIRD		5592406		// 2^24 / 3 rounded up: three outputs always cover an input sample
#define TRIM_MAX	6000		// about 1070 ppm of a third
#define TRIM_GAIN	64		// Q24 a sample of fill error: 64 is 11 ppm, so 400 ppm sits 35 samples off the target
#define AVG_SHIFT	4		// the fill's smoothing: 1/16 a block, as pcm_slip's

void tx_interp_start(tx_interp_t *t, audio_tap_pull_t pull)
{
	t->pull = pull;
	t->at = TX_INTERP_BLOCK;
	t->prev = t->cur = 0;
	t->frac = 0;
	t->base = t->step = THIRD;
	t->trim_mult = 1;
	t->started = false;
	t->e1 = t->e2 = 0;
	t->fill = 0;
	t->target = 0;
	t->avg_x16 = 0;
}

void tx_interp_start_1x(tx_interp_t *t, audio_tap_pull_t pull)
{
	tx_interp_start(t, pull);
	t->base = t->step = (int32_t)ONE;
	t->trim_mult = 3;
}

void tx_interp_rate_match(tx_interp_t *t, tx_interp_fill_t fill, uint16_t target)
{
	t->fill = fill;
	t->target = target;
	t->avg_x16 = (int32_t)target << AVG_SHIFT;
}

// The next input sample, a block at a time (the buffer's pull is per block); at a block's start the rate is trimmed
static int16_t take(tx_interp_t *t)
{
	if (t->at >= TX_INTERP_BLOCK) {
		if (t->fill != 0) {
			int32_t fill = (int32_t)t->fill();

			t->avg_x16 += fill - (t->avg_x16 >> AVG_SHIFT);
			// Above the target: move through the input faster, to use it up
			int32_t trim = ((t->avg_x16 >> AVG_SHIFT) - (int32_t)t->target) * TRIM_GAIN;

			trim *= t->trim_mult;
			int32_t max = TRIM_MAX * t->trim_mult;

			trim = trim > max ? max : trim < -max ? -max : trim;
			t->step = t->base + trim;
		}
		t->pull(t->blk, TX_INTERP_BLOCK);
		t->at = 0;
	}
	return t->blk[t->at++];
}

int32_t tx_interp_next(tx_interp_t *t)
{
	if (!t->started) {
		t->started = true;
		t->cur = take(t);
	}
	// prev + (cur - prev) * frac, with frac in Q15: 65535 * 32767 fits 32 bits
	int32_t d = (int32_t)t->cur - t->prev;
	int32_t v = t->prev + ((d * (int32_t)(t->frac >> 9) + 16384) >> 15);

	t->frac += (uint32_t)t->step;
	while (t->frac >= ONE) {
		t->frac -= ONE;
		t->prev = t->cur;
		t->cur = take(t);
	}
	return v;
}

void tx_interp_fill(tx_interp_t *t, int16_t *out, uint16_t n)
{
	for (uint16_t i = 0; i < n; i++) {
		out[i] = (int16_t)tx_interp_next(t);
	}
}

int32_t tx_interp_next_steps(tx_interp_t *t, int32_t peak)
{
	// u: the wanted value in 1/32768 of a step; the error of the last two roundings is taken back out of it
	int32_t u = tx_interp_next(t) * peak - 2 * t->e1 + t->e2;
	int32_t d = (u + 16384) >> 15;

	if (d > peak) {
		d = peak;
	} else if (d < -peak) {
		d = -peak;
	}
	int32_t e = d * 32768 - u;		// d may be negative: no shift

	if (e > 65536) {	// clamped far off: don't carry a runaway error
		e = 65536;
	} else if (e < -65536) {
		e = -65536;
	}
	t->e2 = t->e1;
	t->e1 = e;
	return d;
}
