// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Host tests for the RT-4D compact data bridge (MTU fragmentation, receive, ACK).
#include <stdio.h>
#include <string.h>

#include "rt4d_data.h"

#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); return 1; } } while (0)

typedef struct {
	uint8_t frags[RT4D_TLV_FRAG_MAX][RT4D_DATA_DMR_MTU];
	size_t lens[RT4D_TLV_FRAG_MAX];
	int count;
	int fail_at;	// 1-based fragment index to fail, 0 = never
} sink_t;

static bool sink_send(const uint8_t *frame, size_t len, void *ctx)
{
	sink_t *s = ctx;
	s->count++;
	if (s->fail_at != 0 && s->count == s->fail_at) {
		return false;
	}
	if (s->count > (int)RT4D_TLV_FRAG_MAX || len > RT4D_DATA_DMR_MTU) {
		return false;
	}
	memcpy(s->frags[s->count - 1], frame, len);
	s->lens[s->count - 1] = len;
	return true;
}

static int test_mtu_and_counts(void)
{
	CHECK(rt4d_data_frag_payload(RT4D_TLV_OVERHEAD) == 0u);
	CHECK(rt4d_data_frag_payload(RT4D_TLV_OVERHEAD + 1u) == 1u);
	CHECK(rt4d_data_frag_payload(RT4D_DATA_DMR_MTU) == RT4D_DATA_DMR_MTU - RT4D_TLV_OVERHEAD);
	CHECK(rt4d_data_frag_count(0u, RT4D_DATA_DMR_MTU) == 0u);
	CHECK(rt4d_data_frag_count(1u, RT4D_TLV_OVERHEAD) == 0u);
	CHECK(rt4d_data_frag_count(1u, RT4D_DATA_DMR_MTU) == 1u);
	// DMR MTU 596 -> 587 payload bytes per fragment.
	CHECK(rt4d_data_frag_count(587u, RT4D_DATA_DMR_MTU) == 1u);
	CHECK(rt4d_data_frag_count(588u, RT4D_DATA_DMR_MTU) == 2u);
	CHECK(rt4d_data_frag_count(587u * 16u, RT4D_DATA_DMR_MTU) == 16u);
	CHECK(rt4d_data_frag_count(587u * 16u + 1u, RT4D_DATA_DMR_MTU) == 0u);
	return 0;
}

static int test_dmr_mtu_roundtrip(void)
{
	static uint8_t payload[1500];
	const uint16_t len = 1300u;	// 3 fragments at 587 B payload each
	for (uint16_t i = 0; i < len; i++) {
		payload[i] = (uint8_t)(i * 37u + 11u);
	}
	sink_t s;
	memset(&s, 0, sizeof(s));
	uint8_t frame[RT4D_DATA_DMR_MTU];
	uint8_t count = rt4d_data_send(RT4D_TLV_TAK_PACKET, 0x5Au, payload, len,
				       RT4D_DATA_DMR_MTU, sink_send, &s, frame, sizeof(frame));
	CHECK(count == 3u && s.count == 3);
	CHECK(s.lens[0] == RT4D_DATA_DMR_MTU && s.lens[1] == RT4D_DATA_DMR_MTU &&
	      s.lens[2] == (size_t)(1300u - 2u * 587u + RT4D_TLV_OVERHEAD));

	// Feed in order through the bridge receive wrapper.
	uint8_t out[1500];
	rt4d_tlv_rx_t rx;
	rt4d_tlv_rx_init(&rx, out, sizeof(out));
	CHECK(rt4d_data_receive(&rx, s.frags[0], s.lens[0]) == 0);
	CHECK(rt4d_data_receive(&rx, s.frags[1], s.lens[1]) == 0);
	CHECK(rt4d_data_receive(&rx, s.frags[2], s.lens[2]) == 1);
	CHECK(rx.type == RT4D_TLV_TAK_PACKET && rx.seq == 0x5Au && rx.total_len == len);
	CHECK(memcmp(out, payload, len) == 0);

	// Out-of-order with duplicate tail also completes; each fragment is a valid TLV frame.
	rt4d_tlv_rx_init(&rx, out, sizeof(out));
	CHECK(rt4d_data_receive(&rx, s.frags[0], s.lens[0]) == 0);
	CHECK(rt4d_data_receive(&rx, s.frags[2], s.lens[2]) == 0);
	CHECK(rt4d_data_receive(&rx, s.frags[1], s.lens[1]) == 1);
	CHECK(memcmp(out, payload, len) == 0);
	rt4d_tlv_frag_t f;
	CHECK(rt4d_tlv_parse(s.frags[0], s.lens[0], &f));
	CHECK(f.index == 0 && f.count == 3 && f.total_len == 1300u && f.seq == 0x5Au);
	CHECK(rt4d_tlv_parse(s.frags[2], s.lens[2], &f));
	CHECK(f.index == 2 && f.count == 3 && f.flags == RT4D_TLV_FLAG_LAST);
	return 0;
}

