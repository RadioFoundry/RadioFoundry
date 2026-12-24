// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// DTMF as PCM (drivers/audio/tone_synth/tone_synth.h): every digit's pair at its levels, and nothing else in the voice
// band, in particular none of the third-order products a summing limiter makes (2f2-f1, 2f1+f2, 2f2+f1)
#include <math.h>
#include <stdio.h>
#include "hal_dtmf.h"
#include "audio/tone_synth/tone_synth.h"

#define RATE	8000u
#define N	4000u		// 0.5 s: 2 Hz bins

static int checks, failures;
#define CHECK(c, ...) do { checks++; if (!(c)) { failures++; printf("FAIL %s:%d: ", __FILE__, __LINE__); \
	printf(__VA_ARGS__); printf("\n"); } } while (0)

static double pcm[N];

// Amplitude of the tone at hz (a Hann-windowed DFT bin, scaled to the sine's peak)
static double level(double hz)
{
	double re = 0, im = 0, wsum = 0;
	for (unsigned i = 0; i < N; i++) {
		double w = 0.5 - 0.5 * cos(2 * M_PI * i / N);
		re += w * pcm[i] * cos(2 * M_PI * hz * i / RATE);
		im -= w * pcm[i] * sin(2 * M_PI * hz * i / RATE);
		wsum += w;
	}
	return 2 * sqrt(re * re + im * im) / wsum;
}

static double db(double a, double ref)
{
	return 20 * log10(a / ref + 1e-12);
}

int main(void)
{
	const char *digits = "123A456B789C*0#D";
	dtmf_synth_t t = { .amp_low = DTMF_SYNTH_PEAK_LOW, .amp_high = DTMF_SYNTH_PEAK_HIGH };

	for (const char *d = digits; *d; d++) {
		uint16_t lo, hi;
		CHECK(dtmf_pair(*d, &lo, &hi), "digit %c has no pair", *d);
		dtmf_synth_set(&t, lo, hi, RATE);
		int32_t peak = 0;
		for (unsigned i = 0; i < N; i++) {
			int16_t s = dtmf_synth_next(&t);
			pcm[i] = s;
			peak = s > peak ? s : -s > peak ? -s : peak;
		}
		double a_lo = level(lo), a_hi = level(hi);
		CHECK(fabs(db(a_lo, t.amp_low)) < 0.3 && fabs(db(a_hi, t.amp_high)) < 0.3,
		      "digit %c: %u Hz at %.0f (want %d), %u Hz at %.0f (want %d)", *d, lo, a_lo, (int)t.amp_low, hi, a_hi,
		      (int)t.amp_high);
		CHECK(peak <= t.amp_low + t.amp_high, "digit %c: peak %d", *d, (int)peak);
		CHECK(t.amp_low + t.amp_high <= 32767 && t.amp_high > t.amp_low, "levels %d, %d", (int)t.amp_low,
		      (int)t.amp_high);
		const double products[] = { 2.0 * hi - lo, 2.0 * lo - hi, 2.0 * lo + hi, 2.0 * hi + lo, 3.0 * lo };
		for (unsigned k = 0; k < sizeof products / sizeof products[0]; k++) {
			double f = products[k];
			if (f <= 100 || f >= RATE / 2 - 100)
				continue;
			CHECK(db(level(f), a_hi) < -40, "digit %c: %.0f Hz at %.1f dB", *d, f, db(level(f), a_hi));
		}
		// The rest of the band: the 8-bit sine table's error stays far below the tones
		double worst = 0, at = 0;
		for (double f = 300; f < 3400; f += 10) {
			if (fabs(f - lo) < 30 || fabs(f - hi) < 30)
				continue;
			double a = level(f);
			if (a > worst) {
				worst = a;
				at = f;
			}
		}
		CHECK(db(worst, a_hi) < -40, "digit %c: %.0f Hz at %.1f dB", *d, at, db(worst, a_hi));
	}
	printf("dtmfSynthTest: %d checks, %d failed\n", checks, failures);
	return failures ? 1 : 0;
}
