// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// A Bluetooth module's AT lines (drivers/bluetooth): presence, the APRS board and both versions, the three PTT
// sources and the hand mic's keys in the data tunnel, payloads read by their length, the data link, the
// board's binary APRS frames, a dropped link or a restarted module releasing PTT, and bad bytes and long lines, a byte
// stream through the tunnels and its answers, scans, links and their kinds, the user's requests as lines and the data
// link's rings. Then the session (bt_at_session.h): probe, a restart for a module that
// doesn't answer, the set-up (all of it, or the first steps only), on and off
#include <stdio.h>
#include "bluetooth/cmd_at/bt_at_session.h"
#include "bluetooth/cmd_at/bt_at_ctl.h"
#include "bluetooth/cmd_at/bt_cmd_at_probe.h"
#include "bluetooth/bt_stream.h"

static int failures;

#define CHECK(cond) do { if (!(cond)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); failures++; } } while (0)

// The command set's own state beside the shared one, as bt_cmd_at.c keeps it: one module at a time
static bt_at_t at;

static void test_init(bt_t *b)
{
	bt_init(b);
	bt_at_init(&at);
}

// A stream chunk's header, as the device layer frames it (bt_dev.c): 0 none due
static uint8_t stream_next(bt_stream_t *s, bt_t *b, uint32_t now, char *head)
{
	return bt_stream_next(s, b, now) ? bt_at_reply_header(&at, b, head, s->out_n) : 0u;
}

static void feed_n(bt_t *b, const uint8_t *p, size_t n)
{
	for (size_t i = 0; i < n; i++) {
		bt_at_byte(&at, b, p[i]);
	}
}

static void feed(bt_t *b, const char *s)
{
	feed_n(b, (const uint8_t *)s, strlen(s));
}

// The core allowed every linked device everything (bt_allow)
static void allow_all(bt_t *b)
{
	for (uint8_t i = 0; i < b->links; i++) {
		CHECK(bt_allow(b, b->linked[i].addr, HAL_BT_USE_ALL));
	}
	b->data_uses = HAL_BT_USE_ALL;
}

// An +ADATA line and its payload, as the module sends them
static void tunnel(bt_t *b, const char *payload)
{
	char head[32];
	snprintf(head, sizeof(head), "+ADATA:01,%u\r\n", (unsigned)strlen(payload));
	feed(b, head);
	feed(b, payload);
}

// No byte for BT_STALL_MS (the last one at 5000, as the device layer stamps a skip's bytes)
static void quiet_line(bt_t *b)
{
	bt_skip_mark(b, 5000);
	bt_stall(b, 5000);
	bt_stall(b, 5000 + BT_STALL_MS);
	CHECK(b->in == BT_IN_LINE);
}

static void test_presence(void)
{
	bt_t b;
	test_init(&b);
	CHECK(!b.present);
	feed(&b, "\r\n+VER:ET12_AQQX_V10043\r\n");
	CHECK(b.present && !at.aprs_board && b.lines == 1 && b.errors == 0);
	CHECK(strcmp(b.module_ver, "ET12_AQQX_V10043") == 0 && at.board_ver[0] == '\0');
	CHECK(b.reply == BT_R_VER);
	test_init(&b);
	feed(&b, "ERR\r\n");
	CHECK(b.present && b.reply == BT_R_ERR);
	// the board in front: its version, then the module's
	test_init(&b);
	feed(&b, "+VER:APRSV200ET12_AQQX_V10043\r\n");
	CHECK(b.present && at.aprs_board);
	CHECK(strcmp(at.board_ver, "V200") == 0 && strcmp(b.module_ver, "ET12_AQQX_V10043") == 0);
	test_init(&b);
	feed(&b, "+VER:APRSV106ET12_AQQX_V19043\r\n");
	CHECK(strcmp(at.board_ver, "V106") == 0 && strcmp(b.module_ver, "ET12_AQQX_V19043") == 0);
	// the board without its own version
	test_init(&b);
	feed(&b, "+VER:APRSET12\r\n");
	CHECK(at.aprs_board && at.board_ver[0] == '\0' && strcmp(b.module_ver, "ET12") == 0);
}

static void test_ptt_sources(void)
{
	bt_t b;
	test_init(&b);
	// A PTT button the core hasn't allowed (a device that linked unasked): its key is seen, not used
	feed(&b, "+CONN=112233445566,PTT\r\n+PTTKEY=1\r\n");
	CHECK(b.fob_ptt && !bt_ptt(&b));
	static const uint8_t fob[6] = { 0x11, 0x22, 0x33, 0x44, 0x55, 0x66 }, other[6] = { 1, 2, 3, 4, 5, 6 };
	CHECK(!bt_allow(&b, other, HAL_BT_USE_PTT));	// not linked
	CHECK(bt_allow(&b, fob, HAL_BT_USE_AUDIO) && !bt_ptt(&b));	// allowed audio only
	CHECK(bt_allow(&b, fob, HAL_BT_USE_PTT) && bt_ptt(&b));
	feed(&b, "+PTTKEY=0\r\n");
	CHECK(!bt_ptt(&b));
	// the module prints ':'
	feed(&b, "+PTTKEY:1\r\n");
	CHECK(b.fob_ptt);
	feed(&b, "+PTTKEY:0\r\n");
	CHECK(!b.fob_ptt);
	// the hands-free button toggles for the one classic device allowed PTT; 0 clears
	static const uint8_t hs[6] = { 0x11, 0x22, 0x33, 0x44, 0x55, 0x77 };
	feed(&b, "+CONN=112233445577,AG\r\n");
	CHECK(bt_allow(&b, hs, HAL_BT_USE_PTT));
	feed(&b, "+HFREQ:1\r\n");
	CHECK(b.hf_ptt);
	feed(&b, "+HFREQ:1\r\n");
	CHECK(!b.hf_ptt);
	feed(&b, "+HFREQ:1\r\n+HFREQ:0\r\n");
	CHECK(!b.hf_ptt);
	// the hand microphone's lines come in the tunnel; the same text outside it does nothing
	feed(&b, "+PTT=P\r\n");
	CHECK(!b.mic_ptt);
	tunnel(&b, "+PTT=P\r\n");
	CHECK(b.mic_ptt);
	tunnel(&b, "+PTT=R");		// without a line end: the length ends the payload
	CHECK(!b.mic_ptt);
	// a line after the payload is the module's again
	tunnel(&b, "+PTT=P\r\n");
	feed(&b, "+PTTKEY=1\r\n");
	CHECK(b.mic_ptt && b.fob_ptt && b.in == BT_IN_LINE);
	CHECK(b.errors == 0);
}

static void test_keys(void)
{
	bt_t b;
	test_init(&b);
	// 03 / 04: Monitor held from the press to the release
	tunnel(&b, "+KEY=03\r\n");
	CHECK(b.key == 3 && b.key_events == 1 && b.monitor);
	tunnel(&b, "+KEY=04\r\n");
	CHECK(b.key == 4 && !b.monitor);
	// 01 / 02: the knob forward and back, taken once
	tunnel(&b, "+KEY=01\r\n+KEY=01\r\n+KEY=02\r\n+KEY=01\r\n");
	CHECK(b.key == 1 && b.key_events == 6);
	CHECK(bt_detents(&b) == 2 && bt_detents(&b) == 0);
	// codes out of range do nothing; a malformed one makes the payload someone else's data
	tunnel(&b, "+KEY=05\r\n");
	CHECK(b.key == 1 && b.key_events == 6 && bt_detents(&b) == 0);
	tunnel(&b, "+KEY=1\r\n");
	CHECK(b.key_events == 6);
	// the hand mic asking for a radio
	tunnel(&b, "+BT MIC\r\n");
	CHECK(b.mic_hello);
	// a restart lets go of Monitor
	tunnel(&b, "+KEY=03\r\n");
	feed(&b, "+READY\r\n");
	CHECK(!b.monitor);
}

// Payloads are read by their length: bytes that look like line ends, '+' or anything else inside one are data
static void test_payloads(void)
{
	bt_t b;
	test_init(&b);
	CHECK(!bt_linked(&b));
	const uint8_t kiss[] = { 0xC0, 0x00, '+', 'X', '\n', 'O', 'K', '\r', '\n', 0xC0 };
	feed(&b, "+ADATA:01,10\r\n");
	feed_n(&b, kiss, sizeof(kiss));
	CHECK(b.in == BT_IN_LINE && b.data_link && b.lines == 1 && b.errors == 0);
	CHECK(b.reply == BT_R_NONE);	// the "OK" inside wasn't a reply
	// the first payload is a data link (a phone's serial link prints no +CONN)
	CHECK(b.data_link && bt_linked(&b));
	// the LE tunnel too, with a payload longer than the kept bytes
	test_init(&b);
	char big[BT_AT_DATA_MAX];
	memset(big, 'x', sizeof(big));
	feed(&b, "+DATA:00,99\r\n");
	feed_n(&b, (const uint8_t *)big, sizeof(big));
	feed(&b, "+PTTKEY=1\r\n");
	CHECK(b.data_link && b.fob_ptt && b.errors == 0);
	// a send: OK keeps the data link, ERR takes it down
	char head[BT_AT_SEND_HEADER];
	bt_at_send_header(&b, head, 9);
	CHECK(memcmp(head, "AT+ADATA=01,009\r\n", BT_AT_SEND_HEADER) == 0 && b.send_wait);
	feed(&b, "OK\r\n");
	CHECK(b.data_link && !b.send_wait);
	bt_at_send_header(&b, head, 300);
	CHECK(memcmp(head, "AT+ADATA=01,300\r\n", BT_AT_SEND_HEADER) == 0);
	feed(&b, "ERR\r\n");
	CHECK(!b.data_link && !bt_linked(&b));
	// an ERR with no send waiting changes nothing
	tunnel(&b, "x");
	feed(&b, "ERR\r\n");
	CHECK(b.data_link);
	// a length of 0 isn't a payload; one no module sends whole is dropped until the line is quiet
	test_init(&b);
	feed(&b, "+ADATA:01,0\r\n+PTTKEY=1\r\n");
	CHECK(b.in == BT_IN_LINE && !b.data_link && b.fob_ptt);
	feed(&b, "+ADATA:01,1000\r\n+PTTKEY=0\r\n");
	CHECK(b.in == BT_IN_SKIP && !b.data_link && !b.fob_ptt);	// the release may have been lost
}

static uint8_t stream[64];
static unsigned nstream;

static void stream_byte(uint8_t c)
{
	if (nstream < sizeof(stream)) {
		stream[nstream++] = c;
	}
}

// One error in a steady transfer (a host's writes 40 ms apart, polled every 10 ms) costs that write, not the session
static void test_skip_steady(void)
{
	bt_t b;
	test_init(&b);
	b.data_byte = stream_byte;
	nstream = 0;
	feed(&b, "+CONN:2E955A00ABCD,SPP\r\n");
	allow_all(&b);
	uint32_t now = 1000;
	for (int w = 0; w < 6; w++) {
		feed(&b, "+DATA:00,4\r\nab");
		if (w == 1) {
			bt_at_error(&at, &b);	// a framing error in the second write
		}
		feed(&b, "cd");
		for (int p = 0; p < 4; p++) {
			bt_stall(&b, now);
			now += 10;
		}
	}
	CHECK(nstream == 5 * 4 + 2 && b.in == BT_IN_LINE);	// the damaged write's bytes before the error, then 5 whole
	// A poll whose time was read before a byte the interrupt stamped later: no quiet, the skip goes on
	bt_skip(&b);
	bt_skip_mark(&b, 2003);
	bt_stall(&b, 2000);
	CHECK(b.in == BT_IN_SKIP);
	bt_stall(&b, 2003 + BT_SKIP_QUIET_MS);
	CHECK(b.in == BT_IN_LINE);
}

// A byte stream through the tunnels (a serial link carrying the debug link): every payload byte, binary too, in order,
// nothing of the lines around them; the answer goes back in the tunnel the last payload came in
static void test_stream(void)
{
	bt_t b;
	test_init(&b);
	b.data_byte = stream_byte;
	nstream = 0;
	const uint8_t req[] = { 0xA5, 0x5A, 0x01, 0x07, 0x02, 0x00, '\r', '\n' };
	feed(&b, "+CONN=0123456789AB,SPP\r\n+ADATA:00,8\r\n");
	feed_n(&b, req, sizeof(req));
	feed(&b, "\r\nOK\r\n+ADATA:00,2\r\n");
	feed_n(&b, (const uint8_t *)"\x34\x12", 2);
	feed(&b, "\r\n");
	CHECK(nstream == 10 && memcmp(stream, req, sizeof(req)) == 0 && stream[8] == 0x34 && stream[9] == 0x12);
	CHECK(at.tunnel_ch == 0 && !b.data_le && b.errors == 0 && b.reply == BT_R_OK);
	char head[BT_AT_SEND_HEADER];
	CHECK(bt_at_reply_header(&at, &b, head, 224) == 17u && memcmp(head, "AT+ADATA=00,224\r\n", 17) == 0 && b.send_wait);
	// The LE tunnel: answered in its own kind, its channel kept
	feed(&b, "+DATA:07,1\r\nZ");
	CHECK(nstream == 11 && stream[10] == 'Z' && at.tunnel_ch == 7 && b.data_le);
	CHECK(bt_at_reply_header(&at, &b, head, 5) == 16u && memcmp(head, "AT+DATA=07,005\r\n", 16) == 0);
	// A channel that isn't one: tunnel 00
	feed(&b, "+ADATA:x,1\r\nQ");
	CHECK(at.tunnel_ch == 0 && !b.data_le && nstream == 12);
	// The hand mic's header is unchanged
	bt_at_send_header(&b, head, 9);
	CHECK(memcmp(head, "AT+ADATA=01,009\r\n", BT_AT_SEND_HEADER) == 0);
	// A host's link (SPP, also over Low Energy): the data link up and down, no entry, a PTT button's link untouched
	test_init(&b);
	feed(&b, "+CONN=112233445566,PTT\r\n+PTTKEY=1\r\n");
	allow_all(&b);
	feed(&b, "+CONN:2E955A00ABCD,SPP\r\n");
	CHECK(b.data_link && b.links == 1 && bt_linked(&b));
	feed(&b, "+DATA:00,6\r\nFFE3\r\n");	// the payload's CR LF is payload, not a line end
	CHECK(b.data_le && b.lines == 4u && b.errors == 0u);
	b.mic_ptt = true;	// the host keyed and pressed Monitor, then left
	b.monitor = true;
	feed(&b, "+DISC:2E955A00ABCD,SPP\r\n");
	CHECK(!b.data_link && b.links == 1 && bt_ptt(&b) && !b.mic_ptt && !b.monitor);
}

