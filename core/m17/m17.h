// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// M17 conventional operation (docs/spec/m17.md): frame sizes, sync patterns, FEC constants, and addresses. The frame
// codec lives in m17_frame.c; nothing here pulls in a board or platform header.
#ifndef RFOUNDRY_M17_H
#define RFOUNDRY_M17_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "../fec/conv.h"

// ── On air (spec 1, 2) ──
#define M17_FRAME_SYMS		192		// 8 sync + 368 payload bits
#define M17_SYNC_SYMS		8
#define M17_PAYLOAD_BITS	368
#define M17_PAYLOAD_BYTES	46		// 368 bits, packed for the randomizer
#define M17_FRAME_MS		40

// 8-symbol sync words (four dibits each, MSB first in hal_air packing)
#define M17_SYNC_STREAM_BYTES	2		// FF 5D
#define M17_SYNC_PACKET_BYTES	2		// 75 FF
#define M17_SYNC_BERT_BYTES	2		// DF 55
#define M17_SYNC_END_BYTES	2		// 55 5D
#define M17_SYNC_LSF_BYTES	6		// 77 77 77 77 55 F7 (preamble tail + LSF)
#define M17_SYNC_BERT_PRE_BYTES	6		// DD DD DD DD DF 55 (preamble tail + BERT)

#define M17_PREAMBLE_SYMS	192		// 40 ms of alternating outer symbols

// ── CRC (spec 2.6) ──
#define M17_CRC_POLY		0x5935u
#define M17_CRC_INIT		0xFFFFu

// ── Convolutional code (spec app. C): rate 1/2, K=5, four zero tail bits inside the bit count ──
#define M17_CONV_CODE		((fec_conv_code_t){ .g1 = 0x19, .g2 = 0x17 })
#define M17_CONV_TAIL_BITS	4

// ── Puncturing (spec app. E): a 1 keeps the bit, 0 drops it (decoder gets soft 0) ──
#define M17_PUNCTURE_P1_LEN	61
#define M17_PUNCTURE_P1_KEEP	46
#define M17_PUNCTURE_P2_LEN	12
#define M17_PUNCTURE_P2_KEEP	11
#define M17_PUNCTURE_P3_LEN	8
#define M17_PUNCTURE_P3_KEEP	7

// Coded-bit counts before puncturing
#define M17_LSF_CODED_BITS	488		// 240 payload + 4 tail, rate 1/2
#define M17_STREAM_CODED_BITS	296		// 144 + 4 tail
#define M17_PACKET_CODED_BITS	420		// 206 + 4 tail
#define M17_BERT_CODED_BITS	402		// 197 + 4 tail; P2 leaves 369, last dropped → 368

// ── LSF (spec 3.1) ──
#define M17_LSF_BYTES		30
#define M17_LSF_CRC_BYTES	2
#define M17_LSF_DATA_BYTES	28		// bytes 0-27 covered by the CRC
#define M17_LSF_TYPE_OFFSET	12
#define M17_LSF_META_OFFSET	14

// TYPE is a big-endian word. Masks are in their on-air positions (spec 3.5).
#define M17_TYPE_MODE_SHIFT	0
#define M17_TYPE_MODE_MASK	(0x01u << M17_TYPE_MODE_SHIFT)
#define M17_TYPE_DATA_SHIFT	1
#define M17_TYPE_DATA_MASK	(0x03u << M17_TYPE_DATA_SHIFT)
#define M17_TYPE_ENC_SHIFT	3
#define M17_TYPE_ENC_MASK	(0x03u << M17_TYPE_ENC_SHIFT)
#define M17_TYPE_SUB_SHIFT	5
#define M17_TYPE_SUB_MASK	(0x03u << M17_TYPE_SUB_SHIFT)
#define M17_TYPE_CAN_SHIFT	7
#define M17_TYPE_CAN_MASK	(0x0Fu << M17_TYPE_CAN_SHIFT)
#define M17_TYPE_SIGNED_SHIFT	11
#define M17_TYPE_SIGNED_MASK	(0x01u << M17_TYPE_SIGNED_SHIFT)
#define M17_TYPE_RESERVED_MASK	0xF000u

#define M17_TYPE_STREAM		(1u << M17_TYPE_MODE_SHIFT)
#define M17_TYPE_DATA		(1u << M17_TYPE_DATA_SHIFT)
#define M17_TYPE_VOICE		(2u << M17_TYPE_DATA_SHIFT)
#define M17_TYPE_VOICE_DATA	(3u << M17_TYPE_DATA_SHIFT)
#define M17_TYPE_META_TEXT	(0u << M17_TYPE_SUB_SHIFT)
#define M17_TYPE_META_CALL	(2u << M17_TYPE_SUB_SHIFT)
#define M17_META_TEXT_BLOCK_BYTES	13
#define M17_META_TEXT_BYTES	(4 * M17_META_TEXT_BLOCK_BYTES)

// ── Stream (spec 3.2) ──
#define M17_LICH_BITS		48
#define M17_LICH_GOLAY_WORDS	4
#define M17_LICH_CODED_BITS	96
#define M17_STREAM_PAYLOAD_BITS	144	// frame number + 128 payload
#define M17_STREAM_VOICE_BITS	128
#define M17_STREAM_AIR_BITS	272		// punctured conv payload in a stream frame (96 + 272 = 368)
#define M17_LICH_COUNT_MAX	5

// ── Packet (spec 3.3) ──
#define M17_PACKET_DATA_BITS	206

// ── BERT (spec 3.7) ──
#define M17_BERT_BITS		197
#define M17_BERT_BYTES		((M17_BERT_BITS + 7) / 8)

