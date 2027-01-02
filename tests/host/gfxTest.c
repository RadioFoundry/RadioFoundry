// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// UI drawing on the host: text helpers, row-change flushing, and Home / quick settings rendered at each display
// class (160x120 and 160x128 color, 128x64 mono, 240x320 layout only), written to out/*.ppm for a theme. The 16-color
// frame buffer (bpp 4: palette, reuse, nearest color, captures) and anti-aliased text.
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include "board.h"
#include "ui/gfx.h"
#include "ui/fmt.h"
#include "ui/theme/theme.h"
#include "theme_cfg.h"
#include "ui/ui_screens.h"
#include "ui/ui_svc.h"
#include "ui/i18n.h"
#include "ui/cjk_font.h"

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

static int flushes, flushed_rows, rests;
static int band_max, band_misaligned;	// the tallest band sent, bands that end off a GFX_SEND_ROWS boundary
static void d_rest(void) { rests++; }
static void note_band(uint16_t y0, uint16_t y1, uint16_t h)
{
	if (y1 - y0 > band_max)
		band_max = y1 - y0;
	if (y1 % GFX_SEND_ROWS != 0 && y1 != h)
		band_misaligned++;
}
static void d_init(void) {}
static void d_flush(const void *fb, uint16_t y0, uint16_t y1) { (void)fb; flushes++; flushed_rows += y1 - y0; note_band(y0, y1, 120); }
static uint16_t sent_pal[16];
static void d_flush_indexed(const void *fb, const uint16_t *pal, uint16_t y0, uint16_t y1)
{
	(void)fb;
	memcpy(sent_pal, pal, sizeof sent_pal);
	flushes++;
	flushed_rows += y1 - y0;
}
static void d_backlight(uint8_t p) { (void)p; }
static hal_display_t disp = { .width = 160, .height = 120, .bpp = 16, .init = d_init, .flush = d_flush, .set_backlight = d_backlight };

static const band_t bands[] = { { 136000000, 174000000, true }, { 400000000, 480000000, true } };
static const char *const power_names[] = { "50mW", "250mW", "500mW", "750mW", "1W", "2W", "3W", "4W", "5W" };
const board_t board = {
	.name = "Test radio", .bands = bands, .band_count = 2, .power_count = 9, .power_names = power_names,
	.power_default = 4, .display = &disp,
};

static int lit_pixels(void)
{
	int n = 0;
	color_t bg = gfx_get_pixel(0, gfx_height() - 1);
	for (int y = 0; y < gfx_height(); y++)
		for (int x = 0; x < gfx_width(); x++)
			n += gfx_get_pixel(x, y) != bg;
	return n;
}

static void save(const char *name)
{
	char path[128];
	snprintf(path, sizeof path, "out/%s.ppm", name);
	FILE *f = fopen(path, "wb");
	if (f == NULL)
		return;
	int w = gfx_width(), h = gfx_height();
	fprintf(f, "P6\n%d %d\n255\n", w, h);
	for (int y = 0; y < h; y++) {
		for (int x = 0; x < w; x++) {
			color_t c = gfx_get_pixel(x, y);
			unsigned char rgb[3];
			if (gfx_bpp() == 1) {
				rgb[0] = rgb[1] = rgb[2] = c ? 20 : 200;
			} else {
				rgb[0] = (unsigned char)(((c >> 11) & 31) * 255 / 31);
				rgb[1] = (unsigned char)(((c >> 5) & 63) * 255 / 63);
				rgb[2] = (unsigned char)((c & 31) * 255 / 31);
			}
			fwrite(rgb, 1, 3, f);
		}
	}
	fclose(f);
}

static void base_view(radio_view_t *v)
{
	memset(v, 0, sizeof *v);
	v->state = RS_IDLE;
	v->zone_pos = 11;
	v->zone_size = 16;
	v->channel_number = 12;
	strcpy(v->zone_name, "Simplex");
	strcpy(v->ch.name, "2M CALLING FREQ");
	v->ch.rx_hz = v->ch.tx_hz = 146520000;
	v->ch.mode = RADIO_MODE_FM;
	v->ch.bw = RADIO_BW_25K;
	v->ch.tx_tone.type = TONE_CTCSS;
	v->ch.tx_tone.value = 1000;
	v->ch.power = CODEPLUG_POWER_DEFAULT;
	v->power = 4;
	v->squelch = 5;
	v->rssi_dbm = -112;
	v->last_rx_ms = 1000;
	v->tot_s = 180;
	v->vfo_step_hz = 12500;
}

