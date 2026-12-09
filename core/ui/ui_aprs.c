// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Tools > APRS (docs/spec/aprs.md 10): what APRS is doing (callsign, frequency, position, next beacon, or why nothing
// can be sent) and the everyday choices, one row each: send now, automatic beacons, the frequency (region), the RF
// power (as the channel, or a level of its own), the digipeater path (the hops), our SSID, the interval, SmartBeaconing, the
// way out (radio / DMR / both), KISS on the host port, and the stations heard (receive builds). Where the position
// comes from is the position service's (Settings > Location, ui_position.c). Stepping the frequency onto Custom
// opens a frequency entry on that row. The rest (symbol, comment, digital
// destination, iGate, digipeater) is set with qdmr, the debug link or tools/rfoundry_debug.py (aprs.md 11).
#include <string.h>
#include "ui_nav.h"
#include "ui_svc_aprs.h"
#include "fmt.h"
#include "i18n.h"
#include "config.h"
#include "board.h"

// The services when APRS isn't built (and in the UI simulator): nothing there
#define WEAK __attribute__((weak))
WEAK bool ui_svc_aprs_view(aprs_view_t *v) { memset(v, 0, sizeof(*v)); return false; }
WEAK void ui_svc_aprs_cfg(aprs_cfg_t *c) { memset(c, 0, sizeof(*c)); }
WEAK void ui_svc_aprs_set_cfg(const aprs_cfg_t *c) { (void)c; }
WEAK bool ui_svc_aprs_send_now(void) { return false; }
WEAK bool ui_svc_aprs_comment(char out[24]) { out[0] = '\0'; return false; }
WEAK bool ui_svc_aprs_set_comment(const char *text) { (void)text; return false; }
WEAK bool ui_svc_aprs_send_message(const char *to, const char *text, uint8_t flags)
{
	(void)to;
	(void)text;
	(void)flags;
	return false;
}
WEAK uint8_t ui_svc_aprs_msg_count(void) { return 0; }
WEAK bool ui_svc_aprs_msg(uint8_t i, aprs_msg_t *out, bool read)
{
	(void)i; (void)out; (void)read; return false;
}
WEAK bool ui_svc_aprs_msg_delete(uint8_t i) { (void)i; return false; }
WEAK uint8_t ui_svc_aprs_station_count(void) { return 0; }
WEAK bool ui_svc_aprs_station(uint8_t i, aprs_station_t *out) { (void)i; (void)out; return false; }
WEAK bool ui_svc_aprs_station_find(const char *call, aprs_station_t *out) { (void)call; (void)out; return false; }
WEAK bool ui_svc_aprs_range(const aprs_station_t *s, uint32_t *m, uint16_t *deg) { (void)s; (void)m; (void)deg; return false; }

enum { AP_SEND, AP_AUTO, AP_FREQ, AP_POWER, AP_PATH, AP_SSID, AP_INTERVAL, AP_SMART, AP_VIA, AP_KISS, AP_HEARD, AP_MUTE,
       AP_COMMENT, AP_SYMBOL, AP_COUNT };

// The rows this build shows, in order: the packet rows (SSID too) only with the AX.25 backend (CONFIG_APRS_AFSK),
// "Send via" only when there is a choice (both backends built)
static const uint8_t rows[] = {
	AP_SEND, AP_AUTO,
#if CONFIG_APRS_AFSK
	AP_FREQ, AP_POWER, AP_PATH,
#endif
	AP_INTERVAL, AP_SMART,
#if CONFIG_APRS_AFSK && CONFIG_APRS_DMR
	AP_VIA,
#endif
	AP_KISS,
#if CONFIG_APRS_AFSK
	AP_HEARD,
#endif
#if CONFIG_APRS_RX
	AP_MUTE,	// after Stations heard: the rows above keep their digits
#endif
#if CONFIG_APRS_AFSK
	AP_SSID,	// set once
#endif
#if CONFIG_APRS_AFSK && CONFIG_CHANNEL_EDIT
	AP_COMMENT,	// after SSID, so the rows above keep their places
#endif
	AP_SYMBOL,	// last
};

