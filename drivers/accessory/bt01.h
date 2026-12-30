// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The BT01 speaker microphone's link protocol (docs/spec/bluetooth.md 8): one session for both transports, the mic
// cable (115200 8N1) and a Bluetooth module's tunnel. Pure, for the host tests.
//
// A frame is +ADATA:00,NNN CR LF, then NNN payload bytes, then CR LF; NNN has 1 to 3 digits (3 when sent). Over
// Bluetooth the microphone's payloads arrive in the module's tunnel (bt_at.h) and the radio's go out as
// AT+ADATA=01,NNN CR LF and the payload. The payload's first byte is its id. The radio's payloads end in an 8-bit sum
// of the bytes before it, counted in NNN; the microphone's have none.
//
// The microphone is stop-and-wait: it sends one request and repeats it until the answer comes. The radio answers each
// with 03 <id> <arg> 00 (id 4 with its settings block), and pushes its own state (call, status, screen) once per
// change, BT01_PUSH_GAP_MS apart: the microphone doesn't answer them. Every id the microphone sends is answered, so its menus never
// stall; what a request changes in the radio is the core's (bt01_t.act).
//
// Each frame restarts BT01_TIMEOUT_MS: without one for that long PTT and the key are let go, so a microphone that goes
// away mid-transmission doesn't hold the transmitter on. The session stays (over Bluetooth the microphone is silent when
// idle, and the radio's pushes still go to it) until the radio ends it; 62 tells the microphone the link ended.
#ifndef BT01_H
#define BT01_H

#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include "hal_bt.h"
#include "hal_radio.h"

#define BT01_TIMEOUT_MS		4500u
#define BT01_KEEP		24u	// payload bytes read: id 8 and 0x2F whole (23), the head of a W action
#define BT01_OUT		172u	// the longest payload the radio sends (settings block 0x26: 2 + 0xA9 + its sum)
#define BT01_GOTO		0x55u	// 04 2C/2D's second argument: go to the position in the third (0x26: a lookup)
#define BT01_FIND		0x66u	// 04 26's first argument: the position of a channel number
#define BT01_HEAD		16u	// "+ADATA:00,NNN" CR LF, or "AT+ADATA=01,NNN" without its CR LF
#define BT01_IDLE_RESET		300u	// cable: a header this long without its LF starts over
#define BT01_PUSH_GAP_MS	200u	// pushes go once each, this far apart: the microphone never acknowledges them
#define BT01_SET_BACKLIGHT	0x0Cu	// id 8's setting: the backlight level, settings A 0x1D
#define BT01_SET_ZONE		0x39u	// id 8's setting: the zone, 0-based, settings A 0x17
#define BT01_SET_BAND		0x19u	// id 8's setting: the main band, 0 A, 1 B, settings A 0x23
#define BT01_NO_BLOCK		0xFFu	// bt01_t.block: none asked for
#define BT01_HOME		9u	// the radio's screen byte for its home screen
#define BT01_ZONE_WAIT		125u	// a zone pick's wait for the radio to show it, 16 ms units (2 s)
#define BT01_GO_WAIT		250u	// 16 ms units, 4 s: a channel step's resends come 1 s apart, 4 sends at most
#define BT01_ARG_TX		0xFFu	// an answer's argument filled in when it goes: 1 when the radio transmits
#define BT01_PTT_MAX		3750u	// the longest PTT hold, 16 ms units (60 s): see bt01_tick
// The status's byte 3 (the 5A push, the 04 5A answer): bit 0 the radio transmits; the GPS bits are the only thing the
// microphone's GPS Info goes by: without GPS_ON it says "GPS not turned on", without GPS_FIX "No GPS Position", with
// both it asks for the GPS page (04 52). Every status the radio sends carries them: one without clears them
#define BT01_ST_TX		0x01u
#define BT01_ST_BAND_B		0x40u	// byte 4: the selected band, for a stock microphone
#define BT01_ST_OPEN		0x02u	// byte 5: the selected band's audio is open, the same
#define BT01_ST_GPS_ON		0x08u
#define BT01_ST_GPS_FIX		0x10u

enum {
	BT01_ID_OPEN = 0x01, BT01_ID_ACK = 0x03, BT01_ID_BLOCK = 0x04, BT01_ID_SET = 0x08, BT01_ID_CHSET = 0x2F,
	BT01_ID_KEYS = 0x56, BT01_ID_ACTION = 0x57, BT01_ID_STATUS = 0x5A, BT01_ID_SCREEN = 0x5C,
	BT01_ID_TALKER = 0x58, BT01_ID_LOG = 0x59, BT01_ID_SPK = 0x5B, BT01_ID_CALL = 0x5E, BT01_ID_LEAVE = 0x62,
	BT01_ID_POWER = 0x63, BT01_ID_CHECK_END = 0x64,
	BT01_ID_HELLO = 0x7F,	// 7F 'R' 'F': RadioFoundry's mic firmware says what it is (bt01_rf.h), before CHECK_END
};

// Pushes the radio owes (bt01_t.due)
#define BT01_P_CALL	0x01u
#define BT01_P_STATUS	0x02u
#define BT01_P_SCREEN	0x04u
#define BT01_P_LEAVE	0x08u
#define BT01_P_ZONE	0x10u	// blocks 0x29 and 0x26 (pages 0-2): the zone's name and channels
#define BT01_P_CHANNEL	0x20u	// blocks 0x2C and 0x50: the channel record and its place in the zone
#define BT01_P_SPK	0x40u	// 5B: the microphone's speaker amplifier on or off (bt01_t.spk), ahead of the others
#define BT01_P_POWER	0x80u	// 63 01: the radio is turning off, the microphone too (ahead of everything)

// A stock microphone's messages for a digital call (bt01_t.call_due), besides the call push: bt01_stock_push has their order
#define BT01_C_END	0x01u	// 5C: the call ended
#define BT01_C_IDLE	0x02u	// 5E idle, right after the 5C: on FM too, where no other call push goes
#define BT01_C_TALKER	0x04u	// 58: who talks
#define BT01_C_LOG	0x08u	// 59: a received call, for its call log
#define BT01_TALKER_LEN	111u	// 58 without its sum
#define BT01_LOG_LEN	56u	// 59 without its sum

// What a request asks of the radio, for the core (bt01_t.act): the microphone's own menu changed a setting, or ran an
// action. Keys and PTT come through bt01_t.key and .ptt
typedef struct {
	uint8_t id;			// BT01_ID_SET, BT01_ID_CHSET, BT01_ID_ACTION, or BT01_ID_BLOCK (go to a channel)
	uint8_t what;			// the setting, the field, the action's type or the block (0x2C side A, 0x2D B)
	uint8_t p1, p2;
} bt01_act_t;

