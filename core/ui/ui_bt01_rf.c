// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The radio's state for a BT01 mic running RadioFoundry's mic firmware (CONFIG_BT01_RF,
// drivers/input/bt_at/bt01_rf.h): signal, encryption, the caller, the supply, the band receiving. From the UI
// task (ui_app_tick), and the mic's radio key functions done here through the key map
#include "config.h"
#if CONFIG_BT_PTT && CONFIG_BT01_RF
#include <stdio.h>
#include <string.h>
#include "board.h"
#include "radio/radio.h"
#include "codeplug/codeplug.h"
#include "codeplug/codeplug_modes.h"
#include "input/input.h"
#include "input/keyassign.h"
#include "input/bt_at/bt01_rf.h"
#include "ui_screens.h"
#include "ui_nav.h"
#include "i18n.h"
#include "gfx.h"
#include "ui_bt01_rf.h"

#define RF_IDLE_MS	1000u	// the record's rate
#define RF_RX_MS	250u	// ... while a signal plays (the mic's signal bar)

static void put(char *d, size_t cap, const char *s)
{
	size_t n = strlen(s);
	if (n >= cap)
		n = cap - 1u;
	memcpy(d, s, n);
	d[n] = '\0';
}


static __attribute__((noinline)) void fill(const radio_view_t *v, uint32_t now, bt01_rf_info_t *i)
{
	memset(i, 0, sizeof *i);
	i->rx_band = 0xFFu;
#if CONFIG_DUAL_WATCH
	const ui_dual_t *d = &ui_st.dual;
	if (d->on) {
		i->dual = (uint8_t)(1u | (d->sel & 1u) << 1);
		i->rx_band = d->rx;	// UI_DUAL_NONE (0xFF) when nothing plays
	}
#endif
	bool rx = v->state == RS_RX, tx = v->state == RS_TX;
	if (rx)
		i->flags |= BT01_RF_RX;
	if (tx)
		i->flags |= BT01_RF_TX;
	if (rx && v->rssi_dbm < 0)
		i->rssi_dbm = (int8_t)(v->rssi_dbm < -127 ? -127 : v->rssi_dbm);
	i->supply_mv = v->supply_mv;
	if (ui_svc_features() & UI_FEAT_SMS) {
		uint16_t u = ui_svc_msg_unread();
		i->unread = (uint8_t)(u < 255u ? u : 255u);
	}
	// The channel's encryption, as Home shows it: an AES-256 channel, else a loaded privacy key (Home's "Priv" chip)
	const char *b = NULL;
#if CONFIG_DMR_AES
	if (v->ch.kind == CODEPLUG_KIND_DMR_AES)
		b = "AES256";
#endif
#if CONFIG_DMR
	if (b == NULL && v->ch.mode == RADIO_MODE_DMR && v->dmr.privacy)
		b = "Priv";
#endif
	if (b != NULL) {
		i->flags |= BT01_RF_ENC;
		put(i->badge, sizeof i->badge, b);
	}
	(void)now;
	if (!rx)
		return;
#if CONFIG_DMR
	if (v->ch.mode == RADIO_MODE_DMR && v->dmr.call.src != 0u) {
		const radio_dmr_call_t *c = &v->dmr.call;
		i->flags |= BT01_RF_DIGITAL;
		if (c->emergency)
			i->flags |= BT01_RF_EMERGENCY;
		i->caller_id = c->src;
		put(i->caller, sizeof i->caller, v->dmr.alias[0] != '\0' ? v->dmr.alias : c->src_name);
	}
#endif
}

// The mic's Zone list: up to BT01_RF_ZONES_N zone names from zone first (none past the last zone)
static __attribute__((noinline)) void zones(uint32_t first, uint8_t f[BT01_RF_INFO_LEN])
{
	static char names[BT01_RF_ZONES_N][BT01_RF_ZONE_NAME + 1u];
	uint8_t n = 0;
	while (n < BT01_RF_ZONES_N && first + n < 0xFFFFu && codeplug_zone_name((uint16_t)(first + n), names[n]))
		n++;
	input_bt_rf_info(f, bt01_rf_zones_frame((uint16_t)first, n, (const char (*)[BT01_RF_ZONE_NAME + 1u])names, f));
}

