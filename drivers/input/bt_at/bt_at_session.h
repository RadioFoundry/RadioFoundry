// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The Bluetooth module's life on the radio side: find it, restart it once when it doesn't answer, set it up, and turn
// it on and off for the user's setting. Pure (no RTOS, no UART): the board calls bt_at_session_tick from its key scan
// with the parser's state (bt_at.h) and does what it returns, a command line to send and the module's supply to
// switch. The host tests run it.
//
//   boot      BT_AT_BOOT_MS for the module to start (its +READY ends the wait early), at power-on and after a
//             restart
//   probe     BT_AT_PROBE every BT_AT_PROBE_MS, BT_AT_PROBES times; any line is the module (or the APRS board in
//             front of it). No line: the supply goes off for BT_AT_CUT_MS and on again, and after BT_AT_BOOT_MS the
//             probe runs once more (a module that went deaf answers only after a restart). Still none: absent, for
//             good (a model without the module)
//   set-up    with the user's setting on: AT+BTON first when the APRS board is there (it switches the module on
//             itself), then the module's own set-up (bt_at_setup_steps); each command waits for its reply and is
//             sent again a few times without one, then the next follows anyway
//   on        PTT, keys and data. A +READY nobody asked for (the module restarted, e.g. after its supply was cut
//             for a transmission) runs the set-up again
//   off       the user's setting off: AT+BTOFF to the APRS board (its supply stays on: the board keeps working),
//             else the supply off
#ifndef BT_AT_SESSION_H
#define BT_AT_SESSION_H

#include "bt_at.h"

#define BT_AT_PROBES		5u
#define BT_AT_PROBE_MS		200u
#define BT_AT_CUT_MS		400u	// supply off for a restart
#define BT_AT_BOOT_MS		1100u	// from supply on to a module that answers
#define BT_AT_REPLY_MS		250u	// a set-up command's reply, else it goes again
#define BT_AT_RESTART_MS	2500u	// AT+AGHF=0 restarts the module: its +READY

typedef enum {
	BT_AT_S_PROBE,		// asking whether a module is there
	BT_AT_S_CUT,		// supply off for a restart
	BT_AT_S_BOOT,		// supply on again, the module starting
	BT_AT_S_ABSENT,		// nothing answered, a restart neither
	BT_AT_S_SETUP,		// the set-up commands
	BT_AT_S_ON,
	BT_AT_S_OFF,
} bt_at_state_t;

typedef struct {
	const char *cmd;	// the line, CR LF included
	uint8_t reply;		// bt_at_reply_t that ends the wait
	uint8_t tries;
	uint16_t wait_ms;
} bt_at_step_t;

// The module's set-up. The queries read nothing back here but answer for a module that works; AGHF=0 picks the
// normal role and restarts the module (+READY); AUTOCONN=1 reconnects the last device by itself; the gains are the
// middle of the module's range; SPKEN=0 keeps the headset's speaker path off until audio is routed
#define BT_AT_SETUP_STEPS	8u
static const bt_at_step_t bt_at_setup_steps[BT_AT_SETUP_STEPS] = {
	{ "AT+PIN?\r\n", BT_AT_R_PIN, 4, BT_AT_REPLY_MS },
	{ "AT+LENAME?\r\n", BT_AT_R_LENAME, 4, BT_AT_REPLY_MS },
	{ "AT+CONN?\r\n", BT_AT_R_CONN, 4, BT_AT_REPLY_MS },
	{ "AT+AGHF=0\r\n", BT_AT_R_READY, 1, BT_AT_RESTART_MS },
	{ "AT+AUTOCONN=1\r\n", BT_AT_R_OK, 2, BT_AT_REPLY_MS },
	{ "AT+MICGAIN=230\r\n", BT_AT_R_OK, 2, BT_AT_REPLY_MS },
	{ "AT+SPKGAIN=235\r\n", BT_AT_R_OK, 2, BT_AT_REPLY_MS },
	{ "AT+SPKEN=0\r\n", BT_AT_R_OK, 2, BT_AT_REPLY_MS },
};
// The APRS board's own commands: the module on or off behind it
static const bt_at_step_t bt_at_board_on = { "AT+BTON\r\n", BT_AT_R_BTON, 10, BT_AT_PROBE_MS };
static const bt_at_step_t bt_at_board_off = { "AT+BTOFF\r\n", BT_AT_R_BTOFF, 10, BT_AT_PROBE_MS };
#define BT_AT_STEP_BOARD	0xFFu	// step: the board's command before the set-up (or to turn it off)

