// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Crossband repeat: what is heard on one of two channels goes out on the other. This is the decision alone, when to key,
// on which channel and when to stop: no radio calls, no clock of its own, so the host tests run it.
//
// It is for a radio with two receivers and one transmitter. In idle both channels are listened to. While one is relayed
// the other is the transmit channel, so nothing is heard there: a call goes one way until its source ends.
//
// Two things could make a relay key for ever, and both are held off here:
// - The far end answers our own transmission: a repeater on the transmit channel keeps its carrier up after we stop
//   (its hang time), which would be relayed back, and so on. After a relay its transmit channel isn't taken until
//   guard_ms have passed.
// - A carrier that never ends (a stuck microphone, noise on an open squelch): at tot_ms the relay stops, and that
//   channel isn't taken again until it has been quiet for clear_ms.
#ifndef RADIO_XBAND_H
#define RADIO_XBAND_H

#include <stdbool.h>
#include <stdint.h>

// One channel's times: an FM and a DMR channel don't need the same
typedef struct {
	uint16_t attack_ms;	// a signal this long before the relay keys: no key-up on a noise burst
	uint16_t hang_ms;	// keyed on after the source ends, so a flutter doesn't drop the transmitter
	// A signal at the squelch's edge comes and goes, and would key the transmitter each time. It is taken after a longer
	// time, and held over longer dips once it is relayed. 0: as attack_ms and hang_ms
	uint16_t attack_weak_ms;
	uint16_t hang_weak_ms;
	uint16_t guard_ms;	// after a relay sent on it: the channel isn't taken (the far repeater's hang time)
	uint16_t clear_ms;	// quiet this long ends its lock-out
} xband_ch_cfg_t;

typedef struct {
	xband_ch_cfg_t ch[2];
	uint16_t settle_ms;	// after a key-up or an unkey: the receivers retune, their readings don't count
	uint32_t tot_ms;	// the longest relay, 0 would be none: xband_start() refuses it
} xband_cfg_t;

typedef enum {
	XBAND_OFF,
	XBAND_IDLE,	// listening to both
	XBAND_RELAY,	// keyed, the source heard
	XBAND_HANG,	// keyed, the source gone
} xband_state_t;

typedef enum {
	XBAND_NONE,	// go on as before
	XBAND_KEY,	// receive on src, transmit on the other channel
	XBAND_UNKEY,	// stop transmitting, listen to both
} xband_act_t;

typedef enum {
	XBAND_END_NONE,
	XBAND_END_SOURCE,	// the source ended
	XBAND_END_TIMEOUT,	// tot_ms
	XBAND_END_REFUSED,	// the radio wouldn't key (xband_refused)
	XBAND_END_STOPPED,	// xband_stop: switched off, or the operator's PTT
} xband_end_t;

typedef struct {
	xband_cfg_t cfg;
	xband_state_t state;
	uint8_t src;			// the channel relayed, 0 or 1
	xband_end_t last_end;
	uint32_t key_ms, lost_ms, settle_from;
	uint32_t strong_ms;	// relaying: when the source was last strong
	bool settling;
	struct {
		uint32_t since;		// heard (or, locked, quiet) since
		uint32_t guard_from;
		bool heard;		// `since` runs
		bool guarded;
		bool locked;
	} ch[2];
} xband_t;

// Listening from now on. False, and nothing on: a set-up with no time-out
bool xband_start(xband_t *x, const xband_cfg_t *cfg, uint32_t now);
// Every poll. heard: a signal the channel's own squelch and tone let through; strong: and well over that squelch. While
// keyed only src's are read
xband_act_t xband_step(xband_t *x, const bool heard[2], const bool strong[2], uint32_t now);
// The radio sent something else on channel dst (its ID) and stopped now: dst isn't taken for guard_ms, as after a relay
void xband_sent(xband_t *x, uint8_t dst, uint32_t now);
// The answer to XBAND_KEY when the radio did not key: that channel is locked out until it is quiet
void xband_refused(xband_t *x, uint32_t now);
// Off. XBAND_UNKEY when it was keyed
xband_act_t xband_stop(xband_t *x);

static inline bool xband_keyed(const xband_t *x)
{
	return x->state == XBAND_RELAY || x->state == XBAND_HANG;
}

#endif
