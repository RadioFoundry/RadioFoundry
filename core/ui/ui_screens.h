// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Screen drawing (docs/ux/wireframes): layout from the display size, no task or input code, so host tests and the
// host simulator can render any screen at any geometry
#ifndef UI_SCREENS_H
#define UI_SCREENS_H

#include <stdint.h>
#include <stdbool.h>
#include "radio/radio.h"
#include "font.h"
#include "gfx.h"
#include "config.h"
#include "fmt.h"
#if CONFIG_HOTSPOT
#include "hotspot/hotspot.h"
#endif

#define UI_ENTRY_MAX	8	// VFO entry digits: 3 MHz digits and 5 decimals (10 Hz)
#define UI_ENTRY_MHZ	3
#define UI_QUICK_TILES	9
#define UI_TALL_PX	200	// displays at least this high keep the whole status strip above a screen's title row
#define UI_BANNER_TEXT	64	// two lines at the widest display class

// Banners (information-architecture.md 3, "Banners and interruptions"): over any screen, no focus change
typedef enum {
	UI_BANNER_NONE,
	UI_BANNER_MESSAGE,	// text message received: CONTEXT opens it
	UI_BANNER_CALL_ALERT,	// call alert received: CONTEXT opens the caller's actions
	UI_BANNER_PRIVATE,	// private call to us: CONTEXT opens the caller's actions
	UI_BANNER_RESULT,	// result of something we sent (radio check answered, message delivered, ...)
	UI_BANNER_INFO,		// anything else ("Hotspot started by host. Back to stop.")
	UI_BANNER_ZONE_OFFER,	// another radio offers a zone or channel: CONTEXT opens the offer
	UI_BANNER_APRS_MESSAGE,	// APRS message addressed to us: CONTEXT opens the APRS messages screen
} ui_banner_kind_t;

typedef struct {
	uint8_t kind;		// ui_banner_kind_t
	bool warn;		// a failure: amber
	bool hold;		// stays until opened, hidden with BACK or what it is about is gone (until_ms unused)
	uint8_t name_at;	// where the station's name starts in title (0: none): a title too long breaks there
	uint32_t until_ms;
	uint32_t id;		// the station it is about (0 = none)
	uint16_t msg;		// UI_BANNER_MESSAGE: the message's inbox ID (sms_inbox_find)
	char title[UI_BANNER_TEXT];
	char text[UI_BANNER_TEXT];
} ui_banner_t;

#if CONFIG_DUAL_WATCH
// Dual watch (docs/ux/dual-watch.md): the two channels Home shows, A and B, each a channel of any zone or the VFO. Read
// from the codeplug when they are picked, so the panes stay still while the radio alternates between them
#define UI_DUAL_NONE	0xFFu
typedef struct {
	bool vfo;		// the VFO, not a channel
	uint16_t number;	// codeplug channel number (0: the VFO)
	uint8_t mode;		// radio_mode_t
	bool am;		// an FM channel (or the VFO) received in AM: the air band (radio_am_channel)
	uint32_t rx_hz;
	char name[CODEPLUG_NAME_LEN + 1];
	char zone[CODEPLUG_NAME_LEN + 1];	// the zone's name, "VFO" for the VFO
	char target[32];	// what PTT talks to here on DMR: "TG 3100 USA" ("" on FM: Home shows the frequency)
	char detail[24];	// the rest, short: "TS1 CC1" (DMR), "T100.0 25k" (FM)
	bool rx;		// a call or signal coming in on it now (on two receivers, both can)
	bool heard;		// its audio is playing (with two calls at once, one of them)
	bool busy;		// one receiver: a look in the wait after a call on the other pane found a signal here (not
				// played; the watch comes here when the wait ends)
	int16_t rssi_dbm;
	char caller[48];	// the call coming in: "Joe Smith TG 91" (with a shorter alternate, font.h)
#if CONFIG_YSF
	bool range;		// a YSF caller's distance and direction are known (its short form is in caller)
	uint16_t bearing;
	uint32_t dist_m;
#endif
} ui_dual_pane_t;

