// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The module's serial data link as a byte stream (docs/spec/bluetooth.md 6), whatever the command set: what a linked
// device sends arrives as payloads (bt_state.h data_byte) and goes into the in ring. What the radio writes goes into
// one chunk buffer, and the chunk goes to where the last payload came from once it is full or at the sender's next
// pass. A command set whose module answers a send (the send set send_wait) holds the next until that answer (or
// BT_STREAM_WAIT_MS), and ERR means no device to read it: the chunk is dropped. While a chunk is out the writer
// waits: no ring of replies.
//
// A transport that takes A5 5A as a frame start anywhere (bt_port_t no_a55a) loses a send holding the pair, with no
// answer at all: with cut_a55a a chunk ends right after an A5 that a 5A follows, and the 5A starts the next chunk.
//
// RAM: the in ring (BT_STREAM_IN) is the only copy of what the host sent until the host link task reads it; the chunk
// (BT_STREAM_CHUNK) is one send, sent from where it sits (the command set's header and trailer are separate parts).
//
// One writer and one reader per buffer (the parser feeds in, the host link task reads it; the host link task fills
// out, the module's driver sends it), under the driver's lock where both touch the chunk. Pure, for the host tests
#ifndef BT_STREAM_H
#define BT_STREAM_H

#include "bt_state.h"

#define BT_STREAM_IN		256u	// payload bytes waiting for the reader: a debug link request (75 bytes framed) three times
#define BT_STREAM_CHUNK		224u	// payload bytes a send: a header, these and CR LF fit one 255-byte transport frame
#define BT_STREAM_WAIT_MS	300u	// a send's OK or ERR within this, else the next goes anyway

typedef struct {
	uint8_t in[BT_STREAM_IN];
	volatile uint16_t in_head, in_tail;
	uint8_t out[BT_STREAM_CHUNK];	// the chunk: filled by the writer, then sent from here
	volatile uint16_t out_n;	// its bytes
	volatile bool out_busy;		// handed to the sender until the module answers: the writer waits
	bool out_closed;		// the chunk ends here (cut_a55a): the writer waits for the send
	bool cut_a55a;			// no chunk holds A5 5A (set once at start)
	bool sending;			// a send waits for its answer
	bool acked;			// the module answers the send under way (send_wait set by its header)
	uint8_t sent_mark;		// the parser's reply count at the last send
	uint8_t refused_gen;		// counts ERR answers (wraps): the writer drops the rest of a write
	uint32_t sent_ms;
	uint32_t n_in, n_out, chunks, refused, drops;
} bt_stream_t;

static inline void bt_stream_init(bt_stream_t *s)
{
	memset(s, 0, sizeof(*s));
}

// A payload byte from the parser (its data_byte)
static inline void bt_stream_put(bt_stream_t *s, uint8_t c)
{
	uint16_t next = (uint16_t)((s->in_head + 1u) % BT_STREAM_IN);
	if (next == s->in_tail) {
		s->drops++;
		return;
	}
	s->in[s->in_head] = c;
	s->in_head = next;
	s->n_in++;
}

static inline size_t bt_stream_read(bt_stream_t *s, uint8_t *buf, size_t max)
{
	size_t n = 0;
	uint16_t t = s->in_tail;
	while (n < max && t != s->in_head) {
		buf[n++] = s->in[t];
		t = (uint16_t)((t + 1u) % BT_STREAM_IN);
	}
	s->in_tail = t;
	return n;
}

static inline bool bt_stream_has_rx(const bt_stream_t *s)
{
	return s->in_tail != s->in_head;
}

// Bytes into the chunk; returns those taken: none while the chunk is out, fewer once it is full
static inline size_t bt_stream_write(bt_stream_t *s, const uint8_t *buf, size_t len)
{
	if (s->out_busy || s->out_closed) {
		return 0;
	}
	size_t n = BT_STREAM_CHUNK - s->out_n;
	n = n < len ? n : len;
	if (s->cut_a55a) {
		for (size_t i = 0; i < n; i++) {
			uint8_t prev = i > 0u ? buf[i - 1u] : s->out_n > 0u ? s->out[s->out_n - 1u] : 0u;
			if (prev == 0xA5u && buf[i] == 0x5Au) {
				n = i;
				s->out_closed = true;
				break;
			}
		}
	}
	memcpy(s->out + s->out_n, buf, n);
	s->out_n = (uint16_t)(s->out_n + n);
	return n;
}

// The send's answer, if one came or its wait is over: the chunk is free again
static inline void bt_stream_settle(bt_stream_t *s, const bt_t *b, uint32_t now)
{
	if (!s->sending) {
		return;
	}
	bool answered = s->acked && b->replies != s->sent_mark;
	if (s->acked && !answered && now - s->sent_ms < BT_STREAM_WAIT_MS) {
		return;
	}
	if (answered && b->reply == BT_R_ERR) {
		s->refused++;
		s->refused_gen++;
	}
	s->sending = false;
	s->out_n = 0;
	s->out_closed = false;
	s->out_busy = false;
}

// Whether a send is due: the payload is s->out, s->out_n bytes, framed by the command set. The chunk stays the
// sender's until bt_stream_sent
static inline bool bt_stream_next(bt_stream_t *s, const bt_t *b, uint32_t now)
{
	bt_stream_settle(s, b, now);
	if (s->sending || s->out_n == 0u) {
		return false;
	}
	s->out_busy = true;
	return true;
}

// The chunk can't go on this link: dropped, and the writer drops the rest of its write
static inline void bt_stream_refuse(bt_stream_t *s)
{
	s->refused++;
	s->refused_gen++;
	s->out_n = 0;
	s->out_closed = false;
	s->out_busy = false;
}

// The send bt_stream_next allowed went out (ok), or not (tried again at the next pass). Without an answer to wait
// for, the chunk is free at once
static inline void bt_stream_sent(bt_stream_t *s, bt_t *b, bool ok, uint32_t now)
{
	if (!ok) {
		b->send_wait = false;
		return;
	}
	s->n_out += s->out_n;
	s->chunks++;
	s->sending = true;
	s->acked = b->send_wait;
	s->sent_mark = b->replies;
	s->sent_ms = now;
	if (!s->acked) {
		bt_stream_settle(s, b, now);
	}
}

#endif
