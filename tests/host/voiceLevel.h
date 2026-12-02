// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The transmit voice level every digital mode is held to (docs/spec/radio-features.md 3.6, "Level per mode"): the
// test speech (tests/data/voice) through a mode's transmit chain and its decoder, against DMR's.
//
// DMR is the yardstick, and its codec is the radio's own AMBE+2, which the host can't run. Its chain is measured in two
// parts: ambeVoiceTest holds the PCM it hands the codec at the input times the board's gain (unity in level), and the
// codec's own lift, input to an off-air decode, is VOICE_LEVEL_AMBE2_DB, measured on air. The modes whose codec is ours
// (M17's Codec 2, P25's full rate) are held to the same sum: input + board gain + VOICE_LEVEL_AMBE2_DB, within
// VOICE_LEVEL_TOL_DB, decoded by our own decoders (which decode the same frames as the bench's, 2026-12-02).
//
// Header only: each mode's test includes it.
#ifndef VOICE_LEVEL_H
#define VOICE_LEVEL_H

#include <math.h>
#include <stdint.h>
#include <stdio.h>

// The AMBE+2 codec's lift: speech RMS decoded off air minus speech RMS at its PCM input. Overs of 2026-12-02 (three
// radios, each in DMR, M17 and P25 with one mic and gain): DMR's off-air level less the encoder input the same radio's
// M17 and P25 decodes give (their codecs are flat, minus the few tenths of a dB to 4 dB each adds at that
// level): 23.5, 15.5, 11.8, 11.3, 15.1 and 7.5 dB. Mean 14.1, one over to the next about 5 dB apart (different speech)
#define VOICE_LEVEL_AMBE2_DB	14.0
// Where each mode of ours sits against DMR (2026-12-02). M17 1.5 dB over: other M17 radios decode about -16 dBFS on
// the bench, about 10 dB over DMR's level, but Codec 2's decoded peaks run a few dB over its input, and from 2 dB more
// gain they reach full scale at the levels seen on air (test_level, peak check); so M17 is as loud as it goes
// unclipped, still under the other radios. P25 4 dB under: the single overs put
// P25 8 to 16 dB under DMR depending on the radio, and the middle of that keeps the radio with the smallest gap from
// running into the limiter; settled by overs of the same recorded speech
#define VOICE_LEVEL_M17_OVER_DMR_DB	1.5
#define VOICE_LEVEL_P25_OVER_DMR_DB	(-4.0)
#define VOICE_LEVEL_TOL_DB	2.0
// No decoded sample over this: -1 dBFS
#define VOICE_LEVEL_PEAK_MAX	29204

// Speech RMS in dBFS: the mean power of the 20 ms frames within 30 dB of the loudest (as the bench's level reports
// measure it), so silences between words don't count
static inline double voice_speech_dbfs(const int16_t *x, long n)
{
	long frames = n / 160;
	double loudest = 0, sum = 0;
	long used = 0;

	for (long f = 0; f < frames; f++) {
		double e = 0;

		for (int i = 0; i < 160; i++)
			e += (double)x[f * 160 + i] * x[f * 160 + i];
		if (e > loudest)
			loudest = e;
	}
	for (long f = 0; f < frames; f++) {
		double e = 0;

		for (int i = 0; i < 160; i++)
			e += (double)x[f * 160 + i] * x[f * 160 + i];
		if (e > 0 && e >= loudest * 1e-3) {
			sum += e;
			used++;
		}
	}
	return used ? 10 * log10(sum / (used * 160.0) / (32768.0 * 32768.0)) : -200;
}

static inline int voice_peak(const int16_t *x, long n)
{
	int p = 0;

	for (long i = 0; i < n; i++) {
		int a = x[i] < 0 ? -x[i] : x[i];

		if (a > p)
			p = a;
	}
	return p;
}

// The test speech (s16le, 8 kHz) times scale into buf: the number of whole 20 ms frames read, 0 when missing
static inline int voice_load(const char *path, double scale, int16_t *buf, int max_frames)
{
	FILE *f = fopen(path, "rb");
	uint8_t b[2];
	long n = 0;

	if (f == NULL)
		return 0;
	while (n < (long)max_frames * 160 && fread(b, 1, 2, f) == 2) {
		long v = lround((int16_t)(b[0] | b[1] << 8) * scale);

		buf[n++] = (int16_t)(v > 32767 ? 32767 : v < -32768 ? -32768 : v);
	}
	fclose(f);
	return (int)(n / 160);
}

#endif
