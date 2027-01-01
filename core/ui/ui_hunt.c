// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Tools > Fox hunt (docs/spec/radio-features.md, "Fox hunt"; docs/spec/ui.md 2.3): the receiver as a direction finder's
// meter. The page starts the hunt and leaving it ends it. It shows the strength large (dBm, or relative: dB from
// the reference), a bar over a 30 dB window that follows the signal, the peak, the last 30 s as a trace, and the
// detune, harmonic and sound. Up / Down step the detune, Left / Right the harmonic, OK toggles the relative reading;
// # (long OK without it) opens the options, where every other action is; on a keypad 1 changes the sound (ticks, the
// fox's own audio, silent), 0 resets the peak. * keeps its quick settings
#include "config.h"
#if CONFIG_FOX_HUNT
#include <string.h>
#include "ui_nav.h"
#include "fmt.h"
#include "i18n.h"
#include "radio/radio_hunt.h"

static const tr_id_t sound_names[HUNT_AUDIO_COUNT] = { TRN(HUNT_VALUE_SILENT, "Silent"), TRN(HUNT_VALUE_TICKS, "Ticks"),
	TRN(PICKER_CHIP_LISTEN, "Listen") };
static int8_t hist[HUNT_HIST_N];	// the trace's samples, read each draw (static: the UI task's stack is tight)
static uint8_t drops_seen;		// the view's hunt_harm_drops when last looked at (ui_hunt_tick)

// How many harmonics the radio can receive now, the fox's own frequency included
static uint8_t harm_count(const radio_view_t *v)
{
	uint8_t n = 0;
	for (uint8_t i = 1; i <= HUNT_HARM_MAX; i++)
		n += (v->hunt_harms >> i) & 1u;
	return n;
}

// "Detune 10 kHz", "Detune off"
static void sb_att(sbuf_t *b, const radio_view_t *v)
{
	if (v->hunt_step == 0) {
		sb_str(b, TR(HUNT_STATUS_DETUNE_OFF, "Detune off"));
	} else {
		sb_str(b, TR(HUNT_STATUS_DETUNE, "Detune "));
		sb_u32(b, v->hunt_offset_khz, 1);
		sb_str(b, " kHz");
	}
}

// "H3 439.560", or the fox's frequency alone on its fundamental
static void sb_harm(sbuf_t *b, const radio_view_t *v)
{
	if (v->hunt_harm > 1) {
		sb_chr(b, 'H');
		sb_u32(b, v->hunt_harm, 1);
		sb_chr(b, ' ');
	}
	sb_freq(b, v->ch.rx_hz * (v->hunt_harm > 1 ? v->hunt_harm : 1u));
}

static const char *why_text(uint8_t why)
{
	switch (why) {
	case RHUNT_WHY_NOT_FM: return TR(HUNT_WHY_NOT_FM, "Not an FM channel");
	case RHUNT_WHY_BUSY: return TR(HUNT_WHY_BUSY, "The radio is busy");
	default: return TR(HUNT_WHY_STOPPED, "Stopped");
	}
}

// Where a level sits on the bar, 0..w-1: in the window, or around the zero when zeroed
static int bar_x(const radio_view_t *v, int16_t dbm, int w)
{
	int32_t lo = v->hunt_zeroed ? v->hunt_ref - HUNT_ZERO_SPAN_DB : v->hunt_lo;
	int32_t span = v->hunt_zeroed ? 2 * HUNT_ZERO_SPAN_DB : HUNT_SPAN_DB;
	int32_t x = (dbm - lo) * (w - 1) / span;
	return (int)(x < 0 ? 0 : x > w - 1 ? w - 1 : x);
}

