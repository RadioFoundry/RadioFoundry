// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// RadioFoundry BT01 mic firmware: the screens, laid out as RadioFoundry's home screen on the 240x320 panel, upright or turned (two layouts: tall and wide): the
// status strip (state pill, mode, link, clock), the main band large, the other band below, the last call, a hint row
#include <string.h>
#include "debuglink/dl_fmt.h"
#include "pins.h"
#include "hw.h"
#include "batt.h"
#include "lcd.h"
#include "link.h"
#include "keys.h"
#include "dlink.h"
#include "ui.h"
#include "console.h"
#include "menu.h"
#include "settings.h"

#define HINT_Y		(LCD_H - 22)
#define WIDE		(LCD_W > LCD_H)
#define P(tall, wide)	(WIDE ? (wide) : (tall))

// A field redrawn only when its text or colors change
enum { F_PILL, F_MODE, F_LINK, F_CLOCK, F_ZONE, F_CHNUM, F_NAME, F_FREQ, F_MHZ, F_INFO, F_BNAME, F_BFREQ, F_CALL,
       F_CALL2, F_BADGE, F_BATT, F_BATTN, F_HINT_L, F_HINT_R, F_HINT_C, F_BOOT1, F_BOOT2, F_USB, F_COUNT };
static char cache[F_COUNT][40];
static uint32_t cache_c[F_COUNT];
static bool home_drawn, boot_drawn;
static uint32_t seen_gen = 0xFFFFFFFFu, next_ms;
static uint8_t last_key;
static uint32_t last_key_ms;
// Keypad entry on Home (a radio running RadioFoundry, bt01_rf.h 72): the zone's channel by its position, or in the VFO
// its frequency (digits from the 100 MHz place: 46955 is 469.550 MHz). MENU goes, EXIT clears, 5 s idle drops it
static char entry[8];
static uint8_t entry_n;
static uint32_t entry_ms;
static bool entry_vfo(void)
{
	uint8_t b = S.bands == BANDS_A ? 0u : S.bands == BANDS_B ? 1u : link_main_band();
	return L.rec05[13 + b] != 0u;
}
static bool entry_key(uint8_t k)
{
	if (entry_n != 0u && ms_now - entry_ms > 5000u) {
		entry_n = 0;
	}
	if (k >= 1u && k <= 10u && link_rf()) {
		unsigned max = entry_vfo() ? 6u : 3u;
		if (entry_n < max) {
			entry[entry_n++] = (char)('0' + k - 1u);	// code 1 is the 0 key, 2-10 are 1-9
			entry[entry_n] = '\0';
		}
		entry_ms = ms_now;
		return true;
	}
	if (entry_n == 0u) {
		return false;
	}
	if (k == K_EXIT) {
		entry_n = 0;
		return true;
	}
	if (k == K_MENU) {
		unsigned long v = 0;
		for (unsigned i = 0; i < entry_n; i++) {
			v = v * 10u + (unsigned long)(entry[i] - '0');
		}
		if (entry_vfo()) {
			for (unsigned i = entry_n; i < 6u; i++) {
				v *= 10u;	// kHz
			}
			link_go(1, (uint32_t)v * 1000u);
		} else if (v != 0u) {
			link_go(0, (uint32_t)(v - 1u));
		}
		entry_n = 0;
		return true;
	}
	return false;
}	// when (Home shows it for 5 s)
static uint32_t act_ms;		// the last key, call or PTT: the backlight dims S.dim_s after it
static bool dimmed;
static char note[32];		// a short note on the hint row (the volume, a zone change) until note_ms
static uint32_t note_ms;
static char rnote[64];		// the radio's own message (its toast) on the whole hint row, from rnote_ms
static uint32_t rnote_ms;	// 0: none
#define RNOTE_PAGE_MS	1600u	// a page of it; a long one has two

static void field(int id, const font_t *f, int x, int y, int w, const char *s, color_t fg, color_t bg)
{
	uint32_t c = (uint32_t)fg << 16 | bg;
	if (cache_c[id] == c && strncmp(cache[id], s, sizeof cache[id] - 1u) == 0) {
		return;
	}
	strncpy(cache[id], s, sizeof cache[id] - 1u);
	cache[id][sizeof cache[id] - 1u] = '\0';
	cache_c[id] = c;
	lcd_field(f, x, y, w, s, fg, bg);
}

static void forget(void)
{
	memset(cache, 0, sizeof cache);
	memset(cache_c, 0xFF, sizeof cache_c);
}

static void centered(int id, const font_t *f, int y, const char *s, color_t fg)
{
	int w = lcd_text_w(f, s);
	if (w > LCD_W) {
		w = LCD_W;
	}
	char pad[41];
	int sp = (LCD_W - w) / 2 / f->w;	// whole cells of space before, so the field can be redrawn as one
	if (sp > 20) {
		sp = 20;
	}
	memset(pad, ' ', (size_t)sp);
	strncpy(pad + sp, s, sizeof pad - 1u - (size_t)sp);
	pad[sizeof pad - 1u] = '\0';
	field(id, f, (LCD_W - (LCD_W / f->w) * f->w) / 2, y, (LCD_W / f->w) * f->w, pad, fg, C_BG);
}

// s with blanks before it to w characters
static void rjust(char *o, size_t cap, unsigned w, const char *s)
{
	size_t n = strlen(s), sp = w > n ? w - n : 0u;
	if (sp > cap - 1u) {
		sp = cap - 1u;
	}
	memset(o, ' ', sp);
	dl_fmt(o + sp, cap - sp, "%s", s);
}

