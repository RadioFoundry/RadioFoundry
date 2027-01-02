// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// A Bluetooth module's state as every command set fills it (docs/spec/bluetooth.md 1): the line under way, the devices
// linked and found, the PTT sources, the audio link, the serial data link and what each may do, the module's version,
// name and PIN, and the counters. The device layer (bt_dev.c) reads only this; a command set (bt_cmdset.h) keeps what
// is its own beside it. The helpers here are the parsing the command sets share: line assembly, numbers and fields,
// a scan's list, the speaker microphone's text lines and a peer's data payloads. Pure, for the host tests.
//
// PTT has three sources, any one held keys the radio, each counted only from a device allowed PTT (bt_allow): the PTT
// button (fob_ptt, a Low Energy link), the hands-free button (hf_ptt, a classic link) and the speaker microphone's lines
// (mic_ptt, the data link). A command set whose sources differ gives its own rule (bt_cmdset_t ptt).
//
// The data link: a peer's bytes as payloads (bt_data_byte, bt_data_end). Every payload byte goes to data_byte as it
// arrives (the host stream); a whole payload goes to the speaker microphone's protocol (mic_bin) and its text lines
// (+PTT=P, +PTT=R, +KEY=NN, +BT MIC) are read here.
//
// +KEY codes: 01 and 02 the channel knob one step forward and back, 03 Monitor pressed, 04 Monitor released.
#ifndef BT_STATE_H
#define BT_STATE_H

#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include "bt_peer.h"

#define BT_LINE_MAX		300u	// the longest line taken (a scan result or a connection with a long name)
#define BT_LINE_KEEP		64u	// the bytes of it kept: every field read sits in them
// A payload with no byte for this long is dropped and the parser reads lines again: a module may pass on only part of
// what a peer wrote, and the rest of a length that never completes would swallow the module's next lines
#define BT_STALL_MS		100u
// A skip ends sooner: the module sends each write it passes on in one burst, and a host writes every 40 ms or more,
// so a skip that waited BT_STALL_MS would never end under a steady transfer (bluetooth.md 6)
#define BT_SKIP_QUIET_MS	20u
#define BT_LINKED_MAX		3u	// linked devices kept: one per module role, a PTT button, a hands-free device and a classic
					// host (a data link has no entry)
#define BT_OFF_LIST_MAX		2u	// classic links past the list kept by address
#define BT_SCAN_MAX		4u	// devices a scan keeps, the strongest (a screen's rows; each costs 29 bytes of RAM)
#define BT_MODULE_VER		24u	// "ET12_AQQX_V10043" and room

// bt_t.in: lines; a command set numbers its own other inputs (payloads, frames) from 1
#define BT_IN_LINE		0u
// Bytes dropped until none came for BT_SKIP_QUIET_MS: where the payload under way ends isn't known, and what a peer wrote
// must never be read as the module's lines
#define BT_IN_SKIP		0xFFu

// bt_t.reply: what the last answer was. A command set numbers its own from BT_R_CMDSET
enum { BT_R_NONE, BT_R_OK, BT_R_ERR, BT_R_VER, BT_R_CMDSET };

// The driver's own marks on its linked list, in hal_bt_peer_t.flags (cleared before the core sees an entry)
#define BT_LINK_JUDGED		0x01u	// the core gave its rights (bt_allow): uses 0 is a refusal
#define BT_LINK_ROLE_PTT	0x02u	// a link in the module's PTT role
#define BT_LINK_ROLE_PHONE	0x04u	// a link in its host role (HOST...)
#define BT_LINK_ROLE_AG		0x08u	// a link in a classic role (AG, HF, or one that names none)
#define BT_LINK_ROLES		0x0Eu	// one device may hold several: its entry goes with the last (bt_role_end)

