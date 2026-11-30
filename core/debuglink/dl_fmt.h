// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// A tiny printf subset for the debug link's text replies and dlog(): no libc printf (flash, stack, reentrancy).
//
//   %d %i %u %x %X %s %c %%   with an optional '0' flag, a width (1..20) and an ignored 'l' modifier (32-bit values;
//                             int and long are the same size on every target and on the host tests' ILP32/LP64 the
//                             'l' forms read a long). No floats, no precision.
//
// No RTOS and no board globals: the host tests build it.
#ifndef DL_FMT_H
#define DL_FMT_H

#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// One conversion of the subset, read the same way by the formatter and by dlog()'s capture
typedef struct {
	char conv;	// the conversion character; '\0': the format ended inside it
	char pad;
	uint8_t width;
	bool is_long;
} dl_spec_t;
// Read the conversion after a '%' (f points past it); returns where its conversion character is
const char *dl_spec_parse(const char *f, dl_spec_t *s);
// Take the argument of a d i u x X c conversion from a call's list, as the 32-bit word it prints
uint32_t dl_va_word(va_list *ap, const dl_spec_t *s);

// Stored arguments (dlog()'s records), in format order and unaligned: a d i u x X c word is 4 bytes; a string is a
// length byte and that many characters (no NUL), or DL_ARG_STR_PTR and the pointer itself
#define DL_ARG_STR_PTR	0xFFu
// As dl_vfmt, with the arguments stored that way in len bytes. Arguments past len print as 0 or nothing
size_t dl_fmt_stored(char *buf, size_t cap, const char *fmt, const uint8_t *args, size_t len);

// Format into buf (cap bytes, always NUL terminated when cap > 0). Returns the characters written (no NUL),
// truncated to cap - 1
size_t dl_vfmt(char *buf, size_t cap, const char *fmt, va_list ap);
size_t dl_fmt(char *buf, size_t cap, const char *fmt, ...) __attribute__((format(printf, 3, 4)));

// An appending text buffer for key=value records. full is set once something did not fit (the record is cut at the
// last whole line that fitted)
typedef struct {
	char *buf;
	size_t cap;	// bytes available (no NUL is kept: the text goes out with its length)
	size_t len;
	bool full;
} dl_text_t;

void dl_text_init(dl_text_t *t, char *buf, size_t cap);
// Append one formatted piece; a piece that does not fit whole is dropped and full set
void dl_text(dl_text_t *t, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
// key=value\n with a string value; control characters and '\n' in the value become '?'
void dl_text_kv_str(dl_text_t *t, const char *key, const char *value);
// A 1e-7 degree value as text, -12.3456789, into buf; returns buf. Text, not a dl_text piece, so a caller's line
// stays one piece: a reply that fills drops it whole rather than cutting it after the key
#define DL_DEG_LEN 13	// "-214.7483648" and its NUL
const char *dl_deg(char buf[DL_DEG_LEN], int32_t e7);
// key=<degrees>\n, as dl_deg writes them
void dl_text_deg(dl_text_t *t, const char *key, int32_t e7);
// s as a JSON string. Codeplug names are Latin-1 (U+0000-U+00FF): a byte from 0x7F up is written as \u00XX, so the
// text stays ASCII and valid JSON (RFC 8259 8.1)
void dl_json_str(dl_text_t *t, const char *s);

// GET_VIEW's filter and page (docs/spec/debuglink.md 3.7), in place on text of whole lines: the section= line (and a
// truncated= line), then the lines that start with prefix (plen 0: every line), less the first offset bytes of those
// (from the first line that starts at or past it), whole lines up to limit bytes in all, and "more=<the next offset>"
// when lines were left. A page's first line goes whole even when longer than limit, where the text has room for it
// and more=. Returns the new length (never more than len + DL_VIEW_MORE_MAX)
#define DL_VIEW_MORE_MAX	12u	// "more=65535\n" and a byte to spare
#define DL_VIEW_PAGE_MIN	64u	// the smallest page GET_VIEW makes: the section= line and more= fit
size_t dl_view_page(char *text, size_t len, const char *prefix, size_t plen, uint16_t offset, uint16_t limit);

#endif
