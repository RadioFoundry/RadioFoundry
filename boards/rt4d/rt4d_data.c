// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// RT-4D compact data bridge helpers (TLV fragmentation, MTU and ACK; host-testable).
#include "rt4d_data.h"

uint16_t rt4d_data_frag_payload(uint16_t frame_cap)
{
	if (frame_cap <= RT4D_TLV_OVERHEAD) {
		return 0u;
	}
	return (uint16_t)(frame_cap - RT4D_TLV_OVERHEAD);
}

uint8_t rt4d_data_frag_count(uint16_t len, uint16_t frame_cap)
{
	uint16_t chunk = rt4d_data_frag_payload(frame_cap);
	if (chunk == 0u || len == 0u) {
		return 0u;
	}
	uint32_t count = ((uint32_t)len + chunk - 1u) / chunk;
	return count <= RT4D_TLV_FRAG_MAX ? (uint8_t)count : 0u;
}

uint8_t rt4d_data_send(uint8_t type, uint16_t seq, const uint8_t *payload, uint16_t len,
		       uint16_t frame_cap, rt4d_data_send_fn send, void *ctx,
		       uint8_t *frame, uint16_t frame_cap_scratch)
{
	if (payload == NULL || len == 0u || send == NULL || frame == NULL ||
	    frame_cap_scratch < frame_cap) {
		return 0u;
	}
	uint16_t chunk = rt4d_data_frag_payload(frame_cap);
	uint8_t count = rt4d_data_frag_count(len, frame_cap);
	if (count == 0u) {
		return 0u;
	}
	uint16_t off = 0u;
	for (uint8_t i = 0u; i < count; i++) {
		uint16_t rem = (uint16_t)(len - off);
		uint16_t plen = rem < chunk ? rem : chunk;
		size_t n = rt4d_tlv_build_fragment(frame, frame_cap, type, (uint8_t)seq,
						   payload + off, plen, len, i, count);
		if (n == 0u || !send(frame, n, ctx)) {
			return 0u;
		}
		off = (uint16_t)(off + plen);
	}
	return count;
}

int rt4d_data_receive(rt4d_tlv_rx_t *rx, const uint8_t *frame, size_t len)
{
	return rt4d_tlv_rx_ingest(rx, frame, len);
}

size_t rt4d_data_ack_build(uint8_t out[RT4D_DATA_ACK_LEN], uint8_t acked_seq, uint8_t status)
{
	uint8_t p[2] = { acked_seq, status };

	if (out == NULL) {
		return 0u;
	}
	return rt4d_tlv_build_fragment(out, RT4D_DATA_ACK_LEN, RT4D_TLV_ACK, acked_seq,
				       p, 2u, 2u, 0u, 1u);
}

bool rt4d_data_ack_parse(const uint8_t *frame, size_t len, uint8_t *acked_seq, uint8_t *status)
{
	rt4d_tlv_frag_t f;

	if (!rt4d_tlv_parse(frame, len, &f) || f.type != RT4D_TLV_ACK || f.payload_len != 2u) {
		return false;
	}
	if (acked_seq != NULL) {
		*acked_seq = f.payload[0];
	}
	if (status != NULL) {
		*status = f.payload[1];
	}
	return true;
}
