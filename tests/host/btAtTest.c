// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// A Bluetooth module's AT lines (drivers/input/bt_at): presence, the APRS board and both versions, the three PTT
// sources and the hand mic's keys in the data tunnel, payloads read by their length, the data link, the
// board's binary APRS frames, a dropped link or a restarted module releasing PTT, and bad bytes and long lines. Then
// the session (bt_at_session.h): probe, a restart for a module that doesn't answer, the set-up, on and off. Last the
// bench's raw line (bt_at_raw.h): which lines may go, one at a time, and the recorded reply
#include <stdio.h>
#include "input/bt_at/bt_at_session.h"
#include "input/bt_at/bt_at_raw.h"
#include "input/bt_at/bt01_link.h"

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

// The hand mic's address from the AG slot (Settings > Connections > Bluetooth), measured on the bench: the query lists
// every slot, the empty ones all '0'; +DISC: and +READY clear it
static void test_peer_addr(void)
{
	bt_at_t b;
	bt_at_init(&b);
	feed(&b, "+CONN:3C8DB2101B00,AG\r\n+CONN:000000000000,PTTKEYDEVICE\r\n+CONN:000000000000,HOSTDEVICE\r\n");
	CHECK(b.peer && strcmp(b.peer_addr, "3C8DB2101B00") == 0);
	feed(&b, "+DISC:3C8DB2101B00,AG\r\n");
	CHECK(!b.peer && b.peer_addr[0] == 0);
	feed(&b, "+CONN:3C8DB2101B00,AG\r\n+CONN:000000000000,AG\r\n");
	CHECK(!b.peer && b.peer_addr[0] == 0);
	feed(&b, "+CONN:3C8DB2101B00,AG\r\n+READY\r\n");
	CHECK(!b.peer && b.peer_addr[0] == 0);
}