static void render_set(const char *cls)
{
	radio_view_t v;
	ui_state_t s;
	char name[64];
	memset(&s, 0, sizeof s);
	s.now_ms = 1000 + 14 * 60000;
	s.battery_pct = 84;
	s.brightness = 100;

	base_view(&v);
	ui_draw_home(&v, &s);
	snprintf(name, sizeof name, "%s_home_idle", cls); save(name);

	v.state = RS_RX; v.rssi_dbm = -71;
	ui_draw_home(&v, &s);
	snprintf(name, sizeof name, "%s_home_rx", cls); save(name);

	v.state = RS_TX; v.tx_elapsed_ms = 7400; v.power = 7;
	ui_draw_home(&v, &s);
	snprintf(name, sizeof name, "%s_home_tx", cls); save(name);

	v.state = RS_TX_DENIED; v.tx_deny = TXDENY_BAND;
	ui_draw_home(&v, &s);
	snprintf(name, sizeof name, "%s_home_denied", cls); save(name);

	base_view(&v);
	v.vfo = true; v.ch.rx_hz = v.ch.tx_hz = 446006250; strcpy(v.ch.name, "VFO"); v.ch.tx_tone.type = TONE_DCS_INV;
	v.ch.tx_tone.value = 023; v.ch.bw = RADIO_BW_12K5;
	ui_draw_home(&v, &s);
	snprintf(name, sizeof name, "%s_home_vfo", cls); save(name);

	s.entry = true; strcpy(s.entry_digits, "4460"); s.entry_len = 4;
	ui_draw_home(&v, &s);
	snprintf(name, sizeof name, "%s_home_entry", cls); save(name);
	s.entry = false; s.entry_len = 0;

	base_view(&v);
	s.toast = "Menu: coming soon";
	ui_draw_home(&v, &s);
	snprintf(name, sizeof name, "%s_home_toast", cls); save(name);
	s.toast = NULL;

	// Charging: a bolt inside the battery in place of the level, so the status bar changes
	ui_draw_home(&v, &s);
	int lit_off = lit_pixels(), lit_on;
	s.charging = true;
	ui_draw_home(&v, &s);
	lit_on = lit_pixels();
	CHECK(lit_on != lit_off);
	snprintf(name, sizeof name, "%s_home_charging", cls); save(name);
	s.charging = false;

	s.quick_focus = QT_SQUELCH; s.quick_edit = true;
	ui_draw_quick(&v, &s);
	snprintf(name, sizeof name, "%s_quick", cls); save(name);

	// DMR: Home idle with the talk target and last heard, reply window, no codec, Receiving, Transmitting, refused
	base_view(&v);
	strcpy(v.zone_name, "Local repeaters");
	strcpy(v.ch.name, "COUNTY DMR");
	v.channel_number = 3;
	v.ch.mode = RADIO_MODE_DMR;
	v.ch.rx_hz = 453625000; v.ch.tx_hz = 453625000;
	v.ch.color_code = 2; v.ch.timeslot = 1;
	v.ch.tx_tone.type = TONE_NONE;
	v.dmr.active = true; v.dmr.codec = true; v.dmr.cc = v.dmr.rx_cc = 2; v.dmr.ts = 1; v.dmr.own_id = 9996543;
	v.dmr.target_id = 201; strcpy(v.dmr.target_name, "Main Ops");
	v.dmr.last.src = 9991234; strcpy(v.dmr.last.src_name, "Joe"); v.dmr.last.dst = 91; v.dmr.last.group = true;
	v.dmr.last_ms = s.now_ms - 120000;
	ui_draw_home(&v, &s);
	snprintf(name, sizeof name, "%s_dmr_home", cls); save(name);
	v.dmr.reply_active = true; v.dmr.reply_s = 8; v.dmr.target_id = 91; v.dmr.target_name[0] = 0;
	ui_draw_home(&v, &s);
	snprintf(name, sizeof name, "%s_dmr_reply", cls); save(name);
	v.dmr.reply_active = false; v.dmr.target_id = 201; strcpy(v.dmr.target_name, "Main Ops");
	v.dmr.codec = false;
	ui_draw_home(&v, &s);
	snprintf(name, sizeof name, "%s_dmr_nocodec", cls); save(name);
	v.state = RS_RX; v.dmr.state = RDMR_RX; v.dmr.rssi_dbm = -71;
	v.dmr.call.src = 9991234; strcpy(v.dmr.call.src_name, "JOE SMITH"); v.dmr.call.dst = 201; v.dmr.call.group = true;
	strcpy(v.dmr.call.dst_name, "Main Ops");
	strcpy(v.dmr.alias, "Joe - Boston, MA");
	ui_draw_home(&v, &s);
	snprintf(name, sizeof name, "%s_dmr_rx_nocodec", cls); save(name);
	v.dmr.codec = true;
	ui_draw_home(&v, &s);
	snprintf(name, sizeof name, "%s_dmr_rx", cls); save(name);
	v.dmr.state = RDMR_RX_OTHER; v.dmr.call.dst = 3100; v.dmr.call.dst_name[0] = 0; v.dmr.call.src_name[0] = 0;
	v.dmr.alias[0] = 0;
	ui_draw_home(&v, &s);
	snprintf(name, sizeof name, "%s_dmr_rx_other", cls); save(name);
	v.state = RS_TX; v.dmr.state = RDMR_TX; v.tx_elapsed_ms = 7400;
	ui_draw_home(&v, &s);
	snprintf(name, sizeof name, "%s_dmr_tx", cls); save(name);
	v.dmr.state = RDMR_TX_WAIT; v.dmr.rmo = true;
	ui_draw_home(&v, &s);
	snprintf(name, sizeof name, "%s_dmr_tx_wake", cls); save(name);
	v.dmr.state = RDMR_TX_PERMIT;	// admitted: the talk permit before keying
	ui_draw_home(&v, &s);
	snprintf(name, sizeof name, "%s_dmr_tx_admitted", cls); save(name);
	v.dmr.rmo = false;
	v.state = RS_TX_DENIED; v.tx_deny = TXDENY_NO_CODEC;
	ui_draw_home(&v, &s);
	snprintf(name, sizeof name, "%s_dmr_denied", cls); save(name);
	v.tx_deny = TXDENY_BUSY;
	ui_draw_home(&v, &s);
	snprintf(name, sizeof name, "%s_dmr_busy", cls); save(name);

	// Hotspot screen
	hotspot_view_t h;
	memset(&h, 0, sizeof h);
	h.running = true; h.rx_hz = h.tx_hz = 438800000; h.cc = 1; h.src = 9996543; h.dst = 91; h.group = true;
	h.from_net = true; h.transmitting = true;
	base_view(&v);
	v.hotspot = true;
	ui_draw_hotspot(&v, &h, &s);
	snprintf(name, sizeof name, "%s_hotspot", cls); save(name);
	h.transmitting = false; h.tx_hz = 433800000;
	ui_draw_hotspot(&v, &h, &s);
	snprintf(name, sizeof name, "%s_hotspot_split", cls); save(name);

	// Temporary tone and bandwidth: dots on Home, the Tone editor (TX only) and the tiles
	base_view(&v);
	v.ch.bw = RADIO_BW_12K5;
	v.ch.rx_tone = v.ch.tx_tone;
	v.temp = RADIO_TEMP_BW | RADIO_TEMP_TX_TONE | RADIO_TEMP_RX_TONE;
	v.temporary = true;
	ui_draw_home(&v, &s);
	snprintf(name, sizeof name, "%s_home_temp", cls); save(name);
	char label[20], value[16];
	CHECK(ui_quick_tile(QT_BANDWIDTH, &v, &s, label, sizeof label, value, sizeof value));
	CHECK(strcmp(label, "8Width") == 0 && strcmp(value, GLYPH_DOT "12.5k") == 0);
	s.quick_edit = false;
	CHECK(ui_quick_tile(QT_TONE, &v, &s, label, sizeof label, value, sizeof value));
	CHECK(strcmp(label, "3Tone") == 0 && strcmp(value, GLYPH_DOT "100.0") == 0);
	v.ch.rx_tone.type = TONE_NONE;
	CHECK(ui_quick_tile(QT_TONE, &v, &s, label, sizeof label, value, sizeof value));
	CHECK(strcmp(value, GLYPH_DOT "T100.0") == 0);
	// TX and RX differ: both, as on Home; RX only: marked R
	v.ch.rx_tone.type = TONE_CTCSS; v.ch.rx_tone.value = 670;
	CHECK(ui_quick_tile(QT_TONE, &v, &s, label, sizeof label, value, sizeof value));
	CHECK(strcmp(value, GLYPH_DOT "T100.0 R67.0") == 0);
	v.ch.tx_tone.type = TONE_DCS_INV; v.ch.tx_tone.value = 0754;
	v.ch.rx_tone.type = TONE_DCS; v.ch.rx_tone.value = 023;
	CHECK(ui_quick_tile(QT_TONE, &v, &s, label, sizeof label, value, sizeof value));
	CHECK(strcmp(value, GLYPH_DOT "TD754I RD023N") == 0);	// the longest: fits the grid's buffer
#if CONFIG_DMR_TRUNK
	// A trunked channel's system sets the slot and color code; its fallback channel is a conventional one
	{
		radio_view_t t = v;
		t.t3.sys = 1;
		CHECK(ui_quick_trunked(&t));
		t.t3.fallback = 1;
		CHECK(!ui_quick_trunked(&t));
		t.t3.on = true;
		CHECK(ui_quick_trunked(&t));
	}
#endif
	s.quick_focus = 0;
	ui_draw_quick(&v, &s);
	snprintf(name, sizeof name, "%s_quick_tone_split", cls); save(name);
	v.ch.tx_tone.type = TONE_NONE;
	CHECK(ui_quick_tile(QT_TONE, &v, &s, label, sizeof label, value, sizeof value));
	CHECK(strcmp(value, GLYPH_DOT "RD023N") == 0);
	v.ch.tx_tone.type = TONE_CTCSS; v.ch.tx_tone.value = 1000;
	v.ch.rx_tone.type = TONE_NONE;
	s.quick_focus = QT_TONE; s.quick_edit = true; s.tone_target = RADIO_TONE_TX;
	s.tone_edit.type = TONE_DCS_INV; s.tone_edit.value = 0754;
	CHECK(ui_quick_tile(QT_TONE, &v, &s, label, sizeof label, value, sizeof value));
	CHECK(strcmp(label, "3Tone TX") == 0 && strcmp(value, "D754I") == 0);
	ui_draw_quick(&v, &s);
	snprintf(name, sizeof name, "%s_quick_tone", cls); save(name);
	s.quick_edit = false;
	v.ch.mode = RADIO_MODE_DMR;
	CHECK(!ui_quick_tile(QT_TONE, &v, &s, label, sizeof label, value, sizeof value));
	// On DMR the same positions hold the DMR tiles (information-architecture.md 5): 3 color code, 8 talk target
	CHECK(ui_quick_kind(2, &v) == QT_CC && ui_quick_kind(7, &v) == QT_TALK_TO);
	CHECK(ui_quick_tile(7, &v, &s, label, sizeof label, value, sizeof value) && strncmp(label, "8" TEXT_ALT_OPEN "Talk to", 9) == 0);

	// Layout sanity: the hint row at the bottom, and the theme's table fitted with this layout's fonts (tools/theme.py
	// mirrors ui_layout_init's display classes)
	const ui_layout_t *L = &ui_layout;
	CHECK(L->hint_y + L->small->h == gfx_height());
	// The theme's hint role is the layout's; its content roles in order of size, as tools/theme.py fits them to the
	// display's worst-case text
	CHECK(theme_role_font(THEME_R_HINT) == L->small && theme_role_font(THEME_R_SMALL)->h >= L->small->h &&
	      theme_role_font(THEME_R_LARGE)->h >= theme_role_font(THEME_R_MEDIUM)->h &&
	      theme_role_font(THEME_R_MEDIUM)->h >= theme_role_font(THEME_R_SMALL)->h);
	// P5: the channel name and the talk target are the two largest text items
	CHECK(L->large->h >= L->medium->h && L->medium->h >= L->small->h);
}

#define C(i)	RGB565((i) * 15, 255 - (i) * 15, (i) * 7)	// 17 distinct colors

