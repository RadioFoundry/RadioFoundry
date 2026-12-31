// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// RadioFoundry BT01 mic firmware: the mic's menu, in RadioFoundry's style (a title bar, a list with the focused row in
// its blue, a hint row). Up / down (or CH+ / CH-) move, MENU picks, EXIT backs out, digits 1-9 jump to a row; it closes
// itself after 15 s without a key. A value is changed in place: up / down step it (it takes effect at once), MENU or
// EXIT leave it, and it is kept across power-off (settings.c)
#include <string.h>
#include "debuglink/dl_fmt.h"
#include "hw.h"
#include "batt.h"
#include "lcd.h"
#include "keys.h"
#include "link.h"
#include "menu.h"
#include "ui.h"
#include "settings.h"
#include "console.h"
#include "mcache.h"
#include "keyfn.h"

#define FW_STR2(x)	#x
#define FW_STR(x)	FW_STR2(x)
#define TITLE_H		30
#define ROW_H		(S.text_small == TEXT_SMALL ? 20 : S.text_small == TEXT_LARGE ? 60 : 30)
#define ROW_FONT	(S.text_small == TEXT_SMALL ? &font_8x16 : S.text_small == TEXT_LARGE ? &font_16x32 : &font_12x24)
#define HINT_H		22
#define ROWS		((LCD_H - TITLE_H - HINT_H) / ROW_H)
#define IDLE_MS		15000u
#define MAX_ROWS	24

enum { M_TOP, M_ZONES, M_BAND, M_MIC, M_GPS, M_ABOUT, M_DISPLAY, M_KEYS, M_SOUND, M_ZERO, M_RSET, M_RGRP,
       M_RECENT, M_MSGS, M_MSG, M_NET, M_NETG, M_TOOLS, M_RM, M_RESET };
enum { V_NONE, V_VOLUME, V_MIC, V_CHIP, V_BEEP, V_PERMIT, V_BRIGHT, V_DIM, V_TURN, V_THEME, V_TEXT, V_BANDS, V_TOP, V_FRONT,
       V_LOCK, V_CACHE, V_BT, V_RESET, V_RSET, V_PF };	// V_PF + 0..8: P1 short, long, extra long, P2, P3; V_RSET a radio setting
#define V_GO	0xF0u		// a row that opens a page: V_GO | page

static bool open;
static uint8_t page, depth;
static uint16_t sel, top;
static uint8_t stack_page[4];
static uint16_t stack_sel[4];
static uint8_t editing;		// V_*: the focused row's value is being changed
static bool dirty, all_dirty;
static uint32_t key_ms, gps_ms;
static uint8_t zlist[255];	// the zones listed, in order
static uint8_t zn;
static uint8_t zv;		// 1: the zone list starts with VFO (our radio firmware: it takes the VFO key function)
#define KEYFN_VFO_TOGGLE	17u	// RadioFoundry core/input/keyassign.h
// Radio settings: the mic's copy of the radio's Settings (bt01_rf.h 77 / 78), its groups then a group's rows. A change
// goes to the radio, which sends the row back as it now stands (the mic shows "..." until then)
#define RS_WAIT_MS	2500u	// no row back this long: the radio didn't answer
static uint8_t rs_g;		// the group open
static uint8_t glist[16], gn;	// the groups listed (those with rows)
static uint32_t rs_drawn;
static uint8_t rs_wait_i = 0xFFu;	// the row changed, waiting for the radio (0xFF none)
static uint32_t rs_wait_ms;
static bool row_dim;		// row_text: the row can't be changed from here
// Recent, Messages and Net: the radio's own pages (bt01_rf.h 79 / 7A), as it sends their rows
#define PG_KEEP_MS	4000u	// asked again this often while open: a call or message that came shows
static uint32_t pg_drawn, pg_ka, pg_more_ms;
static uint16_t pg_msg;		// the message open
static uint8_t pg_scroll;	// the message's (or the Net's) first line shown
// The radio's own menus (bt01_rf.h 79 / 7A page MENU), as its screen has them: the screens opened from its main menu
// (a path, EXIT goes back along it), each one's rows as the radio sends them. Its text above the rows (a message's)
// is lines before them that aren't picked. Settings is the mic's own copy of them, with the mic's own group (M_RSET)
#define RM_DEPTH	9u
#define RM_WAIT_MS	2500u
#define RM_LINES	12u
static uint8_t rm_scr[RM_DEPTH], rm_n;
static uint16_t rm_arg[RM_DEPTH], rm_sel[RM_DEPTH];
static bool rm_wait;		// OK sent, its answer not here yet
static uint32_t rm_wait_ms;
static char rm_line[RM_LINES][34];	// the text above the rows, wrapped
static uint8_t rm_lines;
// A Settings row that opens a screen of the radio's (Bluetooth): the mic asks the radio for its Settings, the group in
// it and OK on the row, a step each once the radio's answer came, then shows that screen as the menus' (M_RM), over
// the group: EXIT comes back to it. rs_scr: the radio's number for its Settings, rs_gscr for a group (0 not known yet)
enum { AX_NONE, AX_SETS, AX_GROUP, AX_ROWS, AX_ROW };
static uint8_t ax_step, ax_i;	// what it waits for, and the row
static uint32_t ax_ms;
static uint8_t rs_scr, rs_gscr;
static uint8_t rm_base;		// the path's length under the group while a row's screen is open (0 none)

static uint8_t pg_of(uint8_t p)
{
	return p == M_RECENT ? BT01_RF_P_RECENT : p == M_MSGS || p == M_MSG ? BT01_RF_P_MSGS : BT01_RF_P_NET;
}

static void rs_groups(void)
{
	gn = 0;
	for (uint8_t g = 0; g < link_set_groups() && gn < sizeof glist; g++) {
		const bt01_rf_set_t *h = link_set_head(g);
		if (h != NULL && h->count != 0u) {
			glist[gn++] = g;
		}
	}
}

// A row's label with its digit (1-9: the key that jumps to it)
static void numbered(char *l, size_t ln, uint16_t i, const char *s)
{
	if (i < 9u) {
		dl_fmt(l, ln, "%u %s", i + 1u, s);
	} else {
		dl_fmt(l, ln, "%s", s);
	}
}

uint8_t bright_level(uint8_t step)
{
	static const uint8_t lv[6] = {0, 40, 80, 130, 190, 255};
	return lv[step <= 5u ? step : 4u];
}

bool menu_active(void)
{
	return open;
}

