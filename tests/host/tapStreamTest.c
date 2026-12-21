// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The receive tap's audio onto the 8 kHz stream (drivers/audio/tap_stream/tap_stream_dsp.c): voice band through at the
// board's gain, the band above 4 kHz kept out of the decimated output, the sub-audio tone and offset removed, the
// de-emphasis slope
#include <math.h>
#include <stdio.h>
#include "audio/tap_stream/tap_stream_dsp.h"

static int failures;
static int checks;

#define CHECK(cond) do { checks++; if (!(cond)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); failures++; } } while (0)

// Output RMS over the last half second of two seconds of a sine at hz (peak amp, plus offset) at 16 kHz, in 37 blocks
// of odd length so the decimation phase crosses block edges
static double run(double hz, double amp, double offset, bool deemph, bool invert, int32_t gain_q8)
{
	tap_stream_dsp_t d;
	tap_stream_dsp_init(&d, deemph, invert, gain_q8);
	static int16_t in[37], out[37 / 2 + 1];
	double sum = 0;
	int n = 0;
	long k = 0;
	uint16_t most = 0;
	while (k < 32000) {
		for (int i = 0; i < 37; i++, k++) {
			in[i] = (int16_t)lround(offset + amp * sin(2 * M_PI * hz * (double)k / 16000.0));
		}
		uint16_t m = tap_stream_dsp_run(&d, in, 37, out);
		most = m > most ? m : most;
		if (k > 24000) {
			for (uint16_t i = 0; i < m; i++) {
				sum += (double)out[i] * out[i];
				n++;
			}
		}
	}
	CHECK(most <= 37 / 2 + 1);
	return sqrt(sum / n);
}

static double db(double a, double b)
{
	return 20 * log10(a / b);
}

int main(void)
{
	double ref = run(1000, 8000, 0, false, false, 256);
	CHECK(fabs(db(ref, 8000 / sqrt(2))) < 0.5);		// 1 kHz at unity
	CHECK(fabs(db(run(2500, 8000, 0, false, false, 256), ref)) < 0.5);
	CHECK(db(run(3000, 8000, 0, false, false, 256), ref) > -1.0);
	CHECK(db(run(5000, 8000, 0, false, false, 256), ref) < -45);	// folds to 3 kHz without the filter
	CHECK(db(run(6500, 8000, 0, false, false, 256), ref) < -45);
	CHECK(db(run(100, 8000, 0, false, false, 256), ref) < -15);	// the sub-audio tone
	CHECK(run(1000, 0, 3000, false, false, 256) < 2);		// the tap's offset
	CHECK(fabs(db(run(1000, 8000, 0, false, false, 512), ref) - 6.02) < 0.2);	// gain x2
	CHECK(fabs(db(run(1000, 8000, 0, false, true, 256), ref)) < 0.1);	// inverted: the same level
	// De-emphasis: 6 dB an octave above 212 Hz (750 us)
	double d1 = run(1000, 8000, 0, true, false, 256), d2 = run(2000, 8000, 0, true, false, 256);
	CHECK(fabs(db(d1, d2) - 5.9) < 0.6);
	// Full scale never wraps
	CHECK(run(1000, 32767, 0, false, false, 1024) > 20000);
	printf("# tapStreamTest: %d checks, %s\n", checks, failures ? "FAILED" : "PASSED");
	return failures != 0;
}