// The last 30 s in x .. x + w - 1, y .. y + h - 1: newest at the right, the scale from the samples shown (10 dB at
// least), the zero as a dotted line
static void draw_trace(const radio_view_t *v, int x, int y, int w, int h)
{
	gfx_rect(x, y, w, h, ui_col.line);
	int k = ui_svc_hunt_history(hist, HUNT_HIST_N);
	if (k < 2)
		return;
	const int8_t *s = hist;
	int mn = s[0], mx = s[0];
	for (int i = 1; i < k; i++) {
		mn = s[i] < mn ? s[i] : mn;
		mx = s[i] > mx ? s[i] : mx;
	}
	if (mx - mn < 10) {
		int mid = (mx + mn) / 2;
		mn = mid - 5;
		mx = mn + 10;
	}
	int top = y + 1, ih = h - 2;
	if (v->hunt_zeroed && v->hunt_ref >= mn && v->hunt_ref <= mx) {
		int zy = top + (mx - v->hunt_ref) * (ih - 1) / (mx - mn);
		for (int xx = x + 1; xx < x + w - 1; xx += 3)
			gfx_pixel(xx, zy, ui_col.dim);
	}
	// The full window (HUNT_HIST_N samples, 30 s) spans the inside width on any panel: sample i of k sits k - 1 - i
	// spacings left of the right edge, so a history still filling up starts part way across, at its age. Each column
	// holds the sample before it; the column a sample lands on steps to it
	int span = w - 3, right = x + 1 + span, prev_x = -1, prev_y = 0;
	for (int i = 0; i < k; i++) {
		int yy = top + (mx - s[i]) * (ih - 1) / (mx - mn);
		int xx = right - (k - 1 - i) * span / ((int)HUNT_HIST_N - 1);
		for (int c = prev_x < 0 ? xx : prev_x + 1; c <= xx; c++) {
			int a = prev_x < 0 || c == xx ? yy : prev_y;
			int lo = a < prev_y || prev_x < 0 ? a : prev_y, hi = a > prev_y || prev_x < 0 ? a : prev_y;
			gfx_vline(c, lo, hi - lo + 1, ui_col.rx);
		}
		prev_x = xx;
		prev_y = yy;
	}
}

