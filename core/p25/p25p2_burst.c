// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// P25 Phase 2 outbound bursts: ISCH, DUID, voice frames, the signaling payload and the encryption sync (p25p2.h,
// docs/spec/p25-phase2.md).
#include "../config.h"
#if CONFIG_P25_PHASE2	// the whole file
#include "p25p2.h"

#include <string.h>

#include "../air/air_syms.h"
#include "../dmr/ambe/ambeFec.h"
#include "../fec/rs63.h"

// ── ISCH ──
// The (40,9,16) code (BBAC 5.5): information bit 8 takes the first row; every codeword is XORed with the offset
static const uint64_t isch_row[9] = {
	0x8816CE36D7ull, 0x201DFD4F64ull, 0x100F4B1758ull, 0x0C00DED18Eull, 0x020807F7FFull,
	0x09048D9B72ull, 0x009DA3A171ull, 0x0058CBAA4Eull, 0x00343D8597ull,
};
#define ISCH_OFFSET	0x184229D461ull

// Bits set in a's 32 and b's 8. In bytes to the last step: the ISCH decoder counts 512 times a burst
static uint8_t pop32_8(uint32_t a, uint32_t b)
{
	a -= (a >> 1) & 0x55555555u;
	b -= (b >> 1) & 0x55u;
	a = (a & 0x33333333u) + ((a >> 2) & 0x33333333u);
	b = (b & 0x33u) + ((b >> 2) & 0x33u);
	a = ((a + (a >> 4)) & 0x0F0F0F0Fu) + ((b + (b >> 4)) & 0x0Fu);
	return (uint8_t)((a * 0x01010101u) >> 24);
}

static uint8_t pop40(uint64_t x)
{
	return pop32_8((uint32_t)x, (uint32_t)(x >> 32) & 0xFFu);
}

uint64_t p25p2_isch_encode(uint16_t info)
{
	uint64_t w = ISCH_OFFSET;

	for (uint8_t i = 0; i < 9; i++)
		if (info & (0x100u >> i))
			w ^= isch_row[i];
	return w;
}

int p25p2_isch_decode(uint64_t w, uint16_t *info, uint8_t *errs)
{
	uint8_t best = 41, ds = pop40(w ^ P25P2_S_ISCH), dc = pop40(w ^ P25P2_S_ISCH_CCH);
	uint16_t bi = 0;
	uint64_t x = w ^ ISCH_OFFSET;

	if (dc < ds)
		ds = dc;
	// The codewords are 16 bits apart and 14 from either sync: within the correction limit there is one match
	if (ds <= P25P2_ISCH_CORRECT) {
		*errs = ds;
		return P25P2_ISCH_SYNC;
	}
	// Every codeword in Gray code order: one row in or out per step
	for (uint16_t g = 0; g < 512; g++) {
		uint8_t d;

		if (g) {
			uint8_t bit = (uint8_t)__builtin_ctz(g);	// Gray code g ^ (g >> 1) changes this bit at step g

			x ^= isch_row[8 - bit];
		}
		d = pop40(x);
		if (d < best) {
			best = d;
			bi = (uint16_t)(g ^ (g >> 1));
			if (best <= P25P2_ISCH_CORRECT)
				break;
		}
	}
	if (best > P25P2_ISCH_CORRECT)
		return P25P2_ISCH_NONE;
	*info = bi;
	*errs = best;
	return P25P2_ISCH_INFO;
}

int p25p2_isch_pos(uint16_t info)
{
	uint8_t chan = P25P2_ISCH_CHAN(info), loc = P25P2_ISCH_LOC(info);

	return chan > 1 || loc > 2 ? -1 : 4 * loc + chan;
}

uint64_t p25p2_isch_get(const uint8_t *prev, const uint8_t *next)
{
	uint64_t w = 0;

	for (uint16_t i = 0; i < P25P2_ISCH_SYMS; i++)
		w = (w << 2) | air_sym_get(prev, (uint16_t)(P25P2_BURST_SYMS - P25P2_ISCH_SYMS + i));
	for (uint16_t i = 0; i < P25P2_ISCH_SYMS; i++)
		w = (w << 2) | air_sym_get(next, i);
	return w;
}

// ── DUID ──
static const uint8_t duid_sym[4] = { 10, 47, 132, 169 };

uint8_t p25p2_duid_encode(uint8_t duid)
{
	static const uint8_t par[4] = { 0xD, 0xB, 0xE, 0x7 };	// table 5-2, information bit 3 first
	uint8_t p = 0;

	for (uint8_t i = 0; i < 4; i++)
		if (duid & (8u >> i))
			p ^= par[i];
	return (uint8_t)((duid & 15) << 4 | p);
}

