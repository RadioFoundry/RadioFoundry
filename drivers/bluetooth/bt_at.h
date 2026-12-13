// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// A Bluetooth module that speaks AT lines on a UART: PTT and keys from its PTT button and its hand microphone, the
// module's replies for the set-up (bt_at_session.h) and its data tunnels, taken a byte at a time from a UART
// interrupt. Pure and allocation free, so the host tests run it. The board's hardware page has the module, its wiring
// and these lines (inferred, untested on a radio).
//
// The radio asks with BT_AT_PROBE ("AT+VER?"); the module answers lines that start with '+', 'O' (OK) or 'E' (ERR)
// and end with LF (a CR before it is dropped). A line may be BT_AT_LINE_MAX bytes long; its first BT_AT_LINE_KEEP are
// kept, which hold every field read here. A longer line is dropped whole (an error). Any line counts as the module
// answering.
//
// An APRS add-on board between the radio and the module relays both ways. It answers AT+BTON (the module on behind
// it) itself with +BTON, and puts its own version after "+VER:": "+VER:APRSV200ET12_..." is the board (V200) and
// the module (the rest). It also sends each APRS frame it decodes as "+APRS:" and the frame in binary (flag 0x7E,
// AX.25 with its FCS, flag 0x7E) without a line end: the parser reads that frame as bytes, checks its FCS and counts
// it.
//
// PTT has three sources, any one held keys the radio:
//   +PTTKEY=1 / 0          the PTT button (key fob): pressed, released (the separator may also be ':')
//   +HFREQ:1 / 0           the hands-free button: 1 toggles a latch, 0 clears it
//   +AGHF=n                the module's role, the answer to AT+AGHF? (the separator may also be ':'); unknown again
//                          after +READY
//   +ADATA:nn,len          a data tunnel: the next len bytes are the payload. The hand microphone's are lines of its
//                          own: +PTT=P (press), +PTT=R (release), +KEY=NN (a key event, two decimal digits), +BT MIC
//                          (it asks whether a radio is there)
// A link dropped (+DISC=, or +CONN= with the all-zero address) or the module restarting (+READY) clears every PTT
// source and the Monitor key, so a link lost mid-transmission doesn't hold the transmitter on.
//
// +KEY codes: 01 and 02 the channel knob one step forward and back, 03 Monitor pressed, 04 Monitor released.
//
// A board that carries a byte stream over the tunnels (the debug link over a phone's or a computer's serial link) sets
// data_byte: every payload byte goes there as well, as it arrives. The answer goes back in the tunnel the last payload
// came in (bt_at_reply_header).
//
// Links: +CONN (either separator) with an address adds the device to the linked list (a query's answer too: the link
// is up), +DISC or the all-zero address takes it or them off, +READY clears them. A host's serial data link (+CONN and
// +DISC with the profile word SPP, also for a Low Energy host writing the module's data characteristic) takes no entry:
// it marks the data link up and down, and leaves the other links and their PTT alone. A link that prints neither: the
// first payload in a tunnel (+ADATA or +DATA) marks a data link up, and ERR to a send (bt_at_send_header) marks it
// down. The board uses both to know the module serves nobody and may be powered off for
// a while.
//
// What each link may do (HAL_BT_USE_*) is the core's to say (bt_at_allow); a new link may do nothing until then. PTT
// counts only from a link allowed it: the PTT button's from the Low Energy link, the hands-free button's from a
// classic one, the hand microphone's from the data link (its named device, else a linked device that carries data).
//
// Pairing (docs/spec/bluetooth.md 4): a scan's devices arrive as +SCAN:<address>,<class>,<rssi>,<name>, the all-zero
// address ends it (a full list keeps the strongest); the module's PIN (+PIN), its name (+LENAME), the PTT button's
// battery (+PTTBATT) and whether its audio link is open (+AUDIO) are kept for the menus.
#ifndef BT_AT_H
#define BT_AT_H

#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include "bt_at_peer.h"

