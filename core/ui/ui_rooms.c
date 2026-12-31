// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Rooms (docs/spec/ysf.md 9): the node this YSF channel hears, the room it is in, connect and disconnect,
// the room list a page at a time, a search. Every command is a short transmission the radio core keys (refused as
// PTT would be); the node's reply comes in its own time, so the screens show what was asked until it answers.
// The first row is Refresh, then what the node said; OK on any of those asks the node again. The DG-IDs are quick
// settings tiles 8 and 2. Opened from Tools > Rooms (key 0), # on Home or
// quick settings tile 3 on a YSF channel, or a key set to Rooms
#include "config.h"
#if CONFIG_YSF	// the whole file
#include <string.h>
#include "ui_nav.h"
#include "fmt.h"
#include "i18n.h"

#define WX_WAIT_MS	8000u	// no reply this long after a command: "No answer"
#define WX_ID_DIGITS	5
#define WEAK		__attribute__((weak))

WEAK bool ui_svc_ysf_wx(uint8_t cmd, uint32_t arg, const char *text) { (void)cmd; (void)arg; (void)text; return false; }
WEAK void ui_svc_ysf_wx_state(radio_ysf_wx_t *out) { memset(out, 0, sizeof *out); out->asked_cmd = YSF_WX_NONE; }
WEAK bool ui_svc_ysf_wx_room(uint8_t i, ysf_wx_room_t *out) { (void)i; (void)out; return false; }

static radio_ysf_wx_t wx;		// the radio's state, read at each draw
static char body[48];			// the body line of whichever page is drawn (one at a time)
static uint32_t asked_ms;		// when we last sent a command, 0 none
static uint32_t asked_serial;		// the reply serial then
static uint32_t room_id;		// typed (0 none), kept while the radio runs
static uint8_t id_len;			// digits typed in the current entry
static bool id_editing;
#if CONFIG_CHANNEL_EDIT
static char search_text[YSF_WX_TEXT_LEN + 1];
#endif

static void wx_read(void)
{
	ui_svc_ysf_wx_state(&wx);
}

// Waiting for the node's answer to what we last asked, and whether it has given up
static bool waiting(void)
{
	return asked_ms != 0 && wx.serial == asked_serial && ui_st.now_ms - asked_ms < WX_WAIT_MS;
}

static bool no_answer(void)
{
	return asked_ms != 0 && wx.serial == asked_serial && ui_st.now_ms - asked_ms >= WX_WAIT_MS;
}

// Send cmd; a toast says what was sent, or why not (not on a YSF channel). The radio core may still refuse it as it
// refuses PTT: Home's refusal line and the TX deny beep say so
static bool send(uint8_t cmd, uint32_t arg, const char *text)
{
	wx_read();
	if (ui_view()->ch.mode != RADIO_MODE_YSF || !ui_svc_ysf_wx(cmd, arg, text)) {
		ui_toast(TR(WX_TOAST_YSF_ONLY, "Rooms: on a YSF channel"));
		return false;
	}
	asked_ms = ui_st.now_ms != 0 ? ui_st.now_ms : 1;
	asked_serial = wx.serial;
	ui_dirty();
	return true;
}

// ── The Rooms page ──
enum { WX_REFRESH, WX_NODE, WX_ROOM, WX_ROOM_ID, WX_CONNECT, WX_DISCONNECT, WX_ROOMS,
#if CONFIG_CHANNEL_EDIT
	WX_SEARCH,
#endif
	WX_COUNT };

static uint16_t wx_count(void)
{
	wx_read();
	return WX_COUNT;
}

