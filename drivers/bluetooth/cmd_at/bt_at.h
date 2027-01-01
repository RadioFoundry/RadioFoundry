// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The AT+ command set's parser (docs/spec/bluetooth.md 2): a module that speaks AT lines on a UART, taken a byte at a
// time from a UART interrupt into the shared state (bt_state.h: links, scans, PTT, the data link) and this command
// set's own (bt_at_t: the tunnels, the add-on board, the module's role and restarts). Pure and allocation free, so the
// host tests run it.
//
// The radio asks with BT_AT_PROBE ("AT+VER?"); the module answers lines that start with '+', 'O' (OK) or 'E' (ERR)
// and end with LF (a CR before it is dropped). A line may be BT_AT_LINE_MAX bytes long; its first BT_AT_LINE_KEEP are
// kept, which hold every field read here. A longer line is dropped whole (an error). Any line counts as the module
// answering.
//
// An APRS add-on board between the radio and the module relays both ways. It answers AT+BTON (the module on behind
// it) itself with +BTON, and puts its own version after "+VER:": "+VER:APRSV200ET12_..." is the board (V200) and
// the module (the rest). It also sends each APRS frame it decodes as "+APRS:" and the frame in binary (flag 0x7E,
// AX.25 with its FCS, flag 0x7E) without a line end, length or byte stuffing: 0x7E in the packet's text looks like the
// closing flag. So the frame ends when the line goes quiet, and only what follows the last flag is read as lines.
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
// source and the Monitor key, so a link lost mid-transmission doesn't hold the transmitter on. Lost bytes let go of what
// is held (bt_error).
//
// A payload is the data link's (bt_state.h bt_data_byte, bt_data_end): +ADATA a speaker mic's or a classic host's,
// +DATA a Low Energy host's. An answer goes back in the tunnel the last payload came in (bt_at_reply_header).
//
// Links: +CONN (either separator) with an address adds the device to the linked list (a query's answer too: the link
// is up), +DISC or the all-zero address takes it or them off, +READY clears them. A host's serial data link (+CONN and
// +DISC with the profile word SPP, also for a Low Energy host writing the module's data characteristic) takes no entry:
// it marks the data link up and down, and leaves the other links and their PTT alone. A link that prints neither: the
// first payload in a tunnel (+ADATA or +DATA) marks a data link up, and ERR to a send (bt_at_send_header) marks it
// down. The board uses both to know the module serves nobody and may be powered off for
// a while.
//
// What each link may do (HAL_BT_USE_*) is the core's to say (bt_allow); a new link may do nothing until then. PTT
// counts only from a link allowed it: the PTT button's from the Low Energy link, the hands-free button's from a
// classic one, the hand microphone's from the data link (its named device, else a linked device that carries data).
//
// Pairing (docs/spec/bluetooth.md 4): a scan's devices arrive as +SCAN:<address>,<class>,<rssi>,<name>, the all-zero
// address ends it (a full list keeps the strongest); the module's PIN (+PIN), its name (+LENAME), the PTT button's
// battery (+PTTBATT) and whether its audio link is open (+AUDIO) are kept for the menus.
#ifndef BT_AT_H
#define BT_AT_H

#include "bluetooth/bt_state.h"

#define BT_AT_PROBE		"AT+VER?\r\n"
#define BT_AT_PAYLOAD_MAX	999u	// a tunnel's length field has 1-3 digits
#define BT_AT_DATA_MAX		99u	// the longest Low Energy write the module passes on whole (bluetooth.md 6)
#define BT_AT_APRS_MAX		404u	// an AX.25 frame with 8 digipeaters, 256 bytes of text and the FCS, and lines after it
#define BT_AT_NAME_DEFAULT	"ELET_"	// how the name the module came with starts ("ELET_AGHF17E4": its address's end)
#define BT_AT_NAME_DEFAULT_2	"ET25SE_BLE_"	// the same from another version of the module
#define BT_AT_BOARD_VER		5u	// "V200" and its terminator

