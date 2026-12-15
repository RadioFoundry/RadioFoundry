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
//   AT+MICGAIN=n / AT+SPKGAIN=n    the hands-free levels, in the module's own range (bt_at_port_t gains)
//   AT+AUDIO=0/1, AT+SPKEN=0/1, AT+MICEN=0/1   the audio link, its speaker path and its microphone path
#ifndef BT_AT_CTL_H
#define BT_AT_CTL_H

#include "bt_at.h"

enum {
	BT_AT_DO_DISC, BT_AT_DO_LEDISC, BT_AT_DO_SCAN, BT_AT_DO_LESCAN, BT_AT_DO_CONN, BT_AT_DO_LENAME, BT_AT_DO_DNAME,
	BT_AT_DO_NAME_Q, BT_AT_DO_PIN, BT_AT_DO_PIN_Q, BT_AT_DO_CONN_Q, BT_AT_DO_MICGAIN, BT_AT_DO_SPKGAIN, BT_AT_DO_COUNT
};
#define BT_AT_CTL_LINE		48u	// the longest line built: AT+LENAME="<20>" and CR LF

// The audio path's three switches, as asked and as last sent
#define BT_AT_AUDIO_LINK	0x01u
#define BT_AT_AUDIO_SPK		0x02u
#define BT_AT_AUDIO_MIC		0x04u

typedef struct {
	uint16_t want;			// BT_AT_DO_* bits: set from any task, cleared by the sender (atomic)
	uint8_t addr[6];		// BT_AT_DO_CONN; the name and PIN sent are the parser's (bt_at_t name, pin), set
					// there by the requester and read back from the module after
	uint8_t mic, spk;		// BT_AT_DO_MICGAIN, _SPKGAIN: the module's values
	uint8_t audio;			// BT_AT_AUDIO_* wanted
	uint8_t audio_sent;		// ... and sent; 0xFF unknown (after a set-up: everything is sent again)
} bt_at_ctl_t;

static inline void bt_at_ctl_init(bt_at_ctl_t *c)
{
	memset(c, 0, sizeof(*c));
	c->audio_sent = 0xFFu;
}

static inline void bt_at_ctl_ask(bt_at_ctl_t *c, uint8_t what)
{
	__atomic_fetch_or(&c->want, (uint16_t)(1u << what), __ATOMIC_RELEASE);
}

// The module restarted or was set up again: what it holds of the audio path is unknown
static inline void bt_at_ctl_reset(bt_at_ctl_t *c)
{
	c->audio_sent = 0xFFu;
}

static inline uint8_t bt_at_ctl_put(char *out, uint8_t k, const char *s)
{
	size_t n = strlen(s);
	if (k + n > BT_AT_CTL_LINE - 3u) {
		n = BT_AT_CTL_LINE - 3u - k;
	}
	memcpy(out + k, s, n);
	return (uint8_t)(k + n);
}

static inline uint8_t bt_at_ctl_num(char *out, uint8_t k, uint8_t v)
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

// The audio switch that differs from what was sent, as its line: the link first when it opens, last when it closes
static inline uint8_t bt_at_ctl_audio(bt_at_ctl_t *c, char *out)
{
	static const uint8_t open_order[3] = { BT_AT_AUDIO_LINK, BT_AT_AUDIO_SPK, BT_AT_AUDIO_MIC };
	static const uint8_t close_order[3] = { BT_AT_AUDIO_SPK, BT_AT_AUDIO_MIC, BT_AT_AUDIO_LINK };
	const uint8_t *order = (c->audio & BT_AT_AUDIO_LINK) != 0u ? open_order : close_order;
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
		uint8_t k = bt_at_ctl_put(out, 0, bit == BT_AT_AUDIO_LINK ? "AT+AUDIO=" : bit == BT_AT_AUDIO_SPK ?
					  "AT+SPKEN=" : "AT+MICEN=");
		out[k++] = on ? '1' : '0';
		return k;
	}
	return 0;
}