static void wx_item(uint16_t i, ui_item_t *it)
{
	static const tr_id_t labels[WX_COUNT] = { TRN(WX_ROW_REFRESH, "Refresh"), TRN(WX_LABEL_NODE, "Node"),
		TRN(WX_LABEL_ROOM, "Room"), TRN(WX_LABEL_ROOM_ID, "Room ID"), TRN(WX_ROW_CONNECT, "Connect"),
		TRN(WX_ROW_DISCONNECT, "Disconnect"), TRN(WX_ROW_ROOMS, "Rooms"),
#if CONFIG_CHANNEL_EDIT
		TRN(WX_ROW_SEARCH, "Search"),
#endif
	};
	sbuf_t b;

	str_copy(it->label, sizeof it->label, tr(labels[i]));
	sb_init(&b, it->value, sizeof it->value);
	switch (i) {
	case WX_NODE:
		if (waiting() && (wx.asked_cmd == YSF_WX_DX || wx.asked_cmd == YSF_WX_CONNECT ||
				  wx.asked_cmd == YSF_WX_DISCONNECT))
			sb_str(&b, TR(WX_VALUE_WAITING, "Waiting..."));
		else if (no_answer())
			sb_str(&b, TR(WX_VALUE_NO_ANSWER, "No answer"));
		else if (wx.serial == 0)
			sb_str(&b, "-");	// not asked yet
		else
			sb_str(&b, wx.node_name[0] ? wx.node_name : wx.node_call);
		break;
	case WX_ROOM:
		if (wx.serial == 0)
			sb_str(&b, "-");
		else if (!wx.connected)
			sb_str(&b, TR(VALUE_NONE, "None"));
		else
			sb_str(&b, wx.room_name[0] ? wx.room_name : wx.room_id);
		break;
	case WX_ROOM_ID:
		// The room the node is in, as it said (Room's ID); the room to go to is typed on Connect
		sb_str(&b, wx.serial != 0 && wx.connected && wx.room_id[0] ? wx.room_id : "-");
		break;
	case WX_CONNECT:
		// The room ID typed (digits anywhere on the page); OK connects to it
		if (id_editing) {
			if (id_len)
				sb_u32(&b, room_id, id_len);
			sb_chr(&b, '_');
			it->flags |= UI_ITEM_EDIT;
		} else if (room_id) {
			sb_u32(&b, room_id, WX_ID_DIGITS);
		}
		break;
	case WX_ROOMS:
		if (wx.rooms_total && !wx.search)
			sb_u32(&b, wx.rooms_total, 1);
		break;
	default:
		break;
	}
}

#if CONFIG_CHANNEL_EDIT
static void search_kept(void)
{
	if (search_text[0] != '\0' && send(YSF_WX_SEARCH, 0, search_text))
		ui_push(SCR_ROOM_LIST, 0);
}
#endif

static void wx_select(uint16_t i, bool hold)
{
	(void)hold;
	if (id_editing && i != WX_CONNECT)
		id_editing = false;
	switch (i) {
	case WX_REFRESH:
	case WX_NODE:
	case WX_ROOM:
	case WX_ROOM_ID:
		send(YSF_WX_DX, 0, NULL);
		break;
	case WX_CONNECT:
		id_editing = false;
		if (!room_id)
			ui_toast(TR(WX_TOAST_ROOM_ID_FIRST, "Type a room ID first"));
		else
			send(YSF_WX_CONNECT, room_id, NULL);
		ui_dirty();
		break;
	case WX_DISCONNECT:
		send(YSF_WX_DISCONNECT, 0, NULL);
		break;
	case WX_ROOMS:
		if (send(YSF_WX_ALL, 1, NULL))
			ui_push(SCR_ROOM_LIST, 0);
		break;
#if CONFIG_CHANNEL_EDIT
	case WX_SEARCH:
		search_text[0] = '\0';
		ui_menus_text(search_text, YSF_WX_TEXT_LEN, search_kept);
		break;
#endif
	default:
		break;
	}
}

