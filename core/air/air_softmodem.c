// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The soft modem's receiver (air_softmodem.h, docs/spec/air-interface.md 6).
//
// Input samples (a slope tap's integrated first) -> minus the tap's offset -> polyphase interpolator to five samples
// per symbol -> the receive filter -> the line (a ring of the last 28 symbols of filtered samples). On every filtered
// sample the newest symbol spaced samples in the line are fitted to each sync pattern (sample = offset + level x
// pattern); where the fit's error passes through a minimum, that sample is a symbol center, and the fit's level and
// offset are the signal's.
// Symbols leave from the far end of the line, so a sync is sampled on the timing it gave; a slope tap's are sliced
// from the sums before and after them there (TWO_K, below).
//
// The cost is per filtered sample (24,000 a second at 4800 symbols), so that path is kept short (../dsp/fxp.h has
// the rules and the kernels): the fit runs where the step and sign gates allow a pattern or a candidate needs it, the
// input history is laid out twice so the interpolator reads one run, and nothing in it divides or needs 64 bits.
#include "air_softmodem.h"
#include "air_rx_work.h"

#include <string.h>

#include "../dsp/fxp.h"
#include "air_syms.h"
#if CONFIG_AIR_RX_ADAPT
#include "../radio/tones.h"
#endif

// The per-sample path: the linker may place hot code where the processor runs it fastest (a GD32F30x runs only its
// first 256 KB of flash without wait states)
#define SM_HOT	__attribute__((hot, noinline))

#define SPS		AIR_SOFTMODEM_SPS
#define LINE		AIR_SOFTMODEM_LINE
#define TAPS		AIR_SOFTMODEM_TAPS
#define EQ_MAX		AIR_SOFTMODEM_EQ_MAX
_Static_assert((EQ_MAX & (EQ_MAX - 1)) == 0, "the equalizer's ring is a power of two");
#define PHASES		12			// interpolator phases per input sample
#define LINE_LVL	16			// line units per symbol level at nominal: +3 is 48, headroom to 127
#define EMIT_AT		(LINE - 2 * SPS)	// a symbol leaves when its center is this far back
#define Q_NONE		0xFFFFu
// A fit's error: 256 x the mean square distance of the samples from the fitted line, in symbol levels. 92 is 0.6
// of a level RMS, where slicing already fails often: a sync worse than that gives no timing worth taking
#define Q_MAX		92
// ... but a CTCSS tone under the sync is part of that distance: 650 Hz of a tone near 250 Hz takes a sync to 99-130,
// and the tones near a multiple of the frame rate come to every sync at the same place, so a call stayed unlocked for
// seconds. A profile that asks for the tone notch takes a sync up to here (no false one in a minute of noise)
#define Q_MAX_TONE	160
// Q_MAX is the error at the peak, between the samples (peak). At the nearest sample, up to a tenth of a symbol from it, a
// clean sync of ten symbols already has 30 to 90, so where a sync can come a candidate is taken at this much more, and its
// peak decides. Noise then gives about twice the false syncs, 1 to 2 a minute at 8 kHz, and no call in 80
// minutes of it
#define Q_OFF_PEAK	48
#define LVL_NOM		(LINE_LVL * 256)
#define LVL_MAX		(LVL_NOM * 3 / 2)
#define LVL_MIN_KNOWN	(LVL_NOM * 7 / 12)	// as the framer's limits
#define LVL_MIN_TRACKED	(LVL_NOM / 4)		// the tracked level sits low after noise: the fit corrects it
#define OFF_MAX		(LINE_LVL * 3 / 2 * 256)	// half the outer level
#define TRACK_SHIFT_MIN	4
#define TRACK_SHIFT_MAX	10
// The fast magnitude average (a step in the level) spans this many symbols once a sync has been taken, as 16 samples
// are at 8 kHz for 4800 symbols/s. Before that, and at the tracking's start, a slower profile's window is half as
// long (cold_shift)
#define TRACK_SYMS	10

// The shift of a window of TRACK_SYMS symbols at rate_hz: 2^k samples nearest by ratio, TRACK_SHIFT_MIN at least. In
// samples the window would be 1.6 symbols at 48 kHz, short enough for two inner symbols to look like a step in the
// level, and the lock dropped each time
static uint8_t track_shift_for(const air_profile_t *p, uint32_t rate_hz)
{
	uint8_t k = TRACK_SHIFT_MIN;

	// 2^(k+1) x sym_rate <= rate x TRACK_SYMS x sqrt 2 (1.41), the next k being nearer
	while (k < TRACK_SHIFT_MAX && ((uint64_t)p->sym_rate << (k + 1)) * 100u <= (uint64_t)rate_hz * TRACK_SYMS * 141u)
		k++;
	return k;
}
#define HOLE_US		2000			// input time off by more: samples were lost
#define GAIN_MAX	(1u << 20)		// 16 line units per summed count

// A slope tap: the leak's range (the sum stays in 32 bits: 2^16 x 2^LEAK_MAX), the offset average ahead of the
// integrator (2^10 samples: an offset left in is multiplied by up to 2^leak; from an open its window starts at 2^4
// and doubles every 256 samples, so a signal from the first sample is not lost to a 1 s settling), the baseline's
// time constant (2^BASE_SHIFT symbols: fast against the leak's, about 30 symbols at 4800 a second and 20 Hz, and
// against the slow wander noise leaves after the integrator; 4 slices better than 8 in tests/host/airTapTest.c) and
// its limit (a level and a half). A symbol past the outer level by half a level or more moves the baseline by half
// its distance (BASE_OVER_SHIFT): nothing is sent there, so the distance is the baseline's, where an inner symbol's
// may be a wrong decision. A baseline a whole level off slices every inner symbol one level wrong with no distance to
// pull it back; only the outer symbols' overshoot does, and at a quarter of it the inner ones held it there for
// dozens of symbols on a slope tap's recordings
#define LEAK_MIN	3
#define LEAK_MAX	14
#define SLOPE_DC_SHIFT	10
#define SLOPE_DC_SHIFT_MIN 4
#define BASE_SHIFT	2
#define BASE_OVER_SHIFT	1
#define BASE_OVER	(AIR_SOFT_OUTER * 7 / 6)
#define BASE_MAX	((AIR_SOFT_OUTER / 2) * 16)
// A slope tap's symbols are sliced mostly (TWO_MIX sixteenths) from both halves of the integral: the sum up to the
// symbol (its leak's corner moved up to a 64th of the symbol rate) and, less, the sum from it to TWO_K symbols ahead
// (the line holds them), averaged. The noise the integrator lifts below that corner comes from two independent halves
// and the corner takes it, while the signal's low end, which a one-sided corner that high would take with it, adds
// up. The rest is the line's one-sided sum, as the sync fit sees it: it keeps more of the signal's low end, and its
// share holds a symbol whose look-ahead runs past the signal's end. On a slope tap's captures (most of the noise left
// under 200 Hz) the mix halves the symbol errors; with the noise flat in deviation (tests/host/airTapTest.c) it
// changes little either way, where the halves alone lose a little. two_q: the corner's decay a symbol, q^j
// (q = e^(-2 pi / 64)) x 2^14
#define TWO_K		26
static const int16_t two_q[TWO_K] = {
	16384, 14852, 13463, 12204, 11063, 10029, 9091, 8241, 7470, 6772, 6138, 5564, 5044,
	4572, 4145, 3757, 3406, 3087, 2799, 2537, 2300, 2085, 1890, 1713, 1553, 1408,
};
_Static_assert(TWO_K * SPS <= EMIT_AT, "the symbols ahead are in the line when one leaves");
#define TWO_Q		14852
#define TWO_MIX		12
// The gate (filtered, below): the steps of four levels or more between a pattern's neighboring symbols, as bits.
// Require all but one of the pattern's large steps in the newest 17 symbols. Short all-outer patterns
// with few steps use an exact sign history instead.
// (Under Q_MAX_TONE, or between the samples, a fit with two missing steps could pass; the gate is the stricter of the two
// there.)

#define NXDN_TAPS	AIR_SOFTMODEM_NXDN_TAPS
// NXDN's receive filter at five samples a symbol, Q14, summing to 16384 (a held level passes as it is). TS 1-A 3.5 gives
// root raised cosine 0.2 times the inverse of the transmit shaper; these taps are the least squares fit, over 31
// taps, of that pair's aim: the transmit pulse (3.4) through them crosses zero at every other symbol. With 3.4's pulse
// the symbols keep 0.5 % rms of their neighbors, against 11 % through the 3-sample integrate and dump, and the noise
// bandwidth is 0.9 dB narrower. Symmetric, so the history can be read either way
static const int16_t nxdn_rx[NXDN_TAPS] = {
	-513, -118, 307, 578, 576, 277, -223, -746, -1073, -1019, -491, 465, 1664, 2831, 3680, 3994,
	3680, 2831, 1664, 465, -491, -1019, -1073, -746, -223, 277, 576, 578, 307, -118, -513,
};

// The filter over the history, the newest sample at at: Q14 back to the input's units
SM_HOT static int32_t nxdn_filter(const int16_t *x, unsigned at)
{
	int32_t acc = 0;
	unsigned k = 0;

	for (unsigned i = at + 1; i < NXDN_TAPS; i++)
		acc += nxdn_rx[k++] * x[i];
	for (unsigned i = 0; i <= at; i++)
		acc += nxdn_rx[k++] * x[i];
	return (acc + (1 << 13)) >> 14;
}

// The interpolator: a windowed sinc low-pass at 0.45 of the input rate, 12 phases x 8 taps, each phase summing to
// 16384. Row p, tap t weighs the input sample t back from the newest; the output sits (47.5 - p) / 12 samples back
static const int16_t interp[PHASES][TAPS] = {
	{      0,    105,   -630,   1791,  14707,    735,   -394,     70 },
	{     -1,    143,   -884,   3021,  14382,   -130,   -189,     42 },
	{     -2,    182,  -1141,   4393,  13753,   -797,    -24,     20 },
	{     -4,    216,  -1376,   5867,  12843,  -1268,    101,      5 },
	{     -7,    240,  -1565,   7393,  11699,  -1557,    185,     -4 },
	{     -8,    248,  -1678,   8914,  10369,  -1685,    232,     -8 },
	{     -8,    232,  -1685,  10369,   8914,  -1678,    248,     -8 },
	{     -4,    185,  -1557,  11699,   7393,  -1565,    240,     -7 },
	{      5,    101,  -1268,  12843,   5867,  -1376,    216,     -4 },
	{     20,    -24,   -797,  13753,   4393,  -1141,    182,     -2 },
	{     42,   -189,   -130,  14382,   3021,   -884,    143,     -1 },
	{     70,   -394,    735,  14707,   1791,   -630,    105,      0 },
};

static uint32_t gcd32(uint32_t a, uint32_t b)
{
	while (b) {
		uint32_t t = a % b;

		a = b;
		b = t;
	}
	return a;
}

// The longest run between two syncs the profile sends, any length (0: none recurs)
static uint16_t sync_spacing(const air_profile_t *p)
{
	return p->sync_any_syms ? p->sync_any_syms : p->sync_every_syms;
}

// The newest symbol is whole sync spacings after the last sync
static bool at_spacing(const air_softmodem_t *m)
{
	uint16_t n = sync_spacing(m->p);

	return n && (m->since_sync + 2u) % n <= 4;
}