static void test_indexed(void)
{
	hal_display_t d = disp;
	d.width = 160; d.height = 120; d.bpp = 4;
	d.inset_top = d.inset_bottom = d.inset_left = d.inset_right = 0;
	d.flush_indexed = NULL;
	CHECK(!gfx_init(&d));		// bpp 4 needs flush_indexed
	d.flush_indexed = d_flush_indexed;
	CHECK(gfx_init(&d) && gfx_bpp() == 4);

	const color_t red = RGB565(255, 0, 0), green = RGB565(0, 255, 0), blue = RGB565(0, 0, 255);
	gfx_clear(red);
	gfx_fill(10, 10, 5, 5, green);
	gfx_pixel(11, 20, blue);	// odd column: the low nibble
	CHECK(gfx_get_pixel(0, 0) == red && gfx_get_pixel(12, 12) == green && gfx_get_pixel(11, 20) == blue);
	CHECK(gfx_get_pixel(10, 20) == red && gfx_get_pixel(12, 20) == red);
	// A capture reads RGB565, little endian
	uint8_t px[4];
	gfx_read_rgb565((20u * 160u + 10u) * 2u, px, 4);
	CHECK(px[0] == (red & 0xFF) && px[1] == (red >> 8) && px[2] == (blue & 0xFF) && px[3] == (blue >> 8));
	gfx_read_rgb565(160u * 120u * 2u, px, 1);
	CHECK(px[0] == 0);		// past the frame
	// A capture at the panel's depth: the frame buffer's nibbles (high first) index the palette
	const uint8_t *fbb = gfx_framebuffer();
	CHECK(gfx_palette((uint8_t)(fbb[20 * 80 + 5] & 0x0F)) == blue && gfx_palette((uint8_t)(fbb[20 * 80 + 5] >> 4)) == red);
	CHECK(gfx_palette((uint8_t)(fbb[12 * 80 + 6] >> 4)) == green && gfx_palette(15) == 0);	// 15: not set
	flushes = flushed_rows = 0;
	gfx_flush();
	CHECK(flushed_rows == 120 && sent_pal[0] == red);

	// Past 16 colors on the screen a color gets the nearest one already there
	gfx_clear(C(0));
	for (int i = 1; i < 16; i++)
		gfx_pixel(i, 0, C(i));
	gfx_pixel(20, 0, C(16));
	CHECK(gfx_get_pixel(15, 0) == C(15) && gfx_get_pixel(20, 0) == C(15));
	gfx_flush();
	// After a clear the entries are free again: new colors are exact, and the rows go out again even where their
	// indexes didn't change (an entry now stands for another color)
	gfx_clear(C(0));
	gfx_pixel(1, 0, red);
	CHECK(gfx_get_pixel(1, 0) == red);
	flushes = flushed_rows = 0;
	gfx_flush();
	CHECK(flushed_rows == 120);
	flushes = flushed_rows = 0;
	gfx_flush();
	CHECK(flushed_rows == 0);

	// Anti-aliased edges never take the last free entries: with 12 colors on the screen the edges reuse them, and a
	// 13th solid color is still exact
	const font_t *f = &font_8x16;
	CHECK(f->bpp == 2);		// host builds have CONFIG_FONT_AA
	gfx_clear(C(0));
	for (int i = 1; i < 12; i++)
		gfx_pixel(150 + (i & 7), 100 + i / 8, C(i));
	gfx_text(f, 0, 0, "Wg@", RGB565(255, 255, 255));
	bool own = true;
	for (int y = 0; y < f->h; y++)
		for (int x = 0; x < 3 * f->w; x++) {
			color_t c = gfx_get_pixel(x, y);
			bool known = c == RGB565(255, 255, 255);
			for (int i = 0; i < 12; i++)
				known = known || c == C(i);
			own = own && known;
		}
	CHECK(own);
	gfx_pixel(140, 110, red);
	CHECK(gfx_get_pixel(140, 110) == red);
	gfx_init(&disp);
}

// A frame buffer of the safe area only (hal_display_t fb_safe_area): the same screens as with the whole panel's, to the
// pixel, on the panel (what flush_indexed and fill_insets sent) and in the RGB565 and the packed captures, and a copy
// elsewhere that takes only the rows marked for it (the web control's) stays whole; the insets are black whatever the
// background, painted with the first frame and after gfx_invalidate. An odd left inset puts the
// safe area's pixels in the other nibble of the panel's bytes
#define SA_W	160
#define SA_H	120
static color_t panel_img[SA_H][SA_W];
static const hal_display_t *panel_d;
static int inset_fills;
static void sa_flush(const void *fb, const uint16_t *pal, uint16_t y0, uint16_t y1)
{
	const hal_display_t *d = panel_d;
	int x0 = d->fb_safe_area ? d->inset_left : 0, yo = d->fb_safe_area ? d->inset_top : 0;
	int w = d->fb_safe_area ? d->width - d->inset_left - d->inset_right : d->width, stride = (w + 1) / 2;
	for (int y = y0; y < y1; y++)
		for (int x = 0; x < w; x++)
			panel_img[yo + y][x0 + x] = pal[(((const uint8_t *)fb)[y * stride + x / 2] >> ((x & 1) ? 0 : 4)) & 15];
}
static void sa_fill_insets(uint16_t c)
{
	const hal_display_t *d = panel_d;
	inset_fills++;
	for (int y = 0; y < SA_H; y++)
		for (int x = 0; x < SA_W; x++)
			if (x < d->inset_left || x >= SA_W - d->inset_right || y < d->inset_top || y >= SA_H - d->inset_bottom)
				panel_img[y][x] = c;
}

#define SA_STEPS	4
typedef struct {
	color_t panel[SA_H][SA_W];
	uint8_t rgb[SA_W * SA_H * 2];
	uint8_t packed[SA_W / 2 * SA_H];
	bool copy_whole;	// the copy, given the rows marked for it, equals the packed capture
	int fills;
} sa_shot_t;
static sa_shot_t sa_shots[2][SA_STEPS];
static uint8_t sa_copy[SA_W / 2 * SA_H];

static void sa_take(sa_shot_t *t)
{
	memcpy(t->panel, panel_img, sizeof panel_img);
	gfx_read_rgb565(0, t->rgb, sizeof t->rgb);
	gfx_read_packed(0, t->packed, sizeof t->packed);
	t->copy_whole = true;
#if CONFIG_NET_WEBCTL
	for (int y = gfx_row_next(0); y >= 0; y = gfx_row_next(y + 1))
		gfx_read_packed((uint32_t)y * (SA_W / 2), sa_copy + y * (SA_W / 2), SA_W / 2);
	gfx_rows_take(0, SA_H - 1);
	t->copy_whole = memcmp(sa_copy, t->packed, sizeof sa_copy) == 0;
#endif
	t->fills = inset_fills;
}

static void test_safe_area(void)
{
	static hal_display_t sd;	// gfx keeps the pointer
	for (int safe = 0; safe < 2; safe++) {
		sd = disp;
		sd.width = SA_W; sd.height = SA_H; sd.bpp = 4;
		sd.inset_left = 5; sd.inset_right = 4; sd.inset_top = 3; sd.inset_bottom = 2;
		sd.flush_indexed = sa_flush;
		sd.fb_safe_area = safe;
		sd.fill_insets = sa_fill_insets;
		panel_d = &sd;
		inset_fills = 0;
		memset(panel_img, 0, sizeof panel_img);
		memset(sa_copy, 0xEE, sizeof sa_copy);
		CHECK(gfx_init(&sd) && gfx_width() == 151 && gfx_height() == 115);
		gfx_fb_rect_t r;
		gfx_fb_rect(&r);
		CHECK(safe ? r.safe_area && r.x == 5 && r.y == 3 && r.w == 151 && r.h == 115 && r.stride == 76 :
			     !r.safe_area && r.x == 0 && r.y == 0 && r.w == 160 && r.h == 120 && r.stride == 80);
		ui_layout_init();
		radio_view_t v;
		ui_state_t st;
		memset(&st, 0, sizeof st);
		st.battery_pct = 84; st.brightness = 100; st.now_ms = 5000;
		base_view(&v);
		// 1: a whole screen, the first frame
		ui_draw_home(&v, &st);
		gfx_flush();
		sa_take(&sa_shots[safe][0]);
		// 2: a change to part of it
		v.state = RS_TX; v.tx_elapsed_ms = 7400; v.power = 7;
		ui_draw_home(&v, &st);
		gfx_flush();
		sa_take(&sa_shots[safe][1]);
		// 3: another background, drawing reaching for the edges (clipped to the safe area)
		gfx_clear(RGB565(0, 64, 128));
		gfx_fill(-10, -10, 400, 4, RGB565(255, 255, 0));
		gfx_text(&font_8x16, -3, 50, "EDGE TEXT WIDER THAN THE SCREEN", RGB565(255, 255, 255));
		gfx_pixel(150, 114, RGB565(255, 0, 0));
		gfx_pixel(151, 114, RGB565(0, 255, 0));	// outside: nothing
		gfx_flush();
		sa_take(&sa_shots[safe][2]);
		// 4: a narrow band changed on the same background
		gfx_fill(0, 90, 151, 1, RGB565(255, 0, 255));
		gfx_fill(0, 95, 151, 2, RGB565(0, 255, 255));
		gfx_flush();
		sa_take(&sa_shots[safe][3]);
	}
	for (int k = 0; k < SA_STEPS; k++) {
		const sa_shot_t *a = &sa_shots[0][k], *b = &sa_shots[1][k];
		CHECK(memcmp(a->panel, b->panel, sizeof a->panel) == 0);
		CHECK(memcmp(a->rgb, b->rgb, sizeof a->rgb) == 0);
		// The same indexes until a clear to a color other than black: then the insets the frame buffer holds take a
		// black entry, which a safe-area frame buffer's (the board's to paint) don't, and the colors still match
		if (k < 2)
			CHECK(memcmp(a->packed, b->packed, sizeof a->packed) == 0);
		CHECK(a->copy_whole && b->copy_whole);
	}
	CHECK(sa_shots[1][0].panel[0][0] == 0 && sa_shots[1][2].panel[119][159] == 0 && sa_shots[1][2].panel[3][5] == RGB565(0, 64, 128));
	CHECK(sa_shots[1][2].panel[3 + 114][5 + 150] == RGB565(255, 0, 0) && sa_shots[1][2].panel[117][156] == 0);
	CHECK(sa_shots[1][2].panel[100][4] == 0 && sa_shots[1][2].panel[100][5] == RGB565(0, 64, 128));
	// The insets painted with the first frame only, though the background changed
	for (int k = 0; k < SA_STEPS; k++)
		CHECK(sa_shots[1][k].fills == 1);
	CHECK(sa_shots[0][3].fills == 0);
	// gfx_invalidate (the panel may have lost its memory): the insets again with the next frame, once
	gfx_invalidate();
	gfx_flush();
	CHECK(inset_fills == sa_shots[1][3].fills + 1);
	gfx_flush();
	CHECK(inset_fills == sa_shots[1][3].fills + 1);
	// Not for a depth without a palette entry for the background, nor without the board's fill: the whole panel then
	sd = disp;
	sd.width = SA_W; sd.height = SA_H; sd.bpp = 16; sd.inset_left = 5; sd.fb_safe_area = true;
	sd.fill_insets = sa_fill_insets;
	gfx_fb_rect_t r;
	CHECK(gfx_init(&sd));
	gfx_fb_rect(&r);
	CHECK(!r.safe_area && r.w == SA_W);
	sd.bpp = 4; sd.flush_indexed = sa_flush; sd.fill_insets = NULL;
	CHECK(gfx_init(&sd));
	gfx_fb_rect(&r);
	CHECK(!r.safe_area && r.w == SA_W);
	gfx_init(&disp);
	ui_layout_init();
}