// What the last reply was (bt_t.reply), for the set-up's waits (bt_at_session.h)
enum {
	BT_AT_R_READY = BT_R_CMDSET, BT_AT_R_PIN, BT_AT_R_LENAME, BT_AT_R_CONN, BT_AT_R_BTON, BT_AT_R_AGHF,
};

// Where the next byte goes (bt_t.in)
enum { BT_AT_IN_MIC = BT_IN_LINE + 1u, BT_AT_IN_DATA, BT_AT_IN_APRS };

// This command set's own state, beside the shared one (bt_t)
typedef struct {
	uint16_t crc;			// an APRS frame's FCS so far (BT_AT_IN_APRS)
	uint8_t aprs_tail;		// bytes since the last flag (BT_AT_IN_APRS), kept in bt_t.line
	uint8_t aghf;			// the role +AGHF last reported, plus 1; 0 unknown (bt_at_aghf)
	uint8_t readies;		// +READY lines (wraps): the module restarted
	uint8_t tunnel_ch;		// the last payload's tunnel: its channel number
	uint8_t aprs_data;		// how much of "ATA:" was just seen, 4 for good: a tunnel's header may have come
	bool aprs_good : 1;		// the FCS was good at the last flag
	bool line_lost : 1;		// a line was lost to a UART error: the poll asks for the links (bt_at_stall)
	bool lost_ask : 1;		// bytes were lost: the links are asked for once the line stays whole (bt_at_lost)
	uint8_t lost_n : 3;		// questions since the line last stayed whole for BT_AT_LOST_RESET_MS: each doubles the wait
	bool aprs_board : 1;		// an APRS add-on board relays the module
	char board_ver[BT_AT_BOARD_VER];	// the APRS board's version, "" without one
	uint32_t aprs_frames, aprs_bad;	// the board's APRS frames: FCS good, and bad or cut short
	uint32_t lost_ms;		// when bytes were last lost
} bt_at_t;

static inline void bt_at_init(bt_at_t *a)
{
	memset(a, 0, sizeof(*a));
}

// The module's role as last reported (0 normal), -1 not known since its last restart
static inline int8_t bt_at_aghf(const bt_at_t *a)
{
	return (int8_t)(a->aghf - 1);
}

// A UART error (overrun, framing, noise): the line, payload or frame under way is lost. A payload's count is wrong
// then, and a lost header leaves its payload without one, so all but a line that is surely no header (+ADATA, +DATA)
// skips to the next quiet moment
static inline void bt_at_error(bt_at_t *a, bt_t *b)
{
	if (b->in == BT_AT_IN_APRS) {
		a->aprs_bad++;
	}
	bool line = b->in == BT_IN_LINE && b->n >= 2u && b->line[1] != 'A' && b->line[1] != 'D';
	a->line_lost = a->line_lost || b->in == BT_IN_LINE;	// it may have been a link's start or end
	bt_error(b);
	if (!line) {
		bt_skip(b);
	}
}

// The text after "+VER:": with the board in front, "APRS" and its 4-byte version ("V200") come first
static inline void bt_at_version(bt_at_t *a, bt_t *b, const char *v)
{
	a->aprs_board = bt_starts(v, "APRS");
	if (a->aprs_board) {
		v += 4;
		if (*v == 'V' && strlen(v) >= 4u) {
			bt_copy(a->board_ver, sizeof(a->board_ver), v, 4u);
			v += 4;
		} else {
			a->board_ver[0] = '\0';
		}
	}
	bt_copy(b->module_ver, sizeof(b->module_ver), v, strlen(v));
}

// A tunnel's header line: "+ADATA:nn,len" or "+DATA:00,len"
static inline void bt_at_tunnel(bt_at_t *a, bt_t *b, const char *s, uint8_t in)
{
	const char *c = strchr(s, ',');
	int32_t len = c != NULL ? bt_number(c + 1) : -1;
	if (len > 0 && len <= (int32_t)BT_AT_PAYLOAD_MAX) {
		int32_t ch = bt_number(strchr(s, ':') + 1);
		b->payload = (uint16_t)len;
		b->in = in;
		a->tunnel_ch = ch >= 0 && ch <= 99 ? (uint8_t)ch : 0u;
		b->data_le = in == BT_AT_IN_DATA;
		b->host_le = b->host_le || (b->data_le && !bt_addr_zero(b->data_addr));
	}
	if (len > (int32_t)(in == BT_AT_IN_DATA ? BT_AT_DATA_MAX : BT_AT_PAYLOAD_MAX)) {
		b->errors++;	// it arrives cut short, so its count runs into the lines after it
		bt_skip(b);
	}
}