// Settings > APRS > Symbol: the symbols offered (APRS101 appendix 2, the primary table)
static const struct {
	char code;
	tr_id_t name;
} symbols[] = {
	{ '[', TRN(APRS_SYM_PERSON, "Person") }, { '>', TRN(APRS_SYM_CAR, "Car") }, { 'j', TRN(APRS_SYM_JEEP, "Jeep") },
	{ 'v', TRN(APRS_SYM_VAN, "Van") }, { 'k', TRN(APRS_SYM_TRUCK, "Truck") }, { 'R', TRN(APRS_SYM_RV, "RV") },
	{ '<', TRN(APRS_SYM_MOTORCYCLE, "Motorcycle") }, { 'b', TRN(APRS_SYM_BICYCLE, "Bicycle") },
	{ '-', TRN(APRS_SYM_HOUSE, "House") }, { ';', TRN(APRS_SYM_CAMP, "Campground") }, { 's', TRN(APRS_SYM_BOAT, "Boat") },
	{ '\'', TRN(APRS_SYM_AIRCRAFT, "Aircraft") }, { 'O', TRN(APRS_SYM_BALLOON, "Balloon") },
	{ '_', TRN(APRS_SYM_WEATHER, "Weather station") },
};
#define N_SYMBOLS	((uint16_t)(sizeof(symbols) / sizeof(symbols[0])))

// The offered symbol cfg sends, N_SYMBOLS when it is another one
static uint16_t symbol_index(const aprs_cfg_t *c)
{
	for (uint16_t i = 0; i < N_SYMBOLS; i++)
		if (c->sym_table == '/' && c->sym_code == symbols[i].code)
			return i;
	return N_SYMBOLS;
}
#define N_ROWS	((uint16_t)(sizeof(rows) / sizeof(rows[0])))

// Beacons go out on RF only: no DMR backend, or the setting says so
static bool rf_only(const aprs_cfg_t *c)
{
	return !CONFIG_APRS_DMR || c->via == APRS_VIA_RF;
}

static const uint16_t intervals[] = { 0, 60, 120, 300, 600, 1800 };
static const tr_id_t interval_names[] = { TRN(VALUE_OFF, "Off"), TRN(VALUE_1_MIN, "1 min"), TRN(VALUE_2_MIN, "2 min"),
	TRN(VALUE_5_MIN, "5 min"), TRN(VALUE_10_MIN, "10 min"), TRN(VALUE_30_MIN, "30 min") };
#define N_INTERVALS	(sizeof(intervals) / sizeof(intervals[0]))
// aprs_path_t order; the text is aprs_path_text()'s, kept here so the page builds without APRS (the simulator)
static const tr_id_t path_names[APRS_PATH_COUNT] = { TRN(VALUE_NONE, "None"), TRX(APRS_VALUE_WIDE1_1, "WIDE1-1"),
	TRX(APRS_VALUE_WIDE1_1_WIDE2_1, "WIDE1-1,WIDE2-1"), TRX(APRS_VALUE_WIDE2_1, "WIDE2-1"),
	TRX(APRS_VALUE_WIDE2_2, "WIDE2-2") };
static const tr_id_t via_names[] = { TRX(APRS_VALUE_AFSK, "AFSK"), TRX(APRS_VALUE_DMR, "DMR"),
	TRN(APRS_VALUE_BOTH, "Both") };
static const tr_id_t pos_names[] = { TRN(VALUE_AUTO, "Auto"), TRX(WORD_GPS, "GPS"), TRN(POS_VALUE_COMPUTER, "Computer"),
	TRN(POS_VALUE_FIXED, "Fixed") };
static const tr_id_t region_names[APRS_REGION_COUNT] = { TRN(APRS_VALUE_REGION_N_AMERICA, "N America"),
	TRN(APRS_VALUE_REGION_EUROPE, "Europe"), TRN(APRS_VALUE_REGION_AUSTRALIA, "Australia"),
	TRN(APRS_VALUE_REGION_NEW_ZEALAND, "New Zealand"), TRN(APRS_VALUE_REGION_JAPAN, "Japan"),
	TRN(APRS_VALUE_REGION_CHINA, "China"), TRN(APRS_VALUE_REGION_CUSTOM, "Custom") };

// The radio can send APRS on RF (a board with an AFSK transmit path; some only receive)
static bool rf_send(void)
{
	return board.afsk != NULL && board.afsk->tx_start != NULL;
}