static void hint_bar(const char *left, const char *right)
{
	char r[24];
	unsigned rw = P(13u, 18u);
	rjust(r, sizeof r, rw, right);
	field(F_HINT_L, &font_8x16, 6, HINT_Y + 4, P(120, 160), left, C_DIM, C_HINT_BG);
	field(F_HINT_R, &font_8x16, P(130, 166), HINT_Y + 4, P(104, 148), r + strlen(r) - rw, C_DIM, C_HINT_BG);
}

// The home screen's hint row: what MENU (left, under it) and EXIT (right) do now, a short line between them
// The radio's message, small, on the whole hint row (the keys' labels off meanwhile): one page, or a long one in two
// split at a space. False when there is none (or it is over)
static bool hint_radio_note(void)
{
	if (rnote_ms == 0u) {
		return false;
	}
	size_t len = strlen(rnote), n = (size_t)(LCD_W - 12) / 8u, cut = len;
	if (len > n) {
		cut = 0;
		for (size_t k = 1; k <= n; k++) {
			if (rnote[k] == ' ') {
				cut = k;
			}
		}
		if (cut == 0u) {
			cut = n;
		}
	}
	uint32_t t = ms_now - rnote_ms;
	bool two = cut < len;
	if (t >= (two ? 2u : 1u) * RNOTE_PAGE_MS) {
		rnote_ms = 0;
		return false;
	}
	char line[64];
	if (two && t >= RNOTE_PAGE_MS) {
		dl_fmt(line, sizeof line, "%s", rnote + cut + (rnote[cut] == ' ' ? 1u : 0u));
	} else {
		dl_fmt(line, cut < sizeof line ? cut + 1u : sizeof line, "%s", rnote);	// its first cut characters
	}
	field(F_HINT_C, &font_8x16, 6, HINT_Y + 4, 8, "", C_FG, C_HINT_BG);	// the other two empty first
	field(F_HINT_R, &font_8x16, LCD_W - 14, HINT_Y + 4, 8, "", C_FG, C_HINT_BG);
	field(F_HINT_L, &font_8x16, 6, HINT_Y + 4, LCD_W - 12, line, C_FG, C_HINT_BG);
	return true;
}

void ui_radio_note(const char *t)
{
	dl_fmt(rnote, sizeof rnote, "%s", t);
	rnote_ms = ms_now | 1u;
	note_ms = ms_now;	// an older note of the mic's own is done
	seen_gen = 0xFFFFFFFFu;
}

static void hint_keys(const char *left, const char *mid, const char *right)
{
	const int kw = 48, cw = LCD_W - 2 * kw - 12;
	char m[32], r[8];
	unsigned n = (unsigned)cw / 8u, ml = (unsigned)strlen(mid);
	rjust(m, sizeof m, ml < n ? (n + ml) / 2u : ml, mid);
	dl_fmt(r, sizeof r, "%6s", right);
	field(F_HINT_L, &font_8x16, 6, HINT_Y + 4, kw, left, C_RX, C_HINT_BG);	// MENU has a green line
	field(F_HINT_C, &font_8x16, 6 + kw, HINT_Y + 4, cw, m, C_DIM, C_HINT_BG);
	field(F_HINT_R, &font_8x16, LCD_W - 6 - kw, HINT_Y + 4, kw, r, C_TX, C_HINT_BG);	// EXIT a red one
}

void ui_init(void)
{
	forget();
}

static void boot_screen(void)
{
	if (!boot_drawn) {
		lcd_fill(0, 0, LCD_W, LCD_H, C_BG);
		forget();
		// RadioFoundry's splash: the mark, "Radio" in amber and "Foundry" in white, an orange rule
		lcd_mark(LCD_W / 2, P(80, 52), P(62, 44), C_BG);
		int w1 = lcd_text_w(&font_16x32, "Radio") + 1, w = w1 + lcd_text_w(&font_16x32, "Foundry");
		int x = (LCD_W - w) / 2, y = P(150, 102);
		lcd_text(&font_16x32, x, y, "Radio", C_AMBER, C_BG, 0);
		lcd_text(&font_16x32, x + w1, y, "Foundry", C_FG, C_BG, 0);
		lcd_fill(x, y + 36, w, 2, C_ORANGE);
		char v[40];
		dl_fmt(v, sizeof v, "BT01 mic %s", con_version());
		centered(F_MODE, &font_8x16, P(196, 144), v, C_DIM);
		lcd_fill(0, HINT_Y, LCD_W, 22, C_HINT_BG);
		boot_drawn = true;
		home_drawn = false;
	}
	char s[40];
	color_t c = C_FG;
	switch (L.state) {
	case L_MODULE:
		strcpy(s, "Starting Bluetooth");
		break;
	case L_HELLO:
		strcpy(s, L.module ? "Looking for the radio" : S.bt_off ? "Bluetooth off: cable only" : "No BT module: cable only");
		c = L.module ? C_FG : C_WARN;
		break;
	default:
		dl_fmt(s, sizeof s, "Checking data %u/%u", L.sync_done, L.sync_total);
		break;
	}
	centered(F_BOOT1, &font_8x16, P(244, 180), s, c);
	dl_fmt(s, sizeof s, "%s%s", L.module ? L.module_ver : "", SystemCoreClock == BT01_CORE_HZ ? "" : "  (no crystal: 8 MHz)");
	centered(F_BOOT2, &font_8x16, P(268, 198), s, C_DIM);
	centered(F_USB, &font_8x16, P(220, 162), usb_ready() ? "USB: computer connected" : "", C_FOCUS);
	hint_bar(last_key ? "" : WIDE ? "Hold power 1 s: off" : "Hold power: off", "");
	if (last_key) {
		char k[24];
		dl_fmt(k, sizeof k, "Key %u %s", last_key, key_name(last_key));
		hint_bar(k, "");
	}
}

