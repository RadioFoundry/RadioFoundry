// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The dPMR frames' fields (dpmr.h): the frame syncs and channel codes, the CRCs, the shortened Hamming code, the
// interleaver and the scrambler, the control channel field, the header and end information, the voice frames, and
// the dialed form of an address. Clause numbers are ETSI TS 102 490's.
#include "dpmr.h"

#include <string.h>

#include "../air/air_syms.h"

// ── Frame syncs (6.1) ──
const uint8_t dpmr_fs1[DPMR_FS1_SYMS / 4] = { 0x57, 0xFF, 0x5F, 0x75, 0xD5, 0x77 };
const uint8_t dpmr_fs2[DPMR_FS_SYMS / 4] = { 0x5F, 0xF7, 0x7D };
const uint8_t dpmr_fs3[DPMR_FS_SYMS / 4] = { 0x7D, 0xDF, 0xF5 };
const uint8_t dpmr_fs4[DPMR_FS1_SYMS / 4] = { 0xFD, 0x55, 0xF5, 0xDF, 0x7F, 0xDD };

// ── Channel codes (6.1.5): the twelve bits of each, in the order of TS 102 658 table 6.1 (code numbers 0 to 63).
// TS 102 490 tables 6.1 and 6.2 hold the same codes: Group A is numbers 1 to 16, Group B 48 to 63 ──
static const uint16_t cc_tab[DPMR_CC_COUNT] = {
	0x135, 0x145, 0x1A4, 0x1D4, 0x016, 0x066, 0x087, 0x0F7, 0x303, 0x373, 0x392, 0x3E2, 0x220, 0x250, 0x2B1, 0x2C1,
	0x529, 0x559, 0x5B8, 0x5C8, 0x40A, 0x47A, 0x49B, 0x4EB, 0x71F, 0x76F, 0x78E, 0x7FE, 0x63C, 0x64C, 0x6AD, 0x6DD,
	0x90D, 0x97D, 0x99C, 0x9EC, 0x82E, 0x85E, 0x8BF, 0x8CF, 0xB3B, 0xB4B, 0xBAA, 0xBDA, 0xA18, 0xA68, 0xA89, 0xAF9,
	0xD11, 0xD61, 0xD80, 0xDF0, 0xC32, 0xC42, 0xCA3, 0xCD3, 0xF27, 0xF57, 0xFB6, 0xFC6, 0xE04, 0xE74, 0xE95, 0xEE5,
};

uint16_t dpmr_cc_bits(uint8_t n)
{
	return cc_tab[n % DPMR_CC_COUNT];
}

// 7.1: a 0 goes as 01 (+3), a 1 as 11 (-3)
void dpmr_cc_put(uint8_t *syms, uint16_t at, uint8_t n)
{
	uint16_t v = dpmr_cc_bits(n);

	for (uint8_t i = 0; i < DPMR_FS_SYMS; i++)
		air_sym_put(syms, (uint16_t)(at + i), (v >> (11 - i)) & 1 ? 3 : 1);
}

uint8_t dpmr_cc_errs(const uint8_t *syms, uint16_t at, uint8_t n)
{
	uint16_t v = dpmr_cc_bits(n);
	uint8_t errs = 0;

	for (uint8_t i = 0; i < DPMR_FS_SYMS; i++)
		errs += air_sym_get(syms, (uint16_t)(at + i)) != ((v >> (11 - i)) & 1 ? 3 : 1);
	return errs;
}

uint8_t dpmr_cc_auto(uint32_t tx_hz, bool csf)
{
	// dPMR446 (tables 6.1 and 6.2): the 16 codes of a group over each 100 kHz
	if (tx_hz >= 446000000u && tx_hz < 446200000u) {
		uint8_t n = (uint8_t)(((tx_hz - 446000000u) / 6250u) % 16u);

		return (uint8_t)((csf ? 48u : 1u) + n);
	}
	// TS 102 658 6.1.5.1: 64 x the fraction of f / 0.4 MHz, less a half on a 6.25 kHz raster
	return (uint8_t)((tx_hz % 400000u) / 6250u);
}

