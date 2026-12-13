// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Frame buffer drawing: primitives, text, icons, and a flush that sends only the rows whose content changed
#include <string.h>
#include "gfx.h"
#include "cjk_font.h"

// Words for the alignment, but rounded up: gfx_init accepts a frame buffer of up to GFX_FB_BYTES, which need not be a
// multiple of 4 (a board that holds only its safe area sizes it from the insets: 111 B rows x 310 with
// CONFIG_DISPLAY_INSET_RIGHT=9, say), and GFX_FB_BYTES / 4 would leave its last bytes past the array
static uint32_t fb_words[(GFX_FB_BYTES + 3u) / 4u];
static const hal_display_t *display;
static int width, height, bpp, stride;	// the frame buffer's: the panel's, or its safe area's (fb_safe); stride in bytes
// The panel, and where the frame buffer's top left pixel is on it: 0, 0 unless the frame buffer holds the safe area
// only (hal_display_t fb_safe_area). Then the insets are never in RAM: margin is their color, the last gfx_clear's,
// and gfx_flush has the board paint them when it changed (margin_sent)
static int pw, ph, fx, fy;
static bool fb_safe, insets_dirty;	// insets_dirty: the first frame, or gfx_invalidate (the panel may have lost them)
static color_t margin, margin_sent;
static int clip_x0, clip_y0, clip_x1, clip_y1;	// panel coordinates, x1, y1 exclusive
// The viewport (the board's safe area): every drawing call takes coordinates relative to it
static int ox, oy, vw, vh;
static uint32_t row_hash[GFX_MAX_ROWS];
static bool all_dirty;
static volatile uint32_t frames_begun, frames_done;
#if CONFIG_NET_WEBCTL
static uint8_t row_new[(GFX_MAX_ROWS + 7u) / 8u];	// bit y: row y changed since the reader took it
#endif
#if GFX_INDEXED
// bpp 4: the colors the indexes stand for. An entry is only given a new color once nothing drawn since the last clear
// uses it, so no pixel on the screen changes color under it
static color_t pal[16], pal_sent[16];	// pal_sent: as the display last got it
static uint8_t pal_n, pal_n_sent;	// entries set
static uint16_t pal_used;		// bit n: entry n drawn since the last gfx_clear
static color_t last_color;		// the last lookup, for runs of one color (text is drawn pixel by pixel)
static uint8_t last_index = 0xFFu;	// 0xFF: none

static inline void put4(uint8_t *row, int x, uint8_t i)
{
	uint8_t *b = row + (x >> 1);
	*b = (x & 1) ? (uint8_t)((*b & 0xF0u) | i) : (uint8_t)((*b & 0x0Fu) | (i << 4));
}

static void pal_reset(color_t c)
{
	pal[0] = c;
	pal_n = 1;
	pal_used = 1;
	last_index = 0xFFu;
}

// Squared distance, each channel scaled to 6 bits and weighted for the eye (green most, blue least)
static uint32_t color_dist(color_t a, color_t b)
{
	int dr = (int)((a >> 11) - (b >> 11)) * 2, dg = (int)((a >> 5) & 0x3Fu) - (int)((b >> 5) & 0x3Fu);
	int db = (int)(a & 0x1Fu) * 2 - (int)(b & 0x1Fu) * 2;
	return (uint32_t)(3 * dr * dr + 4 * dg * dg + 2 * db * db);
}

// Entries a blend may not take: anti-aliased edges must not use up the slots solid colors need. Past this, an edge
// gets the nearest color already there (on a dark theme the grays, which suit it)
#define PAL_SOLID_RESERVE	4

static uint8_t pal_index(color_t c)
{
	if (last_index != 0xFFu && c == last_color)
		return last_index;
	uint8_t i = 0;
	while (i < pal_n && pal[i] != c)
		i++;
	if (i == pal_n) {
		if (pal_n < 16) {
			pal[pal_n++] = c;
		} else {
			for (i = 0; i < 16 && (pal_used >> i) & 1u; i++) {
			}
			if (i < 16) {
				pal[i] = c;	// an entry no pixel uses any more
			} else {	// 16 colors on the screen: the nearest
				uint32_t best = UINT32_MAX;
				for (uint8_t k = 0; k < 16; k++) {
					uint32_t d = color_dist(c, pal[k]);
					if (d < best) {
						best = d;
						i = k;
					}
				}
			}
		}
	}
	pal_used |= (uint16_t)(1u << i);
	last_color = c;
	last_index = i;
	return i;
}

#if CONFIG_FONT_AA
static uint8_t pal_index_blend(color_t c)
{
	int free_n = 16;
	for (uint8_t i = 0; i < pal_n; i++) {
		if (pal[i] == c) {
			pal_used |= (uint16_t)(1u << i);
			return i;
		}
		if ((pal_used >> i) & 1u)
			free_n--;
	}
	if (free_n > PAL_SOLID_RESERVE)
		return pal_index(c);
	uint8_t best_i = 0;
	uint32_t best = UINT32_MAX;
	for (uint8_t k = 0; k < pal_n; k++) {
		if (!((pal_used >> k) & 1u))
			continue;	// free: its color isn't on the screen
		uint32_t d = color_dist(c, pal[k]);
		if (d < best) {
			best = d;
			best_i = k;
		}
	}
	return best_i;
}
#endif
#endif

#if CONFIG_FONT_AA
// a/3 of fg over bg, per channel
static color_t blend(color_t fg, color_t bg, unsigned a)
{
	unsigned r = ((fg >> 11) * a + (bg >> 11) * (3u - a) + 1u) / 3u;
	unsigned g = (((fg >> 5) & 0x3Fu) * a + ((bg >> 5) & 0x3Fu) * (3u - a) + 1u) / 3u;
	unsigned b = ((fg & 0x1Fu) * a + (bg & 0x1Fu) * (3u - a) + 1u) / 3u;
	return (color_t)(r << 11 | g << 5 | b);
}
#endif

