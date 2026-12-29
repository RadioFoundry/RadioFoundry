// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The dPMR frame codec and call layer (core/dpmr): the syncs, channel codes, Hamming code, interleaver, scrambler
// and CRCs against what ETSI TS 102 490 prints (its tables and figures, written out here a second time, apart from
// the code's), the fields through bit errors, the dialed numbers of annex A, and calls through the framer: a whole
// call, late entry, another channel code, a call cut off, an over that ends inside a superframe.
// Voice frames are made-up 72-bit patterns.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "dpmr/dpmr.h"
#include "air/air_syms.h"

static int failures, checks;
#define CHECK(c, ...) do { checks++; if (!(c)) { failures++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static uint32_t rng_state = 0x0D9312;
static uint32_t rng(void)
{
	rng_state ^= rng_state << 13;
	rng_state ^= rng_state >> 17;
	rng_state ^= rng_state << 5;
	return rng_state;
}

// ── The standard, written out again ──
// 6.1.1 to 6.1.4, as bits
static const char *fs1_bits = "010101111111111101011111011101011101010101110111";
static const char *fs2_bits = "010111111111011101111101";
static const char *fs3_bits = "011111011101111111110101";
static const char *fs4_bits = "111111010101010111110101110111110111111111011101";

// Table 7.1, the generator matrix: rows 1 to 8, columns X7..X0 then C3..C0
static const char *gen[8] = {
	"100000001110", "010000000111", "001000001010", "000100000101",
	"000010001011", "000001001100", "000000100110", "000000010011",
};

static uint16_t ref_hamming(uint8_t d)
{
	uint16_t cw = 0;

	for (uint8_t row = 0; row < 8; row++)
		if (d & (0x80u >> row))
			cw ^= (uint16_t)strtoul(gen[row], NULL, 2);
	return cw;
}

// Figure 3: nine stages S9..S1, all ones; the output is S1, S5 + S1 goes into S9
static void ref_pn(uint8_t *out, uint16_t n)
{
	uint8_t s[10];

	for (uint8_t i = 1; i <= 9; i++)
		s[i] = 1;
	for (uint16_t k = 0; k < n; k++) {
		uint8_t fb = s[5] ^ s[1];

		out[k] = s[1];
		for (uint8_t i = 1; i < 9; i++)
			s[i] = s[i + 1];
		s[9] = fb;
	}
}

// 7.2: the remainder of the bits times x^width by the polynomial (long division, bit by bit)
static uint8_t ref_crc(const uint8_t *bits, uint16_t n, uint8_t width, uint16_t poly_full)
{
	uint8_t work[96];

	memcpy(work, bits, n);
	memset(work + n, 0, width);
	for (uint16_t i = 0; i < n; i++) {
		if (!work[i])
			continue;
		for (uint8_t k = 0; k <= width; k++)
			work[i + k] ^= (uint8_t)((poly_full >> (width - k)) & 1);
	}
	uint8_t r = 0;

	for (uint8_t k = 0; k < width; k++)
		r = (uint8_t)(r << 1 | work[n + k]);
	return r;
}

// A block as 7.6 and 7.7 build it: data bits with their CRC, bytes to code words, the interleaver written down the
// columns and read along the rows (table 7.2: 1, 13, 25 ...), the scrambler
static void ref_block(const uint8_t *bits, uint8_t nbytes, bool interleave, uint8_t *chan)
{
	uint8_t coded[120], pn[120];
	uint16_t n = (uint16_t)(nbytes * 12);

	for (uint8_t b = 0; b < nbytes; b++) {
		uint8_t d = 0;

		for (uint8_t k = 0; k < 8; k++)
			d = (uint8_t)(d << 1 | bits[b * 8 + k]);
		for (uint8_t k = 0; k < 12; k++)
			coded[b * 12 + k] = (uint8_t)((ref_hamming(d) >> (11 - k)) & 1);
	}
	ref_pn(pn, n);
	for (uint16_t out = 0; out < n; out++) {
		// Row r, column c of the matrix holds input bit 12 c + r; the output reads row by row
		uint16_t row = (uint16_t)(out / nbytes), col = (uint16_t)(out % nbytes);
		uint16_t in = interleave ? (uint16_t)(12 * col + row) : out;

		chan[out] = coded[in] ^ pn[out];
	}
}

static void bits_of(uint8_t *bits, uint16_t *at, uint32_t v, uint8_t n)
{
	while (n--)
		bits[(*at)++] = (uint8_t)((v >> n) & 1);
}