static void go(uint8_t p)
{
	if (depth < 4u) {
		stack_page[depth] = page;
		stack_sel[depth] = sel;
		depth++;
	}
	page = p;
	sel = top = 0;
	editing = V_NONE;
	all_dirty = true;
	if (p == M_ZONES) {
		uint8_t b = link_main_band();
		zn = 0;
		zv = link_rf() ? 1u : 0u;
		link_zone_names_fetch();
		for (unsigned z = 0; z < 256u && zn < (unsigned)sizeof zlist; z++) {
			bool there = (L.zones[z >> 3] >> (z & 7u)) & 1u, hidden = (L.zones[32u + (z >> 3)] >> (z & 7u)) & 1u;
			if (there && !hidden) {
				if (z == L.zidx[b]) {
					sel = zn;
				}
				zlist[zn++] = (uint8_t)z;
			}
		}
		sel = zv != 0u && link_vfo(b) ? 0u : (uint16_t)(sel + zv);	// VFO first, as on the radio
	} else if (p == M_BAND) {
		sel = link_main_band();
	} else if (p == M_GPS) {
		link_gps_ask();
		gps_ms = ms_now + 2000u;
	} else if (p == M_RSET) {
		rs_groups();
		if (gn == 0u && link_rf() && ms_now - link_set_sync_ms() > 3000u) {
			link_set_sync();	// none came (the radio started after the mic): ask again
		}
	} else if (p == M_RGRP) {
		rs_wait_i = 0xFFu;
	} else if (p == M_RECENT || p == M_MSGS || p == M_NET) {
		link_page_open(pg_of(p));
		pg_ka = ms_now;
		pg_scroll = 0;
	} else if (p == M_MSG) {
		pg_scroll = 0;
		link_page_text(pg_msg);
	}
}

static void ax_node(uint8_t scr, uint16_t arg, uint8_t step)
{
	link_menu_node(scr, arg);
	ax_step = step;
	ax_ms = ms_now;
}

static void rm_node(void)
{
	rm_lines = 0;
	rm_wait = false;
	pg_ka = ms_now;		// its rows come now: the refresh of those in view waits its time
	link_menu_node(rm_scr[rm_n - 1u], rm_arg[rm_n - 1u]);
}

void menu_open(void)
{
	open = true;
	depth = 0;
	ax_step = AX_NONE;
	rs_scr = rs_gscr = rm_base = 0;	// another radio, or another build, numbers its screens its own way
	page = M_TOP;
	if (!link_up()) {
		// No radio (out of range, off): the mic's own settings still work; the radio's menus come back with the link
		page = M_MIC;
	} else if (link_rf()) {
		// Our radio: its own main menu
		page = M_RM;
		rm_n = 1;
		rm_scr[0] = BT01_RF_SCR_MENU;
		rm_arg[0] = 0;
		rm_node();
	}
	sel = top = 0;
	editing = V_NONE;
	all_dirty = true;
	key_ms = ms_now;
	con_trace(TR_KEYS, "menu open");
}

// The link lost: on the mic's own pages the menu stays (they work without a radio), the radio's pages close
bool menu_mic_page(void)
{
	return open && (page == M_MIC || page == M_DISPLAY || page == M_KEYS || page == M_SOUND || page == M_ABOUT);
}

// The link lost on a mic page: the radio's pages behind it go (Back closes the menu, as when opened with no link)
void menu_link_lost(void)
{
	if (page != M_MIC) {
		page = M_MIC;
		sel = 0;
	}
	depth = 0;
	ax_step = AX_NONE;
	rm_base = 0;
	top = 0;
	if (editing != V_NONE) {
		settings_changed();	// a value being changed is kept
	}
	editing = V_NONE;
	all_dirty = true;
}

void menu_close(void)
{
	if (editing != V_NONE) {
		settings_changed();
	}
	open = false;
	editing = V_NONE;
}

static void back(void)
{
	if (editing != V_NONE) {
		editing = V_NONE;
		settings_changed();
		dirty = true;
		return;
	}
	if (ax_step != AX_NONE) {
		ax_step = AX_NONE;	// a row's screen on its way: not wanted any more
		dirty = true;
		return;
	}
	if (page == M_RM && rm_n > rm_base + 1u) {
		rm_n--;
		sel = rm_sel[rm_n - 1u];
		top = 0;
		rm_node();
		all_dirty = true;
		return;
	}
	if (depth == 0u) {
		menu_close();
		return;
	}
	if (page == M_RM) {
		rm_n = rm_base;		// the row's screen left: the group it was opened from
		rm_base = 0;
	}
	depth--;
	page = stack_page[depth];
	sel = stack_sel[depth];
	top = 0;
	if (page == M_RM) {
		rm_node();	// its rows again (another screen's came meanwhile)
	}
	all_dirty = true;
}

// ---- the rows of each page ----
// The main menu, as the radio's (core/ui main menu): Contacts and Channels aren't on the mic yet
static const char *const top_rows[] = {"Messages", "Recent", "Zones", "Tools", "Settings"};
static const uint8_t top_go[] = {M_MSGS, M_RECENT, M_ZONES, M_TOOLS, M_RSET};
// Tools, as on the radio (its Tools menu): the position, the net; then the mic's main band (A / B)
static const char *const tools_rows[] = {"Position", "Net", "Main band"};
static const uint8_t tools_go[] = {M_GPS, M_NETG, M_BAND};
// Net: what the radio's net does, from the mic (its status, the keys' zeroize)
static const char *const net_rows[] = {"Status", "Zeroize keys"};
static const uint8_t net_go[] = {M_NET, M_ZERO};
// Settings > Mic: the mic's own settings, after the radio's groups. They act at once and are kept across power-off
// Menu cache: the radios' screens kept in the mic's flash (mcache.c), how much, and OK forgets them
// Bluetooth: OK turns the mic's Bluetooth module off (no radio can find or reach it: another mic can pair) or on
// Reset to defaults: every mic setting back as it came (after a yes on its own page), for troubleshooting
static const char *const mic_rows[] = {"Volume", "Mic gain", "NR level", "Sound", "Display", "Keys",
				       "Bluetooth", "Menu cache", "Reset to defaults", "About"};
static const uint8_t mic_v[] = {V_VOLUME, V_MIC, V_CHIP, V_GO | M_SOUND, V_GO | M_DISPLAY, V_GO | M_KEYS, V_BT, V_CACHE,
				V_RESET, V_GO | M_ABOUT};
static const char *const sound_rows[] = {"Key beep", "Talk Permit Tone"};
static const uint8_t sound_v[] = {V_BEEP, V_PERMIT};
static const char *const display_rows[] = {"Brightness", "Dim after", "Rotate", "Theme", "Text size", "Bands"};
static const uint8_t display_v[] = {V_BRIGHT, V_DIM, V_TURN, V_THEME, V_TEXT, V_BANDS};
static const char *const keys_rows[] = {"Top keys", "Front keys", "P1", "P1 long", "P1 3 s", "P2", "P2 long",
					"P2 3 s", "P3", "P3 long", "P3 3 s", "Key lock"};
static const uint8_t keys_v[] = {V_TOP, V_FRONT, V_PF, V_PF + 1, V_PF + 2, V_PF + 3, V_PF + 4, V_PF + 5, V_PF + 6,
				 V_PF + 7, V_PF + 8, V_LOCK};
static const char *const bands_name[BANDS_N] = {"Dual", "Single", "A only", "B only"};
#define N_OF(a)		(sizeof (a) / sizeof (a)[0])
static const uint8_t dim_steps[] = {0, 10, 30, 60};