typedef struct {
	char line[BT_LINE_KEEP];	// the line or payload under way (its first BT_LINE_KEEP bytes)
	uint16_t n;			// its bytes so far (counts past BT_LINE_KEEP)
	uint16_t payload;		// a payload's length (the whole one once it ended)
	uint8_t in;			// BT_IN_LINE, or the command set's own
	// Bit fields: RAM is short on some radios
	bool present : 1;		// the module has answered (or a detect line says it is fitted)
	bool fob_ptt : 1, hf_ptt : 1, mic_ptt : 1;	// the three PTT sources
	bool monitor : 1;		// the speaker mic's Monitor key held (+KEY=03 until +KEY=04)
	bool data_link : 1;		// a payload came in since the last restart, and no send was refused
	bool send_wait : 1;		// a data send waits for the module's OK or ERR
	bool mic_hello : 1;		// a speaker mic or an app asked whether a radio is there (+BT MIC): answered
	bool data_le : 1;		// the last payload came in the Low Energy serial tunnel: data_addr's device sent it
	bool host_le : 1;		// data_addr's device wrote in the Low Energy tunnel: classic payloads aren't its own
	bool host_judged : 1;		// the core gave data_addr's device its rights (bt_allow)
	int8_t detents;			// knob steps from +KEY=01 / 02 not taken yet (bt_detents)
	// Classic links that came with the list full, by address: while any is up, nothing says whose the hands-free
	// button is. off_n past BT_OFF_LIST_MAX: more than it holds, until every classic link ends
	uint8_t off_n;
	uint8_t off[BT_OFF_LIST_MAX][6];
	uint8_t key;			// the last +KEY code, 0 for none yet
	uint8_t reply;			// BT_R_* of the last answer
	uint8_t replies;		// answers taken (wraps): a new one since a send
	uint8_t links;			// devices in linked[]
	uint8_t link_gen;		// new links (wraps)
	uint8_t scan_n;			// devices in scan[]
	bool scanning : 1;		// a scan runs (set by the sender, cleared by the scan's end)
	bool fob_toggle : 1;		// a PTT button press toggles fob_ptt (the user's setting), else follows it
	bool audio : 1;			// the module's audio link is open
	bool mic_end : 1;		// a speaker mic's payload just ended (the raw log's hex line)
	bool mic_open : 1;		// a speaker mic opened its link before it might: kept, it may ask only once
	bool mic_held : 1;		// the speaker mic held PTT at the last poll (its PTT line, or bt_spkmic_tick)
	bool skip_done : 1;		// a skip ended: the bytes dropped may have held a link's start or end (bt_skip_end)
	bool mic_lost : 1;		// bytes were lost: the speaker mic's own PTT and key are let go too (bt_dev.c mic_lost)
	bool frame_quiet : 1;		// the command set's frame under way ends at BT_SKIP_QUIET_MS of quiet (bt_skip_quiet)
	bool frame_gap : 1;		// a byte came after that quiet: the command set's stall ends the frame before it is read
	uint8_t data_kind;		// the data link's device by its first payloads (hal_bt_kind_t), OTHER unknown
	uint8_t data_uses;		// what the data link's named device may do (HAL_BT_USE_*, bt_allow)
	uint8_t data_addr[6];		// the data link's device when the module named it, else all zero
	uint16_t stall_n;		// a payload's byte count at the last bt_stall (here: RAM is short on some radios)
	void (*data_byte)(uint8_t c);	// optional: every payload byte (NULL: none)
	// optional: a speaker mic's binary payload (an accessory's protocol, such as bt01.h): its first bytes kept and its
	// whole length. NULL: none
	void (*mic_bin)(const uint8_t *p, uint16_t kept, uint16_t len);
	char module_ver[BT_MODULE_VER];	// the module's version, "" before it answered
	char pin[HAL_BT_PIN_MAX + 1];
	char name[HAL_BT_NAME_MAX + 1];
	char ptt_batt[8];		// the PTT button's battery, "" none
	bt_peer_t linked[BT_LINKED_MAX];
	bt_peer_t scan[BT_SCAN_MAX];
	uint32_t stall_ms;		// when stall_n last moved; in a skip, when the last byte came (bt_skip_mark)
	uint32_t key_events;		// +KEY lines taken
	uint32_t lines, errors;		// lines taken; bytes or lines dropped (diagnostics)
} bt_t;

static inline void bt_init(bt_t *b)
{
	memset(b, 0, sizeof(*b));
}

// What the linked devices of one sort may do together: Low Energy ones (the PTT button) or classic ones
static inline uint8_t bt_uses_of(const bt_t *b, bool le)
{
	uint8_t u = 0;
	for (uint8_t i = 0; i < b->links; i++) {
		uint8_t k = b->linked[i].kind < HAL_BT_KIND_COUNT ? b->linked[i].kind : 0u;
		if (bt_kinds[k].le == le) {
			u |= b->linked[i].uses;
		}
	}
	return u;
}

