// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// YSF on a channel, the radio core's side (docs/spec/ysf.md 5): the engine (core/ysf/ysf_engine.h) on the memory it
// runs in, its voice frames to and from the vocoder the board hosts for DMR (DN, core/dmr/ambe) or the full-rate one
// (VW, core/imbe) in the memory the former lends, the channel's DG-IDs and whether it sends DN or VW, who we are on
// air (callsign and radio ID), and a compact view for the radio view. radio_sm.c decides when YSF runs and keys the
// transmitter (radio_air.h); nothing here keys it.
//
// A stored YSF channel has its own DG-IDs (docs/spec/ysf-codeplug.md); the VFO and a channel whose mode was changed to
// YSF for now take the RAM settings (radio_req_ysf_settings).
//
// The radio ID (RID) is this radio's and no other's: made from the MCU's unique ID (core/ysf/ysf_id.h), never from
// the codeplug, never set by hand. radio_ysf_rid gives it to whatever shows it.
#ifndef RADIO_YSF_H
#define RADIO_YSF_H

#include <stdbool.h>
#include <stdint.h>
#include "config.h"
#include "codeplug/codeplug.h"
#include "radio/radio_air.h"

#define RADIO_YSF_CALL_LEN	10
#define RADIO_YSF_RID_LEN	5
#define RADIO_YSF_DGID_MAX	99

// The YSF settings (RAM only, reset at start-up): the VFO's, and the shape of what is in force
typedef struct {
	uint8_t tx_dgid;	// 0..99
	uint8_t rx_dgid;	// 0..99; 0 hears every DG-ID
	bool tx_vw;		// we send VW, else DN (both are heard)
	// A stored channel's DG-IDs and DN / VW for now (quick settings, Rooms): on channel temp_chan while it is in
	// use; another channel taken drops them (radio_ysf_channel), dual watch's looks don't. 0: none
	uint16_t temp_chan;
	uint8_t temp_tx_dgid;
	uint8_t temp_rx_dgid;
	bool temp_tx_vw;
} radio_ysf_settings_t;

// view flags
#define RADIO_YSF_ON		0x01u	// the engine runs on this channel
#define RADIO_YSF_RX		0x02u	// a call is being received
#define RADIO_YSF_PLAYED	0x04u	// ... and passes the DG-ID (its voice plays)
#define RADIO_YSF_LATE		0x08u	// ... was entered without its header
#define RADIO_YSF_NOT_DN	0x10u	// ... is no voice we play (neither DN nor VW: shown, not played)
#define RADIO_YSF_NO_CALL	0x20u	// we have no callsign: PTT refused
#define RADIO_YSF_RID_WEAK	0x40u	// our RID comes from the fallback, not the MCU's unique ID
#define RADIO_YSF_DATA		0x80u	// the call heard is a data transmission (room data): no voice

// The radio view's part (radio_view_t.ysf): the call heard now, or the last one
typedef struct {
	uint8_t flags;		// RADIO_YSF_*
	uint8_t tx;		// air_tx_state_t of the engine
	uint8_t dgid;		// of the call heard
	uint8_t rx_dgid, tx_dgid;	// in force
	bool tx_vw;		// in force: we send VW
	bool rx_vw;		// the call heard is VW
	bool own;		// it is our own coming back (a hotspot's echo): our callsign, and our radio ID or none heard yet
	uint16_t fit;		// what the board's provider gives YSF (AIR_FIT_*), 0: nothing
	char src[RADIO_YSF_CALL_LEN + 1];	// the caller, "" not known yet
	char src_rid[RADIO_YSF_RID_LEN + 1];	// the caller's radio ID, "" not known yet
	bool gps_valid;		// the caller sent its position (DN)
	bool gps_range;		// ... and ours is known: how far, which way
	bool tx_gps;		// our next DN call carries our position: the setting is on and there is one
	uint16_t gps_bearing;
	uint32_t gps_dist_m;
	int32_t gps_lat, gps_lon;	// 1e-7 degree, with gps_valid
} radio_ysf_view_t;

