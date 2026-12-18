// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The soft modem's level tracking when the tap publishes no level (a slope tap, or a tap of unknown scale), at tap
// rates of 8, 16 and 48 kHz. Its "the level stepped" detector averages the input's magnitude over a window: a window
// of a fixed number of samples is 9.6 symbols at 8 kHz but 1.6 at 48 kHz, where two inner symbols in a row look like a
// halving of the level and drop the lock again and again. P25 and NXDN calls are modulated here, band-limited,
// differentiated like a slope tap's samples, and sent straight into the receiver with no level; what it checks is the
// symbols it finds against the symbols sent.
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "air/air_softmodem.h"
#include "air/air_syms.h"
#include "p25/p25.h"
#include "nxdn/nxdn.h"

static int failures, checks;
#define CHECK(c, ...) do { checks++; if (!(c)) { failures++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static uint32_t rng_state = 0x5EED1234;

static uint32_t rng(void)
{
	rng_state ^= rng_state << 13;
	rng_state ^= rng_state >> 17;
	rng_state ^= rng_state << 5;
	return rng_state;
}

static double gauss(void)
{
	double u = (rng() % 1000000 + 1) / 1000001.0, v = (rng() % 1000000) / 1000000.0;

	return sqrt(-2 * log(u)) * cos(2 * M_PI * v);
}


// ── The channel model, at 240 kHz ──
#define FS		240000
#define SPAN		8
#define SYMS_MAX	12000
#define WAVE_MAX	(SYMS_MAX * 100 + 4000)
#define LEAD		2000
#define LPF_HALF	120
#define T0		0x1000u

static double wave[WAVE_MAX];		// deviation, Hz
static double band[WAVE_MAX];		// ... band-limited
static uint32_t wave_n;
static uint8_t air[SYMS_MAX];
static uint32_t air_n;
static int16_t tap[WAVE_MAX / 5 + 32000];
static uint32_t tap_n;
static unsigned dec;			// model samples per tap sample

static void make_pulse(double *h, int osr, uint8_t shape, double alpha)
{
	int n = 2 * SPAN * osr + 1;
	double rate = (double)FS / osr, sum = 0;

	for (int i = 0; i < n; i++) {
		double t = (double)(i - SPAN * osr) / FS, v = 0;

		if (shape == AIR_SHAPE_C4FM) {
			// TIA-102.BAAA-A 9.3: the raised cosine H(f) times the shaper P(f) = (pi f T) / sin(pi f T)
			double f1 = rate * (1 - alpha) / 2, f2 = rate * (1 + alpha) / 2;

			for (double f = 2.5; f < f2; f += 5) {
				double hf = f < f1 ? 1 : 0.5 + 0.5 * cos(M_PI * (f - f1) / (f2 - f1));
				double x = M_PI * f / rate;

				v += hf * x / sin(x) * cos(2 * M_PI * f * t);
			}
		} else {
			// Root raised cosine (NXDN's, without its sinc shaper: the receive filter is not matched to it)
			double x = t * rate;

			if (fabs(x) < 1e-9)
				v = 1 - alpha + 4 * alpha / M_PI;
			else if (fabs(fabs(4 * alpha * x) - 1) < 1e-6)
				v = alpha / sqrt(2) * ((1 + 2 / M_PI) * sin(M_PI / (4 * alpha)) + (1 - 2 / M_PI) * cos(M_PI / (4 * alpha)));
			else
				v = (sin(M_PI * x * (1 - alpha)) + 4 * alpha * x * cos(M_PI * x * (1 + alpha))) /
				    (M_PI * x * (1 - (4 * alpha * x) * (4 * alpha * x)));
		}
		h[i] = v;
		sum += v;
	}
	for (int i = 0; i < n; i++)
		h[i] *= osr / sum;
}

static void modulate(const air_profile_t *p)
{
	static double h[2 * SPAN * 100 + 1];
	int osr = FS / p->sym_rate;

	make_pulse(h, osr, p->shape, p->shape_param / 100.0);
	wave_n = LEAD + air_n * (uint32_t)osr + LEAD;
	memset(wave, 0, wave_n * sizeof(double));
	for (uint32_t k = 0; k < air_n; k++) {
		long at = LEAD + (long)k * osr - SPAN * osr;
		double lv = air_sym_level(air[k]) * (p->dev_outer_hz / 3.0);

		for (int i = 0; i <= 2 * SPAN * osr; i++)
			if (at + i >= 0 && at + i < (long)wave_n)
				wave[at + i] += lv * h[i];
	}
}