// ── Addresses (spec 7, app. A): base 40, big endian, six bytes ──
#define M17_ADDR_BYTES		6
#define M17_ADDR_CHARS_MAX	9
#define M17_ADDR_BASE		40
#define M17_ADDR_BROADCAST	0xFFFFFFFFFFFFull
#define M17_ADDR_HASH_BASE	0xEE6B28000000ull	// 40^9: reserved; hash addresses follow it (A.3)
#define M17_ADDR_HASH_END	0xF46109000000ull	// 40^9 + 40^8: the first extended value that is not a hash

// PRBS9 start, spec 2.2.0 G.1: cell 1 = 1, first 32 bits 0x08C272AC. In the register convention of m17_bert.h
// (low bit out) that is 0x110, not all ones.
#define M17_PRBS9_SEED		0x110u

// Example from the spec (7): AB1CD
#define M17_ADDR_AB1CD		0x0000009FDD51ull

// Viterbi workspace (m17_frame.c). The caller owns it. soft is one value per coded bit: unpuncture writes
// ncoded of them (488 on the LSF path) and the decoder reads two per input bit (2 x 244 = 488).
typedef struct {
	int8_t soft[M17_LSF_CODED_BITS];
	uint16_t dec[256];
} m17_fec_work_t;

uint16_t m17_crc16(const uint8_t *data, uint16_t len);

uint16_t m17_interleave_qpp(uint16_t x);
void m17_interleave(const uint8_t *in, uint8_t *out);
void m17_deinterleave(const uint8_t *in, uint8_t *out);
uint16_t m17_puncture(const uint8_t *pat, uint8_t plen, const uint8_t *coded, uint16_t ncoded, uint8_t *out);
uint16_t m17_puncture_drop_last(const uint8_t *pat, uint8_t plen, const uint8_t *coded, uint16_t ncoded,
				uint8_t *out);

// Address categories (spec 2.2.0 A.3)
typedef enum {
	M17_ADDR_CAT_RESERVED,		// 0 and 40^9
	M17_ADDR_CAT_STANDARD,		// a callsign, 1 to 40^9 - 1
	M17_ADDR_CAT_EXTENDED,		// 40^9 + 1 up to broadcast; its first 40^8 - 1 values are hash addresses ("#" and 1-8
					// characters, a destination only), the rest undefined
	M17_ADDR_CAT_BROADCAST,		// 0xFFFFFFFFFFFF, "@ALL"
} m17_addr_cat_t;

bool m17_addr_encode(const char *text, uint8_t out[M17_ADDR_BYTES]);
bool m17_addr_encode_station(const char *text, uint8_t out[M17_ADDR_BYTES]);
m17_addr_cat_t m17_addr_category(const uint8_t in[M17_ADDR_BYTES]);
bool m17_addr_decode(const uint8_t in[M17_ADDR_BYTES], char *out, size_t outsz);

void m17_lsf_encode(uint8_t lsf[M17_LSF_BYTES], uint8_t payload[M17_PAYLOAD_BYTES]);
int m17_lsf_decode(const uint8_t payload[M17_PAYLOAD_BYTES], m17_fec_work_t *w, uint8_t lsf[M17_LSF_BYTES]);

void m17_stream_encode(const uint8_t lsf[M17_LSF_BYTES], uint8_t lich_count, uint16_t frame_num,
		       const uint8_t stream_pl[M17_STREAM_VOICE_BITS / 8], uint8_t payload[M17_PAYLOAD_BYTES]);
// The payload's Viterbi corrections (never negative), with the frame number and payload decoded whatever the LICH
// gave. *lich_errs: the LICH's Golay corrections, or -1 when a word failed; lich_count and lich_chunk are then not
// meaningful
int m17_stream_decode(const uint8_t payload[M17_PAYLOAD_BYTES], m17_fec_work_t *w, uint8_t *lich_count,
		      uint8_t lich_chunk[5], uint16_t *frame_num, uint8_t stream_pl[M17_STREAM_VOICE_BITS / 8],
		      int *lich_errs);
// The four Golay(24,12) words of a stream frame's LICH, in air order, so a caller can bound each word's
// corrections. Derandomized and deinterleaved here; the randomizer table stays in this file.
void m17_stream_lich_words(const uint8_t payload[M17_PAYLOAD_BYTES], uint32_t words[4]);

void m17_packet_pack(const uint8_t data[25], uint8_t frame_num, bool last, uint8_t valid_bytes, uint8_t bits[26]);
void m17_packet_unpack(const uint8_t bits[26], uint8_t data[25], uint8_t *frame_num, bool *last,
		       uint8_t *valid_bytes);

void m17_packet_encode(const uint8_t data[25], uint8_t frame_num, bool last, uint8_t valid_bytes,
		       uint8_t payload[M17_PAYLOAD_BYTES]);
int m17_packet_decode(const uint8_t payload[M17_PAYLOAD_BYTES], m17_fec_work_t *w, uint8_t data[25],
		      uint8_t *frame_num, bool *last, uint8_t *valid_bytes);

void m17_bert_encode(uint8_t payload[M17_PAYLOAD_BYTES]);
// The same coding as m17_bert_encode, for 197 bits the caller supplies (a running PRBS). The four tail bits stay 0.
void m17_bert_encode_bits(const uint8_t bits[], uint8_t payload[M17_PAYLOAD_BYTES]);
int m17_bert_decode(const uint8_t payload[M17_PAYLOAD_BYTES], m17_fec_work_t *w, uint8_t out[M17_BERT_BYTES]);

#endif
