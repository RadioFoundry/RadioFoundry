// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The soft modem's transmitter (air_softmodem.h, docs/spec/air-interface.md 6.2).
//
// The response of one symbol at the tap's input is the profile's pulse convolved with the tap's equalizer: built at
// open into a polyphase table, phase-major, AIR_SOFTMODEM_TX_COEFS samples of it where its energy is. Per output
// sample the history of levels weighs a row of it: 32 multiply-adds at 5 samples a symbol, 16 at 10. The levels come
// through the tap's low-end filter first (tx_lf, at the symbol rate or twice it: up to 128 multiply-adds a symbol) and
// its corner's integrator (tx_hp_dhz), x16. The build runs once per transmission and may use 64 bits; the per-sample
// path doesn't.
#include "air_softmodem.h"

#include <string.h>

#include "air_syms.h"

// The pulses, ten samples a symbol over eight symbols each side, Q14, the taps summing to ten (a run of one symbol
// sits at its level). tools/air_pulses.py prints them: the formulas are the bench tools' (p25tool, nxdntool)
#define AIR_PULSE_OSR	10
#define AIR_PULSE_SPAN	8
#define AIR_PULSE_TAPS	(2 * AIR_PULSE_SPAN * AIR_PULSE_OSR + 1)

// C4FM (TIA-102.BAAA-A 9.3): raised cosine 0.2 times the shaper (pi f T) / sin(pi f T)
static const int16_t pulse_c4fm[AIR_PULSE_TAPS] = {
	16, 28, 34, 32, 23, 9, -8, -25, -38, -44, -39, -23,
	4, 38, 77, 115, 144, 159, 154, 126, 74, 0, -89, -184,
	-275, -349, -393, -397, -354, -262, -124, 49, 244, 439, 613, 742,
	805, 786, 677, 479, 201, -136, -500, -855, -1161, -1379, -1473, -1420,
	-1207, -838, -335, 265, 908, 1532, 2069, 2450, 2619, 2532, 2167, 1528,
	647, -418, -1581, -2738, -3774, -4570, -5013, -5011, -4497, -3439, -1844, 238,
	2719, 5474, 8351, 11183, 13798, 16030, 17737, 18809, 19174, 18809, 17737, 16030,
	13798, 11183, 8351, 5474, 2719, 238, -1844, -3439, -4497, -5011, -5013, -4570,
	-3774, -2738, -1581, -418, 647, 1528, 2167, 2532, 2619, 2450, 2069, 1532,
	908, 265, -335, -838, -1207, -1420, -1473, -1379, -1161, -855, -500, -136,
	201, 479, 677, 786, 805, 742, 613, 439, 244, 49, -124, -262,
	-354, -397, -393, -349, -275, -184, -89, 0, 74, 126, 154, 159,
	144, 115, 77, 38, 4, -23, -39, -44, -38, -25, -8, 9,
	23, 32, 34, 28, 16,
};
// NXDN (TS 1-A 3.4): root raised cosine 0.2 times the shaper sin(pi f T) / (pi f T)
static const int16_t pulse_nxdn[AIR_PULSE_TAPS] = {
	-22, -1, 21, 40, 55, 62, 60, 50, 34, 12, -11, -33,
	-49, -58, -58, -47, -28, -4, 23, 47, 65, 73, 68, 50,
	20, -19, -60, -98, -127, -140, -133, -104, -54, 12, 88, 164,
	230, 274, 287, 263, 200, 101, -27, -170, -312, -434, -519, -549,
	-514, -409, -238, -13, 245, 509, 746, 924, 1013, 987, 835, 554,
	161, -315, -828, -1323, -1733, -1993, -2037, -1813, -1282, -426, 750, 2215,
	3913, 5766, 7679, 9549, 11265, 12726, 13840, 14538, 14776, 14538, 13840, 12726,
	11265, 9549, 7679, 5766, 3913, 2215, 750, -426, -1282, -1813, -2037, -1993,
	-1733, -1323, -828, -315, 161, 554, 835, 987, 1013, 924, 746, 509,
	245, -13, -238, -409, -514, -549, -519, -434, -312, -170, -27, 101,
	200, 263, 287, 274, 230, 164, 88, 12, -54, -104, -133, -140,
	-127, -98, -60, -19, 20, 50, 68, 73, 65, 47, 23, -4,
	-28, -47, -58, -58, -49, -33, -11, 12, 34, 50, 60, 62,
	55, 40, 21, -1, -22,
};
// YSF (ysf.md 2): root raised cosine 0.2, no shaper
static const int16_t pulse_rrc[AIR_PULSE_TAPS] = {
	-48, -8, 35, 73, 103, 119, 119, 102, 70, 28, -19, -64,
	-101, -123, -127, -111, -77, -28, 29, 84, 130, 157, 161, 139,
	90, 21, -61, -144, -215, -263, -277, -251, -183, -77, 55, 199,
	336, 446, 510, 513, 447, 311, 115, -123, -378, -619, -814, -930,
	-943, -840, -616, -286, 124, 574, 1013, 1386, 1640, 1727, 1615, 1290,
	761, 61, -752, -1600, -2388, -3017, -3386, -3408, -3014, -2166, -858, 877,
	2970, 5318, 7791, 10241, 12515, 14465, 15961, 16902, 17223, 16902, 15961, 14465,
	12515, 10241, 7791, 5318, 2970, 877, -858, -2166, -3014, -3408, -3386, -3017,
	-2388, -1600, -752, 61, 761, 1290, 1615, 1727, 1640, 1386, 1013, 574,
	124, -286, -616, -840, -943, -930, -814, -619, -378, -123, 115, 311,
	447, 513, 510, 446, 336, 199, 55, -77, -183, -251, -277, -263,
	-215, -144, -61, 21, 90, 139, 161, 157, 130, 84, 29, -28,
	-77, -111, -127, -123, -101, -64, -19, 28, 70, 102, 119, 119,
	103, 73, 35, -8, -48,
};
#if CONFIG_M17
// M17 (m17.md 1): root raised cosine 0.5, no shaper
static const int16_t pulse_rrc50[AIR_PULSE_TAPS] = {
	-41, -37, -24, -6, 16, 35, 48, 52, 44, 27, 4, -21,
	-42, -54, -54, -41, -17, 13, 42, 64, 73, 66, 44, 9,
	-30, -67, -93, -100, -88, -56, -11, 39, 81, 107, 108, 82,
	33, -30, -94, -143, -166, -152, -101, -18, 80, 176, 247, 275,
	250, 171, 50, -91, -220, -305, -319, -246, -88, 132, 374, 582,
	695, 660, 438, 23, -556, -1229, -1891, -2409, -2641, -2453, -1738, -441,
	1435, 3816, 6563, 9480, 12334, 14881, 16891, 18179, 18623, 18179, 16891, 14881,
	12334, 9480, 6563, 3816, 1435, -441, -1738, -2453, -2641, -2409, -1891, -1229,
	-556, 23, 438, 660, 695, 582, 374, 132, -88, -246, -319, -305,
	-220, -91, 50, 171, 250, 275, 247, 176, 80, -18, -101, -152,
	-166, -143, -94, -30, 33, 82, 108, 107, 81, 39, -11, -56,
	-88, -100, -93, -67, -30, 9, 44, 66, 73, 64, 42, 13,
	-17, -41, -54, -54, -42, -21, 4, 27, 44, 52, 48, 35,
	16, -6, -24, -37, -41,
};
#endif

