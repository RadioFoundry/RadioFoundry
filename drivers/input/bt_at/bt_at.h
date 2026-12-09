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
// Links: +CONN= with an address counts one up, +DISC= or the all-zero address one down, +READY clears them. A phone's
// serial link prints neither: the first payload in a tunnel (+ADATA or +DATA) marks a data link up, and ERR to a send
// (bt_at_send_header) marks it down. The board uses both to know the module serves nobody and may be powered off for
// a while.
#ifndef BT_AT_H
#define BT_AT_H

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#define BT_AT_PROBE		"AT+VER?\r\n"
#define BT_AT_LINE_MAX		300u	// the longest line taken (a scan result or a connection with a long name)
#define BT_AT_LINE_KEEP		64u	// the bytes of it kept: every field read sits in them
#define BT_AT_PAYLOAD_MAX	999u	// a tunnel's length field has 1-3 digits
#define BT_AT_APRS_MAX		340u	// an AX.25 frame with 8 digipeaters, 256 bytes of text and the FCS; longer: lost sync
#define BT_AT_LINKS_MAX		8u	// a count past the module's own limit: a lost +DISC can't wrap it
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
	bool aprs_body;			// the control and PID seen: the next flag ends the frame
	bool present;			// the module (or the board in front of it) has answered
	bool aprs_board;		// an APRS add-on board relays the module
	bool fob_ptt, hf_ptt, mic_ptt;	// the three PTT sources
	bool monitor;			// the hand mic's Monitor key held (+KEY=03 until +KEY=04)
	bool data_link;			// a tunnel payload came in since the last restart, and no send was refused
	bool peer;			// a device is connected: +CONN:address (the BT01's form; also a query's answer), until
					// +DISC: or +READY. For the status icon only
	char peer_addr[13];		// the hand mic's address (the AG slot of +CONN:), "" with none: the Bluetooth
					// screen shows it and Disconnect names it (AT+DISC=address)
	bool send_wait;			// a send (bt_at_send_header) waits for its OK or ERR
	bool mic_hello;			// the hand mic asked whether a radio is there (+BT MIC): the board answers
	bool req_new;			// a binary payload came (the BT01's check, bt01_link.h): the board answers
	uint8_t req[16];		// its first bytes (the BT01's hello is 16)
	uint16_t req_n;			// its length
	int8_t detents;			// knob steps from +KEY=01 / 02 not taken yet (bt_at_detents)
	uint8_t key;			// the last +KEY code, 0 for none yet
	uint8_t reply;			// bt_at_reply_t of the last reply
	uint8_t replies;		// replies taken (wraps): a new one since a send
	uint8_t readies;		// +READY lines (wraps): the module restarted
	uint8_t links;			// links up (key fob, hand mic, headset, host), BT_AT_LINKS_MAX at most
	uint8_t aghf;			// the role +AGHF last reported, plus 1; 0 unknown (bt_at_aghf)
	char board_ver[BT_AT_BOARD_VER];	// the APRS board's version, "" without one
	char module_ver[BT_AT_MODULE_VER];	// the module's version, "" before +VER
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

