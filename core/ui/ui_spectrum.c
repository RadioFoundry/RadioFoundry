// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Tools > Spectrum (CONFIG_SPECTRUM): a spectrum and a waterfall of a range, swept by the radio task
// (radio/spectrum.h), with keys after Karina's spectrum on the UV-K5, mapped to this keypad:
//   knob          marker                  Up / Down   range down / up by half the span
//   1 / 7         step up / down          2 / 8       points up / down
//   3 / 9         next / previous preset  4           speed (the settle time per point)
//   5             type the center (MHz, * the point; OK or # sets it, Back deletes)
//   6             filter 12.5 / 25 kHz    0           listen on / off (stop and play over the threshold)
//   * / #         threshold up / down     OK, PTT     to the VFO on the frequency played, else the marker
//   long OK       marker to the peak      SK1         blacklist the frequency played (else the marker's)
//   SK2           skip the frequency played; long SK2 clears the blacklist
//   Back          leave (the channel comes back)
// While the screen is open the receiver is the sweep's: no channel, no calls, no transmit.
#include "config.h"
#if CONFIG_SPECTRUM
#include <string.h>
#include "ui_nav.h"
#include "ui_spectrum.h"
#include "fmt.h"
#include "gfx.h"
#include "font.h"
#include "radio/spectrum.h"

#define W		160
#define Y_INFO		9
#define Y_GRAPH		18
#define H_GRAPH		48
#define Y_SCALE		(Y_GRAPH + H_GRAPH)
#define Y_WF		(Y_SCALE + 8)
#define WF_ROWS		(128 - Y_WF)
#define DBM_TOP		(-40)
#define DBM_BOTTOM	(-130)
#define WF_RANGE_DB	40	// the waterfall's colors span this far over the sweep's floor

static const uint32_t steps[] = { 5000, 6250, 10000, 12500, 25000, 50000, 100000, 250000, 500000, 1000000 };
static const uint8_t points_tab[] = { 16, 20, 32, 40, 80, 160 };	// each divides the 160 columns
static const uint8_t settle_tab[] = { 3, 5, 8, 12, 20 };
typedef struct {
	const char *name;
	uint32_t lo, hi;
} preset_t;
static const preset_t presets[] = {
	{ "2m", 144000000, 146000000 }, { "Rail", 151700000, 156000000 }, { "Sea", 156000000, 162025000 },
	{ "VHF", 136000000, 174000000 }, { "LPD", 433075000, 434775000 }, { "70cm", 430000000, 440000000 },
	{ "PMR", 446000000, 446200000 }, { "450", 450000000, 470000000 }, { "UHF", 400000000, 480000000 },
};
#define N(a)	(sizeof(a) / sizeof((a)[0]))

// Kept between visits
static bool inited;
static uint32_t center_hz;
static uint8_t step_i = 4, points_i = 4, settle_i = 1, preset_i = N(presets) - 1u;	// 3 first gives the first
static bool wide = true, listen = true;
static int16_t sq_dbm = -100;
static uint16_t marker;

// This visit
static bool held;
static uint8_t lvl[SPEC_POINTS_MAX];
static spec_state_t ss;
static uint32_t sweeps_seen;
static uint8_t wf[WF_ROWS][W / 2];	// 4 bits a pixel, the newest row first
static uint8_t wf_rows;
static char entry[12];
static bool entering;

static uint16_t points(void) { return points_tab[points_i]; }
static uint32_t step_hz(void) { return steps[step_i]; }
static uint32_t start_hz(void) { return center_hz - step_hz() * (points() / 2u); }
static uint32_t marker_hz(void) { return start_hz() + (uint32_t)marker * step_hz(); }

static void apply(void)
{
	if (marker >= points())
		marker = (uint16_t)(points() / 2u);
	spec_cfg_t c = {
		.start_hz = start_hz(), .step_hz = step_hz(), .points = points(), .settle_ms = settle_tab[settle_i],
		.bw = wide ? RADIO_BW_25K : RADIO_BW_12K5, .listen = listen, .sq_dbm = sq_dbm, .hold_ms = 1500,
	};
	spectrum_set(&c);
	memset(wf, 0, sizeof wf);
	wf_rows = 0;
	memset(lvl, 0, sizeof lvl);
	ui_dirty();
}

