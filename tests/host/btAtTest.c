// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// A Bluetooth module's AT lines (drivers/input/bt_at): presence, the APRS board and both versions, the three PTT
// sources and the hand mic's keys in the data tunnel, payloads read by their length, the data link, the
// board's binary APRS frames, a dropped link or a restarted module releasing PTT, and bad bytes and long lines. Then
// the session (bt_at_session.h): probe, a restart for a module that doesn't answer, the set-up, on and off
#include <stdio.h>
#include "input/bt_at/bt_at_session.h"

static int failures;

#define CHECK(cond) do { if (!(cond)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); failures++; } } while (0)

static void feed_n(bt_at_t *b, const uint8_t *p, size_t n)
{
	for (size_t i = 0; i < n; i++) {
		bt_at_byte(b, p[i]);
	}
}

static void feed(bt_at_t *b, const char *s)
{
	feed_n(b, (const uint8_t *)s, strlen(s));
}

// An +ADATA line and its payload, as the module sends them
static void tunnel(bt_at_t *b, const char *payload)
{
	char head[32];
	snprintf(head, sizeof(head), "+ADATA:01,%u\r\n", (unsigned)strlen(payload));
	feed(b, head);
	feed(b, payload);
}

static void test_presence(void)
{
	bt_at_t b;
	bt_at_init(&b);
	CHECK(!b.present);
	feed(&b, "\r\n+VER:ET12_AQQX_V10043\r\n");
	CHECK(b.present && !b.aprs_board && b.lines == 1 && b.errors == 0);
	CHECK(strcmp(b.module_ver, "ET12_AQQX_V10043") == 0 && b.board_ver[0] == '\0');
	CHECK(b.reply == BT_AT_R_VER);
	bt_at_init(&b);
	feed(&b, "ERR\r\n");
	CHECK(b.present && b.reply == BT_AT_R_ERR);
	// the board in front: its version, then the module's
	bt_at_init(&b);
	feed(&b, "+VER:APRSV200ET12_AQQX_V10043\r\n");
	CHECK(b.present && b.aprs_board);
	CHECK(strcmp(b.board_ver, "V200") == 0 && strcmp(b.module_ver, "ET12_AQQX_V10043") == 0);
	bt_at_init(&b);
	feed(&b, "+VER:APRSV106ET12_AQQX_V19043\r\n");
	CHECK(strcmp(b.board_ver, "V106") == 0 && strcmp(b.module_ver, "ET12_AQQX_V19043") == 0);
	// the board without its own version
	bt_at_init(&b);
	feed(&b, "+VER:APRSET12\r\n");
	CHECK(b.aprs_board && b.board_ver[0] == '\0' && strcmp(b.module_ver, "ET12") == 0);
}

static void test_ptt_sources(void)
{
	bt_at_t b;
	bt_at_init(&b);
	feed(&b, "+PTTKEY=1\r\n");
	CHECK(b.fob_ptt && bt_at_ptt(&b));
	feed(&b, "+PTTKEY=0\r\n");
	CHECK(!bt_at_ptt(&b));
	// the module prints ':'
	feed(&b, "+PTTKEY:1\r\n");
	CHECK(b.fob_ptt);
	feed(&b, "+PTTKEY:0\r\n");
	CHECK(!b.fob_ptt);
	// the hands-free button toggles; 0 clears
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
	CHECK(b.mic_ptt && b.fob_ptt && b.in == BT_AT_IN_LINE);
	CHECK(b.errors == 0);
}