// What the call heard is: a submode, data (room data), or no voice we play
typedef enum { RADIO_YSF_SUB_OTHER, RADIO_YSF_SUB_DN, RADIO_YSF_SUB_VW, RADIO_YSF_SUB_DATA } radio_ysf_sub_t;
static inline uint8_t radio_ysf_sub(const radio_ysf_view_t *v)
{
	return v->flags & RADIO_YSF_DATA ? RADIO_YSF_SUB_DATA : v->flags & RADIO_YSF_NOT_DN ? RADIO_YSF_SUB_OTHER :
	       v->rx_vw ? RADIO_YSF_SUB_VW : RADIO_YSF_SUB_DN;
}

// Counters for the debug link
typedef struct {
	radio_air_counts_t air;		// rx_calls, tx_calls, tx_filler; the session's rx_chunks, tx_underruns, tx_syms
	uint32_t frames, fich_fail, csd_fail, dch_fail, voice, voice_held, fec_bits, vch_fixed;	// the call layer's
	uint32_t vw, vw_bits;
	uint32_t vd1, vd1_bits, vd1_bad;
	uint32_t begins, begin_fails;
	uint32_t voice_switches;	// the PCM stream handed from one vocoder to the other
	uint32_t voice_waits;		// voice frames dropped before the stream was with their vocoder
#if CONFIG_YSF_GM
	uint32_t gm_packets, sms_rx, sms_tx, ack_rx, ack_tx;
#endif
} radio_ysf_stats_t;

#define RADIO_YSF_MSG_MAX	8
#define RADIO_YSF_PEER_MAX	8
#define RADIO_YSF_TEXT_MAX	80

typedef struct {
	char call[RADIO_YSF_CALL_LEN + 1];
	char rid[RADIO_YSF_RID_LEN + 1];
	uint32_t ms;
} radio_ysf_peer_t;

typedef struct {
	char from[RADIO_YSF_CALL_LEN + 1];
	char from_rid[RADIO_YSF_RID_LEN + 1];
	char text[RADIO_YSF_TEXT_MAX + 1];
	uint32_t ms;
	bool read;
	bool to_us;
} radio_ysf_msg_t;

enum {
	RADIO_YSF_MSG_EV_NONE = 0,
	RADIO_YSF_MSG_EV_RECEIVED,
	RADIO_YSF_MSG_EV_DELIVERED,
	RADIO_YSF_MSG_EV_SENT_ALL,
	RADIO_YSF_MSG_EV_NO_ANSWER,
};

typedef struct {
	uint32_t serial;
	uint8_t kind;
	char peer[RADIO_YSF_CALL_LEN + 1];
	char text[RADIO_YSF_TEXT_MAX + 1];
} radio_ysf_msg_ev_t;

#if CONFIG_YSF
#include "radio/radio_air.h"
#if CONFIG_YSF_GM
#include "ysf/ysf_gm.h"
#endif
#include "ysf/ysf_wx.h"

#if CONFIG_YSF_GM
void radio_ysf_set_lock(void (*lock_fn)(void), void (*unlock_fn)(void));
void radio_ysf_set_beacon_reply(bool on);
bool radio_ysf_beacon_reply(void);
uint8_t radio_ysf_msg_count(void);
uint8_t radio_ysf_msg_unread(void);
bool radio_ysf_msg_get(uint8_t i, radio_ysf_msg_t *out, bool mark_read);
bool radio_ysf_msg_delete(uint8_t i);
uint8_t radio_ysf_peer_count(void);
bool radio_ysf_peer_get(uint8_t i, radio_ysf_peer_t *out);
bool radio_ysf_peer_find(const char *call, radio_ysf_peer_t *out);
void radio_ysf_msg_last_event(radio_ysf_msg_ev_t *out);
// Radio task: arm an outgoing GM text message (empty/NULL dst_call sends to All), or arm a due automatic ACK/beacon
bool radio_ysf_sms_arm(const char *dst_rid, const char *dst_call, const char *text);
bool radio_ysf_auto_tx_arm(uint32_t now_ms);
#endif