typedef struct {
	// Bit fields: RAM is short on some radios. Written under the transport's lock only
	bool linked : 1;		// the microphone opened the link and has not timed out
	bool checked : 1;		// it sent "COM CHECK END": its start-up reads are done
	bool fresh : 1;			// a frame came since the last bt01_tick
	bool ack_due : 1;		// an answer waits (the microphone sends one request at a time)
	bool ptt : 1;			// PTT held (V b1)
	uint8_t step : 3;		// the next block of a zone or channel push
	bool again : 1;			// the status push goes once more (a lost one leaves its TX lamp on)
	// Which firmware it runs, from its start-up; neither: not known (it was linked before the radio started). Both stay
	// over a dropped link, since a microphone back within seconds starts nothing over: only a new start-up clears them
	bool own : 1;			// RadioFoundry's: it said hello
	bool stock : 1;			// AnyTone's: its start-up check ended without one
	uint8_t call_due : 4;		// BT01_C_*: a stock microphone's call messages owed
	bool spk : 1;			// received audio goes to it over the module's voice link: its speaker amplifier on
	uint8_t key;			// the key code held, 0 none; one byte, read without the lock
	uint8_t ack_id, ack_arg, ack_arg2;	// the answer 03 id arg arg2 (arg2: RadioFoundry's hello, bt01_rf.h)
	uint8_t block;			// a settings block asked for (id 4), BT01_NO_BLOCK none
	uint8_t page;			// its first argument (block 0x26: the page; 0x2B, 0x27: the zone)
	uint8_t arg;			// its second (0x27: the page; 0x26 lookups: the position or number)
	uint8_t due;			// BT01_P_*: pushes owed
	uint8_t told;			// bt01_state in the last status sent, 0xFF none
	uint8_t log_count;		// received calls logged on a stock microphone (59)
	uint8_t acts;			// requests the core has not taken (act holds the last)
	uint8_t zone_to;		// a zone the microphone picked that the radio doesn't show yet, BT01_NO_ZONE none
	uint8_t zone_at;		// when it was picked, in 16 ms units
	uint8_t go_p1, go_p2;		// the last channel step taken (04 2C/2D 55: its position and direction)
	bool go_wait;			// that step's channel record isn't sent yet: the same step again is a resend
	bt01_act_t act;
	uint16_t sent_ms;		// the last payload sent (low 16 bits: the gaps are far shorter)
	uint16_t last_ms;		// the last frame (low 16 bits: the timeout is far shorter)
	uint16_t ptt_at;		// when PTT went down, 16 ms units, 0 up (bt01_tick)
	uint16_t go_at;			// when go_wait began, 16 ms units, 0 not yet (bt01_tick): BT01_GO_WAIT at most
} bt01_t;

// Another zone for the microphone's zone list: the core's answer to the last ask (hal_bt_t.mic_zone), index
// BT01_NO_ZONE for none yet. Size 0 and no name when the zone doesn't exist
#define BT01_NO_ZONE	0xFFu
typedef struct {
	uint8_t index, size;
	char name[HAL_BT_MIC_NAME];
} bt01_zone_t;

// The cable's frame assembler (a transport of its own; Bluetooth's is bt_at.h)
typedef struct {
	uint16_t k;			// header bytes, then payload bytes, so far
	uint16_t len;			// the payload's length, 0 while in the header
	uint8_t keep[BT01_KEEP];	// the payload's first bytes
} bt01_cable_t;

static inline uint8_t bt01_sum(const uint8_t *p, uint16_t n)
{
	uint8_t s = 0;
	while (n-- > 0u) {
		s = (uint8_t)(s + *p++);
	}
	return s;
}

static inline void bt01_init(bt01_t *m)
{
	memset(m, 0, sizeof(*m));
	m->block = BT01_NO_BLOCK;
	m->zone_to = 0xFFu;
	m->told = 0xFFu;
}

static inline void bt01_answer(bt01_t *m, uint8_t id, uint8_t arg)
{
	m->ack_due = true;	// one waiting already: the newest wins, as the microphone moved on
	m->ack_id = id;
	m->ack_arg = arg;
	m->ack_arg2 = 0;
}

static inline void bt01_release(bt01_t *m)
{
	m->ptt = false;
	m->key = 0;
}

// The link went down (timed out or left): nothing owed any more. The speaker's state (spk) stays what the radio's
// audio is: a link back gets it again (bt01_relinked), so a reception that ended meanwhile doesn't stay on the mic
static inline void bt01_down(bt01_t *m)
{
	m->linked = false;
	m->checked = false;
	m->ack_due = false;
	m->block = BT01_NO_BLOCK;
	m->zone_to = 0xFFu;
	m->due = 0;
	m->again = false;
	m->go_wait = false;
	m->call_due = 0;
	m->told = 0xFFu;
	bt01_release(m);
}

// It runs RadioFoundry's firmware: nothing a stock one needs goes to it
static inline void bt01_ours(bt01_t *m)
{
	m->own = true;
	m->stock = false;
	m->call_due = 0;
}

// Linked again: the speaker and the status as they are now, ahead of anything the microphone asks
static inline void bt01_relinked(bt01_t *m)
{
	m->linked = true;
	m->due |= (uint8_t)(BT01_P_SPK | BT01_P_STATUS);
}

static inline void bt01_take_act(bt01_t *m, uint8_t id, const uint8_t *p, uint16_t kept)
{
	m->act.id = id;
	m->act.what = kept > 1u ? p[1] : 0u;
	m->act.p1 = kept > 2u ? p[2] : 0u;
	m->act.p2 = kept > 3u ? p[3] : 0u;
	m->acts++;
}

// The radio setting a request changes (HAL_BT_MIC_SET_*) and its value; NONE for those the radio has no setting for.
// size: the channels in the zone in use; pos: the channel's place in it, 1-based (0 the VFO)
static inline uint8_t bt01_setting(const bt01_act_t *a, uint8_t *value, uint8_t size, uint8_t pos)
{
	if (a->id == BT01_ID_BLOCK && size != 0u) {
		if (pos != 0u && pos <= size) {
			// one step from where the radio is, by the direction alone: the position the microphone asks is its
			// own copy, wrong in a microphone that misread the channel record or never got one
			*value = a->p2 != 0u ? (uint8_t)(pos % size) : (uint8_t)(pos >= 2u ? pos - 2u : size - 1u);
		} else {
			// from the VFO the asked position; past either end (the microphone steps from 0 to 0xF9 and back)
			// wraps, as the radio's own step does
			*value = a->p1 < size ? a->p1 : a->p2 != 0u ? 0u : (uint8_t)(size - 1u);
		}
		return HAL_BT_MIC_SET_CHANNEL;
	}
	if (a->id == BT01_ID_POWER) {
		*value = a->p1;
		return HAL_BT_MIC_POWER_OFF;
	}
	if (a->id != BT01_ID_SET)
		return HAL_BT_MIC_SET_NONE;
	*value = a->p1;		// id 8 is selector, value
	if (a->what == BT01_SET_BACKLIGHT && a->p1 < HAL_BT_MIC_LEVELS)
		return HAL_BT_MIC_SET_BACKLIGHT;
	if (a->what == BT01_SET_BAND && a->p1 < 2u)
		return HAL_BT_MIC_SET_BAND;
	return a->what == BT01_SET_ZONE ? HAL_BT_MIC_SET_ZONE : HAL_BT_MIC_SET_NONE;
}

