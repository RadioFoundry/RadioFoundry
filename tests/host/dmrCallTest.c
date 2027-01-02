// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The DMR voice call stack (core/dmr/call) against a simulated modem (sim/dmr_sim_modem.c), plus its link control
// coding checked against references written here from the ETSI TS 102 361-1 definitions (ref_rs_parity, ref_rs_eval) and
// against dmrData.c's CSBK builder
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "modem/sct/sct_key_listen.h"
#include "dmr/call/dmr_call.h"
#include "dmr/call/dmr_lc.h"
#include "dmr/sfr.h"
#include "dmr/dmrData.h"
#include "sim/dmr_sim_modem.h"
#include "dmr/dmrPrivacy.h"
#include "dmr/ambe/ambeFec.h"
#include "dmr/fec/dmrFec.h"
#include "dmr/fec/dmrCach.h"

static int failures;
static int checks;
#define CHECK(c) do { checks++; if (!(c)) { failures++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

#define OWN_ID	9997040u
#define TG_TALK	91u
#define TG_LIST	3100u

// ---------------------------------------------------------------------------------------------------------------
// References, written from the definitions in a different form than core/dmr/call/dmr_lc.c

static uint8_t ref_gf_mul(uint8_t a, uint8_t b)
{
	unsigned r = 0;

	for (int i = 0; i < 8; i++)
		if (b & (1 << i))
			r ^= (unsigned)a << i;
	for (int i = 15; i >= 8; i--)	// reduce by x^8 + x^4 + x^3 + x^2 + 1
		if (r & (1u << i))
			r ^= 0x11Du << (i - 8);
	return (uint8_t)r;
}

static uint8_t ref_gf_pow2(int n)
{
	uint8_t r = 1;

	while (n-- > 0)
		r = ref_gf_mul(r, 2);
	return r;
}

// Codeword c(x) = sum c[k] x^(11-k); evaluate at a^j
static uint8_t ref_rs_eval(const uint8_t c[12], int j)
{
	uint8_t acc = 0;

	for (int k = 0; k < 12; k++)
		acc ^= ref_gf_mul(c[k], ref_gf_pow2(j * (11 - k)));
	return acc;
}

// Parity by long division by g(x) = (x + a)(x + a^2)(x + a^3), g built from its roots
static void ref_rs_parity(const uint8_t d[9], uint8_t p[3])
{
	uint8_t g[4] = { 1, 0, 0, 0 };	// g[i] coefficient of x^i

	for (int r = 1; r <= 3; r++) {
		uint8_t root = ref_gf_pow2(r);

		for (int i = 3; i > 0; i--)
			g[i] = g[i - 1] ^ ref_gf_mul(g[i], root);
		g[0] = ref_gf_mul(g[0], root);
	}
	uint8_t w[12] = { 0 };
	memcpy(w, d, 9);
	for (int i = 0; i < 9; i++) {
		uint8_t q = w[i];

		for (int j = 0; j <= 3; j++)
			w[i + j] ^= ref_gf_mul(q, g[3 - j]);
	}
	memcpy(p, &w[9], 3);
}

static int lcbit(const uint8_t *b, int i)
{
	return (b[i / 8] >> (7 - i % 8)) & 1;
}

// Embedded LC: matrix M[8][16], Hamming(16,11,4) parity equations written out, column parity, read column by column
static void ref_emb_encode(const uint8_t lc[9], uint8_t air[128])
{
	uint8_t M[8][16];
	unsigned sum = 0;
	int n = 0;

	memset(M, 0, sizeof(M));
	for (int i = 0; i < 9; i++)
		sum += lc[i];
	uint8_t cs = (uint8_t)(sum % 31);

	for (int r = 0; r < 7; r++) {
		for (int c = 0; c < (r < 2 ? 11 : 10); c++)
			M[r][c] = (uint8_t)lcbit(lc, n++);
		if (r >= 2)
			M[r][10] = (cs >> (4 - (r - 2))) & 1;
		uint8_t *d = M[r];
		M[r][11] = d[0] ^ d[1] ^ d[2] ^ d[3] ^ d[5] ^ d[7] ^ d[8];
		M[r][12] = d[1] ^ d[2] ^ d[3] ^ d[4] ^ d[6] ^ d[8] ^ d[9];
		M[r][13] = d[2] ^ d[3] ^ d[4] ^ d[5] ^ d[7] ^ d[9] ^ d[10];
		M[r][14] = d[0] ^ d[1] ^ d[2] ^ d[4] ^ d[6] ^ d[7] ^ d[10];
		M[r][15] = d[0] ^ d[2] ^ d[5] ^ d[6] ^ d[8] ^ d[9] ^ d[10];
	}
	for (int c = 0; c < 16; c++)
		for (int r = 0; r < 7; r++)
			M[7][c] ^= M[r][c];
	n = 0;
	for (int c = 0; c < 16; c++)
		for (int r = 0; r < 8; r++)
			air[n++] = M[r][c];
}

// Decode without error correction: true if every check holds
static bool ref_emb_decode(const uint8_t bits[16], uint8_t lc[9])
{
	uint8_t air[128], M[8][16], again[128];
	int n = 0;

	for (int i = 0; i < 128; i++)
		air[i] = (uint8_t)lcbit(bits, i);
	for (int c = 0; c < 16; c++)
		for (int r = 0; r < 8; r++)
			M[r][c] = air[n++];
	memset(lc, 0, 9);
	n = 0;
	for (int r = 0; r < 7; r++)
		for (int c = 0; c < (r < 2 ? 11 : 10); c++, n++)
			if (M[r][c])
				lc[n / 8] |= (uint8_t)(0x80 >> (n % 8));
	ref_emb_encode(lc, again);
	return memcmp(air, again, 128) == 0;
}

static void pack_bits(const uint8_t air[128], uint8_t out[16])
{
	memset(out, 0, 16);
	for (int i = 0; i < 128; i++)
		if (air[i])
			out[i / 8] |= (uint8_t)(0x80 >> (i % 8));
}

static void mk_lc(uint8_t lc[9], uint8_t flco, uint32_t dst, uint32_t src)
{
	dmr_lc_t l = { .flco = flco, .dst = dst, .src = src };

	dmr_lc_pack(&l, lc);
}

// ---------------------------------------------------------------------------------------------------------------
// Coding tests

static void test_lc_pack(void)
{
	dmr_lc_t l = { .pf = true, .flco = 3, .fid = 0x10, .svc = 0xC1, .dst = 0x123456, .src = 0xABCDEF }, u;
	uint8_t b[9];

	dmr_lc_pack(&l, b);
	CHECK(b[0] == 0x83 && b[1] == 0x10 && b[2] == 0xC1 && b[3] == 0x12 && b[5] == 0x56 && b[6] == 0xAB && b[8] == 0xEF);
	dmr_lc_unpack(b, &u);
	CHECK(u.pf && u.flco == 3 && u.fid == 0x10 && u.svc == 0xC1 && u.dst == 0x123456 && u.src == 0xABCDEF);
	CHECK(dmr_lc_is_voice(b));
	b[0] = 0x04;
	CHECK(!dmr_lc_is_voice(b));
}

static void test_rs129(void)
{
	uint8_t zero[9] = { 0 }, full[12], lc[9];

	// Known values: the all-zero LC has zero parity, so the header / terminator carry the bare masks
	dmr_lc_encode_full(zero, DMR_RS_MASK_VOICE_HEADER, full);
	CHECK(full[9] == 0x96 && full[10] == 0x96 && full[11] == 0x96);
	dmr_lc_encode_full(zero, DMR_RS_MASK_TERMINATOR, full);
	CHECK(full[9] == 0x99 && full[10] == 0x99 && full[11] == 0x99);

	// Group voice TG 9 from 9997030 (the example LC of sfrTest), and random LCs: parity equal to the long-division
	// reference, syndromes zero, accepted by sfr.c's check with the right mask only
	srand(12345);
	for (int n = 0; n < 300; n++) {
		uint8_t d[9] = { 0x00, 0x00, 0x00, 0x00, 0x00, 0x09, 0x98, 0x8A, 0xE6 }, p[3], q[3];

		if (n)
			for (int i = 0; i < 9; i++)
				d[i] = (uint8_t)rand();
		dmr_rs129_parity(d, p);
		ref_rs_parity(d, q);
		CHECK(memcmp(p, q, 3) == 0);

		uint8_t cw[12];
		memcpy(cw, d, 9);
		memcpy(&cw[9], p, 3);
		CHECK(ref_rs_eval(cw, 1) == 0 && ref_rs_eval(cw, 2) == 0 && ref_rs_eval(cw, 3) == 0);

		dmr_lc_encode_full(d, DMR_RS_MASK_VOICE_HEADER, full);
		CHECK(sfrDataBurstCrcOk(DMR_TYPE_VOICE_LC_HEADER, full));
		CHECK(dmr_lc_decode_full(full, DMR_RS_MASK_VOICE_HEADER, lc) == 0 && memcmp(lc, d, 9) == 0);
		CHECK(dmr_lc_decode_full(full, DMR_RS_MASK_TERMINATOR, lc) != 0);	// header isn't a terminator

		// Any one octet wrong (data or parity) is corrected
		int pos = n % 12;
		uint8_t bad[12];
		memcpy(bad, full, 12);
		bad[pos] ^= (uint8_t)(1 + rand() % 255);
		CHECK(dmr_lc_decode_full(bad, DMR_RS_MASK_VOICE_HEADER, lc) == 1 && memcmp(lc, d, 9) == 0);
		// Two octets wrong are detected, never miscorrected (distance 4)
		bad[(pos + 5) % 12] ^= (uint8_t)(1 + rand() % 255);
		CHECK(dmr_lc_decode_full(bad, DMR_RS_MASK_VOICE_HEADER, lc) == -1);

		dmr_lc_encode_full(d, DMR_RS_MASK_TERMINATOR, full);
		CHECK(sfrDataBurstCrcOk(DMR_TYPE_TERMINATOR_LC, full));
		CHECK(dmr_lc_decode_full(full, DMR_RS_MASK_TERMINATOR, lc) == 0);
	}
}

static void test_csbk(void)
{
	uint8_t mine[12], ten[10] = { 0xB8, 0, 0, 0, 0, 0, 0, 0x98, 0x8A, 0xF0 };	// from 9997040 = 0x988AF0
	dmrBurst_t ref;

	dmr_csbk_bs_activation(OWN_ID, mine);
	CHECK(memcmp(mine, ten, 10) == 0);
	CHECK(dmrDataBuildCSBK(ten, &ref) > 0);
	CHECK(memcmp(mine, ref.payload, 12) == 0);	// same CRC as the data service's builder
	CHECK(sfrDataBurstCrcOk(DMR_TYPE_CSBK, mine));
}

// One superframe's four fragments of the 128 bits
static dmr_emb_result_t emb_superframe(dmr_emb_rx_t *rx, const uint8_t bits[16], uint8_t lc[9])
{
	CHECK(dmr_emb_rx_take(rx, &bits[0], DMR_LCSS_FIRST, lc) == DMR_EMB_NONE);
	CHECK(dmr_emb_rx_take(rx, &bits[4], DMR_LCSS_CONTINUATION, lc) == DMR_EMB_NONE);
	CHECK(dmr_emb_rx_take(rx, &bits[8], DMR_LCSS_CONTINUATION, lc) == DMR_EMB_NONE);
	return dmr_emb_rx_take(rx, &bits[12], DMR_LCSS_LAST, lc);
}

// The LC with an error in every tenth bit, from bit at: no copy decodes alone. cs_off: added to its checksum
static void emb_damaged(const uint8_t lc[9], int at, int cs_off, uint8_t bits[16])
{
	uint8_t out[9];

	dmr_emb_lc_encode_bits_cs(lc, (uint8_t)((dmr_emb_lc_checksum(lc) + cs_off) % 31), bits);
	for (int k = at; k < 128; k += 10)
		bits[k / 8] ^= (uint8_t)(0x80 >> (k % 8));
	CHECK(dmr_emb_lc_decode(bits, out) == DMR_EMB_NONE);
}

// The embedded LC of a weak call: three damaged copies decode together, with an alias block between them, and never
// once a new call or talker is heard. The same for a system whose checksums all fail
static void test_emb_lc_repeats(int cs_off)
{
	dmr_emb_result_t want = cs_off ? DMR_EMB_LC_BAD_CS : DMR_EMB_LC;
	static const uint8_t call[9] = { 0, 0, 0, 0, 0x03, 0x09, 0x12, 0xD6, 0x87 };
	static const uint8_t next[9] = { 0, 0, 0, 0, 0x03, 0x09, 0x2F, 0x9B, 0x01 };
	static const uint8_t alias[9] = { 4, 0, 0x90, 'R', 'E', 'P', 'E', 'A', 'T' };
	uint8_t bits[16], out[9];
	dmr_emb_rx_t rx;

	dmr_emb_rx_reset(&rx);
	emb_damaged(call, 0, cs_off, bits);
	CHECK(emb_superframe(&rx, bits, out) == DMR_EMB_NONE);
	emb_damaged(alias, 1, cs_off, bits);
	CHECK(emb_superframe(&rx, bits, out) == DMR_EMB_NONE);
	emb_damaged(call, 3, cs_off, bits);
	CHECK(emb_superframe(&rx, bits, out) == DMR_EMB_NONE);
	dmr_emb_rx_t before = rx;
	emb_damaged(call, 6, cs_off, bits);
	CHECK(emb_superframe(&rx, bits, out) == want && memcmp(out, call, 9) == 0);

	rx = before;	// the next talker's first superframe never gives the last one's LC
	emb_damaged(next, 6, cs_off, bits);
	CHECK(emb_superframe(&rx, bits, out) == DMR_EMB_NONE);

	rx = before;	// a missed burst keeps the superframes, another call drops them
	dmr_emb_rx_drop(&rx);
	emb_damaged(call, 6, cs_off, bits);
	CHECK(emb_superframe(&rx, bits, out) == want && memcmp(out, call, 9) == 0);
	rx = before;
	dmr_emb_rx_reset(&rx);
	CHECK(emb_superframe(&rx, bits, out) == DMR_EMB_NONE);

	// What the majority decodes to has to be near the superframe just heard, whatever its checksum says
	for (int errors = 20; errors <= 30; errors += 10) {
		dmr_emb_rx_reset(&rx);
		dmr_emb_lc_encode_bits_cs(call, (uint8_t)((dmr_emb_lc_checksum(call) + cs_off) % 31), bits);
		CHECK(emb_superframe(&rx, bits, out) == want && emb_superframe(&rx, bits, out) == want);
		for (int k = 0; k < errors; k++)
			bits[k / 2] ^= (uint8_t)((k & 1 ? 0x08 : 0x80) >> (k / 2) % 4);
		CHECK(emb_superframe(&rx, bits, out) == (errors > DMR_EMB_FIT ? DMR_EMB_NONE : want));
	}

	// Forgotten with a full ring behind: three new copies are enough again, wherever the ring stood
	for (int turns = 1; turns <= DMR_EMB_KEEP; turns++) {
		dmr_emb_rx_reset(&rx);
		for (int k = 0; k < DMR_EMB_KEEP + turns; k++) {
			emb_damaged(next, k % 10, cs_off, bits);
			emb_superframe(&rx, bits, out);
		}
		dmr_emb_rx_forget(&rx);
		emb_damaged(call, 0, cs_off, bits);
		CHECK(emb_superframe(&rx, bits, out) == DMR_EMB_NONE);
		emb_damaged(call, 3, cs_off, bits);
		CHECK(emb_superframe(&rx, bits, out) == DMR_EMB_NONE);
		emb_damaged(call, 6, cs_off, bits);
		CHECK(emb_superframe(&rx, bits, out) == want && memcmp(out, call, 9) == 0);
	}
}

static void test_embedded(void)
{
	uint8_t lc[9], bits[16], air[128], refbits[16], out[9], frag[4][4];

	// Checksum: sum of octets mod 31
	mk_lc(lc, 0, 9, 1);
	CHECK(dmr_emb_lc_checksum(lc) == 10);
	memset(lc, 0xFF, 9);
	CHECK(dmr_emb_lc_checksum(lc) == (9 * 255) % 31);
	// The all-zero LC is the all-zero embedded signaling (linear code, zero checksum)
	memset(lc, 0, 9);
	dmr_emb_lc_encode_bits(lc, bits);
	for (int i = 0; i < 16; i++)
		CHECK(bits[i] == 0);

	srand(777);
	for (int n = 0; n < 300; n++) {
		for (int i = 0; i < 9; i++)
			lc[i] = (uint8_t)rand();
		dmr_emb_lc_encode_bits(lc, bits);
		ref_emb_encode(lc, air);
		pack_bits(air, refbits);
		CHECK(memcmp(bits, refbits, 16) == 0);
		CHECK(ref_emb_decode(bits, out) && memcmp(out, lc, 9) == 0);
		CHECK(dmr_emb_lc_decode_bits(bits, out) && memcmp(out, lc, 9) == 0);
		// From B-D alone: the same LC, and any single error in B-D refused
		CHECK(dmr_emb_lc_decode_bd(bits, out) == DMR_EMB_LC && memcmp(out, lc, 9) == 0);
		{
			uint8_t bd[12];
			int k = n % 96;
			memcpy(bd, bits, 12);
			bd[k / 8] ^= (uint8_t)(0x80 >> (k % 8));
			CHECK(dmr_emb_lc_decode_bd(bd, out) == DMR_EMB_NONE);
			uint8_t bits_cs[16];
			dmr_emb_lc_encode_bits_cs(lc, (uint8_t)((dmr_emb_lc_checksum(lc) + 1) % 31), bits_cs);
			CHECK(dmr_emb_lc_decode_bd(bits_cs, out) == DMR_EMB_LC_BAD_CS && memcmp(out, lc, 9) == 0);
		}

		// One bit error anywhere is corrected
		uint8_t bad[16];
		int e = n % 128;
		memcpy(bad, bits, 16);
		bad[e / 8] ^= (uint8_t)(0x80 >> (e % 8));
		CHECK(dmr_emb_lc_decode_bits(bad, out) && memcmp(out, lc, 9) == 0);
		// Two errors in one row (air bits 8 apart are one row, adjacent columns) are rebuilt from the other rows, two
		// such rows are refused
		int e2 = (e + 8) % 128;
		if (e % 8 != 7 && e2 != 127 && e != 127) {
			bad[e2 / 8] ^= (uint8_t)(0x80 >> (e2 % 8));
			CHECK(dmr_emb_lc_decode_bits(bad, out) && memcmp(out, lc, 9) == 0);
			bad[e / 8] ^= (uint8_t)(0x80 >> ((e + 1) % 8));
			bad[e2 / 8] ^= (uint8_t)(0x80 >> ((e2 + 1) % 8));
			CHECK(dmr_emb_lc_decode(bad, out) == DMR_EMB_NONE);
		}

		// Fragments B-E are the 4 x 32 bits in order; the reassembler wants first, cont, cont, last
		dmr_emb_lc_encode(lc, frag);
		CHECK(memcmp(frag[0], bits, 4) == 0 && memcmp(frag[3], &bits[12], 4) == 0);
		dmr_emb_rx_t rx;
		dmr_emb_rx_reset(&rx);
		CHECK(!dmr_emb_rx_push(&rx, frag[0], DMR_LCSS_FIRST, out));
		CHECK(!dmr_emb_rx_push(&rx, frag[1], DMR_LCSS_CONTINUATION, out));
		CHECK(!dmr_emb_rx_push(&rx, frag[2], DMR_LCSS_CONTINUATION, out));
		memset(out, 0, 9);
		CHECK(dmr_emb_rx_push(&rx, frag[3], DMR_LCSS_LAST, out) && memcmp(out, lc, 9) == 0);
		// A missing continuation spoils it
		CHECK(!dmr_emb_rx_push(&rx, frag[0], DMR_LCSS_FIRST, out));
		CHECK(!dmr_emb_rx_push(&rx, frag[1], DMR_LCSS_CONTINUATION, out));
		CHECK(!dmr_emb_rx_push(&rx, frag[3], DMR_LCSS_LAST, out));
	}
	test_emb_lc_repeats(0);
	test_emb_lc_repeats(3);
	CHECK(dmr_emb_lcss(0) == 0 && dmr_emb_lcss(1) == 1 && dmr_emb_lcss(2) == 3 && dmr_emb_lcss(3) == 3 &&
	      dmr_emb_lcss(4) == 2 && dmr_emb_lcss(5) == 0);
}

// Talker alias LCs for a string: 8-bit format (header 6 characters, blocks 7) or 7-bit (7, 8)
static int mk_alias(const char *text, int format, uint8_t lcs[4][9])
{
	int len = (int)strlen(text), width = format == DMR_TA_7BIT ? 7 : 8, start = format == DMR_TA_7BIT ? 0 : 1;
	uint8_t stream[28] = { 0 };

	for (int i = 0; i < len; i++)
		for (int b = 0; b < width; b++)
			if ((text[i] >> (width - 1 - b)) & 1) {
				int at = start + i * width + b;
				stream[at / 8] |= (uint8_t)(0x80 >> (at % 8));
			}
	int nbits = start + len * width, blocks = nbits <= 49 ? 0 : (nbits - 49 + 55) / 56;

	memset(lcs, 0, 4 * 9);
	lcs[0][0] = DMR_FLCO_TA_HEADER;
	lcs[0][2] = (uint8_t)((format << 6) | (len << 1) | lcbit(stream, 0));
	for (int i = 0; i < 48; i++)
		if (lcbit(stream, 1 + i))
			lcs[0][3 + i / 8] |= (uint8_t)(0x80 >> (i % 8));
	for (int bl = 1; bl <= blocks; bl++) {
		lcs[bl][0] = (uint8_t)(DMR_FLCO_TA_HEADER + bl);
		for (int i = 0; i < 56; i++)
			if (lcbit(stream, 49 + (bl - 1) * 56 + i))
				lcs[bl][2 + i / 8] |= (uint8_t)(0x80 >> (i % 8));
	}
	return 1 + blocks;
}

static void test_alias(void)
{
	uint8_t lcs[4][9];
	dmr_ta_t ta;
	int n = mk_alias("Q0TEST Charlie", DMR_TA_ISO8, lcs);

	CHECK(n == 3);
	dmr_ta_reset(&ta);
	CHECK(dmr_ta_push(&ta, lcs[0]));
	CHECK(strcmp(ta.text, "Q0TEST") == 0 && !ta.complete);
	CHECK(!dmr_ta_push(&ta, lcs[2]));	// block 2 before block 1: nothing new shows
	CHECK(strcmp(ta.text, "Q0TEST") == 0);
	CHECK(dmr_ta_push(&ta, lcs[1]));
	CHECK(strcmp(ta.text, "Q0TEST Charlie") == 0 && ta.complete);
	CHECK(!dmr_ta_push(&ta, lcs[1]));	// repeats change nothing

	n = mk_alias("QD9XYZ Bob Smith Radio", DMR_TA_7BIT, lcs);
	dmr_ta_reset(&ta);
	for (int i = 0; i < n; i++)
		dmr_ta_push(&ta, lcs[i]);
	CHECK(strcmp(ta.text, "QD9XYZ Bob Smith Radio") == 0 && ta.complete);
}

// ---------------------------------------------------------------------------------------------------------------
// Call stack harness

static uint32_t now;
static unsigned sub_ms;	// time into the current slot

static struct {
	unsigned begins, ends, frames, losts;
	dmr_caller_t caller;
	uint8_t first[9];
	uint8_t last[9];
	uint8_t seq[256];	// first octet of each frame played
} sink_log;

static void s_begin(const dmr_caller_t *c, void *ctx) { (void)ctx; sink_log.begins++; sink_log.caller = *c; }
static void s_frame(const uint8_t f[9], void *ctx)
{
	(void)ctx;
	if (sink_log.frames == 0)
		memcpy(sink_log.first, f, 9);
	memcpy(sink_log.last, f, 9);
	if (sink_log.frames < sizeof(sink_log.seq))
		sink_log.seq[sink_log.frames] = f[0];
	sink_log.frames++;
}
static void s_lost(void *ctx) { (void)ctx; sink_log.losts++; }
static void s_end(void *ctx) { (void)ctx; sink_log.ends++; }

static const dmr_voice_sink_t sink = { .begin = s_begin, .frame = s_frame, .lost = s_lost, .end = s_end };

// TX source: a frame every 20 ms of simulated time, numbered in octet 0 (and a fixed pattern after)
static struct {
	bool on;
	uint32_t start_ms;
	unsigned produced, taken, begins, ends;
	bool starve;
	bool unpaced;	// always a frame ready, as with a modem that makes the voice itself
	bool busy;		// the source still has a tail to send (dmr_voice_source_t.busy)
} src;

static void src_begin(void *ctx) { (void)ctx; src.on = true; src.start_ms = now; src.produced = src.taken = 0; src.begins++; }
static void src_end(void *ctx) { (void)ctx; src.on = false; src.ends++; }
static bool src_next(uint8_t f[9], void *ctx)
{
	(void)ctx;
	if (!src.on || src.starve)
		return false;
	unsigned avail = (now - src.start_ms) / 20 + 1;	// first frame 0 ms after begin
	if (src.taken >= avail && !src.unpaced)
		return false;
	f[0] = (uint8_t)(src.taken + 1);
	for (int i = 1; i < 9; i++)
		f[i] = (uint8_t)(0xA0 + i);
	src.taken++;
	return true;
}

static bool src_busy(void *ctx) { (void)ctx; return src.busy; }

static const dmr_voice_source_t source = { .begin = src_begin, .next = src_next, .end = src_end, .busy = src_busy };

// 10 ms steps; a slot boundary every 30 ms; the stack polled every step
static void run_ms(unsigned ms)
{
	for (unsigned t = 0; t < ms; t += 10) {
		now += 10;
		sub_ms += 10;
		if (sub_ms >= 30) {
			sub_ms = 0;
			sim_slot();
		}
		dmr_call_poll(now);
	}
}

static dmr_call_config_t base_cfg(void)
{
	static const uint32_t list[] = { TG_LIST, 9 };
	dmr_call_config_t c;

	dmr_call_config_default(&c);
	c.own_id = OWN_ID;
	c.cc = 1;
	c.ts = 1;
	c.talk_target.id = TG_TALK;
	c.listen.groups = list;
	c.listen.group_count = 2;
	return c;
}

static const hal_dmr_modem_t *modem_under_test = &sim_modem;	// sim_modem_gaps for test_rmo_listen_gaps

static void setup(const dmr_call_config_t *c)
{
	sim_reset();
	memset(&sink_log, 0, sizeof(sink_log));
	memset(&src, 0, sizeof(src));
	now = 1000;
	sub_ms = 0;
	dmr_call_init(modem_under_test);
	dmr_call_set_voice(&sink, &source);
	dmr_call_configure(c);
	CHECK(dmr_call_start());
	dmr_call_poll(now);
}

static const dmr_call_view_t *V(void) { return dmr_call_view(); }

// Received bursts as a driver reports them
static void rx_header_at(const uint8_t lc[9], uint8_t cc, int8_t ts, uint8_t sync, bool terminator, uint32_t slot)
{
	dmr_burst_t b;

	memset(&b, 0, sizeof(b));
	b.kind = terminator ? DMR_BURST_TERMINATOR_LC : DMR_BURST_VOICE_LC_HEADER;
	b.sync = sync;
	b.cc = cc;
	b.ts = ts;
	b.crc_ok = true;
	b.in_step = true;
	b.len = 12;
	dmr_lc_encode_full(lc, terminator ? DMR_RS_MASK_TERMINATOR : DMR_RS_MASK_VOICE_HEADER, b.payload);
	sim_rx_at(&b, slot);
}

static void rx_header(const uint8_t lc[9], uint8_t cc, int8_t ts, uint8_t sync, bool terminator)
{
	rx_header_at(lc, cc, ts, sync, terminator, 0);
}

// Voice burst; frames numbered from *frame; lc != NULL: the modem reports an assembled embedded LC with it
static void rx_voice_at(uint8_t index, uint8_t cc, int8_t ts, uint8_t sync, unsigned *frame, const uint8_t *lc,
			bool pi, uint32_t slot)
{
	dmr_burst_t b;

	memset(&b, 0, sizeof(b));
	b.kind = DMR_BURST_VOICE;
	b.voice_index = index;
	b.sync = index == 0 ? sync : DMR_SYNC_NONE;
	b.cc = cc;
	b.ts = ts;
	b.crc_ok = true;
	b.pi = pi;
	b.in_step = true;
	b.rssi_dbm = -85;
	b.len = 27;
	for (int f = 0; f < 3; f++) {
		b.payload[f * 9] = (uint8_t)((*frame)++);
		memset(&b.payload[f * 9 + 1], 0x55, 8);
	}
	if (lc) {
		b.lc_valid = true;
		memcpy(b.lc, lc, 9);
	}
	sim_rx_at(&b, slot);
}

static void rx_voice(uint8_t index, uint8_t cc, int8_t ts, uint8_t sync, unsigned *frame, const uint8_t *lc, bool pi)
{
	rx_voice_at(index, cc, ts, sync, frame, lc, pi, 0);
}

// A call as heard: header (optional), superframes from burst `from`, embedded LC reported on each F, terminator
static void rx_call(const uint8_t lc[9], uint8_t cc, bool header, int from, int superframes, bool term, unsigned *frame)
{
	if (header) {
		for (int h = 0; h < 3; h++) {
			rx_header(lc, cc, 0, DMR_SYNC_MS, false);
			run_ms(60);
		}
	}
	for (int sf = 0; sf < superframes; sf++)
		for (int i = (sf == 0 ? from : 0); i < 6; i++) {
			rx_voice((uint8_t)i, cc, 0, DMR_SYNC_MS, frame, i == 5 ? lc : NULL, false);
			run_ms(60);
		}
	if (term) {
		rx_header(lc, cc, 0, DMR_SYNC_MS, true);
		run_ms(60);
	}
}

// ---------------------------------------------------------------------------------------------------------------
// TX

static void check_tx_burst_sequence(unsigned first, uint8_t expect_lc[9], unsigned *voice_bursts)
{
	uint8_t full[12];
	unsigned i = first, v = 0;

	dmr_lc_encode_full(expect_lc, DMR_RS_MASK_VOICE_HEADER, full);
	for (int h = 0; h < DMR_CALL_TX_HEADERS; h++, i++) {
		CHECK(sim.air[i].kind == DMR_BURST_VOICE_LC_HEADER);
		CHECK(sim.air[i].len == 12 && sim.air[i].host_crc && memcmp(sim.air[i].payload, full, 12) == 0);
	}
	// Voice straight after the headers (gotcha 1.1), A-F in order, B-E carrying the LC's fragments
	dmr_emb_rx_t rx;
	dmr_emb_rx_reset(&rx);
	unsigned lcs = 0;
	while (i < sim.air_count && sim.air[i].kind == DMR_BURST_VOICE) {
		sim_air_t *a = &sim.air[i];
		uint8_t out[9];

		CHECK(a->voice_index == v % 6);
		CHECK(a->len == 27 && !a->host_crc);
		CHECK(a->lcss == dmr_emb_lcss(a->voice_index));
		if (a->voice_index >= 1 && a->voice_index <= 4 && dmr_emb_rx_push(&rx, a->emb, a->lcss, out)) {
			CHECK(memcmp(out, expect_lc, 9) == 0);
			lcs++;
		}
		if (a->voice_index == 4) {	// all four fragments of this superframe: the reference decoder agrees
			uint8_t bits[16], out2[9];

			for (int k = 0; k < 4; k++)
				memcpy(&bits[4 * k], sim.air[i - 3 + k].emb, 4);
			CHECK(ref_emb_decode(bits, out2) && memcmp(out2, expect_lc, 9) == 0);
		}
		i++;
		v++;
	}
	CHECK(v > 0 && v % 6 == 0);	// ends at a superframe boundary
	CHECK(lcs == v / 6);
	dmr_lc_encode_full(expect_lc, DMR_RS_MASK_TERMINATOR, full);
	CHECK(i < sim.air_count && sim.air[i].kind == DMR_BURST_TERMINATOR_LC);
	CHECK(sim.air[i].host_crc && memcmp(sim.air[i].payload, full, 12) == 0);
	CHECK(i + 1 == sim.air_count);
	*voice_bursts = v;
}

static void test_tx_call(void)
{
	dmr_call_config_t c = base_cfg();
	uint8_t lc[9];
	unsigned v;

	setup(&c);
	CHECK(sim.started && sim.cc_filter == 1 && sim.locked_ts == 0);
	dmr_call_ptt(true);
	run_ms(10);
	CHECK(V()->state == DMR_CALL_STATE_TX && V()->phase == DMR_CALL_PHASE_TX_VOICE);
	CHECK(sim.tx_begins == 1 && sim.last_timing == DMR_TIMING_OWN && sim.last_ts == 1);
	mk_lc(lc, DMR_FLCO_GROUP_VOICE, TG_TALK, OWN_ID);
	CHECK(sim.emb_lc_set && memcmp(sim.emb_lc, lc, 9) == 0);
	CHECK(V()->caller.src == OWN_ID && V()->caller.dst == TG_TALK && V()->caller.group);
	CHECK(src.begins == 1);
	run_ms(1000);
	CHECK(!V()->tx_released);
	dmr_call_ptt(false);	// mid superframe
	run_ms(10);
	unsigned taken = src.taken;
	CHECK(V()->phase == DMR_CALL_PHASE_TX_VOICE);	// finishing the superframe
	CHECK(V()->tx_released && sim.tx_releases == 1);
	run_ms(600);
	CHECK(V()->state == DMR_CALL_STATE_IDLE && V()->phase == DMR_CALL_PHASE_IDLE);
	CHECK(sim.tx_ends == 1 && sim.tx_aborts == 0 && sim.underflows == 0);
	CHECK(src.taken == taken);	// nothing said after the release goes out
	CHECK(src.ends == 1);
	check_tx_burst_sequence(0, lc, &v);
	CHECK(v >= 18);
	// Every encoded frame went out, in order, with silence only where the encoder had nothing yet
	unsigned silent = 0, expect = 1;
	for (unsigned i = DMR_CALL_TX_HEADERS; i < DMR_CALL_TX_HEADERS + v; i++)
		for (int f = 0; f < 3; f++) {
			const uint8_t *fr = &sim.air[i].payload[f * 9];
			if (memcmp(fr, dmr_ambe_silence, 9) == 0) {
				silent++;
			} else {
				CHECK(fr[0] == (uint8_t)expect);
				expect++;
			}
		}
	CHECK(expect - 1 == taken && silent == 3 * v - taken);	// the rest of the superframe is silence
	CHECK(V()->tx_underruns <= 3);
	printf("# TX: %u headers, %u voice bursts, %u silence frames, 1 terminator\n", DMR_CALL_TX_HEADERS, v, silent);
	// The talk target was the channel's: no reply countdown
	CHECK(!V()->reply_active && V()->tx_target.id == TG_TALK);
}

// Fewer bursts ahead of the air (a modem with its own voice) end the call sooner, and still on a whole superframe
static unsigned release_ms(uint8_t ahead, unsigned hold_ms)
{
	dmr_call_config_t c = base_cfg();
	unsigned v, ms = 0;
	uint8_t lc[9];

	c.tx_ahead = ahead;
	setup(&c);
	src.unpaced = true;
	dmr_call_ptt(true);
	run_ms(hold_ms);
	dmr_call_ptt(false);
	while (V()->state != DMR_CALL_STATE_IDLE && ms < 2000) {
		run_ms(10);
		ms += 10;
	}
	CHECK(sim.tx_ends == 1 && sim.underflows == 0);
	mk_lc(lc, DMR_FLCO_GROUP_VOICE, TG_TALK, OWN_ID);
	check_tx_burst_sequence(0, lc, &v);
	CHECK(v % 6 == 0);
	return ms;
}

static void test_tx_ahead(void)
{
	unsigned full = 0, two = 0;

	for (unsigned i = 0; i < 6; i++) {	// a release at each burst of the superframe: the longest wait
		unsigned f = release_ms(0, 1000 + i * 60), t = release_ms(2, 1000 + i * 60);

		full = f > full ? f : full;
		two = t > two ? t : two;
	}
	printf("# release to idle, longest: %u ms with the default queue, %u ms with 2 bursts ahead\n", full, two);
	CHECK(two + 100 <= full);
}

// Frames encoded before the release but still in the encoder (the queue full, waiting for a burst to go) go out in
// what remains of the superframe; nothing encoded after the release does
static void test_tx_release_keeps_said(void)
{
	dmr_call_config_t c = base_cfg();
	unsigned v, said = 0;
	uint8_t lc[9];

	c.tx_ahead = 2;
	setup(&c);
	dmr_call_ptt(true);
	run_ms(1000);
	// The call sees the release at its next poll, 10 ms on: what the encoder has by then was said before it
	for (int i = 0; i < 6 && src.taken >= (now + 10 - src.start_ms) / 20 + 1; i++)
		run_ms(10);
	said = (now + 10 - src.start_ms) / 20 + 1;
	CHECK(src.taken < said && V()->phase == DMR_CALL_PHASE_TX_VOICE);
	dmr_call_ptt(false);
	run_ms(600);
	CHECK(V()->state == DMR_CALL_STATE_IDLE && sim.tx_ends == 1 && sim.underflows == 0);
	CHECK(src.taken == said);
	mk_lc(lc, DMR_FLCO_GROUP_VOICE, TG_TALK, OWN_ID);
	check_tx_burst_sequence(0, lc, &v);
	unsigned expect = 1;
	for (unsigned i = DMR_CALL_TX_HEADERS; i < DMR_CALL_TX_HEADERS + v; i++)
		for (int f = 0; f < 3; f++) {
			const uint8_t *fr = &sim.air[i].payload[f * 9];
			if (memcmp(fr, dmr_ambe_silence, 9) != 0) {
				CHECK(fr[0] == (uint8_t)expect);
				expect++;
			}
		}
	CHECK(expect - 1 == said);
}

// A source with a tail (an end of transmission tone): the over goes on past PTT's release, superframe by superframe,
// while the source is busy, and ends at the next boundary once it is not; a tail that never ends is cut after
// DMR_CALL_TX_TAIL_HOLDS superframes
static void test_tx_tail_hold(void)
{
	dmr_call_config_t c = base_cfg();
	setup(&c);
	src.busy = false;
	dmr_call_ptt(true);
	run_ms(1000);
	src.busy = true;
	dmr_call_ptt(false);
	run_ms(1000);		// more than the superframe the over would have ended in
	CHECK(V()->state == DMR_CALL_STATE_TX && V()->phase == DMR_CALL_PHASE_TX_VOICE && sim.tx_ends == 0);
	src.busy = false;
	run_ms(1000);
	CHECK(V()->state == DMR_CALL_STATE_IDLE && sim.tx_ends == 1 && src.ends == 1);

	// no tail: it ends in the first superframe, as before
	dmr_call_ptt(true);
	run_ms(1000);
	dmr_call_ptt(false);
	run_ms(600);
	CHECK(V()->state == DMR_CALL_STATE_IDLE && sim.tx_ends == 2);

	// a tail that never ends is cut
	src.busy = true;
	dmr_call_ptt(true);
	run_ms(1000);
	dmr_call_ptt(false);
	run_ms(400);
	CHECK(V()->state == DMR_CALL_STATE_TX);
	run_ms((DMR_CALL_TX_TAIL_HOLDS + 1) * 360 + 400);
	CHECK(V()->state == DMR_CALL_STATE_IDLE && sim.tx_ends == 3);
	src.busy = false;
}

static void test_tx_timeout_and_starve(void)
{
	dmr_call_config_t c = base_cfg();
	unsigned v;
	uint8_t lc[9];

	c.tot_s = 1;
	setup(&c);
	src.starve = true;	// encoder never ready: all silence, but the burst train keeps going
	dmr_call_ptt(true);
	run_ms(2000);
	CHECK(V()->phase == DMR_CALL_PHASE_TX_DENIED && V()->tx_error == DMR_TX_ERR_TIMEOUT);
	CHECK(sim.underflows == 0);
	mk_lc(lc, 0, TG_TALK, OWN_ID);
	check_tx_burst_sequence(0, lc, &v);
	CHECK(v == 18);	// 1 s: headers 180 ms, then voice up to the superframe boundary after the time-out
	dmr_call_ptt(false);
	run_ms(20);
	CHECK(V()->phase == DMR_CALL_PHASE_IDLE);
}

// A valid cease command shall be obeyed (ETSI TS 102 361-2 6.3.4), though the sender may send it only once (6.3.5).
// The over ends after burst F with a terminator and PTT must be released before another over.
static void test_tx_rc_cease(void)
{
	dmr_call_config_t c = base_cfg();
	dmr_call_stats_t st;
	unsigned v;
	uint8_t lc[9];

	setup(&c);
	dmr_call_reset_stats();
	dmr_call_ptt(true);
	run_ms(600);
	CHECK(V()->phase == DMR_CALL_PHASE_TX_VOICE);
	sim_rc(dmrFecRcInfo(DMR_RC_CEASE), 0);
	run_ms(10);
	CHECK(V()->phase == DMR_CALL_PHASE_TX_VOICE);	// finishing the superframe
	run_ms(600);
	CHECK(V()->phase == DMR_CALL_PHASE_TX_DENIED && V()->tx_error == DMR_TX_ERR_CEASED);
	mk_lc(lc, 0, TG_TALK, OWN_ID);
	check_tx_burst_sequence(0, lc, &v);	// whole superframes, then the terminator with LC
	dmr_call_get_stats(&st);
	CHECK(st.rc_good == 1 && st.rc_bad == 0 && st.rc_ceased == 1 && st.rc_last == DMR_RC_CEASE);
	dmr_call_ptt(false);
	run_ms(20);
	CHECK(V()->phase == DMR_CALL_PHASE_IDLE);
	// The next over isn't stopped by the last one's
	dmr_call_ptt(true);
	run_ms(600);
	CHECK(V()->phase == DMR_CALL_PHASE_TX_VOICE);
	dmr_call_ptt(false);
	run_ms(600);
	CHECK(V()->phase == DMR_CALL_PHASE_IDLE && V()->tx_error == DMR_TX_OK);
}

// An RC embedded in voice burst F is checked by its 7-bit CRC alone, which an ordinary burst F passes once in 128:
// one cease there needs a second within DMR_CALL_RC_CONFIRM_MS. A bad CRC or a power command doesn't count
static void test_tx_rc_cease_embedded(void)
{
	dmr_call_config_t c = base_cfg();
	dmr_call_stats_t st;

	setup(&c);
	dmr_call_reset_stats();
	dmr_call_ptt(true);
	run_ms(600);
	CHECK(V()->phase == DMR_CALL_PHASE_TX_VOICE);
	sim_rc(dmrFecRcInfo(DMR_RC_CEASE), DMR_RC_EMBEDDED);
	run_ms(DMR_CALL_RC_CONFIRM_MS + 100);
	CHECK(V()->phase == DMR_CALL_PHASE_TX_VOICE);
	sim_rc(dmrFecRcInfo(DMR_RC_CEASE), DMR_RC_EMBEDDED);	// too long after the first: counts as a first again
	run_ms(300);
	sim_rc((uint16_t)(dmrFecRcInfo(DMR_RC_CEASE) ^ 1u), DMR_RC_EMBEDDED);	// CRC fails
	sim_rc(dmrFecRcInfo(DMR_RC_POWER_DOWN), DMR_RC_EMBEDDED);
	run_ms(300);
	CHECK(V()->phase == DMR_CALL_PHASE_TX_VOICE);
	sim_rc(dmrFecRcInfo(DMR_RC_CEASE_REQUEST), DMR_RC_EMBEDDED);	// the second within the window
	run_ms(700);
	CHECK(V()->phase == DMR_CALL_PHASE_TX_DENIED && V()->tx_error == DMR_TX_ERR_CEASED);
	dmr_call_get_stats(&st);
	CHECK(st.rc_good == 4 && st.rc_bad == 1 && st.rc_ceased == 1 && st.rc_last == DMR_RC_CEASE_REQUEST);
	dmr_call_ptt(false);
	run_ms(20);
	CHECK(V()->phase == DMR_CALL_PHASE_IDLE);
}

// A dedicated RC the modem is less sure of (DMR_RC_WEAK) needs a second too, weak or not; a clean one stops at once
static void test_tx_rc_cease_weak(void)
{
	dmr_call_config_t c = base_cfg();

	for (int k = 0; k < 2; k++) {
		setup(&c);
		dmr_call_ptt(true);
		run_ms(600);
		sim_rc(dmrFecRcInfo(DMR_RC_CEASE), DMR_RC_WEAK);
		run_ms(DMR_CALL_RC_CONFIRM_MS + 100);
		CHECK(V()->phase == DMR_CALL_PHASE_TX_VOICE);	// one alone
		sim_rc(dmrFecRcInfo(DMR_RC_CEASE), DMR_RC_WEAK);
		run_ms(300);
		CHECK(V()->phase == DMR_CALL_PHASE_TX_VOICE);
		sim_rc(dmrFecRcInfo(DMR_RC_CEASE), k == 0 ? DMR_RC_WEAK : 0);
		run_ms(700);
		CHECK(V()->phase == DMR_CALL_PHASE_TX_DENIED && V()->tx_error == DMR_TX_ERR_CEASED);
		dmr_call_ptt(false);
		run_ms(20);
		CHECK(V()->phase == DMR_CALL_PHASE_IDLE);
	}
}

static void test_tx_refused(void)
{
	dmr_call_config_t c = base_cfg();

	setup(&c);
	sim.refuse_tx = true;
	dmr_call_ptt(true);
	run_ms(30);
	CHECK(V()->phase == DMR_CALL_PHASE_TX_DENIED && V()->tx_error == DMR_TX_ERR_REJECTED);
	dmr_call_ptt(false);
	run_ms(30);
	sim.refuse_tx = false;
	// The modem's polite refusal during the call
	dmr_call_ptt(true);
	run_ms(100);
	sim.reject_next = true;
	run_ms(100);
	CHECK(V()->phase == DMR_CALL_PHASE_TX_DENIED && V()->tx_error == DMR_TX_ERR_REJECTED);
	CHECK(src.ends == 1);
	dmr_call_ptt(false);
	run_ms(30);
	CHECK(V()->phase == DMR_CALL_PHASE_IDLE);
}

// The end of a transmission wakes the poll's owner (dmr_call_set_wake) with the event already queued: one poll at the
// same time ends the call, without waiting for the next tick. Nothing else wakes it
static unsigned wakes;
static void on_wake(void) { wakes++; }

static void test_tx_done_wake(void)
{
	dmr_call_config_t c = base_cfg();

	setup(&c);
	dmr_call_set_wake(on_wake);
	wakes = 0;
	dmr_call_ptt(true);
	run_ms(500);
	CHECK(V()->state == DMR_CALL_STATE_TX && wakes == 0);	// slot ticks, bursts, the start: no wake
	dmr_call_ptt(false);
	// The slots alone until the modem says it is done, polling as run_ms does until then
	for (unsigned t = 0; t < 1000 && wakes == 0; t += 10) {
		now += 10;
		sub_ms += 10;
		if (sub_ms >= 30) {
			sub_ms = 0;
			sim_slot();
		}
		if (wakes == 0)
			dmr_call_poll(now);
	}
	CHECK(wakes == 1 && sim.tx_ends == 1);
	CHECK(V()->state == DMR_CALL_STATE_TX);
	dmr_call_poll(now);
	CHECK(V()->state == DMR_CALL_STATE_IDLE && V()->phase == DMR_CALL_PHASE_IDLE);
	run_ms(300);
	CHECK(wakes == 1);

	// A refusal mid call wakes it too
	dmr_call_ptt(true);
	run_ms(100);
	sim.reject_next = true;
	run_ms(100);
	CHECK(V()->tx_error == DMR_TX_ERR_REJECTED && wakes == 2);
	dmr_call_ptt(false);
	run_ms(30);
	dmr_call_set_wake(NULL);
}

// A modem that takes the transmission but never sends a burst (no slot timing: a modem not answering).
// The call must end on its own, PTT held or released, not wait for a superframe boundary that never comes
static void test_tx_modem_stalled(void)
{
	dmr_call_config_t c = base_cfg();

	// Stalled from the start, PTT held: refused once the modem has taken nothing for DMR_CALL_TX_STALL_MS
	setup(&c);
	sim.stalled = true;
	dmr_call_ptt(true);
	run_ms(10);
	CHECK(V()->phase == DMR_CALL_PHASE_TX_VOICE && sim.tx_begins == 1);
	run_ms(DMR_CALL_TX_STALL_MS - 100);
	CHECK(V()->phase == DMR_CALL_PHASE_TX_VOICE);
	run_ms(200);
	CHECK(V()->phase == DMR_CALL_PHASE_TX_DENIED && V()->tx_error == DMR_TX_ERR_STALLED);
	CHECK(sim.tx_aborts == 1 && sim.air_count == 0);
	CHECK(src.begins == 1 && src.ends == 1);
	dmr_call_ptt(false);
	run_ms(20);
	CHECK(V()->phase == DMR_CALL_PHASE_IDLE && V()->state == DMR_CALL_STATE_IDLE);

	// PTT released early (the terminator waits for a boundary that never comes): back to idle all the same
	setup(&c);
	sim.stalled = true;
	dmr_call_ptt(true);
	run_ms(300);
	dmr_call_ptt(false);
	run_ms(DMR_CALL_TX_STALL_MS);
	CHECK(V()->phase == DMR_CALL_PHASE_IDLE && V()->tx_error == DMR_TX_ERR_STALLED);
	CHECK(sim.tx_aborts == 1 && src.ends == 1);

	// The time-out has the same wait: it too ends the call on a stalled modem
	c.tot_s = 1;
	setup(&c);
	sim.stalled = true;
	dmr_call_ptt(true);
	run_ms(DMR_CALL_TX_STALL_MS + 100);
	CHECK(V()->phase == DMR_CALL_PHASE_TX_DENIED);
	dmr_call_ptt(false);
	run_ms(20);
	c.tot_s = 0;

	// A modem that stops mid-call; a working one is never cut, however long the call
	setup(&c);
	dmr_call_ptt(true);
	run_ms(3 * DMR_CALL_TX_STALL_MS);
	CHECK(V()->phase == DMR_CALL_PHASE_TX_VOICE && sim.tx_aborts == 0 && sim.air_count > 0);
	sim.stalled = true;
	run_ms(DMR_CALL_TX_STALL_MS + 100);
	CHECK(V()->phase == DMR_CALL_PHASE_TX_DENIED && V()->tx_error == DMR_TX_ERR_STALLED && sim.tx_aborts == 1);
	dmr_call_ptt(false);
	run_ms(20);
	CHECK(V()->phase == DMR_CALL_PHASE_IDLE);

	// The next PTT on a modem that recovered is a normal call
	sim.stalled = false;
	dmr_call_ptt(true);
	run_ms(500);
	dmr_call_ptt(false);
	run_ms(600);
	CHECK(V()->phase == DMR_CALL_PHASE_IDLE && V()->tx_error == DMR_TX_OK && sim.tx_ends == 1);
}

static bool permit_busy_flag;
static bool permit_busy(void) { return permit_busy_flag; }

// Talk permit before keying (permit_hold_ms): the admitted call holds in its own phase, still receiving, until the
// minimum has passed and permit_busy() is false, at most DMR_CALL_PERMIT_MAX_MS
static void test_tx_permit_hold(void)
{
	dmr_call_config_t c = base_cfg();
	c.permit_hold_ms = 40;
	c.permit_busy = permit_busy;
	setup(&c);
	uint8_t seq = V()->permit_seq;
	permit_busy_flag = true;
	dmr_call_ptt(true);
	run_ms(10);
	CHECK(V()->phase == DMR_CALL_PHASE_TX_PERMIT && V()->state == DMR_CALL_STATE_TX && sim.tx_begins == 0);
	CHECK(V()->permit_seq == (uint8_t)(seq + 1));
	run_ms(100);	// past the minimum, the beep still playing
	CHECK(V()->phase == DMR_CALL_PHASE_TX_PERMIT && sim.tx_begins == 0);
	permit_busy_flag = false;
	run_ms(10);
	CHECK(V()->phase == DMR_CALL_PHASE_TX_VOICE && sim.tx_begins == 1);
	dmr_call_ptt(false);
	run_ms(600);
	CHECK(V()->phase == DMR_CALL_PHASE_IDLE);

	// Busy for good: keys at the maximum
	setup(&c);
	permit_busy_flag = true;
	dmr_call_ptt(true);
	run_ms(DMR_CALL_PERMIT_MAX_MS - 20);
	CHECK(V()->phase == DMR_CALL_PHASE_TX_PERMIT && sim.tx_begins == 0);
	run_ms(40);
	CHECK(V()->phase == DMR_CALL_PHASE_TX_VOICE && sim.tx_begins == 1);
	dmr_call_ptt(false);
	run_ms(600);

	// PTT released in the hold: nothing is sent
	setup(&c);
	dmr_call_ptt(true);
	run_ms(10);
	CHECK(V()->phase == DMR_CALL_PHASE_TX_PERMIT);
	dmr_call_ptt(false);
	run_ms(100);
	CHECK(V()->phase == DMR_CALL_PHASE_IDLE && V()->state == DMR_CALL_STATE_IDLE && sim.tx_begins == 0);

	// A call begins in the hold: refused as at PTT (no access wait), nothing sent
	uint8_t lc[9];
	unsigned frame = 1;
	mk_lc(lc, 0, TG_LIST, 9997030);
	setup(&c);
	permit_busy_flag = true;
	dmr_call_ptt(true);
	run_ms(10);
	CHECK(V()->phase == DMR_CALL_PHASE_TX_PERMIT);
	rx_header(lc, 1, 0, DMR_SYNC_MS, false);
	run_ms(10);
	CHECK(V()->phase == DMR_CALL_PHASE_TX_DENIED && V()->tx_error == DMR_TX_ERR_BUSY && sim.tx_begins == 0);
	dmr_call_ptt(false);
	run_ms(600);
	permit_busy_flag = false;

	// With an access wait: back to access while the call runs, then a new permit and the key-up
	c.access_wait_ms = 2000;
	setup(&c);
	seq = V()->permit_seq;
	permit_busy_flag = true;
	dmr_call_ptt(true);
	run_ms(10);
	rx_call(lc, 1, true, 0, 1, false, &frame);
	CHECK(V()->phase == DMR_CALL_PHASE_TX_ACCESS && V()->state == DMR_CALL_STATE_RX && sim.tx_begins == 0);
	rx_header(lc, 1, 0, DMR_SYNC_MS, true);
	run_ms(20);
	CHECK(V()->phase == DMR_CALL_PHASE_TX_PERMIT && V()->permit_seq == (uint8_t)(seq + 2) && sim.tx_begins == 0);
	permit_busy_flag = false;
	run_ms(50);
	CHECK(V()->phase == DMR_CALL_PHASE_TX_VOICE && sim.tx_begins == 1);
	dmr_call_ptt(false);
	run_ms(600);
	c.access_wait_ms = 0;

	// Through a repeater: the hold follows the wake-up, the permit plays only once the repeater answered
	c.rmo = true;
	c.ts = 2;
	setup(&c);
	sim.wake_repeater_on_csbk = true;
	seq = V()->permit_seq;
	permit_busy_flag = true;
	dmr_call_ptt(true);
	run_ms(10);
	CHECK(V()->phase == DMR_CALL_PHASE_TX_WAKEUP && V()->permit_seq == seq);
	run_ms(400);
	CHECK(V()->phase == DMR_CALL_PHASE_TX_PERMIT && V()->repeater_up && V()->permit_seq == (uint8_t)(seq + 1));
	CHECK(sim.air_count == 1 && sim.air[0].kind == DMR_BURST_CSBK);
	permit_busy_flag = false;
	run_ms(50);
	CHECK(V()->phase == DMR_CALL_PHASE_TX_VOICE && sim.last_timing == DMR_TIMING_ALIGNED);
	dmr_call_ptt(false);
	run_ms(600);
	CHECK(V()->phase == DMR_CALL_PHASE_IDLE);

	// A short press through a repeater: the wake-up goes on, no hold and nothing more sent once it answers
	setup(&c);
	sim.wake_repeater_on_csbk = true;
	seq = V()->permit_seq;
	dmr_call_ptt(true);
	run_ms(10);
	dmr_call_ptt(false);
	run_ms(600);
	CHECK(V()->phase == DMR_CALL_PHASE_IDLE && V()->permit_seq == seq && sim.air_count == 1);

	// The repeater drops in the hold (it outlasts DMR_CALL_REPEATER_HOLD_MS): woken again, never keyed blind
	setup(&c);
	sim.repeater = true;
	run_ms(180);
	CHECK(V()->repeater_up);
	permit_busy_flag = true;
	dmr_call_ptt(true);
	run_ms(10);
	CHECK(V()->phase == DMR_CALL_PHASE_TX_PERMIT && sim.tx_begins == 0);
	sim.repeater = false;
	run_ms(DMR_CALL_REPEATER_HOLD_MS + 40);
	CHECK(V()->phase == DMR_CALL_PHASE_TX_WAKEUP && sim.air_count == 1 && sim.air[0].kind == DMR_BURST_CSBK);
	permit_busy_flag = false;
	dmr_call_ptt(false);
	run_ms(3000);
}

static void test_rmo_air_slot_alignment(void)
{
	for (uint8_t ts = 1; ts <= 2; ts++) {
		for (uint8_t phase = 0; phase < 2; phase++) {
			dmr_call_config_t c = base_cfg();
			c.rmo = true;
			c.ts = ts;
			setup(&c);
			sim.repeater = true;
			sim.slot = phase;
			run_ms(180);
			CHECK(V()->repeater_up);
			dmr_call_ptt(true);
			run_ms(600);
			CHECK(V()->phase == DMR_CALL_PHASE_TX_VOICE);
			dmr_call_ptt(false);
			run_ms(600);
			CHECK(V()->phase == DMR_CALL_PHASE_IDLE && sim.air_count > 0);
			bool voice = false;
			for (unsigned i = 0; i < sim.air_count; i++) {
				// The ts recorded at tx_begin says nothing about which slot the bursts used
				CHECK(1 + (sim.air[i].slot & 1) == ts);
				voice |= sim.air[i].kind == DMR_BURST_VOICE;
			}
			CHECK(voice);
		}
	}
}

// The board's receiver follows the wake-up (dmr_call_set_wake_listen)
static unsigned listen_on, listen_off;
static void on_wake_listen(bool listen) { if (listen) listen_on++; else listen_off++; }

// One burst of the repeater's outbound, so it counts as up
static void repeater_outbound_keepalive(void)
{
	dmr_burst_t b;

	memset(&b, 0, sizeof(b));
	b.kind = DMR_BURST_IDLE;
	b.cc = 1;
	b.ts = 1;
	b.sync = DMR_SYNC_BS;
	b.crc_ok = true;
	sim_rx(&b);
}

static bool slot_ok;
static bool sim_slot_verified(void) { return slot_ok; }
static bool acquiring;
static bool sim_rx_acquiring(void) { return acquiring; }

// An aligned start waits for the modem to settle the outbound's slots, and is denied if it never does
// The repeater heard up at key-up, the slot verify pending: no talk permit until the verify admits the call, then
// the permit's full hold; a verify that times out denies with no permit before it
static void test_permit_in_slot_verify(void)
{
	dmr_call_config_t c = base_cfg();
	hal_dmr_modem_t m = sim_modem;

	c.rmo = true;
	c.permit_hold_ms = 140;
	m.slot_verified = sim_slot_verified;
	m.cach_ticks = true;
	modem_under_test = &m;
	dmr_call_set_wake_listen(on_wake_listen);
	setup(&c);
	sim.repeater = true;
	run_ms(200);
	slot_ok = false;
	uint8_t seq = V()->permit_seq;
	unsigned woken = V()->wake_sent;
	dmr_call_ptt(true);
	run_ms(100);
	CHECK(V()->permit_seq == seq && sim.tx_begins == 0);
	slot_ok = true;			// verified 100 ms in: the permit sounds now, its hold after
	run_ms(20);
	CHECK(V()->permit_seq == (uint8_t)(seq + 1) && V()->phase == DMR_CALL_PHASE_TX_PERMIT && sim.tx_begins == 0);
	run_ms(140);
	CHECK(V()->phase == DMR_CALL_PHASE_TX_VOICE && sim.tx_begins == 1);
	CHECK(V()->permit_seq == (uint8_t)(seq + 1) && V()->wake_sent == woken);
	dmr_call_ptt(false);
	run_ms(600);

	// Never verified: denied, with no permit before the deny
	slot_ok = false;
	dmr_call_ptt(true);
	run_ms(DMR_CALL_SLOT_VERIFY_MS + 200);
	CHECK(sim.tx_begins == 1 && V()->permit_seq == (uint8_t)(seq + 1));
	CHECK(V()->phase != DMR_CALL_PHASE_TX_VOICE && V()->phase != DMR_CALL_PHASE_TX_PERMIT);
	dmr_call_ptt(false);
	slot_ok = true;
	run_ms(600);
	sim.repeater = false;
	modem_under_test = NULL;
	dmr_call_set_wake_listen(NULL);
}

// A modem whose ticks are CACHs (SCT) on another repeater's outbound: CACHs carry no color code, so the modem flags
// its ticks from the color code it read (DMR_TICK_CC_OTHER), and they don't bring our repeater up; ours still do
static void test_cach_ticks_cc_flag(void)
{
	dmr_call_config_t c = base_cfg();
	hal_dmr_modem_t m = sim_modem;

	c.rmo = true;
	m.slot_verified = sim_slot_verified;
	m.cach_ticks = true;
	modem_under_test = &m;
	setup(&c);
	sim.repeater = true;
	sim.listen_other_cc = true;
	sim.tick_cc_other = true;	// the modem read that color code
	run_ms(1000);
	CHECK(!V()->repeater_up);
	sim.listen_other_cc = false;
	sim.tick_cc_other = false;
	run_ms(200);
	CHECK(V()->repeater_up);

	// Idle (CACHs, no frames): a key-up wakes ours. Ours counts once the modem reads our color code, as soon as before
	setup(&c);
	sim.repeater = true;
	sim.ticks_only = true;
	sim.tick_cc_other = true;
	run_ms(1000);
	CHECK(!V()->repeater_up);
	slot_ok = true;
	dmr_call_ptt(true);
	run_ms(20);
	CHECK(V()->phase == DMR_CALL_PHASE_TX_WAKEUP);
	dmr_call_ptt(false);
	run_ms(600);
	sim.tick_cc_other = false;
	run_ms(180);
	CHECK(V()->repeater_up);
	slot_ok = false;
	sim.repeater = false;
	modem_under_test = &sim_modem;
}

static void test_slot_verified(void)
{
	dmr_call_config_t c = base_cfg();
	hal_dmr_modem_t m = sim_modem;

	c.rmo = true;
	m.slot_verified = sim_slot_verified;
	m.cach_ticks = true;	// the modem with slot_verified (SCT): its ticks are CACHs, its idle outbound no bursts
	modem_under_test = &m;
	dmr_call_set_wake_listen(on_wake_listen);

	// After a wake-up: held with the receiver still on, then the transmit set-up back and the voice
	setup(&c);
	slot_ok = false;
	listen_on = listen_off = 0;
	sim.wake_repeater_on_csbk = true;
	dmr_call_ptt(true);
	run_ms(500);
	CHECK(V()->phase != DMR_CALL_PHASE_TX_VOICE && listen_on == 1 && listen_off == 0);
	slot_ok = true;
	run_ms(100);
	CHECK(V()->phase == DMR_CALL_PHASE_TX_VOICE && listen_off == 1);
	dmr_call_ptt(false);
	run_ms(600);

	// The repeater up, keyed before the modem has verified: no burst until it has
	slot_ok = false;
	repeater_outbound_keepalive();
	unsigned begins = sim.tx_begins;

	dmr_call_ptt(true);
	run_ms(200);
	CHECK(sim.tx_begins == begins);
	repeater_outbound_keepalive();
	slot_ok = true;
	run_ms(100);
	CHECK(sim.tx_begins == begins + 1 && V()->phase == DMR_CALL_PHASE_TX_VOICE);
	dmr_call_ptt(false);
	run_ms(600);

	// The repeater idle: only its CACH is reported, as slot ticks. It stays up past the hold while the modem verifies,
	// so no wake-up goes out to take the time the verify needs
	slot_ok = false;
	sim.repeater = true;
	repeater_outbound_keepalive();
	begins = sim.tx_begins;
	dmr_call_ptt(true);
	run_ms(DMR_CALL_REPEATER_HOLD_MS + 300);
	CHECK(sim.tx_begins == begins && V()->phase != DMR_CALL_PHASE_TX_VOICE && V()->phase != DMR_CALL_PHASE_TX_WAKEUP);
	slot_ok = true;
	run_ms(100);
	CHECK(sim.tx_begins == begins + 1 && V()->phase == DMR_CALL_PHASE_TX_VOICE);
	dmr_call_ptt(false);
	run_ms(600);

	// Never verified with the outbound up: denied, nothing keyed on a guess
	slot_ok = false;
	begins = sim.tx_begins;
	dmr_call_ptt(true);
	for (uint32_t t = 0; t < DMR_CALL_SLOT_VERIFY_MS + 200; t += 100) {
		repeater_outbound_keepalive();
		run_ms(100);
	}
	CHECK(V()->phase == DMR_CALL_PHASE_TX_DENIED && V()->tx_error == DMR_TX_ERR_NO_REPEATER && sim.tx_begins == begins);
	dmr_call_ptt(false);
	run_ms(20);

	dmr_call_set_wake_listen(NULL);
	modem_under_test = &sim_modem;
}

// A board whose tx() leaves the receiver deaf (dmr_wake_listen), keyed on a repeater the modem has not verified yet
// (just found): the hold listens, so the modem hears the outbound, settles the slots and the repeater stays up. Deaf
// through the hold, the repeater counted as dropped and the key-up became a wake-up (0.7 s, the call's first bursts)
// The modem modeled here hears the outbound again 320 ms after the receiver is back and verifies at 380 ms
static bool deaf_listening;
static void on_deaf_listen(bool listen) { deaf_listening = listen; if (listen) listen_on++; else listen_off++; }

static void test_slot_verify_listens(void)
{
	dmr_call_config_t c = base_cfg();
	hal_dmr_modem_t m = sim_modem;

	c.rmo = true;
	m.slot_verified = sim_slot_verified;
	m.cach_ticks = true;
	modem_under_test = &m;
	dmr_call_set_wake_listen(on_deaf_listen);
	setup(&c);
	slot_ok = false;
	deaf_listening = false;
	listen_on = listen_off = 0;
	sim.repeater = true;
	run_ms(100);	// just found: up, not verified

	unsigned begins = sim.tx_begins, rx_ms = 0;
	bool woke = false;

	dmr_call_ptt(true);	// the radio task keys the board: deaf, except while listening
	for (uint32_t t = 0; t < DMR_CALL_SLOT_VERIFY_MS && V()->phase != DMR_CALL_PHASE_TX_VOICE; t += 10) {
		rx_ms = deaf_listening ? rx_ms + 10 : 0;	// deaf, the chip loses the outbound and starts over
		sim.repeater = rx_ms >= 320;
		slot_ok = rx_ms >= 380;
		run_ms(10);
		woke |= V()->phase == DMR_CALL_PHASE_TX_WAKEUP;
	}
	CHECK(!woke);
	CHECK(V()->phase == DMR_CALL_PHASE_TX_VOICE && sim.tx_begins == begins + 1);
	CHECK(listen_on == 1 && listen_off == 1 && !deaf_listening);	// back on the transmit set-up for the voice
	dmr_call_ptt(false);
	sim.repeater = true;
	run_ms(600);

	// PTT let go in the hold: the next key-up listens again, not on a stale "listening"
	slot_ok = false;
	listen_on = listen_off = 0;
	dmr_call_ptt(true);
	run_ms(100);
	CHECK(listen_on == 1 && deaf_listening);
	dmr_call_ptt(false);
	run_ms(20);
	deaf_listening = false;	// the radio task's tx_off with the phase
	dmr_call_ptt(true);
	run_ms(100);
	CHECK(listen_on == 2 && deaf_listening);
	dmr_call_ptt(false);
	run_ms(20);

	// The repeater gone at key-up: not heard within a wake-up's listen, it is woken, not held to the deny
	deaf_listening = false;
	sim.repeater = true;
	run_ms(100);
	sim.repeater = false;
	slot_ok = false;
	uint8_t woken = V()->wake_sent;

	dmr_call_ptt(true);
	run_ms(DMR_CALL_WAKEUP_LISTEN_MS + 100);
	CHECK(V()->phase == DMR_CALL_PHASE_TX_WAKEUP && V()->wake_sent != woken);
	dmr_call_ptt(false);
	run_ms(3000);

	dmr_call_set_wake_listen(NULL);
	modem_under_test = &sim_modem;
}

// The radio task tells the call layer before it keys (dmr_call_key_listening): the board keeps receiving from the
// key-up to the first burst, so the outbound is never lost and the modem needs no restart. Direct, the board keys
static unsigned restarts;
static void count_restart(void) { restarts++; }

// A key-up the radio task refused after dmr_call_key_listening (TX inhibit, low battery): the board is told to stop
// listening, else it waits to arm on a later key-up and the next tx() never keys
static void test_key_refused(void)
{
	dmr_call_config_t c = base_cfg();

	c.rmo = true;
	dmr_call_set_wake_listen(on_deaf_listen);
	setup(&c);
	run_ms(100);
	listen_on = listen_off = 0;
	dmr_call_key_listening();
	CHECK(listen_on == 1 && deaf_listening);
	dmr_call_key_refused();
	CHECK(listen_off == 1 && !deaf_listening);
	dmr_call_key_refused();	// told once
	CHECK(listen_off == 1);
	dmr_call_set_wake_listen(NULL);
}

static void test_key_listening(void)
{
	dmr_call_config_t c = base_cfg();
	hal_dmr_modem_t m = sim_modem;

	c.rmo = true;
	m.slot_verified = sim_slot_verified;
	m.rx_acquiring = sim_rx_acquiring;
	m.rx_restart = count_restart;
	m.tx_listen = NULL;	// deaf while keyed: nothing heard between our bursts
	m.tx_listen_split = NULL;
	m.cach_ticks = true;
	modem_under_test = &m;
	dmr_call_set_wake_listen(on_deaf_listen);
	setup(&c);
	slot_ok = false;
	deaf_listening = false;
	listen_on = listen_off = restarts = 0;
	sim.repeater = true;
	run_ms(100);

	unsigned begins = sim.tx_begins, rx_ms = 0;
	bool woke = false;

	dmr_call_key_listening();
	CHECK(listen_on == 1 && deaf_listening);	// before the board's tx()
	dmr_call_ptt(true);
	for (uint32_t t = 0; t < DMR_CALL_SLOT_VERIFY_MS && V()->phase != DMR_CALL_PHASE_TX_VOICE; t += 10) {
		rx_ms = deaf_listening ? rx_ms + 10 : 0;
		slot_ok = rx_ms >= 200;	// never deaf: the outbound stays heard
		run_ms(10);
		woke |= V()->phase == DMR_CALL_PHASE_TX_WAKEUP;
	}
	CHECK(!woke && restarts == 0);
	CHECK(V()->phase == DMR_CALL_PHASE_TX_VOICE && sim.tx_begins == begins + 1);
	CHECK(listen_on == 1 && listen_off == 1 && !deaf_listening);	// keyed at the first burst
	dmr_call_ptt(false);
	run_ms(600);

	// Verified already: keyed at once for the voice
	slot_ok = true;
	listen_on = listen_off = 0;
	dmr_call_key_listening();
	dmr_call_ptt(true);
	run_ms(20);
	CHECK(listen_on == 1 && listen_off == 1 && !deaf_listening);
	dmr_call_ptt(false);
	run_ms(600);

	// Keyed again as our over ends: deaf through that over, the radio last heard the repeater before it, but the
	// repeater is still echoing the over. The key-up listens for it rather than waking it
	slot_ok = true;
	dmr_call_key_listening();
	dmr_call_ptt(true);
	run_ms(100);
	sim.repeater = false;	// deaf from here: nothing heard through the over
	run_ms(1400);
	dmr_call_ptt(false);
	for (int i = 0; i < 100 && V()->phase != DMR_CALL_PHASE_IDLE; i++)
		run_ms(10);	// re-keyed as the over ends
	CHECK(V()->phase == DMR_CALL_PHASE_IDLE);
	begins = sim.tx_begins;
	rx_ms = 0;
	woke = false;
	slot_ok = false;
	listen_on = listen_off = 0;
	uint8_t woken = V()->wake_sent;

	dmr_call_key_listening();
	dmr_call_ptt(true);
	for (uint32_t t = 0; t < DMR_CALL_SLOT_VERIFY_MS && V()->phase != DMR_CALL_PHASE_TX_VOICE; t += 10) {
		rx_ms = deaf_listening ? rx_ms + 10 : 0;
		sim.repeater = rx_ms >= 320;
		slot_ok = rx_ms >= 380;
		run_ms(10);
		woke |= V()->phase == DMR_CALL_PHASE_TX_WAKEUP;
	}
	CHECK(!woke && V()->wake_sent == woken);
	CHECK(V()->phase == DMR_CALL_PHASE_TX_VOICE && sim.tx_begins == begins + 1);
	dmr_call_ptt(false);
	run_ms(600);

	// The same, but the repeater dropped as the over ended: woken after a wake-up's listen
	sim.repeater = false;
	slot_ok = true;
	dmr_call_key_listening();
	dmr_call_ptt(true);
	run_ms(1500);
	dmr_call_ptt(false);
	run_ms(400);
	slot_ok = false;
	woken = V()->wake_sent;
	dmr_call_key_listening();
	dmr_call_ptt(true);
	run_ms(DMR_CALL_OWN_ECHO_MS + DMR_CALL_WAKEUP_LISTEN_MS + 100);
	CHECK(V()->wake_sent != woken);
	dmr_call_ptt(false);
	run_ms(3000);
	sim.repeater = true;
	run_ms(200);

	// Receiving long before the key-up, the outbound gone as it keys (the repeater dropped, the modem lost its slot
	// numbering): woken once the repeater is no longer heard, not after a wake-up's listen (0.4 s more of the call)
	run_ms(1000);
	sim.repeater = false;
	slot_ok = false;
	woken = V()->wake_sent;
	dmr_call_key_listening();
	dmr_call_ptt(true);
	uint32_t waited = 0;
	while (waited < DMR_CALL_WAKEUP_LISTEN_MS + 200 && V()->wake_sent == woken) {
		run_ms(10);
		waited += 10;
	}
	CHECK(V()->wake_sent != woken && waited <= DMR_CALL_REPEATER_HOLD_MS + 50);
	dmr_call_ptt(false);
	run_ms(3000);
	sim.repeater = true;
	run_ms(200);

	// Receiving long before the key-up, the outbound back just before it and not yet decoded (rx_acquiring, a
	// rekey): listened for, not woken; heard within a wake-up's listen, the voice goes out with no wake-up
	run_ms(1000);
	sim.repeater = false;
	run_ms(DMR_CALL_REPEATER_HOLD_MS + 100);
	slot_ok = false;
	acquiring = true;
	woken = V()->wake_sent;
	dmr_call_key_listening();
	dmr_call_ptt(true);
	run_ms(DMR_CALL_WAKEUP_LISTEN_MS - 200);
	CHECK(V()->wake_sent == woken && V()->phase != DMR_CALL_PHASE_TX_VOICE);
	sim.repeater = true;
	acquiring = false;
	slot_ok = true;
	run_ms(200);
	CHECK(V()->wake_sent == woken && V()->phase == DMR_CALL_PHASE_TX_VOICE);
	dmr_call_ptt(false);
	run_ms(3000);

	// ... not heard by the end of the listen: woken
	run_ms(1000);
	sim.repeater = false;
	run_ms(DMR_CALL_REPEATER_HOLD_MS + 100);
	slot_ok = false;
	acquiring = true;
	woken = V()->wake_sent;
	dmr_call_key_listening();
	dmr_call_ptt(true);
	waited = 0;
	while (waited < DMR_CALL_SLOT_VERIFY_MS && V()->wake_sent == woken) {
		run_ms(10);
		waited += 10;
	}
	CHECK(V()->wake_sent != woken && waited >= DMR_CALL_WAKEUP_LISTEN_MS - 50 &&
	      waited <= DMR_CALL_WAKEUP_LISTEN_MS + 50);
	acquiring = false;
	dmr_call_ptt(false);
	run_ms(3000);
	sim.repeater = true;
	run_ms(200);

	// Direct: nothing to listen for, the board keys in tx()
	c.rmo = false;
	dmr_call_configure(&c);
	listen_on = listen_off = 0;
	deaf_listening = false;
	dmr_call_key_listening();
	CHECK(listen_on == 0 && !deaf_listening);
	run_ms(100);

	dmr_call_set_wake_listen(NULL);
	modem_under_test = &sim_modem;
}

// A burst list of two data bursts (dmr_call_data_tx)
static int dlist_left, dlist_err;	// dlist_err: the list's result
static unsigned dlist_done;
static bool dlist_next(dmr_tx_burst_t *out, void *ctx)
{
	(void)ctx;
	if (dlist_left <= 0)
		return false;
	dlist_left--;
	memset(out, 0, sizeof(*out));
	out->kind = DMR_BURST_RATE_12_DATA;
	out->sync_override = DMR_SYNC_NONE;
	out->len = 12;
	return true;
}
static void dlist_end(uint8_t err, void *ctx)
{
	(void)ctx;
	dlist_err = err;
	dlist_done++;
}
static bool dlist_send(void)
{
	dmr_data_source_t list = { .next = dlist_next, .done = dlist_end, .count = 2, .tag = "test" };
	dlist_left = 2;
	dlist_err = -1;
	return dmr_call_data_tx(&list);
}

// A burst list through a repeater that is up waits for the modem's slot numbering as voice does; PTT pressed and let
// go meanwhile doesn't drop it; never settled, it is dropped (its owner told, nothing keyed). A list that wakes the
// repeater is a transmission of its own, not the last call's tail (dmr.tx_released)
static void test_data_slot_verified(void)
{
	dmr_call_config_t c = base_cfg();
	hal_dmr_modem_t m = sim_modem;

	c.rmo = true;
	m.slot_verified = sim_slot_verified;
	modem_under_test = &m;
	setup(&c);

	slot_ok = false;
	repeater_outbound_keepalive();
	run_ms(20);
	unsigned begins = sim.tx_begins, done = dlist_done;
	CHECK(dlist_send());
	run_ms(200);
	CHECK(sim.tx_begins == begins && dlist_done == done && dmr_call_data_busy());
	CHECK(V()->phase == DMR_CALL_PHASE_TX_DATA);	// the list's wait, not a PTT access
	dmr_call_ptt(true);	// pressed and let go while the list waits: the list goes on
	run_ms(20);
	dmr_call_ptt(false);
	run_ms(20);
	CHECK(dmr_call_data_busy() && dlist_done == done);
	repeater_outbound_keepalive();
	slot_ok = true;
	run_ms(300);
	CHECK(sim.tx_begins == begins + 1 && sim.last_timing == DMR_TIMING_ALIGNED);
	CHECK(dlist_done == done + 1 && dlist_err == DMR_TX_OK && !dmr_call_data_busy());

	// never settled: dropped after DMR_CALL_SLOT_VERIFY_MS, nothing keyed
	slot_ok = false;
	begins = sim.tx_begins;
	CHECK(dlist_send());
	for (uint32_t t = 0; t < DMR_CALL_SLOT_VERIFY_MS + 200; t += 100) {
		repeater_outbound_keepalive();
		run_ms(100);
	}
	CHECK(sim.tx_begins == begins && dlist_done == done + 2 && dlist_err == DMR_TX_ERR_NO_REPEATER);
	CHECK(!dmr_call_data_busy() && V()->phase == DMR_CALL_PHASE_IDLE);

	// the repeater drops while the list waits for the slot: woken again, not refused at the slot's time-out
	repeater_outbound_keepalive();
	run_ms(20);
	unsigned keyed = sim.tx_begins;
	CHECK(dlist_send());
	run_ms(100);
	CHECK(dmr_call_data_busy() && sim.tx_begins == keyed);
	sim.repeater = false;
	run_ms(DMR_CALL_REPEATER_HOLD_MS + 200);
	CHECK(sim.tx_begins > keyed);	// the wake-up's CSBK
	sim.repeater = true;
	slot_ok = true;
	for (uint32_t t = 0; t < 3000 && dmr_call_data_busy(); t += 100)
		run_ms(100);
	CHECK(!dmr_call_data_busy() && dlist_done == done + 3 && dlist_err == DMR_TX_OK);

	// a voice call's release, then a list that wakes the repeater: not shown as the call's tail
	slot_ok = true;
	repeater_outbound_keepalive();
	dmr_call_ptt(true);
	run_ms(300);
	dmr_call_ptt(false);
	run_ms(600);
	CHECK(V()->tx_released);
	sim.repeater = false;
	run_ms(DMR_CALL_REPEATER_HOLD_MS + 500);
	CHECK(!V()->repeater_up && dlist_send());
	run_ms(10);
	CHECK(V()->phase == DMR_CALL_PHASE_TX_DATA && !V()->tx_released);
	run_ms(4000);

	modem_under_test = &sim_modem;
}

// A data list that wakes a sleeping repeater on a board keyed deaf (dmr_wake_listen), PTT pressed meanwhile: the list
// fails unanswered and the held PTT's over goes on with the board keyed from the list. Each wake-up burst of that
// over goes with the board told to key: left listening, the over showed TX and sent nothing
static void test_data_wake_ptt_keys(void)
{
	dmr_call_config_t c = base_cfg();

	c.rmo = true;
	dmr_call_set_wake_listen(on_deaf_listen);
	setup(&c);
	sim.repeater = false;
	run_ms(100);
	deaf_listening = false;
	dmr_call_key_listening();	// the radio task keys the board for the list (radio_sm data_send)
	dlist_done = 0;
	CHECK(dlist_send());
	run_ms(50);
	dmr_call_ptt(true);
	for (int i = 0; i < 2000 && dlist_done == 0; i++)
		run_ms(10);
	CHECK(dlist_err == DMR_TX_ERR_NO_REPEATER);

	uint8_t woken = V()->wake_sent;
	bool deaf_burst = false;

	for (int i = 0; i < 300 && V()->wake_sent == woken; i++) {
		run_ms(10);
		deaf_burst |= V()->wake_sent != woken && deaf_listening;
	}
	CHECK(V()->wake_sent != woken && !deaf_burst);
	dmr_call_ptt(false);
	run_ms(5000);
	dmr_call_set_wake_listen(NULL);
}

// The modem's driver reports a fault (hal_dmr_modem_t.health): a burst list is refused as PTT is, nothing keyed
static void test_data_modem_fault(void)
{
	dmr_call_config_t c = base_cfg();

	setup(&c);
	sim.fault = true;
	CHECK(!dlist_send() && !dmr_call_data_busy() && sim.tx_begins == 0);
	sim.fault = false;
	CHECK(dlist_send());
	run_ms(4000);
	CHECK(sim.tx_begins == 1 && dlist_err == DMR_TX_OK && !dmr_call_data_busy());
}

static void test_wake_listen(void)
{
	dmr_call_config_t c = base_cfg();

	c.rmo = true;
	dmr_call_set_wake_listen(on_wake_listen);

	// the repeater answers: receive for the answer, the transmit set-up back before the call
	setup(&c);
	listen_on = listen_off = 0;
	sim.wake_repeater_on_csbk = true;
	dmr_call_ptt(true);
	run_ms(400);
	CHECK(V()->phase == DMR_CALL_PHASE_TX_VOICE && listen_on == 1 && listen_off == 1);
	dmr_call_ptt(false);
	run_ms(600);

	// the repeater is up at the next key-up: no wake-up, nothing to switch
	listen_on = listen_off = 0;
	dmr_call_ptt(true);
	run_ms(100);
	CHECK(listen_on == 0 && listen_off == 0);
	dmr_call_ptt(false);
	run_ms(600);

	// no repeater: a listen after every try, transmit again only before the next try, and not after the last
	setup(&c);
	listen_on = listen_off = 0;
	dmr_call_ptt(true);
	run_ms(3000);
	CHECK(V()->phase == DMR_CALL_PHASE_TX_DENIED);
	CHECK(listen_on == DMR_CALL_WAKEUP_ATTEMPTS && listen_off == DMR_CALL_WAKEUP_ATTEMPTS - 1);
	dmr_call_ptt(false);
	run_ms(20);

	// the next call starts keyed, so its first listen is told again, before T_SyncWu starts the next try
	setup(&c);
	listen_on = listen_off = 0;
	dmr_call_ptt(true);
	run_ms(300);
	CHECK(listen_on == 1 && listen_off == 0);
	dmr_call_ptt(false);
	run_ms(3000);
	dmr_call_set_wake_listen(NULL);
}

// A board deaf while keyed (its RF chip stays on the transmit frequency for the whole call), as the boards with an
// SCT3258 are, switched by their key/listen rules (sct_key_listen.h). It keys as the radio task does, and the woken
// repeater's outbound reaches the stack only while the board receives
static struct {
	key_listen_t k;
	bool keyed;
	unsigned keys;
} deaf;

static void deaf_board_tx(void)
{
	deaf.keyed = !key_listen_tx(&deaf.k);
	if (deaf.keyed)
		deaf.keys++;
	else
		key_listen_arm(&deaf.k);
}

static void deaf_board_listen(bool listen)
{
	switch (key_listen_set(&deaf.k, deaf.keyed, listen)) {
	case KEY_LISTEN_RECEIVE:
		deaf.keyed = false;
		key_listen_arm(&deaf.k);
		break;
	case KEY_LISTEN_KEY:
		deaf.keyed = true;
		deaf.keys++;
		break;
	case KEY_LISTEN_NONE:
		break;
	}
}

// A key-up with the repeater asleep: it comes up with the first wake-up burst sent with the board keyed. Returns the
// phase the call ends up in
static uint8_t deaf_board_call(bool hook)
{
	dmr_call_config_t c = base_cfg();
	hal_dmr_modem_t m = sim_modem;
	bool up = false;

	c.rmo = true;
	m.tx_listen = NULL;	// nothing heard between our bursts
	m.tx_listen_split = NULL;
	modem_under_test = &m;
	memset(&deaf, 0, sizeof(deaf));
	dmr_call_set_wake_listen(hook ? deaf_board_listen : NULL);
	setup(&c);
	dmr_call_key_listening();
	deaf_board_tx();
	dmr_call_ptt(true);
	for (uint32_t t = 0; t < 3000 && V()->phase != DMR_CALL_PHASE_TX_VOICE && V()->phase != DMR_CALL_PHASE_TX_DENIED;
	     t++) {
		bool keyed = deaf.keyed;	// as the burst goes out: the board can be receiving once run_ms() returns
		unsigned sent = sim.air_count;

		run_ms(1);
		up |= keyed && sim.air_count != sent;
		sim.repeater = up && !deaf.keyed;
	}
	uint8_t phase = V()->phase;

	dmr_call_ptt(false);
	sim.repeater = false;
	run_ms(3000);
	dmr_call_set_wake_listen(NULL);
	modem_under_test = &sim_modem;
	return phase;
}

static void test_wake_deaf_board(void)
{
	// Left keyed after the burst, the board hears no answer though the repeater came up
	CHECK(deaf_board_call(false) == DMR_CALL_PHASE_TX_DENIED);
	// Receiving after it, the first wake-up is answered and the voice goes out keyed
	CHECK(deaf_board_call(true) == DMR_CALL_PHASE_TX_VOICE);
	CHECK(V()->wake_sent == 1 && deaf.keyed && deaf.keys == 2);
}

// The key/listen rules one by one
static void test_key_listen_rules(void)
{
	key_listen_t k = { 0 };

	// A plain key-up, and a listen told in the middle of it
	CHECK(!key_listen_tx(&k));
	CHECK(key_listen_set(&k, true, true) == KEY_LISTEN_RECEIVE);
	key_listen_arm(&k);
	CHECK(key_listen_set(&k, false, false) == KEY_LISTEN_KEY);
	key_listen_end(&k);

	// Listen first: tx() arms, a second listen changes nothing, the first burst keys
	CHECK(key_listen_set(&k, false, true) == KEY_LISTEN_NONE);
	CHECK(key_listen_tx(&k));
	key_listen_arm(&k);
	CHECK(key_listen_set(&k, false, true) == KEY_LISTEN_NONE && !k.first);
	CHECK(key_listen_set(&k, false, false) == KEY_LISTEN_KEY && !k.armed);

	// Refused before tx(): nothing keys, and the next tx() does
	key_listen_end(&k);
	CHECK(key_listen_set(&k, false, true) == KEY_LISTEN_NONE);
	CHECK(key_listen_set(&k, false, false) == KEY_LISTEN_NONE);
	CHECK(!key_listen_tx(&k));

	// Refused by tx() itself: told to stop listening afterwards, nothing keys
	CHECK(key_listen_set(&k, false, true) == KEY_LISTEN_NONE && key_listen_tx(&k));
	CHECK(key_listen_set(&k, false, false) == KEY_LISTEN_NONE);

	// The board refused the key: armed again, the next burst keys
	CHECK(key_listen_set(&k, false, true) == KEY_LISTEN_NONE && key_listen_tx(&k));
	key_listen_arm(&k);
	CHECK(key_listen_set(&k, false, false) == KEY_LISTEN_KEY);
	key_listen_arm(&k);
	CHECK(key_listen_set(&k, false, true) == KEY_LISTEN_NONE);
	CHECK(key_listen_set(&k, false, false) == KEY_LISTEN_KEY);

	// Released while armed: the next tx() is a plain one
	CHECK(key_listen_set(&k, false, true) == KEY_LISTEN_NONE && key_listen_tx(&k));
	key_listen_arm(&k);
	key_listen_end(&k);
	CHECK(!key_listen_tx(&k));
}

static void test_rmo_wakeup(void)
{
	dmr_call_config_t c = base_cfg();
	uint8_t csbk[12], lc[9];
	unsigned v;

	c.rmo = true;
	c.ts = 2;
	setup(&c);
	CHECK(sim.locked_ts == 2 && sim.cfg.repeater);
	sim.wake_repeater_on_csbk = true;
	dmr_call_ptt(true);
	run_ms(10);
	CHECK(V()->phase == DMR_CALL_PHASE_TX_WAKEUP && V()->state == DMR_CALL_STATE_TX);
	run_ms(400);
	dmr_csbk_bs_activation(OWN_ID, csbk);
	CHECK(sim.air_count >= 1 && sim.air[0].kind == DMR_BURST_CSBK && sim.air[0].host_crc &&
	      memcmp(sim.air[0].payload, csbk, 12) == 0);
	CHECK(V()->phase == DMR_CALL_PHASE_TX_VOICE && V()->repeater_up);
	CHECK(sim.last_timing == DMR_TIMING_ALIGNED && sim.last_ts == 2 && sim.last_access == DMR_ACCESS_IMPOLITE);
	run_ms(700);
	dmr_call_ptt(false);
	run_ms(600);
	mk_lc(lc, 0, TG_TALK, OWN_ID);
	check_tx_burst_sequence(1, lc, &v);
	CHECK(V()->phase == DMR_CALL_PHASE_IDLE);

	// A second PTT while the repeater is still up: no wake-up
	unsigned before = sim.air_count;
	dmr_call_ptt(true);
	run_ms(100);
	CHECK(sim.air[before].kind == DMR_BURST_VOICE_LC_HEADER);
	dmr_call_ptt(false);
	run_ms(600);
	CHECK(V()->phase == DMR_CALL_PHASE_IDLE && V()->tx_released);	// until the next transmission starts

	// The next press, once the repeater is down: the wake-up is a transmission of its own, not the last one's tail
	sim.repeater = false;
	run_ms(DMR_CALL_REPEATER_HOLD_MS + 500);
	CHECK(!V()->repeater_up);
	dmr_call_ptt(true);
	run_ms(10);
	CHECK(V()->phase == DMR_CALL_PHASE_TX_WAKEUP && !V()->tx_released);
	dmr_call_ptt(false);
	run_ms(3000);

	// A short press: the wake-up goes on after the release, and nothing else is sent once the repeater is up
	setup(&c);
	sim.wake_repeater_on_csbk = true;
	dmr_call_ptt(true);
	run_ms(10);
	dmr_call_ptt(false);
	run_ms(20);
	CHECK(V()->phase == DMR_CALL_PHASE_TX_WAKEUP);
	run_ms(600);
	CHECK(sim.air_count == 1 && sim.air[0].kind == DMR_BURST_CSBK);
	CHECK(V()->phase == DMR_CALL_PHASE_IDLE && V()->tx_error == DMR_TX_OK && V()->repeater_up);

	// A short press and no repeater: every try is sent, then given up without a denial left on show
	setup(&c);
	dmr_call_ptt(true);
	run_ms(10);
	dmr_call_ptt(false);
	run_ms(3000);
	unsigned tries = 0;
	for (unsigned i = 0; i < sim.air_count; i++)
		tries += sim.air[i].kind == DMR_BURST_CSBK;
	CHECK(tries == DMR_CALL_WAKEUP_ATTEMPTS && sim.air_count == tries);
	CHECK(V()->phase == DMR_CALL_PHASE_IDLE && V()->tx_error == DMR_TX_ERR_NO_REPEATER);

	// No repeater: T_SyncWu expires 360 ms after the wake-up goes out (TS 102 361-1 F.1)
	setup(&c);
	dmr_call_ptt(true);
	for (unsigned t = 0; t < 60 && sim.air_count == 0; t += 10)
		run_ms(10);
	CHECK(sim.air_count == 1 && sim.air[0].kind == DMR_BURST_CSBK && !sim.tx_active);
	run_ms(350);
	CHECK(sim.tx_begins == 1);
	run_ms(10);
	CHECK(sim.tx_begins == 2);
	run_ms(3000);
	unsigned csbks = 0;
	for (unsigned i = 0; i < sim.air_count; i++)
		csbks += sim.air[i].kind == DMR_BURST_CSBK;
	CHECK(csbks == DMR_CALL_WAKEUP_ATTEMPTS && sim.air_count == csbks);
	CHECK(V()->phase == DMR_CALL_PHASE_TX_DENIED && V()->tx_error == DMR_TX_ERR_NO_REPEATER);
	dmr_call_ptt(false);
	run_ms(20);
	CHECK(V()->phase == DMR_CALL_PHASE_IDLE);
}

// Bursts of one kind the sim modem put on the air
static unsigned air_of(uint8_t kind)
{
	unsigned n = 0;
	for (unsigned i = 0; i < sim.air_count; i++)
		n += sim.air[i].kind == kind;
	return n;
}

static unsigned csbks_on_air(void)
{
	return air_of(DMR_BURST_CSBK);
}

// Losing the outbound during talk permit does not give the same PTT press more wake-up attempts.
static void test_rmo_permit_wake_budget(void)
{
	dmr_call_config_t c = base_cfg();
	c.rmo = true;
	c.wakeup_attempts = 3;
	c.permit_hold_ms = DMR_CALL_PERMIT_MAX_MS;
	setup(&c);
	sim.wake_repeater_on_csbk = true;
	dmr_call_ptt(true);
	for (unsigned i = 0; i < c.wakeup_attempts; i++) {
		run_ms(150);
		CHECK(V()->phase == DMR_CALL_PHASE_TX_PERMIT && csbks_on_air() == i + 1);
		sim.repeater = false;
		run_ms(DMR_CALL_REPEATER_HOLD_MS);
	}
	run_ms(90); // A fourth wake would have reached the air by now.
	unsigned csbks = csbks_on_air(), headers = air_of(DMR_BURST_VOICE_LC_HEADER);
	if (csbks != c.wakeup_attempts)
		printf("wake budget: one held PTT, configured=%u CSBKs=%u voice headers=%u error=%u\n",
		       c.wakeup_attempts, csbks, headers, V()->tx_error);
	CHECK(csbks == c.wakeup_attempts && headers == 0);
	CHECK(V()->phase == DMR_CALL_PHASE_TX_DENIED && V()->tx_error == DMR_TX_ERR_NO_REPEATER);
	dmr_call_ptt(false);
	run_ms(20);
	CHECK(V()->phase == DMR_CALL_PHASE_IDLE);
}

static unsigned rpt_drops(void)
{
	dmr_call_stats_t st;

	dmr_call_get_stats(&st);
	return st.tx_rpt_drops;
}

// Through a repeater, a voice start that never gets a slot (the modem hears no timing at all, so its own wait never
// runs out): the stall cut wakes the repeater again instead of refusing
static void test_rmo_start_stalled(void)
{
	dmr_call_config_t c = base_cfg();
	c.rmo = true;
	c.ts = 2;

	setup(&c);
	sim.repeater = true;
	sim.wake_repeater_on_csbk = true;
	run_ms(180);
	CHECK(V()->repeater_up);
	sim.stalled = true;
	sim.repeater = false;
	dmr_call_ptt(true);
	run_ms(DMR_CALL_TX_STALL_MS + DMR_CALL_TX_ALIGN_GRACE_MS + 100);
	CHECK(V()->tx_error == DMR_TX_OK && V()->phase == DMR_CALL_PHASE_TX_WAKEUP && sim.tx_aborts == 1);
	sim.stalled = false;
	run_ms(800);
	CHECK(csbks_on_air() >= 1 && V()->phase == DMR_CALL_PHASE_TX_VOICE && V()->tx_error == DMR_TX_OK);
	CHECK(air_of(DMR_BURST_VOICE) > 0);
	dmr_call_ptt(false);
	run_ms(600);
	CHECK(V()->phase == DMR_CALL_PHASE_IDLE);

	// A modem that stays stalled: the wake-up goes nowhere either and the key-up is refused in the end, one re-wake
	setup(&c);
	sim.repeater = true;
	run_ms(180);
	sim.stalled = true;
	sim.repeater = false;
	dmr_call_ptt(true);
	run_ms(12000);
	CHECK(V()->tx_error != DMR_TX_OK && V()->phase == DMR_CALL_PHASE_TX_DENIED && sim.tx_aborts == 1);
	dmr_call_ptt(false);
	sim.stalled = false;
	run_ms(600);
}

// Where the modem gives the repeater's bursts, its slot numbers running on after the repeater dropped don't keep it
// up: a key-up 0.6 s later wakes it first (bench: voice sent to the dropped repeater, no slot, the start stalled)
static void test_rmo_up_from_bursts(void)
{
	dmr_call_config_t c = base_cfg();
	c.rmo = true;
	c.ts = 2;

	setup(&c);
	sim.listen_bursts = true;
	sim.repeater = true;
	sim.wake_repeater_on_csbk = true;
	run_ms(300);
	CHECK(V()->repeater_up);
	sim.repeater = false;
	sim.free_ticks = true;	// the modem's own timing
	run_ms(600);
	CHECK(!V()->repeater_up);
	sim.free_ticks = false;
	dmr_call_ptt(true);
	run_ms(10);
	CHECK(V()->phase == DMR_CALL_PHASE_TX_WAKEUP);
	run_ms(800);
	CHECK(csbks_on_air() == 1 && V()->phase == DMR_CALL_PHASE_TX_VOICE && V()->tx_error == DMR_TX_OK);
	dmr_call_ptt(false);
	run_ms(600);

}

// Slot numbers alone never bring a repeater up (issue 721): on a duplex channel with nothing on its output the
// HR_C6000 labeled slots from noise, the repeater counted as up 7 to 19 s after the channel was selected, and a
// key-up went out with no wake-up and was cut by the drop check
static void test_rmo_ticks_alone(void)
{
	dmr_call_config_t c = base_cfg();
	c.rmo = true;
	c.ts = 2;

	// Nothing on the output but the modem's slot numbers: never up, and a key-up wakes it, every try, then refused
	setup(&c);
	sim.repeater = true;
	sim.ticks_only = true;
	run_ms(30000);
	CHECK(!V()->repeater_up && dmr_call_ticks(NULL) > 900);
	dmr_call_ptt(true);
	run_ms(10);
	CHECK(V()->phase == DMR_CALL_PHASE_TX_WAKEUP);
	run_ms(3000);
	CHECK(csbks_on_air() == DMR_CALL_WAKEUP_ATTEMPTS && sim.air_count == csbks_on_air());
	CHECK(V()->phase == DMR_CALL_PHASE_TX_DENIED && V()->tx_error == DMR_TX_ERR_NO_REPEATER && !V()->repeater_up);
	dmr_call_ptt(false);
	run_ms(30);

	// The same after an over: the slot numbers the modem keeps from it don't make the repeater up either
	setup(&c);
	sim.repeater = true;
	sim.wake_repeater_on_csbk = true;
	dmr_call_ptt(true);
	run_ms(800);
	CHECK(csbks_on_air() == 1 && V()->phase == DMR_CALL_PHASE_TX_VOICE);
	dmr_call_ptt(false);
	run_ms(600);
	CHECK(V()->phase == DMR_CALL_PHASE_IDLE);
	sim.repeater = false;	// switched off: it answers no wake-up now
	sim.wake_repeater_on_csbk = false;
	sim.free_ticks = true;
	run_ms(10000);
	CHECK(!V()->repeater_up);
	unsigned before = csbks_on_air();
	dmr_call_ptt(true);
	run_ms(10);
	CHECK(V()->phase == DMR_CALL_PHASE_TX_WAKEUP);
	run_ms(3000);
	CHECK(csbks_on_air() == before + DMR_CALL_WAKEUP_ATTEMPTS && V()->tx_error == DMR_TX_ERR_NO_REPEATER);
	dmr_call_ptt(false);
	run_ms(30);

	// A neighbor's repeater on the frequency, another color code: its slot numbers are real but it isn't ours
	setup(&c);
	sim.repeater = true;
	sim.listen_other_cc = true;
	run_ms(3000);
	CHECK(!V()->repeater_up);
	dmr_call_ptt(true);
	run_ms(10);
	CHECK(V()->phase == DMR_CALL_PHASE_TX_WAKEUP);
	dmr_call_ptt(false);
	run_ms(3000);

	// Our repeater's bursts: up at once, and a key-up goes straight to voice, no wake-up
	setup(&c);
	sim.repeater = true;
	run_ms(60);
	CHECK(V()->repeater_up);
	dmr_call_ptt(true);
	run_ms(100);
	CHECK(csbks_on_air() == 0 && sim.air_count > 0 && sim.air[0].kind == DMR_BURST_VOICE_LC_HEADER);
	// Through the over nothing is heard between our bursts: the slot numbers hold it up, as before
	run_ms(3000);
	CHECK(V()->phase == DMR_CALL_PHASE_TX_VOICE && V()->repeater_up && csbks_on_air() == 0);
	dmr_call_ptt(false);
	run_ms(600);
	CHECK(V()->phase == DMR_CALL_PHASE_IDLE);

	// A quiet repeater: woken once, and its bursts answering admit the voice, no second wake-up
	setup(&c);
	sim.wake_repeater_on_csbk = true;
	dmr_call_ptt(true);
	run_ms(10);
	CHECK(V()->phase == DMR_CALL_PHASE_TX_WAKEUP);
	run_ms(1500);
	CHECK(csbks_on_air() == 1 && V()->phase == DMR_CALL_PHASE_TX_VOICE && V()->repeater_up);
	CHECK(air_of(DMR_BURST_VOICE) > 0);
	dmr_call_ptt(false);
	run_ms(600);
	CHECK(V()->phase == DMR_CALL_PHASE_IDLE);
}

// A wake-up goes on our own timing: on the timing the modem last had (a repeater that just dropped) the HR_C6000 sent
// nothing (bench: one CSBK of three lost, the key-up 0.6 s after the drop never on air). One whose transmission ends
// without going on air is tried again at once, not after DMR_CALL_TX_DONE_GUARD_MS
static void test_rmo_wake_lost(void)
{
	dmr_call_config_t c = base_cfg();
	dmr_call_stats_t st;
	c.rmo = true;
	c.ts = 2;

	setup(&c);
	sim.listen_bursts = true;	// the repeater's own bursts say it is up, not the slot numbers below
	sim.repeater = true;
	run_ms(180);
	sim.repeater = false;
	sim.free_ticks = true;	// the modem's slot numbers run on: there is timing to follow, but no repeater
	run_ms(400);
	sim.lose_own_csbk = true;
	sim.wake_repeater_on_csbk = true;
	dmr_call_ptt(true);
	run_ms(10);
	CHECK(V()->phase == DMR_CALL_PHASE_TX_WAKEUP && sim.last_timing == DMR_TIMING_OWN);
	run_ms(400);
	CHECK(sim.lost_tx == 0 && csbks_on_air() == 1 && V()->phase == DMR_CALL_PHASE_TX_VOICE);
	dmr_call_ptt(false);
	run_ms(600);
	sim.free_ticks = false;

	// A CSBK lost whatever its timing: the next goes at once, the wake-up's tries counted as before
	setup(&c);
	sim.repeater = true;
	run_ms(180);
	sim.repeater = false;
	run_ms(400);
	sim.wake_repeater_on_csbk = true;
	sim.lose_next = 1;
	dmr_call_get_stats(&st);
	unsigned l0 = st.tx_wake_lost;
	dmr_call_ptt(true);
	run_ms(400);
	dmr_call_get_stats(&st);
	CHECK(sim.lost_tx == 1 && csbks_on_air() == 1 && V()->phase == DMR_CALL_PHASE_TX_VOICE);
	CHECK(st.tx_wake_lost == l0 + 1 && V()->wake_sent == 2);
	dmr_call_ptt(false);
	run_ms(600);

	// Every one lost: refused after the tries, as when the repeater never answers
	setup(&c);
	sim.repeater = true;
	run_ms(180);
	sim.repeater = false;
	run_ms(400);
	sim.lose_next = 99;
	dmr_call_ptt(true);
	run_ms(2000);
	CHECK(V()->tx_error == DMR_TX_ERR_NO_REPEATER && sim.lost_tx == DMR_CALL_WAKEUP_ATTEMPTS);
	dmr_call_ptt(false);
	run_ms(600);
}

// Listening, a repeater that drops while our aligned start waits for its slot (its last bursts taken as up, or as the
// answer to our wake-up) is woken again DMR_CALL_TX_START_DROP_MS on, not at the modem's own timeout of 1.5 s, longer
// than a short key-up (bench: one CSBK, then nothing on air for the whole key-up). Not at DMR_CALL_TX_DROP_MS: a
// receiver that hears nothing for a while there, as the HR_C5000 at times does after our wake-up, is no drop
static void test_rmo_drop_before_first_burst(void)
{
	dmr_call_config_t c = base_cfg();
	dmr_call_stats_t st;
	c.rmo = true;
	c.ts = 2;

	setup(&c);
	sim.listen_bursts = true;
	sim.held_slot_numbers = true;
	sim.align_needs_repeater = true;
	sim.repeater = true;
	run_ms(180);
	dmr_call_get_stats(&st);
	unsigned d0 = st.tx_rpt_drops;
	sim.repeater = false;
	dmr_call_ptt(true);	// still up as far as the radio knows: the voice starts, aligned
	run_ms(10);
	CHECK(V()->phase == DMR_CALL_PHASE_TX_VOICE && sim.last_timing == DMR_TIMING_ALIGNED);
	sim.wake_repeater_on_csbk = true;
	run_ms(DMR_CALL_TX_DROP_MS + 100);
	CHECK(sim.tx_aborts == 0 && csbks_on_air() == 0);	// silent past DMR_CALL_TX_DROP_MS: not yet
	run_ms(DMR_CALL_TX_START_DROP_MS - DMR_CALL_TX_DROP_MS);
	dmr_call_get_stats(&st);
	CHECK(st.tx_rpt_drops == d0 + 1 && sim.tx_aborts == 1 && csbks_on_air() == 1 && sim.align_rejects == 0);
	run_ms(500);
	CHECK(V()->phase == DMR_CALL_PHASE_TX_VOICE && V()->tx_error == DMR_TX_OK && air_of(DMR_BURST_VOICE) > 0);
	dmr_call_ptt(false);
	run_ms(800);
	CHECK(V()->phase == DMR_CALL_PHASE_IDLE);

	// Heard again before DMR_CALL_TX_START_DROP_MS (the receiver deaf for a while, the repeater up): the voice starts
	// with no wake-up
	setup(&c);
	sim.listen_bursts = true;
	sim.held_slot_numbers = true;
	sim.align_needs_repeater = true;
	sim.repeater = true;
	run_ms(180);
	dmr_call_get_stats(&st);
	d0 = st.tx_rpt_drops;
	sim.repeater = false;
	dmr_call_ptt(true);
	run_ms(DMR_CALL_TX_START_DROP_MS - 150);
	sim.repeater = true;
	run_ms(500);
	dmr_call_get_stats(&st);
	CHECK(st.tx_rpt_drops == d0 && sim.tx_aborts == 0 && csbks_on_air() == 0 && air_of(DMR_BURST_VOICE) > 0);
	CHECK(V()->phase == DMR_CALL_PHASE_TX_VOICE && V()->tx_error == DMR_TX_OK);
	dmr_call_ptt(false);
	run_ms(800);

	// Not listening: left to the modem's timeout, as before
	setup(&c);
	sim.listen_bursts = true;
	sim.no_split_listen = true;
	sim.held_slot_numbers = true;
	sim.align_needs_repeater = true;
	sim.repeater = true;
	run_ms(180);
	sim.repeater = false;
	dmr_call_ptt(true);
	run_ms(DMR_CALL_TX_DROP_MS + 100);
	CHECK(sim.tx_aborts == 0 && csbks_on_air() == 0);
	dmr_call_ptt(false);
	run_ms(2500);
}

static unsigned data_left;

static bool data_next(dmr_tx_burst_t *out, void *ctx)
{
	(void)ctx;
	if (data_left == 0)
		return false;
	data_left--;
	memset(out, 0, sizeof(*out));
	out->kind = DMR_BURST_RATE_12_DATA;
	out->len = 12;
	return true;
}

// A modem whose ticks are CACHs (cach_ticks) on another system's busy outbound: its CACHs are real, its bursts carry
// another color code, so the repeater isn't ours, with or without digital monitor
static void test_cach_ticks_other_cc(void)
{
	for (unsigned mon = 0; mon < 2; mon++) {
		dmr_call_config_t c = base_cfg();
		hal_dmr_modem_t m = sim_modem;

		c.rmo = true;
		c.listen.hear_all = c.listen.any_cc = c.listen.both_ts = mon != 0;
		m.slot_verified = sim_slot_verified;
		m.cach_ticks = true;
		modem_under_test = &m;
		setup(&c);
		slot_ok = true;
		sim.repeater = true;
		sim.listen_other_cc = true;
		run_ms(3000);
		if (V()->repeater_up)
			printf("cach ticks, other cc, monitor %u: up\n", mon);
		CHECK(!V()->repeater_up);
		sim.listen_other_cc = false;	// our own repeater's bursts: up
		run_ms(200);
		CHECK(V()->repeater_up);
		sim.repeater = false;
		slot_ok = false;
	}
	modem_under_test = &sim_modem;
}

// Digital monitor hears any color code, but only our repeater can admit voice or data
static void test_rmo_monitor_wakeup(void)
{
	dmr_call_config_t c = base_cfg();
	dmr_data_source_t d = { .next = data_next, .count = 1 };
	c.rmo = true;
	c.listen.hear_all = c.listen.any_cc = c.listen.both_ts = true;

	for (unsigned data = 0; data < 2; data++) {
		setup(&c);
		sim.repeater = true;
		sim.listen_other_cc = true;
		run_ms(180);
		bool up = V()->repeater_up;
		if (data) {
			data_left = 1;
			CHECK(dmr_call_data_tx(&d));
		} else {
			dmr_call_ptt(true);
		}
		run_ms(300);
		unsigned csbks = csbks_on_air();
		unsigned payload = air_of(data ? DMR_BURST_RATE_12_DATA : DMR_BURST_VOICE_LC_HEADER);
		if (up || csbks != 1 || payload != 0)
			printf("wake monitor %s: only CC2, TX CC1, up=%u CSBKs=%u %s=%u\n",
			       data ? "data" : "voice", (unsigned)up, csbks, data ? "data bursts" : "voice headers", payload);
		CHECK(!up && csbks == 1 && payload == 0);

		sim.listen_other_cc = false;
		run_ms(500);
		CHECK(V()->repeater_up && csbks_on_air() == 1);
		if (data) {
			CHECK(air_of(DMR_BURST_RATE_12_DATA) == 1 && !dmr_call_data_busy());
		} else {
			CHECK(air_of(DMR_BURST_VOICE_LC_HEADER) == 3 && V()->phase == DMR_CALL_PHASE_TX_VOICE);
			dmr_call_ptt(false);
			run_ms(600);
		}
	}
}

// A data list after a voice over that listened: no repeater burst comes between its bursts (the modem doesn't listen),
// so the slot numbers keep the repeater up, as before the over (else, past DMR_CALL_REPEATER_HOLD_MS, a PTT press
// after the list woke a repeater that was up)
static void test_rmo_data_after_listened_over(void)
{
	dmr_call_config_t c = base_cfg();
	dmr_data_source_t d = { .next = data_next, .count = 12 };
	c.rmo = true;
	c.ts = 2;

	setup(&c);
	sim.held_slot_numbers = true;
	sim.listen_bursts = true;
	sim.repeater = true;
	run_ms(180);
	dmr_call_ptt(true);
	run_ms(400);
	CHECK(sim.tx_listens == 1 && V()->phase == DMR_CALL_PHASE_TX_VOICE);
	dmr_call_ptt(false);
	run_ms(600);
	CHECK(V()->phase == DMR_CALL_PHASE_IDLE && V()->repeater_up);
	data_left = 12;
	CHECK(dmr_call_data_tx(&d));
	run_ms(DMR_CALL_REPEATER_HOLD_MS + 300);
	CHECK(dmr_call_data_busy() && V()->repeater_up);
	run_ms(1000);
	CHECK(!dmr_call_data_busy());
}

// Listening between our bursts through a repeater (tx_listen): a repeater that drops under our over (its hang ended
// as we keyed, issue 538) is woken again and the voice starts over
static void test_rmo_drop_under_over(void)
{
	dmr_call_config_t c = base_cfg();
	c.rmo = true;
	c.ts = 2;
	unsigned d0;

	dmr_call_set_tx_listen(true);

	// Up the whole over: its bursts heard between ours, nothing done
	setup(&c);
	sim.held_slot_numbers = true;
	sim.listen_bursts = true;
	sim.repeater = true;
	run_ms(180);
	d0 = rpt_drops();
	dmr_call_ptt(true);
	run_ms(1500);
	CHECK(sim.tx_listens == 1 && V()->phase == DMR_CALL_PHASE_TX_VOICE && V()->tx_error == DMR_TX_OK);
	CHECK(rpt_drops() == d0 && csbks_on_air() == 0 && sim.tx_aborts == 0 && air_of(DMR_BURST_VOICE) > 10);
	dmr_call_ptt(false);
	run_ms(600);
	CHECK(V()->phase == DMR_CALL_PHASE_IDLE);

	// It drops 300 ms into the over: ended within DMR_CALL_TX_DROP_MS and a few slots, woken, the voice again
	setup(&c);
	sim.held_slot_numbers = true;
	sim.listen_bursts = true;
	sim.repeater = true;
	sim.wake_repeater_on_csbk = true;
	run_ms(180);
	d0 = rpt_drops();
	dmr_call_ptt(true);
	run_ms(300);
	CHECK(V()->phase == DMR_CALL_PHASE_TX_VOICE && air_of(DMR_BURST_VOICE) > 0);
	sim.repeater = false;
	run_ms(200);
	CHECK(rpt_drops() == d0 && sim.tx_aborts == 0);	// not yet: 240 ms
	run_ms(500);
	CHECK(rpt_drops() == d0 + 1 && sim.tx_aborts == 0 && sim.tx_ends >= 1);	// ended, not aborted
	run_ms(400);
	unsigned v = air_of(DMR_BURST_VOICE);
	CHECK(csbks_on_air() == 1 && sim.repeater);
	run_ms(600);
	CHECK(V()->phase == DMR_CALL_PHASE_TX_VOICE && V()->tx_error == DMR_TX_OK && air_of(DMR_BURST_VOICE) > v);
	CHECK(rpt_drops() == d0 + 1);

	// It drops again on the same PTT: end the over, report the loss, and don't wake it again
	sim.repeater = false;
	run_ms(900);
	CHECK(V()->phase == DMR_CALL_PHASE_TX_DENIED && V()->tx_error == DMR_TX_ERR_NO_REPEATER);
	CHECK(rpt_drops() == d0 + 2 && csbks_on_air() == 1 && !sim.tx_active);
	CHECK(air_of(DMR_BURST_TERMINATOR_LC) == 2 && sim.tx_aborts == 0);
	for (unsigned i = 0; i < sim.air_count; i++)
		if (sim.air[i].kind == DMR_BURST_TERMINATOR_LC)
			CHECK(i > 0 && sim.air[i - 1].kind == DMR_BURST_VOICE && sim.air[i - 1].voice_index == 5);
	dmr_call_ptt(false);
	run_ms(600);
	CHECK(V()->phase == DMR_CALL_PHASE_IDLE && src.ends == 2);	// the dropped over's source ended too

	// A neighbor's repeater on another color code heard between our bursts (a modem that doesn't filter the CC) is
	// not ours: the drop of ours is still seen
	setup(&c);
	sim.held_slot_numbers = true;
	sim.listen_bursts = true;
	sim.repeater = true;
	run_ms(180);
	d0 = rpt_drops();
	dmr_call_ptt(true);
	run_ms(300);
	CHECK(V()->phase == DMR_CALL_PHASE_TX_VOICE && air_of(DMR_BURST_VOICE) > 0);
	sim.listen_other_cc = true;	// ours down, the neighbor's on
	run_ms(DMR_CALL_TX_DROP_MS + 470);
	CHECK(rpt_drops() == d0 + 1 && sim.tx_ends >= 1);
	dmr_call_ptt(false);
	run_ms(4000);

	// The repeater still sends our aborted over (its echo, our ID) as it is woken: not a call that makes the channel
	// busy, so the voice starts again (bench: refused as busy)
	c.access = DMR_ACCESS_POLITE_CC;
	c.access_wait_ms = 0;
	setup(&c);
	sim.held_slot_numbers = true;
	sim.listen_bursts = true;
	sim.repeater = true;
	run_ms(180);
	d0 = rpt_drops();
	dmr_call_ptt(true);
	run_ms(300);
	sim.repeater = false;
	for (int i = 0; i < 40 && rpt_drops() == d0; i++)
		run_ms(10);
	CHECK(rpt_drops() == d0 + 1);
	{
		uint8_t own[9];
		unsigned fr = 0;

		mk_lc(own, 0, TG_TALK, OWN_ID);
		run_ms(60);	// the wake-up's CSBK out
		sim.repeater = true;	// up, sending our over's echo before its own idle bursts are heard
		sim.listen_bursts = false;
		rx_header(own, 1, 2, DMR_SYNC_BS, false);
		run_ms(60);
		for (int i = 0; i < 12; i++) {
			rx_voice((uint8_t)(i % 6), 1, 2, DMR_SYNC_BS, &fr, i % 6 == 5 ? own : NULL, false);
			run_ms(60);
		}
	}
	sim.listen_bursts = true;
	unsigned ve = air_of(DMR_BURST_VOICE);
	run_ms(800);
	CHECK(V()->phase == DMR_CALL_PHASE_TX_VOICE && V()->tx_error == DMR_TX_OK && air_of(DMR_BURST_VOICE) > ve);
	dmr_call_ptt(false);
	run_ms(1000);
	c = base_cfg();
	c.rmo = true;
	c.ts = 2;

	// The same, the replay coming after the first wake-up went unanswered, past DMR_CALL_OWN_ECHO_MS: still our own
	// echo while the key-up lasts, not a parrot's playback (bench: refused as busy, the replay 0.8 s after the drop)
	setup(&c);
	sim.held_slot_numbers = true;
	sim.listen_bursts = true;
	sim.repeater = true;
	run_ms(180);
	d0 = rpt_drops();
	dmr_call_ptt(true);
	run_ms(300);
	sim.repeater = false;
	for (int i = 0; i < 40 && rpt_drops() == d0; i++)
		run_ms(10);
	run_ms(DMR_CALL_OWN_ECHO_MS + 100);
	{
		uint8_t own[9];
		unsigned fr = 0;

		mk_lc(own, 0, TG_TALK, OWN_ID);
		sim.repeater = true;
		sim.listen_bursts = false;
		rx_header(own, 1, 2, DMR_SYNC_BS, false);
		run_ms(60);
		for (int i = 0; i < 12; i++) {
			rx_voice((uint8_t)(i % 6), 1, 2, DMR_SYNC_BS, &fr, i % 6 == 5 ? own : NULL, false);
			run_ms(60);
		}
	}
	sim.listen_bursts = true;
	ve = air_of(DMR_BURST_VOICE);
	run_ms(800);
	CHECK(V()->phase == DMR_CALL_PHASE_TX_VOICE && V()->tx_error == DMR_TX_OK && air_of(DMR_BURST_VOICE) > ve);
	CHECK(sink_log.begins == 0);	// not played
	dmr_call_ptt(false);
	run_ms(1000);
	c = base_cfg();
	c.rmo = true;
	c.ts = 2;

	// It drops and doesn't answer the wake-up: the key-up ends as any unanswered wake-up does, no second try
	setup(&c);
	sim.held_slot_numbers = true;
	sim.listen_bursts = true;
	sim.repeater = true;
	run_ms(180);
	d0 = rpt_drops();
	dmr_call_ptt(true);
	run_ms(120);
	sim.repeater = false;
	run_ms(4000);
	CHECK(rpt_drops() == d0 + 1 && V()->tx_error != DMR_TX_OK && V()->phase != DMR_CALL_PHASE_TX_VOICE);
	dmr_call_ptt(false);
	run_ms(600);

	// It drops, and the modem's slot numbers run on from its own timing: they don't answer the wake-up, only the
	// repeater's bursts do. Not answered: no voice to a repeater that is down
	setup(&c);
	sim.held_slot_numbers = true;
	sim.listen_bursts = true;
	sim.repeater = true;
	run_ms(180);
	d0 = rpt_drops();
	dmr_call_ptt(true);
	run_ms(300);
	sim.repeater = false;
	sim.free_ticks = true;
	run_ms(800);
	CHECK(rpt_drops() == d0 + 1);
	unsigned v0 = air_of(DMR_BURST_VOICE);
	run_ms(4000);
	CHECK(csbks_on_air() == 3);	// every wake-up try, none answered
	CHECK(air_of(DMR_BURST_VOICE) == v0 && V()->tx_error == DMR_TX_ERR_NO_REPEATER);
	dmr_call_ptt(false);
	run_ms(600);
	sim.free_ticks = false;

	// Not listening: the drop goes unseen, as before
	dmr_call_set_tx_listen(false);
	setup(&c);
	sim.held_slot_numbers = true;
	sim.listen_bursts = true;
	sim.repeater = true;
	run_ms(180);
	d0 = rpt_drops();
	dmr_call_ptt(true);
	run_ms(120);
	sim.repeater = false;
	run_ms(1000);
	CHECK(sim.tx_listens == 0 && rpt_drops() == d0 && sim.tx_aborts == 0 && V()->phase == DMR_CALL_PHASE_TX_VOICE);
	dmr_call_ptt(false);
	run_ms(600);
	dmr_call_set_tx_listen(DMR_CALL_TX_LISTEN);

	// A radio whose RF can't receive between bursts on a split channel (tx_listen_split refused): the same
	setup(&c);
	sim.held_slot_numbers = true;
	sim.listen_bursts = true;
	sim.no_split_listen = true;
	sim.repeater = true;
	run_ms(180);
	d0 = rpt_drops();
	dmr_call_ptt(true);
	run_ms(120);
	sim.repeater = false;
	run_ms(1000);
	CHECK(sim.tx_listens == 0 && rpt_drops() == d0 && sim.tx_aborts == 0 && V()->phase == DMR_CALL_PHASE_TX_VOICE);
	dmr_call_ptt(false);
	run_ms(600);
}

// A modem that hears the repeater in only some of the slots between our bursts (tx_listen_gaps): it still listens, so
// the repeater's RC stops the over, but silence there isn't the repeater's drop. Counted as one, the over through an
// up repeater ended 0.5 s in and was keyed again
static void test_rmo_listen_gaps(void)
{
	dmr_call_config_t c = base_cfg();
	c.rmo = true;
	c.ts = 2;
	unsigned d0;

	dmr_call_set_tx_listen(true);
	modem_under_test = &sim_modem_gaps;
	setup(&c);
	sim.held_slot_numbers = true;
	sim.listen_bursts = true;
	sim.listen_deaf = true;	// none of its bursts heard while we send
	sim.repeater = true;
	run_ms(180);
	d0 = rpt_drops();
	dmr_call_ptt(true);
	run_ms(1500);
	CHECK(sim.tx_listens == 1 && V()->phase == DMR_CALL_PHASE_TX_VOICE && V()->tx_error == DMR_TX_OK);
	CHECK(rpt_drops() == d0 && sim.tx_aborts == 0 && sim.tx_ends == 0 && csbks_on_air() == 0);
	sim_rc(dmrFecRcInfo(DMR_RC_CEASE), 0);
	run_ms(100);
	sim_rc(dmrFecRcInfo(DMR_RC_CEASE), 0);
	run_ms(600);
	CHECK(V()->phase == DMR_CALL_PHASE_TX_DENIED && V()->tx_error == DMR_TX_ERR_CEASED);
	dmr_call_ptt(false);
	run_ms(600);
	CHECK(V()->phase == DMR_CALL_PHASE_IDLE);
	modem_under_test = &sim_modem;
	dmr_call_set_tx_listen(DMR_CALL_TX_LISTEN);
}

// The modems a repeater channel is keyed on, by what they hear of the repeater during an over
enum { HEARS_ALL, HEARS_GAPS, HEARS_NONE, DEAF_BOARD, MODEM_KINDS };
static hal_dmr_modem_t kind_modem;

static void setup_kind(unsigned kind, const dmr_call_config_t *c)
{
	kind_modem = kind == HEARS_GAPS ? sim_modem_gaps : sim_modem;
	if (kind == DEAF_BOARD) {	// deaf while keyed, its ticks CACHs (the SCT)
		kind_modem.slot_verified = sim_slot_verified;
		kind_modem.cach_ticks = true;
		kind_modem.tx_listen = NULL;
		kind_modem.tx_listen_split = NULL;
		dmr_call_set_wake_listen(on_deaf_listen);
	}
	modem_under_test = &kind_modem;
	setup(c);
	slot_ok = true;
	deaf_listening = false;
	sim.held_slot_numbers = kind != DEAF_BOARD;
	sim.listen_bursts = true;
	sim.listen_deaf = kind == HEARS_GAPS;
	sim.no_split_listen = kind == HEARS_NONE;
	sim.lock_drops = true;
}

static void end_kind(void)
{
	dmr_call_ptt(false);
	run_ms(3000);
	dmr_call_set_wake_listen(NULL);
	slot_ok = false;
	deaf_listening = false;
	modem_under_test = &sim_modem;
}

// Voice sent before the first wake-up: to a repeater that has dropped, it is lost
static unsigned voice_before_wake(void)
{
	unsigned n = 0;

	for (unsigned i = 0; i < sim.air_count && sim.air[i].kind != DMR_BURST_CSBK; i++)
		n += sim.air[i].kind == DMR_BURST_VOICE || sim.air[i].kind == DMR_BURST_VOICE_LC_HEADER;
	return n;
}

// Keyed just after the repeater dropped, while it still counts as up (DMR_CALL_REPEATER_HOLD_MS): the key-up listens,
// hears nothing and wakes the repeater. Most radios hear nothing of it during the over, so voice sent then was lost
static void test_rmo_just_dropped(void)
{
	for (unsigned kind = 0; kind < MODEM_KINDS; kind++) {
		for (uint8_t ts = 1; ts <= 2; ts++) {
			for (unsigned late = DMR_CALL_REPEATER_FRESH_MS; late < DMR_CALL_REPEATER_HOLD_MS; late += 20) {
				dmr_call_config_t c = base_cfg();
				unsigned waited = 0;

				c.rmo = true;
				c.ts = ts;
				setup_kind(kind, &c);
				sim.repeater = true;
				run_ms(1200);
				sim.repeater = false;
				sim.wake_repeater_on_csbk = true;
				run_ms(late);
				CHECK(V()->repeater_up || late > DMR_CALL_REPEATER_HOLD_MS - 60);
				if (kind == DEAF_BOARD)
					dmr_call_key_listening();
				dmr_call_ptt(true);
				while (waited < 600 && sim.tx_begins == 0) {
					CHECK(kind != DEAF_BOARD || deaf_listening);
					run_ms(10);
					waited += 10;
				}
				run_ms(1200);
				if (voice_before_wake() != 0 || waited > 230)
					printf("just dropped: modem %u, TS%u, keyed %u ms after: %u voice bursts lost, %u ms\n",
					       kind, ts, late, voice_before_wake(), waited);
				CHECK(voice_before_wake() == 0 && waited <= 230);
				CHECK(csbks_on_air() == 1 && V()->phase == DMR_CALL_PHASE_TX_VOICE && V()->tx_error == DMR_TX_OK);
				CHECK(air_of(DMR_BURST_VOICE) > 0 && sim.last_ts == (int8_t)ts);
				end_kind();
			}
		}
	}
}

// The repeater on, a call's hang time included: keyed at the first poll wherever the key-up falls between its bursts,
// with only our slot's reported (one each 60 ms). A fade shorter than the hold: the key-up goes with the next burst
static void test_rmo_up_keys_at_once(void)
{
	for (unsigned kind = 0; kind < MODEM_KINDS; kind++) {
		for (uint8_t ts = 1; ts <= 2; ts++) {
			dmr_call_config_t c = base_cfg();

			c.rmo = true;
			c.ts = ts;
			for (unsigned at = 0; at < 60; at += 10) {
				setup_kind(kind, &c);
				sim.repeater = true;
				run_ms(1200 + at);
				dmr_call_ptt(true);
				run_ms(10);
				CHECK(sim.tx_begins == 1 && sim.last_timing == DMR_TIMING_ALIGNED);
				run_ms(300);
				CHECK(csbks_on_air() == 0 && V()->phase == DMR_CALL_PHASE_TX_VOICE);
				end_kind();
			}
			setup_kind(kind, &c);
			sim.repeater = true;
			run_ms(1200);
			sim.repeater = false;
			run_ms(150);
			dmr_call_ptt(true);
			run_ms(50);
			CHECK(sim.tx_begins == 0 && V()->phase == DMR_CALL_PHASE_TX_ACCESS);
			sim.repeater = true;
			run_ms(70);
			CHECK(sim.tx_begins == 1 && csbks_on_air() == 0 && V()->phase == DMR_CALL_PHASE_TX_VOICE);
			end_kind();
		}
	}
}

// The cases around the listen before a key-up (DMR_CALL_REPEATER_FRESH_MS)
static void test_rmo_quiet_edges(void)
{
	dmr_data_source_t d = { .next = data_next, .count = 1 };
	dmr_call_config_t c = base_cfg();

	c.rmo = true;
	c.ts = 2;

	// Keyed again right after our own over with no repeater burst heard since tx_end_ms: the receiver isn't back on
	// the outbound yet and the repeater is in its hang time, so no listen and no wake-up
	for (unsigned gap = 20; gap <= 200; gap += 60) {
		setup_kind(HEARS_NONE, &c);
		sim.repeater = true;
		run_ms(1200);
		dmr_call_ptt(true);
		run_ms(1000);
		dmr_call_ptt(false);
		for (int i = 0; i < 100 && V()->phase != DMR_CALL_PHASE_IDLE; i++)
			run_ms(10);
		CHECK(V()->phase == DMR_CALL_PHASE_IDLE);
		sim.ticks_only = true;	// the receiver just back hears no burst yet
		run_ms(gap);
		unsigned begins = sim.tx_begins;
		dmr_call_ptt(true);
		run_ms(10);
		CHECK(sim.tx_begins == begins + 1 && sim.last_timing == DMR_TIMING_ALIGNED && csbks_on_air() == 0);
		end_kind();
	}

	// Repeater heard and verified after our previous TX, then drops, and PTT is pressed 120 ms after the drop
	// (still < DMR_CALL_WAKEUP_LISTEN_MS after tx_end_ms): must wait in outbound_quiet and wake the repeater
	setup_kind(DEAF_BOARD, &c);
	sim.repeater = true;
	run_ms(1200);
	dmr_call_key_listening();
	dmr_call_ptt(true);
	run_ms(1000);
	dmr_call_ptt(false);
	for (int i = 0; i < 100 && V()->phase != DMR_CALL_PHASE_IDLE; i++)
		run_ms(10);
	CHECK(V()->phase == DMR_CALL_PHASE_IDLE);
	run_ms(100);	// repeater heard and verified after tx_end_ms
	sim.repeater = false;
	sim.wake_repeater_on_csbk = true;
	run_ms(120);
	sim.air_count = 0;
	unsigned begins = sim.tx_begins;

	dmr_call_key_listening();
	dmr_call_ptt(true);
	run_ms(50);
	CHECK(sim.tx_begins == begins && V()->phase == DMR_CALL_PHASE_TX_ACCESS);
	run_ms(1000);
	CHECK(voice_before_wake() == 0 && csbks_on_air() == 1 && V()->phase == DMR_CALL_PHASE_TX_VOICE);
	end_kind();

	// Within DMR_CALL_OWN_ECHO_MS (450 ms after our previous TX), slot_verified is true, and repeater_up has
	// expired (> 300 ms silent): tx_access must wake the repeater instead of keying blind
	setup_kind(DEAF_BOARD, &c);
	sim.repeater = true;
	run_ms(1200);
	dmr_call_key_listening();
	dmr_call_ptt(true);
	run_ms(1000);
	dmr_call_ptt(false);
	for (int i = 0; i < 100 && V()->phase != DMR_CALL_PHASE_IDLE; i++)
		run_ms(10);
	CHECK(V()->phase == DMR_CALL_PHASE_IDLE);
	sim.repeater = false;
	sim.wake_repeater_on_csbk = true;
	run_ms(450);
	CHECK(!V()->repeater_up);
	sim.air_count = 0;
	dmr_call_key_listening();
	dmr_call_ptt(true);
	run_ms(1000);
	CHECK(voice_before_wake() == 0 && csbks_on_air() == 1 && V()->phase == DMR_CALL_PHASE_TX_VOICE);
	end_kind();

	// With slot_waiting set, slot_verified becomes true after repeater_up has expired (> 300 ms silent):
	// tx_access must wake the repeater instead of coasting on slot_waiting
	setup_kind(DEAF_BOARD, &c);
	sim.repeater = true;
	run_ms(1200);
	sim.repeater = false;
	sim.wake_repeater_on_csbk = true;
	slot_ok = false;
	run_ms(60);
	dmr_call_ptt(true);
	run_ms(260);
	CHECK(!V()->repeater_up && V()->phase == DMR_CALL_PHASE_TX_ACCESS);
	slot_ok = true;
	run_ms(1000);
	CHECK(voice_before_wake() == 0 && csbks_on_air() == 1 && V()->phase == DMR_CALL_PHASE_TX_VOICE);
	end_kind();

	// It drops as the talk permit plays before the key-up: no voice at the hold's end, a wake-up
	c.permit_hold_ms = 40;
	c.permit_busy = permit_busy;
	setup_kind(HEARS_GAPS, &c);
	sim.repeater = true;
	run_ms(1200);
	sim.repeater = false;
	sim.wake_repeater_on_csbk = true;
	permit_busy_flag = true;
	dmr_call_ptt(true);
	run_ms(150);
	CHECK(V()->phase == DMR_CALL_PHASE_TX_PERMIT);
	permit_busy_flag = false;
	run_ms(1000);
	CHECK(voice_before_wake() == 0 && csbks_on_air() == 1 && V()->phase == DMR_CALL_PHASE_TX_VOICE);
	end_kind();
	c.permit_hold_ms = 0;
	c.permit_busy = NULL;

	// A data list waits the same way
	setup_kind(HEARS_GAPS, &c);
	sim.repeater = true;
	run_ms(1200);
	sim.repeater = false;
	sim.wake_repeater_on_csbk = true;
	run_ms(150);
	data_left = 1;
	CHECK(dmr_call_data_tx(&d));
	run_ms(100);
	CHECK(sim.tx_begins == 0 && V()->phase == DMR_CALL_PHASE_TX_DATA);
	run_ms(1000);
	CHECK(sim.air_count == 2 && sim.air[0].kind == DMR_BURST_CSBK && sim.air[1].kind == DMR_BURST_RATE_12_DATA);
	CHECK(!dmr_call_data_busy());
	end_kind();

	// PTT let go in the listen: a short press still wakes the repeater, and sends nothing more
	for (unsigned up = 0; up < 2; up++) {
		setup_kind(DEAF_BOARD, &c);
		sim.repeater = true;
		run_ms(1200);
		sim.repeater = false;
		sim.wake_repeater_on_csbk = true;
		run_ms(150);
		uint8_t admits = V()->wake_admits;
		dmr_call_ptt(true);	// not told before: it is switched to receive for the listen
		run_ms(50);
		CHECK(deaf_listening && V()->phase == DMR_CALL_PHASE_TX_ACCESS);
		dmr_call_ptt(false);
		run_ms(20);
		CHECK(V()->phase == DMR_CALL_PHASE_TX_ACCESS);
		sim.repeater = up != 0;	// ... or it was a fade: heard again, no wake-up
		run_ms(1000);
		CHECK(csbks_on_air() == (up ? 0u : 1u) && sim.air_count == csbks_on_air());
		CHECK(V()->phase == DMR_CALL_PHASE_IDLE && V()->tx_error == DMR_TX_OK);
		CHECK(V()->wake_admits == (uint8_t)(admits + 1));
		end_kind();
	}

	// Let go and pressed again in the listen: the call goes on
	setup_kind(HEARS_GAPS, &c);
	sim.repeater = true;
	run_ms(1200);
	sim.repeater = false;
	sim.wake_repeater_on_csbk = true;
	run_ms(100);
	dmr_call_ptt(true);
	run_ms(30);
	dmr_call_ptt(false);
	run_ms(30);
	dmr_call_ptt(true);
	run_ms(1200);
	CHECK(voice_before_wake() == 0 && csbks_on_air() == 1 && V()->phase == DMR_CALL_PHASE_TX_VOICE);
	end_kind();

	// Direct (a simplex hotspot too, its bursts with base station sync): keyed at once
	c.rmo = false;
	setup(&c);
	sim.repeater = true;
	run_ms(1200);
	sim.repeater = false;
	run_ms(150);
	dmr_call_ptt(true);
	run_ms(10);
	CHECK(sim.tx_begins == 1 && csbks_on_air() == 0);
	dmr_call_ptt(false);
	run_ms(600);
}

// Keyed as the repeater's hang ends (issue 524): it still counts as up, so no wake-up, and the modem's aligned start
// finds no repeater timing. The modem's own slot numbers while it transmits must not keep the repeater "up", and the
// refused start wakes the repeater instead of being refused, once per key-up
static void test_rmo_hang_end(void)
{
	dmr_call_config_t c = base_cfg();
	c.rmo = true;
	c.ts = 2;

	// The repeater dropped just before the key-up: the start is refused, the repeater woken, the call goes
	setup(&c);
	sim.held_slot_numbers = true;
	sim.align_needs_repeater = true;
	sim.repeater = true;
	run_ms(180);
	CHECK(V()->repeater_up);
	sim.repeater = false;
	sim.wake_repeater_on_csbk = true;
	dmr_call_ptt(true);
	run_ms(10);
	CHECK(V()->phase == DMR_CALL_PHASE_TX_VOICE && sim.air_count == 0);	// no wake-up: it was up
	run_ms(600);
	CHECK(!V()->repeater_up);	// the modem's slot numbers while it waits don't count
	run_ms(1200);
	CHECK(sim.align_rejects == 1 && csbks_on_air() == 1);
	run_ms(600);
	CHECK(V()->phase == DMR_CALL_PHASE_TX_VOICE && V()->tx_error == DMR_TX_OK && V()->repeater_up);
	CHECK(air_of(DMR_BURST_VOICE) > 0);
	dmr_call_ptt(false);
	run_ms(600);
	CHECK(V()->phase == DMR_CALL_PHASE_IDLE && src.ends == 2);	// the refused start's source ended too

	// The same with an encoder slow to start (only the headers queued): the modem's refusal still comes before the
	// call layer's stall cut, so the repeater is woken, not the start refused as stalled
	setup(&c);
	sim.held_slot_numbers = true;
	sim.align_needs_repeater = true;
	sim.repeater = true;
	run_ms(180);
	sim.repeater = false;
	sim.wake_repeater_on_csbk = true;
	src.starve = true;
	dmr_call_ptt(true);
	run_ms(1810);
	CHECK(sim.align_rejects == 1 && csbks_on_air() == 1 && V()->tx_error == DMR_TX_OK);
	src.starve = false;
	run_ms(600);
	CHECK(V()->phase == DMR_CALL_PHASE_TX_VOICE && V()->tx_error == DMR_TX_OK && air_of(DMR_BURST_VOICE) > 0);
	dmr_call_ptt(false);
	run_ms(600);
	CHECK(V()->phase == DMR_CALL_PHASE_IDLE);

	// The repeater woken but its timing never heard: refused at the second start, no third
	setup(&c);
	sim.held_slot_numbers = true;
	sim.align_needs_repeater = true;
	sim.repeater = true;
	run_ms(180);
	sim.repeater = false;
	dmr_call_ptt(true);
	run_ms(1900);
	CHECK(sim.align_rejects == 1 && csbks_on_air() == 1);
	sim.repeater = true;	// answers the wake-up (one idle burst): up, so the voice starts aligned again ..
	run_ms(30);
	sim.repeater = false;	// .. and the timing is gone before the start found it
	run_ms(2000);
	CHECK(sim.align_rejects == 2 && csbks_on_air() == 1);
	CHECK(V()->phase == DMR_CALL_PHASE_TX_DENIED && V()->tx_error == DMR_TX_ERR_REJECTED);
	dmr_call_ptt(false);
	run_ms(30);
	CHECK(V()->phase == DMR_CALL_PHASE_IDLE);

	// Refused after the first burst went: refused, no wake-up
	setup(&c);
	sim.repeater = true;
	run_ms(180);
	dmr_call_ptt(true);
	run_ms(200);
	sim.reject_next = true;
	run_ms(100);
	CHECK(V()->phase == DMR_CALL_PHASE_TX_DENIED && V()->tx_error == DMR_TX_ERR_REJECTED && csbks_on_air() == 0);
	dmr_call_ptt(false);
	run_ms(30);

	// Direct mode: refused as before
	c.rmo = false;
	setup(&c);
	dmr_call_ptt(true);
	run_ms(30);
	sim.reject_next = true;
	run_ms(100);
	CHECK(V()->phase == DMR_CALL_PHASE_TX_DENIED && csbks_on_air() == 0);
	dmr_call_ptt(false);
	run_ms(30);
}

// ---------------------------------------------------------------------------------------------------------------
// RX

static void test_rx_call(void)
{
	dmr_call_config_t c = base_cfg();
	uint8_t lc[9];
	unsigned frame = 1;

	setup(&c);
	mk_lc(lc, DMR_FLCO_GROUP_VOICE, TG_LIST, 9997030);
	rx_header(lc, 1, 0, DMR_SYNC_MS, false);
	run_ms(20);
	CHECK(V()->state == DMR_CALL_STATE_RX && V()->phase == DMR_CALL_PHASE_RX_VOICE);
	CHECK(sink_log.begins == 1 && sink_log.caller.src == 9997030 && sink_log.caller.dst == TG_LIST &&
	      sink_log.caller.group && !sink_log.caller.late_entry);
	CHECK(V()->caller.src == 9997030 && V()->rssi_dbm == 0);
	run_ms(40);
	rx_call(lc, 1, true, 0, 2, false, &frame);	// more headers (same call), then two superframes
	CHECK(sink_log.begins == 1 && sink_log.frames == 36 && sink_log.losts == 0);
	for (unsigned i = 0; i < 36; i++)
		CHECK(sink_log.seq[i] == (uint8_t)(i + 1));
	CHECK(V()->rssi_dbm == -85);
	rx_header(lc, 1, 0, DMR_SYNC_MS, true);
	run_ms(20);
	CHECK(sink_log.ends == 1 && V()->state == DMR_CALL_STATE_IDLE);
	CHECK(V()->last_heard.src == 9997030 && V()->last_heard_ms == now - 10);
	// Reply window: PTT now goes to the TG just heard
	CHECK(V()->reply_active && V()->tx_target.id == TG_LIST && !V()->tx_target.private_call);
	CHECK(V()->reply_s == 10);
	dmr_call_ptt(true);
	run_ms(20);
	uint8_t want[9];
	mk_lc(want, 0, TG_LIST, OWN_ID);
	CHECK(memcmp(sim.emb_lc, want, 9) == 0);
	dmr_call_ptt(false);
	run_ms(600);
	CHECK(V()->reply_active && V()->tx_target.id == TG_LIST);	// renewed by our reply
	dmr_call_reply_cancel();
	run_ms(10);
	CHECK(!V()->reply_active && V()->tx_target.id == TG_TALK);

	// A burst missing in the middle is concealed; the fade timeout ends a call without a terminator
	setup(&c);
	frame = 1;
	rx_call(lc, 1, true, 0, 1, false, &frame);
	unsigned skip = frame;
	frame += 3;
	run_ms(60);	// burst A of the next superframe never heard
	for (int i = 1; i < 6; i++) {
		rx_voice((uint8_t)i, 1, 0, DMR_SYNC_MS, &frame, NULL, false);
		run_ms(60);
	}
	CHECK(sink_log.frames == 18 + 15 && sink_log.losts == 3);
	CHECK(sink_log.seq[18] == (uint8_t)(skip + 3));
	run_ms(DMR_CALL_FADE_MS - 60);
	CHECK(V()->state == DMR_CALL_STATE_RX);
	run_ms(60);
	CHECK(V()->state == DMR_CALL_STATE_IDLE && sink_log.ends == 1);
}

// Another slot on the same channel only moves the slot lock: a modem restart would lose sync and miss the call's start
static void test_slot_change_keeps_modem(void)
{
	dmr_call_config_t c = base_cfg();

	c.rmo = true;
	c.ts = 1;
	setup(&c);
	unsigned n = sim.configures;
	CHECK(sim.locked_ts == 1);
	c.ts = 2;
	dmr_call_configure(&c);
	CHECK(sim.configures == n && sim.locked_ts == 2);
	c.both_slots = true;
	dmr_call_configure(&c);
	CHECK(sim.configures == n && sim.locked_ts == 0);
	c.cc = (uint8_t)((c.cc + 1) & 0x0F);	// another channel's settings: the modem is told
	dmr_call_configure(&c);
	CHECK(sim.configures == n + 1 && sim.cfg.cc == (int8_t)c.cc);
}

// The modem reports bursts in batches: the call's last voice bursts can come after its terminator. They must not start
// a second call by late entry (HIL 2026-10-10: one bench call counted as two or three)
static void test_rx_no_call_after_terminator(void)
{
	dmr_call_config_t c = base_cfg();
	dmr_call_stats_t st;
	uint8_t lc[9];
	unsigned frame = 1;

	setup(&c);
	dmr_call_reset_stats();
	mk_lc(lc, 0, TG_TALK, 9997030);
	rx_call(lc, 1, true, 0, 2, true, &frame);
	CHECK(V()->state == DMR_CALL_STATE_IDLE && sink_log.begins == 1 && sink_log.ends == 1);
	rx_voice(4, 1, 0, DMR_SYNC_MS, &frame, NULL, false);
	run_ms(1);
	rx_voice(5, 1, 0, DMR_SYNC_MS, &frame, lc, false);
	run_ms(60);
	dmr_call_get_stats(&st);
	CHECK(st.rx_calls == 1 && st.rx_term_dropped >= 1 && sink_log.begins == 1);
	CHECK(st.rx_end_term == 1 && st.rx_end_fade == 0 && st.rx_end_sync == 0);

	// The same talker again after the fade time, entered late: a new call
	run_ms(DMR_CALL_FADE_MS);
	rx_call(lc, 1, false, 4, 3, false, &frame);
	dmr_call_get_stats(&st);
	CHECK(st.rx_calls == 2 && st.rx_late_entries == 1 && sink_log.begins == 2);
	// No terminator: the fade ends it, and the count says so
	run_ms(DMR_CALL_FADE_MS + 60);
	dmr_call_get_stats(&st);
	CHECK(V()->state == DMR_CALL_STATE_IDLE && st.rx_end_term == 1 && st.rx_end_fade == 1 && st.rx_end_sync == 0);
}

// A call that fades (a dropout, no terminator) and comes back by late entry with its own LC is one call with a hole in
// it: the sink hears it end and begin, the books count one. Another LC, a terminator or a longer gap make it a new call
static void test_rx_resumed_call(void)
{
	dmr_call_config_t c = base_cfg();
	dmr_call_stats_t st;
	uint8_t lc[9], other[9];
	unsigned frame = 1;

	mk_lc(lc, 0, TG_TALK, 9997030);
	mk_lc(other, 0, TG_LIST, 9997004);
	setup(&c);
	dmr_call_reset_stats();
	rx_call(lc, 1, true, 0, 1, false, &frame);
	uint32_t started = V()->call_start_ms;
	run_ms(DMR_CALL_FADE_MS + 200);
	CHECK(V()->state == DMR_CALL_STATE_IDLE && sink_log.ends == 1);
	rx_call(lc, 1, false, 0, 1, false, &frame);
	dmr_call_get_stats(&st);
	CHECK(st.rx_calls == 1 && st.rx_calls_played == 1 && st.rx_calls_resumed == 1 && st.rx_late_entries == 0);
	CHECK(sink_log.begins == 2 && V()->state != DMR_CALL_STATE_IDLE && V()->call_start_ms == started);

	// A receiver resynchronizing at a call's start: its first header came out of step with no slot number and
	// opened the call, the restart ended it, and the call's next headers come numbered. One call
	setup(&c);
	dmr_call_reset_stats();
	rx_header(lc, 1, 0, DMR_SYNC_MS, false);
	run_ms(30);
	sim_event(DMR_EV_SYNC_LOST, 0);
	run_ms(30);
	for (int h = 0; h < 3; h++) {
		rx_header(lc, 1, 1, DMR_SYNC_MS, false);
		run_ms(60);
	}
	for (int i = 0; i < 6; i++) {
		rx_voice((uint8_t)i, 1, 1, DMR_SYNC_MS, &frame, i == 5 ? lc : NULL, false);
		run_ms(60);
	}
	dmr_call_get_stats(&st);
	CHECK(st.rx_end_sync == 1 && st.rx_calls == 1 && st.rx_calls_resumed == 1 && st.rx_calls_played == 1);

	// The same, the other way: a call heard numbered, the restart's resync numbers no slot on its headers
	setup(&c);
	dmr_call_reset_stats();
	rx_header(lc, 1, 1, DMR_SYNC_MS, false);
	run_ms(30);
	sim_event(DMR_EV_SYNC_LOST, 0);
	run_ms(30);
	for (int h = 0; h < 3; h++) {
		rx_header(lc, 1, 0, DMR_SYNC_MS, false);
		run_ms(60);
	}
	dmr_call_get_stats(&st);
	CHECK(st.rx_calls == 1 && st.rx_calls_resumed == 1);

	// The same talker's next over soon after a terminator, cut by a restart after its header, then joined late: one call
	setup(&c);
	rx_header(lc, 1, 1, DMR_SYNC_MS, false);
	run_ms(60);
	rx_header(lc, 1, 1, DMR_SYNC_MS, true);
	run_ms(400);
	dmr_call_reset_stats();
	rx_header(lc, 1, 1, DMR_SYNC_MS, false);
	run_ms(30);
	sim_event(DMR_EV_SYNC_LOST, 0);
	run_ms(30);
	rx_call(lc, 1, false, 0, 1, false, &frame);
	dmr_call_get_stats(&st);
	CHECK(st.rx_calls == 1 && st.rx_calls_resumed == 1);

	// A second restart before the headers come back (no call open): still one call
	setup(&c);
	dmr_call_reset_stats();
	rx_header(lc, 1, 0, DMR_SYNC_MS, false);
	run_ms(30);
	sim_event(DMR_EV_SYNC_LOST, 0);
	run_ms(30);
	sim_event(DMR_EV_SYNC_LOST, 0);
	run_ms(30);
	for (int h = 0; h < 3; h++) {
		rx_header(lc, 1, 1, DMR_SYNC_MS, false);
		run_ms(60);
	}
	dmr_call_get_stats(&st);
	CHECK(st.rx_end_sync == 1 && st.rx_calls == 1 && st.rx_calls_resumed == 1);

	// A call with voice whose sync the modem lost (its terminator missed: the stall check), then the same talker's
	// next over with headers inside the resume window: a new call, with its own start. Only a loss before any voice
	// is a restart at the call's start
	setup(&c);
	dmr_call_reset_stats();
	rx_header(lc, 1, 1, DMR_SYNC_MS, false);
	run_ms(60);
	for (int i = 0; i < 6; i++) {
		rx_voice((uint8_t)i, 1, 1, DMR_SYNC_MS, &frame, i == 5 ? lc : NULL, false);
		run_ms(60);
	}
	uint32_t first_start = V()->call_start_ms;
	sim_event(DMR_EV_SYNC_LOST, 0);
	run_ms(300);
	for (int h = 0; h < 3; h++) {
		rx_header(lc, 1, 1, DMR_SYNC_MS, false);
		run_ms(60);
	}
	dmr_call_get_stats(&st);
	CHECK(st.rx_end_sync == 1 && st.rx_calls == 2 && st.rx_calls_resumed == 0);
	CHECK(V()->call_start_ms != first_start);

	// A call that faded (its terminator lost), then the same talker's next over with headers inside the resume
	// window: a new call, with its own start. Only a late entry resumes a faded call
	setup(&c);
	dmr_call_reset_stats();
	rx_call(lc, 1, true, 0, 1, false, &frame);
	run_ms(DMR_CALL_FADE_MS + 100);
	CHECK(V()->state == DMR_CALL_STATE_IDLE);
	rx_call(lc, 1, true, 0, 1, true, &frame);
	dmr_call_get_stats(&st);
	CHECK(st.rx_end_fade == 1 && st.rx_calls == 2 && st.rx_calls_resumed == 0);

	// Someone else in the gap: a new call
	setup(&c);
	dmr_call_reset_stats();
	rx_call(lc, 1, true, 0, 1, false, &frame);
	run_ms(DMR_CALL_FADE_MS + 200);
	rx_call(other, 1, false, 0, 1, false, &frame);
	dmr_call_get_stats(&st);
	CHECK(st.rx_calls == 2 && st.rx_calls_resumed == 0 && V()->caller.src == 9997004);

	// The faded call back with its LC unreadable: it plays from the pair, the books count one call
	setup(&c);
	dmr_call_reset_stats();
	rx_call(lc, 1, true, 0, 1, false, &frame);
	run_ms(DMR_CALL_FADE_MS + 200);
	unsigned heard = sink_log.frames;
	for (int i = 1; i < 5; i++) {
		rx_voice((uint8_t)i, 1, 1, DMR_SYNC_MS, &frame, NULL, false);
		run_ms(60);
	}
	dmr_call_get_stats(&st);
	CHECK(st.rx_calls == 1 && st.rx_calls_resumed == 1 && sink_log.begins == 2 && sink_log.frames == heard + 12);
	// ... its own LC then changes nothing
	rx_voice(5, 1, 1, DMR_SYNC_MS, &frame, lc, false);
	run_ms(60);
	CHECK(sink_log.begins == 2 && sink_log.ends == 1 && V()->caller.src == 9997030);

	// ... and once settled, a new talker is a new talker, not a mistaken resume undone
	mk_lc(other, 0, TG_LIST, 9997031);
	rx_voice(0, 1, 1, DMR_SYNC_MS, &frame, other, false);
	run_ms(60);
	dmr_call_get_stats(&st);
	CHECK(st.rx_calls == 1 && st.rx_calls_resumed == 1 && V()->caller.src == 9997031);

	// Past the resume window voice without an LC is nobody's
	setup(&c);
	rx_call(lc, 1, true, 0, 1, false, &frame);
	run_ms(DMR_CALL_FADE_MS + DMR_CALL_RESUME_MS + 100);
	for (int i = 1; i < 5; i++) {
		rx_voice((uint8_t)i, 1, 1, DMR_SYNC_MS, &frame, NULL, false);
		run_ms(60);
	}
	CHECK(sink_log.begins == 1 && V()->state == DMR_CALL_STATE_IDLE);

	// ... and after a terminator
	setup(&c);
	rx_call(lc, 1, true, 0, 1, true, &frame);
	run_ms(DMR_CALL_FADE_MS + 200);
	for (int i = 1; i < 5; i++) {
		rx_voice((uint8_t)i, 1, 1, DMR_SYNC_MS, &frame, NULL, false);
		run_ms(60);
	}
	CHECK(sink_log.begins == 1 && V()->state == DMR_CALL_STATE_IDLE);

	// The call was ended by its terminator: a new call, however soon
	setup(&c);
	dmr_call_reset_stats();
	rx_call(lc, 1, true, 0, 1, true, &frame);
	run_ms(DMR_CALL_FADE_MS + 200);
	rx_call(lc, 1, false, 0, 1, false, &frame);
	dmr_call_get_stats(&st);
	CHECK(st.rx_calls == 2 && st.rx_calls_resumed == 0);

	// A reply after our own over: a new call, though our over's end opens the resume window and the call before
	// ended long ago (its terminator past the window). With headers allowed to resume, a quick reply in an exchange
	// was booked as the call before coming back
	setup(&c);
	dmr_call_reset_stats();
	src.busy = false;
	rx_call(lc, 1, true, 0, 1, true, &frame);
	run_ms(DMR_CALL_RESUME_MS + 200);
	dmr_call_ptt(true);
	run_ms(1000);
	dmr_call_ptt(false);
	run_ms(600);
	CHECK(V()->state == DMR_CALL_STATE_IDLE);
	rx_call(lc, 1, true, 0, 1, false, &frame);
	dmr_call_get_stats(&st);
	CHECK(st.rx_calls == 2 && st.rx_calls_resumed == 0);

	// Too long a gap: a new call
	setup(&c);
	dmr_call_reset_stats();
	rx_call(lc, 1, true, 0, 1, false, &frame);
	run_ms(DMR_CALL_FADE_MS + DMR_CALL_RESUME_MS + 100);
	rx_call(lc, 1, false, 0, 1, false, &frame);
	dmr_call_get_stats(&st);
	CHECK(st.rx_calls == 2 && st.rx_calls_resumed == 0);
}

// A call heard as not ours, then the listen rules change with the RF the same (a scan stop on another channel of the
// same frequency, color code and slot, or a new talk target): the call is ours now and plays from the next burst
static void test_rx_recheck_on_configure(void)
{
	dmr_call_config_t c = base_cfg();
	uint8_t lc[9];
	unsigned frame = 1;

	setup(&c);
	mk_lc(lc, 0, 1234, 9997030);
	rx_call(lc, 1, true, 0, 1, false, &frame);
	CHECK(V()->phase == DMR_CALL_PHASE_RX_BUSY && sink_log.begins == 0 && sink_log.frames == 0);
	c.talk_target.id = 1234;
	dmr_call_configure(&c);
	dmr_call_poll(now);
	CHECK(V()->phase == DMR_CALL_PHASE_RX_VOICE && sink_log.begins == 1 && V()->caller.dst == 1234);
	for (int i = 0; i < 6; i++) {
		rx_voice((uint8_t)i, 1, 0, DMR_SYNC_MS, &frame, i == 5 ? lc : NULL, false);
		run_ms(60);
	}
	CHECK(sink_log.frames == 18 && sink_log.begins == 1);

	// Back to a target that doesn't take it: the call keeps playing (no cut mid-over)
	c.talk_target.id = TG_TALK;
	dmr_call_configure(&c);
	dmr_call_poll(now);
	CHECK(V()->phase == DMR_CALL_PHASE_RX_VOICE && sink_log.ends == 0);

	// A color code change is a new channel: the call ends, nothing is rechecked
	setup(&c);
	rx_call(lc, 1, true, 0, 1, false, &frame);
	c.cc = 2;
	c.talk_target.id = 1234;
	dmr_call_configure(&c);
	dmr_call_poll(now);
	CHECK(V()->phase != DMR_CALL_PHASE_RX_VOICE && sink_log.begins == 0);
}

// B-F whose EMB failed its check: the color code and PI the modem gives them are noise, but the voice is good (the
// AMBE frames have their own FEC). Such a burst is played, not dropped for another color code or taken as encrypted
static void test_rx_bad_emb(void)
{
	dmr_call_config_t c = base_cfg();
	uint8_t lc[9];
	unsigned frame = 1;
	dmr_call_stats_t st;

	setup(&c);
	mk_lc(lc, 0, TG_TALK, 9997030);
	rx_header(lc, 1, 0, DMR_SYNC_MS, false);
	run_ms(60);
	for (int i = 0; i < 6; i++) {
		dmr_burst_t b;

		memset(&b, 0, sizeof(b));
		b.kind = DMR_BURST_VOICE;
		b.voice_index = (uint8_t)i;
		b.sync = i == 0 ? DMR_SYNC_MS : DMR_SYNC_NONE;
		b.cc = (i == 2 || i == 4) ? 9 : 1;
		b.crc_ok = !(i == 2 || i == 4);
		b.pi = i == 4;
		b.in_step = true;
		b.rssi_dbm = -85;
		b.len = 27;
		for (int f = 0; f < 3; f++) {
			b.payload[f * 9] = (uint8_t)(frame++);
			memset(&b.payload[f * 9 + 1], 0x55, 8);
		}
		sim_rx(&b);
		run_ms(60);
	}
	rx_header(lc, 1, 0, DMR_SYNC_MS, true);
	run_ms(60);
	dmr_call_get_stats(&st);
	CHECK(sink_log.begins == 1 && sink_log.frames == 18 && sink_log.losts == 0);
	CHECK(st.rx_cc_dropped == 0 && st.rx_lost_frames == 0 && st.rx_enc_dropped == 0 && !V()->caller.encrypted);
}

// A repeater channel with the repeater up, so a key-up goes on air and ends as an over does (the echo window). The
// caller's config stays as it was: a later setup() with it is the simplex channel it describes
static void setup_repeater(const dmr_call_config_t *c)
{
	dmr_call_config_t r = *c;

	r.rmo = true;
	setup(&r);
	sim.repeater = true;
	sim.wake_repeater_on_csbk = true;
	run_ms(180);
	CHECK(V()->repeater_up);
}

// A trunked site's control channel PDU from the BS (TS 102 361-4): an Aloha (CSBK) on slot ts in color code cc
static void rx_tscc_aloha(uint8_t cc, int8_t ts, uint8_t op)
{
	dmr_burst_t b;

	memset(&b, 0, sizeof(b));
	b.kind = DMR_BURST_CSBK;
	b.sync = DMR_SYNC_BS;
	b.cc = cc;
	b.ts = ts;
	b.crc_ok = true;
	b.in_step = true;
	b.len = 12;
	b.payload[0] = (uint8_t)(0x80u | op);	// LB, the opcode
	b.payload[1] = 0;			// FID 0
	b.payload[2] = 0x12;
	dmr_crc16_append(b.payload, DMR_CRC_MASK_CSBK);
	sim_rx(&b);
}

static void rx_short_lc(uint8_t slco)
{
	uint32_t slc = ((uint32_t)slco << 24) | 0x123456u;

	sim_short_lc(slc, dmrShortLcCrc8(slc));
}

// A conventional channel on a trunked site's carrier (docs/spec/dmr-modem.md 1.7): no conventional mode keys onto a
// TSCC, so PTT is refused at once with its own reason. Heard from its PDUs on the channel's slot, or from the
// carrier's short LC on the other slot, which the modem doesn't pass through a repeater
static void test_tscc_refuses_conventional(void)
{
	dmr_call_config_t c = base_cfg();

	c.access_wait_ms = 1000;
	// The TSCC on the channel's slot: denied at once, not after the busy wait
	setup_repeater(&c);
	for (int i = 0; i < 4; i++) {
		rx_tscc_aloha(1, 1, DMR_CSBKO_C_ALOHA);
		run_ms(60);
	}
	CHECK(V()->tscc);
	dmr_call_ptt(true);
	run_ms(20);
	CHECK(V()->phase == DMR_CALL_PHASE_TX_DENIED && V()->tx_error == DMR_TX_ERR_TRUNKED && sim.tx_begins == 0);
	dmr_call_ptt(false);
	run_ms(100);

	// The other slot (the field report: TS2 on a carrier whose TS1 is the TSCC): only the short LC tells
	c.ts = 2;
	setup_repeater(&c);
	rx_short_lc(DMR_SLCO_C_SYS_PARMS);
	run_ms(60);
	CHECK(V()->tscc);
	dmr_call_ptt(true);
	run_ms(20);
	CHECK(V()->phase == DMR_CALL_PHASE_TX_DENIED && V()->tx_error == DMR_TX_ERR_TRUNKED && sim.tx_begins == 0);
	dmr_call_ptt(false);
	run_ms(100);
	// A payload channel's carrier too
	setup_repeater(&c);
	rx_short_lc(DMR_SLCO_P_SYS_PARMS);
	run_ms(60);
	dmr_call_ptt(true);
	run_ms(20);
	CHECK(V()->phase == DMR_CALL_PHASE_TX_DENIED && V()->tx_error == DMR_TX_ERR_TRUNKED);
	dmr_call_ptt(false);
	run_ms(100);
	// A bad CRC names nothing
	setup_repeater(&c);
	uint32_t bad = ((uint32_t)DMR_SLCO_C_SYS_PARMS << 24) | 0x123456u;
	sim_short_lc(bad, (uint8_t)(dmrShortLcCrc8(bad) ^ 1u));
	run_ms(60);
	CHECK(!V()->tscc);

	// A conventional repeater's short LC and CSBKs refuse nothing
	setup_repeater(&c);
	rx_short_lc(DMR_SLCO_ACTIVITY);
	rx_tscc_aloha(1, 1, DMR_CSBKO_PREAMBLE);
	run_ms(60);
	CHECK(!V()->tscc);
	dmr_call_ptt(true);
	run_ms(300);
	CHECK(V()->phase == DMR_CALL_PHASE_TX_VOICE && sim.tx_begins == 1);
	dmr_call_ptt(false);
	run_ms(600);
	// ... nor does a new short LC of a conventional carrier after a trunked one
	setup_repeater(&c);
	rx_short_lc(DMR_SLCO_C_SYS_PARMS);
	run_ms(30);
	rx_short_lc(DMR_SLCO_NULL);
	run_ms(30);
	CHECK(!V()->tscc);

	// The carrier's state goes with the channel: another frequency is another carrier
	setup_repeater(&c);
	rx_short_lc(DMR_SLCO_C_SYS_PARMS);
	run_ms(60);
	CHECK(V()->tscc);
	unsigned moves = sim.rx_moves;
	dmr_call_moved();
	run_ms(20);
	CHECK(!V()->tscc);
	CHECK(sim.rx_moves == moves + 1);	// the modem's too (hal_dmr_modem_t.rx_moved)
	// ... and with the outbound: the short LC holds only while the repeater is up
	rx_short_lc(DMR_SLCO_C_SYS_PARMS);
	run_ms(60);
	CHECK(V()->tscc);
	sim.repeater = false;
	run_ms(DMR_CALL_REPEATER_HOLD_MS + 60);
	CHECK(!V()->tscc);

	// The PDUs hold it DMR_CALL_TSCC_HOLD_MS. Polite to own color code: another color code's TSCC doesn't count
	c.ts = 1;
	setup_repeater(&c);
	rx_tscc_aloha(1, 1, DMR_CSBKO_C_BCAST);
	run_ms(DMR_CALL_TSCC_HOLD_MS - 100);
	CHECK(V()->tscc);
	run_ms(200);
	CHECK(!V()->tscc);
	rx_tscc_aloha(2, 1, DMR_CSBKO_C_ALOHA);
	run_ms(20);
	CHECK(!V()->tscc);

	// The trunked system's own channel: its control channel is no reason to refuse
	c.trunked = true;
	setup_repeater(&c);
	rx_tscc_aloha(1, 1, DMR_CSBKO_C_ALOHA);
	rx_short_lc(DMR_SLCO_C_SYS_PARMS);
	run_ms(20);
	CHECK(!V()->tscc);
	c.trunked = false;

	// Impolite access (an emergency) transmits regardless, as the standard has it
	c.access = DMR_ACCESS_IMPOLITE;
	setup_repeater(&c);
	rx_tscc_aloha(1, 1, DMR_CSBKO_C_ALOHA);
	run_ms(20);
	CHECK(V()->tscc);
	dmr_call_ptt(true);
	run_ms(300);
	CHECK(V()->phase == DMR_CALL_PHASE_TX_VOICE && sim.tx_begins == 1);
	dmr_call_ptt(false);
	run_ms(600);

	// Direct mode on the TSCC's frequency hears it too
	c.access = DMR_ACCESS_POLITE_CC;
	setup(&c);
	rx_tscc_aloha(1, 0, DMR_CSBKO_C_ALOHA);
	run_ms(20);
	dmr_call_ptt(true);
	run_ms(20);
	CHECK(V()->phase == DMR_CALL_PHASE_TX_DENIED && V()->tx_error == DMR_TX_ERR_TRUNKED && sim.tx_begins == 0);
	dmr_call_ptt(false);
	run_ms(100);
}

static void test_rmo_polite_cc_over_data(void)
{
	dmr_call_config_t c = base_cfg();
	uint8_t payload[76] = { 0 };
	dmrBurst_t packet[8];
	int n = dmrDataBuildPacket(DMR_DPF_UNCONFIRMED, DMR_SAP_SHORT_DATA, true, TG_LIST, 9997030,
			       payload, sizeof(payload), DMR_TYPE_RATE_1_2, 0, packet, 8);

	CHECK(n == 8);
	c.access = DMR_ACCESS_POLITE_CC;
	c.access_wait_ms = 1000;

	// Monitor can hear another color code or slot, but neither should hold off our PTT.
	for (int i = 0; i < 3; i++) {
		dmr_burst_t b = { .sync = DMR_SYNC_BS, .cc = i == 1 ? 2 : 1, .ts = i == 2 ? 2 : 1,
				  .crc_ok = true, .in_step = true };
		c.listen.any_cc = c.listen.both_ts = i != 0;
		setup_repeater(&c);
		for (int j = 0; j < n; j++) {
			if (j == n - 1) {
				if (i == 0)
					CHECK(!dmr_call_channel_clear(now));
				dmr_call_ptt(true);
			}
			b.kind = packet[j].dataType;
			b.len = packet[j].length;
			memcpy(b.payload, packet[j].payload, b.len);
			sim_rx(&b);
			run_ms(60);
		}
		if (i == 0) {
			run_ms(DMR_CALL_LBT_RMO_MS - 60);
			CHECK(V()->phase == DMR_CALL_PHASE_TX_ACCESS && sim.tx_begins == 0 && sim.air_count == 0);
			run_ms(60);
		}
		CHECK(V()->phase == DMR_CALL_PHASE_TX_VOICE && sim.tx_begins == 1);
		dmr_call_ptt(false);
		run_ms(600);
	}
}

// The reply window is over for good once it ran out: not back when the 32-bit clock is half way round from its
// deadline (24.8 days on the channel with no call since)
static void test_reply_window_uptime(void)
{
	dmr_call_config_t c = base_cfg();
	uint8_t lc[9], want[9];
	unsigned frame = 1;

	setup(&c);
	mk_lc(lc, DMR_FLCO_GROUP_VOICE, TG_LIST, 9997030);
	rx_header(lc, 1, 0, DMR_SYNC_MS, false);
	run_ms(60);
	rx_call(lc, 1, true, 0, 2, false, &frame);
	rx_header(lc, 1, 0, DMR_SYNC_MS, true);
	run_ms(20);
	CHECK(V()->reply_active && V()->tx_target.id == TG_LIST && V()->reply_s == 10);
	run_ms(11000);
	CHECK(!V()->reply_active && V()->tx_target.id == TG_TALK);
	static const uint32_t later[] = { 0x40000000u, 0x40000000u, 0x40000000u };	// 12.4, 24.8 and 37.3 days on
	for (size_t k = 0; k < sizeof later / sizeof later[0]; k++) {
		now += later[k];
		run_ms(60);
		CHECK(!V()->reply_active && V()->tx_target.id == TG_TALK);
	}
	dmr_call_ptt(true);
	run_ms(20);
	mk_lc(want, 0, TG_TALK, OWN_ID);
	CHECK(memcmp(sim.emb_lc, want, 9) == 0);	// PTT calls the channel's target, not the caller of weeks ago
	dmr_call_ptt(false);
	run_ms(600);
}

static void test_rx_filters(void)
{
	dmr_call_config_t c = base_cfg();
	uint8_t lc[9];
	unsigned frame = 1;

	// Wrong color code: nothing at all
	setup(&c);
	mk_lc(lc, 0, TG_TALK, 9997030);
	rx_call(lc, 2, true, 0, 1, true, &frame);
	CHECK(sink_log.begins == 0 && sink_log.frames == 0 && V()->serial > 0 && V()->last_heard_ms == 0);

	// Talkgroup not listened to: the slot is busy but nothing is played
	mk_lc(lc, 0, 1234, 9997030);
	rx_call(lc, 1, true, 0, 1, false, &frame);
	CHECK(V()->phase == DMR_CALL_PHASE_RX_BUSY && V()->caller.dst == 1234);
	CHECK(sink_log.begins == 0 && sink_log.frames == 0);
	CHECK(!dmr_call_channel_clear(now));
	// ... and polite PTT is refused while it lasts
	dmr_call_ptt(true);
	run_ms(20);
	CHECK(V()->phase == DMR_CALL_PHASE_TX_DENIED && V()->tx_error == DMR_TX_ERR_BUSY && sim.tx_begins == 0);
	dmr_call_ptt(false);
	rx_header(lc, 1, 0, DMR_SYNC_MS, true);
	run_ms(20);
	CHECK(V()->phase == DMR_CALL_PHASE_IDLE && !V()->reply_active);
	CHECK(!dmr_call_channel_clear(now));
	run_ms(DMR_CALL_LBT_DMO_MS);
	CHECK(dmr_call_channel_clear(now));

	// Hear all plays it; all call always plays
	c.listen.hear_all = true;
	setup(&c);
	rx_call(lc, 1, true, 0, 1, true, &frame);
	CHECK(sink_log.begins == 1 && sink_log.frames == 18);
	c.listen.hear_all = false;
	setup(&c);
	mk_lc(lc, 0, DMR_ID_ALL_CALL, 9997030);
	rx_call(lc, 1, true, 0, 1, true, &frame);
	CHECK(sink_log.begins == 1);

	// Private call to us: played, reply goes back privately
	setup(&c);
	mk_lc(lc, DMR_FLCO_UNIT_VOICE, OWN_ID, 9997030);
	rx_call(lc, 1, true, 0, 1, true, &frame);
	CHECK(sink_log.begins == 1 && sink_log.caller.to_us && !sink_log.caller.group && sink_log.frames == 18);
	CHECK(V()->reply_active && V()->tx_target.id == 9997030 && V()->tx_target.private_call);
	dmr_call_ptt(true);
	run_ms(20);
	uint8_t want[9];
	mk_lc(want, DMR_FLCO_UNIT_VOICE, 9997030, OWN_ID);
	CHECK(memcmp(sim.emb_lc, want, 9) == 0);
	dmr_call_ptt(false);
	run_ms(600);

	// Private call to someone else: not played
	setup(&c);
	mk_lc(lc, DMR_FLCO_UNIT_VOICE, 9997002, 9997030);
	rx_call(lc, 1, true, 0, 1, true, &frame);
	CHECK(sink_log.begins == 0);

	// Group list by callback
	setup(&c);
	mk_lc(lc, 0, 777, 9997030);
	rx_call(lc, 1, true, 0, 1, true, &frame);
	CHECK(sink_log.begins == 0);

	// Our own call echoed by a repeater right behind our terminator: not played (a parrot's later answer is, below)
	setup_repeater(&c);
	dmr_call_ptt(true);
	run_ms(300);
	dmr_call_ptt(false);
	run_ms(400);
	mk_lc(lc, 0, TG_TALK, OWN_ID);
	rx_call(lc, 1, true, 0, 1, true, &frame);
	CHECK(sink_log.begins == 0);
	// ... and its terminators never end someone else's call
	c.rmo = true;
	setup(&c);
	mk_lc(lc, 0, TG_TALK, 9997030);
	uint8_t own[9];
	mk_lc(own, 0, TG_TALK, OWN_ID);
	run_ms(500);
	rx_call(lc, 1, true, 0, 1, false, &frame);
	rx_header(own, 1, 0, DMR_SYNC_BS, true);	// stale echo of our terminator
	run_ms(20);
	CHECK(V()->phase == DMR_CALL_PHASE_RX_VOICE);
	// Through a repeater, a terminator that isn't this call's doesn't end it
	uint8_t stranger[9];
	mk_lc(stranger, 0, TG_TALK, 9999999);
	rx_header(stranger, 1, 0, DMR_SYNC_BS, true);
	run_ms(20);
	CHECK(V()->phase == DMR_CALL_PHASE_RX_VOICE && V()->caller.src == 9997030);
	// RMO: wrong timeslot is filtered
	mk_lc(lc, 0, TG_LIST, 9997003);
	dmr_burst_t b;
	memset(&b, 0, sizeof(b));
	b.kind = DMR_BURST_VOICE_LC_HEADER;
	b.cc = 1;
	b.ts = 2;
	b.sync = DMR_SYNC_BS;
	b.crc_ok = true;
	b.len = 12;
	dmr_lc_encode_full(lc, DMR_RS_MASK_VOICE_HEADER, b.payload);
	sim_rx(&b);
	run_ms(20);
	CHECK(V()->caller.src == 9997030);
}

// Our call, ended: back to idle, so a call heard next is judged by the echo window, not as heard while keyed
static void own_call_then_idle(void)
{
	dmr_call_ptt(true);
	run_ms(300);
	dmr_call_ptt(false);
	for (int i = 0; i < 100 && V()->state != DMR_CALL_STATE_IDLE; i++)
		run_ms(10);
	CHECK(V()->state == DMR_CALL_STATE_IDLE);
}

// A parrot answers a while after our call ends, from our own ID (#294): it plays, with and without hear all, its
// terminator ends it, and a call from our ID with no call of ours before it (a cloned ID) plays too
static void test_rx_own_id_parrot(void)
{
	dmr_call_config_t c = base_cfg();
	uint8_t lc[9];
	unsigned frame = 1;

	for (int hear_all = 0; hear_all < 2; hear_all++) {
		c.listen.hear_all = hear_all;
		setup(&c);
		own_call_then_idle();
		run_ms(1000);
		mk_lc(lc, 0, TG_TALK, OWN_ID);
		rx_call(lc, 1, true, 0, 1, true, &frame);	// a second after our terminator
		CHECK(sink_log.begins == 1);
		CHECK(sink_log.ends == 1 && V()->state == DMR_CALL_STATE_IDLE);
	}
	c.listen.hear_all = false;

	// A parrot on a talk group we only hear by the listen list, on the other slot of the repeater
	setup(&c);
	mk_lc(lc, 0, TG_LIST, OWN_ID);
	rx_call(lc, 1, true, 0, 1, true, &frame);
	CHECK(sink_log.begins == 1 && sink_log.ends == 1);

	// Simplex (a hotspot): no repeater echoes us, so a parrot that answers at once plays. A hotspot turns around in a
	// few hundred ms, inside the repeater's echo window
	setup(&c);
	own_call_then_idle();
	run_ms(200);
	mk_lc(lc, 0, TG_TALK, OWN_ID);
	rx_call(lc, 1, true, 0, 1, true, &frame);
	CHECK(sink_log.begins == 1 && sink_log.ends == 1);
	CHECK(V()->state == DMR_CALL_STATE_IDLE);

	// Through a repeater, its echo right behind our terminator is still dropped; just after the window it plays
	setup_repeater(&c);
	own_call_then_idle();
	run_ms(DMR_CALL_OWN_ECHO_MS - 100);
	rx_call(lc, 1, true, 0, 1, true, &frame);
	CHECK(sink_log.begins == 0);
	setup_repeater(&c);
	own_call_then_idle();
	run_ms(DMR_CALL_OWN_ECHO_MS + 50);
	rx_call(lc, 1, true, 0, 1, true, &frame);
	CHECK(sink_log.begins == 1);

	// The echo's terminator closes the window: a parrot answering right after it, inside the window, plays
	setup_repeater(&c);
	own_call_then_idle();
	run_ms(100);
	rx_call(lc, 1, true, 0, 0, true, &frame);	// the echo: our headers and terminator, 240 ms
	CHECK(sink_log.begins == 0 && V()->state == DMR_CALL_STATE_IDLE);
	run_ms(100);
	rx_call(lc, 1, true, 0, 1, true, &frame);	// the parrot, 440 ms after our call ended
	CHECK(sink_log.begins == 1 && sink_log.ends == 1);
	// ... but an echo that only fades (its terminator lost) keeps the window open. The parrot comes once the echo has
	// faded (DMR_CALL_FADE_MS), so its headers start a new call rather than join the echo, still inside the window
	setup_repeater(&c);
	own_call_then_idle();
	rx_call(lc, 1, true, 0, 0, false, &frame);
	run_ms(370);
	CHECK(V()->state == DMR_CALL_STATE_IDLE);
	rx_call(lc, 1, true, 0, 1, true, &frame);	// the parrot, 550 ms after our call ended
	CHECK(sink_log.begins == 0);

	// The echo's LC can't be read, on a channel granted to our call: not played as somebody's
	setup_repeater(&c);
	dmr_call_expect(true, TG_TALK, OWN_ID);
	mk_lc(lc, 0, TG_TALK, 9997030);
	rx_call(lc, 1, true, 0, 1, true, &frame);	// the target, heard in the clear
	CHECK(sink_log.begins == 1);
	own_call_then_idle();
	for (int i = 0; i < 5; i++) {
		rx_voice((uint8_t)i, 1, 1, DMR_SYNC_BS, &frame, NULL, false);
		run_ms(60);
	}
	CHECK(sink_log.begins == 1);
	mk_lc(lc, 0, TG_TALK, OWN_ID);

	// A call cut short (the modem refused a burst) is echoed as well: dropped
	setup_repeater(&c);
	dmr_call_ptt(true);
	run_ms(300);
	sim.reject_next = true;
	run_ms(60);
	CHECK(V()->phase == DMR_CALL_PHASE_TX_DENIED);
	dmr_call_ptt(false);
	run_ms(100);
	rx_call(lc, 1, true, 0, 1, true, &frame);
	CHECK(sink_log.begins == 0);

	// Our ID on a talk group we don't hear, with no key-up of ours (a clone, a parrot): not our echo, a call on the
	// channel, so a polite radio waits for it as for any other
	c.access = DMR_ACCESS_POLITE_CC;
	c.access_wait_ms = 0;
	setup(&c);
	mk_lc(lc, 0, 555, OWN_ID);
	rx_header(lc, 1, 0, DMR_SYNC_MS, false);
	run_ms(10);
	CHECK(sink_log.begins == 0);
	dmr_call_ptt(true);
	run_ms(10);
	CHECK(V()->phase == DMR_CALL_PHASE_TX_DENIED && V()->tx_error == DMR_TX_ERR_BUSY && sim.tx_begins == 0);
	dmr_call_ptt(false);
	run_ms(600);
}

static bool tg777(uint32_t tg, void *ctx) { (void)ctx; return tg == 777; }

static void test_rx_group_callback(void)
{
	dmr_call_config_t c = base_cfg();
	uint8_t lc[9];
	unsigned frame = 1;

	c.listen.group_ok = tg777;
	setup(&c);
	mk_lc(lc, 0, 777, 9997030);
	rx_call(lc, 1, true, 0, 1, true, &frame);
	CHECK(sink_log.begins == 1);
}

// A channel granted to one call (a trunked system): its voice plays from the pair, whose it is known from the grant
static void test_expected_call(void)
{
	dmr_call_config_t c = base_cfg();
	dmr_call_stats_t st;
	uint8_t lc[9], reply[9], other[9];
	unsigned frame = 1;

	mk_lc(lc, 0, 5555, 9997030);
	mk_lc(reply, 0, 5555, 9997004);
	mk_lc(other, 0, 6666, 9997005);
	c.listen.hear_all = true;
	setup(&c);
	dmr_call_reset_stats();
	dmr_call_expect(true, 5555, 9997030);
	// A target not heard before may be encrypted: its first superframe's LC would say so, and it can't be read
	for (int i = 0; i < 9; i++) {
		CHECK(sink_log.begins == (i > 5 ? 1u : 0u));
		rx_voice((uint8_t)(i % 6), 1, 0, DMR_SYNC_MS, &frame, NULL, false);
		run_ms(60);
	}
	CHECK(sink_log.begins == 1 && sink_log.frames == 12 && V()->caller.dst == 5555 && V()->caller.src == 9997030 &&
	      V()->caller.group && V()->caller.late_entry);
	for (int i = 3; i < 6; i++) {
		rx_voice((uint8_t)i, 1, 0, DMR_SYNC_MS, &frame, i == 5 ? lc : NULL, false);
		run_ms(60);
	}
	rx_header(lc, 1, 0, DMR_SYNC_MS, true);
	run_ms(60);
	CHECK(sink_log.begins == 1 && sink_log.ends == 1 && sink_log.frames == 21 && V()->state == DMR_CALL_STATE_IDLE);

	// Voice reported right behind the terminator is still that call's
	rx_voice(4, 1, 0, DMR_SYNC_MS, &frame, NULL, false);
	run_ms(60);
	rx_voice(5, 1, 0, DMR_SYNC_MS, &frame, NULL, false);
	run_ms(60);
	CHECK(sink_log.begins == 1);

	// A reply whose header was missed: the talker isn't known until its LC, which doesn't cut the voice
	run_ms(DMR_CALL_FADE_MS + 100);
	for (int i = 0; i < 6; i++) {
		rx_voice((uint8_t)i, 1, 0, DMR_SYNC_MS, &frame, i == 5 ? reply : NULL, false);
		run_ms(60);
		CHECK(i != 4 || (V()->caller.src == 0 && V()->caller.dst == 5555));
	}
	CHECK(sink_log.begins == 2 && sink_log.ends == 1 && V()->caller.src == 9997004);
	dmr_call_get_stats(&st);
	CHECK(st.rx_calls == 2);
	// Its terminator ends it
	rx_header(reply, 1, 0, DMR_SYNC_MS, true);
	run_ms(60);
	CHECK(V()->state == DMR_CALL_STATE_IDLE && sink_log.ends == 2);

	// No LC read at all: the terminator still ends the call
	run_ms(DMR_CALL_FADE_MS + 100);
	for (int i = 0; i < 4; i++) {
		rx_voice((uint8_t)i, 1, 0, DMR_SYNC_MS, &frame, NULL, false);
		run_ms(60);
	}
	rx_header(lc, 1, 0, DMR_SYNC_MS, true);
	run_ms(60);
	CHECK(sink_log.begins == 3 && V()->state == DMR_CALL_STATE_IDLE && sink_log.ends == 3);

	// Somebody else's call after all: a call of its own
	run_ms(DMR_CALL_FADE_MS + 100);
	for (int i = 0; i < 6; i++) {
		rx_voice((uint8_t)i, 1, 0, DMR_SYNC_MS, &frame, i == 5 ? other : NULL, false);
		run_ms(60);
	}
	CHECK(sink_log.begins == 5 && sink_log.ends == 4 && V()->caller.dst == 6666);

	// The target was just heard encrypted: the next call waits for its LC
	lc[2] = DMR_SVC_PRIVACY;
	setup(&c);
	dmr_call_expect(true, 5555, 9997030);
	rx_call(lc, 1, true, 0, 1, true, &frame);
	run_ms(DMR_CALL_FADE_MS + 100);
	unsigned begins = sink_log.begins;
	for (int i = 0; i < 5; i++) {
		rx_voice((uint8_t)i, 1, 0, DMR_SYNC_MS, &frame, NULL, false);
		run_ms(60);
	}
	CHECK(sink_log.begins == begins && V()->state == DMR_CALL_STATE_IDLE);

	// Joined in the middle of a superframe, or one burst of it missed: no LC at F says nothing, the next whole one does
	lc[2] = 0;
	static const uint8_t part[2][5] = { { 3, 4, 5, 0, 1 }, { 1, 2, 4, 5, 0 } };
	for (int k = 0; k < 2; k++) {
		setup(&c);
		dmr_call_expect(true, 5555, 9997030);
		for (int i = 0; i < 5; i++) {
			rx_voice(part[k][i], 1, 0, DMR_SYNC_MS, &frame, NULL, false);
			run_ms(i < 4 && part[k][i + 1] == (part[k][i] + 2) % 6 ? 120 : 60);
		}
		CHECK(sink_log.begins == 0);
		for (int i = k ? 1 : 2; i < 8; i++) {
			rx_voice((uint8_t)(i % 6), 1, 0, DMR_SYNC_MS, &frame, NULL, false);
			run_ms(60);
		}
		CHECK(sink_log.begins == 1);
	}

	// A PI header began the call: encrypted, whatever the last call to the target was
	{
		dmr_burst_t b = { .kind = DMR_BURST_PI_HEADER, .sync = DMR_SYNC_MS, .cc = 1, .crc_ok = true, .in_step = true,
				  .len = 12, .payload = { 0x21, 0x10, 1, 0xCD, 0x65, 0x54, 0xE0 } };
		uint16_t crc = (uint16_t)(fec_crc_ccitt(b.payload, 10) ^ DMR_CRC_MASK_PI);

		b.payload[10] = (uint8_t)(crc >> 8);
		b.payload[11] = (uint8_t)crc;
		setup(&c);
		dmr_call_expect(true, 5555, 9997030);
		rx_call(lc, 1, true, 0, 1, true, &frame);
		run_ms(DMR_CALL_FADE_MS + 100);
		CHECK(sink_log.begins == 1);
		sim_rx(&b);
		run_ms(60);
		for (int i = 0; i < 9; i++) {
			rx_voice((uint8_t)(i % 6), 1, 0, DMR_SYNC_MS, &frame, NULL, false);
			run_ms(60);
		}
		CHECK(sink_log.begins == 1);
		// ... but the one heard before the grant to another call says nothing of that call
		for (int k = 0; k < 2; k++) {
			setup(&c);
			dmr_call_expect(true, 5555, 9997030);
			sim_rx(&b);
			run_ms(60);
			dmr_call_configure(&c);
			dmr_call_expect(true, k ? 6666 : 5555, 9997030);
			run_ms(60);
			for (int i = 0; i < 9; i++) {
				rx_voice((uint8_t)(i % 6), 1, 0, DMR_SYNC_MS, &frame, NULL, false);
				run_ms(60);
			}
			CHECK(sink_log.begins == (unsigned)k);
		}
	}

	// A call that fades comes back without its LC, but not on another frequency with the same settings (a scan step)
	for (int k = 0; k < 2; k++) {
		setup(&c);
		rx_call(lc, 1, true, 0, 1, false, &frame);
		run_ms(DMR_CALL_FADE_MS + 100);
		if (k)
			dmr_call_moved();
		dmr_call_configure(&c);
		for (int i = 0; i < 5; i++) {
			rx_voice((uint8_t)i, 1, 0, DMR_SYNC_MS, &frame, NULL, false);
			run_ms(60);
		}
		CHECK(sink_log.begins == (k ? 1u : 2u));
	}

	// ... nor does a burst held before the change make a pair with one after it
	for (int k = 0; k < 2; k++) {
		setup(&c);
		rx_call(lc, 1, true, 0, 1, false, &frame);
		run_ms(DMR_CALL_FADE_MS + 100);
		rx_voice(1, 1, 0, DMR_SYNC_MS, &frame, NULL, false);
		run_ms(60);
		if (k)
			dmr_call_moved();
		dmr_call_configure(&c);
		rx_voice(2, 1, 0, DMR_SYNC_MS, &frame, NULL, false);
		run_ms(60);
		CHECK(sink_log.begins == (k ? 1u : 2u));
	}

	// Digital monitor on: another color code's voice is not the call that faded
	c.listen.any_cc = true;
	for (int cc = 1; cc < 6; cc += 4) {
		setup(&c);
		rx_call(lc, 1, true, 0, 1, false, &frame);
		run_ms(DMR_CALL_FADE_MS + 100);
		for (int i = 1; i < 5; i++) {
			rx_voice((uint8_t)i, (uint8_t)cc, 0, DMR_SYNC_MS, &frame, NULL, false);
			run_ms(60);
		}
		CHECK(sink_log.begins == (cc == 1 ? 2u : 1u));
	}
	c.listen.any_cc = false;

	// The LC of a call to the granted target fails its checksum and says it is encrypted: never played as clear
	for (int k = 0; k < 2; k++) {
		setup(&c);
		dmr_call_expect(true, 5555, 9997030);
		for (int i = 0; i < 12; i++) {
			dmr_burst_t b = { .kind = DMR_BURST_VOICE, .voice_index = (uint8_t)(i % 6), .sync = DMR_SYNC_MS, .cc = 1,
					  .crc_ok = true, .in_step = true, .len = 27, .lc_bad = i % 6 == 5 };

			memcpy(b.lc, lc, 9);
			b.lc[2] = k ? DMR_SVC_PRIVACY : 0;
			sim_rx(&b);
			run_ms(60);
		}
		CHECK((sink_log.frames > 0) == (k == 0));
		// Its own LC settles whether it is
		CHECK(V()->caller.encrypted == (k == 1));
		rx_voice(5, 1, 0, DMR_SYNC_MS, &frame, lc, false);
		run_ms(60);
		CHECK(sink_log.frames > 0 && !V()->caller.encrypted);
	}

	// ... nor for longer than a superframe on a target last heard in the clear, which plays at once
	setup(&c);
	dmr_call_expect(true, 5555, 9997030);
	rx_call(lc, 1, true, 0, 1, true, &frame);
	run_ms(DMR_CALL_FADE_MS + 100);
	unsigned frames = 0;
	for (int i = 0; i < 12; i++) {
		dmr_burst_t b = { .kind = DMR_BURST_VOICE, .voice_index = (uint8_t)(i % 6), .sync = DMR_SYNC_MS, .cc = 1,
				  .crc_ok = true, .in_step = true, .len = 27, .lc_bad = i % 6 == 5 };

		if (i == 5)
			frames = sink_log.frames;
		memcpy(b.lc, lc, 9);
		b.lc[2] = DMR_SVC_PRIVACY;
		sim_rx(&b);
		run_ms(60);
	}
	CHECK(sink_log.begins == 2 && sink_log.frames == frames && V()->caller.encrypted);

	// No LC read before the terminator: the call is logged under the talker the terminator names
	setup(&c);
	dmr_call_expect(true, 5555, 9997030);
	rx_call(lc, 1, true, 0, 1, true, &frame);
	run_ms(DMR_CALL_FADE_MS + 100);
	for (int i = 0; i < 4; i++) {
		rx_voice((uint8_t)i, 1, 0, DMR_SYNC_MS, &frame, NULL, false);
		run_ms(60);
	}
	CHECK(V()->caller.src == 0);
	rx_header(reply, 1, 0, DMR_SYNC_MS, true);
	run_ms(60);
	CHECK(V()->state == DMR_CALL_STATE_IDLE && V()->last_heard.src == 9997004);

	// A private call: the party the grant named is the only other talker, in every over
	uint8_t priv[9];
	mk_lc(priv, 3, OWN_ID, 9997030);
	setup(&c);
	dmr_call_expect(false, OWN_ID, 9997030);
	rx_call(priv, 1, true, 0, 1, true, &frame);
	run_ms(DMR_CALL_FADE_MS + 100);
	for (int i = 0; i < 4; i++) {
		rx_voice((uint8_t)i, 1, 0, DMR_SYNC_MS, &frame, NULL, false);
		run_ms(60);
	}
	CHECK(sink_log.begins == 2 && V()->caller.src == 9997030 && !V()->caller.group);

	// Another channel: nothing is expected there
	setup(&c);
	begins = sink_log.begins;
	c.cc = 2;
	dmr_call_configure(&c);
	run_ms(DMR_CALL_FADE_MS + 100);
	for (int i = 0; i < 5; i++) {
		rx_voice((uint8_t)i, 2, 0, DMR_SYNC_MS, &frame, NULL, false);
		run_ms(60);
	}
	CHECK(sink_log.begins == begins);
}

// The all-zero LC (it passes the embedded LC's checksum) is no new talker and starts no call: the caller stays, and the
// call's own terminator still ends it through a repeater
static void test_null_embedded_lc(void)
{
	dmr_call_config_t c = base_cfg();
	uint8_t lc[9], zero[9] = { 0 };
	unsigned frame = 1;

	c.rmo = true;
	setup(&c);
	mk_lc(lc, DMR_FLCO_GROUP_VOICE, TG_LIST, 9997030);
	rx_call(lc, 1, true, 0, 1, false, &frame);
	CHECK(V()->state == DMR_CALL_STATE_RX && V()->caller.src == 9997030 && !V()->caller.late_entry);
	rx_call(zero, 1, false, 0, 2, false, &frame);
	CHECK(V()->state == DMR_CALL_STATE_RX && V()->caller.src == 9997030 && V()->caller.dst == TG_LIST);
	CHECK(!V()->caller.late_entry && sink_log.begins == 1);
	rx_header(lc, 1, 0, DMR_SYNC_MS, true);
	run_ms(20);
	CHECK(V()->state == DMR_CALL_STATE_IDLE && sink_log.ends == 1);

	// Voice with only that LC: no call to 0
	setup(&c);
	run_ms(1000);
	rx_call(zero, 1, false, 0, 2, false, &frame);
	CHECK(sink_log.begins == 0 && V()->state == DMR_CALL_STATE_IDLE);
}

static void test_late_entry(void)
{
	dmr_call_config_t c = base_cfg();
	uint8_t lc[9], other[9];
	unsigned frame = 1;

	// Joined at burst C, no header: the call starts at F with the embedded LC, audio from F on
	setup(&c);
	mk_lc(lc, 0, TG_TALK, 9997030);
	rx_call(lc, 1, false, 2, 1, false, &frame);
	CHECK(sink_log.begins == 1 && sink_log.caller.late_entry && sink_log.caller.src == 9997030);
	CHECK(sink_log.frames == 3 && sink_log.seq[0] == 10);	// C, D, E were frames 1-9
	rx_call(lc, 1, false, 0, 1, true, &frame);
	CHECK(sink_log.frames == 21 && sink_log.losts == 0 && sink_log.ends == 1);

	// A lone burst with an LC (noise, a stray) starts nothing
	setup(&c);
	rx_voice(5, 1, 0, DMR_SYNC_MS, &frame, lc, false);
	run_ms(60);
	CHECK(sink_log.begins == 0 && V()->state == DMR_CALL_STATE_IDLE);
	run_ms(500);

	// The LC with the first burst heard (the HR_C7000 reports voice only once it has the LC): held, and the call starts
	// at the next burst with both played (HIL 2026-10-15: dropping it cost a superframe, 13 bursts instead of 18)
	setup(&c);
	unsigned first = frame;
	rx_voice(0, 1, 0, DMR_SYNC_MS, &frame, lc, false);
	run_ms(60);
	CHECK(sink_log.begins == 0);
	rx_voice(1, 1, 0, DMR_SYNC_MS, &frame, NULL, false);
	run_ms(60);
	CHECK(sink_log.begins == 1 && sink_log.caller.late_entry && sink_log.caller.src == 9997030);
	CHECK(sink_log.frames == 6 && sink_log.seq[0] == (uint8_t)first && sink_log.losts == 0);
	run_ms(500);

	// ... but not when the next burst isn't the one after it (a stray, then another): nothing starts
	setup(&c);
	rx_voice(0, 1, 0, DMR_SYNC_MS, &frame, lc, false);
	run_ms(60);
	rx_voice(3, 1, 0, DMR_SYNC_MS, &frame, NULL, false);
	run_ms(60);
	rx_voice(4, 1, 0, DMR_SYNC_MS, &frame, NULL, false);
	run_ms(60);
	CHECK(sink_log.begins == 0 && V()->state == DMR_CALL_STATE_IDLE);
	run_ms(500);

	// The next call without a header and with the same LC as the last one (the same talker again): taken at its first
	// complete embedded LC. A sticky LC buffer is the driver's to filter (lc_valid is this reception's LC); the stack
	// used to wait for a second superframe on top (HIL 2026-10-10: a late entry lost a superframe more)
	setup(&c);
	rx_call(lc, 1, true, 0, 1, true, &frame);
	CHECK(sink_log.begins == 1);
	run_ms(1000);
	rx_call(lc, 1, false, 0, 1, false, &frame);
	CHECK(sink_log.begins == 2 && V()->caller.late_entry && V()->state != DMR_CALL_STATE_IDLE);
	rx_call(lc, 1, false, 0, 1, false, &frame);
	CHECK(sink_log.begins == 2);
	rx_header(lc, 1, 0, DMR_SYNC_MS, true);
	run_ms(500);

	// A different LC than the stale one is taken at the first superframe
	mk_lc(other, 0, TG_LIST, 9997004);
	rx_call(other, 1, false, 0, 1, false, &frame);
	CHECK(sink_log.begins == 3 && V()->caller.src == 9997004);

	// New talker on the same call without a header (repeater): caller follows the embedded LC
	mk_lc(lc, 0, TG_LIST, 9997005);
	rx_call(lc, 1, false, 0, 1, false, &frame);
	CHECK(sink_log.begins == 4 && V()->caller.src == 9997005 && V()->phase == DMR_CALL_PHASE_RX_VOICE);
	// ... and to a TG we don't listen to: playing stops
	mk_lc(lc, 0, 5555, 9997005);
	rx_call(lc, 1, false, 0, 1, false, &frame);
	CHECK(V()->phase == DMR_CALL_PHASE_RX_BUSY && sink_log.ends == 4);
}

static void test_dmo_other_slot_late_entry(void)
{
	dmr_call_config_t c = base_cfg();
	uint8_t lc[9];
	unsigned frame = 1;

	setup(&c);
	mk_lc(lc, 0, 4444, 9997030);
	rx_header(lc, 1, 2, DMR_SYNC_TS2, false);
	run_ms(60);
	for (int i = 0; i < 6; i++) {
		rx_voice((uint8_t)i, 1, 2, DMR_SYNC_TS2, &frame, i == 5 ? lc : NULL, false);
		run_ms(60);
	}
	CHECK(V()->state == DMR_CALL_STATE_IDLE && sink_log.begins == 0);
}

static void test_dmo_slot_label_flip(void)
{
	dmr_call_config_t c = base_cfg();
	dmr_call_stats_t st;
	uint8_t lc[9];
	unsigned frame = 1, other_frame = 200;

	setup(&c);
	dmr_call_reset_stats();
	mk_lc(lc, 0, TG_TALK, 9997030);
	rx_header_at(lc, 1, 1, DMR_SYNC_TS1, false, 100);
	run_ms(60);
	for (int i = 0; i < 4; i++) {
		rx_voice_at((uint8_t)i, 1, 1, DMR_SYNC_TS1, &frame, NULL, false, (uint32_t)(102 + 2 * i));
		run_ms(60);
	}
	// A burst between the call's physical slots is not its next burst, even when its modem label still matches.
	rx_voice_at(4, 1, 1, DMR_SYNC_TS1, &other_frame, NULL, false, 109);
	run_ms(30);
	for (int i = 4; i < 6; i++) {
		rx_voice_at((uint8_t)i, 1, 2, DMR_SYNC_TS1, &frame, i == 5 ? lc : NULL, false,
			    (uint32_t)(102 + 2 * i));
		run_ms(60);
	}
	rx_header_at(lc, 1, 2, DMR_SYNC_TS1, true, 114);
	run_ms(60);
	dmr_call_get_stats(&st);
	CHECK(sink_log.begins == 1 && sink_log.frames == 18 && sink_log.ends == 1);
	CHECK(sink_log.seq[12] == 13 && sink_log.seq[17] == 18 && st.rx_ts_dropped == 1);
	CHECK(V()->state == DMR_CALL_STATE_IDLE);
}

// Through a repeater, a slot change mid-call onto another call (HIL test_outbound_voice_slot_change_other_call): the
// receiver restarts, and until the TC locks again the modem numbers no slot, so both slots' bursts come with ts 0. The
// LC of the call on our slot (TS2) came with a TS1 burst. That burst set the call's phase, so TS2's own bursts were
// dropped as the other slot's until the call faded, and it came back as resumed a superframe later
static void test_rmo_phase_from_unnumbered_burst(void)
{
	dmr_call_config_t c = base_cfg();
	dmr_call_stats_t st;
	uint8_t lc[9];
	unsigned frame = 1, other = 500;

	c.rmo = true;
	c.ts = 2;
	setup(&c);
	dmr_call_reset_stats();
	mk_lc(lc, 0, TG_TALK, 9997030);
	// TS2's C, then TS1's D with TS2's call's LC, both with no slot number (TS2 on even slot counters)
	rx_voice_at(2, 1, 0, DMR_SYNC_NONE, &frame, NULL, false, 100);
	run_ms(30);
	rx_voice_at(3, 1, 0, DMR_SYNC_NONE, &other, lc, false, 101);
	run_ms(30);
	CHECK(V()->state == DMR_CALL_STATE_RX && sink_log.begins == 1);
	// The TC locked: TS2's bursts numbered, TS1's closed off by the modem
	for (int k = 0; k < 16; k++) {
		uint8_t i = (uint8_t)((3 + k) % 6);
		rx_voice_at(i, 1, 2, i == 0 ? DMR_SYNC_BS : DMR_SYNC_NONE, &frame, i == 5 ? lc : NULL, false,
			    (uint32_t)(102 + 2 * k));
		run_ms(60);
	}
	dmr_call_get_stats(&st);
	printf("# slot change, phase from an unnumbered burst: dropped %u, faded %u, resumed %u, %u frames\n",
	       (unsigned)st.rx_ts_dropped, (unsigned)st.rx_end_fade, (unsigned)st.rx_calls_resumed, sink_log.frames);
	CHECK(st.rx_ts_dropped == 0 && st.rx_end_fade == 0 && st.rx_calls_resumed == 0 && st.rx_calls == 1);
	CHECK(sink_log.begins == 1 && sink_log.frames >= 3u * 16u);
}

static void test_alias_and_privacy(void)
{
	dmr_call_config_t c = base_cfg();
	uint8_t lc[9], ta[4][9];
	unsigned frame = 1;
	int n = mk_alias("Q0TEST Charlie", DMR_TA_ISO8, ta);

	setup(&c);
	mk_lc(lc, 0, TG_TALK, 9997030);
	rx_call(lc, 1, true, 0, 1, false, &frame);
	// Talker alias in the following superframes' embedded LC (instead of the voice LC)
	for (int sf = 0; sf < n; sf++)
		for (int i = 0; i < 6; i++) {
			rx_voice((uint8_t)i, 1, 0, DMR_SYNC_MS, &frame, i == 5 ? ta[sf] : NULL, false);
			run_ms(60);
		}
	CHECK(strcmp(V()->caller.alias, "Q0TEST Charlie") == 0 && V()->caller.alias_complete);
	CHECK(V()->caller.src == 9997030 && sink_log.begins == 1);
	rx_header(lc, 1, 0, DMR_SYNC_MS, true);
	run_ms(20);
	CHECK(strcmp(V()->last_heard.alias, "Q0TEST Charlie") == 0);

	// The privacy service option and no key: shown as encrypted, never played
	setup(&c);
	lc[2] = DMR_SVC_PRIVACY;
	rx_header(lc, 1, 0, DMR_SYNC_MS, false);
	run_ms(60);
	for (int i = 0; i < 6; i++) {
		rx_voice((uint8_t)i, 1, 0, DMR_SYNC_MS, &frame, NULL, false);
		run_ms(60);
	}
	CHECK(sink_log.begins == 1 && sink_log.frames == 0 && sink_log.losts == 18 && V()->caller.encrypted);
}

static unsigned privacy_calls;
static void privacy_xor(uint8_t v[27], uint8_t index, bool tx, void *ctx)
{
	(void)ctx;
	(void)tx;
	privacy_calls++;
	for (int i = 0; i < 27; i++)
		v[i] ^= (uint8_t)(0x10 + index);
}

static void check_burst_f(uint32_t want);

static void test_privacy_hook(void)
{
	dmr_call_config_t c = base_cfg();
	uint8_t lc[9];
	unsigned frame = 1;

	c.privacy = privacy_xor;
	c.tx_fid = 0x10;
	c.tx_svc = DMR_SVC_PRIVACY;
	setup(&c);
	mk_lc(lc, 0, TG_TALK, 9997030);
	lc[2] = DMR_SVC_PRIVACY;
	rx_header(lc, 1, 0, DMR_SYNC_MS, false);
	run_ms(60);
	rx_voice(0, 1, 0, DMR_SYNC_MS, &frame, NULL, true);
	run_ms(60);
	CHECK(sink_log.frames == 3 && sink_log.first[0] == (1 ^ 0x10) && privacy_calls == 1);

	setup(&c);
	privacy_calls = 0;
	dmr_call_ptt(true);
	run_ms(500);
	dmr_call_ptt(false);
	run_ms(600);
	CHECK(sim.air[0].payload[0] == 0 && sim.air[0].payload[1] == 0x10 && sim.air[0].payload[2] == DMR_SVC_PRIVACY);
	CHECK(sim.air[3].kind == DMR_BURST_VOICE && sim.air[3].payload[9] == (2 ^ 0x10));
	CHECK(privacy_calls > 0);
	check_burst_f(0);	// no late-entry key: a receiver would take the call for one with a PI header
}

// A call's superframes with the EMB PI bit set on the bursts in pi_mask (bit i: burst i), the embedded LC on F
static void rx_superframes_pi(const uint8_t lc[9], int superframes, uint8_t pi_mask, unsigned *frame)
{
	for (int sf = 0; sf < superframes; sf++)
		for (int i = 0; i < 6; i++) {
			rx_voice((uint8_t)i, 1, 0, DMR_SYNC_MS, frame, i == 5 ? lc : NULL, ((pi_mask >> i) & 1u) != 0);
			run_ms(60);
		}
}

// The EMB PI bit is the pre-emption and power control indicator (ETSI TS 102 361-1 9.3.2, 6.4.2): set, burst F's
// embedded field is a reverse channel a repeater sends, not privacy. A clear call with it is played whole; privacy
// comes from the service options and PI headers only
static void test_emb_pi_not_privacy(void)
{
	dmr_call_config_t c = base_cfg();
	dmr_call_stats_t st;
	uint8_t lc[9];
	unsigned frame = 1;

	mk_lc(lc, 0, TG_TALK, 9997030);
	// Repeater RC in every burst F, and the bit on B-F (offset timing): every frame played, never encrypted
	for (int k = 0; k < 2; k++) {
		setup(&c);
		rx_call(lc, 1, true, 0, 0, false, &frame);
		rx_superframes_pi(lc, 2, k == 0 ? 0x20 : 0x3E, &frame);
		dmr_call_get_stats(&st);
		CHECK(sink_log.frames == 36 && sink_log.losts == 0 && !V()->caller.encrypted);
		CHECK(st.rx_enc_dropped == 0 && st.rx_encrypted_calls == 0);
		rx_header(lc, 1, 0, DMR_SYNC_MS, true);
		run_ms(500);
	}

	// Late entry (header missed) into a clear call with RC on F: played from the first embedded LC onward
	setup(&c);
	rx_superframes_pi(lc, 2, 0x20, &frame);
	dmr_call_get_stats(&st);
	CHECK(sink_log.begins == 1 && sink_log.caller.late_entry && !V()->caller.encrypted);
	CHECK(sink_log.frames == 21 && st.rx_enc_dropped == 0);
	rx_header(lc, 1, 0, DMR_SYNC_MS, true);
	run_ms(500);

	// An encrypted call (privacy service option) with the bit clear, as on air: not played without a key, by its
	// header and by late entry, where nothing is played before the embedded LC that says so
	uint8_t enc[9];

	memcpy(enc, lc, sizeof(enc));
	enc[2] = DMR_SVC_PRIVACY;
	for (int late = 0; late < 2; late++) {
		setup(&c);
		if (!late)
			rx_call(enc, 1, true, 0, 0, false, &frame);
		rx_superframes_pi(enc, 2, 0, &frame);
		dmr_call_get_stats(&st);
		CHECK(sink_log.frames == 0 && V()->caller.encrypted && st.rx_encrypted_calls == 1);
		CHECK(st.rx_enc_dropped == (late ? 7u : 12u));
		rx_header(enc, 1, 0, DMR_SYNC_MS, true);
		run_ms(500);
	}
}

// An emergency call (docs/spec/dmr-emergency.md 3): the emergency service option in the voice LC headers, the embedded
// LC and the terminator, sent with impolite access as the radio core sets it in emergency
static void test_emergency_tx(void)
{
	dmr_call_config_t c = base_cfg();
	c.tx_svc = DMR_SVC_EMERGENCY;
	c.access = DMR_ACCESS_IMPOLITE;
	setup(&c);
	dmr_call_ptt(true);
	run_ms(500);
	dmr_call_ptt(false);
	run_ms(600);
	int headers = 0, terminators = 0;
	for (unsigned i = 0; i < sim.air_count; i++) {
		if (sim.air[i].kind == DMR_BURST_VOICE_LC_HEADER) {
			headers++;
			CHECK(sim.air[i].payload[0] == DMR_FLCO_GROUP_VOICE && sim.air[i].payload[2] == DMR_SVC_EMERGENCY);
		} else if (sim.air[i].kind == DMR_BURST_TERMINATOR_LC) {
			terminators++;
			CHECK(sim.air[i].payload[2] == DMR_SVC_EMERGENCY);
		}
	}
	CHECK(headers == DMR_CALL_TX_HEADERS && terminators == 1);
	CHECK(sim.emb_lc_set && sim.emb_lc[2] == DMR_SVC_EMERGENCY);
	CHECK(sim.last_access == DMR_ACCESS_IMPOLITE);
}

static void test_impolite_over_call(void)
{
	dmr_call_config_t c = base_cfg();
	uint8_t lc[9];
	unsigned frame = 1;

	c.access = DMR_ACCESS_IMPOLITE;
	setup(&c);
	mk_lc(lc, 0, TG_LIST, 9997030);
	rx_call(lc, 1, true, 0, 1, false, &frame);
	CHECK(V()->phase == DMR_CALL_PHASE_RX_VOICE);
	dmr_call_ptt(true);
	run_ms(20);
	// Keyed over the call: it ends here, and the reply goes to its TG
	CHECK(V()->phase == DMR_CALL_PHASE_TX_VOICE && sink_log.ends == 1);
	CHECK(V()->caller.dst == TG_LIST && sim.last_timing == DMR_TIMING_ALIGNED);
	// Bursts heard while we transmit are ignored
	rx_voice(0, 1, 0, DMR_SYNC_MS, &frame, NULL, false);
	run_ms(20);
	CHECK(sink_log.frames == 18 && V()->state == DMR_CALL_STATE_TX);
	dmr_call_ptt(false);
	run_ms(600);
	CHECK(V()->state == DMR_CALL_STATE_IDLE);

	// Polite with a wait: keys once the call ends
	c.access = DMR_ACCESS_POLITE_CC;
	c.access_wait_ms = 2000;
	setup(&c);
	rx_call(lc, 1, true, 0, 1, false, &frame);
	dmr_call_ptt(true);
	run_ms(100);
	CHECK(V()->phase == DMR_CALL_PHASE_TX_ACCESS && V()->state == DMR_CALL_STATE_RX && sim.tx_begins == 0);
	rx_header(lc, 1, 0, DMR_SYNC_MS, true);
	run_ms(30);
	CHECK(V()->phase == DMR_CALL_PHASE_TX_VOICE && sim.tx_begins == 1);
	dmr_call_ptt(false);
	run_ms(600);
}

// TS 102 361-1 5.2.1.6 and 5.2.2.1.4: in direct mode, own-CC data counts even with no open voice call
static void test_dmo_polite_own_cc_data(void)
{
	dmr_call_config_t c = base_cfg();
	dmr_burst_t b = { .kind = DMR_BURST_CSBK, .sync = DMR_SYNC_MS, .cc = 1, .ts = 1,
			  .crc_ok = true, .in_step = true, .len = 12 };

	c.access = DMR_ACCESS_POLITE_CC;
	c.access_wait_ms = 200;
	setup(&c);
	sim_rx(&b);
	run_ms(20);
	dmr_call_ptt(true);
	run_ms(50);
	CHECK(sim.tx_begins == 0 && sim.air_count == 0);
	CHECK(V()->phase == DMR_CALL_PHASE_TX_ACCESS);
	run_ms(DMR_CALL_LBT_DMO_MS);
	CHECK(sim.tx_begins == 1 && air_of(DMR_BURST_VOICE_LC_HEADER) > 0);
	dmr_call_ptt(false);
	run_ms(600);

	// Receiving other color codes for digital monitor must not make them count as our own
	c.listen.any_cc = true;
	setup(&c);
	b.cc = 2;
	sim_rx(&b);
	run_ms(20);
	dmr_call_ptt(true);
	run_ms(50);
	CHECK(sim.tx_begins == 1 && air_of(DMR_BURST_VOICE_LC_HEADER) > 0);
	dmr_call_ptt(false);
	run_ms(600);
}

// Through a repeater, bursts of two talkers interleaved: a on slot ts_a, b (may be NULL) on the other, 30 ms apart
static void rx_two_slots(const uint8_t a[9], uint8_t cc_a, int8_t ts_a, const uint8_t *b, unsigned *frame)
{
	int8_t ts_b = ts_a == 1 ? 2 : 1;

	for (int h = 0; h < 3; h++) {
		rx_header(a, cc_a, ts_a, DMR_SYNC_BS, false);
		run_ms(30);
		if (b)
			rx_header(b, 1, ts_b, DMR_SYNC_BS, false);
		run_ms(30);
	}
	for (int i = 0; i < 6; i++) {
		rx_voice((uint8_t)i, cc_a, ts_a, DMR_SYNC_BS, frame, i == 5 ? a : NULL, false);
		run_ms(30);
		if (b)
			rx_voice((uint8_t)i, 1, ts_b, DMR_SYNC_BS, frame, i == 5 ? b : NULL, false);
		run_ms(30);
	}
}

// Digital monitor through a repeater: either slot and any color code, one call at a time; PTT keeps the channel's
static void test_monitor_both_slots(void)
{
	dmr_call_config_t c = base_cfg();
	dmr_call_stats_t st;
	uint8_t lc[9], other[9];
	unsigned frame = 1;

	c.rmo = true;
	c.listen.hear_all = true;
	mk_lc(lc, 0, 3100, 3101001);
	mk_lc(other, 0, 91, 3101002);

	// Hear all alone: the other slot is dropped, the modem keeps to ours
	setup(&c);
	CHECK(sim.locked_ts == 1 && sim.cc_filter == 1);
	rx_two_slots(lc, 1, 2, NULL, &frame);
	dmr_call_get_stats(&st);
	CHECK(sink_log.begins == 0 && st.rx_ts_dropped > 0);

	// Both slots and any color code: a call on slot 2, CC 5 plays and is shown as such
	c.listen.both_ts = c.listen.any_cc = true;
	setup(&c);
	CHECK(sim.locked_ts == 0 && sim.cc_filter == -1);
	rx_two_slots(lc, 5, 2, NULL, &frame);
	CHECK(sink_log.begins == 1 && V()->state == DMR_CALL_STATE_RX && V()->caller.src == 3101001);
	CHECK(V()->rx_ts == 2 && V()->rx_cc == 5 && V()->ts == 1 && V()->cc == 1);

	// Monitor off during it: the call ends, and the voice the modem still passes with no LC isn't taken for it
	for (int k = 0; k < 2; k++) {
		setup(&c);
		rx_two_slots(lc, 5, k ? 1 : 2, NULL, &frame);
		CHECK(sink_log.begins == 1 && V()->state == DMR_CALL_STATE_RX);
		dmr_call_config_t off = c;
		off.listen.both_ts = off.listen.any_cc = false;
		dmr_call_configure(&off);
		CHECK(sink_log.ends == 1);
		for (int i = 0; i < 12; i++) {
			rx_voice((uint8_t)(i % 6), 1, 1, DMR_SYNC_BS, &frame, NULL, false);
			run_ms(60);
		}
		CHECK(sink_log.begins == 1 && V()->state != DMR_CALL_STATE_RX);
	}

	// The first call heard keeps the voice: a talker starting on slot 1 meanwhile doesn't take over
	setup(&c);
	rx_two_slots(lc, 1, 2, other, &frame);
	dmr_call_get_stats(&st);
	CHECK(sink_log.begins == 1 && V()->caller.src == 3101001 && V()->rx_ts == 2 && st.rx_ts_dropped > 0);

	// Monitor off: back to our slot and color code
	c.listen.both_ts = c.listen.any_cc = false;
	dmr_call_configure(&c);
	CHECK(sim.locked_ts == 1 && sim.cc_filter == 1);

	// Monitor on during a call heard as not ours: it plays at once, not cut and found again by late entry
	uint8_t tg[9];

	mk_lc(tg, 0, 4444, 3101003);
	c.listen.hear_all = false;
	setup(&c);
	rx_two_slots(tg, 1, 1, NULL, &frame);
	CHECK(V()->phase == DMR_CALL_PHASE_RX_BUSY && sink_log.begins == 0);
	c.listen.hear_all = c.listen.both_ts = c.listen.any_cc = true;
	dmr_call_configure(&c);
	run_ms(30);
	CHECK(V()->phase == DMR_CALL_PHASE_RX_VOICE && sink_log.begins == 1 && sink_log.ends == 0);
	CHECK(sim.locked_ts == 0 && sim.cc_filter == -1);
	// ... and monitor off after it keeps its reply window
	rx_header(tg, 1, 1, DMR_SYNC_BS, true);
	run_ms(30);
	CHECK(V()->reply_active && V()->tx_target.id == 4444);
	c.listen.hear_all = c.listen.both_ts = c.listen.any_cc = false;
	dmr_call_configure(&c);
	CHECK(V()->reply_active && V()->tx_target.id == 4444 && sim.locked_ts == 1);

	// Late entry with both slots busy: a burst held with its LC on one slot never pairs with the other slot's next
	c.listen.hear_all = c.listen.both_ts = c.listen.any_cc = true;
	setup(&c);
	rx_voice(2, 1, 1, DMR_SYNC_BS, &frame, lc, false);
	run_ms(30);
	rx_voice(3, 1, 2, DMR_SYNC_BS, &frame, NULL, false);
	run_ms(30);
	CHECK(V()->state == DMR_CALL_STATE_IDLE && sink_log.begins == 0);
	rx_voice(3, 1, 1, DMR_SYNC_BS, &frame, NULL, false);
	run_ms(30);
	CHECK(V()->state == DMR_CALL_STATE_RX && V()->rx_ts == 1 && sink_log.begins == 1);

	// Late entry at burst A, whose color code the modem reports is junk: the call's code comes from B-F. Simplex
	// without TDMA direct mode sync: the slot the modem gives is not known
	c = base_cfg();
	c.listen.hear_all = c.listen.both_ts = c.listen.any_cc = true;
	setup(&c);
	rx_voice(4, 5, 2, DMR_SYNC_MS, &frame, NULL, false);
	run_ms(60);
	rx_voice(5, 5, 2, DMR_SYNC_MS, &frame, NULL, false);
	run_ms(60);
	rx_voice(0, 9, 2, DMR_SYNC_MS, &frame, lc, false);
	run_ms(60);
	CHECK(V()->state == DMR_CALL_STATE_RX && V()->rx_cc == c.cc && V()->rx_ts == 0);
	rx_voice(1, 5, 2, DMR_SYNC_MS, &frame, NULL, false);
	run_ms(60);
	CHECK(V()->rx_cc == 5 && V()->rx_ts == 0);
}

static void test_modem_color_code(void)
{
	// The channel's TX code survives each reason for listening beyond it, on start and reconfigure.
	for (int mode = 0; mode < 4; mode++) {
		dmr_call_config_t c = base_cfg();
		c.listen.hear_all = mode == 0;
		c.listen.any_cc = mode == 1;
		if (mode == 2)
			c.access = DMR_ACCESS_POLITE_ALL;
		if (mode == 3) {
			c.sfr_user = true;
			c.cc2 = 5;
		}
		setup(&c);
		CHECK(sim.cfg.cc == 1 && sim.cc_filter == (mode == 0 ? 1 : -1));
		c.cc = 3;
		dmr_call_configure(&c);
		CHECK(sim.cfg.cc == 3 && sim.cc_filter == (mode == 0 ? 3 : -1));
		dmr_call_stop();
		CHECK(dmr_call_start());
		CHECK(sim.cfg.cc == 3 && sim.cc_filter == (mode == 0 ? 3 : -1));
		c = base_cfg();
		dmr_call_configure(&c);
		CHECK(sim.cfg.cc == 1 && sim.cc_filter == 1);
		dmr_call_stop();
	}
}

static void test_reconfigure(void)
{
	dmr_call_config_t c = base_cfg();
	uint8_t lc[9];
	unsigned frame = 1;

	setup(&c);
	mk_lc(lc, 0, TG_TALK, 9997030);
	rx_call(lc, 1, true, 0, 1, false, &frame);
	CHECK(V()->state == DMR_CALL_STATE_RX);
	c.cc = 3;
	dmr_call_configure(&c);
	run_ms(10);
	CHECK(V()->state == DMR_CALL_STATE_IDLE && sink_log.ends == 1 && sim.cc_filter == 3 && V()->cc == 3);
	c.listen.any_cc = true;
	dmr_call_configure(&c);
	CHECK(sim.cc_filter == -1);
	rx_call(lc, 7, true, 0, 1, false, &frame);
	CHECK(V()->state == DMR_CALL_STATE_RX && V()->rx_cc == 7 && V()->cc == 3);	// the channel's stays for PTT

	dmr_call_stop();
	CHECK(!sim.started);
	dmr_call_ptt(true);
	run_ms(20);
	CHECK(V()->tx_error == DMR_TX_ERR_NO_MODEM && V()->phase == DMR_CALL_PHASE_TX_DENIED);
	dmr_call_ptt(false);
	run_ms(20);
}

// ---------------------------------------------------------------------------------------------------------------
// Voice call features: talker alias TX, PI headers, emergency, private calls and their reply window, basic privacy

// The embedded LC of every whole superframe on air, in order (reassembled from the B-E fragments)
static int air_superframe_lcs(uint8_t out[][9], int max)
{
	dmr_emb_rx_t rx;
	int n = 0;

	dmr_emb_rx_reset(&rx);
	for (unsigned i = 0; i < sim.air_count && n < max; i++) {
		sim_air_t *a = &sim.air[i];

		if (a->kind == DMR_BURST_VOICE && a->voice_index >= 1 && a->voice_index <= 4 &&
		    dmr_emb_rx_push(&rx, a->emb, a->lcss, out[n]))
			n++;
	}
	return n;
}

// Superframe k of an over: -1 the voice LC, else the rotation LC it carries (talker alias LCs, then GPS Info)
static int tx_rot_at(int k, int rot_n)
{
	int r = k - DMR_CALL_TX_ALIAS_LEAD_SF;

	return r >= 0 && (r & 1) == 0 ? (r / 2) % rot_n : -1;
}

static void test_tx_alias(void)
{
	dmr_call_config_t c = base_cfg();
	uint8_t lc[9], ta[4][9], got[16][9];
	dmr_call_stats_t st;

	strcpy(c.tx_alias, "Q0TEST Charlie");	// ISO 8-bit: header and two blocks
	c.tx_alias_format = DMR_TA_ISO8;
	setup(&c);
	int n = dmr_ta_encode(c.tx_alias, DMR_TA_ISO8, ta);
	CHECK(n == 3);
	dmr_call_ptt(true);
	run_ms(360 * 12);
	dmr_call_ptt(false);
	run_ms(1200);
	mk_lc(lc, 0, TG_TALK, OWN_ID);
	int sfs = air_superframe_lcs(got, 16);
	CHECK(sfs >= 12);
	// The lead (LC, LC, LC), then header, LC, block 1, LC, block 2, LC, header ...
	int alias_sfs = 0;
	for (int k = 0; k < sfs; k++) {
		int r = tx_rot_at(k, n);
		const uint8_t *want = r >= 0 ? ta[r] : lc;

		alias_sfs += want != lc;
		CHECK(memcmp(got[k], want, 9) == 0);
	}
	// An independent receiver (the stack's own decoder) gets the text back
	dmr_ta_t rx;
	dmr_ta_reset(&rx);
	for (int k = 0; k < sfs; k++)
		if ((got[k][0] & 0x3F) != DMR_FLCO_GROUP_VOICE)
			dmr_ta_push(&rx, got[k]);
	CHECK(rx.complete && strcmp(rx.text, "Q0TEST Charlie") == 0);
	dmr_call_get_stats(&st);
	CHECK(st.tx_alias_lcs == (uint32_t)alias_sfs);

	// 7-bit, the longest alias: header and three blocks
	n = dmr_ta_encode("ABCDEFGHIJKLMNOPQRSTUVWXYZ01234567", DMR_TA_7BIT, ta);
	dmr_ta_reset(&rx);
	for (int k = 0; k < n; k++)
		dmr_ta_push(&rx, ta[k]);
	CHECK(n == 4 && rx.complete && strcmp(rx.text, "ABCDEFGHIJKLMNOPQRSTUVWXYZ01234") == 0);
	CHECK(dmr_ta_encode("", DMR_TA_ISO8, ta) == 0);

	// No alias: the voice LC in every superframe
	c = base_cfg();
	setup(&c);
	dmr_call_ptt(true);
	run_ms(360 * 4);
	dmr_call_ptt(false);
	run_ms(1200);
	sfs = air_superframe_lcs(got, 16);
	CHECK(sfs >= 4);
	for (int k = 0; k < sfs; k++)
		CHECK(memcmp(got[k], lc, 9) == 0);
}

// Issue 898: a network logged one of our calls under a source and talkgroup made of our alias header's text bytes,
// its GPS Info before the alias: a receiver that lost the headers and the first superframe took superframe 2's alias
// header for the call's LC. Every embedded LC we send is either the voice LC as configured or a rotation LC (FLCO 4-8),
// the first superframes carry the voice LC alone, and a long over keeps sending it (the counter once stopped at 255)
static void tx_embedded_check(const uint8_t lc[9], const uint8_t (*rot)[9], int rot_n, int from, int sfs,
			      uint8_t got[][9])
{
	for (int k = 0; k < sfs; k++) {
		uint8_t flco = got[k][0] & 0x3F;
		bool in_rot = false;

		for (int i = 0; i < rot_n; i++)
			in_rot |= memcmp(got[k], rot[i], 9) == 0;
		if (flco == DMR_FLCO_GROUP_VOICE)
			CHECK(memcmp(got[k], lc, 9) == 0);	// our ID and the talkgroup, never alias bytes
		else
			CHECK(flco >= DMR_FLCO_TA_HEADER && flco <= DMR_FLCO_GPS && in_rot);
		// Whoever joins at any superframe finds the voice LC in it or the next one
		if (k + 1 < sfs)
			CHECK(memcmp(got[k], lc, 9) == 0 || memcmp(got[k + 1], lc, 9) == 0);
		if (from + k < DMR_CALL_TX_ALIAS_LEAD_SF)
			CHECK(memcmp(got[k], lc, 9) == 0);
	}
}

static void test_tx_alias_late_entry(void)
{
	dmr_call_config_t c = base_cfg();
	uint8_t lc[9], rot[5][9], got[64][9];
	const dmr_gps_t gps = { .err = 1, .lat = 491640000, .lon = -1231356000 };

	strcpy(c.tx_alias, "Q0TEST");	// one alias LC: header only, as in the report
	c.tx_alias_format = DMR_TA_ISO8;
	setup(&c);
	dmr_call_set_tx_gps(&gps);
	int n = dmr_ta_encode(c.tx_alias, DMR_TA_ISO8, rot);
	CHECK(n == 1);
	dmr_gps_encode(&gps, rot[n++]);
	mk_lc(lc, 0, TG_TALK, OWN_ID);

	// Every over length from one superframe to a dozen: the first superframes are the voice LC whatever the rotation
	for (int len = 1; len <= 12; len++) {
		sim.air_count = 0;
		dmr_call_ptt(true);
		run_ms(360u * (unsigned)len);
		dmr_call_ptt(false);
		run_ms(1200);
		int sfs = air_superframe_lcs(got, 64);
		CHECK(sfs >= len);
		tx_embedded_check(lc, (const uint8_t (*)[9])rot, n, 0, sfs, got);
		if (len >= 2)
			CHECK(memcmp(got[0], lc, 9) == 0 && memcmp(got[1], lc, 9) == 0);
	}

	// A long over (TOT off): the air log is cleared past 255 superframes (92 s), and the rotation still alternates
	// with the voice LC there
	c.tot_s = 0;
	setup(&c);
	dmr_call_set_tx_gps(&gps);
	dmr_call_ptt(true);
	run_ms(100000);
	sim.air_count = 0;
	run_ms(360 * 12);
	int sfs = air_superframe_lcs(got, 64);
	dmr_call_ptt(false);
	run_ms(1200);
	CHECK(sfs >= 10);
	tx_embedded_check(lc, (const uint8_t (*)[9])rot, n, 1000, sfs, got);
	int voice_lcs = 0;
	for (int k = 0; k < sfs; k++)
		voice_lcs += memcmp(got[k], lc, 9) == 0;
	CHECK(voice_lcs >= sfs / 2 && voice_lcs < sfs);	// alternating, the rotation still going
}

// Talker alias formats a receiver must take (TS 102 361-2 7.2.18)
static void ta_build(uint8_t format, uint8_t length, const uint8_t *data, int bits, uint8_t lcs[4][9])
{
	uint8_t stream[28] = { 0 };

	for (int i = 0; i < bits; i++)
		if (data[i / 8] & (0x80 >> (i % 8)))
			stream[(i + (format ? 1 : 0)) / 8] |= (uint8_t)(0x80 >> ((i + (format ? 1 : 0)) % 8));
	memset(lcs, 0, 4 * 9);
	lcs[0][0] = DMR_FLCO_TA_HEADER;
	lcs[0][2] = (uint8_t)((format << 6) | (length << 1) | (stream[0] >> 7));
	for (int i = 0; i < 48; i++)
		if (stream[(1 + i) / 8] & (0x80 >> ((1 + i) % 8)))
			lcs[0][3 + i / 8] |= (uint8_t)(0x80 >> (i % 8));
	for (int b = 1; b <= 3; b++) {
		lcs[b][0] = (uint8_t)(DMR_FLCO_TA_BLOCK1 + b - 1);
		for (int i = 0; i < 56; i++) {
			int at = 49 + (b - 1) * 56 + i;
			if (stream[at / 8] & (0x80 >> (at % 8)))
				lcs[b][2 + i / 8] |= (uint8_t)(0x80 >> (i % 8));
		}
	}
}

static void test_alias_formats(void)
{
	uint8_t lcs[4][9];
	dmr_ta_t ta;

	// UTF-8 "Zoë K1" (length 6 characters, 7 bytes): the two-byte sequence shows as one '?'
	static const uint8_t utf8[] = { 'Z', 'o', 0xC3, 0xAB, ' ', 'K', '1' };
	ta_build(DMR_TA_UTF8, 6, utf8, 8 * sizeof(utf8), lcs);
	dmr_ta_reset(&ta);
	dmr_ta_push(&ta, lcs[0]);
	CHECK(strcmp(ta.text, "Zo? K") == 0 && !ta.complete);	// header: 6 bytes, the "1" still missing
	dmr_ta_push(&ta, lcs[1]);
	CHECK(strcmp(ta.text, "Zo? K1") == 0 && ta.complete);
	// ... and a sender counting bytes (length 7): the zero padding after the text ends it
	ta_build(DMR_TA_UTF8, 7, utf8, 8 * sizeof(utf8), lcs);
	dmr_ta_reset(&ta);
	dmr_ta_push(&ta, lcs[0]);
	CHECK(!ta.complete);
	dmr_ta_push(&ta, lcs[1]);
	CHECK(strcmp(ta.text, "Zo? K1") == 0 && ta.complete);
	// ... or, with no padding to see (a 27-byte alias announced as 31), once all four parts are in
	static const uint8_t full[27] = "ABCDEFGHIJKLMNOPQRSTUVWXYZ";
	uint8_t f27[27];
	memcpy(f27, full, 26);
	f27[26] = 'z';
	ta_build(DMR_TA_UTF8, 31, f27, 8 * 27, lcs);
	dmr_ta_reset(&ta);
	for (int k = 0; k < 3; k++)
		dmr_ta_push(&ta, lcs[k]);
	CHECK(!ta.complete);
	dmr_ta_push(&ta, lcs[3]);
	CHECK(ta.complete && strcmp(ta.text, "ABCDEFGHIJKLMNOPQRSTUVWXYZz") == 0);

	// UTF-16 BE "AB" + a surrogate pair + "C": 4 characters
	static const uint8_t utf16[] = { 0, 'A', 0, 'B', 0xD8, 0x3D, 0xDE, 0x00, 0, 'C' };
	ta_build(DMR_TA_UTF16, 4, utf16, 8 * sizeof(utf16), lcs);
	dmr_ta_reset(&ta);
	dmr_ta_push(&ta, lcs[0]);
	CHECK(strcmp(ta.text, "AB") == 0 && !ta.complete);
	dmr_ta_push(&ta, lcs[1]);
	CHECK(strcmp(ta.text, "AB?C") == 0 && ta.complete);

	// ISO 8-bit with a Latin-1 letter
	static const uint8_t iso[] = { 'J', 0xE9, 'r', 0xF4, 'm', 'e' };
	ta_build(DMR_TA_ISO8, 6, iso, 8 * sizeof(iso), lcs);
	dmr_ta_reset(&ta);
	dmr_ta_push(&ta, lcs[0]);
	CHECK(strcmp(ta.text, "J?r?me") == 0 && ta.complete);
}

static void rx_pi_header_burst_at(const uint8_t info[10], uint8_t cc, bool good_crc, uint32_t slot)
{
	dmr_burst_t b;

	memset(&b, 0, sizeof(b));
	b.kind = DMR_BURST_PI_HEADER;
	b.sync = DMR_SYNC_MS;
	b.cc = cc;
	b.crc_ok = good_crc;
	b.in_step = true;
	b.len = 12;
	memcpy(b.payload, info, 10);
	uint16_t crc = (uint16_t)(fec_crc_ccitt(info, 10) ^ DMR_CRC_MASK_PI);
	b.payload[10] = (uint8_t)(crc >> 8);
	b.payload[11] = (uint8_t)(good_crc ? crc : ~crc);
	sim_rx_at(&b, slot);
}

static void rx_pi_header_burst(const uint8_t info[10], uint8_t cc, bool good_crc)
{
	rx_pi_header_burst_at(info, cc, good_crc, 0);
}

// A repeater's call joined in digital monitor before the modem numbered the slots (its first burst has slot 0), its LC
// given once. A receiver restart between the bursts can move the call to the other tick. A PI header heard on the other
// slot is not this call's
static void test_monitor_unnumbered_burst(void)
{
	static const uint8_t pi[10] = { 0x21, 0x10, 5, 1, 2, 3, 4, 0, 0, 9 };
	dmr_call_config_t c = base_cfg();
	uint8_t lc[9];
	unsigned frame = 1;

	c.rmo = true;
	c.listen.hear_all = c.listen.both_ts = c.listen.any_cc = true;
	mk_lc(lc, 0, 3100, 3101001);
	for (int restart = 0; restart < 2; restart++) {
		setup(&c);
		rx_voice_at(1, 1, 0, DMR_SYNC_BS, &frame, NULL, false, 100);
		run_ms(60);
		if (restart)
			sim_event(DMR_EV_SYNC_LOST, 0);
		for (int i = 2; i < 8; i++) {
			rx_voice_at((uint8_t)(i % 6), 1, 1, DMR_SYNC_BS, &frame, i == 2 ? lc : NULL, false,
				    98u + 2u * (uint32_t)i + (uint32_t)restart);
			run_ms(60);
		}
		CHECK(sink_log.begins == 1 && V()->caller.src == 3101001 && V()->rx_ts == 1);
	}

	// One slot heard: the counter places nothing, so an LC held with the first burst survives the restart
	c.listen.both_ts = false;
	setup(&c);
	rx_voice_at(5, 1, 0, DMR_SYNC_BS, &frame, lc, false, 100);
	run_ms(60);
	sim_event(DMR_EV_SYNC_LOST, 0);
	rx_voice_at(0, 1, 1, DMR_SYNC_BS, &frame, NULL, false, 103);
	run_ms(60);
	CHECK(sink_log.begins == 1 && V()->caller.src == 3101001);
	c.listen.both_ts = true;

	// ... and with both heard while the bursts have no number, as all of a hotspot's on a direct channel. A numbered one
	// after the restart may be the other slot's call, as after a stop, or from a modem that counts the CACHs it hears
	hal_dmr_modem_t m = *modem_under_test;
	const hal_dmr_modem_t *was = modem_under_test;
	for (int k = 0; k < 8; k++) {
		int8_t ts = k == 0 || k == 4 ? 0 : 2;
		c.rmo = k < 4;
		m.cach_ticks = k % 4 == 3;
		modem_under_test = &m;
		setup(&c);
		rx_voice_at(5, 1, 0, DMR_SYNC_BS, &frame, lc, false, 100);
		run_ms(60);
		if (k % 4 == 2) {
			dmr_call_stop();
			CHECK(dmr_call_start());
		} else if (k % 4 != 3) {
			sim_event(DMR_EV_SYNC_LOST, 0);
		}
		rx_voice_at(0, 1, ts, DMR_SYNC_BS, &frame, NULL, false, 104);
		run_ms(60);
		CHECK(sink_log.begins == (ts == 0));
	}
	modem_under_test = was;
	c.rmo = true;

	lc[2] |= DMR_SVC_PRIVACY;
	for (int8_t ts = 1; ts <= 2; ts++) {
		dmr_burst_t b;

		setup(&c);
		memset(&b, 0, sizeof(b));
		b.kind = DMR_BURST_PI_HEADER;
		b.sync = DMR_SYNC_BS;
		b.cc = 1;
		b.ts = 2;
		b.crc_ok = b.in_step = true;
		b.len = 12;
		memcpy(b.payload, pi, 10);
		uint16_t crc = (uint16_t)(fec_crc_ccitt(pi, 10) ^ DMR_CRC_MASK_PI);
		b.payload[10] = (uint8_t)(crc >> 8);
		b.payload[11] = (uint8_t)crc;
		sim_rx_at(&b, 99);
		run_ms(30);
		rx_voice_at(5, 1, 0, DMR_SYNC_BS, &frame, lc, false, 100);
		run_ms(60);
		rx_voice_at(0, 1, ts, DMR_SYNC_BS, &frame, NULL, false, 102);
		run_ms(60);
		CHECK(V()->caller.src == 3101001 && V()->caller.pi_header == (ts == 2));
	}
}

// A burst the driver keeps (DMR_EV_ACTIVITY) is activity on our slot or one not known yet, never on the other slot
static void test_activity_event(void)
{
	dmr_call_config_t c = base_cfg();
	uint32_t ms;

	setup(&c);
	sim_event(DMR_EV_ACTIVITY, c.ts == 1 ? 2 : 1);
	run_ms(20);
	CHECK(!dmr_call_last_activity(&ms, true) && dmr_call_channel_clear(now));
	sim_event(DMR_EV_ACTIVITY, 0);
	run_ms(20);
	CHECK(dmr_call_last_activity(&ms, true) && !dmr_call_channel_clear(now) && V()->phase == DMR_CALL_PHASE_IDLE);
	setup(&c);
	sim_event(DMR_EV_ACTIVITY, c.ts);
	run_ms(20);
	CHECK(dmr_call_last_activity(&ms, true) && sink_log.begins == 0);
	// Through a repeater a slot not known yet may be the other's call: only a named slot counts, and the channel heard
	c.rmo = true;
	setup(&c);
	sim_event(DMR_EV_ACTIVITY, 0);
	run_ms(20);
	CHECK(!dmr_call_last_activity(&ms, true) && dmr_call_last_heard(&ms));
	sim_event(DMR_EV_ACTIVITY, c.ts);
	run_ms(20);
	CHECK(dmr_call_last_activity(&ms, true));
	// The same for a delivered burst with its slot not known: busy for listen-before-talk, no activity for the scan
	unsigned frame = 0;
	setup(&c);
	rx_voice(1, c.cc, 0, DMR_SYNC_NONE, &frame, NULL, false);
	run_ms(20);
	CHECK(!dmr_call_last_activity(&ms, true) && !dmr_call_channel_clear(now));
	rx_voice(2, c.cc, (int8_t)c.ts, DMR_SYNC_NONE, &frame, NULL, false);
	run_ms(20);
	CHECK(dmr_call_last_activity(&ms, true));
}

// An idle burst reported as a PI header with no CRC error (gotchas 1.17) is no activity: the channel stays clear
static void test_pi_header_activity(void)
{
	static const uint8_t idle[12] = { 0xFF, 0x83, 0xDF, 0x17, 0x32, 0x09, 0x4E, 0xD1, 0xE7, 0xCD, 0x8A, 0x91 };
	static const uint8_t pi[10] = { 0x21, 0x10, 5, 1, 2, 3, 4, 0, 0, 9 };
	dmr_call_config_t c = base_cfg();
	dmr_burst_t b;
	uint32_t ms;

	setup(&c);
	memset(&b, 0, sizeof(b));
	b.kind = DMR_BURST_PI_HEADER;
	b.sync = DMR_SYNC_BS;
	b.cc = c.cc;
	b.crc_ok = true;
	b.len = 12;
	memcpy(b.payload, idle, sizeof(idle));
	for (int i = 0; i < 10; i++) {
		sim_rx(&b);
		run_ms(60);
	}
	CHECK(!dmr_call_last_activity(&ms, true) && dmr_call_channel_clear(now));
	rx_pi_header_burst(pi, c.cc, true);
	run_ms(20);
	CHECK(dmr_call_last_activity(&ms, true) && !dmr_call_channel_clear(now));
}

// The MI-based encryption hook (dmr_crypt_fn): a call with a PI header goes through it with the PI header's algorithm,
// key ID and MI and the burst's superframe, counted from the PI header across superframes heard and lost
static struct dmr_crypt_pos crypt_log[64];
static unsigned crypt_n;
static uint8_t crypt_key_id = 5;

static unsigned crypt_tx_n;

static bool crypt_hook(uint8_t ambe27[27], const struct dmr_crypt_pos *pos, bool tx, void *ctx)
{
	(void)ctx;
	if (pos->key_id != crypt_key_id)
		return false;
	if (tx) {
		if (crypt_tx_n < 64)
			crypt_log[crypt_tx_n] = *pos;
		crypt_tx_n++;
		ambe27[26] ^= 0xFF;	// marks the burst as encrypted
		return true;
	}
	if (crypt_n < 64)
		crypt_log[crypt_n++] = *pos;
	return true;
}

static uint32_t crypt_mi(uint32_t now_ms, void *ctx)
{
	(void)now_ms;
	(void)ctx;
	return 0xCD6554E0;
}

static uint32_t crypt_mi_none(uint32_t now_ms, void *ctx)
{
	(void)now_ms;
	(void)ctx;
	return 0;	// no position usable
}

// A modem that voices a call itself (SCT) gives the stack its bursts late and in batches after a stalled task, their
// slot counts one burst (two slots) apart from the header, whenever they arrive (issue 1731). Every burst plays, at its
// own superframe: a batch isn't taken as bursts lost, nor a step of two as the other slot
static void test_crypt_batched(void)
{
	dmr_call_config_t c = base_cfg();
	uint8_t lc[9];
	static const uint8_t info[10] = { 0x25, 0x10, 0x05, 0xCD, 0x65, 0x54, 0xE0, 0x00, 0x00, 0x01 };

	c.crypt = crypt_hook;
	setup(&c);
	crypt_n = 0;
	mk_lc(lc, 0, TG_TALK, 9997030);
	lc[2] = DMR_SVC_PRIVACY;
	for (int h = 0; h < 3; h++) {
		rx_header_at(lc, 1, 0, DMR_SYNC_MS, false, 995u + 2u * (unsigned)h);
		run_ms(60);
	}
	rx_pi_header_burst(info, 1, true);	// no slot count: the stack times it
	run_ms(60);
	dmr_call_stats_t st0;

	dmr_call_get_stats(&st0);
	for (uint8_t i = 0; i < 18; i++) {
		dmr_burst_t b;

		memset(&b, 0, sizeof(b));
		b.kind = DMR_BURST_VOICE;
		b.voice_index = (uint8_t)(i % 6);
		b.cc = 1;
		b.crc_ok = true;
		b.in_step = true;
		b.len = 27;
		sim_rx_at(&b, 1001u + 2u * i);
		if (i % 4 == 3)
			run_ms(240);	// four at once, four bursts' time apart
		if (i == 11)
			run_ms(120);	// a longer stall the driver gave up catching up on: the count goes on a burst apart
	}
	run_ms(120);
	dmr_call_stats_t st;

	dmr_call_get_stats(&st);
	CHECK(crypt_n == 18 && st.rx_ts_dropped == st0.rx_ts_dropped && st.rx_lost_frames == st0.rx_lost_frames);
	for (unsigned n = 0; n < crypt_n && n < 18; n++)
		CHECK(crypt_log[n].voice_index == n % 6 && crypt_log[n].superframe == n / 6);
	rx_header(lc, 1, 0, DMR_SYNC_MS, true);
	run_ms(500);
}

// An encrypted call's headers (three, or none: missed) and its PI header, reported in pi_slot (0: no slot count)
#define CRYPT_PI_SLOT	1006u
static const uint8_t crypt_pi_info[10] = { 0x25, 0x10, 0x05, 0xCD, 0x65, 0x54, 0xE0, 0x00, 0x00, 0x01 };

static void crypt_call_start(uint8_t lc[9], bool header, uint32_t pi_slot)
{
	crypt_n = 0;
	mk_lc(lc, 0, TG_TALK, 9997030);
	lc[2] = DMR_SVC_PRIVACY;
	for (unsigned h = 0; header && h < 3; h++) {
		rx_header_at(lc, 1, 0, DMR_SYNC_MS, false, pi_slot != 0 ? pi_slot - 6u + 2u * h : 0);
		run_ms(60);
	}
	rx_pi_header_burst_at(crypt_pi_info, 1, true, pi_slot);
	dmr_call_poll(now);
}

// The modem task held up as the voice starts: burst A is on air a frame after the PI header and reaches the stack up to
// 400 ms after it, with the bursts since. No burst was missed, so the call starts at superframe 0, whenever it is
// handled. With the headers missed too, the voice is heard from burst E and played from the F that gives the LC
static void test_crypt_held_start(void)
{
	dmr_call_config_t c = base_cfg();
	uint8_t lc[9];

	c.crypt = crypt_hook;
	for (unsigned k = 0; k < 2; k++) {
		bool header = k == 0;
		unsigned first = header ? 0 : 5;

		for (unsigned held = 60; held <= (header ? 400u : 700u); held += 20) {
			unsigned frame = 1, t = 0;	// t: ms since the PI header

			setup(&c);
			crypt_call_start(lc, header, CRYPT_PI_SLOT);
			for (unsigned n = header ? 0 : 4; n < 18; n++) {
				unsigned air = 60 * (n + 1);

				if (air > held) {
					if (t < held) {
						now += held - t;	// no poll until here
						dmr_call_poll(now);
						t = held;
					}
					run_ms(air - t);
					t = air;
				}
				rx_voice_at((uint8_t)(n % 6), 1, 0, DMR_SYNC_MS, &frame, n % 6 == 5 ? lc : NULL, false,
					    CRYPT_PI_SLOT + 2u + 2u * n);
			}
			run_ms(20);
			CHECK(V()->caller.pi_header && crypt_n == 18 - first);
			for (unsigned n = 0; n < crypt_n && n < 18; n++)
				CHECK(crypt_log[n].voice_index == (n + first) % 6 &&
				      crypt_log[n].superframe == (n + first) / 6);
		}
	}
}

// A real late entry: the voice after the PI header is lost for one or two superframes, and the first burst played is
// that much further into the keystream. Placed so with the modem's slot count running on, with no count (on either burst
// or on one of them, where the difference alone would read as a slot or two), and with one that stood still: a receiver
// restarted after 13 quiet slots has no slot interrupts until it finds the sync again. Both for a call that faded
// meanwhile and for one still held
static void test_crypt_late_start(void)
{
	enum { COUNT_RUNS, COUNT_NONE, COUNT_NOT_PI, COUNT_NOT_VOICE, COUNT_STOOD, COUNTS };
	dmr_call_config_t c = base_cfg();
	uint8_t lc[9];

	c.crypt = crypt_hook;
	for (unsigned lost = 1; lost <= 2; lost++)
		for (unsigned count = 0; count < COUNTS; count++)
			for (unsigned faded = 0; faded < 2; faded++) {
				unsigned frame = 1;
				uint32_t pi_slot = count == COUNT_NONE || count == COUNT_NOT_PI ? 0
						 : count == COUNT_NOT_VOICE ? UINT32_MAX - 1u : CRYPT_PI_SLOT;
				bool none = count == COUNT_NONE || count == COUNT_NOT_VOICE;
				unsigned first = faded ? 1 : 0;	// a call taken up again starts at the second burst in a row

				c.fade_ms = faded ? 0 : 1000;
				setup(&c);
				crypt_call_start(lc, true, pi_slot);
				run_ms(60 + 360 * lost);
				for (unsigned n = 0; n < 12; n++) {
					uint32_t slot = pi_slot + 2u + 2u * n +
						(count == COUNT_RUNS ? 12u * lost : count == COUNT_STOOD ? 12u : 0);

					rx_voice_at((uint8_t)(n % 6), 1, 0, DMR_SYNC_MS, &frame, n % 6 == 5 ? lc : NULL,
						    false, none ? 0 : slot);
					run_ms(60);
				}
				CHECK(V()->caller.pi_header && V()->caller.late_entry == (faded != 0));
				CHECK(crypt_n == 12 - first);
				for (unsigned n = 0; n < crypt_n && n < 12; n++)
					CHECK(crypt_log[n].voice_index == (n + first) % 6 &&
					      crypt_log[n].superframe == lost + (n + first) / 6);
			}
}

// The receiver restarted sooner than that (DMR_EV_SYNC_LOST: a chip that stalled or fell out of step), right after the PI
// header: the slot count has stood still since, so the voice a superframe or two later comes a few slots on. The time
// places it, both for a call that was open and for a PI header still waiting for its call
static void test_crypt_sync_lost(void)
{
	dmr_call_config_t c = base_cfg();
	uint8_t lc[9];

	c.crypt = crypt_hook;
	for (unsigned header = 0; header < 2; header++)
		for (unsigned lost = 1; lost <= 2; lost++) {
			unsigned frame = 1;
			unsigned first = header ? 1 : 5;	// the second burst in a row, or the F with the LC

			setup(&c);
			crypt_call_start(lc, header != 0, CRYPT_PI_SLOT);
			sim_event(DMR_EV_SYNC_LOST, 0);
			run_ms(60 + 360 * lost);
			for (unsigned n = 0; n < 12; n++) {
				rx_voice_at((uint8_t)(n % 6), 1, 0, DMR_SYNC_MS, &frame, n % 6 == 5 ? lc : NULL, false,
					    CRYPT_PI_SLOT + 2u + 2u * n);
				run_ms(60);
			}
			CHECK(V()->caller.pi_header && V()->caller.late_entry && crypt_n == 12 - first);
			for (unsigned n = 0; n < crypt_n && n < 12; n++)
				CHECK(crypt_log[n].voice_index == (n + first) % 6 &&
				      crypt_log[n].superframe == lost + (n + first) / 6);
		}
}

// The same PI header reported again before its call (the voice LC headers missed): the keystream runs from the first
// report, so its slot count goes with its time. Taken from the repeat, voice a superframe in counted as superframe 0.
// The same with the receiver restarted between the two: the repeat's count, from after it, says nothing of the first
static void test_crypt_pi_repeated(void)
{
	dmr_call_config_t c = base_cfg();
	uint8_t lc[9];

	c.crypt = crypt_hook;
	for (unsigned restart = 0; restart < 2; restart++)
		for (unsigned lost = 0; lost < 2; lost++)
			for (unsigned again = 1; again <= 1 + 6 * lost; again++) {	// frames after the first
				uint32_t stood = restart ? 2u * again : 0;	// slots the count missed
				unsigned frame = 1;

				setup(&c);
				crypt_call_start(lc, false, CRYPT_PI_SLOT);
				if (restart)
					sim_event(DMR_EV_SYNC_LOST, 0);
				run_ms(60 * again);
				rx_pi_header_burst_at(crypt_pi_info, 1, true, CRYPT_PI_SLOT + 2u * again - stood);
				run_ms(60 * (6 * lost + 5 - again));
				for (unsigned n = 4; n < 12; n++) {	// from burst E: the F with the LC opens the call
					rx_voice_at((uint8_t)(n % 6), 1, 0, DMR_SYNC_MS, &frame, n % 6 == 5 ? lc : NULL,
						    false, CRYPT_PI_SLOT + 2u + 12u * lost + 2u * n - stood);
					run_ms(60);
				}
				CHECK(V()->caller.pi_header && V()->caller.late_entry && crypt_n == 7);
				for (unsigned n = 0; n < crypt_n && n < 7; n++)
					CHECK(crypt_log[n].voice_index == (n + 5) % 6 &&
					      crypt_log[n].superframe == lost + (n + 5) / 6);
			}
}

static void test_crypt_hook(void)
{
	dmr_call_config_t c = base_cfg();
	uint8_t lc[9];
	static const uint8_t info[10] = { 0x25, 0x10, 0x05, 0xCD, 0x65, 0x54, 0xE0, 0x00, 0x00, 0x01 };
	unsigned frame = 1;

	c.crypt = crypt_hook;
	setup(&c);
	crypt_n = 0;
	mk_lc(lc, 0, TG_TALK, 9997030);
	lc[2] = DMR_SVC_PRIVACY;
	for (int h = 0; h < 3; h++) {
		rx_header(lc, 1, 0, DMR_SYNC_MS, false);
		run_ms(60);
	}
	rx_pi_header_burst(info, 1, true);
	run_ms(60);
	CHECK(V()->caller.pi_alg == 0x25 && V()->caller.pi_key == 5 && V()->caller.pi_mi == 0xCD6554E0);
	rx_call(lc, 1, false, 0, 1, false, &frame);	// superframe 0
	rx_voice(0, 1, 0, DMR_SYNC_MS, &frame, NULL, false);	// superframe 1: A, then B-F lost
	run_ms(6 * 60);
	rx_call(lc, 1, false, 0, 1, false, &frame);	// superframe 2: A again is a superframe on, not a repeat
	CHECK(crypt_n == 13);
	for (unsigned n = 0; n < crypt_n && n < 13; n++) {
		const struct dmr_crypt_pos *p = &crypt_log[n];

		CHECK(p->alg == 0x25 && p->key_id == 5 && p->mi == 0xCD6554E0 && p->voice_index == (n < 7 ? n : n - 7) % 6);
		CHECK(p->superframe == (n < 6 ? 0u : n == 6 ? 1u : 2u));
	}

	// The call fades (superframe 3 lost) and resumes by late entry: the PI header holds, the time places the bursts
	run_ms(6 * 60);
	rx_call(lc, 1, false, 0, 2, false, &frame);	// superframes 4 and 5
	CHECK(V()->caller.pi_header && V()->caller.pi_mi == 0xCD6554E0 && crypt_n > 13);
	if (crypt_n > 13)
		CHECK(crypt_log[crypt_n - 1].superframe == 5 && crypt_log[crypt_n - 1].voice_index == 5);
	rx_header(lc, 1, 0, DMR_SYNC_MS, true);
	run_ms(500);

	// Voice LC header missed: the late entry takes the PI header heard before it
	crypt_n = 0;
	rx_pi_header_burst(info, 1, true);
	run_ms(60);
	rx_call(lc, 1, false, 0, 2, false, &frame);
	CHECK(V()->caller.late_entry && V()->caller.pi_header && crypt_n > 0);
	if (crypt_n > 0)
		CHECK(crypt_log[crypt_n - 1].superframe == 1 && crypt_log[crypt_n - 1].voice_index == 5);
	rx_header(lc, 1, 0, DMR_SYNC_MS, true);
	run_ms(500);

	// ... also when the first superframe is missed and the LC comes only at the end of the second (bench: PI header,
	// then 0.8 s until the call opened)
	crypt_n = 0;
	rx_pi_header_burst(info, 1, true);
	run_ms(60 + 6 * 60);
	rx_call(lc, 1, false, 0, 2, false, &frame);	// superframes 1 and 2
	CHECK(V()->caller.late_entry && V()->caller.pi_header && crypt_n > 0);
	if (crypt_n > 0)
		CHECK(crypt_log[crypt_n - 1].superframe == 2 && crypt_log[crypt_n - 1].voice_index == 5);
	rx_header(lc, 1, 0, DMR_SYNC_MS, true);
	run_ms(500);

	// The PI header of an over that never opened: its terminator ends it
	crypt_n = 0;
	rx_pi_header_burst(info, 1, true);
	run_ms(60);
	rx_header(lc, 1, 0, DMR_SYNC_MS, true);
	run_ms(60);
	rx_call(lc, 1, false, 0, 2, false, &frame);
	CHECK(!V()->caller.pi_header && crypt_n == 0);
	rx_header(lc, 1, 0, DMR_SYNC_MS, true);
	run_ms(500);

	// ... but not a call's on the other slot, nor a burst misread as a terminator (both slots heard)
	c.listen.both_ts = true;
	setup(&c);
	for (int bad = 0; bad < 2; bad++) {
		dmr_burst_t b = { .kind = DMR_BURST_PI_HEADER, .sync = DMR_SYNC_BS, .cc = 1, .crc_ok = true, .in_step = true,
				  .len = 12, .ts = 1 };
		uint16_t crc = (uint16_t)(fec_crc_ccitt(info, 10) ^ DMR_CRC_MASK_PI);

		crypt_n = 0;
		memcpy(b.payload, info, 10);
		b.payload[10] = (uint8_t)(crc >> 8);
		b.payload[11] = (uint8_t)crc;
		sim_rx_at(&b, 0);
		run_ms(60);
		b.kind = DMR_BURST_TERMINATOR_LC;
		b.ts = bad ? 1 : 2;
		dmr_lc_encode_full(lc, DMR_RS_MASK_TERMINATOR, b.payload);
		b.payload[3] ^= bad ? 0x55 : 0;
		b.payload[4] ^= bad ? 0x55 : 0;
		b.crc_ok = !bad;
		sim_rx_at(&b, 0);
		run_ms(60);
		rx_call(lc, 1, false, 0, 2, false, &frame);
		CHECK(V()->caller.pi_header && crypt_n > 0);
		rx_header(lc, 1, 0, DMR_SYNC_MS, true);
		run_ms(500);
	}

	// ... nor for a call on the other slot
	{
		dmr_burst_t b = { .kind = DMR_BURST_PI_HEADER, .sync = DMR_SYNC_BS, .cc = 1, .crc_ok = true, .in_step = true,
				  .len = 12, .ts = 2 };
		uint16_t crc = (uint16_t)(fec_crc_ccitt(info, 10) ^ DMR_CRC_MASK_PI);

		memcpy(b.payload, info, 10);
		b.payload[10] = (uint8_t)(crc >> 8);
		b.payload[11] = (uint8_t)crc;
		for (int ts = 2; ts >= 1; ts--) {
			sim_rx_at(&b, 0);
			run_ms(60);
			rx_header(lc, 1, (int8_t)ts, DMR_SYNC_BS, false);
			run_ms(60);
			CHECK(V()->caller.pi_header == (ts == 2));
			rx_header(lc, 1, (int8_t)ts, DMR_SYNC_BS, true);
			run_ms(500);
		}
	}

	c.listen.both_ts = false;

	// ... but an SFR user hears one call on both slots: the PI header on one copy, the late entry on the other. TS
	// framing, then BS framing, where the repeat has no slot number
	uint8_t tx_was = c.tx_sync, rx_was = c.rx_sync;

	for (int bs = 0; bs < 2; bs++) {
		uint8_t rpt = bs ? DMR_SYNC_BS : DMR_SYNC_TS2;
		int8_t rpt_ts = bs ? 0 : 2;
		dmr_burst_t b = { .kind = DMR_BURST_PI_HEADER, .sync = bs ? DMR_SYNC_MS : DMR_SYNC_TS1, .cc = 1, .crc_ok = true, .in_step = true,
				  .len = 12, .ts = 1 };
		uint16_t crc = (uint16_t)(fec_crc_ccitt(info, 10) ^ DMR_CRC_MASK_PI);

		c.sfr_user = true;
		c.tx_sync = b.sync;
		c.rx_sync = rpt;
		c.sfr_rx = DMR_SFR_RX_FIRST;
		setup(&c);
		memcpy(b.payload, info, 10);
		b.payload[10] = (uint8_t)(crc >> 8);
		b.payload[11] = (uint8_t)crc;
		sim_rx_at(&b, 0);
		run_ms(60);
		// A terminator in the repeater's hang time, the last over's, doesn't take it
		rx_header(lc, 1, rpt_ts, rpt, true);
		run_ms(60);
		crypt_n = 0;
		for (int i = 0; i < 12; i++) {
			rx_voice((uint8_t)(i % 6), 1, rpt_ts, rpt, &frame, i % 6 == 5 ? lc : NULL, false);
			run_ms(60);
		}
		CHECK(V()->caller.late_entry && V()->caller.pi_header && crypt_n > 0);
		if (crypt_n > 0)
			CHECK(crypt_log[crypt_n - 1].superframe == 1 && crypt_log[crypt_n - 1].voice_index == 5);
		rx_header(lc, 1, rpt_ts, rpt, true);
		run_ms(500);
		c.sfr_user = false;
		c.sfr_rx = DMR_SFR_RX_REPEATER;
		c.tx_sync = tx_was;
		c.rx_sync = rx_was;
	}
	setup(&c);

	// In direct mode without TDMA sync the slot numbers are guesses, made again after a receiver restart
	{
		dmr_burst_t b = { .kind = DMR_BURST_PI_HEADER, .sync = DMR_SYNC_MS, .cc = 1, .crc_ok = true, .in_step = true,
				  .len = 12, .ts = 2 };
		uint16_t crc = (uint16_t)(fec_crc_ccitt(info, 10) ^ DMR_CRC_MASK_PI);

		memcpy(b.payload, info, 10);
		b.payload[10] = (uint8_t)(crc >> 8);
		b.payload[11] = (uint8_t)crc;
		sim_rx_at(&b, 0);
		run_ms(60);
		rx_header(lc, 1, 1, DMR_SYNC_MS, false);
		run_ms(60);
		CHECK(V()->caller.pi_header);
		rx_header(lc, 1, 1, DMR_SYNC_MS, true);
		run_ms(500);
	}

	// Through a repeater a terminator on a slot not known can be the other slot's: the PI header stays
	{
		dmr_call_config_t rpt = c;
		dmr_burst_t b = { .kind = DMR_BURST_PI_HEADER, .sync = DMR_SYNC_BS, .cc = 1, .crc_ok = true, .in_step = true,
				  .len = 12, .ts = 1 };
		uint16_t crc = (uint16_t)(fec_crc_ccitt(info, 10) ^ DMR_CRC_MASK_PI);

		rpt.rmo = true;
		memcpy(b.payload, info, 10);
		b.payload[10] = (uint8_t)(crc >> 8);
		b.payload[11] = (uint8_t)crc;
		for (int own = 0; own < 2; own++) {	// the call's own terminator still ends it
			setup(&rpt);
			b.ts = rpt.ts;
			sim_rx_at(&b, 0);
			run_ms(60);
			rx_header(lc, 1, own ? (int8_t)rpt.ts : 0, DMR_SYNC_BS, true);
			run_ms(60);
			for (int i = 0; i < 12; i++) {
				rx_voice((uint8_t)(i % 6), 1, (int8_t)rpt.ts, DMR_SYNC_BS, &frame, i % 6 == 5 ? lc : NULL, false);
				run_ms(60);
			}
			CHECK(V()->state == DMR_CALL_STATE_RX && V()->caller.pi_header == !own);
			rx_header(lc, 1, (int8_t)rpt.ts, DMR_SYNC_BS, true);
			run_ms(500);
		}
		setup(&c);
	}

	// Both slots heard: a call on the other slot opens, and the over the PI header came with ends meanwhile, unheard. The
	// next over on its slot has none
	{
		dmr_call_config_t both = c;
		dmr_burst_t b = { .kind = DMR_BURST_PI_HEADER, .sync = DMR_SYNC_TS2, .cc = 1, .crc_ok = true, .in_step = true,
				  .len = 12, .ts = 2 };
		uint16_t crc = (uint16_t)(fec_crc_ccitt(info, 10) ^ DMR_CRC_MASK_PI);

		both.listen.both_ts = both.listen.hear_all = true;
		setup(&both);
		memcpy(b.payload, info, 10);
		b.payload[10] = (uint8_t)(crc >> 8);
		b.payload[11] = (uint8_t)crc;
		sim_rx_at(&b, 0);
		run_ms(60);
		rx_header(lc, 1, 1, DMR_SYNC_TS1, false);
		run_ms(60);
		rx_header(lc, 1, 1, DMR_SYNC_TS1, true);
		run_ms(60);
		rx_header(lc, 1, 2, DMR_SYNC_TS2, false);
		run_ms(60);
		CHECK(V()->state == DMR_CALL_STATE_RX && !V()->caller.pi_header);
		rx_header(lc, 1, 2, DMR_SYNC_TS2, true);
		run_ms(500);
		setup(&c);
	}

	// The PI header reported again after a restart, or with no call yet: the keystream runs from the first report
	for (int cut = 0; cut < 2; cut++) {
		setup(&c);
		crypt_n = 0;
		if (cut) {
			rx_header(lc, 1, 0, DMR_SYNC_MS, false);
			run_ms(60);
		}
		rx_pi_header_burst(info, 1, true);
		run_ms(30);
		if (cut)
			sim_event(DMR_EV_SYNC_LOST, 0);
		run_ms(210);
		rx_pi_header_burst(info, 1, true);
		run_ms(180);
		rx_call(lc, 1, false, 0, 1, false, &frame);	// the second superframe
		CHECK(V()->caller.pi_header && crypt_n > 0 && crypt_log[crypt_n - 1].superframe == 1 &&
		      crypt_log[crypt_n - 1].voice_index == 5);
		rx_header(lc, 1, 0, DMR_SYNC_MS, true);
		run_ms(500);
	}

	// ... nor in a call joined late with it after a restart
	setup(&c);
	crypt_n = 0;
	rx_header(lc, 1, 0, DMR_SYNC_MS, false);
	run_ms(30);
	sim_event(DMR_EV_SYNC_LOST, 0);
	run_ms(30);
	rx_pi_header_burst(info, 1, true);
	run_ms(60);
	rx_call(lc, 1, false, 0, 2, false, &frame);
	rx_pi_header_burst(info, 1, true);
	rx_call(lc, 1, false, 0, 1, false, &frame);
	CHECK(crypt_n > 0 && crypt_log[crypt_n - 1].superframe == 2 && crypt_log[crypt_n - 1].voice_index == 5);
	rx_header(lc, 1, 0, DMR_SYNC_MS, true);
	run_ms(500);

	// A sender that repeats the PI header before the voice: superframe 0 still starts at the first burst A
	setup(&c);
	crypt_n = 0;
	rx_header(lc, 1, 0, DMR_SYNC_MS, false);
	run_ms(60);
	for (int i = 0; i < 5; i++) {
		rx_pi_header_burst(info, 1, true);
		run_ms(60);
	}
	rx_call(lc, 1, false, 0, 1, true, &frame);
	CHECK(crypt_n > 0 && crypt_log[crypt_n - 1].superframe == 0 && crypt_log[crypt_n - 1].voice_index == 5);
	run_ms(500);

	// A clear over right after an encrypted one whose terminator was missed is played as one: another talker's, then
	// the same one's
	for (int same = 0; same < 2; same++) {
		uint8_t clear[9];

		memcpy(clear, lc, 9);
		clear[2] = 0;
		clear[8] ^= !same;
		setup(&c);
		rx_header(lc, 1, 0, DMR_SYNC_MS, false);
		run_ms(60);
		rx_pi_header_burst(info, 1, true);
		run_ms(60);
		rx_call(lc, 1, false, 0, 1, false, &frame);
		run_ms(120);
		rx_header(clear, 1, 0, DMR_SYNC_MS, false);
		run_ms(60);
		CHECK(!V()->caller.encrypted && !V()->caller.pi_header);
		unsigned was = sink_log.frames;

		rx_call(clear, 1, false, 0, 1, true, &frame);
		CHECK(sink_log.frames == was + 18);
		run_ms(500);
	}

	// One corrupted embedded LC, another talker's with no privacy, doesn't end the decryption
	{
		uint8_t bad[9];

		mk_lc(bad, 0, TG_TALK, 9997031);
		setup(&c);
		crypt_n = 0;
		rx_header(lc, 1, 0, DMR_SYNC_MS, false);
		run_ms(60);
		rx_pi_header_burst(info, 1, true);
		run_ms(60);
		rx_call(lc, 1, false, 0, 1, false, &frame);
		rx_call(bad, 1, false, 0, 1, false, &frame);
		rx_call(lc, 1, false, 0, 2, false, &frame);
		CHECK(V()->caller.pi_header && crypt_n > 0 && crypt_log[crypt_n - 1].superframe == 3 &&
		      crypt_log[crypt_n - 1].voice_index == 5);
		rx_header(lc, 1, 0, DMR_SYNC_MS, true);
		run_ms(500);
	}

	// A corrupted embedded LC to a talkgroup not listened to, then none readable for longer than the slots count: the
	// superframes missed are counted from the last burst played
	{
		uint8_t bad[9];

		mk_lc(bad, 0, 4242, 9997031);
		setup(&c);
		crypt_n = 0;
		rx_header(lc, 1, 0, DMR_SYNC_MS, false);
		run_ms(60);
		rx_pi_header_burst(info, 1, true);
		run_ms(60);
		rx_call(lc, 1, false, 0, 1, false, &frame);
		rx_call(bad, 1, false, 0, 1, false, &frame);
		for (int i = 0; i < 36; i++) {
			rx_voice((uint8_t)(i % 6), 1, 0, DMR_SYNC_MS, &frame, NULL, false);
			run_ms(60);
		}
		rx_call(lc, 1, false, 0, 2, false, &frame);
		CHECK(crypt_n > 0 && crypt_log[crypt_n - 1].superframe == 9 && crypt_log[crypt_n - 1].voice_index == 5);
		rx_header(lc, 1, 0, DMR_SYNC_MS, true);
		run_ms(500);
	}

	// The next over found in the one before (the terminator missed), its PI header before the LC header taken: decrypted,
	// also with no privacy in the LC
	for (int priv = 0; priv < 2; priv++) {
		uint8_t next[9], info2[10];

		memcpy(next, lc, 9);
		next[8] ^= 1;
		next[2] = priv ? next[2] : 0;
		memcpy(info2, info, 10);
		info2[6] ^= 1;
		setup(&c);
		crypt_n = 0;
		rx_header(lc, 1, 0, DMR_SYNC_MS, false);
		run_ms(60);
		rx_pi_header_burst(info, 1, true);
		run_ms(60);
		rx_call(lc, 1, false, 0, 1, false, &frame);
		run_ms(120);
		rx_pi_header_burst(info2, 1, true);
		run_ms(60);
		rx_header(next, 1, 0, DMR_SYNC_MS, false);
		run_ms(60);
		CHECK(V()->caller.pi_header && V()->caller.encrypted);
		unsigned was = crypt_n;

		rx_call(next, 1, false, 0, 1, true, &frame);
		CHECK(crypt_n > was && crypt_log[crypt_n - 1].superframe == 0);
		run_ms(500);
	}

	// The superframe count doesn't start over in the voice, but after a voice LC header it is the next over's (the
	// terminator missed)
	setup(&c);
	crypt_n = 0;
	rx_header(lc, 1, 0, DMR_SYNC_MS, false);
	run_ms(60);
	rx_pi_header_burst(info, 1, true);
	run_ms(60);
	rx_call(lc, 1, false, 0, 1, false, &frame);
	for (int i = 0; i < 6; i++) {
		if (i == 2)
			rx_pi_header_burst(info, 1, true);
		rx_voice((uint8_t)i, 1, 0, DMR_SYNC_MS, &frame, i == 5 ? lc : NULL, false);
		run_ms(60);
	}
	CHECK(crypt_n > 0 && crypt_log[crypt_n - 1].superframe == 1 && crypt_log[crypt_n - 1].voice_index == 5);
	run_ms(180);
	rx_header(lc, 1, 0, DMR_SYNC_MS, false);
	run_ms(60);
	rx_pi_header_burst(info, 1, true);
	run_ms(60);
	rx_call(lc, 1, false, 0, 1, false, &frame);
	CHECK(crypt_log[crypt_n - 1].superframe == 0 && crypt_log[crypt_n - 1].voice_index == 5);
	rx_header(lc, 1, 0, DMR_SYNC_MS, true);
	run_ms(500);

	// The same caller's next over, the terminator and its own PI header missed: not decrypted with the last over's
	setup(&c);
	rx_header(lc, 1, 0, DMR_SYNC_MS, false);
	run_ms(60);
	rx_pi_header_burst(info, 1, true);
	run_ms(60);
	rx_call(lc, 1, false, 0, 1, false, &frame);
	run_ms(180);
	crypt_n = 0;
	rx_header(lc, 1, 0, DMR_SYNC_MS, false);
	run_ms(120);
	rx_call(lc, 1, false, 0, 1, false, &frame);
	CHECK(V()->caller.encrypted && !V()->caller.pi_header && crypt_n == 0);
	rx_header(lc, 1, 0, DMR_SYNC_MS, true);
	run_ms(500);

	// Too old: the PI header of an over before
	crypt_n = 0;
	rx_pi_header_burst(info, 1, true);
	run_ms(900);
	rx_call(lc, 1, false, 0, 2, false, &frame);	// the LC comes 1.2 s after the PI header
	CHECK(V()->caller.late_entry && !V()->caller.pi_header && crypt_n == 0);
	rx_header(lc, 1, 0, DMR_SYNC_MS, true);
	run_ms(500);

	// No key for the call's key ID: not played
	crypt_key_id = 6;
	setup(&c);
	rx_call(lc, 1, true, 0, 0, false, &frame);
	rx_pi_header_burst(info, 1, true);
	run_ms(60);
	rx_call(lc, 1, false, 0, 1, false, &frame);
	CHECK(sink_log.frames == 0);
	rx_header(lc, 1, 0, DMR_SYNC_MS, true);
	run_ms(500);
	crypt_key_id = 5;

	// A stray PI header, then a clear call (service options 0) by late entry: played clear, never through the hook
	setup(&c);
	crypt_n = 0;
	uint8_t clear[9];

	mk_lc(clear, 0, TG_TALK, 9997030);
	rx_pi_header_burst(info, 1, true);
	run_ms(60);
	rx_call(clear, 1, false, 0, 2, false, &frame);
	CHECK(!V()->caller.pi_header && !V()->caller.encrypted && crypt_n == 0 && sink_log.frames > 0);
	rx_header(clear, 1, 0, DMR_SYNC_MS, true);
	run_ms(500);

	// The modem's slot counter steps back mid-call (an engine restarted it): the time places the burst, not a
	// difference of nearly 2^32 slots
	setup(&c);
	crypt_n = 0;
	for (int h = 0; h < 3; h++) {
		rx_header(lc, 1, 0, DMR_SYNC_MS, false);
		run_ms(60);
	}
	rx_pi_header_burst(info, 1, true);
	run_ms(60);
	for (uint8_t i = 0; i < 7; i++) {
		dmr_burst_t b;

		memset(&b, 0, sizeof(b));
		b.kind = DMR_BURST_VOICE;
		b.voice_index = (uint8_t)(i % 6);
		b.sync = b.voice_index == 0 ? DMR_SYNC_MS : DMR_SYNC_NONE;
		b.cc = 1;
		b.crc_ok = true;
		b.in_step = true;
		b.len = 27;
		sim_rx_at(&b, i < 6 ? 5000u + 2u * i : 100u);
		run_ms(60);
	}
	CHECK(crypt_n == 7);
	if (crypt_n == 7)
		CHECK(crypt_log[6].superframe == 1 && crypt_log[6].voice_index == 0);
	rx_header(lc, 1, 0, DMR_SYNC_MS, true);
	run_ms(500);
}

// Every voice burst F on air (at least two) carries want (0: a null message)
static void check_burst_f(uint32_t want)
{
	unsigned n = 0;

	for (unsigned i = 0; i < sim.air_count; i++) {
		const sim_air_t *a = &sim.air[i];

		if (a->kind != DMR_BURST_VOICE || a->voice_index != 5)
			continue;
		CHECK(((uint32_t)a->emb[0] << 24 | (uint32_t)a->emb[1] << 16 | (uint32_t)a->emb[2] << 8 | a->emb[3]) == want);
		n++;
	}
	CHECK(n >= 2);
}

// An encrypted over: voice LC headers with FID 0x10 and the privacy option, our PI header with the new MI, then every
// voice burst through the hook with its superframe
static void test_crypt_tx(void)
{
	dmr_call_config_t c = base_cfg();
	dmr_call_stats_t st;

	c.crypt = crypt_hook;
	c.crypt_mi = crypt_mi;
	c.tx_crypt_alg = 0x25;
	c.tx_crypt_key_id = 5;
	c.tx_fid = 0x10;
	c.tx_svc = DMR_SVC_PRIVACY;
	setup(&c);
	crypt_tx_n = 0;
	dmr_call_ptt(true);
	run_ms(1500);
	dmr_call_ptt(false);
	run_ms(700);
	CHECK(V()->state == DMR_CALL_STATE_IDLE);

	unsigned i = 0;

	for (; i < DMR_CALL_TX_HEADERS; i++) {
		CHECK(sim.air[i].kind == DMR_BURST_VOICE_LC_HEADER);
		dmr_lc_t l;

		dmr_lc_unpack(sim.air[i].payload, &l);
		CHECK(l.fid == 0x10 && (l.svc & DMR_SVC_PRIVACY));
	}
	static const uint8_t want[10] = { 0x25, 0x10, 0x05, 0xCD, 0x65, 0x54, 0xE0 };
	uint8_t w[10];

	memcpy(w, want, 10);
	w[7] = (uint8_t)(TG_TALK >> 16);
	w[8] = (uint8_t)(TG_TALK >> 8);
	w[9] = (uint8_t)TG_TALK;
	uint16_t crc = (uint16_t)(fec_crc_ccitt(w, 10) ^ DMR_CRC_MASK_PI);

	CHECK(sim.air[i].kind == DMR_BURST_PI_HEADER && sim.air[i].len == 12 && sim.air[i].host_crc);
	CHECK(memcmp(sim.air[i].payload, w, 10) == 0 && sim.air[i].payload[10] == (uint8_t)(crc >> 8) &&
	      sim.air[i].payload[11] == (uint8_t)crc);
	i++;

	unsigned v = 0;

	for (; i < sim.air_count && sim.air[i].kind == DMR_BURST_VOICE; i++, v++) {
		CHECK(sim.air[i].voice_index == v % 6);
	}
	CHECK(v >= 18 && v % 6 == 0 && crypt_tx_n == v);
	for (unsigned n = 0; n < crypt_tx_n && n < 64; n++) {
		const struct dmr_crypt_pos *p = &crypt_log[n];

		CHECK(p->alg == 0x25 && p->key_id == 5 && p->mi == 0xCD6554E0 && p->superframe == n / 6 &&
		      p->voice_index == n % 6);
	}
	dmr_call_get_stats(&st);
	CHECK(st.tx_pi_headers == 1);
	// The late-entry field in every burst F: a receiver that missed the PI header has the ALG and key ID (issue 864)
	check_burst_f(dmrFecPrivacyField(0x25, 5));

	// A clear over after it has none
	dmr_call_config_t clear = base_cfg();

	sim.air_count = 0;
	dmr_call_configure(&clear);
	dmr_call_ptt(true);
	run_ms(1500);
	dmr_call_ptt(false);
	run_ms(700);
	check_burst_f(0);

	// The key gone: the over goes out as silence, never in the clear
	crypt_key_id = 6;
	setup(&c);
	crypt_tx_n = 0;
	dmr_call_ptt(true);
	run_ms(600);
	dmr_call_ptt(false);
	run_ms(700);
	for (unsigned k = 0; k < sim.air_count; k++)
		if (sim.air[k].kind == DMR_BURST_VOICE)
			for (int f = 0; f < 3; f++)
				CHECK(memcmp(&sim.air[k].payload[f * 9], dmr_ambe_silence, 9) == 0);
	crypt_key_id = 5;

	// A position set: no GPS Info LC on an encrypted over (the embedded LC is in the clear)
	dmr_gps_t g = { .err = 1, .lat = 450000000, .lon = -900000000 };

	setup(&c);
	dmr_call_set_tx_gps(&g);
	dmr_call_ptt(true);
	run_ms(6000);
	dmr_call_ptt(false);
	run_ms(700);
	dmr_call_get_stats(&st);
	CHECK(st.tx_pi_headers == 1 && st.tx_gps_lcs == 0);
	dmr_call_set_tx_gps(NULL);

	// Encryption required and no hook (or no MI): the over is refused, nothing goes on air
	dmr_call_config_t r = base_cfg();

	r.tx_crypt_required = true;
	setup(&r);
	dmr_call_ptt(true);
	run_ms(600);
	CHECK(V()->phase == DMR_CALL_PHASE_TX_DENIED && V()->tx_error == DMR_TX_ERR_CRYPT);
	dmr_call_ptt(false);
	run_ms(700);
	for (unsigned k = 0; k < sim.air_count; k++)
		CHECK(sim.air[k].kind != DMR_BURST_VOICE && sim.air[k].kind != DMR_BURST_VOICE_LC_HEADER);
	r = c;
	r.tx_crypt_required = true;
	r.crypt_mi = crypt_mi_none;
	setup(&r);
	dmr_call_ptt(true);
	run_ms(600);
	CHECK(V()->phase == DMR_CALL_PHASE_TX_DENIED && V()->tx_error == DMR_TX_ERR_CRYPT);
	dmr_call_ptt(false);
	run_ms(700);
	for (unsigned k = 0; k < sim.air_count; k++)
		CHECK(sim.air[k].kind != DMR_BURST_VOICE && sim.air[k].kind != DMR_BURST_VOICE_LC_HEADER);
}

static void test_pi_header_and_emergency(void)
{
	dmr_call_config_t c = base_cfg();
	uint8_t lc[9];
	// As measured on air (AES-256, FID 0x10, key ID 1, MI 0xCD6554E0): the key ID is octet 2, not octet 1
	static const uint8_t info[10] = { 0x25, 0x10, 0x01, 0xCD, 0x65, 0x54, 0xE0, 0x00, 0x00, 0x01 };
	unsigned frame = 1;
	dmr_call_stats_t st;

	// Header, PI header, voice: the call is marked protected with the PI octets; no key, so nothing plays
	setup(&c);
	mk_lc(lc, 0, TG_TALK, 9997030);
	rx_header(lc, 1, 0, DMR_SYNC_MS, false);
	run_ms(60);
	CHECK(!V()->caller.encrypted && !V()->caller.pi_header);
	rx_pi_header_burst(info, 1, false);	// a bad CRC is ignored
	run_ms(60);
	CHECK(!V()->caller.pi_header);
	rx_pi_header_burst(info, 1, true);
	run_ms(60);
	CHECK(V()->caller.pi_header && V()->caller.encrypted && V()->caller.pi_alg == 0x25 && V()->caller.pi_key == 0x01 &&
	      V()->caller.pi_mi == 0xCD6554E0u);
	rx_call(lc, 1, false, 0, 1, true, &frame);
	CHECK(sink_log.frames == 0 && V()->last_heard.pi_header);
	dmr_call_get_stats(&st);
	CHECK(st.rx_pi_headers == 1 && st.rx_encrypted_calls == 1 && st.rx_calls == 1);

	// PI header heard, voice LC header missed: the late entry takes it (its LC has the privacy option)
	run_ms(1000);
	mk_lc(lc, 0, TG_TALK, 9997006);
	lc[2] = DMR_SVC_PRIVACY;
	rx_pi_header_burst(info, 1, true);
	run_ms(60);
	rx_call(lc, 1, false, 0, 1, false, &frame);
	CHECK(V()->caller.late_entry && V()->caller.pi_header && V()->caller.encrypted && V()->caller.pi_key == 0x01 &&
	      V()->caller.pi_mi == 0xCD6554E0u);
	rx_header(lc, 1, 0, DMR_SYNC_MS, true);
	run_ms(500);

	// Emergency service option: flagged for the screens and counted
	setup(&c);
	mk_lc(lc, 0, TG_TALK, 9997030);
	lc[2] = DMR_SVC_EMERGENCY;
	rx_call(lc, 1, true, 0, 1, false, &frame);
	CHECK(V()->caller.emergency && !V()->caller.encrypted && sink_log.frames == 18);
	rx_header(lc, 1, 0, DMR_SYNC_MS, true);
	run_ms(60);
	CHECK(V()->last_heard.emergency);
	dmr_call_get_stats(&st);
	CHECK(st.rx_emergency_calls == 1);
	// ... and an emergency call to a talkgroup we don't listen to is still shown (busy), with the flag
	mk_lc(lc, 0, 5555, 9997030);
	lc[2] = DMR_SVC_EMERGENCY;
	rx_call(lc, 1, true, 0, 1, false, &frame);
	CHECK(V()->phase == DMR_CALL_PHASE_RX_BUSY && V()->caller.emergency);
	rx_header(lc, 1, 0, DMR_SYNC_MS, true);
	run_ms(500);

	// Late entry (no header): the option from an embedded LC counts once the next superframe's LC agrees (issue 1652)
	setup(&c);
	mk_lc(lc, 0, TG_TALK, 9997030);
	lc[2] = DMR_SVC_EMERGENCY;
	rx_call(lc, 1, false, 0, 1, false, &frame);
	CHECK(V()->state == DMR_CALL_STATE_RX && !V()->caller.emergency);	// one LC so far
	rx_call(lc, 1, false, 0, 1, false, &frame);
	CHECK(V()->caller.emergency);
	rx_call(lc, 1, false, 0, 1, true, &frame);
	dmr_call_get_stats(&st);
	CHECK(st.rx_emergency_calls == 1);

	// ... or at once when a header with the same LC follows (the talker keyed again)
	run_ms(1000);
	setup(&c);
	rx_call(lc, 1, false, 0, 1, false, &frame);
	CHECK(V()->state == DMR_CALL_STATE_RX && !V()->caller.emergency);
	rx_header(lc, 1, 0, DMR_SYNC_MS, false);
	run_ms(60);
	CHECK(V()->state == DMR_CALL_STATE_RX && V()->caller.emergency);

	// One corrupted embedded LC with the option, the call's real LC after it: never an emergency
	run_ms(1000);
	setup(&c);
	uint8_t bad[9];
	mk_lc(lc, 0, TG_TALK, 9997030);
	memcpy(bad, lc, sizeof(bad));
	bad[2] = DMR_SVC_EMERGENCY;
	rx_call(bad, 1, false, 0, 1, false, &frame);
	CHECK(!V()->caller.emergency);
	rx_call(lc, 1, false, 0, 3, true, &frame);
	CHECK(!V()->caller.emergency && !V()->last_heard.emergency);
	dmr_call_get_stats(&st);
	CHECK(st.rx_emergency_calls == 0);
}

static void test_private_calls(void)
{
	dmr_call_config_t c = base_cfg();
	uint8_t lc[9];
	unsigned frame = 1;
	dmr_call_stats_t st;

	c.reply_window_s = 4;
	c.reply_window_private_s = 12;
	setup(&c);
	// To us: played, reply target is the caller (private) for the private window
	mk_lc(lc, DMR_FLCO_UNIT_VOICE, OWN_ID, 9997030);
	rx_call(lc, 1, true, 0, 1, true, &frame);
	CHECK(sink_log.begins == 1 && sink_log.caller.to_us && !sink_log.caller.group && sink_log.frames == 18);
	CHECK(V()->reply_active && V()->tx_target.id == 9997030 && V()->tx_target.private_call && V()->reply_s == 12);
	// PTT in the window: a private call back
	dmr_call_ptt(true);
	run_ms(400);
	dmr_call_ptt(false);
	run_ms(800);
	CHECK(sim.air[0].payload[0] == DMR_FLCO_UNIT_VOICE);
	dmr_lc_t l;
	dmr_lc_unpack(sim.air[0].payload, &l);
	CHECK(l.dst == 9997030 && l.src == OWN_ID);
	CHECK(V()->reply_active && V()->reply_s == 12);	// our call restarted the private window
	run_ms(13000);
	CHECK(!V()->reply_active);

	// To someone else: shown (busy) while it lasts, not played, no reply window
	mk_lc(lc, DMR_FLCO_UNIT_VOICE, 9997007, 9997030);
	rx_call(lc, 1, true, 0, 1, false, &frame);
	CHECK(V()->phase == DMR_CALL_PHASE_RX_BUSY && V()->caller.dst == 9997007 && !V()->caller.to_us &&
	      !V()->caller.group);
	rx_header(lc, 1, 0, DMR_SYNC_MS, true);
	run_ms(60);
	CHECK(sink_log.begins == 1 && !V()->reply_active);
	dmr_call_get_stats(&st);
	CHECK(st.rx_private_calls == 2 && st.rx_calls_played == 1);

	// A group call uses the group window
	mk_lc(lc, 0, TG_LIST, 9997030);
	rx_call(lc, 1, true, 0, 1, true, &frame);
	CHECK(V()->reply_active && !V()->tx_target.private_call && V()->reply_s == 4);

	// Private talk target (a contact or a typed ID): the header and terminator are unit to unit
	c = base_cfg();
	c.talk_target.id = 9997030;
	c.talk_target.private_call = true;
	setup(&c);
	dmr_call_ptt(true);
	run_ms(400);
	dmr_call_ptt(false);
	run_ms(800);
	unsigned v;
	mk_lc(lc, DMR_FLCO_UNIT_VOICE, 9997030, OWN_ID);
	check_tx_burst_sequence(0, lc, &v);
}

// Basic privacy end to end through the real hook: TX scrambles the voice parameter bits, a receiver with the key gets
// the encoder's frames back, one without it never plays them
static void test_basic_privacy(void)
{
	static dmrPrivacyKey_t key = { DMR_PRIVACY_MOTOROLA_BP, 7 };
	dmr_call_config_t c = base_cfg();

	c.privacy = dmrPrivacyCallHook;
	c.privacy_ctx = &key;
	c.tx_fid = dmrPrivacyFID(key.type, 0);
	c.tx_svc = dmrPrivacyServiceOptions(key.type, 0);
	setup(&c);
	dmr_call_ptt(true);
	run_ms(800);
	dmr_call_ptt(false);
	run_ms(800);
	CHECK(sim.air[0].payload[1] == 0x10 && sim.air[0].payload[2] == DMR_SVC_PRIVACY);

	// The source's frames are not valid AMBE FEC words, so compare the 49 parameter bits after the FEC decode
	unsigned voice = 0, same = 0;
	for (unsigned i = 0; i < sim.air_count; i++) {
		sim_air_t *a = &sim.air[i];
		if (a->kind != DMR_BURST_VOICE)
			continue;
		if ((voice + 1) * 3 > src.taken)
			break;	// the silence after the release
		uint8_t clear[27], bits_air[49], bits_clear[49];
		for (int f = 0; f < 3; f++) {
			unsigned n = voice * 3 + (unsigned)f;
			uint8_t src_frame[9], p[49];
			src_frame[0] = (uint8_t)(n + 1);
			for (int k = 1; k < 9; k++)
				src_frame[k] = (uint8_t)(0xA0 + k);
			// the hook takes the encoder's 49 bits as they are (no correction on TX) and re-encodes them
			dmrPrivacyAmbeExtract(src_frame, p);
			ambeFecEncode(p, &clear[f * 9]);
		}
		// Descramble what went on air with the key (as a receiver would) and compare with the clear frames
		uint8_t back[27];
		memcpy(back, a->payload, 27);
		dmrPrivacyCallHook(back, a->voice_index, false, &key);
		for (int f = 0; f < 3; f++) {
			ambeFecDecode(&back[f * 9], bits_air, NULL);
			ambeFecDecode(&clear[f * 9], bits_clear, NULL);
			if (memcmp(bits_air, bits_clear, 49) == 0)
				same++;
		}
		CHECK(memcmp(a->payload, clear, 27) != 0);	// scrambled on air
		voice++;
	}
	CHECK(voice >= 12 && same == voice * 3);

	// RX: a call scrambled with key 7; played (descrambled) with the key, dropped without
	uint8_t lc[9], plain[27], scr[27], p49[49];
	for (int f = 0; f < 3; f++) {
		for (int k = 0; k < 49; k++)
			p49[k] = (uint8_t)((k * 7 + f) & 1);
		ambeFecEncode(p49, &plain[f * 9]);
	}
	mk_lc(lc, 0, TG_TALK, 9997030);
	lc[1] = 0x10;
	lc[2] = DMR_SVC_PRIVACY;
	for (int pass = 0; pass < 2; pass++) {
		c = base_cfg();
		if (pass == 0) {
			c.privacy = dmrPrivacyCallHook;
			c.privacy_ctx = &key;
		}
		setup(&c);
		rx_header(lc, 1, 0, DMR_SYNC_MS, false);
		run_ms(60);
		for (int i = 0; i < 6; i++) {
			dmr_burst_t b;
			memset(&b, 0, sizeof(b));
			b.kind = DMR_BURST_VOICE;
			b.voice_index = (uint8_t)i;
			b.sync = i == 0 ? DMR_SYNC_MS : DMR_SYNC_NONE;
			b.cc = 1;
			b.crc_ok = true;
			b.in_step = true;
			b.len = 27;
			memcpy(scr, plain, 27);
			dmrPrivacyCallHook(scr, (uint8_t)i, true, &key);
			memcpy(b.payload, scr, 27);
			sim_rx(&b);
			run_ms(60);
		}
		CHECK(V()->caller.encrypted);
		if (pass == 0)
			CHECK(sink_log.frames == 18 && sink_log.losts == 0 && memcmp(sink_log.first, plain, 9) == 0);
		else
			CHECK(sink_log.frames == 0 && sink_log.losts == 18);
	}
}


// GPS Info LC (TS 102 361-2 7.1.1, FLCO 8): vectors built by hand from the field layout
static void test_gps_lc(void)
{
	// 45 N, 90 W, error < 20 m: longitude -90 * 2^25 / 360 = -0x800000 (25-bit 0x1800000), latitude 0x400000
	static const uint8_t v1[9] = { 0x08, 0x00, 0x03, 0x80, 0x00, 0x00, 0x40, 0x00, 0x00 };
	// 33.8688 S, 151.2093 E, error < 2 km: 0x0D70DA0 and 0xCFD4BF
	static const uint8_t v2[9] = { 0x08, 0x00, 0x06, 0xD7, 0x0D, 0xA0, 0xCF, 0xD4, 0xBF };
	uint8_t lc[9];
	dmr_gps_t g = { .err = 1, .lat = 450000000, .lon = -900000000 }, out;

	dmr_gps_encode(&g, lc);
	CHECK(memcmp(lc, v1, 9) == 0);
	CHECK(dmr_gps_decode(v1, &out) && out.err == 1 && out.lat == 450000000 && out.lon == -900000000);
	g = (dmr_gps_t){ .err = 3, .lat = -338688000, .lon = 1512093000 };
	dmr_gps_encode(&g, lc);
	CHECK(memcmp(lc, v2, 9) == 0);
	CHECK(dmr_gps_decode(v2, &out) && out.err == 3);
	CHECK(out.lat - g.lat <= 54 && g.lat - out.lat <= 54 && out.lon - g.lon <= 54 && g.lon - out.lon <= 54);
	// The field ends: +90 / +180 clamp to the largest step, -90 / -180 are exact
	g = (dmr_gps_t){ .err = 7, .lat = 900000000, .lon = 1800000000 };
	dmr_gps_encode(&g, lc);
	CHECK(lc[2] == 0x0E && lc[3] == 0xFF && lc[5] == 0xFF && lc[6] == 0x7F && lc[8] == 0xFF);
	g = (dmr_gps_t){ .err = 0, .lat = -900000000, .lon = -1800000000 };
	dmr_gps_encode(&g, lc);
	CHECK(lc[2] == 0x01 && lc[3] == 0x00 && lc[6] == 0x80 && lc[7] == 0x00);
	CHECK(dmr_gps_decode(lc, &out) && out.lat == -900000000 && out.lon == -1800000000);
	// Not GPS Info: another FLCO, a manufacturer's FID, or 0, 0 (no fix)
	memcpy(lc, v1, 9);
	lc[0] = DMR_FLCO_TA_HEADER;
	CHECK(!dmr_gps_decode(lc, &out));
	memcpy(lc, v1, 9);
	lc[1] = 0x10;
	CHECK(!dmr_gps_decode(lc, &out));
	static const uint8_t zero[9] = { 0x08, 0x00, 0x0E, 0, 0, 0, 0, 0, 0 };
	CHECK(!dmr_gps_decode(zero, &out));
	// The protect flag doesn't matter
	memcpy(lc, v1, 9);
	lc[0] |= 0x80;
	CHECK(dmr_gps_decode(lc, &out));
	// Error codes
	CHECK(dmr_gps_err_code(0) == 7 && dmr_gps_err_code(1) == 0 && dmr_gps_err_code(2) == 1 &&
	      dmr_gps_err_code(19) == 1 && dmr_gps_err_code(20) == 2 && dmr_gps_err_code(1999) == 3 &&
	      dmr_gps_err_code(200000) == 5 && dmr_gps_err_code(200001) == 6);
	CHECK(dmr_gps_err_m(1) == 20 && dmr_gps_err_m(5) == 200000 && dmr_gps_err_m(6) == 0 && dmr_gps_err_m(7) == 0);
	// Range and bearing: one degree east on the equator (111.2 km, 90), 0.1 degree north at 45 N (11.12 km, 0),
	// south-west, and across the date line
	uint32_t m;
	uint16_t b;
	dmr_gps_range(0, 0, 0, 10000000, &m, &b);
	CHECK(m > 111000 && m < 111400 && b == 90);
	dmr_gps_range(450000000, -900000000, 451000000, -900000000, &m, &b);
	CHECK(m > 11100 && m < 11140 && b == 0);
	dmr_gps_range(337490000, -843880000, 336490000, -844880000, &m, &b);	// 0.1 S, 0.1 W at 33.7 N
	CHECK(m > 14390 && m < 14540 && b >= 219 && b <= 221);	// 14.46 km, 219.8
	dmr_gps_range(0, 1795000000, 0, -1795000000, &m, &b);
	CHECK(m > 111000 && m < 111400 && b == 90);
	dmr_gps_range(100, 100, 100, 100, &m, &b);
	CHECK(m == 0 && b == 0);
	// A latitude difference past 32 bits (no real position, but any int32 may arrive): converted whole, not cut
	dmr_gps_range(INT32_MIN, 0, INT32_MAX, 0, &m, &b);
	CHECK(m > 47750000 && m < 47766000 && b == 0);
	dmr_gps_range(2000000000, 5, -2000000001, 0, &m, &b);
	CHECK(m > 44470000 && m < 44486000 && b == 180);
}

// GPS Info on the air: a caller's position is collected per call (and kept with the last heard), ours rides in the
// alias rotation
static void test_gps_call(void)
{
	dmr_call_config_t c = base_cfg();
	uint8_t lc[9], gps[9], ta[4][9], got[20][9];
	unsigned frame = 1;
	dmr_gps_t g = { .err = 1, .lat = 450000000, .lon = -900000000 };
	dmr_call_stats_t st;

	dmr_gps_encode(&g, gps);
	setup(&c);
	mk_lc(lc, 0, TG_TALK, 9997030);
	rx_call(lc, 1, true, 0, 1, false, &frame);
	CHECK(!V()->caller.gps_valid);
	for (int i = 0; i < 6; i++) {
		rx_voice((uint8_t)i, 1, 0, DMR_SYNC_MS, &frame, i == 5 ? gps : NULL, false);
		run_ms(60);
	}
	CHECK(V()->caller.gps_valid && V()->caller.gps.lat == g.lat && V()->caller.gps.lon == g.lon &&
	      V()->caller.gps.err == 1);
	dmr_call_get_stats(&st);
	CHECK(st.rx_gps == 1);
	rx_header(lc, 1, 0, DMR_SYNC_MS, true);	// terminator
	run_ms(20);
	CHECK(V()->last_heard.gps_valid && V()->last_heard.gps.lat == g.lat);
	// A new talker starts without a position
	mk_lc(lc, 0, TG_TALK, 9997006);
	rx_call(lc, 1, true, 0, 1, false, &frame);
	CHECK(V()->caller.src == 9997006 && !V()->caller.gps_valid);

	// TX: GPS Info alone takes every other superframe
	c = base_cfg();
	setup(&c);
	dmr_call_set_tx_gps(&g);
	dmr_call_ptt(true);
	run_ms(360 * 6);
	dmr_call_ptt(false);
	run_ms(1200);
	mk_lc(lc, 0, TG_TALK, OWN_ID);
	int sfs = air_superframe_lcs(got, 20);
	CHECK(sfs >= 6);
	int rot_sfs = 0;
	for (int k = 0; k < sfs; k++) {
		rot_sfs += tx_rot_at(k, 1) >= 0;
		CHECK(memcmp(got[k], tx_rot_at(k, 1) >= 0 ? gps : lc, 9) == 0);
	}
	dmr_call_get_stats(&st);
	CHECK(st.tx_gps_lcs == (uint32_t)rot_sfs && st.tx_alias_lcs == 0);

	// A modem that can't send GPS Info mid-call (tx_no_gps_lc): the position set, the voice LC only
	modem_under_test = &sim_modem_no_gps;
	setup(&c);
	dmr_call_set_tx_gps(&g);
	dmr_call_ptt(true);
	run_ms(360 * 4);
	dmr_call_ptt(false);
	run_ms(1200);
	sfs = air_superframe_lcs(got, 20);
	CHECK(sfs >= 4);
	for (int k = 0; k < sfs; k++)
		CHECK(memcmp(got[k], lc, 9) == 0);
	dmr_call_get_stats(&st);
	CHECK(st.tx_gps_lcs == 0);
	modem_under_test = &sim_modem;

	// With a talker alias: header, block 1, block 2, GPS in every other superframe after the lead
	strcpy(c.tx_alias, "Q0TEST Charlie");
	c.tx_alias_format = DMR_TA_ISO8;
	setup(&c);
	dmr_call_set_tx_gps(&g);
	int n = dmr_ta_encode(c.tx_alias, DMR_TA_ISO8, ta);
	memcpy(ta[n], gps, 9);
	dmr_call_ptt(true);
	run_ms(360 * 12);
	dmr_call_ptt(false);
	run_ms(1200);
	sfs = air_superframe_lcs(got, 20);
	CHECK(sfs >= 12);
	for (int k = 0; k < sfs; k++)
		CHECK(memcmp(got[k], tx_rot_at(k, n + 1) >= 0 ? ta[tx_rot_at(k, n + 1)] : lc, 9) == 0);
	dmr_call_get_stats(&st);
	CHECK(st.tx_gps_lcs >= 1 && st.tx_alias_lcs >= 3);

	// Cleared: the voice LC only
	c = base_cfg();
	setup(&c);
	dmr_call_set_tx_gps(NULL);
	dmr_call_ptt(true);
	run_ms(360 * 3);
	dmr_call_ptt(false);
	run_ms(1200);
	sfs = air_superframe_lcs(got, 20);
	CHECK(sfs >= 3);
	for (int k = 0; k < sfs; k++)
		CHECK(memcmp(got[k], lc, 9) == 0);
}

// ---------------------------------------------------------------------------------------------------------------
// SFR user (docs/spec/sfr.md 4)

// A call as a user of a single frequency repeater hears it: each burst from the talker on the inbound slot (TS1 sync
// on burst A) and, 90 ms later, the repeater's copy on the outbound slot (TS2 sync). direct_until: the talker's copies
// stop after this many bursts (out of range), -1 = all heard
static void sfr_rx_call(const uint8_t lc[9], int superframes, int direct_until)
{
	int n = 3 + superframes * 6 + 1;	// headers, voice, terminator
	unsigned fd = 1, fr = 1;

	for (int step = 0; step < 2 * n + 3; step++) {	// 30 ms steps; burst k direct at step 2k, repeated at 2k + 3
		for (int copy = 0; copy < 2; copy++) {
			int k = copy == 0 ? step / 2 : (step - 3) / 2;
			bool due = copy == 0 ? (step % 2 == 0) : (step >= 3 && (step - 3) % 2 == 0);

			if (!due || k >= n || (copy == 0 && direct_until >= 0 && k >= direct_until))
				continue;
			int8_t ts = copy == 0 ? 1 : 2;
			uint8_t sync = copy == 0 ? DMR_SYNC_TS1 : DMR_SYNC_TS2;
			unsigned *f = copy == 0 ? &fd : &fr;

			if (k < 3) {
				rx_header(lc, 1, ts, sync, false);
			} else if (k < n - 1) {
				int v = (k - 3) % 6;

				rx_voice((uint8_t)v, 1, ts, sync, f, v == 5 ? lc : NULL, false);
			} else {
				rx_header(lc, 1, ts, sync, true);
			}
		}
		run_ms(30);
	}
}

static void test_sfr_user(void)
{
	dmr_call_config_t c = base_cfg();
	uint8_t lc[9];
	dmr_call_stats_t st;

	mk_lc(lc, DMR_FLCO_GROUP_VOICE, TG_LIST, 9997030);

	// Without the SFR role, the repeat on the other slot is dropped (the TDMA direct mode sync names it)
	setup(&c);
	sfr_rx_call(lc, 2, -1);
	dmr_call_get_stats(&st);
	CHECK(sink_log.begins == 1 && sink_log.frames == 36 && sink_log.losts == 0);
	CHECK(st.rx_ts_dropped >= 12 && st.rx_sfr_dup == 0);

	// SFR user hearing the repeat only (the default): the talker's copy is dropped, the repeat plays in full
	c.sfr_user = true;
	c.tx_sync = DMR_SYNC_TS1;
	c.rx_sync = DMR_SYNC_TS2;
	setup(&c);
	sfr_rx_call(lc, 2, -1);
	dmr_call_get_stats(&st);
	CHECK(sink_log.begins == 1 && sink_log.ends == 1 && sink_log.frames == 36 && sink_log.losts == 0);
	for (unsigned i = 0; i < 36; i++)
		CHECK(sink_log.seq[i] == (uint8_t)(i + 1));	// the repeat's own numbering: no talker frame played
	CHECK(st.rx_sfr_direct == 3 + 12 + 1 && st.rx_sfr_dup == 0 && st.rx_calls == 1);

	// ... and with only the talker in range, nothing plays
	setup(&c);
	{
		unsigned f = 1;

		for (int h = 0; h < 3; h++) {
			rx_header(lc, 1, 1, DMR_SYNC_TS1, false);
			run_ms(60);
		}
		for (int i = 0; i < 12; i++) {
			rx_voice((uint8_t)(i % 6), 1, 1, DMR_SYNC_TS1, &f, i % 6 == 5 ? lc : NULL, false);
			run_ms(60);
		}
	}
	dmr_call_get_stats(&st);
	CHECK(sink_log.begins == 0 && sink_log.frames == 0 && st.rx_calls == 0 && st.rx_sfr_direct == 15);

	// A modem that decodes one copy plays the one it found, with the same setting: the talker's, or the repeat
	hal_dmr_modem_t one = sim_modem;

	one.rx_one_copy = true;
	modem_under_test = &one;
	for (int repeat = 0; repeat < 2; repeat++) {
		uint8_t sync = repeat ? DMR_SYNC_TS2 : DMR_SYNC_TS1;
		unsigned f = 1;

		setup(&c);
		for (int h = 0; h < 3; h++) {
			rx_header(lc, 1, (int8_t)(1 + repeat), sync, false);
			run_ms(60);
		}
		for (int i = 0; i < 12; i++) {
			rx_voice((uint8_t)(i % 6), 1, (int8_t)(1 + repeat), sync, &f, i % 6 == 5 ? lc : NULL, false);
			run_ms(60);
		}
		dmr_call_get_stats(&st);
		CHECK(sink_log.begins == 1 && sink_log.frames == 36 && sink_log.losts == 0);
		CHECK(st.rx_calls == 1 && st.rx_sfr_direct == 0);

		// Data has no such limit: only the repeat's counts, or a packet would come twice
		dmr_burst_t b = { .kind = DMR_BURST_CSBK, .sync = sync, .cc = 1, .crc_ok = true, .in_step = true, .len = 12,
				  .ts = (int8_t)(1 + repeat) };

		sim_rx_at(&b, 0);
		run_ms(60);
		dmr_call_get_stats(&st);
		CHECK(st.rx_sfr_direct == !repeat);
	}
	// The talker lost, the repeat found: one call, on the other slot
	unsigned r = 1;

	setup(&c);
	for (int copy = 0; copy < 2; copy++) {
		uint8_t sync = copy ? DMR_SYNC_TS2 : DMR_SYNC_TS1;

		if (copy == 0) {
			rx_header(lc, 1, 1, sync, false);
			run_ms(60);
		}
		for (int i = 0; i < 6; i++) {
			rx_voice((uint8_t)i, 1, (int8_t)(1 + copy), sync, &r, i == 5 ? lc : NULL, false);
			run_ms(60);
		}
		run_ms(copy ? 0 : 700);
	}
	dmr_call_get_stats(&st);
	CHECK(st.rx_calls == 1 && st.rx_calls_resumed == 1);

	// An answer in the repeater's hang time: the last over's terminators, still sent on the other slot, don't end it
	uint8_t last[9];

	dmr_lc_pack(&(dmr_lc_t){ .flco = DMR_FLCO_GROUP_VOICE, .dst = 9, .src = 7654321 }, last);
	uint8_t ts1 = c.tx_sync, ts2 = c.rx_sync;

	for (int bs = 0; bs < 2; bs++) {	// TS framing, then BS framing, where the repeat has no slot number
		uint8_t own = bs ? DMR_SYNC_MS : DMR_SYNC_TS1, rpt = bs ? DMR_SYNC_BS : DMR_SYNC_TS2;

		c.tx_sync = own;
		c.rx_sync = rpt;
		setup(&c);
		for (int h = 0; h < 3; h++) {
			rx_header(lc, 1, 1, own, false);
			run_ms(30);
			rx_header(last, 1, bs ? 0 : 2, rpt, true);
			run_ms(30);
		}
		for (int i = 0; i < 6; i++) {
			rx_voice((uint8_t)i, 1, 1, own, &r, i == 5 ? lc : NULL, false);
			run_ms(60);
		}
		dmr_call_get_stats(&st);
		CHECK(sink_log.begins == 1 && sink_log.ends == 0 && sink_log.frames == 18 && st.rx_calls == 1);
		rx_header(lc, 1, 1, own, true);
		run_ms(60);
		CHECK(sink_log.ends == 1);
	}
	c.tx_sync = ts1;
	c.rx_sync = ts2;

	// The call's own terminator lost, the repeat's heard after it: the end. Not in its voice, where it is the last over's,
	// nor after one lost burst: a repeater that lost the talker sends it too
	// Type 0 reports with a bad CRC in between (gotchas 1.17) aren't voice
	for (int quiet = 0; quiet < 3; quiet++) {
		setup(&c);
		rx_header(lc, 1, 1, DMR_SYNC_TS1, false);
		run_ms(60);
		for (int i = 0; i < 6; i++) {
			rx_voice((uint8_t)i, 1, 1, DMR_SYNC_TS1, &r, i == 5 ? lc : NULL, false);
			run_ms(i == 5 ? 30 : 60);
		}
		for (int i = 0; i < quiet; i++) {
			rx_pi_header_burst((const uint8_t[10]){ 0 }, 1, false);
			run_ms(80);
		}
		rx_header(lc, 1, 2, DMR_SYNC_TS2, true);
		run_ms(10);
		dmr_call_get_stats(&st);
		CHECK(st.rx_end_term == (quiet == 2));
	}

	// ... also in a call that isn't played: its voice is there all the same
	{
		uint8_t unl[9];

		mk_lc(unl, DMR_FLCO_GROUP_VOICE, 4242, 9997030);
		setup(&c);
		rx_header(unl, 1, 1, DMR_SYNC_TS1, false);
		run_ms(60);
		for (int i = 0; i < 12; i++) {
			rx_voice((uint8_t)(i % 6), 1, 1, DMR_SYNC_TS1, &r, i % 6 == 5 ? unl : NULL, false);
			run_ms(30);
			rx_header(unl, 1, 2, DMR_SYNC_TS2, true);
			run_ms(30);
		}
		dmr_call_get_stats(&st);
		CHECK(st.rx_end_term == 0 && st.rx_calls == 1 && sink_log.frames == 0);
		// ... and once that stopped, its end
		for (int i = 0; i < 4; i++) {
			rx_header(unl, 1, 2, DMR_SYNC_TS2, true);
			run_ms(30);
			rx_pi_header_burst((const uint8_t[10]){ 0 }, 1, false);
			run_ms(30);
		}
		dmr_call_get_stats(&st);
		CHECK(st.rx_end_term == 1 && V()->state == DMR_CALL_STATE_IDLE);
	}

	// The next talker found on the other copy, the last one's terminator missed: that copy's terminator ends the call
	for (int same = 0; same < 2; same++) {
		setup(&c);
		rx_header(last, 1, 1, DMR_SYNC_TS1, false);
		run_ms(60);
		rx_voice(0, 1, 1, DMR_SYNC_TS1, &r, NULL, false);
		run_ms(240);
		rx_header(same ? last : lc, 1, 2, DMR_SYNC_TS2, false);
		run_ms(60);
		for (int i = 0; i < 6; i++) {
			rx_voice((uint8_t)i, 1, 2, DMR_SYNC_TS2, &r, i == 5 ? (same ? last : lc) : NULL, false);
			run_ms(60);
		}
		rx_header(same ? last : lc, 1, 2, DMR_SYNC_TS2, true);
		run_ms(30);
		dmr_call_get_stats(&st);
		CHECK(st.rx_end_term == 1 && V()->state == DMR_CALL_STATE_IDLE);
	}

	// The repeat's last header after the talker's, just before the voice (a PI header between): the call is still on the
	// talker's copy, and ends by its terminator
	setup(&c);
	rx_header_at(lc, 1, 1, DMR_SYNC_TS1, false, 100);
	run_ms(210);
	rx_header_at(lc, 1, 2, DMR_SYNC_TS2, false, 107);
	run_ms(30);
	for (int i = 0; i < 6; i++) {
		rx_voice_at((uint8_t)i, 1, 1, DMR_SYNC_TS1, &r, i == 5 ? lc : NULL, false, 108u + 2u * (unsigned)i);
		run_ms(60);
	}
	rx_header_at(lc, 1, 1, DMR_SYNC_TS1, true, 120);
	run_ms(30);
	dmr_call_get_stats(&st);
	CHECK(st.rx_end_term == 1 && sink_log.frames == 18 && V()->state == DMR_CALL_STATE_IDLE);

	// Three bursts lost in a fade are concealed, and nothing after them is taken for another copy
	unsigned g = 1;

	setup(&c);
	rx_header(lc, 1, 2, DMR_SYNC_TS2, false);
	run_ms(60);
	for (int i = 0; i < 24; i++) {
		if (i < 13 || i > 15)
			rx_voice((uint8_t)(i % 6), 1, 2, DMR_SYNC_TS2, &g, i % 6 == 5 ? lc : NULL, false);
		run_ms(60);
	}
	dmr_call_get_stats(&st);
	CHECK(sink_log.frames == 63 && sink_log.losts == 9 && st.rx_sfr_dup == 0);

	// The same caller again after a missed terminator: nothing before the new over's burst A was lost
	setup(&c);
	rx_header(lc, 1, 2, DMR_SYNC_TS2, false);
	run_ms(60);
	for (int i = 0; i < 8; i++) {
		if (i == 1) {
			run_ms(180);
			rx_header(lc, 1, 2, DMR_SYNC_TS2, false);
			run_ms(60);
		}
		rx_voice((uint8_t)(i == 0 ? 0 : i - 1), 1, 2, DMR_SYNC_TS2, &g, i == 6 ? lc : NULL, false);
		run_ms(60);
	}
	CHECK(sink_log.frames == 24 && sink_log.losts == 0);

	// The repeater's data is taken while the talker's copy of a call is open
	setup(&c);
	rx_header(lc, 1, 1, DMR_SYNC_TS1, false);
	run_ms(60);
	rx_voice(0, 1, 1, DMR_SYNC_TS1, &g, NULL, false);
	run_ms(90);
	dmr_burst_t other = { .kind = DMR_BURST_CSBK, .sync = DMR_SYNC_TS2, .cc = 1, .crc_ok = true, .in_step = true, .len = 12,
			      .ts = 2 };
	sim_rx_at(&other, 0);
	run_ms(30);
	dmr_call_get_stats(&st);
	CHECK(st.rx_ts_dropped == 0 && st.rx_sfr_direct == 0);

	// With MS framing the copies look alike: in a call, only the slot it was found on counts, as for data anywhere
	uint8_t tx_sync = c.tx_sync, rx_sync = c.rx_sync;

	c.tx_sync = c.rx_sync = DMR_SYNC_MS;
	setup(&c);
	rx_header(lc, 1, 2, DMR_SYNC_MS, false);
	run_ms(60);
	rx_voice(0, 1, 2, DMR_SYNC_MS, &g, NULL, false);
	run_ms(30);
	other.sync = DMR_SYNC_MS;
	other.ts = 1;
	sim_rx_at(&other, 0);
	run_ms(60);
	dmr_call_get_stats(&st);
	CHECK(st.rx_ts_dropped == 1);
	c.tx_sync = tx_sync;
	c.rx_sync = rx_sync;
	modem_under_test = &sim_modem;

	// Both, first arrival: each voice burst played once, in order, nothing concealed
	c.sfr_rx = DMR_SFR_RX_FIRST;
	setup(&c);
	sfr_rx_call(lc, 2, -1);
	dmr_call_get_stats(&st);
	CHECK(sink_log.begins == 1 && sink_log.ends == 1 && sink_log.frames == 36 && sink_log.losts == 0);
	for (unsigned i = 0; i < 36; i++)
		CHECK(sink_log.seq[i] == (uint8_t)(i + 1));
	CHECK(st.rx_ts_dropped == 0 && st.rx_sfr_dup == 12 && st.rx_calls == 1);
	run_ms(600);
	CHECK(V()->state == DMR_CALL_STATE_IDLE && sink_log.begins == 1);	// the repeat's tail started no second call

	// The talker fades out after the headers and burst C: the repeat carries the rest, still nothing concealed
	setup(&c);
	sfr_rx_call(lc, 2, 3 + 3);
	CHECK(sink_log.begins == 1 && sink_log.frames == 36 && sink_log.losts == 0);
	for (unsigned i = 0; i < 36; i++)
		CHECK(sink_log.seq[i] == (uint8_t)(i + 1));

	// Joined in the voice, the repeat a burst behind: its copy of an older burst isn't played
	setup(&c);
	for (int i = 0; i < 18; i++) {
		unsigned f = 1u + 3u * (unsigned)i, old = f - 3u;

		rx_voice((uint8_t)(i % 6), 1, 1, DMR_SYNC_TS1, &f, i % 6 == 5 ? lc : NULL, false);
		run_ms(30);
		if (i > 0)
			rx_voice((uint8_t)((i - 1) % 6), 1, 2, DMR_SYNC_TS2, &old, i % 6 == 0 ? lc : NULL, false);
		run_ms(30);
	}
	CHECK(sink_log.begins == 1 && sink_log.frames >= 36 && sink_log.losts == 0);
	for (unsigned i = 1; i < sink_log.frames; i++)
		CHECK(sink_log.seq[i] == (uint8_t)(sink_log.seq[i - 1] + 1));

	// Only the repeat heard (the talker out of range): a normal call on the outbound slot
	setup(&c);
	sfr_rx_call(lc, 1, 0);
	CHECK(sink_log.begins == 1 && sink_log.frames == 18 && sink_log.losts == 0);

	// TX: on the inbound slot with its TDMA direct mode sync; own timing with no repeater heard, impolite (the
	// repeater's hang would make a polite modem refuse)
	setup(&c);
	dmr_call_ptt(true);
	run_ms(400);
	dmr_call_ptt(false);
	run_ms(800);
	CHECK(sim.tx_begins == 1 && sim.first_timing == DMR_TIMING_OWN && sim.first_ts == 1);
	CHECK(sim.last_access == DMR_ACCESS_IMPOLITE);
	CHECK(sim.air_count > 4);
	for (unsigned i = 0; i < sim.air_count; i++)
		CHECK(sim.air[i].sync == DMR_SYNC_TS1);

	// The SFR repeats our own over on the outbound slot right after our terminator: our echo, not played. Without
	// the SFR role the repeat's slot is dropped anyway (the first case above)
	{
		uint8_t own[9];

		mk_lc(own, DMR_FLCO_GROUP_VOICE, TG_LIST, OWN_ID);
		setup(&c);
		own_call_then_idle();
		run_ms(100);
		sfr_rx_call(own, 0, 0);	// the repeat: headers and terminator, 330 ms
		CHECK(sink_log.begins == 0);
		// ... a parrot right after the repeat's terminator, inside the window, plays
		sfr_rx_call(own, 1, 0);
		CHECK(sink_log.begins == 1 && sink_log.ends == 1);
	}

	// The repeater's hang heard just now (idle bursts with TS2 sync): keyed in step with its slots, on TS1
	setup(&c);
	{
		dmr_burst_t b;

		memset(&b, 0, sizeof(b));
		b.kind = DMR_BURST_IDLE;
		b.sync = DMR_SYNC_TS2;
		b.ts = 2;
		b.cc = 1;
		b.crc_ok = true;
		b.in_step = true;
		sim_rx(&b);
	}
	run_ms(60);
	dmr_call_ptt(true);
	run_ms(100);
	CHECK(sim.tx_begins == 1 && sim.first_timing == DMR_TIMING_ALIGNED && sim.first_ts == 1);
	dmr_call_ptt(false);
	run_ms(800);
	// ... but not once it has been quiet longer than the modem keeps slot timing
	run_ms(DMR_CALL_ALIGN_MS);
	sim.tx_begins = 0;
	dmr_call_ptt(true);
	run_ms(100);
	CHECK(sim.tx_begins == 1 && sim.last_timing == DMR_TIMING_OWN);
	dmr_call_ptt(false);
	run_ms(800);

	// Plain DMO keeps MS sync
	c.sfr_user = false;
	setup(&c);
	dmr_call_ptt(true);
	run_ms(200);
	dmr_call_ptt(false);
	run_ms(800);
	CHECK(sim.air_count > 0 && sim.air[0].sync == DMR_SYNC_NONE);

	// ERDM user: the repeater's outbound color code is heard too; the modem passes every color code to the stack
	c = base_cfg();
	c.sfr_user = true;
	c.tx_sync = DMR_SYNC_MS;
	c.cc2 = 5;
	setup(&c);
	CHECK(sim.cc_filter == -1);
	{
		unsigned f = 1;

		rx_header(lc, 5, 2, DMR_SYNC_BS, false);
		run_ms(60);
		for (int i = 0; i < 6; i++) {
			rx_voice((uint8_t)i, 5, 2, DMR_SYNC_BS, &f, i == 5 ? lc : NULL, false);
			run_ms(60);
		}
		rx_header(lc, 7, 2, DMR_SYNC_BS, false);	// a third color code: not ours
	}
	run_ms(60);
	dmr_call_get_stats(&st);
	CHECK(sink_log.begins == 1 && sink_log.frames == 18 && st.rx_cc_dropped == 1);
}

// An encrypted call through a single frequency repeater, on a modem that decodes one copy: found as the repeat alone or
// the talker's copy alone, it is decrypted from its first burst for every receive mode, also with its headers missed
static void test_sfr_user_crypt(void)
{
	static const uint8_t info[10] = { 0x25, 0x10, 0x05, 0xCD, 0x65, 0x54, 0xE0, 0x00, 0x00, 0x01 };
	static const uint8_t mode[] = { DMR_SFR_RX_REPEATER, DMR_SFR_RX_FIRST, DMR_SFR_RX_DUALPATH };
	uint16_t crc = (uint16_t)(fec_crc_ccitt(info, 10) ^ DMR_CRC_MASK_PI);
	hal_dmr_modem_t one = sim_modem;

	one.rx_one_copy = true;
	modem_under_test = &one;
	for (unsigned run = 0; run < 3 * 2 * 2; run++) {
		dmr_call_config_t c = base_cfg();
		bool repeat = run & 1u, headers = !(run & 2u);
		int8_t ts = repeat ? 2 : 1;
		uint8_t sync = repeat ? DMR_SYNC_TS2 : DMR_SYNC_TS1, lc[9];
		uint32_t slot = repeat ? 1000 : 1001;
		dmr_call_stats_t st;
		unsigned f = 1;

		c.sfr_user = true;
		c.tx_sync = DMR_SYNC_TS1;
		c.rx_sync = DMR_SYNC_TS2;
		c.sfr_rx = mode[run / 4];
		c.crypt = crypt_hook;
		setup(&c);
		crypt_n = 0;
		mk_lc(lc, 0, TG_TALK, 9997030);
		lc[2] = DMR_SVC_PRIVACY;
		for (int h = 0; h < 2 && headers; h++, slot += 2) {
			rx_header_at(lc, 1, ts, sync, false, slot);
			run_ms(60);
		}
		dmr_burst_t b = { .kind = DMR_BURST_PI_HEADER, .sync = sync, .cc = 1, .crc_ok = true, .in_step = true, .len = 12,
				  .ts = ts };

		memcpy(b.payload, info, 10);
		b.payload[10] = (uint8_t)(crc >> 8);
		b.payload[11] = (uint8_t)crc;
		sim_rx_at(&b, slot);
		run_ms(60);
		for (int i = 0; i < 18; i++) {
			rx_voice((uint8_t)(i % 6), 1, ts, sync, &f, i % 6 == 5 ? lc : NULL, true);
			run_ms(60);
		}
		dmr_call_get_stats(&st);
		CHECK(V()->caller.pi_header && st.rx_calls == 1 && st.rx_enc_dropped == 0 && st.rx_sfr_direct == 0);
		// Headers missed: the call opens at the first burst F, its LC, and the superframes still count from the PI header
		CHECK(crypt_n == (headers ? 18 : 13));
		for (unsigned n = 0; n < crypt_n; n++) {
			unsigned v = n + 18 - crypt_n;

			CHECK(crypt_log[n].voice_index == v % 6 && crypt_log[n].superframe == v / 6 && crypt_log[n].mi == 0xCD6554E0);
		}
		rx_header(lc, 1, ts, sync, true);
		run_ms(500);
		CHECK(V()->state == DMR_CALL_STATE_IDLE);
	}
	modem_under_test = &sim_modem;
}

static void test_sfr_missed_sync_expires_slot_timing(void)
{
	dmr_call_config_t c = base_cfg();
	dmr_burst_t b;
	unsigned frame = 1;

	c.sfr_user = true;
	c.tx_sync = DMR_SYNC_TS1;
	c.rx_sync = DMR_SYNC_TS2;
	setup(&c);
	memset(&b, 0, sizeof(b));
	b.kind = DMR_BURST_IDLE;
	b.sync = DMR_SYNC_TS2;
	b.ts = 2;
	b.cc = 1;
	b.crc_ok = true;
	b.in_step = true;
	sim_rx(&b);
	run_ms(60);
	// A heard superframe keeps the slot timing through burst F, before the next burst A
	rx_voice(0, 1, 2, DMR_SYNC_TS2, &frame, NULL, false);
	run_ms(60);
	for (int i = 1; i <= 5; i++) {
		rx_voice((uint8_t)i, 1, 2, DMR_SYNC_NONE, &frame, NULL, false);
		run_ms(60);
	}
	dmr_call_ptt(true);
	run_ms(20);
	CHECK(sim.tx_begins == 1 && sim.first_timing == DMR_TIMING_ALIGNED);
	dmr_call_ptt(false);
	run_ms(2000);

	// Burst A missed twice: sync-less bursts inherit the slot for one superframe, not for ever
	setup(&c);
	sim_rx(&b);
	run_ms(60);
	for (int i = 1; i <= 12; i++) {
		rx_voice((uint8_t)(i % 6), 1, 2, DMR_SYNC_NONE, &frame, NULL, false);
		run_ms(60);
	}
	dmr_call_ptt(true);
	run_ms(100);
	CHECK(sim.tx_begins == 1 && sim.first_timing == DMR_TIMING_OWN);
}

// The channel's Accept invalid CRC: a voice LC header whose RS fails (the parity masked with neither the header's
// mask nor none) starts a call only when the same LC failed lately; off, never
static void rx_bad_header(const uint8_t lc[9])
{
	dmr_burst_t b;

	memset(&b, 0, sizeof(b));
	b.kind = DMR_BURST_VOICE_LC_HEADER;
	b.sync = DMR_SYNC_MS;
	b.cc = 1;
	b.in_step = true;
	b.len = 12;
	dmr_lc_encode_full(lc, 0x5A, b.payload);
	memcpy(b.lc, lc, 9);
	sim_rx(&b);
}

static void test_accept_bad_lc(void)
{
	dmr_call_config_t c = base_cfg();
	dmr_call_stats_t st;
	uint8_t lc[9];

	mk_lc(lc, DMR_FLCO_GROUP_VOICE, TG_LIST, 9997030);
	for (int on = 0; on < 2; on++) {
		c.listen.accept_bad_crc = on != 0;
		setup(&c);
		rx_bad_header(lc);
		run_ms(60);
		CHECK(V()->state == DMR_CALL_STATE_IDLE && sink_log.begins == 0);
		rx_bad_header(lc);
		run_ms(20);
		dmr_call_get_stats(&st);
		CHECK(sink_log.begins == (unsigned)on && st.rx_lc_taken == (uint32_t)on);
		CHECK(!on || (V()->state == DMR_CALL_STATE_RX && sink_log.caller.src == 9997030));
	}
}

// Voice burst i with an embedded LC whose checksum failed (FEC held): dmr_burst_t.lc_bad
static void rx_voice_bad_lc(uint8_t i, unsigned *frame, const uint8_t lc[9])
{
	dmr_burst_t b;

	memset(&b, 0, sizeof(b));
	b.kind = DMR_BURST_VOICE;
	b.voice_index = i;
	b.sync = i == 0 ? DMR_SYNC_MS : DMR_SYNC_NONE;
	b.cc = 1;
	b.in_step = true;
	b.rssi_dbm = -85;
	b.len = 27;
	for (int f = 0; f < 3; f++) {
		b.payload[f * 9] = (uint8_t)((*frame)++);
		memset(&b.payload[f * 9 + 1], 0x55, 8);
	}
	if (lc) {
		b.lc_bad = true;
		memcpy(b.lc, lc, 9);
	}
	sim_rx(&b);
}

// A late entry on a system whose embedded LCs all fail their checksum (#1132): under Accept invalid CRC the call opens
// at the second superframe's F, when the same LC failed again; off, or with an LC that changes (noise), it never does
static void test_accept_bad_embedded_lc(void)
{
	dmr_call_config_t c = base_cfg();
	dmr_call_stats_t st;
	uint8_t lc[9], lc2[9], lc3[9], ta[9] = { DMR_FLCO_TA_HEADER, 0, 0x41, 0x42, 0x43, 0x44, 0x45, 0x46, 0x47 };
	unsigned frame = 1;

	mk_lc(lc, DMR_FLCO_GROUP_VOICE, TG_LIST, 9997030);
	mk_lc(lc2, DMR_FLCO_GROUP_VOICE, TG_LIST, 9997031);
	mk_lc(lc3, DMR_FLCO_GROUP_VOICE, TG_LIST, 9997032);
	for (int on = 0; on < 2; on++) {
		c.listen.accept_bad_crc = on != 0;
		setup(&c);
		for (int i = 2; i < 6; i++) {
			rx_voice_bad_lc((uint8_t)i, &frame, i == 5 ? lc : NULL);
			run_ms(60);
		}
		CHECK(sink_log.begins == 0 && V()->state == DMR_CALL_STATE_IDLE);
		for (int i = 0; i < 6; i++) {
			rx_voice_bad_lc((uint8_t)i, &frame, i == 5 ? lc : NULL);
			run_ms(60);
		}
		dmr_call_get_stats(&st);
		CHECK(sink_log.begins == (unsigned)on && st.rx_lc_taken == (uint32_t)on);
		CHECK(!on || (V()->state == DMR_CALL_STATE_RX && sink_log.caller.late_entry &&
			      sink_log.caller.src == 9997030 && sink_log.frames == 3));
		run_ms(1000);
	}

	// An LC that differs each superframe is noise; an alias block, even repeated, names no call
	c.listen.accept_bad_crc = true;
	const uint8_t *seq[2][3] = { { lc, lc2, lc3 }, { ta, ta, ta } };
	for (int k = 0; k < 2; k++) {
		setup(&c);
		for (int sf = 0; sf < 3; sf++)
			for (int i = 0; i < 6; i++) {
				rx_voice_bad_lc((uint8_t)i, &frame, i == 5 ? seq[k][sf] : NULL);
				run_ms(60);
			}
		dmr_call_get_stats(&st);
		CHECK(sink_log.begins == 0 && st.rx_lc_taken == (k ? 2u : 0u));
		run_ms(1000);
	}

	// A good LC opens as always, with the option on
	setup(&c);
	rx_call(lc, 1, false, 2, 1, false, &frame);
	dmr_call_get_stats(&st);
	CHECK(sink_log.begins == 1 && st.rx_lc_taken == 0);
	run_ms(1000);
}

// The embedded LCs of a system that sends a manufacturer's FLCOs with FID 0x10 (dmr-voice.md 1), their checksums failed
static void test_manufacturer_lc(void)
{
	static const uint8_t other[9] = { 0x28, 0x10, 0xC1, 0x02, 0x03, 0, 0, 0, 0 };
	dmr_call_config_t c = base_cfg();
	uint8_t std[9], lc[9], ta[4][9];
	unsigned frame = 1;

	mk_lc(std, DMR_FLCO_GROUP_VOICE, TG_LIST, 9997030);
	memcpy(lc, std, 9);
	lc[0] = DMR_FLCO_MFR_GROUP_VOICE;
	lc[1] = 0x10;
	int blocks = dmr_ta_encode("Unit 7 North", DMR_TA_ISO8, ta);
	CHECK(blocks == 2);
	for (int k = 0; k < blocks; k++) {
		ta[k][0] = (uint8_t)(ta[k][0] - DMR_FLCO_TA_HEADER + DMR_FLCO_MFR_TA_HEADER);
		ta[k][1] = 0x10;
	}
	for (int on = 0; on < 2; on++) {
		const uint8_t *seq[] = { lc, other, ta[0], ta[1], lc, other, ta[0], ta[1], lc };

		c.listen.accept_bad_crc = on != 0;
		setup(&c);
		for (int sf = 0; sf < 9; sf++) {
			for (int i = 0; i < 6; i++) {
				rx_voice_bad_lc((uint8_t)i, &frame, i == 5 ? seq[sf] : NULL);
				run_ms(60);
			}
		}
		CHECK(sink_log.begins == (unsigned)on);
		if (on) {
			CHECK(V()->state == DMR_CALL_STATE_RX && V()->caller.src == 9997030 && V()->caller.dst == TG_LIST &&
			      V()->caller.group && !V()->caller.encrypted);
#if CONFIG_DMR_TALKER_ALIAS
			CHECK(strcmp(V()->caller.alias, "Unit 7 North") == 0);
#endif
			// The terminator carries the standard's numbers: the same call
			rx_bad_header(std);
			CHECK(sink_log.begins == 1);
		}
		run_ms(1000);
	}
	// The encrypted one: the standard's group call with the privacy option, not played without a key
	lc[0] = DMR_FLCO_MFR_GROUP_PRIVACY;
	lc[2] = DMR_SVC_PRIVACY;
	setup(&c);
	for (int sf = 0; sf < 3; sf++) {
		for (int i = 0; i < 6; i++) {
			rx_voice_bad_lc((uint8_t)i, &frame, i == 5 ? lc : NULL);
			run_ms(60);
		}
	}
	CHECK(V()->caller.dst == TG_LIST && V()->caller.encrypted && sink_log.frames == 0);
	run_ms(1000);
}

#if CONFIG_SFR
// Dual-path RX needs real voice frames: frame n of the call is the FEC encoding of parameters made from n, and a bad copy of
// it has four bits of its C0 word flipped (detected, not corrected: the vocoder would conceal it)
static void dual_frame(unsigned n, bool bad, uint8_t out[9])
{
	uint8_t bits[AMBE_PARAM_BITS];

	for (int j = 0; j < AMBE_PARAM_BITS; j++)
		bits[j] = (uint8_t)(((n * 2654435761u) >> (j % 29)) & 1u);
	ambeFecEncode(bits, out);
	if (bad) {
		uint32_t c[4];

		ambeDeinterleave(out, c);
		c[0] ^= 0xC00030u;	// bits that land in the first octet (the sink log keeps it)
		ambeInterleave(c, out);
	}
}

static bool dual_pi;	// the EMB PI bit on every voice burst (a reverse channel, not privacy)

// One SFR call, as in sfr_rx_call, with real frames. bad_direct / bad_repeat: bit k = burst k's frame 1 is bad in
// that copy. repeat: the repeater is heard
static void sfr_dual_call(int superframes, uint32_t bad_direct, uint32_t bad_repeat, bool repeat)
{
	uint8_t lc[9];
	int n = 3 + superframes * 6 + 1;

	mk_lc(lc, DMR_FLCO_GROUP_VOICE, TG_LIST, 9997030);
	for (int step = 0; step < 2 * n + 3; step++) {
		for (int copy = 0; copy < 2; copy++) {
			int k = copy == 0 ? step / 2 : (step - 3) / 2;
			bool due = copy == 0 ? (step % 2 == 0) : (step >= 3 && (step - 3) % 2 == 0);

			if (!due || k >= n || (copy == 1 && !repeat))
				continue;
			int8_t ts = copy == 0 ? 1 : 2;
			uint8_t sync = copy == 0 ? DMR_SYNC_TS1 : DMR_SYNC_TS2;

			if (k < 3 || k == n - 1) {
				rx_header(lc, 1, ts, sync, k == n - 1);
				continue;
			}
			int v = k - 3;
			dmr_burst_t b;

			memset(&b, 0, sizeof(b));
			b.kind = DMR_BURST_VOICE;
			b.voice_index = (uint8_t)(v % 6);
			b.sync = v % 6 == 0 ? sync : DMR_SYNC_NONE;
			b.cc = 1;
			b.ts = ts;
			b.crc_ok = true;
			b.in_step = true;
			b.pi = dual_pi;
			b.len = 27;
			uint32_t bad = copy == 0 ? bad_direct : bad_repeat;

			for (int f = 0; f < 3; f++)
				dual_frame((unsigned)(v * 3 + f), f == 1 && ((bad >> v) & 1u), &b.payload[f * 9]);
			if (v % 6 == 5) {
				b.lc_valid = true;
				memcpy(b.lc, lc, 9);
			}
			sim_rx(&b);
		}
		run_ms(30);
	}
	run_ms(600);
}

// The frames played are the good ones, in order
static bool dual_played_good(unsigned frames)
{
	if (sink_log.frames != frames || sink_log.losts != 0)
		return false;
	for (unsigned i = 0; i < frames; i++) {
		uint8_t g[9];

		dual_frame(i, false, g);
		if (sink_log.seq[i] != g[0])
			return false;
	}
	return true;
}

static void test_sfr_dualpath_rx(void)
{
	dmr_call_config_t c = base_cfg();
	dmr_call_stats_t st;
	uint8_t g[9], b[9];
	ambe_fec_result_t r;
	uint8_t bits[AMBE_PARAM_BITS];

	// The test's bad frame: C0 fails, and its first octet differs from the good one's (what the sink log keeps)
	dual_frame(4, false, g);
	dual_frame(4, true, b);
	ambeFecDecode(b, bits, &r);
	CHECK(r.c0_failed && g[0] != b[0]);

	c.sfr_user = true;
	c.tx_sync = DMR_SYNC_TS1;
	c.rx_sync = DMR_SYNC_TS2;
	c.sfr_rx = DMR_SFR_RX_DUALPATH;

	// Bursts B and E of the talker's copy have a bad frame, the repeat's are good: those frames come from the repeat
	setup(&c);
	sfr_dual_call(2, (1u << 1) | (1u << 4), 0, true);
	dmr_call_get_stats(&st);
	CHECK(sink_log.begins == 1 && sink_log.ends == 1 && dual_played_good(36));
	CHECK(st.rx_sfr_held == 2 && st.rx_sfr_fixed == 2 && st.rx_sfr_dup == 12);

	// The same with the EMB PI bit on every burst: a clear call still, its frames checked and fixed the same way
	dual_pi = true;
	setup(&c);
	sfr_dual_call(2, (1u << 1) | (1u << 4), 0, true);
	dual_pi = false;
	dmr_call_get_stats(&st);
	CHECK(dual_played_good(36) && st.rx_sfr_held == 2 && st.rx_sfr_fixed == 2 && st.rx_enc_dropped == 0);

	// The repeat bad where the talker's copy is good: nothing held (the first copy decodes), the talker's played
	setup(&c);
	sfr_dual_call(2, 0, (1u << 2), true);
	dmr_call_get_stats(&st);
	CHECK(dual_played_good(36) && st.rx_sfr_held == 0 && st.rx_sfr_fixed == 0);

	// Both copies bad in the same burst: held, then played as it is (the vocoder conceals the frame)
	setup(&c);
	sfr_dual_call(1, 1u << 3, 1u << 3, true);
	dmr_call_get_stats(&st);
	CHECK(sink_log.frames == 18 && st.rx_sfr_held == 1 && st.rx_sfr_fixed == 0);
	dual_frame(3 * 3 + 1, true, b);
	CHECK(sink_log.seq[3 * 3 + 1] == b[0]);

	// No repeat heard: a bad burst waits DMR_SFR_DUALPATH_MS, then plays; the call keeps its order and every frame
	setup(&c);
	sfr_dual_call(2, 1u << 1, 0, false);
	dmr_call_get_stats(&st);
	CHECK(sink_log.begins == 1 && sink_log.frames == 36 && sink_log.losts == 0 && st.rx_sfr_held == 1);
	dual_frame(4, true, b);
	CHECK(sink_log.seq[4] == b[0] && sink_log.seq[5] != b[0]);
	for (unsigned i = 0; i < 36; i++) {
		dual_frame(i, false, g);
		if (i != 4)
			CHECK(sink_log.seq[i] == g[0]);
	}

	// ... but a modem that decodes one copy has no other to wait for: nothing held
	hal_dmr_modem_t one = sim_modem;

	one.rx_one_copy = true;
	modem_under_test = &one;
	setup(&c);
	sfr_dual_call(2, 1u << 1, 0, false);
	dmr_call_get_stats(&st);
	CHECK(sink_log.begins == 1 && sink_log.frames == 36 && sink_log.losts == 0 && st.rx_sfr_held == 0);
	modem_under_test = &sim_modem;

	// First arrival doesn't fix anything: the talker's bad frame is played
	c.sfr_rx = DMR_SFR_RX_FIRST;
	setup(&c);
	sfr_dual_call(2, 1u << 1, 0, true);
	dmr_call_get_stats(&st);
	CHECK(sink_log.frames == 36 && st.rx_sfr_held == 0 && st.rx_sfr_fixed == 0);
	dual_frame(4, true, b);
	CHECK(sink_log.seq[4] == b[0]);
}
#endif

int main(void)
{
	test_lc_pack();
	test_rs129();
	test_csbk();
	test_embedded();
	test_accept_bad_lc();
	test_alias();
	test_tx_call();
	test_tx_ahead();
	test_tx_release_keeps_said();
	test_tx_tail_hold();
	test_tx_permit_hold();
	test_tx_timeout_and_starve();
	test_tx_rc_cease();
	test_tx_rc_cease_embedded();
	test_tx_rc_cease_weak();
	test_tx_refused();
	test_tx_done_wake();
	test_tx_modem_stalled();
	test_rmo_wakeup();
	test_rmo_permit_wake_budget();
	test_wake_listen();
	test_wake_deaf_board();
	test_key_listen_rules();
	test_slot_verified();
	test_permit_in_slot_verify();
	test_slot_verify_listens();
	test_key_listening();
	test_key_refused();
	test_data_slot_verified();
	test_data_wake_ptt_keys();
	test_data_modem_fault();
	test_rmo_air_slot_alignment();
	test_rmo_hang_end();
	test_rmo_up_from_bursts();
	test_rmo_ticks_alone();
	test_rmo_wake_lost();
	test_rmo_drop_before_first_burst();
	test_rmo_drop_under_over();
	test_rmo_listen_gaps();
	test_rmo_monitor_wakeup();
	test_cach_ticks_other_cc();
	test_cach_ticks_cc_flag();
	test_rmo_just_dropped();
	test_rmo_up_keys_at_once();
	test_rmo_quiet_edges();
	test_rmo_data_after_listened_over();
	test_rmo_polite_cc_over_data();
	test_tscc_refuses_conventional();
	test_rmo_start_stalled();
	test_rx_call();
	test_reply_window_uptime();
	test_rx_filters();
	test_pi_header_activity();
	test_activity_event();
	test_rx_bad_emb();
	test_rx_recheck_on_configure();
	test_rx_no_call_after_terminator();
	test_slot_change_keeps_modem();
	test_rx_group_callback();
	test_rx_own_id_parrot();
	test_rx_resumed_call();
	test_late_entry();
	test_null_embedded_lc();
	test_expected_call();
	test_accept_bad_embedded_lc();
	test_manufacturer_lc();
	test_dmo_other_slot_late_entry();
	test_dmo_slot_label_flip();
	test_rmo_phase_from_unnumbered_burst();
	test_alias_and_privacy();
	test_privacy_hook();
	test_emb_pi_not_privacy();
	test_emergency_tx();
	test_impolite_over_call();
	test_dmo_polite_own_cc_data();
	test_modem_color_code();
	test_reconfigure();
	test_monitor_both_slots();
	test_monitor_unnumbered_burst();
	test_tx_alias();
	test_tx_alias_late_entry();
	test_alias_formats();
	test_pi_header_and_emergency();
	test_crypt_hook();
	test_crypt_batched();
	test_crypt_held_start();
	test_crypt_late_start();
	test_crypt_sync_lost();
	test_crypt_pi_repeated();
	test_crypt_tx();
	test_private_calls();
	test_basic_privacy();
	test_gps_lc();
	test_gps_call();
	test_sfr_user();
	test_sfr_user_crypt();
	test_sfr_missed_sync_expires_slot_timing();
#if CONFIG_SFR
	test_sfr_dualpath_rx();
#endif
	printf("# dmrCallTest: %d checks, %d failures\n", checks, failures);
	return failures ? 1 : 0;
}