// What the audio path should be (BT_AT_AUDIO_*): the radio transmitting from a device's microphone, or playing to its
// speaker; between the two the link stays open BT_AT_AUDIO_HOLD_MS, so a reply right after an over doesn't wait for it
#define BT_AT_AUDIO_HOLD_MS	5000u
enum { BT_AT_RADIO_IDLE, BT_AT_RADIO_RX, BT_AT_RADIO_TX };
static inline uint8_t bt_at_audio_want(uint8_t radio, bool mic, bool spk, uint32_t idle_ms)
{
	if (radio == BT_AT_RADIO_TX && mic) {
		return BT_AT_AUDIO_LINK | BT_AT_AUDIO_MIC;
	}
	if (radio == BT_AT_RADIO_RX && spk) {
		return BT_AT_AUDIO_LINK | BT_AT_AUDIO_SPK;
	}
	return (mic || spk) && idle_ms < BT_AT_AUDIO_HOLD_MS ? BT_AT_AUDIO_LINK : 0u;
}

// The next line to send into out (BT_AT_CTL_LINE), CR LF included; 0 for none. b: the scan's list is emptied when a
// scan goes out; the name and PIN to send are its. audio_only: only an audio switch, the rest wait (audio is live: a
// hands-free path opens and closes then)
static inline uint8_t bt_at_ctl_line(bt_at_ctl_t *c, bt_at_t *b, char *out, bool audio_only)
{
	uint16_t w = audio_only ? 0u : __atomic_load_n(&c->want, __ATOMIC_ACQUIRE);
	uint8_t k = 0;
	unsigned what = 0;
	while (what < BT_AT_DO_COUNT && (w & (1u << what)) == 0u) {
		what++;
	}
	if (what < BT_AT_DO_COUNT) {
		__atomic_fetch_and(&c->want, (uint16_t)~(1u << what), __ATOMIC_ACQ_REL);
		char hex[13];
		switch (what) {
		case BT_AT_DO_DISC: k = bt_at_ctl_put(out, 0, "AT+DISC=000000000000"); break;
		case BT_AT_DO_LEDISC: k = bt_at_ctl_put(out, 0, "AT+LEDISC=000000000000"); break;
		case BT_AT_DO_SCAN:
			b->scan_n = 0;
			b->scanning = true;
			k = bt_at_ctl_put(out, 0, "AT+SCAN=1");
			break;
		case BT_AT_DO_LESCAN: k = bt_at_ctl_put(out, 0, "AT+LESCAN=2"); break;
		case BT_AT_DO_CONN:
			bt_at_addr_text(c->addr, hex);
			k = bt_at_ctl_put(out, bt_at_ctl_put(out, 0, "AT+CONN="), hex);
			break;
		case BT_AT_DO_LENAME:
		case BT_AT_DO_DNAME:
			k = bt_at_ctl_put(out, 0, what == BT_AT_DO_LENAME ? "AT+LENAME=\"" : "AT+DNAME=\"");
			k = bt_at_ctl_put(out, k, b->name);
			out[k++] = '"';
			break;
		case BT_AT_DO_NAME_Q: k = bt_at_ctl_put(out, 0, "AT+LENAME?"); break;
		case BT_AT_DO_PIN: k = bt_at_ctl_put(out, bt_at_ctl_put(out, 0, "AT+PIN="), b->pin); break;
		case BT_AT_DO_PIN_Q: k = bt_at_ctl_put(out, 0, "AT+PIN?"); break;
		case BT_AT_DO_CONN_Q: k = bt_at_ctl_put(out, 0, "AT+CONN?"); break;
		case BT_AT_DO_MICGAIN: k = bt_at_ctl_num(out, bt_at_ctl_put(out, 0, "AT+MICGAIN="), c->mic); break;
		case BT_AT_DO_SPKGAIN: k = bt_at_ctl_num(out, bt_at_ctl_put(out, 0, "AT+SPKGAIN="), c->spk); break;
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