typedef struct {
	bool on;
	bool both;		// the radio hears both at once (two receivers); else it alternates and can miss a call
	uint8_t sel;		// the selected pane, 0 A or 1 B: PTT transmits on it, keys and quick settings act on it
	uint8_t rx;		// the pane whose call is heard now, UI_DUAL_NONE (pane[].rx: every pane receiving)
	uint8_t last;		// the pane the last call came in on, UI_DUAL_NONE
	uint32_t last_ms;	// when that call ended
	bool ended[2];		// a call has ended on pane i since the watch started (or its channel last changed)
	uint32_t ended_ms[2];	// ... when the last one there ended: each pane says how long ago
	char caller[48];	// the current or last caller: "Joe Smith TG 91", "FM signal"
	uint8_t calls;		// calls in hist[]
	struct {
		uint8_t pane;
		uint32_t ms;	// when it ended
		char caller[48];
	} hist[4];		// the last calls, newest first: Home lists them where there is room
	ui_dual_pane_t pane[2];
	bool talk_back;		// the setting: after a call on the other channel, PTT talks there a while
	uint8_t back_to;	// talk back running: the pane selected before it, UI_DUAL_NONE when none runs
	uint32_t back_ms;	// ... when it goes back (moved on by a call or a transmission there)
} ui_dual_t;
#endif

// What the screens show besides the radio view; owned by the UI (ui_app.c)
typedef struct {
	uint32_t now_ms;
	uint8_t battery_pct;
	bool no_battery;		// the radio has no battery: no icon, percentage or battery pages (board_has_battery)
	bool charging;			// the battery is charging (hal_power_t.charging)
	bool dmr_off;			// the DMR channel's modem has been off a while (ui_app.c), not just a moment
	bool entry;			// VFO frequency entry in progress
	uint8_t entry_len;
	char entry_digits[UI_ENTRY_MAX + 1];
	const char *toast;		// one-line message over the hint row, NULL = none
	uint8_t quick_focus;		// 0..8 = tiles 1..9
	bool quick_edit;		// the focused tile's value editor is open
	uint8_t brightness;		// backlight percent chosen in quick settings
	uint8_t tone_target;		// Tone editor: RADIO_TONE_BOTH, RADIO_TONE_TX or RADIO_TONE_RX
	subtone_t tone_edit;		// Tone editor: the value picked (shown at once, before the radio's view catches up)
	uint8_t cc_edit;		// Color code editor: the value picked
#if CONFIG_YSF
	uint8_t dgid_edit;		// DG-ID editor (YSF): the value picked
	char ysf_last[11];		// the last YSF call heard (Home's activity when idle): callsign, when
	uint32_t ysf_last_ms;		// 0: none yet
	uint8_t ysf_last_sub;		// what it was (RADIO_YSF_SUB_*)
	bool ysf_last_range;		// ... its distance and bearing are known
	uint16_t ysf_last_bearing;
	uint32_t ysf_last_m;
#endif
	uint8_t diag_first;	// first board line on the diagnostics page
	bool locked;		// keys locked (long QUICK)
	bool scanning;
	uint8_t usb_net;	// UI_USB_NET_*: the status strip's USB network word and link arrows
	uint8_t gps;		// UI_GPS_*: the status strip's GPS icon
	bool hints;		// the hint row is shown (Settings > Display)
	bool large_text;	// Home shows only the channel and the talk target (Settings > Display)
	bool privacy;		// the next DMR transmission is encrypted
	bool hear_all;		// hear all latched (quick tile 5 on DMR); follows the radio view where the radio has it
	// Here, in the byte before auto_lock_s that was padding: the radio with the least RAM has none to spare in its
	// maximal build
	bool label_first;	// Home's talk line: the talkgroup's name before its number (Settings > Display, a side key)
	uint16_t auto_lock_s;	// lock the keys after this long without a key press, 0 = never (Settings > Keys)
	bool alias_show;	// show received talker aliases (Settings > Talk & listen)
	bool ptt_locked;	// PTT works while the keys are locked (Settings > Privacy)
	bool hear_all_default;	// hear all on whenever a DMR channel is selected (Settings > Talk & listen)
	bool message_tone;	// a tone when a message arrives (Settings > Sound)
	bool vibrate;		// vibrate for messages, calls to us, emergencies (Settings > Sound, CONFIG_VIBRATE)
	uint8_t updown;		// what Up / Down change on Home: 0 channel, 1 zone, 2 talk target (Settings > Keys)
	uint8_t low_batt_pct;	// warn at this battery percent, 0 = never (Settings > Power saving)
	uint8_t volume;		// speaker volume step 0..RADIO_VOLUME_MAX of a radio without a knob (the volume screen, Settings > Sound)
	int8_t volbar;		// the knob was turned: its step in the bar over the screen (ui_draw_volume_bar), -1 = none
	int8_t volbar_b;	// with a second knob (side B's): its step, both bars stacked (ui_draw_volume_bar); -1 = one bar
	uint8_t volbar_side;	// ... the side whose knob moved, marked: 0 A, 1 B
	bool knob_lock;		// the volume knob does nothing while the keys are locked (Knob when locked Off)
	uint16_t auto_off_min;	// switch off after this long without use, 0 = never (Settings > Power saving)
	uint16_t unread;	// unread messages
	const char *home_hint;	// the hint for Home's idle state, built from the board's keys ("OK Menu *Quick #Joe")
	ui_banner_t banner;
#if CONFIG_DUAL_WATCH
	ui_dual_t dual;
#endif
} ui_state_t;

