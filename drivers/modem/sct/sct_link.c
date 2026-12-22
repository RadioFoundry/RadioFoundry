// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
#include <stddef.h>
#include "sct_link.h"
#include "sct_dmr.h"

// A byte-wide link (SPI) can leave the chip's 16-bit word framing a byte out. The chip then reads every packet a byte
// late and answers each with the one packet it makes up for that case, a READ with ACK 0x0F (SCT_ACK_SLIPPED), until it is
// reset or one more byte moves the framing back (docs/spec/modem-sct.md 8)
static bool slipped(const uint8_t *pkt, uint16_t len)
{
	return len >= SCT_HDR_BYTES + 2u && pkt[SCT_HDR_BYTES - 1u] == SCT_TYPE_READ && pkt[SCT_HDR_BYTES] == SCT_F_ACK &&
	       pkt[SCT_HDR_BYTES + 1u] == SCT_ACK_SLIPPED;
}

__attribute__((hot)) static void on_packet(const uint8_t *pkt, uint16_t len, void *ctx)
{
	sct_link_t *l = ctx;

	if (l->host->realign != NULL && slipped(pkt, len)) {
		uint32_t now = l->host->now_ms();

		if (l->realigns == 0u || now - l->realign_ms >= SCT_LINK_REALIGN_HOLD_MS) {
			l->host->realign(l->host->ctx);
			l->realign_ms = now;
			l->realigns++;
		}
	}

	if (l->packet != NULL && l->packet(pkt, len, l->ctx)) {
		return;
	}
#if SCT_LINK_READERS
	uint32_t now_us = l->now_us();

	if (l->tap != NULL && sct_tap_reply(l->tap, pkt, len, now_us)) {
		return;
	}
	if (l->ring != NULL && sct_ring_reply(l->ring, pkt, len, now_us)) {
		return;
	}
#endif
	sct_dmr_packet(pkt, len, l->host->now_ms());
}

#if SCT_LINK_READERS
static bool tap_out(const sct_link_t *l)
{
	return l->tap != NULL && sct_tap_waiting(l->tap);
}

static bool ring_out(const sct_link_t *l)
{
	return l->ring != NULL && sct_ring_waiting(l->ring);
}

// A reader's replies in one transfer: the chip queues a request's replies before it raises its lines, so they come
// back to back. What the read misses (a packet of the engine's queued ahead of them, so the count falls short) the
// normal read takes next
static void tap_bulk(sct_link_t *l)
{
	uint16_t want = tap_out(l) ? sct_tap_reply_bytes(l->tap) : ring_out(l) ? sct_ring_reply_bytes(l->ring) : 0, n;

	if (want == 0 || want > SCT_LINK_BULK_BYTES || l->bulk == NULL || l->host->read_bulk == NULL ||
	    (n = l->host->read_bulk(l->bulk, want, l->host->ctx)) == 0) {
		return;
	}
	for (uint16_t i = 0; i < n; i++) {
		uint16_t plen;

		if (sct_rx_feed(l->rx, l->bulk[i], &plen)) {
			on_packet(l->rx->buf, plen, l);
		}
	}
}

// The readers' requests count in the chip's health: in FM and in an air session they are the only ones, and a chip
// that stops answering them is restarted like one that stops answering the engine. Answers whose pointer is out of
// place or stands still count as misses: a chip that answers reads but no longer samples is restarted too
static void reader_health(sct_link_t *l)
{
	uint32_t now_ms = l->host->now_ms(), to = 0, re = 0, st = 0, an = 0;

	if (l->tap != NULL) {
		to += l->tap->timeouts;
		re += l->tap->refusals;
		st += l->tap->stalls;
		an += l->tap->answers;
	}
	if (l->ring != NULL) {
		to += l->ring->timeouts;
		re += l->ring->refusals;
		st += l->ring->stalls;
		an += l->ring->answers;
	}
	// The vocoder's play (its loop-back work mode) holds the fill pointers still: a stall then is no fault
	bool stalled = st != l->stalls && !sct_dmr_playing();

	l->stalls = st;
	if (to != l->timeouts || re != l->refusals || stalled) {
		l->timeouts = to;
		l->refusals = re;
		sct_dmr_board_request(false, now_ms);
	} else if (an != l->answers) {
		sct_dmr_board_request(true, now_ms);
	}
	l->answers = an;
}
#endif

__attribute__((hot)) void sct_link_poll(sct_link_t *l)
{
#if !SCT_LINK_READERS
	sct_host_poll(l->host, l->rx, on_packet, l);
}
#else
	tap_bulk(l);
	sct_host_poll(l->host, l->rx, on_packet, l);
	if (l->tap == NULL && l->ring == NULL) {
		return;
	}
	uint16_t n = 0;

	if (!sct_dmr_field_busy()) {
		// One reader's request out at a time: their replies share a TYPE. The tap has a request due on nearly every
		// pass, so the ring's writes (a start, or the restores after a stop while the tap runs) go first
		bool ring = l->ring != NULL && !sct_dmr_recording();
		bool ring_first = ring && sct_ring_writes_pending(l->ring);

		if (ring_first && !tap_out(l)) {
			n = sct_ring_request(l->ring, l->tap_pkt, l->now_us());
		}
		if (n == 0 && l->tap != NULL && !ring_out(l)) {
			n = sct_tap_request(l->tap, l->tap_pkt, l->now_us());
		}
		if (n == 0 && !ring_first && ring && !tap_out(l)) {
			n = sct_ring_request(l->ring, l->tap_pkt, l->now_us());
		}
	}
	if (n != 0) {
		sct_host_send(l->host, l->tap_pkt->buf, n);
	}
	reader_health(l);
}
#endif

__attribute__((hot)) bool sct_link_send(sct_link_t *l, const uint8_t *buf, uint16_t len)
{
#if SCT_LINK_READERS
	if (l->tap != NULL || l->ring != NULL) {
		uint32_t t0 = l->now_us();

		while ((tap_out(l) || ring_out(l)) && l->now_us() - t0 < SCT_LINK_DRAIN_US) {
			tap_bulk(l);
			sct_host_poll(l->host, l->rx, on_packet, l);
		}
	}
#endif
	return sct_host_send(l->host, buf, len);
}
