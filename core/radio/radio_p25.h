// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// P25 conventional on a channel, the radio core's side (docs/spec/p25.md 7): the engine (core/p25/p25_engine.h) and
// the voice path (core/imbe/imbeVoice.h) on the memory they run in, the channel's P25 parameters, and a compact view
// for the radio view. radio_sm.c decides when P25 runs and keys the transmitter; nothing here keys it.
//
// The parameters come from radio_p25_params alone: a stored P25 channel's own (core/p25/p25_codeplug.h), else the RAM
// settings the debug link changes (radio_req_p25_settings), which the VFO and a mode changed for now run on.
#ifndef RADIO_P25_H
#define RADIO_P25_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "config.h"
#include "codeplug/codeplug.h"
#include "hal_audio.h"

// The P25 settings (RAM only, reset at start-up). On a stored P25 channel only unit_id counts (a session override)
#define RADIO_P25_TA_AUTO	0	// talkaround: on a simplex channel (TX = RX), else off (a repeater)
#define RADIO_P25_TA_ON		1
#define RADIO_P25_TA_OFF	2
typedef struct {
	uint16_t rx_nac;	// P25_NAC_ANY (0xF7E): every NAC
	uint16_t tx_nac;
	uint16_t rx_tgid;	// 0: every call of the NAC (the normal squelch); else only this talk group and calls to us
	uint8_t talkaround;	// RADIO_P25_TA_*
	bool unit_call;		// PTT calls a unit (tx_dst), else the talk group tx_dst
	uint32_t tx_dst;	// talk group (16 bits) or unit (24 bits) PTT calls
	uint32_t unit_id;	// ours (24 bits); 0: the radio's DMR ID
} radio_p25_settings_t;

// view flags
#define RADIO_P25_ON		0x01u	// the engine runs on this channel
#define RADIO_P25_RX		0x02u	// a call is being received
#define RADIO_P25_PLAYED	0x04u	// ... and passes the squelch (its voice plays)
#define RADIO_P25_ENC		0x08u	// ... and is encrypted (not played)
#define RADIO_P25_UNIT		0x10u	// ... is a unit to unit call (dst is a unit, else a talk group)
#define RADIO_P25_LATE		0x20u	// ... was entered without its header
#define RADIO_P25_TALK_UNIT	0x40u	// PTT calls unit talk, else talk group talk (the settings' unit_call)
#define RADIO_P25_TRUNK_TX	0x80u	// a trunked channel whose transmit side is on (registration, PTT)

// On a trunked channel (CONFIG_P25_TRUNK, docs/spec/p25-trunking.md 7): what the follower does
#define RADIO_P25_TRUNK_OFF	0	// not a trunked channel, or not running
#define RADIO_P25_TRUNK_HUNT	1	// looking for the system's control channel
#define RADIO_P25_TRUNK_CONTROL	2	// on the control channel, waiting for a call it follows
#define RADIO_P25_TRUNK_VOICE	3	// on a voice channel, following a call (or talking on the one granted to us)

// Why PTT on a trunked channel, P25 or DMR Tier III, did not get a voice channel (TXDENY_TRUNK; the reason is in
// radio_p25_view_t.twhy or radio_t3_brief_t.why)
enum {
	RADIO_TRUNK_WHY_NONE,
	RADIO_TRUNK_WHY_OFF,		// the transmit side is off (listen only, receive only, no unit ID or talk group)
	RADIO_TRUNK_WHY_NO_CC,		// no control channel held
	RADIO_TRUNK_WHY_NOT_REG,	// not registered (yet, or denied); P25: and affiliated
	RADIO_TRUNK_WHY_DENIED,		// the system denied the request
	RADIO_TRUNK_WHY_NO_ANSWER,	// no grant came
	RADIO_TRUNK_WHY_NO_CHAN,	// granted on a channel this radio can't transmit on
	RADIO_TRUNK_WHY_OTHER_SYS,	// no control channel held; another system's heard (Tier III: model, network or CC)
	RADIO_TRUNK_WHY_REG_REFUSED,	// the system refused the radio's registration (Tier III Reg_Refused: ID not known)
	RADIO_TRUNK_WHY_UNMAPPED,	// granted on a channel the codeplug doesn't list (Tier III: radio_t3_brief_t.unmapped)
	RADIO_TRUNK_WHY_OTHER_KIND,	// no control channel held; a trunking system of another kind heard (Tier III: its FID)
	RADIO_TRUNK_WHY_BLOCKED,	// P25: the system's WACN or system ID is blocked, never transmitted on
	// Tier III: why a call to a radio or a telephone number was refused
	RADIO_TRUNK_WHY_CALLED_BUSY,	// the called party is busy
	RADIO_TRUNK_WHY_AWAY,		// the called party can't be reached (away, not registered)
	RADIO_TRUNK_WHY_SYS_BUSY,	// no channel or line free (a telephone gateway's failure too)
	RADIO_TRUNK_WHY_CALL_REFUSED,	// the called party or the system refused this call
	RADIO_TRUNK_WHY_UNANSWERED,	// it rang and nobody answered
	// After the Tier III reasons, outside their range (core/ui/ui_screens.c tests it)
	RADIO_TRUNK_WHY_INHIBITED,	// P25: the system inhibited this radio (TIA-102.AABD-B 13.3)
};