static void testSyncs(void)
{
	static const struct { const uint8_t *syms; const char *bits; const char *name; } s[] = {
		{ dpmr_fs1, NULL, "FS1" }, { dpmr_fs2, NULL, "FS2" }, { dpmr_fs3, NULL, "FS3" }, { dpmr_fs4, NULL, "FS4" },
	};
	const char *bits[4] = { fs1_bits, fs2_bits, fs3_bits, fs4_bits };

	for (uint8_t i = 0; i < 4; i++) {
		uint16_t n = (uint16_t)strlen(bits[i]), bad = 0;

		for (uint16_t k = 0; k < n; k++)
			bad += air_bit_get(s[i].syms, k) != (uint8_t)(bits[i][k] - '0');
		CHECK(bad == 0, "%s: %u bits differ from 6.1", s[i].name, bad);
	}
	// What the framer looks for is what the codec sends
	const air_profile_t *p = &dpmr_air_mode.profile;

	// The header's: the preamble's last eight symbols, then FS1's first half, the frame starting at FS1
	CHECK(p->nsyncs == 3 && p->sync[0].nsyms == 20 && p->sync[0].frame_at == 8 && p->sync[0].syms[0] == 0x5F &&
	      p->sync[0].syms[1] == 0x5F && !memcmp(&p->sync[0].syms[2], dpmr_fs1, 3) &&
	      (p->sync[0].flags & AIR_SYNC_START_ONLY), "the profile's FS1 (the preamble's tail and its first half)");
	CHECK(p->sync[1].nsyms == 12 && !memcmp(p->sync[1].syms, dpmr_fs2, 3), "the profile's FS2");
	CHECK(p->sync[2].nsyms == 12 && !memcmp(p->sync[2].syms, dpmr_fs3, 3), "the profile's FS3");
	// 12.2: 2400 symbols/s, 1050 Hz, root raised cosine 0.2
	CHECK(p->sym_rate == 2400 && p->levels == 4 && p->dev_outer_hz == 1050 && p->shape == AIR_SHAPE_RRC &&
	      p->shape_param == 20, "the physical layer of 12.2");
	// No pattern looked for is within two symbols of another (over the shorter one's length, and FS1's half against
	// the others too), or of the preamble at any of its four phases
	for (uint8_t k = 0, d2 = 0, d3 = 0; k < 12; k++) {
		d2 += air_sym_get(dpmr_fs1, k) != air_sym_get(dpmr_fs2, k);
		d3 += air_sym_get(dpmr_fs1, k) != air_sym_get(dpmr_fs3, k);
		CHECK(k < 11 || (d2 >= 3 && d3 >= 3), "FS1's first half is %u and %u symbols from FS2 and FS3", d2, d3);
	}
	for (uint8_t i = 0; i < p->nsyncs; i++) {
		for (uint8_t j = 0; j < p->nsyncs + 4; j++) {
			uint8_t d = 0, n = j < p->nsyncs && p->sync[j].nsyms < p->sync[i].nsyms ? p->sync[j].nsyms : p->sync[i].nsyms;

			for (uint8_t k = 0; k < n; k++) {
				uint8_t other = j < p->nsyncs ? air_sym_get(p->sync[j].syms, k) : (uint8_t)(((k + j) & 2) ? 3 : 1);

				d += air_sym_get(p->sync[i].syms, k) != other;
			}
			CHECK(j == i || d >= 3, "sync %u is %u symbols from %s %u", i, d, j < p->nsyncs ? "sync" : "preamble phase", j);
		}
	}
	// Every sync symbol is an outer one: the dibits are 01 or 11 only
	for (uint8_t i = 0; i < p->nsyncs; i++)
		for (uint8_t k = 0; k < p->sync[i].nsyms; k++)
			CHECK(air_sym_get(p->sync[i].syms, k) & 1, "sync %u symbol %u is an outer symbol", i, k);
}