// One payload from the microphone: p its first bytes (kept, BT01_KEEP at most), len its whole length
static inline void bt01_payload(bt01_t *m, const uint8_t *p, uint16_t kept, uint16_t len)
{
	if (len == 0u || kept == 0u) {
		return;
	}
	uint8_t id = p[0];
	if (id != BT01_ID_OPEN && !m->linked) {
		bt01_down(m);
		bt01_relinked(m);	// a microphone already linked before the radio started (or timed out) goes on as it was
		m->checked = true;	// over Bluetooth it is silent when idle: a timeout is no new start-up
	}
	if (id == BT01_ID_OPEN) {
		bt01_down(m);
		m->own = false;
		m->stock = false;
		m->linked = true;	// a start-up: the microphone starts quiet and reads everything
		if (m->spk)
			m->due |= BT01_P_SPK;	// but a reception under way is heard at once
		bt01_answer(m, BT01_ID_OPEN, 0);
	} else if (id == BT01_ID_ACK) {
		// an answer to one of the radio's pushes: nothing to do
	} else if (id == BT01_ID_BLOCK) {
		uint8_t sel = kept > 1u && p[1] != BT01_NO_BLOCK ? p[1] : 0u;
		if ((sel == 0x2Cu || sel == 0x2Du) && kept > 5u && p[3] == BT01_GOTO) {
			// channel up or down: the core moves to position p[4] (p[5] 1 up, 0 down); the record goes once the
			// channel changed (a push), the microphone waits for it. It sends the step again when the record is a
			// second late (a busy channel): the same step before the record went is that one, already taken. The
			// core steps from where the radio is, so taking it again stepped over a channel (#1805: 1, 2, 3, 5)
			if (!m->go_wait || p[4] != m->go_p1 || p[5] != m->go_p2) {
				const bt01_act_t go = { BT01_ID_BLOCK, sel, p[4], p[5] };
				m->act = go;
				m->acts++;
				m->go_p1 = p[4];
				m->go_p2 = p[5];
				m->go_wait = true;
				m->go_at = 0;
			}
		} else {
			m->block = sel;
			m->page = kept > 2u ? p[2] : 0u;
			m->arg = kept > 3u ? p[3] : 0u;
		}
	} else if (id == BT01_ID_KEYS) {
		if (kept < 5u) {
			return;
		}
		bool ptt = p[1] != 0u;
		if (ptt != m->ptt) {
			m->due |= BT01_P_STATUS;	// its TX lamp follows the status push
		}
		m->ptt = ptt;
		m->key = p[3] != 0u ? p[2] : 0u;	// a release names the key let go
		bt01_answer(m, BT01_ID_KEYS, m->ptt ? BT01_ARG_TX : 0u);	// 1 only once the radio took PTT
	} else if (id == BT01_ID_ACTION) {
		bt01_take_act(m, id, p, kept);
		bt01_answer(m, BT01_ID_ACTION, kept > 1u ? p[1] : 0u);	// its type comes back
	} else {
		if (id == BT01_ID_SET || id == BT01_ID_CHSET) {
			bt01_take_act(m, id, p, kept);
		} else if (id == BT01_ID_CHECK_END) {
			m->checked = true;
			m->stock = !m->own;
		} else if (id == BT01_ID_HELLO && len == 23u && kept > 2u && p[1] == 'R' && p[2] == 'F') {
			bt01_ours(m);	// a radio without its frames (bt01_rf.h) just acknowledges it
		} else if (id == BT01_ID_POWER && kept > 1u && p[1] != 0u) {
			// 63 01: it is turning off (a stock BT01 sends it with Shut Rf Syn on, then waits 300 ms)
			const bt01_act_t off = { BT01_ID_POWER, 0, p[1], 0 };
			m->act = off;
			m->acts++;
		}
		bt01_answer(m, id, 0);	// every other request: taken
	}
	m->fresh = true;
}

// The core's view changed: what the microphone shows goes again
// what: BT01_P_* of what changed (the status push goes with any change)
static inline void bt01_changed(bt01_t *m, uint8_t what)
{
	if (m->linked) {
		if ((what & (BT01_P_ZONE | BT01_P_CHANNEL)) != 0u) {
			m->step = 0;	// a block push under way starts over with the new state
		}
		m->due |= (uint8_t)(what | BT01_P_STATUS);
		if ((what & BT01_P_CALL) != 0u) {
			m->again = true;
		}
	}
}

// What a new view changes on the microphone (BT01_P_*), from the one it had
static inline uint8_t bt01_diff(const hal_bt_mic_view_t *was, const hal_bt_mic_view_t *v)
{
	uint8_t what = 0;
	if (was->call != v->call || was->src != v->src || was->dst != v->dst || was->group != v->group) {
		what |= BT01_P_CALL;
	}
	if (was->zone != v->zone || was->zones != v->zones || was->zone_size != v->zone_size ||
	    memcmp(was->zone_name, v->zone_name, sizeof(v->zone_name)) != 0) {
		what |= BT01_P_ZONE | BT01_P_CHANNEL;
	}
	if (was->rx_10hz != v->rx_10hz || was->tx_10hz != v->tx_10hz || was->pos != v->pos || was->mode != v->mode ||
	    was->cc != v->cc || was->ts != v->ts || was->power != v->power || was->wide != v->wide ||
	    memcmp(was->name, v->name, sizeof(v->name)) != 0) {
		what |= BT01_P_CHANNEL;
	}
	if (was->dual != v->dual || was->side != v->side) {
		what |= BT01_P_ZONE | BT01_P_CHANNEL;	// the bands swap places: both records again
	} else if (v->dual && memcmp(&was->other, &v->other, sizeof(v->other)) != 0) {
		what |= BT01_P_CHANNEL;			// the push carries the other band's record too
	}
	return what;
}

static inline bool bt01_in_call(const hal_bt_mic_view_t *v)
{
	return v->call != HAL_BT_MIC_IDLE && v->mode != RADIO_MODE_FM;	// a stock radio sends no call messages on FM
}

// A new view v after was: the pushes it owes, and a stock microphone's call messages
static inline void bt01_view(bt01_t *m, const hal_bt_mic_view_t *was, const hal_bt_mic_view_t *v)
{
	bt01_changed(m, bt01_diff(was, v));
	if (!m->linked || !m->stock) {
		return;
	}
	bool had = bt01_in_call(was), has = bt01_in_call(v);
	if (had && !has) {
		m->call_due = (uint8_t)(((m->call_due & BT01_C_LOG) | BT01_C_END) & 15u);
	} else if (has && v->src != 0u && (!had || was->call != v->call || was->src != v->src || was->dst != v->dst)) {
		m->call_due = (uint8_t)(((m->call_due & BT01_C_END) | BT01_C_TALKER | (v->call == HAL_BT_MIC_RX ? BT01_C_LOG : 0u)) & 15u);
	}
	if (v->mode == RADIO_MODE_FM || v->src == 0u) {
		m->call_due = (uint8_t)(m->call_due & (BT01_C_END | BT01_C_IDLE));	// no caller to name (any more)
	}
}

// Every poll: true when PTT or the key was just let go for want of a frame
static inline bool bt01_tick(bt01_t *m, uint32_t now)
{
	if (m->zone_to != 0xFFu && (uint8_t)((uint8_t)(now >> 4) - m->zone_at) >= BT01_ZONE_WAIT) {
		m->zone_to = 0xFFu;	// the radio didn't take the zone: answer with what it shows
	}
	if (!m->go_wait) {
		m->go_at = 0;
	} else if (m->go_at == 0u) {
		m->go_at = (uint16_t)((now >> 4) | 1u);
	} else if ((uint16_t)((uint16_t)((now >> 4) | 1u) - m->go_at) >= BT01_GO_WAIT) {
		m->go_wait = false;	// no record went (not yet checked): the same step is a new press again
	}
	// The microphone answers the radio's pushes whether or not its PTT is down, so a release lost on the way would
	// hold the transmitter for as long as it stays linked: a hold ends BT01_PTT_MAX after PTT went down (bench: two
	// minutes held). Its next press keys again
	if (!m->ptt) {
		m->ptt_at = 0;
	} else if (m->ptt_at == 0u) {
		m->ptt_at = (uint16_t)((now >> 4) | 1u);
	} else if ((uint16_t)((uint16_t)((now >> 4) | 1u) - m->ptt_at) >= BT01_PTT_MAX) {
		bt01_release(m);
		m->ptt_at = 0;
		m->due |= BT01_P_STATUS;	// its TX lamp goes out
	}
	if (m->fresh) {
		m->fresh = false;
		m->last_ms = (uint16_t)now;
		return false;
	}
	if ((m->ptt || m->key != 0u) && (uint16_t)((uint16_t)now - m->last_ms) >= BT01_TIMEOUT_MS) {
		bt01_release(m);
		return true;
	}
	return false;
}

