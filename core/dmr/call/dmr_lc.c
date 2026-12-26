// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// DMR voice link control: full LC, RS(12,9), embedded LC, CRC-CCITT, talker alias, GPS Info (see dmr_lc.h)
#include <string.h>
#include "dmr/call/dmr_lc.h"
#include "dmr/fec/dmrFec.h"

// --- Full LC ---

void dmr_lc_pack(const dmr_lc_t *lc, uint8_t out[DMR_LC_BYTES])
{
	out[0] = (uint8_t)((lc->pf ? 0x80 : 0x00) | (lc->flco & 0x3F));
	out[1] = lc->fid;
	out[2] = lc->svc;
	out[3] = (uint8_t)(lc->dst >> 16);
	out[4] = (uint8_t)(lc->dst >> 8);
	out[5] = (uint8_t)lc->dst;
	out[6] = (uint8_t)(lc->src >> 16);
	out[7] = (uint8_t)(lc->src >> 8);
	out[8] = (uint8_t)lc->src;
}

void dmr_lc_unpack(const uint8_t in[DMR_LC_BYTES], dmr_lc_t *lc)
{
	lc->pf = (in[0] & 0x80) != 0;
	lc->flco = in[0] & 0x3F;
	lc->fid = in[1];
	lc->svc = in[2];
	lc->dst = ((uint32_t)in[3] << 16) | ((uint32_t)in[4] << 8) | in[5];
	lc->src = ((uint32_t)in[6] << 16) | ((uint32_t)in[7] << 8) | in[8];
}

bool dmr_lc_is_voice(const uint8_t lc[DMR_LC_BYTES])
{
	uint8_t flco = lc[0] & 0x3F;

	return flco == DMR_FLCO_GROUP_VOICE || flco == DMR_FLCO_UNIT_VOICE;
}

void dmr_lc_to_standard(uint8_t lc[DMR_LC_BYTES])
{
	uint8_t flco = lc[0] & 0x3F;

	if (lc[1] != 0x10)
		return;
	if (flco == DMR_FLCO_MFR_GROUP_VOICE) {
		lc[0] = DMR_FLCO_GROUP_VOICE;
		lc[1] = 0;
	} else if (flco == DMR_FLCO_MFR_GROUP_PRIVACY) {
		lc[0] = DMR_FLCO_GROUP_VOICE;	// the FID stays: it names the privacy scheme
	} else if (flco >= DMR_FLCO_MFR_TA_HEADER && flco <= DMR_FLCO_MFR_TA_BLOCK3) {
		lc[0] = (uint8_t)(flco - DMR_FLCO_MFR_TA_HEADER + DMR_FLCO_TA_HEADER);
		lc[1] = 0;
	}
}

// --- GF(256), primitive polynomial x^8 + x^4 + x^3 + x^2 + 1 ---

static uint8_t gf_mul(uint8_t a, uint8_t b)
{
	uint8_t p = 0;

	while (b) {
		if (b & 1)
			p ^= a;
		a = (uint8_t)((a << 1) ^ ((a & 0x80) ? 0x1D : 0x00));
		b >>= 1;
	}
	return p;
}

static uint8_t gf_pow(uint8_t a, unsigned n)
{
	uint8_t r = 1;

	while (n--)
		r = gf_mul(r, a);
	return r;
}

static uint8_t gf_inv(uint8_t a)
{
	return gf_pow(a, 254);	// a^255 = 1
}

// --- RS(12,9): g(x) = (x + a)(x + a^2)(x + a^3) = x^3 + 0x0E x^2 + 0x38 x + 0x40 ---

void dmr_rs129_parity(const uint8_t data[DMR_LC_BYTES], uint8_t parity[3])
{
	uint8_t r2 = 0, r1 = 0, r0 = 0;	// remainder r2 x^2 + r1 x + r0

	for (int i = 0; i < DMR_LC_BYTES; i++) {
		uint8_t fb = data[i] ^ r2;

		r2 = r1 ^ gf_mul(fb, 0x0E);
		r1 = r0 ^ gf_mul(fb, 0x38);
		r0 = gf_mul(fb, 0x40);
	}
	parity[0] = r2;
	parity[1] = r1;
	parity[2] = r0;
}

void dmr_lc_encode_full(const uint8_t lc[DMR_LC_BYTES], uint8_t mask, uint8_t out[DMR_LC_FULL_BYTES])
{
	uint8_t p[3];

	dmr_rs129_parity(lc, p);
	memmove(out, lc, DMR_LC_BYTES);
	out[9] = p[0] ^ mask;
	out[10] = p[1] ^ mask;
	out[11] = p[2] ^ mask;
}

