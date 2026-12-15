// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Host tests for the RT-4D compact TLV data container (rt4d_tlv.c).
#include <stdio.h>
#include <string.h>

#include "rt4d_tlv.h"

static int failures;

#define CHECK(cond) do { \
	if (!(cond)) { \
		printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
		failures++; \
	} \
} while (0)

static void test_crc16(void)
{
	static const uint8_t v[] = "123456789";

	// CRC-16/X.25 check value.
	CHECK(rt4d_tlv_crc16(v, 9) == 0x906Eu);
	CHECK(rt4d_tlv_crc16(v, 0) == 0x0000u); // ~init with no bytes
}

static void test_single_fragment(void)
{
	static const uint8_t msg[] = "CoT:lat=41.7148,lon=-72.7273";
	uint8_t frag[128];
	rt4d_tlv_frag_t f;

	size_t n = rt4d_tlv_build_fragment(frag, sizeof(frag), RT4D_TLV_TAK_PACKET, 3,
					   msg, (uint16_t)sizeof(msg) - 1u,
					   (uint16_t)sizeof(msg) - 1u, 0, 1);
	CHECK(n == sizeof(msg) - 1u + RT4D_TLV_OVERHEAD);
	CHECK(rt4d_tlv_parse(frag, n, &f));
	CHECK(f.type == RT4D_TLV_TAK_PACKET);
	CHECK(f.flags == (RT4D_TLV_FLAG_FIRST | RT4D_TLV_FLAG_LAST));
	CHECK(f.seq == 3 && f.index == 0 && f.count == 1);
	CHECK(f.total_len == sizeof(msg) - 1u);
	CHECK(f.payload_len == sizeof(msg) - 1u);
	CHECK(memcmp(f.payload, msg, sizeof(msg) - 1u) == 0);

	// A bit flip anywhere in the header, payload or CRC must be rejected.
	for (size_t i = 0; i < n; i++) {
		frag[i] ^= 0x01u;
		CHECK(!rt4d_tlv_parse(frag, n, &f));
		frag[i] ^= 0x01u;
	}
}

static void test_reassembly(void)
{
	static const uint8_t msg[] = "0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJ";
	const uint16_t total = (uint16_t)sizeof(msg) - 1u;
	const uint16_t chunk = 16u;
	uint8_t frags[RT4D_TLV_FRAG_MAX][64];
	size_t flen[RT4D_TLV_FRAG_MAX];
	uint8_t out[128];
	rt4d_tlv_rx_t rx;
	rt4d_tlv_frag_t f;
	uint8_t count = (uint8_t)((total + chunk - 1u) / chunk);

	CHECK(count == 3u);
	for (uint8_t i = 0; i < count; i++) {
		uint16_t off = (uint16_t)(i * chunk);
		uint16_t plen = (uint16_t)((total - off) < chunk ? (total - off) : chunk);
		flen[i] = rt4d_tlv_build_fragment(frags[i], sizeof(frags[i]),
						  RT4D_TLV_KISS_FRAME, 0x42u,
						  msg + off, plen, total, i, count);
		CHECK(flen[i] == plen + RT4D_TLV_OVERHEAD);
		CHECK(rt4d_tlv_parse(frags[i], flen[i], &f));
		CHECK(f.index == i && f.count == count);
		CHECK((f.flags & RT4D_TLV_FLAG_FIRST) == (i == 0 ? RT4D_TLV_FLAG_FIRST : 0));
		CHECK((f.flags & RT4D_TLV_FLAG_LAST) == (i == count - 1u ? RT4D_TLV_FLAG_LAST : 0));
	}

	// In-order reassembly completes on the last fragment.
	rt4d_tlv_rx_init(&rx, out, sizeof(out));
	CHECK(rt4d_tlv_rx_ingest(&rx, frags[0], flen[0]) == 0);
	CHECK(rt4d_tlv_rx_ingest(&rx, frags[1], flen[1]) == 0);
	CHECK(rt4d_tlv_rx_ingest(&rx, frags[2], flen[2]) == 1);
	CHECK(memcmp(out, msg, total) == 0);

	// Out-of-order tail fragments, duplicate delivery, and a duplicate that
	// still has to validate its CRC.
	rt4d_tlv_rx_init(&rx, out, sizeof(out));
	CHECK(rt4d_tlv_rx_ingest(&rx, frags[0], flen[0]) == 0);
	CHECK(rt4d_tlv_rx_ingest(&rx, frags[2], flen[2]) == 0);
	CHECK(rt4d_tlv_rx_ingest(&rx, frags[0], flen[0]) == 0);
	CHECK(rt4d_tlv_rx_ingest(&rx, frags[2], flen[2]) == 0);
	CHECK(rt4d_tlv_rx_ingest(&rx, frags[1], flen[1]) == 1);
	CHECK(memcmp(out, msg, total) == 0);

	// A corrupt duplicate is rejected, not silently accepted.
	rt4d_tlv_rx_init(&rx, out, sizeof(out));
	CHECK(rt4d_tlv_rx_ingest(&rx, frags[0], flen[0]) == 0);
	frags[0][RT4D_TLV_HDR_BYTES] ^= 0x80u;
	CHECK(rt4d_tlv_rx_ingest(&rx, frags[0], flen[0]) == -1);
	frags[0][RT4D_TLV_HDR_BYTES] ^= 0x80u;
}