// High contrast: the idle pill is white, so its word must be dark (white on white showed a blank pill on the radio)
static void test_idle_pill_contrast(void)
{
	hal_display_t d = disp;
	d.width = 160; d.height = 120; d.bpp = 16;
	d.inset_top = d.inset_bottom = d.inset_left = d.inset_right = 0;
	CHECK(gfx_init(&d));
	ui_layout_init();
	ui_theme_set(2);
	radio_view_t v;
	ui_state_t st;
	memset(&st, 0, sizeof st);
	st.battery_pct = 84;
	base_view(&v);
	gfx_clear(ui_col.bg);
	ui_draw_top(&v, &st, NULL, NULL);
	int dark = 0;
	for (int y = 0; y < ui_layout.small->h; y++)
		for (int x = 2; x < 4 * ui_layout.small->w; x++)
			dark += gfx_get_pixel(x, y) == ui_col.pill_dark_fg;
	CHECK(gfx_get_pixel(1, 1) == ui_col.idle && dark > 10);
	ui_theme_set(0);
	gfx_init(&disp);
}

// CONFIG_FONT_BIG: the 240 px class's lists and labels in the 9x18 font, the other classes unchanged
// The high-contrast theme has no gray: its default filled strip is white; a chosen highlight color stays
static void test_hc_strip_white(void)
{
	ui_accent_set(UI_ACCENT_DEFAULT);
	ui_theme_set(2);
	CHECK(ui_col.strip_bg == RGB565(255, 255, 255));
	ui_accent_set(UI_ACCENT_RED);
	CHECK(ui_col.strip_bg == RGB565(240, 112, 112));
	ui_accent_set(UI_ACCENT_DEFAULT);
	ui_theme_set(0);
	CHECK(ui_col.strip_bg == RGB565(216, 216, 216));
}

// The status strip with this signal, copied to px
static void bars_strip(int16_t dbm, color_t px[24][160])
{
	radio_view_t v;
	ui_state_t st;
	memset(&st, 0, sizeof st);
	st.battery_pct = 84;
	base_view(&v);
	v.rssi_dbm = dbm;
	gfx_clear(ui_col.bg);
	ui_draw_top(&v, &st, NULL, NULL);
	for (int y = 0; y < ui_layout.strip_h; y++)
		for (int x = 0; x < 160; x++)
			px[y][x] = gfx_get_pixel(x, y);
}

// The signal icon stays visible with no signal, in every theme, strip and highlight color, and each level adds to it.
// High contrast has no gray: only the strip's text color may draw it, or unlit bars look lit or vanish
static void test_signal_bars_visible(void)
{
	static const int16_t dbm[] = { -130, -112, -102, -92, -70 };	// 0 to 4 bars
	static color_t px[5][24][160];
	hal_display_t d = disp;
	d.width = 160; d.height = 120; d.bpp = 16;
	d.inset_top = d.inset_bottom = d.inset_left = d.inset_right = 0;
	CHECK(gfx_init(&d));
	ui_layout_init();
	CHECK(ui_layout.strip_h <= 24);
	for (int i = 0; i < UI_THEME_COUNT * 2 * UI_ACCENT_COUNT; i++) {
		int theme = i / (2 * UI_ACCENT_COUNT), filled = i / UI_ACCENT_COUNT % 2, accent = i % UI_ACCENT_COUNT;
		ui_accent_set((uint8_t)accent);
		ui_strip_set(filled != 0);
		ui_theme_set((uint8_t)theme);
		color_t bg = filled ? ui_col.strip_bg : ui_col.bg, fg = filled ? ui_col.pill_dark_fg : ui_col.fg;
		for (int n = 0; n < 5; n++)
			bars_strip(dbm[n], px[n]);
		// The icon's columns: where no signal and full signal differ
		int x0 = 160, x1 = -1;
		for (int y = 0; y < ui_layout.strip_h; y++)
			for (int x = 0; x < 160; x++)
				if (px[0][y][x] != px[4][y][x]) {
					x0 = x < x0 ? x : x0;
					x1 = x > x1 ? x : x1;
				}
		int text[5] = { 0 }, other = 0;	// pixels in the text color by level; in a third color with no signal
		for (int n = 0; n < 5; n++)
			for (int y = 0; y < ui_layout.strip_h; y++)
				for (int x = x0; x <= x1; x++) {
					text[n] += px[n][y][x] == fg;
					other += n == 0 && px[n][y][x] != fg && px[n][y][x] != bg;
				}
		int before = fails;
		CHECK(x1 > x0);
		CHECK(text[0] < text[1] && text[1] < text[2] && text[2] < text[3] && text[3] < text[4]);
		if (theme == UI_THEME_HIGH_CONTRAST) {
			CHECK(text[0] > 0);
			CHECK(other == 0);
		} else {
			CHECK(text[0] + other > 0);
		}
		if (fails != before)
			printf("  theme %d, filled strip %d, highlight color %d\n", theme, filled, accent);
	}
	ui_accent_set(UI_ACCENT_DEFAULT);
	ui_strip_set(false);
	ui_theme_set(UI_THEME_DARK);
	gfx_init(&disp);
}

// Night: every color red only, whatever the highlight color or strip; the highlight is its brightest red with black
// text; what must be read sits brightest on black or black on brightest; the darkest red is never text
static void test_night_palette(void)
{
	hal_display_t d = disp;
	d.width = 160; d.height = 120; d.bpp = 16;
	d.inset_top = d.inset_bottom = d.inset_left = d.inset_right = 0;
	CHECK(gfx_init(&d));
	ui_layout_init();
	for (uint8_t a = 0; a < UI_ACCENT_COUNT; a++) {
		for (int strip = 0; strip < 2; strip++) {
			ui_accent_set(a);
			ui_strip_set(strip != 0);
			ui_theme_set(UI_THEME_NIGHT);
			const color_t *c = (const color_t *)&ui_col;
			bool red = true;
			for (size_t i = 0; i < sizeof ui_col / sizeof(color_t); i++)
				red = red && (c[i] & 0x07FFu) == 0;
			CHECK(red);
			CHECK(ui_col.focus == RGB565(255, 0, 0) && ui_col.strip_bg == ui_col.focus);
			CHECK(ui_col.focus_fg == 0 && ui_col.strip_warn == 0 && ui_col.chnum == ui_col.fg);
		}
	}
	CHECK(ui_theme_get() == UI_THEME_NIGHT);
	CHECK(ui_col.bg == 0 && ui_col.fg == RGB565(255, 0, 0) && ui_col.tx == ui_col.fg && ui_col.pill_fg == 0);
	CHECK(ui_col.idle_fg == ui_col.fg && ui_col.idle != ui_col.fg && ui_col.rx != ui_col.tx);
	CHECK(ui_col.line != ui_col.idle && ui_col.hint_bg == ui_col.idle);	// the darkest: backgrounds only
	// The idle pill's word in the bright red on its dark one (TX's black word would vanish there)
	radio_view_t v;
	ui_state_t st;
	memset(&st, 0, sizeof st);
	st.battery_pct = 84;
	base_view(&v);
	ui_strip_set(false);
	gfx_clear(ui_col.bg);
	ui_draw_top(&v, &st, NULL, NULL);
	int bright = 0;
	for (int y = 0; y < ui_layout.small->h; y++)
		for (int x = 2; x < 4 * ui_layout.small->w; x++)
			bright += gfx_get_pixel(x, y) == ui_col.idle_fg;
	CHECK(gfx_get_pixel(1, 1) == ui_col.idle && bright > 10);
	// Out of range: dark
	ui_theme_set(UI_THEME_COUNT);
	CHECK(ui_theme_get() == UI_THEME_DARK && ui_col.idle_fg == RGB565(255, 255, 255));
	ui_accent_set(UI_ACCENT_DEFAULT);
	ui_strip_set(true);
	ui_theme_set(UI_THEME_DARK);
	gfx_init(&disp);
}

