// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// A Bluetooth module's command set (docs/spec/bluetooth.md 1): what the device layer (bt_dev.c) needs from the module
// it doesn't know. One per module type, in its own directory (drivers/bluetooth/cmd_<name>), built only for the boards
// that list that directory; a board's port names the one its module speaks (bt_port_t cmdset). The command set parses
// the module's bytes into the shared state (bt_state.h) and keeps the rest of its own: the session's steps, its request
// queue, its framing. Everything else (the core's hal_bt_t, the lock, the audio route, PTT and keys, the speaker
// microphone and the host stream over the data link) is the device layer's, the same for every module.
//
// Every call runs in the key scan's task under the port's lock, except byte and error (the UART's interrupt, or under
// the transport's lock) and ask (any task, under the port's lock).
#ifndef BT_CMDSET_H
#define BT_CMDSET_H

#include "bt_state.h"

#define BT_REPLY_MS		250u	// a command's answer, else the next goes (a session step: again)
#define BT_SEND_WAIT_MS		300u	// a data send's OK or ERR within this, else the next goes anyway
#define BT_HOLDOFF_MS		3000u	// quiet this long before the session acts (a reply keyed right after an over)

// The module's life (bt_session_t.state); a command set uses the states it needs
typedef enum {
	BT_S_PROBE,		// asking whether a module is there
	BT_S_CUT,		// supply off (a restart, or the user's off)
	BT_S_BOOT,		// supply on again, the module starting
	BT_S_ABSENT,		// no module
	BT_S_SETUP,		// the start-up commands
	BT_S_ON,
	BT_S_OFF,
	BT_S_WAKE,		// the supply restored after a transmission: waiting for the module
	BT_S_HELLO,		// a wake-up the module (or a board in front of it) needs sent: waiting for its start
} bt_session_state_t;

typedef struct {
	uint8_t state;		// bt_session_state_t
	uint8_t step;		// the command set's step in that state
	uint8_t tries;		// sends of this step so far
	uint8_t mark;		// the parser's answer count at the send
	uint8_t readies;	// the module's own restarts already seen (a count the command set keeps)
	bool restarted;		// the session already restarted the module (once at most; diagnostics too)
	bool want_on;		// the user's setting
	bool sent;		// the step's command went out (it waits for the answer)
	bool helloed;		// the wake-up (BT_S_HELLO) went since the last supply on
	bool board;		// a board in front of the module answered the wake-up
	uint8_t steps;		// the set-up steps this module takes (bt_port_t steps), 0 all
	uint32_t t;		// when the state or the last send began
	uint32_t busy;		// the last time an audio path was live (bt_session_may)
} bt_session_t;

// What the device layer does now: send cmd (NULL: nothing; framed by the command set) and switch the supply (-1: leave
// it)
typedef struct {
	const char *cmd;
	int8_t supply;
} bt_do_t;

// Whether the session may act now: no audio path live (quiet, from the board) and none for BT_HOLDOFF_MS
static inline bool bt_session_may(bt_session_t *s, bool quiet, uint32_t now)
{
	if (!quiet) {
		s->busy = now;
		return false;
	}
	return now - s->busy >= BT_HOLDOFF_MS;
}

// The device layer didn't send the command the last tick returned (audio went live in between): it goes again later
static inline void bt_session_unsent(bt_session_t *s)
{
	if (s->tries > 0) {
		s->tries--;
	}
	s->sent = false;
}

static inline bool bt_session_on(const bt_session_t *s)
{
	return s->state == BT_S_ON;
}

static inline void bt_session_go(bt_session_t *s, bt_session_state_t st, uint8_t step, uint32_t now)
{
	s->state = (uint8_t)st;
	s->step = step;
	s->tries = 0;
	s->sent = false;
	s->t = now;
}

// A request queue: each request sets a bit (from any task), the sender takes the lowest one when its line goes out, so a
// request asked again before then is sent once
#define BT_CTL_LINE		48u	// the longest request line built: AT+LENAME="<20>" and CR LF

static inline void bt_ctl_ask(uint16_t *want, uint8_t what)
{
	__atomic_fetch_or(want, (uint16_t)(1u << what), __ATOMIC_RELEASE);
}

// The lowest request asked, taken off the queue; count when none
static inline unsigned bt_ctl_take(uint16_t *want, unsigned count)
{
	uint16_t w = __atomic_load_n(want, __ATOMIC_ACQUIRE);
	unsigned what = 0;
	while (what < count && (w & (1u << what)) == 0u) {
		what++;
	}
	if (what < count) {
		__atomic_fetch_and(want, (uint16_t)~(1u << what), __ATOMIC_ACQ_REL);
	}
	return what;
}

static inline uint8_t bt_ctl_put(char *out, uint8_t k, const char *s)
{
	size_t n = strlen(s);
	if (k + n > BT_CTL_LINE - 3u) {
		n = BT_CTL_LINE - 3u - k;
	}
	memcpy(out + k, s, n);
	return (uint8_t)(k + n);
}

static inline uint8_t bt_ctl_num(char *out, uint8_t k, uint8_t v)
{
	if (v >= 100u) {
		out[k++] = (char)('0' + v / 100u);
	}
	if (v >= 10u) {
		out[k++] = (char)('0' + v / 10u % 10u);
	}
	out[k++] = (char)('0' + v % 10u);
	return k;
}

