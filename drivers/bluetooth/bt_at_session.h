// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The Bluetooth module's life on the radio side: find it, restart it once when it doesn't answer, set it up, and turn
// it on and off for the user's setting. Pure (no RTOS, no UART): the board calls bt_at_session_tick from its key scan
// with the parser's state (bt_at.h) and does what it returns, a command line to send and the module's supply to
// switch. The host tests run it.
//
// The module's supply and state may move the radio's audio levels (a module on the microphone line loads it), so the
// session acts only while no audio path is live and BT_AT_HOLDOFF_MS after the last time one was
// (bt_at_session_may), and the board checks again right before each send (bt_at_session_unsent when it can't). The
// user's off leaves the module alone: it stays powered and set up, the board just ignores it.
//
//   boot      BT_AT_BOOT_MS for the module to start (its +READY ends the wait early), at power-on and after a
//             restart
//   probe     BT_AT_PROBE every BT_AT_PROBE_MS, BT_AT_PROBES times; any line is the module (or the APRS board in
//             front of it). No line: the hello, then the probe once more. Still none: the supply goes off for
//             BT_AT_CUT_MS and on again, and after BT_AT_BOOT_MS the probe and the hello run once more (a module that
//             went deaf answers only after a restart). Still none: absent, for good (a model without the module)
//   hello     the APRS board stays silent until it gets BT_AT_BOARD_HELLO (measured on an AT-D578UVIII Plus, board
//             V106: nothing at any rate before it, then an ACK byte and +READY). Sent BT_AT_HELLOS times
//             BT_AT_HELLO_MS apart; its +READY within BT_AT_BOOT_MS is the board, so the set-up starts with AT+BTON
//   set-up    with the user's setting on: AT+BTON first when the APRS board is there (it switches the module on
//             itself), then the module's own set-up (bt_at_setup_steps); each command waits for its reply and is
//             sent again a few times without one, then the next follows anyway
//   on        PTT, keys and data. A +READY nobody asked for (the module restarted by itself) runs the set-up again
//   wake      the board cut the module's supply for a transmission and restored it after (bt_at_session_restored):
//             its +READY, or a version query BT_AT_WAKE_MS on that it answers, resumes the set-up at its role query
//             (BT_AT_STEP_RESUME), so a module already in the normal role isn't restarted. No answer: the restart
//             path (supply off and on, probe)
//   off       the user's setting off: the module's lines are ignored (no PTT, keys or links); nothing is sent and
//             the supply stays on. On again runs the set-up
#ifndef BT_AT_SESSION_H
#define BT_AT_SESSION_H

#include "bt_at.h"

#define BT_AT_PROBES		5u
#define BT_AT_PROBE_MS		200u
#define BT_AT_CUT_MS		400u	// supply off for a restart
#define BT_AT_BOOT_MS		1100u	// from supply on to a module that answers
#define BT_AT_REPLY_MS		250u	// a set-up command's reply, else it goes again
#define BT_AT_RESTART_MS	2500u	// AT+AGHF=0 restarts the module: its +READY
#define BT_AT_HOLDOFF_MS	3000u	// quiet this long before the session acts (a reply keyed right after an over)
#define BT_AT_WAKE_MS		3000u	// after a restored supply, the module's +READY within this, else it is asked
#define BT_AT_BOARD_HELLO	"\xEE\x01\x06"	// the APRS board's wake-up (binary, no line end)
#define BT_AT_HELLOS		3u
#define BT_AT_HELLO_MS		50u

typedef enum {
	BT_AT_S_PROBE,		// asking whether a module is there
	BT_AT_S_CUT,		// supply off for a restart
	BT_AT_S_BOOT,		// supply on again, the module starting
	BT_AT_S_ABSENT,		// nothing answered, a restart neither
	BT_AT_S_SETUP,		// the set-up commands
	BT_AT_S_ON,
	BT_AT_S_OFF,
	BT_AT_S_WAKE,		// the supply restored after a transmission: waiting for the module
	BT_AT_S_HELLO,		// the APRS board's wake-up sent: waiting for its +READY
} bt_at_state_t;

