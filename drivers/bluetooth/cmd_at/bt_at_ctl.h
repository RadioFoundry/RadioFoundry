// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// What the user asks of the module and the audio path it should have (docs/spec/bluetooth.md 4, 5), as commands sent
// one at a time once the set-up is done: each request sets a bit, the next line is built when it goes out (a request
// asked again before then is sent once). Pure, for the host tests.
//
//   AT+DISC=000000000000    every classic link ends (before a scan, and Disconnect)
//   AT+LEDISC=000000000000  the PTT button's link ends
//   AT+SCAN=1               look for classic devices: +SCAN lines, the all-zero address ends them
//   AT+LESCAN=2             look for a PTT button: the module links the one it finds (+CONN:<address>,PTT...)
//   AT+CONN=<address>       link a device
//   AT+CONN?                the links up now, one +CONN line per role (after a set-up: links made during it)
//   AT+LENAME="n" / AT+DNAME="n"   the radio's name on Low Energy and classic, then AT+LENAME? reads it back
//   AT+PIN=nnnn             the pairing PIN (4 or 6 digits), then AT+PIN? reads it back
//   AT+MICGAIN=n / AT+SPKGAIN=n    the hands-free levels, in the module's own range (bt_port_t mic_gains, spk_gains)
//   AT+AUDIO=0/1, AT+SPKEN=0/1, AT+MICEN=0/1   the audio link, its speaker path and its microphone path
#ifndef BT_AT_CTL_H
#define BT_AT_CTL_H

#include "bluetooth/bt_cmdset.h"
#include "bt_at.h"

enum {
	BT_AT_DO_DISC, BT_AT_DO_LEDISC, BT_AT_DO_SCAN, BT_AT_DO_LESCAN, BT_AT_DO_CONN, BT_AT_DO_LENAME, BT_AT_DO_DNAME,
	BT_AT_DO_NAME_Q, BT_AT_DO_PIN, BT_AT_DO_PIN_Q, BT_AT_DO_CONN_Q, BT_AT_DO_MICGAIN, BT_AT_DO_SPKGAIN, BT_AT_DO_COUNT
};

typedef struct {
	uint16_t want;			// BT_AT_DO_* bits: set from any task, cleared by the sender (atomic)
	uint8_t addr[6];		// BT_AT_DO_CONN; the name and PIN sent are the shared state's (bt_t name, pin), set
					// there by the requester and read back from the module after
	uint8_t mic, spk;		// BT_AT_DO_MICGAIN, _SPKGAIN: the module's values
	uint8_t audio;			// BT_AUDIO_* wanted
	uint8_t audio_sent;		// ... and sent; 0xFF unknown (after a set-up: everything is sent again)
} bt_at_ctl_t;

static inline void bt_at_ctl_init(bt_at_ctl_t *c)
{
	memset(c, 0, sizeof(*c));
	c->audio_sent = 0xFFu;
}

static inline void bt_at_ctl_ask(bt_at_ctl_t *c, uint8_t what)
{
	bt_ctl_ask(&c->want, what);
}

// The module restarted or was set up again: what it holds of the audio path is unknown
static inline void bt_at_ctl_reset(bt_at_ctl_t *c)
{
	c->audio_sent = 0xFFu;
}

// The audio switch that differs from what was sent, as its line: the link first when it opens, last when it closes
static inline uint8_t bt_at_ctl_audio(bt_at_ctl_t *c, char *out)
{
	static const uint8_t open_order[3] = { BT_AUDIO_LINK, BT_AUDIO_SPK, BT_AUDIO_MIC };
	static const uint8_t close_order[3] = { BT_AUDIO_SPK, BT_AUDIO_MIC, BT_AUDIO_LINK };
	const uint8_t *order = (c->audio & BT_AUDIO_LINK) != 0u ? open_order : close_order;
	for (unsigned i = 0; i < 3u; i++) {
		uint8_t bit = order[i];
		bool on = (c->audio & bit) != 0u;
		if (c->audio_sent != 0xFFu && ((c->audio_sent & bit) != 0u) == on) {
			continue;
		}
		if (c->audio_sent == 0xFFu) {
			c->audio_sent = (uint8_t)(~c->audio & 0x07u);	// unknown: every switch goes out once
		}
		c->audio_sent = (uint8_t)(on ? c->audio_sent | bit : c->audio_sent & ~bit);
		uint8_t k = bt_ctl_put(out, 0, bit == BT_AUDIO_LINK ? "AT+AUDIO=" : bit == BT_AUDIO_SPK ?
					  "AT+SPKEN=" : "AT+MICEN=");
		out[k++] = on ? '1' : '0';
		return k;
	}
	return 0;
}

// The next line to send into out (BT_CTL_LINE), CR LF included; 0 for none. b: the scan's list is emptied when a
// scan goes out; the name and PIN to send are its. audio_only: only an audio switch, the rest wait (audio is live: a
// hands-free path opens and closes then)
static inline uint8_t bt_at_ctl_line(bt_at_ctl_t *c, bt_t *b, char *out, bool audio_only)
{
	uint8_t k = 0;
	unsigned what = audio_only ? BT_AT_DO_COUNT : bt_ctl_take(&c->want, BT_AT_DO_COUNT);
	if (what < BT_AT_DO_COUNT) {
		char hex[13];
		switch (what) {
		case BT_AT_DO_DISC: k = bt_ctl_put(out, 0, "AT+DISC=000000000000"); break;
		case BT_AT_DO_LEDISC: k = bt_ctl_put(out, 0, "AT+LEDISC=000000000000"); break;
		case BT_AT_DO_SCAN:
			b->scan_n = 0;
			b->scanning = true;
			k = bt_ctl_put(out, 0, "AT+SCAN=1");
			break;
		case BT_AT_DO_LESCAN: k = bt_ctl_put(out, 0, "AT+LESCAN=2"); break;
		case BT_AT_DO_CONN:
			bt_addr_text(c->addr, hex);
			k = bt_ctl_put(out, bt_ctl_put(out, 0, "AT+CONN="), hex);
			break;
		case BT_AT_DO_LENAME:
		case BT_AT_DO_DNAME:
			k = bt_ctl_put(out, 0, what == BT_AT_DO_LENAME ? "AT+LENAME=\"" : "AT+DNAME=\"");
			k = bt_ctl_put(out, k, b->name);
			out[k++] = '"';
			break;
		case BT_AT_DO_NAME_Q: k = bt_ctl_put(out, 0, "AT+LENAME?"); break;
		case BT_AT_DO_PIN: k = bt_ctl_put(out, bt_ctl_put(out, 0, "AT+PIN="), b->pin); break;
		case BT_AT_DO_PIN_Q: k = bt_ctl_put(out, 0, "AT+PIN?"); break;
		case BT_AT_DO_CONN_Q: k = bt_ctl_put(out, 0, "AT+CONN?"); break;
		case BT_AT_DO_MICGAIN: k = bt_ctl_num(out, bt_ctl_put(out, 0, "AT+MICGAIN="), c->mic); break;
		case BT_AT_DO_SPKGAIN: k = bt_ctl_num(out, bt_ctl_put(out, 0, "AT+SPKGAIN="), c->spk); break;
		}
	} else {
		k = bt_at_ctl_audio(c, out);
	}
	if (k == 0u) {
		return 0;
	}
	out[k++] = '\r';
	out[k++] = '\n';
	return k;
}

#endif