static bool rate_ok(const air_profile_t *p, uint32_t rate_hz, uint16_t *step, uint16_t *den)
{
	uint32_t out = (uint32_t)p->sym_rate * SPS, g;

	// Below 8 kHz a 4800 symbol/s signal does not fit, nor one whose symbol rate is past three quarters of the rate
	// (6000 symbols/s at 8 kHz: a band to about 3.6 kHz, under the 4 kHz Nyquist frequency); above twice the filtered
	// rate the interpolator (which does not filter for the lower rate) would fold noise in
	if (!p->sym_rate || rate_hz < 8000 || rate_hz > 2 * out || rate_hz > 48000 || rate_hz < (uint32_t)p->sym_rate * 4 / 3)
		return false;
	g = gcd32(rate_hz, out);
	if (rate_hz / g + out / g > 0xFFFF)
		return false;
	*step = (uint16_t)(rate_hz / g);
	*den = (uint16_t)(out / g);
	return true;
}

uint8_t air_softmodem_leak(uint32_t rate_hz, uint16_t slope_hz, uint16_t *corner_hz)
{
	// The leak of 1 / 2^k a sample puts the corner at rate / (2 pi 2^k): 2^k nearest rate / (2 pi slope), by ratio
	uint64_t t1000;			// rate / (2 pi slope), x 1000 (once per open: no per-sample cost)
	uint8_t k = 0;

	if (!slope_hz || !rate_hz)
		return 0;
	t1000 = (uint64_t)rate_hz * 1000000u / (6283u * (uint32_t)slope_hz);
	while (k < LEAK_MAX && ((uint64_t)1000u << (k + 1)) * 1000u <= t1000 * 1414u)
		k++;
	if (k < LEAK_MIN)
		return 0;
	if (corner_hz)
		*corner_hz = (uint16_t)(((uint64_t)rate_hz * 1000u) / ((uint64_t)6283u << k));
	return k;
}

// The undo's sum (|x| < 2^16, leak up to LEAK_MAX) is shifted down HP_SHIFT bits before its gain (x 4096): the
// product stays in 32 bits for a gain under 2^(31 - 16 - LEAK_MAX + HP_SHIFT) = 2^9: a corner up to 2 % of the rate
#define HP_SHIFT	8
#define HP_GAIN_MAX	511
// Unlocked, the undo's sum leaks this many bits faster: what it makes of the noise ahead of a call would otherwise
// still sit on the call's first frame
#define HP_SEARCH_FASTER	3

// The undo's gain for corner hp_hz at rate_hz, 2 pi hp_hz / rate x 4096; 0: out of range
static uint32_t hp_gain(uint32_t rate_hz, uint16_t hp_hz)
{
	uint32_t g;

	if (hp_hz <= AIR_SOFTMODEM_HP_UNDO_HZ || !rate_hz)
		return 0;
	g = (uint32_t)(((uint64_t)hp_hz * 6283u * 4096u / 1000u + rate_hz / 2) / rate_hz);
	return g > HP_GAIN_MAX ? 0 : g;
}

// An equalizer table the per-sample sum takes: its taps' magnitudes sum to under 2^16 (4.0 in Q14), so the sum over
// 16-bit samples stays in 32 bits
static bool eq_ok(const int16_t *taps, uint8_t n, uint8_t at)
{
	uint32_t sum = 0;

	if (!n || n > AIR_SOFTMODEM_EQ_MAX || at >= n)
		return false;
	for (uint8_t k = 0; k < n; k++)
		sum += (uint32_t)(taps[k] < 0 ? -taps[k] : taps[k]);
	return sum < 65536u;
}

bool air_softmodem_rx_hp(air_softmodem_t *m, uint16_t hp_hz)
{
	uint32_t g;
	uint8_t leak;

	if (!hp_hz) {
		m->hp_leak = 0;
		return true;
	}
	if (m->leak)
		return false;
	leak = air_softmodem_leak(m->rate_hz, AIR_SOFTMODEM_HP_UNDO_HZ, NULL);
	g = hp_gain(m->rate_hz, hp_hz);
	if (leak < LEAK_MIN + HP_SEARCH_FASTER || !g)
		return false;
	m->hp_leak = leak;
	m->hp_gain = (uint16_t)g;
	m->slope_shift = SLOPE_DC_SHIFT_MIN;	// the offset comes off first: the sum would multiply it
	return true;
}

bool air_softmodem_rx_eq(air_softmodem_t *m, const int16_t *taps, uint8_t n, uint8_t at)
{
	if (!taps) {
		m->eq = NULL;
		return true;
	}
	if (!eq_ok(taps, n, at))
		return false;
	memset(m->eq_in, 0, sizeof m->eq_in);
	m->eq = taps;
	m->eq_n = n;
	m->eq_at = at;
	m->eq_pos = 0;
	// NXDN's receive filter behind the boards' tables costs 9600 bit/s up to 3 dB of range, simulated on their measured
	// paths: with a table it keeps the short integrate and dump
	if (m->fir && m->p->sym_rate > 2400) {
		m->fir = false;
		m->box = 3;
		m->gain /= 3;		// for a sum over box samples (rx_open)
	}
	return true;
}

bool air_softmodem_rx_path(air_softmodem_t *m, const hal_baseband_t *bb)
{
	return air_softmodem_rx_hp(m, bb->rx_hp_hz) && air_softmodem_rx_eq(m, bb->rx_eq, bb->rx_eq_n, bb->rx_eq_at);
}

#if CONFIG_AIR_RX_ADAPT
static void adapt_open(air_softmodem_t *m);
static void adapt_reset(air_softmodem_adapt_t *a, bool tone);
static void dcs_reset(air_softmodem_adapt_t *a);
static void dcs_unlock(air_softmodem_adapt_t *a);
#endif

uint32_t air_softmodem_rx_fit(const air_profile_t *p, const hal_baseband_t *bb)
{
	uint16_t step, den, lo;
	uint32_t below;

	if (!bb || !bb->rx_start || !bb->rx_read || bb->rx_channels != 1)
		return 0;		// a split band (two channels) is not written
	if (p->levels != 2 && p->levels != 4)
		return 0;
	if (!rate_ok(p, bb->rx_rate_hz, &step, &den))
		return 0;
	// The band: up to a little past half the symbol rate (H-DQPSK decodes from about 0.52 of it on air), and down to
	// where a run of one level still holds (four levels have no room for a sagging baseline)
	if (bb->rx_hi_hz < (uint32_t)p->sym_rate * (p->shape == AIR_SHAPE_HDQPSK ? 31u : 33u) / 60)
		return 0;
	lo = bb->rx_lo_hz;
	below = p->levels == 4 ? 100 : 20;
	if (bb->rx_hp_hz && (bb->rx_slope_hz || !hp_gain(bb->rx_rate_hz, bb->rx_hp_hz)))
		return 0;	// as air_softmodem_rx_hp refuses
	if (bb->rx_eq && !eq_ok(bb->rx_eq, bb->rx_eq_n, bb->rx_eq_at))
		return 0;	// as air_softmodem_rx_eq refuses
	if (bb->rx_slope_hz) {
		if (!RFOUNDRY_SLOPE_TAP)
			return 0;	// no board in this build has one (hal_traits.h)
		// A slope tap is flat after the integrator down to the leak's corner or the tap's own, whichever is higher.
		// The decision-directed baseline takes back what that high-pass leaves between syncs, so a 4-level profile
		// needs the band down to a fiftieth of the symbol rate, not a hundredth (tests/host/airTapTest.c)
		uint16_t corner = 0;

		if (!air_softmodem_leak(bb->rx_rate_hz, bb->rx_slope_hz, &corner))
			return 0;
		if (corner > lo)
			lo = corner;
		if (p->levels == 4)
			below = 50;
	}
	if (lo > p->sym_rate / below)
		return 0;
	return AIR_FIT_RX | AIR_FIT_SOFT;
}

// The shift at the tracking's start, and of the fast average before a first sync: a profile under 4800 symbols/s
// takes one step less, or a call's first sync, met from cold, is over before the level has settled
static unsigned cold_shift(const air_softmodem_t *m)
{
	return m->fast_shift - (m->p->sym_rate < 4800u && m->fast_shift > TRACK_SHIFT_MIN);
}

void air_softmodem_rx_reset(air_softmodem_t *m)
{
	memset(m->in, 0, sizeof m->in);
	memset(m->eq_in, 0, sizeof m->eq_in);
	memset(m->sum, 0, sizeof m->sum);
	m->acc = 0;
	m->in_at = m->sum_at = 0;
	m->pos = 0;
	m->line_at = m->line_n = 0;
	memset(m->steps, 0, sizeof m->steps);
#if AIR_SOFTMODEM_SHORT_SYNC
	memset(m->short_signs, 0, sizeof m->short_signs);
#endif
	m->phase = 0;
	m->track_shift = (uint8_t)cold_shift(m);
	m->track_n = 1u << cold_shift(m);
	m->locked = false;
	m->running = false;
	m->cand_q = m->cand_prev_q = Q_NONE;
	m->hold = 0;
	m->due = EMIT_AT - 1;
	m->sub = 0;
	m->scale = (uint16_t)((AIR_SOFT_OUTER / 3) * 256 / LINE_LVL);
	m->off = 0;
	m->since_sync = 0xFFFF;
	m->sync_wait = 0;
	m->gap = true;
	m->n = 0;
	m->integ = 0;
	m->base = 0;
	m->two_past = 0;
#if CONFIG_AIR_RX_ADAPT
	if (m->ad) {
		adapt_reset(m->ad, false);	// the tone is the channel's, not the signal's: it stays
		dcs_unlock(m->ad);		// the word's place moved with the samples: none off until it reads
	}
#endif
}