// ── CRC (7.2): the data's bits first to last through the register, which starts at zero; its bits follow the data,
// the highest first ──
uint8_t dpmr_crc(const uint8_t *bits, uint16_t n, uint8_t width, uint8_t poly)
{
	uint8_t reg = 0, mask = (uint8_t)((1u << width) - 1u);

	for (uint16_t i = 0; i < n; i++) {
		uint8_t fb = (uint8_t)(((reg >> (width - 1)) ^ air_bit_get(bits, i)) & 1);

		reg = (uint8_t)((reg << 1) & mask);
		if (fb)
			reg ^= poly;
	}
	return reg;
}

#define CRC7_POLY	0x09	// x^7 + x^3 + 1
#define CRC8_POLY	0x07	// x^8 + x^2 + x + 1

// ── The shortened Hamming code (12,8) (7.3, table 7.1): the rows of the generator matrix's parity part, X7 first.
// They are x^11 .. x^4 modulo x^4 + x + 1 ──
static const uint8_t ham_par[8] = { 0xE, 0x7, 0xA, 0x5, 0xB, 0xC, 0x6, 0x3 };

static uint8_t ham_parity(uint8_t data)
{
	uint8_t p = 0;

	for (uint8_t i = 0; i < 8; i++)
		if (data & (0x80u >> i))
			p ^= ham_par[i];
	return p;
}

uint16_t dpmr_hamming_encode(uint8_t data)
{
	return (uint16_t)((uint16_t)data << 4 | ham_parity(data));
}

int dpmr_hamming_decode(uint16_t code, uint8_t *data)
{
	uint8_t d = (uint8_t)(code >> 4);
	uint8_t syn = (uint8_t)(ham_parity(d) ^ (code & 0xF));

	*data = d;
	if (!syn)
		return 0;
	if (!(syn & (syn - 1)))
		return 1;		// one parity bit
	for (uint8_t i = 0; i < 8; i++) {
		if (ham_par[i] == syn) {
			*data = (uint8_t)(d ^ (0x80u >> i));
			return 1;
		}
	}
	return -1;
}

// ── The scrambler (7.4, figure 3): S9 to S1 all ones at the start of a block, the output S1, S5 + S1 into S9 ──
void dpmr_pn(uint8_t *out, uint16_t n)
{
	uint16_t reg = 0x1FF;		// bit 0 is S1

	for (uint16_t i = 0; i < n; i++) {
		air_bit_put(out, i, reg & 1);
		reg = (uint16_t)((reg >> 1) | (((reg ^ (reg >> 4)) & 1) << 8));
	}
}

// ── A coded block: `bytes` octets, each a Hamming code word, interleaved over a matrix of 12 rows written by columns
// and read by rows (7.5; cols 0: as they are), then scrambled ──
#define BLOCK_BYTES_MAX	10

static uint16_t block_pos(uint16_t i, uint8_t cols)
{
	return cols ? (uint16_t)((i % 12u) * cols + i / 12u) : i;
}

static void block_put(uint8_t *syms, uint16_t at, const uint8_t *data, uint8_t bytes, uint8_t cols)
{
	uint8_t pn[BLOCK_BYTES_MAX * 12 / 8];

	dpmr_pn(pn, (uint16_t)(bytes * 12u));
	for (uint8_t b = 0; b < bytes; b++) {
		uint16_t cw = dpmr_hamming_encode(data[b]);

		for (uint8_t k = 0; k < 12; k++) {
			uint16_t p = block_pos((uint16_t)(b * 12u + k), cols);

			air_bit_put(syms, (uint16_t)(2u * at + p), (uint8_t)(((cw >> (11 - k)) & 1) ^ air_bit_get(pn, p)));
		}
	}
}

static int block_get(const uint8_t *syms, uint16_t at, uint8_t *data, uint8_t bytes, uint8_t cols)
{
	uint8_t pn[BLOCK_BYTES_MAX * 12 / 8];
	int errs = 0;
	bool bad = false;

	dpmr_pn(pn, (uint16_t)(bytes * 12u));
	for (uint8_t b = 0; b < bytes; b++) {
		uint16_t cw = 0;
		int e;

		for (uint8_t k = 0; k < 12; k++) {
			uint16_t p = block_pos((uint16_t)(b * 12u + k), cols);

			cw = (uint16_t)(cw << 1 | (air_bit_get(syms, (uint16_t)(2u * at + p)) ^ air_bit_get(pn, p)));
		}
		e = dpmr_hamming_decode(cw, &data[b]);
		if (e < 0)
			bad = true;
		else
			errs += e;
	}
	return bad ? -1 : errs;
}