static const char *why_text(uint8_t block)
{
	switch (block) {
	case APRS_NO_CALL: return TR(APRS_WHY_NO_CALLSIGN, "Set your callsign (the radio name) in qdmr.");
	case APRS_NO_FREQ: return TR(APRS_WHY_NO_FREQUENCY, "No APRS frequency: pick a region.");
	case APRS_NOT_AMATEUR: return TR(APRS_WHY_NOT_HAM_BAND, "Pick a frequency in a ham band this radio sends on.");
	case APRS_NO_AFSK: return TR(APRS_WHY_NO_TONES, "No APRS tones on this radio; DMR positions work.");
	default: return NULL;
	}
}

static const char *aprs_body(void)
{
	static char t[160];
	sbuf_t b;
	aprs_view_t v;
	sb_init(&b, t, sizeof t);
	if (!ui_svc_aprs_view(&v)) {
		sb_str(&b, TR(WHY_APRS_NOT_IN_BUILD, "APRS: not in this build"));
		return t;
	}
	if (CONFIG_APRS_AFSK) {		// who and where on RF: the AX.25 backend's
		sb_str(&b, v.call[0] != '\0' ? v.call : TR(APRS_BODY_NO_CALLSIGN, "No callsign"));
		sb_str(&b, TR(APRS_BODY_ON, " on "));
		sb_freq(&b, v.freq_hz);
		if (v.rf_active) {
			sb_str(&b, TR(APRS_BODY_SENDING, " (sending)"));
		}
		const char *why = why_text(v.block);
		if (why != NULL) {
			sb_chr(&b, '\n');
			sb_str(&b, why);
		}
		sb_chr(&b, '\n');
	}
	if (v.pos_valid) {
		sb_str(&b, tr(pos_names[v.pos_src < 4 ? v.pos_src : 0]));
		sb_chr(&b, ' ');
		sb_degrees(&b, v.lat);
		sb_chr(&b, ' ');
		sb_degrees(&b, v.lon);
	} else {
		sb_str(&b, TR(APRS_BODY_NO_POSITION, "No position"));
	}
	if (v.next_s != 0xFFFFu) {
		sb_chr(&b, '\n');
		sb_str(&b, TR(APRS_BODY_NEXT_IN, "Next in "));
		sb_mmss(&b, v.next_s);
	}
	if (v.rf_sent + v.dmr_sent != 0) {
		sb_str(&b, TR(APRS_BODY_SENT, "  Sent "));
		sb_u32(&b, v.rf_sent + v.dmr_sent, 1);
	}
	return t;
}

static uint16_t aprs_count(void) { return N_ROWS; }

// The custom frequency typed on the Frequency row (aprs.md 10). Its own digits, not the VFO's buffer: quick settings
// open over this page (Split types into that buffer) and return to it with the entry still open
static bool freq_typing;
static char freq_digits[UI_ENTRY_MAX + 1];
static uint8_t freq_len;

static void freq_start(void)
{
	freq_typing = true;
	freq_len = 0;
	freq_digits[0] = '\0';
}

// OK: the typed frequency becomes the custom one. With nothing typed, the custom frequency set before stays, or,
// with none, the regions go on from the first
static void freq_done(void)
{
	aprs_cfg_t c;
	ui_svc_aprs_cfg(&c);
	if (freq_len > 0) {
		uint32_t hz = ui_freq_entry_hz(freq_digits, freq_len);
		if (hz == 0) {
			return;		// the toast says why; still typing
		}
		c.freq_hz = hz;
	}
	freq_typing = false;
	c.region = c.freq_hz != 0 ? APRS_REGION_CUSTOM : 0;
	ui_svc_aprs_set_cfg(&c);
}

