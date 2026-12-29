// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// dPMR peer to peer voice on a channel (docs/spec/dpmr.md 7): the call layer (dpmr.h) on an air interface session
// (core/air/air_session.h). The radio core begins it on a dPMR channel and ends it on leaving; in between it
// receives calls, hands their voice frames to a sink, and transmits when the radio core says so. No RTOS call: the
// radio core's task and the provider's task use it as air_session.h describes, voice frames cross to and from the
// audio side through the caller's hooks.
#ifndef RFOUNDRY_DPMR_ENGINE_H
#define RFOUNDRY_DPMR_ENGINE_H

#include "config.h"
#include "dpmr.h"
#include "../air/air_voice.h"

typedef struct {
	// Receive, from the provider's task. start: a call we take began (its addresses may still come: update). voice:
	// a 72-bit voice frame as on air; its FEC is the voice path's
	void (*rx_start)(const dpmr_call_t *c, void *ctx);
	void (*rx_update)(const dpmr_call_t *c, void *ctx);
	void (*rx_voice)(const uint8_t v[DPMR_VOICE_BYTES], void *ctx);
	void (*rx_end)(void *ctx);
	// Transmit, from the provider's task: the next 72-bit voice frame with its FEC, false when none is ready. NULL:
	// every frame is `silence`
	bool (*tx_voice)(uint8_t v[DPMR_VOICE_BYTES], void *ctx);
} dpmr_engine_hooks_t;

typedef struct {
	uint8_t cc;		// the channel code number, 0..63: what we send, and the only one we take
	bool csf;		// configured addressing (24-bit addresses), else initial (a Common ID)
	bool open;		// every call of the channel code plays; else by address (dpmr-codeplug.md 2.2)
	uint32_t own;		// our address: the source of what we send
	uint32_t called;	// the address PTT calls, and the one whose calls play
	bool tx_inhibit;
	const uint8_t *silence;	// a voice frame of silence (DPMR_VOICE_BYTES), from the vocoder
} dpmr_engine_cfg_t;

typedef struct {
	bool rx_active;		// a call is being received (whether or not it is played)
	bool rx_played;
	dpmr_call_t rx;		// its fields; kept after it ends (the last call heard)
	uint8_t tx;		// air_tx_state_t
	uint32_t rx_calls, tx_calls;
	uint32_t tx_filler;	// silence frames sent because the encoder had none ready
} dpmr_engine_view_t;

typedef struct {
	air_voice_t av;			// the session, the call in hand, the view, transmit (air_voice.h)
	dpmr_call_rx_t rx;
	dpmr_call_tx_t tx;
	dpmr_engine_cfg_t cfg;
	dpmr_engine_hooks_t hooks;
	void *ctx;
	dpmr_call_t heard;		// the call heard as published with av's view
	uint8_t frame[DPMR_FRAME_SYMS / 4];	// the framer's frame buffer
} dpmr_engine_t;

// What the board's provider gives dPMR: AIR_FIT_xxx, 0 = this board can't
uint32_t dpmr_engine_fit(const hal_air_t *air);
// Start on the tuned channel (the board in its digital mode, its DMR stack stopped). False: no provider, no fit
bool dpmr_engine_begin(dpmr_engine_t *e, const hal_air_t *air, const dpmr_engine_cfg_t *cfg,
		       const dpmr_engine_hooks_t *hooks, void *ctx);
void dpmr_engine_end(dpmr_engine_t *e);
// The receiver is on a new frequency: what it held is dropped
void dpmr_engine_retuned(dpmr_engine_t *e);
// Change what is received and sent while running. Not while transmitting
void dpmr_engine_set(dpmr_engine_t *e, const dpmr_engine_cfg_t *cfg);
// Whether a call to `called` plays under cfg (the squelch by address)
bool dpmr_engine_wanted(const dpmr_engine_cfg_t *cfg, uint32_t called);

// Transmit (the radio core's task). prepare: the header is queued; then hal_radio_t.tx(), then go. stop: the operator
// let go: the superframe on air is finished and an end frame sent. state: AIR_TX_DONE = switch the transmitter off
// (hal_radio_t.tx_off), then clear
bool dpmr_engine_tx_prepare(dpmr_engine_t *e);
bool dpmr_engine_tx_go(dpmr_engine_t *e);
void dpmr_engine_tx_stop(dpmr_engine_t *e);
void dpmr_engine_tx_abort(dpmr_engine_t *e);
air_tx_state_t dpmr_engine_tx_state(const dpmr_engine_t *e);
void dpmr_engine_tx_clear(dpmr_engine_t *e);
bool dpmr_engine_tx_failed(const dpmr_engine_t *e);	// air_session_tx_failed

// A copy of the state for the radio core's task
void dpmr_engine_view(const dpmr_engine_t *e, dpmr_engine_view_t *out);

#endif