// The smallest step that covers lo..hi with the points in use
static void fit(uint32_t lo, uint32_t hi)
{
	uint32_t span = hi - lo;
	step_i = N(steps) - 1u;
	for (uint8_t i = 0; i < N(steps); i++) {
		if (steps[i] * points() >= span) {
			step_i = i;
			break;
		}
	}
	center_hz = lo + span / 2u;
	marker = (uint16_t)(points() / 2u);
}

static void sb_mhz(sbuf_t *b, uint32_t hz, int decimals)
{
	sb_u32(b, hz / 1000000u, 1);
	sb_chr(b, '.');
	uint32_t f = hz % 1000000u;
	uint32_t div = 100000u;
	for (int i = 0; i < decimals; i++, div /= 10u)
		sb_chr(b, (char)('0' + (f / div) % 10u));
}

static void sb_khz(sbuf_t *b, uint32_t hz)
{
	if (hz >= 1000000u) {
		sb_u32(b, hz / 1000000u, 1);
		if (hz % 1000000u) {
			sb_chr(b, '.');
			sb_u32(b, (hz % 1000000u) / 10000u, 2);
		}
		sb_chr(b, 'M');
		return;
	}
	sb_u32(b, hz / 1000u, 1);
	if (hz % 1000u) {
		sb_chr(b, '.');
		sb_u32(b, (hz % 1000u) / 10u, 2);
	}
	sb_chr(b, 'k');
}

static int dbm_y(int16_t dbm)
{
	if (dbm > DBM_TOP)
		dbm = DBM_TOP;
	if (dbm < DBM_BOTTOM)
		dbm = DBM_BOTTOM;
	return Y_GRAPH + H_GRAPH - 1 - (dbm - DBM_BOTTOM) * (H_GRAPH - 1) / (DBM_TOP - DBM_BOTTOM);
}

// The panel shows 16 colors a frame (gfx.h, bpp 4): the waterfall's 8 levels are also the graph's colors, so with the
// UI's own five and the grid and marker the screen stays within them
#define WF_LEVELS	8
#define C_BLACK		RGB565(0, 0, 0)
#define C_GRID		RGB565(48, 48, 48)
#define C_CYAN		RGB565(0, 210, 230)
#define C_YELLOW	RGB565(255, 220, 0)
#define C_ORANGE	RGB565(255, 120, 0)
#define C_RED		RGB565(255, 0, 0)
#define C_WHITE		RGB565(255, 255, 255)

static color_t wf_color(uint8_t i)
{
	static const color_t pal[WF_LEVELS] = {
		C_BLACK, RGB565(0, 0, 140), RGB565(0, 90, 255), C_CYAN, RGB565(0, 210, 0), C_YELLOW, C_ORANGE, C_RED,
	};
	return pal[i < WF_LEVELS ? i : WF_LEVELS - 1];
}

// The finished sweep as a waterfall row, colored from its own floor up
static void wf_push(void)
{
	uint16_t n = points();
	uint8_t floor = 255;
	for (uint16_t i = 0; i < n; i++)
		if (lvl[i] != SPEC_LVL_NONE && lvl[i] < floor)
			floor = lvl[i];
	memmove(wf[1], wf[0], sizeof wf - sizeof wf[0]);
	uint16_t cw = (uint16_t)(W / n);
	for (uint16_t x = 0; x < W; x++) {
		uint16_t i = (uint16_t)(x / cw);
		uint8_t c = 0;
		if (i < n && lvl[i] != SPEC_LVL_NONE) {
			int v = (lvl[i] - floor) * (WF_LEVELS - 1) / WF_RANGE_DB;
			c = (uint8_t)(v > WF_LEVELS - 1 ? WF_LEVELS - 1 : v);
		}
		uint8_t *p = &wf[0][x / 2u];
		*p = (x & 1u) ? (uint8_t)((*p & 0xF0u) | c) : (uint8_t)((*p & 0x0Fu) | (c << 4));
	}
	if (wf_rows < WF_ROWS)
		wf_rows++;
}