bool air_softmodem_rx_open(air_softmodem_t *m, const air_profile_t *p, uint32_t rate_hz, uint16_t counts_per_khz,
			   uint16_t slope_hz, air_softmodem_out_t out, void *ctx)
{
	uint16_t step, den;
	// Without the trait (hal_traits.h) a slope tap is refused, and none of its code is built
	uint8_t leak = RFOUNDRY_SLOPE_TAP ? air_softmodem_leak(rate_hz, slope_hz, NULL) : 0;

	if ((p->levels != 2 && p->levels != 4) || !rate_ok(p, rate_hz, &step, &den) || (slope_hz && !leak))
		return false;
	memset(m, 0, sizeof *m);
	m->p = p;
	m->out = out;
	m->ctx = ctx;
	m->rate_hz = (uint16_t)rate_hz;
	m->fast_shift = track_shift_for(p, rate_hz);
	m->step = step;
	m->den = den;
	// The integrate and dump over a symbol is the receive filter the C4FM pulse is made for, and close to a matched
	// one for a 2-level square pulse. For a differential phase pulse it sums the frequency over the symbol, which is
	// the symbol's phase step. A root raised cosine or Gaussian pulse gets a shorter one: it only smooths
	m->box = (p->shape == AIR_SHAPE_C4FM || p->shape == AIR_SHAPE_NRZ || p->shape == AIR_SHAPE_HDQPSK) ? SPS : 3;
	// NXDN's pulse gets its own filter, which gives the level itself
	m->fir = CONFIG_NXDN && p->shape == AIR_SHAPE_RRC && p->shape_param == 20 && p->shaper;
	if (m->fir)
		m->box = 1;
	if (leak) {
		m->leak = leak;
		m->slope_shift = SLOPE_DC_SHIFT_MIN;	// the tap's offset is learned once a session: a hole keeps it
		counts_per_khz = 0;	// the integrator's gain is not the tap's: the level is tracked
	}
	m->gain_known = counts_per_khz != 0;
	if (m->gain_known) {
		// The outer symbol (dev_outer_hz) to 3 x LINE_LVL, after the sum over box samples
		uint64_t outer = (uint64_t)p->dev_outer_hz * counts_per_khz;	// counts x 1000

		if (!outer)
			return false;
		outer = ((uint64_t)(3 * LINE_LVL) * 65536u * 1000u) / (outer * m->box);
		m->gain = outer > GAIN_MAX ? GAIN_MAX : (uint32_t)outer;
	} else {
		m->gain = 65536u / m->box;
		m->env = m->env_fast = 3 * LINE_LVL * 1024;
	}
	for (uint8_t i = 0; i < p->nsyncs && i < AIR_SYNCS_MAX; i++) {
		const air_sync_t *s = &p->sync[i];
		int16_t s1 = 0, s2 = 0;
		unsigned large_steps = 0;
		uint32_t positive = 0;

		if (s->nsyms < 8 || s->nsyms > AIR_SYNC_SYMS_MAX)
			continue;
		for (uint8_t k = 0; k < s->nsyms; k++) {
			int8_t e = air_sym_level(air_sym_get(s->syms, k));

			s1 = (int16_t)(s1 + e);
			s2 = (int16_t)(s2 + e * e);
			positive = (positive << 1) | (uint32_t)(e > 0);
		}
		if (s->nsyms * s2 - s1 * s1 <= 0)
			continue;	// one level only: nothing to fit
		m->valid |= (uint8_t)(1u << i);
		// The gate's bits: bit j is the step from the symbol j + 1 back to the symbol j back
		for (unsigned j = 0; j + 1 < s->nsyms && j < 16; j++) {
			int d = air_sym_level(air_sym_get(s->syms, (uint16_t)(s->nsyms - 1 - j)))
				- air_sym_level(air_sym_get(s->syms, (uint16_t)(s->nsyms - 2 - j)));

			if (d >= 4)
				m->gate_up[i] |= (uint16_t)(1u << j);
			if (d >= 4 || d <= -4) {
				m->gate_mask[i] |= (uint16_t)(1u << j);
				large_steps++;
			}
		}
		if (large_steps < 4 && s2 == 9 * s->nsyms) {
			// With exact signs, opposite-sign neighbors already give the correct step direction.
#if AIR_SOFTMODEM_SHORT_SYNC
			if (s->nsyms == 8) {
				m->short_gate |= (uint8_t)(1u << i);
				m->short_hash |= 1u << (positive & 31u);
				m->gate_up[i] = (uint16_t)(((positive ^ 0xFFu) << 8) | positive);
			} else
#endif
			{
				m->sign_gate |= (uint8_t)(1u << i);
				m->gate_up[i] = (uint16_t)positive;
				m->gate_mask[i] = (uint16_t)(positive >> 16);
			}
		}
#if AIR_SOFTMODEM_PAIR_GATE
		// For a long all-outer step-gated word, choose disjoint equal-level neighbors. Store their
		// positions in the bits the direction check ignores.
		if (!(m->sign_gate & (1u << i)) && s2 == 9 * s->nsyms && s->nsyms >= 17) {
			for (unsigned j = 0; j < 16; j++) {
				if (!(m->gate_mask[i] & (1u << j))) {
					m->gate_up[i] |= (uint16_t)(1u << j);
					j++;
				}
			}
		}
#endif
	}
#if CONFIG_AIR_RX_ADAPT
	adapt_open(m);
#endif
	air_softmodem_rx_reset(m);
	return true;
}

#if CONFIG_AIR_RX_ADAPT
// ── The adaptive receive options (air-interface.md 6.3): only for a profile that asks, in memory its engine lends ──
#define EQ_ONE		16384				// a tap of 1
#define EQ_MID		(AIR_ADAPT_EQ_TAPS / 2)
#define EQ_MU_SHIFT	6				// the step: 2^-6 of the normalized error
#define FRESH_SLACK	(2 * AIR_SYNC_SYMS_MAX)
#define TONE_UNPICKED	0xFF
#define TONE_BLOCK	6				// frames per tone block: 1.7 Hz bins on a 100 ms frame (neighbors 2.9 Hz apart)
#define TONE_RATIO	10				// a tone's power over the mean of the others' (its neighbors left out)
#define TONE_SURE	30				// ... so far over it that one block is enough
// ... and strong enough to matter: its amplitude in the slicing error at least this, in soft units (a level is
// AIR_SOFT_OUTER / 3, 32). On a clean signal the error is nearly nothing, and what little structure it keeps can
// stand 10 times over the other tones' mean: simulated without a tone the strongest bin peaked at 0.6 soft units and
// 9.4 times the rest; a tone at 0.2 of a level shows at 4.5 to 6.5, and one weaker than 2 costs no symbol. A 199.5 Hz
// tone picked so on a hotspot's clean signal, which sends none, notched it for good and broke the receive (#999)
#define TONE_AMP_MIN	2
// A pick is confirmed, and stays until the signal is forgotten, when a block after it has an error at most this many
// tenths of the block's that picked it (the mean square, per symbol). A line that isn't the tone takes nothing away,
// and a pick not confirmed is still corrected as below
#define TONE_GAIN_10	7
#define NOTCH_Q		20
#define Q30		(1LL << 30)

// The tones searched are the radio's standard CTCSS list (core/radio/tones.h: Hz x 10, ascending)
_Static_assert(AIR_ADAPT_TONES == TONES_CTCSS_COUNT, "the tone search's filters, one per standard tone");

static air_softmodem_adapt_t *lent;
volatile uint8_t air_softmodem_adapt_off;
static air_softmodem_adapt_view_t adapt_view;

// The cosine of t radians x 2^30, |t| up to a quarter turn, x 2^30
static int64_t cos_rad(int64_t t)
{
	int64_t t2 = (t * t) >> 30, c;		// x^2 <= (pi/2)^2 x 2^30

	// Horner: 1 - x^2/2 (1 - x^2/12 (1 - x^2/30 (1 - x^2/56))). Each factor stays below 2^30, so no product
	// passes 2^62 (x^4 times x^2 on its own would overflow near a quarter turn)
	c = Q30 - t2 / 56;
	c = Q30 - ((t2 * c) >> 30) / 30;
	c = Q30 - ((t2 * c) >> 30) / 12;
	return Q30 - ((t2 * c) >> 30) / 2;
}

// cos of a phase in 1/65536 turn, x 2^30: folded to the first quarter, then the series to x^8 (2.5e-5 off at most),
// so no floating point and no library cosine are built in
static int64_t cos_turn(uint32_t ph)
{
	int64_t t;
	int sign = 1;

	ph &= 0xFFFFu;
	if (ph > 32768u)
		ph = 65536u - ph;
	if (ph > 16384u) {
		ph = 32768u - ph;
		sign = -1;
	}
	t = (int64_t)ph * 102944;		// radians x 2^30: 2 pi x 2^30 / 65536
	return sign * cos_rad(t);
}

// A frequency in Hz x 10 at a rate as a phase step in 1/65536 turn
static uint32_t turn_of(uint32_t dhz, uint32_t rate, uint32_t times)
{
	return (uint32_t)(((uint64_t)dhz * times * 65536u) / (10u * rate));
}

void air_softmodem_lend(air_softmodem_adapt_t *a)
{
	lent = a;
	if (!a)
		adapt_view.opts = 0;	// the session closed: nothing runs
}

void air_softmodem_adapt_get(air_softmodem_adapt_view_t *out)
{
	*out = adapt_view;
	// What an option found last isn't in use while the option doesn't run
	if (!(out->opts & AIR_RX_TONE))
		out->tone_dhz = 0;
	if (!(out->opts & AIR_RX_DCS))
		out->dcs_code = out->dcs_amp = 0;
}

// No sync for this long: the tone and the DCS code the last signal had are forgotten. A repeater's tone goes with its
// carrier, and one picked wrongly would otherwise stay notched for the whole session, as long as the radio is on the
// channel; a search over again costs the next call its first second or so. Longer than a lost sync or two in a call
#define ADAPT_FORGET_S	2

static void eq_reset(air_softmodem_adapt_t *a)
{
	memset(a->eq_w, 0, sizeof a->eq_w);
	a->eq_w[EQ_MID] = EQ_ONE;
	memset(a->eq_past, 0, sizeof a->eq_past);
	adapt_view.eq_center = EQ_ONE;
}

// The equalizer a pass-through: a new lock owes nothing to the last signal's channel. The tone search and the notch
// (tone) only when the session opens: the tone a repeater sends belongs to the channel and outlasts every lock, and
// a strong one costs locks itself, so a search that started over at each never reached its second block, and the
// notch that would have kept the lock went with it
static void adapt_reset(air_softmodem_adapt_t *a, bool tone)
{
	eq_reset(a);
	// The frame before is lost either way (the place in the frame may have moved): nothing is compared against it
	// until a frame has passed again. What the tone filters summed and the notch stay
	memset(a->hist, 0xFF, sizeof a->hist);
	a->at = 0;
	a->e_ok = false;
	if (!tone)
		return;
	a->ctx = 0;
	a->e_prev = 0;
	a->e_mean = 0;
	memset(a->s1, 0, sizeof a->s1);
	memset(a->s2, 0, sizeof a->s2);
	a->n = 0;
	a->ci1 = a->ci2 = a->cc1 = a->cc2 = 0;
	a->dn = 0;
	a->cand = a->sel = TONE_UNPICKED;
	a->sel_ok = false;
	a->e2 = a->e2_n = 0;
	a->x1 = a->x2 = a->y1 = a->y2 = 0;
	adapt_view.tone_dhz = 0;
	dcs_reset(a);
}

// The DCS word's lock: the averages stay and follow the word's new place, the lock waits for a word that reads
static void dcs_unlock(air_softmodem_adapt_t *a)
{
	a->dcs_lock = false;
	a->dcs_seen = a->dcs_bad = 0;
	adapt_view.dcs_code = 0;
}

// The DCS word's averages and lock: with the tone
static void dcs_reset(air_softmodem_adapt_t *a)
{
	memset(a->dcs_avg, 0, sizeof a->dcs_avg);
	a->dcs_pos = 0;
	a->dcs_w = 0;
	a->dcs_off = 0;
	memset(a->dcs_shape, 0, sizeof a->dcs_shape);
	a->dcs_words = a->dcs_bad = a->dcs_seen = 0;
	a->dcs_lock = false;
	adapt_view.dcs_code = 0;
	adapt_view.dcs_amp = 0;
}

// At open: the tones' filter coefficients for this symbol rate and frame, from the profile
static void adapt_open(air_softmodem_t *m)
{
	air_softmodem_adapt_t *a = lent;
	uint16_t period = sync_spacing(m->p);

	m->ad = NULL;
	memset(&adapt_view, 0, sizeof adapt_view);
	if (!a || !m->p->rx_opts)
		return;
	memset(a, 0, sizeof *a);
	a->opts = m->p->rx_opts;
	a->period = period <= AIR_ADAPT_PERIOD_MAX ? period : 0;
	if (!a->period)
		a->opts &= (uint8_t)~AIR_RX_TONE;	// no frame to difference against
	if (RFOUNDRY_SLOPE_TAP && m->leak)
		a->opts &= (uint8_t)~AIR_RX_EQ;		// the line holds sums: the symbols ahead can't be read off it
	for (uint8_t k = 0; k < AIR_ADAPT_TONES; k++) {
		int64_t c = cos_turn(turn_of(tones_ctcss[k], m->p->sym_rate, AIR_ADAPT_DECIM));
		int64_t gs = AIR_ADAPT_DECIM * Q30;				// the sum's, |sum of e^-jwn|^2 x 2^30

		for (uint8_t j = 1; j < AIR_ADAPT_DECIM; j++)
			gs += 2 * (AIR_ADAPT_DECIM - j) * cos_turn(turn_of(tones_ctcss[k], m->p->sym_rate, j));
		gs /= AIR_ADAPT_DECIM * AIR_ADAPT_DECIM;			// x 2^30, 1 at DC
		gs = (gs * gs) >> 30;						// the CIC is two such sums
		a->coef[k] = (int16_t)((2 * c + (1 << 17)) >> 18);		// x 4096
		// The CIC's droop toward the high tones is weighed in, so the tones compete on what the signal holds
		a->gain[k] = (uint16_t)(((gs >> 18) + 1) ?: 1);
	}
	// DCS: 134.4 bit/s, 8 bins a bit: bins a sample x 65536
	a->dcs_step = (uint32_t)(((uint64_t)1344u * 8u << 16) / (10u * m->rate_hz));
	adapt_reset(a, true);
	m->ad = a;
	adapt_view.opts = a->opts;
}