#define EQ_ONE		16384		// Q14
#define LEVEL_ONE	16		// hist's scale (shr_round by 4)
#define LEVEL_MAX	(64 * LEVEL_ONE)	// a level out of the low-end filter at most: 32 taps of hist times a
					// coefficient stay in 32 bits
#define BINS_MAX	(AIR_SOFTMODEM_TX_COEFS / 2)

typedef struct {
	const int16_t *pulse;		// every step-th tap of a pulse table: sps samples a symbol
	uint8_t step;
	int16_t center;			// the pulse's center, in output samples
	int16_t npulse;
	const int16_t *eq;
	int16_t eq_n, eq_at;
} resp_t;

static const int16_t eq_flat = EQ_ONE;

static const int16_t *pulse_of(const air_profile_t *p)
{
	if (p->shape == AIR_SHAPE_C4FM && p->shape_param == 20)
		return pulse_c4fm;
	if (p->shape == AIR_SHAPE_RRC && p->shape_param == 20)
		return p->shaper ? pulse_nxdn : pulse_rrc;
#if CONFIG_M17
	if (p->shape == AIR_SHAPE_RRC && p->shape_param == 50 && !p->shaper)
		return pulse_rrc50;
#endif
	return NULL;
}

uint32_t air_softmodem_tx_filter_fit(const air_profile_t *p, const hal_baseband_t *bb)
{
	uint32_t sps;

	if (!bb || !bb->tx_counts_per_khz || !p->sym_rate)
		return 0;
	if ((p->levels != 2 && p->levels != 4) || p->timing != AIR_TIMING_CONTINUOUS || !pulse_of(p))
		return 0;
	if (bb->tx_rate_hz % p->sym_rate)
		return 0;
	sps = bb->tx_rate_hz / p->sym_rate;
	if (sps != 5 && sps != 10)
		return 0;
	if (bb->tx_eq && (!bb->tx_eq_n || bb->tx_eq_at >= bb->tx_eq_n || bb->tx_eq_n > 255))
		return 0;
	// A low-end filter at the profile's rate, or at twice it (lf_level), within the ring
	if (bb->tx_lf) {
		uint32_t step = bb->tx_lf_rate == p->sym_rate ? 1 : bb->tx_lf_rate == 2u * p->sym_rate ? 2 : 0;

		if (!step || !bb->tx_lf_n || bb->tx_lf_at >= bb->tx_lf_n ||
		    (step == 1 ? bb->tx_lf_n : (bb->tx_lf_n - (bb->tx_lf_at & 1u)) / 2u + 1u) > AIR_SOFTMODEM_TX_LF)
			return 0;
	}
	// A high-pass corner to undo: below a tenth of the symbol rate, the integrator's leak below it
	if (bb->tx_hp_dhz && (bb->tx_hp_dhz > p->sym_rate || !bb->tx_hp_hold_dhz || bb->tx_hp_hold_dhz >= bb->tx_hp_dhz))
		return 0;
	// The band, as receive asks of a tap: a little past half the symbol rate, and down to where a run of one level
	// holds
	if (bb->tx_hi_hz < (uint32_t)p->sym_rate * 11 / 20 || bb->tx_lo_hz > p->sym_rate / (p->levels == 4 ? 100 : 20))
		return 0;
	return AIR_FIT_TX;
}