// Phase 2 (TDMA) voice channels on a trunked channel (radio_p25_view_t.p2, docs/spec/p25-phase2.md 7.2). On the
// control channel, a wanted call skipped lately and why (SKIPPED); on a Phase 2 voice channel, following its slot and
// what keeps it silent, if anything (FOLLOW)
enum {
	RADIO_P25_P2_NONE,
	RADIO_P25_P2_NOT_BUILT,		// skipped: the build has no Phase 2 receiver (CONFIG_P25_PHASE2)
	RADIO_P25_P2_MODEL,		// skipped: this radio model can't receive Phase 2
	RADIO_P25_P2_NO_CODEC,		// skipped: nothing plays its voice (no DMR codec)
	RADIO_P25_P2_FOLLOWING,		// on the slot
	RADIO_P25_P2_ENCRYPTED,		// ... an encrypted call (not played)
	RADIO_P25_P2_WEAK,		// ... too garbled to decode
	RADIO_P25_P2_NO_SEED,		// ... scrambled, the system's identity not known yet
};
#define RADIO_P25_P2_SKIPPED(r)	((r) >= RADIO_P25_P2_NOT_BUILT && (r) <= RADIO_P25_P2_NO_CODEC)
#define RADIO_P25_P2_FOLLOW(r)	((r) >= RADIO_P25_P2_FOLLOWING)

// The radio view's part (radio_view_t.p25): the call heard now, or the last one
typedef struct {
	uint8_t flags;		// RADIO_P25_*
	uint8_t tx;		// air_tx_state_t of the engine
	uint16_t nac;
	uint16_t rx_nac;	// the NAC received (the settings' rx_nac; 0xF7E: any)
	uint8_t trunk;		// RADIO_P25_TRUNK_*
	uint8_t treg, treq;	// a trunked channel's registration and voice request (P25_REG_*, P25_REQ_* of p25_follow.h)
	uint8_t twhy;		// RADIO_TRUNK_WHY_* of the last PTT refused or request failed
	uint8_t p2;		// RADIO_P25_P2_*: a Phase 2 (TDMA) call skipped lately on the control channel, or followed
	uint8_t tsys_ok;	// a trunked channel's system identity heard and not blocked (p25_follow_view_t.sys_ok)
	uint32_t src;		// the caller's unit ID, 0 not known yet
	uint32_t dst;		// the talk group or the unit called
	uint32_t talk;		// what PTT calls (the settings' tx_dst): a talk group, or a unit with RADIO_P25_TALK_UNIT
} radio_p25_view_t;

// Counters for the debug link (any task reads them; the radio task writes them while P25 runs)
typedef struct {
	uint32_t rx_calls, tx_calls, tx_filler;
	uint32_t units, voice, voice_bad, voice_bits, lc_fail, es_fail;	// the call layer's (p25_call_stats_t)
	uint32_t rx_chunks, tx_underruns, tx_syms;			// the session's
	uint32_t tx_failed;						// ... transmissions the path ended early
	uint32_t begins, begin_fails;	// engine starts, and the ones the provider refused (no provider, no fit)
	uint32_t mem_lent;		// starts that ran in memory lent by the vocoder
	// A trunked channel's: retunes the follower asked, checks that found a frequency the radio can't receive
	// (more than one per retune, call or neighbor site; approximate, both tasks count it), units and
	// calls the follower missed because the radio task was inside it
	uint32_t trunk_retunes, trunk_untuned, trunk_skips;
	// Inbound bursts the follower asked: sent, and refused by the radio's transmit checks
	uint32_t trunk_bursts, trunk_burst_refused;
} radio_p25_stats_t;

#if CONFIG_P25
#include "p25/p25_engine.h"
#include "radio/radio_air.h"
#if CONFIG_P25_TRUNK
#include "p25/p25_follow.h"

// The follower's view as the radio task last copied it (any task reads it)
typedef struct {
	uint8_t seq;		// odd while it is written
	bool on;		// a trunked channel runs
	bool tx;		// ... with the transmit side on
	uint8_t cc_list;	// the control channel list v.cc is in: its first entry's number, 0 the first list
	uint32_t retunes, untuned, skips, bursts, burst_refused;	// radio_p25_stats_t's trunk_*
	p25_follow_view_t v;
} radio_p25_trunk_view_t;
void radio_p25_trunk_view(radio_p25_trunk_view_t *out);
// Phase 2: RADIO_P25_P2_NONE when this build and board follow Phase 2 voice channels, else why not (_NOT_BUILT,
// _MODEL, _NO_CODEC); the receiver's counters so far, NULL without one (any task; a read may mix two moments)
uint8_t radio_p25_p2_able(void);
// ... that, else on a Phase 2 voice channel what keeps it silent (_FOLLOWING: nothing), else _NONE
uint8_t radio_p25_p2_why(void);
#if CONFIG_P25_PHASE2
#include "p25/p25p2_rx.h"
const p25p2_stats_t *radio_p25_p2_stats(void);
#endif

