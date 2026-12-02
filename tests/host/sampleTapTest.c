// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The sample tap's codes (drivers/audio/sample_tap): sample_tap_code against the formulas the boards used before the
// tap was shared, over every 16-bit sample, so moving a board onto the tap leaves its levels as they were. A PWM duty
// (128 + s x gain / 2^23 in Q15 gain, within 1..255) and a DAC code (center + s x gain / 2^15, within 0..4095)
#include <stdio.h>
#include <stdint.h>
#include "audio/sample_tap/sample_tap.h"
#include "audio/tone_synth/tone_synth.h"

static int failures, checks;

static void check(int ok, const char *what, int32_t s, int32_t gain, int got, int want)
{
	checks++;
	if (!ok) {
		if (failures++ < 10) {
			printf("FAIL %s: s %d gain %d: %d, want %d\n", what, (int)s, (int)gain, got, want);
		}
	}
}

// The PWM duty a Q15 gain gave: 1/256 duty steps a sample unit
static int pwm_old(int32_t s, int32_t gain_q15)
{
	int32_t d = 128 + (((s * gain_q15 >> 15) + 128) >> 8);
	return d < 1 ? 1 : d > 255 ? 255 : d;
}

// The DAC code a Q15 gain gave
static int dac_old(int32_t s, int32_t center, int32_t gain_q15)
{
	int32_t c = center + (int32_t)(((int64_t)s * gain_q15 + (1 << 14)) >> 15);
	return c < 0 ? 0 : c > 4095 ? 4095 : c;
}

int main(void)
{
	static const int32_t pwm_gains[] = {1, 4150, 16384, 32768, 65535};
	static const int32_t dac_gains[] = {1, 972, 4096, 32768, 98304};

	for (unsigned g = 0; g < sizeof pwm_gains / sizeof pwm_gains[0]; g++) {
		sample_tap_out_t o = {.reg = NULL, .min = 1, .max = 255, .center = 128, .gain = pwm_gains[g] * 2};
		for (int32_t s = -32768; s <= 32767; s++) {
			int got = sample_tap_code(&o, s), want = pwm_old(s, pwm_gains[g]);
			check(got == want, "pwm", s, pwm_gains[g], got, want);
		}
	}
	for (unsigned g = 0; g < sizeof dac_gains / sizeof dac_gains[0]; g++) {
		sample_tap_out_t o = {.reg = NULL, .min = 0, .max = 4095, .center = 0x763, .gain = dac_gains[g] * 512};
		for (int32_t s = -32768; s <= 32767; s++) {
			int got = sample_tap_code(&o, s), want = dac_old(s, 0x763, dac_gains[g]);
			check(got == want, "dac", s, dac_gains[g], got, want);
		}
	}
	// The tones (sample_tap_tones): DTMF's pair at peaks 39 and 63 through the same output gives the duty the board's
	// own handler wrote (128 plus the two sines), and the board's rate (core clock / 4592) gives back its period of 4592
	// clocks at 120 MHz, so the tone steps are the same
	{
		sample_tap_out_t t = {.reg = NULL, .min = 1, .max = 255, .center = 128, .gain = 1 << 16};
		for (uint32_t p = 0; p < 65536u; p += 7u) {
			uint16_t lo = (uint16_t)p, hi = (uint16_t)(p * 3u + 11u);
			int32_t sum = tone_sine(lo, 39) + tone_sine(hi, 63);
			int got = sample_tap_code(&t, sum * 256), want = 128 + sum;
			check(got == want, "dtmf", (int32_t)p, 1 << 16, got, want);
		}
		uint32_t clk = 120000000u, hz = clk / 4592u;
		check(clk / hz == 4592u, "dtmf period", (int32_t)hz, 0, (int)(clk / hz), 4592);
	}
	// AFSK: a sample unit of 256 a duty step (Q24 gain 2^16) puts tone_synth's duty back as it was
	sample_tap_out_t o = {.reg = NULL, .min = 1, .max = 255, .center = 128, .gain = 1 << 16};
	for (int32_t d = 1; d <= 255; d++) {
		int got = sample_tap_code(&o, (d - 128) * 256);
		check(got == d, "afsk", (d - 128) * 256, 1 << 16, got, d);
	}
	// The DMA's readings averaged into the ring: four to a sample, rounded, across the buffer's wrap, a part of four
	// left for the next call, and a late call that takes both halves
	{
		uint16_t dma[16], pcm_buf[64], at = 0, n;
		adc_pcm_t ring;
		adc_pcm_init(&ring, pcm_buf, 64, 12, 2048);
		for (int i = 0; i < 16; i++) {
			dma[i] = (uint16_t)(100 * i);
		}
		n = sample_tap_average(dma, 16, &at, 10, 4, &ring);	// readings 0..9: two samples, 8 and 9 wait
		check(n == 2 && at == 8, "average count", 10, 4, n, 2);
		check(pcm_buf[0] == 150 && pcm_buf[1] == 550, "average value", 0, 4, pcm_buf[1], 550);
		dma[15] = 1501;					// 1200 + 1300 + 1400 + 1501 = 5401: rounds to 1350
		n = sample_tap_average(dma, 16, &at, 2, 4, &ring);	// 10 more, through the wrap: 8..15, then 0..1 wait
		check(n == 2 && at == 0, "average wrap", 2, 4, n, 2);
		check(pcm_buf[2] == 950 && pcm_buf[3] == 1350, "average round", 1501, 4, pcm_buf[3], 1350);
		n = sample_tap_average(dma, 16, &at, 0, 1, &ring);	// at == to: nothing
		check(n == 0, "average none", 0, 1, n, 0);
	}
	printf("sampleTapTest: %d checks, %d failures\n", checks, failures);
	return failures != 0;
}
