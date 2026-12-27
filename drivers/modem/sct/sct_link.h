// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// One SCT baseband's host link as its owning task drives it (docs/spec/modem-sct.md 8): the chip's packets to the
// receive tap (sct_tap.h), the symbol ring reader (sct_ring.h) or the DMR engine (sct_dmr.h), the readers' next
// request (one out at a time), their replies read in one bulk transfer where the link offers one
// (sct_host_t.read_bulk), and their answers counted in the chip's health. Any
// board with the chip uses it, whatever the bus.
//
// The board's task calls sct_link_poll every pass under the lock the engine sends under (sct_dmr_port_t.lock), and the
// engine's port sends through sct_link_send, which first takes in the tap's replies still coming: a packet written
// meanwhile would clock out the bytes the chip is sending, and they would be lost.
//
// No RTOS calls and no waits: the host tests drive it with any clock.
#ifndef SCT_LINK_H
#define SCT_LINK_H

#include <stdint.h>
#include <stdbool.h>
#include "sct_host.h"
#include "sct_pkt.h"
#include "sct_tap.h"
#include "sct_ring.h"

// The readers (tap, ring) built in: only a board that uses them (a board.mk flag) pays their stack and flash
#ifndef SCT_LINK_READERS
#define SCT_LINK_READERS	0
#endif

// The bulk buffer a link with a tap needs: a request's replies
#define SCT_LINK_BULK_BYTES	((SCT_TAP_READS_MAX + SCT_TAP_EXTRA_MAX) * SCT_TAP_REPLY_BYTES)
_Static_assert((SCT_RING_READS_MAX + SCT_RING_EXTRA_MAX) * SCT_RING_REPLY_BYTES <= SCT_LINK_BULK_BYTES, "ring replies fit");
// sct_link_send's wait for the tap's replies, at most: a request answered in full takes about 10 ms
#define SCT_LINK_DRAIN_US	20000u

typedef struct {
	const sct_host_t *host;
	sct_rx_t *rx;
	uint32_t (*now_us)(void);		// the tap's clock (the engine's is the host's now_ms)
#if SCT_LINK_READERS
	// Optional, with CONFIG_AIR or a board's APRS tap: the receive tap, its request packet and the bulk buffer
	// (SCT_LINK_BULK_BYTES)
	sct_tap_t *tap;
	sct_pkt_t *tap_pkt;		// the readers' request packet (the tap's or the ring's)
	uint8_t *bulk;
	// Optional, with CONFIG_AIR: the symbol ring reader (needs tap_pkt and bulk too)
	sct_ring_t *ring;
#endif
	// Optional: every packet first; true when the board took it
	bool (*packet)(const uint8_t *pkt, uint16_t len, void *ctx);
	void *ctx;
	// The link's state, zero at start
#if SCT_LINK_READERS
	uint32_t answers, timeouts, refusals, stalls;	// the readers' counts last seen
#endif
	uint32_t realign_ms;	// when the framing was last moved on
	uint32_t realigns;	// times moved on (a view key)
} sct_link_t;

// After a realign, the answers to the packets sent before it still come back slipped: none moves the framing again
// for this long
#define SCT_LINK_REALIGN_HOLD_MS	200u

// One pass: the tap's replies, the chip's packets, the tap's next request, the health
void sct_link_poll(sct_link_t *l);
// The engine's packet to the chip (sct_dmr_port_t.send)
bool sct_link_send(sct_link_t *l, const uint8_t *buf, uint16_t len);
#endif