// An AX.25 frame with its FCS, as the board sends it: "+APRS:", the flag, the frame, the FCS low byte first, the flag
static size_t aprs_frame(uint8_t *out, bool good_fcs)
{
	static const uint8_t addr[] = {
		'A' << 1, 'P' << 1, 'R' << 1, 'S' << 1, ' ' << 1, ' ' << 1, 0x60,
		'N' << 1, '0' << 1, 'C' << 1, 'A' << 1, 'L' << 1, 'L' << 1, 0x61,
	};
	size_t n = 0;
	memcpy(out, "+APRS:", 6);
	n = 6;
	out[n++] = 0x7E;
	size_t from = n;
	memcpy(out + n, addr, sizeof(addr));
	n += sizeof(addr);
	out[n++] = 0x03;
	out[n++] = 0xF0;
	memcpy(out + n, ">test", 5);
	n += 5;
	uint16_t crc = 0xFFFF;
	for (size_t i = from; i < n; i++) {
		crc = bt_at_fcs(crc, out[i]);
	}
	crc = (uint16_t)~crc;
	if (!good_fcs) {
		crc ^= 0x0101u;
	}
	out[n++] = (uint8_t)crc;
	out[n++] = (uint8_t)(crc >> 8);
	out[n++] = 0x7E;
	return n;
}

// The frame's last byte at 5000, as the device layer stamps it, then the line quiet
static void aprs_end(bt_t *b)
{
	bt_skip_mark(b, 5000);
	bt_at_stall(&at, b, 5000);
	bt_at_stall(&at, b, 5000 + BT_SKIP_QUIET_MS);
	CHECK(b->in == BT_IN_LINE);
}

static void test_aprs_frames(void)
{
	bt_t b;
	test_init(&b);
	uint8_t f[64];
	size_t n = aprs_frame(f, true);
	feed_n(&b, f, n);
	CHECK(b.present && at.aprs_board && at.aprs_frames == 0);
	aprs_end(&b);
	CHECK(at.aprs_frames == 1 && at.aprs_bad == 0 && b.errors == 0);
	// a line straight after it, then a frame with a bad FCS and two lines
	feed_n(&b, f, n);
	feed(&b, "+PTTKEY=1\r\n");
	aprs_end(&b);
	CHECK(b.fob_ptt && b.errors == 0 && at.aprs_frames == 2);
	n = aprs_frame(f, false);
	feed_n(&b, f, n);
	feed(&b, "+PTTKEY=0\r\n+AUDIO=1\r\n");
	aprs_end(&b);
	CHECK(at.aprs_frames == 2 && at.aprs_bad == 1 && b.errors == 0 && !b.fob_ptt && b.audio);
	// several leading flags, and a line cut short after it
	n = aprs_frame(f, true);
	feed(&b, "+APRS:\x7E\x7E");
	feed_n(&b, f + 6, n - 6);
	feed(&b, "+PTTKEY=1");
	aprs_end(&b);
	CHECK(at.aprs_frames == 3 && !b.fob_ptt);
	// a frame with no closing flag has no lines after it
	feed(&b, "+APRS:\x7E");
	feed(&b, "+PTTKEY=1\r\n");
	aprs_end(&b);
	CHECK(at.aprs_bad == 2 && !b.fob_ptt);
	// one that never ends is dropped after BT_AT_APRS_MAX bytes
	feed(&b, "+APRS:\x7E");
	for (unsigned i = 0; i < BT_AT_APRS_MAX + 1u; i++) {
		bt_at_byte(&at, &b, 'a');
	}
	CHECK(at.aprs_bad == 3 && b.in == BT_IN_SKIP);
	quiet_line(&b);
	feed(&b, "+PTTKEY=1\r\n");
	CHECK(b.fob_ptt);
	// a UART error inside one
	feed(&b, "+APRS:\x7E" "abc");
	bt_at_error(&at, &b);
	CHECK(at.aprs_bad == 4 && b.in == BT_IN_SKIP);
}

static void test_release(void)
{
	bt_t b;
	const char *ends[] = { "+DISC=0011223344AA,PTT-1\r\n", "+READY\r\n", "+CONN=000000000000,\r\n" };
	for (unsigned i = 0; i < 3; i++) {
		test_init(&b);
		feed(&b, "+CONN=0011223344AA,PTT-1\r\n");
		allow_all(&b);
		feed(&b, "+PTTKEY=1\r\n+HFREQ:1\r\n");
		tunnel(&b, "+PTT=P\r\n");
		CHECK(bt_ptt(&b));
		feed(&b, ends[i]);
		CHECK(!bt_ptt(&b));
	}
	// a connection to a real address doesn't
	test_init(&b);
	feed(&b, "+PTTKEY=1\r\n+CONN=0011223344AA,PTT-1\r\n");
	allow_all(&b);
	CHECK(bt_ptt(&b));
	// a restart ends the data link too
	tunnel(&b, "data");
	feed(&b, "+READY\r\n");
	CHECK(!b.data_link && at.readies == 1);
}

// The hands-free button's line names no device: it counts only with one classic device linked, allowed PTT, and no
// classic link past the list
static void test_hf_owner(void)
{
	bt_t b;
	test_init(&b);
	feed(&b, "+CONN=0011223344A1,AG\r\n");
	allow_all(&b);
	feed(&b, "+HFREQ:1\r\n");
	CHECK(bt_ptt(&b));
	feed(&b, "+CONN=0011223344A2,AG\r\n");	// a second classic device, allowed nothing (refused, still linked)
	CHECK(b.links == 2 && !bt_ptt(&b));
	feed(&b, "+DISC=0011223344A2,AG\r\n");
	CHECK(b.links == 1 && !bt_ptt(&b));		// a disconnect ends PTT from anywhere
	feed(&b, "+HFREQ:1\r\n");
	CHECK(bt_ptt(&b));
	// The list full (a button, the headset and a phone app): a fourth device's link gets no entry, so the button can't
	// be told apart
	feed(&b, "+HFREQ:0\r\n+CONN=0011223344AA,PTT-1\r\n+CONN=0011223344D2,HOST\r\n");
	allow_all(&b);
	feed(&b, "+CONN=0011223344A3,AG\r\n+HFREQ:1\r\n");
	CHECK(b.links == 3 && b.off_n == 1u && !bt_ptt(&b));
	// A second button off the list leaving says nothing about the classic device still off it
	feed(&b, "+CONN=0011223344B1,PTT-2\r\n+DISC=0011223344B1,PTT-2\r\n+HFREQ:1\r\n");
	CHECK(b.off_n == 1u && !bt_ptt(&b));
	// Reported again (a query's answer, another profile): still one. Another address with no entry leaving: still one
	feed(&b, "+CONN=0011223344A3,HF\r\n+DISC=0011223344C1\r\n+HFREQ:1\r\n");
	CHECK(b.off_n == 1u && !bt_ptt(&b));
	feed(&b, "+DISC=0011223344A3,AG\r\n+HFREQ:1\r\n");
	CHECK(b.off_n == 0u && bt_ptt(&b));
	// Off the list, then an entry once a slot frees (reported again): its disconnect leaves the button to the headset
	feed(&b, "+HFREQ:0\r\n+CONN=0011223344A4,AG\r\n");
	CHECK(b.off_n == 1u);
	feed(&b, "+DISC=0011223344AA,PTT-1\r\n+CONN=0011223344A4,HF\r\n");
	CHECK(b.off_n == 0u && b.links == 3);
	feed(&b, "+DISC=0011223344A4,HF\r\n+HFREQ:1\r\n");
	CHECK(b.links == 2 && bt_ptt(&b));
	// A phone app's link carries data only: the headset's button still counts beside it
	test_init(&b);
	feed(&b, "+CONN=0011223344A1,AG\r\n+CONN=0011223344D1,HOST\r\n");
	allow_all(&b);
	feed(&b, "+HFREQ:1\r\n");
	CHECK(b.links == 2 && bt_ptt(&b));
	// A press while the button's owner is unclear doesn't latch: the other device leaving keys nothing
	test_init(&b);
	feed(&b, "+CONN=0011223344A1,AG\r\n+CONN=0011223344A2,AG\r\n");
	allow_all(&b);
	feed(&b, "+HFREQ:1\r\n");
	CHECK(!b.hf_ptt && !bt_ptt(&b));
}

