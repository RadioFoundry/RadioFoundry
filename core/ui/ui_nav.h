// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Inside the UI: the navigation stack, the screen table and the helpers the screens share (ui_app.c, ui_menus.c,
// ui_find.c). Not for other packages.
#ifndef UI_NAV_H
#define UI_NAV_H

#include <stdint.h>
#include <stdbool.h>
#include "hal_input.h"
#include "radio/radio.h"
#include "ui_screens.h"
#include "ui_svc.h"
#include "i18n.h"
#include "config.h"	// the switches that shape the types below
#include "fmt.h"

typedef enum {
	SCR_HOME, SCR_QUICK, SCR_HUB, SCR_FIND, SCR_ACTIONS, SCR_CONTACTS, SCR_MESSAGES, SCR_MESSAGE, SCR_COMPOSE,
	SCR_RECENT, SCR_ZONES, SCR_ZONE, SCR_TOOLS, SCR_SETTINGS, SCR_GROUP, SCR_PICKER, SCR_INFO, SCR_CONFIRM,
	SCR_DIAG, SCR_EMERGENCY, SCR_INCOMING_CALL, SCR_SCAN, SCR_ROAM, SCR_APRS, SCR_APRS_HEARD, SCR_FIXED_POS, SCR_ABOUT,
	SCR_VOLUME,			// the volume editor (VOL key, radios without a knob)
	SCR_CHANNELS, SCR_CHANNEL,	// every codeplug channel by number; one channel's settings (arg = its number)
	SCR_CRASH,			// the crash log's record (arg 1: the prompt after the restart; CONFIG_CRASH_SCREEN)
	SCR_CRASH_TO,			// the crash report's target, picked from the contacts (CONFIG_CRASH_REPORT)
	SCR_TEXT, SCR_CHPICK, SCR_DISCARD,	// the channel editor's name entry, contact / list picker, unsaved changes
	SCR_DUAL, SCR_DUAL_PICK, SCR_DUAL_ZONE,	// dual watch: its actions, a channel for A or B (arg: the pane), a zone
	// Zone sharing (CONFIG_ZONE_SHARE): send the zone or channel (SCR_SHARE only without the zone editor, whose menus
	// send them), to whom; an offer, its channels, the zone a channel joins
	SCR_SHARE, SCR_SHARE_TO, SCR_OFFER, SCR_OFFER_PREVIEW, SCR_OFFER_ZONE,
	SCR_HWOPT,			// the board's hardware options (Settings > Advanced > Hardware; hal_hwopt.h)
	SCR_ZCHANNEL, SCR_ZPICK, SCR_ZONEEDIT, SCR_ZONEDEL,	// the zone editor (ui.md 2.2): Channel actions, Add
								// channel, Zone options, Delete zone
	SCR_CHZONES,			// the channel editor's Zones: in which zones the channel is (arg = its number)
	SCR_DMR_ID,			// the radio's own DMR ID (Settings > My radio)
	SCR_REF_TRIM,			// the reference trim (Settings > Advanced > Freq trim)
	SCR_GPS,			// Tools > Position's pages (CONFIG_GPS_SKY): status, sky, signal, grid
	SCR_CONTACT_EDIT,		// the contact editor (CONFIG_CONTACT_EDIT): a new contact, from ui_target
	SCR_LANGUAGE,			// Settings > Display > Language: every language, those not built dimmed
	SCR_CP_FOREIGN,			// another firmware's codeplug: what the first edit does with it (ui_svc_codeplug_answer)
	SCR_APRS_TO,			// destination callsign editor for APRS transmission
	SCR_APRS_STATION,		// a heard station's actions
	SCR_MESSAGE_TEXT,		// message body editor
	SCR_MESSAGE_READ,		// a message's whole text, scrolled (the message screen's Full message row)
	SCR_DATA_SERVICES,		// Settings > Connections > Data services: ARS server, IP gateway (CONFIG_DMR_ARS / _IP_GATEWAY)
	SCR_SATELLITE_PASSES,		// Tools > Satellite: predict and select the next installed-TLE passes
	SCR_SATELLITE,			// selected satellite: live pass details and tracking controls
	SCR_SATELLITE_TEXT,		// one 69-character TLE line
	SCR_SIG_CHAIN,			// Settings > Signaling tones: one event's five steps (arg = sig_event_t)
	SCR_ROOMS, SCR_ROOM_LIST,	// Rooms (CONFIG_YSF, ui_rooms.c): the node and room; a page of rooms
	// Settings > Connections > Bluetooth (UI_BT, ui_bt.c): the page, a search's devices, the paired devices, one,
	// and the question for a device that linked unasked
	SCR_BT, SCR_BT_FOUND, SCR_BT_PAIRED, SCR_BT_DEVICE, SCR_BT_ASK, SCR_BT_FORGET_ALL,
#if CONFIG_BACKLIGHT_TEST
	SCR_BL_TEST,			// Settings > Advanced > Backlight tests
#endif
	SCR_M17_CALL,			// the radio-wide M17 callsign (Settings > My radio; CONFIG_M17)
	SCR_M17_CHAN_DST,		// an M17 channel's Talk to (the channel editor; CONFIG_M17)
	SCR_M17_TALK_TO,		// temporary M17 destination (Quick settings; CONFIG_M17)
	SCR_M17_TALK_TO_OTHER,		// custom temporary M17 destination (CONFIG_M17)
	SCR_M17_CAN,			// Quick settings: the M17 VFO's CAN (CONFIG_M17)
	SCR_M17_CAN_SQUELCH,		// Quick settings: the M17 VFO's CAN filter (CONFIG_M17)
	SCR_M17_MESSAGE_TO,		// M17 message destination (Messages; CONFIG_M17_PACKET)
	SCR_OVERHEAT,			// halted for heat: "Overheating, powering off" until the power goes (CONFIG_THERMAL)
#if CONFIG_BENCH_DIAG && CONFIG_P25 && CONFIG_UI_SETTINGS
	SCR_P25_TEST,
#endif
	SCR_COUNT
} ui_scr_t;