typedef struct {
	const char *cmd;	// the line, CR LF included
	uint8_t reply;		// bt_at_reply_t that ends the wait
	uint8_t tries;
	uint16_t wait_ms;
} bt_at_step_t;

// The module's set-up. The first queries read the module's PIN, its name and its link (bt_at.h keeps them). AGHF?
// asks the role; AGHF=0, sent only when the answer isn't 0 (or there was none), picks the normal role and restarts the
// module (+READY). AUTOCONN=1 reconnects the last device by itself; SPKEN=0 keeps the headset's speaker path off until
// audio is routed. These two have no query form the radio knows of, so they are sent again each time. The levels
// follow once the module is on (bt_at_ctl.h): their range is the module firmware's
#define BT_AT_SETUP_STEPS	7u
#define BT_AT_STEP_RESUME	3u	// AGHF?: where a module back from a supply cut picks up
#define BT_AT_STEP_ROLE		4u	// AGHF=0
static const bt_at_step_t bt_at_setup_steps[BT_AT_SETUP_STEPS] = {
	{ "AT+PIN?\r\n", BT_AT_R_PIN, 4, BT_AT_REPLY_MS },
	{ "AT+LENAME?\r\n", BT_AT_R_LENAME, 4, BT_AT_REPLY_MS },
	{ "AT+CONN?\r\n", BT_AT_R_CONN, 4, BT_AT_REPLY_MS },
	{ "AT+AGHF?\r\n", BT_AT_R_AGHF, 4, BT_AT_REPLY_MS },
	{ "AT+AGHF=0\r\n", BT_AT_R_READY, 1, BT_AT_RESTART_MS },
	{ "AT+AUTOCONN=1\r\n", BT_AT_R_OK, 2, BT_AT_REPLY_MS },
	{ "AT+SPKEN=0\r\n", BT_AT_R_OK, 2, BT_AT_REPLY_MS },
};
// The APRS board's own command: the module on behind it (the board may hold it off from before)
static const bt_at_step_t bt_at_board_on = { "AT+BTON\r\n", BT_AT_R_BTON, 10, BT_AT_PROBE_MS };
#define BT_AT_STEP_BOARD	0xFFu	// step: the board's command before the set-up
// After a restored supply without +READY: is the module there (a read, no state change)
static const bt_at_step_t bt_at_wake_ask = { BT_AT_PROBE, BT_AT_R_VER, 3, BT_AT_REPLY_MS };

typedef struct {
	uint8_t state;		// bt_at_state_t
	uint8_t step;		// the set-up step, or BT_AT_STEP_BOARD
	uint8_t tries;		// sends of this step or probe so far
	uint8_t mark;		// the parser's reply count at the send
	uint8_t readies;	// the parser's +READY count already seen
	bool restarted;		// the probe already restarted the module (once at most; diagnostics too)
	bool want_on;		// the user's setting
	bool sent;		// the step's command went out (it waits for the reply)
	uint8_t steps;		// the set-up steps this module takes, from the first (bt_at_session_steps)
	bool helloed;		// the hello went since the last supply on
	bool board;		// the APRS board answered the hello: AT+BTON before the set-up
	uint32_t t;		// when the state or the last send began
	uint32_t busy;		// the last time an audio path was live (bt_at_session_may)
} bt_at_session_t;

// What the board does now: send cmd (NULL: nothing) and switch the supply (-1: leave it)
typedef struct {
	const char *cmd;
	int8_t supply;
} bt_at_do_t;

static inline void bt_at_session_init(bt_at_session_t *s, bool on, uint32_t now)
{
	memset(s, 0, sizeof(*s));
	s->state = BT_AT_S_BOOT;	// the supply is on from power-on: give the module its start-up time first
	s->want_on = on;
	s->t = now;
	s->busy = now - BT_AT_HOLDOFF_MS;	// no hold-off at power-on: the probe's timing matters there
	s->steps = BT_AT_SETUP_STEPS;
}

// A module whose firmware takes only the first n set-up steps (through the role, BT_AT_STEP_ROLE + 1, at least): the
// rest aren't known to work there
static inline void bt_at_session_steps(bt_at_session_t *s, uint8_t n)
{
	s->steps = n < BT_AT_STEP_ROLE + 1u ? (uint8_t)(BT_AT_STEP_ROLE + 1u) : n > BT_AT_SETUP_STEPS ? BT_AT_SETUP_STEPS : n;
}

