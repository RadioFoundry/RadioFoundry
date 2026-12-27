// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors

// A channel's Accept invalid CRC (channel_t.accept_bad_crc): a message whose CRC fails is taken only when the same
// bytes failed recently, here the last RX_SEEN_N such messages. Some systems send every control message and LC with a
// check the standard rejects, and repeat them constantly; a burst damaged on the air rarely comes out the same twice.
// Each engine keeps its own table; the code is one copy (rx_seen.c, built with DMR or the air interface)

#ifndef FEC_RX_SEEN_H
#define FEC_RX_SEEN_H

#include <stdbool.h>
#include <stdint.h>

// A control channel's whole rotation has to fit (Alohas, its broadcasts, one message per adjacent site), or each message
// is pushed out before its next copy and never taken
#define RX_SEEN_N	12u

typedef struct {
	uint16_t h[RX_SEEN_N];	// hashes, not the bytes: 2 octets each. The one heard last comes first
} rx_seen_t;

// True when the n octets at d failed recently. They are kept either way, in place of the ones not heard for longest
bool rx_seen(rx_seen_t *s, const uint8_t *d, uint8_t n);

#endif