static bool aprs_key(const input_event_t *ev)
{
	if (!freq_typing) {
		return false;
	}
	bool press = ev->gesture == GESTURE_PRESS || ev->gesture == GESTURE_LONG;
	bool digit = ev->action >= ACT_DIGIT_0 && ev->action <= ACT_DIGIT_9;
	if (digit || ev->action == ACT_SELECT || ev->action == ACT_BACK) {
		if (digit && press) {
			(void)ui_freq_entry_digit(freq_digits, &freq_len,
				(char)('0' + (ev->action - ACT_DIGIT_0)));
		} else if (ev->action == ACT_SELECT && press) {
			freq_done();
		} else if (ev->action == ACT_BACK && ev->gesture == GESTURE_PRESS) {
			if (freq_len > 0) {
				freq_digits[--freq_len] = '\0';	// takes the last digit back
			} else {
				freq_typing = false;	// leaves the entry, the frequency unchanged
			}
		}
		ui_dirty();
		return true;	// the other gestures of these keys too: a long Back doesn't leave the page mid-entry
	}
	if (press || ev->gesture == GESTURE_REPEAT || ev->action == ACT_ENC_STEP) {
		freq_typing = false;	// another key (Up, Down, the knob) leaves the entry unchanged and does its own job
		ui_dirty();
	}
	return false;
}

// An entry left open (Home, a call) is gone when the page opens again
static void aprs_enter(void)
{
	freq_typing = false;
}

static const char *aprs_hint(void)
{
	return freq_typing ? TR(APRS_HINT_TYPING, "0-9 type  OK set  Back") : TR(HINT_0_9_PICK_BACK, "0-9 pick  Back");
}

static uint8_t interval_index(uint16_t s)
{
	for (uint8_t i = 0; i < N_INTERVALS; i++) {
		if (intervals[i] >= s) {
			return i;
		}
	}
	return (uint8_t)(N_INTERVALS - 1u);
}