static void freq_text(char *o, size_t n, uint32_t f10)
{
	// 10 Hz units: MHz with five decimals, trailing zeros past the third dropped (145.500, 446.00625)
	uint32_t mhz = f10 / 100000u, rest = f10 % 100000u;
	int dec = 5;
	while (dec > 3 && rest % 10u == 0u) {
		rest /= 10u;
		dec--;
	}
	dl_fmt(o, n, dec == 3 ? "%lu.%03lu" : dec == 4 ? "%lu.%04lu" : "%lu.%05lu", (unsigned long)mhz, (unsigned long)rest);
}

static const char *power_name(uint8_t flags)
{
	static const char *const p[] = {"Low", "Mid", "High", "Turbo"};
	return p[(flags >> 2) & 3u];
}

// Our radio's last call heard, as its Home's activity lines (BT01_RF_LAST): the caller, then where it went and how
// long ago ("TG 91 11s ago"), on two lines upright; sideways one line, the caller's name giving way first. None yet: "No
// calls heard yet"; nothing while a call is on (the line above has it)
static void last_heard(void)
{
	const bt01_rf_info_t *r = &L.rfi;
	char who[24] = "", where[24] = "", one[48];
	if ((r->flags & (BT01_RF_RX | BT01_RF_TX)) != 0u) {
		// a call on: its caller is on the line above
	} else if ((r->flags & BT01_RF_LAST) == 0u) {
		dl_fmt(where, sizeof where, "No calls heard yet");
	} else {
		char unit;
		unsigned age = bt01_rf_age((uint8_t)r->rssi_dbm, &unit);
		dl_fmt(who, sizeof who, "%s", r->caller);
		if ((r->caller_id & BT01_RF_LAST_PRIV) == 0u) {
			dl_fmt(where, sizeof where, "TG %lu %u%c ago", (unsigned long)r->caller_id, age, unit);
		} else {
			dl_fmt(where, sizeof where, "%s %u%c ago", (r->caller_id & 1u) != 0u ? "To you" : "Private", age,
				 unit);
		}
	}
	if (!WIDE) {
		field(F_CALL, &font_8x16, 4, 236, LCD_W - 8, who[0] != '\0' ? who : where, who[0] != '\0' ? C_FG : C_DIM,
		      C_BG);
		field(F_CALL2, &font_8x16, 4, 256, LCD_W - 8, who[0] != '\0' ? where : "", C_DIM, C_BG);
		return;
	}
	// One line: where and when whole, the caller cut to what is left
	int room = (LCD_W - 8) / 8 - (int)strlen(where) - 2;
	if (who[0] != '\0' && room > 0) {
		if (room < (int)sizeof who) {
			who[room] = '\0';
		}
		dl_fmt(one, sizeof one, "%s  %s", who, where);
	} else {
		dl_fmt(one, sizeof one, "%s", where);
	}
	field(F_CALL, &font_8x16, 4, 198, LCD_W - 8, one, who[0] != '\0' ? C_FG : C_DIM, C_BG);
}

// The mic's own battery: an outline filled as far as it is charged, the percentage beside it. Green on a PC's USB with no
// number (the cell reads high while it charges), amber from 25 %, red once low. Full has no number: three digits don't fit
static void battery_icon(int x, int y)
{
	uint8_t p = batt_pct();
	bool usb = usb_ready(), known = batt_known();
	color_t c = usb ? C_RX : !known ? C_DIM : batt_low() ? C_WARN : p <= 25u ? C_AMBER : C_FG;
	int w = known ? (p * 16 + 50) / 100 : 0;
	char k[8], t[4] = "";
	if (known && !usb && p < 100u) {
		dl_fmt(t, sizeof t, "%u", p);
	}
	dl_fmt(k, sizeof k, "%d,%s", w, t);
	if (cache_c[F_BATT] == c && strcmp(cache[F_BATT], k) == 0) {
		return;
	}
	strcpy(cache[F_BATT], k);
	cache_c[F_BATT] = c;
	lcd_fill(x, y, 20, 12, c);
	lcd_fill(x + 1, y + 1, 18, 10, C_BG);
	lcd_fill(x + 20, y + 3, 2, 6, c);	// the terminal
	lcd_fill(x + 2, y + 2, w, 8, c);
	field(F_BATTN, &font_8x16, x + 24, 6, 16, t, c, C_BG);
}

