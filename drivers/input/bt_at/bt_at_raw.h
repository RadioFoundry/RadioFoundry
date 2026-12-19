// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// One AT line to the Bluetooth module from the bench, and the bytes the module sends back for a while after it
// (DL_CMD_BT, docs/spec/debuglink.md 3.32): how a module's commands are found on a radio. Pure (no RTOS, no UART):
// the debug link queues a line, the board sends it from its key scan when the session lets it, and its UART interrupt
// hands every received byte here as well as to the parser (bt_at.h), which still acts on them. The host tests run it.
//
// A line is printable ASCII, starts with "AT" and is at most BT_AT_RAW_LINE_MAX bytes; the board adds CR LF. A line
// naming BAUD is refused: a module told another rate no longer understands the radio until its supply is cut, and
// some keep the rate across that.
//
// One line at a time: a second one while the first waits is busy. Recording starts at the send and runs
// BT_AT_RAW_MS; the first BT_AT_RAW_KEEP bytes are kept and `got` counts them all, so a reply cut short shows.
//
// The dump (bt_at_raw_stream): every byte the module sends, for as long as it runs, into rx as a ring that each read
// empties; a byte that finds the ring full is counted in `lost`. The bench reads several times a second, far faster
// than the module talks.
#ifndef BT_AT_RAW_H
#define BT_AT_RAW_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define BT_AT_RAW_LINE_MAX	60u	// the line without its CR LF
#ifndef BT_AT_RAW_KEEP
#define BT_AT_RAW_KEEP		256u	// reply bytes kept (a board short of RAM keeps fewer)
#endif
#define BT_AT_RAW_MS		2000u	// how long after the send bytes are recorded

enum { BT_AT_RAW_OK, BT_AT_RAW_BUSY, BT_AT_RAW_BAD };

typedef struct {
	char line[BT_AT_RAW_LINE_MAX + 3u];	// the line, CR LF and NUL
	volatile uint8_t queued;		// the line's length with CR LF while it waits, 0 when none
	volatile bool recording;		// the interrupt keeps bytes (bt_at_raw_byte)
	uint32_t t;				// when the line went out
	volatile uint16_t got;			// bytes received since the send (counts past BT_AT_RAW_KEEP)
	uint8_t rx[BT_AT_RAW_KEEP];
	volatile bool stream;			// the dump runs: rx is a ring
	volatile uint16_t head, tail;		// the ring's write and read places
	volatile uint16_t lost;			// bytes that found the ring full
} bt_at_raw_t;

static inline void bt_at_raw_init(bt_at_raw_t *r)
{
	memset(r, 0, sizeof(*r));
}

// A send into a serial tunnel: "AT+ADATA=0C,NNN" CR LF (channel C 0 or 1), then exactly NNN bytes of any value (the far device's, not
// the module's), and no CR LF after them
#define BT_AT_RAW_ADATA_HEAD	17u
static inline bool bt_at_raw_adata(const char *s, size_t n)
{
	if (n <= BT_AT_RAW_ADATA_HEAD || n > BT_AT_RAW_LINE_MAX || memcmp(s, "AT+ADATA=0", 10u) != 0 || (s[10] != '0' && s[10] != '1') || s[11] != ',' ||
	    s[15] != '\r' || s[16] != '\n') {
		return false;
	}
	size_t len = 0;
	for (size_t i = 12; i < 15u; i++) {
		if (s[i] < '0' || s[i] > '9') {
			return false;
		}
		len = len * 10u + (size_t)(s[i] - '0');
	}
	return len == n - BT_AT_RAW_ADATA_HEAD;
}

// Whether a line may go to the module: "AT", printable ASCII, no BAUD; or a tunnel send (bt_at_raw_adata)
static inline bool bt_at_raw_valid(const char *s, size_t n)
{
	if (bt_at_raw_adata(s, n)) {
		return true;
	}
	if (n < 2u || n > BT_AT_RAW_LINE_MAX || s[0] != 'A' || s[1] != 'T') {
		return false;
	}
	for (size_t i = 0; i < n; i++) {
		if (s[i] < 0x20 || s[i] > 0x7E) {
			return false;
		}
	}
	for (size_t i = 0; i + 4u <= n; i++) {
		if (memcmp(s + i, "BAUD", 4u) == 0) {
			return false;
		}
	}
	return true;
}

