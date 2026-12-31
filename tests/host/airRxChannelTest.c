// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Receive through a modeled radio: P25, NXDN 4800, NXDN 9600, YSF and (airRxChannelTestM17) M17 frames sent as FM, through noise, a frequency
// offset or Rayleigh fading, a receiver's channel filter, its discriminator and an audio path that loses the top of
// the band, then the soft modem (core/air/air_softmodem.c) and the framer. At each point it counts the frames lost
// (not delivered where sent, or 10 % of their symbols wrong) and checks them against a limit. The limits are the
// receiver's results with a small margin, so a change that costs range, offset or fade margin fails here.
//
// Each point sends calls of about 1.6 s with 0.4 s of no carrier between them, so every call starts from noise, as on
// the air: a receiver that settles slowly on an offset or a level loses each call's first frames. The frames carry each
// mode's frame sync and random symbols, and the framer runs without the modes' head hooks, so no unit's content is
// needed. Floating point contraction is off for this test (Makefile); a C library whose math functions round
// differently can still move a count by a frame or two, which the limits' margins cover.
//
// It is built twice: as airRxChannelTestM17 with CONFIG_M17, which adds M17 and runs every mode through the soft
// modem's gates as an M17 build has them.
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "air/air_framer.h"
#include "air/air_softmodem.h"
#include "air/air_syms.h"
#if CONFIG_M17
#include "m17/m17_rx.h"
#endif
#include "nxdn/nxdn.h"
#include "p25/p25.h"
#include "ysf/ysf.h"

static int failures, checks;
#define CHECK(c, ...) do { checks++; if (!(c)) { failures++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static uint64_t rng_state;
static uint32_t rng(void)
{
	// xorshift64*: enough for symbols, noise and fading phases
	rng_state ^= rng_state >> 12;
	rng_state ^= rng_state << 25;
	rng_state ^= rng_state >> 27;
	return (uint32_t)((rng_state * 0x2545F4914F6CDD1Dull) >> 32);
}
static double uniform(void) { return (rng() + 0.5) / 4294967296.0; }
static double gauss(void)
{
	double u = uniform(), v = uniform();

	return sqrt(-2 * log(u)) * cos(2 * M_PI * v);
}

// ── The channel, complex baseband at 24 kHz ──
#define FS		24000
#define TAP_RATE	8000
#define DECIM		(FS / TAP_RATE)
#define SPAN		8			// pulse: symbols each side
#define CALLS		10			// calls per point
#define CALL_MS		1600			// each call's frames, about
#define GAP_MS		400			// no carrier before each call
#define LEAD_SYMS	24			// symbols at the start of a call ahead of its first frame
#define SYMS_MAX	(4800 * CALLS * (CALL_MS + GAP_MS) / 1000 + 4800)
#define FRAMES_MAX	(SYMS_MAX / 192)
#define WAVE_MAX	(SYMS_MAX * 10)
#define COUNTS_PER_KHZ	4000
#define IF_HALF		20			// channel filter: 41 taps
#define IF_HZ		6000.0			// its edge: a 12.5 kHz channel
#define AUDIO_HZ	2800.0			// the audio path's edge: sixth-order Butterworth, -2.5 dB at 2.75 kHz, -5 dB at 3 kHz
#define FADE_PATHS	16

static uint8_t air[SYMS_MAX];
static bool carrier[SYMS_MAX];			// the carrier is on for this symbol
static uint32_t air_n, osr;
static double freq[WAVE_MAX];			// deviation, Hz
static float re[WAVE_MAX], im[WAVE_MAX];
static int16_t tap[WAVE_MAX / DECIM + 1];
static uint32_t wave_n, tap_n;

// The pulse for one symbol level at osr samples a symbol, DC gain 1: raised cosine times (pi f T) / sin(pi f T) for
// C4FM (TIA-102.BAAA-A 9.3); root raised cosine, times sin(pi f T) / (pi f T) for a profile that asks for the shaper
// (NXDN, TS 1-A 3.4)
static void make_pulse(double *h, int sps, const air_profile_t *p)
{
	double rate = (double)FS / sps, a = p->shape_param / 100.0, sum = 0;
	double f1 = rate * (1 - a) / 2, f2 = rate * (1 + a) / 2;

	for (int i = 0; i <= 2 * SPAN * sps; i++) {
		double t = (double)(i - SPAN * sps) / FS, v = 0;

		for (double f = 2.5; f < f2; f += 5) {
			double hf = f < f1 ? 1 : 0.5 + 0.5 * cos(M_PI * (f - f1) / (f2 - f1));

			double x = M_PI * f / rate;

			if (p->shape == AIR_SHAPE_C4FM)
				hf *= x / sin(x);
			else
				hf = sqrt(hf) * (p->shaper ? sin(x) / x : 1);
			v += hf * cos(2 * M_PI * f * t);
		}
		h[i] = v;
		sum += v;
	}
	for (int i = 0; i <= 2 * SPAN * sps; i++)
		h[i] *= sps / sum;
}