static void home_screen(void)
{
	if (!home_drawn) {
		lcd_fill(0, 0, LCD_W, LCD_H, C_BG);
		forget();
		lcd_fill(0, P(158, 148), LCD_W, 1, C_LINE);
		lcd_fill(0, HINT_Y, LCD_W, 22, C_HINT_BG);
		home_drawn = true;
		boot_drawn = false;
	}
	bool linked = link_up();
	// mb: the band drawn large (the radio's main band, or the one the Bands view fixes), ob the other one
	uint8_t mb = S.bands == BANDS_A ? 0u : S.bands == BANDS_B ? 1u : link_main_band();
	// Single: the band receiving, while it does and 5 s after (our own radio firmware says which, bt01_rf.h)
	static uint8_t follow = 0xFFu;
	static uint32_t follow_ms;
	if (link_rf() && L.rfi.rx_band < 2u) {
		follow = L.rfi.rx_band;
		follow_ms = ms_now;
	} else if (follow != 0xFFu && ms_now - follow_ms > 5000u) {
		follow = 0xFFu;
	}
	if (S.bands == BANDS_SINGLE && follow != 0xFFu) {
		mb = follow;
	}
	uint8_t ob = (uint8_t)(1u - mb);
	// Dual shows both bands only while the radio watches both: our own radio firmware says so (bt01_rf.h, dual bit 0),
	// and with it off the radio's one channel fills the screen as on the radio. Another radio doesn't say: both
	bool single = S.bands != BANDS_DUAL || (link_rf() && (L.rfi.dual & 1u) == 0u);
	const chan_t *m = &L.ch[mb], *o = &L.ch[ob];
	char s[40];

	// The strip: state pill, the main band's mode, the link, the clock
	const char *word = "IDLE";
	color_t pbg = C_IDLE, pfg = C_FG;
	bool rf = link_rf();
	bool tx = L.ptt || (L.status[3] & 1u) != 0u || (rf && (L.rfi.flags & BT01_RF_TX) != 0u);
	bool rx = L.status[1] != 0u || L.audio || (rf && (L.rfi.flags & BT01_RF_RX) != 0u);
	char sig[12];
	if (!linked) {
		word = S.bt_off ? "BT OFF" : "NO LINK";
		pbg = C_WARN;
		pfg = C_BG;
	} else if (tx) {
		word = "TX";
		pbg = C_TX;
	} else if (rx) {
		word = "RX";
		if (rf && L.rfi.rssi_dbm < 0 && (L.rfi.flags & BT01_RF_LAST) == 0u) {	// S units: S9 at -93 dBm, 6 dB each
			int db = L.rfi.rssi_dbm + 93;
			if (db > 0) {
				dl_fmt(sig, sizeof sig, "RX S9+%d", db);
			} else {
				int su = 9 + (db - 5) / 6;
				dl_fmt(sig, sizeof sig, "RX S%d", su < 0 ? 0 : su);
			}
			word = sig;
		}
		pbg = C_RX;
		pfg = C_BG;
	} else if (rf && (L.rfi.dual & BT01_RF_SCAN) != 0u) {
		word = "SCAN";	// as the radio's Home: the channel below runs with it
		pbg = C_AMBER;
		pfg = C_BG;
	}
	uint32_t pc = (uint32_t)pfg << 16 | pbg;
	if (cache_c[F_PILL] != pc || strcmp(cache[F_PILL], word) != 0) {
		strcpy(cache[F_PILL], word);
		cache_c[F_PILL] = pc;
		lcd_fill(0, 0, P(126, 172), 28, C_BG);	// to the link's field: the mode moves with the pill's width
		lcd_pill(&font_8x16, 4, 3, 22, 8, word, pfg, pbg, C_BG);
		cache_c[F_MODE] = 0xFFFFFFFFu;
	}
	bool vfo = L.rec05[13 + mb] != 0u;
	// Right after the pill, as on the radio's Home. Our own radio firmware names its selected band's mode; the
	// record behind the other band, and all of an older or other radio, knows digital and analog only
	const char *mode = rf && mb == link_main_band() ? bt01_rf_mode_name(L.rfi.dual) : NULL;
	if (mode == NULL) {
		mode = (m->flags & 1u) ? "DMR" : "FM";
	}
	field(F_MODE, &font_8x16, 4 + lcd_text_w(&font_8x16, word) + 16 + 6, 6, 32, m->valid ? mode : "", C_FG, C_BG);
	field(F_LINK, &font_8x16, P(126, 176), 6, 24, L.port == PORT_BT ? "BT" : L.port == PORT_CABLE ? "CBL" : "", C_DIM, C_BG);
	if (L.have_clock) {
		dl_fmt(s, sizeof s, "%02u:%02u", L.hour % 24u, L.minute % 60u);
	} else {
		s[0] = '\0';
	}
	field(F_CLOCK, &font_8x16, P(196, 274), 6, 40, s, C_FG, C_BG);
	battery_icon(P(152, 222), 8);

	// Main band: zone and channel number, name, frequency, details
	if (L.zname[mb][0] != '\0') {
		dl_fmt(s, sizeof s, "%s", L.zname[mb]);
	} else {
		dl_fmt(s, sizeof s, "Zone %u", L.zidx[mb] + 1u);
	}
	// The encryption badge from our own radio firmware rides the zone line just left of the channel number, a filled
	// block as on the radio's Home (the warning color for NO KEY); the zone name gives it the room
	char n[12] = "";
	if (!vfo && m->number != 0xFFFFu) {
		dl_fmt(n, sizeof n, "Ch %u", m->number + 1u);
	}
	const char *bd = rf ? L.rfi.badge : "";
	color_t bc = (L.rfi.flags & BT01_RF_NO_KEY) != 0u ? C_WARN : C_PRIV;
	int bw = bd[0] != '\0' ? lcd_text_w(&font_8x16, bd) + 8 : 0;
	int nw = lcd_text_w(&font_8x16, n), nx = P(164, 236) + P(72, 80) - nw;	// the number right-aligned, its own width
	int bx = nx - (n[0] != '\0' ? 8 : 0) - bw;
	char bk[24];
	dl_fmt(bk, sizeof bk, "%s|%d", bd, bx);
	if (cache_c[F_BADGE] != bc || strcmp(cache[F_BADGE], bk) != 0) {
		strcpy(cache[F_BADGE], bk);
		cache_c[F_BADGE] = bc;
		lcd_fill(0, 32, LCD_W, 20, C_BG);	// the whole line: the zone name's room changed with it
		cache_c[F_ZONE] = cache_c[F_CHNUM] = 0xFFFFFFFFu;
		if (bw != 0) {
			lcd_pill(&font_8x16, bx, 33, 18, 4, bd, C_BG, bc, C_BG);
		}
	}
	int zw = P(152, 216);
	if (bw != 0 && bx - 12 < zw) {
		zw = bx - 12;
	}
	field(F_ZONE, &font_8x16, 4, 34, zw, s, C_FG, C_BG);
	if (nw != 0) {
		field(F_CHNUM, &font_8x16, nx, 34, nw, n, C_DIM, C_BG);
	}
	if (vfo) {
		dl_fmt(s, sizeof s, "VFO %c", mb ? 'B' : 'A');
	} else if (m->valid && m->name[0] != '\0') {
		dl_fmt(s, sizeof s, "%s", m->name);
	} else if (m->valid) {
		dl_fmt(s, sizeof s, "Channel %u", m->number == 0xFFFFu ? 1u : m->number + 1u);
	} else {
		s[0] = '\0';
	}
	field(F_NAME, &font_16x32, 4, P(56, 54), LCD_W - 8, s, tx ? C_TX : C_FG, C_BG);
	// A frequency being typed in the VFO goes in the big frequency line: 460.8__ in amber
	bool typing = entry_n != 0u && ms_now - entry_ms <= 5000u, vfo_typing = typing && entry_vfo();
	if (vfo_typing) {
		char d[8] = "______";
		memcpy(d, entry, entry_n);
		dl_fmt(s, sizeof s, "%c%c%c.%c%c%c", d[0], d[1], d[2], d[3], d[4], d[5]);
	} else if (m->valid) {
		freq_text(s, sizeof s, m->freq10);
	} else {
		s[0] = '\0';
	}
	field(F_FREQ, &font_16x32, 4, P(92, 88), P(160, 176), s, vfo_typing ? C_AMBER : C_FG, C_BG);
	field(F_MHZ, &font_12x24, P(168, 184), P(99, 95), 48, m->valid ? "MHz" : "", C_DIM, C_BG);
	if (m->valid) {
		dl_fmt(s, sizeof s, "%s  %s  %s", (m->flags & 0x10u) ? "25k" : "12.5k", power_name(m->flags),
			 (m->flags & 1u) ? "Digital" : "Analog");
	} else {
		s[0] = '\0';
	}
	field(F_INFO, &font_8x16, 4, P(132, 124), LCD_W - 8, s, C_DIM, C_BG);

	// The other band; in a single band view the last call in its place, larger, else the channel's line our own radio
	// firmware sends (talk group, color code and timeslot; the FM tone)
	// Our radio's last call heard (BT01_RF_LASTS) goes on the lines below, as on its Home: the channel's line stays
	bool lasts = rf && (L.rfi.flags & BT01_RF_LASTS) != 0u;
	if (single) {
		if (L.call[0] != '\0' && !lasts) {
			dl_fmt(s, sizeof s, "%s", L.call);
		} else if (rf && L.rfi.detail[0] != '\0') {
			dl_fmt(s, sizeof s, "%s", L.rfi.detail);
		} else if (!rf || (L.rfi.dual & 1u) != 0u) {
			// which band this is, only while the radio watches two (another radio doesn't say: shown)
			dl_fmt(s, sizeof s, S.bands == BANDS_A || S.bands == BANDS_B ? "%c only" : "Band %c", mb ? 'B' : 'A');
		} else {
			s[0] = '\0';	// single watch: one band, nothing to tell apart
		}
	} else if (L.rec05[13 + ob] != 0u) {
		dl_fmt(s, sizeof s, "%c  VFO", ob ? 'B' : 'A');
	} else if (o->valid) {
		dl_fmt(s, sizeof s, "%c  %s", ob ? 'B' : 'A', o->name[0] != '\0' ? o->name : "Channel");
	} else {
		s[0] = '\0';
	}
	field(F_BNAME, &font_12x24, 4, P(168, 154), LCD_W - 8, s, C_FG, C_BG);
	if (single) {
		s[0] = '\0';
	} else if (o->valid) {
		char f[16];
		freq_text(f, sizeof f, o->freq10);
		if (WIDE) {
			dl_fmt(s, sizeof s, "   %s MHz  %s", f, L.zname[ob][0] != '\0' ? L.zname[ob] : "");
		} else {
			dl_fmt(s, sizeof s, "   %s MHz", f);
		}
	} else {
		s[0] = '\0';
	}
	field(F_BFREQ, &font_8x16, 4, P(196, 180), LCD_W - 8, s, C_DIM, C_BG);

	// The last call (our radio's last call heard has its own place)
	bool done = false;	// last_heard drew its lines
	if (single && lasts) {
		last_heard();
		done = true;
	} else if (single) {
		s[0] = '\0';
	} else if (L.call[0] != '\0') {
		dl_fmt(s, sizeof s, "Call %s", L.call);
	} else {
		dl_fmt(s, sizeof s, "%s", linked ? "No activity yet" : "Waiting for the radio");
	}
	if (!done) {
		field(F_CALL, &font_8x16, 4, P(236, 198), LCD_W - 8, s, L.call[0] != '\0' ? C_FG : C_DIM, C_BG);
	}
	if (!done && !WIDE) {
		field(F_CALL2, &font_8x16, 4, 256, LCD_W - 8, "", C_DIM, C_BG);
	}

	// Hint row: MENU's and EXIT's labels at the ends (over the keys); between them a note (volume, zone change), the
	// lock, the CH keys' mode, else the radio's supply voltage (a radio running RadioFoundry) or this build
	if (!typing && hint_radio_note()) {
		return;
	}
	char k[24];
	if (typing) {
		if (vfo_typing) {
			dl_fmt(k, sizeof k, "Frequency");	// the digits are in the frequency line
		} else {
			dl_fmt(k, sizeof k, "Ch %s_", entry);
		}
	} else if (note[0] != '\0' && (int32_t)(ms_now - note_ms) < 0) {
		dl_fmt(k, sizeof k, "%s", note);
	} else if (link_zone_going()) {
		dl_fmt(k, sizeof k, "Changing zone");
	} else if (S.lock) {
		dl_fmt(k, sizeof k, "Keys locked");
	} else if (S.updn_vol) {
		dl_fmt(k, sizeof k, "Vol %u", link_volume());
	} else if (rf && L.rfi.supply_mv != 0u) {
		dl_fmt(k, sizeof k, "%u.%u V", L.rfi.supply_mv / 1000u, L.rfi.supply_mv % 1000u / 100u);
	} else {
		dl_fmt(k, sizeof k, "RF %s", con_version());
	}
	hint_keys(S.lock ? "" : typing ? "Go" : "Menu", k, S.lock ? "" : typing ? "Clear" : "Exit");	// locked: neither works
}

