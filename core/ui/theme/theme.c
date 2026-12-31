// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The theme interpreter (docs/spec/theme.md 4): walks a screen's records in one loop with a stack of four frames. A
// container is a rectangle along one axis with a cursor at each end; each child takes its size from the start, or from
// the end when it is marked so, and a stack child that would pass the end cursor is left out. No recursion, no loop a
// table can make endless: every count comes from the pack
#include <string.h>
#include "theme.h"
#include "theme_cfg.h"
#include "ui/fmt.h"
#include "ui/gfx.h"

// Record kinds and text overflow rules (theme.md 3.1, tools/theme.py writes the same numbers)
enum { K_STACK, K_ROW, K_ONEOF, K_TEXT, K_RULE, K_METER, K_BAR, K_LIST };
enum { O_FIT, O_DROP = 2, O_WRAP };
// Extension record flags: a split text's head or tail part, the plate, and in bits 3-4 the split's slot
enum { X_HEAD = 1, X_TAIL = 2, X_PLATE = 4, X_SIZE_FIRST = 32 };

#include "theme_pack.inc"	// theme_pack: the tables (tools/theme.py)

static const uint8_t *table;	// the active table's header

static uint16_t rd16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }

// A record as stored: its first byte, a byte saying which of the other seven follow, then those (the rest are 0).
// Returns where the next one starts
static const uint8_t *unpack(const uint8_t *p, uint8_t r[8])
{
	r[0] = p[0];
	uint8_t m = p[1];
	p += 2;
	for (int j = 1; j < 8; j++, m >>= 1)
		r[j] = (m & 1) ? *p++ : 0;
	return p;
}

void theme_select(uint8_t scale)
{
#if THEME_TABLES == 1	// one display, one text scale: nothing to choose
	(void)scale;
	table = theme_pack + rd16(theme_pack + 24 + 6);
#else
	// The table with the most of the scale's changes (a change that changes nothing on a display has no table of its
	// own), of those the largest that fits, drawn from the top left
	const uint8_t *best = NULL;
	int bs = -1;
	for (int i = 0; i < theme_pack[12]; i++) {
		const uint8_t *d = theme_pack + 24 + 8 * i;
		int w = rd16(d), h = rd16(d + 2), sc = d[4] & 0xC0;
		bool mono = (d[4] & 0x3F) == 1;
		if ((sc & ~scale) != 0 || mono != (gfx_bpp() == 1) || w > gfx_width() || h > gfx_height())
			continue;
		int score = ((sc >> 6 & 1) + (sc >> 7)) << 20 | w * h;	// the most of the scale's changes; w * h < 2^20
		if (score > bs) {
			best = theme_pack + rd16(d + 6);
			bs = score;
		}
	}
	if (best == NULL)	// nothing fits: the first table, clipped by gfx
		best = theme_pack + rd16(theme_pack + 24 + 6);
	table = best;
#endif
}

const font_t *theme_role_font(uint8_t role)
{
	return ui_cell_font(table[role & 7]);
}

uint8_t theme_ui(uint8_t i)
{
	return table[18 + i];
}

typedef struct {
	int16_t a0, a1;		// the cursors along the axis
	int16_t c, cw;		// the cross axis: where it starts and how wide it is
	uint8_t left;		// records of the subtree still to come
	uint8_t kind;		// K_STACK, K_ROW or K_ONEOF
	uint8_t done;		// a one-of: a child drawn; a stack sharing its parent's cursor: 1
	uint8_t base;		// a row with a shared baseline: that role + 1
} frame_t;

static color_t tok(uint8_t t)
{
	return ((const color_t *)&ui_col)[t < sizeof ui_col / sizeof(color_t) ? t : 1];
}

static bool cond_ok(uint8_t c, uint32_t flags)
{
	if (c == 0)
		return true;
	bool on = (c & 0x7F) <= 32 && ((flags >> ((c & 0x7F) - 1)) & 1u);
	return (c & 0x80) ? !on : on;
}

// The lines t takes wrapped in f at width w, up to max + 1; a word wider than w: max + 1
static int wrap_n(const font_t *f, const char *t, int w, int max)
{
	char line[64];
	int n = 0;
	for (const char *p = t; *p; p++) {
		size_t k = strcspn(p, " ");
		if ((int)k * f->w > w)
			return max + 1;
		p += k;
		if (*p == 0)
			break;
	}
	while (*t && n <= max) {
		t = ui_wrap_line(f, t, w, line, sizeof line);
		n++;
	}
	return n;
}