const char *ui_split_word(uint8_t split);	// RPT, DIR or RVS (RADIO_SPLIT_*), the strip's word and the key's toast

// Quick settings tiles. The position of each depends on the mode (information-architecture.md 5): ui_quick_kind()
enum {
	QT_POWER, QT_SQUELCH, QT_TONE, QT_MODE, QT_MONITOR, QT_VOX, QT_SCAN, QT_BANDWIDTH, QT_BRIGHTNESS,
	QT_TIMESLOT, QT_CC, QT_HEAR_ALL, QT_PRIVACY, QT_TALK_TO,
	QT_TO_VFO,		// on a channel, in place of QT_MODE: copy the channel to the VFO
	QT_SPLIT,		// in the VFO, in place of QT_MONITOR (FM) / QT_PRIVACY (DMR): the TX frequency or offset
	QT_YSF_ROOMS,		// YSF, in place of FM's Tone: the Rooms page
	QT_DGID,		// YSF, in place of FM's Width: the transmit DG-ID
	QT_RX_DGID,		// YSF, in place of the squelch (it doesn't gate YSF): the receive DG-ID
	QT_YSF_VOICE,		// YSF, in place of VOX: whether PTT sends DN or VW
	QT_YSF_GPS,		// YSF, in place of the monitor: our position in DN calls
};
// The tile kind at position 0..8 (keys 1..9) for this channel or the VFO
uint8_t ui_quick_kind(int pos, const radio_view_t *v);
// A trunked channel: its system sets the slot and color code, so their tiles are off
bool ui_quick_trunked(const radio_view_t *v);
// True when a contact name only repeats its ID ("TG 123" for talkgroup 123): Home then shows the ID once
bool ui_name_is_id(const char *name, uint32_t id, bool private_call);

// Fonts and the status strip's and hint row's places for the current display, from gfx_width() / gfx_height(). Home's
// rows are the theme's (core/ui/theme)
typedef struct {
	const font_t *tiny, *small, *medium, *large;
	int strip_h;
	int hint_y;
	int row_h;		// list row height
} ui_layout_t;

extern ui_layout_t ui_layout;