static uint16_t rows(void)
{
	switch (page) {
	case M_TOP:
		return sizeof top_rows / sizeof top_rows[0];
	case M_ZONES:
		return (uint8_t)(zn + zv);
	case M_BAND:
		return 2;
	case M_MIC:
		return N_OF(mic_rows);
	case M_NETG:
		return N_OF(net_rows);
	case M_TOOLS:
		return N_OF(tools_rows);
	case M_SOUND:
		return N_OF(sound_rows);
	case M_DISPLAY:
		return N_OF(display_rows);
	case M_KEYS:
		return N_OF(keys_rows);
	case M_RSET:
		return (uint8_t)(gn + 1u);	// the radio's groups, then Mic
	case M_RGRP: {
		const bt01_rf_set_t *h = link_set_head(rs_g);
		return h != NULL ? h->count : 0u;
	}
	case M_RECENT:
	case M_MSGS: {
		int n = link_page_count();
		return n <= 0 ? 0u : n > (int)PG_MAX ? (uint8_t)PG_MAX : (uint8_t)n;
	}
	case M_RM: {
		int n = link_page_count();
		return (uint16_t)(rm_lines + (n > 0 ? (unsigned)n : 0u));
	}
	default:
		return 0;
	}
}

// A radio setting's row picked, or stepped while it is being changed (dir 1 up, -1 down; 0 MENU)
static void rs_change(int dir)
{
	const bt01_rf_set_t *r = link_set_row(rs_g, sel, NULL);
	if (r == NULL) {
		return;		// not here yet
	}
	if (!link_rf()) {
		ui_note("Needs a RadioFoundry radio");
		editing = V_NONE;
		return;
	}
	if (r->flags & BT01_RF_SF_LOCKED) {
		ui_note("Key PIN: set this on the radio");
		return;
	}
	if (r->type == BT01_RF_ST_ACTION) {
		if (rs_scr == 0u) {
			ui_note("Set this on the radio");	// its menus never came: an older radio firmware
			return;
		}
		ax_i = (uint8_t)sel;
		if (rs_gscr != 0u) {
			ax_node(rs_gscr, rs_g, AX_ROWS);
		} else {
			ax_node(rs_scr, 0, AX_SETS);
		}
		dirty = true;
		return;
	}
	if (dir == 0 && r->type != BT01_RF_ST_TOGGLE) {
		editing = editing == V_NONE ? V_RSET : V_NONE;	// a list or a number: up / down step it
		dirty = true;
		return;
	}
	if (r->type == BT01_RF_ST_TOGGLE) {
		link_set_put(r, BT01_RF_S_PUT, r->value ? 0 : 1);
	} else {
		link_set_put(r, BT01_RF_S_STEP, dir);
	}
	rs_wait_i = sel;
	rs_wait_ms = MS_STAMP();
	dirty = true;
}

static uint8_t row_value(uint8_t i)
{
	return page == M_MIC ? mic_v[i] : page == M_DISPLAY ? display_v[i] : page == M_KEYS ? keys_v[i] :
	       page == M_SOUND ? sound_v[i] : V_NONE;
}

// A value's text: "Radio 5" while the radio's own level is used
static void value_text(uint8_t v, char *o, size_t n)
{
	switch (v) {
	case V_VOLUME:
		if (link_volume() == 0u) {
			dl_fmt(o, n, "Off");
		} else {
			dl_fmt(o, n, "%u", link_volume());
		}
		break;
	case V_BEEP:
		dl_fmt(o, n, S.beep_off ? "Off" : "On");
		break;
	case V_PERMIT:
		dl_fmt(o, n, S.permit_off ? "Off" : "On");
		break;
	case V_MIC:
		dl_fmt(o, n, S.mic_gain == SET_RADIO ? "Radio %u" : "%u", link_mic_gain());
		break;
	case V_CHIP:
		dl_fmt(o, n, S.nr_tx == SET_RADIO ? "Radio %u" : "%u", link_nr_tx());
		break;
	case V_BRIGHT:
		dl_fmt(o, n, "%u", S.bright);
		break;
	case V_DIM:
		if (S.dim_s == 0u) {
			dl_fmt(o, n, "Never");
		} else {
			dl_fmt(o, n, "%u s", S.dim_s);
		}
		break;
	case V_TURN:
		dl_fmt(o, n, "%s", orient_name[S.orient < ORIENT_N ? S.orient : 0]);
		break;
	case V_THEME:
		dl_fmt(o, n, "%s", theme_name[S.theme < THEME_N ? S.theme : 0]);
		break;
	case V_TEXT:
		dl_fmt(o, n, "%s", S.text_small == TEXT_SMALL ? "Small" : S.text_small == TEXT_LARGE ? "Large" : "Normal");
		break;
	case V_BANDS:
		dl_fmt(o, n, "%s", bands_name[S.bands < BANDS_N ? S.bands : 0]);
		break;
	case V_TOP:
	case V_FRONT: {
		uint8_t pr = v == V_TOP ? S.top_pair : S.front_pair;
		dl_fmt(o, n, "%s", pair_name[pr < 3u ? pr : 0]);
		break;
	}
	case V_LOCK:
		dl_fmt(o, n, S.lock ? "On" : "Off");
		break;
	case V_BT:
		dl_fmt(o, n, S.bt_off ? "Off" : "On");
		break;
	case V_CACHE:
		if (mc_clearing()) {
			dl_fmt(o, n, "Clearing");
		} else {
			dl_fmt(o, n, "%lu KB", (unsigned long)((mc_used() + 1023u) / 1024u));
		}
		break;
	default:
		if (v >= V_PF && v < V_PF + 9u) {
			uint8_t slot = (uint8_t)(v - V_PF);
			if (S.pf[slot] == FN_DEFAULT) {
				dl_fmt(o, n, "(%s)", fn_name[keyfn_effective(slot)]);	// the radio's choice
			} else {
				dl_fmt(o, n, "%s", fn_name[S.pf[slot] < FN_N ? S.pf[slot] : FN_NONE]);
			}
			break;
		}
		if ((v & V_GO) == V_GO) {
			dl_fmt(o, n, ">");
			break;
		}
		o[0] = '\0';
		break;
	}
}

// One step of a value; "Radio" sits below the lowest number
static uint8_t step_level(uint8_t cur, uint8_t now, uint8_t lo, uint8_t hi, bool up)
{
	if (cur == SET_RADIO) {
		return up ? (uint8_t)(now < hi ? now + 1u : hi) : (uint8_t)(now > lo ? now - 1u : lo);
	}
	if (up) {
		return cur < hi ? (uint8_t)(cur + 1u) : hi;
	}
	return cur > lo ? (uint8_t)(cur - 1u) : SET_RADIO;
}