// Links: counted up by +CONN with an address, down by +DISC or the all-zero address, cleared by +READY; never below 0
// and never past BT_LINKED_MAX; a device linked again keeps one entry
static void test_links(void)
{
	bt_t b;
	test_init(&b);
	feed(&b, "+CONN:000000000000,HOSTDEVICE\r\n");	// a query's answer, not an event
	CHECK(b.links == 0 && b.reply == BT_AT_R_CONN);
	feed(&b, "+CONN=0011223344AA,PTT-1\r\n+CONN=0011223344BB,BT01\r\n");
	CHECK(b.links == 2);
	feed(&b, "+DISC=0011223344AA,PTT-1\r\n");
	CHECK(b.links == 1);
	feed(&b, "+CONN=000000000000,\r\n");
	CHECK(b.links == 0);
	feed(&b, "+DISC=0011223344AA,PTT-1\r\n");
	CHECK(b.links == 0);
	feed(&b, "+CONN=0011223344AA,PTT-1\r\n+CONN=0011223344AA,PTT-1\r\n");
	CHECK(b.links == 1);
	for (unsigned i = 0; i < BT_LINKED_MAX + 3u; i++) {
		char line[40];
		snprintf(line, sizeof(line), "+CONN=00112233440%u,BT01\r\n", i);
		feed(&b, line);
	}
	CHECK(b.links == BT_LINKED_MAX);
	feed(&b, "+READY\r\n");
	CHECK(b.links == 0);
	// A query's answer, one line per role: a role with no link leaves the others' links up; a profile word is no name
	feed(&b, "+CONN:2CCF6748017A,HOSTDEVICE\r\n+CONN=0011223344AA,PTT-1\r\n");
	CHECK(b.links == 2 && b.linked[0].kind == HAL_BT_KIND_PHONE && b.linked[0].name[0] == '\0');
	feed(&b, "+CONN:000000000000,AG\r\n");
	CHECK(b.links == 2);
	feed(&b, "+CONN:000000000000,PTTKEYDEVICE\r\n");
	CHECK(b.links == 1 && b.linked[0].kind == HAL_BT_KIND_PHONE);
	feed(&b, "+CONN:0011223344CC,Headset X\r\n+CONN:000000000000,AG\r\n");
	CHECK(b.links == 1 && b.linked[0].kind == HAL_BT_KIND_PHONE);
	feed(&b, "+CONN:0011223344CC,Headset X\r\n");
	CHECK(b.links == 2 && strcmp(b.linked[1].name, "Headset X") == 0);
	// A hands-free role (AG, HF) is no name either: the screens then show the kind and the address
	feed(&b, "+READY\r\n+CONN=0011223344DD,AG\r\n+CONN=0011223344EE,HF\r\n");
	CHECK(b.links == 2 && b.linked[0].name[0] == '\0' && b.linked[1].name[0] == '\0');
	CHECK(bt_is_profile("AG") && bt_is_profile("SPP") && !bt_is_profile("AGX") && !bt_is_profile("BT01"));
	// By the role it linked in, not its kind: a phone found by a search and linked as AG isn't the host
	test_init(&b);
	b.scan_n = 1;
	memset(&b.scan[0], 0, sizeof(b.scan[0]));
	memcpy(b.scan[0].addr, "\x00\x11\x22\x33\x44\xDD", 6);
	b.scan[0].kind = HAL_BT_KIND_PHONE;
	feed(&b, "+CONN:0011223344DD,AG\r\n");
	CHECK(b.links == 1 && b.linked[0].kind == HAL_BT_KIND_PHONE);
	feed(&b, "+CONN:000000000000,HOSTDEVICE\r\n");
	CHECK(b.links == 1);
	feed(&b, "+CONN:000000000000,AG\r\n");
	CHECK(b.links == 0);
	// The named host in a query's host line: no entry beside it
	test_init(&b);
	feed(&b, "+CONN:2E955A00ABCD,SPP\r\n+CONN:2E955A00ABCD,HOSTDEVICE\r\n");
	CHECK(b.links == 0 && b.data_link);
	// A classic link with the host's address in another role is a link of its own
	test_init(&b);
	feed(&b, "+CONN:2E955A00ABCD,SPP\r\n+CONN=2E955A00ABCD,AG\r\n");
	CHECK(b.links == 1 && b.data_link);
	// The host's own line ends the host, never a classic device linked in the host role
	test_init(&b);
	feed(&b, "+CONN:2CCF6748017A,HOSTDEVICE\r\n+CONN:2E955A00ABCD,SPP\r\n");
	CHECK(b.links == 1 && b.data_link);
	feed(&b, "+CONN:000000000000,SPP\r\n");
	CHECK(b.links == 1 && !b.data_link && bt_addr_zero(b.data_addr));
	// The host's +CONN lost, a query gave it an entry: the entry ends with the host, by either line
	test_init(&b);
	feed(&b, "+CONN:2E955A00ABCD,HOSTDEVICE\r\n");
	CHECK(b.links == 1);
	feed(&b, "+DISC:2E955A00ABCD,SPP\r\n");
	CHECK(b.links == 0);
	// One device in the host role and linked as hands-free: one entry, which goes with its last link, whichever way
	// each ends; a role it doesn't hold ends nothing, a device name adds none
	test_init(&b);
	feed(&b, "+CONN:A1B2C3D4E5F6,HOSTDEVICE\r\n+CONN:A1B2C3D4E5F6,AG\r\n");
	CHECK(b.links == 1);
	feed(&b, "+CONN:000000000000,HOSTDEVICE\r\n");
	CHECK(b.links == 1);
	feed(&b, "+CONN:000000000000,AG\r\n");
	CHECK(b.links == 0);
	feed(&b, "+CONN:A1B2C3D4E5F6,HOSTDEVICE\r\n+CONN:A1B2C3D4E5F6,AG\r\n+DISC:A1B2C3D4E5F6,AG\r\n");
	CHECK(b.links == 1);
	feed(&b, "+DISC:A1B2C3D4E5F6,PTT-1\r\n");
	CHECK(b.links == 1);
	feed(&b, "+DISC:A1B2C3D4E5F6,HOSTDEVICE\r\n");
	CHECK(b.links == 0);
	// a link by device name or none is a classic one, on a new entry or an entry it shares
	feed(&b, "+CONN:A1B2C3D4E5F6,HOSTDEVICE\r\n+CONN:A1B2C3D4E5F6,My Phone\r\n");
	feed(&b, "+CONN:000000000000,HOSTDEVICE\r\n");
	CHECK(b.links == 1);
	feed(&b, "+CONN:000000000000,AG\r\n");
	CHECK(b.links == 0);
	feed(&b, "+CONN:A1B2C3D4E5F6,HOSTDEVICE\r\n+CONN:A1B2C3D4E5F6\r\n+CONN:A1B2C3D4E5F6,SPP\r\n");
	CHECK(b.links == 1 && b.data_link);
	feed(&b, "+DISC:A1B2C3D4E5F6,SPP\r\n+CONN:000000000000,AG\r\n");
	feed(&b, "+CONN:A1B2C3D4E5F6,AG\r\n+DISC:A1B2C3D4E5F6\r\n");	// no role: every link
	CHECK(b.links == 0);
	// A role's end lets go of what came over it, the entry staying for its other link: the hands-free role the
	// mic's opening, the host role the tunnel's PTT line
	test_init(&b);
	feed(&b, "+CONN:A1B2C3D4E5F6,HOSTDEVICE\r\n+CONN:A1B2C3D4E5F6,AG\r\n");
	b.mic_open = true;
	b.mic_ptt = true;
	feed(&b, "+DISC:A1B2C3D4E5F6,AG\r\n");
	CHECK(b.links == 1 && !b.mic_open && !b.mic_ptt);
	feed(&b, "+CONN:A1B2C3D4E5F6,AG\r\n");
	b.mic_ptt = true;
	b.monitor = true;
	feed(&b, "+CONN:000000000000,HOSTDEVICE\r\n");
	CHECK(b.links == 1 && !b.mic_ptt && !b.monitor);
	b.mic_ptt = true;
	feed(&b, "+CONN:000000000000,PTTKEYDEVICE\r\n");	// a role nobody holds: a held PTT goes on
	CHECK(b.mic_ptt);
	// a query finding the button's link down lets go of its press, not the tunnel's PTT line it never carried (a
	// +DISC ends every PTT, as above)
	feed(&b, "+CONN=0011223344AA,PTT-1\r\n");
	b.mic_ptt = true;
	b.fob_ptt = true;
	feed(&b, "+CONN:000000000000,PTTKEYDEVICE\r\n");
	CHECK(b.mic_ptt && !b.fob_ptt);
	// the host role's end lets go of the mic's opening too: that link may have sent it
	feed(&b, "+CONN:A1B2C3D4E5F6,HOSTDEVICE\r\n");
	b.mic_open = true;
	feed(&b, "+DISC:A1B2C3D4E5F6,HOSTDEVICE\r\n");
	CHECK(b.links == 1 && !b.mic_open);
	// the host's serial line taking over its host role ends no link: a held PTT goes on
	test_init(&b);
	feed(&b, "+CONN:A1B2C3D4E5F6,HOSTDEVICE\r\n");
	b.mic_ptt = true;
	b.monitor = true;
	feed(&b, "+CONN:A1B2C3D4E5F6,SPP\r\n");
	CHECK(b.links == 0 && b.data_link && b.mic_ptt && b.monitor);
	// a classic role's query line ends the off list before the mic is judged: with only a button left, the next
	// classic device isn't taken for the mic
	test_init(&b);
	feed(&b, "+CONN=0011223344AA,PTT-1\r\n+CONN=0011223344A1,AG\r\n+CONN=0011223344A2,AG\r\n");
	feed(&b, "+CONN=0011223344A3,AG\r\n");
	CHECK(b.links == 3 && b.off_n == 1u);
	b.data_kind = HAL_BT_KIND_MIC;
	feed(&b, "+CONN:000000000000,AG\r\n");
	CHECK(b.links == 1 && b.off_n == 0u && b.data_kind == HAL_BT_KIND_OTHER);
	// A phone's hands-free link and its serial app share the address: the app's lines, either one, leave the
	// hands-free entry
	test_init(&b);
	feed(&b, "+CONN:2E955A00ABCD,AG\r\n+CONN:2E955A00ABCD,SPP\r\n");
	CHECK(b.links == 1 && b.data_link);
	feed(&b, "+CONN:000000000000,SPP\r\n");
	CHECK(b.links == 1);
	feed(&b, "+CONN:2E955A00ABCD,SPP\r\n+DISC:2E955A00ABCD,SPP\r\n");
	CHECK(b.links == 1 && !b.data_link);
	// A classic host named: a device with a headset's class may write in the tunnel too (a speaker mic found by a
	// search), so its PTT and keys follow its own rights; the host keeps its Computer link beside it
	test_init(&b);
	feed(&b, "+SCAN:3C8DB2101B00,240404,-065,\"BT01\"\r\n+CONN:2E955A00ABCD,SPP\r\n+CONN:3C8DB2101B00,AG\r\n");
	CHECK(b.links == 1 && b.linked[0].kind == HAL_BT_KIND_HEADSET);
	allow_all(&b);
	CHECK(bt_allow(&b, b.linked[0].addr, HAL_BT_USE_AUDIO));
	CHECK((bt_classic_uses(&b) & HAL_BT_USE_HOST) != 0u && (bt_classic_uses(&b) & HAL_BT_USE_PTT) == 0u);
	CHECK(bt_allow(&b, b.linked[0].addr, HAL_BT_USE_AUDIO | HAL_BT_USE_PTT));
	CHECK((bt_classic_uses(&b) & HAL_BT_USE_HOST) != 0u && (bt_classic_uses(&b) & HAL_BT_USE_PTT) != 0u);
	// One rule for every sender: a headset alone gets its own PTT, never the Computer link (it sends no host bytes);
	// two devices of no known kind give only what both have
	test_init(&b);
	feed(&b, "+SCAN:3C8DB2101B00,240404,-065,\"BT01\"\r\n+CONN:3C8DB2101B00,AG\r\n");
	CHECK(b.links == 1 && b.linked[0].kind == HAL_BT_KIND_HEADSET);
	CHECK(bt_allow(&b, b.linked[0].addr, HAL_BT_USE_ALL));
	CHECK(bt_classic_uses(&b) == (HAL_BT_USE_AUDIO | HAL_BT_USE_PTT));
	test_init(&b);
	feed(&b, "+CONN:112233445566,AG\r\n+CONN:0011223344AA,AG\r\n");
	CHECK(b.links == 2 && b.linked[0].kind == HAL_BT_KIND_OTHER && b.linked[1].kind == HAL_BT_KIND_OTHER);
	CHECK(bt_allow(&b, b.linked[0].addr, HAL_BT_USE_AUDIO | HAL_BT_USE_PTT));
	CHECK(bt_allow(&b, b.linked[1].addr, HAL_BT_USE_PTT | HAL_BT_USE_HOST));
	CHECK(bt_classic_uses(&b) == HAL_BT_USE_PTT);
	// A car kit sends nothing in the tunnel: allowed audio only, it leaves the microphone its PTT. Refused, it stops
	// the tunnel all the same, as any device reports its own class
	test_init(&b);
	feed(&b, "+CONN:3C8DB2101B00,AG\r\n");
	tunnel(&b, "\x01" "ANY-UV COM MODE");
	feed(&b, "+CONN:112233445566,AG\r\n");
	CHECK(b.links == 2 && b.linked[0].kind == HAL_BT_KIND_MIC);
	b.linked[1].kind = HAL_BT_KIND_CAR;
	CHECK(bt_allow(&b, b.linked[0].addr, HAL_BT_USE_AUDIO | HAL_BT_USE_PTT));
	CHECK(bt_allow(&b, b.linked[1].addr, HAL_BT_USE_AUDIO));
	CHECK((bt_classic_uses(&b) & HAL_BT_USE_PTT) != 0u);
	CHECK(bt_allow(&b, b.linked[1].addr, 0));
	CHECK(bt_classic_uses(&b) == 0u);
	// A phone in the host role, then its hands-free link, then its serial link: the hands-free link keeps its entry
	test_init(&b);
	feed(&b, "+CONN:A1B2C3D4E5F6,HOSTDEVICE\r\n+CONN:A1B2C3D4E5F6,AG\r\n+CONN:A1B2C3D4E5F6,SPP\r\n");
	CHECK(b.links == 1 && b.data_link);
	feed(&b, "+DISC:A1B2C3D4E5F6,SPP\r\n");
	CHECK(b.links == 1);
	feed(&b, "+CONN:A1B2C3D4E5F6,AG\r\n");	// one role: its end ends the entry, as before
	feed(&b, "+DISC:A1B2C3D4E5F6,AG\r\n");
	CHECK(b.links == 0);
	// A loss the interrupt stamped after the poll read its time is no old loss
	bt_at_init(&at);
	CHECK(!bt_at_lost(&at, true, 10001u));
	CHECK(!bt_at_lost(&at, false, 10000u));
	CHECK(!bt_at_lost(&at, false, 10400u) && bt_at_lost(&at, false, 10501u));
	// No host named, a phone app linked: the headset limits PTT and keys the same way, the Computer link stays
	test_init(&b);
	feed(&b, "+SCAN:A0B1C2D3E4F6,5A020C,-070,\"Phone\"\r\n+SCAN:3C8DB2101B00,240404,-065,\"BT01\"\r\n");
	feed(&b, "+CONN:A0B1C2D3E4F6,HFP\r\n+CONN:3C8DB2101B00,AG\r\n");
	CHECK(b.links == 2 && b.linked[0].kind == HAL_BT_KIND_PHONE && b.linked[1].kind == HAL_BT_KIND_HEADSET);
	CHECK(bt_addr_zero(b.data_addr));
	allow_all(&b);
	CHECK(bt_allow(&b, b.linked[1].addr, HAL_BT_USE_AUDIO));
	CHECK((bt_classic_uses(&b) & HAL_BT_USE_HOST) != 0u && (bt_classic_uses(&b) & HAL_BT_USE_PTT) == 0u);
	CHECK(bt_allow(&b, b.linked[1].addr, HAL_BT_USE_AUDIO | HAL_BT_USE_PTT));
	CHECK((bt_classic_uses(&b) & HAL_BT_USE_PTT) != 0u);
	test_init(&b);
	// Its own +CONN ends that entry at once: the host is the data link alone; another host device stays
	feed(&b, "+CONN:2E955A00ABCD,HOSTDEVICE\r\n+CONN:2CCF6748017A,HOSTDEVICE\r\n");
	CHECK(b.links == 2);
	feed(&b, "+CONN:2E955A00ABCD,SPP\r\n");
	CHECK(b.links == 1 && b.linked[0].addr[5] == 0x7A && b.data_link && !bt_addr_zero(b.data_addr));
	feed(&b, "+CONN:000000000000,SPP\r\n");
	CHECK(b.links == 1 && b.linked[0].addr[5] == 0x7A);
}