// The tap: wave[] plus white noise of dev_noise x its RMS (the discriminator's, in the band), through a low pass at
// hi_hz, plus a wander of wander x its RMS, differentiated (a slope tap), sampled every dec model samples from model
// sample phase on, plus white noise of tap_noise x the derivative's RMS and an offset of off counts. scale: counts per
// kHz/ms of slope
static double nz[WAVE_MAX], nzf[WAVE_MAX];
static double sig_rms;

static double rms(const double *x, uint32_t from, uint32_t to)
{
	double ss = 0;

	for (uint32_t j = from; j < to; j++)
		ss += x[j] * x[j];
	return sqrt(ss / (to > from ? to - from : 1));
}

static void lowpass(double *out, const double *in, const double *h, double hsum)
{
	memset(out, 0, sizeof(double) * wave_n);
	for (uint32_t j = LPF_HALF; j + LPF_HALF < wave_n; j++) {
		double v = 0;

		for (int i = -LPF_HALF; i <= LPF_HALF; i++)
			v += in[j + (uint32_t)i] * h[i + LPF_HALF];
		out[j] = v / hsum;
	}
}

#define WANDER_HZ	150.0

static void sample_slope(uint32_t phase, double hi_hz, double scale, double off, double dev_noise, double wander,
			 double tap_noise, int sign)
{
	static double lpf[2 * LPF_HALF + 1];
	double sum = 0, ss = 0, sigma;
	uint32_t n = 0;

	for (int i = -LPF_HALF; i <= LPF_HALF; i++) {
		double x = 2 * M_PI * hi_hz / FS * i, w = 0.54 + 0.46 * cos(M_PI * i / LPF_HALF);

		lpf[i + LPF_HALF] = (i ? sin(x) / x : 1) * w;
		sum += lpf[i + LPF_HALF];
	}
	lowpass(band, wave, lpf, sum);
	if (dev_noise > 0) {
		double want = dev_noise * rms(band, LEAD, wave_n - LEAD), got;

		for (uint32_t j = 0; j < wave_n; j++)
			nz[j] = gauss();
		lowpass(nzf, nz, lpf, sum);
		got = rms(nzf, LEAD, wave_n - LEAD);
		for (uint32_t j = 0; j < wave_n; j++)
			band[j] += nzf[j] * want / got;
	}
	if (wander > 0) {
		// White noise through two one-pole low passes at WANDER_HZ
		double want = wander * rms(band, LEAD, wave_n - LEAD), got, a = exp(-2 * M_PI * WANDER_HZ / FS), y1 = 0, y2 = 0;

		for (uint32_t j = 0; j < wave_n; j++) {
			y1 = a * y1 + (1 - a) * gauss();
			y2 = a * y2 + (1 - a) * y1;
			nz[j] = y2;
		}
		got = rms(nz, LEAD, wave_n - LEAD);
		for (uint32_t j = 0; j < wave_n; j++)
			band[j] += nz[j] * want / got;
	}
	// The derivative's RMS, then the samples with the tap's noise at the fraction asked
	for (uint32_t j = phase + LPF_HALF + 1; j + LPF_HALF + 1 < wave_n; j += dec, n++) {
		double d = (band[j + 1] - band[j - 1]) * FS / 2 / 1e6 * scale;	// kHz per ms

		ss += d * d;
	}
	sig_rms = sqrt(ss / (n ? n : 1));
	sigma = tap_noise * sig_rms;
	for (uint32_t j = phase + LPF_HALF + 1; j + LPF_HALF + 1 < wave_n; j += dec) {
		double d = sign * (band[j + 1] - band[j - 1]) * FS / 2 / 1e6 * scale + off + sigma * gauss();

		tap[tap_n++] = (int16_t)lround(d > 32767 ? 32767 : d < -32768 ? -32768 : d);
	}
}


static void fill_air(const air_profile_t *p, uint32_t n, uint32_t first, uint32_t every)
{
	air_n = 0;
	for (uint32_t k = 0; k < n; k++)
		air[air_n++] = (uint8_t)(rng() & 3);
	for (uint32_t at = first; at + p->sync[0].nsyms <= n; at += every)
		for (uint8_t i = 0; i < p->sync[0].nsyms; i++)
			air[at + i] = air_sym_get(p->sync[0].syms, i);
}

// ── What comes out ──
#define OUT_MAX		(SYMS_MAX + 4000)
static uint8_t out_hard[OUT_MAX];
static uint32_t out_n;
static struct { uint32_t at; double t_us; } out_sync[256];
static uint16_t out_nsync;
static uint16_t sym_rate;

