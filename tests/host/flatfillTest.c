// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Flattened peaks put back (core/dsp/flatfill.h): the error against the uncut wave, a wave that was never cut, a run
// across two calls, and random input
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "dsp/flatfill.h"

#define N	2400

static int failures, checks;
#define CHECK(c, ...) do { checks++; if (!(c)) { failures++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static const flatfill_t cfg = { .lo = -1100, .hi = 2030, .step = 20, .limit = 4000 };

static double rms(const int16_t *a, const int16_t *b)
{
	double s = 0;

	for (int i = 0; i < N; i++) {
		s += (double)(a[2 * i] - b[2 * i]) * (a[2 * i] - b[2 * i]);
	}
	return sqrt(s / N);
}

int main(void)
{
	static int16_t want[2 * N + 8], cut[2 * N + 8], got[2 * N + 8], once[2 * N + 8];
	const double hz[] = { 400, 700, 1000, 1500 };

	// Cut below, then the same turned over and cut above
	for (unsigned t = 0; t < 8; t++) {
		unsigned f = t % 4;
		int up = t < 4 ? 1 : -1;
		flatfill_t c = cfg;

		if (up < 0) {
			c.lo = (int16_t)-cfg.hi;
			c.hi = (int16_t)-cfg.lo;
		}
		for (int i = 0; i < N; i++) {
			want[2 * i] = (int16_t)lrint(up * 1900 * sin(2 * M_PI * hz[f] * i / 24000 + 0.3));
			want[2 * i + 1] = cut[2 * i + 1] = (int16_t)(i * 7);
			cut[2 * i] = (int16_t)(up * want[2 * i] < -1400 ? up * -1400 : want[2 * i]);
		}
		memcpy(got, cut, sizeof got);
		unsigned n = flatfill(got, 2, 2, N, &c);
		CHECK(n >= (unsigned)(hz[f] / 10) - 2 && n <= (unsigned)(hz[f] / 10) + 1, "%g Hz: %u runs", hz[f], n);
		CHECK(rms(got, want) < rms(cut, want) / 3, "%g Hz: %.0f of %.0f left", hz[f], rms(got, want), rms(cut, want));
		for (int i = 0; i < N; i++) {
			CHECK(got[2 * i + 1] == want[2 * i + 1], "the other channel at %d", i);
			CHECK(up * got[2 * i] <= up * cut[2 * i], "short of the cut at %d", i);
		}
		// In pieces, as an interrupt gets them: the same
		memcpy(once, cut, sizeof once);
		for (unsigned e = 96; e <= N; e += 96) {
			unsigned s = e < 96 + FLATFILL_MAX + 5 ? 2 : e - 96 - FLATFILL_MAX - 3;

			(void)flatfill(once, 2, s, e, &c);
		}
		CHECK(rms(once, got) < 3, "%g Hz: in pieces %.1f away", hz[f], rms(once, got));
		// Never cut: a round peak stays round
		memcpy(got, want, sizeof got);
		(void)flatfill(got, 2, 2, N, &c);
		CHECK(rms(got, want) < 25, "%g Hz: an uncut wave moved %.1f", hz[f], rms(got, want));
	}
	// Two peaks side by side, cut into one long run: the plain cubic is far too high, a height for that length isn't
	uint8_t height[FLATFILL_MAX - FLATFILL_MIN + 1];
	flatfill_t scaled = cfg;

	memset(height, 64, sizeof height);
	scaled.height = height;
	for (int i = 0; i < N; i++) {
		int k = i % 120;
		double out = k < 32 ? 900 * (1 - cos(2 * M_PI * k / 32)) : 0;
		double dip = k > 8 && k < 24 ? 280 * (1 - cos(2 * M_PI * (k - 8) / 16)) : 0;

		want[2 * i] = (int16_t)lrint(dip - out);
		want[2 * i + 1] = cut[2 * i + 1] = 0;
		cut[2 * i] = want[2 * i] < -1110 ? -1110 : want[2 * i];
	}
	memcpy(got, cut, sizeof got);
	(void)flatfill(got, 2, 2, N, &cfg);
	memcpy(once, cut, sizeof once);
	(void)flatfill(once, 2, 2, N, &scaled);
	CHECK(!memcmp(once, got, sizeof got), "64 is the cubic as it is");
	unsigned run = 0;
	for (int i = 0; i < 120; i++) {
		run += cut[2 * i] == -1110;
	}
	CHECK(run == 13, "a run of %u", run);
	height[13 - FLATFILL_MIN] = 24;
	memcpy(once, cut, sizeof once);
	(void)flatfill(once, 2, 2, N, &scaled);
	CHECK(rms(once, want) < rms(got, want) / 2, "two peaks: %.0f left, %.0f by the plain cubic", rms(once, want), rms(got, want));
	for (int i = 0; i < N; i++) {
		CHECK(once[2 * i] <= cut[2 * i], "scaled short of the cut at %d", i);
	}
	// Flat longer than a peak lasts, and flat up to the end: left alone
	for (int i = 0; i < N; i++) {
		cut[2 * i] = i > 10 && i < 60 ? -1500 : 0;
	}
	memcpy(got, cut, sizeof got);
	CHECK(flatfill(got, 2, 2, N, &cfg) == 0 && !memcmp(got, cut, sizeof got), "a long run");
	CHECK(flatfill(got, 2, 2, 20, &cfg) == 0 && !memcmp(got, cut, sizeof got), "a run not over yet");
	// ... in the interrupt's pieces too, wherever they fall
	for (int len = FLATFILL_MAX + 1; len < 60; len++) {
		for (int at = 200; at < 296; at++) {
			for (int i = 0; i < N; i++) {
				cut[2 * i] = i >= at && i < at + len ? -1500 : i == at - 1 || i == at + len ? -900 : 0;
			}
			memcpy(got, cut, sizeof got);
			for (unsigned e = 183; e <= 600; e += 96) {
				(void)flatfill(got, 2, e - 119, e, &cfg);
			}
			CHECK(!memcmp(got, cut, sizeof got), "a run of %d from %d, in pieces", len, at);
		}
	}
	// Slopes that lead away from the peak, on either side: the cubic would fall short of the cut, which stays
	for (int up = -1; up <= 1; up += 2) {
		for (int i = 0; i < N; i++) {
			cut[2 * i] = (int16_t)(i >= 100 && i < 106 ? up * 2500 : i == 98 || i == 107 ? up * 1000 : 0);
		}
		memcpy(got, cut, sizeof got);
		CHECK(flatfill(got, 2, 2, N, &cfg) == 1 && !memcmp(got, cut, sizeof got), "short of the cut, side %d", up);
	}
	// From the very start: the two samples the slope needs stay out of it
	for (int i = 0; i < N; i++) {
		cut[2 * i] = i < 8 ? -1500 : 0;
	}
	memcpy(got, cut, sizeof got);
	memcpy(once, cut, sizeof once);
	CHECK(flatfill(got, 2, 0, N, &cfg) == flatfill(once, 2, 2, N, &cfg) && !memcmp(got, once, sizeof got), "from 0");
	// Anything: inside the limit or as it was, and nothing past the end
	uint32_t r = 0x1234567;
	for (int t = 0; t < 2000; t++) {
		int16_t v = 0;
		for (int i = 0; i < N; i++) {
			r ^= r << 13, r ^= r >> 17, r ^= r << 5;
			if (r % 5 == 0) {
				v = (int16_t)(r >> 20) - 2048;
			}
			cut[2 * i] = v;
		}
		memcpy(got, cut, sizeof got);
		(void)flatfill(got, 2, 2, 200, &cfg);
		CHECK(!memcmp(&got[400], &cut[400], sizeof got - 400 * sizeof got[0]), "wrote past the end");
		for (int i = 0; i < 200; i++) {
			CHECK(got[2 * i] <= 4000 && got[2 * i] >= -4000, "%d", got[2 * i]);
		}
	}
	printf("flatfillTest: %d checks, %d failures\n", checks, failures);
	return failures != 0;
}