// A scan: each device once, its kind from its class, its rssi and name; the all-zero address ends it; the list stops
// at BT_SCAN_MAX. A link to a found device takes its kind and name
static void test_scan(void)
{
	bt_t b;
	test_init(&b);
	b.scanning = true;
	feed(&b, "+SCAN:A0B1C2D3E4F5,240404,-065,\"Headset X\"\r\n");
	feed(&b, "+SCAN=A0B1C2D3E4F6,5A020C,-80,Phone\r\n");
	feed(&b, "+SCAN:A0B1C2D3E4F5,240404,-060,\"Headset X\"\r\n");	// again: one entry, updated
	CHECK(b.scan_n == 2 && b.scanning);
	CHECK(b.scan[0].kind == HAL_BT_KIND_HEADSET && b.scan[0].rssi == -60 && strcmp(b.scan[0].name, "Headset X") == 0);
	CHECK(b.scan[1].kind == HAL_BT_KIND_PHONE && b.scan[1].rssi == -80 && strcmp(b.scan[1].name, "Phone") == 0);
	feed(&b, "+SCAN:000000000000\r\n");
	CHECK(!b.scanning && b.scan_n == 2);
	for (unsigned i = 0; i < BT_SCAN_MAX + 2u; i++) {
		char line[64];
		snprintf(line, sizeof(line), "+SCAN:0000000000%02X,200420,-70,Car %u\r\n", i + 1u, i);
		feed(&b, line);
	}
	// Full: a stronger device takes the weakest's place (the phone at -80), an equal one doesn't get in
	CHECK(b.scan_n == BT_SCAN_MAX && b.scan[2].kind == HAL_BT_KIND_CAR);
	CHECK(strcmp(b.scan[1].name, "Car 2") == 0 && b.scan[0].rssi == -60);
	feed(&b, "+SCAN:0000000000AA,200420,-90,Far\r\n");
	CHECK(bt_peer_find(b.scan, b.scan_n, (const uint8_t[6]){ 0, 0, 0, 0, 0, 0xAA }) < 0);
	// A link to the found headset: its kind and name from the scan
	uint8_t gen = b.link_gen;
	feed(&b, "+CONN=A0B1C2D3E4F5,HFP\r\n");
	CHECK(b.links == 1 && b.link_gen == (uint8_t)(gen + 1u) && b.linked[0].kind == HAL_BT_KIND_HEADSET);
	CHECK(strcmp(b.linked[0].name, "HFP") == 0);	// the link's own word, as the module names it
	// A PTT button: its kind from the profile word, no name from it
	feed(&b, "+CONN=112233445566,PTT\r\n");
	CHECK(b.links == 2 && b.linked[1].kind == HAL_BT_KIND_PTT && b.linked[1].name[0] == '\0');
	// A long name is cut at HAL_BT_NAME_MAX; the module's own name, PIN, audio link and button battery
	feed(&b, "+LENAME:\"A very long radio name here\"\r\n+PIN:1234\r\n+AUDIO:1\r\n+PTTBATT:2.9V\r\n");
	CHECK(strlen(b.name) == HAL_BT_NAME_MAX && strncmp(b.name, "A very long radio na", HAL_BT_NAME_MAX) == 0);
	CHECK(strcmp(b.pin, "1234") == 0 && b.audio && strcmp(b.ptt_batt, "2.9V") == 0 && b.reply == BT_AT_R_PIN);
	feed(&b, "+AUDIO:0\r\n");
	CHECK(!b.audio);
}

static void test_kinds(void)
{
	CHECK(bt_kind_of_class(0x240404) == HAL_BT_KIND_HEADSET);
	CHECK(bt_kind_of_class(0x200408) == HAL_BT_KIND_HEADSET);	// hands-free
	CHECK(bt_kind_of_class(0x200418) == HAL_BT_KIND_HEADPHONES);
	CHECK(bt_kind_of_class(0x200420) == HAL_BT_KIND_CAR);
	CHECK(bt_kind_of_class(0x200410) == HAL_BT_KIND_MIC);
	CHECK(bt_kind_of_class(0x5A020C) == HAL_BT_KIND_PHONE);
	CHECK(bt_kind_of_class(0x000104) == HAL_BT_KIND_PHONE);	// a computer
	CHECK(bt_kind_of_class(0x000500) == HAL_BT_KIND_OTHER);
	CHECK(bt_kind_of_link("PTT-1") == HAL_BT_KIND_PTT && bt_kind_of_link("SPP") == HAL_BT_KIND_PHONE);
	CHECK(bt_kind_of_link("HOSTDEVICE") == HAL_BT_KIND_PHONE && bt_kind_of_link("BT01") == HAL_BT_KIND_OTHER);
	CHECK(bt_kinds[HAL_BT_KIND_PTT].le && !bt_kinds[HAL_BT_KIND_HEADPHONES].audio_in);
	// A link nobody classified (a hands-free link the module made on its own) never takes the speaker or the mic
	CHECK(bt_kind_of_link("HF") == HAL_BT_KIND_OTHER);
	CHECK(!bt_kinds[HAL_BT_KIND_OTHER].audio_in && !bt_kinds[HAL_BT_KIND_OTHER].audio_out);
}

static bool line_is(bt_at_ctl_t *c, bt_t *b, const char *want)
{
	char out[BT_CTL_LINE];
	uint8_t n = bt_at_ctl_line(c, b, out);
	size_t w = strlen(want);
	if (n != w + 2u || memcmp(out, want, w) != 0 || out[w] != '\r' || out[w + 1u] != '\n') {
		printf("  got \"%.*s\" want \"%s\"\n", n > 2u ? n - 2 : 0, out, want);
		return false;
	}
	return true;
}

// The user's requests, one line each in a fixed order, each asked twice sent once; then the audio path's switches
static void test_ctl(void)
{
	bt_t b;
	bt_at_ctl_t c;
	test_init(&b);
	bt_at_ctl_init(&c);
	char out[BT_CTL_LINE];
	b.audio = false;
	c.audio = 0;
	c.audio_sent = 0;
	CHECK(bt_at_ctl_line(&c, &b, out) == 0u);
	strcpy(b.name, "N4 radio");
	strcpy(b.pin, "123456");
	c.mic = 7;
	c.spk = 230;
	static const uint8_t addr[6] = { 0xA0, 0xB1, 0xC2, 0xD3, 0xE4, 0xF5 };
	memcpy(c.addr, addr, 6);
	bt_at_ctl_ask(&c, BT_AT_DO_SPKGAIN);
	bt_at_ctl_ask(&c, BT_AT_DO_SCAN);
	bt_at_ctl_ask(&c, BT_AT_DO_SCAN);
	bt_at_ctl_ask(&c, BT_AT_DO_DISC);
	bt_at_ctl_ask(&c, BT_AT_DO_CONN);
	bt_at_ctl_ask(&c, BT_AT_DO_LENAME);
	bt_at_ctl_ask(&c, BT_AT_DO_DNAME);
	bt_at_ctl_ask(&c, BT_AT_DO_PIN);
	bt_at_ctl_ask(&c, BT_AT_DO_CONN_Q);
	bt_at_ctl_ask(&c, BT_AT_DO_MICGAIN);
	b.scan_n = 3;
	CHECK(line_is(&c, &b, "AT+DISC=000000000000"));
	CHECK(line_is(&c, &b, "AT+SCAN=1") && b.scan_n == 0 && b.scanning);
	CHECK(line_is(&c, &b, "AT+CONN=A0B1C2D3E4F5"));
	CHECK(line_is(&c, &b, "AT+LENAME=\"N4 radio\""));
	CHECK(line_is(&c, &b, "AT+DNAME=\"N4 radio\""));
	CHECK(line_is(&c, &b, "AT+PIN=123456"));
	CHECK(line_is(&c, &b, "AT+CONN?"));
	CHECK(line_is(&c, &b, "AT+MICGAIN=7"));
	CHECK(line_is(&c, &b, "AT+SPKGAIN=230"));
	CHECK(bt_at_ctl_line(&c, &b, out) == 0u);
	// The longest name still fits the line
	memset(b.name, 'x', HAL_BT_NAME_MAX);
	b.name[HAL_BT_NAME_MAX] = '\0';
	bt_at_ctl_ask(&c, BT_AT_DO_LENAME);
	CHECK(bt_at_ctl_line(&c, &b, out) == 11u + HAL_BT_NAME_MAX + 1u + 2u);
	// The audio path: the link first when it opens, last when it closes
	c.audio = BT_AUDIO_LINK | BT_AUDIO_SPK;
	CHECK(line_is(&c, &b, "AT+AUDIO=1"));
	CHECK(line_is(&c, &b, "AT+SPKEN=1"));
	CHECK(bt_at_ctl_line(&c, &b, out) == 0u);
	c.audio = 0;
	CHECK(line_is(&c, &b, "AT+SPKEN=0"));
	CHECK(line_is(&c, &b, "AT+AUDIO=0"));
	CHECK(bt_at_ctl_line(&c, &b, out) == 0u);
	// Unknown after a restart: every switch goes out once
	bt_at_ctl_reset(&c);
	CHECK(line_is(&c, &b, "AT+SPKEN=0"));
	CHECK(line_is(&c, &b, "AT+MICEN=0"));
	CHECK(line_is(&c, &b, "AT+AUDIO=0"));
	CHECK(bt_at_ctl_line(&c, &b, out) == 0u);
	// What the path should be
	CHECK(bt_audio_want(BT_RADIO_TX, true, true, 0) == (BT_AUDIO_LINK | BT_AUDIO_MIC));
	CHECK(bt_audio_want(BT_RADIO_TX, false, true, 0) == BT_AUDIO_LINK);
	CHECK(bt_audio_want(BT_RADIO_RX, true, true, 0) == (BT_AUDIO_LINK | BT_AUDIO_SPK));
	CHECK(bt_audio_want(BT_RADIO_IDLE, true, true, BT_AUDIO_HOLD_MS - 1u) == BT_AUDIO_LINK);
	CHECK(bt_audio_want(BT_RADIO_IDLE, true, true, BT_AUDIO_HOLD_MS) == 0u);
	CHECK(bt_audio_want(BT_RADIO_RX, false, false, 0) == 0u);
}

// The data link's buffers: payload bytes into the in ring; the radio's bytes into one chunk, sent from there after the
// answer to the one before. The writer waits while a chunk is out; ERR drops it; a send that didn't go out stays
static void test_rings(void)
{
	static bt_stream_t s;
	bt_t b;
	test_init(&b);
	bt_stream_init(&s);
	char head[BT_AT_SEND_HEADER];
	uint8_t buf[8];
	bt_stream_put(&s, 1);
	bt_stream_put(&s, 2);
	CHECK(bt_stream_has_rx(&s) && bt_stream_read(&s, buf, sizeof(buf)) == 2u && buf[1] == 2);
	CHECK(!bt_stream_has_rx(&s));
	for (unsigned i = 0; i < BT_STREAM_IN; i++) {
		bt_stream_put(&s, (uint8_t)i);
	}
	CHECK(s.drops == 1u);
	static uint8_t big[BT_STREAM_CHUNK + 10u];
	memset(big, 'a', sizeof(big));
	CHECK(bt_stream_write(&s, big, sizeof(big)) == BT_STREAM_CHUNK);
	CHECK(bt_stream_write(&s, big, 1) == 0u);	// full
	CHECK(stream_next(&s, &b, 0, head) == 17u && memcmp(head, "AT+ADATA=00,224\r\n", 17) == 0);
	CHECK(s.out_busy && bt_stream_write(&s, big, 1) == 0u);	// out: the writer waits
	// Not sent: the same chunk again
	bt_stream_sent(&s, &b, false, 0);
	CHECK(!b.send_wait && s.out_n == BT_STREAM_CHUNK);
	CHECK(stream_next(&s, &b, 0, head) != 0u);
	bt_stream_sent(&s, &b, true, 0);
	CHECK(s.chunks == 1u && s.n_out == BT_STREAM_CHUNK);
	// Waits for the answer, or BT_STREAM_WAIT_MS; then the chunk is the writer's again
	CHECK(stream_next(&s, &b, BT_STREAM_WAIT_MS - 1u, head) == 0u && s.out_busy);
	feed(&b, "OK\r\n");
	CHECK(stream_next(&s, &b, 10, head) == 0u && !s.out_busy && s.out_n == 0u);
	// A short write goes at the next pass, whole
	CHECK(bt_stream_write(&s, big, 5) == 5u && bt_stream_write(&s, big, 3) == 3u);
	CHECK(stream_next(&s, &b, 20, head) == 17u && memcmp(head, "AT+ADATA=00,008\r\n", 17) == 0);
	bt_stream_sent(&s, &b, true, 20);
	CHECK(stream_next(&s, &b, 20 + BT_STREAM_WAIT_MS, head) == 0u && !s.out_busy);	// no answer: free anyway
	// ERR: nobody reads it
	CHECK(bt_stream_write(&s, big, 4) == 4u && stream_next(&s, &b, 1000, head) != 0u);
	bt_stream_sent(&s, &b, true, 1000);
	feed(&b, "ERR\r\n");
	CHECK(stream_next(&s, &b, 1001, head) == 0u && s.out_n == 0u && s.refused == 1u && s.refused_gen == 1u);
}

// A transport that takes A5 5A as a frame start: no chunk holds the pair. The chunk ends after the A5, the 5A starts
// the next; a lone A5, a lone 5A, 5A A5 and A5 A5 stay in one chunk
static unsigned a55a_send(bt_stream_t *s, bt_t *b, uint8_t *got, unsigned *got_n, uint32_t *now)
{
	char head[BT_AT_SEND_HEADER];
	if (stream_next(s, b, *now, head) == 0u) {
		return 0;
	}
	for (unsigned i = 0; i + 1u < s->out_n; i++) {
		CHECK(!(s->out[i] == 0xA5 && s->out[i + 1u] == 0x5A));
	}
	memcpy(got + *got_n, s->out, s->out_n);
	*got_n += s->out_n;
	unsigned n = s->out_n;
	bt_stream_sent(s, b, true, *now);
	feed(b, "OK\r\n");
	*now += 10u;
	CHECK(stream_next(s, b, *now, head) == 0u || s->out_n != 0u);
	return n;
}