bool gfx_init(const hal_display_t *disp)
{
	display = disp;
	pw = width = disp->width;
	ph = height = disp->height;
	fx = fy = 0;
	bpp = disp->bpp;
	ox = disp->inset_left;
	oy = disp->inset_top;
	vw = width - disp->inset_left - disp->inset_right;
	vh = height - disp->inset_top - disp->inset_bottom;
	if (vw < 32 || vh < 32) {	// insets that leave nothing usable: ignore them
		ox = oy = 0;
		vw = width;
		vh = height;
	}
	// The safe area only: every drawing call is clipped to it (gfx_clip, gfx_margins narrow it further), so the
	// frame buffer's coordinates are the safe area's and the insets are the board's to paint (fill_insets). A
	// palette's entry 0 is their color (the clear color, held while anything uses it), which captures need: bpp 4 only
	fb_safe = disp->fb_safe_area && bpp == 4 && disp->fill_insets != NULL && (ox != 0 || oy != 0 || vw != width ||
		  vh != height);
	if (fb_safe) {
		fx = ox;
		fy = oy;
		width = vw;
		height = vh;
		ox = oy = 0;
	}
	stride = bpp == 1 ? (width + 7) / 8 : bpp == 4 ? (width + 1) / 2 : width * 2;
	if ((bpp != 1 && bpp != 16 && (bpp != 4 || !GFX_INDEXED || disp->flush_indexed == NULL)) ||
	    (uint32_t)stride * (uint32_t)height > GFX_FB_BYTES || ph > (int)GFX_MAX_ROWS) {
		width = height = pw = ph = 0;
		vw = vh = 0;
		display = NULL;
		return false;
	}
	margin = margin_sent = 0;	// the frame buffer starts as zeros, the palette's entry 0 black
	insets_dirty = true;
	gfx_clip_off();
#if GFX_INDEXED
	pal_reset(0);		// the frame buffer starts as zeros
	pal_n_sent = 0;
#endif
	all_dirty = true;
	return true;
}

int gfx_width(void) { return vw; }
int gfx_height(void) { return vh; }
int gfx_bpp(void) { return bpp; }
const void *gfx_framebuffer(void) { return fb_words; }

void gfx_clip(int x, int y, int w, int h)
{
	clip_x0 = x < 0 ? ox : ox + x;
	clip_y0 = y < 0 ? oy : oy + y;
	clip_x1 = x + w > vw ? ox + vw : ox + x + w;
	clip_y1 = y + h > vh ? oy + vh : oy + y + h;
}

void gfx_clip_off(void)
{
	clip_x0 = ox;
	clip_y0 = oy;
	clip_x1 = ox + vw;
	clip_y1 = oy + vh;
}

// Fill a span of one row, already clipped
static void span(int x0, int x1, int y, color_t c)
{
	uint8_t *row = (uint8_t *)fb_words + y * stride;
	if (bpp == 16) {
		uint16_t *p = (uint16_t *)row + x0;
		for (int x = x0; x < x1; x++)
			*p++ = c;
#if GFX_INDEXED
	} else if (bpp == 4) {
		uint8_t i = pal_index(c);
		for (int x = x0; x < x1; x++)
			put4(row, x, i);
#endif
	} else {
		for (int x = x0; x < x1; x++) {
			uint8_t m = (uint8_t)(0x80u >> (x & 7));
			if (c)
				row[x >> 3] |= m;
			else
				row[x >> 3] &= (uint8_t)~m;
		}
	}
}

// A panel pixel, already clipped: RGB565 (0 / 1 at bpp 1)
static color_t raw_pixel(int x, int y)
{
	const uint8_t *row = (const uint8_t *)fb_words + y * stride;
	if (bpp == 16)
		return ((const uint16_t *)row)[x];
#if GFX_INDEXED
	if (bpp == 4)
		return pal[(row[x >> 1] >> ((x & 1) ? 0 : 4)) & 0x0Fu];
#endif
	return (row[x >> 3] >> (7 - (x & 7))) & 1u;
}

#if CONFIG_FONT_AA
// An anti-aliased edge pixel: coverage a (1 or 2 of 3) of fg over what is there. On 1 bpp panels ink from 2 up
static void edge_pixel(int x, int y, color_t fg, unsigned a)
{
	if (bpp == 1) {
		if (a >= 2)
			span(x, x + 1, y, fg);
		return;
	}
	color_t c = blend(fg, raw_pixel(x, y), a);
#if GFX_INDEXED
	if (bpp == 4) {
		put4((uint8_t *)fb_words + y * stride, x, pal_index_blend(c));
		return;
	}
#endif
	span(x, x + 1, y, c);
}
#endif

#ifdef GFX_FIT_TRACE
static void trace(gfx_trace_kind_t kind, int x, int y, int w, int h, const char *s)
{
	const int clip[4] = { clip_x0 - ox, clip_y0 - oy, clip_x1 - ox, clip_y1 - oy };
	gfx_draw_trace(kind, x, y, w, h, clip, s);
}
#endif

void gfx_fill(int x, int y, int w, int h, color_t c)
{
#ifdef GFX_FIT_TRACE
	trace(GFX_TRACE_FILL, x, y, w, h, NULL);
#endif
	x += ox;
	y += oy;
	int x0 = x < clip_x0 ? clip_x0 : x;
	int y0 = y < clip_y0 ? clip_y0 : y;
	int x1 = x + w > clip_x1 ? clip_x1 : x + w;
	int y1 = y + h > clip_y1 ? clip_y1 : y + h;
	for (int yy = y0; yy < y1; yy++)
		if (x0 < x1)
			span(x0, x1, yy, c);
}

void gfx_pixel(int x, int y, color_t c)
{
	x += ox;
	y += oy;
	if (x >= clip_x0 && x < clip_x1 && y >= clip_y0 && y < clip_y1)
		span(x, x + 1, y, c);
}