int dmr_lc_decode_full(const uint8_t in[DMR_LC_FULL_BYTES], uint8_t mask, uint8_t lc[DMR_LC_BYTES])
{
	uint8_t c[DMR_LC_FULL_BYTES];
	uint8_t s[4] = { 0, 0, 0, 0 };

	memcpy(c, in, DMR_LC_FULL_BYTES);
	c[9] ^= mask;
	c[10] ^= mask;
	c[11] ^= mask;

	// Syndromes S_j = c(a^j), octet k the coefficient of x^(11 - k)
	for (int j = 1; j <= 3; j++) {
		uint8_t aj = gf_pow(2, (unsigned)j), acc = 0;

		for (int k = 0; k < DMR_LC_FULL_BYTES; k++)
			acc = gf_mul(acc, aj) ^ c[k];	// Horner
		s[j] = acc;
	}

	int result = 0;

	if (s[1] | s[2] | s[3]) {
		result = -1;
		// One octet in error, value Y at degree d: S1 = Y X, S2 = Y X^2, S3 = Y X^3 with X = a^d
		if (s[1] && s[2]) {
			uint8_t x = gf_mul(s[2], gf_inv(s[1]));

			if (gf_mul(s[2], x) == s[3]) {
				uint8_t ad = 1;

				for (int d = 0; d < DMR_LC_FULL_BYTES; d++, ad = gf_mul(ad, 2)) {
					if (ad == x) {
						c[11 - d] ^= gf_mul(s[1], gf_inv(x));
						result = 1;
						break;
					}
				}
			}
		}
	}
	memcpy(lc, c, DMR_LC_BYTES);
	return result;
}

// --- CRC-CCITT (fec/crc16.h) ---

void dmr_crc16_append(uint8_t buf[12], uint16_t mask)
{
	uint16_t crc = fec_crc_ccitt(buf, 10) ^ mask;

	buf[10] = (uint8_t)(crc >> 8);
	buf[11] = (uint8_t)crc;
}

bool dmr_crc16_ok(const uint8_t buf[12], uint16_t mask)
{
	uint16_t crc = fec_crc_ccitt(buf, 10) ^ mask;

	return buf[10] == (uint8_t)(crc >> 8) && buf[11] == (uint8_t)crc;
}

void dmr_csbk_bs_activation(uint32_t own_id, uint8_t out[12])
{
	memset(out, 0, 12);
	out[0] = 0x80 | 0x38;	// LB, PF 0, CSBKO BS_Dwn_Act
	out[1] = 0x00;		// FID standard
	// out[2..3] reserved, out[4..6] BS address 0 (any)
	out[7] = (uint8_t)(own_id >> 16);
	out[8] = (uint8_t)(own_id >> 8);
	out[9] = (uint8_t)own_id;
	dmr_crc16_append(out, DMR_CRC_MASK_CSBK);
}

// --- Embedded LC ---
//
// Matrix of 8 rows x 16 columns, bit (r, c) at index 16r + c. Rows 0-1 carry 11 LC bits, rows 2-6 carry 10 LC bits and
// one checksum bit in column 10 (checksum MSB in row 2); columns 11-15 of rows 0-6 are the Hamming(16,11,4) parity
// (the Hamming(15,11,3) parity, then the overall parity). Row 7 is the even parity of each column. Transmission is
// column by column: air bit k is matrix index (16k) mod 127, and air bit 127 is index 127.

static inline int bit_get(const uint8_t *b, int i)
{
	return (b[i >> 3] >> (7 - (i & 7))) & 1;
}

static inline void bit_put(uint8_t *b, int i, int v)
{
	if (v)
		b[i >> 3] |= (uint8_t)(0x80 >> (i & 7));
	else
		b[i >> 3] &= (uint8_t)~(0x80 >> (i & 7));
}

static int matrix_to_air(int k)
{
	return k == 127 ? 127 : (k * 16) % 127;
}

uint8_t dmr_emb_lc_checksum(const uint8_t lc[DMR_LC_BYTES])
{
	unsigned sum = 0;

	for (int i = 0; i < DMR_LC_BYTES; i++)
		sum += lc[i];
	return (uint8_t)(sum % 31);
}

static int row_data_bits(int r)
{
	return r < 2 ? 11 : 10;
}

void dmr_emb_lc_encode_bits(const uint8_t lc[DMR_LC_BYTES], uint8_t bits[16])
{
	dmr_emb_lc_encode_bits_cs(lc, dmr_emb_lc_checksum(lc), bits);
}