static void test_big_text(void)
{
	hal_display_t d = disp;
	d.inset_top = d.inset_bottom = d.inset_left = d.inset_right = 0;
	d.width = 320; d.height = 240; d.bpp = 4;	// the 240 px class in 16 colors (gfxTest is built for 240 rows)
	d.flush_indexed = d_flush_indexed;
	CHECK(gfx_init(&d));
	ui_layout_init();
	CHECK(ui_layout.small->w == (CONFIG_FONT_BIG ? 9 : 8) && ui_layout.small->h == (CONFIG_FONT_BIG ? 18 : 16));
	CHECK(ui_layout.tiny->w == (CONFIG_FONT_BIG ? 8 : 6) && ui_layout.medium->w == 12);
	CHECK(ui_layout.row_h == ui_layout.small->h + 6);
	// Wide but short (220x176, large pixels): the 160 px class's fonts
	d.width = 220; d.height = 176;
	CHECK(gfx_init(&d));
	ui_layout_init();
	CHECK(ui_layout.small->w == 6 && ui_layout.medium->w == 8);
	d.width = 160; d.height = 128;
	CHECK(gfx_init(&d));
	ui_layout_init();
	CHECK(ui_layout.small->w == 6 && ui_layout.medium->w == 8);
	gfx_init(&disp);
	ui_layout_init();
}

// The splash footer (board and version) stays on a 128 px display with an 11-character board name and the longest
// release name, a beta's: the board name goes before the version is cut
static void test_splash_footer(void)
{
	hal_display_t d = disp;
	d.inset_top = d.inset_bottom = d.inset_left = d.inset_right = 0;
	d.width = 128; d.height = 64; d.bpp = 1;
	CHECK(gfx_init(&d));
	ui_layout_init();
	const char *const versions[] = { "a1b2c3d4-dirty", "v26.12b1", "v26.11.10b10" };
	for (unsigned v = 0; v < 3; v++) {
		ui_draw_splash("Radio 12345", versions[v], "", "");
		int lit = 0;
		for (int y = 64 - ui_layout.tiny->h; y < 64; y++) {
			CHECK(gfx_get_pixel(0, y) == ui_col.bg && gfx_get_pixel(127, y) == ui_col.bg);
			for (int x = 0; x < 128; x++)
				lit += gfx_get_pixel(x, y) != ui_col.bg;
		}
		CHECK(lit > 0);
	}
	gfx_init(&disp);
	ui_layout_init();
}

static void test_aa_text(void)
{
	// RGB565: edges are blends between the text and what is under it
	hal_display_t d = disp;
	d.width = 160; d.height = 120; d.bpp = 16;
	d.inset_top = d.inset_bottom = d.inset_left = d.inset_right = 0;
	CHECK(gfx_init(&d));
	gfx_clear(0);
	gfx_text(&font_12x24, 0, 0, "O", RGB565(255, 255, 255));
	int full = 0, edge = 0;
	for (int y = 0; y < 24; y++)
		for (int x = 0; x < 12; x++) {
			color_t c = gfx_get_pixel(x, y);
			full += c == RGB565(255, 255, 255);
			edge += c != 0 && c != RGB565(255, 255, 255);
			CHECK(((c >> 11) & 31) == (c & 31));	// gray: the blend of white over black
		}
	CHECK(full > 10 && edge > 10);
	// gfx_text_bg: the edges blend with bg
	gfx_text_bg(&font_12x24, 20, 0, "O", RGB565(255, 255, 255), RGB565(0, 0, 255));
	CHECK(gfx_get_pixel(20, 0) == RGB565(0, 0, 255));
	// Mono: ink from 2 of 3 coverage, nothing else
	d.bpp = 1;
	CHECK(gfx_init(&d));
	gfx_clear(0);
	gfx_text(&font_12x24, 0, 0, "O", 1);
	int ink = 0;
	for (int y = 0; y < 24; y++)
		for (int x = 0; x < 12; x++)
			ink += gfx_get_pixel(x, y) == 1;
	CHECK(ink >= full && ink < full + edge);
	gfx_init(&disp);
}

// A full frame goes out in bands of at most GFX_SEND_ROWS, ending on a multiple of it, with the rest hook after each:
// the UI task lets the idle task in there, as one frame of a large panel outlasts the hang check while DMR TX keeps
// the CPU busy (core/ui/ui.c ui_rest)
static void test_flush_bands(void)
{
	hal_display_t d = disp;
	d.width = 160; d.height = 120;
	d.bpp = 16;	// a fill in a new color changes the 16-color palette, and with it every row
	CHECK(gfx_init(&d));
	gfx_fill(0, 0, 160, 120, 0x0000);
	gfx_set_rest(d_rest);
	gfx_invalidate();
	flushes = flushed_rows = rests = band_max = band_misaligned = 0;
	gfx_flush();
	CHECK(flushed_rows == 120 && flushes == (120 + GFX_SEND_ROWS - 1) / GFX_SEND_ROWS);
	CHECK(rests == flushes && band_max == GFX_SEND_ROWS && band_misaligned == 0);
	// A changed band that starts mid-way: its first piece ends on the next boundary, its last where the band does
	gfx_fill(0, GFX_SEND_ROWS / 2, 10, GFX_SEND_ROWS, 0xFFFF);
	flushes = flushed_rows = rests = band_max = band_misaligned = 0;
	gfx_flush();
	CHECK(flushed_rows == GFX_SEND_ROWS && flushes == 2 && rests == 2 && band_misaligned == 1);
	gfx_set_rest(NULL);
	flushes = rests = 0;
	gfx_invalidate();
	gfx_flush();
	CHECK(flushes > 0 && rests == 0);
}

// Rows are hashed in groups of 4: a change to any row sends its group, and a panel whose height isn't a multiple of 4
// ends with a shorter group
static void test_row_groups(void)
{
	static hal_display_t d;
	d = disp;
	d.width = 160; d.height = 118; d.bpp = 16;
	d.inset_top = d.inset_bottom = d.inset_left = d.inset_right = 0;
	CHECK(gfx_init(&d) && gfx_height() == 118);
	gfx_clear(0);
	gfx_flush();
	gfx_pixel(3, 5, RGB565(255, 0, 0));
	flushes = flushed_rows = 0;
	gfx_flush();
	CHECK(flushes == 1 && flushed_rows == 4);
	gfx_pixel(3, 8, RGB565(255, 0, 0));
	gfx_pixel(3, 11, RGB565(0, 255, 0));
	flushes = flushed_rows = 0;
	gfx_flush();
	CHECK(flushes == 1 && flushed_rows == 4);
	gfx_pixel(3, 117, RGB565(255, 0, 0));
	flushes = flushed_rows = 0;
	gfx_flush();
	CHECK(flushes == 1 && flushed_rows == 2);
	flushes = 0;
	gfx_flush();
	CHECK(flushes == 0);
}

// The UI task's pacing while a capture holds redraws: it waits a frame each pass rather than spinning with a wait of 0,
// which kept the idle task from feeding the watchdog during a 40-chunk color screenshot (the radio restarted)
static void test_pass_wait(void)
{
	CHECK(gfx_pass_wait_ms(false, false, 0, 50, 100) == 100);	// nothing to draw
	CHECK(gfx_pass_wait_ms(false, true, 500, 50, 100) == 100);
	CHECK(gfx_pass_wait_ms(true, false, 20, 50, 100) == 30);	// dirty: until the next frame
	CHECK(gfx_pass_wait_ms(true, false, 50, 50, 100) == 0);	// due now
	CHECK(gfx_pass_wait_ms(true, false, 4000, 50, 100) == 0);
	CHECK(gfx_pass_wait_ms(true, true, 4000, 50, 100) == 50);	// due, but held: a frame, never 0
	CHECK(gfx_pass_wait_ms(true, true, 20, 50, 100) == 50);
	// With a hold running the UI loop's pass sees held; once it ends, the redraw is due again at once
	gfx_hold(1000);
	CHECK(gfx_pass_wait_ms(true, gfx_held(999), 4000, 50, 100) == 50);
	CHECK(gfx_pass_wait_ms(true, gfx_held(1000), 4000, 50, 100) == 0);
	gfx_hold(0);
	CHECK(!gfx_held(5));
}

// The UI task's loop against a scan: the stops never drawn out of 200, with a redraw of draw_ms and the idle wait given
static unsigned scan_missed(uint32_t step_ms, uint32_t draw_ms, uint32_t idle_ms)
{
	uint32_t now = 0, last_draw = 0, shown = 0;
	unsigned missed = 0;
	bool dirty = false;
	while (shown < 200) {
		now += gfx_pass_wait_ms(dirty, false, now - last_draw, 50, idle_ms);
		uint32_t stop = now / step_ms;
		if (stop != shown) {
			missed += stop - shown - 1u;
			shown = stop;
			dirty = true;
		}
		if (dirty && now - last_draw >= 50) {
			dirty = false;
			last_draw = now;
			now += draw_ms;
		}
	}
	return missed;
}