// Rooms (docs/spec/ysf.md 9): what the node said last, and what was asked of it
typedef struct {
	uint32_t serial;		// moves at every reply (ysf_wx_t.serial)
	uint32_t asked;			// moves at every command sent
	uint8_t asked_cmd;		// YSF_WX_* of the last one, YSF_WX_NONE before any
	uint8_t kind;			// YSF_WX_* of the last reply
	bool connected;
	char node_name[15], node_call[11], room_id[6], room_name[17];
	bool search;			// the list is a search's result
	uint8_t rooms;			// on the page held
	uint16_t rooms_total, rooms_first;	// rooms the node knows; the page's first entry (1-based)
} radio_ysf_wx_t;

// Radio task: arm a room command for the next transmission (RREQ_YSF_WX keys for it); false: not one
bool radio_ysf_wx_arm(uint8_t cmd, uint32_t arg, const char *text);
void radio_ysf_wx_disarm(void);
// Any task: the state, and room i of the page held (false past it)
void radio_ysf_wx(radio_ysf_wx_t *out);
bool radio_ysf_wx_room(uint8_t i, ysf_wx_room_t *out);
// Debug link: the first bytes of the last data transmission heard (the engine's parser holds them until the next
// header; read unlocked, so one taken while a reply comes in can be torn), into out; the bytes it held, and in *end
// where the checked end marker was + 1 (0: none). 0 without the engine
uint16_t radio_ysf_wx_raw(uint8_t out[YSF_WX_HDR], uint16_t *end);

extern const radio_air_ops_t radio_ysf_air;

void radio_ysf_init(void);
// The board's provider gives YSF something (receive or transmit; any task)
bool radio_ysf_fits(void);
// Any task: the board can send and play VW (its vocoder lends the memory); without it PTT sends DN
bool radio_ysf_vw_can(void);
uint32_t radio_ysf_fit(void);
// A channel read from the codeplug, as the radio runs it: a live YSF channel (kind 0x67) becomes RADIO_MODE_YSF where
// the board carries YSF and its frequency allows a digital mode. False: left as read (parked)
bool radio_ysf_take(channel_t *ch);
void radio_ysf_settings(radio_ysf_settings_t *out);		// any task
void radio_ysf_set_settings(const radio_ysf_settings_t *s);	// radio task (RREQ_YSF_SET)
void radio_ysf_channel(uint16_t number);	// radio task: channel number taken (0: the VFO), of any mode
// This radio's RID, a copy (any task; the radio task works it out at init). weak: it comes from the fallback (no
// usable MCU unique ID); may be NULL
void radio_ysf_rid(char out[RADIO_YSF_RID_LEN + 1], bool *weak);
// The callsign we send: the codeplug's YSF record, never guessed from the radio name; "" = none (PTT refused with
// TXDENY_NO_CALLSIGN)
void radio_ysf_callsign(char out[RADIO_YSF_CALL_LEN + 1]);

// Radio task. begin: the board tuned in its digital mode, its DMR stack stopped. number: the stored channel ch is
// (0: the VFO). False: no memory, no provider or no fit
bool radio_ysf_begin(const channel_t *ch, uint16_t number);
void radio_ysf_end(void);
bool radio_ysf_running(void);
void radio_ysf_retuned(void);
void radio_ysf_apply(const channel_t *ch, uint16_t number);
// Every tick: the view and the counters. True when the view changed
bool radio_ysf_poll(radio_ysf_view_t *v);

void radio_ysf_stats(radio_ysf_stats_t *out);
void radio_ysf_reset_stats(void);
#endif

#endif