void dmr_emb_lc_encode_bits_cs(const uint8_t lc[DMR_LC_BYTES], uint8_t cs, uint8_t bits[16])
{
	uint8_t m[128];
	int n = 0;

	memset(m, 0, sizeof(m));
	for (int r = 0; r < 7; r++) {
		for (int c = 0; c < row_data_bits(r); c++, n++)
			m[16 * r + c] = (uint8_t)bit_get(lc, n);
		if (r >= 2)
			m[16 * r + 10] = (cs >> (6 - r)) & 1;

		uint16_t data = 0;
		for (int c = 0; c < 11; c++)
			data = (uint16_t)((data << 1) | m[16 * r + c]);
		uint16_t cw = dmrFecHamming15113Encode(data);
		uint8_t par = 0;
		for (int c = 0; c < 15; c++) {
			m[16 * r + c] = (cw >> (14 - c)) & 1;
			par ^= m[16 * r + c];
		}
		m[16 * r + 15] = par;
	}
	for (int c = 0; c < 16; c++) {
		uint8_t p = 0;

		for (int r = 0; r < 7; r++)
			p ^= m[16 * r + c];
		m[112 + c] = p;
	}
	memset(bits, 0, 16);
	for (int k = 0; k < 128; k++)
		bit_put(bits, k, m[matrix_to_air(k)]);
}

void dmr_emb_lc_encode(const uint8_t lc[DMR_LC_BYTES], uint8_t frag[4][4])
{
	dmr_emb_lc_encode_cs(lc, dmr_emb_lc_checksum(lc), frag);
}

void dmr_emb_lc_encode_cs(const uint8_t lc[DMR_LC_BYTES], uint8_t cs, uint8_t frag[4][4])
{
	uint8_t bits[16];

	dmr_emb_lc_encode_bits_cs(lc, cs, bits);
	for (int i = 0; i < 4; i++)
		memcpy(frag[i], &bits[4 * i], 4);
}

// The LC and its verdict from the matrix's data columns
static dmr_emb_result_t emb_lc_out(const uint8_t m[128], uint8_t lc[DMR_LC_BYTES], uint8_t *cs_out)
{
	uint8_t cs = 0;
	int n = 0;

	memset(lc, 0, DMR_LC_BYTES);
	for (int r = 0; r < 7; r++) {
		for (int c = 0; c < row_data_bits(r); c++, n++)
			bit_put(lc, n, m[16 * r + c]);
		if (r >= 2)
			cs = (uint8_t)((cs << 1) | m[16 * r + 10]);
	}
	*cs_out = cs;
	return cs == dmr_emb_lc_checksum(lc) ? DMR_EMB_LC : DMR_EMB_LC_BAD_CS;
}

// The eighth row is the column parity of seven Hamming(16,11,4) code words, so it is one too: each of the eight rows
// corrects one error and detects two, and one row with two errors is the sum of the others
static dmr_emb_result_t emb_decode(const uint8_t bits[16], uint8_t lc[DMR_LC_BYTES], uint8_t *cs)
{
	uint8_t m[128];
	uint16_t row[8], sum = 0;
	int bad = -1;

	for (int k = 0; k < 128; k++)
		m[matrix_to_air(k)] = (uint8_t)bit_get(bits, k);

	for (int r = 0; r < 8; r++) {
		uint16_t cw = 0;

		for (int c = 0; c < 15; c++)
			cw = (uint16_t)((cw << 1) | m[16 * r + c]);
		bool odd = ((__builtin_popcount(cw) + m[16 * r + 15]) & 1) != 0;

		if (dmrFecHamming15113Encode(cw >> 4) != cw && (!odd || !dmrFecHamming15113Correct(&cw))) {
			if (bad >= 0)
				return DMR_EMB_NONE;	// two rows with two errors each
			bad = r;
			row[r] = (uint16_t)((cw << 1) | m[16 * r + 15]);
			continue;
		}
		row[r] = (uint16_t)((cw << 1) | (__builtin_popcount(cw) & 1));
		sum ^= row[r];
	}
	if (bad < 0 ? sum != 0 : __builtin_popcount(sum ^ row[bad]) != 2)
		return DMR_EMB_NONE;	// a row corrected to the wrong code word
	if (bad >= 0)
		row[bad] = sum;
	for (int r = 0; r < 7; r++) {
		for (int c = 0; c < 11; c++)
			m[16 * r + c] = (row[r] >> (15 - c)) & 1;
	}
	return emb_lc_out(m, lc, cs);
}