// The next font size down: 16x32, 12x24, 8x16, 6x12, 5x8; the larger list text's 9x18 to 8x16
static uint8_t cell_down(uint8_t c)
{
	return c == 5 ? 2 : c > 0 ? (uint8_t)(c - 1) : 0;
}

// A text record's font and lines: down a font size at a time (shrink) until the text fits w, its shorter forms first
// at each size. out gets the form chosen, up to its break mark; *lvl its alternate
static const font_t *text_font(const uint8_t *r, const uint8_t *x, const char *buf, int w, int h, int lead,
	int *lines, char *out, size_t cap, int *lvl)
{
	int shrink = (r[3] >> 3) & 3, ov = r[3] & 7;
	int maxl = x != NULL && x[0] ? x[0] : 1;
	uint8_t cell = table[(r[3] >> 5) & 7], least = cell;
	for (int k = 0; k < shrink; k++)
		least = cell_down(least);
	*lines = 1;
	*lvl = 0;
	for (int k = 0;; k++) {
		const font_t *g = ui_cell_font(cell);
		bool more = true, ok = false;
		if (ov == O_WRAP) {
			// a text in forms: each in turn at this size, the longest first (out gets it)
			const char *t = buf;
			for (*lvl = 0; more && !ok; ++*lvl) {
				more = strchr(buf, TEXT_ALT_OPEN[0]) != NULL;
				if (more) {
					gfx_text_alt(buf, *lvl, out, cap, &more);
					t = out;
				}
				// one line a size or two down before two lines: a name reads best whole; size first (large text):
				// one size down at most, then two lines
				int l = maxl > 1 && wrap_n(ui_cell_font((x[2] & X_SIZE_FIRST) ? cell_down(table[(r[3] >> 5) & 7]) :
					least), t, w, 1) <= 1 ? 1 : maxl;
				int fl = h < 0 ? l : (h + lead) / (g->h + lead);	// the lines the height has room for
				if (fl < l)
					l = fl > 0 ? fl : 1;
				*lines = l;
				ok = fl > 0 && wrap_n(g, t, w, l) <= l;
			}
			--*lvl;
		} else {
			for (*lvl = 0; more && !ok; ++*lvl) {
				gfx_text_alt(buf, *lvl, out, cap, &more);
				out[strcspn(out, TEXT_BREAK)] = 0;
				ok = gfx_text_width(g, out) <= w;
			}
			--*lvl;
		}
		if (ok || k >= shrink || cell == least)
			return g;
		// the same font a size down (a build without the largest): not a step
		while (cell != least && ui_cell_font(cell) == g)
			cell = cell_down(cell);
	}
}

