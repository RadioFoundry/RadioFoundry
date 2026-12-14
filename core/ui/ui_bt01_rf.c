// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The radio's state for a BT01 mic running RadioFoundry's mic firmware (CONFIG_BT01_RF,
// drivers/accessory/bt01_rf.h): signal, encryption, the caller, the supply, the band receiving. From the UI
// task (ui_app_tick), and the mic's radio key functions done here through the key map
#include "config.h"
#if CONFIG_BT01 && CONFIG_BT01_RF
#include <stdio.h>
#include <string.h>
#include "board.h"
#include "hal_time.h"
#include "radio/radio.h"
#include "codeplug/codeplug.h"
#include "codeplug/codeplug_modes.h"
#include "input/input.h"
#include "input/keyassign.h"
#include "bt/bt.h"
#include "accessory/bt01_rf.h"
#include "ui_screens.h"
#include "ui_nav.h"
#include "i18n.h"
#include "gfx.h"
#include "fmt.h"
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


// The channel's line for the mic's home screen, as Home's chips show it: DMR where PTT goes ("TG 9", "ID 3100123")
// with the color code and timeslot (the timeslot left out when it doesn't fit); FM the tone ("Tone 100.0", or TX and
// RX when they differ). "" for anything else
static __attribute__((noinline)) void detail(const radio_view_t *v, char *d, size_t cap)
{
	char buf[32];
	sbuf_t b;
	sb_init(&b, buf, sizeof buf);
#if CONFIG_DMR
	if (v->ch.mode == RADIO_MODE_DMR) {
		if (v->dmr.target_id != 0u) {
			sb_str(&b, v->dmr.target_private ? "ID " : "TG ");
			sb_u32(&b, v->dmr.target_id, 1);
			sb_chr(&b, ' ');
		}
		sb_str(&b, "CC");
		sb_u32(&b, v->dmr.active ? v->dmr.cc : v->ch.color_code, 1);
		size_t keep = strlen(buf);
		sb_str(&b, " TS");
		sb_u32(&b, v->dmr.ts ? v->dmr.ts : v->ch.timeslot, 1);
		if (strlen(buf) >= cap)
			buf[keep] = '\0';
	}
#endif
	if (v->ch.mode == RADIO_MODE_FM) {
		const subtone_t *t = &v->ch.tx_tone, *r = &v->ch.rx_tone;
		if (t->type == r->type && (t->type == TONE_NONE || t->value == r->value)) {
			if (t->type != TONE_NONE) {
				sb_str(&b, "Tone ");
				sb_tone(&b, t);
			}
		} else {
			if (t->type != TONE_NONE) {
				sb_str(&b, "TX ");
				sb_tone(&b, t);
				sb_chr(&b, ' ');
			}
			if (r->type != TONE_NONE) {
				sb_str(&b, "RX ");
				sb_tone(&b, r);
			}
		}
	}
	put(d, cap, buf);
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
	detail(v, i->detail, sizeof i->detail);
#if CONFIG_DMR
	// Idle on a digital channel: the last call heard, as Home's activity line (who, where it went, how long ago)
	if (!rx && !tx && v->ch.mode == RADIO_MODE_DMR) {
		const radio_dmr_view_t *dm = &v->dmr;
		i->flags |= BT01_RF_LASTS;
		if (dm->last_ms != 0u) {
			const radio_dmr_call_t *c = &dm->last;
			sbuf_t sb;
			i->flags |= BT01_RF_LAST;
			i->caller_id = c->group ? c->dst : BT01_RF_LAST_PRIV | (c->to_us ? 1u : 0u);
			i->rssi_dbm = (int8_t)bt01_rf_age_code((now - dm->last_ms) / 1000u);
			sb_init(&sb, i->caller, sizeof i->caller);
			if (c->src_name[0] != '\0')
				sb_str(&sb, c->src_name);
			else if (!ui_sb_gw_caller(&sb, c->src))
				sb_u32(&sb, c->src, 1);
		}
	}
#endif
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
	bt_mic_rf_frame(f, bt01_rf_zones_frame((uint16_t)first, n, (const char (*)[BT01_RF_ZONE_NAME + 1u])names, f));
}