// The module's voice link carries received audio to it (on) or no longer (off): its speaker amplifier follows (5B 01,
// 5B 00), which a stock radio sends with the module's AT+SPKEN
static inline void bt01_speaker(bt01_t *m, bool on)
{
	if (m->spk != on) {
		m->spk = on;
		if (m->linked) {
			m->due |= (uint8_t)(m->own ? BT01_P_SPK : BT01_P_SPK | BT01_P_STATUS);	// the status has it too
		}
	}
}

// The radio is turning off: the microphone is told to turn off too (63 01), before anything else owed
static inline void bt01_power_off(bt01_t *m)
{
	if (m->linked) {
		m->due |= BT01_P_POWER;
	}
}

// The link ends on the radio's side (Bluetooth or the microphone turned off): tell the microphone
static inline void bt01_leave(bt01_t *m)
{
	bool was = m->linked;
	bt01_down(m);
	if (was) {
		m->due = BT01_P_LEAVE;
	}
}

// A key code's place in the keypad order 0-9, *, #, MENU, EXIT, UP, DOWN (16 keys), for a radio without the
// microphone's own keys; -1 for none. The microphone's MENU, UP, DOWN and EXIT may come as PA, PB, PC and PD
static inline int8_t bt01_keypad(uint8_t code)
{
	static const int8_t pad[0x1E] = {
		-1, 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, -1, 12, 13, 14, 15,
		-1, -1, -1, -1, -1, -1, -1, -1, 12, 14, 15, 13,
	};
	return code < sizeof(pad) ? pad[code] : -1;
}

// --- What the radio sends ---

// 8 BCD digits, the most significant first
static inline void bt01_bcd(uint8_t *out, uint32_t v)
{
	for (int i = 3; i >= 0; i--) {
		uint8_t lo = (uint8_t)(v % 10u);
		v /= 10u;
		out[i] = (uint8_t)(lo | (uint8_t)((v % 10u) << 4));
		v /= 10u;
	}
}

static inline void bt01_text(uint8_t *out, const char *s, uint8_t cap)
{
	for (uint8_t i = 0; i < cap && s[i] != '\0'; i++) {
		out[i] = (uint8_t)s[i] < 0x80u ? (uint8_t)s[i] : (uint8_t)'?';	// the microphone shows GBK: ASCII only
	}
}

// Block 0x09: the side keys' short press, as the radio's own side key list numbers them (44 Zone Up, 45 Zone Down,
// 17 Main Ch Switch, 16 Monitor; 0 none), the long press left none; then the microphone's speaker level (0-4) and its
// microphone level (0-16), which it gives its module at the end of the start-up check: 0 is a silent microphone
#define BT01_SIDE_P1	44u
#define BT01_SIDE_P2	45u
#define BT01_SIDE_P3	17u	// Main Ch Switch: the dual watch band PTT talks on (the mic's band key)
#define BT01_SPK_LEVEL	2u
#define BT01_MIC_LEVEL	16u

// The data length of settings block sel (id 4), 0 for one that is only 04 sel
static inline uint8_t bt01_block_len(uint8_t sel)
{
	static const uint8_t len[0x5F] = {
		[0x02] = 0x1E, [0x05] = 0x60, [0x06] = 0x60, [0x07] = 0x24, [0x09] = 0xA0, [0x0A] = 0x80,
		[0x0B] = 0x80, [0x0C] = 0x21, [0x0D] = 0x78, [0x0E] = 0x8E, [0x10] = 0x3D, [0x11] = 0x40,
		[0x12] = 0x20, [0x13] = 0x0E, [0x14] = 0x20, [0x15] = 0x20, [0x16] = 0x64, [0x17] = 0x64,
		[0x18] = 0x64, [0x19] = 0x64, [0x1A] = 0x64, [0x1B] = 0x41, [0x1C] = 0x74, [0x1D] = 0x0F,
		[0x1E] = 0x16, [0x1F] = 0x6A, [0x20] = 0x51, [0x21] = 0x11, [0x22] = 0x90, [0x23] = 0x90,
		[0x24] = 0x20, [0x25] = 0x11, [0x26] = 0xA9, [0x27] = 0x65, [0x28] = 0x20, [0x29] = 0x22,
		[0x2A] = 0x22, [0x2B] = 0x20, [0x2C] = 0x75, [0x2D] = 0x75, [0x2E] = 0x11, [0x30] = 0x20,
		[0x31] = 0x20, [0x32] = 0x20, [0x33] = 0x20, [0x34] = 0x20, [0x35] = 0x20, [0x36] = 0x11,
		[0x37] = 0x64, [0x38] = 0x64, [0x39] = 0x64, [0x3A] = 0x11, [0x3B] = 0x12, [0x3C] = 0x64,
		[0x3D] = 0x31, [0x3E] = 0x34, [0x3F] = 0x80, [0x40] = 0x80, [0x41] = 0x20, [0x42] = 0x74,
		[0x43] = 0x78, [0x44] = 0x20, [0x45] = 0x3C, [0x46] = 0x18, [0x47] = 0x20, [0x48] = 0x20,
		[0x49] = 0x20, [0x4A] = 0x84, [0x4B] = 0x84, [0x4C] = 0x03, [0x4D] = 0x1A, [0x4E] = 0x04,
		[0x4F] = 0x44, [0x50] = 0x02, [0x51] = 0x09, [0x52] = 0x5B, [0x53] = 0x22, [0x54] = 0x32,
		[0x59] = 0x38, [0x5A] = 0x0E, [0x5B] = 0x01, [0x5E] = 0x10,
	};
	return sel < sizeof(len) ? len[sel] : 0u;
}

// A channel record (blocks 0x2C, 0x2D): frequencies in BCD of 10 Hz, the mode, power, bandwidth (bit 4: 25 kHz) and
// offset direction, color code and slot, the name
static inline void bt01_channel(uint8_t *d, const hal_bt_mic_view_t *s)
{
	uint32_t rx = s->rx_10hz, tx = s->tx_10hz;
	bt01_bcd(d, rx);
	bt01_bcd(d + 4, tx > rx ? tx - rx : rx - tx);
	uint8_t dir = tx == rx ? 0u : tx > rx ? 1u : 2u;
	d[8] = (uint8_t)((s->mode == RADIO_MODE_FM ? 0u : 1u) | (uint8_t)((s->power & 3u) << 2) | (s->wide ? 0x10u : 0u) |
			 (uint8_t)(dir << 6));
	d[0x20] = s->cc;
	d[0x21] = s->ts == 2u ? 1u : 0u;
	bt01_text(d + 0x23, s->name, HAL_BT_MIC_NAME);
	uint8_t at = s->pos != 0u ? (uint8_t)(s->pos - 1u) : 0u;
	d[0x44] = s->pos;	// the channel's number, 1-based, most significant byte first (d[0x43], 0)
	d[0x45] = at;		// its place in the zone, and the zone's entry there (16 bits, d[0x46] 0)
	d[0x47] = at;
	bt01_text(d + 0x4D, s->name, HAL_BT_MIC_NAME);	// the microphone reads the rest of the tail after a step
}