// Fields, most significant bit first
static void field_put(uint8_t *p, uint16_t *at, uint32_t v, uint8_t n)
{
	while (n--)
		air_bit_put(p, (*at)++, (uint8_t)((v >> n) & 1));
}

static uint32_t field_get(const uint8_t *p, uint16_t *at, uint8_t n)
{
	uint32_t v = 0;

	while (n--)
		v = v << 1 | air_bit_get(p, (*at)++);
	return v;
}

// ── The control channel field (7.6, 9.1): 41 bits, CRC7, six code words, the 12 x 6 interleaver ──
void dpmr_cch_put(uint8_t *syms, uint16_t at, const dpmr_cch_t *c)
{
	uint8_t d[6] = { 0 };
	uint16_t i = 0;

	field_put(d, &i, c->fn, 2);
	field_put(d, &i, c->id, 12);
	field_put(d, &i, c->mode, 3);
	field_put(d, &i, c->version, 2);
	field_put(d, &i, c->format, 2);
	field_put(d, &i, 0, 2);
	field_put(d, &i, c->sld, 18);
	field_put(d, &i, dpmr_crc(d, 41, 7, CRC7_POLY), 7);
	block_put(syms, at, d, 6, 6);
}

int dpmr_cch_get(const uint8_t *syms, uint16_t at, dpmr_cch_t *c)
{
	uint8_t d[6];
	uint16_t i = 0;
	int errs = block_get(syms, at, d, 6, 6);

	if (errs < 0 || dpmr_crc(d, 41, 7, CRC7_POLY) != (d[5] & 0x7F))
		return -1;
	c->fn = (uint8_t)field_get(d, &i, 2);
	c->id = (uint16_t)field_get(d, &i, 12);
	c->mode = (uint8_t)field_get(d, &i, 3);
	c->version = (uint8_t)field_get(d, &i, 2);
	c->format = (uint8_t)field_get(d, &i, 2);
	i = (uint16_t)(i + 2);
	c->sld = field_get(d, &i, 18);
	return errs;
}

// ── The header information (7.7, 9.5): 72 bits, CRC8, ten code words, the 12 x 10 interleaver ──
void dpmr_hi_put(uint8_t *syms, uint16_t at, const dpmr_hi_t *h)
{
	uint8_t d[10] = { 0 };
	uint16_t i = 0;

	field_put(d, &i, h->type, 4);
	field_put(d, &i, h->called, 24);
	field_put(d, &i, h->own, 24);
	field_put(d, &i, h->mode, 3);
	field_put(d, &i, h->version, 2);
	field_put(d, &i, h->format, 2);
	field_put(d, &i, 0, 2);
	field_put(d, &i, h->ci, 11);
	d[9] = dpmr_crc(d, 72, 8, CRC8_POLY);
	block_put(syms, at, d, 10, 10);
}

int dpmr_hi_get(const uint8_t *syms, uint16_t at, dpmr_hi_t *h)
{
	uint8_t d[10];
	uint16_t i = 0;
	int errs = block_get(syms, at, d, 10, 10);

	if (errs < 0 || dpmr_crc(d, 72, 8, CRC8_POLY) != d[9])
		return -1;
	h->type = (uint8_t)field_get(d, &i, 4);
	h->called = field_get(d, &i, 24);
	h->own = field_get(d, &i, 24);
	h->mode = (uint8_t)field_get(d, &i, 3);
	h->version = (uint8_t)field_get(d, &i, 2);
	h->format = (uint8_t)field_get(d, &i, 2);
	i = (uint16_t)(i + 2);
	h->ci = (uint16_t)field_get(d, &i, 11);
	return errs;
}