static void hunt_draw(void)
{
	const ui_layout_t *L = &ui_layout;
	const radio_view_t *v = ui_view();
	int w = gfx_width();
	char buf[24], buf2[24];
	sbuf_t b;
	gfx_clear(ui_col.bg);
	int y = ui_draw_top(v, &ui_st, TR(HUNT_TITLE, "Fox Hunt"), NULL) + 2;
	const font_t *sf = L->small;
	if (!v->hunt) {
		const char *why = why_text(v->hunt_why);
		// medium where it fits whole, else small (a narrow panel), cut only past that
		const font_t *f = gfx_text_width(L->medium, why) <= w - 4 ? L->medium : sf;
		gfx_text_fit(f, why, w - 4, buf, sizeof buf);
		gfx_text(f, (w - gfx_text_width(f, buf)) / 2, y + (L->hint_y - y - f->h) / 2, buf,
			 v->hunt_why == RHUNT_WHY_STOPPED ? ui_col.dim : ui_col.warn);
		ui_draw_bottom(&ui_st, TR(HUNT_HINT_START, "OK start  Back"));
		return;
	}

	// The level: dBm large, or the difference from the zero
	const font_t *big = L->large, *unit = L->medium;
	sb_init(&b, buf, sizeof buf);
	const char *u;
	if (!v->hunt_reading) {
		sb_str(&b, "--");	// the meter starts over after a retune: no reading yet
		u = v->hunt_zeroed ? " dB" : " dBm";
	} else if (v->hunt_zeroed) {
		int d = v->hunt_level - v->hunt_ref;
		if (d > 0)
			sb_chr(&b, '+');
		sb_i32(&b, d);
		u = " dB";
	} else {
		sb_i32(&b, v->hunt_level);
		u = " dBm";
	}
	int nw = gfx_text_width(big, buf), uw = gfx_text_width(unit, u);
	int x = (w - nw - uw) / 2;
	gfx_text(big, x, y, buf, ui_col.fg);
	gfx_text(unit, x + nw, y + big->h - unit->h, u, ui_col.dim);
	y += big->h + 2;

	// Status from the bottom up: the peak and the attenuator; the harmonic and the sound under them where there is room
	int bottom = L->hint_y - 1;
	bool two = bottom - y >= 2 * sf->h + 8 + 2;
	int line1 = bottom - (two ? 2 : 1) * sf->h;
	sb_init(&b, buf, sizeof buf);
	sb_str(&b, TR(HUNT_STATUS_PEAK, "Peak "));
	if (v->hunt_reading)
		sb_i32(&b, v->hunt_peak);
	else
		sb_str(&b, "--");
	gfx_text(sf, 2, line1, buf, ui_col.dim);
	char att[24];
	sb_init(&b, att, sizeof att);
	sb_att(&b, v);
	gfx_text_fit(sf, att, w - 6 - gfx_text_width(sf, buf), buf2, sizeof buf2);	// a longer translation is cut
	gfx_text(sf, w - 2 - gfx_text_width(sf, buf2), line1, buf2, v->hunt_step != 0 ? ui_col.warn : ui_col.dim);
	if (two) {
		int line2 = line1 + sf->h;
		sb_init(&b, buf, sizeof buf);
		sb_harm(&b, v);
		gfx_text(sf, 2, line2, buf, v->hunt_harm > 1 ? ui_col.warn : ui_col.dim);
		sb_init(&b, buf2, sizeof buf2);
		sb_str(&b, tr(sound_names[v->hunt_audio < HUNT_AUDIO_COUNT ? v->hunt_audio : 0]));
		gfx_text_fit(sf, buf2, w - 6 - gfx_text_width(sf, buf), buf, sizeof buf);
		gfx_text(sf, w - 2 - gfx_text_width(sf, buf), line2, buf, ui_col.dim);
	}

	// The bar: the strength filled, the peak a tick, the zero's middle marked; the window's ends under it if there is room
	int x0 = 2, bw = w - 4;
	int bh = line1 - y >= 8 + sf->h + 14 ? 8 : 5;
	gfx_rect(x0, y, bw, bh, ui_col.line);
	int fill = bw * v->hunt_strength / 100;
	if (fill > 0)
		gfx_fill(x0, y, fill, bh, ui_col.rx);
	if (v->hunt_zeroed)
		gfx_vline(x0 + bw / 2, y - 1, bh + 2, ui_col.dim);
	if (v->hunt_reading)
		gfx_vline(x0 + bar_x(v, v->hunt_peak, bw), y - 1, bh + 2, ui_col.warn);
	y += bh + 1;
	if (line1 - y >= sf->h + 1 && v->hunt_reading) {
		sbuf_t lo, hi;
		sb_init(&lo, buf, sizeof buf);
		sb_init(&hi, buf2, sizeof buf2);
		if (v->hunt_zeroed) {
			sb_i32(&lo, -HUNT_ZERO_SPAN_DB);
			sb_chr(&hi, '+');
			sb_i32(&hi, HUNT_ZERO_SPAN_DB);
		} else {
			sb_i32(&lo, v->hunt_lo);
			sb_i32(&hi, v->hunt_lo + HUNT_SPAN_DB);
		}
		gfx_text(sf, x0, y, buf, ui_col.dim);
		gfx_text(sf, x0 + bw - gfx_text_width(sf, buf2), y, buf2, ui_col.dim);
		y += sf->h + 1;
	}

	// The trace in what is left
	int th = line1 - 2 - y;
	if (th >= 12)
		draw_trace(v, x0, y, bw, th);

	// OK toggles the reference, so the hint names what the next press does: relative from dBm, dBm from relative. On
	// a keypad the sound's key comes next (changed as often as the reference), before the detune; the first that fits
	bool ctx = ui_has_action(ACT_CONTEXT), rel = !v->hunt_zeroed;
	const char *hints[5];
	int n = 0;
	if (ctx && ui_has_action(ACT_DIGIT_1)) {
		if (rel) {
			hints[n++] = TR(HUNT_HINT_SOUND_RELATIVE, "OK relative  1 sound  # more");
			hints[n++] = TR(HUNT_HINT_SOUND_REL, "OK rel  1 sound  # more");
		} else {
			hints[n++] = TR(HUNT_HINT_SOUND_DBM, "OK dBm  1 sound  # more");
		}
	}
	if (rel) {
		hints[n++] = ctx ? TR(HUNT_HINT_RELATIVE, "Up Down detune  OK relative  # more")
				 : TR(HUNT_HINT_HOLD_RELATIVE, "Up Down detune  OK relative  Hold OK more");
		hints[n++] = ctx ? TR(HUNT_HINT_SHORT_RELATIVE, "OK relative  # more")
				 : TR(HUNT_HINT_HOLD_SHORT_RELATIVE, "OK relative  Hold OK more");
	} else {
		hints[n++] = ctx ? TR(HUNT_HINT_DBM, "Up Down detune  OK dBm  # more")
				 : TR(HUNT_HINT_HOLD_DBM, "Up Down detune  OK dBm  Hold OK more");
		hints[n++] = ctx ? TR(HUNT_HINT_SHORT_DBM, "OK dBm  # more") : TR(HUNT_HINT_HOLD_SHORT_DBM, "OK dBm  Hold OK more");
	}
	const char *hint = hints[n - 1];	// the shortest, cut if even it doesn't fit
	for (int i = 0; i < n - 1; i++) {
		if (gfx_text_width(sf, hints[i]) <= w - 2) {
			hint = hints[i];
			break;
		}
	}
	ui_draw_bottom(&ui_st, hint);
}