static void aprs_item(uint16_t i, ui_item_t *it)
{
	static const tr_id_t names[] = { TRN(APRS_ROW_SEND_NOW, "Send position now"),
		TRN(APRS_LABEL_BEACONS, "Automatic beacons"), TRN(APRS_LABEL_FREQUENCY, "Frequency"),
		TRN(LABEL_POWER, "Power"), TRN(APRS_LABEL_PATH, "Path"), TRX(APRS_LABEL_SSID, "SSID"),
		TRN(APRS_LABEL_INTERVAL, "Interval"),
		TRN(APRS_LABEL_SMARTBEACONING, "SmartBeaconing"), TRN(APRS_LABEL_SEND_VIA, "Send via"),
		TRN(APRS_LABEL_KISS_ON_USB, "KISS on USB"), TRN(APRS_ROW_STATIONS_HEARD, "Stations heard"),
		TRN(APRS_LABEL_MUTE, "Mute APRS audio"), TRN(APRS_LABEL_COMMENT, "Comment"),
		TRN(APRS_LABEL_SYMBOL, "Symbol") };
	aprs_view_t v;
	aprs_cfg_t c;
	bool built = ui_svc_aprs_view(&v);
	ui_svc_aprs_cfg(&c);
	it->num = i < 10u ? (char)('0' + (i + 1u) % 10u) : 0;	// rows after the 10th have no digit
	i = i < N_ROWS ? rows[i] : AP_COUNT;
	if (i >= AP_COUNT) {
		return;
	}
	// Without the AX.25 backend the host port is no TNC: it only takes NMEA positions
	str_copy(it->label, sizeof it->label, i == AP_KISS && !CONFIG_APRS_AFSK ?
		TR(APRS_LABEL_NMEA_ON_USB, "NMEA on USB") : tr(names[i]));
	sbuf_t b;
	sb_init(&b, it->value, sizeof it->value);
	if (!built) {
		it->flags |= UI_ITEM_DIM;
		return;
	}
	switch (i) {
	case AP_SEND:
		if (v.block != APRS_OK && rf_only(&c)) {
			it->flags |= UI_ITEM_DIM;
		}
		break;
	case AP_AUTO: sb_str(&b, c.tx_on ? TR(VALUE_ON, "On") : TR(VALUE_OFF, "Off")); break;
	case AP_FREQ:
		if (board.afsk == NULL && !CONFIG_APRS_RX) {
			it->flags |= UI_ITEM_DIM;	// no APRS on RF here
		} else if (freq_typing) {
			// What has been typed so far: "145.57_"
			for (uint8_t k = 0; k < freq_len; k++) {
				if (k == UI_ENTRY_MHZ) {
					sb_chr(&b, '.');
				}
				sb_chr(&b, freq_digits[k]);
			}
			sb_chr(&b, '_');
		} else if (c.region == APRS_REGION_CUSTOM) {
			sb_freq(&b, c.freq_hz);
		} else {
			sb_str(&b, tr(region_names[c.region < APRS_REGION_COUNT ? c.region : 0]));
		}
		break;
	case AP_POWER:
		if (!rf_send()) {
			it->flags |= UI_ITEM_DIM;	// no APRS on RF here (no transmit tone path)
		} else {
			sb_str(&b, c.power == 0 ? TR(APRS_VALUE_AS_CHANNEL, "As channel") :
				ui_power_name((uint8_t)(c.power - 1u), v.freq_hz));
		}
		break;
	case AP_PATH:
		if (!rf_send()) {
			it->flags |= UI_ITEM_DIM;	// the path is for RF packets only
		} else {
			sb_str(&b, tr(path_names[c.path < APRS_PATH_COUNT ? c.path : 0]));
		}
		break;
	case AP_SSID:
		if (!rf_send()) {
			it->flags |= UI_ITEM_DIM;	// RF packets only: DMR positions carry the network's SSID
		} else {
			sb_u32(&b, c.ssid, 1);
		}
		break;
	case AP_INTERVAL: sb_str(&b, tr(interval_names[interval_index(c.interval_s)])); break;
	case AP_SMART: sb_str(&b, c.smart ? TR(VALUE_ON, "On") : TR(VALUE_OFF, "Off")); break;
	case AP_VIA: sb_str(&b, tr(via_names[c.via < APRS_VIA_COUNT ? c.via : 0])); break;
	case AP_KISS: sb_str(&b, c.kiss ? TR(VALUE_ON, "On") : TR(VALUE_OFF, "Off")); break;
	case AP_MUTE: sb_str(&b, c.mute ? TR(VALUE_ON, "On") : TR(VALUE_OFF, "Off")); break;
	case AP_COMMENT: {
		char cm[24];
		if (!ui_svc_aprs_comment(cm))
			it->flags |= UI_ITEM_DIM;	// no APRS record in the codeplug to hold it
		sb_str(&b, cm[0] != '\0' ? cm : TR(VALUE_NONE, "None"));
		break;
	}
	case AP_SYMBOL: {
		uint16_t k = symbol_index(&c);
		if (k < N_SYMBOLS) {
			sb_str(&b, tr(symbols[k].name));
		} else {
			sb_chr(&b, c.sym_table);	// one not offered here (set elsewhere): its two characters
			sb_chr(&b, c.sym_code);
		}
		break;
	}
	case AP_HEARD:
		if (!CONFIG_APRS_RX) {
			it->flags |= UI_ITEM_DIM;
		} else {
			sb_u32(&b, v.stations, 1);
		}
		break;
	default: break;
	}
}

#if CONFIG_APRS_AFSK && CONFIG_CHANNEL_EDIT
// Settings > APRS > Comment: typed as a name is, written to the codeplug's APRS record as a storage job
static char comment_text[24];

static void comment_kept(void)
{
	ui_toast(ui_svc_aprs_set_comment(comment_text) ? TR(APRS_TOAST_COMMENT_SAVED, "Comment saved") :
		TR(APRS_TOAST_COMMENT_BUSY, "Busy: try again"));
}
#endif