// ── The end information (7.8, 9.6, figure 11): 17 bits, CRC7, three code words, not interleaved; the 36 bits go
// twice, each copy scrambled from the scrambler's start ──
void dpmr_end_put(uint8_t *syms, uint16_t at, const dpmr_end_t *e)
{
	uint8_t d[3] = { 0 };
	uint16_t i = 0;

	field_put(d, &i, e->type, 2);
	field_put(d, &i, e->arq, 2);
	field_put(d, &i, e->wait, 4);
	field_put(d, &i, e->status, 5);
	field_put(d, &i, 0, 4);
	field_put(d, &i, dpmr_crc(d, 17, 7, CRC7_POLY), 7);
	block_put(syms, at, d, 3, 0);
	block_put(syms, (uint16_t)(at + DPMR_END_SYMS / 2), d, 3, 0);
}

int dpmr_end_get(const uint8_t *syms, uint16_t at, dpmr_end_t *e)
{
	for (uint8_t copy = 0; copy < 2; copy++) {
		uint8_t d[3];
		uint16_t i = 0;
		int errs = block_get(syms, (uint16_t)(at + copy * (DPMR_END_SYMS / 2)), d, 3, 0);

		if (errs < 0 || dpmr_crc(d, 17, 7, CRC7_POLY) != (d[2] & 0x7F))
			continue;
		e->type = (uint8_t)field_get(d, &i, 2);
		e->arq = (uint8_t)field_get(d, &i, 2);
		e->wait = (uint8_t)field_get(d, &i, 4);
		e->status = (uint8_t)field_get(d, &i, 5);
		return errs;
	}
	return -1;
}

// ── Voice (figure 6): the 72 bits as they are ──
void dpmr_tch_put(uint8_t *syms, uint8_t n, const uint8_t in[DPMR_VOICE_BYTES])
{
	memcpy(&syms[DPMR_TCH_SYM(n) / 4], in, DPMR_VOICE_BYTES);
}

void dpmr_tch_get(const uint8_t *syms, uint8_t n, uint8_t out[DPMR_VOICE_BYTES])
{
	memcpy(out, &syms[DPMR_TCH_SYM(n) / 4], DPMR_VOICE_BYTES);
}

// ── Dialed numbers (annex A) ──
static const uint32_t dial_weight[7] = { 1464100u, 146410u, 14641u, 1331u, 121u, 11u, 1u };

bool dpmr_dial_to_id(const char *s, uint32_t *id)
{
	uint32_t v = 0;
	uint8_t stars = 0;

	for (uint8_t i = 0; i < 7; i++) {
		char c = s[i];

		if (c == '*') {
			stars++;
			v += 10u * dial_weight[i];
		} else if (c >= '0' && c <= '9') {
			v += (uint32_t)(c - '0') * dial_weight[i];
		} else {
			return false;
		}
	}
	if (s[7] != '\0')
		return false;
	// Tables A.3 and A.4: every station of a prefix, and every station
	if (stars == 7) {
		*id = DPMR_ID_ALL;
		return true;
	}
	if (stars == 6 && s[0] != '*') {
		*id = DPMR_ID_ALL_FIRST + (uint32_t)(s[0] - '0');
		return true;
	}
	if (s[0] == '*' || s[1] == '*' || s[2] == '*' || v == 0)
		return false;
	*id = v;
	return true;
}

bool dpmr_id_to_dial(uint32_t id, char out[8])
{
	uint32_t v = id;

	out[7] = '\0';
	if (id >= DPMR_ID_ALL_FIRST && id <= DPMR_ID_ALL) {
		memset(out, '*', 7);
		if (id != DPMR_ID_ALL)
			out[0] = (char)('0' + (id - DPMR_ID_ALL_FIRST));
		return true;
	}
	for (uint8_t i = 0; i < 7; i++) {
		uint32_t k = v / dial_weight[i];

		// The first three are decimal, the last four base 11 with * as ten
		if (k > (i < 3 ? 9u : 10u)) {
			out[0] = '\0';
			return false;
		}
		out[i] = k == 10 ? '*' : (char)('0' + k);
		v -= k * dial_weight[i];
	}
	if (id == 0) {
		out[0] = '\0';
		return false;
	}
	return true;
}
