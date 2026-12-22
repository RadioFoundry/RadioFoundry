// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors

#include "fec/rx_seen.h"

// The hash is h x 31 + octet: 31 is odd, so two messages that differ in one octet never hash the same. One that hashes
// to 0 matches an empty entry, as likely as any other collision
bool rx_seen(rx_seen_t *s, const uint8_t *d, uint8_t n)
{
	uint16_t h = 1;
	while (n--) {
		h = (uint16_t)(h * 31u + *d++);
	}
	// Every entry ahead of it moves back one, up to where it was or the end
	uint16_t next = h;
	for (uint8_t i = 0; i < RX_SEEN_N; i++) {
		uint16_t was = s->h[i];
		s->h[i] = next;
		if (was == h) {
			return true;
		}
		next = was;
	}
	return false;
}