// The channel record's power box: bits 2-3 of byte 8 take the radio's level, the rest of the byte and the sum follow
static void test_ch_power(void)
{
	uint8_t f[16] = {0x04, 0x2D};
	f[10] = 0x1C;	// the default channel: Turbo
	uint8_t s = 0;
	for (int i = 0; i < 15; i++)
		s = (uint8_t)(s + f[i]);
	f[15] = s;
	bt01_ch_power(f, 16, 0);
	CHECK(f[10] == 0x10);
	CHECK(f[15] == (uint8_t)(s - 0x0C));
	bt01_ch_power(f, 16, 2);
	CHECK(f[10] == 0x18);
	uint8_t g[73] = {0x04, 0x2D};
	bt01_ch_fill(g, 73, 464500000u, 0, true, false, "Bench", 4, 0);
	CHECK(g[2] == 0x46 && g[3] == 0x45 && g[4] == 0x00 && g[5] == 0x00);
	CHECK(g[10] == 0x10 && memcmp(g + 37, "Bench", 5) == 0 && g[42] == 0);
	uint8_t t = 0;
	for (int i = 0; i < 72; i++)
		t = (uint8_t)(t + g[i]);
	CHECK(g[72] == t);
	uint8_t l[BT01_CH_LONG] = {0x04, 0x2D};	// the long form: the channel number too
	bt01_ch_fill(l, BT01_CH_LONG, 146520000u, 1, false, true, "A long channel name", 0x0102, 9);
	CHECK(memcmp(l + 37, "A long channel n", 16) == 0 && l[53] == 0 && l[72] == 9 && l[73] == 0x01 && l[74] == 0x02);
	uint8_t z[37] = {0x04, 0x29};
	bt01_zone_fill(z, 37, "Simplex", 3, 7);
	CHECK(memcmp(z + 2, "Simplex", 8) == 0 && z[34] == 3 && z[35] == 7);
	t = 0;
	for (int i = 0; i < 36; i++)
		t = (uint8_t)(t + z[i]);
	CHECK(z[36] == t);
	uint8_t sc[145] = {0x57, 0x48};	// the mic's stop scan: always acknowledged
	uint8_t ack[BT01_REPLY_MAX];
	CHECK(bt01_reply(sc, sizeof sc, ack) == 5 && ack[0] == 0x03 && ack[1] == 0x57 && ack[4] == 0x5A);
	uint8_t r[99] = {0x04, 0x05};
	bt01_rec05_fill(r, 99, true, false, 2, 5, 0);
	CHECK(r[15] == 1 && r[16] == 0 && r[25] == 2 && r[26] == 5 && r[37] == 0);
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
	unsigned sends, probes, hellos, unsent;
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

// The APRS board as an AT-D578UVIII Plus has it (board V106): silent to the probe, its ACK and +READY after the
// hello, then AT+BTON before the set-up; a board that restarts by itself gets AT+BTON again
static void test_session_hello(void)
{
	sim_t m;
	sim_init(&m, true);
	CHECK(sim_until(&m, BT_AT_BOARD_HELLO, BT_AT_BOOT_MS + (BT_AT_PROBES + 1u) * BT_AT_PROBE_MS + 20u));
	CHECK(m.probes == BT_AT_PROBES && m.s.state == BT_AT_S_HELLO);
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

// The module behind the APRS board, silent until a restart: the probe and the hello get nothing, the supply goes off
// BT_AT_CUT_MS and on, the module's +READY ends the wait, AT+BTON before the set-up
static void test_session_restart(void)
{
	sim_t m;
	sim_init(&m, true);
	sim_run(&m, BT_AT_BOOT_MS + BT_AT_PROBES * BT_AT_PROBE_MS + 100u);
	CHECK(m.probes == BT_AT_PROBES && m.s.state == BT_AT_S_HELLO && m.supply == 1 && !m.s.restarted);
	sim_run(&m, BT_AT_BOOT_MS + BT_AT_PROBES * BT_AT_PROBE_MS + 100u);
	CHECK(m.hellos == BT_AT_HELLOS && m.probes == 2u * BT_AT_PROBES);
	CHECK(m.s.state == BT_AT_S_CUT && m.supply == 0 && m.s.restarted);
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

// No module: the probe and the hello, one restart, both again, then nothing more
static void test_session_absent(void)
{
	sim_t m;
	sim_init(&m, true);
	sim_run(&m, 10000);
	CHECK(m.s.state == BT_AT_S_ABSENT && m.probes == 4u * BT_AT_PROBES && m.s.restarted && m.supply == 1);
	CHECK(m.hellos == 2u * BT_AT_HELLOS);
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

// The bench's raw line: AT, printable, no BAUD; one at a time; the reply recorded for BT_AT_RAW_MS, cut at
// BT_AT_RAW_KEEP but counted
static void test_raw(void)
{
	bt_at_raw_t r;
	uint8_t out[BT_AT_RAW_KEEP + 8];
	uint16_t got;
	bool waiting, recording;
	bt_at_raw_init(&r);
	CHECK(bt_at_raw_queue(&r, "VER?", 4) == BT_AT_RAW_BAD);
	CHECK(bt_at_raw_queue(&r, "A", 1) == BT_AT_RAW_BAD);
	CHECK(bt_at_raw_queue(&r, "AT+X\r", 5) == BT_AT_RAW_BAD);
	CHECK(bt_at_raw_queue(&r, "AT+BAUD=9600", 12) == BT_AT_RAW_BAD);
	char longest[BT_AT_RAW_LINE_MAX + 2];
	memset(longest, 'A', sizeof(longest));
	longest[1] = 'T';
	CHECK(bt_at_raw_queue(&r, longest, BT_AT_RAW_LINE_MAX + 1u) == BT_AT_RAW_BAD);
	CHECK(bt_at_raw_queue(&r, longest, BT_AT_RAW_LINE_MAX) == BT_AT_RAW_OK);
	bt_at_raw_init(&r);
	// a tunnel send: any payload bytes, exactly the length its header says, sent without CR LF after
	CHECK(bt_at_raw_queue(&r, "AT+ADATA=01,003\r\n\x01\x00\xFF", 20) == BT_AT_RAW_OK);
	CHECK(bt_at_raw_take(&r, 0) == 20 && memcmp(r.line + 17, "\x01\x00\xFF", 3) == 0);
	bt_at_raw_init(&r);
	CHECK(bt_at_raw_queue(&r, "AT+ADATA=01,004\r\n\x01\x00\xFF", 20) == BT_AT_RAW_BAD);
	CHECK(bt_at_raw_queue(&r, "AT+ADATA=01,0x3\r\n\x01\x00\xFF", 20) == BT_AT_RAW_BAD);
	CHECK(bt_at_raw_queue(&r, "AT+ADATA=01,000\r\n", 17) == BT_AT_RAW_BAD);
	bt_at_raw_init(&r);

	bt_at_raw_byte(&r, 'x');		// before any line: not recorded
	CHECK(bt_at_raw_read(&r, out, sizeof(out), &got, &waiting, &recording) == 0 && got == 0 && !waiting);
	CHECK(bt_at_raw_queue(&r, "AT+VER?", 7) == BT_AT_RAW_OK);
	CHECK(bt_at_raw_queue(&r, "AT+PIN?", 7) == BT_AT_RAW_BUSY);
	bt_at_raw_read(&r, out, sizeof(out), &got, &waiting, &recording);
	CHECK(waiting && !recording);
	uint8_t n = bt_at_raw_take(&r, 1000);
	CHECK(n == 9 && memcmp(r.line, "AT+VER?\r\n", 9) == 0);
	bt_at_raw_sent(&r);
	const char *reply = "+VER:ET12\r\nOK\r\n";
	for (const char *c = reply; *c != '\0'; c++) {
		bt_at_raw_byte(&r, (uint8_t)*c);
	}
	CHECK(bt_at_raw_read(&r, out, sizeof(out), &got, &waiting, &recording) == strlen(reply));
	CHECK(got == strlen(reply) && !waiting && recording && memcmp(out, reply, got) == 0);
	CHECK(bt_at_raw_read(&r, out, 4, &got, &waiting, &recording) == 4 && got == strlen(reply));
	bt_at_raw_tick(&r, 1000 + BT_AT_RAW_MS - 1);
	CHECK(r.recording);
	bt_at_raw_tick(&r, 1000 + BT_AT_RAW_MS);
	CHECK(!r.recording);
	bt_at_raw_byte(&r, 'y');		// after the window: not recorded
	bt_at_raw_read(&r, out, sizeof(out), &got, &waiting, &recording);
	CHECK(got == strlen(reply) && !recording);

	// A long reply: the first BT_AT_RAW_KEEP bytes kept, all counted; the next line starts over
	CHECK(bt_at_raw_queue(&r, "AT+SCAN", 7) == BT_AT_RAW_OK);
	bt_at_raw_take(&r, 5000);
	bt_at_raw_sent(&r);
	for (unsigned i = 0; i < BT_AT_RAW_KEEP + 50u; i++) {
		bt_at_raw_byte(&r, (uint8_t)('a' + i % 26u));
	}
	CHECK(bt_at_raw_read(&r, out, sizeof(out), &got, &waiting, &recording) == BT_AT_RAW_KEEP);
	CHECK(got == BT_AT_RAW_KEEP + 50u && out[0] == 'a');
	CHECK(out[BT_AT_RAW_KEEP - 1u] == (uint8_t)('a' + (BT_AT_RAW_KEEP - 1u) % 26u));
}

// The dump: each read empties the ring, across its wrap; a byte that finds it full is counted, not kept
static void test_raw_stream(void)
{
	bt_at_raw_t r;
	uint8_t out[BT_AT_RAW_KEEP];
	uint16_t got;
	bool waiting, recording;
	bt_at_raw_init(&r);
	bt_at_raw_stream(&r, true);
	for (unsigned round = 0; round < 3; round++) {
		for (unsigned i = 0; i < 200u; i++) {
			bt_at_raw_byte(&r, (uint8_t)(round * 7u + i));
		}
		CHECK(bt_at_raw_read(&r, out, sizeof(out), &got, &waiting, &recording) == 200u && recording && got == 0);
		CHECK(out[0] == (uint8_t)(round * 7u) && out[199] == (uint8_t)(round * 7u + 199u));
	}
	CHECK(bt_at_raw_read(&r, out, sizeof(out), &got, &waiting, &recording) == 0);
	for (unsigned i = 0; i < BT_AT_RAW_KEEP + 10u; i++) {
		bt_at_raw_byte(&r, 1);
	}
	CHECK(bt_at_raw_read(&r, out, sizeof(out), &got, &waiting, &recording) == BT_AT_RAW_KEEP - 1u && got == 11u);
	bt_at_raw_stream(&r, false);
	CHECK(bt_at_raw_read(&r, out, sizeof(out), &got, &waiting, &recording) == 0 && !recording);
}

// A binary tunnel payload of n bytes
static void tunnel_n(bt_at_t *b, const uint8_t *p, size_t n)
{
	char head[32];
	snprintf(head, sizeof(head), "+ADATA:01,%03u\r\n", (unsigned)n);
	feed(b, head);
	feed_n(b, p, n);
	feed(b, "\r\n");
}

// The BT01's check (bt01_link.h): the driver keeps each binary request, and the replies match the ones seen on the
// wire (docs/spec/bt01-mic.md)
static void test_bt01(void)
{
	bt_at_t b;
	uint8_t out[BT01_REPLY_MAX];
	bt_at_init(&b);
	tunnel_n(&b, (const uint8_t *)BT01_HELLO, sizeof(BT01_HELLO) - 1u);
	CHECK(b.req_new && b.req_n == 16u && bt01_hello(b.req, b.req_n));
	static const uint8_t ack1[] = {0x03, 0x01, 0x00, 0x00, 0x04};
	CHECK(bt01_reply(b.req, b.req_n, out) == 5u && memcmp(out, ack1, 5u) == 0);
	b.req_new = false;

	static const uint8_t ask2[] = {0x04, 0x02, 0x00, 0x00, 0x00, 0x00};
	tunnel_n(&b, ask2, sizeof(ask2));
	CHECK(b.req_new && b.req_n == 6u && !bt01_hello(b.req, b.req_n));
	CHECK(bt01_reply(b.req, b.req_n, out) == 33u && out[0] == 0x04 && out[1] == 0x02);
	CHECK(memcmp(out + 2, "V209", 4u) == 0 && out[6] == 0);
	uint8_t s = 0;
	for (unsigned i = 0; i < 32u; i++) {
		s = (uint8_t)(s + out[i]);
	}
	CHECK(out[32] == s);

	static const uint8_t ask5[] = {0x04, 0x05, 0x00, 0x00, 0x00, 0x00};
	CHECK(bt01_reply(ask5, 6u, out) == 99u && out[31] == 0x04 && out[45] == 0x05 && out[98] == 0xA8);	// as on the wire
	static const uint8_t ask6[] = {0x04, 0x06, 0x00, 0x00, 0x00, 0x00};
	CHECK(bt01_reply(ask6, 6u, out) == 99u && out[2] == 0xE8 && out[3] == 0x03 && out[98] == 0x4C);
	static const uint8_t ask2c[] = {0x04, 0x2C, 0x00, 0x00, 0x00, 0x00};
	uint16_t n2c = bt01_reply(ask2c, 6u, out);
	CHECK(n2c == 73u);
	CHECK(out[2] == 0x14);
	CHECK(strncmp((const char *)out + 38, "National Symplex", 16u) == 0);
	CHECK(sizeof(bt01_ch_a) == 70u && sizeof(bt01_ch_b) == 70u);
	static const uint8_t ask51[] = {0x04, 0x51, 0x07, 0x00, 0x00, 0x00};
	static const uint8_t r51[] = {0x04, 0x51, 0x14, 0x39, 0x00, 0x00, 0xE7, 0x07, 0x06, 0x03, 0x00, 0x99};
	CHECK(bt01_reply(ask51, 6u, out) == 12u && memcmp(out, r51, 12u) == 0);	// as on the wire, exactly
	static const uint8_t ask26[] = {0x04, 0x26, 0x03, 0x00, 0x00, 0x00};
	CHECK(bt01_reply(ask26, 6u, out) == 172u && out[2] == 0x03 && out[171] == 0x2D);
	static const uint8_t ask50[] = {0x04, 0x50, 0x00, 0x00, 0x00, 0x00};
	static const uint8_t r50[] = {0x04, 0x50, 0x00, 0x00, 0x54};
	CHECK(bt01_reply(ask50, 6u, out) == 5u && memcmp(out, r50, 5u) == 0);
	static const uint8_t ask5b[] = {0x04, 0x5B, 0x00, 0x00, 0x00, 0x00};
	static const uint8_t r5b[] = {0x04, 0x5B, 0x00, 0x5F};
	CHECK(bt01_reply(ask5b, 6u, out) == 4u && memcmp(out, r5b, 4u) == 0);

	static const uint8_t end[] = "\x64" "COM CHECK END";
	static const uint8_t ack64[] = {0x03, 0x64, 0x00, 0x00, 0x67};
	CHECK(bt01_reply(end, 14u, out) == 5u && memcmp(out, ack64, 5u) == 0);
	static const uint8_t alive[] = {0x61};
	static const uint8_t ack61[] = {0x03, 0x61, 0x00, 0x00, 0x64};
	CHECK(bt01_reply(alive, 1u, out) == 5u && memcmp(out, ack61, 5u) == 0);

	static const uint8_t stat[] = {0x5A, 0x00, 0x00, 0x00, 0x01};
#if BT01_5A_ACK
	static const uint8_t ack5a[] = {0x03, 0x5A, 0x00, 0x00, 0x5D};
	CHECK(bt01_reply(stat, 5u, out) == 5u && memcmp(out, ack5a, 5u) == 0);
	static const uint8_t stat8[] = {0x5A, 0x0D, 0x08, 0x03, 0x02};
	CHECK(bt01_reply(stat8, 5u, out) == 5u && memcmp(out, ack5a, 5u) == 0);
#else
	static const uint8_t r5a[] = {0x5A, 0, 0, 0, 1, BT01_STATUS_5, 0, 0, 0, 0, 0, 0, 0, 0, 0,
				      (uint8_t)(0x5B + BT01_STATUS_5)};
	CHECK(bt01_reply(stat, 5u, out) == 16u && memcmp(out, r5a, 16u) == 0);
	static const uint8_t stat8[] = {0x5A, 0x0D, 0x08, 0x03, 0x02};	// its fields come back
	CHECK(bt01_reply(stat8, 5u, out) == 16u && memcmp(out, stat8, 5u) == 0 && out[15] == 0x74);
#endif
	static const uint8_t cut[] = {0x08, 0x00, 0x02};	// a 5A that lost bytes on the way: no answer
	CHECK(bt01_reply(cut, 3u, out) == 0);
	CHECK(bt01_reply(stat8, 4u, out) == 0);

	// Past the check its PTT comes as 56 01 / 56 00 (23 bytes), each acknowledged
	uint8_t key[23] = {0x56, 0x01};
	tunnel_n(&b, key, sizeof(key));
	CHECK(b.mic_ptt && b.req_new);
	static const uint8_t ack56d[] = {0x03, 0x56, 0x00, 0x00, 0x59};	// the same ack down and up
	CHECK(bt01_reply(b.req, b.req_n, out) == 5u && memcmp(out, ack56d, 5u) == 0);
	key[1] = 0x00;
	tunnel_n(&b, key, sizeof(key));
	CHECK(!b.mic_ptt);
	static const uint8_t ack56u[] = {0x03, 0x56, 0x00, 0x00, 0x59};
	CHECK(bt01_reply(b.req, b.req_n, out) == 5u && memcmp(out, ack56u, 5u) == 0);
	CHECK(bt01_reply(key, 6u, out) == 0);	// cut short: no answer

	// The radio's state and call frames around a transmission (5E: the bytes and sums seen on the wire)
	static const uint8_t st_tx[] = {0x5E, 0x02, 0x60, 0x01, 0x02, 0x01, 0x00, 0x0C, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xD0};
	static const uint8_t st_idle[] = {0x5E, 0x00, 0x60, 0x00, 0x00, 0x00, 0x00, 0x0C, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xCA};
	CHECK(bt01_state(out, true) == 18u && memcmp(out, st_tx, 18u) == 0);
	CHECK(bt01_state(out, false) == 18u && memcmp(out, st_idle, 18u) == 0);
	CHECK(bt01_call(out, true) == 112u && out[0] == 0x58 && out[1] == 0x81 && out[109] == 0x10 && out[111] == 0x6A);
	CHECK(bt01_call(out, false) == 112u && out[1] == 0x01 && out[111] == 0xEA);
	bt01_clock_fill(out, 10626u, 23015u, -360);	// 1 Jun 2026 02:30:15 UTC: 20:30 on 31 May in Central time
	CHECK(out[2] == 20 && out[3] == 30 && out[4] == 15 && out[6] == 0xEA && out[7] == 0x07 && out[8] == 5 &&
	      out[9] == 31 && out[11] == (uint8_t)(0x04 + 0x51 + 20 + 30 + 15 + 0xEA + 0x07 + 5 + 31));
	bt01_clock_fill(out, 311226u, 220000u, 180);	// 31 Dec 2026 22:00 UTC + 3 h: 1 Jan 2027
	CHECK(out[2] == 1 && out[6] == 0xEB && out[8] == 1 && out[9] == 1);
	{	// the GPS page: 1 Jun 2026 02:30:15 UTC, 41.8781136 N 87.6297982 W, 20 km/h, 181 m
		uint8_t g[BT01_GPS_LEN];
		bt01_gps_fill(g, 418781136, -876297982, 20u, 181, 10626u, 23015u, 0);
		CHECK(g[0] == 0x04 && g[1] == 0x52 && strcmp((char *)g + 2, "41.878114N") == 0);
		CHECK(strcmp((char *)g + 17, "087.629798W") == 0 && strcmp((char *)g + 32, "V:12.4mph") == 0);
		CHECK(strcmp((char *)g + 57, "H:594ft") == 0 && strcmp((char *)g + 67, "26-06-01") == 0);
		CHECK(strcmp((char *)g + 77, "02:30:15") == 0);
		uint8_t sum = 0;
		for (unsigned i = 0; i < BT01_GPS_LEN - 1u; i++) {
			sum = (uint8_t)(sum + g[i]);
		}
		CHECK(g[BT01_GPS_LEN - 1u] == sum);
		bt01_gps_fill(g, -338688197, 1512092955, 0xFFFFu, INT32_MIN, 0u, 0xFFFFFFFFu, 0);	// no speed, height, time
		CHECK(strcmp((char *)g + 2, "33.868820S") == 0 && strcmp((char *)g + 17, "151.209296E") == 0);
		CHECK(g[32] == 0 && g[57] == 0 && g[67] == 0 && g[77] == 0);
	}
	uint8_t vfo[23] = {0x2F, 0x03, 0x00, 0x44, 0x70, 0x05};	// a frequency typed on the mic
	static const uint8_t ack2f[] = {0x03, 0x2F, 0x00, 0x00, 0x32};
	CHECK(bt01_reply(vfo, 23u, out) == 5u && memcmp(out, ack2f, 5u) == 0);
	CHECK(bt01_reply(vfo, 22u, out) == 0);
	static const uint8_t rx_idle[] = {0x5A, 0, 0, 0x18, 0x40, 0, 0xFF, 0x8B, 0, 0, 0, 0, 0, 0, 0, 0x3C};	// as on the wire
	CHECK(bt01_rx_idle(out) == 16u && memcmp(out, rx_idle, 16u) == 0);
	{	// The GPS bits the mic's GPS Info goes by, in every status: the 5A at byte 3, the 04 5A reply at byte 4
		uint8_t st[BT01_REPLY_MAX];
		(void)bt01_rx_idle(st);
		bt01_status_gps(st, 16u, 0u);	// GPS off: "GPS not turned on"
		CHECK(st[3] == 0x00 && st[15] == 0x24);
		bt01_status_gps(st, 16u, BT01_GPS_ON);	// on, no position: "No GPS Position"
		CHECK(st[3] == 0x08 && st[15] == 0x2C);
		(void)bt01_rx_tx(st);
		bt01_status_gps(st, 16u, BT01_GPS_ON);	// transmitting kept
		CHECK(st[3] == 0x09 && st[15] == 0x2D);
		CHECK(bt01_status_flip(st, true) == 16u && st[3] == 0x00);
		bt01_status_gps(st, 16u, BT01_GPS_ON | BT01_GPS_FIX);	// the flip no longer shuts the page
		CHECK(st[3] == 0x18 && st[12] == 0x01 && st[15] == (uint8_t)(0x5A + 0x18 + 0x01));
		static const uint8_t ask5a[] = {0x04, 0x5A, 0x00, 0x00, 0x00, 0x00};
		CHECK(bt01_reply(ask5a, 6u, st) == 17u && st[4] == 0x00);
		bt01_status_gps(st, 17u, BT01_GPS_ON | BT01_GPS_FIX);	// a full sync's 04 5A carries it too
		CHECK(st[4] == 0x18 && st[16] == (uint8_t)(0x04 + 0x5A + 0x18));
		CHECK(bt01_reply(ask5, 6u, st) == 99u);
		uint8_t was[99];
		memcpy(was, st, sizeof was);
		bt01_status_gps(st, 99u, BT01_GPS_ON);	// any other frame stays as it is
		CHECK(bt01_status_at(st, 99u) == 0u && memcmp(st, was, sizeof was) == 0);
	}

	// A setting changed in the mic's menu (08 setting value, 23 bytes): 03 08 00 00 0B
	uint8_t set[23] = {0x08, 0x3C, 0x01};
	static const uint8_t ack08[] = {0x03, 0x08, 0x00, 0x00, 0x0B};
	CHECK(bt01_reply(set, sizeof(set), out) == 5u && memcmp(out, ack08, 5u) == 0);
	CHECK(bt01_reply(set, 3u, out) == 0);

	// The mic's own lines still go to PTT, not to the check
	b.req_new = false;
	tunnel(&b, "+PTT=P");
	CHECK(!b.req_new && b.mic_ptt);
	tunnel(&b, "+PTT=R");
	CHECK(!b.mic_ptt);
}

int main(void)
{
	test_bt01();
	test_presence();
	test_ptt_sources();
	test_keys();
	test_payloads();
	test_aprs_frames();
	test_release();
	test_links();
	test_peer_addr();
	test_ch_power();
	test_errors();
	test_session_direct();
	test_session_restored();
	test_session_wake();
	test_session_unsent();
	test_session_hello();
	test_session_restart();
	test_session_absent();
	test_session_off_at_start();
	test_session_err();
	test_raw();
	test_raw_stream();
	if (failures) {
		printf("# btAtTest FAILED (%d)\n", failures);
		return 1;
	}
	printf("# btAtTest PASSED\n");
	return 0;
}