static void test_reject(void)
{
	uint8_t frag[64], buf[64];
	rt4d_tlv_frag_t f;
	rt4d_tlv_rx_t rx;
	const uint8_t payload[8] = { 1, 2, 3, 4, 5, 6, 7, 8 };

	// Build-side argument checks.
	CHECK(rt4d_tlv_build_fragment(frag, sizeof(frag), RT4D_TLV_TAK_PACKET, 0,
				     payload, 8, 8, 0, 1) == 8u + RT4D_TLV_OVERHEAD);
	CHECK(rt4d_tlv_build_fragment(frag, 4, RT4D_TLV_TAK_PACKET, 0,
				      payload, 8, 8, 0, 1) == 0u);
	CHECK(rt4d_tlv_build_fragment(frag, sizeof(frag), 0, 0,
				      payload, 8, 8, 0, 1) == 0u);
	CHECK(rt4d_tlv_build_fragment(frag, sizeof(frag), 6, 0,
				      payload, 8, 8, 0, 1) == 0u);
	CHECK(rt4d_tlv_build_fragment(frag, sizeof(frag), RT4D_TLV_TAK_PACKET, 0,
				      payload, 0, 8, 0, 1) == 0u);
	CHECK(rt4d_tlv_build_fragment(frag, sizeof(frag), RT4D_TLV_TAK_PACKET, 0,
				      payload, 8, 8, 0, 0) == 0u);
	CHECK(rt4d_tlv_build_fragment(frag, sizeof(frag), RT4D_TLV_TAK_PACKET, 0,
				      payload, 8, 8, 0, RT4D_TLV_FRAG_MAX + 1u) == 0u);
	CHECK(rt4d_tlv_build_fragment(frag, sizeof(frag), RT4D_TLV_TAK_PACKET, 0,
				      payload, 8, 8, 1, 1) == 0u);
	CHECK(rt4d_tlv_build_fragment(frag, sizeof(frag), RT4D_TLV_TAK_PACKET, 0,
				      payload, 8, 9, 0, 1) == 0u);
	CHECK(rt4d_tlv_build_fragment(frag, sizeof(frag), RT4D_TLV_TAK_PACKET, 0,
				      payload, 8, 9, 0, 2) != 0u);

	// Parse-side rejects.
	size_t n = rt4d_tlv_build_fragment(frag, sizeof(frag), RT4D_TLV_SMS_TEXT, 9,
					   payload, 8, 8, 0, 1);
	CHECK(n == 8u + RT4D_TLV_OVERHEAD);
	CHECK(!rt4d_tlv_parse(frag, n - 1u, &f));
	frag[1] = 0xFFu; // invalid flag combination
	CHECK(!rt4d_tlv_parse(frag, n, &f));
	frag[1] = RT4D_TLV_FLAG_FIRST | RT4D_TLV_FLAG_LAST;
	frag[0] = 0x00u;
	CHECK(!rt4d_tlv_parse(frag, n, &f));
	frag[0] = 0x06u;
	CHECK(!rt4d_tlv_parse(frag, n, &f));
	frag[0] = RT4D_TLV_SMS_TEXT;
	frag[4] = 0u;
	CHECK(!rt4d_tlv_parse(frag, n, &f));
	frag[4] = RT4D_TLV_FRAG_MAX + 1u;
	CHECK(!rt4d_tlv_parse(frag, n, &f));
	frag[4] = 1u;
	frag[5] = 9u; // total != payload for single fragment
	frag[6] = 0u;
	uint16_t crc = rt4d_tlv_crc16(frag, n - 2u);
	frag[n - 2u] = (uint8_t)crc;
	frag[n - 1u] = (uint8_t)(crc >> 8);
	CHECK(!rt4d_tlv_parse(frag, n, &f));

	// Reassembly rejects: first fragment must be index 0; mismatched message
	// identity fields; inconsistent fragment sizes; small receive buffer.
	uint8_t f0[64], f1[64], ft[64];
	size_t n0 = rt4d_tlv_build_fragment(f0, sizeof(f0), RT4D_TLV_CONTROL, 1,
					    payload, 4, 8, 0, 2);
	size_t n1 = rt4d_tlv_build_fragment(f1, sizeof(f1), RT4D_TLV_CONTROL, 1,
					    payload + 4, 4, 8, 1, 2);
	CHECK(n0 == 4u + RT4D_TLV_OVERHEAD && n1 == 4u + RT4D_TLV_OVERHEAD);
	rt4d_tlv_rx_init(&rx, buf, sizeof(buf));
	CHECK(rt4d_tlv_rx_ingest(&rx, f1, n1) == -1);
	CHECK(rt4d_tlv_rx_ingest(&rx, f0, n0) == 0);
	CHECK(rt4d_tlv_rx_ingest(&rx, f1, n1) == 1);
	CHECK(memcmp(buf, payload, 8u) == 0);

	rt4d_tlv_rx_init(&rx, buf, 7u);
	CHECK(rt4d_tlv_rx_ingest(&rx, f0, n0) == -1); // total 8 > cap 7

	// Different sequence/type/total after starting a message.
	rt4d_tlv_rx_init(&rx, buf, sizeof(buf));
	CHECK(rt4d_tlv_rx_ingest(&rx, f0, n0) == 0);
	size_t bad = rt4d_tlv_build_fragment(ft, sizeof(ft), RT4D_TLV_CONTROL, 2,
					    payload + 4, 4, 8, 1, 2);
	CHECK(rt4d_tlv_rx_ingest(&rx, ft, bad) == -1);
	bad = rt4d_tlv_build_fragment(ft, sizeof(ft), RT4D_TLV_ACK, 1,
				      payload + 4, 4, 8, 1, 2);
	CHECK(rt4d_tlv_rx_ingest(&rx, ft, bad) == -1);
	bad = rt4d_tlv_build_fragment(ft, sizeof(ft), RT4D_TLV_CONTROL, 1,
				      payload + 4, 4, 7, 1, 2);
	CHECK(rt4d_tlv_rx_ingest(&rx, ft, bad) == -1);
	// Wrong non-last chunk size: middle fragment with a different payload
	// length than fragment 0's chunk length.
	uint8_t g0[64], gbad[64];
	size_t gn0 = rt4d_tlv_build_fragment(g0, sizeof(g0), RT4D_TLV_CONTROL, 1,
					    payload, 4, 9, 0, 3);
	rt4d_tlv_rx_init(&rx, buf, sizeof(buf));
	CHECK(rt4d_tlv_rx_ingest(&rx, g0, gn0) == 0);
	bad = rt4d_tlv_build_fragment(gbad, sizeof(gbad), RT4D_TLV_CONTROL, 1,
				      payload, 3, 9, 1, 3);
	CHECK(bad != 0u);
	CHECK(rt4d_tlv_rx_ingest(&rx, gbad, bad) == -1);
	// Last fragment whose offset+length does not match total_len.
	bad = rt4d_tlv_build_fragment(gbad, sizeof(gbad), RT4D_TLV_CONTROL, 1,
				      payload, 2, 9, 2, 3);
	CHECK(bad != 0u);
	CHECK(rt4d_tlv_rx_ingest(&rx, gbad, bad) == -1);
}

int main(void)
{
	test_crc16();
	test_single_fragment();
	test_reassembly();
	test_reject();
	if (failures != 0) {
		printf("rt4dTlvTest: %d failures\n", failures);
		return 1;
	}
	printf("rt4dTlvTest: ok\n");
	return 0;
}