// ui_state_t.usb_net: USB is a serial port, a network adapter waiting for the computer ("IP"), or a network adapter
// the computer has brought up, so IP over DMR can flow ("IP" and the up and down arrows, usb-network.md 1)
enum { UI_USB_NET_OFF, UI_USB_NET_WAIT, UI_USB_NET_UP };

// ui_state_t.gps: the status strip's GPS icon, a satellite dish. None on a radio without a GPS (board_has_gps: a module
// detected after start-up gets it then); hollow while Settings > Location > GPS is off; solid while it is on without a
// fix, silent included; with a fix, solid with its feed arm and two waves
enum { UI_GPS_NONE, UI_GPS_OFF, UI_GPS_SEARCH, UI_GPS_FIX };

// Colors carry meaning only (P5); every color cue also has a word. On 1 bpp panels everything is ink on paper and
// pills are inverse video
typedef struct {
	color_t bg, fg, dim, line, tx, rx, warn, idle, pill_fg, pill_dark_fg, focus, hint_bg, priv;
	color_t idle_fg;		// the idle pill's word (pill_fg is the word on the TX color)
	color_t focus_fg;		// text on the focus highlight
	color_t chnum;			// Home's channel number
	color_t strip_bg;		// the filled status strip's background (its text is pill_dark_fg)
	color_t strip_warn;		// warnings on it
} ui_colors_t;
extern ui_colors_t ui_col;
// Color theme on color displays (Settings > Display), the values of settings_t.theme. Night is shades of pure red
// on black, for eyes adapted to the dark: it has no highlight color of its own choosing
enum { UI_THEME_DARK, UI_THEME_LIGHT, UI_THEME_HIGH_CONTRAST, UI_THEME_NIGHT, UI_THEME_COUNT };
// After ui_layout_init; a value out of range is the dark theme
void ui_theme_set(uint8_t theme);
uint8_t ui_theme_get(void);
// Color displays (Settings > Display): the highlight color (UI_ACCENT_*, ui_svc.h) for list and tile focus and Home's
// channel number, and whether the status strip is filled with it. Both re-apply the theme's colors
void ui_accent_set(uint8_t accent);
void ui_strip_set(bool filled);

// Pick fonts and place the regions; call after gfx_init
void ui_layout_init(void);

// Shared pieces for every screen. ui_draw_top draws the status strip (or the title row that carries the state pill)
// and counts how often it ran, so tests can check every screen draws it (P2)
extern uint32_t ui_strip_draws;
// Hint rows drawn (keys or a toast): a frame that drew one left the row free of the screen's own content
extern uint32_t ui_hint_draws;
int ui_draw_top(const radio_view_t *v, const ui_state_t *s, const char *prefix, const char *name);
void ui_draw_title(const font_t *f, int x, int y, int max_w, const char *prefix, const char *name, color_t c);
void ui_draw_hint(const char *text, bool toast);
// The bottom row: the toast if there is one, else the hint (unless hints are off)
void ui_draw_bottom(const ui_state_t *s, const char *hint);
// The banner, if one is up, over the lower part of the screen
void ui_draw_banner(const ui_state_t *s);

// One row of a list screen
#define UI_ITEM_DIM	0x01u	// not available here (shown, explained on SELECT)
#define UI_ITEM_TEMP	0x02u	// a temporary change: dot
#define UI_ITEM_WARN	0x04u
#define UI_ITEM_EDIT	0x08u	// the row's inline editor is open
#define UI_ITEM_INFO	0x10u	// a text line, not something to pick (never focused)
#define UI_ITEM_PREVIEW	0x20u	// the label is the start of a longer text (a message): shortened at its end, not the middle

typedef struct {
	char label[36];
	char value[44];		// may hold text alternates (font.h); an empty last alternate leaves the value out
	char num;		// key shown before the label ('1'..'9', '0'), 0 = none
	uint8_t flags;
} ui_item_t;