static void test_a55a(void)
{
	static bt_stream_t s;
	bt_t b;
	test_init(&b);
	bt_stream_init(&s);
	s.cut_a55a = true;
	uint32_t now = 0;
	static uint8_t got[1024];
	unsigned got_n = 0;
	// at the start of a write and of the chunk, then in the middle
	static const uint8_t w1[] = { 0xA5, 0x5A, 1, 2, 0xA5, 0x5A, 3 };
	size_t k = bt_stream_write(&s, w1, sizeof(w1));
	CHECK(k == 1u && s.out_closed && bt_stream_write(&s, w1 + k, 1) == 0u);
	CHECK(a55a_send(&s, &b, got, &got_n, &now) == 1u);
	size_t k2 = bt_stream_write(&s, w1 + k, sizeof(w1) - k);
	CHECK(k2 == 4u);	// 5A 01 02 A5
	CHECK(a55a_send(&s, &b, got, &got_n, &now) == 4u);
	k += k2;
	CHECK(bt_stream_write(&s, w1 + k, sizeof(w1) - k) == 2u);	// 5A 03
	// across two writes: the chunk ends in A5, the next write starts with 5A
	static const uint8_t a5 = 0xA5, w2[] = { 0x5A, 4 };
	CHECK(bt_stream_write(&s, &a5, 1) == 1u && bt_stream_write(&s, w2, 2) == 0u);
	CHECK(a55a_send(&s, &b, got, &got_n, &now) == 3u);
	CHECK(bt_stream_write(&s, w2, 2) == 2u);
	// pairs that pass whole
	static const uint8_t w3[] = { 0x5A, 0xA5, 0xA5, 0xA5, 0x0D, 0x0A, 0x5A };
	CHECK(bt_stream_write(&s, w3, sizeof(w3)) == sizeof(w3));
	CHECK(a55a_send(&s, &b, got, &got_n, &now) == 2u + sizeof(w3));
	// A5 as the last byte of a full chunk, 5A first of the next: two frames, nothing cut short
	static uint8_t big[BT_STREAM_CHUNK + 1u];
	memset(big, 'x', sizeof(big));
	big[BT_STREAM_CHUNK - 1u] = 0xA5;
	big[BT_STREAM_CHUNK] = 0x5A;
	CHECK(bt_stream_write(&s, big, sizeof(big)) == BT_STREAM_CHUNK && !s.out_closed);
	CHECK(a55a_send(&s, &b, got, &got_n, &now) == BT_STREAM_CHUNK);
	CHECK(bt_stream_write(&s, big + BT_STREAM_CHUNK, 1) == 1u);
	CHECK(a55a_send(&s, &b, got, &got_n, &now) == 1u);
	// every byte arrived, in order
	static const uint8_t want[] = { 0xA5, 0x5A, 1, 2, 0xA5, 0x5A, 3, 0xA5, 0x5A, 4, 0x5A, 0xA5, 0xA5, 0xA5, 0x0D, 0x0A, 0x5A };
	CHECK(got_n == sizeof(want) + sizeof(big) && memcmp(got, want, sizeof(want)) == 0);
	CHECK(memcmp(got + sizeof(want), big, sizeof(big)) == 0);
	// without the flag the pair stays in one chunk
	bt_stream_init(&s);
	CHECK(bt_stream_write(&s, w1, sizeof(w1)) == sizeof(w1));
}

// A payload cut short (a module passed on only part of a write) is dropped after BT_STALL_MS, and the module's next
// lines are read as lines; one that keeps moving is not
static void test_stall(void)
{
	bt_t b;
	test_init(&b);
	bt_stall(&b, 0);
	feed(&b, "+DATA:00,90\r\n");
	feed(&b, "0123456789");
	bt_stall(&b, 10);
	feed(&b, "0123456789");
	bt_stall(&b, 60);
	bt_stall(&b, 159);
	CHECK(b.in != BT_IN_LINE);			// moved at 60: not yet
	bt_stall(&b, 160);
	CHECK(b.in == BT_IN_LINE && b.errors == 1);
	unsigned lines = b.lines;
	feed(&b, "+CONN:112233445566,SPP\r\n");
	CHECK(b.lines == lines + 1u && b.data_link);
	// a whole payload after it is taken as one
	feed(&b, "+DATA:00,4\r\nabcd");
	CHECK(b.in == BT_IN_LINE);
	bt_stall(&b, 1000);
	bt_stall(&b, 2000);
	CHECK(b.errors == 1);				// in line mode nothing stalls
}

static void data_write(bt_t *b, unsigned len, const char *p, unsigned n)
{
	char head[24];
	snprintf(head, sizeof(head), "+DATA:00,%03u\r\n", len);
	feed(b, head);
	feed_n(b, (const uint8_t *)p, n);
}

// What a device writes is never read as the module's lines: a write the module cuts short, a byte lost in a payload
// or in its header
static void test_payload_not_lines(void)
{
	static const char lines[] = "\n+CONN=0011223344AA,PTT\r\n+PTTKEY=1\r\n";
	char w1[120], w2[90];
	bt_t b;
	memset(w1, 'A', sizeof(w1));
	for (unsigned k = 0; k < 4; k++) {
		test_init(&b);
		feed(&b, "+CONN:AABBCCDDEEFF,SPP\r\n");
		memset(w2, '\n', sizeof(w2));
		memcpy(w2 + (k == 0 ? 7 : 20), lines, sizeof(lines) - 1u);
		if (k == 0) {
			data_write(&b, 120, w1, 99);
			for (uint32_t t = 0; t <= 40; t += 10) {
				bt_stall(&b, t);
			}
			data_write(&b, 90, w2, 90);
		} else if (k == 1) {
			data_write(&b, 90, w2, 10);
			bt_at_error(&at, &b);
			feed_n(&b, (const uint8_t *)w2 + 11, 79);
			data_write(&b, 90, w2, 90);
		} else {
			// the header's first byte, or one inside it
			feed(&b, k == 2 ? "" : "+DATA:0");
			bt_at_error(&at, &b);
			feed(&b, k == 2 ? "DATA:00,090\r\n" : ",090\r\n");
			feed_n(&b, (const uint8_t *)w2, 90);
		}
		// (a skip ends in the quiet between two writes: the second, cut short by none, is a payload)
		CHECK(b.links == 0 && !b.fob_ptt && b.in == (k == 0 ? BT_IN_LINE : BT_IN_SKIP));
		quiet_line(&b);
		feed(&b, "+CONN=0011223344AA,PTT\r\n");
		CHECK(b.links == 1);	// read as lines again
	}
}

// A payload names no device: with a classic device linked that is allowed nothing, on the list or off it, it counts
// for nobody
static void test_tunnel_owner(void)
{
	static const uint8_t L[6] = { 0x3C, 0x8D, 0xB2, 0x10, 0x1B, 0x00 }, F[6] = { 0x00, 0x11, 0x22, 0x33, 0x44, 0xAA };
	static const uint8_t A[6] = { 0x2E, 0x95, 0x5A, 0x00, 0xAB, 0xCD }, X[6] = { 0x11, 0x22, 0x33, 0x44, 0x55, 0x66 };
	static const char hello[] = "\x01" "ANY-UV COM MODE";
	bt_t b;
	// a speaker mic and the other device
	test_init(&b);
	feed(&b, "+CONN:3C8DB2101B00,AG\r\n");
	tunnel(&b, hello);
	bt_allow(&b, L, HAL_BT_USE_AUDIO | HAL_BT_USE_PTT);
	tunnel(&b, "+PTT=P\r\n");
	CHECK(bt_ptt(&b));
	feed(&b, "+CONN:112233445566,AG\r\n");
	tunnel(&b, "+PTT=P\r\n");
	CHECK(!bt_ptt(&b) && bt_data_uses(&b) == 0);
	bt_allow(&b, X, HAL_BT_USE_AUDIO);	// a device of no known kind may be the sender: audio only keeps PTT off
	CHECK(!bt_ptt(&b) && (bt_data_uses(&b) & HAL_BT_USE_PTT) == 0u);
	bt_allow(&b, X, HAL_BT_USE_AUDIO | HAL_BT_USE_PTT);	// allowed PTT too: the mic's PTT counts beside it
	CHECK(bt_ptt(&b));
	// a headset and two PTT buttons fill the list
	test_init(&b);
	feed(&b, "+CONN:3C8DB2101B00,AG\r\n+CONN=0011223344AA,PTT-1\r\n+CONN=0011223344AB,PTT-2\r\n");
	bt_allow(&b, L, HAL_BT_USE_AUDIO | HAL_BT_USE_PTT);
	bt_allow(&b, F, HAL_BT_USE_PTT);
	bt_allow(&b, (const uint8_t *)"\x00\x11\x22\x33\x44\xAB", HAL_BT_USE_PTT);
	feed(&b, "+CONN:112233445566,AG\r\n");
	uint8_t kind = b.linked[0].kind;
	tunnel(&b, hello);
	tunnel(&b, "+PTT=P\r\n");
	CHECK(b.off_n == 1 && b.linked[0].kind == kind && !bt_ptt(&b));
	feed(&b, "+PTTKEY=1\r\n");
	CHECK(bt_ptt(&b));			// the button's own line still does
	// ... and once the unlisted device left, the one that is left is the mic when it sends a mic's PTT, not before
	feed(&b, "+PTTKEY=0\r\n+DISC:112233445566,AG\r\n");
	CHECK(b.linked[0].kind == kind);
	tunnel(&b, "+PTT=P\r\n");
	CHECK(b.linked[0].kind == HAL_BT_KIND_MIC);
	CHECK(bt_ptt(&b));
	// a Low Energy host
	test_init(&b);
	feed(&b, "+CONN:2E955A00ABCD,SPP\r\n");
	bt_allow(&b, A, HAL_BT_USE_PTT | HAL_BT_USE_HOST);
	CHECK((bt_data_uses(&b) & HAL_BT_USE_HOST) != 0);
	feed(&b, "+CONN:112233445566,AG\r\n");
	tunnel(&b, "+PTT=P\r\n");
	CHECK(!bt_ptt(&b) && bt_data_uses(&b) == 0);
	// ... but a payload in the Low Energy serial tunnel is the named host's: its Computer link goes on
	feed(&b, "+DATA:00,2\r\nhi");
	CHECK(b.data_le && (bt_data_uses(&b) & HAL_BT_USE_HOST) != 0);
	// ... and the classic device's press stays its own: the host's PTT doesn't key it
	CHECK(!bt_ptt(&b) && !bt_monitor(&b));
	tunnel(&b, "x");
	CHECK(!b.data_le && bt_data_uses(&b) == 0);
	// A Low Energy writer whose +CONN was lost gets nothing, though a classic device beside it has the Computer link
	test_init(&b);
	feed(&b, "+CONN:112233445566,AG\r\n");
	bt_allow(&b, b.linked[0].addr, HAL_BT_USE_HOST);
	CHECK((bt_data_uses(&b) & HAL_BT_USE_HOST) != 0 && (bt_host_uses(&b) & HAL_BT_USE_HOST) != 0);
	feed(&b, "+DATA:00,2\r\nhi");
	CHECK(b.data_le && bt_data_uses(&b) == 0 && bt_host_uses(&b) == 0);
	// A mic allowed its PTT keeps it while a Low Energy host without PTT writes
	test_init(&b);
	feed(&b, "+CONN:3C8DB2101B00,AG\r\n");
	tunnel(&b, hello);
	bt_allow(&b, L, HAL_BT_USE_AUDIO | HAL_BT_USE_PTT);
	feed(&b, "+CONN:2E955A00ABCD,SPP\r\n");
	bt_allow(&b, A, HAL_BT_USE_HOST);
	tunnel(&b, "+PTT=P\r\n");
	feed(&b, "+DATA:00,2\r\nhi");
	CHECK(b.data_le && bt_ptt(&b) && (bt_classic_uses(&b) & HAL_BT_USE_PTT) != 0);
	// A kept mic opening goes with any classic device that leaves: the one left may not be the mic
	test_init(&b);
	feed(&b, "+CONN:3C8DB2101B00,AG\r\n+CONN:112233445566,AG\r\n");
	tunnel(&b, hello);
	CHECK(b.mic_open);
	feed(&b, "+DISC:3C8DB2101B00,AG\r\n");
	CHECK(!b.mic_open);
	// ... nor with a query's answer that no link of a role is up, or an end for a link it never had
	test_init(&b);
	feed(&b, "+CONN:3C8DB2101B00,AG\r\n+CONN:112233445566,AG\r\n");
	tunnel(&b, hello);
	CHECK(b.mic_open);
	feed(&b, "+CONN:000000000000,HOST\r\n+DISC:998877665544,AG\r\n");
	CHECK(b.mic_open);
	// ... but not with the PTT button, a Low Energy link
	test_init(&b);
	feed(&b, "+CONN=0011223344AA,PTT-1\r\n+CONN:3C8DB2101B00,AG\r\n+CONN:112233445566,AG\r\n");
	tunnel(&b, hello);
	CHECK(b.mic_open);
	feed(&b, "+DISC:0011223344AA,PTT-1\r\n");
	CHECK(b.mic_open);
	// A mic that links after a Low Energy host is the mic: its own rights, not the host's
	test_init(&b);
	feed(&b, "+CONN:2E955A00ABCD,SPP\r\n+DATA:00,2\r\nhi");
	bt_allow(&b, A, HAL_BT_USE_PTT | HAL_BT_USE_HOST);
	feed(&b, "+CONN:3C8DB2101B00,AG\r\n");
	bt_allow(&b, L, HAL_BT_USE_AUDIO);
	tunnel(&b, hello);
	CHECK(b.linked[0].kind == HAL_BT_KIND_MIC && b.mic_open);
	tunnel(&b, "+PTT=P\r\n");
	CHECK(!bt_ptt(&b));
	bt_allow(&b, L, HAL_BT_USE_AUDIO | HAL_BT_USE_PTT);
	CHECK(bt_ptt(&b));
	// A classic device never borrows the named host's Computer link, before or after the host wrote in its own tunnel
	test_init(&b);
	feed(&b, "+CONN:2E955A00ABCD,SPP\r\n+CONN=112233445566,SPP-1\r\n");
	b.linked[0].kind = HAL_BT_KIND_PHONE;
	bt_allow(&b, A, HAL_BT_USE_PTT | HAL_BT_USE_HOST);
	bt_allow(&b, X, HAL_BT_USE_PTT);
	tunnel(&b, "x");
	CHECK(bt_data_uses(&b) == HAL_BT_USE_PTT);
	feed(&b, "+DATA:00,2\r\nhi");
	CHECK((bt_data_uses(&b) & HAL_BT_USE_HOST) != 0);
	tunnel(&b, "x");
	CHECK(bt_data_uses(&b) == HAL_BT_USE_PTT);
	// A query's answer that no serial host is up ends a host whose +DISC was lost: its rights go with it. An empty host
	// line doesn't: whether the module lists a Low Energy host there isn't known, and a transfer would end
	test_init(&b);
	feed(&b, "+CONN:2E955A00ABCD,SPP\r\n");
	bt_allow(&b, A, HAL_BT_USE_HOST);
	feed(&b, "+CONN:000000000000,HOSTDEVICE\r\n");
	CHECK(!bt_addr_zero(b.data_addr) && b.data_link && bt_data_uses(&b) == HAL_BT_USE_HOST);
	feed(&b, "+CONN:000000000000,SPP\r\n");
	CHECK(bt_addr_zero(b.data_addr) && !b.data_link && bt_data_uses(&b) == 0);
	// A speaker mic and a phone linked: a payload gets only what both may do, so neither borrows the other's rights
	test_init(&b);
	feed(&b, "+CONN:3C8DB2101B00,AG\r\n+CONN=112233445566,SPP-1\r\n");
	b.linked[0].kind = HAL_BT_KIND_MIC;
	bt_allow(&b, L, HAL_BT_USE_AUDIO | HAL_BT_USE_PTT);
	bt_allow(&b, X, HAL_BT_USE_HOST);
	CHECK(bt_classic_uses(&b) == 0);
	bt_allow(&b, X, HAL_BT_USE_PTT | HAL_BT_USE_HOST);
	CHECK(bt_classic_uses(&b) == HAL_BT_USE_PTT);
	// A classic serial app named as the host keeps its rights in the classic tunnel while no other device may send there
	test_init(&b);
	feed(&b, "+CONN:2E955A00ABCD,SPP\r\n");
	bt_allow(&b, A, HAL_BT_USE_HOST);
	tunnel(&b, "x");
	CHECK(bt_data_uses(&b) == HAL_BT_USE_HOST);
	// A mic that opened beside a headset leaves: a phone app's +PTT= line doesn't make the headset the mic
	test_init(&b);
	b.scan_n = 1;
	memset(&b.scan[0], 0, sizeof(b.scan[0]));
	memcpy(b.scan[0].addr, "\x00\x11\x22\x33\x44\xE1", 6);
	b.scan[0].kind = HAL_BT_KIND_HEADSET;
	feed(&b, "+CONN:3C8DB2101B00,AG\r\n+CONN=0011223344E1,HF\r\n");
	bt_allow(&b, L, HAL_BT_USE_PTT);
	bt_allow(&b, (const uint8_t *)"\x00\x11\x22\x33\x44\xE1", HAL_BT_USE_AUDIO);
	tunnel(&b, hello);
	CHECK(b.data_kind == HAL_BT_KIND_MIC && b.linked[0].kind == HAL_BT_KIND_OTHER);
	feed(&b, "+DISC:3C8DB2101B00,AG\r\n+CONN=0011223344D3,HOST\r\n");
	bt_allow(&b, (const uint8_t *)"\x00\x11\x22\x33\x44\xD3", HAL_BT_USE_PTT | HAL_BT_USE_HOST);
	tunnel(&b, "+PTT=P\r\n");
	CHECK(b.linked[0].kind == HAL_BT_KIND_HEADSET);
	// A PTT button, the mic and a paired phone: each has an entry, and the mic's PTT counts as far as the phone's does
	test_init(&b);
	feed(&b, "+CONN=0011223344AA,PTT-1\r\n+CONN:3C8DB2101B00,AG\r\n");
	b.linked[1].kind = HAL_BT_KIND_MIC;
	feed(&b, "+CONN=0011223344D4,HOST\r\n");
	CHECK(b.links == 3 && b.off_n == 0u);
	bt_allow(&b, F, HAL_BT_USE_PTT);
	bt_allow(&b, L, HAL_BT_USE_AUDIO | HAL_BT_USE_PTT);
	bt_allow(&b, (const uint8_t *)"\x00\x11\x22\x33\x44\xD4", HAL_BT_USE_PTT);
	CHECK(bt_classic_uses(&b) == HAL_BT_USE_PTT);
}

