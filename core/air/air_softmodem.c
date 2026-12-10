// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The soft modem's receiver (air_softmodem.h, docs/spec/air-interface.md 6).
//
// Input samples (a slope tap's integrated first) -> minus the tap's offset -> polyphase interpolator to five samples
// per symbol -> integrate and dump -> the line (a ring of the last 28 symbols of filtered samples). On every filtered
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
#define LVL_NOM		(LINE_LVL * 256)
#define LVL_MAX		(LVL_NOM * 3 / 2)
#define LVL_MIN_KNOWN	(LVL_NOM * 7 / 12)	// as the framer's limits
#define LVL_MIN_TRACKED	(LVL_NOM / 4)		// the tracked level sits low after noise: the fit corrects it
#define OFF_MAX		(LINE_LVL * 3 / 2 * 256)	// half the outer level
#define TRACK_SHIFT_MIN	4
#define TRACK_SHIFT_MAX	10
// The fast magnitude average (a step in the level) and the tracking's start span this many symbols, as 16 samples are
// at 8 kHz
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

uint32_t air_softmodem_search_calls;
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

#if AIR_SOFTMODEM_NXDN_RX
#define NXDN_TAPS	AIR_SOFTMODEM_NXDN_TAPS
#define FIR(m)		((m)->box == 1)	// NXDN's filter in place of the box (no box sums a single sample)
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
#endif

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

static bool rate_ok(const air_profile_t *p, uint32_t rate_hz, uint16_t *step, uint16_t *den)
{
	uint32_t out = (uint32_t)p->sym_rate * SPS, g;

	// Below 8 kHz a 4800 symbol/s signal does not fit; above twice the filtered rate the interpolator (which does
	// not filter for the lower rate) would fold noise in
	if (!p->sym_rate || rate_hz < 8000 || rate_hz > 2 * out || rate_hz > 48000 || rate_hz < (uint32_t)p->sym_rate * 5 / 3)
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
	return true;
}

bool air_softmodem_rx_path(air_softmodem_t *m, const hal_baseband_t *bb)
{
	return air_softmodem_rx_hp(m, bb->rx_hp_hz) && air_softmodem_rx_eq(m, bb->rx_eq, bb->rx_eq_n, bb->rx_eq_at);
}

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
	// The band: up to a little past half the symbol rate, and down to where a run of one level still holds (four
	// levels have no room for a sagging baseline)
	if (bb->rx_hi_hz < (uint32_t)p->sym_rate * 11 / 20)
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
	memset(m->short_signs, 0, sizeof m->short_signs);
	m->phase = 0;
	m->track_shift = m->fast_shift;
	m->track_n = 1u << m->fast_shift;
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
	air_softmodem_search_calls = 0;
	m->integ = 0;
	m->base = 0;
	m->two_past = 0;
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
	// one for a 2-level square pulse. A root raised cosine or Gaussian pulse gets a shorter one: it only smooths
	m->box = (p->shape == AIR_SHAPE_C4FM || p->shape == AIR_SHAPE_NRZ) ? SPS : 3;
#if AIR_SOFTMODEM_NXDN_RX
	// NXDN's pulse gets its own filter, which gives the level itself
	if (p->shape == AIR_SHAPE_RRC && p->shape_param == 20 && p->shaper)
		m->box = 1;	// FIR(m)
#endif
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
			if (s->nsyms == 8) {
				m->short_gate |= (uint8_t)(1u << i);
				m->short_hash |= 1u << (positive & 31u);
				m->gate_up[i] = (uint16_t)(((positive ^ 0xFFu) << 8) | positive);
			} else {
				m->sign_gate |= (uint8_t)(1u << i);
				m->gate_up[i] = (uint16_t)positive;
				m->gate_mask[i] = (uint16_t)(positive >> 16);
			}
		}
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
	}
	air_softmodem_rx_reset(m);
	return true;
}

SM_HOT static int line_back(const air_softmodem_t *m, unsigned back)
{
	int at = (int)m->line_at - 1 - (int)back;

	return m->line[at < 0 ? at + LINE : at];
}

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
// the state has no room to spare (air_softmodem_t)
static int32_t two_rs(const air_softmodem_t *m)
{
	int32_t a = (int32_t)(((uint32_t)m->rate_hz << 14) / ((uint32_t)m->p->sym_rate << m->leak));
	int32_t a2 = (a * a) >> 14, a3 = (a2 * a) >> 14;

	return fxp_clamp(16384 - a + a2 / 2 - a3 / 6, 0, 16384);
}