// Turn the screen and draw it again from scratch. Held # steps through the four ways; not kept after power-off yet
void ui_orient(unsigned o)
{
	lcd_orient(o);
	lcd_fill(0, 0, LCD_W, LCD_H, C_BG);
	forget();
	home_drawn = boot_drawn = false;
	seen_gen = 0xFFFFFFFFu;
	next_ms = ms_now;
}

void ui_orient_next(void)
{
	S.orient = (uint8_t)((lcd_orientation() + 1u) % ORIENT_N);
	settings_changed();
	ui_orient(S.orient);
}

static void wake(void)
{
	act_ms = ms_now;
	if (dimmed) {
		dimmed = false;
		backlight(bright_level(S.bright));
	}
}

static void home_again(void)
{
	lcd_fill(0, 0, LCD_W, LCD_H, C_BG);
	forget();
	home_drawn = false;
	seen_gen = 0xFFFFFFFFu;
	next_ms = ms_now;
}

// Beeps: 1600 Hz (hw.c tone_start) in a pattern of on / off times; none of the mic's own while transmitting. A key gives
// one short beep (unless Key beep is off); the link lost three long ones, the link back two short ones. The speaker amp
// takes a moment to wake: a beep from a sleeping amp waits BEEP_WAKE_MS, and the amp
// stays on AMP_HOLD_MS after one, so the next key's is at once. PTT wakes it, so "talk now" doesn't wait
#define BEEP_HZ		1600u
#define BEEP_WAKE_MS	150u
#define AMP_HOLD_MS	3000u
static const uint16_t *beep_pat;
static uint8_t beep_i;
static bool beep_lead;		// the amp is waking: the pattern hasn't begun
static uint32_t beep_next;
static bool amp_on;
static uint32_t amp_ms, amp_hold;	// since when it is on; held on until
static const uint16_t pat_key[] = {50, 0};
static const uint16_t pat_permit[] = {50, 30, 50, 30, 50, 0};
static const uint16_t pat_deny[] = {400, 0};
static const uint16_t pat_lost[] = {250, 150, 250, 150, 250, 0};
static const uint16_t pat_back[] = {70, 80, 70, 0};