static void modulate(const air_profile_t *p)
{
	static double h[2 * SPAN * 10 + 1];

	make_pulse(h, (int)osr, p);
	wave_n = air_n * (uint32_t)osr;
	memset(freq, 0, wave_n * sizeof(double));
	for (uint32_t k = 0; k < air_n; k++) {
		long at = (long)(k * osr) - SPAN * (long)osr;
		double lv = air_sym_level(air[k]) * (p->dev_outer_hz / 3.0);

		for (int i = 0; i <= 2 * SPAN * (int)osr; i++)
			if (at + i >= 0 && at + i < (long)wave_n)
				freq[at + i] += lv * h[i];
	}
}

typedef struct {
	const char *name;
	double cn_db;			// carrier to noise in 12.5 kHz, the mean over a fade
	double off_hz;			// frequency offset
	double fade_hz;			// Rayleigh fading's Doppler frequency, 0 none
} point_t;

// One biquad section, direct form II transposed
typedef struct { double b0, b1, b2, a1, a2, z1, z2; } biquad_t;

static double biquad(biquad_t *q, double x)
{
	double y = q->b0 * x + q->z1;

	q->z1 = q->b1 * x - q->a1 * y + q->z2;
	q->z2 = q->b2 * x - q->a2 * y;
	return y;
}

// The audio path: a sixth-order Butterworth low-pass at AUDIO_HZ, by the bilinear transform with the edge prewarped
static void audio_path(biquad_t q[3])
{
	double k = tan(M_PI * AUDIO_HZ / FS);

	for (int s = 0; s < 3; s++) {
		double qf = 1 / (2 * sin(M_PI * (2 * s + 1) / 12)), n = 1 / (1 + k / qf + k * k);

		q[s] = (biquad_t){ k * k * n, 2 * k * k * n, k * k * n, 2 * (k * k - 1) * n, (1 - k / qf + k * k) * n, 0, 0 };
	}
}

// freq[] as FM through the point's channel to tap[]: phase, fading, offset, noise, the channel filter, the
// discriminator, the audio path and the tap's own rate and scale
static void channel(const point_t *pt)
{
	static double fir[2 * IF_HALF + 1];
	double ph = 0, sigma = sqrt(pow(10, -pt->cn_db / 10) * FS / 12500.0 / 2), sum = 0;
	double fw[FADE_PATHS], fp[FADE_PATHS];
	biquad_t q[3];

	for (int i = 0; i < FADE_PATHS; i++) {
		fw[i] = 2 * M_PI * pt->fade_hz * cos(2 * M_PI * uniform()) / FS;
		fp[i] = 2 * M_PI * uniform();
	}
	for (uint32_t n = 0; n < wave_n; n++) {
		double g_re = carrier[n / osr], g_im = 0;

		ph += 2 * M_PI * (freq[n] + pt->off_hz) / FS;
		if (ph > M_PI)
			ph -= 2 * M_PI;
		else if (ph < -M_PI)
			ph += 2 * M_PI;
		if (pt->fade_hz > 0) {
			// a sum of paths of random arrival angle and phase, mean power 1
			g_re = g_im = 0;
			for (int i = 0; i < FADE_PATHS; i++) {
				g_re += cos(fw[i] * n + fp[i]);
				g_im += sin(fw[i] * n + fp[i]);
			}
			g_re *= carrier[n / osr] / sqrt(FADE_PATHS);
			g_im *= carrier[n / osr] / sqrt(FADE_PATHS);
		}
		re[n] = (float)(g_re * cos(ph) - g_im * sin(ph) + sigma * gauss());
		im[n] = (float)(g_re * sin(ph) + g_im * cos(ph) + sigma * gauss());
	}
	for (int i = -IF_HALF; i <= IF_HALF; i++) {
		double x = 2 * IF_HZ / FS, w = 0.54 + 0.46 * cos(M_PI * i / IF_HALF);

		fir[i + IF_HALF] = (i ? sin(M_PI * x * i) / (M_PI * i) : x) * w;
		sum += fir[i + IF_HALF];
	}
	audio_path(q);
	tap_n = 0;
	double pr = 0, pi = 0;
	for (uint32_t n = 0; n < wave_n; n++) {
		double yr = 0, yi = 0;

		for (int i = -IF_HALF; i <= IF_HALF; i++) {
			long j = (long)n - i;

			if (j >= 0 && j < (long)wave_n) {
				yr += fir[i + IF_HALF] * re[j];
				yi += fir[i + IF_HALF] * im[j];
			}
		}
		yr /= sum;
		yi /= sum;
		double f = atan2(yi * pr - yr * pi, yr * pr + yi * pi) * FS / (2 * M_PI);

		pr = yr;
		pi = yi;
		for (int s = 0; s < 3; s++)
			f = biquad(&q[s], f);
		if (n % DECIM == 0) {
			double c = round(f * COUNTS_PER_KHZ / 1000);

			tap[tap_n++] = (int16_t)(c > 32767 ? 32767 : c < -32768 ? -32768 : c);
		}
	}
}