int p25p2_duid_decode(uint8_t w)
{
	// The defined values only (table 5-3): a reserved one is as good as an error
	static const uint8_t defined[6] = { P25P2_DUID_4V, P25P2_DUID_SACCH_S, P25P2_DUID_2V, P25P2_DUID_FACCH_S,
					    P25P2_DUID_SACCH, P25P2_DUID_FACCH };

	for (uint8_t i = 0; i < 6; i++) {
		uint8_t x = w ^ p25p2_duid_encode(defined[i]);

		if (!(x & (x - 1)))	// none or one bit off: the code's distance 4 makes it the only one
			return defined[i];
	}
	return -1;
}

int p25p2_duid_get(const uint8_t *burst)
{
	uint8_t w = 0;

	for (uint8_t i = 0; i < 4; i++)
		w = (uint8_t)(w << 2 | air_sym_get(burst, duid_sym[i]));
	return p25p2_duid_decode(w);
}

void p25p2_duid_put(uint8_t *burst, uint8_t duid)
{
	uint8_t w = p25p2_duid_encode(duid);

	for (uint8_t i = 0; i < 4; i++)
		air_sym_put(burst, duid_sym[i], (uint8_t)(w >> (6 - 2 * i)));
}

// ── Voice ──
static const uint8_t voice_sym[4] = { 11, 48, 96, 133 };

// The bits of a frame's 36 symbols in air order (bit 1 then bit 0 of each, BBAC-1 tables E-5, E-7): code word << 5 |
// its bit
#define V(w, b)	((w) << 5 | (b))
static const uint8_t voice_map[72] = {
	V(0, 23), V(0, 5), V(1, 10), V(2, 3), V(0, 22), V(0, 4), V(1, 9), V(2, 2), V(0, 21), V(0, 3), V(1, 8), V(2, 1),
	V(0, 20), V(0, 2), V(1, 7), V(2, 0), V(0, 19), V(0, 1), V(1, 6), V(3, 13), V(0, 18), V(0, 0), V(1, 5), V(3, 12),
	V(0, 17), V(1, 22), V(1, 4), V(3, 11), V(0, 16), V(1, 21), V(1, 3), V(3, 10), V(0, 15), V(1, 20), V(1, 2), V(3, 9),
	V(0, 14), V(1, 19), V(1, 1), V(3, 8), V(0, 13), V(1, 18), V(1, 0), V(3, 7), V(0, 12), V(1, 17), V(2, 10), V(3, 6),
	V(0, 11), V(1, 16), V(2, 9), V(3, 5), V(0, 10), V(1, 15), V(2, 8), V(3, 4), V(0, 9), V(1, 14), V(2, 7), V(3, 3),
	V(0, 8), V(1, 13), V(2, 6), V(3, 2), V(0, 7), V(1, 12), V(2, 5), V(3, 1), V(0, 6), V(1, 11), V(2, 4), V(3, 0),
};
#undef V

void p25p2_voice_get(const uint8_t *burst, uint8_t n, uint8_t frame[P25P2_VOICE_BYTES])
{
	uint32_t c[4] = { 0, 0, 0, 0 };
	uint16_t at = (uint16_t)(2 * voice_sym[n & 3]);

	for (uint8_t k = 0; k < 72; k++)
		if (air_bit_get(burst, (uint16_t)(at + k)))
			c[voice_map[k] >> 5] |= 1ul << (voice_map[k] & 31);
	ambeInterleave(c, frame);
}

void p25p2_voice_put(uint8_t *burst, uint8_t n, const uint8_t frame[P25P2_VOICE_BYTES])
{
	uint32_t c[4];
	uint16_t at = (uint16_t)(2 * voice_sym[n & 3]);

	ambeDeinterleave(frame, c);
	for (uint8_t k = 0; k < 72; k++)
		air_bit_put(burst, (uint16_t)(at + k), (uint8_t)((c[voice_map[k] >> 5] >> (voice_map[k] & 31)) & 1));
}

// ── Signaling payload: symbols 11..168 but the DUIDs and, in a FACCH, the sync at 79..99; the PDU's bits first,
// then the parity's, each most significant first ──
#define PAY_FIRST	11
#define PAY_LAST	168
#define SYNC_FIRST	79
#define SYNC_LAST	99
#define RS_PAR		28

static bool pay_skip(uint16_t s, bool facch)
{
	return s == 47 || s == 132 || (facch && s >= SYNC_FIRST && s <= SYNC_LAST);
}

