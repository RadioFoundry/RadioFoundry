// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// RadioFoundry BT01 mic test firmware: the screens, laid out as RadioFoundry's home screen on the 240x320 panel, upright or turned (two layouts: tall and wide): the
// status strip (state pill, mode, link, clock), the main band large, the other band below, the last call, a hint row
#include <stdio.h>
#include <string.h>
#include "hw.h"
#include "lcd.h"
#include "link.h"
#include "keys.h"
#include "dlink.h"
#include "ui.h"
#include "usbdump.h"
#include "console.h"

#define FW_STR2(x)	#x
#define FW_STR(x)	FW_STR2(x)
#define FW_VERSION	"Alpha " FW_STR(BUILD_NO)	// "Alpha 14": the build number, as the files (BT01_RF_alpha14)
#define HINT_Y		(LCD_H - 22)
#define WIDE		(LCD_W > LCD_H)
#define P(tall, wide)	(WIDE ? (wide) : (tall))

// A field redrawn only when its text or colors change
enum { F_PILL, F_MODE, F_LINK, F_CLOCK, F_ZONE, F_CHNUM, F_NAME, F_FREQ, F_MHZ, F_INFO, F_BNAME, F_BFREQ, F_CALL,
       F_HINT_L, F_HINT_R, F_BOOT1, F_BOOT2, F_USB, F_COUNT };
static char cache[F_COUNT][40];
static uint32_t cache_c[F_COUNT];
static bool home_drawn, boot_drawn;
static uint32_t seen_gen = 0xFFFFFFFFu, next_ms;
static uint8_t last_key;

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

static void centred(int id, const font_t *f, int y, const char *s, color_t fg)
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

static void hint_bar(const char *left, const char *right)
{
	char r[24];
	unsigned rw = P(13u, 18u);
	snprintf(r, sizeof r, "%*s", (int)rw, right);
	field(F_HINT_L, &font_8x16, 6, HINT_Y + 4, P(120, 160), left, C_DIM, C_HINT_BG);
	field(F_HINT_R, &font_8x16, P(130, 166), HINT_Y + 4, P(104, 148), r + strlen(r) - rw, C_DIM, C_HINT_BG);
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
		centred(F_MODE, &font_8x16, P(196, 144), "BT01 mic firmware " FW_VERSION, C_DIM);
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
		strcpy(s, L.module ? "Looking for the radio" : "No BT module: cable only");
		c = L.module ? C_FG : C_WARN;
		break;
	default:
		snprintf(s, sizeof s, "Checking data %u/%u", L.sync_done, L.sync_total);
		break;
	}
	centred(F_BOOT1, &font_8x16, P(244, 180), s, c);
	snprintf(s, sizeof s, "%s%s%s", L.module ? L.module_ver : "", systick_ok ? "" : "  (timer polled)",
		 hclk_hz == 120000000u ? "" : "  (no crystal: 8 MHz)");
	centred(F_BOOT2, &font_8x16, P(268, 198), s, C_DIM);
	centred(F_USB, &font_8x16, P(220, 162), usb_status(), usb_status_good() ? C_RX : C_FOCUS);
	hint_bar(last_key ? "" : WIDE ? "Hold power 1 s: off" : "Hold power: off", "");
	if (last_key) {
		char k[24];
		snprintf(k, sizeof k, "Key %u %s", last_key, key_name(last_key));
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
	snprintf(o, n, "%lu.%0*lu", (unsigned long)mhz, dec, (unsigned long)rest);
}