// What a payload in the classic tunnel may do, the speaker mic's too (its lines come only there). The tunnel names no
// sender, so a right holds only if every device that could have sent the payload has it: each linked classic device for
// what its kind sends (bt_kinds), and the named host (,SPP) until it writes in the Low Energy tunnel (host_le). Nothing
// while a classic link is unknown: one with no entry, refused, or not yet judged (bt_link_pending), whatever its
// kind, as a device reports its own class
static inline uint8_t bt_classic_uses(const bt_t *b)
{
	if (b->off_n != 0u) {
		return 0;
	}
	uint8_t may = HAL_BT_USE_ALL, sent = 0;
	for (uint8_t i = 0; i < b->links; i++) {
		const bt_kind_t *k = &bt_kinds[b->linked[i].kind < HAL_BT_KIND_COUNT ? b->linked[i].kind : 0u];
		if (k->le) {
			continue;
		}
		if (b->linked[i].uses == 0u) {
			return 0;
		}
		may &= (uint8_t)(b->linked[i].uses | (uint8_t)~k->sends);
		sent |= k->sends;
	}
	if (!bt_addr_zero(b->data_addr) && !b->host_le) {
		may &= b->data_uses;
		sent = HAL_BT_USE_ALL;
	}
	return (uint8_t)(may & sent);
}

// A Low Energy writer no ,SPP line named: the one device the module lists in its host slot (HOST...), as a module
// that keeps its host there names the host's link only that way. None or two: nothing, a writer whose line was lost
static inline uint8_t bt_host_slot_uses(const bt_t *b)
{
	int h = -1;
	for (uint8_t i = 0; i < b->links; i++) {
		if ((b->linked[i].flags & BT_LINK_ROLE_PHONE) != 0u) {
			if (h >= 0) {
				return 0;
			}
			h = i;
		}
	}
	return h >= 0 ? b->linked[h].uses : 0u;
}

// What the data link's last payload may do: one in the Low Energy serial tunnel is its named device's
static inline uint8_t bt_data_uses(const bt_t *b)
{
	if (b->data_le) {
		return bt_addr_zero(b->data_addr) ? bt_host_slot_uses(b) : b->data_uses;
	}
	return bt_classic_uses(b);
}

// What the host link itself may do (up, writing): a Low Energy host's own rights, whatever tunnel the last payload came
// in, so a speaker mic's payload in the classic tunnel doesn't cut it; else the classic tunnel's
static inline uint8_t bt_host_uses(const bt_t *b)
{
	if (b->data_le && bt_addr_zero(b->data_addr)) {
		return bt_host_slot_uses(b);	// replies go to that writer, as above
	}
	return b->host_le && !bt_addr_zero(b->data_addr) ? b->data_uses : bt_classic_uses(b);
}

// The tunnel the host link's answers go in: a Low Energy host's, else the last payload's
static inline bool bt_reply_le(const bt_t *b)
{
	return (b->host_le && !bt_addr_zero(b->data_addr)) || b->data_le;
}

// What the hands-free button's device may do. Its line names no device, so it counts only with one device linked that
// may send it (bt_kind_hf), every such link on the list
static inline uint8_t bt_hf_uses(const bt_t *b)
{
	uint8_t u = 0, n = 0;
	for (uint8_t i = 0; i < b->links; i++) {
		if (bt_kind_hf(b->linked[i].kind)) {
			u = b->linked[i].uses;
			n++;
		}
	}
	return n == 1u && b->off_n == 0u ? u : 0u;
}

static inline void bt_off_list_clear(bt_t *b)
{
	b->off_n = 0;
}

// A classic link with no entry
static inline void bt_off_list_add(bt_t *b, const uint8_t a[6])
{
	for (uint8_t i = 0; i < b->off_n && i < BT_OFF_LIST_MAX; i++) {
		if (memcmp(b->off[i], a, 6) == 0) {
			return;		// reported again (a query's answer, another profile)
		}
	}
	if (b->off_n < BT_OFF_LIST_MAX) {
		memcpy(b->off[b->off_n], a, 6);
	}
	if (b->off_n <= BT_OFF_LIST_MAX) {
		b->off_n++;
	}
}