// The other band's channel record in a dual watch (hal_bt_mic_view_t.other): what the radio's pane shows of it
static inline void bt01_channel_other(uint8_t *d, const hal_bt_mic_side_t *o)
{
	bt01_bcd(d, o->rx_10hz);
	d[8] = (uint8_t)((o->mode == RADIO_MODE_FM ? 0u : 1u) | (o->wide ? 0x10u : 0u));
	bt01_text(d + 0x23, o->name, HAL_BT_MIC_NAME);
	d[0x43] = (uint8_t)(o->number >> 8);
	d[0x44] = (uint8_t)o->number;
	bt01_text(d + 0x4D, o->name, HAL_BT_MIC_NAME);
}

// The record of band b (0 A: blocks 0x29, 0x2C; 1 B: 0x2A, 0x2D) is the view's own: the selected band, or either one
// outside a dual watch
static inline bool bt01_own_band(const hal_bt_mic_view_t *v, uint8_t b)
{
	return !v->dual || v->side == b;
}

// The local date and time from a GPS date (ddmmyy) and UTC (hhmmss) moved by tz_min minutes, into c: hour, minute,
// second, 0, the year little-endian, month, day (the clock's data, block 0x51)
static inline __attribute__((always_inline)) void bt01_local(uint8_t c[8], uint32_t date_ddmmyy, uint32_t utc_hms, int32_t tz_min)
{
	static const uint8_t mdays[12] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
	int32_t d = (int32_t)(date_ddmmyy / 10000u), mo = (int32_t)(date_ddmmyy / 100u % 100u);
	int32_t y = 2000 + (int32_t)(date_ddmmyy % 100u);
	int32_t mins = (int32_t)(utc_hms / 10000u) * 60 + (int32_t)(utc_hms / 100u % 100u) + tz_min;
	if (mo < 1 || mo > 12) {
		mo = 1;
	}
	while (mins < 0) {			// back a day
		mins += 1440;
		if (--d < 1) {
			if (--mo < 1) {
				mo = 12;
				y--;
			}
			d = mdays[mo - 1] + (mo == 2 && (y % 4) == 0);
		}
	}
	while (mins >= 1440) {			// on a day
		mins -= 1440;
		if (++d > mdays[mo - 1] + (mo == 2 && (y % 4) == 0)) {
			d = 1;
			if (++mo > 12) {
				mo = 1;
				y++;
			}
		}
	}
	c[0] = (uint8_t)(mins / 60);
	c[1] = (uint8_t)(mins % 60);
	c[2] = (uint8_t)(utc_hms % 100u);
	c[3] = 0;
	c[4] = (uint8_t)(y & 0xFF);
	c[5] = (uint8_t)(y >> 8);
	c[6] = (uint8_t)mo;
	c[7] = (uint8_t)d;
}

static inline bool bt01_has_time(const hal_bt_mic_fix_t *f)
{
	return f->date != 0u && f->utc_hms != 0xFFFFFFFFu;
}

// v in decimal, at least digits long, at o: past its end. No array and no call: it runs in the key scan's deepest
// frame (a payload's buffer is on that stack)
static inline __attribute__((always_inline)) char *bt01_put_u(char *o, uint32_t v, uint8_t digits)
{
	uint8_t n = 1;
	for (uint32_t t = v / 10u; t != 0u; t /= 10u) {
		n++;
	}
	n = n < digits ? digits : n;
	for (uint8_t i = n; i != 0u; i--) {
		o[i - 1u] = (char)('0' + v % 10u);
		v /= 10u;
	}
	return o + n;
}

// Degrees (1e-7) as "30.716093N"
static inline __attribute__((always_inline)) void bt01_put_deg(char *o, int32_t v, uint8_t deg_digits, char pos,
								char neg)
{
	uint32_t a = v < 0 ? (uint32_t)(-(int64_t)v) : (uint32_t)v;
	a = (a + 5u) / 10u;	// 1e-6
	o = bt01_put_u(o, a / 1000000u, deg_digits);
	*o++ = '.';
	o = bt01_put_u(o, a % 1000000u, 6u);
	*o = v < 0 ? neg : pos;
}

// The GPS page (block 0x52, 0x5B bytes after 04 52): zero-padded ASCII fields the microphone shows as they are.
// Latitude at 0 ("30.716093N"), longitude at 15 ("097.939455W"), speed at 30 ("V:12.4mph"), altitude at 55
// ("H:970ft"), local date at 65 ("yy-mm-dd") and time at 75 ("hh:mm:ss"). Blank without a position. The local date
// and time go through d + 65 as scratch first (bt01_local's 8 bytes), so no array of its own
static inline __attribute__((always_inline)) void bt01_gps_page(uint8_t *d, const hal_bt_mic_fix_t *f)
{
	if ((f->gps & HAL_BT_MIC_GPS_FIX) == 0u) {
		return;
	}
	bt01_put_deg((char *)d, f->lat, 2u, 'N', 'S');
	bt01_put_deg((char *)d + 15, f->lon, 3u, 'E', 'W');
	if (f->speed_kmh != 0xFFFFu) {
		uint32_t t = ((uint32_t)f->speed_kmh * 6214u + 500u) / 1000u;	// tenths of a mph
		char *o = (char *)d + 30;
		*o++ = 'V';
		*o++ = ':';
		o = bt01_put_u(o, t / 10u, 1u);
		*o++ = '.';
		o = bt01_put_u(o, t % 10u, 1u);
		memcpy(o, "mph", 3);
	}
	if (f->alt_m != INT32_MIN) {
		int32_t m = f->alt_m < -100000 ? -100000 : f->alt_m > 100000 ? 100000 : f->alt_m;	// 32-bit math
		int32_t ft = (m * 3281 + (m < 0 ? -500 : 500)) / 1000;
		char *o = (char *)d + 55;
		*o++ = 'H';
		*o++ = ':';
		if (ft < 0) {
			*o++ = '-';
			ft = -ft;
		}
		o = bt01_put_u(o, (uint32_t)(ft > 99999 ? 99999 : ft), 1u);
		memcpy(o, "ft", 2);
	}
	if (bt01_has_time(f)) {
		uint8_t *c = d + 83;	// past the time's 8 characters: scratch, cleared after
		bt01_local(c, f->date, f->utc_hms, f->tz_min);
		uint8_t hh = c[0], mm = c[1], ss = c[2], yy = (uint8_t)((uint32_t)(c[4] | c[5] << 8) % 100u), mo = c[6], dd = c[7];
		memset(c, 0, 8);
		char *o = (char *)d + 65;
		o = bt01_put_u(o, yy, 2u);
		*o++ = '-';
		o = bt01_put_u(o, mo, 2u);
		*o++ = '-';
		(void)bt01_put_u(o, dd, 2u);
		o = (char *)d + 75;
		o = bt01_put_u(o, hh, 2u);
		*o++ = ':';
		o = bt01_put_u(o, mm, 2u);
		*o++ = ':';
		(void)bt01_put_u(o, ss, 2u);
	}
}