bool ui_spectrum_tick(void)
{
	if (!held)
		return false;
	spectrum_get(&ss, lvl, points());
	if (ss.sweeps != sweeps_seen) {
		wf_push();
		sweeps_seen = ss.sweeps;
		return true;
	}
	return ss.listen_hz != 0;
}

static void draw_header(void)
{
	char buf[40];
	sbuf_t b;
	sb_init(&b, buf, sizeof buf);
	uint32_t hz = ss.listen_hz != 0 ? ss.listen_hz : marker_hz();
	if (entering) {
		sb_str(&b, "F:");
		sb_str(&b, entry);
		sb_chr(&b, '_');
		gfx_text(&font_5x8, 0, 0, buf, ui_col.warn);
		return;
	}
	sb_mhz(&b, hz, 5);
	uint8_t l = ss.listen_hz != 0 ? (uint8_t)(ss.listen_dbm + 160) : (marker < points() ? lvl[marker] : 0);
	if (l != SPEC_LVL_NONE) {
		sb_chr(&b, ' ');
		sb_i32(&b, spec_lvl_dbm(l));
	}
	gfx_text(&font_5x8, 0, 0, buf, ss.listen_hz != 0 ? ui_col.rx : ui_col.fg);
	const char *tag = ss.listen_hz != 0 ? "RX" : !ss.running ? "--" : listen ? "SQ" : "SCAN";
	gfx_text(&font_5x8, W - gfx_text_width(&font_5x8, tag), 0, tag, ss.listen_hz != 0 ? ui_col.rx : ui_col.dim);
}

static void draw_info(void)
{
	char buf[40];
	sbuf_t b;
	sb_init(&b, buf, sizeof buf);
	if (ui_st.toast != NULL) {
		gfx_text(&font_5x8, 0, Y_INFO, ui_st.toast, ui_col.warn);
		return;
	}
	sb_khz(&b, step_hz());
	sb_chr(&b, 'x');
	sb_u32(&b, points(), 1);
	sb_str(&b, wide ? " W " : " N ");
	sb_str(&b, "SQ");
	sb_i32(&b, sq_dbm);
	sb_chr(&b, ' ');
	sb_u32(&b, settle_tab[settle_i], 1);
	sb_str(&b, "ms");
	if (spectrum_blacklist_count() != 0) {
		sb_str(&b, " B");
		sb_u32(&b, spectrum_blacklist_count(), 1);
	}
	gfx_text(&font_5x8, 0, Y_INFO, buf, ui_col.dim);
}

static void draw_graph(void)
{
	uint16_t n = points();
	int cw = W / n;
	gfx_fill(0, Y_GRAPH, W, H_GRAPH, C_BLACK);
	for (int d = -120; d <= -50; d += 10)	// a dotted line every 10 dB
		for (int x = 0; x < W; x += 4)
			gfx_pixel(x, dbm_y((int16_t)d), C_GRID);
	int sq_y = dbm_y(sq_dbm);
	for (uint16_t i = 0; i < n; i++) {
		if (lvl[i] == SPEC_LVL_NONE)
			continue;
		int y = dbm_y(spec_lvl_dbm(lvl[i]));
		gfx_fill(i * cw, y, cw > 2 ? cw - 1 : cw, Y_GRAPH + H_GRAPH - y, y <= sq_y ? C_YELLOW : C_CYAN);
	}
	for (int x = 0; x < W; x += 3)	// the threshold, dashed: red while listening is on
		gfx_hline(x, sq_y, 2, listen ? C_RED : C_GRID);
	int mx = marker * cw + cw / 2;
	gfx_vline(mx, Y_GRAPH, H_GRAPH, C_WHITE);
	if (ss.running && ss.pos < n)
		gfx_hline(ss.pos * cw, Y_GRAPH + H_GRAPH - 1, cw, C_ORANGE);
}