// The response at output sample tau (0: the symbol's center), Q28
static int64_t resp(const resp_t *r, int32_t tau)
{
	int64_t acc = 0;

	for (int32_t j = 0; j < r->npulse; j++) {
		int32_t q = tau + r->center + r->eq_at - j;

		if (q >= 0 && q < r->eq_n)
			acc += (int32_t)r->pulse[j * r->step] * r->eq[q];
	}
	return acc;
}

// a / b rounded to nearest, b > 0
static int64_t div_round(int64_t a, int64_t b)
{
	return a >= 0 ? (a + b / 2) / b : -((-a + b / 2) / b);
}

// div_round(a, b << 28): the shift leaves a divisor under 2^32 (a library call's quick path)
static int64_t div_round_q28(int64_t a, int32_t b)
{
	int64_t half = (int64_t)b << 27;

	return a >= 0 ? ((a + half) >> 28) / b : -(((-a + half) >> 28) / b);
}

// a / 2^s rounded (the per-sample path's: no divide)
static inline int32_t shr_round(int32_t a, uint8_t s)
{
	return (a + (1 << (s - 1))) >> s;
}

uint32_t air_softmodem_tx_fit(const air_profile_t *p, const hal_baseband_t *bb)
{
	return bb && bb->tx_start && bb->tx_write && bb->tx_stop ? air_softmodem_tx_filter_fit(p, bb) : 0;
}

bool air_softmodem_tx_open(air_softmodem_tx_t *m, const air_profile_t *p, const hal_baseband_t *bb)
{
	return bb && bb->tx_start && bb->tx_write && bb->tx_stop && air_softmodem_tx_filter_open(m, p, bb);
}