static void testChannelCodes(void)
{
	// TS 102 490 table 6.1: the first and last codes of Group A and Group B with their frequencies, and two of the
	// reserved ones; TS 102 658 table 6.1: code numbers 0 and 63
	static const struct { uint8_t n; uint32_t hex; uint32_t hz; bool csf; } rows[] = {
		{ 1, 0x577577, 446003125, false }, { 2, 0x57DD75, 446009375, false }, { 16, 0x775DD7, 446096875, false },
		{ 1, 0x577577, 446103125, false }, { 16, 0x775DD7, 446196875, false },
		{ 48, 0xF75757, 446003125, true }, { 63, 0xFDFD77, 446096875, true }, { 56, 0xFF5D7F, 446153125, true },
		{ 17, 0x7777D7, 0, false }, { 47, 0xDDFFD7, 0, false }, { 0, 0x575F77, 0, false }, { 57, 0xFF777F, 0, false },
	};
	uint8_t syms[6];

	for (uint8_t i = 0; i < sizeof rows / sizeof rows[0]; i++) {
		memset(syms, 0, sizeof syms);
		dpmr_cc_put(syms, 4, rows[i].n);
		uint32_t got = (uint32_t)(syms[1] << 16 | syms[2] << 8 | syms[3]);

		CHECK(got == rows[i].hex, "channel code %u: %06X on air, the table says %06X", rows[i].n, got, rows[i].hex);
		CHECK(dpmr_cc_errs(syms, 4, rows[i].n) == 0, "code %u reads as itself", rows[i].n);
		if (rows[i].hz)
			CHECK(dpmr_cc_auto(rows[i].hz, rows[i].csf) == rows[i].n, "%u Hz %s: code %u, not %u", rows[i].hz,
			      rows[i].csf ? "CSF" : "ISF", rows[i].n, dpmr_cc_auto(rows[i].hz, rows[i].csf));
	}
	// Any two codes differ in at least three symbols: two wrong symbols never turn one into another
	uint8_t min = 12;

	for (uint8_t a = 0; a < DPMR_CC_COUNT; a++) {
		for (uint8_t b = 0; b < DPMR_CC_COUNT; b++) {
			uint8_t d = (uint8_t)__builtin_popcount(dpmr_cc_bits(a) ^ dpmr_cc_bits(b));

			if (a != b && d < min)
				min = d;
		}
	}
	CHECK(min >= 3, "the closest two channel codes differ in %u symbols", min);
	// TS 102 658 6.1.5.1 outside dPMR446: 64 x the fraction of f / 0.4 MHz; a 6.25 kHz raster sits half a step up
	CHECK(dpmr_cc_auto(433000000, false) == 32 && dpmr_cc_auto(433012500, false) == 34 &&
	      dpmr_cc_auto(433003125, true) == 32 && dpmr_cc_auto(145600000, false) == 0, "channel codes by frequency");
}

static void testHamming(void)
{
	uint16_t bad = 0, fix = 0, miss = 0;
	uint8_t d;

	for (uint16_t v = 0; v < 256; v++) {
		uint16_t cw = dpmr_hamming_encode((uint8_t)v);

		bad += cw != ref_hamming((uint8_t)v);
		if (dpmr_hamming_decode(cw, &d) != 0 || d != v)
			bad++;
		for (uint8_t e = 0; e < 12; e++)
			fix += dpmr_hamming_decode((uint16_t)(cw ^ (1u << e)), &d) == 1 && d == v;
		// Two errors are never taken for a clean word
		for (uint8_t e = 0; e < 11; e++)
			miss += dpmr_hamming_decode((uint16_t)(cw ^ (3u << e)), &d) == 0;
	}
	CHECK(bad == 0, "%u code words differ from table 7.1's", bad);
	CHECK(fix == 256 * 12, "single errors corrected: %u of %u", fix, 256 * 12);
	CHECK(miss == 0, "%u double errors passed as clean", miss);
}

static void testScrambler(void)
{
	uint8_t pn[15], ref[120];
	uint16_t bad = 0;

	dpmr_pn(pn, 120);
	ref_pn(ref, 120);
	for (uint16_t i = 0; i < 120; i++)
		bad += air_bit_get(pn, i) != ref[i];
	CHECK(bad == 0, "the scrambler differs from figure 3's register in %u bits", bad);
	// All ones in: the first nine out are ones, and the tenth is S5 + S1 = 0
	CHECK(pn[0] == 0xFF && (pn[1] & 0xC0) == 0x80, "the scrambler starts %02X %02X", pn[0], pn[1]);
}

