// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// RT-4D compact TLV container for DMR/P25/NXDN data and KISS/ATAK bridge.
// Host-testable packet codec (Task 13/14 shared data layer).
#ifndef RFOUNDRY_RT4D_TLV_H
#define RFOUNDRY_RT4D_TLV_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// TLV message type (byte 0 of every fragment)
typedef enum {
	RT4D_TLV_TAK_PACKET = 1,	// raw TAK protobuf / CoT payload
	RT4D_TLV_SMS_TEXT = 2,		// text message / SMS fallback
	RT4D_TLV_KISS_FRAME = 3,	// tunnelled KISS/AX.25 data frame
	RT4D_TLV_ACK = 4,		// acknowledgement: payload = [acked_seq, status]
	RT4D_TLV_CONTROL = 5,		// control/MTU negotiation: payload octets
} rt4d_tlv_type_t;

#define RT4D_TLV_FLAG_FIRST	0x01u
#define RT4D_TLV_FLAG_LAST	0x02u
#define RT4D_TLV_HDR_BYTES	7u	// type, flags, seq, index, count, total LE16
#define RT4D_TLV_CRC_BYTES	2u
#define RT4D_TLV_OVERHEAD	(RT4D_TLV_HDR_BYTES + RT4D_TLV_CRC_BYTES)
#define RT4D_TLV_FRAG_MAX	16u

typedef struct {
	uint8_t type;
	uint8_t flags;
	uint8_t seq;
	uint8_t index;
	uint8_t count;
	uint16_t total_len;
	const uint8_t *payload;
	uint16_t payload_len;
} rt4d_tlv_frag_t;

// Build one fragment of a message split into count fragments. payload is this
// fragment's slice; total_len is the whole message length. count 1..16.
// out cap must be len(payload) + RT4D_TLV_OVERHEAD. Returns bytes or 0.
size_t rt4d_tlv_build_fragment(uint8_t *out, size_t cap, uint8_t type, uint8_t seq,
			       const uint8_t *payload, uint16_t payload_len,
			       uint16_t total_len, uint8_t index, uint8_t count);

// Parse and verify one fragment (CRC-16/X.25 trailer over all preceding bytes).
bool rt4d_tlv_parse(const uint8_t *in, size_t len, rt4d_tlv_frag_t *out);

// Reassembly state. buf/cap are caller-owned; up to 16 fragments with index 0
// first and the rest in any order. Caller clears with rt4d_tlv_rx_init before
// a new message.
typedef struct {
	uint8_t *buf;
	uint16_t cap;
	uint16_t total_len;
	uint16_t chunk_len;		// payload bytes per non-last fragment
	uint16_t have_mask;		// bits 0..count-1 received
	uint8_t type;
	uint8_t seq;
	uint8_t count;
	bool active;
} rt4d_tlv_rx_t;

void rt4d_tlv_rx_init(rt4d_tlv_rx_t *r, uint8_t *buf, uint16_t cap);
// Feed one fragment. Returns 1 when the whole message is reassembled in r->buf,
// 0 when more fragments are needed, -1 for a malformed/inconsistent/oversize
// fragment. A completed message leaves the buffer valid until init.
int rt4d_tlv_rx_ingest(rt4d_tlv_rx_t *r, const uint8_t *frag, size_t len);

// CRC-16/X.25 helper exposed for host tests/other containers.
uint16_t rt4d_tlv_crc16(const uint8_t *data, size_t len);

#endif
