// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Peaks an amplifier or a converter flattened, put back: a run of samples that stand still past a level is replaced by
// a cubic through the samples beside it with their slopes. For an oversampled signal, where a real peak is round: one
// taken for a flat run comes out nearly as it was. No RTOS or board call.
#ifndef RFOUNDRY_FLATFILL_H
#define RFOUNDRY_FLATFILL_H

#include <stdint.h>

#define FLATFILL_MIN	3	// samples in a run at least
#define FLATFILL_MAX	20	// and at most: a longer one stays as it is

typedef struct {
	int16_t lo, hi;		// flat below lo or above hi only
	int16_t step;		// between neighbors in a flat run, at most
	int16_t limit;		// what a filled sample reaches at most, either sign
	// How far past the flat level the cubic's height goes, in 64ths, for runs of FLATFILL_MIN samples up to FLATFILL_MAX:
	// a run longer than one peak of the signal is two peaks side by side, lower than the cubic. NULL: as it is
	const uint8_t *height;
} flatfill_t;

// Channel 0 of x (stride: samples from one to the next), from index from to n. x[from - 2] and x[from - 1] exist
// (from under 2 is taken as 2). A run that has not ended two samples before n is left for the next call: overlap the
// calls by FLATFILL_MAX + 3 samples. A run already going at from is then a longer one, or one the last call filled, and
// stays as it is.
// Returns the runs filled
static inline unsigned flatfill(int16_t *x, unsigned stride, unsigned from, unsigned n, const flatfill_t *c)
{
#define FF_X(i)	x[(i) * stride]
	unsigned filled = 0;

	if (from < 2) {
		from = 2;	// the cubic's slope takes two samples before a run
	}

	while (from < n && (FF_X(from) < c->lo || FF_X(from) > c->hi) && (FF_X(from - 1) < c->lo || FF_X(from - 1) > c->hi)
	       && FF_X(from) - FF_X(from - 1) <= c->step && FF_X(from - 1) - FF_X(from) <= c->step) {
		from++;
	}
	for (unsigned i = from; i + FLATFILL_MIN + 1 < n; i++) {
		int32_t v = FF_X(i);

		if (v >= c->lo && v <= c->hi) {
			continue;
		}
		unsigned j = i + 1;
		while (j < n) {
			int32_t w = FF_X(j), d = w - FF_X(j - 1);

			if (d > c->step || d < -c->step || (w >= c->lo && w <= c->hi)) {
				break;
			}
			j++;
		}
		// i .. j - 1 stand still
		if (j + 1 >= n) {
			break;
		}
		int32_t len = (int32_t)(j - i);

		if (len >= FLATFILL_MIN && len <= FLATFILL_MAX) {
			int32_t a = FF_X(i - 1), b = FF_X(j), sa = a - FF_X(i - 2), sb = FF_X(j + 1) - b, l = len + 1,
				l2 = l * l, l3 = l2 * l;

			for (int32_t k = 1; k < l; k++) {
				int32_t k2 = k * k, k3 = k2 * k, flat = FF_X(i + (unsigned)k - 1);
				int32_t up = 3 * k2 * l - 2 * k3;
				int32_t y = ((l3 - up) * a + up * b) / l3 +
					    ((k3 - 2 * k2 * l + k * l2) * sa + (k3 - k2 * l) * sb) / l2;

				if (v < c->lo ? y > flat : y < flat) {
					y = flat;	// a peak is past where it was cut, never short of it
				}
				if (c->height) {
					y = flat + (y - flat) * c->height[len - FLATFILL_MIN] / 64;
				}
				FF_X(i + (unsigned)k - 1) = (int16_t)(y > c->limit ? c->limit : y < -c->limit ? -c->limit : y);
			}
			filled++;
		}
		i = j - 1;
	}
	return filled;
#undef FF_X
}

#endif