static uint8_t beep_level(void)
{
	uint8_t v = link_volume();		// 0-10, the mic's own: never silent
	return v <= 2u ? 2u : v >= 8u ? 4u : 3u;
}

// The amp: on for received audio, a beep, or a hold after one
static void amp_update(void)
{
	bool on = (L.audio && !L.ptt) || beep_pat != 0 || (amp_hold != 0u && (int32_t)(ms_now - amp_hold) < 0);
	if (!on) {
		amp_hold = 0;
	}
	if (on && !amp_on) {
		amp_ms = ms_now;
	}
	amp_on = on;
	amp_set(on);
}

static void amp_wake(void)
{
	amp_hold = (ms_now + AMP_HOLD_MS) | 1u;
	amp_update();
}

static void beep_start(const uint16_t *p)
{
	tone_stop();
	beep_pat = p;
	beep_i = 0;
	beep_lead = true;
	amp_wake();
	beep_next = amp_ms + BEEP_WAKE_MS;	// already past on an amp awake
	if ((int32_t)(ms_now - beep_next) > 0) {
		beep_next = ms_now;
	}
}

static void beep_play(const uint16_t *p)
{
	if (!L.ptt && (L.status[3] & 1u) == 0u) {
		beep_start(p);
	}
}

// Only while PTT is held: a "talk now" that comes after it was let go says nothing
void ui_talk(bool permit)
{
	if (L.ptt && !(permit && S.permit_off)) {	// Settings > Mic > Sound > Talk Permit Tone
		beep_start(permit ? pat_permit : pat_deny);
	}
}

