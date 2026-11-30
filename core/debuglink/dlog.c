// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The dlog() ring (see dlog.h). A call stores a binary record, and dlog_read formats it as "<ms> message\n". The ring
// holds whole records; overflow drops them from the old end.
//
// A record: its length u8 (this byte included), the ms clock u32, the format's address, then the arguments as
// dl_fmt.h's stored arguments. A string in the image's read-only data is kept as its address, any other (RAM, a stack,
// flash that can be rewritten) is copied.
#include <stdarg.h>
#include <stdbool.h>
#include <string.h>
#include "debuglink/dlog.h"
#include "debuglink/dl_fmt.h"
#include "hal_time.h"

#if CONFIG_DEBUGLINK

#ifdef DLOG_NO_RTOS	// host tests, which also say which strings are constant
#define LOCK()
#define UNLOCK()
bool dlog_str_is_const(const char *s);
#else
#include "FreeRTOS.h"
#include "task.h"
#define LOCK()		taskENTER_CRITICAL()
#define UNLOCK()	taskEXIT_CRITICAL()

extern const char __rodata_start[], __rodata_end[];	// from every application linker script

static bool dlog_str_is_const(const char *s)
{
	return (uintptr_t)s >= (uintptr_t)__rodata_start && (uintptr_t)s < (uintptr_t)__rodata_end;
}
#endif

#define REC_HDR	(1u + sizeof(uint32_t) + sizeof(const char *))
// Header and arguments. Room for a copied line of DLOG_LINE_MAX characters and the words a line can show; past it a
// string is cut and later arguments are left out
#define REC_MAX	128u
_Static_assert(REC_MAX < DLOG_RING_BYTES && REC_MAX <= UINT8_MAX, "dlog record size");

static uint8_t ring[DLOG_RING_BYTES];
static uint16_t head, tail, used;	// write at head, read at tail
static uint32_t dropped_lines;

static uint16_t ring_add(uint16_t at, size_t n)
{
	size_t i = at + n;
	return (uint16_t)(i >= DLOG_RING_BYTES ? i - DLOG_RING_BYTES : i);
}

static void remove_oldest(void)
{
	uint8_t n = ring[tail];
	tail = ring_add(tail, n);
	used = (uint16_t)(used - n);
}

// Append to the record being written, dropping old records as room is needed (there is always an older one: a record
// is much smaller than the ring)
static void put(const void *src, size_t n)
{
	const uint8_t *p = src;

	for (size_t i = 0; i < n; i++) {
		if (used == DLOG_RING_BYTES) {
			remove_oldest();
			dropped_lines++;
		}
		ring[head] = p[i];
		head = ring_add(head, 1);
		used++;
	}
}

// A %s argument in at most room bytes. Returns the bytes written, 0 when it doesn't fit
static size_t put_str(const char *s, size_t room)
{
	uint8_t n = DL_ARG_STR_PTR;

	if (s == NULL || dlog_str_is_const(s)) {
		if (room < 1u + sizeof(s)) {
			return 0;
		}
		put(&n, 1);
		put(&s, sizeof(s));
		return 1u + sizeof(s);
	}
	if (room < 1u) {
		return 0;
	}
	size_t max = room - 1u < DLOG_LINE_MAX ? room - 1u : DLOG_LINE_MAX;
	for (n = 0; n < max && s[n] != '\0'; n++) {
	}
	put(&n, 1);
	put(s, n);
	return 1u + n;
}

void (dlog)(const char *fmt, ...)
{
	uint32_t ms = hal_millis();
	uint8_t len = 0;	// set once the record is whole
	size_t n = REC_HDR;
	va_list ap;

	va_start(ap, fmt);
	LOCK();
	uint16_t start = head;
	put(&len, 1);
	put(&ms, sizeof(ms));
	put(&fmt, sizeof(fmt));
	for (const char *f = fmt; *f != '\0'; f++) {
		if (*f != '%') {
			continue;
		}
		dl_spec_t sp;
		f = dl_spec_parse(f + 1, &sp);
		if (sp.conv == '\0') {
			break;
		}
		size_t took;
		if (sp.conv == 's') {
			took = put_str(va_arg(ap, const char *), REC_MAX - n);
		} else if (sp.conv == 'd' || sp.conv == 'i' || sp.conv == 'u' || sp.conv == 'x' || sp.conv == 'X' ||
			   sp.conv == 'c') {
			uint32_t v = dl_va_word(&ap, &sp);
			took = REC_MAX - n >= sizeof(v) ? sizeof(v) : 0;
			put(&v, took);
		} else {
			continue;	// no argument
		}
		if (took == 0) {
			break;
		}
		n += took;
	}
	ring[start] = (uint8_t)n;
	UNLOCK();
	va_end(ap);
}

// One record as its line, "<ms> message\n"
static size_t format_record(char line[DLOG_LINE_MAX + 14], const uint8_t *rec, size_t len)
{
	uint32_t ms;
	const char *fmt;

	memcpy(&ms, rec + 1, sizeof(ms));
	memcpy(&fmt, rec + 1 + sizeof(ms), sizeof(fmt));
	size_t n = dl_fmt(line, 12, "%u ", (unsigned)ms);
	n += dl_fmt_stored(line + n, DLOG_LINE_MAX + 1u, fmt, rec + REC_HDR, len - REC_HDR);
	for (size_t i = 0; i < n; i++) {	// one line per call: embedded newlines become spaces
		if (line[i] == '\n' || line[i] == '\r') {
			line[i] = ' ';
		}
	}
	line[n++] = '\n';
	return n;
}

// Out of line: its record and line buffers stay off the link task's deeper chains
__attribute__((noinline)) size_t dlog_read(char *buf, size_t cap, uint8_t *more, uint32_t *dropped)
{
	size_t out = 0;

	LOCK();
	*dropped = dropped_lines;
	dropped_lines = 0;
	UNLOCK();
	for (;;) {
		uint8_t rec[REC_MAX];
		char line[DLOG_LINE_MAX + 14];

		LOCK();
		if (used == 0) {
			UNLOCK();
			break;
		}
		size_t len = ring[tail];
		for (size_t i = 0; i < len; i++) {
			rec[i] = ring[ring_add(tail, i)];
		}
		uint32_t drops = dropped_lines;
		UNLOCK();

		size_t n = format_record(line, rec, len);	// outside the critical section: it takes a while
		if (out + n > cap) {
			break;
		}

		LOCK();
		bool kept = dropped_lines == drops;	// else an overflow took it meanwhile: it counts as dropped
		if (kept) {
			remove_oldest();
		}
		UNLOCK();
		if (kept) {
			memcpy(buf + out, line, n);
			out += n;
		}
	}
	*more = used > 0;
	return out;
}

#endif
