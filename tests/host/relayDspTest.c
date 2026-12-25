// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// A relay's audio (drivers/audio/relay_dsp)
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include "relay_dsp.h"

static int failures, checks;
#define CHECK(c) do { checks++; if (!(c)) { failures++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

#define MAX	19456	// 76 of a PWM's 128 steps
static relay_dsp_t d;
static int16_t line[RELAY_DSP_DELAY];
static double phase;
static int peak;
static double rms;

static int16_t tone(double hz, double amp)
{
	phase += 2 * M_PI * hz / RELAY_DSP_HZ;
	return (int16_t)(amp * sin(phase));
}
static int16_t noise(int amp) { return (int16_t)(rand() % (2 * amp + 1) - amp); }

// n samples of hz at amp (hz 0: noise); the output's peak and RMS over the last half
static void run(int n, double hz, int amp, bool open)
{
	double sq = 0;
	int k = 0;
	peak = 0;
	for (int i = 0; i < n; i++) {
		int v = relay_dsp_step(&d, hz > 0 ? tone(hz, amp) : noise(amp), open);
		if (i >= n / 2) {
			peak = abs(v) > peak ? abs(v) : peak;
			sq += (double)v * v;
			k++;
		}
	}
	rms = sqrt(sq / k);
}
static void fresh(void) { relay_dsp_init(&d, line, MAX); srand(1); phase = 0; }

int main(void)
{
	const int target = MAX * RELAY_DSP_TARGET_PC / 100;

	// Every talker at one level, from a quiet one to one at full scale
	for (int amp = 7000; amp <= 32000; amp += 5000) {
		fresh();
		run(96000, 1000, amp, true);
		CHECK(peak > target * 90 / 100 && peak < target * 110 / 100);
	}
	// ... within the range: a very quiet one is raised no more than the most gain
	fresh();
	run(96000, 1000, 3000, true);
	CHECK(peak > 5400 && peak <= 6100);

	// A shout after quiet speech never passes the most, and is back at the level in 50 ms
	fresh();
	run(96000, 1000, 4000, true);
	int most = 0;
	for (int i = 0; i < 24000; i++) {
		int v = abs(relay_dsp_step(&d, tone(1000, 32000), true));
		most = v > most ? v : most;
		if (i >= (int)RELAY_DSP_DELAY + 1200) {
			CHECK(v < target * 115 / 100);
		}
	}
	CHECK(most <= MAX && d.clipped == 0);	// the delay gives the gain time: nothing is cut off

	// Pauses between words: the gain stays, no hiss comes up
	fresh();
	run(96000, 1000, 20000, true);
	uint16_t g = relay_dsp_gain(&d);
	run(48000, 0, 300, true);
	CHECK(relay_dsp_gain(&d) <= g + g / 4 && rms < 200);

	// The source's sub-audio stays out, the voice band goes through, hiss above it doesn't
	fresh();
	run(48000, 1000, 15000, true);
	double ref = rms;
	uint16_t gr = relay_dsp_gain(&d);
	fresh();
	run(48000, 100, 15000, true);
	CHECK(rms / relay_dsp_gain(&d) < ref / gr / 6);
	fresh();
	run(48000, 9000, 15000, true);
	CHECK(rms < ref / 20);
	fresh();
	run(48000, 2000, 15000, true);
	CHECK(rms / relay_dsp_gain(&d) > ref / gr * 0.75);

	// The squelch opens on 40 ms of noise after it, then speech; it shuts 60 ms after the source ended: neither the noise
	// before it opened nor the tail is heard. Silence before the delay is through, speech after
	fresh();
	run(4800, 0, 30000, false);
	CHECK(peak == 0);
	int loud = 0, first = -1;
	for (int i = 0; i < 24000; i++) {
		int v = abs(relay_dsp_step(&d, tone(1000, 15000), true));
		if (first < 0 && v > 1000) {
			first = i;
		}
	}
	CHECK(first >= (int)RELAY_DSP_DELAY - 40 && first < (int)RELAY_DSP_DELAY + 100);
	int settled = 0;
	for (int i = 0; i < 1440; i++) {	// the carrier is gone, the squelch still open: full noise in
		int v = abs(relay_dsp_step(&d, noise(32000), true));
		settled = v > settled ? v : settled;
	}
	CHECK(settled < target * 115 / 100);
	for (int i = 0; i < 24000; i++) {
		int v = abs(relay_dsp_step(&d, noise(32000), false));
		if (i >= 70) {
			loud += v != 0;
		}
	}
	CHECK(loud == 0);
	// A flutter: silent from the shut, back once what came after it is through
	for (int i = 0; i < 4800; i++) {
		(void)relay_dsp_step(&d, tone(1000, 15000), true);
	}
	run(2400, 1000, 15000, true);
	CHECK(peak > target / 2);

	// Random input at any level: never past the most
	fresh();
	most = 0;
	for (int i = 0; i < 2000000; i++) {
		int amp = (i / 5000 * 7919) % 32767 + 1;
		int v = abs(relay_dsp_step(&d, i & 1 ? noise(amp) : tone(700, amp), (i / 30000) % 3 != 0));
		most = v > most ? v : most;
	}
	CHECK(most <= MAX);
	printf("# relayDspTest: %d checks, %s\n", checks, failures ? "FAILED" : "PASSED");
	return failures != 0;
}