static void test_keys(void)
{
	bt_at_t b;
	bt_at_init(&b);
	// 03 / 04: Monitor held from the press to the release
	tunnel(&b, "+KEY=03\r\n");
	CHECK(b.key == 3 && b.key_events == 1 && b.monitor);
	tunnel(&b, "+KEY=04\r\n");
	CHECK(b.key == 4 && !b.monitor);
	// 01 / 02: the knob forward and back, taken once
	tunnel(&b, "+KEY=01\r\n+KEY=01\r\n+KEY=02\r\n+KEY=01\r\n");
	CHECK(b.key == 1 && b.key_events == 6);
	CHECK(bt_at_detents(&b) == 2 && bt_at_detents(&b) == 0);
	// codes out of range do nothing; a malformed one makes the payload someone else's data
	tunnel(&b, "+KEY=05\r\n");
	CHECK(b.key == 1 && b.key_events == 6 && bt_at_detents(&b) == 0);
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
	bt_at_t b;
	bt_at_init(&b);
	CHECK(!bt_at_linked(&b));
	const uint8_t kiss[] = { 0xC0, 0x00, '+', 'X', '\n', 'O', 'K', '\r', '\n', 0xC0 };
	feed(&b, "+ADATA:01,10\r\n");
	feed_n(&b, kiss, sizeof(kiss));
	CHECK(b.in == BT_AT_IN_LINE && b.data_link && b.lines == 1 && b.errors == 0);
	CHECK(b.reply == BT_AT_R_NONE);	// the "OK" inside wasn't a reply
	// the first payload is a data link (a phone's serial link prints no +CONN)
	CHECK(b.data_link && bt_at_linked(&b));
	// the LE tunnel too, with a payload longer than the kept bytes
	bt_at_init(&b);
	char big[200];
	memset(big, 'x', sizeof(big));
	feed(&b, "+DATA:00,200\r\n");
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
	CHECK(!b.data_link && !bt_at_linked(&b));
	// an ERR with no send waiting changes nothing
	tunnel(&b, "x");
	feed(&b, "ERR\r\n");
	CHECK(b.data_link);
	// a length of 0 or past 999 isn't a payload
	bt_at_init(&b);
	feed(&b, "+ADATA:01,0\r\n+ADATA:01,1000\r\n+PTTKEY=1\r\n");
	CHECK(b.in == BT_AT_IN_LINE && !b.data_link && b.fob_ptt);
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

static void test_aprs_frames(void)
{
	bt_at_t b;
	bt_at_init(&b);
	uint8_t f[64];
	size_t n = aprs_frame(f, true);
	feed_n(&b, f, n);
	CHECK(b.aprs_frames == 1 && b.aprs_bad == 0 && b.errors == 0 && b.in == BT_AT_IN_LINE);
	CHECK(b.present && b.aprs_board);
	// a line straight after it, then a frame with a bad FCS
	feed(&b, "+PTTKEY=1\r\n");
	CHECK(b.fob_ptt && b.errors == 0);
	n = aprs_frame(f, false);
	feed_n(&b, f, n);
	CHECK(b.aprs_frames == 1 && b.aprs_bad == 1 && b.errors == 0);
	// several leading flags
	n = aprs_frame(f, true);
	feed(&b, "+APRS:\x7E\x7E");
	feed_n(&b, f + 6, n - 6);
	CHECK(b.aprs_frames == 2);
	// a frame that never ends goes back to lines after BT_AT_APRS_MAX bytes
	feed(&b, "+APRS:\x7E");
	for (unsigned i = 0; i < BT_AT_APRS_MAX + 1u; i++) {
		bt_at_byte(&b, 'a');
	}
	CHECK(b.aprs_bad == 2 && b.in == BT_AT_IN_LINE);
	feed(&b, "+PTTKEY=0\r\n");
	CHECK(!b.fob_ptt);
	// a UART error inside one
	feed(&b, "+APRS:\x7E" "abc");
	bt_at_error(&b);
	CHECK(b.aprs_bad == 3 && b.in == BT_AT_IN_LINE);
}

static void test_release(void)
{
	bt_at_t b;
	const char *ends[] = { "+DISC=0011223344AA,PTT-1\r\n", "+READY\r\n", "+CONN=000000000000,\r\n" };
	for (unsigned i = 0; i < 3; i++) {
		bt_at_init(&b);
		feed(&b, "+PTTKEY=1\r\n+HFREQ:1\r\n");
		tunnel(&b, "+PTT=P\r\n");
		CHECK(bt_at_ptt(&b));
		feed(&b, ends[i]);
		CHECK(!bt_at_ptt(&b));
	}
	// a connection to a real address doesn't
	bt_at_init(&b);
	feed(&b, "+PTTKEY=1\r\n+CONN=0011223344AA,PTT-1\r\n");
	CHECK(bt_at_ptt(&b));
	// a restart ends the data link too
	tunnel(&b, "data");
	feed(&b, "+READY\r\n");
	CHECK(!b.data_link && b.readies == 1);
}

// Links: counted up by +CONN with an address, down by +DISC or the all-zero address, cleared by +READY; never below 0
// and never past BT_AT_LINKS_MAX
static void test_links(void)
{
	bt_at_t b;
	bt_at_init(&b);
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
	for (unsigned i = 0; i < BT_AT_LINKS_MAX + 3u; i++) {
		feed(&b, "+CONN=0011223344AA,PTT-1\r\n");
	}
	CHECK(b.links == BT_AT_LINKS_MAX);
	feed(&b, "+READY\r\n");
	CHECK(b.links == 0);
}

static void test_errors(void)
{
	bt_at_t b;
	bt_at_init(&b);
	// bytes that start no line
	feed(&b, "xyz");
	CHECK(b.errors == 3 && b.lines == 0);
	// a line of BT_AT_LINE_MAX bytes is taken (its kept start parsed); a longer one is dropped whole
	char lng[BT_AT_LINE_MAX + 1];
	memset(lng, 'A', sizeof(lng));
	memcpy(lng, "+SCAN:", 6);
	lng[BT_AT_LINE_MAX] = '\0';
	feed(&b, lng);
	feed(&b, "\n");
	CHECK(b.errors == 3 && b.lines == 1);
	char longer[BT_AT_LINE_MAX + 20];
	memset(longer, 'A', sizeof(longer));
	longer[0] = '+';
	longer[sizeof(longer) - 1] = '\0';
	feed(&b, longer);
	feed(&b, "\r\n+PTTKEY=1\r\n");
	CHECK(b.errors == 4 && b.fob_ptt && b.lines == 2);
	// a UART error ends the line under way
	feed(&b, "+PTTK");
	bt_at_error(&b);
	feed(&b, "EY=0\r\n");
	CHECK(b.fob_ptt);
	feed(&b, "+PTTKEY=0\r\n");
	CHECK(!b.fob_ptt);
}

// --- The session ---

typedef struct {
	bt_at_session_t s;
	bt_at_t b;
	uint32_t now;
	int8_t supply;
	bool live;		// an audio path is live (the board's quiet check false)
	bool live_at_send;	// audio goes live between the session's tick and the send (once)
	unsigned sends, probes, unsent;
	char last[24];
} sim_t;

static void sim_init(sim_t *m, bool on)
{
	memset(m, 0, sizeof(*m));
	m->supply = 1;
	bt_at_init(&m->b);
	bt_at_session_init(&m->s, on, 0);
}

// One 10 ms key scan, as the board runs it
static void sim_tick(sim_t *m)
{
	bt_at_do_t d = { NULL, -1 };
	if (bt_at_session_may(&m->s, !m->live, m->now)) {
		d = bt_at_session_tick(&m->s, &m->b, m->now);
	}
	if (d.cmd != NULL && m->live_at_send) {
		m->live_at_send = false;
		m->unsent++;
		bt_at_session_unsent(&m->s);
		d.cmd = NULL;
	}
	if (d.cmd != NULL) {
		m->sends++;
		if (strcmp(d.cmd, BT_AT_PROBE) == 0) {
			m->probes++;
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
	if (bt_at_aghf(&m->b) != 0) {
		CHECK(sim_until(m, "AT+AGHF=0\r\n", 100));
		sim_run(m, 500);
		CHECK(m->s.state == BT_AT_S_SETUP);	// waits for the restart
		feed(&m->b, "OK\r\n+READY\r\n");
	}
	bool normal = bt_at_aghf(&m->b) == 0;
	unsigned role_sets = 0;
	CHECK(sim_until_counting(m, "AT+AUTOCONN=1\r\n", 100, "AT+AGHF=0\r\n", &role_sets));
	CHECK(!normal || role_sets == 0);
	feed(&m->b, "OK\r\n");
	CHECK(sim_until(m, "AT+MICGAIN=230\r\n", 100));
	feed(&m->b, "OK\r\n");
	CHECK(sim_until(m, "AT+SPKGAIN=235\r\n", 100));
	feed(&m->b, "OK\r\n");
	CHECK(sim_until(m, "AT+SPKEN=0\r\n", 100));
	feed(&m->b, "OK\r\n");
	sim_run(m, 50);
	CHECK(bt_at_session_on(&m->s));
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
	CHECK(m.sends == sends && m.s.state == BT_AT_S_WAKE);
	m.live = false;
	sim_run(&m, BT_AT_HOLDOFF_MS - 50u);
	CHECK(m.sends == sends);	// the hold-off
	// no PIN?, LENAME? or CONN? again: the role query, no AGHF=0 for a module already 0, then the rest
	sim_role(&m, "+AGHF:0\r\n");
	CHECK(m.sends == sends + 5u);	// AGHF?, AUTOCONN, MICGAIN, SPKGAIN, SPKEN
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
	CHECK(m.probes == probes && m.s.state == BT_AT_S_WAKE);
	CHECK(sim_until(&m, BT_AT_PROBE, 100));
	feed(&m.b, "+VER:ET12_AQQX_V10043\r\n");
	sim_role(&m, "+AGHF:0\r\n");
	// again, and nothing answers: the restart path
	sim_run(&m, 2000);
	bt_at_session_restored(&m.s, m.now);
	sim_run(&m, BT_AT_WAKE_MS + 4u * BT_AT_REPLY_MS);
	CHECK(m.probes == probes + 4u && m.s.state == BT_AT_S_CUT && m.supply == 0);
	sim_run(&m, BT_AT_CUT_MS + 20u);
	CHECK(m.supply == 1 && m.s.state == BT_AT_S_BOOT);
	feed(&m.b, "+READY\r\n");
	sim_setup_answers(&m);
	// audio live during the cut: the supply comes back only when quiet, after the hold-off
	sim_run(&m, 2000);
	bt_at_session_restored(&m.s, m.now);
	sim_run(&m, BT_AT_WAKE_MS + 4u * BT_AT_REPLY_MS);
	CHECK(m.s.state == BT_AT_S_CUT && m.supply == 0);
	m.live = true;
	sim_run(&m, 3000);
	CHECK(m.supply == 0);
	m.live = false;
	sim_run(&m, BT_AT_HOLDOFF_MS + 20u);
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
	sim_run(&m, BT_AT_HOLDOFF_MS - 50u);
	CHECK(m.sends == 0);
	CHECK(sim_until(&m, "AT+PIN?\r\n", 100));
}

// A module directly on the UART: boot time, then the probe, then the set-up
static void test_session_direct(void)
{
	sim_t m;
	sim_init(&m, true);
	sim_run(&m, BT_AT_BOOT_MS - 20u);
	CHECK(m.probes == 0 && m.s.state == BT_AT_S_BOOT);
	CHECK(sim_until(&m, BT_AT_PROBE, 100));
	feed(&m.b, "+VER:ET12_AQQX_V10043\r\n");
	sim_setup_answers(&m);
	CHECK(m.supply == 1 && !m.s.restarted);
	// it restarts by itself (its supply was cut for a transmission): set up again
	feed(&m.b, "+READY\r\n");
	sim_run(&m, 20);
	CHECK(m.s.state == BT_AT_S_SETUP);
	sim_setup_answers(&m);
	// the user turns it off: ignored, nothing sent, the supply stays on (the audio levels assume it)
	bt_at_session_enable(&m.s, &m.b, false, m.now);
	unsigned sends = m.sends;
	sim_run(&m, 1000);
	CHECK(m.s.state == BT_AT_S_OFF && m.supply == 1 && m.sends == sends);
	feed(&m.b, "+READY\r\n");
	sim_run(&m, 100);
	CHECK(m.s.state == BT_AT_S_OFF && m.sends == sends);
	// and on: the set-up again
	bt_at_session_enable(&m.s, &m.b, true, m.now);
	sim_setup_answers(&m);
	CHECK(m.supply == 1);
}

// The module behind the APRS board, silent until a restart (the radio in the field): the probe gets nothing, the
// supply goes off BT_AT_CUT_MS and on, the module's +READY ends the wait, AT+BTON before the set-up
static void test_session_restart(void)
{
	sim_t m;
	sim_init(&m, true);
	sim_run(&m, BT_AT_BOOT_MS + BT_AT_PROBES * BT_AT_PROBE_MS + 100u);
	CHECK(m.probes == BT_AT_PROBES && m.s.state == BT_AT_S_CUT && m.supply == 0 && m.s.restarted);
	sim_run(&m, BT_AT_CUT_MS - 120u);
	CHECK(m.supply == 0);
	sim_run(&m, 100);
	CHECK(m.supply == 1 && m.s.state == BT_AT_S_BOOT);
	sim_run(&m, 500);
	feed(&m.b, "+VER:APRSV200ET12_AQQX_V10043\r\n+READY\r\n");
	CHECK(sim_until(&m, "AT+BTON\r\n", 100));
	sim_run(&m, 3 * BT_AT_PROBE_MS);	// sent again without its answer
	CHECK(strcmp(m.last, "AT+BTON\r\n") == 0 && m.s.tries > 1);
	feed(&m.b, "+BTON\r\n");
	sim_setup_answers(&m);
	CHECK(m.s.restarted);
	// off on the board: nothing sent, the supply stays on
	bt_at_session_enable(&m.s, &m.b, false, m.now);
	unsigned sends = m.sends;
	sim_run(&m, 1000);
	CHECK(m.s.state == BT_AT_S_OFF && m.supply == 1 && m.sends == sends);
	// on: AT+BTON and the set-up
	bt_at_session_enable(&m.s, &m.b, true, m.now);
	CHECK(sim_until(&m, "AT+BTON\r\n", 100));
	feed(&m.b, "+BTON\r\n");
	sim_setup_answers(&m);
}

// No module: the probe, one restart, the probe again, then nothing more
static void test_session_absent(void)
{
	sim_t m;
	sim_init(&m, true);
	sim_run(&m, 10000);
	CHECK(m.s.state == BT_AT_S_ABSENT && m.probes == 2u * BT_AT_PROBES && m.s.restarted && m.supply == 1);
	unsigned sends = m.sends;
	bt_at_session_enable(&m.s, &m.b, false, m.now);
	bt_at_session_enable(&m.s, &m.b, true, m.now);
	sim_run(&m, 1000);
	CHECK(m.sends == sends && m.s.state == BT_AT_S_ABSENT);
}

// The setting off at power-on: probed all the same (the menu knows a module is there), then off
static void test_session_off_at_start(void)
{
	sim_t m;
	sim_init(&m, false);
	CHECK(sim_until(&m, BT_AT_PROBE, 2000));
	feed(&m.b, "+VER:ET12_AQQX_V10043\r\n");
	sim_run(&m, 20);
	CHECK(m.s.state == BT_AT_S_OFF && m.supply == 1);
	// a module that never answers a set-up command: each goes its tries, then the next, and it ends up on
	bt_at_session_enable(&m.s, &m.b, true, m.now);
	sim_run(&m, 20);
	feed(&m.b, "+READY\r\n");
	sim_run(&m, 10000);
	CHECK(bt_at_session_on(&m.s));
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

int main(void)
{
	test_presence();
	test_ptt_sources();
	test_keys();
	test_payloads();
	test_aprs_frames();
	test_release();
	test_links();
	test_errors();
	test_session_direct();
	test_session_restored();
	test_session_wake();
	test_session_unsent();
	test_session_restart();
	test_session_absent();
	test_session_off_at_start();
	test_session_err();
	if (failures) {
		printf("# btAtTest FAILED (%d)\n", failures);
		return 1;
	}
	printf("# btAtTest PASSED\n");
	return 0;
}