static void testFields(void)
{
	uint8_t syms[48], bits[80], chan[120];
	uint16_t at, bad;

	// The control channel field: 41 bits and CRC7, six code words, 12 x 6, scrambled (7.6)
	dpmr_cch_t c = { .fn = 2, .id = 0xABC, .mode = DPMR_MODE_VOICE_SLD, .version = 0, .format = DPMR_FMT_P2P, .sld = 0x2A5A5 }, c2;

	at = 0;
	bits_of(bits, &at, c.fn, 2);
	bits_of(bits, &at, c.id, 12);
	bits_of(bits, &at, c.mode, 3);
	bits_of(bits, &at, c.version, 2);
	bits_of(bits, &at, c.format, 2);
	bits_of(bits, &at, 0, 2);
	bits_of(bits, &at, c.sld, 18);
	CHECK(at == 41, "41 bits of control channel data");
	bits_of(bits, &at, ref_crc(bits, 41, 7, 0x89), 7);		// x^7 + x^3 + 1
	ref_block(bits, 6, true, chan);
	memset(syms, 0, sizeof syms);
	dpmr_cch_put(syms, DPMR_CCH_SYM, &c);
	bad = 0;
	for (uint16_t i = 0; i < 72; i++)
		bad += air_bit_get(syms, (uint16_t)(2 * DPMR_CCH_SYM + i)) != chan[i];
	CHECK(bad == 0, "the control channel field differs from 7.6's construction in %u bits", bad);
	CHECK(dpmr_cch_get(syms, DPMR_CCH_SYM, &c2) == 0 && c2.fn == c.fn && c2.id == c.id && c2.mode == c.mode &&
	      c2.format == c.format && c2.sld == c.sld, "the control channel field reads back");
	// One wrong bit in each code word is corrected: the interleaver puts a run of six on air into six words
	for (uint16_t i = 30; i < 36; i++)
		air_bit_put(syms, (uint16_t)(2 * DPMR_CCH_SYM + i), !air_bit_get(syms, (uint16_t)(2 * DPMR_CCH_SYM + i)));
	CHECK(dpmr_cch_get(syms, DPMR_CCH_SYM, &c2) == 6 && c2.id == c.id, "a burst of six bits is corrected");
	// A seventh wrong bit lands in a word that has one already: the field is refused or its CRC fails
	air_bit_put(syms, 2 * DPMR_CCH_SYM, !air_bit_get(syms, 2 * DPMR_CCH_SYM));
	air_bit_put(syms, 2 * DPMR_CCH_SYM + 6, !air_bit_get(syms, 2 * DPMR_CCH_SYM + 6));
	CHECK(dpmr_cch_get(syms, DPMR_CCH_SYM, &c2) < 0, "two errors in a code word are not taken");

	// The header information: 72 bits and CRC8, ten code words, 12 x 10, scrambled (7.7)
	dpmr_hi_t h = { .type = DPMR_HT_START, .called = 0x1B91FD, .own = 0x68BF08, .mode = DPMR_MODE_VOICE, .version = 0,
			.format = DPMR_FMT_P2P, .ci = 0x123 }, h2;

	at = 0;
	bits_of(bits, &at, h.type, 4);
	bits_of(bits, &at, h.called, 24);
	bits_of(bits, &at, h.own, 24);
	bits_of(bits, &at, h.mode, 3);
	bits_of(bits, &at, h.version, 2);
	bits_of(bits, &at, h.format, 2);
	bits_of(bits, &at, 0, 2);
	bits_of(bits, &at, h.ci, 11);
	CHECK(at == 72, "72 bits of header information");
	bits_of(bits, &at, ref_crc(bits, 72, 8, 0x107), 8);		// x^8 + x^2 + x + 1
	ref_block(bits, 10, true, chan);
	memset(syms, 0, sizeof syms);
	dpmr_hi_put(syms, 4, &h);
	bad = 0;
	for (uint16_t i = 0; i < 120; i++)
		bad += air_bit_get(syms, (uint16_t)(8 + i)) != chan[i];
	CHECK(bad == 0, "the header information differs from 7.7's construction in %u bits", bad);
	CHECK(dpmr_hi_get(syms, 4, &h2) == 0 && h2.type == h.type && h2.called == h.called && h2.own == h.own &&
	      h2.mode == h.mode && h2.format == h.format && h2.ci == h.ci, "the header information reads back");
	for (uint16_t i = 50; i < 60; i++)
		air_bit_put(syms, (uint16_t)(8 + i), !air_bit_get(syms, (uint16_t)(8 + i)));
	CHECK(dpmr_hi_get(syms, 4, &h2) == 10 && h2.called == h.called, "a burst of ten bits is corrected");

	// The end information: 17 bits and CRC7, three code words, twice, each copy scrambled from the start (9.6)
	dpmr_end_t e = { .type = 1, .arq = 1, .wait = 4, .status = 0x15 }, e2;

	at = 0;
	bits_of(bits, &at, e.type, 2);
	bits_of(bits, &at, e.arq, 2);
	bits_of(bits, &at, e.wait, 4);
	bits_of(bits, &at, e.status, 5);
	bits_of(bits, &at, 0, 4);
	CHECK(at == 17, "17 bits of end information");
	bits_of(bits, &at, ref_crc(bits, 17, 7, 0x89), 7);
	ref_block(bits, 3, false, chan);
	memset(syms, 0, sizeof syms);
	dpmr_end_put(syms, DPMR_FS_SYMS, &e);
	bad = 0;
	for (uint16_t i = 0; i < 72; i++)
		bad += air_bit_get(syms, (uint16_t)(2 * DPMR_FS_SYMS + i)) != chan[i % 36];
	CHECK(bad == 0, "the end information differs from figure 11's construction in %u bits", bad);
	CHECK(dpmr_end_get(syms, DPMR_FS_SYMS, &e2) == 0 && e2.type == 1 && e2.arq == 1 && e2.wait == 4 && e2.status == 0x15,
	      "the end information reads back");
	// The first copy lost: the second is read
	for (uint16_t i = 0; i < 36; i += 5)
		air_bit_put(syms, (uint16_t)(2 * DPMR_FS_SYMS + i), !air_bit_get(syms, (uint16_t)(2 * DPMR_FS_SYMS + i)));
	e2.status = 0;
	CHECK(dpmr_end_get(syms, DPMR_FS_SYMS, &e2) == 0 && e2.status == 0x15, "the second copy of the end information");

	// Random bits never read as a field often: 7 or 8 bits of CRC behind the code
	uint32_t pass = 0;

	for (uint32_t t = 0; t < 20000; t++) {
		for (uint8_t i = 0; i < sizeof syms; i++)
			syms[i] = (uint8_t)rng();
		pass += dpmr_cch_get(syms, 0, &c2) >= 0;
	}
	CHECK(pass < 20000 / 64, "noise passed as a control channel field %u times in 20000", pass);

	// Voice: the 72 bits where figure 6 puts them, as they are
	uint8_t v[DPMR_VOICE_BYTES], v2[DPMR_VOICE_BYTES];

	memset(syms, 0, sizeof syms);
	for (uint8_t n = 0; n < 4; n++) {
		for (uint8_t i = 0; i < 9; i++)
			v[i] = (uint8_t)(0x10 * (n + 1) + i);
		dpmr_tch_put(syms, n, v);
		dpmr_tch_get(syms, n, v2);
		CHECK(!memcmp(v, v2, 9) && air_bit_get(syms, (uint16_t)(96 + 72 * n + 3)) == ((v[0] >> 4) & 1), "voice frame %u", n);
	}
}

