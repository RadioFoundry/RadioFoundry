// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Host transmit audio on a board that pulls it in blocks of its own size (core/usbaudio/tx_interp.c, the matched pull in
// audio_mux.c): the interpolator at three outputs and at one output an input, and the rate match that follows a producer
// whose clock differs from the consumer's by a few hundred ppm
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include "board.h"
#include "usbaudio/audio_mux.h"
#include "usbaudio/tx_interp.h"

static int failures;
#define CHECK(cond) do { if (!(cond)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); failures++; } } while (0)

const board_t board = { .name = "fake", .audio = NULL };

static int16_t src[8];
static int src_at, pulls, pull_n;
static void src_pull(int16_t *pcm, uint16_t n)
{
	pulls++;
	pull_n = n;
	for (uint16_t i = 0; i < n; i++) {
		pcm[i] = src[src_at++ & 7];
	}
}

static void test_interp(void)
{
	// 0, 300, 0, 300 ...: three outputs a pulled sample, a straight line from each to the next
	for (int i = 0; i < 8; i++) {
		src[i] = (int16_t)((i & 1) * 300);
	}
	tx_interp_t t;
	tx_interp_start(&t, src_pull);
	src_at = pulls = 0;
	int32_t o[12];
	for (int i = 0; i < 12; i++) {
		o[i] = tx_interp_next(&t);
	}
	CHECK(pulls == 1 && pull_n == 160);	// a whole block, not a sample a pull (the buffer slips per pull)
	CHECK(o[0] == 0 && o[1] == 0 && o[2] == 0);	// the first sample's line starts from silence
	CHECK(o[3] == 0 && o[4] == 100 && o[5] == 200);	// up to 300
	CHECK(o[6] == 300 && o[7] == 200 && o[8] == 100);	// and back down
	CHECK(o[9] == 0 && o[10] == 100 && o[11] == 200);
}

static void test_interp_1x(void)
{
	// One output an input, no rate match: the samples come back, one late (the first line starts from silence)
	for (int i = 0; i < 8; i++) {
		src[i] = (int16_t)(100 * (i + 1));
	}
	tx_interp_t t;
	tx_interp_start_1x(&t, src_pull);
	src_at = pulls = 0;
	int16_t o[40];
	tx_interp_fill(&t, o, 7);			// a block size of the caller's own
	tx_interp_fill(&t, o + 7, 33);
	CHECK(o[0] == 0 && o[1] == 100 && o[2] == 200 && o[7] == 700 && o[8] == 800 && o[9] == 100);
	CHECK(pulls == 1 && pull_n == 160);		// still whole blocks from the buffer
}

static void test_interp_steps(void)
{
	// A constant 0.3 of a step (peak 100: 983 of 32768 is 0.3 step): the steps average to it, each a whole step
	for (int i = 0; i < 8; i++) {
		src[i] = 98;	// 98 * 100 / 32768 = 0.299
	}
	tx_interp_t t;
	tx_interp_start(&t, src_pull);
	src_at = 0;
	long sum = 0;
	int bad = 0;
	for (int i = 0; i < 30000; i++) {
		int32_t d = tx_interp_next_steps(&t, 100);
		sum += d;
		bad += (d < -1 || d > 2);
	}
	CHECK(bad == 0);
	CHECK(sum > 8900 && sum < 9050);	// 30000 * 0.299 = 8973
	// full scale and over: clamped to the peak
	for (int i = 0; i < 8; i++) {
		src[i] = 32767;
	}
	tx_interp_start(&t, src_pull);
	int32_t mx = 0;
	for (int i = 0; i < 300; i++) {
		int32_t d = tx_interp_next_steps(&t, 100);
		mx = d > mx ? d : mx;
		CHECK(d <= 100);
	}
	CHECK(mx == 100);
}

// The rate match: a 1 kHz tone from a producer whose 8 kHz clock is off by +-400 ppm from the consumer's, 60 s, through
// the audio mux's own buffer and matched pull in blocks of 40 (a PWM refill's size). The buffer never drops, repeats or
// runs dry, the fill settles near the target, and the output has no step (the largest change between two outputs stays
// within what the tone's slope allows)
static void match_run(double ppm)
{
	(void)audio_mux_wrap(NULL);			// the host transmit buffer, as a board with no PCM stream gets it
	audio_mux_host_tx(true, false);
	double prod_hz = 8000.0 * (1.0 + ppm * 1e-6), prev = 0;
	uint32_t ps = 0;				// producer samples made
	int16_t frame[160], out[40];
	long refills = 8000L * 60 / 40;
	uint32_t fmin = 100000, fmax = 0;
	double maxstep = 0;
	for (long n = 0; n < refills; n++) {
		double now = (double)n * 40.0 / 8000.0;
		while ((double)(ps + 160) <= prod_hz * now + 1) {	// a whole frame the producer has made by now
			for (int i = 0; i < 160; i++) {
				frame[i] = (int16_t)(8000.0 * sin(2 * 3.14159265358979 * 1000.0 * (ps + i) / 8000.0));
			}
			audio_mux_host_push(frame, 160);
			ps += 160;
		}
		audio_mux_fm_pull_matched(out, 40);
		for (int i = 0; i < 40; i++) {
			if (n > 8000L * 20 / 40) {	// after the first seconds, while the fill settles
				double st = out[i] > prev ? out[i] - prev : prev - out[i];
				maxstep = st > maxstep ? st : maxstep;
			}
			prev = out[i];
		}
		if (n > 8000L * 20 / 40) {
			uint32_t f = audio_mux_host_tx_fill();
			fmin = f < fmin ? f : fmin;
			fmax = f > fmax ? f : fmax;
		}
	}
	pcm_slip_stats_t s;
	audio_mux_slip_stats(&s);
	CHECK(s.drops == 0 && s.repeats == 0 && s.underruns == 0 && s.overflow == 0);
	// The fill is read between refills, a block under what the rate match sees as it pulls: settled near target - 160
	CHECK(fmin >= 100 && fmax <= 800);
	CHECK(maxstep < 6300.0);		// 1 kHz at 8000 an 8 kHz sample: 2 pi 1000 / 8000 * 8000 = 6283
}

static void test_matched(void)
{
	match_run(400.0);
	match_run(-400.0);
	match_run(0.0);
}

int main(void)
{
	test_interp();
	test_interp_1x();
	test_interp_steps();
	test_matched();
	if (failures == 0) {
		printf("txInterpTest: ok\n");
	}
	return failures != 0;
}