#define BT_AT_PROBE		"AT+VER?\r\n"
#define BT_AT_LINE_MAX		300u	// the longest line taken (a scan result or a connection with a long name)
#define BT_AT_LINE_KEEP		64u	// the bytes of it kept: every field read sits in them
#define BT_AT_PAYLOAD_MAX	999u	// a tunnel's length field has 1-3 digits
// A tunnel payload with no byte for this long is dropped and the parser reads lines again: a module may pass on only
// part of what a peer wrote (a Low Energy write longer than the module takes), and the rest of a length that never
// completes would swallow the module's next lines
#define BT_AT_STALL_MS		100u
#define BT_AT_APRS_MAX		340u	// an AX.25 frame with 8 digipeaters, 256 bytes of text and the FCS; longer: lost sync
#define BT_AT_LINKED_MAX	2u	// linked devices kept: a PTT button and one other (a data link has no entry)
#define BT_AT_SCAN_MAX		4u	// devices a scan keeps, the strongest (a screen's rows; each costs 29 bytes of RAM)
#define BT_AT_NAME_DEFAULT	"ELET_"	// how the name the module came with starts ("ELET_AGHF17E4": its address's end)
#define BT_AT_BOARD_VER		5u	// "V200" and its terminator
#define BT_AT_MODULE_VER	24u	// "ET12_AQQX_V10043" and room

// What the last reply was, for the set-up's waits (bt_at_session.h)
typedef enum {
	BT_AT_R_NONE, BT_AT_R_OK, BT_AT_R_ERR, BT_AT_R_READY, BT_AT_R_VER, BT_AT_R_PIN, BT_AT_R_LENAME, BT_AT_R_CONN,
	BT_AT_R_BTON, BT_AT_R_AGHF,
} bt_at_reply_t;

// Where the next byte goes
enum { BT_AT_IN_LINE, BT_AT_IN_MIC, BT_AT_IN_DATA, BT_AT_IN_APRS };

typedef struct {
	char line[BT_AT_LINE_KEEP];	// the line or tunnel payload under way (its first BT_AT_LINE_KEEP bytes)
	uint16_t n;			// its bytes so far (counts past BT_AT_LINE_KEEP)
	uint16_t payload;		// a tunnel payload's length (BT_AT_IN_MIC, BT_AT_IN_DATA)
	uint16_t crc;			// an APRS frame's FCS so far (BT_AT_IN_APRS)
	uint8_t in;			// BT_AT_IN_*
	uint8_t aprs_last;		// the byte before (BT_AT_IN_APRS): 0x03 then 0xF0 is the frame's control and PID
	// Bit fields: RAM is short on some radios
	bool aprs_body : 1;		// the control and PID seen: the next flag ends the frame
	bool present : 1;		// the module (or the board in front of it) has answered
	bool aprs_board : 1;		// an APRS add-on board relays the module
	bool fob_ptt : 1, hf_ptt : 1, mic_ptt : 1;	// the three PTT sources
	bool monitor : 1;		// the hand mic's Monitor key held (+KEY=03 until +KEY=04)
	bool data_link : 1;		// a tunnel payload came in since the last restart, and no send was refused
	bool send_wait : 1;		// a send (bt_at_send_header) waits for its OK or ERR
	bool mic_hello : 1;		// the hand mic asked whether a radio is there (+BT MIC): the board answers
	int8_t detents;			// knob steps from +KEY=01 / 02 not taken yet (bt_at_detents)
	uint8_t key;			// the last +KEY code, 0 for none yet
	uint8_t reply;			// bt_at_reply_t of the last reply
	uint8_t replies;		// replies taken (wraps): a new one since a send
	uint8_t readies;		// +READY lines (wraps): the module restarted
	uint8_t links;			// devices in linked[]
	uint8_t link_gen;		// new links (wraps)
	uint8_t scan_n;			// devices in scan[]
	bool scanning : 1;		// a scan runs (set by the sender, cleared by the scan's end)
	bool fob_toggle : 1;		// a PTT button press toggles fob_ptt (the user's setting), else follows it
	bool audio : 1;			// +AUDIO:1 until +AUDIO:0
	bool tunnel_data : 1;		// the last payload's tunnel is +DATA rather than +ADATA
	uint8_t data_kind;		// the data link's device by its first payloads (hal_bt_kind_t), OTHER unknown
	uint8_t data_uses;		// what the data link's named device may do (HAL_BT_USE_*, bt_at_allow)
	uint8_t data_addr[6];		// the data link's device when +CONN named it (SPP), else all zero
	uint8_t aghf;			// the role +AGHF last reported, plus 1; 0 unknown (bt_at_aghf)
	uint8_t tunnel_ch;		// the last payload's tunnel: its channel number
	uint16_t stall_n;		// a payload's byte count at the last bt_at_stall (here: RAM is short on some radios)
	void (*data_byte)(uint8_t c);	// optional: every tunnel payload byte (NULL: none)
	// optional: a binary payload in the hand mic's tunnel (an accessory's protocol, such as bt01.h): its first
	// bytes kept and its whole length. NULL: none
	void (*mic_bin)(const uint8_t *p, uint16_t kept, uint16_t len);
	char board_ver[BT_AT_BOARD_VER];	// the APRS board's version, "" without one
	char module_ver[BT_AT_MODULE_VER];	// the module's version, "" before +VER
	char pin[HAL_BT_PIN_MAX + 1];	// +PIN
	char name[HAL_BT_NAME_MAX + 1];	// +LENAME
	char ptt_batt[8];		// +PTTBATT
	bt_at_peer_t linked[BT_AT_LINKED_MAX];
	bt_at_peer_t scan[BT_AT_SCAN_MAX];
	uint32_t stall_ms;		// when stall_n last moved
	uint32_t key_events;		// +KEY lines taken
	uint32_t lines, errors;		// lines taken; bytes or lines dropped (diagnostics)
	uint32_t aprs_frames, aprs_bad;	// the board's APRS frames: FCS good, and bad or cut short
} bt_at_t;