static void test_errors(void)
{
	bt_t b;
	test_init(&b);
	// bytes that start no line
	feed(&b, "xyz");
	CHECK(b.errors == 3 && b.lines == 0);
	// a line of BT_LINE_MAX bytes is taken (its kept start parsed); a longer one is dropped whole
	char lng[BT_LINE_MAX + 1];
	memset(lng, 'A', sizeof(lng));
	memcpy(lng, "+SCAN:", 6);
	lng[BT_LINE_MAX] = '\0';
	feed(&b, lng);
	feed(&b, "\n");
	CHECK(b.errors == 3 && b.lines == 1);
	char longer[BT_LINE_MAX + 20];
	memset(longer, 'A', sizeof(longer));
	longer[0] = '+';
	longer[sizeof(longer) - 1] = '\0';
	feed(&b, longer);
	feed(&b, "\r\n+PTTKEY=1\r\n");
	CHECK(b.errors == 4 && b.fob_ptt && b.lines == 2);
	// a UART error ends the line under way
	feed(&b, "+PTTK");
	bt_at_error(&at, &b);
	CHECK(!b.fob_ptt);				// it may have been the release
	feed(&b, "EY=1\r\n");
	CHECK(!b.fob_ptt);
	feed(&b, "+PTTKEY=1\r\n");
	CHECK(b.fob_ptt);
}

// Presses with on, then feeds off with byte lost missing, as an overrun loses it: the error comes with the byte before,
// which goes too. True when PTT or Monitor is still on long after
static bool held_after_loss(const char *link, const char *on, const char *off, size_t lost)
{
	bt_t b;
	test_init(&b);
	feed(&b, link);
	allow_all(&b);
	feed(&b, on);
	CHECK(bt_ptt(&b) || bt_monitor(&b));
	feed_n(&b, (const uint8_t *)off, lost - 1u);
	bt_at_error(&at, &b);
	feed(&b, off + lost + 1u);
	for (uint32_t t = 1; t < 2000u; t += 10u) {
		bt_stall(&b, t);
	}
	return bt_ptt(&b) || bt_monitor(&b);
}

// A release is sent once: with any byte of it lost, PTT and Monitor still end
static void test_lost_release(void)
{
	static const struct {
		const char *link, *on, *off;
	} t[] = {
		{ "+CONN=112233445566,PTT\r\n", "+PTTKEY=1\r\n", "\r\n+PTTKEY=0\r\n" },
		{ "+CONN=112233445566,SPP\r\n", "+ADATA:01,6\r\n+PTT=P", "\r\n+ADATA:01,6\r\n+PTT=R" },
		{ "+CONN=112233445566,SPP\r\n", "+ADATA:01,7\r\n+KEY=03", "\r\n+ADATA:01,7\r\n+KEY=04" },
	};
	for (size_t k = 0; k < sizeof(t) / sizeof(t[0]); k++) {
		for (size_t i = 1; i < strlen(t[k].off); i++) {
			CHECK(!held_after_loss(t[k].link, t[k].on, t[k].off, i));
		}
	}
	// a payload passed on in part, with no error from the UART
	bt_t b;
	test_init(&b);
	feed(&b, "+CONN=112233445566,SPP\r\n");
	allow_all(&b);
	feed(&b, "+ADATA:01,6\r\n+PTT=P+ADATA:01,6\r\n+PTT=");
	CHECK(bt_ptt(&b));
	bt_stall(&b, 1000);
	bt_stall(&b, 2000);
	CHECK(!bt_ptt(&b));
	// a payload cut short that takes the button's release with it
	test_init(&b);
	feed(&b, "+CONN=112233445566,PTT\r\n+PTTKEY=1\r\n");
	allow_all(&b);
	feed(&b, "+DATA:00,40\r\nabc\r\n+PTTKEY=0\r\n");
	CHECK(bt_ptt(&b));
	bt_stall(&b, 1000);
	bt_stall(&b, 2000);
	CHECK(!bt_ptt(&b));
	// latched, a press on and the next off: an error between them changes nothing, or the second would key again
	test_init(&b);
	b.fob_toggle = true;
	feed(&b, "+CONN=112233445566,PTT\r\n+PTTKEY=1\r\n");
	allow_all(&b);
	bt_at_error(&at, &b);
	CHECK(bt_ptt(&b));
	bt_stall(&b, 1000);	// the line goes quiet before the next press: bytes right after an error are dropped
	bt_stall(&b, 2000);
	feed(&b, "+PTTKEY=1\r\n");
	CHECK(!bt_ptt(&b));
	test_init(&b);
	feed(&b, "+CONN=112233445577,AG\r\n");
	allow_all(&b);
	feed(&b, "+HFREQ:1\r\n");
	bt_at_error(&at, &b);
	CHECK(bt_ptt(&b));
	bt_stall(&b, 1000);
	bt_stall(&b, 2000);
	feed(&b, "+HFREQ:1\r\n");
	CHECK(!bt_ptt(&b));
}

// --- The session ---

typedef struct {
	bt_session_t s;
	bt_t b;
	uint32_t now;
	int8_t supply;
	bool live;		// an audio path is live (the board's quiet check false)
	bool live_at_send;	// audio goes live between the session's tick and the send (once)
	unsigned sends, probes, hellos, unsent;
	char last[24];
} sim_t;

static void sim_init(sim_t *m, bool on)
{
	memset(m, 0, sizeof(*m));
	m->supply = 1;
	test_init(&m->b);
	bt_at_session_init(&m->s, on, 0);
}

// One 10 ms key scan, as the board runs it
static void sim_tick(sim_t *m)
{
	bt_do_t d = { NULL, -1 };
	if (bt_session_may(&m->s, !m->live, m->now)) {
		d = bt_at_session_tick(&m->s, &at, &m->b, m->now);
	}
	if (d.cmd != NULL && m->live_at_send) {
		m->live_at_send = false;
		m->unsent++;
		bt_session_unsent(&m->s);
		d.cmd = NULL;
	}
	if (d.cmd != NULL) {
		m->sends++;
		if (strcmp(d.cmd, BT_AT_PROBE) == 0) {
			m->probes++;
		}
		if (strcmp(d.cmd, BT_AT_BOARD_HELLO) == 0) {
			m->hellos++;
		}
		snprintf(m->last, sizeof(m->last), "%s", d.cmd);
	}
	if (d.supply >= 0) {
		m->supply = d.supply;
	}
	m->now += 10;
}

static void sim_run(sim_t *m, uint32_t ms)
{
	for (uint32_t end = m->now + ms; m->now < end;) {
		sim_tick(m);
	}
}

// Run until cmd goes out (true) or ms pass
static bool sim_until(sim_t *m, const char *cmd, uint32_t ms)
{
	for (uint32_t end = m->now + ms; m->now < end;) {
		unsigned before = m->sends;
		sim_tick(m);
		if (m->sends != before && strcmp(m->last, cmd) == 0) {
			return true;
		}
	}
	return false;
}

// Like sim_until, counting the sends of other on the way
static bool sim_until_counting(sim_t *m, const char *cmd, uint32_t ms, const char *other, unsigned *n)
{
	for (uint32_t end = m->now + ms; m->now < end;) {
		unsigned before = m->sends;
		sim_tick(m);
		if (m->sends != before && strcmp(m->last, other) == 0) {
			(*n)++;
		}
		if (m->sends != before && strcmp(m->last, cmd) == 0) {
			return true;
		}
	}
	return false;
}

static void sim_role(sim_t *m, const char *answer);

// A module that answers every set-up command at once
static void sim_setup_answers(sim_t *m)
{
	CHECK(sim_until(m, "AT+PIN?\r\n", 500));
	feed(&m->b, "+PIN=1234\r\n");
	CHECK(sim_until(m, "AT+LENAME?\r\n", 100));
	feed(&m->b, "+LENAME=RADIO\r\n");
	CHECK(sim_until(m, "AT+CONN?\r\n", 100));
	feed(&m->b, "+CONN:000000000000,\r\n");
	sim_role(m, "+AGHF:1\r\n");
}

// From the role query on: a module in another role (or one that doesn't say) gets AGHF=0 and restarts; one in the
// normal role doesn't
static void sim_role(sim_t *m, const char *answer)
{
	CHECK(sim_until(m, "AT+AGHF?\r\n", 500));
	feed(&m->b, answer);
	if (bt_at_aghf(&at) != 0) {
		CHECK(sim_until(m, "AT+AGHF=0\r\n", 100));
		sim_run(m, 500);
		CHECK(m->s.state == BT_S_SETUP);	// waits for the restart
		feed(&m->b, "OK\r\n+READY\r\n");
	}
	bool normal = bt_at_aghf(&at) == 0;
	unsigned role_sets = 0;
	CHECK(sim_until_counting(m, "AT+AUTOCONN=1\r\n", 100, "AT+AGHF=0\r\n", &role_sets));
	CHECK(!normal || role_sets == 0);
	feed(&m->b, "OK\r\n");
	CHECK(sim_until(m, "AT+SPKEN=0\r\n", 100));
	feed(&m->b, "OK\r\n");
	sim_run(m, 50);
	CHECK(bt_session_on(&m->s));
}

// The radio cut the supply for a P25 or NXDN over and restored it (finding: a full set-up after each over restarted
// the module again, under a reply). Nothing happens while audio is live or for the hold-off after; then the module's
// +READY resumes at the role query, and a module in the normal role isn't restarted
static void test_session_restored(void)
{
	sim_t m;
	sim_init(&m, true);
	feed(&m.b, "+VER:ET12_AQQX_V10043\r\n+READY\r\n");
	sim_setup_answers(&m);
	// the over: the supply goes off and comes back; the module restarts, then a reply comes in
	m.live = true;
	sim_run(&m, 2000);
	feed(&m.b, "+READY\r\n");
	bt_at_session_restored(&m.s, m.now);
	unsigned sends = m.sends;
	sim_run(&m, 4000);		// receiving the reply
	CHECK(m.sends == sends && m.s.state == BT_S_WAKE);
	m.live = false;
	sim_run(&m, BT_HOLDOFF_MS - 50u);
	CHECK(m.sends == sends);	// the hold-off
	// no PIN?, LENAME? or CONN? again: the role query, no AGHF=0 for a module already 0, then the rest
	sim_role(&m, "+AGHF:0\r\n");
	CHECK(m.sends == sends + 3u);	// AGHF?, AUTOCONN, SPKEN (the levels are the user's requests, bt_at_ctl.h)
	// a module that came back in the other role is set back, once
	bt_at_session_restored(&m.s, m.now);
	feed(&m.b, "+READY\r\n");
	sim_role(&m, "+AGHF=1\r\n");
}

