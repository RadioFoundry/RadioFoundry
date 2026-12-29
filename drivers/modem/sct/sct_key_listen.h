// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// SCT3258 DMR transmit on a board whose RF chip stays keyed for the whole call: when the board keys and when it
// receives, for hal_radio_t.dmr_wake_listen. Keyed, the receiver is deaf, so the answer to a repeater wake-up is heard
// only if the board goes back to receive after the burst. Pure, so the host tests check it; the board does the
// switching.
#ifndef SCT_KEY_LISTEN_H
#define SCT_KEY_LISTEN_H

#include <stdbool.h>

typedef struct {
	bool first;	// told to listen before tx(): the next DMR tx() only arms
	bool armed;	// a key-up receives (that tx(), or after a wake-up burst): the next burst keys
} key_listen_t;

typedef enum {
	KEY_LISTEN_NONE,	// leave the RF chip as it is
	KEY_LISTEN_RECEIVE,	// unkey, on the last rx() settings, then key_listen_arm
	KEY_LISTEN_KEY,		// key again as the last tx() asked
} key_listen_act_t;

// Every tx(), refused or not: true if a DMR one only arms (key_listen_arm once it is accepted)
static inline bool key_listen_tx(key_listen_t *k)
{
	bool first = k->first;

	k->first = false;
	k->armed = false;
	return first;
}

// The key-up goes on with the receiver on
static inline void key_listen_arm(key_listen_t *k)
{
	k->armed = true;
}

// tx_off(): nothing is pending any more
static inline void key_listen_end(key_listen_t *k)
{
	k->first = false;
	k->armed = false;
}

// dmr_wake_listen(listen), with the RF chip keyed or not
static inline key_listen_act_t key_listen_set(key_listen_t *k, bool keyed, bool listen)
{
	if (listen) {
		if (keyed) {
			return KEY_LISTEN_RECEIVE;
		}
		if (!k->armed) {
			k->first = true;	// before tx()
		}
		return KEY_LISTEN_NONE;
	}
	bool key = k->armed && !keyed;

	key_listen_end(k);	// not armed: the key-up was refused, before tx() or by it, and nothing may key
	return key ? KEY_LISTEN_KEY : KEY_LISTEN_NONE;
}

#endif