// ── Frames sent and found ──
typedef struct {
	const air_mode_t *mode;
	const char *name;
	double lost_pct[9];		// limit per point, in the order of POINTS
} case_t;

static const point_t POINTS[] = {
	{ "C/N 30 dB", 30, 0, 0 },
	{ "C/N 10 dB", 10, 0, 0 },
	{ "C/N 8 dB", 8, 0, 0 },
	{ "C/N 6 dB", 6, 0, 0 },
	{ "C/N 14 dB, +1500 Hz", 14, 1500, 0 },
	{ "C/N 14 dB, -1500 Hz", 14, -1500, 0 },
	{ "fade 3 Hz, mean 24 dB", 24, 0, 3 },
	{ "fade 42 Hz, mean 24 dB", 24, 0, 42 },
	{ "fade 42 Hz, mean 18 dB", 18, 0, 42 },
};
#define NPOINTS (sizeof POINTS / sizeof POINTS[0])

static uint32_t frame_len, frames_n, found_n;
static uint32_t frame_at[FRAMES_MAX];		// each frame's first symbol
static bool found[FRAMES_MAX];
static air_framer_t fr;
static uint8_t fr_hard[(YSF_FRAME_SYMS > P25_LDU_SYMS ? YSF_FRAME_SYMS : P25_LDU_SYMS) / 4 + 1];
static int8_t fr_soft[P25_LDU_SYMS > YSF_FRAME_SYMS ? P25_LDU_SYMS : YSF_FRAME_SYMS];

// A frame from the framer: the frame sent at that time, its symbols against those sent. A frame placed by counting from
// the last sync (AIR_FRAME_NO_SYNC) counts too: the modes' engines decode it, and a fade often takes only the sync
static void on_frame(const air_frame_t *f, void *ctx)
{
	(void)ctx;
	if ((f->flags & (AIR_FRAME_MORE | AIR_FRAME_HEAD)) || f->offset || f->nsyms != frame_len)
		return;
	// tap sample 0 is model sample 0; the audio path's delay is far under a frame
	double at = (double)f->t_us * 1e-6 * FS / osr;
	uint32_t k = 0;

	while (k < frames_n && fabs(at - frame_at[k]) > frame_len / 4.0)
		k++;
	if (k == frames_n || found[k])
		return;
	uint32_t errs = 0;

	for (uint32_t i = 0; i < frame_len; i++)
		errs += air_sym_get(f->hard, (uint16_t)i) != air[frame_at[k] + i];
	if (errs * 10 < frame_len) {
		found[k] = true;
		found_n++;
	}
}
static void on_lost(void *ctx) { (void)ctx; }
static void on_chunk(const air_chunk_t *c, void *ctx) { (void)ctx; air_framer_rx(&fr, c); }