color_t gfx_get_pixel(int x, int y)
{
	if (x < 0 || y < 0 || x >= vw || y >= vh)
		return 0;
	x += ox;
	y += oy;
	return raw_pixel(x, y);
}

void gfx_clear(color_t c)
{
#ifdef GFX_FIT_TRACE
	trace(GFX_TRACE_CLEAR, 0, 0, vw, vh, NULL);
#endif
	margin = c;
#if GFX_INDEXED
	if (bpp == 4) {		// nothing drawn before is left: the palette starts over with c
		pal_reset(c);
		memset(fb_words, 0, (size_t)stride * (size_t)height);
		return;
	}
#endif
	for (int y = 0; y < height; y++)	// the whole panel, margins included
		span(0, width, y, c);
}

// A panel pixel's frame buffer coordinates: false for one in the insets of a safe-area frame buffer
static bool on_fb(int *x, int *y)
{
	*x -= fx;
	*y -= fy;
	return *x >= 0 && *y >= 0 && *x < width && *y < height;
}

void gfx_read_rgb565(uint32_t off, uint8_t *out, size_t n)
{
	uint32_t total = (uint32_t)pw * (uint32_t)ph * 2u;
	for (size_t k = 0; k < n; k++, off++) {
		color_t c = 0;
		if (off < total && bpp != 1) {
			int x = (int)(off / 2u % (uint32_t)pw), y = (int)(off / 2u / (uint32_t)pw);
			c = on_fb(&x, &y) ? raw_pixel(x, y) : margin;
		}
		out[k] = (uint8_t)((off & 1u) ? c >> 8 : c);
	}
}

void gfx_read_packed(uint32_t off, uint8_t *out, size_t n)
{
	if (!fb_safe) {		// the frame buffer is the panel
		uint32_t total = (uint32_t)stride * (uint32_t)height;
		for (size_t k = 0; k < n; k++, off++)
			out[k] = off < total ? ((const uint8_t *)fb_words)[off] : 0;
		return;
	}
	// bpp 4 (gfx_init): two pixels a byte, the insets palette entry 0
	uint32_t pstride = ((uint32_t)pw + 1u) / 2u, total = pstride * (uint32_t)ph;
	for (size_t k = 0; k < n; k++, off++) {
		uint8_t b = 0;
		for (int h = 0; h < 2 && off < total; h++) {
			int x = (int)(off % pstride * 2u) + h, y = (int)(off / pstride);
			if (x < pw && on_fb(&x, &y))
				b |= (uint8_t)((((const uint8_t *)fb_words)[y * stride + (x >> 1)] >> ((x & 1) ? 0 : 4) & 0x0Fu) <<
					       (h ? 0 : 4));
		}
		out[k] = b;
	}
}

void gfx_fb_rect(gfx_fb_rect_t *r)
{
	r->x = (uint16_t)fx;
	r->y = (uint16_t)fy;
	r->w = (uint16_t)width;
	r->h = (uint16_t)height;
	r->stride = (uint32_t)stride;
	r->safe_area = fb_safe;
}

color_t gfx_palette(uint8_t i)
{
	if (bpp == 1)
		return i == 0 ? GFX_PAPER : GFX_INK;
#if GFX_INDEXED
	if (bpp == 4 && i < pal_n)
		return pal[i];
#endif
	return 0;
}

void gfx_hline(int x, int y, int w, color_t c) { gfx_fill(x, y, w, 1, c); }
void gfx_vline(int x, int y, int h, color_t c) { gfx_fill(x, y, 1, h, c); }

// gfx_fill directly, not through the line helpers: one frame less on the deepest drawing path (stack-check.md)
void gfx_rect(int x, int y, int w, int h, color_t c)
{
	gfx_fill(x, y, w, 1, c);
	gfx_fill(x, y + h - 1, w, 1, c);
	gfx_fill(x, y + 1, 1, h - 2, c);
	gfx_fill(x + w - 1, y + 1, 1, h - 2, c);
}

void gfx_round_fill(int x, int y, int w, int h, color_t c)
{
	gfx_fill(x + 1, y, w - 2, h, c);
	gfx_vline(x, y + 1, h - 2, c);
	gfx_vline(x + w - 1, y + 1, h - 2, c);
}

// A line t pixels thick from x0, y0 to x1, y1 (Bresenham), for the icon glyphs
static void seg(int x0, int y0, int x1, int y1, int t, color_t fg)
{
	int dx = x1 > x0 ? x1 - x0 : x0 - x1, dy = y1 > y0 ? y0 - y1 : y1 - y0;
	int sx = x0 < x1 ? 1 : -1, sy = y0 < y1 ? 1 : -1, err = dx + dy;
	for (;;) {
		gfx_fill(x0, y0, t, t, fg);
		if (x0 == x1 && y0 == y1)
			break;
		int e2 = 2 * err;
		if (e2 >= dy) {
			err += dy;
			x0 += sx;
		}
		if (e2 <= dx) {
			err += dx;
			y0 += sy;
		}
	}
}