// Hexbit codeword <-> payload. cw: the PDU's hexbits, then the parity's 28 (the punctured ones last, never sent)
static void pay_to_cw(const uint8_t *burst, bool facch, uint8_t *cw)
{
	uint16_t k = 0;

	memset(cw, 0, FEC_RS_MAX_N);
	for (uint16_t s = PAY_FIRST; s <= PAY_LAST; s++) {
		if (pay_skip(s, facch))
			continue;
		cw[k / 3] = (uint8_t)(cw[k / 3] << 2 | air_sym_get(burst, s));
		k++;
	}
}

static void cw_to_pay(uint8_t *burst, bool facch, const uint8_t *cw)
{
	uint16_t k = 0;

	for (uint16_t s = PAY_FIRST; s <= PAY_LAST; s++) {
		if (pay_skip(s, facch))
			continue;
		air_sym_put(burst, s, (uint8_t)(cw[k / 3] >> (4 - 2 * (k % 3))));
		k++;
	}
}

static fec_rs_code_t oemi_code(bool facch)
{
	return facch ? FEC_RS_54_26_29 : FEC_RS_58_30_29;
}

int p25p2_oemi_decode(const uint8_t *burst, bool facch, uint8_t pdu[P25P2_PDU_BYTES])
{
	fec_rs_code_t code = oemi_code(facch);
	uint8_t n = (uint8_t)fec_rs63_n(code), k = (uint8_t)fec_rs63_k(code);
	uint8_t punct = (uint8_t)(n - k - (facch ? 19 : 22));	// parity hexbits never sent
	uint8_t cw[FEC_RS_MAX_N], era[RS_PAR];
	int r;

	pay_to_cw(burst, facch, cw);
	for (uint8_t i = 0; i < punct; i++)
		era[i] = (uint8_t)(n - punct + i);
	r = fec_rs63_decode(code, cw, era, punct);
	if (r < 0)
		return -1;
	// What the punctured symbols took is no error on air
	for (uint8_t i = 0; i < punct; i++)
		r -= cw[era[i]] != 0;
	memset(pdu, 0, P25P2_PDU_BYTES);
	for (uint16_t i = 0; i < 6u * k; i++)
		air_bit_put(pdu, i, (uint8_t)((cw[i / 6] >> (5 - i % 6)) & 1));
	return r;
}

void p25p2_oemi_encode(uint8_t *burst, bool facch, const uint8_t pdu[P25P2_PDU_BYTES])
{
	fec_rs_code_t code = oemi_code(facch);
	uint8_t k = (uint8_t)fec_rs63_k(code);
	uint8_t cw[FEC_RS_MAX_N];

	memset(cw, 0, sizeof cw);
	for (uint16_t i = 0; i < 6u * k; i++)
		cw[i / 6] = (uint8_t)(cw[i / 6] << 1 | air_bit_get(pdu, i));
	fec_rs63_encode(code, cw);
	cw_to_pay(burst, facch, cw);
}

// ── Encryption sync ──
#define ESS_B_FIRST	84	// ESS-A follows on to 168, around the DUID at 132

static void ess_get(const uint8_t *burst, uint8_t *hex, uint8_t nhex)
{
	uint16_t s = ESS_B_FIRST;

	for (uint8_t h = 0; h < nhex; h++) {
		hex[h] = 0;
		for (uint8_t j = 0; j < 3; j++, s++) {
			if (s == 132)
				s++;
			hex[h] = (uint8_t)(hex[h] << 2 | air_sym_get(burst, s));
		}
	}
}

static void ess_put(uint8_t *burst, const uint8_t *hex, uint8_t nhex)
{
	uint16_t s = ESS_B_FIRST;

	for (uint8_t h = 0; h < nhex; h++)
		for (uint8_t j = 0; j < 3; j++, s++) {
			if (s == 132)
				s++;
			air_sym_put(burst, s, (uint8_t)(hex[h] >> (4 - 2 * j)));
		}
}

void p25p2_ess_b_get(const uint8_t *burst, uint8_t hex[P25P2_ESS_B_HEX])
{
	ess_get(burst, hex, P25P2_ESS_B_HEX);
}

void p25p2_ess_b_put(uint8_t *burst, const uint8_t hex[P25P2_ESS_B_HEX])
{
	ess_put(burst, hex, P25P2_ESS_B_HEX);
}

void p25p2_ess_a_get(const uint8_t *burst, uint8_t hex[P25P2_ESS_PAR])
{
	ess_get(burst, hex, P25P2_ESS_PAR);
}

void p25p2_ess_a_put(uint8_t *burst, const uint8_t hex[P25P2_ESS_PAR])
{
	ess_put(burst, hex, P25P2_ESS_PAR);
}

int p25p2_ess_decode(uint8_t cw[P25P2_ESS_HEX + P25P2_ESS_PAR])
{
	return fec_rs63_decode(FEC_RS_44_16_29, cw, NULL, 0);
}

#endif