// One point: frames sent through the channel and received. Returns the share lost, percent
static double run_point(const air_mode_t *mode, const point_t *pt, uint64_t seed)
{
	static air_mode_t m;
	static air_softmodem_t sm;
	static air_softmodem_adapt_t lent;
	const air_profile_t *p = &mode->profile;
	const air_sync_t *s = &p->sync[0];

	rng_state = seed;
	m = *mode;
	m.head = NULL;
	m.head_syms = 0;
	m.rx_prior = NULL;
	m.rx_frame = on_frame;
	m.rx_lost = on_lost;
	frame_len = mode->frame_syms;
	osr = FS / p->sym_rate;
	uint32_t per_call = (CALL_MS * p->sym_rate / 1000 + frame_len / 2) / frame_len, gap = GAP_MS * p->sym_rate / 1000;

	frames_n = air_n = 0;
	for (uint32_t c = 0; c < CALLS; c++) {
		for (uint32_t i = 0; i < gap; i++, air_n++) {
			air[air_n] = 0;
			carrier[air_n] = false;
		}
		if (air_n + LEAD_SYMS + per_call * frame_len + gap > SYMS_MAX) {	// this call and the gap after the last
			CHECK(0, "%s: %d calls don't fit in the symbol buffer", mode->name, CALLS);
			break;
		}
		for (uint32_t i = 0; i < LEAD_SYMS + per_call * frame_len; i++, air_n++) {
			air[air_n] = (uint8_t)(rng() & 3);
			carrier[air_n] = true;
		}
		for (uint32_t k = 0; k < per_call; k++) {
			uint32_t at = air_n - (per_call - k) * frame_len;

			frame_at[frames_n++] = at;
			for (uint32_t i = 0; i < s->nsyms; i++)
				air[at + i] = air_sym_get(s->syms, (uint16_t)i);
		}
	}
	for (uint32_t i = 0; i < gap; i++, air_n++) {
		air[air_n] = 0;
		carrier[air_n] = false;
	}
	modulate(p);
	channel(pt);

	memset(found, 0, sizeof found);
	found_n = 0;
	air_framer_init(&fr, &m, NULL, fr_hard, fr_soft, (uint16_t)frame_len);
	if (p->rx_opts)
		air_softmodem_lend(&lent);	// as the mode's engine does for its session
	CHECK(air_softmodem_rx_open(&sm, p, TAP_RATE, COUNTS_PER_KHZ, 0, on_chunk, NULL), "%s: open", mode->name);
	for (uint32_t i = 0; i + 32 <= tap_n; i += 32)
		air_softmodem_rx(&sm, tap + i, 32, (uint32_t)((uint64_t)i * 1000000 / TAP_RATE));
	if (p->rx_opts)
		air_softmodem_lend(NULL);
	return frames_n ? 100.0 * (frames_n - found_n) / frames_n : 100;
}

// Limits: frames lost, percent, per point: the receiver's own results with a margin of three frames or a fifth,
// whichever is more. A change that does better lowers them
static const case_t CASES[] = {
	{ &p25_air_mode, "P25", { 3.4, 3.4, 3.4, 5.6, 32.1, 40, 3.4, 3.4, 4.5 } },
	{ &nxdn_air_mode, "NXDN 4800", { 1.5, 8.5, 79.8, 100, 25.2, 25.8, 6.5, 2, 6.5 } },
	{ &nxdn_air_mode_9600, "NXDN 9600", { 1, 1.6, 13.5, 61.8, 10.8, 11.4, 2.8, 1.6, 5.4 } },
	{ &ysf_air_mode, "YSF", { 1.9, 1.9, 1.9, 1.9, 2.5, 5, 3.1, 1.9, 2.5 } },
#if CONFIG_M17
	{ &m17_air_mode, "M17", { 1, 4.3, 1.3, 3, 3.8, 3.5, 2.5, 1, 2.8 } },
#endif
};

int main(void)
{
	printf("Frames lost, %%, through the modeled radio (limit in brackets):\n");
	for (unsigned c = 0; c < sizeof CASES / sizeof CASES[0]; c++) {
		double lost[NPOINTS];

		printf("%-10s", CASES[c].name);
		for (unsigned i = 0; i < NPOINTS; i++) {
			lost[i] = run_point(CASES[c].mode, &POINTS[i], 0x5EED0000ull + 16 * c + i);
			printf(" | %s %.1f (%.1f)", POINTS[i].name, lost[i], CASES[c].lost_pct[i]);
			fflush(stdout);
		}
		printf("\n");
		// A limit of 80 % or more is a point shown for the record, not checked: the mode is past its range there, and
		// a check that high guards nothing
		for (unsigned i = 0; i < NPOINTS; i++)
			if (CASES[c].lost_pct[i] < 80)
				CHECK(lost[i] <= CASES[c].lost_pct[i], "%s, %s: %.1f %% of frames lost, limit %.1f",
				      CASES[c].name, POINTS[i].name, lost[i], CASES[c].lost_pct[i]);
	}
	printf("%d checks, %d failures\n", checks, failures);
	return failures != 0;
}