// The icon glyphs (font.h), in the box of the font's capital H (less a column on the right in the larger fonts), so
// they sit with the text; a space follows them
static void icon_glyph(const font_t *f, int x, int y, uint8_t c, color_t fg)
{
	int top = 0, rows = f->ascent;
	if (font_glyph(f, 'H', &top, &rows) == NULL || rows == 0) {
		top = 1;
		rows = f->ascent - 1;
	}
	int t = f->w >= 12 ? 2 : 1;			// line width
	int l = x, r = x + f->w - 1 - (f->w >= 8 ? 1 : 0), tp = y + top, bt = y + top + rows - 1;
	if (c == 0x87 || c == 0x88) {
		bool up = c == 0x87;
		int cx = l + (r - l + 1 - t) / 2;
		int head = (bt - tp) / 3;
		if (head > (r - l) / 2)
			head = (r - l) / 2;
		if (head < 1)
			head = 1;
		int stem_top = up ? tp + head : tp;
		int stem_bottom = up ? bt : bt - head;
		gfx_fill(cx, stem_top, t, stem_bottom - stem_top + 1, fg);
		int tip = up ? tp : bt;
		int back = up ? tp + head : bt - head;
		seg(cx - head, back, cx, tip, t, fg);
		seg(cx + head, back, cx, tip, t, fg);
		return;
	}
	if (c == 0x86) {
		// Reply: a riser on the right, the bar back along the lower third, the head at its left end
		int mid = tp + (bt - tp) * 2 / 3;
		int head = (r - l) / 2;
		if (head > bt - mid)
			head = bt - mid;
		if (head < 1)
			head = 1;
		gfx_fill(r - t + 1, tp, t, mid - tp + t, fg);
		gfx_fill(l, mid, r - l + 1, t, fg);
		seg(l + head, mid - head, l, mid, t, fg);
		seg(l + head, mid + head, l, mid, t, fg);
		return;
	}
	// An arrow on a tray: up out of it for share, down onto it for download
	int cx = l + (r - l + 1 - t) / 2, head = (r - l) / 2 - (t - 1);
	gfx_fill(l, bt - t + 1, r - l + 1, t, fg);			// the tray
	gfx_fill(l, bt - t - head / 2, t, head / 2 + 1, fg);		// its sides
	gfx_fill(r - t + 1, bt - t - head / 2, t, head / 2 + 1, fg);
	int tip = c == 0x84 ? tp : bt - 2 * t;			// where the arrow points
	gfx_fill(cx, tp, t, bt - 2 * t - tp + (c == 0x84), fg);	// the stem
	int back = c == 0x84 ? tip + head : tip - head;
	seg(cx - head, back, cx, tip, t, fg);				// the head
	seg(cx + head, back, cx, tip, t, fg);
}

static int text(const font_t *f, int x, int y, const char *s, color_t fg, bool opaque, color_t bg);

// The top row of a glyph's ink, from the top of the cell (the cell's top for a blank or missing one)
static int ink_top(const font_t *f, char c)
{
	int top = 0, rows = 0;
	return font_glyph(f, (uint8_t)c, &top, &rows) != NULL && rows > 0 ? top : 0;
}

// The mark over each Latin-1 letter 0xC0..0xFF, for a font without those glyphs (the 5x8 one): a acute, g grave,
// c circumflex, t tilde, u umlaut, r ring, . none (the letter alone, font_fold's)
static const char latin1_mark[] = "gactur..gacugacu.tgactu..gacua.."
				  "gactur..gacugacu.tgactu..gacua.u";

// A letter drawn as its ASCII letter plus a mark from lines (font.h's marked letters, and the Latin-1 letters in a
// font without them). The mark sits in the rows above the letter: below the capitals' top for a small letter, up to
// the cell's top for a capital. With no free row it goes on the letter's top row. kind: v caron, r ring, p the
// apostrophe d and t take beside their ascender (as in print), and latin1_mark's
#ifdef GFX_FIT_TRACE
static int in_mark;	// marked_letter() drawing its base letter
#endif

static void marked_letter(const font_t *f, int x, int y, char letter, char kind, color_t fg)
{
	char base[2] = { letter, 0 };
#ifdef GFX_FIT_TRACE
	in_mark++;	// the base letter is part of the text being drawn, not a text of its own for the layout trace
#endif
	text(f, x, y, base, fg, false, 0);
#ifdef GFX_FIT_TRACE
	in_mark--;
#endif
	bool cap = letter >= 'A' && letter <= 'Z';
	int t = f->w >= 10 ? 2 : 1;			// stroke
	int cx = x + (f->w - 1) / 2;			// the cell's middle column (the left one of two)
	if (kind == 'p') {
		int at = ink_top(f, letter);
		gfx_fill(x + f->w - t, y + at, t, t + (f->h >= 16 ? 2 : 1), fg);	// the cell's last column
		return;
	}
	int top = ink_top(f, letter);
	int zone_top = cap ? 0 : ink_top(f, 'H');
	int room = top - zone_top;			// free rows above the letter
	int bottom = y + (room >= 1 ? top - 1 : top);
	if (room < 1)
		room = 1;				// none: the mark goes on the letter's top row
	int arm = room - 1;				// a stroke's rise, rows above its lowest
	if (arm > f->w / 3)
		arm = f->w / 3;
	switch (kind) {
	case 'r': {					// ring: a small square open in the middle
		int d = room >= 3 ? 3 : 2;
		if (f->w >= 10 && room >= 4)
			d = 4;
		gfx_rect(cx - d / 2 + (f->w % 2 == 0 ? 1 : 0), bottom - d + 1, d, d, fg);
		break;
	}
	case 'u': {					// umlaut: two dots
		int dx = f->w >= 8 ? f->w / 4 : 1;
		gfx_fill(cx - dx, bottom - t + 1, t, t, fg);
		gfx_fill(cx + dx + (f->w % 2 == 0 ? 1 : 0), bottom - t + 1, t, t, fg);
		break;
	}
	case 't':					// tilde: a short wave, or a bar in one row
		gfx_fill(cx - 1, bottom, t, t, fg);
		gfx_fill(cx, arm >= 1 ? bottom - 1 : bottom, t, t, fg);
		gfx_fill(cx + 1, bottom, t, t, fg);
		if (arm >= 1)
			gfx_fill(cx + 2, bottom - 1, t, t, fg);
		break;
	case 'a':					// acute: up to the right
	case 'g':					// grave: up to the left
		if (arm < 1) {
			gfx_fill(cx, bottom, t, t, fg);
			gfx_fill(kind == 'a' ? cx + 1 : cx - 1, bottom, t, t, fg);
			break;
		}
		for (int k = 0; k <= arm; k++)
			gfx_fill(kind == 'a' ? cx + k : cx - k, bottom - k, t, t, fg);
		break;
	default:					// caron (v) and circumflex (c): two arms to a point below or above
		if (arm < 1) {				// one row: the arms' ends and no point
			gfx_fill(cx - 1, bottom, t, t, fg);
			gfx_fill(cx + 1, bottom, t, t, fg);
			break;
		}
		for (int k = 0; k <= arm; k++) {
			int dx = kind == 'c' ? k : arm - k;
			gfx_fill(cx - dx, bottom - arm + k, t, t, fg);
			gfx_fill(cx + dx, bottom - arm + k, t, t, fg);
		}
		break;
	}
}