// A frame other than the state frame (zone names, a toast, a page's row, a setting): at most one this often (the
// frame slot is one; the input task sends it within INPUT_SCAN_MS, a 64-byte frame takes the module's UART ~6 ms)
#define PACE_MS		20u
static uint32_t sent;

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
	uint8_t scr;		// MENU: the screen the mic has open, and its arg
	uint16_t arg;
	bool head, go;		// MENU: its head next; a PICK's answer first (in part)
	uint8_t go_scr;		// MENU: where a PICK went
	uint16_t go_arg;
} pg;
static char pg_text[UI_MSG_TEXT_MAX + 1u > 386u ? UI_MSG_TEXT_MAX + 1u : 386u];	// a message's text, or the Net's
static ui_msg_t pg_msg;
static uint16_t pg_msg_id;	// OPEN: the message's inbox ID (the list may move while it goes)

// MENU: the mic's screen on top for a moment (ui_app_mic.h); false: not one to show
static bool menu_begin(void)
{
	return ui_mic_begin(pg.scr, pg.arg);
}

static void menu_end(void)
{
	uint8_t scr;
	uint16_t arg;
	(void)ui_mic_end(&scr, &arg);
}

// MENU: the screen's head (title) and the text above its rows, from its first row
static void menu_node(uint8_t scr, uint16_t arg)
{
	pg.scr = scr == BT01_RF_SCR_MENU ? (uint8_t)SCR_HUB : scr;
	pg.arg = arg;
	pg.head = true;
	pg.index = 0;
	pg.end = BT01_RF_PAGE_ROWS;
	pg.part = 0;
	pg.parts = 0;
	pg_text[0] = '\0';
	if (menu_begin()) {
		const ui_scr_def_t *d = ui_scr[pg.scr];
		if (d->body != NULL) {
			const char *b = d->body();
			if (b != NULL)
				put(pg_text, sizeof pg_text, b);
		}
		menu_end();
	}
	size_t n = strlen(pg_text);
	pg.parts = (uint8_t)((n + BT01_RF_PAGE_TEXT - 1u) / BT01_RF_PAGE_TEXT);
}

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

static uint32_t pg_asked_ms;	// the mic's last page request: it is in its menus (ui_bt01_rf_idle_ms)
#define PG_BROWSE_MS	5000u	// ... for this long after (the mic asks for the rows in view every 4 s while it shows them)