static void test_scan_wait(void)
{
	CHECK(gfx_idle_ms(false) == 100);
	CHECK(scan_missed(150, 65, gfx_idle_ms(false)) > 0);	// the idle wait and a slow panel's redraw outlast a stop
	for (uint32_t draw = 5; draw <= 120; draw += 5) {
		CHECK(scan_missed(150, draw, gfx_idle_ms(true)) == 0);
	}
	// A moving scan redraws for a new stop; other changes wait for one, up to GFX_SCAN_OTHER_MS
	CHECK(gfx_redraw_now(true, true, 0));
	CHECK(!gfx_redraw_now(true, false, 20));
	CHECK(!gfx_redraw_now(true, false, 149));	// a stop's 150 ms dwell: the meters go out with the next stop
	CHECK(!gfx_redraw_now(true, false, GFX_SCAN_OTHER_MS - 1u));
	CHECK(gfx_redraw_now(true, false, GFX_SCAN_OTHER_MS));
	CHECK(gfx_redraw_now(false, false, 0));
}

#if CONFIG_LANG_ZH
// The top and bottom inked rows of a text drawn at the frame's top left
static void cjk_ink_rows(const font_t *f, const char *s, bool latin_metrics, int *top, int *bot)
{
	gfx_clear(0);
	if (latin_metrics)
		gfx_text_latin_metrics(f, 0, 0, s, 1);
	else
		gfx_text(f, 0, 0, s, 1);
	*top = -1;
	*bot = -1;
	for (int y = 0; y < f->h; y++)
		for (int x = 0; x < gfx_width(); x++)
			if (gfx_get_pixel(x, y) != 0) {
				if (*top < 0)
					*top = y;
				*bot = y;
			}
}

// Latin metrics (docs/spec/ui.md 2.5): a CJK glyph on a cell at least 16 px high keeps its 16 rows and centers on
// the font's digits and capitals; gfx_text_latin_metrics gives the same rows, where a short cell would clip
static void test_cjk_latin_metrics(void)
{
	const font_t *fonts[] = { &font_12x24, &font_8x16 };
	for (size_t i = 0; i < sizeof fonts / sizeof fonts[0]; i++) {
		const font_t *f = fonts[i];
		int dtop, dbot, ctop, cbot, mtop, mbot;
		cjk_ink_rows(f, "0", false, &dtop, &dbot);
		cjk_ink_rows(f, "\xE4\xBF\xA1", false, &ctop, &cbot);	// 信: ink fills its 16 rows
		cjk_ink_rows(f, "\xE4\xBF\xA1", true, &mtop, &mbot);
		CHECK(dtop >= 0 && ctop >= 0 && cbot < f->h);
		CHECK(ctop == mtop && cbot == mbot);
		CHECK(cbot - ctop == CJK_FONT_H - 1);
		int cent = (ctop + cbot) - (dtop + dbot);
		CHECK(cent >= -2 && cent <= 2);
	}
#if CONFIG_FONT_BIG
	// Lists and Quick tiles: the 9x18 label font and the 12x24 value font, all 16 rows centered on '0'
	const font_t *quick_fonts[] = { &font_9x18, &font_12x24 };
	for (size_t i = 0; i < sizeof quick_fonts / sizeof quick_fonts[0]; i++) {
		const font_t *f = quick_fonts[i];
		int dtop, dbot, ctop, cbot;
		cjk_ink_rows(f, "0", true, &dtop, &dbot);
		cjk_ink_rows(f, "\xE4\xBF\xA1", false, &ctop, &cbot);
		CHECK(cbot - ctop == CJK_FONT_H - 1);
		int cent = (ctop + cbot) - (dtop + dbot);
		CHECK(cent >= -1 && cent <= 1);
	}
#endif
#if CONFIG_FONT_XL
	// Large Home channel names: digits taller than 16 rows stretch the glyph to match them
	{
		const font_t *f = &font_16x32;
		int dtop, dbot, ctop, cbot;
		cjk_ink_rows(f, "0", false, &dtop, &dbot);
		cjk_ink_rows(f, "\xE4\xBF\xA1", false, &ctop, &cbot);
		CHECK(ctop == dtop && cbot == dbot);
	}
#endif
}

// A CJK catalog's text (CONFIG_LANG_ZH): UTF-8 decoded one character at a time, 16 px a character, widths in pixels, and
// a cut that keeps whole characters (docs/spec/ui.md 2.5, core/ui/cjk_font.h)
static void test_cjk_text(void)
{
	const font_t *f = &font_6x12;
	char buf[24];
	// E4 BF A1 and E9 81 93: two 3-byte UTF-8 characters
	CHECK(gfx_text_width(f, "A") == f->w);
	CHECK(gfx_text_width(f, "\xE4\xBF\xA1\xE9\x81\x93") == 2 * CJK_FONT_W);
	CHECK(gfx_text_width(f, "A\xE4\xBF\xA1") == f->w + CJK_FONT_W);
	// Room for one character and the ellipsis: the second character goes, whole
	gfx_text_fit(f, "\xE4\xBF\xA1\xE9\x81\x93", CJK_FONT_W + f->w, buf, sizeof buf);
	CHECK(strcmp(buf, "\xE4\xBF\xA1" GLYPH_ELLIPSIS) == 0);
	// A buffer that cannot hold two characters keeps the first whole: never half of one
	char small[4];
	gfx_text_fit(f, "\xE4\xBF\xA1\xE9\x81\x93", 100, small, sizeof small);
	CHECK(strcmp(small, "\xE4\xBF\xA1") == 0);
	// Latin-1 text stays one byte a character (Señal): a name, a message or the Spanish catalog in a build with the CJK
	// face must not turn into boxes
	CHECK(gfx_text_width(f, "Se\xF1" "al") == 5 * f->w);
	CHECK(gfx_text_width(f, "A\xF1\xE4\xBF\xA1") == 2 * f->w + CJK_FONT_W);
	CHECK(gfx_text_width(f, "\xE4") == f->w);	// not UTF-8 at all: a Latin-1 byte, not a box
	// Drawing advances by each character's own width
	CHECK(gfx_text(f, 0, 0, "\xE4\xBF\xA1\xE9\x81\x93", 0) == 2 * CJK_FONT_W);
	CHECK(gfx_text(f, 0, 0, "Se\xF1" "al", 0) == 5 * f->w);
	// The end cut keeps the start: Latin at a word (fit_end's job), Chinese by whole characters
	gfx_text_fit_end(f, "Channel here now", 8 * f->w, buf, sizeof buf);
	CHECK(strcmp(buf, "Channel" GLYPH_ELLIPSIS) == 0);
	gfx_text_fit_end(f, "\xE4\xBF\xA1\xE9\x81\x93", CJK_FONT_W + f->w, buf, sizeof buf);
	CHECK(strcmp(buf, "\xE4\xBF\xA1" GLYPH_ELLIPSIS) == 0);
	// A byte buffer too small for a whole character keeps the characters before it, never half of one
	char cut[4];
	str_copy(cut, sizeof cut, "\xE4\xBF\xA1\xE9\x81\x93");
	CHECK(strcmp(cut, "\xE4\xBF\xA1") == 0);
}

// The 160 px class in a wide language: a CJK character is 16 px tall, so the class's words move up from the 6x12 font to
// the 8x16 one and no line clips one; English and Spanish keep the tighter layout in the same build (ui_screens.c,
// docs/spec/ui.md 2.5)
static void test_cjk_layout(void)
{
	hal_display_t d = disp;
	d.width = 160; d.height = 120; d.bpp = 16;
	d.inset_top = d.inset_bottom = d.inset_left = d.inset_right = 0;
	CHECK(gfx_init(&d));
	uint8_t zh = lang_find('z' << 8 | 'h');
	CHECK(lang_built(zh) && lang_wide(zh) && lang_set(zh));
	ui_layout_init();
	CHECK(ui_layout.small->h == CJK_FONT_H && ui_layout.tiny->h == CJK_FONT_H);
	CHECK(ui_layout.small->w == 8 && ui_layout.row_h == CJK_FONT_H + 1);
	// Home's table is the one fitted to the 16 px rows (it gives up its zone line for them, tools/theme.py)
	CHECK(theme_role_font(THEME_R_HINT) == ui_layout.small);
	// A list row is one 16 px line and a pixel: 5 rows where the 6x12 font fits 7
	CHECK((ui_layout.hint_y - ui_layout.strip_h) / ui_layout.row_h == 5);
	CHECK(lang_set(LANG_ENGLISH));
	ui_layout_init();
	CHECK(ui_layout.small->w == 6 && ui_layout.small->h == 12 && ui_layout.tiny->w == 5 &&
	      theme_role_font(THEME_R_HINT) == ui_layout.small);
	gfx_init(&disp);
	ui_layout_init();
}
#endif