// Whether a byte is a letter drawn by marked_letter in this font: a marked letter always, a Latin-1 letter with a
// mark where the font has no Latin-1 glyphs
static bool drawn_marked(const font_t *f, uint8_t c)
{
	return font_marked(c) || (FONT_LATIN1 && !f->latin1 && c >= 0xC0u && latin1_mark[c - 0xC0u] != '.');
}

static void draw_marked(const font_t *f, int x, int y, uint8_t c, color_t fg)
{
	if (font_marked(c)) {
		char b = font_marked_base(c);
		marked_letter(f, x, y, b, (b == 'd' || b == 't') ? 'p' : (b == 'u' || b == 'U') ? 'r' : 'v', fg);
	} else {
		marked_letter(f, x, y, font_fold((char)c), latin1_mark[c - 0xC0u], fg);
	}
}

// Extra glyphs a font lacks, drawn from primitives inside the cell at x, y
static void fallback_glyph(const font_t *f, int x, int y, uint8_t c, color_t fg)
{
	if (font_marked(c)) {
		draw_marked(f, x, y, c, fg);
		return;
	}
	int dot = f->w >= 10 ? 2 : 1;
	int base = y + f->ascent;
	switch (c) {
	case 0x80: {	// ellipsis: three dots on the baseline
		int gap = f->w / 3;
		for (int i = 0; i < 3; i++)
			gfx_fill(x + gap / 2 + i * gap, base - dot, dot, dot, fg);
		break;
	}
	case 0x81:	// middle dot
		gfx_fill(x + (f->w - dot * 2) / 2, y + f->ascent / 2 + 1, dot * 2, dot * 2, fg);
		break;
	case 0x82: {	// right arrow
		int mid = y + f->ascent / 2 + 1;
		int len = f->w - 1;
		gfx_hline(x, mid, len, fg);
		for (int i = 1; i <= f->w / 3; i++) {
			gfx_pixel(x + len - 1 - i, mid - i, fg);
			gfx_pixel(x + len - 1 - i, mid + i, fg);
		}
		break;
	}
	case 0x83:	// degree
		gfx_rect(x + 1, y + 1, dot + 2, dot + 2, fg);
		break;
	case 0x84:
	case 0x85:
	case 0x86:
	case 0x87:
	case 0x88:
		icon_glyph(f, x, y, c, fg);
		break;
	default:	// not drawable: a box
		gfx_rect(x + 1, y + 1, f->w - 2, f->ascent - 1, fg);
		break;
	}
}

// Expands the text alternates in s (font.h): every group gives its alternative number level, or its last one. *more
// says whether a higher level would change the result
static size_t alt_expand(const char *s, int level, char *out, size_t cap, bool *more)
{
	size_t n = 0;
	*more = false;
	while (*s) {
		if (*s != TEXT_ALT_OPEN[0]) {
			if (n + 1 < cap)
				out[n++] = *s;
			s++;
			continue;
		}
		s++;
		for (int alt = 0; *s && *s != TEXT_ALT_CLOSE[0]; alt++) {
			const char *end = s;
			while (*end && *end != TEXT_ALT_NEXT[0] && *end != TEXT_ALT_CLOSE[0])
				end++;
			bool last = *end != TEXT_ALT_NEXT[0];
			if (alt == level || (alt < level && last)) {
				for (; s < end; s++)
					if (n + 1 < cap)
						out[n++] = *s;
			}
			if (alt == level && !last)
				*more = true;
			s = last ? end : end + 1;
		}
		if (*s)
			s++;
	}
	if (cap)
		out[n] = 0;
	return n;
}

#if CONFIG_LANG_ZH
#define ALT_TEXT_MAX	160	// a CJK alternative takes 3 bytes a character, so the 96 a Latin-1 catalog needs are not enough
#else
#define ALT_TEXT_MAX	96
#endif

size_t gfx_text_alt(const char *s, int level, char *out, size_t cap, bool *more)
{
	return alt_expand(s, level, out, cap, more);
}

#if CONFIG_LANG_ZH
// A CJK catalog's text is UTF-8 (tools/i18n.py), so the text layer steps a character at a time. Only a three-byte
// sequence is UTF-8: a Chinese catalog has nothing below U+0800, so every other byte is one character the Latin font
// draws (ASCII, one of font.h's glyphs, or a Latin-1 letter: a channel name, a received message and the Spanish and
// Italian catalogs are Latin-1, and must not turn into boxes in a build with the CJK face). A CJK glyph is 16 px wide,
// the height of the 8x16 font, and sits at the bottom of the cell so it shares the Latin baseline.
uint32_t gfx_utf8_next(const char *s, int *len)
{
	const uint8_t *b = (const uint8_t *)s;
	if ((b[0] & 0xF0) == 0xE0 && (b[1] & 0xC0) == 0x80 && (b[2] & 0xC0) == 0x80) {
		uint32_t cp = ((uint32_t)(b[0] & 0x0Fu) << 12) | ((uint32_t)(b[1] & 0x3Fu) << 6) | (uint32_t)(b[2] & 0x3Fu);
		if (cp >= 0x800) {	// not an overlong form
			*len = 3;
			return cp;
		}
	}
	*len = 1;			// ASCII, a glyph byte (0x80..0x9A), or Latin-1 text
	return b[0];
}