// Whether the session may act now: no audio path live (quiet, from the board) and none for BT_AT_HOLDOFF_MS
static inline bool bt_at_session_may(bt_at_session_t *s, bool quiet, uint32_t now)
{
	if (!quiet) {
		s->busy = now;
		return false;
	}
	return now - s->busy >= BT_AT_HOLDOFF_MS;
}

// The board didn't send the command the last tick returned (audio went live in between): it goes again later
static inline void bt_at_session_unsent(bt_at_session_t *s)
{
	if (s->tries > 0) {
		s->tries--;
	}
	s->sent = false;
}

// The board cut the module's supply for a transmission and has restored it: a module in use restarts
static inline void bt_at_session_restored(bt_at_session_t *s, uint32_t now)
{
	if (s->state == BT_AT_S_ON || s->state == BT_AT_S_SETUP || s->state == BT_AT_S_WAKE) {
		s->state = BT_AT_S_WAKE;
		s->step = 0;
		s->tries = 0;
		s->sent = false;
		s->t = now;
	}
}

static inline bool bt_at_session_on(const bt_at_session_t *s)
{
	return s->state == BT_AT_S_ON;
}

static inline void bt_at_session_go(bt_at_session_t *s, bt_at_state_t st, uint8_t step, uint32_t now)
{
	s->state = (uint8_t)st;
	s->step = step;
	s->tries = 0;
	s->sent = false;
	s->t = now;
}

// The module answered: on to the set-up or off, as the setting says
static inline void bt_at_session_found(bt_at_session_t *s, const bt_at_t *b, uint32_t now)
{
	s->readies = b->readies;
	if (s->want_on) {
		bt_at_session_go(s, BT_AT_S_SETUP, b->aprs_board || s->board ? BT_AT_STEP_BOARD : 0, now);
	} else {
		bt_at_session_go(s, BT_AT_S_OFF, 0, now);
	}
}

// The user's setting. Taken when the probe ends if it is still running
static inline void bt_at_session_enable(bt_at_session_t *s, const bt_at_t *b, bool on, uint32_t now)
{
	if (s->want_on == on) {
		return;
	}
	s->want_on = on;
	if (s->state == BT_AT_S_SETUP || s->state == BT_AT_S_ON || s->state == BT_AT_S_OFF ||
	    s->state == BT_AT_S_WAKE) {
		bt_at_session_found(s, b, now);
	}
}

enum { BT_AT_STEP_WAIT, BT_AT_STEP_ANSWERED, BT_AT_STEP_NO_ANSWER };

// A step of the set-up (or the board's command): send, wait for the reply, send again, give up
static inline uint8_t bt_at_session_step(bt_at_session_t *s, const bt_at_t *b, const bt_at_step_t *st, uint32_t now,
					 bt_at_do_t *d)
{
	if (s->sent && b->replies != s->mark &&
	    (b->reply == st->reply || (b->reply == BT_AT_R_ERR && st->reply != BT_AT_R_READY))) {
		return BT_AT_STEP_ANSWERED;	// an ERR too: the module has said no, asking again changes nothing
	}
	if (s->sent && now - s->t < st->wait_ms) {
		return BT_AT_STEP_WAIT;
	}
	if (s->tries >= st->tries) {
		return BT_AT_STEP_NO_ANSWER;
	}
	s->tries++;
	s->sent = true;
	s->mark = b->replies;
	s->t = now;
	d->cmd = st->cmd;
	return BT_AT_STEP_WAIT;
}

