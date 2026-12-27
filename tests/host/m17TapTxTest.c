// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// M17 through the soft modem's transmitter (core/air/air_softmodem_tx.c) on a modeled tap: 24 kHz (5 samples a symbol),
// 2390 counts a kHz, a low corner to undo and a band to 2800 Hz. The modem must fit M17's root raised cosine 0.5
// (AIR_FIT_TX; without it M17 is receive only on such a tap), the outer symbols must sit at +-2400 Hz scaled by
// tx_counts_per_khz, and the samples must follow the pulse computed here in floating point
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "air/air_framer.h"
#include "air/air_softmodem.h"
#include "air/air_syms.h"
#include "m17/m17_rx.h"

static int failures, checks;
#define CHECK(c, ...) do { checks++; if (!(c)) { failures++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static bool t_start(void) { return true; }
static uint16_t t_write(const int16_t *b, uint16_t n) { (void)b; return n; }
static void t_stop(void) { }

#define CPK	2390		// the tap's tx_counts_per_khz
static hal_baseband_t tap_24k(void)
{
	hal_baseband_t bb;

	memset(&bb, 0, sizeof bb);
	bb.tx_rate_hz = 24000;
	bb.tx_lo_hz = 2;
	bb.tx_hi_hz = 2800;
	bb.tx_counts_per_khz = CPK;
	bb.tx_hp_dhz = 136;
	bb.tx_hp_hold_dhz = 20;
	bb.tx_settle_ms = 220;
	bb.tx_start = t_start;
	bb.tx_write = t_write;
	bb.tx_stop = t_stop;
	return bb;
}

// Root raised cosine 0.5, no shaper, sps samples a symbol, eight symbols each side, taps summing to sps
static void ref_pulse(double *h, int sps)
{
	double sum = 0, f1 = 0.25, f2 = 0.75;

	for (int i = 0; i <= 16 * sps; i++) {
		double t = (double)(i - 8 * sps) / sps, v = 0;

		for (double f = 1.0 / 1920; f < f2; f += 1.0 / 960) {
			double hf = f < f1 ? 1 : 0.5 + 0.5 * cos(M_PI * (f - f1) / (f2 - f1));

			v += sqrt(hf) * cos(2 * M_PI * f * t);
		}
		h[i] = v;
		sum += v;
	}
	for (int i = 0; i <= 16 * sps; i++)
		h[i] *= sps / sum;
}

#define SYMS	2000
static uint8_t air[SYMS];
static int16_t wave[(SYMS + 64) * 5];
static uint32_t wave_n;

static uint8_t send(const air_profile_t *p, const hal_baseband_t *bb)
{
	static air_softmodem_tx_t m;

	wave_n = 0;
	if (!air_softmodem_tx_open(&m, p, bb))
		return 0xFF;
	for (uint32_t k = 0; k < SYMS; k++)
		wave_n += air_softmodem_tx_sym(&m, air[k], wave + wave_n);
	for (uint8_t k = 0; k < air_softmodem_tx_tail(&m); k++)
		wave_n += air_softmodem_tx_sym(&m, AIR_SOFTMODEM_TX_NONE, wave + wave_n);
	return m.lead;
}

int main(void)
{
	const air_profile_t *p = &m17_air_mode.profile;
	hal_baseband_t bb = tap_24k();
	static double h[16 * 5 + 1];
	uint32_t rng = 0x17171717u;
	double unit = p->dev_outer_hz / 3.0 * CPK / 1000, se = 0, ss = 0;
	uint8_t lead;

	CHECK(air_softmodem_tx_fit(p, &bb) == AIR_FIT_TX, "M17 fits a 24 kHz tap for transmit");
	// The samples against the pulse: without the path's corner to undo (its integrator would overshoot a long run)
	bb.tx_hp_dhz = bb.tx_hp_hold_dhz = 0;
	CHECK(air_softmodem_tx_fit(p, &bb) == AIR_FIT_TX, "and without the corner");

	// A run of +3 sits at the outer deviation: +2400 Hz at 2390 counts a kHz
	memset(air, 1, sizeof air);
	lead = send(p, &bb);
	CHECK(lead != 0xFF, "open");
	{
		double want = p->dev_outer_hz * CPK / 1000.0;

		CHECK(fabs(wave[500] - want) < want / 200, "a run of +3: %d counts, want %.0f", wave[500], want);
	}

	// Random symbols against the pulse
	for (uint32_t k = 0; k < SYMS; k++) {
		rng ^= rng << 13;
		rng ^= rng >> 17;
		rng ^= rng << 5;
		air[k] = (uint8_t)(rng & 3);
	}
	lead = send(p, &bb);
	CHECK(lead != 0xFF && wave_n == (SYMS + 16u * 10 / 5u - 1) * 5u, "open, %u samples", wave_n);
	ref_pulse(h, 5);
	for (uint32_t j = 0; j < wave_n; j++) {
		double want = 0;

		for (int k = 0; k < SYMS; k++) {
			int d = (int)j - lead * 5 - k * 5 + 8 * 5;

			if (d >= 0 && d <= 16 * 5)
				want += air_sym_level(air[k]) * unit * h[d];
		}
		se += (wave[j] - want) * (wave[j] - want);
		ss += want * want;
	}
	{
		double snr = 10 * log10(ss / se);

		printf("  M17, 5 a symbol: lead %u symbols, waveform SNR %.1f dB\n", lead, snr);
		CHECK(snr > 40, "waveform SNR %.1f dB", snr);
	}
	printf("m17TapTxTest: %d checks, %d failed\n", checks, failures);
	return failures != 0;
}