static void pg_op(uint32_t a, uint8_t page)
{
	pg_asked_ms = hal_millis() | 1u;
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
	if (page == BT01_RF_P_MENU) {
		pg.on = true;
		pg.page = page;
		pg.op = BT01_RF_PO_LIST;
		pg.go = false;
		if (op == BT01_RF_PO_NODE) {
			menu_node((uint8_t)(a >> 8), (uint16_t)(a >> 16));
		} else if (op == BT01_RF_PO_PICK) {
			// OK on the row, as on the radio; the mic hears where it went, then that screen's rows
			uint8_t scr = 0;
			uint16_t arg = 0, from = (uint16_t)(index - index % BT01_RF_PAGE_ROWS);
			uint8_t r = UI_MIC_STAY;
			if (menu_begin()) {
				const ui_scr_def_t *d = ui_scr[pg.scr];
				if (d->select != NULL && index < d->count()) {
					ui_mic_focus(index);
					d->select(index, false);
				}
				r = ui_mic_end(&scr, &arg);
			}
			pg.go = true;
			pg.part = r;
			if (r == UI_MIC_GO) {
				menu_node(scr, arg);
				pg.part = BT01_RF_GO_OPEN;
			} else if (r == UI_MIC_STAY) {
				pg.head = false;
				pg.parts = 0;
				pg.index = from;
				pg.end = (uint16_t)(from + BT01_RF_PAGE_ROWS);
			} else {
				pg.end = 0;	// nothing more after the answer
			}
			pg.go_scr = scr;
			pg.go_arg = arg;
		} else {
			pg.head = false;
			pg.parts = 0;
			pg.index = index;
			pg.end = (uint16_t)(index + BT01_RF_PAGE_ROWS);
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
		pg_msg_id = page == BT01_RF_P_MSGS ? ui_svc_msg_get(index, &pg_msg) : 0u;
		if (pg_msg_id != 0u)
			put(pg_text, sizeof pg_text, pg_msg.text);
		size_t n = strlen(pg_text);
		pg.parts = (uint8_t)(n == 0u ? 1u : (n + BT01_RF_PAGE_TEXT - 1u) / BT01_RF_PAGE_TEXT);
	}
}

#ifndef RFOUNDRY_GIT
#define RFOUNDRY_GIT "host"
#endif

// MENU: the main menu's head says which radio and which firmware: "<the chip's ID, hashed> <the build>"
static void menu_whose(char *v, size_t cap)
{
	static uint32_t id;
	if (id == 0u) {
		hal_chip_t c;
		memset(&c, 0, sizeof c);
		if (board.system != NULL && board.system->chip != NULL)
			(void)board.system->chip(&c);
		id = 2166136261u;
		for (unsigned k = 0; k < 3u; k++)
			id = (id ^ c.uid[k]) * 16777619u;
		id |= 1u;
	}
	snprintf(v, cap, "%08lx %s", (unsigned long)id, RFOUNDRY_GIT);
}

// MENU: the next frame: a PICK's answer, the head, the text's parts, then the rows
static bool menu_tick(bt01_rf_prow_t *r, ui_item_t *it, uint8_t *f)
{
	if (pg.go) {
		pg.go = false;
		r->kind = BT01_RF_PK_GO;
		r->part = pg.part;
		r->index = pg.go_scr;
		r->count = pg.go_arg;
		if (r->part == BT01_RF_GO_RADIO)
			put(r->label, sizeof r->label, ui_scr[pg.go_scr]->name);	// the mic may show its own (gps)
		pg.part = 0;
		if (pg.end == 0u)
			pg.on = false;
		bt01_rf_prow_frame(r, f);
		return true;
	}
	if (pg.head) {
		pg.head = false;
		r->kind = BT01_RF_PK_HEAD;
		r->index = pg.scr;
		r->count = pg.arg;
		r->part = pg.parts;
		r->flags = pg.scr == SCR_SETTINGS ? BT01_RF_PF_SETS : 0u;	// the mic's own copy of them instead
		if (pg.scr == SCR_HUB)
			menu_whose(r->value, sizeof r->value);	// whose menus: the mic keeps each radio's
		const ui_scr_def_t *d = ui_scr[pg.scr];
		char t[48];
		t[0] = '\0';
		if (d->prefix != TR_NONE)
			put(t, sizeof t, tr(d->prefix));
		if (d->title != NULL && menu_begin()) {
			const char *n = d->title();
			menu_end();
			if (n != NULL && n[0] != '\0') {
				size_t k = strlen(t);
				if (k != 0u && k + 1u < sizeof t)
					t[k++] = ' ';
				put(t + k, sizeof t - k, n);
			}
		}
		alt_put(r->label, sizeof r->label, t, BT01_RF_PROW_LABEL);
		bt01_rf_prow_frame(r, f);
		return true;
	}
	if (pg.part < pg.parts) {
		r->kind = BT01_RF_PK_TEXT;
		r->part = pg.part;
		r->count = pg.parts;
		const char *t = pg_text + (size_t)pg.part * BT01_RF_PAGE_TEXT;
		memcpy(r->label, t, strnlen(t, BT01_RF_PROW_LABEL));
		if (strlen(t) > BT01_RF_PROW_LABEL)
			memcpy(r->value, t + BT01_RF_PROW_LABEL, strnlen(t + BT01_RF_PROW_LABEL, BT01_RF_PROW_VALUE));
		pg.part++;
		bt01_rf_prow_frame(r, f);
		return true;
	}
	uint16_t count = 0;
	bool ok = menu_begin();
	if (ok) {
		const ui_scr_def_t *d = ui_scr[pg.scr];
		count = d->count();
		if (pg.index < count && pg.index < pg.end) {
			memset(it, 0, sizeof *it);
			d->item(pg.index, it);
		}
		menu_end();
	}
	r->count = count;
	if (count == 0u || pg.index >= count || pg.index >= pg.end) {
		pg.on = false;
		if (count != 0u)
			return false;
		r->kind = BT01_RF_PK_EMPTY;
		bt01_rf_prow_frame(r, f);
		return true;
	}
	r->kind = BT01_RF_PK_ROW;
	alt_put(r->label, sizeof r->label, it->label, BT01_RF_PROW_LABEL);
	alt_put(r->value, sizeof r->value, it->value, BT01_RF_PROW_VALUE);
	r->flags = (uint8_t)(((it->flags & UI_ITEM_DIM) ? BT01_RF_PF_DIM : 0u) |
			     ((it->flags & UI_ITEM_INFO) ? BT01_RF_PF_INFO : 0u) |
			     ((it->flags & UI_ITEM_WARN) ? BT01_RF_PF_WARN : 0u));
	pg.index++;
	bt01_rf_prow_frame(r, f);
	return true;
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
	if (pg.page == BT01_RF_P_MENU)
		return menu_tick(&r, &it, f);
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
			if (pg.page == BT01_RF_P_MSGS && pg_msg_id != 0u)
				(void)ui_svc_msg_find(pg_msg_id, NULL, true);	// read on the mic: the radio's list says so too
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

uint32_t ui_bt01_rf_idle_ms(uint32_t idle_ms)
{
	// A page's rows going to the mic, or the mic in its menus: the UI task's next pass in a pace, not its idle wait
	// (one row a pass: at the idle 100 ms a screen of rows took a second and more, and the mic's OK waited up to
	// 100 ms before the UI task saw it)
	bool browsing = pg_asked_ms != 0u && hal_millis() - pg_asked_ms < PG_BROWSE_MS;
	return (pg.on || browsing) && idle_ms > PACE_MS ? PACE_MS : idle_ms;
}

// noinline: inlined, its frame (the pages' and menus' work) sat under every key path of ui_app_tick as well
__attribute__((noinline)) void ui_bt01_rf_tick(const radio_view_t *v, uint32_t now)
{
	static uint32_t last;
	static bt01_rf_info_t info;
	static uint8_t f[BT01_RF_INFO_LEN];
	// The mic's radio key functions: one at a time, through the key map (as the debug link's keys)
	uint32_t arg = 0;
	uint16_t fn = bt_mic_rf_take(&arg);
	if (fn == BT01_RF_W_ZONES) {
		zones(arg, f);	// zone names, in the state frame's place this time
		return;
	}
	if ((fn & 0xF00u) == BT01_RF_W_PAGE) {
		pg_op(arg, (uint8_t)fn);
		fn = 0;
	}
	if ((fn & 0xF00u) == BT01_RF_W_SET) {
		sy_op(arg, (uint8_t)fn);
		fn = 0;
	}
	if ((fn & BT01_RF_W_GO) != 0u) {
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
	// The driver holds one frame until the module has taken it (about 50 ms a frame): a new one would replace it, so
	// nothing goes until it has (a menu's rows were lost every other one, the mic asking again and again)
	if (!bt_mic_rf_free())
		return;
	if ((ui_st.toast != toast || (toast != NULL && strncmp(toast, said, BT01_RF_NOTE_LEN) != 0)) &&
	    now - sent >= PACE_MS) {
		toast = ui_st.toast;
		said[0] = '\0';
		if (toast != NULL) {
			put(said, sizeof said, toast);
			bt_mic_rf_frame(f, bt01_rf_note_frame(said, f));
			last = now;
			sent = now;
			return;
		}
	}
	// The state frame on time, between the other frames (the mic counts the radio gone after 6 s without one)
	if (now - last < (v->state == RS_RX ? RF_RX_MS : RF_IDLE_MS) ||
	    ((sy.on || pg.on) && now - sent < PACE_MS)) {
		// a page's rows first, then the settings' (one frame a pace)
		if (now - sent >= PACE_MS && (pg_tick(f) || sy_tick(f))) {
			bt_mic_rf_frame(f, BT01_RF_INFO_LEN);
			sent = now;
		}
		return;
	}
	last = now;
	sent = now;
	fill(v, now, &info);
	bt_mic_rf_frame(f, bt01_rf_info_frame(&info, f));
}
#endif