// --- The radio's menu on the mic: its list screens mirrored, its keys from the mic's ---
#define MR_PACE_MS	50u	// a row frame at most this often (the frame slot is one)
#define MR_SCAN_MS	300u	// the rows read again for changes this often
#define MR_IDLE_MS	15000u	// no REFRESH from the mic this long: it went (out of range, off)
#define MR_SLOTS	(1u + BT01_RF_ROWS)

static struct {
	bool on;
	bool more;		// a row went last pass: look again at once
	uint8_t gen, scr, depth;
	uint32_t seen, sent, scan;
	uint16_t sum[MR_SLOTS];	// what each slot last sent (0: send it)
} mr;

static void mr_op(uint8_t op, uint32_t now)
{
	mr.seen = now;
	if (op == BT01_RF_M_CLOSE) {
		mr.on = false;
		ui_go_home();
		return;
	}
	if (op == BT01_RF_M_OPEN || op == BT01_RF_M_REFRESH || !mr.on) {
		mr.on = true;
		memset(mr.sum, 0, sizeof mr.sum);
	}
	uint8_t a = 0, g = GESTURE_PRESS;
	switch (op) {
	case BT01_RF_M_OPEN:
		if (ui_depth() == 0u)
			a = ACT_SELECT;	// the main menu, as the radio's own key opens it
		break;
	case BT01_RF_M_UP:
		a = ACT_NAV_UP;
		break;
	case BT01_RF_M_DOWN:
		a = ACT_NAV_DOWN;
		break;
	case BT01_RF_M_SELECT:
		a = ACT_SELECT;
		break;
	case BT01_RF_M_HOLD:
		a = ACT_SELECT;
		g = GESTURE_LONG;
		break;
	case BT01_RF_M_BACK:
		a = ACT_BACK;
		break;
	default:
		if (op >= BT01_RF_M_DIGIT && op <= BT01_RF_M_DIGIT + 9u)
			a = (uint8_t)(ACT_DIGIT_0 + (op - BT01_RF_M_DIGIT));
		break;
	}
	if (a != 0u)
		(void)input_inject_action(a, g, 0);
}

// A row's text with its alternates (font.h) resolved: the longest that is at most fit long, else the shortest
static void alt_put(char *d, size_t cap, const char *s, size_t fit)
{
	bool more = true;
	for (int lv = 0; more && lv < 8; lv++) {
		size_t n = gfx_text_alt(s, lv, d, cap, &more);
		if (n <= fit)
			break;
	}
}

// Slot 0 the head, 1.. the rows around the focus
static void mr_row(uint8_t slot, bt01_rf_row_t *r)
{
	const ui_frame_t *f = ui_frame();
	const ui_scr_def_t *d = ui_scr[f->scr];
	memset(r, 0, sizeof *r);
	r->gen = mr.gen;
	bool list = ui_depth() != 0u && (d->flags & SF_LIST) && d->count != NULL && d->item != NULL && d->draw == NULL;
	r->kind = ui_depth() == 0u ? BT01_RF_SCR_HOME : list ? BT01_RF_SCR_LIST : BT01_RF_SCR_OTHER;
	r->count = list ? d->count() : 0u;
	r->focus = f->focus;
	if (slot == 0u) {
		r->row = BT01_RF_ROW_HEAD;
		const char *p = tr(d->prefix), *t = d->title != NULL ? d->title() : NULL;
		snprintf(r->label, sizeof r->label, "%s%s%s", p != NULL ? p : "",
			 p != NULL && p[0] != '\0' && t != NULL && t[0] != '\0' ? " " : "", t != NULL ? t : "");
		return;
	}
	uint16_t top = r->focus > BT01_RF_ROWS / 2u ? (uint16_t)(r->focus - BT01_RF_ROWS / 2u) : 0u;
	if (r->count <= BT01_RF_ROWS)
		top = 0;	// a short list: every row in view
	else if (top > r->count - BT01_RF_ROWS)
		top = (uint16_t)(r->count - BT01_RF_ROWS);
	r->row = (uint16_t)(top + slot - 1u);
	if (r->row >= r->count) {
		r->flags = 0x80u;	// past the last row: an empty slot
		return;
	}
	static ui_item_t it;	// static: the UI task's stack has no room
	memset(&it, 0, sizeof it);
	d->item(r->row, &it);
	r->flags = it.flags;
	r->num = it.num;
	alt_put(r->label, sizeof r->label, it.label, 26u);
	alt_put(r->value, sizeof r->value, it.value, 14u);
}

