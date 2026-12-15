// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// RT-4D compact data bridge helpers: send an application payload as a sequence
// of TLV fragments within a bearer MTU, rebuild incoming messages, and encode
// the small TLV ACK used by DMR/P25/NXDN packet data and the KISS/ATAK gateway.
#ifndef RFOUNDRY_RT4D_DATA_H
#define RFOUNDRY_RT4D_DATA_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "rt4d_tlv.h"

#define RT4D_DATA_DMR_MTU	596u	// DMR large-data packet bearer MTU (Task 13)
#define RT4D_DATA_ACK_LEN	(RT4D_TLV_OVERHEAD + 2u)

// Deliver one complete TLV fragment over the current bearer. True on success.
typedef bool (*rt4d_data_send_fn)(const uint8_t *frame, size_t len, void *ctx);

// Max payload bytes one TLV fragment carries in a bearer of frame_cap bytes.
uint16_t rt4d_data_frag_payload(uint16_t frame_cap);
// Fragment count for a payload of len bytes at frame_cap; 0 when invalid or >16 fragments.
uint8_t rt4d_data_frag_count(uint16_t len, uint16_t frame_cap);

// Build and send all TLV fragments of one message with a shared seq. frame is caller scratch of at
// least frame_cap bytes (frame_cap is the bearer MTU, e.g. RT4D_DATA_DMR_MTU). Returns the number of
// fragments sent (1..16), or 0 on invalid arguments, oversize fragmentation or a send failure.
uint8_t rt4d_data_send(uint8_t type, uint16_t seq, const uint8_t *payload, uint16_t len,
		       uint16_t frame_cap, rt4d_data_send_fn send, void *ctx,
		       uint8_t *frame, uint16_t frame_cap_scratch);

// Feed one received TLV fragment into a reassembly state (rt4d_tlv_rx_ingest wrapper). Returns 1
// when complete (payload in rx->buf, length rx->total_len, type rx->type, seq rx->seq), 0 for more
// fragments and -1 for a malformed or inconsistent fragment.
int rt4d_data_receive(rt4d_tlv_rx_t *rx, const uint8_t *frame, size_t len);

// Build/parse a single-fragment TLV ACK: type RT4D_TLV_ACK, payload [acked_seq, status].
size_t rt4d_data_ack_build(uint8_t out[RT4D_DATA_ACK_LEN], uint8_t acked_seq, uint8_t status);
bool rt4d_data_ack_parse(const uint8_t *frame, size_t len, uint8_t *acked_seq, uint8_t *status);

#endif