typedef void (*ui_item_fn)(uint16_t i, ui_item_t *it);

typedef struct {
	const char *prefix, *name;	// title
	const char *header;		// a line under the title (the Find query), NULL = none
	const char *body;		// word-wrapped text above the rows (a message, an info page), NULL = none
	uint16_t count;
	uint16_t focus;
	uint16_t *top;			// first row shown; updated so the focus is visible
	ui_item_fn item;
	const char *empty;		// shown when count is 0
	const char *hint;
} ui_list_t;

void ui_draw_list(const radio_view_t *v, const ui_state_t *s, const ui_list_t *l);
// A page of text (About, a message) in the smallest font, word-wrapped, never shortened: lines from *first on (clamped
// so the last page is full). labels: a line's "Label:" is dim (not in a message, whose sender wrote the colons). The
// status strip only while the radio isn't idle. Returns the largest *first (0: all fits)
int ui_draw_text_page(const radio_view_t *v, const ui_state_t *s, const char *title, const char *text,
	uint16_t *first, bool labels);
// Rows that fit below the title (and header) on this display, for paging
int ui_list_rows(const ui_list_t *l);
// The list's body fits above its rows as ui_draw_list draws it, without being shortened
bool ui_list_body_fits(const ui_state_t *s, const ui_list_t *l);

// The boot screen: the mark, the name, the owner's two boot text lines (empty: left out), board and version
void ui_draw_splash(const char *board_name, const char *version, const char *line1, const char *line2);
void ui_draw_home(const radio_view_t *v, const ui_state_t *s);
#if CONFIG_DUAL_WATCH
// Home while dual watch runs: both channels, each with its frequency, which one PTT uses (PTT) and which one a call is
// coming in on (RX) or came in on last (Heard)
void ui_draw_home_dual(const radio_view_t *v, const ui_state_t *s);
#endif
void ui_draw_quick(const radio_view_t *v, const ui_state_t *s);
#if CONFIG_HOTSPOT
// Hotspot mode (hostlink in MMDVM mode): frequencies, color code, TX / RX, last call, how to leave
void ui_draw_hotspot(const radio_view_t *v, const hotspot_view_t *h, const ui_state_t *s);
#endif
#if CONFIG_DMR_TRUNK
// Incoming private call: the caller and how to answer.
void ui_draw_incoming_call(const radio_view_t *v, const ui_state_t *s, const char *name);
#endif
// Received emergency: full screen, the caller, how to acknowledge
void ui_draw_emergency(const radio_view_t *v, const ui_state_t *s, uint32_t id, const char *name);
// Volume (the VOL key, a radio without a knob): the step 0 (mute) .. RADIO_VOLUME_MAX as a bar and a number
void ui_draw_volume(const radio_view_t *v, const ui_state_t *s);
// The knob's volume (s->volbar) over whatever screen is drawn: the label, the same bar as the volume screen and the
// step, in the hint row's place, or the status strip's (top) on a screen that uses the bottom row for itself. With a
// second knob's step (s->volbar_b, a radio with a knob per side, whichever knob turns) both, "Vol A"
// over "Vol B", the side whose knob moved marked: two rows in the smallest font at the bottom of the screen (the hint
// row and the space above it), or from the top
void ui_draw_volume_bar(const ui_state_t *s, bool top);
// Where the two bars start at the bottom: Home's dual watch lays out its last line above it while they show
int ui_volume_bars_y(void);
// Diagnostics: raw key bits, encoder total, radio readings and the board's own lines
void ui_draw_diag(const radio_view_t *v, uint32_t keys, int32_t enc_total, uint8_t first_line);
// The first board line of the page after the one starting at first_line (wraps to 0)
uint8_t ui_diag_next_page(uint8_t first_line);

// Quick settings tile at position 0..8: false if it can't be used here. label and value get short texts
bool ui_quick_tile(int tile, const radio_view_t *v, const ui_state_t *s, char *label, size_t label_len,
	char *value, size_t value_len);