static void aprs_select(uint16_t i, bool hold)
{
	aprs_view_t v;
	aprs_cfg_t c;
	if (!ui_svc_aprs_view(&v)) {
		ui_toast(TR(WHY_APRS_NOT_IN_BUILD, "APRS: not in this build"));
		return;
	}
	ui_svc_aprs_cfg(&c);
	switch (i < N_ROWS ? rows[i] : AP_COUNT) {
	case AP_SEND:
		if (ui_svc_aprs_send_now()) {
			ui_toast(TR(APRS_TOAST_SENDING_POSITION, "Sending position"));
		} else {
			ui_toast(v.block == APRS_NO_CALL ?
				TR(APRS_TOAST_SET_CALLSIGN_FIRST, "Set your callsign first") :
				TR(APRS_TOAST_CANT_SEND_NOW, "Can't send now"));
		}
		return;
	case AP_AUTO:
		c.tx_on = !c.tx_on;
		ui_toast(c.tx_on ? TR(APRS_TOAST_BEACONS_ON, "Beacons on") : TR(APRS_TOAST_BEACONS_OFF, "Beacons off"));
		break;
	case AP_FREQ:
		if (board.afsk == NULL && !CONFIG_APRS_RX) {
			return;
		}
		if (c.region + 1u == APRS_REGION_CUSTOM) {
			freq_start();	// the region stays until OK sets the custom frequency
			ui_dirty();
			return;
		}
		c.region = (uint8_t)((c.region + 1u) % APRS_REGION_COUNT);
		break;
	case AP_POWER:
		if (!rf_send()) {
			return;
		}
		c.power = (uint8_t)((c.power + 1u) % (board.power_count + 1u));	// as the channel, then each level
		break;
	case AP_PATH:
		if (!rf_send()) {
			return;
		}
		c.path = (uint8_t)((c.path + 1u) % APRS_PATH_COUNT);	// none, then more hops; WIDE2-2 wraps to none
		break;
	case AP_SSID:
		if (!rf_send()) {
			return;
		}
		c.ssid = (uint8_t)((c.ssid + (hold ? 15u : 1u)) % 16u);	// 0-15, wrapping; hold steps back
		break;
	case AP_INTERVAL: c.interval_s = intervals[(interval_index(c.interval_s) + 1u) % N_INTERVALS]; break;
	case AP_SMART: c.smart = !c.smart; break;
	case AP_VIA: c.via = (uint8_t)((c.via + 1u) % APRS_VIA_COUNT); break;
	case AP_KISS: c.kiss = !c.kiss; break;
	case AP_MUTE: c.mute = !c.mute; break;
	case AP_HEARD:
		if (!CONFIG_APRS_RX) {
			ui_toast(TR(APRS_WHY_CANT_RECEIVE, "This radio can't receive APRS"));
		} else {
			ui_push(SCR_APRS_HEARD, 0);
		}
		return;
	case AP_SYMBOL:
		ui_push(SCR_APRS_SYMBOL, 0);
		return;
#if CONFIG_APRS_AFSK && CONFIG_CHANNEL_EDIT
	case AP_COMMENT:
		if (!ui_svc_aprs_comment(comment_text)) {
			ui_toast(TR(APRS_TOAST_NO_RECORD, "No APRS record: add one with the CPS"));
			return;
		}
		ui_menus_comment_text(comment_text, 23, comment_kept);
		return;
#endif
	default: return;
	}
	ui_svc_aprs_set_cfg(&c);
	ui_dirty();
}

// --- The symbol picker (Settings > APRS > Symbol): OK sends that symbol from the next position on ---
static uint16_t sym_count(void) { return N_SYMBOLS; }

static void sym_item(uint16_t i, ui_item_t *it)
{
	if (i >= N_SYMBOLS)
		return;
	str_copy(it->label, sizeof it->label, tr(symbols[i].name));
	aprs_cfg_t c;
	ui_svc_aprs_cfg(&c);
	if (symbol_index(&c) == i)
		str_copy(it->value, sizeof it->value, TR(APRS_VALUE_IN_USE, "In use"));
}

static void sym_enter(void)
{
	aprs_cfg_t c;
	ui_svc_aprs_cfg(&c);
	uint16_t k = symbol_index(&c);
	ui_frame()->focus = k < N_SYMBOLS ? k : 0;
}

static void sym_select(uint16_t i, bool hold)
{
	(void)hold;
	if (i >= N_SYMBOLS)
		return;
	aprs_cfg_t c;
	ui_svc_aprs_cfg(&c);
	c.sym_table = '/';
	c.sym_code = symbols[i].code;
	ui_svc_aprs_set_cfg(&c);
	ui_pop();
	ui_toast(tr(symbols[i].name));
}

const ui_scr_def_t ui_aprs_symbol_screen = {
	.name = "aprs-symbol", .flags = SF_LIST | SF_FIELD, .prefix = TRN(APRS_LABEL_SYMBOL, "Symbol"),
	.hint = TRN(HINT_OK_CHOOSE_BACK_CANCELS, "OK choose  Back cancel"),
	.count = sym_count, .item = sym_item, .select = sym_select, .enter = sym_enter,
};