// The symbol whose center is due samples back leaves the line. t_us: the time of the input sample in hand, less the
// filters' delay
SM_HOT static void emit(air_softmodem_t *m, uint32_t t_us, unsigned pos)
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
		m->t_chunk_us = t_us + pos * (16000000u / m->rate_hz) / ((uint32_t)m->den * 16u)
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
	if (m->locked) {
		unsigned spacing = sync_spacing(m->p);

		if (m->since_sync > (spacing ? 2 * spacing : 4800u) + 2 * AIR_SYNC_SYMS_MAX)
			m->locked = false;	// the syncs stopped coming: the averages follow the input again
	}
	if (m->n == AIR_SOFTMODEM_CHUNK)
		flush(m);
}

// A sync's last symbol center is `back` samples back: take its timing, level and offset
SM_HOT static void commit(air_softmodem_t *m, uint8_t back, uint16_t q_next)
{
	const air_sync_t *s = &m->p->sync[m->cand_sync];
	int32_t lvl = m->cand_lvl, off = m->cand_off;
	uint8_t first = (uint8_t)(back + (s->nsyms - 1) * SPS), d;
	int8_t sub = 0;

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
	if (m->short_gate)
		rebuild_short_signs(m);
	// Where between the samples the error was least: a parabola through the candidate and its two neighbors
	if (m->cand_prev_q != Q_NONE && q_next != Q_NONE) {
		int32_t a = m->cand_prev_q, b = m->cand_q, c = q_next, curv = a - 2 * b + c;

		if (curv > 0) {
			int32_t x = (8 * (a - c)) / curv;

			sub = (int8_t)(x > 8 ? 8 : x < -8 ? -8 : x);
		}
	}
	// The next symbol to leave moves to the nearest center of the new timing: no symbol is lost or sent twice,
	// whatever the old timing was. It is still ahead of the sync's first symbol (EMIT_AT is past a sync's length)
	d = (uint8_t)((m->due + 5 * SPS - first % SPS) % SPS);
	if (d || sub != m->sub)
		flush(m);		// the symbols before are on the old timing: the next chunk's time is the new one
	m->sub = sub;
	m->due = (uint8_t)(d <= SPS / 2 ? m->due - d : m->due + SPS - d);
	m->sync_wait = (uint8_t)((m->due - first) / SPS + 1);
	m->sync_wait_id = s->id;
	m->since_sync = 0;
	m->locked = true;
	m->cand_q = Q_NONE;
	m->hold = SPS;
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

// Return the least error among the requested patterns (above Q_MAX too, for the sides of a peak).
SM_HOT static uint16_t search(const air_softmodem_t *m, unsigned back, unsigned mask, uint8_t *which,
		       int16_t *lvl, int16_t *off)
{
	int32_t lvl_min = m->gain_known ? LVL_MIN_KNOWN : LVL_MIN_TRACKED;
	uint16_t best = Q_NONE;

	air_softmodem_search_calls++;
	AIR_RX_ADD(search, 1);
	while (mask) {
		unsigned i = (unsigned)__builtin_ctz(mask);
		const air_sync_t *s = &m->p->sync[i];
		int32_t n = s->nsyms, sx = 0, sxx = 0, sxe = 0, s1 = 0, s2 = 0;
		int at = (int)m->line_at - 1 - (int)back - (n - 1) * SPS;

		mask &= mask - 1;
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

// Locked profiles with a fixed period: fit only near the next expected sync
static bool search_window(const air_softmodem_t *m)
{
	return !m->locked || m->since_sync + 2 >= m->p->sync_period_syms;
}

// Each disjoint equal-level pair contributes at least d*d/2 to the ideal least-squares residual. A fit
// that starts a peak has r <= (Q_MAX + 1) * (LVL_MAX/256)^2 * n / 256. Truncating the fitted slope can only
// raise r. Truncating the offset can lower it by at most n/2, plus one for rounding the dot product.
// Together this bounds twice the ideal residual by 422*n. The peak's sides still use the full fit.
SM_HOT static bool equal_pairs_fit(const air_softmodem_t *m, unsigned pairs, unsigned n)
{
	unsigned sum = 0;

	while (pairs) {
		unsigned j = (unsigned)__builtin_ctz(pairs);
		int d = line_back(m, j * SPS) - line_back(m, (j + 1) * SPS);

		sum += (unsigned)(d * d);
		if (sum >= 422 * n)
			return false;
		pairs &= pairs - 1;
	}
	return true;
}

// Can a pattern end at the newest sample: allow one missing step, and check signs when there are too few steps.
SM_HOT static unsigned gate(const air_softmodem_t *m, unsigned steps, unsigned signs)
{
	uint32_t positive = 0, zero = 0;
	unsigned gathered = 0, mask_out = 0;
	int at = (int)m->line_at - 1;

	unsigned short_gate = m->short_gate;

	unsigned short_hits = (m->short_hash >> (signs & 31u)) & 1u ? short_gate : 0;

	for (unsigned pending = short_hits; pending; pending &= pending - 1) {
		unsigned i = (unsigned)__builtin_ctz(pending);

		if (signs == m->gate_up[i])
			mask_out |= 1u << i;
	}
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
			unsigned pairs = expected & ~mask;

			if (!mask || !pairs || equal_pairs_fit(m, pairs, m->p->sync[i].nsyms))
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

// Only entered when the gate admitted a pattern or a candidate's peak is being tracked.
SM_HOT static void fit_sync(air_softmodem_t *m, unsigned mask)
{
	uint8_t which = 0;
	int16_t lvl = 0, off = 0;
	uint16_t q = search(m, 0, mask, &which, &lvl, &off);

	if (m->cand_q != Q_NONE) {
		if (q >= m->cand_q) {
			commit(m, 1, q);
			return;
		}
		m->cand_prev_q = m->cand_q;
	} else {
		if (q > Q_MAX)
			return;
		uint8_t prev;
		int16_t prev_lvl, prev_off;

		// The gate opens a candidate. Its neighbors still use all patterns to place the timing minimum.
		m->cand_prev_q = search(m, 1, m->valid, &prev, &prev_lvl, &prev_off);
	}
	m->cand_q = q;
	m->cand_sync = which;
	m->cand_lvl = lvl;
	m->cand_off = off;
}

// One filtered sample v (summed input counts, before the gain) into the line; t_us as emit's
SM_HOT static void filtered(air_softmodem_t *m, int32_t v, uint32_t t_us, unsigned pos)
{
	int32_t y = fxp_clamp(fxp_scale16(v, m->gain), -127, 127);
	unsigned at = m->line_at, ph = m->phase, signs = 0;
	unsigned steps = ((unsigned)m->steps[ph] << 1 | (unsigned)(y > m->line[at >= SPS ? at - SPS : at + LINE - SPS])) & 0xFFFFu;

	if (m->short_gate) {
		signs = ((unsigned)m->short_signs[ph] << 1 & 0xFEFEu) | short_sign(y * 256 - m->off);
		m->short_signs[ph] = (uint16_t)signs;
	}
	m->line[at] = (int8_t)y;
	m->line_at = (uint8_t)(at + 1 == LINE ? 0 : at + 1);
	m->steps[ph] = (uint16_t)steps;
	m->phase = (uint8_t)(ph + 1 == SPS ? 0 : ph + 1);
	if (m->line_n < LINE) {
		m->line_n++;
		return;
	}
	m->due++;

	if (m->hold) {
		m->hold--;
	} else if (search_window(m)) {
		unsigned mask = m->cand_q != Q_NONE ? m->valid : gate(m, steps, signs);

		if (mask)
			fit_sync(m, mask);
	} else {
		m->cand_q = Q_NONE;	// a peak started near the period must not coast through the frame middle
	}
	if (m->due >= EMIT_AT) {
		emit(m, t_us, pos);
		m->due = (uint8_t)(m->due - SPS);
	}
}

SM_HOT void air_softmodem_rx(air_softmodem_t *m, const int16_t *samples, uint16_t n, uint32_t t_us)
{
	uint32_t us_q = 1000000u / m->rate_hz, us_r = 1000000u % m->rate_hz, us_acc = 0;
	uint32_t out_rate = (uint32_t)m->p->sym_rate * SPS;
	// From the newest input sample back to the newest filtered one: the interpolator's 47.5 / 12 input samples
	// (less the phase, below), half the receive filter and the equalizer's time 0
#if AIR_SOFTMODEM_NXDN_RX
	unsigned span = FIR(m) ? AIR_SOFTMODEM_NXDN_TAPS : m->box;
#else
	unsigned span = m->box;
#endif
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
	unsigned pos = m->pos, step = m->step;
	unsigned ph = pos * PHASES / den, ph_r = pos * PHASES % den;
	unsigned leak = RFOUNDRY_SLOPE_TAP ? m->leak : 0, hp_leak = m->hp_leak, ishift = 0;

	// The sum of a derivative is the deviation times about the samples a symbol takes: shifted back by as many bits,
	// a symbol's level comes out near the tap's own peak, with room to the 16-bit limit
	while (leak && ((uint32_t)m->p->sym_rate << ishift) < m->rate_hz && ishift < 8)
		ishift++;

	for (unsigned i = 0; i < n; i++) {
		int32_t x = samples[i], v;
		unsigned at = (m->in_at + 1u) & (TAPS - 1u);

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
				m->env_fast += (mag * 1024 - m->env_fast) >> m->fast_shift;
				if (m->env < 1024)
					m->env = 1024;
				// The level stepped by half or double (a signal after a quiet carrier, or the other way): the
				// slow averages would take hundreds of ms to follow, the gain clipping or starving every symbol
				// meanwhile. They start over at their fastest
				if (m->env_fast > 2 * m->env || 2 * m->env_fast < m->env) {
					m->env = m->env_fast < 1024 ? 1024 : m->env_fast;
					m->track_shift = m->fast_shift;
					m->track_n = 1u << m->fast_shift;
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
				m->track_shift = m->fast_shift;
				m->track_n = 1u << m->fast_shift;
				m->locked = false;
				m->gain = (((uint32_t)target << 26) / (uint32_t)m->env) / box;
			}
		}
		// The ring holds the last TAPS samples, in[at + 1] the oldest. The interpolator reads it in place, a tap at a
		// time: a ring written twice would be one run for the dot product, at 16 bytes more of the state, and a copy
		// of it 16 more of a modem task's stack
		m->in[at] = fxp_sat16(v);
		m->in_at = (uint8_t)at;
		while (pos < den) {
			// (a row read backward is the mirror phase's row: the table is symmetric)
			const int16_t *row = interp[PHASES - 1 - ph];
			uint32_t dot = 0;	// (wraps as fxp_dot16_8 does; the taps keep it in range)

			for (unsigned k = 0; k < TAPS; k++)
				dot += FXP_P(row[k], m->in[(at + 1u + k) & (TAPS - 1u)]);
			int32_t y = fxp_sat16((int32_t)dot >> 14);
			unsigned sa = m->sum_at;

			AIR_RX_ADD(filter_macs, TAPS);
#if AIR_SOFTMODEM_NXDN_RX
			if (FIR(m)) {
				m->sum[sa] = (int16_t)y;
				m->acc = nxdn_filter(m->sum, sa);
				m->sum_at = (uint8_t)(sa + 1 == NXDN_TAPS ? 0 : sa + 1);
			} else
#endif
			{
				m->acc += y - m->sum[sa];
				m->sum[sa] = (int16_t)y;
				m->sum_at = (uint8_t)(sa + 1 == box ? 0 : sa + 1);
			}
			filtered(m, m->acc, t_us - delay_us, pos);
			pos += step;
			ph += ph_step;
			ph_r += ph_rstep;
			if (ph_r >= den) {
				ph_r -= den;
				ph++;
			}
		}
		pos -= den;
		ph -= PHASES;
		t_us += us_q;
		us_acc += us_r;
		if (us_acc >= m->rate_hz) {
			us_acc -= m->rate_hz;
			t_us++;
		}
	}
	m->pos = (uint16_t)pos;
	m->t_next_us = t_us;
	flush(m);
}