// A link with no entry ended: off the list if it was one of the classic ones
static inline void bt_off_list_drop(bt_t *b, const uint8_t a[6])
{
	if (b->off_n > BT_OFF_LIST_MAX) {
		return;		// which ones are up isn't known
	}
	for (uint8_t i = 0; i < b->off_n; i++) {
		if (memcmp(b->off[i], a, 6) == 0) {
			b->off_n--;
			memmove(b->off[i], b->off[i + 1u], (size_t)(b->off_n - i) * 6u);
			return;
		}
	}
}

static inline bool bt_ptt(const bt_t *b)
{
	return (b->fob_ptt && (bt_uses_of(b, true) & HAL_BT_USE_PTT) != 0u) ||
	       (b->hf_ptt && (bt_hf_uses(b) & HAL_BT_USE_PTT) != 0u) ||
	       (b->mic_ptt && (bt_classic_uses(b) & HAL_BT_USE_PTT) != 0u);
}

// The speaker mic's Monitor key, from a data link allowed its keys
static inline bool bt_monitor(const bt_t *b)
{
	return b->monitor && (bt_classic_uses(b) & HAL_BT_USE_PTT) != 0u;
}

// What the linked device addr may do. False when it isn't linked
static inline bool bt_allow(bt_t *b, const uint8_t addr[6], uint8_t uses)
{
	bool found = false;
	int i = bt_peer_find(b->linked, b->links, addr);
	if (i >= 0) {
		b->linked[i].uses = uses;
		b->linked[i].flags |= BT_LINK_JUDGED;
		found = true;
	}
	if (!bt_addr_zero(addr) && memcmp(addr, b->data_addr, 6) == 0) {
		b->data_uses = uses;
		b->host_judged = true;
		found = true;
	}
	return found;
}

// A device linked that the core hasn't judged yet: its rights come at the core's next policy run. Till then the
// classic tunnel may do nothing new, but a PTT held before stays (bt_spkmic_tick, bt_dev_poll), so a headset coming back into range
// doesn't cut a transmission
static inline bool bt_link_pending(const bt_t *b)
{
	for (uint8_t i = 0; i < b->links; i++) {
		uint8_t k = b->linked[i].kind < HAL_BT_KIND_COUNT ? b->linked[i].kind : 0u;
		if (!bt_kinds[k].le && (b->linked[i].flags & BT_LINK_JUDGED) == 0u) {
			return true;
		}
	}
	return !bt_addr_zero(b->data_addr) && !b->host_judged;
}

// A link is up: a connection the module reported, or a data link
static inline bool bt_linked(const bt_t *b)
{
	return b->links != 0 || b->data_link;
}

// A linked device that is a speaker mic, or may be one
static inline bool bt_mic_linked(const bt_t *b)
{
	for (uint8_t i = 0; i < b->links; i++) {
		uint8_t k = b->linked[i].kind;
		if (k == HAL_BT_KIND_MIC || k == HAL_BT_KIND_OTHER || k == HAL_BT_KIND_HEADSET) {
			return true;	// a headset's class too: a mic found by a search, not yet known by its opening
		}
	}
	return false;
}

static inline void bt_release(bt_t *b)
{
	b->fob_ptt = false;
	b->hf_ptt = false;
	b->mic_ptt = false;
	b->monitor = false;
}

// The knob steps the speaker mic sent since the last call
static inline int8_t bt_detents(bt_t *b)
{
	int8_t d = b->detents;
	b->detents = 0;
	return d;
}

// Bytes are lost (a UART error, a payload that stopped short or one skipped). They may have held a release, which a
// module sends once: what is held is let go. A press that latches stays, as the press meant to end it would key again
static inline void bt_lost(bt_t *b)
{
	if (!b->fob_toggle) {
		b->fob_ptt = false;
	}
	b->mic_ptt = false;
	b->monitor = false;
	b->mic_lost = true;
}

// The host left: the other links stay, its PTT and Monitor end
static inline void bt_host_gone(bt_t *b)
{
	memset(b->data_addr, 0, 6);
	b->data_uses = 0;
	b->host_le = false;
	b->host_judged = false;
	b->mic_ptt = false;
	b->monitor = false;
}

// The same, and the line or payload under way is lost with them
static inline void bt_error(bt_t *b)
{
	bt_lost(b);
	b->n = 0;
	b->in = BT_IN_LINE;
	b->frame_quiet = false;
	b->errors++;
}