// True when a row frame went (the state frame waits)
static bool mr_tick(uint32_t now, uint8_t *f)
{
	if (!mr.on)
		return false;
	if (now - mr.seen > MR_IDLE_MS) {
		mr.on = false;
		if (ui_depth() != 0u)
			ui_go_home();	// the mic went mid-menu (out of range, off): the radio isn't left in it
		return false;
	}
	const ui_frame_t *fr = ui_frame();
	if (fr->scr != mr.scr || ui_depth() != mr.depth) {
		mr.scr = fr->scr;
		mr.depth = ui_depth();
		mr.gen++;
		memset(mr.sum, 0, sizeof mr.sum);
		mr.more = true;
	}
	if (now - mr.sent < MR_PACE_MS || (!mr.more && now - mr.scan < MR_SCAN_MS))
		return false;
	mr.scan = now;
	mr.more = false;
	static bt01_rf_row_t r;
	for (uint8_t k = 0; k < MR_SLOTS; k++) {
		mr_row(k, &r);
		bt01_rf_row_frame(&r, f);
		uint16_t s = 1u;
		for (unsigned i = 0; i + 1u < BT01_RF_INFO_LEN; i++)
			s = (uint16_t)(s * 31u + f[i]);
		if (s == 0u)
			s = 1u;
		if (s != mr.sum[k]) {
			mr.sum[k] = s;
			input_bt_rf_info(f, BT01_RF_INFO_LEN);
			mr.sent = now;
			mr.more = true;
			return true;
		}
	}
	return false;
}

// --- The settings on the mic: a copy of its own, kept current (bt01_rf.h 77 / 78) ---
#define SY_MAX		192u	// group heads and rows followed (past it: not sent)
#define SY_READS	4u	// rows read for a change at each tick

static struct {
	bool on;		// the mic asked (a SYNC): rows go to it from then on
	bool hot;		// the mic changed hot_g / hot_i: that row first
	uint8_t gen;
	uint8_t g, i;		// the next row read: group g, row i (BT01_RF_SET_HEAD: the group's head)
	uint8_t hot_g, hot_i;
	uint16_t k, total;	// the row's place in the pass, and the last pass's rows
	uint16_t sum[SY_MAX];	// what each place last sent (0: send it)
} sy;

static uint16_t frame_sum(const uint8_t *f)
{
	uint16_t s = 1u;
	for (unsigned i = 0; i + 1u < BT01_RF_INFO_LEN; i++)
		s = (uint16_t)(s * 31u + f[i]);
	return s != 0u ? s : 1u;
}

// Row i of group g as frame 78 in f, false past the group's end
static bool sy_frame(uint8_t g, uint8_t i, uint8_t *f)
{
	static bt01_rf_set_t r;
	const ui_item_t *it = ui_set_row(g, i, &r);
	if (it == NULL)
		return false;
	r.gen = sy.gen;
	alt_put(r.label, sizeof r.label, it->label, BT01_RF_SET_LABEL);
	alt_put(r.text, sizeof r.text, it->value, BT01_RF_SET_TEXT);
	bt01_rf_set_frame(&r, f);
	return true;
}

// Row i of group g's place in a pass
static uint16_t sy_place(uint8_t g, uint8_t i)
{
	uint16_t k = 0;
	for (uint8_t x = 0; x < g; x++)
		k = (uint16_t)(k + 1u + ui_set_item_count(x));
	return (uint16_t)(k + (i == BT01_RF_SET_HEAD ? 0u : 1u + i));
}