// The role a linked entry came up in, as bt_kind_of_link gives it for the module's role names
// The role a link's profile word names (bt_is_profile): its BT_LINK_ROLE_* bit, 0 for a device name or none
static inline uint8_t bt_role_word(const char *name)
{
	return bt_starts(name, "PTT") ? BT_LINK_ROLE_PTT : bt_starts(name, "HOST") ? BT_LINK_ROLE_PHONE :
	       strcmp(name, "AG") == 0 || strcmp(name, "HF") == 0 ? BT_LINK_ROLE_AG : 0u;
}

// Entry i's links in the roles of bit ended (those it held): what came over them is let go. The PTT role carried the
// button's press; the host and classic roles the classic tunnel's PTT line, Monitor and the mic's opening; a classic
// role the hands-free button too. True when the entry holds no role left: the caller drops it (bt_roles_drop)
static inline bool bt_role_end(bt_t *b, uint8_t i, uint8_t bit)
{
	uint8_t had = b->linked[i].flags & bit;
	if (had != 0u) {
		b->linked[i].flags &= (uint8_t)~had;
		if ((had & BT_LINK_ROLE_PTT) != 0u) {
			b->fob_ptt = false;
		}
		if ((had & BT_LINK_ROLE_AG) != 0u) {
			b->hf_ptt = false;
		}
		if ((had & (BT_LINK_ROLE_AG | BT_LINK_ROLE_PHONE)) != 0u) {
			b->mic_ptt = false;	// a classic link may have carried the tunnel: the button's link carries none
			b->monitor = false;
			b->mic_open = false;
		}
	}
	return (b->linked[i].flags & BT_LINK_ROLES) == 0u;
}

// Entries left with no role go. True when one did
static inline bool bt_roles_drop(bt_t *b)
{
	uint8_t k = 0;
	bool mic = false;
	for (uint8_t i = 0; i < b->links; i++) {
		if ((b->linked[i].flags & BT_LINK_ROLES) != 0u) {
			b->linked[k++] = b->linked[i];
		} else {
			mic = mic || b->linked[i].kind == HAL_BT_KIND_MIC;
		}
	}
	if (k == b->links) {
		return false;
	}
	b->links = k;
	b->link_gen++;
	bt_mic_left(b, mic);
	return true;
}

// +CONN with the all-zero address and a role (a query's answer: AG, PTT..., HOST...): that role's links are down,
// the others stay. SPP: the host is down, and an entry a query gave it in the host role. With no role: every link
static inline void bt_at_link_none(bt_t *b, const char *role)
{
	bool spp = strcmp(role, "SPP") == 0;
	bool host = !bt_addr_zero(b->data_addr);
	uint8_t bit = role[0] == '\0' ? BT_LINK_ROLES : spp ? BT_LINK_ROLE_PHONE : bt_role_word(role);
	bool off = (bit & BT_LINK_ROLE_AG) != 0u && b->off_n != 0u;
	for (uint8_t i = 0; i < b->links; i++) {
		// By the role it linked in: a phone found by a search and linked as AG isn't the host
		if (!spp || (host && memcmp(b->linked[i].addr, b->data_addr, 6) == 0)) {
			(void)bt_role_end(b, i, bit);
		}
	}
	if (off) {
		b->mic_open = false;	// a classic link ended: the one that kept it may be gone, no other gets the opening
	}
	if (role[0] == '\0' || (bit & BT_LINK_ROLE_PTT) != 0u) {
		b->fob_ptt = false;
	}
	if ((bit & BT_LINK_ROLE_AG) != 0u) {
		b->hf_ptt = false;
		bt_off_list_clear(b);	// the module ends every classic link at once, before the mic is judged again
	}
	bool dropped = bt_roles_drop(b);
	if (off && !dropped) {
		bt_mic_left(b, false);
	}
	if (role[0] == '\0') {
		b->mic_ptt = false;	// a role with nothing to end, a query's usual answer, keeps them: a held PTT goes on
		b->monitor = false;
	}
	if ((role[0] == '\0' || spp) && host) {	// whether the module lists a Low Energy host under HOST isn't known
		b->data_link = false;	// a tunnel with no address rides a classic link: that one stays
		bt_host_gone(b);	// no host up: its +DISC may have been lost (bt_at_stall's query)
	}
}