dmr_emb_result_t dmr_emb_lc_decode(const uint8_t bits[16], uint8_t lc[DMR_LC_BYTES])
{
	uint8_t cs;

	return emb_decode(bits, lc, &cs);
}

dmr_emb_result_t dmr_emb_lc_decode_bd(const uint8_t bits[12], uint8_t lc[DMR_LC_BYTES])
{
	uint8_t m[128] = { 0 }, again[16], cs;

	for (int k = 0; k < 96; k++)
		m[matrix_to_air(k)] = (uint8_t)bit_get(bits, k);
	dmr_emb_result_t r = emb_lc_out(m, lc, &cs);

	dmr_emb_lc_encode_bits_cs(lc, cs, again);	// every parity bit B-D carry has to be the data's
	return memcmp(bits, again, 12) == 0 ? r : DMR_EMB_NONE;
}

bool dmr_emb_lc_decode_bits(const uint8_t bits[16], uint8_t lc[DMR_LC_BYTES])
{
	return dmr_emb_lc_decode(bits, lc) == DMR_EMB_LC;
}

uint8_t dmr_emb_lcss(uint8_t voice_index)
{
	static const uint8_t LCSS[6] = { DMR_LCSS_SINGLE, DMR_LCSS_FIRST, DMR_LCSS_CONTINUATION, DMR_LCSS_CONTINUATION,
					 DMR_LCSS_LAST, DMR_LCSS_SINGLE };

	return voice_index < 6 ? LCSS[voice_index] : DMR_LCSS_SINGLE;
}

void dmr_emb_rx_drop(dmr_emb_rx_t *rx)
{
	rx->next = 0;
}

void dmr_emb_rx_forget(dmr_emb_rx_t *rx)
{
	rx->kept = rx->at = 0;
}

void dmr_emb_rx_reset(dmr_emb_rx_t *rx)
{
	memset(rx, 0, sizeof(*rx));
}

static int bits_apart(const uint8_t a[16], const uint8_t b[16])
{
	int n = 0;

	for (int i = 0; i < 16; i++)
		n += __builtin_popcount((unsigned)(a[i] ^ b[i]));
	return n;
}

// A superframe too damaged alone: each bit by majority with the two kept superframes nearest to it. A call repeats its
// LC, and alias blocks between the repeats are far from it. What decodes must still be near the superframe just heard,
// so the last talker's LC is never given for a new one's
static dmr_emb_result_t emb_majority(const dmr_emb_rx_t *rx, uint8_t lc[DMR_LC_BYTES])
{
	int near = -1, next = -1, near_d = DMR_EMB_NEAR + 1, next_d = DMR_EMB_NEAR + 1;

	for (int i = 0; i < rx->kept; i++) {
		int d = bits_apart(rx->bits, rx->past[i]);

		if (d < near_d) {
			next = near;
			next_d = near_d;
			near = i;
			near_d = d;
		} else if (d < next_d) {
			next = i;
			next_d = d;
		}
	}
	if (next < 0)
		return DMR_EMB_NONE;

	uint8_t bits[16], cs;
	const uint8_t *a = rx->bits, *b = rx->past[near], *c = rx->past[next];

	for (int i = 0; i < 16; i++)
		bits[i] = (uint8_t)((a[i] & b[i]) | (a[i] & c[i]) | (b[i] & c[i]));
	dmr_emb_result_t r = emb_decode(bits, lc, &cs);

	if (r != DMR_EMB_NONE) {
		dmr_emb_lc_encode_bits_cs(lc, cs, bits);
		if (bits_apart(rx->bits, bits) > DMR_EMB_FIT)
			return DMR_EMB_NONE;
	}
	return r;
}

dmr_emb_result_t dmr_emb_rx_take(dmr_emb_rx_t *rx, const uint8_t frag[4], uint8_t lcss, uint8_t lc[DMR_LC_BYTES])
{
	switch (lcss) {
	case DMR_LCSS_FIRST:
		memcpy(rx->bits, frag, 4);
		rx->next = 1;
		return DMR_EMB_NONE;
	case DMR_LCSS_CONTINUATION:
		if (rx->next == 1 || rx->next == 2) {
			memcpy(&rx->bits[4 * rx->next], frag, 4);
			rx->next++;
		} else {
			rx->next = 0;
		}
		return DMR_EMB_NONE;
	case DMR_LCSS_LAST: {
		if (rx->next != 3) {
			rx->next = 0;
			return DMR_EMB_NONE;
		}
		memcpy(&rx->bits[12], frag, 4);
		rx->next = 0;
		dmr_emb_result_t r = dmr_emb_lc_decode(rx->bits, lc);
		if (r == DMR_EMB_NONE)
			r = emb_majority(rx, lc);
		memcpy(rx->past[rx->at], rx->bits, 16);
		rx->at = (uint8_t)((rx->at + 1u) % DMR_EMB_KEEP);
		if (rx->kept < DMR_EMB_KEEP)
			rx->kept++;
		return r;
	}
	default:
		return DMR_EMB_NONE;	// single fragment (null embedded, reverse channel, privacy): not part of an LC
	}
}