#if CONFIG_LANG_ZH
// ui_text_cells and sb_cut_text with a CJK catalog: a CJK character is two display cells, and a cut never splits one.
// A Chinese name the talk line must truncate stays whole or drops whole
static void test_text_cells(void)
{
	char out[64];
	sbuf_t b;
	// a CJK character is two cells, ASCII and a Latin-1 glyph byte are one
	CHECK(ui_text_cells("AB") == 2);
	CHECK(ui_text_cells("\xE4\xB8\xAD") == 2);		// a 3-byte UTF-8 character
	CHECK(ui_text_cells("A\xE4\xB8\xAD" "B") == 4);
	CHECK(ui_text_cells("\xB7") == 1);		// a Latin-1 middot: one byte, one cell (a UTF-8 · is two bytes)
	// a cut leaves a CJK character whole: room for 3 cells fits "A" and the character, but not the "B" after it
	sb_init(&b, out, sizeof out);
	sb_cut_text(&b, "A\xE4\xB8\xAD" "B", 3);
	CHECK(strcmp(out, "A\xE4\xB8\xAD") == 0);
	// a shorter cut drops a CJK character whole rather than splitting it
	sb_init(&b, out, sizeof out);
	sb_cut_text(&b, "\xE4\xB8\xAD\xE9\x81\x93", 3);
	CHECK(strcmp(out, "\xE4\xB8\xAD") == 0);
	// no cut when there is room
	sb_init(&b, out, sizeof out);
	sb_cut_text(&b, "AB", 4);
	CHECK(strcmp(out, "AB") == 0);
}
#endif

// A round trip of the text layer's two halves: a name cut to the cells it measures comes back whole, whatever scripts it
// mixes. A narrower cut leaves a prefix of it and never half a character, so the cells it reports are the characters kept
static void test_text_cut_round_trip(void)
{
	char out[64];
	sbuf_t b;
	static const char *const names[] = {
		"AB", "A\xF1" "B", "Se\xF1" "al",			// ASCII and Latin-1, one cell a letter
		"\xE4\xB8\xAD\xE9\x81\x93", "A\xE4\xB8\xAD" "B",		// two 3-byte UTF-8 characters, then one among ASCII
		"Caf\xE9\xE4\xB8\xAD" "\x81", "A\xFF" "B",		// a Latin-1 letter, a 3-byte character, a glyph byte; 0xFF too
	};
	for (size_t i = 0; i < sizeof names / sizeof names[0]; i++) {
		size_t cells = ui_text_cells(names[i]);
		sb_init(&b, out, sizeof out);
		sb_cut_text(&b, names[i], cells);
		CHECK(strcmp(out, names[i]) == 0);
		for (size_t room = 0; room < cells; room++) {
			sb_init(&b, out, sizeof out);
			sb_cut_text(&b, names[i], room);
			CHECK(strncmp(out, names[i], strlen(out)) == 0);	// a prefix, never half a character
			CHECK(ui_text_cells(out) <= room);		// and never over the room it was given
			CHECK(room - ui_text_cells(out) < (size_t)(1 + CONFIG_LANG_ZH));	// the dropped character's own width
		}
	}
}

// The rightmost pixel of the signal meter (its lit or unlit segments) on the rows of the line at y
static int meter_right(int y, int h)
{
	int right = -1;
	for (int yy = y; yy < y + h; yy++) {
		if (gfx_get_pixel(0, yy) == ui_col.line && gfx_get_pixel(gfx_width() - 1, yy) == ui_col.line)
			continue;	// a rule across the screen, not the meter
		for (int x = 0; x < gfx_width(); x++) {
			color_t c = gfx_get_pixel(x, yy);
			if ((c == ui_col.rx || c == ui_col.line) && x > right)
				right = x;
		}
	}
	return right;
}

// The signal meter keeps its length when the reading crosses from two digits to three (-99 to -100 dBm), on the FM
// activity line and the DMR call screen alike: the reading sits in a fixed field, not one as wide as its digits
static void test_meter_width(void)
{
	CHECK(gfx_init(&disp));
	ui_layout_init();
	const ui_layout_t *L = &ui_layout;
	radio_view_t v;
	ui_state_t st;
	memset(&st, 0, sizeof st);
	st.battery_pct = 84;
	base_view(&v);
	v.state = RS_RX;
	int right[2];
	for (int i = 0; i < 2; i++) {
		v.rssi_dbm = i ? -100 : -99;
		ui_draw_home(&v, &st);
		right[i] = meter_right(L->strip_h, L->hint_y - L->strip_h);
	}
	CHECK(right[0] > 0 && right[0] == right[1]);

	base_view(&v);
	v.ch.mode = RADIO_MODE_DMR;
	v.dmr.active = true; v.dmr.codec = true; v.dmr.cc = v.dmr.rx_cc = 1; v.dmr.ts = 1;
	v.state = RS_RX; v.dmr.state = RDMR_RX;
	v.dmr.call.src = 9991234; v.dmr.call.dst = 201; v.dmr.call.group = true;
	for (int i = 0; i < 2; i++) {
		v.dmr.rssi_dbm = i ? -100 : -99;
		ui_draw_home(&v, &st);
		right[i] = meter_right(L->strip_h + 1, L->hint_y - L->strip_h - 1);	// the call screen lays out from the top
	}
	CHECK(right[0] > 0 && right[0] == right[1]);
}