// +CONN with an address: the device linked (again: the list keeps one entry), the all-zero address that role down
static inline void bt_at_link(bt_t *b, const char *s)
{
	uint8_t a[6];
	if (!bt_addr(s, a)) {
		return;		// a query's answer without a link
	}
	const char *name = s[12] == ',' ? s + 13 : "";
	if (bt_addr_zero(a)) {
		bt_at_link_none(b, name);
		return;
	}
	if (strcmp(name, "SPP") == 0) {
		b->data_link = true;	// a host: the data link, no entry
		// a query gave it one in the host role before this line came: that role is the data link now, no link
		// ended (nothing is let go). The same device's other links keep the entry
		int i = bt_peer_find(b->linked, b->links, a);
		if (i >= 0) {
			b->linked[i].flags &= (uint8_t)~BT_LINK_ROLE_PHONE;
			(void)bt_roles_drop(b);
		}
		if (memcmp(b->data_addr, a, 6) != 0) {
			memcpy(b->data_addr, a, 6);
			b->data_uses = 0;	// nothing until the core says
			b->host_le = false;
			b->host_judged = false;
			b->link_gen++;
		}
		return;
	}
	uint8_t role = bt_role_word(name);
	if (role == BT_LINK_ROLE_PHONE && memcmp(a, b->data_addr, 6) == 0) {
		return;		// the host may show in a query's HOSTDEVICE line too: that role has no entry
	}
	int e = bt_peer_find(b->linked, b->links, a);
	if (e >= 0) {
		b->linked[e].flags |= role != 0u ? role : BT_LINK_ROLE_AG;	// another link of the same device
		return;
	}
	bool classic = bt_kind_hf(bt_kind_of_link(name));	// may send the hands-free button
	if (classic) {
		b->hf_ptt = false;	// a press before counts for nobody now: the button's owner may have changed
	}
	if (b->links >= BT_LINKED_MAX) {
		if (classic) {
			bt_off_list_add(b, a);	// no entry: nothing allowed it
		}
		return;
	}
	bt_off_list_drop(b, a);	// off the list before, an entry now
	bool other = !bt_addr_zero(b->data_addr) && !b->host_le;	// the data may be another one's: a classic host,
	for (uint8_t i = 0; i < b->links; i++) {
		other = other || b->linked[i].kind != HAL_BT_KIND_PTT;	// or any device but a PTT button
	}
	bt_peer_t *p = &b->linked[b->links++];
	memset(p, 0, sizeof(*p));
	memcpy(p->addr, a, 6);
	p->kind = bt_kind_of_link(name);
	p->flags = role != 0u ? role : BT_LINK_ROLE_AG;	// a link naming no role is a classic one
	int f = bt_peer_find(b->scan, b->scan_n, a);
	if (f >= 0) {
		if (p->kind == HAL_BT_KIND_OTHER) {
			p->kind = b->scan[f].kind;	// the class it was found with
		}
		memcpy(p->name, b->scan[f].name, sizeof(p->name));
	}
	if (name[0] != '\0' && !bt_is_profile(name)) {
		bt_name(p->name, name);
	}
	if (b->data_kind == HAL_BT_KIND_MIC && !other) {
		bt_mic_is(b);	// the mic's data came first
	}
	b->link_gen++;
}