static void sy_op(uint32_t a, uint8_t id)
{
	uint8_t op = (uint8_t)(a >> 30), g = (uint8_t)((a >> 25) & 0x1Fu), i = (uint8_t)((a >> 18) & 0x7Fu);
	int32_t v = (int32_t)(a << 14) >> 14;	// 18 bits, signed
	sy.on = true;
	if (op == BT01_RF_S_SYNC) {
		memset(sy.sum, 0, sizeof sy.sum);	// every row again
		sy.g = 0;
		sy.i = BT01_RF_SET_HEAD;
		sy.k = 0;
		return;
	}
	(void)ui_set_row_put(g, i, id, op, v);
	sy.hot = true;		// the row back at once, as it stands now (changed or not: the mic waits on it)
	sy.hot_g = g;
	sy.hot_i = i;
}

// True when a row is in f to send
static bool sy_tick(uint8_t *f)
{
	if (!sy.on)
		return false;
	if (sy.hot) {
		sy.hot = false;
		uint16_t k = sy_place(sy.hot_g, sy.hot_i);
		if (k < SY_MAX && sy_frame(sy.hot_g, sy.hot_i, f)) {
			sy.sum[k] = frame_sum(f);
			return true;
		}
	}
	for (uint8_t n = 0; n < SY_READS; n++) {
		if (sy.g >= ui_set_group_count()) {
			// A pass done: rows came or went (a GPS found, a key slot): a new copy on the mic
			if (sy.total != 0u && sy.k != sy.total) {
				sy.gen++;
				memset(sy.sum, 0, sizeof sy.sum);
			}
			sy.total = sy.k;
			sy.g = 0;
			sy.i = BT01_RF_SET_HEAD;
			sy.k = 0;
			continue;
		}
		uint8_t g = sy.g, i = sy.i;
		uint16_t k = sy.k;
		if (!sy_frame(g, i, f)) {
			sy.g++;		// past the group's last row: the next group's head
			sy.i = BT01_RF_SET_HEAD;
			continue;
		}
		sy.i = i == BT01_RF_SET_HEAD ? 0u : (uint8_t)(i + 1u);
		sy.k++;
		uint16_t s = frame_sum(f);
		if (k < SY_MAX && s != sy.sum[k]) {
			sy.sum[k] = s;
			return true;
		}
	}
	return false;
}

// --- The radio's pages on the mic: Recent, Messages, Net, sent as the mic asks (bt01_rf.h 79 / 7A) ---
static struct {
	bool on;
	uint8_t page, op;
	uint16_t index;		// the row (LIST: the next), the message (OPEN)
	uint16_t end;		// LIST: past the last row to send
	uint8_t part, parts;	// OPEN: the text's next part, and its parts
	uint16_t line;		// NET: the next line's start in the text
} pg;
static char pg_text[UI_MSG_TEXT_MAX + 1u > 386u ? UI_MSG_TEXT_MAX + 1u : 386u];	// a message's text, or the Net's
static ui_msg_t pg_msg;

static uint16_t pg_count(uint8_t page)
{
	if (page == BT01_RF_P_RECENT)
		return ui_recent_count();
	if (page == BT01_RF_P_MSGS)
		return (ui_svc_features() & UI_FEAT_SMS) ? ui_svc_msg_count() : 0u;
	uint16_t n = 0;		// BT01_RF_P_NET: the text's lines
	for (const char *c = pg_text; *c != '\0'; c++)
		n = (uint16_t)(n + (*c == '\n'));
	return pg_text[0] != '\0' ? (uint16_t)(n + 1u) : 0u;
}