// After a restore with no +READY (missed, or the APRS board holding the module off): asked BT_AT_WAKE_MS on with a
// read; an answer resumes the set-up, none restarts the module (supply off and on), all only while quiet
static void test_session_wake(void)
{
	sim_t m;
	sim_init(&m, true);
	feed(&m.b, "+VER:ET12_AQQX_V10043\r\n+READY\r\n");
	sim_setup_answers(&m);
	bt_at_session_restored(&m.s, m.now);
	unsigned probes = m.probes;
	sim_run(&m, BT_AT_WAKE_MS - 50u);
	CHECK(m.probes == probes && m.s.state == BT_S_WAKE);
	CHECK(sim_until(&m, BT_AT_PROBE, 100));
	feed(&m.b, "+VER:ET12_AQQX_V10043\r\n");
	sim_role(&m, "+AGHF:0\r\n");
	// again, and nothing answers: the restart path
	sim_run(&m, 2000);
	bt_at_session_restored(&m.s, m.now);
	sim_run(&m, BT_AT_WAKE_MS + 4u * BT_REPLY_MS);
	CHECK(m.probes == probes + 4u && m.s.state == BT_S_CUT && m.supply == 0);
	sim_run(&m, BT_AT_CUT_MS + 20u);
	CHECK(m.supply == 1 && m.s.state == BT_S_BOOT);
	feed(&m.b, "+READY\r\n");
	sim_setup_answers(&m);
	// audio live during the cut: the supply comes back only when quiet, after the hold-off
	sim_run(&m, 2000);
	bt_at_session_restored(&m.s, m.now);
	sim_run(&m, BT_AT_WAKE_MS + 4u * BT_REPLY_MS);
	CHECK(m.s.state == BT_S_CUT && m.supply == 0);
	m.live = true;
	sim_run(&m, 3000);
	CHECK(m.supply == 0);
	m.live = false;
	sim_run(&m, BT_HOLDOFF_MS + 20u);
	CHECK(m.supply == 1);
}

// Audio went live between the session's tick and the send: the command isn't lost, it goes after the hold-off
static void test_session_unsent(void)
{
	sim_t m;
	sim_init(&m, true);
	feed(&m.b, "+VER:ET12_AQQX_V10043\r\n+READY\r\n");
	m.live_at_send = true;
	sim_run(&m, 20);
	CHECK(m.unsent == 1 && m.sends == 0 && m.s.tries == 0);
	m.live = true;		// the reply plays
	sim_run(&m, 500);
	m.live = false;
	sim_run(&m, BT_HOLDOFF_MS - 50u);
	CHECK(m.sends == 0);
	CHECK(sim_until(&m, "AT+PIN?\r\n", 100));
}

// A module directly on the UART: boot time, then the probe, then the set-up
static void test_session_direct(void)
{
	sim_t m;
	sim_init(&m, true);
	sim_run(&m, BT_AT_BOOT_MS - 20u);
	CHECK(m.probes == 0 && m.s.state == BT_S_BOOT);
	CHECK(sim_until(&m, BT_AT_PROBE, 100));
	feed(&m.b, "+VER:ET12_AQQX_V10043\r\n");
	sim_setup_answers(&m);
	CHECK(m.supply == 1 && !m.s.restarted);
	// it restarts by itself (its supply was cut for a transmission): set up again
	feed(&m.b, "+READY\r\n");
	sim_run(&m, 20);
	CHECK(m.s.state == BT_S_SETUP);
	sim_setup_answers(&m);
	// the user turns it off: ignored, nothing sent, the supply stays on (the audio levels assume it)
	bt_at_session_enable(&m.s, &at, false, m.now);
	unsigned sends = m.sends;
	sim_run(&m, 1000);
	CHECK(m.s.state == BT_S_OFF && m.supply == 1 && m.sends == sends);
	feed(&m.b, "+READY\r\n");
	sim_run(&m, 100);
	CHECK(m.s.state == BT_S_OFF && m.sends == sends);
	// and on: the set-up again
	bt_at_session_enable(&m.s, &at, true, m.now);
	sim_setup_answers(&m);
	CHECK(m.supply == 1);
}

// A module that takes the first steps only (another firmware's gain ranges): on after the role, nothing more sent
static void test_session_steps(void)
{
	sim_t m;
	sim_init(&m, true);
	bt_at_session_steps(&m.s, 2);
	CHECK(m.s.steps == BT_AT_STEP_ROLE + 1u);	// never fewer than through the role
	bt_at_session_steps(&m.s, 200);
	CHECK(m.s.steps == BT_AT_SETUP_STEPS);
	bt_at_session_steps(&m.s, BT_AT_STEP_ROLE + 1u);
	CHECK(sim_until(&m, BT_AT_PROBE, BT_AT_BOOT_MS + 100u));
	feed(&m.b, "+VER:10024\r\n");
	CHECK(sim_until(&m, "AT+PIN?\r\n", 500));
	feed(&m.b, "+PIN:000000\r\n");
	CHECK(sim_until(&m, "AT+LENAME?\r\n", 100));
	feed(&m.b, "+LENAME:RADIO\r\n");
	CHECK(sim_until(&m, "AT+CONN?\r\n", 100));
	feed(&m.b, "+CONN:000000000000,\r\n");
	CHECK(sim_until(&m, "AT+AGHF?\r\n", 500));
	feed(&m.b, "+AGHF:0\r\n");
	unsigned sends = m.sends;
	sim_run(&m, 1000);
	CHECK(bt_session_on(&m.s) && m.sends == sends);
	// In another role: AGHF=0, its restart, then on
	sim_init(&m, true);
	bt_at_session_steps(&m.s, BT_AT_STEP_ROLE + 1u);
	CHECK(sim_until(&m, BT_AT_PROBE, BT_AT_BOOT_MS + 100u));
	feed(&m.b, "+VER:10024\r\n");
	CHECK(sim_until(&m, "AT+AGHF?\r\n", 4000));	// the queries before it unanswered: 4 tries each
	feed(&m.b, "+AGHF:1\r\n");
	CHECK(sim_until(&m, "AT+AGHF=0\r\n", 100));
	feed(&m.b, "OK\r\n+READY\r\n");
	sends = m.sends;
	sim_run(&m, 1000);
	CHECK(bt_session_on(&m.s) && m.sends == sends);
}

// hello, then AT+BTON before the set-up; a board that restarts by itself gets AT+BTON again
static void test_session_hello(void)
{
	sim_t m;
	sim_init(&m, true);
	CHECK(sim_until(&m, BT_AT_BOARD_HELLO, BT_AT_BOOT_MS + (BT_AT_PROBES + 1u) * BT_AT_PROBE_MS + 20u));
	CHECK(m.probes == BT_AT_PROBES && m.s.state == BT_S_HELLO);
	sim_run(&m, (BT_AT_HELLOS - 1u) * BT_AT_HELLO_MS + 20u);
	CHECK(m.hellos == BT_AT_HELLOS);
	sim_run(&m, 100);
	CHECK(m.hellos == BT_AT_HELLOS && m.probes == BT_AT_PROBES);	// waits for the board
	uint16_t errors = m.b.errors;
	feed(&m.b, "\x06+READY\r\n");
	CHECK(sim_until(&m, "AT+BTON\r\n", 100));
	CHECK(m.b.errors == errors && m.s.board);	// the ACK isn't a bad byte
	feed(&m.b, "+BTON\r\n");
	sim_setup_answers(&m);
	CHECK(!m.s.restarted && m.supply == 1);
	// the board restarts by itself: AT+BTON and the set-up again
	feed(&m.b, "\x06+READY\r\n");
	CHECK(sim_until(&m, "AT+BTON\r\n", 100));
	feed(&m.b, "+BTON\r\n");
	sim_setup_answers(&m);
}

// The module behind the APRS board, silent until a restart (the radio in the field): the probe and the hello get
// nothing, the supply goes off BT_AT_CUT_MS and on, the module's +READY ends the wait, AT+BTON before the set-up
static void test_session_restart(void)
{
	sim_t m;
	sim_init(&m, true);
	sim_run(&m, BT_AT_BOOT_MS + BT_AT_PROBES * BT_AT_PROBE_MS + 100u);
	CHECK(m.probes == BT_AT_PROBES && m.s.state == BT_S_HELLO && m.supply == 1 && !m.s.restarted);
	sim_run(&m, BT_AT_BOOT_MS + BT_AT_PROBES * BT_AT_PROBE_MS + 100u);
	CHECK(m.hellos == BT_AT_HELLOS && m.probes == 2u * BT_AT_PROBES);
	CHECK(m.s.state == BT_S_CUT && m.supply == 0 && m.s.restarted);
	sim_run(&m, BT_AT_CUT_MS - 120u);
	CHECK(m.supply == 0);
	sim_run(&m, 100);
	CHECK(m.supply == 1 && m.s.state == BT_S_BOOT);
	sim_run(&m, 500);
	feed(&m.b, "+VER:APRSV200ET12_AQQX_V10043\r\n+READY\r\n");
	CHECK(sim_until(&m, "AT+BTON\r\n", 100));
	sim_run(&m, 3 * BT_AT_PROBE_MS);	// sent again without its answer
	CHECK(strcmp(m.last, "AT+BTON\r\n") == 0 && m.s.tries > 1);
	feed(&m.b, "+BTON\r\n");
	sim_setup_answers(&m);
	CHECK(m.s.restarted);
	// off on the board: nothing sent, the supply stays on
	bt_at_session_enable(&m.s, &at, false, m.now);
	unsigned sends = m.sends;
	sim_run(&m, 1000);
	CHECK(m.s.state == BT_S_OFF && m.supply == 1 && m.sends == sends);
	// on: AT+BTON and the set-up
	bt_at_session_enable(&m.s, &at, true, m.now);
	CHECK(sim_until(&m, "AT+BTON\r\n", 100));
	feed(&m.b, "+BTON\r\n");
	sim_setup_answers(&m);
}

// No module: the probe and the hello, one restart, both again, then nothing more
static void test_session_absent(void)
{
	sim_t m;
	sim_init(&m, true);
	sim_run(&m, 10000);
	CHECK(m.s.state == BT_S_ABSENT && m.probes == 4u * BT_AT_PROBES && m.s.restarted && m.supply == 1);
	CHECK(m.hellos == 2u * BT_AT_HELLOS);
	unsigned sends = m.sends;
	bt_at_session_enable(&m.s, &at, false, m.now);
	bt_at_session_enable(&m.s, &at, true, m.now);
	sim_run(&m, 1000);
	CHECK(m.sends == sends && m.s.state == BT_S_ABSENT);
}

// The setting off at power-on: probed all the same (the menu knows a module is there), then off
static void test_session_off_at_start(void)
{
	sim_t m;
	sim_init(&m, false);
	CHECK(sim_until(&m, BT_AT_PROBE, 2000));
	feed(&m.b, "+VER:ET12_AQQX_V10043\r\n");
	sim_run(&m, 20);
	CHECK(m.s.state == BT_S_OFF && m.supply == 1);
	// a module that never answers a set-up command: each goes its tries, then the next, and it ends up on
	bt_at_session_enable(&m.s, &at, true, m.now);
	sim_run(&m, 20);
	feed(&m.b, "+READY\r\n");
	sim_run(&m, 10000);
	CHECK(bt_session_on(&m.s));
}

// An ERR ends a command's wait at once (the module said no), except the restart's
static void test_session_err(void)
{
	sim_t m;
	sim_init(&m, true);
	feed(&m.b, "+READY\r\n");
	CHECK(sim_until(&m, "AT+PIN?\r\n", 200));
	feed(&m.b, "ERR\r\n");
	CHECK(sim_until(&m, "AT+LENAME?\r\n", 30));
}

// A binary payload in the hand mic's tunnel goes to the accessory's protocol, a text one doesn't
static uint16_t bin_kept, bin_len;
static uint8_t bin_id;
static void mic_bin(const uint8_t *p, uint16_t kept, uint16_t len)
{
	bin_id = p[0];
	bin_kept = kept;
	bin_len = len;
}

static void test_mic_bin(void)
{
	bt_t b;
	test_init(&b);
	b.mic_bin = mic_bin;
	static const uint8_t f[] = "+ADATA:00,016\r\n\x01" "ANY-UV COM MODE\r\n";
	// From a device allowed nothing: its text says what it is, the protocol gets nothing
	feed(&b, "+CONN:3C8DB2101B00,AG\r\n");
	feed_n(&b, f, sizeof(f) - 1u);
	CHECK(bin_id == 0 && b.linked[0].kind == HAL_BT_KIND_MIC);
	b.linked[0].uses = HAL_BT_USE_AUDIO;
	feed_n(&b, f, sizeof(f) - 1u);
	CHECK(bin_id == 0);
	b.linked[0].uses = HAL_BT_USE_PTT;
	feed_n(&b, f, sizeof(f) - 1u);
	CHECK(bin_id == 0x01 && bin_kept == 16 && bin_len == 16);
	CHECK(b.data_kind == HAL_BT_KIND_MIC);
	bin_id = 0;
	feed(&b, "+ADATA:00,006\r\n+PTT=P\r\n");
	CHECK(bin_id == 0 && b.mic_ptt);
}