// The timing is a sync's, not coasting on an old one
static bool fresh(const air_softmodem_t *m)
{
	return m->since_sync != 0xFFFF && m->since_sync <= (uint32_t)sync_spacing(m->p) + FRESH_SLACK;
}

static int decide(const air_softmodem_t *m, int32_t v)
{
	if (m->p->levels == 2)
		return v >= 0 ? AIR_SOFT_OUTER : -AIR_SOFT_OUTER;
	return v >= 2 * AIR_SOFT_OUTER / 3 ? AIR_SOFT_OUTER : v >= 0 ? AIR_SOFT_OUTER / 3 :
	       v >= -2 * AIR_SOFT_OUTER / 3 ? -AIR_SOFT_OUTER / 3 : -AIR_SOFT_OUTER;
}

// Whether tone k is at half the frequency of tone of (to 1 Hz): of is k's second harmonic
static bool half_of(uint8_t k, uint8_t of)
{
	int d = 2 * (int)tones_ctcss[k] - (int)tones_ctcss[of];

	return d >= -10 && d <= 10;
}

// The tone search's block: the strongest tone, weighted by what the difference does at it, against the rest. A
// tone that wins two blocks is notched, or one block by far (TONE_SURE; on the recordings without a tone no block
// passed 9); a block nothing wins clearly leaves the candidate as it was, so a weak block between two wins (a frame
// lost, the tone's near-harmonic winning one) doesn't start the count over. A pick that
// took the error down stays until the signal is forgotten; the rest of the rules are for one that hasn't yet
static void tone_block(air_softmodem_t *m)
{
	air_softmodem_adapt_t *a = m->ad;
	int64_t p[AIR_ADAPT_TONES], sum = 0;
	uint8_t best = TONE_UNPICKED, harm = TONE_UNPICKED, nsum = 0;
	uint32_t e2;

	for (uint8_t k = 0; k < AIR_ADAPT_TONES; k++) {
		int64_t s1 = a->s1[k], s2 = a->s2[k];
		int64_t pw = s1 * s1 + s2 * s2 - ((a->coef[k] * s1) >> 12) * s2;

		p[k] = a->gain[k] && pw > 0 ? (pw << 12) / a->gain[k] : -1;
		if (p[k] >= 0 && (best == TONE_UNPICKED || p[k] > p[best]))
			best = k;
		a->s1[k] = a->s2[k] = 0;
	}
	adapt_view.tone_blocks++;
	e2 = a->e2_n ? a->e2 / a->e2_n : 0;
	a->e2 = a->e2_n = 0;
	// A right pick leaves the C4FM's own structure in the error (a line near 200 Hz among it), which then stands far
	// over the rest and would take the notch off the tone: 206.5 Hz notched, 199.5 Hz won the next blocks, the tone
	// came back, and so on every second
	if (a->sel != TONE_UNPICKED && !a->sel_ok && e2 && e2 * 10 <= a->e2_pick * TONE_GAIN_10)
		a->sel_ok = true;
	if (best == TONE_UNPICKED || (a->sel != TONE_UNPICKED && a->sel_ok))
		return;
	// A 100 Hz tone is a multiple of the frame rate: each sync's offset takes part of it, and the slicing error shows
	// its second harmonic as strong as itself. A tone at half the winner's, a sixteenth of its power or more, is the tone
	for (uint8_t k = 0; k < best; k++) {
		if (half_of(k, best) && p[k] * 16 >= p[best]) {
			harm = best;	// not one of the others the tone stands over
			best = k;
			break;
		}
	}
	for (uint8_t k = 0; k < AIR_ADAPT_TONES; k++) {
		if (p[k] < 0 || k + 1 == best || k == best || k == best + 1 || k == harm)
			continue;
		sum += p[k];
		nsum++;
	}
	if (!nsum || p[best] * nsum <= TONE_RATIO * sum)
		return;		// a weak block: no vote, the candidate stays
	{
		// The amplitude of a tone over the block's N filter steps is 2 sqrt(p) / N
		int64_t n = (int64_t)TONE_BLOCK * a->period / AIR_ADAPT_DECIM * TONE_AMP_MIN;

		if (4 * p[best] < n * n)
			return;	// too weak to cost a symbol: no vote either
	}
	// Not confirmed, but the notch takes something away (a weak tone): only a stronger line than it wins a vote
	if (a->sel != TONE_UNPICKED && best != a->sel && e2 * 100 <= a->e2_pick * 97 && p[best] <= a->sel_p
	    && !half_of(best, a->sel))
		return;
	if (a->cand != best) {
		// One block is enough for the first pick only, far over the rest and clear of both neighbors: in a first
		// block the tone's power still spreads into theirs, and once a tone is notched its own power is gone, so a
		// neighbor would pass both tests on what the notch leaves
		bool sure = a->sel == TONE_UNPICKED && p[best] * nsum > TONE_SURE * sum;

		for (uint8_t k = 0; sure && k < AIR_ADAPT_TONES; k++)
			sure = k == best || k == harm || p[best] > 4 * p[k];
		if (!sure) {
			a->cand = best;
			return;
		}
	}
	if (best == a->sel)
		return;
	// A neighbor of the tone notched never takes over: what the notch leaves of the right tone shows in the
	// neighbors (a 67.0 Hz tone notched, 69.3 Hz then won blocks at 170 times the rest), and the first pick is kept
	// off a neighbor by the two blocks it needs, or by the four times over each neighbor of a pick in one
	if (a->sel != TONE_UNPICKED && (best + 1 == a->sel || best == a->sel + 1))
		return;
	// The notch: zeros on the unit circle at the tone, poles just inside (Q 20), unity gain at DC
	{
		// The tone in radians a sample x 2^30, exact: a phase step in 1/65536 turn put 69.3 Hz at 69.2 Hz, a
		// twentieth of the notch's width, and the notch then took 26 dB off the tone where it takes 50
		int64_t w = (int64_t)tones_ctcss[best] * 6746518852LL / (10 * (int64_t)m->rate_hz);	// 2 pi x 2^30
		int64_t c = cos_rad(w);
		int64_t r = Q30 - w / (2 * NOTCH_Q);
		int64_t a1 = -((2 * r * c) >> 30), a2 = (r * r) >> 30;
		int64_t g = ((Q30 + a1 + a2) << 30) / (2 * Q30 - 2 * c);

		a->ng = (int32_t)(g >> 16);						// x 2^14
		a->ndc = (int32_t)((2 * Q30 - 2 * c) >> 10);				// x 2^20
		a->nda = (int32_t)((2 * Q30 + a1) >> 10);
		a->ne = (int32_t)((Q30 - a2) >> 10);
		a->x1 = a->x2 = a->y1 = a->y2 = 0;
	}
	a->sel = best;
	a->sel_ok = false;
	a->e2_pick = e2;
	a->sel_p = p[best];
	adapt_view.tone_dhz = tones_ctcss[best];
	adapt_view.tone_picks++;
	// The equalizer learned under the tone (one of 800 Hz deviation makes runs of decisions wrong): its taps are wrong
	// without it, and it doesn't come back from them by itself
	eq_reset(a);
}

// One symbol into the search. Its slicing error counts only where the neighborhood (this symbol and the two before)
// differs from the same place a frame before: what repeats every frame (the sync, a FICH, a transmission of silence)
// makes a comb at the frame rate, and leaving it out removes the comb at its source, where differencing against the
// frame before would also cancel every tone near a multiple of the frame rate (100.0 Hz is one). The error used is the
// middle symbol's, the one its neighborhood centers on; the slow mean comes off first, so the places left out don't
// make a comb of it. Then a second-order CIC (two sums of AIR_ADAPT_DECIM symbols, one output each AIR_ADAPT_DECIM):
// CTCSS tones stay under 254 Hz, so the filters run at a quarter of the symbol rate (1200 Hz at 4800 symbols/s), 50
// updates every 4 symbols, and what folds onto the tones comes from above 940 Hz, held off by more than 20 dB
_Static_assert(AIR_ADAPT_DECIM == 4, "the CIC's gain out with >> 4: 2 log2(AIR_ADAPT_DECIM)");
RFOUNDRY_HOT_CODE static void tone_symbol(air_softmodem_t *m, int32_t v, bool fresh_timing)
{
	air_softmodem_adapt_t *a = m->ad;
	int dec = decide(m, v);
	int32_t err = v - dec, e = err > 127 ? 127 : err < -127 ? -127 : err, x = 0;
	uint8_t sym = (uint8_t)(dec > 0 ? (dec > AIR_SOFT_OUTER / 2 ? 3 : 2) : (dec < -AIR_SOFT_OUTER / 2 ? 0 : 1));
	uint8_t was = a->hist[a->at];

	a->ctx = (uint8_t)(((a->ctx << 2) | sym) & 0x3F);
	a->hist[a->at] = fresh_timing ? (uint8_t)(a->ctx | 0x40) : 0xFF;
	a->at = (uint16_t)(a->at + 1 == a->period ? 0 : a->at + 1);
	if (fresh_timing) {
		a->e2 += (uint32_t)(e * e);
		a->e2_n++;
	}
	if (fresh_timing && a->e_ok) {
		a->e_mean += a->e_prev - (a->e_mean >> 8);		// x 256, a time constant of 256 symbols
		if (was != 0xFF && was != (uint8_t)(a->ctx | 0x40))
			x = a->e_prev - (a->e_mean >> 8);
	}
	a->e_prev = (int8_t)e;
	a->e_ok = fresh_timing;
	a->ci1 += (uint32_t)x;
	a->ci2 += a->ci1;
	if (++a->dn >= AIR_ADAPT_DECIM) {
		// The integrators wrap; the combs' differences are exact all the same. Out of the CIC's gain (4 x 4) again,
		// |d| <= 254: the filters' sums stay in 32 bits over a block (coef x s1 under 2^31)
		uint32_t c1 = a->ci2 - a->cc1;
		int32_t d = (int32_t)(c1 - a->cc2) >> 4;

		a->cc1 = a->ci2;
		a->cc2 = c1;
		a->dn = 0;
		for (uint8_t k = 0; k < AIR_ADAPT_TONES; k++) {
			int32_t s0 = d + ((a->coef[k] * a->s1[k]) >> 12) - a->s2[k];

			a->s2[k] = a->s1[k];
			a->s1[k] = s0;
		}
	}
	if (++a->n >= TONE_BLOCK * a->period) {
		a->n = 0;
		tone_block(m);
	}
}