static void value_step(uint8_t v, bool up)
{
	switch (v) {
	case V_VOLUME:
	{
		uint8_t nv = step_level(link_volume(), link_volume(), 0, 10, up);	// no "Radio" below Off
		link_volume_set(nv == SET_RADIO ? 0u : nv);	// the main band's in a dual watch
		link_levels();
	}
		break;
	case V_MIC:
		S.mic_gain = step_level(S.mic_gain, link_mic_gain(), 1, 16, up);
		link_levels();
		break;
	case V_CHIP:
		S.nr_tx = step_level(S.nr_tx, link_nr_tx(), 0, 15, up);
		link_levels();
		break;
	case V_BEEP:
		S.beep_off = !S.beep_off;
		break;
	case V_PERMIT:
		S.permit_off = !S.permit_off;
		break;
	case V_BRIGHT:
		S.bright = up ? (S.bright < 5u ? S.bright + 1u : 5u) : (S.bright > 1u ? S.bright - 1u : 1u);
		backlight(bright_level(S.bright));
		break;
	case V_DIM: {
		unsigned i = 0;
		while (i < sizeof dim_steps - 1u && dim_steps[i] != S.dim_s) {
			i++;
		}
		i = up ? (i + 1u < sizeof dim_steps ? i + 1u : i) : (i > 0u ? i - 1u : 0u);
		S.dim_s = dim_steps[i];
		break;
	}
	case V_TURN:
		S.orient = (uint8_t)((S.orient + (up ? 1u : ORIENT_N - 1u)) % ORIENT_N);
		lcd_orient(S.orient);
		all_dirty = true;
		break;
	case V_THEME:
		S.theme = (uint8_t)((S.theme + (up ? 1u : THEME_N - 1u)) % THEME_N);
		lcd_theme(S.theme);
		all_dirty = true;
		break;
	case V_TEXT:
		S.text_small = (uint8_t)((S.text_small + (up ? 1u : TEXT_N - 1u)) % TEXT_N);
		top = 0;
		all_dirty = true;
		break;
	case V_BANDS:
		S.bands = (uint8_t)((S.bands + (up ? 1u : BANDS_N - 1u)) % BANDS_N);
		break;
	case V_TOP:
		S.top_pair = (uint8_t)((S.top_pair + (up ? 1u : PAIR_N - 1u)) % PAIR_N);
		break;
	case V_FRONT:
		S.front_pair = (uint8_t)((S.front_pair + (up ? 1u : PAIR_N - 1u)) % PAIR_N);
		break;
	case V_LOCK:
		S.lock = !S.lock;
		break;
	default:
		if (v >= V_PF && v < V_PF + 9u) {
			uint8_t *f = &S.pf[v - V_PF];
			*f = (uint8_t)((*f + (up ? 1u : FN_N - 1u)) % FN_N);
		}
		break;
	}
	dirty = true;
}

static void pick(void)
{
	switch (page) {
	case M_RM: {
		// OK on the row, as on the radio: it answers where that went (menu_draw)
		if (sel < rm_lines || rm_wait) {
			break;
		}
		uint16_t i = (uint16_t)(sel - rm_lines);
		const pg_row_t *r = link_page_row(i);
		if (r == NULL || (r->flags & BT01_RF_PF_INFO) != 0u) {
			break;
		}
		rm_sel[rm_n - 1u] = i;		// without the text above: it comes again on the way back, and moves the focus (rm_tick)
		rm_wait = true;
		rm_wait_ms = ms_now;
		link_menu_pick(i);
		dirty = true;
		break;
	}
	case M_RSET:
		if (sel < gn) {
			rs_g = glist[sel];
			go(M_RGRP);
		} else {
			go(M_MIC);
		}
		break;
	case M_RGRP:
		rs_change(0);
		break;
	case M_RECENT:
		// The station: PTT talks to it now (as OK on the radio's Recent), the radio says who
		if (link_page_row(sel) != NULL) {
			link_page_talk(sel);
			menu_close();
		}
		break;
	case M_MSGS:
		if (link_page_row(sel) != NULL) {
			pg_msg = sel;
			go(M_MSG);
		}
		break;
	case M_MSG:
		// Reply by voice: PTT talks to the sender
		link_page_talk(pg_msg);
		menu_close();
		break;
	case M_RESET:
		// Every mic setting to its default, and in use at once: the screen, the light, the levels, Bluetooth on
		settings_reset();
		lcd_theme(S.theme);
		ui_orient(S.orient);
		backlight(bright_level(S.bright));
		link_bt_power();
		link_levels();
		con_log("mic settings reset to defaults");
		menu_close();
		ui_note("Mic reset to defaults");
		break;
	case M_ZERO:
		// The mic's confirmation done: the radio opens its own (OK there wipes), so a slip on the mic wipes nothing
		if (link_rf()) {
			link_radio_fn(BT01_RF_FN_ZEROIZE, false);
			menu_close();
			ui_note("Confirm on the radio");
		}
		break;
	case M_TOP:
		go(top_go[sel]);
		break;
	case M_ZONES:
		if (sel < zv) {
			link_radio_fn(KEYFN_VFO_TOGGLE, false);	// VFO on, or back to the channel
			menu_close();
		} else if (sel < zn + zv) {
			if (zv != 0u && link_vfo(link_main_band())) {
				link_radio_fn(KEYFN_VFO_TOGGLE, false);	// a zone: out of the VFO first
			}
			link_zone_goto(zlist[sel - zv]);
			menu_close();
		}
		break;
	case M_BAND:
		link_band_set(sel);
		menu_close();
		break;
	case M_NETG:
		go(net_go[sel]);
		break;
	case M_TOOLS:
		go(tools_go[sel]);
		break;
	case M_MIC:
	case M_SOUND:
	case M_DISPLAY:
	case M_KEYS: {
		uint8_t v = row_value(sel);
		if (editing == V_NONE && (v & V_GO) == V_GO) {
			go((uint8_t)(v & 0x0Fu));
			break;
		}
		if (v == V_BT) {
			S.bt_off = !S.bt_off;
			settings_changed();
			link_bt_power();
			ui_note(S.bt_off ? "Bluetooth off" : "Bluetooth on");
			dirty = true;
			break;
		}
		if (v == V_RESET) {
			go(M_RESET);
			break;
		}
		if (v == V_CACHE) {
			mc_clear();		// erased in the background (mc_poll); screens are kept again as they open
			ui_note("Menu cache cleared");
			dirty = true;
			break;
		}
		if (editing != V_NONE) {
			editing = V_NONE;
			settings_changed();
		} else {
			editing = v;
		}
		dirty = true;
		break;
	}
	default:
		break;
	}
}

void menu_key(uint8_t k)
{
	key_ms = ms_now;
	if (ax_step != AX_NONE && k != K_EXIT) {
		return;		// a row's screen on its way
	}
	bool up = k == K_UP || k == K_CHDN, down = k == K_DOWN || k == K_CHUP;
	if ((page == M_MSG || page == M_NET) && (up || down)) {
		// a text: up / down scroll it
		if (up && pg_scroll > 0u) {
			pg_scroll--;
		} else if (down) {
			pg_scroll++;	// held at its end by the drawing
		}
		dirty = true;
		return;
	}
	if (k == K_EXIT) {
		back();
	} else if (k == K_MENU) {
		pick();
	} else if (editing == V_RSET && (up || down)) {
		rs_change(up ? 1 : -1);
	} else if (editing != V_NONE && (up || down)) {
		value_step(editing, up);
	} else if (up || down) {
		uint16_t n = rows();
		if (n != 0u) {
			sel = up ? (uint16_t)(sel == 0u ? n - 1u : sel - 1u) : (uint16_t)(sel + 1u >= n ? 0u : sel + 1u);
			dirty = true;
		}
	} else if (k >= 2u && k <= 10u && editing == V_NONE && k - 1u + (page == M_RM ? rm_lines : 0u) <= rows()) {
		// the 1 key (code 2): the first row, under the text above them (a radio screen's), as they are numbered
		sel = (uint16_t)(k - 2u + (page == M_RM ? rm_lines : 0u));
		pick();
	}
}