// The payload under way can't be followed to its end: bytes are dropped until the line is quiet (bt_stall)
static inline void bt_skip(bt_t *b)
{
	b->in = BT_IN_SKIP;
	b->n = 1;
	b->stall_n = 0;
	b->frame_quiet = false;
	bt_lost(b);		// a release may be among the bytes dropped
}

static inline bool bt_starts(const char *s, const char *p)
{
	return strncmp(s, p, strlen(p)) == 0;
}

// A line naming p and then '=' or ':' (a module prints either)
static inline bool bt_named(const char *s, const char *p)
{
	size_t k = strlen(p);
	return strncmp(s, p, k) == 0 && (s[k] == '=' || s[k] == ':');
}

// A decimal number at s, -1 when s doesn't start with a digit
static inline int32_t bt_number(const char *s)
{
	if (*s < '0' || *s > '9') {
		return -1;
	}
	int32_t v = 0;
	while (*s >= '0' && *s <= '9' && v < 100000) {
		v = v * 10 + (*s++ - '0');
	}
	return v;
}

static inline void bt_copy(char *dst, size_t max, const char *src, size_t n)
{
	if (n >= max) {
		n = max - 1u;
	}
	memcpy(dst, src, n);
	dst[n] = '\0';
}

// A field copied, at most max - 1 bytes
static inline void bt_field(char *dst, size_t max, const char *s)
{
	bt_copy(dst, max, s, strlen(s));
}

// An answer from the module. A data send's ERR: no link to send on
static inline void bt_reply(bt_t *b, uint8_t r)
{
	b->reply = r;
	b->replies++;
	if (b->send_wait && (r == BT_R_OK || r == BT_R_ERR)) {
		b->send_wait = false;
		if (r == BT_R_ERR) {
			b->data_link = false;
		}
	}
}

// One line of a speaker microphone's (from a payload, or a module that passes them on as its own lines). True when it
// is one
static inline bool bt_mic_line(bt_t *b, const char *s)
{
	if (strcmp(s, "+PTT=P") == 0) {
		b->mic_ptt = true;
	} else if (strcmp(s, "+PTT=R") == 0) {
		b->mic_ptt = false;
	} else if (strcmp(s, "+BT MIC") == 0) {
		b->mic_hello = true;
		b->data_kind = HAL_BT_KIND_PHONE;	// an app asks whether a radio is there
	} else if (bt_starts(s, "+KEY=") && strlen(s) == 7u && s[6] >= '0' && s[6] <= '9') {
		int32_t k = bt_number(s + 5);
		if (k < 1 || k > 4) {
			return true;	// the mic's, but no key here
		}
		b->key = (uint8_t)k;
		b->key_events++;
		if (k == 1 && b->detents < 100) {
			b->detents++;
		} else if (k == 2 && b->detents > -100) {
			b->detents--;
		} else {
			b->monitor = k == 3;
		}
	} else {
		return false;
	}
	return true;
}

// A byte of a peer's payload: to the host stream as it arrives, its first BT_LINE_KEEP kept
static inline void bt_data_byte(bt_t *b, uint8_t c)
{
	if (b->data_byte != NULL) {
		b->data_byte(c);
	}
	if (b->n < BT_LINE_KEEP) {
		b->line[b->n] = (char)c;
	}
	b->n++;
}

// A speaker mic's data link names no address: its tunnel rides the mic's own hands-free link. The one linked device
// of no known kind (linked without a search) or found as a headset (a speaker mic's class) is the mic, so it gets a
// mic's choices; with two, or another classic device allowed nothing yet, no guess (bt_mic_speaks tells later)
static inline void bt_mic_is(bt_t *b)
{
	int at = -1;
	if (b->off_n != 0u) {
		return;		// or a device with no entry
	}
	for (uint8_t i = 0; i < b->links; i++) {
		uint8_t k = b->linked[i].kind;
		if (k == HAL_BT_KIND_OTHER || k == HAL_BT_KIND_HEADSET) {
			if (at >= 0) {
				return;
			}
			at = (int)i;
		} else if (k == HAL_BT_KIND_MIC || (k != HAL_BT_KIND_PTT && b->linked[i].uses == 0u)) {
			return;
		}
	}
	if (at >= 0) {	// a named data link is the Low Energy host's: the mic's tunnel is classic
		b->linked[at].kind = HAL_BT_KIND_MIC;
		b->link_gen++;
	}
}