static void pg_op(uint32_t a, uint8_t page)
{
	uint8_t op = (uint8_t)a;
	uint16_t index = (uint16_t)(a >> 8);
	if (op == BT01_RF_PO_TALK) {
		ui_target_t t;
		if (page == BT01_RF_P_RECENT) {
			(void)ui_recent_talk(index);
		} else if (page == BT01_RF_P_MSGS && ui_svc_msg_get(index, &pg_msg)) {
			memset(&t, 0, sizeof t);
			t.id = pg_msg.src;	// the sender, privately (or, for one this radio sent, where it went)
			t.group = pg_msg.sent && pg_msg.group;
			put(t.name, sizeof t.name, pg_msg.name);
			ui_talk(&t, false);
		}
		return;
	}
	memset(&pg, 0, sizeof pg);
	pg.on = true;
	pg.page = page;
	pg.op = op;
	pg.index = index;
	pg.end = (uint16_t)(index + BT01_RF_PAGE_ROWS);
	if (page == BT01_RF_P_NET) {
#if CONFIG_OTAR
		ui_net_mic_text(pg_text, sizeof pg_text);
#else
		pg_text[0] = '\0';	// no net in this build: the mic says "Not in a net"
#endif
		pg.line = 0;
		const char *c = pg_text;	// the first line sent: line `index`
		for (uint16_t k = 0; k < index && *c != '\0'; c++)
			if (*c == '\n') {
				k++;
				pg.line = (uint16_t)(c + 1 - pg_text);
			}
	}
	if (op == BT01_RF_PO_OPEN) {
		pg_text[0] = '\0';
		if (page == BT01_RF_P_MSGS && ui_svc_msg_get(index, &pg_msg))
			put(pg_text, sizeof pg_text, pg_msg.text);
		size_t n = strlen(pg_text);
		pg.parts = (uint8_t)(n == 0u ? 1u : (n + BT01_RF_PAGE_TEXT - 1u) / BT01_RF_PAGE_TEXT);
	}
}

// True when the next frame of what the mic asked is in f
static bool pg_tick(uint8_t *f)
{
	if (!pg.on)
		return false;
	static bt01_rf_prow_t r;
	static ui_item_t it;	// static: the UI task's stack has no room
	memset(&r, 0, sizeof r);
	r.page = pg.page;
	r.index = pg.index;
	if (pg.op == BT01_RF_PO_OPEN) {
		r.kind = BT01_RF_PK_TEXT;
		r.part = pg.part;
		r.count = pg.parts;
		size_t at = (size_t)pg.part * BT01_RF_PAGE_TEXT, n = strlen(pg_text);
		const char *t = at < n ? pg_text + at : "";
		memcpy(r.label, t, strnlen(t, BT01_RF_PROW_LABEL));
		if (strlen(t) > BT01_RF_PROW_LABEL)
			memcpy(r.value, t + BT01_RF_PROW_LABEL, strnlen(t + BT01_RF_PROW_LABEL, BT01_RF_PROW_VALUE));
		if (++pg.part >= pg.parts) {
			pg.on = false;
			if (pg.page == BT01_RF_P_MSGS)
				ui_svc_msg_read(pg.index);	// read on the mic: the radio's list says so too
		}
		bt01_rf_prow_frame(&r, f);
		return true;
	}
	uint16_t count = pg_count(pg.page);
	r.count = count;
	if (count == 0u || pg.index >= count || pg.index >= pg.end) {
		pg.on = false;
		if (count != 0u)
			return false;
		r.kind = BT01_RF_PK_EMPTY;	// nothing there: the mic says so
		bt01_rf_prow_frame(&r, f);
		return true;
	}
	r.kind = BT01_RF_PK_ROW;
	if (pg.page == BT01_RF_P_RECENT) {
		memset(&it, 0, sizeof it);
		(void)ui_recent_row(pg.index, &it);
		// a call this radio made: the list's arrow glyph (the mic's font has none) said by the flag
		const char *l = it.label[0] == GLYPH_ARROW[0] ? it.label + 1 : it.label;
		alt_put(r.label, sizeof r.label, l, BT01_RF_PROW_LABEL);
		alt_put(r.value, sizeof r.value, it.value, BT01_RF_PROW_VALUE);
		const ui_recent_t *e = ui_recent_get((uint8_t)pg.index);
		if (e != NULL && e->to_us)
			r.flags |= BT01_RF_PF_NEW;
		if (e != NULL && e->out)
			r.flags |= BT01_RF_PF_OUT;
	} else if (pg.page == BT01_RF_P_MSGS) {
		if (ui_svc_msg_get(pg.index, &pg_msg)) {
			char who[24];
			if (pg_msg.name[0] != '\0')
				put(who, sizeof who, pg_msg.name);
			else
				snprintf(who, sizeof who, "%lu", (unsigned long)pg_msg.src);
			put(r.label, sizeof r.label, who);
			memset(&it, 0, sizeof it);
			ui_sb_age(it.value, sizeof it.value, pg_msg.age_ms);
			alt_put(r.value, sizeof r.value, it.value, 10u);
			r.flags = (uint8_t)((pg_msg.unread ? BT01_RF_PF_NEW : 0u) | (pg_msg.sent ? BT01_RF_PF_OUT : 0u));
		}
	} else {
		const char *c = pg_text + pg.line, *e = strchr(c, '\n');
		size_t n = e != NULL ? (size_t)(e - c) : strlen(c);
		memset(&it, 0, sizeof it);
		memcpy(it.label, c, n < sizeof it.label - 1u ? n : sizeof it.label - 1u);
		alt_put(r.label, sizeof r.label, it.label, BT01_RF_PROW_LABEL);
		pg.line = (uint16_t)(pg.line + n + (e != NULL ? 1u : 0u));
	}
	pg.index++;
	bt01_rf_prow_frame(&r, f);
	return true;
}