// The status byte 3's GPS bits from the radio's (HAL_BT_MIC_GPS_*)
static inline uint8_t bt01_st_gps(const hal_bt_mic_fix_t *f)
{
	return (uint8_t)(((f->gps & HAL_BT_MIC_GPS_ON) != 0u ? BT01_ST_GPS_ON : 0u) |
			 ((f->gps & HAL_BT_MIC_GPS_FIX) != 0u ? BT01_ST_GPS_FIX : 0u));
}

// What the status says of the radio, one byte: BT01_ST_*, no two the same bit. RadioFoundry's microphone gets the TX and GPS
// bits only; any other also which band is selected and whether its audio is open. A stock one plays nothing without the
// open bit and blocks PTT with it, so never while transmitting
static inline uint8_t bt01_state(const bt01_t *m, const hal_bt_mic_view_t *v, const hal_bt_mic_fix_t *f)
{
	uint8_t s = (uint8_t)((v->call == HAL_BT_MIC_TX ? BT01_ST_TX : 0u) | bt01_st_gps(f));
	if (!m->own) {
		s |= v->dual && v->side ? BT01_ST_BAND_B : 0u;
		s |= v->call == HAL_BT_MIC_RX || (v->call == HAL_BT_MIC_IDLE && m->spk) ? BT01_ST_OPEN : 0u;
	}
	return s;
}

// The status (5A) data, 14 zeroed bytes
static inline void bt01_status(uint8_t *d, const bt01_t *m, const hal_bt_mic_view_t *v, const hal_bt_mic_fix_t *f)
{
	uint8_t s = bt01_state(m, v, f);
	d[2] = (uint8_t)(s & (BT01_ST_TX | BT01_ST_GPS_ON | BT01_ST_GPS_FIX));
	if (!m->own) {
		d[3] = (uint8_t)(s & BT01_ST_BAND_B);
		d[4] = (uint8_t)(s & BT01_ST_OPEN);
		d[5] = 0xFF;
		d[6] = (s & BT01_ST_TX) != 0u ? 0x86u : 0x8Au;	// as a stock radio sends, transmitting or not
	}
}

// One page of a zone's member list after its page byte: per entries of 16 bits, little-endian, 0xFFFF empty. The
// channels are numbered by their place in the zone (0-based), so entry i is i. Inlined: no frame of its own on the key
// scan's stack
static inline __attribute__((always_inline)) void bt01_members(uint8_t *d, uint8_t page, uint8_t per, uint8_t size)
{
	d[0] = page;
	memset(d + 1, 0xFF, per * 2u);
	for (uint16_t i = (uint16_t)(page * per); i < size && i < (page + 1u) * per; i++) {
		d[1u + (i % per) * 2u] = (uint8_t)i;
		d[2u + (i % per) * 2u] = 0;
	}
}
// Settings block sel into d (bt01_block_len bytes, zeroed by the caller): the radio's state where the microphone
// shows it, the rest left 0 (the microphone's own defaults)
// page, arg: the request's first two arguments; z: another zone's name and size (bt01_ask_zone)
static inline void bt01_block_data(uint8_t sel, uint8_t page, uint8_t arg, uint8_t *d, const hal_bt_mic_view_t *v,
				   const char *ver, const bt01_zone_t *z, const hal_bt_mic_fix_t *f, const bt01_t *m)
{
	const hal_bt_mic_view_t *s = v;
	uint16_t ch = s->pos != 0u ? (uint16_t)(s->pos - 1u) : 0u;
	uint8_t size = s->zone_size;
	const char *zname = s->zone_name;
	if ((sel == 0x2Bu || sel == 0x27u) && page != s->zone) {
		size = z->index == page ? z->size : 0u;
		zname = z->name;	// all NUL for no such zone
	}
	if (sel == 0x2Bu) {
		bt01_text(d, zname, HAL_BT_MIC_NAME);
	}
	switch (sel) {
	case 0x02:
		bt01_text(d, ver, 0x1E);
		break;
	case 0x05:	// settings A 0x00..0x5F
		d[0x17] = v->zone;	// the zone of side A and of side B
		d[0x18] = v->zone;
		d[0x1D] = v->backlight;
		d[0x23] = (uint8_t)(v->dual ? v->side : 0u);	// the main band: B when the dual watch talks on B
		d[0x24] = 1;	// both sides shown
		break;
	case 0x06:	// settings A 0x60..0xBF
		d[0xA4 - 0x60] = 1;	// Bluetooth on
		d[0xA9 - 0x60] = HAL_BT_GAIN_DEFAULT;
		d[0xAA - 0x60] = HAL_BT_GAIN_DEFAULT;
		break;
	case 0x09:	// the side keys and levels (163 bytes whole)
		d[63] = BT01_SIDE_P1;
		d[64] = BT01_SIDE_P2;
		d[65] = BT01_SIDE_P3;
		d[69] = BT01_SPK_LEVEL;
		d[70] = BT01_MIC_LEVEL;
		break;
	case 0x11:	// which zones exist (none hidden)
		for (uint16_t i = 0; i < s->zones && i < 0x100u; i++) {
			d[i / 8u] |= (uint8_t)(1u << (i % 8u));
		}
		break;
	case 0x16:	// which channels exist, 800 a block: the zone's, numbered by their place in it
		for (uint16_t c = 0; c < s->zone_size; c++) {
			d[c / 8u] |= (uint8_t)(1u << (c % 8u));
		}
		break;
	case 0x1B:	// the radio's state: the number of zones (the microphone's zone list)
		d[0x22] = s->zones;
		break;
	case 0x26:
		if (page == BT01_GOTO || page == BT01_FIND) {
			// typed entry: the entry at a position, or the position of a channel number (1-based), 16 bits most
			// significant first, 0xFFFF none
			uint16_t r = page == BT01_GOTO ? (arg < size ? arg : 0xFFFFu) : (arg != 0u && arg <= size ? arg - 1u : 0xFFFFu);
			d[0] = page;
			d[1] = (uint8_t)(r >> 8);
			d[2] = (uint8_t)r;
		} else {
			// pages 0-2 side A, 5-7 side B, 84 entries each: both sides show the zone in use
			bt01_members(d, page % 5u, 84u, page % 5u < 3u ? size : 0u);
			d[0] = page;
		}
		break;
	case 0x27:	// any zone's member list by its index, page arg of 50 entries
		bt01_members(d, arg, 50u, arg < 5u ? size : 0u);
		break;
	case 0x29:
	case 0x2A:	// the zone: its name, its index, the channel's place in it
		if (bt01_own_band(v, sel == 0x2Au)) {
			bt01_text(d, s->zone_name, HAL_BT_MIC_NAME);
			d[0x21] = (uint8_t)ch;
		} else {
			bt01_text(d, v->other.zone_name, HAL_BT_MIC_NAME);	// its place in that zone isn't kept
		}
		d[0x20] = s->zone;
		break;
	case 0x50:	// the channel's place in the zone, side A and B
		d[0] = bt01_own_band(v, 0) ? (uint8_t)ch : 0u;
		d[1] = bt01_own_band(v, 1) ? (uint8_t)ch : 0u;
		break;
	case 0x2C:
	case 0x2D:
		if (bt01_own_band(v, sel == 0x2Du)) {
			bt01_channel(d, v);
		} else {
			bt01_channel_other(d, &v->other);
		}
		break;
	case 0x51:	// the clock, in local time: the microphone asks every 18 s and after each call
		if (bt01_has_time(f)) {
			bt01_local(d, f->date, f->utc_hms, f->tz_min);
		}
		break;
	case 0x52:
		bt01_gps_page(d, f);
		break;
	case 0x5A:	// the status, as the push's bytes 1 on
		bt01_status(d, m, v, f);
		break;
	default:
		break;
	}
}