// Every key scan: what to do now
static inline bt_at_do_t bt_at_session_tick(bt_at_session_t *s, const bt_at_t *b, uint32_t now)
{
	bt_at_do_t d = { NULL, -1 };
	switch ((bt_at_state_t)s->state) {
	case BT_AT_S_PROBE:
		if (b->present) {
			bt_at_session_found(s, b, now);
			return bt_at_session_tick(s, b, now);
		}
		if (s->tries < BT_AT_PROBES) {
			if (s->tries == 0 || now - s->t >= BT_AT_PROBE_MS) {
				s->tries++;
				s->t = now;
				d.cmd = BT_AT_PROBE;
			}
		} else if (now - s->t >= BT_AT_PROBE_MS) {
			if (!s->helloed) {
				s->helloed = true;
				s->readies = b->readies;
				bt_at_session_go(s, BT_AT_S_HELLO, 0, now);
				return bt_at_session_tick(s, b, now);
			} else if (s->restarted) {
				bt_at_session_go(s, BT_AT_S_ABSENT, 0, now);
			} else {
				s->restarted = true;
				bt_at_session_go(s, BT_AT_S_CUT, 0, now);
				d.supply = 0;
			}
		}
		break;
	case BT_AT_S_HELLO:
		if (b->readies != s->readies) {
			s->board = true;	// its +READY: the board, holding the module off until AT+BTON
			bt_at_session_found(s, b, now);
			return bt_at_session_tick(s, b, now);
		}
		if (s->tries < BT_AT_HELLOS) {
			if (s->tries == 0 || now - s->t >= BT_AT_HELLO_MS) {
				s->tries++;
				s->t = now;
				d.cmd = BT_AT_BOARD_HELLO;
			}
		} else if (now - s->t >= BT_AT_BOOT_MS) {
			bt_at_session_go(s, BT_AT_S_PROBE, 0, now);
		}
		break;
	case BT_AT_S_CUT:
		if (now - s->t >= BT_AT_CUT_MS) {
			s->helloed = false;	// a board that restarts wants its hello again
			bt_at_session_go(s, BT_AT_S_BOOT, 0, now);
			d.supply = 1;
		}
		break;
	case BT_AT_S_BOOT:
		if (b->present && b->readies != s->readies) {
			bt_at_session_found(s, b, now);	// its +READY: no probe needed
		} else if (now - s->t >= BT_AT_BOOT_MS) {
			bt_at_session_go(s, BT_AT_S_PROBE, 0, now);
		}
		break;
	case BT_AT_S_ABSENT:
		break;
	case BT_AT_S_SETUP:
		if (s->step == BT_AT_STEP_BOARD) {
			if (bt_at_session_step(s, b, &bt_at_board_on, now, &d) != BT_AT_STEP_WAIT) {
				bt_at_session_go(s, BT_AT_S_SETUP, 0, now);
			}
		} else if (bt_at_session_step(s, b, &bt_at_setup_steps[s->step], now, &d) != BT_AT_STEP_WAIT) {
			uint8_t next = (uint8_t)(s->step + 1u);
			if (next == BT_AT_STEP_ROLE && bt_at_aghf(b) == 0) {
				next++;		// already the normal role: no restart
			}
			if (next < s->steps) {
				bt_at_session_go(s, BT_AT_S_SETUP, next, now);
			} else {
				bt_at_session_go(s, BT_AT_S_ON, 0, now);
			}
			s->readies = b->readies;	// AGHF=0's restart was asked for
		}
		break;
	case BT_AT_S_ON:
		if (b->readies != s->readies) {
			bt_at_session_found(s, b, now);	// restarted by itself: set it up again
		}
		break;
	case BT_AT_S_OFF:
		break;
	case BT_AT_S_WAKE:
		if (b->readies != s->readies) {
			s->readies = b->readies;	// it started again: the set-up from its role
			bt_at_session_go(s, BT_AT_S_SETUP, BT_AT_STEP_RESUME, now);
		} else if (s->step == 0) {
			if (now - s->t >= BT_AT_WAKE_MS) {
				bt_at_session_go(s, BT_AT_S_WAKE, 1, now);	// its +READY was missed, or never came
				return bt_at_session_tick(s, b, now);
			}
		} else {
			uint8_t r = bt_at_session_step(s, b, &bt_at_wake_ask, now, &d);
			if (r == BT_AT_STEP_ANSWERED) {
				bt_at_session_go(s, BT_AT_S_SETUP, BT_AT_STEP_RESUME, now);
			} else if (r == BT_AT_STEP_NO_ANSWER) {
				s->restarted = true;	// dead after the cut (or held off behind the board): restart it
				bt_at_session_go(s, BT_AT_S_CUT, 0, now);
				d.supply = 0;
			}
		}
		break;
	}
	return d;
}

#endif