void ui_bt01_rf_tick(const radio_view_t *v, uint32_t now)
{
	static uint32_t last;
	static bt01_rf_info_t info;
	static uint8_t f[BT01_RF_INFO_LEN];
	// The mic's radio key functions: one at a time, through the key map (as the debug link's keys)
	uint32_t arg = 0;
	uint16_t fn = input_bt_rf_take(&arg);
	if (fn == 0x400u) {
		zones(arg, f);	// zone names, in the state frame's place this time
		return;
	}
	if ((fn & 0xF00u) == 0x900u) {
		pg_op(arg, (uint8_t)fn);
		fn = 0;
	}
	if ((fn & 0xF00u) == 0x800u) {
		sy_op(arg, (uint8_t)fn);
		fn = 0;
	}
	if ((fn & 0xF00u) == 0x500u) {
		mr_op((uint8_t)fn, now);
		fn = 0;
	}
	if ((fn & 0x200u) != 0u) {
		// A keypad entry: the zone's channel at a position, or the VFO's frequency (in the VFO only)
		if ((fn & 0xFFu) == BT01_RF_GO_POS && !v->vfo && arg < v->zone_size)
			radio_req_zone_pos((uint16_t)arg);
		else if ((fn & 0xFFu) == BT01_RF_GO_HZ && v->vfo && arg != 0u)
			radio_req_vfo_set(arg);
		fn = 0;
	}
	if (fn != 0u) {
		uint8_t a = keyassign_action((uint8_t)fn);
		if (a != 0u)
			(void)input_inject_action(a, (fn >> 8) != 0u ? GESTURE_LONG : GESTURE_PRESS, 0);
	}
	// The radio's toast, as it shows: the mic shows it too (the state frame waits its turn, the slot is one)
	static const char *toast;
	static char said[BT01_RF_NOTE_LEN + 1u];
	if ((ui_st.toast != toast || (toast != NULL && strncmp(toast, said, BT01_RF_NOTE_LEN) != 0)) &&
	    now - mr.sent >= MR_PACE_MS) {
		toast = ui_st.toast;
		said[0] = '\0';
		if (toast != NULL) {
			put(said, sizeof said, toast);
			input_bt_rf_info(f, bt01_rf_note_frame(said, f));
			last = now;
			mr.sent = now;
			return;
		}
	}
	// The state frame on time, between the menu's rows (the mic counts the radio gone after 6 s without one)
	if (now - last < (v->state == RS_RX ? RF_RX_MS : RF_IDLE_MS) ||
	    ((mr.on || sy.on || pg.on) && now - mr.sent < MR_PACE_MS)) {
		// the menu's rows first, then the settings' (one frame a pace)
		if (now - mr.sent >= MR_PACE_MS && (pg_tick(f) || (!mr_tick(now, f) && sy_tick(f)))) {
			input_bt_rf_info(f, BT01_RF_INFO_LEN);
			mr.sent = now;
		}
		return;
	}
	last = now;
	mr.sent = now;
	fill(v, now, &info);
	input_bt_rf_info(f, bt01_rf_info_frame(&info, f));
}
#endif