// How far a character moves the pen in a font: its Latin cell, or a CJK glyph's 16 (a missing one is a box as wide)
static int char_w(const font_t *f, uint32_t cp)
{
	return cp > 0xFF ? CJK_FONT_W : f->w;
}

static int text_w(const font_t *f, const char *s)
{
	int w = 0;
	while (*s) {
		int seq;
		uint32_t cp = gfx_utf8_next(s, &seq);
		w += char_w(f, cp);
		s += seq;
	}
	return w;
}
#endif

static int text(const font_t *f, int x, int y, const char *s, color_t fg, bool opaque, color_t bg)
{
	char first[ALT_TEXT_MAX];
	if (strchr(s, TEXT_ALT_OPEN[0])) {
		bool more;
		alt_expand(s, 0, first, sizeof first, &more);
		s = first;
	}
#ifdef GFX_FIT_TRACE
	const char *s0 = s;
	int x0 = x;
#endif
#if CONFIG_LANG_ZH
	while (*s) {
		int seq;
		uint32_t cp = gfx_utf8_next(s, &seq);
		int adv = char_w(f, cp);
		int px = x + ox, py = y + oy;	// panel coordinates for the clip tests and spans
		if (px >= clip_x1)
			break;
		if (px + adv <= clip_x0 || py >= clip_y1 || py + f->h <= clip_y0) {
			s += seq;
			x += adv;
			continue;
		}
		if (opaque)
			gfx_fill(x, y, adv, f->h, bg);
		const uint8_t *g;
		int top = 0, rows = 0;
		if (cp > 0xFF) {
			g = cjk_font_glyph(cp);
			top = f->h - CJK_FONT_H;	// the bottom of the cell: on the Latin baseline
			rows = CJK_FONT_H;
			if (top < 0) {			// a cell shorter than the glyph (a layout that must not hold Chinese): clip it to the cell
				rows += top;		// top is negative: the rows above the cell go
				if (g != NULL)
					g += (size_t)(CJK_FONT_H - rows) * CJK_FONT_ROW_BYTES;
				top = 0;
			}
			if (g == NULL)
				gfx_rect(x + 1, y + 1, adv - 2, f->h - 2, fg);	// no glyph: a box
		} else {
			if (drawn_marked(f, (uint8_t)cp)) {
				draw_marked(f, x, y, (uint8_t)cp, fg);
				g = NULL;
			} else {
				g = font_glyph(f, (uint8_t)cp, &top, &rows);
				if (g == NULL)
					fallback_glyph(f, x, y, (uint8_t)cp, fg);
			}
		}
		if (g != NULL) {
			int bytes = cp > 0xFF ? CJK_FONT_ROW_BYTES : (f->w * f->bpp + 7) / 8;
			for (int r = 0; r < rows; r++, g += bytes) {
				int yy = py + top + r;
				if (yy < clip_y0 || yy >= clip_y1)
					continue;
				for (int col = 0; col < adv; col++) {
#if CONFIG_FONT_AA
					unsigned a = (cp <= 0xFF && f->bpp == 2) ?
						     (g[col >> 2] >> (6 - 2 * (col & 3))) & 3u :
						     (g[col >> 3] & (0x80u >> (col & 7))) ? 3u : 0;
#else
					unsigned a = (g[col >> 3] & (0x80u >> (col & 7))) ? 3u : 0;
#endif
					int xx = px + col;
					if (a == 0 || xx < clip_x0 || xx >= clip_x1)
						continue;
#if CONFIG_FONT_AA
					if (a != 3) {
						edge_pixel(xx, yy, fg, a);
						continue;
					}
#endif
					span(xx, xx + 1, yy, fg);
				}
			}
		}
		s += seq;
		x += adv;
	}
#else
	int bytes = (f->w * f->bpp + 7) / 8;
	for (; *s; s++, x += f->w) {
		int px = x + ox, py = y + oy;	// panel coordinates for the clip tests and spans
		if (px >= clip_x1)
			break;
		if (px + f->w <= clip_x0 || py >= clip_y1 || py + f->h <= clip_y0)
			continue;
		if (opaque)
			gfx_fill(x, y, f->w, f->h, bg);
		if (drawn_marked(f, (uint8_t)*s)) {
			draw_marked(f, x, y, (uint8_t)*s, fg);
			continue;
		}
		int top, rows;
		const uint8_t *g = font_glyph(f, (uint8_t)*s, &top, &rows);
		if (g == NULL) {
			fallback_glyph(f, x, y, (uint8_t)*s, fg);
			continue;
		}
		for (int r = 0; r < rows; r++, g += bytes) {
			int yy = py + top + r;
			if (yy < clip_y0 || yy >= clip_y1)
				continue;
			for (int col = 0; col < f->w; col++) {
#if CONFIG_FONT_AA
				unsigned a = f->bpp == 2 ? (g[col >> 2] >> (6 - 2 * (col & 3))) & 3u :
					     (g[col >> 3] & (0x80u >> (col & 7))) ? 3u : 0;
#else
				unsigned a = (g[col >> 3] & (0x80u >> (col & 7))) ? 3u : 0;
#endif
				int xx = px + col;
				if (a == 0 || xx < clip_x0 || xx >= clip_x1)
					continue;
#if CONFIG_FONT_AA
				if (a != 3) {
					edge_pixel(xx, yy, fg, a);
					continue;
				}
#endif
				span(xx, xx + 1, yy, fg);
			}
		}
	}
#endif
#ifdef GFX_FIT_TRACE
	// The whole text's width, not the cells drawn: the loop stops at the clip's edge, so a glyph that starts past it
	// is dropped without a pixel cut, and a trace of the drawn cells alone hid that from the layout check ("CC12"
	// shown as "CC1" at the screen's edge, #837). After the glyph cells gfx_text_bg fills
	if (in_mark == 0) {
		trace(GFX_TRACE_TEXT, x0, y, gfx_text_width(f, s0), f->h, s0);
	}
#endif
	return x;
}

