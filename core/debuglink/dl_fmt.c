// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The debug link's printf subset (see dl_fmt.h)
#include <string.h>
#include "debuglink/dl_fmt.h"
#include "support/name_utf8.h"

typedef struct {
	char *p;
	char *end;	// the last byte, kept for the NUL
} out_t;

static void put_c(out_t *o, char c)
{
	if (o->p < o->end) {
		*o->p++ = c;
	}
}

static void put_num(out_t *o, uint32_t v, bool neg, unsigned base, bool upper, char pad, int width)
{
	const char *digits = upper ? "0123456789ABCDEF" : "0123456789abcdef";
	char t[12];
	int n = 0;

	do {
		t[n++] = digits[v % base];
		v /= base;
	} while (v != 0 && n < (int)sizeof(t));
	int len = n + (neg ? 1 : 0);
	if (neg && pad == '0') {
		put_c(o, '-');
	}
	for (; width > len; width--) {
		put_c(o, pad);
	}
	if (neg && pad != '0') {
		put_c(o, '-');
	}
	while (n > 0) {
		put_c(o, t[--n]);
	}
}

size_t dl_vfmt(char *buf, size_t cap, const char *fmt, va_list ap)
{
	if (cap == 0) {
		return 0;
	}
	out_t o = { buf, buf + cap - 1 };
	const char *prefix_end = fmt;

	for (const char *f = fmt; *f != '\0'; f++) {
		if (*f == DL_FMT_PREFIX) {
			prefix_end = f;
			continue;
		}
		if (*f != '%') {
			put_c(&o, *f);
			if (*f == '\n' && f[1] != '\0') {
				for (const char *q = fmt; q < prefix_end; q++) {
					put_c(&o, *q);
				}
			}
			continue;
		}
		f++;
		char pad = ' ';
		int width = 0;
		bool is_long = false;

		if (*f == '0') {
			pad = '0';
			f++;
		}
		while (*f >= '0' && *f <= '9') {
			width = width * 10 + (*f - '0');
			f++;
		}
		if (width > 20) {
			width = 20;
		}
		while (*f == 'l') {
			is_long = true;
			f++;
		}
		switch (*f) {
		case 'd':
		case 'i': {
			long v = is_long ? va_arg(ap, long) : va_arg(ap, int);
			bool neg = v < 0;
			uint32_t u = neg ? (uint32_t)(-(v + 1)) + 1u : (uint32_t)v;
			put_num(&o, u, neg, 10, false, pad, width);
			break;
		}
		case 'u':
		case 'x':
		case 'X': {
			uint32_t v = is_long ? (uint32_t)va_arg(ap, unsigned long) : va_arg(ap, unsigned int);
			put_num(&o, v, false, *f == 'u' ? 10u : 16u, *f == 'X', pad, width);
			break;
		}
		case 'c':
			put_c(&o, (char)va_arg(ap, int));
			break;
		case 's': {
			const char *s = va_arg(ap, const char *);
			if (s == NULL) {
				s = "(null)";
			}
			int n = 0;
			for (const char *q = s; *q != '\0'; q++) {
				n++;
			}
			for (; width > n; width--) {
				put_c(&o, ' ');
			}
			while (*s != '\0') {
				put_c(&o, *s++);
			}
			break;
		}
		case '%':
			put_c(&o, '%');
			break;
		case '\0':
			f--;	// a lone '%' at the end
			break;
		default:	// unknown conversion: shown as is
			put_c(&o, '%');
			put_c(&o, *f);
			break;
		}
	}
	*o.p = '\0';
	return (size_t)(o.p - buf);
}

size_t dl_fmt(char *buf, size_t cap, const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	size_t n = dl_vfmt(buf, cap, fmt, ap);
	va_end(ap);
	return n;
}

void dl_text_init(dl_text_t *t, char *buf, size_t cap)
{
	t->buf = buf;
	t->cap = cap;
	t->len = 0;
	t->full = false;
}

void dl_text(dl_text_t *t, const char *fmt, ...)
{
	va_list ap;
	size_t room = t->cap - t->len;

	if (t->full || room < 2) {
		t->full = true;
		return;
	}
	// Formatted in place (its NUL lands inside the room); a piece that fills the room may have been cut, so it
	// counts as not fitting and is dropped
	va_start(ap, fmt);
	size_t n = dl_vfmt(t->buf + t->len, room, fmt, ap);
	va_end(ap);
	if (n >= room - 1) {
		t->full = true;
		return;
	}
	t->len += n;
}

void dl_text_kv_str(dl_text_t *t, const char *key, const char *value)
{
	char v[40];
	size_t n = 0;

	for (const char *s = value; *s != '\0' && n < sizeof(v) - 1; s++) {
		unsigned char c = (unsigned char)*s;
		v[n++] = (c < 0x20 || c == 0x7F) ? '?' : (char)c;
	}
	v[n] = '\0';
	dl_text(t, "%s=%s\n", key, v);
}

const char *dl_deg(char buf[DL_DEG_LEN], int32_t e7)
{
	uint32_t m = e7 < 0 ? 0u - (uint32_t)e7 : (uint32_t)e7;
	dl_fmt(buf, DL_DEG_LEN, "%s%u.%07u", e7 < 0 ? "-" : "", (unsigned)(m / 10000000u), (unsigned)(m % 10000000u));
	return buf;
}

void dl_text_deg(dl_text_t *t, const char *key, int32_t e7)
{
	char d[DL_DEG_LEN];
	dl_text(t, "%s=%s\n", key, dl_deg(d, e7));
}

void dl_json_str(dl_text_t *t, const char *s)
{
	int len;

	dl_text(t, "\"");
	for (; *s != '\0'; s += len) {
		uint32_t cp = name_utf8_next(s, &len);
		if (cp == '"' || cp == '\\')
			dl_text(t, "\\%c", (int)cp);
		else if (cp < 0x20u || cp >= 0x7Fu)
			dl_text(t, "\\u%04x", (unsigned)cp);
		else
			dl_text(t, "%c", (int)cp);
	}
	dl_text(t, "\"");
}

size_t dl_view_page(char *text, size_t len, const char *prefix, size_t plen, uint16_t offset, uint16_t limit)
{
	size_t out = 0, pos = 0, at = 0;
	size_t room = limit > DL_VIEW_MORE_MAX ? limit - DL_VIEW_MORE_MAX : 0;
	bool cut = false, sent = false;
	while (at < len) {
		size_t end = at;
		while (end < len && text[end] != '\n') {
			end++;
		}
		size_t n = (end < len ? end + 1 : end) - at;	// the line with its newline
		// The section= line on every page, and truncated=1 (the reply buffer cut the section) on the last
		bool head = (n >= 8 && memcmp(text + at, "section=", 8) == 0) ||
			    (n >= 10 && memcmp(text + at, "truncated=", 10) == 0);
		bool keep = head || plen == 0 || (n >= plen && memcmp(text + at, prefix, plen) == 0);
		if (keep && !head) {
			if (pos < offset) {
				keep = false;	// an earlier page's: counted, not sent
			} else if (out + n > room && (sent || out + n + DL_VIEW_MORE_MAX > len)) {
				cut = true;	// (a page's first line goes whole even when longer, where the text has room)
				break;
			} else {
				sent = true;
			}
			pos += n;
		}
		if (keep) {
			memmove(text + out, text + at, n);	// out <= at: compaction only moves left
			out += n;
		}
		at += n;
	}
	if (cut) {
		out += dl_fmt(text + out, DL_VIEW_MORE_MAX, "more=%u\n", (unsigned)pos);
	}
	return out;
}