const ui_scr_def_t ui_aprs_screen = {
	.name = "aprs", .flags = SF_LIST | SF_NUMBERED | SF_FIELD | SF_HINT_FN, .prefix = TRX(WORD_APRS, "APRS"),
	.hint_fn = aprs_hint,
	.count = aprs_count, .item = aprs_item, .select = aprs_select, .key = aprs_key, .enter = aprs_enter,
	.body = aprs_body,
};

// --- Stations heard (receive builds) ---

#if CONFIG_APRS_RX
static char station_call[AX25_CALL_LEN + 4];
#endif

static uint16_t heard_count(void) { return ui_svc_aprs_station_count(); }

static void heard_select(uint16_t i, bool hold)
{
	(void)hold;
#if CONFIG_APRS_RX
	aprs_station_t s;
	if (ui_svc_aprs_station((uint8_t)i, &s)) {
		str_copy(station_call, sizeof station_call, s.call);
		ui_push(SCR_APRS_STATION, 0);
	}
#else
	ui_push(SCR_APRS_STATION, i);
#endif
}

static void heard_item(uint16_t i, ui_item_t *it)
{
	aprs_station_t s;
	if (!ui_svc_aprs_station((uint8_t)i, &s)) {
		return;
	}
	sbuf_t b;
	uint32_t m, at = s.heard_ms;
	uint16_t deg;
	sb_init(&b, it->label, sizeof it->label);
	sb_str(&b, s.call);
	if (ui_svc_aprs_range(&s, &m, &deg)) {
		// How far and which way ("12.3 km NE"): an alternate, so a narrow row drops it before the call (font.h)
		sb_str(&b, TEXT_ALT_OPEN " ");
		sb_range(&b, m, deg);
		sb_str(&b, TEXT_ALT_NEXT TEXT_ALT_CLOSE);
		at = s.pos_ms;	// the age of the position the range is from, not of the station's last packet
	}
	ui_sb_age(it->value, sizeof it->value, ui_st.now_ms - at);
	if (!s.direct) {
		it->flags |= UI_ITEM_TEMP;	// heard through a digipeater
	}
}

const ui_scr_def_t ui_aprs_heard_screen = {
	.name = "aprs-heard", .flags = SF_LIST | SF_FIELD, .prefix = TRN(APRS_TITLE_HEARD, "Heard"),
	.hint = TRN(HINT_BACK, "Back"),
	.empty = TRN(APRS_EMPTY_NOTHING_HEARD, "Nothing heard yet"),
	.count = heard_count, .item = heard_item, .select = heard_select,
};

#if CONFIG_APRS_RX
enum { ST_MESSAGE, ST_RANGE, ST_HEARD, ST_PATH, ST_POS_AGE, ST_SPEED, ST_COURSE, ST_SYMBOL, ST_TEXT, ST_PACKETS, ST_COUNT };

// Resolve the rows to show from one station copy in one pass. Each row draw looks the station up again, so no copy
// of the engine's station table lives in the UI between draws.
static uint8_t station_rows(const aprs_station_t *s, uint8_t shown[ST_COUNT], uint32_t *m, uint16_t *deg)
{
	bool range = ui_svc_aprs_range(s, m, deg);
	uint8_t n = 0;
	for (uint8_t row = 0; row < ST_COUNT; row++) {
		if ((row == ST_RANGE && !range) ||
		    (row == ST_POS_AGE && (!s->has_pos || s->pos_ms == s->heard_ms)) ||
		    (row == ST_SPEED && (!s->has_pos || s->speed_kn == 0xFFFFu)) ||
		    (row == ST_COURSE && (!s->has_pos || s->course == 0xFFFFu)) ||
		    (row == ST_SYMBOL && (!s->sym_table || !s->sym_code)) ||
		    (row == ST_TEXT && !s->text[0])) {
			continue;
		}
		shown[n++] = row;
	}
	return n;
}

static uint16_t station_count(void)
{
	aprs_station_t s;
	if (!ui_svc_aprs_station_find(station_call, &s)) {
		return 2;
	}
	uint8_t shown[ST_COUNT];
	uint32_t m;
	uint16_t deg;
	return station_rows(&s, shown, &m, &deg);
}