int gfx_text(const font_t *f, int x, int y, const char *s, color_t fg)
{
	return text(f, x, y, s, fg, false, 0);
}

int gfx_text_bg(const font_t *f, int x, int y, const char *s, color_t fg, color_t bg)
{
	return text(f, x, y, s, fg, true, bg);
}

int gfx_text_width(const font_t *f, const char *s)
{
#if CONFIG_LANG_ZH
	char first[ALT_TEXT_MAX];
	if (strchr(s, TEXT_ALT_OPEN[0])) {
		bool more;
		alt_expand(s, 0, first, sizeof first, &more);
		s = first;
	}
	return text_w(f, s);
#else
	if (strchr(s, TEXT_ALT_OPEN[0])) {
		char first[ALT_TEXT_MAX];
		bool more;
		return (int)alt_expand(s, 0, first, sizeof first, &more) * f->w;
	}
	return (int)strlen(s) * f->w;
#endif
}

// The Latin cut: the start and the end, one glyph for the ellipsis between them (the start gets the odd one)
static void fit_latin(const font_t *f, const char *s, int max_w, char *out, size_t out_len)
{
	size_t fit = max_w <= 0 ? 0 : (size_t)(max_w / f->w);
	if (fit > out_len - 1)
		fit = out_len - 1;
	size_t n = strlen(s);
	if (n <= fit) {
		memcpy(out, s, n + 1);
		return;
	}
	if (fit == 0) {
		out[0] = 0;
		return;
	}
	size_t keep = fit - 1;
	size_t head = (keep + 1) / 2, tail = keep - head;
	memcpy(out, s, head);
	out[head] = GLYPH_ELLIPSIS[0];
	memcpy(out + head + 1, s + n - tail, tail);
	out[fit] = 0;
}

#if CONFIG_LANG_ZH
// True when the text holds a character only the CJK face can draw
static bool has_wide(const char *s)
{
	while (*s) {
		int seq;
		if (gfx_utf8_next(s, &seq) > 0xFF)
			return true;
		s += seq;
	}
	return false;
}

// The CJK cut: at the end, one whole character at a time, never inside one (docs/spec/ui.md 2.5). Chinese has no spaces
// to cut at the middle, and the start of a short line carries its meaning
static void fit_cjk(const font_t *f, const char *s, int max_w, char *out, size_t out_len)
{
	size_t n = strlen(s);
	size_t cap = out_len - 1;
	if (text_w(f, s) <= max_w) {
		if (n > cap) {			// a buffer too small for the whole text: cut whole characters
			n = cap;
			while (n > 0 && ((uint8_t)s[n] & 0xC0u) == 0x80u)
				n--;
		}
		memcpy(out, s, n);
		out[n] = 0;
		return;
	}
	int room = max_w - f->w;		// the ellipsis takes a cell
	if (room <= 0) {
		out[0] = 0;
		return;
	}
	int w = 0;
	n = 0;
	while (s[n]) {
		int seq;
		uint32_t cp = gfx_utf8_next(s + n, &seq);
		int adv = char_w(f, cp);
		if (w + adv > room || n + (size_t)seq > cap)
			break;
		w += adv;
		n += (size_t)seq;
	}
	memcpy(out, s, n);
	if (n < cap)
		out[n++] = GLYPH_ELLIPSIS[0];
	out[n] = 0;
}

// The end cut: keep the start and shorten at the end, at a word for Latin text and at a whole character for Chinese (a
// message preview, a text page's last line, a row's label). A line without a wide character keeps the word cut every
// other language has, so an English or Spanish screen looks the same in a build with the CJK face
void gfx_text_fit_end(const font_t *f, const char *s, int max_w, char *out, size_t out_len)
{
	if (out_len == 0)
		return;
	if (has_wide(s)) {
		fit_cjk(f, s, max_w, out, out_len);
#ifdef GFX_FIT_TRACE
		if (strcmp(s, out) != 0)
			gfx_fit_trace(s, out);
#endif
		return;
	}
	size_t n = strlen(s), fit = max_w <= 0 ? 0 : (size_t)(max_w / f->w);
	if (fit >= out_len)
		fit = out_len - 1;
	if (n <= fit) {
		memcpy(out, s, n + 1);
		return;
	}
	if (fit == 0) {
		out[0] = 0;
		return;
	}
	size_t keep = fit - 1;
	size_t cut = keep;
	while (cut > 0 && s[cut] != ' ')
		cut--;
	if (cut >= keep / 2)
		keep = cut;			// end at a word unless that throws away more than half
	while (keep > 0 && s[keep - 1] == ' ')
		keep--;
	memcpy(out, s, keep);
	out[keep] = GLYPH_ELLIPSIS[0];
	out[keep + 1] = 0;
#ifdef GFX_FIT_TRACE
	gfx_fit_trace(s, out);
#endif
}
#endif

void gfx_text_fit(const font_t *f, const char *src, int max_w, char *out, size_t out_len)
{
	if (out_len == 0)
		return;
	// The longest set of alternates that fits; the last one is what gets shortened below
	char alt[ALT_TEXT_MAX];
	const char *s = src;
	if (strchr(src, TEXT_ALT_OPEN[0])) {
		bool more = true;
		for (int level = 0; more; level++) {
			bool next;
			alt_expand(src, level, alt, sizeof alt, &next);
			more = next;
			// It has to fit the space and the buffer: out_len - 1 bytes, whatever their width
#if CONFIG_LANG_ZH
			if (text_w(f, alt) <= max_w && strlen(alt) <= out_len - 1)
#else
			if ((int)strlen(alt) * f->w <= max_w && strlen(alt) <= out_len - 1)
#endif
				break;
		}
		s = alt;
	}
#if CONFIG_LANG_ZH
	// A line with Chinese is cut at the end; a line of Latin keeps the middle cut every other language has
	if (has_wide(s))
		fit_cjk(f, s, max_w, out, out_len);
	else
#endif
		fit_latin(f, s, max_w, out, out_len);
#ifdef GFX_FIT_TRACE
	if (strcmp(s, out) != 0)	// only a text that was actually shortened (the simulator lists them)
		gfx_fit_trace(s, out);
#endif
}