static inline bool bt_at_ptt(const bt_at_t *b)
{
	return b->fob_ptt || b->hf_ptt || b->mic_ptt;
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

// A Bluetooth address of 12 hex digits all '0': a link that ended
static inline bool bt_at_no_address(const char *s)
{
	for (unsigned i = 0; i < 12u; i++) {
		if (s[i] != '0') {
			return false;
		}
	}
	return true;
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

// A whole payload: the hand mic's lines (each ended by CR, LF or the payload's end), else data
static inline void bt_at_payload(bt_at_t *b, bool mic)
{
	uint16_t n = b->n < BT_AT_LINE_KEEP ? b->n : (uint16_t)(BT_AT_LINE_KEEP - 1u);
	b->line[n] = '\0';
	b->data_link = true;
	if (mic && b->n > 0 && b->line[0] != '+') {	// binary, not the mic's lines
		memcpy(b->req, b->line, sizeof(b->req));
		b->req_n = b->n;
		b->req_new = true;
		if ((uint8_t)b->line[0] == 0x56u && b->n >= 2u) {	// the BT01 past its check: 56 01 PTT down, 56 00 up
			b->mic_ptt = b->line[1] == 0x01;
		}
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
		b->payload = (uint16_t)len;
		b->in = in;
	}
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
			b->fob_ptt = true;
		} else if (s[8] == '0') {
			b->fob_ptt = false;
		}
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
		b->peer = false;
		b->peer_addr[0] = '\0';
		b->send_wait = false;
		b->readies++;
		b->aghf = 0;	// restarted: its role is asked again
		bt_at_reply(b, BT_AT_R_READY);
	} else if (bt_at_named(s, "+AGHF")) {
		b->aghf = s[6] >= '0' && s[6] <= '9' && s[7] == '\0' ? (uint8_t)(s[6] - '0' + 1) : 0u;
		bt_at_reply(b, BT_AT_R_AGHF);
	} else if (strcmp(s, "+BTON") == 0) {
		bt_at_reply(b, BT_AT_R_BTON);
	} else if (bt_at_named(s, "+PIN")) {
		bt_at_reply(b, BT_AT_R_PIN);
	} else if (bt_at_named(s, "+LENAME")) {
		bt_at_reply(b, BT_AT_R_LENAME);
	} else if (bt_at_starts(s, "+DISC=") ||
		   (bt_at_starts(s, "+CONN=") && strlen(s) >= 18u && bt_at_no_address(s + 6))) {
		bt_at_release(b);
		if (b->links > 0) {
			b->links--;
		}
		bt_at_reply(b, BT_AT_R_CONN);
	} else if (bt_at_starts(s, "+CONN=") && strlen(s) >= 18u) {
		if (b->links < BT_AT_LINKS_MAX) {
			b->links++;
		}
		bt_at_reply(b, BT_AT_R_CONN);
	} else if (bt_at_starts(s, "+CONN:")) {
		// address, then ",AG" for the hand mic's slot (the query lists every slot, the empty ones all '0')
		bool ag = strlen(s) >= 18u && (s[18] == '\0' || strcmp(s + 18, ",AG") == 0);
		if (strlen(s) >= 18u && !bt_at_no_address(s + 6)) {
			b->peer = true;
			if (ag) {
				bt_at_copy(b->peer_addr, sizeof(b->peer_addr), s + 6, 12u);
			}
		} else if (ag) {
			b->peer = false;
			b->peer_addr[0] = '\0';
		}
		bt_at_reply(b, BT_AT_R_CONN);	// a query's answer, not an event
	} else if (bt_at_starts(s, "+DISC:")) {
		b->peer = false;
		b->peer_addr[0] = '\0';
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

// One received byte
static inline void bt_at_byte(bt_at_t *b, uint8_t c)
{
	if (b->in == BT_AT_IN_APRS) {
		bt_at_aprs_byte(b, c);
		return;
	}
	if (b->in != BT_AT_IN_LINE) {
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

// The header of a send into the serial tunnel, AT+ADATA=01,<len> and CR LF (BT_AT_SEND_HEADER bytes), then the len
// payload bytes go out. The reply (OK, or ERR without a link) settles the data link
#define BT_AT_SEND_HEADER	17u
static inline void bt_at_send_header(bt_at_t *b, char out[BT_AT_SEND_HEADER], uint16_t len)
{
	if (len > BT_AT_PAYLOAD_MAX) {
		len = BT_AT_PAYLOAD_MAX;
	}
	memcpy(out, "AT+ADATA=01,", 12u);
	out[12] = (char)('0' + len / 100u);
	out[13] = (char)('0' + len / 10u % 10u);
	out[14] = (char)('0' + len % 10u);
	out[15] = '\r';
	out[16] = '\n';
	b->send_wait = true;
}

#endif