static void testDial(void)
{
	// Table A.2, and tables A.3 and A.4
	static const struct { const char *s; uint32_t id; } rows[] = {
		{ "1234567", 0x1B91FD }, { "468956*", 0x68BF08 }, { "012345*", 0x02C00A }, { "0123460", 0x02C00B },
		{ "999****", 0xDF6767 }, { "0******", 0xF8339C }, { "1******", 0xF8339D }, { "9******", 0xF833A5 },
		{ "*******", 0xF833A6 }, { "0000001", 1 },
	};
	static const char *bad[] = { "123456", "12345678", "*234567", "12*4567", "123456a", "0000000" };
	char out[8];
	uint32_t id;

	for (uint8_t i = 0; i < sizeof rows / sizeof rows[0]; i++) {
		CHECK(dpmr_dial_to_id(rows[i].s, &id) && id == rows[i].id, "%s is %06X, not %06X", rows[i].s, rows[i].id, id);
		CHECK(dpmr_id_to_dial(rows[i].id, out) && !strcmp(out, rows[i].s), "%06X is %s, not %s", rows[i].id, rows[i].s, out);
	}
	for (uint8_t i = 0; i < sizeof bad / sizeof bad[0]; i++)
		CHECK(!dpmr_dial_to_id(bad[i], &id), "%s is no dialed number", bad[i]);
	CHECK(!dpmr_id_to_dial(0, out) && !dpmr_id_to_dial(0xFFFFFF, out) && !dpmr_id_to_dial(0xDF6768, out),
	      "addresses with no dialed number");
	CHECK(DPMR_ISF_ID(1) == 0x01FFFF && DPMR_ISF_ID(255) == 0xFFFFFF && DPMR_ISF_CID(0x2AFFFF) == 0x2A, "Common ID addresses");
}

// ── Calls through the framer ──
#define AIR_MAX	8000
static uint8_t air[AIR_MAX];		// one dibit each
static uint32_t air_n;
static uint8_t sent[96][DPMR_VOICE_BYTES];
static const uint8_t silence[DPMR_VOICE_BYTES] = { 0xA5, 0x5A, 0xA5, 0x5A, 0xA5, 0x5A, 0xA5, 0x5A, 0xA5 };

static struct {
	uint32_t starts, updates, ends, voice, wrong, silent;
	dpmr_call_t call;
	uint32_t voice_before_ids;
	int first;			// the first sent frame heard
} got;