static void beep_poll(void)
{
	static bool was_ptt;
	if (L.ptt && !was_ptt) {
		amp_wake();			// for the talk permit
	}
	was_ptt = L.ptt;
	if (beep_pat != 0 && (int32_t)(ms_now - beep_next) >= 0) {
		if (beep_lead) {
			beep_lead = false;
		} else {
			beep_i++;
		}
		uint16_t d = beep_pat[beep_i];
		if (d != 0u && (beep_i & 1u) == 0u) {	// even steps the tone, odd ones silent
			tone_start(BEEP_HZ, beep_level());
		} else {
			tone_stop();
		}
		beep_next = ms_now + d;
		if (d == 0u) {
			beep_pat = 0;
		}
	}
	amp_update();
}

static void beep(void)
{
	if (!S.beep_off) {
		beep_play(pat_key);
	}
}

void ui_note(const char *s)
{
	dl_fmt(note, sizeof note, "%s", s);
	note_ms = ms_now + 2000u;
	seen_gen = 0xFFFFFFFFu;
}

static char ban_big[20], ban_small[28];
static uint32_t ban_ms;		// 0: no notice
static bool ban_drawn;
static int8_t ban_vol = -1;	// the notice is the volume overlay: its level, 0-10; -1 a text notice

void ui_banner(const char *big, const char *small, uint32_t ms)
{
	dl_fmt(ban_big, sizeof ban_big, "%s", big);
	dl_fmt(ban_small, sizeof ban_small, "%s", small);
	ban_vol = -1;
	ban_ms = (ms_now + ms) | 1u;
	ban_drawn = false;
	wake();
	seen_gen = 0xFFFFFFFFu;
}

// The volume, as a radio shows it: a box over the screen with the level and ten bricks rising left to right, lit up to
// the level. Each change draws it again (only the box) and keeps it up 1.5 s more
#define VOL_STEPS	10
void ui_volume(uint8_t level)
{
	bool was = ban_ms != 0u && ban_vol >= 0;
	ban_vol = (int8_t)(level < VOL_STEPS ? level : VOL_STEPS);
	ban_ms = (ms_now + 1500u) | 1u;
	if (!was || ban_drawn) {
		ban_drawn = false;	// the box again with the new level
	}
	wake();
	seen_gen = 0xFFFFFFFFu;
}

static void volume_draw(void)
{
	int w = LCD_W - 24, h = 104, x = 12, y = (LCD_H - h) / 2;
	lcd_fill(x, y, w, h, C_FOCUS);
	lcd_fill(x + 3, y + 3, w - 6, h - 6, C_HINT_BG);
	char n[4];
	dl_fmt(n, sizeof n, "%d", ban_vol);
	// in a dual watch each band keeps its own volume: the title names the band the keys set
	uint8_t band = link_volume_band();
	char t[12];
	dl_fmt(t, sizeof t, "%s%s", ban_vol == 0 ? "MUTED" : "VOLUME", band > 1u ? "" : band != 0u ? " B" : " A");
	lcd_text(&font_8x16, x + 12, y + 10, t, C_DIM, C_HINT_BG, w / 2);
	lcd_text(&font_16x32, x + w - 12 - lcd_text_w(&font_16x32, n), y + 6, n, C_FG, C_HINT_BG, 40);
	// the bricks: equal widths with a gap, the left one a quarter of the full height, the right one all of it
	int bx = x + 12, bw = w - 24, gap = 4, step = (bw + gap) / VOL_STEPS, cw = step - gap;
	int base = y + h - 12, full = 50;
	for (int i = 0; i < VOL_STEPS; i++) {
		int bh = full / 4 + (full - full / 4) * i / (VOL_STEPS - 1);
		bool on = i < ban_vol;
		color_t c = !on ? C_LINE : i >= 8 ? C_WARN : i >= 6 ? C_AMBER : C_RX;
		lcd_fill(bx + i * step, base - full, cw, full - bh, C_HINT_BG);
		lcd_fill(bx + i * step, base - bh, cw, bh, c);
	}
}

void ui_banner_end(void)
{
	if (ban_ms != 0u) {
		ban_ms = MS_STAMP();
		seen_gen = 0xFFFFFFFFu;
	}
}

// The notice, while it lasts: drawn once, over whatever is on the screen; true while it is up. When it ends, the
// screen under it is drawn again in full
static bool banner_poll(void)
{
	if (ban_ms == 0u) {
		return false;
	}
	if ((int32_t)(ms_now - ban_ms) >= 0) {
		ban_ms = 0;
		ban_vol = -1;
		if (menu_active()) {
			menu_draw(true);
		} else {
			home_again();
		}
		return false;
	}
	if (!ban_drawn && ban_vol >= 0) {
		ban_drawn = true;
		volume_draw();
	} else if (!ban_drawn) {
		ban_drawn = true;
		int w = LCD_W - 24, h = ban_small[0] != '\0' ? 84 : 60, x = 12, y = (LCD_H - h) / 2;
		lcd_fill(x, y, w, h, C_WARN);
		lcd_fill(x + 3, y + 3, w - 6, h - 6, C_HINT_BG);
		lcd_text(&font_16x32, x + (w - lcd_text_w(&font_16x32, ban_big)) / 2, y + 14, ban_big, C_FG, C_HINT_BG, w - 8);
		if (ban_small[0] != '\0') {
			lcd_text(&font_8x16, x + (w - lcd_text_w(&font_8x16, ban_small)) / 2, y + 54, ban_small, C_DIM, C_HINT_BG,
				 w - 8);
		}
	}
	return true;
}