static const char *power_name(uint8_t flags)
{
	static const char *const p[] = {"Low", "Mid", "High", "Turbo"};
	return p[(flags >> 2) & 3u];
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
	bool linked = L.state == L_RUN;
	uint8_t mb = L.rec05[35] != 0u ? 1u : 0u, ob = (uint8_t)(1u - mb);
	const chan_t *m = &L.ch[mb], *o = &L.ch[ob];
	char s[40];

	// The strip: state pill, the main band's mode, the link, the clock
	const char *word = "IDLE";
	color_t pbg = C_IDLE, pfg = C_FG;
	bool tx = L.ptt || (L.status[3] & 1u) != 0u, rx = L.status[1] != 0u || L.audio;
	if (!linked) {
		word = "NO LINK";
		pbg = C_WARN;
		pfg = C_BG;
	} else if (tx) {
		word = "TX";
		pbg = C_TX;
	} else if (rx) {
		word = "RX";
		pbg = C_RX;
		pfg = C_BG;
	}
	uint32_t pc = (uint32_t)pfg << 16 | pbg;
	if (cache_c[F_PILL] != pc || strcmp(cache[F_PILL], word) != 0) {
		strcpy(cache[F_PILL], word);
		cache_c[F_PILL] = pc;
		lcd_fill(0, 0, 100, 28, C_BG);
		lcd_pill(&font_8x16, 4, 3, 22, 8, word, pfg, pbg, C_BG);
	}
	bool vfo = L.rec05[13 + mb] != 0u;
	field(F_MODE, &font_8x16, P(102, 104), 6, P(32, 64), m->valid ? ((m->flags & 1u) ? "DMR" : "FM") : "", C_FG, C_BG);
	field(F_LINK, &font_8x16, P(140, 176), 6, P(48, 88), L.port == PORT_BT ? "BT" : L.port == PORT_CABLE ? "CABLE" : "", C_DIM, C_BG);
	if (L.have_clock) {
		snprintf(s, sizeof s, "%02u:%02u", L.hour % 24u, L.minute % 60u);
	} else {
		s[0] = '\0';
	}
	field(F_CLOCK, &font_8x16, P(196, 274), 6, 40, s, C_FG, C_BG);

	// Main band: zone and channel number, name, frequency, details
	if (L.zname[mb][0] != '\0') {
		snprintf(s, sizeof s, "%s", L.zname[mb]);
	} else {
		snprintf(s, sizeof s, "Zone %u", L.zidx[mb] + 1u);
	}
	field(F_ZONE, &font_8x16, 4, 34, P(152, 216), s, C_FG, C_BG);
	if (vfo || m->number == 0xFFFFu) {
		s[0] = '\0';
	} else {
		char n[12];
		snprintf(n, sizeof n, "Ch %u", m->number + 1u);
		snprintf(s, sizeof s, "%*s", P(9, 10), n);
	}
	field(F_CHNUM, &font_8x16, P(164, 236), 34, P(72, 80), s, C_DIM, C_BG);
	if (vfo) {
		snprintf(s, sizeof s, "VFO %c", mb ? 'B' : 'A');
	} else if (m->valid && m->name[0] != '\0') {
		snprintf(s, sizeof s, "%s", m->name);
	} else if (m->valid) {
		snprintf(s, sizeof s, "Channel %u", m->number == 0xFFFFu ? 1u : m->number + 1u);
	} else {
		s[0] = '\0';
	}
	field(F_NAME, &font_16x32, 4, P(56, 54), LCD_W - 8, s, tx ? C_TX : C_FG, C_BG);
	if (m->valid) {
		freq_text(s, sizeof s, m->freq10);
	} else {
		s[0] = '\0';
	}
	field(F_FREQ, &font_16x32, 4, P(92, 88), P(160, 176), s, C_FG, C_BG);
	field(F_MHZ, &font_12x24, P(168, 184), P(99, 95), 48, m->valid ? "MHz" : "", C_DIM, C_BG);
	if (m->valid) {
		snprintf(s, sizeof s, "%s  %s  %s", (m->flags & 0x10u) ? "25k" : "12.5k", power_name(m->flags),
			 (m->flags & 1u) ? "Digital" : "Analog");
	} else {
		s[0] = '\0';
	}
	field(F_INFO, &font_8x16, 4, P(132, 124), LCD_W - 8, s, C_DIM, C_BG);

	// The other band
	if (L.rec05[13 + ob] != 0u) {
		snprintf(s, sizeof s, "%c  VFO", ob ? 'B' : 'A');
	} else if (o->valid) {
		snprintf(s, sizeof s, "%c  %s", ob ? 'B' : 'A', o->name[0] != '\0' ? o->name : "Channel");
	} else {
		s[0] = '\0';
	}
	field(F_BNAME, &font_12x24, 4, P(168, 154), LCD_W - 8, s, C_FG, C_BG);
	if (o->valid) {
		char f[16];
		freq_text(f, sizeof f, o->freq10);
		if (WIDE) {
			snprintf(s, sizeof s, "   %s MHz  %s", f, L.zname[ob][0] != '\0' ? L.zname[ob] : "");
		} else {
			snprintf(s, sizeof s, "   %s MHz", f);
		}
	} else {
		s[0] = '\0';
	}
	field(F_BFREQ, &font_8x16, 4, P(196, 180), LCD_W - 8, s, C_DIM, C_BG);

	// The last call, or the USB dump while there is one to show
	const char *u = usb_status_home() ? usb_status() : "";
	if (u[0] != '\0') {
		field(F_CALL, &font_8x16, 4, P(236, 198), LCD_W - 8, u, usb_status_good() ? C_RX : C_FOCUS, C_BG);
	} else if (L.call[0] != '\0') {
		snprintf(s, sizeof s, "Call %s", L.call);
	} else {
		snprintf(s, sizeof s, "%s", linked ? "No activity yet" : "Waiting for the radio");
	}
	if (u[0] == '\0') {
		field(F_CALL, &font_8x16, 4, P(236, 198), LCD_W - 8, s, L.call[0] != '\0' ? C_FG : C_DIM, C_BG);
	}

	// Hint row: the last key (with its code, for the bench), and the firmware
	char k[24];
	if (last_key != 0u) {
		snprintf(k, sizeof k, "Key %u %s", last_key, key_name(last_key));
	} else {
		snprintf(k, sizeof k, "PTT to talk");
	}
	hint_bar(k, WIDE ? "RF mic " FW_VERSION : "RF " FW_VERSION);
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
	ui_orient((lcd_orientation() + 1u) % ORIENT_N);
}

void ui_key(uint8_t k)
{
	last_key = k;
	seen_gen = 0xFFFFFFFFu;
}

void ui_poll(void)
{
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
	static bool ever_linked;
	if (L.state == L_RUN) {
		ever_linked = true;
	}
	if (ever_linked) {
		home_screen();
	} else {
		boot_screen();
	}
	// The LED and the speaker: red while transmitting, green while receiving
	bool tx = L.ptt || (L.status[3] & 1u) != 0u, rx = L.status[1] != 0u || L.audio;
	led_set(tx ? 2 : rx ? 1 : 0);
	amp_set(L.audio && !L.ptt);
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

void ui_off(void)
{
	lcd_fill(0, 0, LCD_W, LCD_H, C_BG);
	const char *t = "Turning off";
	lcd_text(&font_12x24, (LCD_W - lcd_text_w(&font_12x24, t)) / 2, LCD_H / 2 - 12, t, C_FG, C_BG, 0);
}
