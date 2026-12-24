// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// D-STAR DV on a channel (docs/spec/dstar.md 5): the DV framing (dstar_frame.h) on an air interface session
// (core/air/air_session.h) through the shared voice engine (air_voice.h), as NXDN and YSF run. The radio core begins it
// on a D-STAR channel and ends it on leaving; in between it receives transmissions, hands their voice frames to a
// sink, and transmits when the radio core says so. The provider's symbols are the DV bit stream: a 1 is the positive
// level (dibit 01), a 0 the negative one (dibit 11). The framer cuts no frames for it: the resync pattern comes once
// in 21 frames, so the engine takes the received chunks whole (air_mode_t.rx_stream) and the deframer finds the
// header, the frames and the end itself. No RTOS call: the radio core's task and the provider's task use it as
// air_session.h describes.
#ifndef RFOUNDRY_DSTAR_ENGINE_H
#define RFOUNDRY_DSTAR_ENGINE_H

#include "dstar_frame.h"
#include "../air/air_voice.h"

#define DSTAR_BAUD		4800u
#define DSTAR_DEV_HZ		1200u	// the deviation of a long run of one value (modulation index 0.5)
// Bits of 1010 ahead of the frame sync. The standard asks for 64; a gateway's modem needs the carrier settled and its
// own bit clock locked before the header, and misses a header that comes sooner (commercial radios send the frame sync
// about 140 ms after key-up). 133 ms
#define DSTAR_TX_PREAMBLE	640u
// The profile's frame sync pattern: the frame sync behind 9 bits of preamble
#define DSTAR_AIR_SYNC_FRAME_BITS	24u
// air_sync_t.id of the patterns: the two as sent, and as a station received inverted sends them
enum { DSTAR_AIR_SYNC_RESYNC = 0, DSTAR_AIR_SYNC_FRAME = 1, DSTAR_AIR_SYNC_RESYNC_INV = 2, DSTAR_AIR_SYNC_FRAME_INV = 3 };

extern const air_mode_t dstar_air_mode;

// The transmission heard: its header (from the coded header, or rebuilt from the slow data after a late entry) and
// its slow data message
typedef struct {
	dstar_header_t h;
	bool has_header;		// false: entered late, the header not in yet (h is blank)
	bool from_slow;			// the header came from the slow data
	bool has_msg;
	char msg[DSTAR_MSG_LEN];
} dstar_call_t;

typedef struct {
	// Receive, from the provider's task. start: a transmission we play began (its header and message may still come:
	// update). voice: a 72-bit voice frame, air order (dstar_voice.h)
	void (*rx_start)(const dstar_call_t *c, void *ctx);
	void (*rx_update)(const dstar_call_t *c, void *ctx);
	void (*rx_voice)(const uint8_t v[DSTAR_VOICE_BYTES], void *ctx);
	void (*rx_end)(void *ctx);
	// Transmit, from the provider's task: the next voice frame, false when none is ready. NULL: every frame is silence
	bool (*tx_voice)(uint8_t v[DSTAR_VOICE_BYTES], void *ctx);
} dstar_engine_hooks_t;

typedef struct {
	dstar_header_t tx;		// what we send: flags, RPT2, RPT1, UR, MY and its suffix
	char msg[DSTAR_MSG_LEN];	// the slow data message
	bool has_msg;
	bool tx_inhibit;		// no callsign: PTT refused
} dstar_engine_cfg_t;

// The transmit side behind air_voice's tx_fill: the framing's bit stream (dstar_tx_t) a frame's worth of symbols at a
// time, with the voice frame it will ask for next held ready
typedef struct {
	dstar_tx_t t;
	uint8_t syms[DSTAR_FRAME_BITS / 4u];	// dibits, packed (air_syms.h)
	uint8_t n, sent;			// symbols in syms, and of them gone to the session
	uint8_t next[DSTAR_VOICE_BYTES];	// the voice frame the framing asks for next
	bool has_next;
	bool ending;				// the operator let go: no more voice after what is held
} dstar_engine_tx_t;

typedef struct {
	bool rx_active;		// a transmission is being received
	bool rx_played;
	dstar_call_t rx;	// its fields; kept after it ends (the last one heard)
	uint8_t tx;		// air_tx_state_t
	uint32_t rx_calls, tx_calls;
	uint32_t tx_filler;	// silence frames sent because the encoder had none ready
} dstar_engine_view_t;

typedef struct {
	air_voice_t av;			// the session, the call in hand, the view, transmit (air_voice.h)
	dstar_rx_t rx;
	dstar_engine_tx_t tx;
	dstar_engine_cfg_t cfg;
	dstar_engine_hooks_t hooks;
	void *ctx;
	dstar_call_t call;		// the transmission in hand (provider's task)
	dstar_call_t heard;		// ... as published with av's view
	bool in_call;
	uint32_t gaps;			// transmissions ended by a hole in the symbols
	uint32_t own_end_us;		// the provider's clock when a transmission of ours ended (while own_recent)
	bool own_recent;
	bool rx_coasting;	// the chunk before had no sync's timing (AIR_CHUNK_FREE_RUN)
} dstar_engine_t;

// What the board's provider gives D-STAR: AIR_FIT_xxx, 0 = this board can't
uint32_t dstar_engine_fit(const hal_air_t *air);
// Start on the tuned channel (the board in its digital mode, its DMR stack stopped). False: no provider, no fit
bool dstar_engine_begin(dstar_engine_t *e, const hal_air_t *air, const dstar_engine_cfg_t *cfg,
			const dstar_engine_hooks_t *hooks, void *ctx);
void dstar_engine_end(dstar_engine_t *e);
void dstar_engine_retuned(dstar_engine_t *e);
// Change what is sent while running. Not while transmitting
void dstar_engine_set(dstar_engine_t *e, const dstar_engine_cfg_t *cfg);

// Transmit (the radio core's task), as nxdn_engine.h: prepare, hal_radio_t.tx(), go; stop when the operator lets
// go; AIR_TX_DONE = switch the transmitter off, then clear
bool dstar_engine_tx_prepare(dstar_engine_t *e);
bool dstar_engine_tx_go(dstar_engine_t *e);
void dstar_engine_tx_stop(dstar_engine_t *e);
void dstar_engine_tx_abort(dstar_engine_t *e);
air_tx_state_t dstar_engine_tx_state(const dstar_engine_t *e);
bool dstar_engine_tx_failed(const dstar_engine_t *e);	// at AIR_TX_DONE: the provider's path ended it early
void dstar_engine_tx_clear(dstar_engine_t *e);

// A copy of the state for the radio core's task
void dstar_engine_view(const dstar_engine_t *e, dstar_engine_view_t *out);

#endif