void ui_refresh(void)
{
	home_again();
}

static bool dark;		// the screen turned off by a key (FN_BACKLIGHT) until the next key
void ui_backlight_toggle(void)
{
	dark = !dark;
	backlight(dark ? 0u : bright_level(S.bright));
}

bool ui_key(uint8_t k)
{
	beep();
	bool was_dim = dimmed || dark;
	dark = false;
	wake();
	seen_gen = 0xFFFFFFFFu;
	if (was_dim) {
		backlight(bright_level(S.bright));
		return true;		// the first key only lights the screen
	}
	if (S.lock && !menu_active()) {
		ui_banner("Keys locked", "Hold * for 1 s to unlock", 2000u);
		return true;		// only * held 1 s (keyfn.c) and PTT work
	}
	if (menu_active()) {
		menu_key(k);
		if (!menu_active()) {
			home_again();
		}
		return true;
	}
	last_key = k;
	last_key_ms = ms_now;
	if (L.state == L_RUN && entry_key(k)) {
		return true;
	}
	if (k == K_MENU) {
		menu_open();	// with no link, the mic's own settings (menu.c)
		if (L.state != L_RUN) {
			ui_note("No link: mic settings only");
		}
		return true;
	}
	return false;		// the home screen's keys: keyfn.c
}

void ui_power_short(void)
{
	wake();
	if (menu_active() || S.lock) {
		return;
	}
	S.updn_vol = !S.updn_vol;
	ui_note(S.updn_vol ? "Top keys: volume" : "Top keys: as set");
}

void ui_poll(void)
{
	beep_poll();
	if (dl_ui_held()) {
		return;		// a screenshot is being read
	}
	if ((int32_t)(ms_now - next_ms) < 0 && seen_gen == L.gen) {
		return;
	}
	if ((int32_t)(ms_now - next_ms) < 0) {
		// a change: draw now, but not more than every 40 ms
		static uint32_t last;
		if (ms_now - last < 40u) {
			return;
		}
		last = ms_now;
	}
	next_ms = ms_now + 500u;
	seen_gen = L.gen;
	static bool ever_linked, was_linked;
	bool now_linked = link_up();
	if (now_linked) {
		ever_linked = true;
	}
	// The link lost (three long beeps, "Link lost" on the screen) and back (two short beeps)
	if (ever_linked && now_linked != was_linked && !(S.bt_off && !now_linked)) {	// not when turned off by hand
		beep_play(now_linked ? pat_back : pat_lost);
		ui_note(now_linked ? "Link back" : "Link lost");
		wake();
		if (!now_linked && menu_active() && menu_mic_page()) {
			menu_link_lost();
		} else if (!now_linked && menu_active()) {
			menu_close();
			home_again();
		}
	}
	was_linked = now_linked;
	// A low battery: said when it gets there, and every 5 minutes after, never over a call or on USB
	static uint32_t low_ms;
	if (!batt_low() || usb_ready()) {
		low_ms = 0;
	} else if (!L.ptt && !L.audio && (low_ms == 0u || ms_now - low_ms > 300000u)) {
		low_ms = ms_now | 1u;
		beep_play(pat_deny);
		char t[24];
		dl_fmt(t, sizeof t, "%u %% left: charge it", batt_pct());
		ui_banner("Battery low", t, 3000u);
	}
	// The backlight dims after S.dim_s without a key, a call or PTT
	bool tx0 = L.ptt || (L.status[3] & 1u) != 0u, rx0 = L.status[1] != 0u || L.audio;
	if ((tx0 || rx0 || act_ms == 0u) && !dark) {
		wake();
	} else if (!dimmed && S.dim_s != 0u && ms_now - act_ms > S.dim_s * 1000u) {
		dimmed = true;
		backlight(bright_level(1) / 4u);
	}
	if (banner_poll()) {
		next_ms = ms_now + 100u;
	} else if (menu_active()) {
		if (!menu_draw(false)) {
			home_again();
		}
		next_ms = ms_now + 200u;
	} else if (ever_linked) {
		home_screen();
	} else {
		boot_screen();
	}
	// The LED and the speaker: red while transmitting, green while receiving
	bool tx = L.ptt || (L.status[3] & 1u) != 0u, rx = L.status[1] != 0u || L.audio;
	led_set(tx ? 2 : rx ? 1 : 0);
	amp_update();
}

// Shown while a new build is copied into place (a second or two), then the mic restarts
void ui_installing(void)
{
	lcd_fill(0, 0, LCD_W, LCD_H, C_BG);
	const char *t = "Installing update";
	lcd_text(&font_12x24, (LCD_W - lcd_text_w(&font_12x24, t)) / 2, LCD_H / 2 - 24, t, C_FG, C_BG, 0);
	t = "Don't turn off";
	lcd_text(&font_8x16, (LCD_W - lcd_text_w(&font_8x16, t)) / 2, LCD_H / 2 + 8, t, C_DIM, C_BG, 0);
}

void ui_off(const char *why)
{
	lcd_fill(0, 0, LCD_W, LCD_H, C_BG);
	const char *t = "Turning off";
	lcd_text(&font_12x24, (LCD_W - lcd_text_w(&font_12x24, t)) / 2, LCD_H / 2 - (why != NULL ? 24 : 12), t, C_FG, C_BG, 0);
	if (why != NULL) {
		lcd_text(&font_8x16, (LCD_W - lcd_text_w(&font_8x16, why)) / 2, LCD_H / 2 + 8, why, C_DIM, C_BG, 0);
	}
}