// A device's link ended. gone_mic: it was the mic. With it, or with the last classic device, what the data link was is
// over: the next device to link, or one that stays, is not the mic for it
static inline void bt_mic_left(bt_t *b, bool gone_mic)
{
	bool classic = b->off_n != 0u;	// a Low Energy host (data_addr) has no entry and is never the mic
	for (uint8_t i = 0; i < b->links; i++) {
		classic = classic || b->linked[i].kind != HAL_BT_KIND_PTT;
	}
	if (gone_mic || !classic) {
		b->data_kind = HAL_BT_KIND_OTHER;
	}
}

// Another device that writes in the classic tunnel is linked: a phone, or a host that hasn't written over Low Energy.
// A +PTT= or +KEY= line may then be its own, so it tells nothing about which device is the mic
static inline bool bt_data_writer(const bt_t *b)
{
	for (uint8_t i = 0; i < b->links; i++) {
		uint8_t k = b->linked[i].kind < HAL_BT_KIND_COUNT ? b->linked[i].kind : 0u;
		if (bt_kinds[k].data) {
			return true;
		}
	}
	return !bt_addr_zero(b->data_addr) && !b->host_le;
}

// Whether a payload (b->line, n bytes) is a speaker mic's own: its PTT or key line, or a BT01's key event
static inline bool bt_mic_speaks(const bt_t *b, uint16_t n)
{
	return bt_starts(b->line, "+PTT=") || bt_starts(b->line, "+KEY=") ||
	       (b->line[0] == 0x56 && n == 23u && (uint8_t)b->line[3] < 0x20u);
}

// A whole payload of b->n bytes: the data link is up. mic: from a link a speaker mic uses, so its binary protocol and
// its lines (each ended by CR, LF or the payload's end) are read, else data only. The caller returns to lines
static inline void bt_data_end(bt_t *b, bool mic)
{
	uint16_t n = b->n < BT_LINE_KEEP ? b->n : (uint16_t)(BT_LINE_KEEP - 1u);
	b->line[n] = '\0';
	b->payload = b->n;
	b->data_link = true;
	b->mic_end = mic;
	if (mic && b->data_kind == HAL_BT_KIND_MIC && bt_mic_speaks(b, n) && !bt_data_writer(b)) {
		bt_mic_is(b);	// it opened its link beside another device, which may have left since
	}
	// While a new link waits for its rights too, if the mic holds PTT: its release must come through (bt_spkmic_tick
	// takes no new press then)
	if (mic && b->line[0] != '+' && b->mic_bin != NULL &&
	    ((bt_classic_uses(b) & HAL_BT_USE_PTT) != 0u || (b->mic_held && bt_link_pending(b)))) {
		b->mic_bin((const uint8_t *)b->line, n, b->n);
	}
	if (b->line[0] == 0x01 && n >= 9u && memcmp(b->line + n - 8u, "COM MODE", 8) == 0) {
		b->data_kind = HAL_BT_KIND_MIC;	// a speaker mic opens its link with id 1 and its text
		if (!bt_data_writer(b)) {
			bt_mic_is(b);	// else the text may be another device's, which the mic's PTT would go to for good
		}
		b->mic_open = (bt_classic_uses(b) & HAL_BT_USE_PTT) == 0u;	// its own rights, once it is the mic
		return;
	}
	if (!mic || b->n >= BT_LINE_KEEP) {
		return;
	}
	char *s = b->line;
	while (*s != '\0') {
		char *e = s;
		while (*e != '\0' && *e != '\r' && *e != '\n') {
			e++;
		}
		char c = *e;
		*e = '\0';
		if (*s != '\0' && !bt_mic_line(b, s)) {
			return;		// someone else's data (a phone's serial link)
		}
		if (c == '\0') {
			break;
		}
		s = e + 1;
	}
}

// A signed decimal number (a scan's rssi, "-065" or "0065"), clamped to int8
static inline int8_t bt_rssi(const char *s)
{
	bool neg = *s == '-';
	int32_t v = bt_number(neg ? s + 1 : s);
	if (v < 0) {
		return 0;
	}
	v = neg ? -v : v;
	return (int8_t)(v < -127 ? -127 : v > 127 ? 127 : v);
}