static void s_start(const dpmr_call_t *c, void *ctx) { (void)ctx; got.starts++; got.call = *c; }
static void s_update(const dpmr_call_t *c, void *ctx) { (void)ctx; got.updates++; got.call = *c; }
static void s_end(void *ctx) { (void)ctx; got.ends++; }
static void s_voice(const uint8_t v[DPMR_VOICE_BYTES], void *ctx)
{
	(void)ctx;
	if (!got.call.have_ids)
		got.voice_before_ids++;
	if (!memcmp(v, silence, DPMR_VOICE_BYTES)) {
		got.silent++;
		return;
	}
	if (got.first < 0) {
		for (int k = 0; k < 96; k++)
			if (!memcmp(v, sent[k], DPMR_VOICE_BYTES))
				got.first = k;
	}
	if (got.first < 0 || got.first + (int)got.voice >= 96 || memcmp(v, sent[got.first + got.voice], DPMR_VOICE_BYTES))
		got.wrong++;
	got.voice++;
}
static const dpmr_call_sink_t sink = { s_start, s_update, s_voice, s_end };

static void air_noise(uint16_t n)
{
	while (n--)
		air[air_n++] = (uint8_t)(rng() & 3);
}

// A call of nvoice voice frames on channel code cc into air[]; the operator lets go after frame nvoice. Returns the
// symbols it took
static uint32_t air_call(uint8_t cc, uint32_t called, uint32_t own, uint16_t nvoice, bool end)
{
	dpmr_call_tx_t t;
	uint16_t nv = 0;
	bool ended = false;
	uint32_t from = air_n;

	dpmr_call_tx_begin(&t, cc, called, own, DPMR_FMT_P2P);
	while (!dpmr_call_tx_done(&t)) {
		uint16_t first, n = dpmr_call_tx_ready(&t, &first);

		if (!n && nv == nvoice && !ended) {
			if (!end)
				break;
			ended = true;
			dpmr_call_tx_end(&t, silence);
			continue;
		}
		if (!n) {
			dpmr_call_tx_voice(&t, sent[nv++]);
			continue;
		}
		for (uint16_t i = 0; i < n; i++)
			air[air_n++] = air_sym_get(dpmr_call_tx_syms(&t), (uint16_t)(first + i));
		dpmr_call_tx_sent(&t, n);
	}
	return air_n - from;
}

static dpmr_call_rx_t crx;

// The channel code at symbol `at` of air[] made code cc's
static void air_code(uint32_t at, uint8_t cc)
{
	uint8_t syms[3];	// a channel code is 12 symbols (6.1.5)

	dpmr_cc_put(syms, 0, cc);
	for (uint16_t i = 0; i < 12; i++)
		air[at + i] = air_sym_get(syms, i);
}

// air[from..] through the framer in chunks of 72 symbols, with soft values
static void receive(uint8_t cc, uint32_t from)
{
	static uint8_t fbuf[DPMR_FRAME_SYMS / 4];
	air_framer_t fr;

	memset(&got, 0, sizeof got);
	got.first = -1;
	dpmr_call_rx_init(&crx, cc, &sink, NULL);
	air_framer_init(&fr, &dpmr_air_mode, &crx.rx, fbuf, NULL, DPMR_FRAME_SYMS);
	for (uint32_t at = from; at < air_n; at += 72) {
		uint8_t hard[18];
		int8_t soft[72];
		uint16_t n = (uint16_t)(air_n - at < 72 ? air_n - at : 72);
		air_chunk_t c = { .t_us = at * 417u, .nsyms = n, .sync_at = -1, .hard = hard, .soft = soft };

		for (uint16_t i = 0; i < n; i++) {
			air_sym_put(hard, i, air[at + i]);
			soft[i] = (int8_t)(32 * air_sym_level(air[at + i]));
		}
		air_framer_rx(&fr, &c);
	}
}