static inline void bt_at_init(bt_at_t *b)
{
	memset(b, 0, sizeof(*b));
}

// The module's role as last reported (0 normal), -1 not known since its last restart
static inline int8_t bt_at_aghf(const bt_at_t *b)
{
	return (int8_t)(b->aghf - 1);
}

// What the linked devices of one sort may do together: Low Energy ones (the PTT button) or classic ones
static inline uint8_t bt_at_uses_of(const bt_at_t *b, bool le)
{
	uint8_t u = 0;
	for (uint8_t i = 0; i < b->links; i++) {
		uint8_t k = b->linked[i].kind < HAL_BT_KIND_COUNT ? b->linked[i].kind : 0u;
		if (bt_at_kinds[k].le == le) {
			u |= b->linked[i].uses;
		}
	}
	return u;
}

// What the data link may do: its named device's, else that of a linked device that carries data (a Low Energy host)
static inline uint8_t bt_at_data_uses(const bt_at_t *b)
{
	if (!bt_at_addr_zero(b->data_addr)) {
		return b->data_uses;
	}
	uint8_t u = 0;
	for (uint8_t i = 0; i < b->links; i++) {
		uint8_t k = b->linked[i].kind < HAL_BT_KIND_COUNT ? b->linked[i].kind : 0u;
		if (bt_at_kinds[k].data) {
			u |= b->linked[i].uses;
		}
	}
	return u;
}

static inline bool bt_at_ptt(const bt_at_t *b)
{
	return (b->fob_ptt && (bt_at_uses_of(b, true) & HAL_BT_USE_PTT) != 0u) ||
	       (b->hf_ptt && (bt_at_uses_of(b, false) & HAL_BT_USE_PTT) != 0u) ||
	       (b->mic_ptt && (bt_at_data_uses(b) & HAL_BT_USE_PTT) != 0u);
}

// The hand microphone's Monitor key, from a data link allowed its keys
static inline bool bt_at_monitor(const bt_at_t *b)
{
	return b->monitor && (bt_at_data_uses(b) & HAL_BT_USE_PTT) != 0u;
}

// What the linked device addr may do. False when it isn't linked
static inline bool bt_at_allow(bt_at_t *b, const uint8_t addr[6], uint8_t uses)
{
	bool found = false;
	int i = bt_at_peer_find(b->linked, b->links, addr);
	if (i >= 0) {
		b->linked[i].uses = uses;
		found = true;
	}
	if (!bt_at_addr_zero(addr) && memcmp(addr, b->data_addr, 6) == 0) {
		b->data_uses = uses;
		found = true;
	}
	return found;
}

// A link is up: a connection the module reported, or a data link
static inline bool bt_at_linked(const bt_at_t *b)
{
	return b->links != 0 || b->data_link;
}

static inline void bt_at_release(bt_at_t *b)
{
	b->fob_ptt = false;
	b->hf_ptt = false;
	b->mic_ptt = false;
	b->monitor = false;
}