// Digits type the room ID wherever the list is (as My radio's DMR ID): five at most, BACK takes one back
static bool wx_key(const input_event_t *ev)
{
	bool press = ev->gesture == GESTURE_PRESS || ev->gesture == GESTURE_LONG;

	if (ev->action >= ACT_DIGIT_0 && ev->action <= ACT_DIGIT_9 && press) {
		if (!id_editing || id_len >= WX_ID_DIGITS) {
			id_editing = true;
			room_id = 0;
			id_len = 0;
		}
		room_id = room_id * 10u + (uint32_t)(ev->action - ACT_DIGIT_0);
		id_len++;
		ui_frame()->focus = WX_CONNECT;
		ui_dirty();
		return true;
	}
	if (id_editing && ev->action == ACT_BACK && ev->gesture == GESTURE_PRESS) {
		if (id_len) {
			id_len--;
			room_id /= 10u;
		} else {
			id_editing = false;
		}
		ui_dirty();
		return true;
	}
	return false;
}

static const char *wx_body(void)
{
	sbuf_t b;

	if (!wx.serial || !wx.node_call[0])
		return NULL;	// the node's callsign once it answered, else no line
	sb_init(&b, body, sizeof body);
	sb_str(&b, TR(WX_BODY_NODE, "Node: "));
	sb_str(&b, wx.node_call);
	return body;
}

static void wx_enter(void)
{
	id_editing = false;
	wx_read();
}

const ui_scr_def_t ui_rooms_screen = {
	.name = "rooms", .flags = SF_LIST | SF_FIELD, .prefix = TRN(WX_TITLE, "Rooms"),
	.hint = TRN(HINT_TYPE_OK_SEND_BACK, "0-9 room  OK send  Back"),
	.count = wx_count, .item = wx_item, .select = wx_select, .key = wx_key, .enter = wx_enter, .body = wx_body,
};

// ── The room list: a page of the node's list or a search's result; OK connects; the last row asks for the next page ──
static bool more(void)
{
	return wx.rooms && wx.rooms_first + wx.rooms - 1u < wx.rooms_total;
}

static uint16_t rooms_count(void)
{
	wx_read();
	if (waiting() && (wx.asked_cmd == YSF_WX_ALL || wx.asked_cmd == YSF_WX_SEARCH))
		return 0;	// the body says so
	return (uint16_t)(wx.rooms + (more() ? 1 : 0));
}

static void rooms_item(uint16_t i, ui_item_t *it)
{
	ysf_wx_room_t r;
	sbuf_t b;

	if (i >= wx.rooms) {
		str_copy(it->label, sizeof it->label, TR(WX_ROW_NEXT_PAGE, "Next page"));
		return;
	}
	if (!ui_svc_ysf_wx_room((uint8_t)i, &r))
		return;
	sb_init(&b, it->label, sizeof it->label);
	sb_str(&b, r.name[0] ? r.name : r.id);
	sb_init(&b, it->value, sizeof it->value);
	sb_str(&b, r.id);
	sb_chr(&b, ' ');
	sb_u32(&b, r.users, 1);
}

static void rooms_select(uint16_t i, bool hold)
{
	ysf_wx_room_t r;

	(void)hold;
	if (i >= wx.rooms) {
		// A search's next page asks for the same text again (a search exists only with text entry)
#if CONFIG_CHANNEL_EDIT
		if (wx.search) {
			send(YSF_WX_SEARCH, (uint32_t)wx.rooms_first + wx.rooms, search_text);
			return;
		}
#endif
		send(YSF_WX_ALL, (uint32_t)wx.rooms_first + wx.rooms, NULL);
		return;
	}
	if (!ui_svc_ysf_wx_room((uint8_t)i, &r))
		return;
	room_id = 0;
	for (const char *p = r.id; *p >= '0' && *p <= '9'; p++)
		room_id = room_id * 10u + (uint32_t)(*p - '0');
	if (room_id && send(YSF_WX_CONNECT, room_id, NULL))
		ui_pop();	// back on the page: Node and Room show the answer
}

static const char *rooms_body(void)
{
	sbuf_t b;

	sb_init(&b, body, sizeof body);
	if (waiting())
		sb_str(&b, TR(WX_BODY_WAITING, "Waiting for the node..."));
	else if (no_answer())
		sb_str(&b, TR(WX_VALUE_NO_ANSWER, "No answer"));
	else if (!wx.rooms)
		sb_str(&b, wx.search ? TR(WX_BODY_NOTHING_FOUND, "Nothing found") : TR(WX_BODY_NO_LIST, "No list yet"));
	else {
		sb_u32(&b, wx.rooms_first, 1);
		sb_chr(&b, '-');
		sb_u32(&b, (uint32_t)wx.rooms_first + wx.rooms - 1u, 1);
		sb_str(&b, TR(WX_BODY_OF, " of "));
		sb_u32(&b, wx.rooms_total, 1);
	}
	return body;
}