static void testCalls(void)
{
	uint32_t n, start;

	for (uint8_t i = 0; i < 96; i++)
		for (uint8_t b = 0; b < DPMR_VOICE_BYTES; b++)
			sent[i][b] = (uint8_t)rng();

	// A whole call: header, two superframes, end. 80 ms of header, 8 frames, 20 ms of end frame (4.2.2)
	air_n = 0;
	air_noise(300);
	start = air_n;
	n = air_call(5, 0x1B91FD, 0x68BF08, 32, true);
	CHECK(n == 192 + 8 * 192 + 48, "a call of 32 voice frames is %u symbols", n);
	// On air: the preamble's 5F, FS1, then FS2 and the channel code in turn
	CHECK(air[start] == 1 && air[start + 1] == 1 && air[start + 2] == 3 && air[start + 3] == 3, "the preamble is 5F");
	air_noise(600);
	receive(5, 0);
	CHECK(got.starts == 1 && got.ends == 1 && !got.call.late && got.call.have_ids && got.call.called == 0x1B91FD &&
	      got.call.own == 0x68BF08 && got.call.mode == DPMR_MODE_VOICE && got.call.format == DPMR_FMT_P2P,
	      "a call heard: starts %u ends %u called %06X own %06X", got.starts, got.ends, got.call.called, got.call.own);
	CHECK(got.voice == 32 && got.wrong == 0 && got.first == 0 && got.silent == 0, "its voice: %u frames, %u wrong, from %d",
	      got.voice, got.wrong, got.first);
	CHECK(crx.stats.ends == 1 && crx.stats.frames == 8 && crx.stats.cch_fail == 0 && crx.stats.hi_fail == 0 &&
	      crx.stats.cc_rejects == 0, "its counters: ends %u frames %u", crx.stats.ends, crx.stats.frames);

	// Another channel code: seen and not taken
	receive(6, 0);
	CHECK(got.starts == 0 && got.voice == 0 && crx.stats.cc_rejects >= 1, "another channel code: starts %u rejects %u",
	      got.starts, crx.stats.cc_rejects);

	// Late entry, from inside the header: the addresses come from the superframe's four fields (9.1), and no voice
	// is handed on before them
	receive(5, start + 100);
	CHECK(got.starts == 1 && got.ends == 1 && got.call.late && got.call.have_ids && got.call.called == 0x1B91FD &&
	      got.call.own == 0x68BF08, "late entry: starts %u late %u called %06X", got.starts, got.call.late, got.call.called);
	CHECK(got.voice >= 16 && got.voice < 32 && got.wrong == 0 && got.voice_before_ids == 0 && got.first + got.voice == 32,
	      "late entry: %u voice frames from %d, %u wrong, %u before the addresses", got.voice, got.first, got.wrong,
	      got.voice_before_ids);
	CHECK(crx.stats.voice_held >= 4, "late entry: %u voice frames held", crx.stats.voice_held);

	// The same from the second frame of a superframe on: the pair that opens with FS2 is the third and fourth frame
	receive(5, start + 192 + 192 + 20);
	CHECK(got.starts == 1 && got.call.late && got.call.called == 0x1B91FD && got.wrong == 0 && got.voice >= 8,
	      "late entry at a superframe's second half: %u voice frames", got.voice);

	// Another channel code on the second frame of one pair of a call, as noise or a moment's capture would give:
	// that frame and the next pair's first are not played, and the call goes on
	air_n = 0;
	air_noise(300);
	start = air_n;
	air_call(5, 0x1B91FD, 0x68BF08, 48, true);
	air_code(start + 192 + 2 * 384 + 192, 6);
	air_noise(600);
	receive(5, 0);
	CHECK(got.starts == 1 && got.ends == 1 && got.voice == 40 && crx.stats.cc_rejects == 1 && crx.stats.calls == 1,
	      "one pair of another code: starts %u ends %u voice %u rejects %u", got.starts, got.ends, got.voice,
	      crx.stats.cc_rejects);

	// Another station with another code takes over, its header unheard: two such pairs end the call. Only the first
	// pair's first frame, which carries no code, is played before that is known
	air_n = 0;
	air_noise(300);
	air_call(5, 0x1B91FD, 0x68BF08, 16, false);
	start = air_n;
	air_call(6, 0x123456, 0x68BF08, 32, true);
	memmove(&air[start], &air[start + 192], air_n - start - 192);
	air_n -= 192;
	air_noise(600);
	receive(5, 0);
	CHECK(got.starts == 1 && got.ends == 1 && got.voice == 20 && got.call.called == 0x1B91FD && crx.stats.cc_rejects >= 2,
	      "a takeover by another code: starts %u ends %u voice %u rejects %u", got.starts, got.ends, got.voice,
	      crx.stats.cc_rejects);

	// Two pairs of another code in a row end the call. Ours comes back, and the call is taken up again as late entry
	air_n = 0;
	air_noise(300);
	start = air_n;
	air_call(5, 0x1B91FD, 0x68BF08, 64, true);
	for (uint32_t pair = 2; pair <= 4; pair++)
		air_code(start + 192 + pair * 384 + 192, 6);
	air_noise(600);
	receive(5, 0);
	CHECK(got.starts == 2 && got.ends == 2, "three pairs of another code: starts %u ends %u", got.starts, got.ends);

	// A pair of our own code between two of another starts the count again: the call goes on
	air_n = 0;
	air_noise(300);
	start = air_n;
	air_call(5, 0x1B91FD, 0x68BF08, 64, true);
	air_code(start + 192 + 2 * 384 + 192, 6);
	air_code(start + 192 + 4 * 384 + 192, 6);
	air_noise(600);
	receive(5, 0);
	CHECK(got.starts == 1 && got.ends == 1 && got.voice == 48, "two pairs of another code apart: starts %u ends %u voice %u",
	      got.starts, got.ends, got.voice);

	// The operator lets go inside a superframe: it is filled with silence to its end (9.1, 4.2.3)
	air_n = 0;
	air_noise(100);
	n = air_call(5, DPMR_ISF_ID(1), DPMR_ISF_ID(1), 21, true);
	CHECK(n == 192 + 8 * 192 + 48, "21 voice frames go as two whole superframes: %u symbols", n);
	air_noise(600);
	receive(5, 0);
	CHECK(got.starts == 1 && got.ends == 1 && got.voice == 21 && got.silent == 11 && got.wrong == 0,
	      "a superframe finished with silence: %u voice, %u silent", got.voice, got.silent);

	// Let go before any voice: the header and the end frame alone
	air_n = 0;
	air_noise(100);
	n = air_call(5, DPMR_ISF_ID(1), DPMR_ISF_ID(1), 0, true);
	CHECK(n == 192 + 48, "no voice: header and end frame, %u symbols", n);
	air_noise(600);
	receive(5, 0);
	CHECK(got.starts == 1 && got.ends == 1 && got.voice == 0 && crx.stats.ends == 1, "a call with no voice starts and ends");

	// Cut off: no end frame, noise behind. The call ends when the syncs stop
	air_n = 0;
	air_noise(100);
	air_call(5, 0x000123, 0x000456, 16, false);
	air_noise(2400);
	receive(5, 0);
	// (one pair of frames may be placed by counting: at most eight frames of noise reach the vocoder)
	CHECK(got.starts == 1 && got.ends == 1 && crx.stats.ends == 0 && got.voice >= 16 && got.first == 0,
	      "a call cut off ends: starts %u ends %u, voice %u", got.starts, got.ends, got.voice);
	CHECK(got.voice <= 16 + 8 && got.wrong == got.voice - 16, "noise played after a call cut off: %u frames past its 16",
	      got.voice - 16);

	// A new call's header while the old one's end was lost: the old call ends, the new one starts with its addresses
	air_n = 0;
	air_noise(100);
	air_call(5, 0x000123, 0x000456, 16, false);
	air_call(5, 0x000777, 0x000888, 16, true);
	air_noise(600);
	receive(5, 0);
	CHECK(got.starts == 2 && got.ends == 2 && got.call.called == 0x000777 && got.call.own == 0x000888 && !got.call.late,
	      "a second call behind a lost end: starts %u ends %u called %06X", got.starts, got.ends, got.call.called);

	// Symbol errors: one wrong symbol in every control channel field and in both header blocks is corrected
	air_n = 0;
	air_noise(100);
	start = air_n;
	air_call(5, 0x1B91FD, 0x68BF08, 16, true);
	air_noise(600);
	air[start + 36 + 15] ^= 2;		// in FS1's second half: not looked at
	air[start + 36 + 24 + 7] ^= 2;
	air[start + 36 + 24 + 60 + 12 + 9] ^= 2;
	for (uint8_t f = 0; f < 4; f++)
		air[start + 192 + f * 192 + 12 + 5 + f] ^= 2;
	receive(5, 0);
	CHECK(got.starts == 1 && got.ends == 1 && !got.call.late && got.voice == 16 && got.wrong == 0 && crx.stats.fec_bits >= 5 &&
	      crx.stats.cch_fail == 0, "symbol errors: starts %u voice %u, %u bits corrected, %u fields lost", got.starts,
	      got.voice, crx.stats.fec_bits, crx.stats.cch_fail);

	// A header whose two blocks are both lost: the call is joined from its superframes, its voice from the frame
	// that brings the last of the four address parts
	air_n = 0;
	air_noise(100);
	start = air_n;
	air_call(5, 0x1B91FD, 0x68BF08, 32, true);
	air_noise(600);
	for (uint8_t i = 0; i < 60; i += 3) {
		air[start + 36 + 24 + i] ^= 2;
		air[start + 36 + 24 + 60 + 12 + i] ^= 2;
	}
	receive(5, 0);
	CHECK(got.starts == 1 && got.ends == 1 && got.call.late && got.call.called == 0x1B91FD && crx.stats.hi_fail == 2 &&
	      got.voice == 20 && got.first == 12 && got.wrong == 0, "a lost header: late %u, %u voice frames, %u header blocks lost", got.call.late,
	      got.voice, crx.stats.hi_fail);

	// Noise alone: nothing
	air_n = 0;
	air_noise(7000);
	receive(5, 0);
	CHECK(got.starts == 0 && got.voice == 0, "noise: starts %u", got.starts);
}

int main(void)
{
	testSyncs();
	testChannelCodes();
	testHamming();
	testScrambler();
	testFields();
	testDial();
	testCalls();
	printf("dpmrTest: %d checks, %d failed\n", checks, failures);
	return failures ? 1 : 0;
}