static void draw_scale(void)
{
	char buf[16];
	sbuf_t b;
	gfx_fill(0, Y_SCALE, W, 8, ui_col.bg);
	sb_init(&b, buf, sizeof buf);
	sb_mhz(&b, start_hz(), 3);
	gfx_text(&font_5x8, 0, Y_SCALE, buf, ui_col.dim);
	sb_init(&b, buf, sizeof buf);
	sb_mhz(&b, start_hz() + step_hz() * (points() - 1u), 3);
	gfx_text(&font_5x8, W - gfx_text_width(&font_5x8, buf), Y_SCALE, buf, ui_col.dim);
	sb_init(&b, buf, sizeof buf);		// the span between them
	sb_khz(&b, step_hz() * (points() - 1u));
	gfx_text(&font_5x8, (W - gfx_text_width(&font_5x8, buf)) / 2, Y_SCALE, buf, ui_col.dim);
}

static void draw_waterfall(void)
{
	for (int r = 0; r < WF_ROWS; r++) {
		int y = Y_WF + r;
		if (r >= wf_rows) {
			gfx_hline(0, y, W, C_BLACK);
			continue;
		}
		int x0 = 0;
		uint8_t c0 = wf[r][0] >> 4;
		for (int x = 1; x <= W; x++) {
			uint8_t c = x < W ? ((x & 1) ? (wf[r][x / 2] & 0x0Fu) : (wf[r][x / 2] >> 4)) : 0xFFu;
			if (c != c0) {
				gfx_hline(x0, y, x - x0, wf_color(c0));
				x0 = x;
				c0 = c;
			}
		}
	}
}

static void spectrum_draw(void)
{
	gfx_clear(ui_col.bg);
	draw_header();
	draw_info();
	draw_graph();
	draw_scale();
	draw_waterfall();
}

static void take(void)
{
	if (!inited) {
		inited = true;
		center_hz = ui_view()->ch.rx_hz != 0 ? ui_view()->ch.rx_hz : 145500000u;
		marker = (uint16_t)(points() / 2u);
	}
	sweeps_seen = 0;
	memset(&ss, 0, sizeof ss);
	apply();
	radio_req_spectrum(true);
	held = true;
}

static void release(void)
{
	if (held) {
		held = false;
		radio_req_spectrum(false);
	}
	entering = false;
}

static void spectrum_enter(void)
{
	take();
}

static void spectrum_leave(void)
{
	release();
}

// To the VFO on the frequency played, else the marker's (Karina's capture)
static void capture(void)
{
	uint32_t hz = ss.listen_hz != 0 ? ss.listen_hz : marker_hz();
	release();
	radio_req_vfo(true);
	radio_req_vfo_set(hz);
	ui_go_home();
}

static void entry_apply(void)
{
	entering = false;
	uint32_t mhz = 0, frac = 0, div = 1;
	bool point = false;
	for (const char *p = entry; *p; p++) {
		if (*p == '.') {
			point = true;
		} else if (!point) {
			mhz = mhz * 10u + (uint32_t)(*p - '0');
		} else if (div < 1000000u) {
			frac = frac * 10u + (uint32_t)(*p - '0');
			div *= 10u;
		}
	}
	uint32_t hz;
	if (!point && mhz >= 1000u) {	// no point: kHz (145500 = 145.500 MHz)
		hz = mhz * 1000u;
	} else {
		hz = mhz * 1000000u + frac * (1000000u / div);
	}
	if (hz < 100000000u || hz > 1000000000u) {
		ui_toast("Bad frequency");
		return;
	}
	center_hz = hz;
	marker = (uint16_t)(points() / 2u);
	apply();
}

static bool entry_key(const input_event_t *ev)
{
	size_t n = strlen(entry);
	if (ev->gesture != GESTURE_PRESS)
		return ev->action != ACT_PTT;
	if (ev->action >= ACT_DIGIT_0 && ev->action <= ACT_DIGIT_9) {
		if (n + 1u < sizeof entry)
			entry[n] = (char)('0' + ev->action - ACT_DIGIT_0), entry[n + 1u] = 0;
	} else if (ev->action == ACT_QUICK) {
		if (n + 1u < sizeof entry && strchr(entry, '.') == NULL)
			entry[n] = '.', entry[n + 1u] = 0;
	} else if (ev->action == ACT_SELECT || ev->action == ACT_CONTEXT) {
		entry_apply();
	} else if (ev->action == ACT_BACK) {
		if (n == 0)
			entering = false;
		else
			entry[n - 1u] = 0;
	}
	ui_dirty();
	return true;
}