// ---- drawing ----
static void title(const char *t)
{
	lcd_fill(0, 0, LCD_W, TITLE_H, C_HINT_BG);
	lcd_text(&font_12x24, 8, 3, t, C_FG, C_HINT_BG, LCD_W - 16);
	lcd_fill(0, TITLE_H - 1, LCD_W, 1, C_LINE);
}

static void hint(const char *l, const char *r)
{
	int y = LCD_H - HINT_H;
	lcd_fill(0, y, LCD_W, HINT_H, C_HINT_BG);
	lcd_text(&font_8x16, 6, y + 4, l, C_DIM, C_HINT_BG, LCD_W / 2);
	lcd_text(&font_8x16, LCD_W - 6 - lcd_text_w(&font_8x16, r), y + 4, r, C_DIM, C_HINT_BG, 0);
}

static void row_text(uint16_t i, char *l, size_t ln, char *v, size_t vn)
{
	v[0] = '\0';
	row_dim = false;
	switch (page) {
	case M_RM: {
		if (i < rm_lines) {
			dl_fmt(l, ln, "%s", rm_line[i]);	// the text above the rows
			break;
		}
		const pg_row_t *r = link_page_row((uint16_t)(i - rm_lines));
		if (r == NULL) {
			dl_fmt(l, ln, "...");	// still coming
			break;
		}
		// The radio's arrow (a call it made) isn't in the mic's font: "> " instead
		char a[BT01_RF_PROW_LABEL + 3u];
		const char *lb = r->label;
		if ((uint8_t)lb[0] == 0x82u) {
			dl_fmt(a, sizeof a, "> %s", lb + 1);
			lb = a;
		}
		if ((r->flags & BT01_RF_PF_INFO) != 0u) {
			dl_fmt(l, ln, "%s", lb);
		} else {
			numbered(l, ln, (uint16_t)(i - rm_lines), lb);
		}
		dl_fmt(v, vn, "%s", rm_wait && i == sel ? "..." : r->value);
		row_dim = (r->flags & (BT01_RF_PF_DIM | BT01_RF_PF_INFO)) != 0u;
		break;
	}
	case M_RSET: {
		const bt01_rf_set_t *h = i < gn ? link_set_head(glist[i]) : NULL;
		numbered(l, ln, i, i >= gn ? "Mic" : h != NULL ? h->label : "");
		dl_fmt(v, vn, ">");
		break;
	}
	case M_RECENT:
	case M_MSGS: {
		const pg_row_t *r = link_page_row(i);
		if (r == NULL) {
			dl_fmt(l, ln, "...");	// still coming
			break;
		}
		bool out = (r->flags & BT01_RF_PF_OUT) != 0u, nw = (r->flags & BT01_RF_PF_NEW) != 0u;
		dl_fmt(l, ln, "%s%s", page == M_MSGS && nw ? "* " : out ? "> " : "", r->label);
		dl_fmt(v, vn, "%s", r->value);
		row_dim = page == M_MSGS && !nw;
		break;
	}
	case M_RGRP: {
		uint32_t at = 0;
		const bt01_rf_set_t *r = link_set_row(rs_g, i, &at);
		if (r == NULL) {
			dl_fmt(l, ln, "...");	// still coming
			break;
		}
		numbered(l, ln, i, r->label);
		bool waiting = (i == rs_wait_i && (int32_t)(at - rs_wait_ms) < 0) || (ax_step != AX_NONE && i == ax_i);
		dl_fmt(v, vn, "%s", waiting ? "..." : r->type == BT01_RF_ST_ACTION ? ">" : r->text);
		row_dim = (r->flags & (BT01_RF_SF_DIM | BT01_RF_SF_LOCKED)) != 0u;
		break;
	}
	case M_TOP:
		numbered(l, ln, i, top_rows[i]);
		if (top_go[i] == M_ZONES) {
			uint8_t b = link_main_band();
			dl_fmt(v, vn, "%u", L.zidx[b] + 1u);
		} else if (top_go[i] == M_MSGS && link_rf() && L.rfi.unread != 0u) {
			dl_fmt(v, vn, "%u new", L.rfi.unread);
		}
		break;
	case M_ZONES: {
		uint8_t b = link_main_band();
		bool vfo = zv != 0u && link_vfo(b);
		if (i < zv) {
			dl_fmt(l, ln, "VFO");
			if (vfo) {
				dl_fmt(v, vn, "now");
			}
			break;
		}
		uint8_t z = zlist[i - zv];
		const char *name = link_zone_name(z);
		if (name != NULL && name[0] != '\0') {
			dl_fmt(l, ln, "%s", name);
		} else if (z == L.zidx[b] && L.zname[b][0] != '\0') {
			dl_fmt(l, ln, "%s", L.zname[b]);
		} else {
			dl_fmt(l, ln, "Zone %u", z + 1u);
		}
		if (z == L.zidx[b] && !vfo) {
			dl_fmt(v, vn, "now");
		}
		break;
	}
	case M_BAND:
		dl_fmt(l, ln, "Band %c", i ? 'B' : 'A');
		if (i == link_main_band()) {
			dl_fmt(v, vn, "now");
		}
		break;
	case M_NETG:
		numbered(l, ln, i, net_rows[i]);
		dl_fmt(v, vn, ">");
		break;
	case M_TOOLS:
		numbered(l, ln, i, tools_rows[i]);
		if (tools_go[i] == M_BAND) {
			dl_fmt(v, vn, "%c", link_main_band() ? 'B' : 'A');
		} else {
			dl_fmt(v, vn, ">");
		}
		break;
	case M_MIC:
		dl_fmt(l, ln, "%u %s", i + 1u, mic_rows[i]);
		value_text(mic_v[i], v, vn);
		break;
	case M_SOUND:
		dl_fmt(l, ln, "%u %s", i + 1u, sound_rows[i]);
		value_text(sound_v[i], v, vn);
		break;
	case M_DISPLAY:
		dl_fmt(l, ln, "%u %s", i + 1u, display_rows[i]);
		value_text(display_v[i], v, vn);
		break;
	case M_KEYS:
		if (i < 9u) {
			dl_fmt(l, ln, "%u %s", i + 1u, keys_rows[i]);
		} else {
			dl_fmt(l, ln, "%s", keys_rows[i]);	// past 9: no digit jumps to it
		}
		value_text(keys_v[i], v, vn);
		break;
	default:
		l[0] = '\0';
		break;
	}
}