static int test_send_failures_and_limits(void)
{
	static uint8_t payload[587u * 16u + 1u];
	static uint8_t frame[RT4D_DATA_DMR_MTU];
	for (size_t i = 0; i < sizeof(payload); i++) {
		payload[i] = (uint8_t)i;
	}
	sink_t s;
	memset(&s, 0, sizeof(s));

	CHECK(rt4d_data_send(RT4D_TLV_TAK_PACKET, 1, NULL, 10, RT4D_DATA_DMR_MTU,
			     sink_send, &s, frame, sizeof(frame)) == 0);
	CHECK(rt4d_data_send(RT4D_TLV_TAK_PACKET, 1, payload, 0, RT4D_DATA_DMR_MTU,
			     sink_send, &s, frame, sizeof(frame)) == 0);
	CHECK(rt4d_data_send(0, 1, payload, 10, RT4D_DATA_DMR_MTU,
			     sink_send, &s, frame, sizeof(frame)) == 0);
	CHECK(rt4d_data_send(RT4D_TLV_TAK_PACKET, 1, payload, 10, RT4D_DATA_DMR_MTU,
			     NULL, &s, frame, sizeof(frame)) == 0);
	CHECK(rt4d_data_send(RT4D_TLV_TAK_PACKET, 1, payload, 10, RT4D_DATA_DMR_MTU,
			     sink_send, &s, NULL, sizeof(frame)) == 0);
	CHECK(rt4d_data_send(RT4D_TLV_TAK_PACKET, 1, payload, 10, RT4D_DATA_DMR_MTU,
			     sink_send, &s, frame, sizeof(frame) - 1u) == 0);
	// Exactly 16 full fragments fits; 16 fragments plus one byte is refused before sending.
	CHECK(rt4d_data_frag_count(587u * 16u + 1u, RT4D_DATA_DMR_MTU) == 0u);
	CHECK(rt4d_data_send(RT4D_TLV_TAK_PACKET, 1, payload, 587u * 16u + 1u, RT4D_DATA_DMR_MTU,
			     sink_send, &s, frame, sizeof(frame)) == 0);
	CHECK(s.count == 0);

	// A mid-message send failure returns 0; the seq stays the same so a retry is idempotent.
	s.fail_at = 3;
	s.count = 0;
	CHECK(rt4d_data_send(RT4D_TLV_TAK_PACKET, 0x33u, payload, 1300u, RT4D_DATA_DMR_MTU,
			     sink_send, &s, frame, sizeof(frame)) == 0);
	CHECK(s.count == 3 && s.fail_at == 3);
	// Retry with the same seq from a fresh receiver: fragments 0/1 duplicate accepted, 2 completes.
	uint8_t out[1500];
	rt4d_tlv_rx_t rx;
	rt4d_tlv_rx_init(&rx, out, sizeof(out));
	CHECK(rt4d_data_receive(&rx, s.frags[0], s.lens[0]) == 0);
	CHECK(rt4d_data_receive(&rx, s.frags[1], s.lens[1]) == 0);
	s.fail_at = 0;
	s.count = 0;
	CHECK(rt4d_data_send(RT4D_TLV_TAK_PACKET, 0x33u, payload, 1300u, RT4D_DATA_DMR_MTU,
			     sink_send, &s, frame, sizeof(frame)) == 3u);
	CHECK(rt4d_data_receive(&rx, s.frags[0], s.lens[0]) == 0);
	CHECK(rt4d_data_receive(&rx, s.frags[1], s.lens[1]) == 0);
	CHECK(rt4d_data_receive(&rx, s.frags[2], s.lens[2]) == 1);
	CHECK(memcmp(out, payload, 1300u) == 0);

	// A receiver buffer smaller than total_len refuses the first fragment.
	uint8_t small[64];
	rt4d_tlv_rx_init(&rx, small, sizeof(small));
	CHECK(rt4d_data_receive(&rx, s.frags[0], s.lens[0]) == -1);
	return 0;
}

static int test_acks(void)
{
	uint8_t ack[RT4D_DATA_ACK_LEN];
	CHECK(rt4d_data_ack_build(NULL, 1, 0) == 0u);
	CHECK(rt4d_data_ack_build(ack, 0x42u, 0x00u) == RT4D_DATA_ACK_LEN);
	uint8_t seq = 0, status = 0xFFu;
	CHECK(rt4d_data_ack_parse(ack, sizeof(ack), &seq, &status));
	CHECK(seq == 0x42u && status == 0x00u);
	CHECK(rt4d_data_ack_parse(ack, sizeof(ack), NULL, NULL));
	CHECK(rt4d_data_ack_build(ack, 0x07u, 0x02u) == RT4D_DATA_ACK_LEN);
	CHECK(rt4d_data_ack_parse(ack, sizeof(ack), &seq, &status));
	CHECK(seq == 0x07u && status == 0x02u);

	// Corrupt CRC, wrong length and wrong TLV type are rejected.
	ack[sizeof(ack) - 1u] ^= 1u;
	CHECK(!rt4d_data_ack_parse(ack, sizeof(ack), &seq, &status));
	ack[sizeof(ack) - 1u] ^= 1u;
	CHECK(!rt4d_data_ack_parse(ack, sizeof(ack) - 1u, &seq, &status));
	uint8_t other[RT4D_DATA_ACK_LEN];
	uint8_t p[2] = { 1, 0 };
	CHECK(rt4d_tlv_build_fragment(other, sizeof(other), RT4D_TLV_CONTROL, 1, p, 2, 2, 0, 1) ==
	      RT4D_DATA_ACK_LEN);
	CHECK(!rt4d_data_ack_parse(other, sizeof(other), &seq, &status));
	// A TLV_ACK carrying a wrong payload length is rejected by the ACK parser.
	uint8_t longer[RT4D_DATA_ACK_LEN + 1];
	uint8_t p3[3] = { 1, 2, 3 };
	size_t n3 = rt4d_tlv_build_fragment(longer, sizeof(longer), RT4D_TLV_ACK, 1, p3, 3, 3, 0, 1);
	CHECK(n3 == RT4D_DATA_ACK_LEN + 1u && !rt4d_data_ack_parse(longer, n3, &seq, &status));
	return 0;
}

int main(void)
{
	if (test_mtu_and_counts() || test_dmr_mtu_roundtrip() || test_send_failures_and_limits() ||
	    test_acks()) {
		return 1;
	}
	printf("dataBridgeTest: ok\n");
	return 0;
}