bool air_softmodem_tx_filter_open(air_softmodem_tx_t *m, const air_profile_t *p, const hal_baseband_t *bb)
{
	resp_t r;
	int32_t tau_min, tau_max, b0, nbins, best_lead = 0;
	uint32_t best = 0;

	if (!air_softmodem_tx_filter_fit(p, bb))
		return false;
	memset(m, 0, sizeof *m);
	m->sps = (uint8_t)(bb->tx_rate_hz / p->sym_rate);
	m->span = (uint8_t)(AIR_SOFTMODEM_TX_COEFS / m->sps);
	r.pulse = pulse_of(p);
	r.step = (uint8_t)(AIR_PULSE_OSR / m->sps);
	r.center = (int16_t)(AIR_PULSE_SPAN * m->sps);
	r.npulse = (int16_t)(2 * r.center + 1);
	r.eq = bb->tx_eq ? bb->tx_eq : &eq_flat;
	r.eq_n = (int16_t)(bb->tx_eq ? bb->tx_eq_n : 1);
	r.eq_at = (int16_t)(bb->tx_eq ? bb->tx_eq_at : 0);
	// Where the table goes: the window of span symbols with the most energy, from energies per symbol-long bin (in
	// the coefficients' memory, which is filled after). Bin b holds tau from (b - b0) x sps on
	tau_min = -(r.center + r.eq_at);
	tau_max = r.center + r.eq_n - 1 - r.eq_at;
	b0 = (-tau_min + m->sps - 1) / m->sps;
	nbins = (tau_max + b0 * m->sps) / m->sps + 1;
	if (nbins > BINS_MAX)
		nbins = BINS_MAX;
	for (int32_t b = 0; b < nbins; b++) {
		uint32_t e = 0;

		for (int32_t k = 0; k < m->sps; k++) {
			int32_t v = (int32_t)(resp(&r, (b - b0) * m->sps + k) >> 18);	// Q10

			e += (uint32_t)(v * v);
		}
		m->scratch[b] = e;
	}
	for (int32_t lead = 0; lead <= m->span; lead++) {
		uint32_t e = 0;

		for (int32_t i = 0; i < m->span; i++) {
			int32_t b = b0 - lead + i;

			if (b >= 0 && b < nbins)
				e += m->scratch[b];
		}
		if (e > best) {
			best = e;
			best_lead = lead;
		}
	}
	m->lead = (uint8_t)best_lead;
	// Q28 response to counts: the outer level is dev_outer_hz, a level unit a third of it
	for (int32_t ph = 0; ph < m->sps; ph++)
		for (int32_t i = 0; i < m->span; i++) {
			int64_t v = div_round_q28(resp(&r, (i - m->lead) * m->sps + ph) * p->dev_outer_hz *
							  bb->tx_counts_per_khz, 3000);

			m->coef[ph * m->span + i] = (int16_t)(v > 32767 ? 32767 : v < -32768 ? -32768 : v);
		}
	// The low-end filter's look-ahead delays the output too
	if (bb->tx_lf) {
		m->lf = bb->tx_lf;
		m->lf_n = bb->tx_lf_n;
		m->lf_step = (uint8_t)(bb->tx_lf_rate / p->sym_rate);
		m->lf_odd = (uint8_t)(m->lf_step == 2 && (bb->tx_lf_at & 1u));
		m->lead = (uint8_t)(m->lead + bb->tx_lf_at / m->lf_step);
	}
	// The high-pass corner's integrator: 2 pi fc / symbol rate a symbol, Q16 (41178 = 2 pi x 65536 / 10, fc in 0.1 Hz)
	if (bb->tx_hp_dhz) {
		m->hp_k = (uint16_t)div_round(41178 * (int64_t)bb->tx_hp_dhz, p->sym_rate);
		m->hp_leak = (uint16_t)div_round(41178 * (int64_t)bb->tx_hp_hold_dhz, p->sym_rate);
	}
	return true;
}

// The level out of the high-pass corner's undo (x16): the level plus the integral of the levels so far, which
// gives back what the corner takes from a run of one level. Without a corner, only the clamp
static int16_t hp_level(air_softmodem_tx_t *m, int32_t v)
{
	if (m->hp_k) {
		int32_t a = m->hp_acc + v * (int32_t)m->hp_k - (int32_t)(((int64_t)m->hp_acc * m->hp_leak) >> 16);

		// Held within the output's range: a long run can't wind it past what the clamp below lets out
		m->hp_acc = a > (LEVEL_MAX << 16) ? (LEVEL_MAX << 16) : a < -(LEVEL_MAX << 16) ? -(LEVEL_MAX << 16) : a;
		v += shr_round(m->hp_acc, 16);
	}
	return (int16_t)(v > LEVEL_MAX ? LEVEL_MAX : v < -LEVEL_MAX ? -LEVEL_MAX : v);
}