static void list_draw(const char *t)
{
	static uint16_t was_n;
	static uint8_t was_page;
	uint16_t n = rows();
	if (n != was_n || page != was_page) {
		all_dirty = true;	// rows came or went: the screen whole (no word left of "Asking the radio...")
		was_n = n;
		was_page = page;
	}
	if (sel < top) {
		top = sel;
	} else if (sel >= top + ROWS) {
		top = (uint16_t)(sel - ROWS + 1);
		all_dirty = true;
	}
	if (all_dirty) {
		lcd_fill(0, 0, LCD_W, LCD_H, C_BG);
		title(t);
	}
	for (int r = 0; r < ROWS; r++) {
		uint16_t i = (uint16_t)(top + r);
		int y = TITLE_H + r * ROW_H;
		if (i >= n) {
			if (all_dirty) {
				lcd_fill(0, y, LCD_W, ROW_H, C_BG);
			}
			continue;
		}
		char l[36], v[20];
		row_text(i, l, sizeof l, v, sizeof v);
		bool focus = i == sel, edit = focus && editing != V_NONE;
		color_t bg = focus ? C_FOCUS : C_BG, vfg = edit ? C_AMBER : focus ? C_FG : C_DIM;
		color_t lfg = row_dim ? C_DIM : C_FG;
		const font_t *f = ROW_FONT;
		lcd_fill(0, y, LCD_W, ROW_H, bg);
		if (S.text_small == TEXT_LARGE) {
			// Large: the label on a line of its own, the value under it at the right (a smaller font), so neither
			// is cut
			const font_t *vf = &font_12x24;
			lcd_text(f, 6, y + 2, l, lfg, bg, LCD_W - 8);
			if (v[0] != '\0') {
				lcd_text(vf, LCD_W - 8 - lcd_text_w(vf, v), y + ROW_H - vf->h - 3, v, vfg, bg, 0);
			}
			continue;
		}
		int vw = lcd_text_w(f, v), ty = y + (ROW_H - f->h) / 2;
		lcd_text(f, 8, ty, l, lfg, bg, v[0] != '\0' ? LCD_W - 24 - vw : LCD_W - 12);
		if (v[0] != '\0') {
			lcd_text(f, LCD_W - 8 - vw, ty, v, vfg, bg, 0);
		}
	}
	if (n == 0u && page == M_RM) {
		const char *m = link_page_count() < 0 ? "Asking the radio..." : "Nothing here";
		lcd_fill(0, TITLE_H + 4, LCD_W, 24, C_BG);
		lcd_text(&font_8x16, 8, TITLE_H + 8, m, C_DIM, C_BG, LCD_W - 16);
	}
	if (n == 0u && (page == M_RECENT || page == M_MSGS)) {
		const char *m = !link_rf() ? "Needs a RadioFoundry radio" : link_page_count() < 0 ?
				"Asking the radio..." : page == M_MSGS ? "No messages" : "No calls heard yet";
		lcd_fill(0, TITLE_H + 4, LCD_W, 24, C_BG);
		lcd_text(&font_8x16, 8, TITLE_H + 8, m, C_DIM, C_BG, LCD_W - 16);
	}
	if (editing != V_NONE) {
		hint("Up/Dn: change", "MENU: done");
	} else if (page == M_RECENT) {
		hint("MENU: talk to", "EXIT: back");
	} else if (page == M_MSGS) {
		hint("MENU: read", "EXIT: back");
	} else if (page == M_TOP || (page == M_RM && rm_n <= 1u) || (page == M_MIC && depth == 0u)) {
		hint("MENU: open", "EXIT: close");
	} else {
		hint("MENU: pick", "EXIT: back");
	}
}

static void lines(const char *t, const char *const *l, unsigned n)
{
	lcd_fill(0, 0, LCD_W, LCD_H, C_BG);
	title(t);
	for (unsigned i = 0; i < n; i++) {
		lcd_text(&font_8x16, 8, TITLE_H + 8 + (int)i * 22, l[i], i == 0u ? C_FG : C_DIM, C_BG, LCD_W - 16);
	}
	hint("", "EXIT: back");
}

static void field_copy(char *o, size_t on, const char *s, size_t n)
{
	size_t k = 0;
	for (; k < n && k + 1u < on && s[k] != '\0'; k++) {
		o[k] = s[k];
	}
	o[k] = '\0';
}

static void gps_draw(void)
{
	char a[6][34];
	const char *l[6];
	unsigned n;
	uint8_t st = L.status[3];
	if ((st & 0x08u) == 0u) {
		dl_fmt(a[0], sizeof a[0], "GPS is off on the radio");
		n = 1;
	} else if ((st & 0x10u) == 0u || L.gps_ms == 0u) {
		dl_fmt(a[0], sizeof a[0], "No GPS position yet");
		n = 1;
	} else {
		// The radio's position page: latitude, longitude, speed, altitude, date, time, as the radio wrote them
		static const uint8_t at[6] = {0, 15, 30, 55, 65, 75}, len[6] = {15, 15, 25, 10, 10, 16};
		for (n = 0; n < 6u; n++) {
			field_copy(a[n], sizeof a[n], L.gps + at[n], len[n]);
		}
	}
	for (unsigned i = 0; i < n; i++) {
		l[i] = a[i];
	}
	lines("Position", l, n);
}

static void about_draw(void)
{
	static char a[7][34];
	dl_fmt(a[0], sizeof a[0], "RadioFoundry %s", con_version());
	dl_fmt(a[1], sizeof a[1], "Built %s", con_built());
	dl_fmt(a[2], sizeof a[2], "Radio %s", L.radio_ver[0] != '\0' ? L.radio_ver : "-");
	dl_fmt(a[3], sizeof a[3], "Link %s", L.port == PORT_BT ? "Bluetooth" : L.port == PORT_CABLE ? "cable" : "none");
	dl_fmt(a[4], sizeof a[4], "BT %s", L.module ? L.module_ver : "-");
	dl_fmt(a[5], sizeof a[5], "Up %lu min", (unsigned long)(ms_now / 60000u));
	if (usb_ready()) {	// the cell reads high while it charges: no percentage
		dl_fmt(a[6], sizeof a[6], "Battery %u.%02u V, on USB", batt_cv() / 100u, batt_cv() % 100u);
	} else {
		dl_fmt(a[6], sizeof a[6], "Battery %u %%, %u.%02u V", batt_pct(), batt_cv() / 100u, batt_cv() % 100u);
	}
	const char *l[7] = {a[0], a[1], a[2], a[3], a[4], a[5], a[6]};
	lines("About", l, 7);
}

// A text over the page, wrapped at words, from line pg_scroll (held so the last line stays at the bottom)
static void text_draw(const char *t, const char *s, const char *hl, const char *hr)
{
	const font_t *f = &font_8x16;
	int per = (LCD_W - 16) / 8, rows = (LCD_H - TITLE_H - HINT_H - 8) / 20;
	static char ln[40][34];
	int n = 0;
	while (*s != '\0' && n < 40) {
		const char *e = s;
		int k = 0;
		while (e[k] != '\0' && e[k] != '\n' && k < per && k < 33) {
			k++;
		}
		int cut = k;
		if (e[k] != '\0' && e[k] != '\n') {
			while (cut > 0 && e[cut] != ' ') {
				cut--;
			}
			if (cut == 0) {
				cut = k;	// one long word: cut where it fills the line
			}
		}
		memcpy(ln[n], s, (size_t)cut);
		ln[n][cut] = '\0';
		n++;
		s += cut;
		if (*s == ' ' || *s == '\n') {
			s++;
		}
	}
	int most = n > rows ? n - rows : 0;
	if (pg_scroll > most) {
		pg_scroll = (uint8_t)most;
	}
	lcd_fill(0, 0, LCD_W, LCD_H, C_BG);
	title(t);
	for (int i = 0; i < rows && pg_scroll + i < n; i++) {
		lcd_text(f, 8, TITLE_H + 6 + i * 20, ln[pg_scroll + i], C_FG, C_BG, LCD_W - 16);
	}
	if (most > 0) {
		// where in the text: a bar at the right
		int h = LCD_H - TITLE_H - HINT_H, bh = h * rows / n, by = TITLE_H + (h - bh) * pg_scroll / most;
		lcd_fill(LCD_W - 3, by, 3, bh, C_DIM);
	}
	hint(hl, hr);
}