// The knob steps the hand mic sent since the last call
static inline int8_t bt_at_detents(bt_at_t *b)
{
	int8_t d = b->detents;
	b->detents = 0;
	return d;
}

// A UART error (overrun, framing, noise): the line, payload or frame under way is lost
static inline void bt_at_error(bt_at_t *b)
{
	if (b->in == BT_AT_IN_APRS) {
		b->aprs_bad++;
	}
	b->n = 0;
	b->in = BT_AT_IN_LINE;
	b->errors++;
}

static inline bool bt_at_starts(const char *s, const char *p)
{
	return strncmp(s, p, strlen(p)) == 0;
}

// A line naming p and then '=' or ':' (the module prints either)
static inline bool bt_at_named(const char *s, const char *p)
{
	size_t k = strlen(p);
	return strncmp(s, p, k) == 0 && (s[k] == '=' || s[k] == ':');
}

// A decimal number at s, -1 when s doesn't start with a digit
static inline int32_t bt_at_number(const char *s)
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

static inline void bt_at_copy(char *dst, size_t max, const char *src, size_t n)
{
	if (n >= max) {
		n = max - 1u;
	}
	memcpy(dst, src, n);
	dst[n] = '\0';
}

// The text after "+VER:": with the board in front, "APRS" and its 4-byte version ("V200") come first
static inline void bt_at_version(bt_at_t *b, const char *v)
{
	b->aprs_board = bt_at_starts(v, "APRS");
	if (b->aprs_board) {
		v += 4;
		if (*v == 'V' && strlen(v) >= 4u) {
			bt_at_copy(b->board_ver, sizeof(b->board_ver), v, 4u);
			v += 4;
		} else {
			b->board_ver[0] = '\0';
		}
	}
	bt_at_copy(b->module_ver, sizeof(b->module_ver), v, strlen(v));
}