// From the debug link's task: queue a line (BT_AT_RAW_*). The length is published last, so the key scan never takes a
// line half written
static inline uint8_t bt_at_raw_queue(bt_at_raw_t *r, const char *s, size_t n)
{
	if (!bt_at_raw_valid(s, n)) {
		return BT_AT_RAW_BAD;
	}
	if (r->queued != 0) {
		return BT_AT_RAW_BUSY;
	}
	memcpy(r->line, s, n);
	if (bt_at_raw_adata(s, n)) {
		r->line[n] = '\0';
		r->queued = (uint8_t)n;	// the payload goes as it is
		return BT_AT_RAW_OK;
	}
	r->line[n] = '\r';
	r->line[n + 1u] = '\n';
	r->line[n + 2u] = '\0';
	r->queued = (uint8_t)(n + 2u);
	return BT_AT_RAW_OK;
}

// From the key scan, with the UART interrupt masked, right before the line goes out: recording starts over. Returns the
// line's length with CR LF (0: nothing queued)
static inline uint8_t bt_at_raw_take(bt_at_raw_t *r, uint32_t now)
{
	uint8_t n = r->queued;
	if (n != 0) {
		r->got = 0;
		r->t = now;
		r->recording = true;
	}
	return n;
}

// Record without sending (the bench listens for lines the module sends by itself), with the UART interrupt masked
static inline void bt_at_raw_listen(bt_at_raw_t *r, uint32_t now)
{
	r->got = 0;
	r->t = now;
	r->recording = true;
}

// After the line went out: the next one may be queued
static inline void bt_at_raw_sent(bt_at_raw_t *r)
{
	r->queued = 0;
}

// From the UART interrupt: every byte the module sends
static inline void bt_at_raw_byte(bt_at_raw_t *r, uint8_t c)
{
	if (r->stream) {
		uint16_t next = (uint16_t)((r->head + 1u) % BT_AT_RAW_KEEP);
		if (next == r->tail) {
			if (r->lost < UINT16_MAX) {
				r->lost++;
			}
		} else {
			r->rx[r->head] = c;
			r->head = next;
		}
		return;
	}
	if (!r->recording) {
		return;
	}
	if (r->got < BT_AT_RAW_KEEP) {
		r->rx[r->got] = c;
	}
	if (r->got < UINT16_MAX) {
		r->got++;
	}
}

// From the key scan: recording ends BT_AT_RAW_MS after the send
static inline void bt_at_raw_tick(bt_at_raw_t *r, uint32_t now)
{
	if (r->recording && now - r->t >= BT_AT_RAW_MS) {
		r->recording = false;
	}
}

// What was recorded, with the UART interrupt masked: up to cap bytes into out; *got the count received, *waiting the
// line not sent yet, *recording still listening. Returns the bytes copied
// The dump on or off, with the UART interrupt masked: the ring starts empty
static inline void bt_at_raw_stream(bt_at_raw_t *r, bool on)
{
	r->head = 0;
	r->tail = 0;
	r->lost = 0;
	r->recording = false;
	r->stream = on;
}

// While the dump runs a read empties the ring (*got: the bytes lost so far, *recording true)
static inline uint16_t bt_at_raw_read(bt_at_raw_t *r, uint8_t *out, uint16_t cap, uint16_t *got, bool *waiting,
				      bool *recording)
{
	if (r->stream) {
		uint16_t n = 0;
		while (n < cap && r->tail != r->head) {
			out[n++] = r->rx[r->tail];
			r->tail = (uint16_t)((r->tail + 1u) % BT_AT_RAW_KEEP);
		}
		*got = r->lost;
		*waiting = r->queued != 0;
		*recording = true;
		return n;
	}
	uint16_t g = r->got;
	uint16_t n = g < BT_AT_RAW_KEEP ? g : (uint16_t)BT_AT_RAW_KEEP;
	if (n > cap) {
		n = cap;
	}
	memcpy(out, r->rx, n);
	*got = g;
	*waiting = r->queued != 0;
	*recording = r->recording;
	return n;
}

#endif