bool dmr_emb_rx_push(dmr_emb_rx_t *rx, const uint8_t frag[4], uint8_t lcss, uint8_t lc[DMR_LC_BYTES])
{
	return dmr_emb_rx_take(rx, frag, lcss, lc) == DMR_EMB_LC;
}

// --- Talker alias ---

#define TA_HEADER_BITS	49
#define TA_BLOCK_BITS	56

void dmr_ta_reset(dmr_ta_t *ta)
{
	memset(ta, 0, sizeof(*ta));
}

static uint32_t stream_bits(const uint8_t *s, int at, int n)
{
	uint32_t v = 0;

	for (int i = 0; i < n; i++)
		v = (v << 1) | (uint32_t)bit_get(s, at + i);
	return v;
}

// Append one codepoint as UTF-8, whole or not at all. False when it does not fit in the bytes left
static bool ta_put_utf8(char *text, int *n, uint32_t cp)
{
	int len = cp < 0x80 ? 1 : cp < 0x800 ? 2 : cp < 0x10000 ? 3 : 4;
	if (*n + len > DMR_TA_TEXT_BYTES_MAX)
		return false;
	if (len == 1) {
		text[(*n)++] = (char)cp;
	} else if (len == 2) {
		text[(*n)++] = (char)(0xC0 | (cp >> 6));
		text[(*n)++] = (char)(0x80 | (cp & 0x3F));
	} else if (len == 3) {
		text[(*n)++] = (char)(0xE0 | (cp >> 12));
		text[(*n)++] = (char)(0x80 | ((cp >> 6) & 0x3F));
		text[(*n)++] = (char)(0x80 | (cp & 0x3F));
	} else {
		text[(*n)++] = (char)(0xF0 | (cp >> 18));
		text[(*n)++] = (char)(0x80 | ((cp >> 12) & 0x3F));
		text[(*n)++] = (char)(0x80 | ((cp >> 6) & 0x3F));
		text[(*n)++] = (char)(0x80 | (cp & 0x3F));
	}
	return true;
}

// Decode one UTF-8 sequence starting at the stream bit `at` (the lead byte already read as `lead`).
// Returns the codepoint, -1 when the sequence is invalid, or -2 when its bytes are not all received yet.
// On -1, `units` is how many 8-bit units that one '?' eats: 1 for a bad lead or continuation byte (the rest
// of the alias is kept), the whole sequence for an overlong form, a UTF-8 surrogate or a codepoint above
// U+10FFFF. On success `units` is the sequence length
static int32_t ta_utf8_decode(dmr_ta_t *ta, int at, int avail, uint32_t lead, int *units)
{
	int len = lead >= 0xF0 ? 4 : lead >= 0xE0 ? 3 : lead >= 0xC0 ? 2 : 1;
	*units = len;
	if (len == 1) {
		*units = 1;
		return -1;	// a continuation byte, or 0xF8 and above: not a lead byte
	}
	if (at + len * 8 > avail)
		return -2;	// the rest of the sequence is in a part not received yet
	uint32_t cp = lead & (len == 2 ? 0x1F : len == 3 ? 0x0F : 0x07);
	for (int i = 1; i < len; i++) {
		uint32_t cont = stream_bits(ta->stream, at + i * 8, 8);
		if ((cont & 0xC0) != 0x80) {
			*units = 1;	// only the lead byte is bad; the byte after it is a character of its own
			return -1;
		}
		cp = (cp << 6) | (cont & 0x3F);
	}
	// Overlong forms, UTF-8 surrogates and codepoints above U+10FFFF are not characters
	if ((len == 2 && cp < 0x80) || (len == 3 && cp < 0x800) || (len == 4 && cp < 0x10000) ||
	    (cp >= 0xD800 && cp < 0xE000) || cp > 0x10FFFF)
		return -1;
	return (int32_t)cp;
}

