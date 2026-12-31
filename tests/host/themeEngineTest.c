// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The theme interpreter (core/ui/theme/theme.c, docs/spec/theme.md 3) on a small test theme (data/theme_engine.toml) fitted
// for a 160x128 color display: shrink by font size, a split text's head and tail, a condition, a row's end and fill
// items, and wrapping size first. Each field is drawn in a color of its own, and the test finds where it landed
#include <stdio.h>
#include <string.h>
#include "ui/theme/theme.h"
#include "theme_cfg.h"
#include "ui/gfx.h"

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

#define W 160
#define H 128

// What the interpreter needs from the rest of the UI, as small as it can be
ui_colors_t ui_col;
static const char *texts[64];
static bool denied;

const font_t *ui_cell_font(uint8_t cell)
{
	static const font_t *const f[] = { &font_5x8, &font_6x12, &font_8x16, &font_12x24, FONT_LARGEST };
	return f[cell < 5 ? cell : 2];
}

const char *ui_wrap_line(const font_t *f, const char *t, int max_w, char *line, size_t cap)
{
	size_t n = 0, keep = 0;
	while (t[n] && n + 1 < cap) {
		if (t[n] == ' ') {
			char tmp[64];
			memcpy(tmp, t, n);
			tmp[n] = 0;
			if (gfx_text_width(f, tmp) > max_w)
				break;
			keep = n;
		}
		n++;
	}
	if (t[n] == 0) {
		char tmp[64];
		memcpy(tmp, t, n);
		tmp[n] = 0;
		if (gfx_text_width(f, tmp) <= max_w)
			keep = n;
	}
	if (keep == 0)
		keep = n;
	memcpy(line, t, keep);
	line[keep] = 0;
	return t[keep] == ' ' ? t + keep + 1 : t + keep;
}

void ui_fit_end(const font_t *f, const char *s, int max_w, char *out, size_t len)
{
	gfx_text_fit(f, s, max_w, out, len);
}

void ui_draw_meter(int x, int y, int w, int h, int16_t dbm) { (void)x; (void)y; (void)w; (void)h; (void)dbm; }

// Each field in its own color token, so its pixels say where it is
static const uint8_t tones[64] = {
	[THEME_F_CH_NAME] = THEME_C_TX, [THEME_F_TALK] = THEME_C_RX, [THEME_F_DENY_REASON] = THEME_C_WARN,
	[THEME_F_ZONE_RIGHT] = THEME_C_FOCUS, [THEME_F_ZONE_LEFT] = THEME_C_PRIV, [THEME_F_ACT_TEXT] = THEME_C_IDLE,
};

uint8_t theme_field(uint8_t id, sbuf_t *b, const theme_ctx_t *c)
{
	(void)c;
	if (id < 64 && texts[id] != NULL)
		sb_str(b, texts[id]);
	return id < 64 ? tones[id] : 0;
}

int32_t theme_value(uint8_t id, const theme_ctx_t *c) { (void)id; (void)c; return 0; }
bool theme_list(uint8_t src, int i, sbuf_t *b, const theme_ctx_t *c, uint8_t *tone, bool *dot)
{
	(void)src; (void)i; (void)b; (void)c; (void)tone; (void)dot;
	return false;
}
uint32_t theme_flags(const radio_view_t *v, const ui_state_t *s)
{
	(void)v; (void)s;
	return denied ? 1u << THEME_P_DENIED : 0;
}

static void d_init(void) {}
static void d_flush(const void *fb, uint16_t y0, uint16_t y1) { (void)fb; (void)y0; (void)y1; }
static void d_backlight(uint8_t p) { (void)p; }
static const hal_display_t disp = { .width = W, .height = H, .bpp = 16, .init = d_init, .flush = d_flush,
	.set_backlight = d_backlight };

// The box a color's pixels take between rows y0 and y1; w 0 where there are none
typedef struct { int x, y, w, h; } box_t;
static box_t ink(uint8_t token, int y0, int y1)
{
	color_t c = ((const color_t *)&ui_col)[token];
	int x0 = W, x1 = -1, ya = H, yb = -1;
	for (int y = y0; y < y1; y++)
		for (int x = 0; x < W; x++)
			if (gfx_get_pixel(x, y) == c) {
				x0 = x < x0 ? x : x0;
				x1 = x > x1 ? x : x1;
				ya = y < ya ? y : ya;
				yb = y > yb ? y : yb;
			}
	return x1 < 0 ? (box_t){ 0, 0, 0, 0 } : (box_t){ x0, ya, x1 - x0 + 1, yb - ya + 1 };
}