// ── DCS (AIR_RX_DCS) ──
// A DCS code is a Golay(23,12) codeword sent over and over at 134.4 bit/s: under the 4FSK, a slow two-level offset
// whose energy spreads over 0 to 150 Hz, which no notch takes, and which the receiver's level and offset tracking
// half follows, so the symbols' error doesn't show it either. It shows in the input samples averaged by their place in
// the word: the word repeats every 171 ms and the 4FSK doesn't, so that average keeps the code's waveform (its level,
// its edges, its sign) and lets the data and the noise go. Once a word, the average's 23 bits are read (each bit's
// 8 bins summed, at the bins' offset that gives the most): the code is cyclic, so any word of a code sent over and
// over is a codeword, whatever its start. A codeword locks, and from then the waveform of the word read (its bits,
// and the shape of a bit from the average) comes off every input sample; three words running that aren't codewords
// end it
#define DCS_AVG_SHIFT	4		// each bin's average: x += (in - x) / 16 a visit (7.4 visits a word at 8 kHz)
#define DCS_WORDS_MIN	4		// words averaged before the first read
#define DCS_BAD_MAX	3
#define DCS_AGREE	2		// words that read the same before a lock is reported and kept
#define DCS_POS_WRAP	((uint32_t)AIR_ADAPT_DCS_BINS << 16)

static bool golay_codeword(uint32_t w, uint32_t g)
{
	for (int i = 22; i >= 11; i--)
		if (w & (1u << i))
			w ^= g << (i - 11);
	return (w & 0x7FFu) == 0;
}

// A word read in either order is a codeword of the code or of its reciprocal; all zeros or all ones are noise
static bool dcs_codeword(uint32_t w)
{
	return w != 0 && w != 0x7FFFFFu && (golay_codeword(w, 0xC75u) || golay_codeword(w, 0xAE3u));
}

static uint32_t rot23(uint32_t w, unsigned r)
{
	return r ? ((w << r) | (w >> (23 - r))) & 0x7FFFFFu : w;
}

static uint32_t rev23(uint32_t w)
{
	uint32_t r = 0;

	for (unsigned i = 0; i < 23; i++)
		r |= ((w >> i) & 1u) << (22 - i);
	return r;
}

// A codeword read off the average names one of the radio's standard DCS codes (tones.h), whatever its start
static bool dcs_standard(uint32_t code)
{
	for (unsigned i = 0; i < TONES_DCS_COUNT; i++)
		if (tones_dcs[i] == code)
			return true;
	return false;
}

// The code's 9 bits (0x8000: inverted) from a codeword read off the average: the start, order and sign whose data
// bits end in 100, the code's fixed bits, and that is a standard code (several starts of one word end in 100);
// 0x7FFF none. Once a lock, not a sample
static uint16_t dcs_code_of(uint32_t w)
{
	for (unsigned inv = 0; inv < 2; inv++) {
		for (unsigned order = 0; order < 2; order++) {
			uint32_t w0 = inv ? ~w & 0x7FFFFFu : w;

			if (order)
				w0 = rev23(w0);
			for (unsigned r = 0; r < 23; r++) {
				uint32_t c = rot23(w0, r);

				if (golay_codeword(c, 0xC75u) && ((c >> 20) & 7u) == 4u && dcs_standard((c >> 11) & 0x1FFu))
					return (uint16_t)(((c >> 11) & 0x1FFu) | (inv ? 0x8000u : 0));
			}
		}
	}
	return 0x7FFF;
}

// The waveform off a 1 bit, from the word just read: each place in the bit, the mean over the 23 bits of the bins
// there, each with its bit's sign. A bin's own average still holds the 4FSK of its last 16 visits, as strong as the
// code itself; the mean of 23 takes that down almost five times. (Telling the places next to a change of bit apart
// as well left too few bins in each and did worse on the recordings)
static void dcs_shape(air_softmodem_adapt_t *a, uint32_t w, unsigned off, int32_t mean)
{
	for (unsigned j = 0; j < 8; j++) {
		int32_t sum = 0;

		for (unsigned k = 0; k < 23; k++) {
			int32_t d = a->dcs_avg[(off + 8 * k + j) % AIR_ADAPT_DCS_BINS] - mean;

			sum += (w >> k) & 1u ? d : -d;
		}
		a->dcs_shape[j] = (int16_t)(sum / 23);
	}
	a->dcs_w = w;
	a->dcs_off = (uint8_t)off;
}

// Once a word: the average's mean, its bits, a lock taken or kept and its waveform. Not inlined: it runs once a word,
// and inlined into dcs_sample it would go with it into RAM
__attribute__((noinline)) static void dcs_word(air_softmodem_adapt_t *a, bool sig)
{
	int32_t mean = 0, best_e = -1, best_amp = 0;
	uint32_t best_w = 0;
	unsigned best_off = 0;

	for (unsigned b = 0; b < AIR_ADAPT_DCS_BINS; b++)
		mean += a->dcs_avg[b];
	mean /= AIR_ADAPT_DCS_BINS;
	if (a->dcs_words < DCS_WORDS_MIN) {
		a->dcs_words++;
		return;
	}
	for (unsigned off = 0; off < 8; off++) {
		int32_t e = 0;
		uint32_t w = 0;

		for (unsigned k = 0; k < 23; k++) {
			int32_t sum = 0;

			for (unsigned j = 0; j < 8; j++)
				sum += a->dcs_avg[(off + 8 * k + j) % AIR_ADAPT_DCS_BINS] - mean;
			if (sum > 0)
				w |= 1u << k;
			e += sum < 0 ? -sum : sum;
		}
		if (e > best_e) {
			best_e = e;
			best_w = w;
			best_off = off;
			best_amp = e / (23 * 8);
		}
	}
	// A lock is taken only under a signal the receiver is locked to: on noise alone, the average over a few words
	// can pass for a codeword now and then (777 and 662 locked so for a moment on a radio, #999)
	// Chance makes a codeword of noise once in 1000 reads, some 50 of which are in every call: a lock takes a standard
	// code's word, and until the same code is read again it isn't reported and ends at the first word that is neither
	if (dcs_codeword(best_w) && (a->dcs_lock || sig)) {
		uint16_t code = a->dcs_lock && a->dcs_seen >= DCS_AGREE ? a->dcs_cand : dcs_code_of(best_w);

		if (!a->dcs_lock && code != 0x7FFF) {
			a->dcs_lock = true;
			a->dcs_seen = 1;
			a->dcs_cand = code;
		} else if (a->dcs_lock && a->dcs_seen < DCS_AGREE) {
			if (code != a->dcs_cand) {
				a->dcs_lock = false;
			} else if (++a->dcs_seen == DCS_AGREE) {
				adapt_view.dcs_code = code;
				adapt_view.dcs_locks++;
			}
		}
		a->dcs_bad = 0;
		if (a->dcs_lock)
			dcs_shape(a, best_w, best_off, mean);
	} else if (a->dcs_lock && (a->dcs_seen < DCS_AGREE || ++a->dcs_bad >= DCS_BAD_MAX)) {
		a->dcs_lock = false;
		adapt_view.dcs_code = 0;
	}
	adapt_view.dcs_amp = (uint16_t)best_amp;
}

// The waveform at bin b: its place in the bit's shape, with the bit's sign
RFOUNDRY_HOT_CODE static int32_t dcs_at(const air_softmodem_adapt_t *a, uint32_t b)
{
	uint32_t rel = b >= a->dcs_off ? b - a->dcs_off : b + AIR_ADAPT_DCS_BINS - a->dcs_off;
	int32_t v = a->dcs_shape[rel & 7u];

	return (a->dcs_w >> (rel >> 3)) & 1u ? v : -v;
}

// One input sample: into its bin's average and, locked, the word's waveform off it (between two bins, a straight line: the
// difference times the place's top 8 bits stays in 32 bits)
RFOUNDRY_HOT_CODE static int32_t dcs_sample(air_softmodem_adapt_t *a, int32_t x, bool sig)
{
	uint32_t b = a->dcs_pos >> 16, b2 = b + 1u < AIR_ADAPT_DCS_BINS ? b + 1u : 0;
	int32_t avg = a->dcs_avg[b], y = x;

	if (a->dcs_lock) {
		int32_t t = dcs_at(a, b);

		y = x - (t + (((dcs_at(a, b2) - t) * (int32_t)((a->dcs_pos >> 8) & 0xFFu)) >> 8));
	}
	a->dcs_avg[b] = (int16_t)(avg + ((x - avg) >> DCS_AVG_SHIFT));
	a->dcs_pos += a->dcs_step;
	if (a->dcs_pos >= DCS_POS_WRAP) {
		a->dcs_pos -= DCS_POS_WRAP;
		dcs_word(a, sig);
	}
	return y;
}

// The notch on one input sample, once a tone is picked. 32 bits, as the rest of the sample path (6), the samples at
// half scale. Written as differences from a double zero and a double pole at DC: y = g (x - 2 x1 + x2 + (2 - 2 cos w)
// x1) + 2 y1 - y2 - (2 + a1) y1 + (1 - a2) y2. The small terms keep 20 bits of their own: plain coefficients x 2^14
// put the zero of a 69.3 Hz notch 0.7 Hz off the tone, a fifth of its width, and it took the tone down by 14 dB
// only. The small terms are under 0.06 for the highest tone (x 2^20: 63,000). Only y passes the samples' 2^14, on a
// tap whose peaks come near full scale: it may reach twice that, and no product passes 2^31. The output's clip is the
// caller's, outside the loop: one inside it put the tone's line back at every peak (an HR_C6000's FM copy, outer
// levels at 17,500 counts, lost a third of the frames under a tone)
#define NOTCH_MAX	32767
RFOUNDRY_HOT_CODE static int32_t notch(air_softmodem_adapt_t *a, int32_t x)
{
	int32_t xs = x / 2, u, y;

	u = xs - 2 * a->x1 + a->x2 + ((a->ndc * a->x1) >> 20);
	y = ((a->ng * u) >> 14) + 2 * a->y1 - a->y2 - ((a->nda * a->y1) >> 20) + ((a->ne * a->y2) >> 20);
	y = y > NOTCH_MAX ? NOTCH_MAX : y < -NOTCH_MAX ? -NOTCH_MAX : y;
	a->x2 = a->x1;
	a->x1 = xs;
	a->y2 = a->y1;
	a->y1 = y;
	return 2 * y;
}
#endif

SM_HOT static int line_back(const air_softmodem_t *m, unsigned back)
{
	int at = (int)m->line_at - 1 - (int)back;

	return m->line[at < 0 ? at + LINE : at];
}

#if CONFIG_AIR_RX_ADAPT
// Symbol-centered sample `back` samples back, on the symbol's own fraction (as emit takes it), in soft units
RFOUNDRY_HOT_CODE static int32_t soft_at(const air_softmodem_t *m, unsigned back)
{
	int32_t x = line_back(m, back) * 16;

	if (m->sub > 0)
		x += m->sub * (line_back(m, back - 1u) - line_back(m, back));
	else if (m->sub < 0)
		x -= m->sub * (line_back(m, back + 1u) - line_back(m, back));
	x = ((x - m->off / 16) * (int32_t)m->scale) / 4096;
	return m->hp_leak ? x - m->base / 16 : x;	// emit's baseline (a slope tap runs no equalizer)
}

