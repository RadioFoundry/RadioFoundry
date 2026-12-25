// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// D-STAR DV on a channel, the radio core's side (docs/spec/dstar.md 5): the engine (core/dstar/dstar_engine.h) on the
// memory it runs in, its voice frames to and from the 2400 bit/s MBE codec on the voice path P25 uses (core/imbe, in
// the memory the board's vocoder lends), the channel's routing (UR, RPT1, RPT2), who we are on air (MY, its suffix,
// the message), and a compact view for the radio view. radio_sm.c decides when D-STAR runs and keys the transmitter
// (radio_air.h); nothing here keys it.
//
// A stored D-STAR channel has its own routing (docs/spec/dstar-codeplug.md); the VFO and a channel whose mode was
// changed to D-STAR for now send CQCQCQ direct. MY, its suffix and the message are the codeplug's D-STAR record; with
// no MY there PTT is refused (the radio name is a label, never sent in its place).
#ifndef RADIO_DSTAR_H
#define RADIO_DSTAR_H

#include <stdbool.h>
#include <stdint.h>
#include "config.h"
#include "codeplug/codeplug.h"
#include "radio/radio_air.h"

#define RADIO_DSTAR_CALL	8u	// a callsign field as on air
#define RADIO_DSTAR_SUFFIX	4u
#define RADIO_DSTAR_MSG		20u

// What the next transmission sends as UR (radio_req_dstar_ur): the helpers only set UR (dstar.md 6)
typedef enum {
	RDSTAR_UR_CHANNEL = 0,	// back to the channel's own UR (CQCQCQ unless the codeplug says otherwise)
	RDSTAR_UR_CQ,		// CQCQCQ for now (until the channel changes)
	RDSTAR_UR_REPLY,	// the last caller's callsign for now
	RDSTAR_UR_LINK,		// one transmission: link to the reflector and module given ("REF030C", "REF30C")
	RDSTAR_UR_UNLINK,	// one transmission: unlink
	RDSTAR_UR_ECHO,		// one transmission: the gateway's echo test
	RDSTAR_UR_INFO,		// one transmission: the gateway's link information
	// Not a UR: the channel's routing replaced for now (a bench or a test without a stored channel). The text is
	// the field as typed; RPT1 blank or "DIRECT" is direct. Dropped as a UR for now is
	RDSTAR_RPT1,
	RDSTAR_RPT2,
} radio_dstar_ur_t;

// view flags
#define RADIO_DSTAR_ON		0x01u	// the engine runs on this channel
#define RADIO_DSTAR_RX		0x02u	// a transmission is being received
#define RADIO_DSTAR_PLAYED	0x04u	// ... and its voice plays
#define RADIO_DSTAR_LATE	0x08u	// the header heard came from the slow data (a late entry)
#define RADIO_DSTAR_NO_CALL	0x10u	// we have no MY callsign: PTT refused
#define RADIO_DSTAR_DATA	0x20u	// the transmission heard is data (flag 1): shown, not played
#define RADIO_DSTAR_HEARD	0x40u	// a header was heard since the engine began: my .. rpt2 hold it
#define RADIO_DSTAR_NO_VOICE	0x80u	// no memory for the voice codec: headers and messages only, PTT refused

// The radio view's part (radio_view_t.dstar): the live state only. The text heard and what PTT sends are not carried
// in every copy of the radio view: a reader fetches them (radio_dstar_heard, radio_dstar_sends) when heard_gen or
// tx_gen moved
typedef struct {
	uint8_t flags;		// RADIO_DSTAR_*
	uint8_t tx;		// air_tx_state_t of the engine
	uint16_t fit;		// what the board's provider gives D-STAR (AIR_FIT_*), 0: nothing
	uint8_t heard_gen;	// moves when radio_dstar_heard() has something new
	uint8_t tx_gen;		// moves when radio_dstar_sends() has
	uint8_t ur_mode;	// radio_dstar_ur_t of the UR PTT sends
	bool repeater;		// the transmission heard: its flag 1 said via a repeater
	bool own;		// ... it is our own coming back (a gateway's echo): MY is ours
	bool tx_repeater;	// PTT sends flag 1 saying via a repeater
	bool route_temp;	// ... with RPT1 and RPT2 chosen for now (RDSTAR_RPT1), not the channel's
} radio_dstar_view_t;

// The transmission heard now, or the last one (RADIO_DSTAR_HEARD). Strings are NUL terminated with their trailing
// spaces removed, bytes outside printable ASCII shown as '?'
typedef struct {
	char my[RADIO_DSTAR_CALL + 1], suffix[RADIO_DSTAR_SUFFIX + 1];
	char ur[RADIO_DSTAR_CALL + 1], rpt1[RADIO_DSTAR_CALL + 1], rpt2[RADIO_DSTAR_CALL + 1];
	char msg[RADIO_DSTAR_MSG + 1];
} radio_dstar_heard_t;

