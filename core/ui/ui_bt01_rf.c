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
	if (r->count > BT01_RF_ROWS && top > r->count - BT01_RF_ROWS)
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
		return mr.more;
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
	if (now - last < (v->state == RS_RX ? RF_RX_MS : RF_IDLE_MS) || (mr.on && now - mr.sent < MR_PACE_MS)) {
		(void)mr_tick(now, f);
		return;
	}
	last = now;
	mr.sent = now;
	fill(v, now, &info);
	input_bt_rf_info(f, bt01_rf_info_frame(&info, f));
}
#endif