const ui_scr_def_t ui_room_list_screen = {
	.name = "room-list", .flags = SF_LIST | SF_FIELD, .prefix = TRN(WX_TITLE_ROOMS, "Rooms"),
	.hint = TRN(HINT_OK_CONNECT_BACK, "OK connect  Back"),
	.count = rooms_count, .item = rooms_item, .select = rooms_select, .body = rooms_body,
};

// Tools > Rooms, quick tile 3 on YSF, a key set to Rooms
void ui_rooms_open(void)
{
	if (ui_view()->ch.mode != RADIO_MODE_YSF) {
		ui_toast(TR(WX_TOAST_YSF_ONLY, "Rooms: on a YSF channel"));
		return;
	}
	if (ui_frame()->scr == SCR_ROOMS || ui_frame()->scr == SCR_ROOM_LIST)
		return;		// open already (its key pressed again)
	ui_push(SCR_ROOMS, 0);
}

#if CONFIG_YSF_GM
// ── Group Monitor: peer list and compass/radar (based on ui_gps.c's sky plot) ──
enum { GM_PG_LIST = 0, GM_PG_RADAR, GM_PG_COUNT };
static uint8_t gm_page;
static uint8_t gm_sel;

static int gm_isin(int deg)
{
	static const uint16_t q[16] = { 0, 27, 53, 79, 104, 128, 150, 171, 190, 207, 222, 234, 243, 250, 255, 256 };
	deg %= 360;
	if (deg < 0)
		deg += 360;
	int sign = deg >= 180 ? -1 : 1;
	deg %= 180;
	if (deg > 90)
		deg = 180 - deg;
	int i = deg / 6, r = deg % 6;
	return sign * (q[i] + (i < 15 ? (q[i + 1] - q[i]) * r / 6 : 0));
}

static void gm_circle(int cx, int cy, int r, color_t c)
{
	int x = r, y = 0, e = 1 - r;
	while (x >= y) {
		gfx_pixel(cx + x, cy + y, c); gfx_pixel(cx - x, cy + y, c);
		gfx_pixel(cx + x, cy - y, c); gfx_pixel(cx - x, cy - y, c);
		gfx_pixel(cx + y, cy + x, c); gfx_pixel(cx - y, cy + x, c);
		gfx_pixel(cx + y, cy - x, c); gfx_pixel(cx - y, cy - x, c);
		y++;
		if (e < 0)
			e += 2 * y + 1;
		else {
			x--;
			e += 2 * (y - x) + 1;
		}
	}
}

static void gm_disc(int cx, int cy, int r, color_t c)
{
	for (int dy = -r; dy <= r; dy++) {
		int dx = r;
		while (dx > 0 && dx * dx + dy * dy > r * r)
			dx--;
		gfx_hline(cx - dx, cy + dy, 2 * dx + 1, c);
	}
}

static uint32_t gm_scale_m(uint8_t n)
{
	static const uint32_t scales[] = { 1000u, 5000u, 10000u, 50000u, 100000u, 500000u, 1000000u };
	uint32_t max_m = 0;
	for (uint8_t i = 0; i < n; i++) {
		radio_ysf_peer_t p;
		uint32_t d;
		uint16_t brg;
		if (ui_svc_ysf_peer(i, &p) && ui_svc_ysf_peer_range(&p, &d, &brg) && d > max_m)
			max_m = d;
	}
	for (uint8_t i = 0; i < sizeof scales / sizeof scales[0]; i++)
		if (max_m <= scales[i])
			return scales[i];
	return 1000000u;
}