// Frequency typed as digits (VFO entry, the channel editor): positional from 100 MHz down to 10 Hz, at most
// UI_ENTRY_MAX of them in digits[UI_ENTRY_MAX + 1]. A digit is appended when some band can still start so; false
// when the digits are full, or with a toast naming the bands when no band can
bool ui_freq_entry_digit(char *digits, uint8_t *len, char d);
// The typed frequency, or 0 with a toast saying why (fewer than the MHz digits, not in a band)
uint32_t ui_freq_entry_hz(const char *digits, uint8_t len);
// The same without a toast: 0 for too few or too many digits, or outside the receive bands (Find's Tune VFO row)
uint32_t ui_freq_parse(const char *digits, uint8_t len);
// Text for the board's bands ("136-174 400-480"), for hints; only the ones that may transmit when tx
void ui_bands_text(char *out, size_t len, bool tx);
// Why the radio can't send (why: tx_deny_t), as the user reads it; buf is returned
const char *ui_deny_text(const radio_view_t *v, uint8_t why, char *buf, size_t len);
// The board's power level name
const char *ui_power_name(uint8_t level, uint32_t tx_hz);
// A call from a dialing gateway on the trunked system in use (CONFIG_DMR_TRUNK_GW): the caller's number it gave
// (dmr-trunking.md 7.6), else "Phone line"; false (nothing written) for any other source
bool ui_sb_phone(sbuf_t *b, uint32_t id, bool private_call, const char *digits);
bool ui_sb_gw_caller(sbuf_t *b, uint32_t src, bool ring);	// ring: the ringing call's number too
#if CONFIG_DMR
// A caller's name as long as the radio keeps it: the DMR ID database's whole text (ui_svc_caller_text) where the view's
// short_name was cut from it, else short_name. out holds the text returned (RADIO_CALLER_TEXT_MAX + 1)
const char *ui_caller_text(uint32_t id, const char *short_name, char *out, size_t len);
#endif
#if CONFIG_DMR
// The DMR call's texts, shared by the call screens (core/ui/theme) and Home's last heard
void ui_sb_caller(sbuf_t *b, const radio_dmr_call_t *c);	// the contact name, else the ID
void ui_sb_call_dst(sbuf_t *b, const radio_dmr_call_t *c);	// "TG 123 Main Ops", "Private to you"
void ui_sb_dmr_target(sbuf_t *b, uint32_t id, bool private_call, const char *name);
#if CONFIG_P25
void ui_sb_p25_tg(sbuf_t *b, const radio_view_t *v);		// "Troop G", else "TG 2315"
void ui_sb_p25_tg_num(sbuf_t *b, const radio_view_t *v);	// "TG 2315"
bool ui_p25_tg_unsure(const radio_view_t *v);			// the name needs its number on the screen too
#endif
size_t ui_callsign_len(const char *t);	// the callsign a caller's text starts with, else 0
#endif
// A signal meter of dbm, segments for -120 .. -60 dBm
void ui_draw_meter(int x, int y, int w, int h, int16_t dbm);
// One line of t wrapped at spaces into line; returns where the next starts
const char *ui_wrap_line(const font_t *f, const char *t, int max_w, char *line, size_t cap);
// A font by its cell (tools/theme.py): 5x8, 6x12, 8x16, 12x24, the largest, 9x18; anti-aliased on a color panel
const font_t *ui_cell_font(uint8_t cell);
// s cut at its end to max_w (a word cut on Latin text, whole characters on wide ones)
void ui_fit_end(const font_t *f, const char *s, int max_w, char *out, size_t len);

#if CONFIG_YSF
// A YSF caller with what the call is: "DN: N1ABC", "VW: N1ABC", "DATA: N0RPT" (RADIO_YSF_SUB_*; a voice we don't play
// has the callsign alone)
void sb_ysf_caller(sbuf_t *b, uint8_t sub, const char *call);
#endif

#endif