// The radio's inhibit (radio task; docs/spec/p25-trunking.md 5.1): the radio core gives the kept state at start and
// when it clears it; a trunked channel's follower begins with it, and is told of a change. radio_p25_inhibited is that
// state, or the follower's once the system's command changed it
void radio_p25_set_inhibited(bool on);
bool radio_p25_inhibited(void);

// Transmitting on a trunked channel (radio task; docs/spec/p25-trunking.md 7). The follower's transmit side is on
bool radio_p25_trunk_tx(void);
// PTT pressed or released: pressed, RADIO_TRUNK_WHY_NONE when a voice request goes out, else why not
uint8_t radio_p25_trunk_ptt(bool down);
// After PTT: RADIO_P25T_WAIT while the request waits, GO when the grant is in and the receiver on the voice channel
// (*hz: where to transmit), FAIL when it won't come (the view's twhy says why)
enum { RADIO_P25T_WAIT, RADIO_P25T_GO, RADIO_P25T_FAIL };
uint8_t radio_p25_trunk_talk(uint32_t *hz);
// Our transmission on the granted channel is over (or never started): back to the control channel
void radio_p25_trunk_talk_end(void);
// An inbound burst the follower asked: its frequency, 0 none. start: the engine primes it (then key, go, as for a
// call); drop: the radio's transmit checks refused it
uint32_t radio_p25_trunk_burst_hz(void);
bool radio_p25_trunk_burst_start(void);
void radio_p25_trunk_burst_drop(void);
#endif

void radio_p25_init(const hal_audio_t *audio);	// the PCM stream the voice plays on
// The voice plays on the modem's PCM stream (a board with no PCM path of its own): the radio core opens the speaker
// path for a call, as for NXDN on a modem that plays the voice
bool radio_p25_modem_pcm(void);
// The board's speaker path carries the call (view.p2: on a Phase 2 voice channel, a modem that plays the voice
// itself, as for NXDN; else radio_p25_modem_pcm)
bool radio_p25_speaker_path(uint8_t p2);
// The board's air interface can receive P25 (any task): what the UI offers P25 on
bool radio_p25_fits(void);
// A channel read from the codeplug, as the radio runs it: a live P25 conventional channel (kind 2), and with
// CONFIG_P25_TRUNK a trunked one (kind 3), becomes RADIO_MODE_P25 where the board runs P25 and its frequency allows a
// digital mode. False: left as read (parked)
bool radio_p25_take(channel_t *ch);
void radio_p25_settings(radio_p25_settings_t *out);	// any task
void radio_p25_set_settings(const radio_p25_settings_t *s);	// radio task (RREQ_P25_SET)
// The engine's configuration for channel ch, stored at number (0: the VFO, or none): the one place P25 parameters come
// from. A live P25 channel's tag and record give them, else the settings. own_id: the radio's DMR ID, the last resort
// for our unit ID (after the settings' and the channel's, then the radio-wide P25 one)
void radio_p25_params(const channel_t *ch, uint16_t number, uint32_t own_id, p25_engine_cfg_t *cfg);
// The parameters in force, as settings (talkaround on or off): false when the engine isn't running. Any task: a read
// that crosses a change of channel may mix the two (diagnostics only)
bool radio_p25_in_force(radio_p25_settings_t *out);

// Radio task. begin: the board tuned in its digital mode, its DMR stack stopped. False: no memory, no provider or
// no fit (P25 then receives nothing and refuses PTT)
bool radio_p25_begin(const channel_t *ch, uint16_t number, uint32_t own_id);
void radio_p25_end(void);
bool radio_p25_running(void);
// The engine runs a trunked channel (P25T, CONFIG_P25_TRUNK): the follower tunes
bool radio_p25_trunked(void);
void radio_p25_retuned(void);
// The settings or the channel's parameters changed: the engine takes them (not while transmitting)
void radio_p25_apply(const channel_t *ch, uint16_t number, uint32_t own_id);
// Every tick: the voice stream, the view and the counters. True when the view changed
bool radio_p25_poll(radio_p25_view_t *v);

// Transmit, as p25_engine.h
#if CONFIG_BENCH_DIAG
// The UI's focused test pattern, sampled at PTT. Zero on every other screen.
void radio_p25_set_pattern(uint8_t id);
uint8_t radio_p25_pattern(void);
#endif
bool radio_p25_tx_prepare(void);
bool radio_p25_tx_go(void);
void radio_p25_tx_stop(void);
void radio_p25_tx_abort(void);
uint8_t radio_p25_tx_state(void);	// air_tx_state_t
void radio_p25_tx_clear(void);

void radio_p25_stats(radio_p25_stats_t *out);
void radio_p25_reset_stats(void);

// The transmit side above as radio_sm.c drives every air-framed mode
extern const radio_air_ops_t radio_p25_air;
#ifndef HAL_VOCODER_LEND_BYTES
// The memory P25 runs in while it doesn't (another air mode runs in it, one at a time): NULL while P25 runs
void *radio_p25_idle_mem(size_t *len);
#endif
#endif

#endif