// Screen flags
#define SF_LIST		0x01u	// drawn and driven as a list (ui_draw_list)
#define SF_NUMBERED	0x02u	// digits pick the row with that number
#define SF_FILTER	0x04u	// digits type a T9 filter that narrows the rows
#define SF_FIELD	0x08u	// "field use": at most 3 levels from Home (P4)
#define SF_FIND		0x10u	// digits type the query (Find)
#define SF_NO_STRIP	0x20u	// no status strip while the radio is idle (About: the owner's call); RX / TX bring it back
#define SF_HINT_FN	0x40u	// the hint is built when drawn (hint_fn), not a marked text (hint)

typedef struct {
	uint8_t scr;
	uint16_t focus, top;
	uint16_t arg;		// zone index, settings group, message index, info page
#if CONFIG_M17_PACKET
	uint32_t m17_msg_id;	// nonzero: stable M17 message reference; zero: DMR/APRS
#endif
} ui_frame_t;

// A station or talkgroup that actions apply to
typedef struct {
	uint32_t id;
	bool group;		// a talkgroup (else a person)
	uint32_t heard_tg;	// a person heard on this talkgroup (0 = privately / unknown)
	bool saved;		// in the contacts
	char name[CODEPLUG_NAME_LEN + 1];
} ui_target_t;

// The Bluetooth pages: only where Settings is built
#define UI_BT		(CONFIG_BT && CONFIG_UI_SETTINGS)
#if UI_BT
// Type a name starting from start (at most max bytes, and the name entry's limit of CODEPLUG_NAME_LEN); done once
// the text is kept, and reads it with ui_menus_text_kept (ui_menus.c)
void ui_menus_text_from(const char *start, uint8_t max, void (*done)(void));
const char *ui_menus_text_kept(void);
// After bt_tick: the pairing question up or down (ui_bt.c); true when it changed the screen
bool ui_bt_tick(void);
#endif

#if CONFIG_SATELLITE_TLE
void ui_menus_satellite_text(char *target, uint8_t line, void (*done)(void));
void ui_satellite_passes_tick(void);
#endif

// A filtered list's raw row and its label (NULL: empty); false stops the pass
typedef bool (*ui_raw_fn)(uint16_t raw, const char *label, void *ctx);