int main(void)
{
	mkdir("out", 0755);
#if CONFIG_LANG_ZH
	test_text_cells();
#else
	// without a CJK catalog the text layer draws each UTF-8 byte as one Latin-1 character: a 3-byte one is three cells
	CHECK(ui_text_cells("\xE4\xB8\xAD") == 3);
#endif
	test_text_cut_round_trip();

	char buf[32];
	sbuf_t b;
	sb_init(&b, buf, sizeof buf); sb_freq(&b, 146520000); CHECK(strcmp(buf, "146.520") == 0);
	sb_init(&b, buf, sizeof buf); sb_freq(&b, 446006250); CHECK(strcmp(buf, "446.00625") == 0);
	sb_init(&b, buf, sizeof buf); sb_freq(&b, 145312500); CHECK(strcmp(buf, "145.3125") == 0);
	subtone_t t = { TONE_DCS, 023 };
	sb_init(&b, buf, sizeof buf); sb_tone(&b, &t); CHECK(strcmp(buf, "D023N") == 0);
	t.type = TONE_CTCSS; t.value = 885;
	sb_init(&b, buf, sizeof buf); sb_tone(&b, &t); CHECK(strcmp(buf, "88.5") == 0);
	// Split offsets: whole units, decimals only where they count
	// Coordinates: Belmont NSW, -33.0412 151.6583; degrees and minutes round up into the next degree
	sb_init(&b, buf, sizeof buf); sb_ddm(&b, -330412000, 'N', 'S'); CHECK(strcmp(buf, "33 02.4720'S") == 0);
	sb_init(&b, buf, sizeof buf); sb_ddm(&b, 1516583000, 'E', 'W'); CHECK(strcmp(buf, "151 39.4980'E") == 0);
	sb_init(&b, buf, sizeof buf); sb_ddm(&b, 0, 'N', 'S'); CHECK(strcmp(buf, "0 00.0000'N") == 0);
	sb_init(&b, buf, sizeof buf); sb_ddm(&b, 339999999, 'N', 'S'); CHECK(strcmp(buf, "34 00.0000'N") == 0);
	sb_init(&b, buf, sizeof buf); sb_ddm(&b, -1799999990, 'E', 'W'); CHECK(strcmp(buf, "179 59.9999'W") == 0);
	sb_init(&b, buf, sizeof buf); sb_position(&b, -330412000, 'N', 'S', POS_FMT_DDM);
	CHECK(strcmp(buf, "33 02.4720'S") == 0);
	sb_init(&b, buf, sizeof buf); sb_position(&b, -330412000, 'N', 'S', POS_FMT_DMS);
	CHECK(strcmp(buf, "33 02'28.3\"S") == 0);
	sb_init(&b, buf, sizeof buf); sb_dms(&b, 423601000, 'N', 'S'); CHECK(strcmp(buf, "42 21'36.3\"N") == 0);
	sb_init(&b, buf, sizeof buf); sb_dms(&b, -1799999999, 'E', 'W'); CHECK(strcmp(buf, "179 59'59.9\"W") == 0);
	sb_init(&b, buf, sizeof buf); sb_position(&b, -330412000, 'N', 'S', POS_FMT_GRID);
	CHECK(strcmp(buf, "33.041200 S") == 0);
	sb_init(&b, buf, sizeof buf); sb_split(&b, 146520000, 146520000); CHECK(strcmp(buf, "Off") == 0);
	sb_init(&b, buf, sizeof buf); sb_split(&b, 146520000, 147120000); CHECK(strcmp(buf, "+600k") == 0);
	sb_init(&b, buf, sizeof buf); sb_split(&b, 446000000, 441000000); CHECK(strcmp(buf, "-5M") == 0);
	sb_init(&b, buf, sizeof buf); sb_split(&b, 146520000, 154120000); CHECK(strcmp(buf, "+7.6M") == 0);
	sb_init(&b, buf, sizeof buf); sb_split(&b, 446000000, 446012500); CHECK(strcmp(buf, "+12.5k") == 0);
	sb_init(&b, buf, sizeof buf); sb_split(&b, 446000000, 445999500); CHECK(strcmp(buf, "-0.5k") == 0);
	sb_init(&b, buf, sizeof buf); sb_mmss(&b, 187); CHECK(strcmp(buf, "3:07") == 0);
	sb_init(&b, buf, 6); sb_str(&b, "truncated"); CHECK(strcmp(buf, "trunc") == 0);

	CHECK(gfx_init(&disp));
	char fit[32];
	gfx_text_fit(&font_12x24, "COUNTY DMR REPEATER", 120, fit, sizeof fit);
	CHECK(strlen(fit) == 10 && fit[5] == GLYPH_ELLIPSIS[0] && memcmp(fit, "COUNT", 5) == 0);
	gfx_text_fit(&font_12x24, "SHORT", 120, fit, sizeof fit);
	CHECK(strcmp(fit, "SHORT") == 0);

	// Ages: the longest alternate that fits, then an ellipsis on the shortest (12 px per glyph)
	char age[64];
	sb_init(&b, age, sizeof age); sb_str(&b, "TG9 "); sb_age(&b, 14u * 60000u);
	CHECK(gfx_text_width(&font_12x24, age) == 11 * 12);	// "TG9 14m ago"
	static const struct { int w; const char *want; } ages[] = {
		{ 12 * 12, "TG9 14m ago" }, { 11 * 12, "TG9 14m ago" }, { 10 * 12, "TG9 14m" }, { 7 * 12, "TG9 14m" },
	};
	for (size_t i = 0; i < sizeof ages / sizeof ages[0]; i++) {
		gfx_text_fit(&font_12x24, age, ages[i].w, fit, sizeof fit);
		CHECK(strcmp(fit, ages[i].want) == 0);
	}
	gfx_text_fit(&font_12x24, age, 5 * 12, fit, sizeof fit);
	CHECK(strlen(fit) == 5 && fit[2] == GLYPH_ELLIPSIS[0] && strcmp(fit + 3, "4m") == 0);
	sb_init(&b, age, sizeof age); sb_age(&b, 2u * 86400000u);
	gfx_text_fit(&font_12x24, age, 5 * 12, fit, sizeof fit);
	CHECK(strcmp(fit, "2d") == 0);
	sb_init(&b, age, sizeof age); sb_age_long(&b, 30000u);
	CHECK(strcmp(age, "30s ago") == 0);

	// Ranges (sb_range, Stations heard and DMR GPS Info), BVA at each unit and rounding step and the compass's edges.
	// 99950 m and up print 100.0 km: the 0.1 km rounding runs past the step to whole km (as before)
	static const struct { uint32_t m; uint16_t deg; const char *want; } ranges[] = {
		{ 0, 0, "0 m N" }, { 1, 0, "1 m N" }, { 999, 0, "999 m N" }, { 1000, 0, "1.0 km N" },
		{ 1049, 0, "1.0 km N" }, { 1050, 0, "1.1 km N" }, { 9949, 0, "9.9 km N" }, { 9950, 0, "10.0 km N" },
		{ 99949, 0, "99.9 km N" }, { 99950, 0, "100.0 km N" }, { 99999, 0, "100.0 km N" },
		{ 100000, 0, "100 km N" }, { 100499, 0, "100 km N" }, { 100500, 0, "101 km N" },
		{ 20015087, 0, "20015 km N" },
		{ 5, 22, "5 m N" }, { 5, 23, "5 m NE" }, { 5, 67, "5 m NE" }, { 5, 68, "5 m E" }, { 5, 90, "5 m E" },
		{ 5, 180, "5 m S" }, { 5, 270, "5 m W" }, { 5, 337, "5 m NW" }, { 5, 338, "5 m N" }, { 5, 359, "5 m N" },
		{ 5, 360, "5 m N" },
	};
	for (size_t i = 0; i < sizeof ranges / sizeof ranges[0]; i++) {
		sb_init(&b, age, sizeof age);
		sb_range(&b, ranges[i].m, ranges[i].deg);
		CHECK(strcmp(age, ranges[i].want) == 0);
	}

	// 160x120 color
	ui_layout_init();
	render_set("160x120");
	test_meter_width();

	// Flushing sends only rows whose content changed
	radio_view_t v;
	ui_state_t s;
	memset(&s, 0, sizeof s);
	s.battery_pct = 84; s.brightness = 100; s.now_ms = 5000;
	base_view(&v);
	gfx_invalidate();
	ui_draw_home(&v, &s);
	flushes = flushed_rows = 0;
	gfx_flush();
	CHECK(flushes == (120 + GFX_SEND_ROWS - 1) / GFX_SEND_ROWS && flushed_rows == 120);
	ui_draw_home(&v, &s);
	flushes = flushed_rows = 0;
	gfx_flush();
	CHECK(flushes == 0);
	v.rssi_dbm = -80;
	ui_draw_home(&v, &s);
	flushes = flushed_rows = 0;
	gfx_flush();
	CHECK(flushes >= 1 && flushed_rows > 0 && flushed_rows <= ui_layout.strip_h);
#if CONFIG_NET_WEBCTL
	// The web control's copy: the rows that changed, kept until taken; not readable while a frame is drawn
	uint32_t seq, seq2;
	gfx_rows_take(0, 119);
	CHECK(gfx_row_next(0) < 0);
	gfx_frame_begin();
	CHECK(!gfx_frame_idle(&seq));
	gfx_fill(10, 48, 20, 4, RGB565(255, 0, 255));	// one group of hashed rows
	flushed_rows = 0;
	gfx_flush();
	CHECK(gfx_frame_idle(&seq2) && seq2 == seq);
	int first = gfx_row_next(0), last = first, marked = 0;
	for (int y = first; y >= 0; y = gfx_row_next(y + 1), marked++)
		last = y;
	CHECK(first >= 0 && marked == 4 && flushed_rows == 4 && last == first + 3);	// the rows the panel was sent
	gfx_rows_take(first, first);
	CHECK(gfx_row_next(0) == (last > first ? gfx_row_next(first + 1) : -1));
	gfx_rows_take(0, 119);
	gfx_rows_mark_all();
	CHECK(gfx_row_next(0) == 0 && gfx_row_next(119) == 119);
	gfx_rows_take(0, 119);
	CHECK(gfx_row_next(0) < 0);
#endif
	// The state pill changes color with the state (and says the word)
	color_t idle = gfx_get_pixel(2, 3);
	v.state = RS_TX;
	ui_draw_home(&v, &s);
	CHECK(gfx_get_pixel(2, 3) != idle && gfx_get_pixel(2, 3) == RGB565(224, 32, 32));

	disp.height = 128;
	CHECK(gfx_init(&disp));
	ui_layout_init();
	render_set("160x128");

	// A board safe area (a lens over the panel): drawing moves inside it and the margins stay background
	disp.height = 120;
	disp.inset_top = disp.inset_bottom = disp.inset_left = disp.inset_right = 5;
	CHECK(gfx_init(&disp));
	CHECK(gfx_width() == 150 && gfx_height() == 110);
	ui_layout_init();
	render_set("160x120_inset");
	{
		const uint16_t *fb = gfx_framebuffer();
		bool margins_clear = true;
		for (int y = 0; y < 120; y++)
			for (int x = 0; x < 160; x++)
				if ((x < 5 || x >= 155 || y < 5 || y >= 115) && fb[y * 160 + x] != 0)
					margins_clear = false;
		CHECK(margins_clear);
	}
	disp.inset_top = disp.inset_bottom = disp.inset_left = disp.inset_right = 0;

	disp.width = 128; disp.height = 64; disp.bpp = 1;
	CHECK(gfx_init(&disp));
	ui_layout_init();
	render_set("128x64");
#if CONFIG_LANG_ZH
	test_cjk_text();
	test_cjk_latin_metrics();
	test_cjk_layout();
#endif

	// 240x320 color doesn't fit the frame buffer: gfx refuses it instead of overrunning
	disp.width = 240; disp.height = 320; disp.bpp = 16;
	CHECK(!gfx_init(&disp));

	// At 16 colors it does (37.5 KB), given the rows
	disp.bpp = 4;
	disp.flush_indexed = d_flush_indexed;
	CHECK(gfx_init(&disp) == (GFX_MAX_ROWS >= 320));

	test_indexed();
	test_safe_area();
	test_aa_text();
	test_splash_footer();
	test_pass_wait();
	test_scan_wait();
	test_flush_bands();
	test_row_groups();
	test_idle_pill_contrast();
	test_big_text();
	test_hc_strip_white();
	test_signal_bars_visible();
	test_night_palette();

	printf(fails ? "# FAILED gfxTest: %d\n" : "# PASSED gfxTest\n", fails);
	return fails != 0;
}
