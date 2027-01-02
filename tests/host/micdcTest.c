// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The microphone offset's removal (core/dsp/micdc.h): an offset goes without a click, speech stays as it is
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include "dsp/micdc.h"

#define N 160

static int failures;

#define CHECK(cond) do { if (!(cond)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); failures++; } } while (0)

// The largest sample out of blocks from..to of a tone on an offset
static int peak(int offset, double amp, double hz, int from, int to)
{
	micdc_t m = { 0 };
	int top = 0;

	for (int b = 0; b < to; b++) {
		int16_t pcm[N];

		for (int i = 0; i < N; i++) {
			pcm[i] = (int16_t)lrint(offset + amp * sin(2 * M_PI * hz * (b * N + i) / 8000));
		}
		micdc_block(&m, pcm, N);
		for (int i = 0; i < N && b >= from; i++) {
			int a = pcm[i] < 0 ? -pcm[i] : pcm[i];
			top = a > top ? a : top;
		}
	}
	return top;
}

int main(void)
{
	// An offset alone: nothing of it, from the first sample on
	CHECK(peak(4200, 0, 0, 0, 5) <= 1);
	CHECK(peak(-4200, 0, 0, 0, 5) <= 1);
	// Speech frequencies on it keep their level (within 0.2 dB: the filter's own gain is up to 0.14), hum goes
	CHECK(abs(peak(4200, 3000, 1000, 5, 20) - 3000) < 70);
	CHECK(abs(peak(-4200, 3000, 300, 5, 20) - 3000) < 70);
	CHECK(peak(0, 3000, 10, 5, 50) < 1000);
	// Full scale one way and an offset the other: held at the ends, not wrapped
	{
		micdc_t m = { .dc = -4200 * 256, .run = true };
		int16_t pcm[2] = { INT16_MAX, INT16_MAX };

		micdc_block(&m, pcm, 2);
		CHECK(pcm[0] == INT16_MAX && pcm[1] > 0);
	}
	printf("micdcTest: %s\n", failures ? "FAILED" : "all passed");
	return failures != 0;
}
