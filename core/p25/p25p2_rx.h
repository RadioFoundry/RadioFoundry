// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// P25 Phase 2 receive engine: one logical channel (slot 0 or 1) of an outbound voice channel, from the framer's
// bursts to a call, its voice frames, and why it is silent when it is (docs/spec/p25-phase2.md 7). No RTOS or board
// call: the host tests run it as it is.
//
// Use: an air_framer_t on p25p2_air_mode with &rx as its context and a P25P2_BURST_SYMS frame buffer, then
// p25p2_rx_open with the slot of the grant and the system's identity. The voice frames are the DMR vocoder's (the
// same 9-byte frames NXDN hands on), so the hosted vocoder path plays them.
#ifndef RFOUNDRY_P25P2_RX_H
#define RFOUNDRY_P25P2_RX_H

#include <stdbool.h>
#include <stdint.h>

#include "../config.h"
#include "../air/air_framer.h"
#include "p25p2.h"

// Why the slot gives no voice. The engine keeps one; the UI turns it into words, the follower acts on the ends
typedef enum {
	P25P2_WHY_NONE = 0,	// voice is being handed on
	P25P2_WHY_NO_SIGNAL,	// no bursts: no sync found yet, or the sync was lost
	P25P2_WHY_WEAK,		// bursts come but too garbled to decode (failures over P25P2_WINDOW bursts)
	P25P2_WHY_NO_SEED,	// scrambled bursts, and the system's identity (the scrambler's seed) is not known yet
	P25P2_WHY_ENCRYPTED,	// the call is encrypted (algorithm ID, or the service options say so)
	P25P2_WHY_END_PTT,	// MAC_END_PTT: the call is over and the channel released
	P25P2_WHY_IDLE,		// MAC_IDLE: no call on the slot
	P25P2_WHY_HANGTIME,	// MAC_HANGTIME: the talker let go; the call holds the channel for a reply
	P25P2_WHY_COUNT
} p25p2_why_t;

#define P25P2_WINDOW		12	// bursts of the slot judged together for P25P2_WHY_WEAK: two superframes
#define P25P2_WINDOW_BAD	6	// failed bursts in a window that make it weak

typedef struct {
	bool have_src, have_dst, have_svc, have_alg;
	bool group;		// dst is a talk group, else a unit
	uint8_t svc;		// service options
	uint8_t algid;
	uint16_t kid;
	uint32_t src, dst;
} p25p2_call_t;

// Encrypted, by what is known of it so far
bool p25p2_call_encrypted(const p25p2_call_t *c);

typedef struct {
	void (*start)(const p25p2_call_t *c, void *ctx);	// a MAC_PTT or the first voice
	void (*update)(const p25p2_call_t *c, void *ctx);	// a field came in or changed
	// A voice frame of a clear call, in the DMR vocoder's layout. errs: bits its Golay codes corrected, 7 when C0
	// failed (ambeFec.h)
	void (*voice)(const uint8_t frame[P25P2_VOICE_BYTES], uint8_t errs, void *ctx);
	// The call is over: P25P2_WHY_END_PTT, _IDLE, _HANGTIME or _NO_SIGNAL, or _NONE when another talker's MAC_PTT
	// replaced it on a channel still held
	void (*end)(p25p2_why_t why, void *ctx);
	void (*why)(p25p2_why_t why, void *ctx);		// the reason changed (NULL: none)
	// Every MAC message of a CRC-checked PDU (grant updates, paging...), NULL for none
	void (*msg)(const uint8_t *m, uint8_t len, void *ctx);
} p25p2_sink_t;

typedef struct {
	uint16_t bursts;	// of the slot, with a known place in the superframe
	uint16_t isch, isch_bad, slips;	// I-ISCHs read, ISCHs neither I nor S, places corrected by an I-ISCH
	uint16_t duid_bad;
	uint16_t pdus, rs_fail, crc_fail;
	uint16_t voice, voice_bad, voice_bits;	// frames; of them C0 failed; bits corrected
	uint16_t ess, ess_fail;
	uint16_t seeds;		// network status broadcasts heard on the channel
	uint16_t lost;
	uint16_t calls;
	uint16_t why[P25P2_WHY_COUNT];	// times each reason was entered
} p25p2_stats_t;

// The system's identity, the scrambler's seed
typedef struct {
	uint32_t wacn;
	uint16_t sysid;
	uint16_t nac;		// the color code
} p25p2_sys_t;

typedef struct {
	const p25p2_sink_t *sink;
	void *ctx;
	bool open;
	uint8_t slot;		// the logical channel followed
	bool have_seed;
	uint64_t seed;
	int8_t pos;		// the next burst's place in the superframe, -1 unknown
	bool have_prev;		// prev holds the last burst (the first half of the ISCH ahead of this one)
	bool prev_pending;	// ... not decoded yet: its place was unknown
	uint8_t prev[P25P2_BURST_BYTES];
	uint8_t ess_n;		// 4V bursts since the last 2V
	uint8_t ess[P25P2_ESS_HEX + P25P2_ESS_PAR];
	bool active;		// in a call
	p25p2_call_t call;
	p25p2_why_t why;
	uint8_t win_n, win_bad;
	p25p2_stats_t stats;
} p25p2_rx_t;

// The mode's table for the framer
extern const air_mode_t p25p2_air_mode;

void p25p2_rx_init(p25p2_rx_t *rx, const p25p2_sink_t *sink, void *ctx);
// Follow logical channel `slot` (0 or 1). sys: the system's identity from the control channel; NULL when not known,
// then the channel's own network status broadcast gives it. Reset the framer too (air_framer_rx_reset)
void p25p2_rx_open(p25p2_rx_t *rx, uint8_t slot, const p25p2_sys_t *sys);
// Stop: no more hooks, a call in hand ends silently (the caller is leaving the channel)
void p25p2_rx_close(p25p2_rx_t *rx);
static inline p25p2_why_t p25p2_rx_why(const p25p2_rx_t *rx) { return rx->why; }

#endif