static void gm_draw_list(uint8_t n, int y)
{
	const font_t *sm = ui_layout.small;
	int w = gfx_width(), row_h = sm->h + 2;
	char buf[40], fit[40];
	sbuf_t b;

	if (n == 0) {
		gfx_text(sm, 0, y + 2, TR(YSF_GM_EMPTY, "No stations heard"), ui_col.dim);
		return;
	}
	int rows = (ui_layout.hint_y - y) / row_h;
	if (rows < 1)
		rows = 1;
	int first = gm_sel >= rows ? gm_sel - rows + 1 : 0;
	for (int r = 0; r < rows && first + r < n; r++) {
		uint8_t idx = (uint8_t)(first + r);
		radio_ysf_peer_t p;
		if (!ui_svc_ysf_peer(idx, &p))
			break;
		bool sel = idx == gm_sel;
		int ry = y + r * row_h;
		if (sel)
			gfx_fill(0, ry, w, row_h, ui_col.focus);
		color_t fg = sel ? ui_col.focus_fg : ui_col.fg;
		sb_init(&b, buf, sizeof buf);
		sb_str(&b, p.call);
		uint32_t d;
		uint16_t brg;
		if (ui_svc_ysf_peer_range(&p, &d, &brg)) {
			sb_chr(&b, ' ');
			sb_range(&b, d, brg);
		}
		if (p.alt_m != 0) {
			sb_chr(&b, ' ');
			if (p.alt_m < 0) {
				sb_chr(&b, '-');
				sb_u32(&b, (uint32_t)(-p.alt_m), 1);
			} else {
				sb_u32(&b, (uint32_t)p.alt_m, 1);
			}
			sb_chr(&b, 'm');
		}
		gfx_text_fit(sm, buf, w - 2, fit, sizeof fit);
		gfx_text(sm, 1, ry + 1, fit, fg);
	}
}

static void gm_draw_radar(uint8_t n, int y)
{
	int w = gfx_width(), h = ui_layout.hint_y - y - 1;
	bool below = gfx_height() > w;
	int side = below ? w - 2 : (h < w ? h : w);
	if (below && side > h - (ui_layout.small->h * 2 + 4))
		side = h - (ui_layout.small->h * 2 + 4);
	int r = side / 2 - 2;
	if (r < 12)
		r = 12;
	int cx = below ? w / 2 : r + 2, cy = y + r + 2;
	uint32_t scale_m = gm_scale_m(n);
	const font_t *t = ui_layout.tiny, *sm = ui_layout.small;

	gm_circle(cx, cy, r, ui_col.line);
	gm_circle(cx, cy, r / 2, ui_col.line);
	gfx_hline(cx - r, cy, 2 * r + 1, ui_col.line);
	gfx_vline(cx, cy - r, 2 * r + 1, ui_col.line);
	gfx_text(t, cx + 2, cy - r, "N", ui_col.dim);
	gm_disc(cx, cy, 1, ui_col.dim);

	for (uint8_t i = 0; i < n; i++) {
		radio_ysf_peer_t p;
		uint32_t d;
		uint16_t brg;
		if (!ui_svc_ysf_peer(i, &p) || !ui_svc_ysf_peer_range(&p, &d, &brg))
			continue;
		uint32_t px_r = d >= scale_m ? (uint32_t)r : d * (uint32_t)r / scale_m;
		int sx = cx + (int)px_r * gm_isin(brg) / 256;
		int sy = cy - (int)px_r * gm_isin(brg + 90) / 256;
		if (i == gm_sel)
			gm_disc(sx, sy, 3, ui_col.rx);
		else
			gm_circle(sx, sy, 2, ui_col.fg);
	}

	int lx = below ? 2 : cx + r + 5;
	int ly = below ? cy + r + 3 : y + 2;
	char buf[32], fit[32];
	sbuf_t b;
	sb_init(&b, buf, sizeof buf);
	sb_u32(&b, scale_m / 1000u, 1);
	sb_str(&b, "km");
	gfx_text(t, lx, ly, buf, ui_col.dim);
	ly += t->h + 2;

	radio_ysf_peer_t p;
	if (n > 0 && ui_svc_ysf_peer(gm_sel, &p)) {
		gfx_text_fit(sm, p.call, w - lx, fit, sizeof fit);
		gfx_text(sm, lx, ly, fit, ui_col.fg);
		ly += sm->h + 1;
		uint32_t d;
		uint16_t brg;
		sb_init(&b, buf, sizeof buf);
		if (ui_svc_ysf_peer_range(&p, &d, &brg)) {
			sb_range(&b, d, brg);
		} else {
			sb_str(&b, "No GPS");
		}
		gfx_text_fit(sm, buf, w - lx, fit, sizeof fit);
		gfx_text(sm, lx, ly, fit, ui_col.rx);
		ly += sm->h + 1;
		if (p.alt_m != 0 && ly + sm->h <= ui_layout.hint_y) {
			sb_init(&b, buf, sizeof buf);
			if (p.alt_m < 0) {
				sb_chr(&b, '-');
				sb_u32(&b, (uint32_t)(-p.alt_m), 1);
			} else {
				sb_u32(&b, (uint32_t)p.alt_m, 1);
			}
			sb_chr(&b, 'm');
			gfx_text_fit(sm, buf, w - lx, fit, sizeof fit);
			gfx_text(sm, lx, ly, fit, ui_col.dim);
		}
	} else {
		gfx_text(sm, lx, ly, "No peers", ui_col.dim);
	}
}