typedef struct {
	uint8_t state;		// bt_at_state_t
	uint8_t step;		// the set-up step, or BT_AT_STEP_BOARD
	uint8_t tries;		// sends of this step or probe so far
	uint8_t mark;		// the parser's reply count at the send
	uint8_t readies;	// the parser's +READY count already seen
	bool restarted;		// the probe already restarted the module once
	bool want_on;		// the user's setting
	bool sent;		// the step's command went out (it waits for the reply)
	uint32_t t;		// when the state or the last send began
	uint32_t restarts;	// supply restarts (diagnostics)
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
		bt_at_session_go(s, BT_AT_S_SETUP, b->aprs_board ? BT_AT_STEP_BOARD : 0, now);
	} else {
		bt_at_session_go(s, BT_AT_S_OFF, b->aprs_board ? BT_AT_STEP_BOARD : 0, now);
	}
}

// The user's setting. Taken when the probe ends if it is still running
static inline void bt_at_session_enable(bt_at_session_t *s, const bt_at_t *b, bool on, uint32_t now)
{
	if (s->want_on == on) {
		return;
	}
	s->want_on = on;
	if (s->state == BT_AT_S_SETUP || s->state == BT_AT_S_ON || s->state == BT_AT_S_OFF) {
		if (on && !b->aprs_board) {
			// The supply comes back and the module starts again: probe it as at power-on
			s->restarted = false;
			bt_at_session_go(s, BT_AT_S_BOOT, 0, now);
		} else {
			bt_at_session_found(s, b, now);
		}
	}
}

// A step of the set-up (or the board's command): send, wait for the reply, send again, move on. True when it is done
static inline bool bt_at_session_step(bt_at_session_t *s, const bt_at_t *b, const bt_at_step_t *st, uint32_t now,
				      bt_at_do_t *d)
{
	if (s->sent && b->replies != s->mark &&
	    (b->reply == st->reply || (b->reply == BT_AT_R_ERR && st->reply != BT_AT_R_READY))) {
		return true;	// answered (an ERR too: the module has said no, asking again changes nothing)
	}
	if (s->sent && now - s->t < st->wait_ms) {
		return false;
	}
	if (s->tries >= st->tries) {
		return true;	// no answer: the next step anyway
	}
	s->tries++;
	s->sent = true;
	s->mark = b->replies;
	s->t = now;
	d->cmd = st->cmd;
	return false;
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
			if (s->restarted) {
				bt_at_session_go(s, BT_AT_S_ABSENT, 0, now);
			} else {
				s->restarted = true;
				s->restarts++;
				bt_at_session_go(s, BT_AT_S_CUT, 0, now);
				d.supply = 0;
			}
		}
		break;
	case BT_AT_S_CUT:
		if (now - s->t >= BT_AT_CUT_MS) {
			bt_at_session_go(s, BT_AT_S_BOOT, 0, now);
			d.supply = 1;
		}
		break;
	case BT_AT_S_BOOT:
		d.supply = 1;		// idempotent: also turns a module the user had off back on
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
			if (bt_at_session_step(s, b, &bt_at_board_on, now, &d)) {
				bt_at_session_go(s, BT_AT_S_SETUP, 0, now);
			}
		} else if (bt_at_session_step(s, b, &bt_at_setup_steps[s->step], now, &d)) {
			if (s->step + 1u < BT_AT_SETUP_STEPS) {
				bt_at_session_go(s, BT_AT_S_SETUP, (uint8_t)(s->step + 1u), now);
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
		if (!b->aprs_board) {
			d.supply = 0;
		} else if (s->step == BT_AT_STEP_BOARD) {
			if (bt_at_session_step(s, b, &bt_at_board_off, now, &d)) {
				s->step = 0;	// done (or no answer): idle
			}
			s->readies = b->readies;
		} else if (b->readies != s->readies) {
			// The module started again behind the board (the board restarted and switched it on): off again
			bt_at_session_go(s, BT_AT_S_OFF, BT_AT_STEP_BOARD, now);
		}
		break;
	}
	return d;
}

#endif