static void draw(void)
{
	static radio_view_t v;
	static ui_state_t s;
	gfx_clear(ui_col.bg);
	theme_draw(THEME_S_MAIN, &v, &s, 0, H);
}

int main(void)
{
	CHECK(gfx_init(&disp));
	color_t *col = (color_t *)&ui_col;
	for (unsigned i = 0; i < sizeof ui_col / sizeof(color_t); i++)
		col[i] = (color_t)(0x0841u * (i + 1));	// all different, none black
	ui_col.bg = 0;
	theme_select(0);

	// Shrink: a short name in the large role (12x24 on this display), a long one a size down, not cut
	texts[THEME_F_CH_NAME] = "Valley rpt";
	draw();
	box_t a = ink(THEME_C_TX, 0, H);
	CHECK(a.w > 0 && a.h > 16 && a.h <= 24);	// 12x24 glyphs
	texts[THEME_F_CH_NAME] = "Metro DMR Wide 2";	// 16 x 12 px is too wide for 160
	draw();
	a = ink(THEME_C_TX, 0, H);
	CHECK(a.w > 0 && a.h <= 16 && a.w > 100);	// 8x16, whole

	// A split text: whole on one line where it fits, else the head and the tail on the line under it
	texts[THEME_F_TALK] = TEXT_ALT_OPEN "TG 91 World" TEXT_ALT_NEXT "TG 91" TEXT_BREAK "World" TEXT_ALT_CLOSE;
	draw();
	box_t t = ink(THEME_C_RX, 0, H);
	CHECK(t.w > 0 && t.h <= 16);	// one line
	texts[THEME_F_TALK] = TEXT_ALT_OPEN "TG 31266 Michigan Statewide" TEXT_ALT_NEXT "TG 31266" TEXT_BREAK
		"Michigan Statewide" TEXT_ALT_CLOSE;
	draw();
	t = ink(THEME_C_RX, 0, H);
	CHECK(t.h > 16);	// two lines: the head, the tail under it

	// A condition: the reason shows only while PTT is refused
	texts[THEME_F_DENY_REASON] = "TX time-out";
	draw();
	CHECK(ink(THEME_C_WARN, 0, H).w == 0);
	denied = true;
	draw();
	CHECK(ink(THEME_C_WARN, 0, H).w > 0);
	denied = false;

	// A row: the end item against the right edge, the fill item from the left, the same line
	texts[THEME_F_ZONE_RIGHT] = "1/16";
	texts[THEME_F_ZONE_LEFT] = "Local repeaters";
	draw();
	box_t r = ink(THEME_C_FOCUS, 0, H), l = ink(THEME_C_PRIV, 0, H);
	CHECK(r.w > 0 && r.x + r.w >= W - 2);
	CHECK(l.w > 0 && l.x <= 2 && l.x + l.w + 4 <= r.x);	// from the left (a glyph's blank edge), a cell before the end item
	CHECK(l.y <= r.y + r.h && r.y <= l.y + l.h);

	// Size first: a text too long for one line a size down takes two lines at most a size down, not one line smaller
	texts[THEME_F_ACT_TEXT] = "Heard: Huge network, site 83";
	draw();
	box_t w = ink(THEME_C_IDLE, 0, H);
	CHECK(w.w > 0 && w.h > 12);	// two lines (of 8x16 or 6x12), not one of 5x8
	CHECK(w.y + w.h <= H);

	// A wrapped text in forms, its longest fitting: drawn as that form alone, no marker, no second form after it
	texts[THEME_F_ACT_TEXT] = TEXT_ALT_OPEN "Heard: Huge network, site 83" TEXT_ALT_NEXT "Heard: net 0" TEXT_ALT_CLOSE;
	draw();
	box_t alt = ink(THEME_C_IDLE, 0, H);
	CHECK(alt.x == w.x && alt.y == w.y && alt.w == w.w && alt.h == w.h);

	// A longest form too long even for two lines: the next form, whole on one line, at the size it had room for
	texts[THEME_F_ACT_TEXT] = TEXT_ALT_OPEN "Heard: a huge network with a far too long name, site 83" TEXT_ALT_NEXT
		"Heard: net 0" TEXT_ALT_CLOSE;
	draw();
	alt = ink(THEME_C_IDLE, 0, H);
	CHECK(alt.w > 0 && alt.h <= 16 && alt.w <= W);	// one line, of 8x16 at most

	printf(fails ? "# FAILED themeEngineTest: %d\n" : "# PASSED themeEngineTest\n", fails);
	return fails != 0;
}