// The equalizer on the symbol whose soft value is v (due samples back): the symbols before it from its own memory,
// those after it from the line. Decision directed, normalized LMS towards the level decided, only on fresh timing.
// The center tap stays within 0.7-1.2: free, it has a second resting point near 0.4, where the outer levels fall on
// the inner ones and every decision holds it there. A side tap past 0.5 is a runaway: back to a pass-through
RFOUNDRY_HOT_CODE static int32_t equalize(air_softmodem_t *m, int32_t v)
{
	air_softmodem_adapt_t *a = m->ad;
	int32_t x[AIR_ADAPT_EQ_TAPS], y = 0, norm = 64;	// (64: a step that stays small on a weak sample)

	for (unsigned k = 0; k < EQ_MID; k++) {
		x[EQ_MID - 1 - k] = a->eq_past[k];
		x[EQ_MID + 1 + k] = soft_at(m, m->due - (k + 1) * SPS);
	}
	x[EQ_MID] = v;
	for (unsigned k = 0; k < AIR_ADAPT_EQ_TAPS; k++) {
		y += a->eq_w[k] * x[k];
		norm += x[k] * x[k];
	}
	y /= EQ_ONE;
	if (fresh(m)) {
		// One divide a symbol: the step x 2^16, then each tap's share (mu x e x x / norm, x 16384)
		int32_t g = (decide(m, y) - y) * 65536 / norm;
		bool runaway = false;

		for (unsigned k = 0; k < AIR_ADAPT_EQ_TAPS; k++) {
			int32_t w = a->eq_w[k] + ((g * x[k]) >> (16 - 14 + EQ_MU_SHIFT));

			if (k != EQ_MID && (w > EQ_ONE / 2 || w < -EQ_ONE / 2))
				runaway = true;
			a->eq_w[k] = (int16_t)(w > 32767 ? 32767 : w < -32767 ? -32767 : w);
		}
		if (a->eq_w[EQ_MID] < EQ_ONE * 7 / 10)
			a->eq_w[EQ_MID] = EQ_ONE * 7 / 10;
		if (a->eq_w[EQ_MID] > EQ_ONE * 12 / 10)
			a->eq_w[EQ_MID] = EQ_ONE * 12 / 10;
		if (runaway) {
			memset(a->eq_w, 0, sizeof a->eq_w);
			a->eq_w[EQ_MID] = EQ_ONE;
			adapt_view.eq_resets++;
		}
		adapt_view.eq_center = a->eq_w[EQ_MID];
	}
	memmove(&a->eq_past[1], &a->eq_past[0], (EQ_MID - 1) * sizeof a->eq_past[0]);
	a->eq_past[0] = (int16_t)(v > 32767 ? 32767 : v < -32767 ? -32767 : v);
	return y;
}
#endif

#if AIR_SOFTMODEM_SHORT_SYNC
static unsigned short_sign(int x)
{
	return x > 0 ? 1u : x < 0 ? 0x100u : 0;
}

// The sign gate uses the current offset, including for the samples that were already in the line.
static void rebuild_short_signs(air_softmodem_t *m)
{
	unsigned ph = m->phase;

	for (unsigned back = 0; back < SPS; back++) {
		unsigned signs = 0;

		for (unsigned k = 0; k < 8; k++)
			signs |= short_sign(line_back(m, back + k * SPS) * 256 - m->off) << k;
		ph = ph ? ph - 1 : SPS - 1;
		m->short_signs[ph] = (uint16_t)signs;
	}
}
#endif

SM_HOT static void flush(air_softmodem_t *m)
{
	uint8_t hard[AIR_SOFTMODEM_CHUNK / 4];
	air_chunk_t c;

	if (!m->n)
		return;
	memset(hard, 0, sizeof hard);
	for (unsigned i = 0; i < m->n; i++) {
		int v = m->soft[i];

		air_sym_put(hard, (uint16_t)i, m->p->levels == 2 ? (v >= 0 ? 1 : 3)
			    : v >= 2 * AIR_SOFT_OUTER / 3 ? 1 : v >= 0 ? 0 : v >= -2 * AIR_SOFT_OUTER / 3 ? 2 : 3);
	}
	c.t_us = m->t_chunk_us;
	c.nsyms = m->n;
	c.sync_at = m->sync_at;
	c.sync_id = m->sync_id;
	c.flags = m->flags;
	c.rssi_dbm = 0;
	c.hard = hard;
	c.soft = m->soft;
	m->n = 0;
	m->out(&c, m->ctx);
}

// A slope tap's leak over a symbol, x 2^14: e^-a, a = (input samples a symbol) / 2^leak, by its series to the cube
// (a is 0.32 at most: rx_fit keeps the leak's corner to a twentieth of the symbol rate). Once a symbol, not kept:
// the state's memory is lent and short (air_softmodem_t)
static int32_t two_rs(const air_softmodem_t *m)
{
	int32_t a = (int32_t)(((uint32_t)m->rate_hz << 14) / ((uint32_t)m->p->sym_rate << m->leak));
	int32_t a2 = (a * a) >> 14, a3 = (a2 * a) >> 14;

	return fxp_clamp(16384 - a + a2 / 2 - a3 / 6, 0, 16384);
}

// The symbol whose center is due samples back leaves the line. t_us: the time of the input sample in hand, less the
// filters' delay
SM_HOT static void emit(air_softmodem_t *m, uint32_t t_us)
{
	int32_t x = line_back(m, m->due) * 16, v;
	bool sync;

	// Between two samples: straight line to the neighbor on the side the fit's minimum leaned to
	if (m->sub > 0)
		x += m->sub * (line_back(m, m->due - 1u) - line_back(m, m->due));
	else if (m->sub < 0)
		x -= m->sub * (line_back(m, m->due + 1u) - line_back(m, m->due));
	if (RFOUNDRY_SLOPE_TAP && m->leak) {
		// The two halves (TWO_K above), x16 line units. The line's symbols are sums at the leak's corner: a
		// symbol's step (it less the one before, decayed by the leak's rs) is the slope summed over that symbol.
		// The half before sums the steps at the corner, q a symbol: it is this symbol's line value and two_past
		// (q x the last half before, less rs x the last line value). The half ahead weighs the k-th step ahead by
		// q^(k-1): over the symbols' values, the newer of each pair less rs times the older. The halves take any
		// offset out between them: the sync's offset only comes off the line's share
		int32_t newer = 0, older = 0, xj = x, rs = two_rs(m), past, two;

		for (unsigned j = 0; j < TWO_K; j++) {
			older += two_q[j] * xj;
			xj = line_back(m, m->due - (j + 1) * SPS) * 16;
			newer += two_q[j] * xj;
		}
		past = m->two_past * 2 + x;
		m->two_past = (int16_t)fxp_clamp((((past * TWO_Q) >> 14) - ((x * rs) >> 14)) / 2, -32768, 32767);
		two = (past - ((newer >> 14) - (((older >> 14) * rs) >> 14))) / 2;
		x -= m->off / 16;
		x += ((two - x) * TWO_MIX) / 16;
		v = (x * (int32_t)m->scale) / 4096;
	} else {
		v = ((x - m->off / 16) * (int32_t)m->scale) / 4096;
	}
	if ((RFOUNDRY_SLOPE_TAP && m->leak) || m->hp_leak) {
		// A slope tap or a high-pass undone: the baseline the last symbols left (each symbol's distance from the
		// level it is nearest, averaged; an overshoot past the outer level counts more, BASE_OVER) comes off, so a
		// run of one level that the leak lets sag still slices right (a header's long runs left the call's first
		// voice unit unreadable without it)
		int32_t d, e;

		v -= m->base / 16;
		d = m->p->levels == 2 ? (v >= 0 ? AIR_SOFT_OUTER : -AIR_SOFT_OUTER)
		    : v >= 2 * AIR_SOFT_OUTER / 3 ? AIR_SOFT_OUTER : v >= 0 ? AIR_SOFT_OUTER / 3
		    : v >= -2 * AIR_SOFT_OUTER / 3 ? -AIR_SOFT_OUTER / 3 : -AIR_SOFT_OUTER;
		e = m->base + (((v - d) * 16) >> (v > BASE_OVER || v < -BASE_OVER ? BASE_OVER_SHIFT : BASE_SHIFT));
		m->base = (int16_t)fxp_clamp(e, -BASE_MAX, BASE_MAX);
	}
#if CONFIG_AIR_RX_ADAPT
	if (m->ad) {
		uint8_t on = (uint8_t)(m->ad->opts & ~air_softmodem_adapt_off);
		int32_t v_in = v;

		adapt_view.opts = on;
		if (on & AIR_RX_EQ)
			v = equalize(m, v);
		// The tone search on the value before the equalizer: adapting on the error, the equalizer follows a low tone
		// in part and hides it (69.3 Hz took 7 s to find behind it, 2 s without). Syncs and coasting give no error
		// worth having: zeros, as the frame they leave out
		if (on & AIR_RX_TONE)
			tone_symbol(m, v_in, fresh(m));
	}
#endif
	if (v > 127)
		v = 127;
	if (v < -127)
		v = -127;
	sync = m->sync_wait && --m->sync_wait == 0;
	if (sync && m->n && m->sync_at >= 0)
		flush(m);		// a chunk names one sync
	if (!m->n) {
		uint32_t out_rate = (uint32_t)m->p->sym_rate * SPS;

		// The line's newest sample sits pos / den of an input sample after t_us (an input sample in 1/16 us)
		m->t_chunk_us = t_us + (uint32_t)m->pos * (16000000u / m->rate_hz) / ((uint32_t)m->den * 16u)
				- (uint32_t)(((uint32_t)m->due * 16 - m->sub) * 62500u / out_rate);
		m->flags = m->gap ? AIR_CHUNK_GAP : 0;
		// Past the profile's sync spacing with none seen (or none ever): the timing is the last one's, or none.
		// (since_sync starts when a sync is found, two sync lengths before its symbols are all out)
		if (m->since_sync > (uint32_t)sync_spacing(m->p) + 2 * AIR_SYNC_SYMS_MAX)
			m->flags |= AIR_CHUNK_FREE_RUN;
		m->gap = false;
		m->sync_at = -1;
	}
	if (sync) {
		m->sync_at = m->n;
		m->sync_id = m->sync_wait_id;
	}
	m->soft[m->n] = (int8_t)v;
	m->n++;
	if (m->since_sync != 0xFFFF)
		m->since_sync++;
#if CONFIG_AIR_RX_ADAPT
	if (m->ad && m->ad->quiet != 0xFFFF && ++m->ad->quiet == (uint32_t)m->p->sym_rate * ADAPT_FORGET_S)
		adapt_reset(m->ad, true);
#endif
	if (m->locked) {
		unsigned spacing = sync_spacing(m->p);

		if (m->since_sync > (spacing ? 2 * spacing : 4800u) + 2 * AIR_SYNC_SYMS_MAX)
			m->locked = false;	// the syncs stopped coming: the averages follow the input again
	}
	if (m->n == AIR_SOFTMODEM_CHUNK)
		flush(m);
}