// A filtered list's rows (SF_FILTER) before filtering, and the text each is matched by. Apart from the screen's
// definition, which only a few screens need it in. raw_count and raw_label are required
typedef struct {
	uint16_t (*raw_count)(void);
	bool (*raw_label)(uint16_t raw, char *buf, uint8_t len);
	// Optional: every raw row's label in one pass, in order (NULL for an empty row), until fn returns false. A long
	// list read a record at a time costs a flash read per row and key: 1024 contacts took 0.2 s a key. labels false:
	// nothing is typed, only which rows exist counts, and a row's label may be any text
	void (*raw_each)(ui_raw_fn fn, void *ctx, bool labels);
	// Optional: whether a raw row exists, without its label. Past the first UI_FILTER_MAX rows of an unfiltered list
	// the cursor steps row by row, so a list of 1024 channels read a name a row
	bool (*raw_used)(uint16_t raw);
} ui_filter_def_t;

typedef struct {
	const char *name;	// the debug link's / simulator's name for it
	uint8_t flags;
	tr_id_t prefix;		// title (TRN; TR_NONE: none)
	union {
		tr_id_t hint;			// TRN; TR_NONE: none
		const char *(*hint_fn)(void);	// SF_HINT_FN: the hint, built in the language in use
	};
	tr_id_t empty;		// shown when count is 0 (TRN; TR_NONE: none)
	uint16_t (*count)(void);
	void (*item)(uint16_t i, ui_item_t *it);
	void (*select)(uint16_t i, bool hold);		// SELECT; hold = long SELECT (save / make permanent)
	void (*context)(uint16_t i);			// CONTEXT (NULL: no actions here)
	bool (*target)(uint16_t i, ui_target_t *t);	// what PTT talks to with this row focused (one-shot)
	const char *(*title)(void);			// title name part (NULL: none)
	const char *(*body)(void);			// text above the rows (NULL: none)
	bool (*key)(const input_event_t *ev);		// screen keys before the list's own (true: used)
	void (*draw)(void);				// own drawing instead of the list
	void (*enter)(void);				// on push
#if CONFIG_BACKLIGHT_TEST || CONFIG_SATELLITE_TLE
	void (*leave)(void);				// on leaving the stack (BACK, Home, replaced)
#endif
	const ui_filter_def_t *filter;			// SF_FILTER: the rows before filtering (NULL: not a filtered list)
} ui_scr_def_t;

#if CONFIG_YSF
// Rooms (ui_rooms.c): open its page, or say it needs a YSF channel
void ui_rooms_open(void);
#endif
#if CONFIG_CHANNEL_EDIT || UI_BT
// Text entry for another screen's field: target holds max characters; done runs once the text is kept
void ui_menus_text(char *target, uint8_t max, void (*done)(void));
#endif
extern const ui_scr_def_t *const ui_scr[SCR_COUNT];
extern ui_state_t ui_st;
extern ui_target_t ui_target;		// the target of SCR_ACTIONS / SCR_COMPOSE
// The screens' one zone record for reading a zone and being done with it (a zone is too big for the UI task's stack,
// and a copy per function took about 1 KB): read into it, use it, and call nothing that reads another zone into it
// before the last use. A zone kept across calls (a list's, an editor's) has its own. The same for a channel record
extern zone_t ui_tmp_zone;
extern channel_t ui_tmp_ch;