static void station_item(uint16_t i, ui_item_t *it)
{
	aprs_station_t s;
	bool found = ui_svc_aprs_station_find(station_call, &s);
	if (i == 0) {
		str_copy(it->label, sizeof it->label, TR(WORD_MESSAGE, "Message"));
		return;
	}
	if (!found) {
		str_copy(it->label, sizeof it->label, TR(APRS_BODY_STATION_GONE, "No longer in list"));
		return;
	}
	sbuf_t b;
	sb_init(&b, it->value, sizeof it->value);
	const char *label = "";
	uint8_t shown[ST_COUNT];
	uint32_t m;
	uint16_t deg;
	uint8_t n = station_rows(&s, shown, &m, &deg);
	switch (i < n ? shown[i] : ST_COUNT) {
	case ST_RANGE:
		label = TR(APRS_LABEL_DISTANCE, TEXT_ALT_OPEN "Distance" TEXT_ALT_NEXT "Dist"
			TEXT_ALT_NEXT "" TEXT_ALT_CLOSE);
		sb_range(&b, m, deg);
		break;
	case ST_HEARD:
		label = TR(APRS_TITLE_HEARD, "Heard");
		ui_sb_age(it->value, sizeof it->value, ui_st.now_ms - s.heard_ms);
		break;
	case ST_PATH: label = s.direct ? TR(APRS_VALUE_DIRECT, "Direct") :
		TR(APRS_VALUE_VIA_DIGIPEATER, "Via digipeater"); break;
	case ST_POS_AGE:
		label = TR(APRS_LABEL_POSITION_AGE, TEXT_ALT_OPEN "Position age"
			TEXT_ALT_NEXT "Pos age" TEXT_ALT_CLOSE);
		ui_sb_age(it->value, sizeof it->value, ui_st.now_ms - s.pos_ms);
		break;
	case ST_SPEED:
		label = TR(LABEL_SPEED, "Speed");
		sb_u32(&b, ((uint32_t)s.speed_kn * 1852u + 500u) / 1000u, 1);
		sb_str(&b, " km/h");
		break;
	case ST_COURSE:
		label = TR(APRS_LABEL_COURSE, "Course");
		sb_u32(&b, s.course, 1);
		sb_str(&b, GLYPH_DEGREE " ");
		sb_compass(&b, s.course);
		break;
	case ST_SYMBOL:
		label = TR(APRS_LABEL_SYMBOL, "Symbol");
		sb_chr(&b, s.sym_table);
		sb_chr(&b, s.sym_code);
		break;
	case ST_TEXT:
		label = s.text;
		it->flags |= UI_ITEM_PREVIEW;
		break;
	case ST_PACKETS:
		label = TR(APRS_LABEL_PACKETS, "Packets");
		sb_u32(&b, s.count, 1);
		break;
	default: break;
	}
	str_copy(it->label, sizeof it->label, label);
}

static const char *station_title(void) { return station_call; }
static void station_select(uint16_t i, bool hold)
{
	(void)hold;
	if (i == 0) {
		ui_aprs_compose(station_call);
	}
}
#else
static uint16_t station_count(void) { return 1; }
static void station_item(uint16_t i, ui_item_t *it)
{
	(void)i;
	str_copy(it->label, sizeof it->label, TR(WORD_MESSAGE, "Message"));
}
static const char *station_title(void)
{
	static char call[AX25_CALL_LEN + 4];
	aprs_station_t s;
	if (!ui_svc_aprs_station((uint8_t)ui_frame()->arg, &s))
		return "";
	str_copy(call, sizeof call, s.call);
	return call;
}
static void station_select(uint16_t i, bool hold)
{
	(void)i; (void)hold;
	aprs_station_t s;
	if (ui_svc_aprs_station((uint8_t)ui_frame()->arg, &s))
		ui_aprs_compose(s.call);
}
#endif
const ui_scr_def_t ui_aprs_station_screen = {
	.name = "aprs-station", .flags = SF_LIST | SF_FIELD, .prefix = TRN(APRS_TITLE_HEARD, "Heard"),
	.hint = TRN(HINT_OK_CHOOSE_BACK, "OK choose  Back"),
	.count = station_count, .item = station_item, .select = station_select, .title = station_title,
};