// A sync's last symbol center is `back` samples back: take its timing, level and offset
SM_HOT static void commit(air_softmodem_t *m, uint8_t back, int8_t sub)
{
	const air_sync_t *s = &m->p->sync[m->cand_sync];
	int32_t lvl = m->cand_lvl, off = m->cand_off;
	uint8_t first = (uint8_t)(back + (s->nsyms - 1) * SPS), d;

#if CONFIG_AIR_RX_ADAPT
	if (m->ad && !fresh(m))
		adapt_reset(m->ad, false);	// a new lock: the equalizer from a pass-through, the tone kept
#endif
	// The level far from nominal (a tap of unknown or wrong scale): bring the line and the gain to it, so the
	// samples keep their resolution and their headroom
	if (lvl < LVL_NOM * 4 / 5 || lvl > LVL_NOM * 5 / 4) {
		int32_t f = (LVL_NOM * 256) / lvl;	// x 256

		for (unsigned i = 0; i < LINE; i++)
			m->line[i] = (int8_t)fxp_clamp((m->line[i] * f) / 256, -127, 127);
		m->gain = (m->gain * (uint32_t)f) >> 8;		// (f is 1024 at most: 32 bits hold it)
		if (m->gain > GAIN_MAX)
			m->gain = GAIN_MAX;
		m->env = (m->env / f) * 256 + ((m->env % f) * 256) / f;
		m->env_fast = (m->env_fast / f) * 256 + ((m->env_fast % f) * 256) / f;
		off = (off * f) / 256;
		m->two_past = (int16_t)fxp_clamp((m->two_past * f) / 256, -32768, 32767);
		lvl = LVL_NOM;
	}
	m->scale = (uint16_t)(((AIR_SOFT_OUTER / 3) * 65536) / lvl);
	m->off = (int16_t)off;
	m->base = 0;		// the sync's offset is the baseline now
#if AIR_SOFTMODEM_SHORT_SYNC
	if (m->short_gate)
		rebuild_short_signs(m);
#endif
	// The next symbol to leave moves to the nearest center of the new timing: no symbol is lost or sent twice,
	// whatever the old timing was. It is still ahead of the sync's first symbol (EMIT_AT is past a sync's length)
	d = (uint8_t)((m->due + 5 * SPS - first % SPS) % SPS);
	if (d || sub != m->sub)
		flush(m);		// the symbols before are on the old timing: the next chunk's time is the new one
	m->sub = sub;
	m->due = (uint8_t)(d <= SPS / 2 ? m->due - d : m->due + SPS - d);
	m->sync_wait = (uint8_t)((m->due - first) / SPS + 1);
	m->sync_wait_id = s->id;
	m->on_grid = m->locked && at_spacing(m);
	m->since_sync = 0;
#if CONFIG_AIR_RX_ADAPT
	if (m->ad)
		m->ad->quiet = 0;
#endif
	m->locked = true;
	m->cand_q = Q_NONE;
	m->hold = SPS;
}

// The worst fit taken as a sync (Q_MAX, Q_MAX_TONE)
static uint16_t q_max(const air_softmodem_t *m)
{
#if CONFIG_AIR_RX_ADAPT
	if (m->ad && (m->ad->opts & ~air_softmodem_adapt_off & AIR_RX_TONE))
		return Q_MAX_TONE;	// only while the notch runs: the looser fit is for the tone it takes out
#else
	(void)m;
#endif
	return Q_MAX;
}

// ... and the worst at its nearest sample: more, but not where only a call's data can match, off the places its syncs
// come at (one missed changes nothing), or anywhere in a lock when the profile gives no spacing. A lone sync proves no
// call: noise ahead of one gives them too
static uint16_t q_max_sample(const air_softmodem_t *m)
{
	uint16_t q = q_max(m);

	return q != Q_MAX || (m->locked && (m->on_grid || !sync_spacing(m->p)) && !at_spacing(m)) ? q : Q_MAX + Q_OFF_PEAK;
}

SM_HOT static bool fit_pattern(int32_t n, int32_t sxe, int32_t s1, int32_t det, int32_t num, int32_t sx, int32_t sxx,
			int32_t lvl_min, uint16_t *best, int16_t *lvl, int16_t *off)
{
	int32_t a, b, r, a2;
	uint32_t q;

	if (det <= 0 || num * 256 < lvl_min * det)
		return false;
	a = (num * 256) / det;
	b = (sx * 256 - a * s1) / n;
	if (a > LVL_MAX || b > OFF_MAX || b < -OFF_MAX)
		return false;
	r = sxx - (a * sxe + b * sx) / 256;
	if (r < 0)
		r = 0;
	a2 = ((a * a) >> 16) * n;
	q = ((uint32_t)r << 8) / (uint32_t)a2;
	if (q >= Q_NONE)
		q = Q_NONE - 1;
	if (q >= *best)
		return false;
	*best = (uint16_t)q;
	*lvl = (int16_t)a;
	*off = (int16_t)b;
	return true;
}

// Fit the symbol-spaced samples that end `back` samples before the line's newest to the patterns of set (bit i: sync i);
// returns the least error (past Q_MAX too: the sides of a peak place its bottom), Q_NONE when no pattern's slope is
// there
SM_HOT static uint16_t search(const air_softmodem_t *m, unsigned back, unsigned set, uint8_t *which,
		       int16_t *lvl, int16_t *off)
{
	int32_t lvl_min = m->gain_known ? LVL_MIN_KNOWN : LVL_MIN_TRACKED;
	uint16_t best = Q_NONE;

	AIR_RX_ADD(search, 1);
	while (set) {
		unsigned i = (unsigned)__builtin_ctz(set);
		const air_sync_t *s = &m->p->sync[i];
		int32_t n = s->nsyms, sx = 0, sxx = 0, sxe = 0, s1 = 0, s2 = 0;
		int at = (int)m->line_at - 1 - (int)back - (n - 1) * SPS;

		set &= set - 1;
		if (at < 0)
			at += LINE;
		int k = 0;

		// Four samples share a packed pattern byte and normally one contiguous run of the delay line.
		for (; k + 4 <= n; k += 4) {
			unsigned word = s->syms[k >> 2];
			int e0 = air_sym_level((uint8_t)(word >> 6)), e1 = air_sym_level((uint8_t)(word >> 4));
			int e2 = air_sym_level((uint8_t)(word >> 2)), e3 = air_sym_level((uint8_t)word);
			int x0 = m->line[at], x1, x2, x3;

			if (at + 3 * SPS < LINE) {
				x1 = m->line[at + SPS];
				x2 = m->line[at + 2 * SPS];
				x3 = m->line[at + 3 * SPS];
				at += 4 * SPS;
				if (at >= LINE)
					at -= LINE;
			} else {
				int a1 = at + SPS, a2 = at + 2 * SPS, a3 = at + 3 * SPS;

				x1 = m->line[a1 < LINE ? a1 : a1 - LINE];
				x2 = m->line[a2 < LINE ? a2 : a2 - LINE];
				x3 = m->line[a3 < LINE ? a3 : a3 - LINE];
				at += 4 * SPS - LINE;
			}
			sx += x0 + x1 + x2 + x3;
			sxx += x0 * x0 + x1 * x1 + x2 * x2 + x3 * x3;
			sxe += x0 * e0 + x1 * e1 + x2 * e2 + x3 * e3;
			s1 += e0 + e1 + e2 + e3;
			s2 += e0 * e0 + e1 * e1 + e2 * e2 + e3 * e3;
		}
		for (; k < n; k++) {
			int x = m->line[at];
			int e = air_sym_level(air_sym_get(s->syms, (uint16_t)k));

			sx += x;
			sxx += x * x;
			sxe += x * e;
			s1 += e;
			s2 += e * e;
			at += SPS;
			if (at >= LINE)
				at -= LINE;
		}
		AIR_RX_ADD(fits, 1);
		if (fit_pattern(n, sxe, s1, n * s2 - s1 * s1, n * sxe - s1 * sx,
				sx, sxx, lvl_min, &best, lvl, off))
			*which = (uint8_t)i;
	}
	return best;
}

// One pattern's error at the sample back (a peak is one pattern's: its sides must be too)
SM_HOT static uint16_t pattern_q(const air_softmodem_t *m, unsigned back, unsigned which)
{
	uint8_t w;
	int16_t l, o;

	return search(m, back, 1u << which, &w, &l, &o);
}

// The candidate's error where it was least between the samples, sub 16ths of a sample from it: a parabola through it and
// its two neighbors
static int32_t peak(const air_softmodem_t *m, uint16_t q_next, int8_t *sub)
{
	int32_t a = m->cand_prev_q, b = m->cand_q, c = q_next, curv = a - 2 * b + c, x;

	*sub = 0;
	if (a == Q_NONE || c == Q_NONE || curv <= 0)
		return b;
	x = (8 * (a - c)) / curv;
	x = x > 8 ? 8 : x < -8 ? -8 : x;
	*sub = (int8_t)x;
	x = (a - c) * x / 64;		// off the error at the sample: no more than a sample that far from a center costs
	return a < b ? b : b - (x > Q_OFF_PEAK ? Q_OFF_PEAK : x);
}

// Locked profiles with a fixed period: fit only near the next expected sync
static bool search_window(const air_softmodem_t *m)
{
	return !m->locked || m->since_sync + 2 >= m->p->sync_period_syms;
}

#if AIR_SOFTMODEM_PAIR_GATE
// Each disjoint equal-level pair contributes at least d*d/2 to the ideal least-squares residual. A fit of
// Q_MAX or better has r <= (Q_MAX + 1) * (LVL_MAX/256)^2 * n / 256. Truncating the fitted slope can only
// raise r. Truncating the offset can lower it by at most n/2, plus one for rounding the dot product.
// Together this bounds twice the ideal residual by 422*n, scaled when the profile takes a worse fit (q_max).
// The peak's sides still use the full fit.
// A sample between the symbol centers may start a peak at more than Q_MAX (q_max_sample). The bound is not
// widened for it: on noise, random symbols and M17's preambles the same syncs are found, and the wider one
// ran about twice the fits on a preamble (airRxWorkTest's ceiling)
SM_HOT static bool equal_pairs_fit(const air_softmodem_t *m, unsigned pairs, unsigned n)
{
	unsigned sum = 0, limit = 422u * n * (q_max(m) + 1u) / (Q_MAX + 1u);

	while (pairs) {
		unsigned j = (unsigned)__builtin_ctz(pairs);
		int d = line_back(m, j * SPS) - line_back(m, (j + 1) * SPS);

		sum += (unsigned)(d * d);
		if (sum >= limit)
			return false;
		pairs &= pairs - 1;
	}
	return true;
}
#endif

// The patterns that can end at the newest sample, a bit each: allow one missing step, and check signs when there are too
// few steps (steps: the sample's phase's bits; signs: its short patterns')
SM_HOT static unsigned gate(const air_softmodem_t *m, unsigned steps, unsigned signs)
{
	uint32_t positive = 0, zero = 0;
	unsigned gathered = 0, mask_out = 0;
	int at = (int)m->line_at - 1;

#if AIR_SOFTMODEM_SHORT_SYNC
	unsigned short_gate = m->short_gate;
	unsigned short_hits = (m->short_hash >> (signs & 31u)) & 1u ? short_gate : 0;
	for (unsigned pending = short_hits; pending; pending &= pending - 1) {
		unsigned i = (unsigned)__builtin_ctz(pending);
		if (signs == m->gate_up[i])
			mask_out |= 1u << i;
	}
#else
	const unsigned short_gate = 0;

	(void)signs;
#endif

	for (unsigned pending = m->valid & ~short_gate; pending; pending &= pending - 1) {
		unsigned i = (unsigned)__builtin_ctz(pending);
		uint32_t expected = m->gate_up[i];
		unsigned mask = m->gate_mask[i];
		unsigned n = 0, v;

		if (m->sign_gate & (1u << i)) {
			n = m->p->sync[i].nsyms;
			expected |= (uint32_t)mask << 16;
			// A sign change is a large step. Its direction is the sign of the newer symbol.
			mask = (uint16_t)((expected ^ (expected >> 1)) & ((1u << (n - 1)) - 1u));
		}
		v = (steps ^ expected) & mask;
		if (v & (v - 1))
			continue;
		if (!n) {
#if AIR_SOFTMODEM_PAIR_GATE
			unsigned pairs = expected & ~mask;

			if (mask && pairs && !equal_pairs_fit(m, pairs, m->p->sync[i].nsyms))
				continue;
#endif
			mask_out |= 1u << i;
			continue;
		}
		// Gather each symbol-spaced sample only once, even when several patterns need it.
		for (; gathered < n; gathered++) {
			int x;

			if (at < 0)
				at += LINE;
			x = m->line[at] * 256 - m->off;
			positive |= (uint32_t)(x > 0) << gathered;
			zero |= (uint32_t)(x == 0) << gathered;
			at -= SPS;
		}
		if ((((positive ^ expected) | zero) & ((1u << n) - 1u)) == 0)
			mask_out |= 1u << i;
	}
	return mask_out;
}