void theme_draw(uint8_t screen, const radio_view_t *v, const ui_state_t *s, int y0, int y1)
{
	const uint8_t *rec = NULL;
	int n = 0;
	for (int i = 0; i < table[16]; i++) {
		const uint8_t *d = table + 24 + 4 * i;
		if (d[0] == screen) {
			rec = theme_pack + rd16(d + 2);
			n = d[1];
		}
	}
	uint32_t flags = theme_flags(v, s);
	int lead = table[17];
	frame_t fr[4];
	int top = 0;
	fr[0] = (frame_t){ .a0 = (int16_t)y0, .a1 = (int16_t)y1, .c = 0, .cw = (int16_t)gfx_width(), .left = (uint8_t)n,
		.kind = K_STACK, .done = 2 };
	char buf[THEME_TEXT_MAX], out[64];
	uint8_t slot[4] = { 0 };	// a split text's alternate, from its head part to its tail
	theme_ctx_t ctx = { v, s, NULL, 0 };

	uint8_t r[8], xb[8];
	for (int i = 0; i < n;) {
		rec = unpack(rec, r);
		const uint8_t *x = NULL;
		if (r[5] & 0x80) {
			rec = unpack(rec, xb);
			x = xb;
		}
		int kind = r[0] & 15, sub = kind <= K_ONEOF ? r[3] : 0, self = 1 + (x != NULL);
		frame_t *p = &fr[top];
		int ptop = top;
		bool vert = p->kind != K_ROW, end = (r[0] & 0x40) != 0, fill = (r[0] & 0x80) != 0;
		bool show = cond_ok(r[1], flags) && (x == NULL || cond_ok(x[3], flags)) && !(p->kind == K_ONEOF && p->done) &&
			!(kind <= K_ONEOF && top == 3);	// no frame left: a table nested deeper is left out (theme.py refuses one)
		int gap = table[8 + (r[5] & 7)];
		const font_t *f = theme_role_font(r[3] >> 5);
		int len = r[6], room = p->a1 - p->a0 - gap, lines = 1;
		if (vert) {	// a height: pixels, or with bit 7 lines of a role, from this table's font (theme.md 6)
			len = r[7] & 0x80 ? (r[7] >> 3 & 15) * theme_role_font(r[7])->h : r[7];
		}
		int w = vert ? p->cw : room;
		uint8_t tone = 0;
		bool share = kind == K_ONEOF || (kind == K_STACK && vert && len == 0 && !fill);
		if (show && kind == K_TEXT) {
			ctx.f = f;
			ctx.w = w;
			sbuf_t b;
			sb_init(&b, buf, sizeof buf);
			tone = theme_field(r[2], &b, &ctx);
			int part = x != NULL ? x[2] : 0, lvl = 0;
			if (part & X_TAIL) {	// what the head's alternate has after its break mark
				bool more;
				gfx_text_alt(buf, slot[(part >> 3) & 3], out, sizeof out, &more);
				const char *t = strstr(out, TEXT_BREAK);
				str_copy(buf, sizeof buf, t != NULL ? t + 1 : "");
			}
			int ov = r[3] & 7;
			if (ov == O_WRAP)	// wrapped whole: a split text's break mark is a space between its parts
				for (char *c = strchr(buf, TEXT_BREAK[0]); c != NULL; c = strchr(c, TEXT_BREAK[0]))
					*c = ' ';
			if (buf[0] != 0) {
				f = text_font(r, x, buf, w, vert ? room : -1, lead, &lines, out, sizeof out, &lvl);
				if (ov == O_WRAP && strchr(buf, TEXT_ALT_OPEN[0]) != NULL)
					str_copy(buf, sizeof buf, out);	// the form chosen
			}
			if (part & X_HEAD)
				slot[(part >> 3) & 3] = (uint8_t)lvl;
			if (buf[0] == 0 || (ov != O_WRAP && out[0] == 0)) {
				show = false;	// an empty field takes no room
			} else {
				if (ov == O_DROP && gfx_text_width(f, out) > w)
					show = false;
				if (ov == O_WRAP) {
					int fit = vert ? (room + lead) / (f->h + lead) : 1, need = wrap_n(f, buf, w, lines);
					lines = need < lines ? need : lines;
					if (lines > fit)
						lines = fit > 0 ? fit : 1;
				}
				if (len == 0 && vert)
					len = lines * (f->h + lead) - lead;
				if (len == 0 && !vert && !fill) {
					gfx_text_fit(f, out, room, buf, sizeof buf);
					len = gfx_text_width(f, buf);
					if (x != NULL && x[1] * f->w > len)	// a least width, in cells
						len = x[1] * f->w;
				}
			}
		}
		if (fill)
			len = room;
		int pos = end ? p->a1 - gap - len : p->a0 + gap;
		if (vert && kind == K_STACK && !end && ((r[5] >> 3) & 3) == 1 && p->a1 - pos > len)
			pos += (p->a1 - pos - len) / 2;	// a centered stack: in the middle of the room left
		if (show && !share && (pos < p->a0 || pos + len > p->a1)) {
			show = false;	// past the end: left out, as a line that no longer fits
			if (p->kind == K_STACK)
				p->a0 = p->a1;	// and what follows it in the stack: never a later line in its place
		}
		if (show) {
			if (p->kind == K_ONEOF)
				p->done = 1;
			int bx = vert ? p->c : pos, by = vert ? pos : p->c, bw = vert ? p->cw : len, bh = vert ? len : p->cw;
			color_t col = tok(tone ? tone : r[4]);
			if (kind <= K_ONEOF) {
				// A container: its frame. A stack without a height, and a one-of, share the parent's cursor
				frame_t *c = &fr[++top];
				if (share) {
					*c = *p;
					c->done = 0;
					if (end)	// its own gap from what comes before it
						c->a1 = (int16_t)(p->a1 - gap);
					else
						c->a0 = (int16_t)(p->a0 + gap);
				} else {
					bool cv = kind != K_ROW;
					*c = (frame_t){ .a0 = (int16_t)(cv ? by : bx), .a1 = (int16_t)(cv ? by + bh : bx + bw),
						.c = (int16_t)(cv ? bx : by), .cw = (int16_t)(cv ? bw : bh), .done = 2 };
				}
				c->kind = (uint8_t)kind;
				c->left = (uint8_t)sub;
				c->base = kind == K_ROW ? r[4] : 0;
			} else if (kind == K_TEXT) {
				if (p->kind == K_ROW && p->base)
					by += theme_role_font((uint8_t)(p->base - 1))->ascent - f->ascent;
				if ((r[3] & 7) == O_WRAP) {
					const char *t = buf;
					for (int l = 0; l < lines && *t; l++) {
						const char *next = ui_wrap_line(f, t, bw, out, sizeof out);
						if (l == lines - 1 && *next)
							ui_fit_end(f, t, bw, out, sizeof out);
						gfx_text(f, bx, by + l * (f->h + lead), out, col);
						t = next;
					}
				} else {
					gfx_text_fit(f, out, bw, buf, sizeof buf);	// the form chosen, cut only where none fits
					int tw = gfx_text_width(f, buf), align = (r[5] >> 3) & 3;
					int tx = align == 2 ? bx + bw - tw : align == 1 ? bx + (bw - tw) / 2 : bx;
					if (x != NULL && (x[2] & X_PLATE))
						gfx_text_bg(f, tx, by, buf, ui_col.bg, col);
					else
						gfx_text(f, tx, by, buf, col);
				}
			} else if (kind == K_RULE) {
				if (r[2])
					gfx_hline(bx, by + bh / 2 - 1, bw, tok(r[4] ? r[4] : 3));
			} else if (kind == K_METER || kind == K_BAR) {
				ctx.f = f;
				ctx.w = bw;
				int32_t val = theme_value(r[2], &ctx);
				if (kind == K_METER) {
					ui_draw_meter(bx, by + f->h / 4, bw, f->h / 2, (int16_t)val);
				} else if (val >= 0) {
					// a bar of a value in thousandths: outlined, filled as far as the value, half the role's cell
					// high (less where its own line is lower), centered in its box
					int hh = f->h / 2 < bh ? f->h / 2 : bh - 1, yy = by + (bh - hh) / 2;
					gfx_rect(bx, yy, bw, hh, tok(3));
					gfx_fill(bx + 1, yy + 1, (int)((bw - 2) * (val > 1000 ? 1000 : val) / 1000), hh - 2, col);
				}
			} else if (kind == K_LIST) {
				// Entries left to right a cell apart, the first always, each next where it fits whole
				ctx.f = f;
				int xx = bx;
				for (int e = 0; e < 16; e++) {
					uint8_t t = 0;
					bool dot = false;
					sbuf_t b;
					sb_init(&b, buf, sizeof buf);
					ctx.w = bx + bw - xx;
					if (!theme_list(r[2], e, &b, &ctx, &t, &dot))
						break;
					if (buf[0] == 0)
						continue;
					int need = gfx_text_width(f, buf) + (dot ? gfx_text_width(f, GLYPH_DOT) : 0);
					if (e > 0 && xx + need > bx + bw)
						continue;
					if (dot) {	// a temporary change: the dot and the chip in warn
						t = THEME_C_WARN;
						xx = gfx_text(f, xx, by, GLYPH_DOT, ui_col.warn);
					}
					xx = gfx_text(f, xx, by, buf, tok(t ? t : r[4])) + f->w;
				}
			}
			if (!share) {
				if (end)
					p->a1 = (int16_t)pos;
				else
					p->a0 = (int16_t)(pos + len);
			}
		}
		// This record, and a hidden container's subtree, off every frame it was inside; close the frames it ends
		int used = self + (show && kind <= K_ONEOF ? 0 : sub);
		i += used;
		for (int k = self; k < used; k++)	// a hidden container's subtree: passed over
			rec = unpack(rec, xb);
		for (int k = 0; k <= ptop; k++)
			fr[k].left = (uint8_t)(fr[k].left > used ? fr[k].left - used : 0);
		while (top > 0 && fr[top].left == 0) {
			frame_t *c = &fr[top--];
			if (c->done != 2) {	// shared the parent's cursor: hand it back
				fr[top].a0 = c->a0;
				fr[top].a1 = c->a1;
			}
		}
	}
}