// The message open, or the Net's lines, as one text
static const char *page_text(void)
{
	static char t[PG_MAX * (BT01_RF_PROW_LABEL + 1u) + 1u];
	if (page == M_MSG) {
		bool whole;
		const char *b = link_page_body(&whole);
		const pg_row_t *r = link_page_row(pg_msg);
		dl_fmt(t, sizeof t, "%s  %s\n%s", r != NULL ? r->label : "", r != NULL ? r->value : "",
			 whole ? b : link_rf() ? "..." : "Needs a RadioFoundry radio");
		return t;
	}
	size_t o = 0;
	int n = link_page_count();
	t[0] = '\0';
	for (uint16_t i = 0; n > 0 && i < (uint16_t)n && i < PG_MAX && o < sizeof t; i++) {
		const pg_row_t *r = link_page_row(i);
		o += (size_t)dl_fmt(t + o, sizeof t - o, "%s%s", i != 0u ? "\n" : "", r != NULL ? r->label : "...");
	}
	if (n <= 0) {
		dl_fmt(t, sizeof t, "%s", !link_rf() ? "Needs a RadioFoundry radio" : n < 0 ? "Asking the radio..." :
			 "Not in a net");
	}
	return t;
}

static void msg_draw(void)
{
	text_draw("Message", page_text(), "MENU: talk to", "EXIT: back");
}

static void net_draw(void)
{
	text_draw("Net status", page_text(), "Up/Dn: scroll", "EXIT: back");
}

// A text's hash (a page's text: drawn again only when it changed)
static uint32_t text_sum(uint32_t s, const char *t)
{
	while (*t != '\0') {
		s = s * 31u + (uint8_t)*t++;
	}
	return s * 31u;
}

// The text above a radio screen's rows, wrapped at words into rm_line (once all of it came)
static void rm_wrap(void)
{
	bool whole;
	const char *s = link_page_body(&whole);
	rm_lines = 0;
	if (!whole) {
		return;
	}
	const font_t *f = ROW_FONT;
	int per = (LCD_W - 16) / f->w;
	if (per > 33) {
		per = 33;
	}
	while (*s != '\0' && rm_lines < RM_LINES) {
		int k = 0;
		while (s[k] != '\0' && s[k] != '\n' && k < per) {
			k++;
		}
		int cut = k;
		if (s[k] != '\0' && s[k] != '\n') {
			while (cut > 0 && s[cut] != ' ') {
				cut--;
			}
			if (cut == 0) {
				cut = k;
			}
		}
		memcpy(rm_line[rm_lines], s, (size_t)cut);
		rm_line[rm_lines][cut] = '\0';
		rm_lines++;
		s += cut;
		if (*s == ' ' || *s == '\n') {
			s++;
		}
	}
}

// The radio's menus: its answer to OK, its Settings (the mic's copy), the text above the rows. True: the page left
static bool rm_tick(void)
{
	uint8_t kind, scr, flags;
	uint16_t arg;
	const char *name;
	bool wrong;
	if (link_menu_go(&kind, &scr, &arg, &name, &wrong)) {
		rm_wait = false;
		dirty = true;
		if (wrong && rm_base != 0u && rm_n == rm_base + 1u) {
			// The same for a Settings row's screen: back to the group, unless another screen opened instead
			if (kind == BT01_RF_GO_OPEN) {
				rm_n--;
			} else if (kind == BT01_RF_GO_STAY || kind == BT01_RF_GO_BACK) {
				back();
				return true;
			}
		} else if (wrong && rm_n > 1u) {
			// The screen opened ahead (the row's OK went there last time) wasn't where it went now: back on the row
			rm_n--;
			sel = rm_sel[rm_n - 1u];
			top = 0;
			all_dirty = true;
			if (kind == BT01_RF_GO_STAY) {
				rm_node();
			}
		}
		if (kind == BT01_RF_GO_OPEN) {
			if (rm_n < RM_DEPTH) {
				rm_n++;
			}
			rm_scr[rm_n - 1u] = scr;
			rm_arg[rm_n - 1u] = arg;
			rm_sel[rm_n - 1u] = 0;
			rm_lines = 0;
			sel = top = 0;
			pg_ka = ms_now;		// its rows come now (rm_node)
			all_dirty = true;
		} else if (kind == BT01_RF_GO_BACK) {
			back();
		} else if (kind == BT01_RF_GO_HOME) {
			menu_close();
			return true;
		} else if (kind == BT01_RF_GO_RADIO) {
			if (strcmp(name, "gps") == 0) {
				go(M_GPS);	// the mic's own position page
				return true;
			}
			menu_close();
			ui_note("Open on the radio");
			return true;
		}
	}
	if (rm_wait && ms_now - rm_wait_ms > RM_WAIT_MS) {
		rm_wait = false;
		ui_note("No answer from the radio");
		dirty = true;
	}
	if (link_menu_head(&scr, &arg, &flags) && (flags & BT01_RF_PF_SETS) != 0u) {
		// The radio's Settings: the mic's copy (it opens at once), then the mic's own group
		if (rm_n > 1u) {
			rs_scr = rm_scr[rm_n - 1u];	// as opened: the store's copy comes without the radio's head
			rm_n--;
			sel = rm_sel[rm_n - 1u];	// EXIT comes back to its row
		}
		go(M_RSET);
		return true;
	}
	static uint32_t wrapped;
	bool whole;
	(void)link_page_body(&whole);
	if (whole && rm_lines == 0u && wrapped != link_page_gen()) {
		wrapped = link_page_gen();
		uint8_t was = rm_lines;
		rm_wrap();
		if (rm_lines != was && sel >= was) {
			sel = (uint16_t)(sel + rm_lines - was);	// the text came above the rows: the focus stays on its row
		}
		all_dirty = true;
	}
	return false;
}