const radio_view_t *ui_view(void);
ui_frame_t *ui_frame(void);
uint8_t ui_depth(void);
bool ui_stack_room(uint8_t n);
void ui_push(uint8_t scr, uint16_t arg);
#if CONFIG_M17_PACKET
extern ui_msg_t ui_message_scratch;
// Sets the reference before the screen enter hook and list callbacks. IDs must be nonzero.
void ui_push_m17_message(uint8_t scr, uint16_t arg, uint32_t id);
#endif
void ui_pop(void);
#if CONFIG_BACKLIGHT_TEST
// The backlight tests: hold the light at a percent (0-100) against the dim and off times, or -1 to let it go
void ui_backlight_hold(int16_t percent);
#endif
void ui_go_home(void);
void ui_toast(const char *text);
// Save temporary channel changes and tell the user why a save cannot start
bool ui_try_save_channel(void);
void ui_dirty(void);
bool ui_about_busy(void);	// About is still working out the image hash: redraw it at the fast rate (CONFIG_SUPPORT_INFO)
// The one buffer for the text a page builds as it draws (a list's body, About): starts *b over it, returns its start.
// Only a screen's body() or its own draw() calls it (never item(), title() or a hint): the text is rebuilt on every
// draw and never kept
char *ui_page_text(sbuf_t *b);
// The focused row changed: tell the radio what PTT would talk to now
void ui_focus_changed(void);
// Open the actions for a target (SCR_ACTIONS)
void ui_open_actions(const ui_target_t *t);
void ui_aprs_compose(const char *call);
#if CONFIG_CONTACT_EDIT
// The contact editor on a new contact for t: its ID, type and name (a talkgroup or ID as its name when it has none)
void ui_new_contact(const ui_target_t *t);
#endif
#if CONFIG_M17
// The M17 Talk to picker from Quick
void ui_m17_pick_quick(void);
#endif
#if CONFIG_M17_CONTACTS
// The M17 contact in a slot of the contact table, and its address
bool ui_m17_slot(uint16_t slot, contact_t *c, uint64_t *addr);
// OK on an M17 contact (Contacts, Find): the temporary Talk to of an M17 channel or VFO, else a toast
void ui_m17_contact_talk(uint64_t addr);
#if CONFIG_CONTACT_EDIT
void ui_new_m17_contact(uint64_t addr);	// the contact editor on a new M17 contact (Talk to's Save as contact)
#endif
#endif
// Talk to a target: temporary (SELECT) or permanent (long SELECT); goes Home and says what happened
void ui_talk(const ui_target_t *t, bool permanent);
// The board has a key for this action (as a short or a long press)
bool ui_has_action(uint8_t action);
// A setting the UI acts on itself changed (brightness, hints, large text, theme, lock, Home keys, ...)
void ui_apply_setting(uint8_t id, int32_t v);
// Scan on / off (quick 7, Tools 1, long SK2), with a toast that says what scans: the zone, or the band in the VFO
void ui_scan_toggle(void);
void ui_monitor_toggle(void);	// a side key set to Monitor toggle: what quick tile 5 does
void ui_split_key(void);	// a side key set to Talkaround/Rev: repeat, talkaround, reverse in turn
void ui_scan_skip(void);	// a side key set to Scan skip: skip the channel that stopped the scan
// Actions for the last caller (CONTEXT on Home), or a toast when there is none
void ui_open_caller_actions(void);
// A list row's number key ('1'..'9', '0')
void item_num_set(ui_item_t *it, uint16_t n);

#if CONFIG_DUAL_WATCH
// Dual watch (ui_dual.c, docs/ux/dual-watch.md)
void ui_dual_reset(void);			// at ui_app_init
bool ui_dual_start(const ui_dual_ref_t *b);	// A = the channel on view, B = b; false with a toast when it can't
void ui_dual_stop(void);			// off, staying on the selected channel
void ui_dual_select(uint8_t pane);		// PTT and the keys on pane 0 (A) or 1 (B)
void ui_dual_ab_key(void);			// the A/B key: the other channel (a toast when the watch is off)
bool ui_dual_zone_step(int dir);		// the zone keys: the selected channel's zone (false: the watch is off)
bool ui_dual_zone_home(void);			// the Home zone key: the selected channel to the first zone (same)
bool ui_dual_zone_pick(uint16_t zi);		// Zones list, Find: the selected channel to zone zi, then Home (same)
void ui_dual_key(void);				// the Dual watch key: on (the last B, or the picker) / off
bool ui_dual_home_key(const input_event_t *ev);	// Home's keys while it runs (true: used)
bool ui_dual_tick(const radio_view_t *v, uint32_t now);	// true: redraw
const radio_view_t *ui_dual_view(const radio_view_t *v);	// the view with the selected channel's settings
void ui_dual_back(void);			// Back on Home with nothing to clear: twice stops the watch
bool ui_dual_vfo_key(void);			// the VFO key: the selected channel to / from the VFO (false: off)
#endif