// The call push (0x5E) data, 16 bytes: TX, the call type, the color code, the IDs in BCD
static inline void bt01_call_data(uint8_t *d, const hal_bt_mic_view_t *v, bool stock)
{
	if (stock) {
		d[1] = 0x60;
	}
	if (v->mode == RADIO_MODE_FM) {
		return;
	}
	d[2] = (uint8_t)((v->call == HAL_BT_MIC_TX ? 1u : 0u) | (v->group ? 0u : 2u));
	d[5] = v->cc;
	d[6] = v->cc;
	if (v->call != HAL_BT_MIC_IDLE) {
		bt01_bcd(d + 7, v->src);
		d[11] = v->group ? 0u : 1u;
		bt01_bcd(d + 12, v->dst);
	}
	if (stock) {
		d[0] = v->call == HAL_BT_MIC_TX ? 2u : v->call == HAL_BT_MIC_RX ? 1u : 0u;
		if (v->call != HAL_BT_MIC_IDLE) {
			d[11] = v->ts == 2u ? 1u : 0u;	// the slot
			if (v->group) {
				bt01_bcd(d + 7, v->dst);	// the talkgroup in both: how it tells a group call
			}
		}
	}
}

// What goes next to a stock microphone (BT01_P_*, or 0 for the call message *call), from all that is owed:
// - the status first when it says something new: until then the microphone plays nothing, or blocks PTT
// - then the call: 5E, 58, 59. Its end: the 59 if it still waits, 5C, 5E idle
// - then the status once more, so a lost one doesn't stay (bench: the call screen goes with the idle status last), and
//   the zone and channel records, so a call ends on the channel it was on
static inline uint8_t bt01_stock_push(const bt01_t *m, const hal_bt_mic_view_t *v, uint8_t state, uint8_t *call)
{
	bool in_call = bt01_in_call(v);
	if (m->told != state) {
		return BT01_P_STATUS;
	}
	if (!in_call && (m->call_due & BT01_C_LOG) != 0u) {
		*call = BT01_C_LOG;
	} else if ((m->call_due & (BT01_C_END | BT01_C_IDLE)) != 0u) {
		*call = (m->call_due & BT01_C_END) != 0u ? BT01_C_END : BT01_C_IDLE;
	} else if ((m->due & BT01_P_CALL) != 0u) {
		return BT01_P_CALL;
	} else {
		*call = (m->call_due & BT01_C_TALKER) != 0u ? BT01_C_TALKER : m->call_due;
	}
	return *call != 0u ? 0u : (uint8_t)(m->due & (uint8_t)-m->due);
}

// A stock microphone's call message what (BT01_C_*) into out, without the sum: its length
static inline uint16_t bt01_call_next(bt01_t *m, const hal_bt_mic_view_t *v, uint8_t what, uint8_t *out)
{
	m->call_due = (uint8_t)(m->call_due & ~what & 15u);
	memset(out, 0, BT01_TALKER_LEN);
	if (what == BT01_C_END) {
		if (!bt01_in_call(v)) {
			m->call_due = (uint8_t)((m->call_due | BT01_C_IDLE) & 15u);
		}	// else the next call's push says it
		out[0] = BT01_ID_SCREEN;
		out[1] = 0x03;
		out[2] = 0x01;
		return 11;
	}
	if (what == BT01_C_IDLE) {
		m->due = (uint8_t)(m->due & ~BT01_P_CALL);
		out[0] = BT01_ID_CALL;
		out[2] = 0x60;
		return 17;
	}
	bool tx = v->call == HAL_BT_MIC_TX;
	if (what == BT01_C_TALKER) {
		out[0] = BT01_ID_TALKER;
		out[1] = tx ? 0x81u : 0u;
		bt01_bcd(out + 6, tx ? v->dst : v->src);	// the other party
		return BT01_TALKER_LEN;
	}
	out[0] = BT01_ID_LOG;
	bt01_bcd(out + 2, v->dst);
	bt01_bcd(out + 24, v->src);
	out[55] = ++m->log_count;
	return BT01_LOG_LEN;
}

// 04 sel and its data into out, without the sum: its length
static inline uint16_t bt01_block(uint8_t *out, uint8_t sel, uint8_t page, uint8_t arg, const hal_bt_mic_view_t *v,
				  const char *ver, const bt01_zone_t *z, const hal_bt_mic_fix_t *f, const bt01_t *m)
{
	uint8_t k = bt01_block_len(sel);
	out[0] = BT01_ID_BLOCK;
	out[1] = sel;
	memset(out + 2, 0, k);
	bt01_block_data(sel, page, arg, out + 2, v, ver, z, f, m);
	return (uint16_t)(2u + k);
}

// The core took the microphone's zone pick (HAL_BT_MIC_SET_ZONE): the zone and channel answers wait until the view
// shows the new zone, else the microphone's popup names the old one
static inline void bt01_zone_picked(bt01_t *m, uint8_t zone, const hal_bt_mic_view_t *v, uint32_t now)
{
	m->zone_to = zone != v->zone ? zone : 0xFFu;
	m->zone_at = (uint8_t)(now >> 4);
}

// A new view: a picked zone it shows is no longer waited for
static inline void bt01_zone_shown(bt01_t *m, const hal_bt_mic_view_t *v)
{
	if (m->zone_to == v->zone) {
		m->zone_to = 0xFFu;
	}
}

// The zone the microphone asks about that the core must look up first (its name or members, bt01_zone_t), else
// BT01_NO_ZONE. The answer waits until then
static inline uint8_t bt01_ask_zone(const bt01_t *m, const hal_bt_mic_view_t *v, const bt01_zone_t *z)
{
	bool other = (m->block == 0x2Bu || m->block == 0x27u) && m->page != v->zone;
	return other && z->index != m->page ? m->page : BT01_NO_ZONE;
}