static void gm_draw(void)
{
	uint8_t n = ui_svc_ysf_peer_count();
	if (gm_sel >= n)
		gm_sel = n > 0 ? (uint8_t)(n - 1u) : 0;
	gfx_clear(ui_col.bg);
	int y = ui_draw_top(ui_view(), &ui_st, "GM",
			    gm_page == GM_PG_RADAR ? TR(YSF_GM_RADAR, "Radar") : TR(YSF_GM_LIST, "List")) + 2;
	if (gm_page == GM_PG_RADAR)
		gm_draw_radar(n, y);
	else
		gm_draw_list(n, y);
	ui_draw_bottom(&ui_st, gm_page == GM_PG_RADAR ? TR(YSF_GM_HINT_RADAR, "OK List  Up/Dn  Back") :
		       TR(YSF_GM_HINT_LIST, "OK Radar  Up/Dn  Back"));
	ui_draw_banner(&ui_st);
}

static bool gm_key(const input_event_t *ev)
{
	uint8_t n = ui_svc_ysf_peer_count();
	if (ev->action == ACT_ENC_STEP) {
		int dir = ev->value > 0 ? 1 : ev->value < 0 ? -1 : 0;
		if (dir != 0 && n > 0) {
			gm_sel = (uint8_t)((gm_sel + n + dir) % n);
			ui_dirty();
			return true;
		}
		return false;
	}
	if (ev->gesture != GESTURE_PRESS && ev->gesture != GESTURE_REPEAT)
		return false;
	if (ev->action == ACT_NAV_DOWN && n > 0) {
		gm_sel = (uint8_t)((gm_sel + 1u) % n);
		ui_dirty();
		return true;
	}
	if (ev->action == ACT_NAV_UP && n > 0) {
		gm_sel = (uint8_t)((gm_sel + n - 1u) % n);
		ui_dirty();
		return true;
	}
	if (ev->gesture == GESTURE_PRESS &&
	    (ev->action == ACT_NAV_LEFT || ev->action == ACT_NAV_RIGHT || ev->action == ACT_SELECT)) {
		gm_page = (uint8_t)((gm_page + 1u) % GM_PG_COUNT);
		ui_dirty();
		return true;
	}
	return false;
}

static void gm_enter(void)
{
	gm_page = GM_PG_LIST;
	gm_sel = 0;
}

const ui_scr_def_t ui_ysf_gm_screen = {
	.name = "ysf-gm", .flags = SF_FIELD, .key = gm_key, .draw = gm_draw, .enter = gm_enter,
};
#endif	// CONFIG_YSF_GM
#endif	// CONFIG_YSF
