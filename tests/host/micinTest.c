// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The microphone before a vocoder's encoder (core/dsp/micin.h): the rest level taken off without touching the voice,
// followed through the muted blocks of a key-up, silence while muted, and a host's audio passed as delivered
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include "dsp/micin.h"

static int failures;

#define CHECK(cond, ...) do { if (!(cond)) { failures++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

#define N	160	// one 20 ms block at 8 kHz, as the audio callbacks deliver

static int16_t in[N], out[N];

static int peak(const int16_t *b)
{
	int p = 0;
	for (int i = 0; i < N; i++)
		p = b[i] > p ? b[i] : -b[i] > p ? -b[i] : p;
	return p;
}

static double rms(const int16_t *b)
{
	double e = 0;
	for (int i = 0; i < N; i++)
		e += (double)b[i] * b[i];
	return sqrt(e / N);
}

// A mic at rest 2000 off zero: nothing of it from the first sample on, and none of the mute's edges heard
static void test_rest_level(void)
{
	micin_t m;
	micin_reset(&m, MICLIMIT_UNITY);
	for (int i = 0; i < N; i++)
		in[i] = 2000;
	for (int b = 0; b < 6; b++) {
		micin_block(&m, b == 2 || b == 3 ? MICIN_MUTE : MICIN_MIC, MICLIMIT_UNITY, in, out, N);
		CHECK(peak(out) <= 1, "block %d: peak %d", b, peak(out));
	}
	// The next transmission starts from its own level, not the last one's
	for (int i = 0; i < N; i++)
		in[i] = -3000;
	micin_reset(&m, MICLIMIT_UNITY);
	micin_block(&m, MICIN_MIC, MICLIMIT_UNITY, in, out, N);
	CHECK(peak(out) <= 1, "a new transmission: peak %d", peak(out));
}

// Zeros until the converter runs, then a jump to the rest level inside a block (or after a whole block of zeros): the
// jump isn't heard, with no mute at all
static void test_late_start(void)
{
	static const int jumps[] = { 1, 24, 40, 159, 160, 200 };
	for (size_t j = 0; j < sizeof jumps / sizeof jumps[0]; j++) {
		micin_t m;
		micin_reset(&m, MICLIMIT_UNITY);
		for (int b = 0; b < 4; b++) {
			for (int i = 0; i < N; i++)
				in[i] = b * N + i < jumps[j] ? 0 : 2780;
			micin_block(&m, MICIN_MIC, MICLIMIT_UNITY, in, out, N);
			CHECK(peak(out) <= 1, "jump at %d, block %d: peak %d", jumps[j], b, peak(out));
		}
	}
}

// The converter starts in a block's last samples, with hum on the mic: the level isn't taken from those few, which would
// leave the next block off zero
static void test_late_start_hum(void)
{
	for (int jump = N - 80; jump < N; jump++) {
		micin_t m;
		micin_reset(&m, MICLIMIT_UNITY);
		for (int b = 0; b < 2; b++) {
			int32_t sum = 0;
			for (int i = 0; i < N; i++)
				in[i] = b * N + i < jump ? 0 : (int16_t)(2780 + 1500 * sin(2 * M_PI * 100 * (b * N + i) / 8000));
			micin_block(&m, MICIN_MIC, MICLIMIT_UNITY, in, out, N);
			for (int i = 0; i < N; i++)
				sum += out[i];
			CHECK(abs(sum / N) < 200, "start at %d, block %d: %d off zero", jump, b, sum / N);
		}
	}
}

// Voice frequencies pass within 0.5 dB, on top of a rest level
static void test_voice(void)
{
	static const double hz[] = { 100, 300, 1000, 3000 };
	for (size_t f = 0; f < sizeof hz / sizeof hz[0]; f++) {
		micin_t m;
		micin_reset(&m, MICLIMIT_UNITY);
		for (int b = 0; b < 20; b++) {
			for (int i = 0; i < N; i++)
				in[i] = (int16_t)(1500 + 4000 * sin(2 * M_PI * hz[f] * (b * N + i) / 8000));
			micin_block(&m, MICIN_MIC, MICLIMIT_UNITY, in, out, N);
		}
		double db = 20 * log10(rms(out) / (4000 / sqrt(2)));
		CHECK(fabs(db) < 0.5, "%.0f Hz: %.2f dB", hz[f], db);
	}
}

// A mic path that swings to full scale as it switches on and drifts back: muted while it settles, it is quiet from the
// first block heard, where the level seen at the end of the mute alone would leave the drift
static void test_settling(void)
{
	micin_t m;
	int worst = 0;
	micin_reset(&m, MICLIMIT_UNITY);
	for (int b = 0; b < 15; b++) {
		for (int i = 0; i < N; i++) {
			double t = (b * N + i) / 8.0;	// ms
			double v = 2000 - 40000 * exp(-t / 15) + 1500 * exp(-t / 60);
			in[i] = (int16_t)(v < -32768 ? -32768 : v);
		}
		micin_block(&m, b < 4 ? MICIN_MUTE : MICIN_MIC, MICLIMIT_UNITY, in, out, N);
		if (b < 4)
			CHECK(peak(out) == 0, "muted block %d: peak %d", b, peak(out));
		else if (peak(out) > worst)
			worst = peak(out);
	}
	CHECK(worst < 700, "after the mute: peak %d", worst);
}

// A host's audio isn't the mic's: as delivered, in place or not, and the gain works on it as on the mic
static void test_line(void)
{
	micin_t m;
	micin_reset(&m, MICLIMIT_UNITY);
	for (int i = 0; i < N; i++)
		in[i] = (int16_t)(500 + i);
	micin_block(&m, MICIN_LINE, MICLIMIT_UNITY, in, out, N);
	CHECK(memcmp(in, out, sizeof in) == 0, "as delivered");
	micin_block(&m, MICIN_LINE, MICLIMIT_UNITY, in, in, N);
	CHECK(memcmp(in, out, sizeof in) == 0, "in place");
	micin_reset(&m, miclimit_db_q8(6));
	micin_block(&m, MICIN_LINE, miclimit_db_q8(6), in, out, N);
	CHECK(out[N - 1] > in[N - 1] * 19 / 10, "+6 dB: %d", out[N - 1]);
}

int main(void)
{
	test_rest_level();
	test_late_start();
	test_late_start_hum();
	test_voice();
	test_settling();
	test_line();
	if (failures) {
		printf("micinTest: %d failures\n", failures);
		return 1;
	}
	printf("micinTest: all passed\n");
	return 0;
}