// The alias text from the contiguous bits received so far, decoded to UTF-8. Formats (TS 102 361-2 7.2.18):
// 7-bit characters from the header's first data bit; ISO 8-bit, UTF-8 and UTF-16 (big endian code units) from
// its second (the first is unused). The length counts characters; some senders count bytes (UTF-8) or overstate
// it, so the alias also counts as complete at the first zero character (the padding) or once all four parts are
// in. A character is never split across the end of the text buffer: one that does not fit whole ends the alias
// there, and the next part does not add it back
static void ta_render(dmr_ta_t *ta)
{
	int avail = 0;	// contiguous alias bits from the start

	if (ta->have & 1) {
		avail = TA_HEADER_BITS;
		for (int b = 1; b <= 3 && (ta->have & (1 << b)); b++)
			avail += TA_BLOCK_BITS;
	}

	int at = ta->format == DMR_TA_7BIT ? 0 : 1;
	int width = ta->format == DMR_TA_7BIT ? 7 : (ta->format == DMR_TA_UTF16 ? 16 : 8);
	int n = 0, chars = 0;
	bool ended = false;

	while (chars < ta->length && at + width <= avail) {
		uint32_t cp = stream_bits(ta->stream, at, width);
		int units = 1;

		if (cp == 0) {
			ended = true;	// zero padding after the text: some senders count bytes, or overstate the length
			break;
		}
		if (ta->format == DMR_TA_UTF8 && cp >= 0x80) {
			// A multi-byte sequence is one character: decode it, or one '?' for a bad sequence, and keep
			// the rest of the alias. A sequence whose bytes are not all received yet waits for the next part
			int32_t decoded = ta_utf8_decode(ta, at, avail, cp, &units);
			if (decoded == -2)
				break;
			if (decoded < 0) {
				at += units * width;
				if (!ta_put_utf8(ta->text, &n, '?'))
					break;
				chars++;
				continue;
			}
			cp = (uint32_t)decoded;
		} else if (ta->format == DMR_TA_UTF16 && cp >= 0xD800 && cp < 0xDC00) {
			// A surrogate pair is one character: the low surrogate follows in the next code unit
			if (at + 2 * width > avail)
				break;	// the low surrogate is in a part not received yet
			uint32_t low = stream_bits(ta->stream, at + width, width);
			if (low >= 0xDC00 && low < 0xE000) {
				cp = 0x10000u + ((cp - 0xD800u) << 10) + (low - 0xDC00u);
				units = 2;
			} else {
				cp = '?';	// a lone high surrogate
			}
		} else if (ta->format == DMR_TA_UTF16 && cp >= 0xDC00 && cp < 0xE000) {
			cp = '?';	// a lone low surrogate
		} else if (ta->format == DMR_TA_ISO8) {
			// Printable Latin-1 as it is (the text layer folds it); a control or 0x80-0x9F byte is '?'
			if (!((cp >= 0x20 && cp < 0x7F) || (cp >= 0xA0 && cp <= 0xFF))) {
				at += width;
				ta->text[n++] = '?';
				chars++;
				continue;
			}
			at += width;
			ta->text[n++] = (char)cp;
			chars++;
			continue;
		}
		at += units * width;
		if (!ta_put_utf8(ta->text, &n, cp))
			break;	// does not fit whole: the alias ends here
		chars++;
	}
	ta->text[n] = 0;

	int need = ta->length < DMR_TA_TEXT_MAX ? ta->length : DMR_TA_TEXT_MAX;
	ta->complete = (ta->have & 1) && (chars >= need || ended || ta->have == 0x0F);
}

bool dmr_ta_push(dmr_ta_t *ta, const uint8_t lc[DMR_LC_BYTES])
{
	uint8_t flco = lc[0] & 0x3F;
	char before[DMR_TA_TEXT_BYTES_MAX + 1];
	bool was_complete = ta->complete;

	memcpy(before, ta->text, sizeof(before));
	if (flco == DMR_FLCO_TA_HEADER) {
		uint8_t format = lc[2] >> 6, length = (lc[2] >> 1) & 0x1F;

		if ((ta->have & 1) && (format != ta->format || length != ta->length))
			dmr_ta_reset(ta);	// a different alias: start again
		ta->format = format;
		ta->length = length;
		bit_put(ta->stream, 0, lc[2] & 1);
		for (int i = 0; i < 48; i++)
			bit_put(ta->stream, 1 + i, bit_get(&lc[3], i));
		ta->have |= 1;
	} else if (flco >= DMR_FLCO_TA_BLOCK1 && flco <= DMR_FLCO_TA_BLOCK3) {
		int b = flco - DMR_FLCO_TA_BLOCK1 + 1;
		int at = TA_HEADER_BITS + (b - 1) * TA_BLOCK_BITS;

		for (int i = 0; i < TA_BLOCK_BITS; i++)
			bit_put(ta->stream, at + i, bit_get(&lc[2], i));
		ta->have |= (uint8_t)(1 << b);
	} else {
		return false;
	}
	ta_render(ta);
	return was_complete != ta->complete || memcmp(before, ta->text, sizeof(before)) != 0;
}