void gfx_icon_battery(int x, int y, int w, int h, uint8_t pct, color_t outline, color_t fill)
{
	int nub = h >= 8 ? 2 : 1;
	int body = w - nub;
	gfx_rect(x, y, body, h, outline);
	gfx_fill(x + body, y + h / 4, nub, h - 2 * (h / 4), outline);
	int inner = body - 4;
	int lit = pct >= 100 ? inner : (inner * pct + 50) / 100;
	if (pct > 0 && lit == 0)
		lit = 1;
	gfx_fill(x + 2, y + 2, lit, h - 4, fill);
}

void gfx_icon_bars(int x, int y, int w, int h, uint8_t count, uint8_t lit, color_t on, color_t off)
{
	if (count == 0)
		return;
	int pitch = (w + 1) / count;	// bar plus one pixel gap
	int bw = pitch - 1 < 1 ? 1 : pitch - 1;
	for (int i = 0; i < count; i++) {
		int bh = h * (i + 1) / count;
		if (bh < 1)
			bh = 1;
		color_t c = i < lit ? on : off;
		if (i < lit || off != on)
			gfx_fill(x + i * pitch, y + h - bh, bw, bh, c);
	}
}

int gfx_pill(const font_t *f, int x, int y, int h, const char *s, color_t fg, color_t bg)
{
	int pad = f->w >= 8 ? 4 : 3;
	int w = gfx_text_width(f, s) + 2 * pad;
	gfx_round_fill(x, y, w, h, bg);
	gfx_text(f, x + pad, y + (h - f->h + 1) / 2, s, fg);
	return w;
}

static uint32_t hash_row(int y)
{
	const uint8_t *p = (const uint8_t *)fb_words + y * stride;
	uint32_t h = 2166136261u;	// FNV-1a
	for (int i = 0; i < stride; i++)
		h = (h ^ p[i]) * 16777619u;
	return h;
}

static void (*rest_hook)(void);

void gfx_set_rest(void (*rest)(void))
{
	rest_hook = rest;
}

static void send_rows(int y0, int y1)
{
#if GFX_INDEXED
	if (bpp == 4) {
		display->flush_indexed(fb_words, pal_sent, (uint16_t)y0, (uint16_t)y1);
		return;
	}
#endif
	display->flush(fb_words, (uint16_t)y0, (uint16_t)y1);
}

// In bands that end on a multiple of GFX_SEND_ROWS, so a panel written in 8-row pages never gets a page twice
static void send(int y0, int y1)
{
	while (y0 < y1) {
		int y = (y0 / GFX_SEND_ROWS + 1) * GFX_SEND_ROWS;

		if (y > y1)
			y = y1;
		send_rows(y0, y);
		y0 = y;
		if (rest_hook != NULL)
			rest_hook();
	}
}

void gfx_flush(void)
{
	if (display == NULL)
		return;
#if GFX_INDEXED
	if (bpp == 4) {		// an entry that changed color changes rows the hashes can't see
		for (int i = 0; i < pal_n_sent; i++)
			if (pal[i] != pal_sent[i])
				all_dirty = true;
		memcpy(pal_sent, pal, sizeof pal);
		pal_n_sent = pal_n;
	}
#endif
	// The insets of a safe-area frame buffer: painted with the first frame and when the background changed, not with
	// every frame the palette made all_dirty (entry 0, their color, only changes with the background). Every panel row
	// has some of them (the left and right ones), so a copy elsewhere gets every row again
	if (fb_safe && (insets_dirty || margin != margin_sent)) {
		display->fill_insets(margin);
		margin_sent = margin;
		insets_dirty = false;
#if CONFIG_NET_WEBCTL
		gfx_rows_mark_all();
#endif
	}
	int band = -1;
	for (int y = 0; y < height; y++) {
		uint32_t h = hash_row(y);
		bool changed = all_dirty || h != row_hash[y];
		row_hash[y] = h;
#if CONFIG_NET_WEBCTL
		if (changed)
			row_new[(y + fy) >> 3] |= (uint8_t)(1u << ((y + fy) & 7));
#endif
		if (changed && band < 0)
			band = y;
		if (!changed && band >= 0) {
			send(band, y);
			band = -1;
		}
	}
	if (band >= 0)
		send(band, height);
	all_dirty = false;
	frames_done = frames_begun;
}

void gfx_frame_begin(void)
{
	frames_begun++;
}

bool gfx_frame_idle(uint32_t *frames)
{
	uint32_t b = frames_begun;
	*frames = b;
	return b == frames_done;
}

#if CONFIG_NET_WEBCTL
int gfx_row_next(int from)
{
	for (int y = from < 0 ? 0 : from; y < ph; y++)
		if (row_new[y >> 3] & (1u << (y & 7)))
			return y;
	return -1;
}

void gfx_rows_take(int from, int to)
{
	for (int y = from; y <= to && y < ph; y++)
		row_new[y >> 3] &= (uint8_t)~(1u << (y & 7));
}

void gfx_rows_mark_all(void)
{
	memset(row_new, 0xFF, sizeof row_new);
}
#endif

void gfx_invalidate(void)
{
	all_dirty = true;
	insets_dirty = true;
}

static volatile uint32_t hold_until;

void gfx_hold(uint32_t until_ms)
{
	hold_until = until_ms;
}

bool gfx_held(uint32_t now_ms)
{
	return hold_until != 0 && (int32_t)(hold_until - now_ms) > 0;
}