// One line of the hand microphone's, from an +ADATA payload. True when it is one
static inline bool bt_at_mic_line(bt_at_t *b, const char *s)
{
	if (strcmp(s, "+PTT=P") == 0) {
		b->mic_ptt = true;
	} else if (strcmp(s, "+PTT=R") == 0) {
		b->mic_ptt = false;
	} else if (strcmp(s, "+BT MIC") == 0) {
		b->mic_hello = true;
		b->data_kind = HAL_BT_KIND_PHONE;	// an app asks whether a radio is there
	} else if (bt_at_starts(s, "+KEY=") && strlen(s) == 7u && s[6] >= '0' && s[6] <= '9') {
		int32_t k = bt_at_number(s + 5);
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

// A speaker mic's data link names no address: its tunnel rides the mic's own hands-free link. The one linked device
// of no known kind (never found by a search) is the mic, so it gets a mic's choices; with two, no guess
static inline void bt_at_mic_is(bt_at_t *b)
{
	int at = -1;
	for (uint8_t i = 0; i < b->links; i++) {
		if (b->linked[i].kind == HAL_BT_KIND_MIC) {
			return;
		}
		if (b->linked[i].kind == HAL_BT_KIND_OTHER) {
			if (at >= 0) {
				return;
			}
			at = (int)i;
		}
	}
	if (at >= 0 && bt_at_addr_zero(b->data_addr)) {
		b->linked[at].kind = HAL_BT_KIND_MIC;
		b->link_gen++;
	}
}

// A whole payload: the hand mic's lines (each ended by CR, LF or the payload's end), else data
static inline void bt_at_payload(bt_at_t *b, bool mic)
{
	uint16_t n = b->n < BT_AT_LINE_KEEP ? b->n : (uint16_t)(BT_AT_LINE_KEEP - 1u);
	b->line[n] = '\0';
	b->data_link = true;
	if (mic && b->line[0] != '+' && b->mic_bin != NULL) {
		b->mic_bin((const uint8_t *)b->line, n, b->n);
	}
	if (b->line[0] == 0x01 && n >= 9u && memcmp(b->line + n - 8u, "COM MODE", 8) == 0) {
		b->data_kind = HAL_BT_KIND_MIC;	// a speaker mic opens its link with id 1 and its text
		bt_at_mic_is(b);
		return;
	}
	if (!mic || b->n >= BT_AT_LINE_KEEP) {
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
		if (*s != '\0' && !bt_at_mic_line(b, s)) {
			return;		// someone else's data (a phone's serial link)
		}
		if (c == '\0') {
			break;
		}
		s = e + 1;
	}
}

static inline void bt_at_reply(bt_at_t *b, bt_at_reply_t r)
{
	b->reply = (uint8_t)r;
	b->replies++;
	if (b->send_wait && (r == BT_AT_R_OK || r == BT_AT_R_ERR)) {
		b->send_wait = false;
		if (r == BT_AT_R_ERR) {
			b->data_link = false;	// no link to send on
		}
	}
}

// A tunnel's header line: "+ADATA:nn,len" or "+DATA:00,len"
static inline void bt_at_tunnel(bt_at_t *b, const char *s, uint8_t in)
{
	const char *c = strchr(s, ',');
	int32_t len = c != NULL ? bt_at_number(c + 1) : -1;
	if (len > 0 && len <= (int32_t)BT_AT_PAYLOAD_MAX) {
		int32_t ch = bt_at_number(strchr(s, ':') + 1);
		b->payload = (uint16_t)len;
		b->in = in;
		b->tunnel_ch = ch >= 0 && ch <= 99 ? (uint8_t)ch : 0u;
		b->tunnel_data = in == BT_AT_IN_DATA;
	}
}

// +CONN with the all-zero address and a role (a query's answer: AG, PTT..., HOST...): that role's links are down,
// the others stay. With no role: every link
static inline void bt_at_link_none(bt_at_t *b, const char *role)
{
	uint8_t want = role[0] == '\0' ? 0xFFu : bt_at_kind_of_link(role);
	uint8_t k = 0;
	for (uint8_t i = 0; i < b->links; i++) {
		uint8_t kind = b->linked[i].kind;
		bool gone = want == 0xFFu || kind == want ||
			    (want == HAL_BT_KIND_OTHER && kind != HAL_BT_KIND_PTT && kind != HAL_BT_KIND_PHONE);
		if (!gone) {
			b->linked[k++] = b->linked[i];
		}
	}
	if (k != b->links) {
		b->links = k;
		b->link_gen++;
	}
	if (want == 0xFFu || want == HAL_BT_KIND_PTT) {
		b->fob_ptt = false;
	}
	if (want == 0xFFu || want == HAL_BT_KIND_OTHER) {
		b->hf_ptt = false;
	}
	if (want == 0xFFu || want == HAL_BT_KIND_PHONE) {
		b->mic_ptt = false;
		b->monitor = false;
	}
}

// +CONN with an address: the device linked (again: the list keeps one entry), the all-zero address that role down
static inline void bt_at_link(bt_at_t *b, const char *s)
{
	uint8_t a[6];
	if (!bt_at_addr(s, a)) {
		return;		// a query's answer without a link
	}
	const char *name = s[12] == ',' ? s + 13 : "";
	if (bt_at_addr_zero(a)) {
		bt_at_link_none(b, name);
		return;
	}
	if (strcmp(name, "SPP") == 0) {
		b->data_link = true;	// a host: the data link, no entry
		if (memcmp(b->data_addr, a, 6) != 0) {
			memcpy(b->data_addr, a, 6);
			b->data_uses = 0;	// nothing until the core says
			b->link_gen++;
		}
		return;
	}
	if (bt_at_peer_find(b->linked, b->links, a) >= 0 || b->links >= BT_AT_LINKED_MAX) {
		return;
	}
	bt_at_peer_t *p = &b->linked[b->links++];
	memset(p, 0, sizeof(*p));
	memcpy(p->addr, a, 6);
	p->kind = bt_at_kind_of_link(name);
	int f = bt_at_peer_find(b->scan, b->scan_n, a);
	if (f >= 0) {
		if (p->kind == HAL_BT_KIND_OTHER) {
			p->kind = b->scan[f].kind;	// the class it was found with
		}
		memcpy(p->name, b->scan[f].name, sizeof(p->name));
	}
	if (name[0] != '\0' && !bt_at_is_profile(name)) {
		bt_at_name(p->name, name);
	}
	if (b->data_kind == HAL_BT_KIND_MIC) {
		bt_at_mic_is(b);	// the mic's data came first
	}
	b->link_gen++;
}

// +DISC: the device off the list (the all-zero address or none: every link). PTT from anywhere ends with it
static inline void bt_at_unlink(bt_at_t *b, const char *s)
{
	uint8_t a[6];
	bool addr = bt_at_addr(s, a);
	if (addr && strcmp(s + 12, ",SPP") == 0) {
		b->data_link = false;	// the host left: the other links stay
		memset(b->data_addr, 0, 6);
		b->data_uses = 0;
		return;
	}
	bt_at_release(b);
	if (!addr || bt_at_addr_zero(a)) {
		b->links = 0;
		return;
	}
	int i = bt_at_peer_find(b->linked, b->links, a);
	if (i >= 0) {
		b->links--;
		memmove(&b->linked[i], &b->linked[i + 1], (size_t)(b->links - (uint8_t)i) * sizeof(b->linked[0]));
	}
}

// A signed decimal number (a scan's rssi, "-065" or "0065"), clamped to int8
static inline int8_t bt_at_rssi(const char *s)
{
	bool neg = *s == '-';
	int32_t v = bt_at_number(neg ? s + 1 : s);
	if (v < 0) {
		return 0;
	}
	v = neg ? -v : v;
	return (int8_t)(v < -127 ? -127 : v > 127 ? 127 : v);
}

// A level for comparing: 0 (unknown) below every dBm
static inline int bt_at_rssi_rank(int8_t rssi)
{
	return rssi == 0 ? -1000 : rssi;
}

// +SCAN:<address>,<class>,<rssi>,<name>: a device found (once per address), the all-zero address the scan's end
static inline void bt_at_scan_line(bt_at_t *b, const char *s)
{
	uint8_t a[6];
	if (!bt_at_addr(s, a)) {
		return;
	}
	if (bt_at_addr_zero(a)) {
		b->scanning = false;
		return;
	}
	const char *f[3] = { NULL, NULL, NULL };
	unsigned k = 0;
	for (const char *p = s + 12; *p != '\0' && k < 3u; p++) {
		if (*p == ',') {
			f[k++] = p + 1;
		}
	}
	int8_t rssi = k >= 2u ? bt_at_rssi(f[1]) : 0;
	int i = bt_at_peer_find(b->scan, b->scan_n, a);
	if (i < 0 && b->scan_n < BT_AT_SCAN_MAX) {
		i = b->scan_n++;
	} else if (i < 0) {
		// Full: the weakest goes for a stronger one (an unknown level counts as the weakest)
		int w = 0;
		for (int j = 1; j < (int)BT_AT_SCAN_MAX; j++) {
			if (bt_at_rssi_rank(b->scan[j].rssi) < bt_at_rssi_rank(b->scan[w].rssi)) {
				w = j;
			}
		}
		if (bt_at_rssi_rank(rssi) <= bt_at_rssi_rank(b->scan[w].rssi)) {
			return;
		}
		i = w;
	}
	bt_at_peer_t *p = &b->scan[i];
	memset(p, 0, sizeof(*p));
	memcpy(p->addr, a, 6);
	uint32_t cod = 0;
	bool class_ok = k >= 2u;
	for (unsigned j = 0; class_ok && j < 6u; j++) {
		int h = bt_at_hex(f[0][j]);
		class_ok = h >= 0;
		cod = cod << 4 | (uint32_t)(h < 0 ? 0 : h);
	}
	p->kind = class_ok ? bt_at_kind_of_class(cod) : HAL_BT_KIND_OTHER;
	p->rssi = rssi;
	const char *name = k == 3u ? f[2] : k > 0u ? f[k - 1u] : "";
	bt_at_name(p->name, name);
}

// A field after "+NAME:" copied, at most max - 1 bytes
static inline void bt_at_field(char *dst, size_t max, const char *s)
{
	bt_at_copy(dst, max, s, strlen(s));
}

// A whole line from the module
static inline void bt_at_line(bt_at_t *b, const char *s)
{
	b->lines++;
	b->present = true;
	if (strcmp(s, "OK") == 0) {
		bt_at_reply(b, BT_AT_R_OK);
	} else if (strcmp(s, "ERR") == 0 || bt_at_starts(s, "+ERROR")) {
		bt_at_reply(b, BT_AT_R_ERR);
	} else if (bt_at_named(s, "+VER")) {
		bt_at_version(b, s + 5);
		bt_at_reply(b, BT_AT_R_VER);
	} else if (bt_at_named(s, "+PTTKEY")) {
		if (s[8] == '1') {
			b->fob_ptt = b->fob_toggle ? !b->fob_ptt : true;
		} else if (s[8] == '0' && !b->fob_toggle) {
			b->fob_ptt = false;
		}
	} else if (bt_at_named(s, "+PTTBATT")) {
		bt_at_field(b->ptt_batt, sizeof(b->ptt_batt), s + 9);
	} else if (strcmp(s, "+HFREQ:1") == 0) {
		b->hf_ptt = !b->hf_ptt;
	} else if (strcmp(s, "+HFREQ:0") == 0) {
		b->hf_ptt = false;
	} else if (bt_at_starts(s, "+ADATA:")) {
		bt_at_tunnel(b, s, BT_AT_IN_MIC);
	} else if (bt_at_starts(s, "+DATA:")) {
		bt_at_tunnel(b, s, BT_AT_IN_DATA);
	} else if (strcmp(s, "+READY") == 0) {
		bt_at_release(b);
		b->links = 0;
		b->data_link = false;
		b->data_kind = HAL_BT_KIND_OTHER;
		memset(b->data_addr, 0, 6);
		b->data_uses = 0;
		b->send_wait = false;
		b->scanning = false;
		b->readies++;
		b->aghf = 0;	// restarted: its role is asked again
		bt_at_reply(b, BT_AT_R_READY);
	} else if (bt_at_named(s, "+AGHF")) {
		b->aghf = s[6] >= '0' && s[6] <= '9' && s[7] == '\0' ? (uint8_t)(s[6] - '0' + 1) : 0u;
		bt_at_reply(b, BT_AT_R_AGHF);
	} else if (strcmp(s, "+BTON") == 0) {
		bt_at_reply(b, BT_AT_R_BTON);
	} else if (bt_at_named(s, "+PIN")) {
		bt_at_field(b->pin, sizeof(b->pin), s + 5);
		bt_at_reply(b, BT_AT_R_PIN);
	} else if (bt_at_named(s, "+LENAME")) {
		bt_at_name(b->name, s + 8);
		bt_at_reply(b, BT_AT_R_LENAME);
	} else if (bt_at_named(s, "+AUDIO")) {
		b->audio = s[7] == '1';
	} else if (bt_at_named(s, "+SCAN")) {
		bt_at_scan_line(b, s + 6);
	} else if (bt_at_named(s, "+DISC")) {
		bt_at_unlink(b, s + 6);
		bt_at_reply(b, BT_AT_R_CONN);
	} else if (bt_at_named(s, "+CONN")) {
		bt_at_link(b, s + 6);
		bt_at_reply(b, BT_AT_R_CONN);
	}
}

// The FCS of HDLC / AX.25 (reflected 0x1021, from 0xFFFF), a byte at a time: the frame arrives byte by byte in the
// interrupt and isn't kept. Over the frame and its own FCS it leaves 0xF0B8
#define BT_AT_FCS_GOOD		0xF0B8u
static inline uint16_t bt_at_fcs(uint16_t crc, uint8_t c)
{
	crc ^= c;
	for (int i = 0; i < 8; i++) {
		crc = (crc & 1u) != 0 ? (uint16_t)((crc >> 1) ^ 0x8408u) : (uint16_t)(crc >> 1);
	}
	return crc;
}

// A byte of the board's APRS frame: flags before it are skipped, the flag after its control and PID ends it
static inline void bt_at_aprs_byte(bt_at_t *b, uint8_t c)
{
	if (c == 0x7Eu) {
		if (!b->aprs_body) {
			if (b->n == 0) {
				return;		// a leading flag
			}
			b->aprs_bad++;		// a flag inside the address: not a frame
		} else if (b->crc == BT_AT_FCS_GOOD) {
			b->aprs_frames++;
		} else {
			b->aprs_bad++;
		}
		b->n = 0;
		b->in = BT_AT_IN_LINE;
		return;
	}
	if (b->aprs_last == 0x03u && c == 0xF0u) {
		b->aprs_body = true;
	}
	b->aprs_last = c;
	b->crc = bt_at_fcs(b->crc, c);
	if (++b->n > BT_AT_APRS_MAX) {
		b->aprs_bad++;		// no end in sight: back to lines
		b->n = 0;
		b->in = BT_AT_IN_LINE;
	}
}

// From the poll, under the parser's lock: a payload (or an add-on board's frame) stalled BT_AT_STALL_MS is dropped
static inline void bt_at_stall(bt_at_t *b, uint32_t now)
{
	if (b->in == BT_AT_IN_LINE || b->n != b->stall_n) {
		b->stall_n = b->in == BT_AT_IN_LINE ? 0u : b->n;
		b->stall_ms = now;
		return;
	}
	if (now - b->stall_ms >= BT_AT_STALL_MS) {
		b->errors++;
		b->n = 0;
		b->in = BT_AT_IN_LINE;
		b->stall_n = 0;
		b->stall_ms = now;
	}
}

// One received byte
static inline void bt_at_byte(bt_at_t *b, uint8_t c)
{
	if (b->in == BT_AT_IN_APRS) {
		bt_at_aprs_byte(b, c);
		return;
	}
	if (b->in != BT_AT_IN_LINE) {
		if (b->data_byte != NULL) {
			b->data_byte(c);
		}
		if (b->n < BT_AT_LINE_KEEP) {
			b->line[b->n] = (char)c;
		}
		if (++b->n >= b->payload) {
			bt_at_payload(b, b->in == BT_AT_IN_MIC);
			b->n = 0;
			b->in = BT_AT_IN_LINE;
		}
		return;
	}
	if (b->n == 0 && c != '+' && c != 'O' && c != 'E') {
		if (c != '\r' && c != '\n' && c != 0x06u) {	// 0x06: the APRS board's ACK before its +READY
			b->errors++;
		}
		return;
	}
	if (c == '\n') {
		if (b->n > BT_AT_LINE_MAX) {
			b->errors++;
		} else {
			uint16_t n = b->n < BT_AT_LINE_KEEP ? b->n : (uint16_t)(BT_AT_LINE_KEEP - 1u);
			if (n > 0 && b->line[n - 1u] == '\r') {
				n--;
			}
			b->line[n] = '\0';
			b->n = 0;
			bt_at_line(b, b->line);
		}
		b->n = 0;
		return;
	}
	if (b->n < BT_AT_LINE_KEEP) {
		b->line[b->n] = (char)c;
	}
	if (b->n <= BT_AT_LINE_MAX) {
		b->n++;
	}
	// The board's frame follows "+APRS:" at once, binary and without a line end
	if (b->n == 6u && memcmp(b->line, "+APRS:", 6u) == 0) {
		b->present = true;
		b->aprs_board = true;
		b->in = BT_AT_IN_APRS;
		b->n = 0;
		b->crc = 0xFFFFu;
		b->aprs_last = 0;
		b->aprs_body = false;
	}
}

// The header of a send into a tunnel, AT+ADATA=<ch>,<len> (or AT+DATA=) and CR LF, then the len payload bytes go out.
// Returns the header's length (BT_AT_SEND_HEADER at most). The reply (OK, or ERR without a link) settles the data link
#define BT_AT_SEND_HEADER	17u
static inline uint8_t bt_at_tunnel_header(bt_at_t *b, char out[BT_AT_SEND_HEADER], bool data, uint8_t ch, uint16_t len)
{
	if (len > BT_AT_PAYLOAD_MAX) {
		len = BT_AT_PAYLOAD_MAX;
	}
	if (ch > 99u) {
		ch = 0;
	}
	uint8_t k = data ? 8u : 9u;
	memcpy(out, data ? "AT+DATA=" : "AT+ADATA=", k);
	out[k++] = (char)('0' + ch / 10u);
	out[k++] = (char)('0' + ch % 10u);
	out[k++] = ',';
	out[k++] = (char)('0' + len / 100u);
	out[k++] = (char)('0' + len / 10u % 10u);
	out[k++] = (char)('0' + len % 10u);
	out[k++] = '\r';
	out[k++] = '\n';
	b->send_wait = true;
	return k;
}

// The hand mic's answer: tunnel 01 (BT_AT_SEND_HEADER bytes)
static inline void bt_at_send_header(bt_at_t *b, char out[BT_AT_SEND_HEADER], uint16_t len)
{
	(void)bt_at_tunnel_header(b, out, false, 1u, len);
}

// An answer in the tunnel the last payload came in
static inline uint8_t bt_at_reply_header(bt_at_t *b, char out[BT_AT_SEND_HEADER], uint16_t len)
{
	return bt_at_tunnel_header(b, out, b->tunnel_data, b->tunnel_ch, len);
}

#endif