// The radio's answers for a Settings row that opens a screen (ax_step)
static void ax_tick(void)
{
	uint8_t kind, scr;
	uint16_t arg;
	const char *name;
	bool wrong;
	if (page != M_RGRP) {
		ax_step = AX_NONE;
		return;
	}
	if (ms_now - ax_ms > RM_WAIT_MS) {
		ax_step = AX_NONE;
		ui_note("No answer from the radio");
		dirty = true;
		return;
	}
	if ((ax_step == AX_SETS && link_menu_live(rs_scr, 0)) || (ax_step == AX_ROWS && link_menu_live(rs_gscr, rs_g))) {
		link_menu_pick(ax_step == AX_SETS ? rs_g : ax_i);
		ax_step++;
		ax_ms = ms_now;
	}
	if ((ax_step != AX_GROUP && ax_step != AX_ROW) || !link_menu_go(&kind, &scr, &arg, &name, &wrong)) {
		return;
	}
	dirty = true;
	if (ax_step == AX_GROUP && kind == BT01_RF_GO_OPEN && arg == rs_g) {
		rs_gscr = scr;
		ax_step = AX_ROWS;
		ax_ms = ms_now;
		return;
	}
	bool row = ax_step == AX_ROW;
	ax_step = AX_NONE;
	if (row && kind == BT01_RF_GO_OPEN && rm_n < RM_DEPTH) {
		rm_base = rm_n;
		rm_scr[rm_n] = scr;
		rm_arg[rm_n] = arg;
		rm_sel[rm_n] = 0;
		rm_n++;
		rm_lines = 0;
		rm_wait = false;
		pg_ka = ms_now;		// its rows come now (rm_node)
		go(M_RM);
	} else if (row && kind == BT01_RF_GO_RADIO && strcmp(name, "gps") == 0) {
		go(M_GPS);
	} else if (kind == BT01_RF_GO_RADIO) {
		menu_close();
		ui_note("Open on the radio");
	} else if (kind == BT01_RF_GO_HOME) {
		menu_close();
	}
	// STAY: done there and then (the radio's own message says so)
}

bool menu_draw(bool all)
{
	if (!open) {
		return false;
	}
	static uint32_t changes;
	if (changes != link_page_changes()) {
		changes = link_page_changes();
		key_ms = ms_now;	// a radio page changing (a search's result): watched, so it stays IDLE_MS more
	}
	if (ms_now - key_ms > IDLE_MS && editing == V_NONE) {
		menu_close();
		return false;
	}
	static uint32_t seen;
	if (page == M_GPS && (int32_t)(ms_now - gps_ms) >= 0) {
		link_gps_ask();
		gps_ms = ms_now + 2000u;
	}
	static uint32_t drawn_gps;
	static uint8_t drawn_st;
	if ((page == M_ZONES || page == M_TOP || page == M_TOOLS) && seen != L.gen) {
		dirty = true;	// the radio's state changed under the page
	}
	if ((page == M_RSET || page == M_RGRP) && link_set_gen() != rs_drawn) {
		rs_drawn = link_set_gen();
		if (page == M_RSET) {
			rs_groups();	// as they come
		}
		dirty = true;
	}
	if (page == M_RGRP && rs_wait_i != 0xFFu && ms_now - rs_wait_ms > RS_WAIT_MS) {
		uint32_t at = 0;
		const bt01_rf_set_t *r = link_set_row(rs_g, rs_wait_i, &at);
		if (r != NULL && (int32_t)(at - rs_wait_ms) < 0) {
			ui_note("No answer from the radio");
		}
		rs_wait_i = 0xFFu;
		dirty = true;
	}
	if (page == M_RECENT || page == M_MSGS || page == M_MSG || page == M_NET || page == M_RM) {
		if (link_page_gen() != pg_drawn) {
			pg_drawn = link_page_gen();
			// a text page is drawn whole: only when what it says changed (no flicker as lines come again)
			uint32_t h = page == M_MSG || page == M_NET ? text_sum(7u, page_text()) : pg_drawn;
			static uint32_t was;
			if (h != was) {
				was = h;
				dirty = true;
			}
		}
		if (page != M_MSG && ms_now - pg_ka >= PG_KEEP_MS && !(page == M_RM && rm_wait)) {
			// fresh rows from the radio, the ones in view (a call or a message came)
			pg_ka = ms_now;
			link_page_more(page == M_NET ? 0u : page == M_RM ? (top > rm_lines ? (uint16_t)(top - rm_lines) : 0u) :
				       top);
		}
		int n = link_page_count();
		uint16_t want = page == M_NET ? 0xFFFFu : sel;	// the Net: every line; a list: the row focused
		uint16_t first = 0;
		if (page == M_RM) {
			want = sel >= rm_lines ? (uint16_t)(sel - rm_lines + ROWS) : (uint16_t)ROWS;	// the rows in view
			first = top > rm_lines ? (uint16_t)(top - rm_lines) : 0u;
		}
		if (page != M_MSG && n > 0 && ms_now - pg_more_ms > 150u && !(page == M_RM && rm_wait)) {
			for (uint16_t i = first; i < (uint16_t)n && (page == M_RM || i < PG_MAX) && i <= want; i++) {
				const pg_row_t *pr = link_page_row(i);
				if (pr == NULL || (page == M_RM && !pr->fresh)) {
					pg_more_ms = ms_now;	// past what came: the rows from there
					link_page_more(i);
					break;
				}
			}
		}
	}
	if (ax_step != AX_NONE) {
		ax_tick();
		if (!open) {
			return false;
		}
	}
	if (page == M_RM && rm_tick()) {
		return open;	// left the page: a screen of the mic's own (drawn next), or closed (Home drawn whole)
	}
	if (page == M_GPS && (L.gps_ms != drawn_gps || (L.status[3] & 0x18u) != drawn_st)) {
		drawn_gps = L.gps_ms;
		drawn_st = L.status[3] & 0x18u;
		dirty = true;
	}
	seen = L.gen;
	if (all) {
		all_dirty = true;
	}
	if (!dirty && !all_dirty) {
		return true;
	}
	switch (page) {
	case M_TOP:
		list_draw("Menu");
		break;
	case M_RM: {
		const char *t = link_menu_title();
		list_draw(t[0] != '\0' ? t : rm_n <= 1u ? "Menu" : "...");
		break;
	}
	case M_ZONES:
		list_draw("Zones");
		break;
	case M_BAND:
		list_draw("Main band");
		break;
	case M_MIC:
		list_draw("Mic");
		break;
	case M_NETG:
		list_draw("Net");
		break;
	case M_TOOLS:
		list_draw("Tools");
		break;
	case M_SOUND:
		list_draw("Sound");
		break;
	case M_DISPLAY:
		list_draw("Display");
		break;
	case M_KEYS:
		list_draw("Keys");
		break;
	case M_RSET:
		list_draw("Settings");
		break;
	case M_RGRP: {
		const bt01_rf_set_t *h = link_set_head(rs_g);
		list_draw(h != NULL ? h->label : "Settings");
		break;
	}
	case M_GPS:
		gps_draw();
		break;
	case M_RECENT:
		list_draw("Recent");
		break;
	case M_MSGS:
		list_draw("Messages");
		break;
	case M_MSG:
		msg_draw();
		break;
	case M_NET:
		net_draw();
		break;
	case M_ABOUT:
		about_draw();
		break;
	case M_RESET: {
		const char *rl[4] = {"Reset every mic setting", "to its default?", "The radio and its", "pairing are kept."};
		lines("Reset mic", rl, 4);
		hint("MENU: yes", "EXIT: no");
		break;
	}
	case M_ZERO: {
		const char *zl[4] = {"Zeroize all keys?", "The radio asks again:", "OK there wipes them.", ""};
		if (!link_rf()) {
			zl[1] = "Needs a RadioFoundry radio";
			zl[2] = "";
		}
		lines("Zeroize keys", zl, 3);
		hint(link_rf() ? "MENU: yes" : "", "EXIT: no");
		break;
	}
	default:
		break;
	}
	dirty = all_dirty = false;
	return true;
}
