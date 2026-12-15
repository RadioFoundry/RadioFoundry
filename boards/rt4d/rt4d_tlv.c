// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// RT-4D compact TLV data container (host-testable).
#include "rt4d_tlv.h"

#include <string.h>

uint16_t rt4d_tlv_crc16(const uint8_t *data, size_t len)
{
	uint16_t crc = 0xFFFFu;

	for (size_t i = 0; i < len; i++) {
		crc ^= data[i];
		for (uint8_t bit = 0; bit < 8u; bit++) {
			crc = (crc & 1u) ? (uint16_t)((crc >> 1) ^ 0x8408u) : (uint16_t)(crc >> 1);
		}
	}
	return (uint16_t)~crc;
}

size_t rt4d_tlv_build_fragment(uint8_t *out, size_t cap, uint8_t type, uint8_t seq,
			       const uint8_t *payload, uint16_t payload_len,
			       uint16_t total_len, uint8_t index, uint8_t count)
{
	if (out == NULL || (payload_len != 0u && payload == NULL) ||
	    type < RT4D_TLV_TAK_PACKET || type > RT4D_TLV_CONTROL ||
	    count == 0u || count > RT4D_TLV_FRAG_MAX || index >= count ||
	    payload_len == 0u || total_len == 0u ||
	    payload_len + RT4D_TLV_OVERHEAD > cap) {
		return 0u;
	}
	if (count == 1u && total_len != payload_len) {
		return 0u;
	}
	if (count > 1u && total_len <= payload_len) {
		return 0u;
	}
	uint8_t flags = 0u;
	if (index == 0u) {
		flags |= RT4D_TLV_FLAG_FIRST;
	}
	if ((uint8_t)(index + 1u) == count) {
		flags |= RT4D_TLV_FLAG_LAST;
	}
	out[0] = type;
	out[1] = flags;
	out[2] = seq;
	out[3] = index;
	out[4] = count;
	out[5] = (uint8_t)total_len;
	out[6] = (uint8_t)(total_len >> 8);
	memcpy(out + RT4D_TLV_HDR_BYTES, payload, payload_len);
	uint16_t crc = rt4d_tlv_crc16(out, RT4D_TLV_HDR_BYTES + payload_len);
	size_t pos = RT4D_TLV_HDR_BYTES + payload_len;
	out[pos] = (uint8_t)crc;
	out[pos + 1u] = (uint8_t)(crc >> 8);
	return pos + RT4D_TLV_CRC_BYTES;
}

bool rt4d_tlv_parse(const uint8_t *in, size_t len, rt4d_tlv_frag_t *out)
{
	if (in == NULL || out == NULL || len < RT4D_TLV_OVERHEAD) {
		return false;
	}
	uint8_t type = in[0], flags = in[1], seq = in[2], index = in[3], count = in[4];
	uint16_t total = (uint16_t)(in[5] | ((uint16_t)in[6] << 8));
	uint16_t plen = (uint16_t)(len - RT4D_TLV_OVERHEAD);
	if (type < RT4D_TLV_TAK_PACKET || type > RT4D_TLV_CONTROL ||
	    count == 0u || count > RT4D_TLV_FRAG_MAX || index >= count ||
	    plen == 0u || total == 0u) {
		return false;
	}
	uint8_t want_flags = 0u;
	if (index == 0u) {
		want_flags |= RT4D_TLV_FLAG_FIRST;
	}
	if ((uint8_t)(index + 1u) == count) {
		want_flags |= RT4D_TLV_FLAG_LAST;
	}
	if (flags != want_flags) {
		return false;
	}
	if (count == 1u && total != plen) {
		return false;
	}
	if (count > 1u && total <= plen) {
		return false;
	}
	uint16_t crc = (uint16_t)(in[len - 2u] | ((uint16_t)in[len - 1u] << 8));
	if (rt4d_tlv_crc16(in, len - RT4D_TLV_CRC_BYTES) != crc) {
		return false;
	}
	out->type = type;
	out->flags = flags;
	out->seq = seq;
	out->index = index;
	out->count = count;
	out->total_len = total;
	out->payload = in + RT4D_TLV_HDR_BYTES;
	out->payload_len = plen;
	return true;
}

void rt4d_tlv_rx_init(rt4d_tlv_rx_t *r, uint8_t *buf, uint16_t cap)
{
	if (r == NULL) {
		return;
	}
	memset(r, 0, sizeof(*r));
	r->buf = buf;
	r->cap = cap;
}

int rt4d_tlv_rx_ingest(rt4d_tlv_rx_t *r, const uint8_t *frag, size_t len)
{
	rt4d_tlv_frag_t f;

	if (r == NULL || r->buf == NULL || !rt4d_tlv_parse(frag, len, &f)) {
		return -1;
	}
	if (!r->active) {
		if (f.index != 0u || f.total_len > r->cap) {
			return -1;
		}
		r->active = true;
		r->type = f.type;
		r->seq = f.seq;
		r->count = f.count;
		r->total_len = f.total_len;
		r->chunk_len = f.payload_len;
		r->have_mask = 0u;
	} else if (f.type != r->type || f.seq != r->seq || f.count != r->count ||
		   f.total_len != r->total_len) {
		return -1;
	}
	uint32_t offset = (uint32_t)f.index * (uint32_t)r->chunk_len;
	if (f.index + 1u < r->count) {
		if (f.payload_len != r->chunk_len) {
			return -1;
		}
	} else if (offset + f.payload_len != r->total_len) {
		return -1;
	}
	if (offset + f.payload_len > r->total_len || offset + f.payload_len > r->cap) {
		return -1;
	}
	uint16_t bit = (uint16_t)(1u << f.index);
	if ((r->have_mask & bit) == 0u) {
		memcpy(r->buf + offset, f.payload, f.payload_len);
		r->have_mask |= bit;
	}
	uint16_t all = (uint16_t)((1u << r->count) - 1u);
	return r->have_mask == all ? 1 : 0;
}