int dmr_ta_encode(const char *text, uint8_t format, uint8_t lcs[DMR_TA_LC_MAX][DMR_LC_BYTES])
{
	uint8_t stream[28];
	int width = format == DMR_TA_7BIT ? 7 : 8;
	int at = format == DMR_TA_7BIT ? 0 : 1;
	int max = format == DMR_TA_7BIT ? DMR_TA_TEXT_MAX : DMR_TA_ISO8_MAX;
	int len = 0;

	if (format != DMR_TA_7BIT)
		format = DMR_TA_ISO8;
	memset(stream, 0, sizeof(stream));
	while (text[len] && len < max) {
		uint8_t c = (uint8_t)text[len];

		if (format == DMR_TA_7BIT && c >= 0x80)
			c = '?';
		for (int i = 0; i < width; i++)
			bit_put(stream, at++, (c >> (width - 1 - i)) & 1);
		len++;
	}
	if (len == 0)
		return 0;

	int blocks = at > TA_HEADER_BITS ? (at - TA_HEADER_BITS + TA_BLOCK_BITS - 1) / TA_BLOCK_BITS : 0;

	memset(lcs, 0, (size_t)(blocks + 1) * DMR_LC_BYTES);
	lcs[0][0] = DMR_FLCO_TA_HEADER;
	lcs[0][2] = (uint8_t)((format << 6) | ((len & 0x1F) << 1) | bit_get(stream, 0));
	for (int i = 0; i < 48; i++)
		bit_put(&lcs[0][3], i, bit_get(stream, 1 + i));
	for (int b = 1; b <= blocks; b++) {
		lcs[b][0] = (uint8_t)(DMR_FLCO_TA_BLOCK1 + b - 1);
		for (int i = 0; i < TA_BLOCK_BITS; i++)
			bit_put(&lcs[b][2], i, bit_get(stream, TA_HEADER_BITS + (b - 1) * TA_BLOCK_BITS + i));
	}
	return blocks + 1;
}

// --- GPS Info ---

#define GPS_LON_BITS	25
#define GPS_LAT_BITS	24

// e7 degrees to a field of bits bits covering span_e7 (two's complement, rounded half away from zero, clamped)
static int32_t gps_to_field(int32_t e7, int64_t span_e7, int bits)
{
	int64_t num = (int64_t)e7 * ((int64_t)1 << bits);
	int64_t v = num >= 0 ? (num + span_e7 / 2) / span_e7 : -((-num + span_e7 / 2) / span_e7);
	int64_t max = ((int64_t)1 << (bits - 1)) - 1;

	if (v > max)
		v = max;
	if (v < -max - 1)
		v = -max - 1;
	return (int32_t)v;
}

static int32_t gps_from_field(uint32_t raw, int64_t span_e7, int bits)
{
	int64_t v = (int64_t)(raw & ((1u << bits) - 1u));

	if (v & ((int64_t)1 << (bits - 1)))
		v -= (int64_t)1 << bits;
	int64_t num = v * span_e7;
	int64_t half = (int64_t)1 << (bits - 1);

	return (int32_t)(num >= 0 ? (num + half) >> bits : -((-num + half) >> bits));
}

void dmr_gps_encode(const dmr_gps_t *g, uint8_t lc[DMR_LC_BYTES])
{
	uint32_t lon = (uint32_t)gps_to_field(g->lon, 3600000000LL, GPS_LON_BITS) & 0x1FFFFFFu;
	uint32_t lat = (uint32_t)gps_to_field(g->lat, 1800000000LL, GPS_LAT_BITS) & 0xFFFFFFu;

	lc[0] = DMR_FLCO_GPS;
	lc[1] = 0;
	lc[2] = (uint8_t)(((g->err & 7u) << 1) | (lon >> 24));
	lc[3] = (uint8_t)(lon >> 16);
	lc[4] = (uint8_t)(lon >> 8);
	lc[5] = (uint8_t)lon;
	lc[6] = (uint8_t)(lat >> 16);
	lc[7] = (uint8_t)(lat >> 8);
	lc[8] = (uint8_t)lat;
}