// +DISC: the device off the list (the all-zero address or none: every link). PTT from anywhere ends with it
static inline void bt_at_unlink(bt_t *b, const char *s)
{
	uint8_t a[6];
	bool addr = bt_addr(s, a);
	const char *role = addr && s[12] == ',' ? s + 13 : "";
	if (addr && strcmp(role, "SPP") == 0) {
		b->data_link = false;
		bt_host_gone(b);
		// with it an entry a query gave it in the host role: the same device's other links keep the entry
		int h = bt_peer_find(b->linked, b->links, a);
		if (h >= 0) {
			(void)bt_role_end(b, (uint8_t)h, BT_LINK_ROLE_PHONE);
			(void)bt_roles_drop(b);
		}
		return;
	}
	bt_release(b);
	if (!addr || bt_addr_zero(a)) {
		b->links = 0;
		bt_off_list_clear(b);
		b->mic_open = false;
		bt_mic_left(b, true);
	} else {
		// The role it names ends (a device name or none: every one). One the entry doesn't hold ends nothing: its
		// other links are still up
		uint8_t bit = bt_role_word(role);
		int i = bt_peer_find(b->linked, b->links, a);
		if (i >= 0) {
			(void)bt_role_end(b, (uint8_t)i, bit != 0u ? bit : BT_LINK_ROLES);
			(void)bt_roles_drop(b);
		} else {
			uint8_t off = b->off_n;
			bt_off_list_drop(b, a);
			if (off > BT_OFF_LIST_MAX || b->off_n != off) {
				b->mic_open = false;	// an unlisted classic link ended, or maybe one
				bt_mic_left(b, false);
			}
		}
	}
	if (b->links == 0 && bt_addr_zero(b->data_addr)) {
		b->data_link = false;	// a tunnel with no address rides a link: none is left
	}
}