// What the hands-free audio should be (BT_AUDIO_*): the radio transmitting from a device's microphone, or playing to its
// speaker; between the two the link stays open BT_AUDIO_HOLD_MS, so a reply right after an over doesn't wait for it
#define BT_AUDIO_LINK		0x01u
#define BT_AUDIO_SPK		0x02u
#define BT_AUDIO_MIC		0x04u
#define BT_AUDIO_HOLD_MS	5000u
enum { BT_RADIO_IDLE, BT_RADIO_RX, BT_RADIO_TX };
static inline uint8_t bt_audio_want(uint8_t radio, bool mic, bool spk, uint32_t idle_ms)
{
	if (radio == BT_RADIO_TX && mic) {
		return BT_AUDIO_LINK | BT_AUDIO_MIC;
	}
	if (radio == BT_RADIO_RX && spk) {
		return BT_AUDIO_LINK | BT_AUDIO_SPK;
	}
	return (mic || spk) && idle_ms < BT_AUDIO_HOLD_MS ? BT_AUDIO_LINK : 0u;
}

// One part of a send: a command, or a payload's header, bytes and trailer, sent from where each sits (no copy into a
// frame buffer)
typedef struct {
	const void *p;
	uint16_t n;
} bt_part_t;
#define BT_PARTS_MAX		3u
#define BT_SEND_MAX		255u	// a send's bytes, all parts together: one option board text frame

// What the user and the device layer ask of the module (bt_cmdset_t ask)
enum {
	BT_ASK_SEARCH,		// look for devices; the module's links end as it needs
	BT_ASK_PTT_SEARCH,	// look for a PTT button (Low Energy), which links by itself when found
	BT_ASK_CONNECT,		// link p
	BT_ASK_DISCONNECT,	// end p's link; NULL p: every link
	BT_ASK_NAME,		// set b->name, then read it back
	BT_ASK_PIN,		// set b->pin, then read it back
	BT_ASK_MIC_LEVEL,	// v: the hands-free microphone level in the module's range (bt_port_t mic_gains)
	BT_ASK_SPK_LEVEL,	// v: the speaker level
	BT_ASK_AUDIO,		// v: the hands-free audio the radio wants (BT_AUDIO_*), every poll while on
	BT_ASK_SET_UP,		// the session is on (again): what the command set asks then
};

// Where a peer's payload goes (bt_cmdset_t data_head)
enum {
	BT_TO_MIC,		// the speaker mic's link
	BT_TO_REPLY,		// where the last payload came from (the host stream)
};

// Whether a payload can go to the peer now (bt_cmdset_t data_ready)
enum {
	BT_DATA_OK,		// now
	BT_DATA_LATER,		// once the module is ready for it (the command set asks for that itself)
	BT_DATA_NONE,		// not on this link: the payload is dropped
};

// For the board's diagnostics (bt_dev_diag)
typedef struct {
	const char *state, *module, *board;
	uint32_t aprs, aprs_bad, restarts;
	uint32_t in, out, chunks, refused, drops;	// the host stream's bytes (CONFIG_BT_HOSTLINK)
} bt_diag_t;

typedef struct bt_cmdset {
	uint8_t lacks;			// what the module can't do (HAL_BT_CAP_*): the device layer answers false
	bool audio_by_module;		// the module opens its audio link itself: the route follows bt_t audio, not the
					// radio's audio
	const char *name_default[2];	// how the module's own name starts (the core names the module), NULL unknown
	const char *line_end;		// what ends a typed bring-up line (hal_bt_t at) before it is framed
	const char *reply_end;		// what follows a payload's bytes to BT_TO_REPLY, NULL nothing
	const char *mic_end;		// what follows every payload's bytes to BT_TO_MIC, NULL nothing
	// The state (b cleared, s cleared) at start; fitted: the board's detect line (true without one); steps: the
	// set-up steps the module takes (bt_port_t steps). Returns the supply as it is now: 1 on, -1 unknown
	int8_t (*init)(bt_session_t *s, bt_t *b, bool fitted, bool on, uint8_t steps, uint32_t now);
	void (*byte)(bt_t *b, uint8_t c);
	void (*error)(bt_t *b);			// NULL: bt_error
	void (*stall)(bt_t *b, uint32_t now);	// NULL: bt_stall
	bool (*ptt)(const bt_t *b);		// NULL: bt_ptt
	// The session, when it may act (bt_session_may): the user's setting (on) and what to do now. stored: the paired
	// list holds a device
	bt_do_t (*tick)(bt_session_t *s, bt_t *b, bool on, bool stored, uint32_t now);
	// While on, at most every BT_REPLY_MS or after an answer: the next request line into out (BT_CTL_LINE), 0 none.
	// audio_only: an audio path is live, so only the hands-free path's own switches go (BT_ASK_AUDIO); the rest wait
	uint8_t (*request)(bt_t *b, char *out, bool audio_only);
	// A command line's parts as the module takes them (BT_PARTS_MAX). NULL: the line as it is
	uint8_t (*frame)(bt_t *b, const char *line, uint16_t n, bt_part_t *parts);
	// A request (BT_ASK_*): false when the module can't
	bool (*ask)(bt_t *b, uint8_t what, const hal_bt_peer_t *p, uint8_t v);
	// Whether a payload can go to the peer now (BT_DATA_*), without side effects (asked every poll). NULL: always
	uint8_t (*data_ready)(const bt_t *b);
	// A payload of len bytes to the peer (to: BT_TO_*): its header into head (BT_DATA_HEAD), returns its length. NULL:
	// payloads go raw
	uint8_t (*data_head)(bt_t *b, uint8_t to, uint16_t len, char *head);
	void (*diag)(bt_diag_t *d);		// NULL: nothing more
} bt_cmdset_t;

#define BT_DATA_HEAD		17u	// the longest payload header

#endif