// Only entered when the gate admitted a pattern or a candidate's peak is being tracked
SM_HOT static void fit_sync(air_softmodem_t *m, unsigned set)
{
	uint8_t which = 0;
	int16_t lvl = 0, off = 0;
	uint16_t q = search(m, 0, set, &which, &lvl, &off);

	if (m->cand_q != Q_NONE) {
		// Climbing a peak: on while the error still falls, taken as soon as it rises
		int8_t sub;

		if (q >= m->cand_q) {
			if (peak(m, pattern_q(m, 0, m->cand_sync), &sub) <= q_max(m))
				commit(m, 1, sub);
			else
				m->cand_q = Q_NONE;
			return;
		}
	} else if (q == Q_NONE || q > q_max_sample(m)) {
		return;
	}
	m->cand_prev_q = pattern_q(m, 1, which);
	m->cand_q = q;
	m->cand_sync = which;
	m->cand_lvl = lvl;
	m->cand_off = off;
}

// One filtered sample v (summed input counts, before the gain) into the line; t_us as emit's
SM_HOT static void filtered(air_softmodem_t *m, int32_t v, uint32_t t_us)
{
	int32_t y = fxp_clamp(fxp_scale16(v, m->gain), -127, 127);
	unsigned at = m->line_at, ph = m->phase, signs = 0;
	unsigned steps = ((unsigned)m->steps[ph] << 1 | (unsigned)(y > m->line[at >= SPS ? at - SPS : at + LINE - SPS])) & 0xFFFFu;

#if AIR_SOFTMODEM_SHORT_SYNC
	if (m->short_gate) {
		signs = ((unsigned)m->short_signs[ph] << 1 & 0xFEFEu) | short_sign(y * 256 - m->off);
		m->short_signs[ph] = (uint16_t)signs;
	}
#endif
	m->line[at] = (int8_t)y;
	m->line_at = (uint8_t)(at + 1 == LINE ? 0 : at + 1);
	m->steps[ph] = (uint16_t)steps;
	m->phase = (uint8_t)(ph + 1 == SPS ? 0 : ph + 1);
	if (m->line_n < LINE) {
		m->line_n++;
		return;
	}
	m->due++;
	// The fit, where it can matter: of the patterns the gate lets through, near where a sync is due, and of all on a
	// peak being climbed (rare)
	if (m->hold) {
		m->hold--;
	} else if (search_window(m)) {
		unsigned set = m->cand_q != Q_NONE ? m->valid : gate(m, steps, signs);

		if (set)
			fit_sync(m, set);
	} else {
		m->cand_q = Q_NONE;	// a peak started near the period must not coast through the frame middle
	}
	while (m->due >= EMIT_AT) {
		emit(m, t_us);
		m->due = (uint8_t)(m->due - SPS);
	}
}

SM_HOT void air_softmodem_rx(air_softmodem_t *m, const int16_t *samples, uint16_t n, uint32_t t_us)
{
	uint32_t us_q = 1000000u / m->rate_hz, us_r = 1000000u % m->rate_hz, us_acc = 0;
	uint32_t out_rate = (uint32_t)m->p->sym_rate * SPS;
	// From the newest input sample back to the newest filtered one: the interpolator's 47.5 / 12 input samples
	// (less the phase, below), half the receive filter and the equalizer's time 0
	unsigned span = CONFIG_NXDN && m->fir ? NXDN_TAPS : m->box;
	uint32_t delay_us = (uint32_t)((47500000ull / 12) / m->rate_hz) + (uint32_t)(span - 1) * 500000u / out_rate +
			    (m->eq ? (uint32_t)m->eq_at * 1000000u / m->rate_hz : 0);
	int32_t target = (m->p->levels == 4 ? 2 : 3) * LINE_LVL;
	unsigned box = m->box, den = m->den;
	// What a filtered sample's step adds to the interpolator phase: whole phases, and the rest in 1/den
	unsigned ph_step = (unsigned)m->step * PHASES / den, ph_rstep = (unsigned)m->step * PHASES % den;

	if (m->running) {
		int32_t d = (int32_t)(t_us - m->t_next_us);

		if (d > HOLE_US || d < -HOLE_US)
			air_softmodem_rx_reset(m);
	}
	m->running = true;
	// The interpolator's phase and its remainder are kept in locals, from the position: the state has no room for them
	unsigned ph = m->pos * PHASES / den, ph_r = m->pos * PHASES % den;
	unsigned leak = RFOUNDRY_SLOPE_TAP ? m->leak : 0, hp_leak = m->hp_leak, ishift = 0;

	// The sum of a derivative is the deviation times about the samples a symbol takes: shifted back by as many bits,
	// a symbol's level comes out near the tap's own peak, with room to the 16-bit limit
	while (leak && ((uint32_t)m->p->sym_rate << ishift) < m->rate_hz && ishift < 8)
		ishift++;

	for (unsigned i = 0; i < n; i++) {
		int32_t x = samples[i], v;
		unsigned at = (m->in_at + 1u) & (TAPS - 1u);

#if CONFIG_AIR_RX_ADAPT
		if (m->ad && (m->ad->opts & AIR_RX_DCS) && !(air_softmodem_adapt_off & AIR_RX_DCS))
			x = fxp_sat16(dcs_sample(m->ad, x, m->locked));
		if (m->ad && m->ad->sel != TONE_UNPICKED && !(air_softmodem_adapt_off & AIR_RX_TONE))
			x = fxp_sat16(notch(m->ad, x));
#endif

		if (leak || hp_leak) {
			// A slope tap or a high-pass to undo: the tap's offset off (the sum would multiply it; a derivative
			// has none of its own, so the average always runs), then the leaky sum. |x| < 2^16, so the sum stays
			// under 2^(16 + leak)
			int32_t d = x - (m->slope_dc >> SLOPE_DC_SHIFT);

			m->slope_dc += (x * (1 << SLOPE_DC_SHIFT) - m->slope_dc) >> m->slope_shift;
			if (m->slope_shift < SLOPE_DC_SHIFT && ++m->slope_n == 0)
				m->slope_shift++;
			if (leak) {
				m->integ += d - (m->integ >> leak);
				x = fxp_sat16(m->integ >> ishift);
			} else {
				// H(s) = s / (s + wc) undone: 1 + wc / s, the sum of the samples times wc a sample
				m->integ += d - (m->integ >> (m->locked ? hp_leak : hp_leak - HP_SEARCH_FASTER));
				x = fxp_sat16(d + (((m->integ >> HP_SHIFT) * (int32_t)m->hp_gain) >> (12 - HP_SHIFT)));
			}
		}
		if (m->eq) {
			// The taps run from the newest sample back
			unsigned q = m->eq_pos = (uint8_t)((m->eq_pos + 1u) & (EQ_MAX - 1u));
			int32_t a = 0;

			m->eq_in[q] = (int16_t)x;
			for (unsigned k = 0; k < m->eq_n; k++)
				a += (int32_t)m->eq[k] * m->eq_in[(q - k) & (EQ_MAX - 1u)];
			x = fxp_sat16(a >> 14);
		}
		v = x - (m->dc >> 10);

		if (!m->locked) {
			m->dc += (x * 1024 - m->dc) >> m->track_shift;
			if (!m->gain_known) {
				// A random 4-level signal averages 2 levels in magnitude, a 2-level one its only level, 3
				int32_t mag = v < 0 ? -v : v;

				m->env += (mag * 1024 - m->env) >> m->track_shift;
				// (no sync yet: the short window, so the level has settled when a call's first sync is over)
				m->env_fast += (mag * 1024 - m->env_fast) >>
					(m->since_sync == 0xFFFFu ? cold_shift(m) : m->fast_shift);
				if (m->env < 1024)
					m->env = 1024;
				// The level stepped by half or double (a signal after a quiet carrier, or the other way): the
				// slow averages would take hundreds of ms to follow, the gain clipping or starving every symbol
				// meanwhile. They start over at their fastest
				if (m->env_fast > 2 * m->env || 2 * m->env_fast < m->env) {
					m->env = m->env_fast < 1024 ? 1024 : m->env_fast;
					m->track_shift = (uint8_t)cold_shift(m);
					m->track_n = 1u << cold_shift(m);
				}
				m->gain = (((uint32_t)target << 26) / (uint32_t)m->env) / box;
			}
			if (m->track_shift < TRACK_SHIFT_MAX && --m->track_n == 0) {
				m->track_shift++;
				m->track_n = (uint16_t)(1u << m->track_shift);
			}
		} else if (!m->gain_known) {
			// The lock's level is held, but a fast average still watches the magnitude. A chance sync in
			// discriminator noise must not keep that level when the carrier comes: the line clips or
			// starves, and a long sync whose gate needs real steps (an M17 link setup) is never fitted.
			int32_t mag = v < 0 ? -v : v;

			// Twice the window of the unlocked average: a lock is held on a sync's evidence, and a run of inner
			// symbols mid-frame must not read as a step (at 16 kHz the 10-symbol window dropped it and cost a voice frame)
			m->env_fast += (mag * 1024 - m->env_fast) >> (m->fast_shift + 1);
			if (m->env_fast > 2 * m->env || 2 * m->env_fast < m->env) {
				m->env = m->env_fast < 1024 ? 1024 : m->env_fast;
				m->track_shift = (uint8_t)cold_shift(m);
				m->track_n = 1u << cold_shift(m);
				m->locked = false;
				m->gain = (((uint32_t)target << 26) / (uint32_t)m->env) / box;
			}
		}
		// The ring holds the last TAPS samples, in[at + 1] the oldest. The interpolator reads it in place, a tap at a
		// time: a ring written twice would be one run for the dot product, at 16 bytes more of the state (the slot
		// engine's span has none to spare on the hrc7000 boards)
		m->in[at] = fxp_sat16(v);
		m->in_at = (uint8_t)at;
		while (m->pos < den) {
			// (a row read backward is the mirror phase's row: the table is symmetric)
			const int16_t *row = interp[PHASES - 1 - ph];
			uint32_t dot = 0;	// (wraps as fxp_dot16_8 does; the taps keep it in range)

			for (unsigned k = 0; k < TAPS; k++)
				dot += FXP_P(row[k], m->in[(at + 1u + k) & (TAPS - 1u)]);
			int32_t y = fxp_sat16((int32_t)dot >> 14);
			unsigned sa = m->sum_at, r = ph_r + ph_rstep;

			AIR_RX_ADD(filter_macs, TAPS);

			if (CONFIG_NXDN && m->fir) {
				m->sum[sa] = (int16_t)y;
				m->acc = nxdn_filter(m->sum, sa);
				m->sum_at = (uint8_t)(sa + 1 == NXDN_TAPS ? 0 : sa + 1);
			} else {
				m->acc += y - m->sum[sa];
				m->sum[sa] = (int16_t)y;
				m->sum_at = (uint8_t)(sa + 1 == box ? 0 : sa + 1);
			}
			filtered(m, m->acc, t_us - delay_us);
			m->pos = (uint16_t)(m->pos + m->step);
			ph += ph_step;
			if (r >= den) {
				r -= den;
				ph++;
			}
			ph_r = r;
		}
		m->pos = (uint16_t)(m->pos - den);
		ph -= PHASES;
		t_us += us_q;
		us_acc += us_r;
		if (us_acc >= m->rate_hz) {
			us_acc -= m->rate_hz;
			t_us++;
		}
	}
	m->t_next_us = t_us;
	flush(m);
}