bool dmr_gps_decode(const uint8_t lc[DMR_LC_BYTES], dmr_gps_t *g)
{
	if ((lc[0] & 0x3F) != DMR_FLCO_GPS || lc[1] != 0)
		return false;
	uint32_t lon = ((uint32_t)(lc[2] & 1u) << 24) | ((uint32_t)lc[3] << 16) | ((uint32_t)lc[4] << 8) | lc[5];
	uint32_t lat = ((uint32_t)lc[6] << 16) | ((uint32_t)lc[7] << 8) | lc[8];

	if (lon == 0 && lat == 0)
		return false;
	g->err = (lc[2] >> 1) & 7u;
	g->lon = gps_from_field(lon, 3600000000LL, GPS_LON_BITS);
	g->lat = gps_from_field(lat, 1800000000LL, GPS_LAT_BITS);
	return true;
}

uint8_t dmr_gps_err_code(uint32_t meters)
{
	uint32_t limit = 2;

	if (meters == 0)
		return DMR_GPS_ERR_UNKNOWN;
	for (uint8_t code = 0; code < DMR_GPS_ERR_MORE; code++, limit *= 10)
		if (meters < limit || (code == 5 && meters <= limit))
			return code;
	return DMR_GPS_ERR_MORE;
}

uint32_t dmr_gps_err_m(uint8_t code)
{
	static const uint32_t m[] = { 2, 20, 200, 2000, 20000, 200000 };

	return code < 6 ? m[code] : 0;
}

// cos(x) for |x| <= pi/2 (the latitude), a 10th order Taylor polynomial: error under 1e-6
static float gps_cos(float x)
{
	float x2 = x * x;

	return 1.0f - x2 / 2.0f * (1.0f - x2 / 12.0f * (1.0f - x2 / 30.0f * (1.0f - x2 / 56.0f * (1.0f - x2 / 90.0f))));
}

static float gps_sqrt(float v)
{
	if (v <= 0.0f)
		return 0.0f;
	float r = v > 1.0f ? v / 2.0f : 1.0f;

	for (int i = 0; i < 30; i++) {
		float n = 0.5f * (r + v / r);

		if (n == r)
			break;
		r = n;
	}
	return r;
}

// atan2 in degrees 0-359 for a compass bearing (x east, y north): an octant reduction and a 2nd order fit (error
// under 0.3 degree)
static uint16_t gps_bearing(float x, float y)
{
	float ax = x < 0.0f ? -x : x, ay = y < 0.0f ? -y : y;

	if (ax == 0.0f && ay == 0.0f)
		return 0;
	bool swap = ax > ay;
	float t = swap ? ay / ax : ax / ay;	// 0..1
	float a = t * (45.0f + 15.64f * (1.0f - t));	// atan(t) ~ t (pi / 4 + 0.273 (1 - t)) rad, in degrees
	if (swap)
		a = 90.0f - a;
	if (y < 0.0f)
		a = 180.0f - a;
	if (x < 0.0f)
		a = 360.0f - a;
	int d = (int)(a + 0.5f);

	return (uint16_t)(d >= 360 ? d - 360 : d);
}

// (float)v for a difference of two int32, without the library's 64-bit conversion (and the soft-float add it is
// built on, 540 bytes): a value past 32 bits is halved first, the bit that drops out kept as a sticky one, so the
// result rounds as the direct conversion does
static float gps_float(int64_t v)
{
	if (v == (int32_t)v)
		return (float)(int32_t)v;
	return (float)(int32_t)((v >> 1) | (v & 1)) * 2.0f;
}

void dmr_gps_range(int32_t lat1, int32_t lon1, int32_t lat2, int32_t lon2, uint32_t *meters, uint16_t *bearing)
{
	const float rad = 3.14159265f / 180.0f / 1e7f;
	int64_t dlon = (int64_t)lon2 - lon1;

	if (dlon > 1800000000LL)
		dlon -= 3600000000LL;
	if (dlon < -1800000000LL)
		dlon += 3600000000LL;
	// The mean and the wrapped difference fit 32 bits
	float mid = (float)(int32_t)(((int64_t)lat1 + lat2) / 2) * rad;
	float x = (float)(int32_t)dlon * rad * gps_cos(mid);	// radians of arc, east
	float y = gps_float((int64_t)lat2 - lat1) * rad;	// north
	float d = gps_sqrt(x * x + y * y) * 6371008.8f;

	*meters = d > 4.0e9f ? 4000000000u : (uint32_t)(d + 0.5f);
	*bearing = gps_bearing(x, y);
}