static void on_chunk(const air_chunk_t *c, void *ctx)
{
	(void)ctx;
	if (c->sync_at >= 0 && out_nsync < 256) {
		out_sync[out_nsync].at = out_n + (uint32_t)c->sync_at;
		out_sync[out_nsync].t_us = (double)(uint32_t)(c->t_us - T0) + c->sync_at * 1e6 / sym_rate;
		out_nsync++;
	}
	for (uint16_t i = 0; i < c->nsyms && out_n < OUT_MAX; i++)
		out_hard[out_n++] = air_sym_get(c->hard, i);
}

// Symbols out against the air from the first sync found on (the sync's time says which sent sync it is)
static bool compare(const air_profile_t *p, uint32_t phase, uint32_t first, uint32_t every, uint32_t *nerr,
		    uint32_t *ncmp)
{
	uint32_t o, a;
	double t, k;

	*nerr = *ncmp = 0;
	if (!out_nsync)
		return false;
	o = out_sync[0].at;
	t = out_sync[0].t_us * 1e-6 * FS + phase + LPF_HALF + 1;	// model sample
	k = (t - LEAD) / ((double)FS / p->sym_rate);
	a = first + (uint32_t)lround((k - first) / every) * every;
	for (; o < out_n && a < air_n; o++, a++) {
		(*ncmp)++;
		if (out_hard[o] != air[a])
			(*nerr)++;
	}
	return true;
}

// A call of one profile through a slope tap at rate_hz, no level published: the symbol errors against the symbols sent
static void run_one(const char *name, const air_profile_t *p, uint32_t rate_hz, uint32_t first, uint32_t every,
		    uint32_t nsyms, double dev_noise, double max_ser, uint32_t min_syncs, uint8_t shift)
{
	static air_softmodem_t m;
	uint32_t nerr, ncmp, phase = 5;

	dec = FS / rate_hz;
	tap_n = 0;
	sample_slope(phase, 3000, 1000, 400, dev_noise, 0, 0.02, 1);
	out_n = out_nsync = 0;
	sym_rate = p->sym_rate;
	CHECK(air_softmodem_rx_open(&m, p, rate_hz, 0, 25, on_chunk, NULL), "%s at %u Hz: open", name, rate_hz);
	for (uint32_t at = 0; at < tap_n; ) {
		uint16_t n = tap_n - at > 32 ? 32 : (uint16_t)(tap_n - at);

		air_softmodem_rx(&m, tap + at, n, T0 + (uint32_t)((uint64_t)at * 1000000u / rate_hz));
		at += n;
	}
	// The fast average's window: 2^shift samples, about 10 symbols (16 samples as before at 8 kHz, for 4800 symbols/s)
	CHECK(!shift || m.fast_shift == shift, "%s at %u Hz: window 2^%u samples, want 2^%u", name, rate_hz, m.fast_shift, shift);
	CHECK(compare(p, phase, first, every, &nerr, &ncmp), "%s at %u Hz: no sync", name, rate_hz);
	printf("  %s, slope tap at %2u kHz, no level, noise %.0f %%: %u syncs, symbol errors %u of %u (%.3f %%)\n", name,
	       rate_hz / 1000, dev_noise * 100, out_nsync, nerr, ncmp, ncmp ? 100.0 * nerr / ncmp : 0);
	CHECK(out_nsync >= min_syncs && ncmp > nsyms / 2 && (double)nerr / ncmp <= max_ser,
	      "%s at %u Hz: %u syncs, %u errors in %u", name, rate_hz, out_nsync, nerr, ncmp);
}

int main(void)
{
	static const uint32_t rates[] = { 8000, 16000, 48000 };
	static const uint8_t shifts[] = { 4, 5, 7 };
	static const uint32_t nxdn_rates[] = { 8000, 16000, 24000 };	// (the receiver takes twice the filtered rate at most)

	// P25's frame sync every 864 symbols; NXDN's every frame
	fill_air(&p25_air_mode.profile, 9500, 300, 864);
	modulate(&p25_air_mode.profile);
	for (unsigned r = 0; r < 3; r++)
		run_one("P25 ", &p25_air_mode.profile, rates[r], 300, 864, 9500, 0.05, 0.002, 10, shifts[r]);
	fill_air(&nxdn_air_mode.profile, 9000, 100, NXDN_FRAME_SYMS);
	modulate(&nxdn_air_mode.profile);
	for (unsigned r = 0; r < 3; r++)
		run_one("NXDN", &nxdn_air_mode.profile, nxdn_rates[r], 100, NXDN_FRAME_SYMS, 9000, 0.05, 0.005, 44, 0);
	printf("airSoftmodemLevelTest: %d checks, %d failed\n", checks, failures);
	return failures ? 1 : 0;
}