static void step_by(const radio_view_t *v, int d)
{
	int s = v->hunt_step + d, last = HUNT_OFFSET_STEPS - 1;
	ui_svc_hunt(RHUNT_STEP, (uint8_t)(s < 0 ? 0 : s > last ? last : s));
}

static void harm_step(const radio_view_t *v, bool next)
{
	if (harm_count(v) < 2) {
		ui_toast(TR(HUNT_TOAST_NO_HARMONIC, "No harmonic this radio can hear"));
		return;
	}
	ui_svc_hunt(RHUNT_HARM, next ? 0 : RHUNT_HARM_PREV);
}

static void sound_next(const radio_view_t *v)
{
	ui_svc_hunt(RHUNT_AUDIO, (uint8_t)((v->hunt_audio + 1u) % HUNT_AUDIO_COUNT));
}

static void zero_toggle(const radio_view_t *v)
{
	ui_svc_hunt(RHUNT_ZERO, !v->hunt_zeroed);
	if (!v->hunt_zeroed)
		ui_svc_hunt(RHUNT_PEAK, 0);	// a new zero: the peak counts from here
}

static bool hunt_key(const input_event_t *ev)
{
	const radio_view_t *v = ui_view();
	bool press = ev->gesture == GESTURE_PRESS;
	if (!v->hunt) {
		if (ev->action == ACT_SELECT && press) {
			ui_svc_hunt(RHUNT_ON, 0);
			return true;
		}
		return false;
	}
	int dir = ev->action == ACT_NAV_UP ? 1 : ev->action == ACT_NAV_DOWN ? -1 :
		ev->action == ACT_ENC_STEP ? (ev->value > 0 ? 1 : -1) : 0;
	if (dir != 0 && (press || ev->gesture == GESTURE_REPEAT || ev->action == ACT_ENC_STEP)) {
		step_by(v, dir);
		return true;
	}
	if ((ev->action == ACT_NAV_LEFT || ev->action == ACT_NAV_RIGHT) && press) {
		harm_step(v, ev->action == ACT_NAV_RIGHT);
		return true;
	}
	switch (ev->action) {
	case ACT_SELECT:
		if (press)
			zero_toggle(v);
		else if (ev->gesture == GESTURE_LONG)
			ui_push(SCR_HUNT_OPT, 0);
		return press || ev->gesture == GESTURE_LONG;
	case ACT_CONTEXT:
		if (press)
			ui_push(SCR_HUNT_OPT, 0);
		return press;
	case ACT_DIGIT_1:
		if (press)
			sound_next(v);
		return press;
	case ACT_DIGIT_0:
		if (press)
			ui_svc_hunt(RHUNT_PEAK, 0);
		return press;
	default:
		return false;
	}
}