// Symbols the low-end filter reaches back, the newest included
static uint32_t lf_syms(const air_softmodem_tx_t *m)
{
	return m->lf_step == 1 ? m->lf_n : (uint32_t)(m->lf_n - m->lf_odd) / 2u + 1u;
}

// The level into the table for the symbol just in: through the low-end filter (tap i weighs the symbol i back from the
// newest) and the corner's undo, x16. At half the filter's rate the symbol j back weighs its tap c = 2j (+1 when tx_lf_at is odd) and half
// of each neighbor: a filter at twice the rate on each level held for two of its symbols, read halfway between them.
// The taps summed in pairs instead read it a half symbol late, and a filter with a step at the symbol's own tap (the
// low end's look-ahead) then came out about 1 dB high across the band
static int16_t lf_level(air_softmodem_tx_t *m, int8_t level)
{
	uint32_t at = (m->lv_at + 1u) & (AIR_SOFTMODEM_TX_LF - 1);
	const int16_t *lf = m->lf;
	const int8_t *lv = m->lv, *q = lv + at;
	int32_t n = m->lf_n, acc = 0;

	m->lv_at = (uint8_t)at;
	m->lv[at] = level;
	if (!lf)
		return hp_level(m, level * LEVEL_ONE);
	// The ring walked down from the newest, wrapping at most once (the taps span at most the ring). Word-sized
	// counters and a pointer, not a masked index: this runs every symbol
	if (m->lf_step == 1) {
		for (int32_t i = 0; i < n; i++) {
			acc += lf[i] * *q;
			q = q == lv ? lv + AIR_SOFTMODEM_TX_LF - 1 : q - 1;
		}
		acc *= 2;
	} else {
		for (int32_t c = m->lf_odd; c - 1 < n; c += 2) {
			int32_t k = (c > 0 ? lf[c - 1] : 0) + 2 * (c < n ? lf[c] : 0) + (c + 1 < n ? lf[c + 1] : 0);

			acc += k * *q;
			q = q == lv ? lv + AIR_SOFTMODEM_TX_LF - 1 : q - 1;
		}
	}
	return hp_level(m, shr_round(acc, 11));	// Q14, doubled, to x16
}

// hot: per symbol at the tap's rate, so on a part whose flash runs without wait states only at the start, it goes there
__attribute__((hot)) uint8_t air_softmodem_tx_sym(air_softmodem_tx_t *m, uint8_t dibit, int16_t *out)
{
	int32_t span = m->span, sps = m->sps, at = (m->hist_at + 1) & (span - 1);
	const int16_t *c = m->coef, *h = m->hist;

	m->hist_at = (uint8_t)at;
	m->hist[at] = lf_level(m, (int8_t)(dibit == AIR_SOFTMODEM_TX_NONE ? 0 : air_sym_level(dibit)));
	// Tap i weighs hist[(at - i) mod span]: the ring as two runs, at down to 0, then span - 1 down to at + 1, so the
	// inner loops index without a mask (24 kHz of output on a GD32F303 spent half the core in the masked form)
	for (int32_t ph = 0; ph < sps; ph++, c += span) {
		const int16_t *hp = h + at;
		int32_t acc = 0, i = 0;

		for (; i <= at; i++)
			acc += *hp-- * c[i];
		for (hp = h + span - 1; i < span; i++)
			acc += *hp-- * c[i];
		acc = shr_round(acc, 4);	// x16 to counts
		out[ph] = (int16_t)(acc > 32767 ? 32767 : acc < -32768 ? -32768 : acc);
	}
	return m->sps;
}

uint8_t air_softmodem_tx_tail(const air_softmodem_tx_t *m)
{
	uint8_t lf = m->lf ? (uint8_t)(lf_syms(m) - 1u) : 0;

	return (uint8_t)(m->span - 1 + lf);
}
