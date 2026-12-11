// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
/*
 * Host tests for the D-STAR GMSK modem (core/dstar/dstar_gmsk.c, docs/spec/dstar-modem.md 2) on a simulated radio
 * link: the transmitter's bit stream (dstar_frame.c) through the modulator, an FM modulator at 48 kHz, white noise at
 * a given Eb/N0, a 12.5 kHz channel filter, an FM discriminator, the receiver's audio path (a 3.4 kHz low-pass and 8
 * kHz samples, as a radio's PCM path delivers them), the demodulator and the deframer. Voice frames carry known
 * pseudo-random bits, so the voice bits the deframer hands back give the bit error rate.
 *
 * The modulator is the soft modem's transmitter (core/air) on D-STAR's profile (dstar_air.h); its receiver on that
 * profile reads a whole transmission bit for bit, flat and through a receive high-pass it undoes.
 *
 * Impairments: carrier offset, the transmitter's bit clock off by some ppm, an inverted discriminator, a first-order
 * high-pass in the transmit path (as it is, and undone by the transmitter from the path's hal_baseband_t) or in the
 * receive path, the modulator run at 8 kHz as on the radio. The assertions are margins under what the sweep measured; --sweep prints the BER table
 * (docs/spec/dstar-modem.md 2.6).
 *
 *   make -C tests/host run-dstar          dstarModemTest --sweep    the full table (a minute)
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "dstar/dstar_gmsk.h"
#include "dstar/dstar_frame.h"
#include "dstar/dstar_engine.h"
#include "dstar/dstar_air.h"
#include "air/air_softmodem.h"

static int failures = 0;

#define CHECK(cond, ...) do { if (!(cond)) { failures++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

#define FS		48000.0	// the simulated air
#define DECIM		6	// to the receiver's 8 kHz
#define RX_RATE		8000u
#define DISC_SCALE	8000.0	// discriminator samples per 1200 Hz (a radio's RX path gives some such level)

// --- the transmit path the modulator is made for: a board's hal_baseband_t transmit half (its calls are never made) ---

static bool tx_start(void) { return true; }
static uint16_t tx_write(const int16_t *b, uint16_t n) { (void)b; return n; }
static void tx_stop(void) { }

// rate, the sample value for +1200 Hz, and a high-pass corner the transmitter undoes (0.1 Hz; 0 none)
static hal_baseband_t tx_path(uint32_t rate, int32_t amp_1200, uint16_t hp_dhz)
{
	hal_baseband_t bb;
	memset(&bb, 0, sizeof bb);
	bb.tx_rate_hz = rate;
	bb.tx_hi_hz = (uint16_t)(rate / 2u < 4000u ? rate / 2u : 4000u);
	bb.tx_counts_per_khz = (uint16_t)((amp_1200 * 5 + 3) / 6);
	bb.tx_hp_dhz = hp_dhz;
	bb.tx_hp_hold_dhz = hp_dhz ? 200u : 0u;	// the undo's leak at 20 Hz: a long run's growth bounded
	bb.tx_start = tx_start;
	bb.tx_write = tx_write;
	bb.tx_stop = tx_stop;
	return bb;
}

// --- a deterministic noise source (xorshift64*, Box-Muller) ---

static uint64_t rng_s = 1;

static double urand(void)
{
	rng_s ^= rng_s >> 12;
	rng_s ^= rng_s << 25;
	rng_s ^= rng_s >> 27;
	return ((double)((rng_s * 0x2545F4914F6CDD1DULL) >> 11) + 0.5) / 9007199254740992.0;
}

static double gauss(void)
{
	return sqrt(-2.0 * log(urand())) * cos(2.0 * M_PI * urand());
}

// --- FIR filters, windowed sinc ---

typedef struct {
	int n;
	double h[129];
	double xr[129], xi[129];
	int pos;
} fir_t;

static void fir_init(fir_t *f, int taps, double cutoff_hz, double fs)
{
	memset(f, 0, sizeof(*f));
	f->n = taps;
	double sum = 0;
	for (int i = 0; i < taps; i++) {
		double t = i - (taps - 1) / 2.0;
		double w = 0.42 - 0.5 * cos(2 * M_PI * i / (taps - 1)) + 0.08 * cos(4 * M_PI * i / (taps - 1));
		double x = 2 * cutoff_hz / fs;
		f->h[i] = (t == 0 ? x : sin(M_PI * x * t) / (M_PI * t)) * w;
		sum += f->h[i];
	}
	for (int i = 0; i < taps; i++) {
		f->h[i] /= sum;
	}
}

static void fir_c(fir_t *f, double *re, double *im)
{
	f->xr[f->pos] = *re;
	f->xi[f->pos] = *im;
	double ar = 0, ai = 0;
	for (int i = 0, p = f->pos; i < f->n; i++) {
		ar += f->h[i] * f->xr[p];
		ai += f->h[i] * f->xi[p];
		p = p ? p - 1 : f->n - 1;
	}
	f->pos = (f->pos + 1) % f->n;
	*re = ar;
	*im = ai;
}

// --- the link ---

typedef struct {
	double ebn0_db;		// 99 = no noise
	double offset_hz;
	int32_t ppm;		// the transmitter's bit clock error
	bool invert;
	double tx_hpf_hz;	// a first-order high-pass in the transmit audio path, 0 = none
	double rx_hpf_hz;	// and in the receive audio path
	bool tx_undo;		// the transmit path's hal_baseband_t gives the corner (tx_hp_dhz): the transmitter undoes it
	bool tx_8k;		// run the modulator at 8 kHz and interpolate, as the radio does
	uint32_t frames;	// voice frames to send
	uint32_t seed;
} link_t;

typedef struct {
	uint32_t headers, slow_headers, voices, bit_errors, bits, ends, losts, relocks;
	uint32_t next;		// the next voice frame expected
	int32_t ppm;
	bool counting;
} result_t;

static uint8_t voice_byte(uint32_t frame, uint32_t i, uint32_t seed)
{
	uint32_t x = (frame * 9u + i) * 2654435761u ^ seed * 0x9E3779B9u;
	x ^= x >> 15;
	x *= 0x85EBCA6Bu;
	x ^= x >> 13;
	return (uint8_t)x;
}

typedef struct {
	uint32_t sent, limit, seed;
} src_t;

static bool pull_voice(void *ctx, uint8_t v[DSTAR_VOICE_BYTES])
{
	src_t *s = ctx;
	if (s->sent >= s->limit) {
		return false;
	}
	for (uint32_t i = 0; i < DSTAR_VOICE_BYTES; i++) {
		v[i] = voice_byte(s->sent, i, s->seed);
	}
	s->sent++;
	return true;
}

typedef struct {
	dstar_rx_t rx;
	dstar_gmsk_demod_t dm;
	result_t res;
	uint32_t seed;
} rx_side_t;

static void on_header(void *ctx, const dstar_header_t *h, bool from_slow)
{
	rx_side_t *r = ctx;
	if (from_slow) {
		r->res.slow_headers++;
		return;
	}
	r->res.headers++;
	r->res.counting = true;
	r->res.next = 0;
}

static void on_voice(void *ctx, const uint8_t v[DSTAR_VOICE_BYTES], uint8_t frame)
{
	rx_side_t *r = ctx;
	r->res.voices++;
	if (!r->res.counting) {
		return;
	}
	for (uint32_t i = 0; i < DSTAR_VOICE_BYTES; i++) {
		r->res.bit_errors += (uint32_t)__builtin_popcount((unsigned)(v[i] ^ voice_byte(r->res.next, i, r->seed)));
	}
	r->res.bits += DSTAR_VOICE_BITS;
	r->res.next++;
}

static void on_end(void *ctx, dstar_end_t why)
{
	rx_side_t *r = ctx;
	r->res.ppm = dstar_gmsk_demod_ppm(&r->dm);
	if (why == DSTAR_END_PATTERN) {
		r->res.ends++;
	} else {
		r->res.losts++;
	}
	// After a lost lock, frames that come by late entry can't be lined up with what was sent: stop counting
	r->res.counting = false;
}

static void push_bit(void *ctx, int16_t soft, int16_t unit)
{
	rx_side_t *r = ctx;
	bool was = dstar_rx_locked(&r->rx);
	dstar_rx_bit(&r->rx, soft, unit);
	bool now = dstar_rx_locked(&r->rx);
	if (now != was) {
		dstar_gmsk_demod_lock(&r->dm, now);
		if (now && r->rx.state == DSTAR_RX_VOICE && !r->res.counting && r->res.voices) {
			r->res.relocks++;
		}
	}
}

static int tx_bit(void *ctx)
{
	return dstar_tx_bit(ctx);
}

static result_t run_link(const link_t *L)
{
	rng_s = 0x1234567ull + L->seed * 7919ull;
	dstar_header_t h;
	dstar_header_set(&h, 0, "DIRECT", "DIRECT", "CQCQCQ", "N0CALL", "TEST");
	src_t src = { 0, L->frames, L->seed };
	static dstar_tx_t tx;
	dstar_tx_init(&tx, &h, "Modem test", 240, pull_voice, &src);

	// The modulator's full deviation, with headroom for the high-pass undo's low-frequency gain (a radio's flat path
	// has far more: for APRS 2750 counts gave 3.1 kHz, and it reached 5.1 kHz)
	const int16_t amp = 4000;
	static dstar_gmsk_mod_t mod;
	uint32_t mrate = L->tx_8k ? 8000u : (uint32_t)FS;
	hal_baseband_t bb = tx_path(mrate, amp, L->tx_undo ? (uint16_t)lrint(L->tx_hpf_hz * 10) : 0);
	CHECK(dstar_gmsk_mod_open(&mod, &bb, tx_bit, &tx), "modulator at %u Hz", (unsigned)mrate);

	static rx_side_t r;
	memset(&r, 0, sizeof(r));
	r.seed = L->seed;
	dstar_rx_cb_t cb = { on_header, on_voice, NULL, on_end, &r };
	dstar_rx_init(&r.rx, &cb);
	dstar_gmsk_demod_init(&r.dm, RX_RATE, push_bit, &r);
	r.dm.invert = false;

	// The transmitter's audio at 48 kHz, whole: straight from the modulator, or from it at 8 kHz held for six
	// samples and smoothed (the radio's PCM through its DAC's interpolation)
	size_t cap = (size_t)(L->frames + 40u) * DSTAR_FRAME_BITS * (size_t)(FS / DSTAR_BAUD) + 4096u, ntx = 0;
	double *txa = malloc(cap * sizeof(double));
	static fir_t chan, audio, interp;
	fir_init(&chan, 65, 6000, FS);
	fir_init(&audio, 97, 3400, FS);
	fir_init(&interp, 97, 3600, FS);
	for (;;) {
		int16_t m[64];
		size_t got = dstar_gmsk_mod(&mod, m, 64);
		for (size_t i = 0; i < got; i++) {
			if (L->tx_8k) {
				for (int j = 0; j < DECIM && ntx < cap; j++) {
					double re = m[i], im = 0;
					fir_c(&interp, &re, &im);
					txa[ntx++] = re / amp;
				}
			} else if (ntx < cap) {
				txa[ntx++] = (double)m[i] / amp;
			}
		}
		if (got < 64) {
			break;
		}
	}
	// The transmitter's bit clock off by ppm: its audio read at 1 + ppm x 1e-6 of a sample a sample (linear
	// interpolation at 48 kHz, ten samples a bit, is far finer than the clock loop needs)
	if (L->ppm != 0) {
		double step = 1.0 + L->ppm * 1e-6;
		size_t nout = (size_t)((double)(ntx - 1) / step);
		double *res = malloc((nout + 1) * sizeof(double));
		for (size_t k = 0; k < nout; k++) {
			double at = k * step;
			size_t i0 = (size_t)at;
			double fr = at - (double)i0;
			res[k] = txa[i0] + (i0 + 1 < ntx ? (txa[i0 + 1] - txa[i0]) * fr : 0);
		}
		free(txa);
		txa = res;
		ntx = nout;
	}

	// Noise: signal power 1, Eb = 1 / 4800 s; complex noise variance per sample N0 x fs
	double sigma = L->ebn0_db >= 99 ? 0 : sqrt(FS / (DSTAR_BAUD * pow(10, L->ebn0_db / 10)) / 2);
	double phase = 0, pre = 1, pim = 0, hp_tx_x = 0, hp_tx_y = 0, hp_rx_x = 0, hp_rx_y = 0;
	double a_tx = L->tx_hpf_hz > 0 ? 1 / (1 + 2 * M_PI * L->tx_hpf_hz / FS) : 1;
	double a_rx = L->rx_hpf_hz > 0 ? 1 / (1 + 2 * M_PI * L->rx_hpf_hz / FS) : 1;
	int16_t out8[64];
	size_t n8 = 0;
	// Noise before the carrier (100 ms) and after it (200 ms), as a receiver hears
	size_t lead = (size_t)(FS / 10), total = lead + ntx + (size_t)(FS / 5);
	for (size_t k = 0; k < total; k++) {
		bool on = k >= lead && k < lead + ntx;
		double f = on ? txa[k - lead] : 0;
		if (L->tx_hpf_hz > 0) {
			hp_tx_y = a_tx * (hp_tx_y + f - hp_tx_x);
			hp_tx_x = f;
			f = hp_tx_y;
		}
		phase += 2 * M_PI * (DSTAR_DEV_HZ * f + L->offset_hz) / FS;
		double carrier = on ? 1 : 0;
		double re = carrier * cos(phase) + sigma * gauss(), im = carrier * sin(phase) + sigma * gauss();
		if (!on && sigma == 0) {
			re = 1e-9 * gauss();	// a receiver with no signal and no noise still hears something
			im = 1e-9 * gauss();
		}
		fir_c(&chan, &re, &im);
		double dre = re * pre + im * pim, dim = im * pre - re * pim;
		pre = re;
		pim = im;
		double disc = atan2(dim, dre) * FS / (2 * M_PI) / DSTAR_DEV_HZ;	// 1.0 = 1200 Hz
		if (L->invert) {
			disc = -disc;
		}
		if (L->rx_hpf_hz > 0) {
			hp_rx_y = a_rx * (hp_rx_y + disc - hp_rx_x);
			hp_rx_x = disc;
			disc = hp_rx_y;
		}
		double ar = disc, ai = 0;
		fir_c(&audio, &ar, &ai);
		if (k % DECIM == 0) {
			double v = ar * DISC_SCALE;
			out8[n8++] = (int16_t)(v > 32767 ? 32767 : v < -32768 ? -32768 : v);
			if (n8 == sizeof(out8) / sizeof(out8[0])) {
				dstar_gmsk_demod(&r.dm, out8, n8);
				n8 = 0;
			}
		}
	}
	free(txa);
	dstar_gmsk_demod(&r.dm, out8, n8);
	return r.res;
}

static double ber(const result_t *r)
{
	return r->bits ? (double)r->bit_errors / r->bits : 1.0;
}

static uint8_t iso_bits[32];
static uint32_t iso_n, iso_i;

static int iso_pull(void *ctx)
{
	return iso_i < iso_n ? (int)iso_bits[iso_i++] : -1;
}

// The modulator's output against the definition, libm's erf: every sample of a pattern equals the sum of the
// Gaussian-filtered rectangles of its bits, at 48 kHz (ten samples a bit) and at 8 kHz (the radio's: the soft modem's
// transmitter takes every third sample of five a bit). Output sample i is at i x 4800 / rate bits, less the
// transmitter's lead, from bit 0's middle
static void test_mod_shape(void)
{
	static const uint8_t pat[] = { 0, 0, 0, 1, 0, 0, 1, 1, 0, 1, 1, 1, 1, 0, 0, 0, 1, 0, 1, 0, 1, 1, 0, 0 };
	static const uint32_t rates[] = { 48000, 8000 };
	double sigma = sqrt(log(2.0)) / (2 * M_PI * 0.5);
	for (size_t r = 0; r < sizeof rates / sizeof rates[0]; r++) {
		uint32_t rate = rates[r];
		iso_n = sizeof(pat);
		iso_i = 0;
		memcpy(iso_bits, pat, sizeof(pat));
		static dstar_gmsk_mod_t m;
		hal_baseband_t bb = tx_path(rate, 30000, 0);
		CHECK(dstar_gmsk_mod_open(&m, &bb, iso_pull, NULL), "open at %u Hz", (unsigned)rate);
		int16_t out[1200];
		size_t n = dstar_gmsk_mod(&m, out, 1200);
		CHECK(n > (24u + m.tx.lead) * rate / DSTAR_BAUD && n < 1200, "%u Hz: length %zu", (unsigned)rate, n);
		double worst = 0;
		for (size_t i = 0; i < n; i++) {
			double t = (double)i * DSTAR_BAUD / rate - m.tx.lead, want = 0;
			for (int b = 0; b < (int)sizeof(pat); b++) {
				double tau = t - b;
				double g = 0.5 * (erf((tau + 0.5) / (sqrt(2) * sigma)) - erf((tau - 0.5) / (sqrt(2) * sigma)));
				want += (pat[b] ? 1 : -1) * g;
			}
			double d = fabs(out[i] / 30000.0 - want);
			worst = d > worst ? d : worst;
		}
		// Exact instants, Q14 taps and the scale's rounding to counts a kHz: within 0.1 % of full deviation
		CHECK(worst < 0.001, "%u Hz: modulator differs from the Gaussian pulse by %.4f", (unsigned)rate, worst);
		CHECK(m.bits == sizeof(pat), "bits %u", m.bits);
		CHECK(dstar_gmsk_mod(&m, out, 1200) == 0, "%u Hz: more after the end", (unsigned)rate);
	}
	// A path the transmitter can't make: no scale, or a rate it has no whole fraction of 5 or 10 samples a bit for
	hal_baseband_t bb = tx_path(8000, 0, 0);
	static dstar_gmsk_mod_t m;
	CHECK(!dstar_gmsk_mod_open(&m, &bb, iso_pull, NULL), "a path with no scale taken");
	bb = tx_path(11025, 30000, 0);
	CHECK(!dstar_gmsk_mod_open(&m, &bb, iso_pull, NULL), "11.025 kHz taken");
}

static void test_link(void)
{
	// Clean: everything through
	link_t L = { .ebn0_db = 99, .frames = 200, .seed = 1 };
	result_t r = run_link(&L);
	CHECK(r.headers == 1 && r.voices == 200 && r.bit_errors == 0 && r.ends == 1, "clean: h %u v %u e %u ends %u",
	      r.headers, r.voices, r.bit_errors, r.ends);

	// The margins below are under what --sweep measured (docs/spec/dstar-modem.md 2.6)
	struct {
		const char *name;
		link_t L;
		double max_ber;
	} cases[] = {
		{ "Eb/N0 14 dB", { .ebn0_db = 14, .frames = 300, .seed = 2 }, 2e-3 },
		{ "offset +700 Hz", { .ebn0_db = 14, .offset_hz = 700, .frames = 300, .seed = 3 }, 3e-3 },
		{ "offset -700 Hz", { .ebn0_db = 14, .offset_hz = -700, .frames = 300, .seed = 4 }, 3e-3 },
		{ "clock +300 ppm", { .ebn0_db = 14, .ppm = 300, .frames = 300, .seed = 5 }, 2e-3 },
		{ "clock -300 ppm", { .ebn0_db = 14, .ppm = -300, .frames = 300, .seed = 6 }, 2e-3 },
		{ "inverted", { .ebn0_db = 14, .invert = true, .frames = 300, .seed = 7 }, 2e-3 },
		{ "8 kHz modulator", { .ebn0_db = 14, .tx_8k = true, .frames = 300, .seed = 8 }, 3e-3 },
		{ "TX 290 Hz high-pass, undone", { .ebn0_db = 14, .tx_hpf_hz = 290, .tx_undo = true, .frames = 300, .seed = 9 }, 3e-3 },
	};
	for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
		r = run_link(&cases[i].L);
		CHECK(r.headers == 1 && r.ends == 1 && r.losts == 0 && r.voices == cases[i].L.frames && ber(&r) <= cases[i].max_ber,
		      "%s: headers %u ends %u losts %u voices %u BER %.2e", cases[i].name, r.headers, r.ends, r.losts, r.voices,
		      ber(&r));
	}
	// The clock loop reads the transmitter's error
	link_t P = { .ebn0_db = 20, .ppm = 400, .frames = 300, .seed = 11 };
	r = run_link(&P);
	CHECK(r.ppm > 300 && r.ppm < 500, "clock read %d ppm for 400", r.ppm);
}

// The engine end to end at 8 kHz, as a board would run it: both paths inverted (they cancel), a first-order high-pass
// of 290 Hz in the transmit path that its hal_baseband_t describes (the transmitter undoes it), no voice source (the
// silence frame until stopped)
typedef struct {
	int headers, voices, ends;
} eng_log_t;

static void eng_header(void *ctx, const dstar_header_t *h, bool from_slow)
{
	eng_log_t *l = ctx;
	l->headers += !from_slow && memcmp(h->my, "N0CALL  ", 8) == 0;
}

static void eng_voice(void *ctx, const uint8_t v[DSTAR_VOICE_BYTES], uint8_t frame)
{
	eng_log_t *l = ctx;
	l->voices += memcmp(v, dstar_voice_silence, DSTAR_VOICE_BYTES) == 0;
}

static void eng_end(void *ctx, dstar_end_t why)
{
	eng_log_t *l = ctx;
	l->ends += why == DSTAR_END_PATTERN;
}

static void test_engine(void)
{
	static dstar_engine_t tx, rx;
	static hal_baseband_t bb;
	bb = tx_path(8000, 1100, 2900);
	dstar_path_t path = { .rate = 8000, .tx_invert = true, .rx_invert = true, .tx = &bb };
	dstar_header_t h;
	dstar_header_set(&h, 0, "DIRECT", "DIRECT", "CQCQCQ", "N0CALL", "");
	eng_log_t l = { 0 };
	dstar_rx_cb_t cb = { eng_header, eng_voice, NULL, eng_end, &l };
	CHECK(dstar_engine_tx_start(&tx, &path, &h, NULL, 480, NULL, NULL), "tx start");
	CHECK(dstar_engine_rx_start(&rx, &path, &cb), "rx start");
	int16_t pcm[256];
	uint32_t blocks = 0;
	bool more = true;
	double a1 = 1 / (1 + 2 * M_PI * 290 / 8000.0);
	double x1 = 0, y1 = 0;
	while (more && blocks < 1000) {
		more = dstar_engine_tx(&tx, pcm, 256);
		for (int i = 0; i < 256; i++) {
			y1 = a1 * (y1 + pcm[i] - x1);
			x1 = pcm[i];
			pcm[i] = (int16_t)lrint(y1 * 4);	// and some gain on the way in
		}
		// 32 ms a block (the radio's RX RAM halves): stop after about two seconds
		if (++blocks == 60) {
			dstar_engine_tx_stop(&tx);
		}
		dstar_engine_rx(&rx, pcm, 256);
	}
	CHECK(!more && blocks < 100, "transmission ended after %u blocks", blocks);
	// 60 blocks of 256 samples are 1.92 s: about 96 frames less the preamble and header (0.24 s)
	CHECK(l.headers == 1 && l.voices >= 80 && l.voices <= 100 && l.ends == 1, "engine: headers %d voices %d ends %d",
	      l.headers, l.voices, l.ends);
	printf("# dstar engine state %zu bytes (rx %zu + %zu, tx %zu + %zu, shared)\n", sizeof(dstar_engine_t),
	       sizeof(dstar_gmsk_demod_t), sizeof(dstar_rx_t), sizeof(dstar_gmsk_mod_t), sizeof(dstar_tx_t));
}

static void sweep(void)
{
	static const double snr[] = { 6, 8, 9, 10, 11, 12, 13, 14, 16, 18 };
	struct {
		const char *name;
		link_t L;
	} rows[] = {
		{ "clean path", { .ebn0_db = 0 } },
		{ "+700 Hz offset", { .offset_hz = 700 } },
		{ "+500 ppm clock", { .ppm = 500 } },
		{ "8 kHz modulator", { .tx_8k = true } },
		{ "TX HPF 290 Hz", { .tx_hpf_hz = 290 } },
		{ "TX HPF 290 Hz, undone by the transmitter", { .tx_hpf_hz = 290, .tx_undo = true } },
		{ "RX HPF 300 Hz", { .rx_hpf_hz = 300 } },
	};
	printf("| Path | ");
	for (size_t j = 0; j < sizeof(snr) / sizeof(snr[0]); j++) {
		printf("%.0f dB | ", snr[j]);
	}
	printf("\n");
	for (size_t i = 0; i < sizeof(rows) / sizeof(rows[0]); i++) {
		printf("| %s | ", rows[i].name);
		for (size_t j = 0; j < sizeof(snr) / sizeof(snr[0]); j++) {
			result_t tot = { 0 };
			uint32_t hdr = 0, runs = 4;
			for (uint32_t s = 0; s < runs; s++) {
				link_t L = rows[i].L;
				L.ebn0_db = snr[j];
				L.frames = 500;
				L.seed = 100 + s;
				result_t r = run_link(&L);
				tot.bits += r.bits;
				tot.bit_errors += r.bit_errors;
				hdr += r.headers;
			}
			if (tot.bits) {
				printf("%.1e (%u/%u) | ", ber(&tot), hdr, runs);
			} else {
				printf("- (%u/%u) | ", hdr, runs);
			}
			fflush(stdout);
		}
		printf("\n");
	}
}

// A demodulator whose init refused the rate is fed: nothing comes out, and nothing divides by its boxcar of 0 samples
static unsigned guard_bits;
static void guard_push(void *ctx, int16_t soft, int16_t unit)
{
	(void)ctx;
	(void)soft;
	(void)unit;
	guard_bits++;
}

static void test_demod_guard(void)
{
	dstar_gmsk_demod_t d;
	CHECK(!dstar_gmsk_demod_init(&d, DSTAR_RATE_MIN / 2u, guard_push, NULL), "4 kHz accepted");
	d.push = guard_push;
	int16_t s[256];
	for (int i = 0; i < 256; i++) {
		s[i] = (int16_t)((i * 7919) % 6001 - 3000);
	}
	guard_bits = 0;
	dstar_gmsk_demod(&d, s, 256);
	CHECK(guard_bits == 0, "%u bits from a demodulator never started", guard_bits);
}

// --- D-STAR on the soft modem (dstar_air.h): its receiver on D-STAR's profile reads a whole transmission bit for bit,
// --- finding the frame sync once and the resync pattern every superframe

#define SM_BITS_MAX	8000u
static uint8_t sm_sent[SM_BITS_MAX];
static uint32_t sm_nsent;
static dstar_tx_t sm_tx;
static uint8_t sm_got[SM_BITS_MAX + 512];
static uint32_t sm_ngot;
static int32_t sm_frame_at = -1;
static uint32_t sm_resyncs[8], sm_nresync;

static int sm_pull(void *ctx)
{
	(void)ctx;
	int b = dstar_tx_bit(&sm_tx);
	if (b >= 0 && sm_nsent < SM_BITS_MAX) {
		sm_sent[sm_nsent++] = (uint8_t)b;
	}
	return b;
}

static void sm_out(const air_chunk_t *c, void *ctx)
{
	(void)ctx;
	if (c->sync_at >= 0) {
		uint32_t at = sm_ngot + (uint32_t)c->sync_at;
		if (c->sync_id == DSTAR_AIR_SYNC_FRAME && sm_frame_at < 0) {
			sm_frame_at = (int32_t)at;
		} else if (c->sync_id == DSTAR_AIR_SYNC_RESYNC && sm_nresync < 8u) {
			sm_resyncs[sm_nresync++] = at;
		}
	}
	for (uint16_t i = 0; i < c->nsyms && sm_ngot < sizeof sm_got; i++) {
		uint8_t d = (uint8_t)((c->hard[i >> 2] >> (6 - 2 * (i & 3))) & 3);
		sm_got[sm_ngot++] = d == 1 ? 1 : 0;	// 01 is +, a 1; 11 is -, a 0 (dstar_air.h)
	}
}

// A tap's functions are never called here: the fit only looks for them
static bool tap_start(void) { return true; }
static uint16_t tap_read(int16_t *buf, uint16_t max) { (void)buf; (void)max; return 0; }

// A whole transmission at 8 kHz, as the radio sends it, into the soft modem's receiver; hp_hz a first-order high-pass
// in the receive path, which the receiver undoes as the tap describes it (rx_hp_hz, main's air_softmodem_rx_path): the
// way D-STAR's receive gets a path's low end back once it runs on the soft modem
static void softmodem_run(uint16_t hp_hz)
{
	hal_baseband_t tap = tx_path(8000, 2400, 0);
	tap.rx_rate_hz = 8000;
	tap.rx_channels = 1;
	tap.rx_hi_hz = 3400;
	tap.rx_counts_per_khz = 2000;
	tap.rx_hp_hz = hp_hz;
	tap.rx_start = tap_start;
	tap.rx_read = tap_read;
	CHECK(air_softmodem_rx_fit(&dstar_air_profile, &tap) == (AIR_FIT_RX | AIR_FIT_SOFT), "rx fit");
	static dstar_gmsk_mod_t mod;
	sm_nsent = sm_ngot = sm_nresync = 0;
	sm_frame_at = -1;
	dstar_header_t h;
	dstar_header_set(&h, 0, "DIRECT", "DIRECT", "CQCQCQ", "N0CALL", "TEST");
	src_t src = { 0, 50, 3 };
	dstar_tx_init(&sm_tx, &h, "Soft modem", 240, pull_voice, &src);
	CHECK(dstar_gmsk_mod_open(&mod, &tap, sm_pull, NULL), "mod open");
	static air_softmodem_t rx;
	CHECK(air_softmodem_rx_open(&rx, &dstar_air_profile, 8000, 2000, 0, sm_out, NULL), "rx open");
	CHECK(air_softmodem_rx_path(&rx, &tap), "rx path");
	int16_t blk[160];
	uint32_t t_us = 0x1000u;
	size_t n;
	double a = 1 / (1 + 2 * M_PI * hp_hz / 8000.0), x0 = 0, y = 0;
	while ((n = dstar_gmsk_mod(&mod, blk, 160)) > 0) {
		for (size_t i = 0; hp_hz && i < n; i++) {
			y = a * (y + blk[i] - x0);
			x0 = blk[i];
			blk[i] = (int16_t)lrint(y);
		}
		air_softmodem_rx(&rx, blk, (uint16_t)n, t_us);
		t_us += (uint32_t)n * 125u;
	}
	memset(blk, 0, sizeof blk);
	for (int i = 0; i < 4; i++) {	// the delay line out
		air_softmodem_rx(&rx, blk, 160, t_us);
		t_us += 160u * 125u;
	}
	const uint32_t pre = 240u, hdr = pre + DSTAR_FRAME_SYNC_BITS, frames = hdr + 660u;
	CHECK(sm_frame_at >= 0, "%u Hz: no frame sync found", hp_hz);
	int32_t lag = sm_frame_at - (int32_t)pre;	// received symbol index minus sent bit index
	uint32_t errs = 0, cmp = 0;
	for (uint32_t i = pre; i < sm_nsent; i++) {
		int32_t j = (int32_t)i + lag;
		if (j >= 0 && (uint32_t)j < sm_ngot) {
			errs += sm_got[j] != sm_sent[i];
			cmp++;
		}
	}
	printf("# soft modem on D-STAR's profile, receive high-pass %u Hz undone: %u bits from the frame sync on, %u errors,"
	       " %u resync patterns\n", hp_hz, (unsigned)cmp, (unsigned)errs, (unsigned)sm_nresync);
	CHECK(cmp + 8u >= sm_nsent - pre && errs == 0, "%u Hz: %u errors in %u bits", hp_hz, (unsigned)errs, (unsigned)cmp);
	// Frames 0, 21 and 42 carry the resync pattern, after their 72 voice bits
	CHECK(sm_nresync == 3, "%u Hz: %u resync patterns", hp_hz, (unsigned)sm_nresync);
	for (uint32_t k = 0; k < sm_nresync && k < 3u; k++) {
		uint32_t want = frames + k * DSTAR_SUPERFRAME * DSTAR_FRAME_BITS + DSTAR_VOICE_BITS;
		CHECK(sm_resyncs[k] == want + (uint32_t)lag, "resync %u at %u, sent at %u", (unsigned)k,
		      (unsigned)sm_resyncs[k], (unsigned)(want + (uint32_t)lag));
	}
}

static void test_softmodem(void)
{
	softmodem_run(0);
	softmodem_run(150);	// the highest corner the undo takes at 8 kHz is about 160 Hz
}

int main(int argc, char **argv)
{
	if (argc > 1 && strcmp(argv[1], "--sweep") == 0) {
		sweep();
		return 0;
	}
	test_mod_shape();
	test_link();
	test_engine();
	test_demod_guard();
	test_softmodem();
	printf("%s dstarModemTest: %d failure(s)\n", failures ? "FAIL" : "ok", failures);
	return failures ? 1 : 0;
}