// What PTT sends on the channel in use: the station, the channel's routing and the UR in force, the same way
typedef struct {
	char my[RADIO_DSTAR_CALL + 1], suffix[RADIO_DSTAR_SUFFIX + 1];
	char ur[RADIO_DSTAR_CALL + 1], rpt1[RADIO_DSTAR_CALL + 1], rpt2[RADIO_DSTAR_CALL + 1];
} radio_dstar_sends_t;

// Counters for the debug link
typedef struct {
	radio_air_counts_t air;		// rx_calls, tx_calls, tx_filler; the session's rx_chunks, tx_underruns, tx_syms
	// The deframer's (core/dstar/dstar_frame.h)
	uint32_t headers, headers_bad, slow_headers, frames, syncs, sync_misses, late_entries, ends, losts, late_held,
		 late_dropped;
	uint32_t gaps;			// transmissions ended by a hole in the symbols
	uint32_t begins, begin_fails;
	int8_t polarity;		// the receive polarity the deframer found last: +1, -1 (inverted), 0 none yet
	uint16_t hdr_corrected;		// the last coded header's corrected bits
} radio_dstar_stats_t;

#if CONFIG_DSTAR
extern const radio_air_ops_t radio_dstar_air;

void radio_dstar_init(void);
// The board's provider gives D-STAR something (receive or transmit; any task)
bool radio_dstar_fits(void);
uint32_t radio_dstar_fit(void);
// A channel read from the codeplug, as the radio runs it: a live D-STAR channel (kind 6) becomes RADIO_MODE_DSTAR
// where the board carries D-STAR and its frequency allows a digital mode. False: left as read (parked)
bool radio_dstar_take(channel_t *ch);
// Radio task: channel number taken (0: the VFO), of any mode: UR chosen for now on another channel is dropped
void radio_dstar_channel(uint16_t number);

// Radio task. begin: the board tuned in its digital mode, its DMR stack stopped. number: the stored channel ch is
// (0: the VFO). False: no memory, no provider or no fit
bool radio_dstar_begin(const channel_t *ch, uint16_t number);
void radio_dstar_end(void);
bool radio_dstar_running(void);
void radio_dstar_retuned(void);
// The channel's routing and the station again (the codeplug's record changed, UR was chosen). Not while transmitting
void radio_dstar_apply(const channel_t *ch, uint16_t number);
// The engine's state into v, with what PTT sends on ch (also while the engine does not run). True when v changed
bool radio_dstar_poll(radio_dstar_view_t *v);
// UR for the next transmission(s) (radio_dstar_ur_t); text: the reflector and module for RDSTAR_UR_LINK, as typed (a
// closing L, lower case, a short reflector number all taken). False: not a name and a module letter, or no caller to
// reply to; nothing changed
bool radio_dstar_ur(uint8_t mode, const char *text);
// The link command for a reflector and module as typed, the eight bytes a gateway compares ("REF030CL"); the rule is
// at its definition (radio_dstar_ur.c). False when text isn't a name and a module. Any task: it keeps nothing
bool radio_dstar_link_ur(char out[RADIO_DSTAR_CALL], const char *text);
// The text of a UR or routing request as its two words carry it (radio_req_dstar_ur), seven bits a character.
// A reflector's name and module typed with spaces between ("REF030 C") go without them, seven characters (the closing
// L is put on by radio_dstar_ur); a routing field goes as typed, its spaces count. A link command typed whole, eight
// characters ending in L after a module ("XRF757AL", "Q1RP  CL"), goes without its L: with the spaces gone that L
// could not be told from a module
uint64_t radio_dstar_ur_pack(uint8_t mode, const char *text);
// The request's text again from those two words (the radio task's side of radio_req_dstar_ur)
void radio_dstar_ur_unpack(uint64_t bits, char text[RADIO_DSTAR_CALL + 1]);
// Any task: whether RDSTAR_UR_LINK would take text as typed, by the same rule and the same trip through the request,
// so a page can say so before it tells the user the command waits for PTT
bool radio_dstar_link_ok(const char *text);
// The UR chosen for now dropped (BACK on Home, radio_req_clear_temporary). True when there was one
bool radio_dstar_clear_temporary(void);
// The UR and routing chosen on a channel, for the radio task to keep while the receiver is away from it (a dual watch
// channel, a detour's home channel) and to put back on it. An empty one (first byte 0) is not set
typedef struct {
	char ur_temp[RADIO_DSTAR_CALL], ur_once[RADIO_DSTAR_CALL], rpt[2][RADIO_DSTAR_CALL];
	uint8_t ur_temp_mode, ur_once_mode;
} radio_dstar_keep_t;
void radio_dstar_keep_save(radio_dstar_keep_t *k);
// On the channel just loaded, before it is tuned: the engine takes them at its next begin, or now if it runs
void radio_dstar_keep_load(const radio_dstar_keep_t *k);
// Any task: copies of the radio task's, as the view's heard_gen and tx_gen announce them
void radio_dstar_heard(radio_dstar_heard_t *out);
void radio_dstar_sends(radio_dstar_sends_t *out);
void radio_dstar_stats(radio_dstar_stats_t *out);
void radio_dstar_reset_stats(void);
#endif

#endif