// Filtered lists: row i -> raw index; the filter text
uint16_t ui_filter_count(void);
uint16_t ui_filter_raw(uint16_t i);
const char *ui_filter_text(void);
void ui_filter_reset(void);
void ui_filter_rebuild(void);
void ui_menus_save_failed(void);	// a codeplug write failed: what waited for it is dropped (ui_menus.c)
#if CONFIG_ZONE_EDIT
// A list shows again, or the codeplug changed under it (ui_menus.c): the zone editor's focus follows its change
void ui_menus_resume(void);
// The codeplug changed and no zone change of ours is queued: the editor's screens read their zone again
void ui_menus_codeplug(void);
#endif
#if CONFIG_ZONE_WRITE
// Zone indexes moved (zone_edit_map from..to; the zone editor's or an import's): the stack's zone screens follow;
// returns the new top (sp)
uint8_t ui_menus_zones_moved(ui_frame_t *stack, uint8_t sp, uint32_t from, uint32_t to);
#endif

// T9 (ui_find.c): the key that types c (letters, digits; others 0xFF)
uint8_t ui_t9_key(char c);
// Does any word of text start with the keys typed (digits '0'..'9')? Digits in the text match themselves
bool ui_t9_match(const char *text, const char *keys);
// Find: rerun the search for ui_st query; the screen's rows
void ui_find_run(void);
void ui_find_set(const char *q);
const char *ui_find_query(void);

// Recent (ui_app.c): newest first
#define UI_RECENT_MAX	12
typedef struct {
	uint32_t src, dst;
	bool group, out, to_us;
	uint32_t ms;
	char name[CODEPLUG_NAME_LEN + 1];	// the other station's (or the talkgroup's, for calls we made) name
	bool gps_range;		// the caller sent its position (ETSI GPS Info) and ours was known: how far, which way
	uint16_t gps_bearing;
	uint32_t gps_dist_m;
#if CONFIG_YSF
	bool ysf;		// a YSF call heard: name is the caller's callsign; no IDs, no DMR actions
	uint8_t ysf_sub;	// ... what it was (RADIO_YSF_SUB_*)
#endif
} ui_recent_t;
#if CONFIG_YSF
#define ui_recent_ysf(r)	((r)->ysf)
#else
#define ui_recent_ysf(r)	false
#endif
uint8_t ui_recent_count(void);
const ui_recent_t *ui_recent_get(uint8_t i);
// The recent entry as an actions target (the caller of a heard call, the target of one we made)
void ui_recent_target(const ui_recent_t *r, ui_target_t *t);
// Name of a contact by ID from the codeplug ("" if none); talkgroup = a group contact
bool ui_contact_name(uint32_t id, bool group, char *out);

// Diagnostics, emergency, banners (ui_app.c)
#if CONFIG_DMR_TRUNK
void ui_incoming_call_draw(void);
bool ui_incoming_call_key(const input_event_t *ev);
#endif
void ui_emergency_draw(void);
bool ui_emergency_key(const input_event_t *ev);
#if CONFIG_THERMAL
void ui_overheat_draw(void);
bool ui_overheat_key(const input_event_t *ev);
#endif
void ui_diag_draw(void);
bool ui_diag_key(const input_event_t *ev);
void ui_home_draw(void);
bool ui_home_key(const input_event_t *ev);
#if CONFIG_DMR
bool ui_talk_step(int dir);	// Up / Down set to Talk target: the next talk target (false: nothing to step through)
#endif
void ui_quick_draw(void);
bool ui_quick_key(const input_event_t *ev);
void ui_quick_enter(void);
void ui_volume_draw(void);
bool ui_volume_key(const input_event_t *ev);

// The crash log after the restart (ui_menus.c, CONFIG_CRASH_SCREEN): the prompt or the automatic report, and the
// report's end as a toast. reset at ui_app_init, tick every UI tick
void ui_crash_reset(void);
void ui_crash_tick(uint32_t now_ms);

// Text helpers
void ui_sb_target(char *buf, size_t len, const ui_target_t *t);	// "TG 91 World", "Joe 9991234"
void ui_sb_age(char *buf, size_t len, uint32_t ms);

#endif