// The next payload for the microphone into out (BT01_OUT bytes, its sum included): its length, 0 for nothing now
// z: another zone's name and size, for the microphone's zone list; f: the radio's position and time
static inline uint16_t bt01_next(bt01_t *m, const hal_bt_mic_view_t *v, const char *ver, const bt01_zone_t *z,
				 const hal_bt_mic_fix_t *f, uint32_t now, uint8_t *out)
{
	uint16_t n = 0;
	uint8_t sel = BT01_NO_BLOCK, page = 0, arg = 0;	// a block to send, answered or pushed (one call: the input task's stack)
	if (m->ack_due) {
		out[0] = BT01_ID_ACK;
		out[1] = m->ack_id;
		out[2] = m->ack_arg != BT01_ARG_TX ? m->ack_arg : v->call == HAL_BT_MIC_TX ? 1u : 0u;
		out[3] = m->ack_arg2;
		n = 4;
		m->ack_due = false;
	} else if (bt01_ask_zone(m, v, z) != BT01_NO_ZONE) {
		return 0;	// the core looks the zone up (the microphone sends one request at a time)
	} else if (m->zone_to != 0xFFu && (m->block == 0x29u || m->block == 0x2Au || m->block == 0x2Cu ||
					    m->block == 0x2Du || m->block == 0x26u || m->block == 0x50u)) {
		return 0;	// a zone pick the radio doesn't show yet
	} else if (m->block != BT01_NO_BLOCK) {
		sel = m->block;
		page = m->page;
		arg = m->arg;
		m->block = BT01_NO_BLOCK;
	} else if (m->linked && (m->due & BT01_P_POWER) != 0u) {
		m->due = (uint8_t)(m->due & ~BT01_P_POWER);
		out[0] = BT01_ID_POWER;
		out[1] = 1u;
		n = 2;
	} else if (m->linked && (m->due & BT01_P_SPK) != 0u) {
		m->due = (uint8_t)(m->due & ~BT01_P_SPK);
		out[0] = BT01_ID_SPK;
		out[1] = m->spk ? 1u : 0u;
		n = 2;
	} else if ((m->due & BT01_P_LEAVE) != 0u) {
		m->due = 0;
		out[0] = BT01_ID_LEAVE;
		n = 1;
	} else if (m->linked && m->checked && (m->due | m->call_due) != 0u) {
		if ((uint16_t)((uint16_t)now - m->sent_ms) < BT01_PUSH_GAP_MS) {
			return 0;
		}
		uint8_t push = (uint8_t)(m->due & (uint8_t)-m->due), call = 0;	// the lowest owed
		if (m->stock) {
			push = bt01_stock_push(m, v, bt01_state(m, v, f), &call);
		}
		m->due = (uint8_t)(m->due & ~push);
		if (push == BT01_P_CALL && v->mode == RADIO_MODE_FM) {
			// A stock radio sends no call push on FM, only the status; with one the microphone sends hiss and no
			// voice over Bluetooth (bench: 0 of 5 presses with voice with it, 5 of 5 without)
			return 0;
		}
		if (push == BT01_P_ZONE || push == BT01_P_CHANNEL) {
			// a block push like the answer to 04 sel: zone 0x29 then 0x26 pages 0-2; channel 0x2C then 0x50. In a
			// dual watch band B's records go too (0x2A, 0x2D), the selected band's first
			static const uint8_t zseq[] = { 0x29, 0x26, 0x26, 0x26, 0x2A }, chan[] = { 0x2C, 0x2D, 0x50 };
			static const uint8_t zseq_b[] = { 0x2A, 0x26, 0x26, 0x26, 0x29 }, chan_b[] = { 0x2D, 0x2C, 0x50 };
			static const uint8_t chan1[] = { 0x2C, 0x50 };
			bool zp = push == BT01_P_ZONE;
			const uint8_t *seq = !v->dual ? (zp ? zseq : chan1) : v->side ? (zp ? zseq_b : chan_b) : (zp ? zseq : chan);
			uint8_t len = zp ? (uint8_t)(v->dual ? 5u : 4u) : (uint8_t)(v->dual ? 3u : 2u);
			uint8_t i = m->step < len ? m->step : 0u;
			sel = seq[i];
			page = (uint8_t)(i != 0u ? i - 1u : 0u);
			if (i + 1u < len) {
				m->step = (uint8_t)(i + 1u);
				m->due |= push;	// its next block goes after the gap
			} else {
				m->step = 0;
			}
		} else if (push == 0u) {
			n = bt01_call_next(m, v, call, out);
		} else if (push == BT01_P_CALL) {
			out[0] = BT01_ID_CALL;
			memset(out + 1, 0, 16);
			bt01_call_data(out + 1, v, m->stock);
			n = 17;
		} else if (push == BT01_P_STATUS) {
			out[0] = BT01_ID_STATUS;
			memset(out + 1, 0, 14);
			bt01_status(out + 1, m, v, f);
			n = 15;
			m->told = bt01_state(m, v, f);
			if (m->again) {
				m->again = false;
				m->due |= BT01_P_STATUS;	// after the gap
			}
		} else {
			out[0] = BT01_ID_SCREEN;
			memset(out + 1, 0, 10);
			out[10] = BT01_HOME;
			n = 11;
		}
	}
	if (sel != BT01_NO_BLOCK) {
		n = bt01_block(out, sel, page, arg, v, ver, z, f, m);
		if (sel == 0x2Cu || sel == 0x2Du) {
			m->go_wait = false;	// the channel record: a step after this is a new one
		}
	}
	if (n != 0u) {
		out[n] = bt01_sum(out, n);
		n++;
		m->sent_ms = (uint16_t)now;
	}
	return n;
}

static inline uint8_t bt01_digits(char *out, uint8_t k, uint16_t n)
{
	out[k++] = (char)('0' + n / 100u);
	out[k++] = (char)('0' + n / 10u % 10u);
	out[k++] = (char)('0' + n % 10u);
	return k;
}

// The cable's header for an n-byte payload, CR LF included (15 bytes)
static inline uint8_t bt01_cable_head(char out[BT01_HEAD], uint16_t n)
{
	memcpy(out, "+ADATA:00,", 10);
	uint8_t k = bt01_digits(out, 10u, n);
	out[k++] = '\r';
	out[k++] = '\n';
	return k;
}

// One cable byte. True when a payload is whole: its first bytes in c->keep, its length in c->len (until the next byte)
static inline bool bt01_cable_byte(bt01_cable_t *c, uint8_t b)
{
	static const char head[] = "+ADATA:";
	if (c->len != 0u) {
		if (c->k < BT01_KEEP) {
			c->keep[c->k] = b;
		}
		if (++c->k < c->len) {
			return false;
		}
		c->k = 0;
		return true;	// the caller reads keep and len, then the next byte starts a header
	}
	if (c->k < 7u) {
		if (b != (uint8_t)head[c->k]) {
			c->k = b == '+' ? 1u : 0u;	// trailing CR LF and noise
			return false;
		}
		c->k++;
		c->keep[0] = 0;	// the length so far, while in the header
		c->keep[1] = 0;	// digits after the comma
		c->keep[2] = 0;	// the comma seen
		return false;
	}
	if (b == '\n') {
		uint16_t n = (uint16_t)(c->keep[0] | (c->keep[3] << 8));
		c->k = 0;
		if (c->keep[2] != 0u && c->keep[1] > 0u && n > 0u) {
			c->len = n;
		}
		return false;
	}
	if (++c->k > BT01_IDLE_RESET) {
		c->k = 0;
	} else if (b == ',') {
		c->keep[2] = 1;
		c->keep[0] = 0;
		c->keep[3] = 0;
	} else if (b >= '0' && b <= '9' && c->keep[2] != 0u && c->keep[1] < 3u) {
		uint16_t n = (uint16_t)((c->keep[0] | (c->keep[3] << 8)) * 10u + (uint16_t)(b - '0'));
		c->keep[0] = (uint8_t)n;
		c->keep[3] = (uint8_t)(n >> 8);
		c->keep[1]++;
	}
	return false;
}

// The payload bt01_cable_byte just finished: to the session, and the assembler back to a header
static inline void bt01_cable_take(bt01_cable_t *c, bt01_t *m)
{
	uint16_t len = c->len;
	c->len = 0;
	bt01_payload(m, c->keep, len < BT01_KEEP ? len : BT01_KEEP, len);
}

#endif