static void peak(void)
{
	uint8_t best = 0;
	for (uint16_t i = 0; i < points(); i++) {
		if (lvl[i] > best) {
			best = lvl[i];
			marker = i;
		}
	}
}

bool ui_spectrum_key(const input_event_t *ev)
{
	if (!held)
		return false;
	if (ev->action == ACT_PTT) {
		if (ev->gesture == GESTURE_DOWN)
			capture();
		return true;
	}
	if (ev->action == ACT_MONITOR) {	// SK1: blacklist
		if (ev->gesture == GESTURE_DOWN) {
			uint32_t hz = ss.listen_hz != 0 ? ss.listen_hz : marker_hz();
			ui_toast(spectrum_blacklist(hz) ? "Blacklisted" : "Blacklist full");
			ui_dirty();
		}
		return true;
	}
	if (entering)
		return entry_key(ev);
	if (ev->action == ACT_ENC_STEP) {
		int m = (int)marker + ev->value;
		int n = points();
		marker = (uint16_t)(m < 0 ? 0 : m >= n ? n - 1 : m);
		ui_dirty();
		return true;
	}
	bool press = ev->gesture == GESTURE_PRESS;
	bool rep = press || ev->gesture == GESTURE_REPEAT;
	switch (ev->action) {
	case ACT_NAV_UP:
	case ACT_NAV_DOWN:
		if (!rep)
			return true;
		if (ev->action == ACT_NAV_UP)
			center_hz += step_hz() * (points() / 2u);
		else
			center_hz -= step_hz() * (points() / 2u);
		apply();
		return true;
	case ACT_AB:		// SK2: skip
		if (press) {
			spectrum_skip();
			ui_toast("Skip");
		}
		return true;
	case ACT_USER_2:	// long SK2: the blacklist cleared
		if (ev->gesture == GESTURE_LONG) {
			spectrum_blacklist_clear();
			ui_toast("Blacklist cleared");
		}
		return true;
	case ACT_SELECT:
		if (press)
			capture();
		else if (ev->gesture == GESTURE_LONG)
			peak();
		ui_dirty();
		return true;
	case ACT_QUICK:
	case ACT_CONTEXT:
		if (rep) {
			sq_dbm = (int16_t)(sq_dbm + (ev->action == ACT_QUICK ? 2 : -2));
			if (sq_dbm > -40)
				sq_dbm = -40;
			if (sq_dbm < -130)
				sq_dbm = -130;
			apply();
		}
		return ev->gesture != GESTURE_LONG || ev->action != ACT_QUICK;	// long *: the key lock
	default:
		break;
	}
	if (!press || ev->action < ACT_DIGIT_0 || ev->action > ACT_DIGIT_9)
		return false;
	switch (ev->action - ACT_DIGIT_0) {
	case 1: if (step_i + 1u < N(steps)) step_i++; break;
	case 7: if (step_i > 0) step_i--; break;
	case 2: if (points_i + 1u < N(points_tab)) points_i++; marker = (uint16_t)(points() / 2u); break;
	case 8: if (points_i > 0) points_i--; marker = (uint16_t)(points() / 2u); break;
	case 3:
	case 9:
		preset_i = (uint8_t)((preset_i + (ev->action == ACT_DIGIT_3 ? 1u : N(presets) - 1u)) % N(presets));
		fit(presets[preset_i].lo, presets[preset_i].hi);
		ui_toast(presets[preset_i].name);
		break;
	case 4: settle_i = (uint8_t)((settle_i + 1u) % N(settle_tab)); break;
	case 5:
		entering = true;
		entry[0] = 0;
		ui_dirty();
		return true;
	case 6: wide = !wide; break;
	case 0:
		listen = !listen;
		ui_toast(listen ? "Listen on" : "Listen off");
		break;
	default:
		return true;
	}
	apply();
	return true;
}

static bool spectrum_screen_key(const input_event_t *ev)
{
	return ui_spectrum_key(ev);
}

const ui_scr_def_t ui_spectrum_screen = {
	.name = "spectrum", .flags = 0, .key = spectrum_screen_key, .draw = spectrum_draw, .enter = spectrum_enter,
	.leave = spectrum_leave,
};
#endif