// A BT01's data link names no address: the one unknown device linked is the mic, in either order; two, no guess
static void test_mic_is(void)
{
	static const uint8_t f[] = "+ADATA:00,016\r\n\x01" "ANY-UV COM MODE\r\n";
	bt_t b;
	test_init(&b);
	feed(&b, "+CONN:3C8DB2101B00,AG\r\n");
	CHECK(b.links == 1 && b.linked[0].kind == HAL_BT_KIND_OTHER);
	uint8_t gen = b.link_gen;
	feed_n(&b, f, sizeof(f) - 1u);
	CHECK(b.linked[0].kind == HAL_BT_KIND_MIC && b.link_gen != gen);
	test_init(&b);
	feed_n(&b, f, sizeof(f) - 1u);
	feed(&b, "+CONN:3C8DB2101B00,AG\r\n");
	CHECK(b.links == 1 && b.linked[0].kind == HAL_BT_KIND_MIC);
	test_init(&b);
	feed(&b, "+CONN:3C8DB2101B00,AG\r\n");
	feed(&b, "+CONN:112233445566,AG\r\n");
	feed_n(&b, f, sizeof(f) - 1u);
	CHECK(b.links == 2 && b.linked[0].kind == HAL_BT_KIND_OTHER && b.linked[1].kind == HAL_BT_KIND_OTHER);
	// Found by a search, a mic has a headset's class: still the mic, and its choices allow its PTT
	test_init(&b);
	b.linked[0].kind = HAL_BT_KIND_HEADSET;
	feed(&b, "+CONN:3C8DB2101B00,AG\r\n");
	b.linked[0].kind = HAL_BT_KIND_HEADSET;
	feed_n(&b, f, sizeof(f) - 1u);
	CHECK(b.links == 1 && b.linked[0].kind == HAL_BT_KIND_MIC);
	static const uint8_t m[6] = { 0x3C, 0x8D, 0xB2, 0x10, 0x1B, 0x00 };
	CHECK(bt_allow(&b, m, HAL_BT_USE_AUDIO | HAL_BT_USE_PTT));
	tunnel(&b, "+PTT=P\r\n");
	CHECK(bt_ptt(&b));
	// A query's usual answer, a role with nothing up, keeps the mic's PTT held; its own role's answer ends it
	feed(&b, "+CONN:000000000000,HOSTDEVICE\r\n+CONN:000000000000,PTTKEYDEVICE\r\n");
	CHECK(b.links == 1 && bt_ptt(&b));
	feed(&b, "+CONN:000000000000,AG\r\n");
	CHECK(b.links == 0 && !bt_ptt(&b));
	// The opening came with a PTT button and a phone up: a device that links next may not be the one that sent it
	test_init(&b);
	feed(&b, "+CONN=0011223344AA,PTT-1\r\n+CONN:2CCF6748017A,HOSTDEVICE\r\n");
	allow_all(&b);
	feed_n(&b, f, sizeof(f) - 1u);
	feed(&b, "+CONN:3C8DB2101B00,AG\r\n");
	CHECK(b.links == 3 && b.linked[2].kind == HAL_BT_KIND_OTHER);
	// The opening written by a classic host: the one unknown device linked isn't made the mic
	test_init(&b);
	feed(&b, "+CONN:2E955A00ABCD,SPP\r\n+CONN:3C8DB2101B00,AG\r\n");
	allow_all(&b);
	feed_n(&b, f, sizeof(f) - 1u);
	CHECK(b.links == 1 && b.linked[0].kind == HAL_BT_KIND_OTHER);
	// or with a classic host up: its payloads come in the same tunnel
	test_init(&b);
	feed(&b, "+CONN:2E955A00ABCD,SPP\r\n");
	allow_all(&b);
	feed_n(&b, f, sizeof(f) - 1u);
	feed(&b, "+CONN:3C8DB2101B00,AG\r\n");
	CHECK(b.links == 1 && b.linked[0].kind == HAL_BT_KIND_OTHER);
}

// Another device's opening never makes a mic of the one that stays, or of the next one: a paired device of no known
// kind would get a mic's PTT for good
static void test_mic_is_not(void)
{
	static const uint8_t L[6] = { 0x3C, 0x8D, 0xB2, 0x10, 0x1B, 0x00 };
	static const char hello[] = "\x01" "ANY-UV COM MODE";
	bt_t b;
	// the mic leaves and the other one stays
	test_init(&b);
	feed(&b, "+CONN:3C8DB2101B00,AG\r\n");
	tunnel(&b, hello);
	CHECK(b.linked[0].kind == HAL_BT_KIND_MIC);
	feed(&b, "+CONN:112233445566,AG\r\n+DISC:3C8DB2101B00,AG\r\n");
	CHECK(b.links == 1 && b.linked[0].kind == HAL_BT_KIND_OTHER);
	// a device the list has no room for opens and leaves
	test_init(&b);
	feed(&b, "+CONN:3C8DB2101B00,AG\r\n+CONN=0011223344AA,PTT-1\r\n+CONN:112233445566,AG\r\n");
	tunnel(&b, hello);
	feed(&b, "+DISC:112233445566,AG\r\n");
	CHECK(b.links == 2 && b.linked[0].kind == HAL_BT_KIND_OTHER);
	tunnel(&b, "V starts as a key event");	// 0x56, but text
	tunnel(&b, "some text");
	CHECK(b.linked[0].kind == HAL_BT_KIND_OTHER);
	// the mic leaves beside a PTT button, and another device links
	test_init(&b);
	feed(&b, "+CONN=0011223344AA,PTT-1\r\n+CONN:3C8DB2101B00,AG\r\n");
	tunnel(&b, hello);
	feed(&b, "+DISC:3C8DB2101B00,AG\r\n+CONN:112233445566,AG\r\n");
	CHECK(b.links == 2 && b.linked[1].kind == HAL_BT_KIND_OTHER);
	// with a Low Energy host up, the mic and the other device leave: the next device to link isn't the mic
	test_init(&b);
	feed(&b, "+CONN:2E955A00ABCD,SPP\r\n+CONN:3C8DB2101B00,AG\r\n+CONN:112233445566,AG\r\n");
	tunnel(&b, hello);
	feed(&b, "+DISC:3C8DB2101B00,AG\r\n+DISC:112233445566,AG\r\n+CONN:AABBCCDDEEFF,AG\r\n");
	CHECK(b.links == 1 && b.linked[0].kind == HAL_BT_KIND_OTHER);
	// the mic waits on the off list, a listed device leaves, then a role's answer clears the off list: the next device
	// to link isn't the mic
	test_init(&b);
	feed(&b, "+CONN=0011223344AA,PTT-1\r\n+CONN=112233445566,SPP-1\r\n+CONN=0011223344AB,PTT-2\r\n"
		 "+CONN:3C8DB2101B00,AG\r\n");
	CHECK(b.links == 3 && b.off_n == 1);
	tunnel(&b, hello);
	feed(&b, "+DISC:112233445566,SPP-1\r\n+CONN:000000000000,AG\r\n+CONN:AABBCCDDEEFF,AG\r\n");
	CHECK(b.links == 3 && b.linked[2].kind == HAL_BT_KIND_OTHER);
	// a device allowed nothing opens beside a paired one of no known kind
	test_init(&b);
	feed(&b, "+CONN:3C8DB2101B00,AG\r\n+CONN=112233445566,SPP-1\r\n");
	b.linked[1].kind = HAL_BT_KIND_PHONE;
	bt_allow(&b, L, HAL_BT_USE_AUDIO);
	tunnel(&b, hello);
	CHECK(b.links == 2 && b.linked[0].kind == HAL_BT_KIND_OTHER);
}

// A paired device the module linked again by itself names only a profile, so its kind is unknown: as the one classic
// device linked it is the data link's, and the core's allowance for it counts; with two such devices, neither's
static void test_data_uses_unknown(void)
{
	static const uint8_t mic[6] = { 0x3C, 0x8D, 0xB2, 0x10, 0x1B, 0x00 };
	bt_t b;
	test_init(&b);
	feed(&b, "+CONN:3C8DB2101B00,AG\r\n");
	CHECK(b.links == 1 && b.linked[0].kind == HAL_BT_KIND_OTHER);
	CHECK(bt_allow(&b, mic, HAL_BT_USE_PTT));
	tunnel(&b, "+PTT=P\r\n");
	CHECK(b.mic_ptt && bt_ptt(&b));
	feed(&b, "+CONN:112233445566,AG\r\n");
	CHECK(b.links == 2 && !bt_ptt(&b));
}

static void probe_feed(const bt_cmdset_t *cs, bt_t *b, const char *line)
{
	for (; *line != '\0'; line++) {
		cs->byte(b, (uint8_t)*line);
	}
}

static void test_et25_probe(void)
{
	const bt_cmdset_t *cs = &bt_cmdset_at_probe;
	bt_session_t s = { 0 };
	bt_t b;
	bt_init(&b);
	CHECK(cs->init(&s, &b, true, true, 0, 0) == 0);
	CHECK(cs->tick(&s, &b, false, false, 0).supply == -1);
	CHECK(cs->tick(&s, &b, true, false, 0).supply == 1);
	probe_feed(cs, &b, "+READY\r\n+VER:ET25_BFDZ_V1004\r\n");
	CHECK(cs->tick(&s, &b, true, false, 499).cmd == NULL && !b.present);
	bt_do_t d = cs->tick(&s, &b, true, false, 500);
	CHECK(d.cmd != NULL && strcmp(d.cmd, "AT+VER?\r\n") == 0);
	CHECK(b.module_ver[0] == '\0');
	probe_feed(cs, &b, "AT+VER?\r\nOK\r\n+VER:ET25_BFDZ_V1noise\r\n+VER:ET25_BFDZ_V10");
	CHECK(cs->tick(&s, &b, true, false, 600).supply == -1 && !b.present);
	probe_feed(cs, &b, "04\r\nOK\r\n");
	CHECK(cs->tick(&s, &b, true, false, 601).supply == 0);
	CHECK(s.state == BT_S_OFF && b.present && strcmp(b.module_ver, "ET25_BFDZ_V1004") == 0);
	CHECK(cs->tick(&s, &b, true, false, 10000).cmd == NULL);
	CHECK(!cs->ask(&b, BT_ASK_SEARCH, NULL, 0));
	CHECK((cs->lacks & HAL_BT_CAP_CONNECTIONS) != 0u);

	bt_init(&b);
	CHECK(cs->init(&s, &b, true, true, 0, 0) == 0);
	CHECK(cs->tick(&s, &b, true, false, 0).supply == 1);
	CHECK(cs->tick(&s, &b, true, false, 500).cmd != NULL);
	probe_feed(cs, &b, "+VER:ET25_BFDZ_V\r\n+VER:wrong-module\r\n");
	CHECK(cs->tick(&s, &b, true, false, 1249).cmd == NULL);
	probe_feed(cs, &b, "+VER:ET25_BFDZ_V1004\r\n");
	CHECK(cs->tick(&s, &b, true, false, 1250).supply == 0);
	CHECK(s.state == BT_S_ABSENT && !b.present && b.module_ver[0] == '\0');

	CHECK(cs->init(&s, &b, true, true, 0, 0) == 0);
	CHECK(cs->tick(&s, &b, true, false, 0).supply == 1);
	CHECK(cs->tick(&s, &b, false, false, 200).supply == 0);
	CHECK(cs->tick(&s, &b, false, false, 500).cmd == NULL);
	CHECK(cs->tick(&s, &b, true, false, 500).supply == -1);

	CHECK(cs->init(&s, &b, true, true, 0, 0) == 0);
	CHECK(cs->tick(&s, &b, true, false, 0).supply == 1);
	CHECK(cs->tick(&s, &b, true, false, 500).cmd != NULL);
	bt_session_unsent(&s);
	CHECK(cs->tick(&s, &b, true, false, 1000).cmd != NULL);
	probe_feed(cs, &b, "+VER:ET25_BFDZ_V1004\r\n");
	CHECK(cs->tick(&s, &b, true, false, 1249).supply == 0 && b.present);

	bt_init(&b);
	CHECK(cs->init(&s, &b, true, true, 0, 0) == 0);
	CHECK(cs->tick(&s, &b, true, false, 0).supply == 1);
	CHECK(cs->tick(&s, &b, true, false, 500).cmd != NULL);
	bt_session_unsent(&s);
	CHECK(cs->tick(&s, &b, true, false, 1000).cmd != NULL);
	probe_feed(cs, &b, "+VER:ET25_BFDZ_V1004\r\n");
	CHECK(cs->tick(&s, &b, true, false, 1250).supply == 0 && !b.present);

	CHECK(cs->init(&s, &b, true, true, 0, 0) == 0);
	CHECK(cs->tick(&s, &b, true, false, 0).supply == 1);
	CHECK(cs->tick(&s, &b, true, false, 500).cmd != NULL);
	probe_feed(cs, &b, "+VER:ET25_BFDZ_V1004\r\n");
	cs->error(&b);
	CHECK(cs->tick(&s, &b, true, false, 501).supply == 0 && !b.present);
}

int main(void)
{
	test_stall();
	test_a55a();
	test_mic_bin();
	test_mic_is_not();
	test_mic_is();
	test_data_uses_unknown();
	test_skip_steady();
	test_stream();
	test_session_steps();
	test_presence();
	test_ptt_sources();
	test_keys();
	test_payloads();
	test_aprs_frames();
	test_release();
	test_hf_owner();
	test_links();
	test_scan();
	test_kinds();
	test_ctl();
	test_rings();
	test_payload_not_lines();
	test_tunnel_owner();
	test_errors();
	test_lost_release();
	test_session_direct();
	test_session_restored();
	test_session_wake();
	test_session_unsent();
	test_session_hello();
	test_session_restart();
	test_session_absent();
	test_session_off_at_start();
	test_session_err();
	test_et25_probe();
	if (failures) {
		printf("# btAtTest FAILED (%d)\n", failures);
		return 1;
	}
	printf("# btAtTest PASSED\n");
	return 0;
}