static void hunt_enter(void)
{
	drops_seen = ui_view()->hunt_harm_drops;
	ui_svc_hunt(RHUNT_ON, 0);
}

static void hunt_leave(void)
{
	ui_svc_hunt(RHUNT_OFF, 0);
}

void ui_hunt_tick(const radio_view_t *v)
{
	// The harmonic went out of band (RX past bands turned off): the hunt is back on the fox's frequency, say so
	if (v->hunt_harm_drops != drops_seen) {
		drops_seen = v->hunt_harm_drops;
		if (v->hunt)
			ui_toast(TR(HUNT_TOAST_HARM_DROPPED, "Harmonic out of band: back on the fox"));
	}
}

const ui_scr_def_t ui_hunt_screen = {
	.name = "hunt", .flags = SF_FIELD, .key = hunt_key, .draw = hunt_draw, .enter = hunt_enter, .leave = hunt_leave,
};

// ---- The options (# or long OK): every action that isn't Up / Down or OK, for a radio without the keys for them ----
enum { HO_HARM, HO_SOUND, HO_ZERO, HO_PEAK, HO_COUNT };

static uint16_t opt_count(void) { return HO_COUNT; }

static void opt_item(uint16_t i, ui_item_t *it)
{
	static const tr_id_t names[HO_COUNT] = { TRN(HUNT_ROW_HARMONIC, "Harmonic"), TRN(SET_ROW_SOUND, "Sound"),
		TRN(HUNT_ROW_RELATIVE, "Relative"), TRN(HUNT_ROW_PEAK, "Reset peak") };
	const radio_view_t *v = ui_view();
	str_copy(it->label, sizeof it->label, tr(names[i]));
	sbuf_t b;
	sb_init(&b, it->value, sizeof it->value);
	switch (i) {
	case HO_HARM:
		sb_harm(&b, v);
		if (harm_count(v) < 2)
			it->flags |= UI_ITEM_DIM;
		break;
	case HO_SOUND: sb_str(&b, tr(sound_names[v->hunt_audio < HUNT_AUDIO_COUNT ? v->hunt_audio : 0])); break;
	case HO_ZERO: sb_str(&b, v->hunt_zeroed ? TR(VALUE_ON, "On") : TR(VALUE_OFF, "Off")); break;
	default: break;
	}
}

static void opt_select(uint16_t i, bool hold)
{
	(void)hold;
	const radio_view_t *v = ui_view();
	if (!v->hunt)
		return;
	switch (i) {
	case HO_HARM: harm_step(v, true); break;
	case HO_SOUND: sound_next(v); break;
	case HO_ZERO: zero_toggle(v); break;
	case HO_PEAK: ui_svc_hunt(RHUNT_PEAK, 0); break;
	default: break;
	}
}

const ui_scr_def_t ui_hunt_opt_screen = {
	.name = "hunt-options", .flags = SF_LIST | SF_FIELD, .prefix = TRN(HUNT_TITLE_OPTIONS, "Hunt Options"),
	.hint = TRN(HUNT_HINT_OPTIONS, "OK change  Back"), .count = opt_count, .item = opt_item, .select = opt_select,
};
#endif