// +SCAN:<address>,<class>,<rssi>,<name>: a device found (once per address), the all-zero address the scan's end
static inline void bt_at_scan_line(bt_t *b, const char *s)
{
	uint8_t a[6];
	if (!bt_addr(s, a)) {
		return;
	}
	if (bt_addr_zero(a)) {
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
	uint32_t cod = 0;
	bool class_ok = k >= 2u;
	for (unsigned j = 0; class_ok && j < 6u; j++) {
		int h = bt_hex(f[0][j]);
		class_ok = h >= 0;
		cod = cod << 4 | (uint32_t)(h < 0 ? 0 : h);
	}
	bt_scan_add(b, a, class_ok ? bt_kind_of_class(cod) : HAL_BT_KIND_OTHER, k >= 2u ? bt_rssi(f[1]) : 0,
		    k == 3u ? f[2] : k > 0u ? f[k - 1u] : "");
}

// A whole line from the module
static inline void bt_at_line(bt_at_t *a, bt_t *b, const char *s)
{
	b->lines++;
	b->present = true;
	if (strcmp(s, "OK") == 0) {
		bt_reply(b, BT_R_OK);
	} else if (strcmp(s, "ERR") == 0 || bt_starts(s, "+ERROR")) {
		bt_reply(b, BT_R_ERR);
	} else if (bt_named(s, "+VER")) {
		bt_at_version(a, b, s + 5);
		bt_reply(b, BT_R_VER);
	} else if (bt_named(s, "+PTTKEY")) {
		if (s[8] == '1') {
			b->fob_ptt = b->fob_toggle ? !b->fob_ptt : true;
		} else if (s[8] == '0' && !b->fob_toggle) {
			b->fob_ptt = false;
		}
	} else if (bt_named(s, "+PTTBATT")) {
		bt_field(b->ptt_batt, sizeof(b->ptt_batt), s + 9);
	} else if (strcmp(s, "+HFREQ:1") == 0) {
		b->hf_ptt = !b->hf_ptt && (bt_hf_uses(b) & HAL_BT_USE_PTT) != 0u;	// a press nobody may make clears it
	} else if (strcmp(s, "+HFREQ:0") == 0) {
		b->hf_ptt = false;
	} else if (bt_starts(s, "+ADATA:")) {
		bt_at_tunnel(a, b, s, BT_AT_IN_MIC);
	} else if (bt_starts(s, "+DATA:")) {
		bt_at_tunnel(a, b, s, BT_AT_IN_DATA);
	} else if (strcmp(s, "+READY") == 0) {
		bt_release(b);
		b->links = 0;
		bt_off_list_clear(b);
		b->data_link = false;
		b->data_kind = HAL_BT_KIND_OTHER;
		bt_host_gone(b);
		b->send_wait = false;
		b->scanning = false;
		a->readies++;
		a->aghf = 0;	// restarted: its role is asked again
		bt_reply(b, BT_AT_R_READY);
	} else if (bt_named(s, "+AGHF")) {
		a->aghf = s[6] >= '0' && s[6] <= '9' && s[7] == '\0' ? (uint8_t)(s[6] - '0' + 1) : 0u;
		bt_reply(b, BT_AT_R_AGHF);
	} else if (strcmp(s, "+BTON") == 0) {
		bt_reply(b, BT_AT_R_BTON);
	} else if (bt_named(s, "+PIN")) {
		bt_field(b->pin, sizeof(b->pin), s + 5);
		bt_reply(b, BT_AT_R_PIN);
	} else if (bt_named(s, "+LENAME")) {
		bt_name(b->name, s + 8);
		bt_reply(b, BT_AT_R_LENAME);
	} else if (bt_named(s, "+AUDIO")) {
		b->audio = s[7] == '1';
	} else if (bt_named(s, "+SCAN")) {
		bt_at_scan_line(b, s + 6);
	} else if (bt_named(s, "+DISC")) {
		bt_at_unlink(b, s + 6);
		bt_reply(b, BT_AT_R_CONN);
	} else if (bt_named(s, "+CONN")) {
		bt_at_link(b, s + 6);
		bt_reply(b, BT_AT_R_CONN);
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


// A byte of the board's APRS frame. Any flag may be the closing one (its text may hold one, even where the FCS checks
// good): the frame goes on until the line is quiet (bt_at_stall)
static inline void bt_at_aprs_byte(bt_at_t *a, bt_t *b, uint8_t c)
{
	if (c == 0x7Eu) {
		if (b->n == 0) {
			return;		// a leading flag
		}
		a->aprs_good = a->crc == BT_AT_FCS_GOOD;
		a->aprs_tail = 0;
	} else if (a->aprs_tail < BT_LINE_KEEP) {
		b->line[a->aprs_tail++] = (char)c;
	}
	if (a->aprs_data < 4u) {
		a->aprs_data = c == (uint8_t)"ATA:"[a->aprs_data] ? (uint8_t)(a->aprs_data + 1u) : c == 'A';
	}
	a->crc = bt_at_fcs(a->crc, c);
	if (++b->n > BT_AT_APRS_MAX) {
		a->aprs_bad++;		// no end in sight
		bt_skip(b);
	}
}

// One received byte
static inline void bt_at_byte(bt_at_t *a, bt_t *b, uint8_t c)
{
	if (b->in == BT_AT_IN_APRS) {
		bt_at_aprs_byte(a, b, c);
		return;
	}
	if (b->in == BT_IN_SKIP) {
		b->n++;
		return;
	}
	if (b->in != BT_IN_LINE) {
		bt_data_byte(b, c);
		if (b->n >= b->payload) {
			bt_data_end(b, b->in == BT_AT_IN_MIC);
			b->n = 0;
			b->in = BT_IN_LINE;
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
		if (bt_line_end(b)) {
			bt_at_line(a, b, b->line);
		}
		return;
	}
	bt_line_add(b, c);
	// The board's frame follows "+APRS:" at once, binary and without a line end
	if (b->n == 6u && memcmp(b->line, "+APRS:", 6u) == 0) {
		b->present = true;
		a->aprs_board = true;
		b->in = BT_AT_IN_APRS;
		b->n = 0;
		b->frame_quiet = true;
		b->frame_gap = false;
		a->crc = 0xFFFFu;
		a->aprs_tail = 0;
		a->aprs_data = 0;
		a->aprs_good = false;
	}
}

// Lost bytes may have held a link's start or end: true once the line stays whole for a wait, to ask for the links then.
// One question for a burst of losses, and each question doubles the next wait (to 32 s): while bytes keep being lost,
// each answer may be lost too and ask again. The wait starts over after BT_AT_LOST_RESET_MS with nothing lost
#define BT_AT_LOST_MS		500u
#define BT_AT_LOST_N_MAX	6u
#define BT_AT_LOST_RESET_MS	60000u
static inline bool bt_at_lost(bt_at_t *a, bool lost, uint32_t now)
{
	if (lost) {
		if (!a->lost_ask && (int32_t)(now - a->lost_ms) >= (int32_t)BT_AT_LOST_RESET_MS) {
			a->lost_n = 0;
		}
		a->lost_ask = true;
		a->lost_ms = now;
		return false;
	}
	// Signed: the interrupt may stamp a loss after the poll read its time (bt_dev_byte's stall)
	if (!a->lost_ask || (int32_t)(now - a->lost_ms) < (int32_t)(BT_AT_LOST_MS << a->lost_n)) {
		return false;
	}
	a->lost_ask = false;
	if (a->lost_n < BT_AT_LOST_N_MAX) {
		a->lost_n++;
	}
	return true;
}

// An APRS frame ends: whole lines after its last flag are the module's. Not with a tunnel's header in it: the last flag
// may be a byte of that payload. True when bytes after the frame were dropped: they may have held link lines
static inline bool bt_at_aprs_end(bt_at_t *a, bt_t *b)
{
	b->frame_quiet = false;
	b->frame_gap = false;
	if (a->aprs_good) {
		a->aprs_frames++;
	} else {
		a->aprs_bad++;
	}
	uint8_t n = a->aprs_tail;
	bool flag = b->n > n;
	b->n = 0;
	b->in = BT_IN_LINE;
	if (n == 0u) {
		return false;
	}
	if (flag && n < BT_LINE_KEEP && a->aprs_data < 4u && b->line[n - 1u] == '\n') {
		for (uint8_t i = 0; i < n; i++) {
			bt_at_byte(a, b, (uint8_t)b->line[i]);	// written no further than read
		}
		return false;
	}
	bt_lost(b);	// a release may be among them
	return true;
}

// From the poll, under the parser's lock (bt_stall), and before a byte that ends a frame's quiet (bt_dev_byte). The
// board sends a frame in one burst: BT_SKIP_QUIET_MS of quiet ends it, before what a host or a microphone writes next.
// True as bt_at_aprs_end
static inline bool bt_at_stall(bt_at_t *a, bt_t *b, uint32_t now)
{
	if (b->in != BT_AT_IN_APRS) {
		bt_stall(b, now);
		return false;
	}
	if ((int32_t)(now - b->stall_ms) < (int32_t)BT_SKIP_QUIET_MS) {
		return false;
	}
	return bt_at_aprs_end(a, b);
}

// The header of a send into a tunnel, AT+ADATA=<ch>,<len> (or AT+DATA=) and CR LF, then the len payload bytes go out.
// Returns the header's length (BT_AT_SEND_HEADER at most). The reply (OK, or ERR without a link) settles the data link
#define BT_AT_SEND_HEADER	17u
static inline uint8_t bt_at_tunnel_header(bt_t *b, char out[BT_AT_SEND_HEADER], bool data, uint8_t ch, uint16_t len)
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

// The speaker mic's answer: tunnel 01 (BT_AT_SEND_HEADER bytes)
static inline void bt_at_send_header(bt_t *b, char out[BT_AT_SEND_HEADER], uint16_t len)
{
	(void)bt_at_tunnel_header(b, out, false, 1u, len);
}

// An answer in the tunnel the last payload came in
static inline uint8_t bt_at_reply_header(const bt_at_t *a, bt_t *b, char out[BT_AT_SEND_HEADER], uint16_t len)
{
	bool le = bt_reply_le(b);	// a Low Energy host's answer after a classic payload: its tunnel's channel, 00
	return bt_at_tunnel_header(b, out, le, le && !b->data_le ? 0u : a->tunnel_ch, len);
}

#endif