// A level for comparing: 0 (unknown) below every dBm
static inline int bt_rssi_rank(int8_t rssi)
{
	return rssi == 0 ? -1000 : rssi;
}

// A device a search found, once per address: a full list keeps the strongest (an unknown level counts as the weakest)
static inline void bt_scan_add(bt_t *b, const uint8_t a[6], uint8_t kind, int8_t rssi, const char *name)
{
	int i = bt_peer_find(b->scan, b->scan_n, a);
	if (i < 0 && b->scan_n < BT_SCAN_MAX) {
		i = b->scan_n++;
	} else if (i < 0) {
		int w = 0;
		for (int j = 1; j < (int)BT_SCAN_MAX; j++) {
			if (bt_rssi_rank(b->scan[j].rssi) < bt_rssi_rank(b->scan[w].rssi)) {
				w = j;
			}
		}
		if (bt_rssi_rank(rssi) <= bt_rssi_rank(b->scan[w].rssi)) {
			return;
		}
		i = w;
	}
	bt_peer_t *p = &b->scan[i];
	memset(p, 0, sizeof(*p));
	memcpy(p->addr, a, 6);
	p->kind = kind;
	p->rssi = rssi;
	bt_name(p->name, name);
}

// A byte of the line under way: its first BT_LINE_KEEP kept, counted to one past BT_LINE_MAX (too long)
static inline void bt_line_add(bt_t *b, uint8_t c)
{
	if (b->n < BT_LINE_KEEP) {
		b->line[b->n] = (char)c;
	}
	if (b->n <= BT_LINE_MAX) {
		b->n++;
	}
}

// The line under way ends: terminated in place (a CR at its end dropped) and true, or false for one too long
static inline bool bt_line_end(bt_t *b)
{
	if (b->n > BT_LINE_MAX) {
		b->errors++;
		b->n = 0;
		return false;
	}
	uint16_t n = b->n < BT_LINE_KEEP ? b->n : (uint16_t)(BT_LINE_KEEP - 1u);
	if (n > 0 && b->line[n - 1u] == '\r') {
		n--;
	}
	b->line[n] = '\0';
	b->n = 0;
	return true;
}

// From the poll, under the parser's lock: whether the payload or frame under way got no byte for ms. A command set
// that drops such a payload calls bt_stall
static inline bool bt_stalled(bt_t *b, uint32_t now, uint32_t ms)
{
	if (b->in == BT_IN_LINE || b->n != b->stall_n) {
		b->stall_n = b->in == BT_IN_LINE ? 0u : b->n;
		b->stall_ms = now;
		return false;
	}
	if (now - b->stall_ms < ms) {
		return false;
	}
	b->stall_n = 0;
	b->stall_ms = now;
	return true;
}

// A skip ends: it was counted, and its PTT let go, as it began
static inline void bt_skip_end(bt_t *b)
{
	b->n = 0;
	b->in = BT_IN_LINE;
	b->skip_done = true;
}

// A byte came at t (before it is read): one after BT_SKIP_QUIET_MS of quiet starts the next write, so the skip ends at
// it. Timed by the poll alone, the skip would end up to a poll period late, after the next write had begun
static inline void bt_skip_quiet(bt_t *b, uint32_t t)
{
	// Signed: a poll's time, read before its lock, may be older than a byte the interrupt stamped since
	bool quiet = (int32_t)(t - b->stall_ms) >= (int32_t)BT_SKIP_QUIET_MS;
	if (b->in == BT_IN_SKIP && quiet) {
		bt_skip_end(b);
	} else if (b->frame_quiet && quiet) {
		b->frame_gap = true;
	}
}

// After a byte or a receive error at t: a skip under way times its quiet from here
static inline void bt_skip_mark(bt_t *b, uint32_t t)
{
	if (b->in == BT_IN_SKIP || b->frame_quiet) {
		b->stall_ms = t;
	}
}

// A payload or frame stalled BT_STALL_MS is dropped; a skip ends once the line was quiet BT_SKIP_QUIET_MS
static inline void bt_stall(bt_t *b, uint32_t now)
{
	if (b->in == BT_IN_SKIP) {
		bt_skip_quiet(b, now);
	} else if (bt_stalled(b, now, BT_STALL_MS)) {
		bt_error(b);
	}
}

#endif
