// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The option board link (drivers/optboard/optb_link.c): the hello and its time-out, frames resent until acknowledged,
// the state frame on a change, received packets with their FCS checked, acknowledgments, a receiver that resyncs, the
// Bluetooth module's text both ways
#include <stdio.h>
#include <string.h>
#include "optboard/optb_link.h"

static int failures, checks;
#define CHECK(cond) do { checks++; if (!(cond)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); failures++; } } while (0)

static uint8_t sent[64][24];
static uint16_t sent_len[64];
static unsigned nsent;
// Every byte sent, in order
static uint8_t wire[1024];
static unsigned nwire;

static void send(const uint8_t *p, uint16_t n)
{
	for (uint16_t i = 0; i < n && nwire < sizeof wire; i++) {
		wire[nwire++] = p[i];
	}
	if (nsent < 64u && n <= 24u) {
		memcpy(sent[nsent], p, n);
		sent_len[nsent] = n;
	}
	nsent++;
}

static void feed(optb_link_t *l, const uint8_t *p, unsigned n, uint32_t now)
{
	for (unsigned i = 0; i < n; i++) {
		optb_rx_byte(l, p[i], now);
	}
}

static void board_frame(optb_link_t *l, uint8_t type, const uint8_t *d, uint8_t n, uint32_t now)
{
	const uint8_t h[4] = { 0xA5, 0x5A, type, n };
	const uint8_t e = 0x06;
	feed(l, h, 4, now);
	feed(l, d, n, now);
	feed(l, &e, 1, now);
}

static void ack(optb_link_t *l, uint8_t type, uint32_t now)
{
	const uint8_t d[5] = { type, '1', '1', '0', 0 };
	board_frame(l, 0x01, d, 5, now);
}

// The last frame sent's type
static uint8_t last_type(void)
{
	return nsent == 0u ? 0u : sent[(nsent - 1u) % 64u][2];
}

static uint16_t crc_x25(const uint8_t *p, unsigned n)
{
	uint16_t c = 0xFFFF;
	for (unsigned i = 0; i < n; i++) {
		for (unsigned b = 0; b < 8; b++) {
			unsigned bit = ((p[i] >> b) ^ c) & 1u;
			c >>= 1;
			if (bit) {
				c ^= 0x8408;
			}
		}
	}
	return (uint16_t)(c ^ 0xFFFF);
}

// A UI frame Q1ABC-9>APRS:!x in on-air form, wrapped as the board sends it
static unsigned make_packet(uint8_t *d, const uint8_t **ax, unsigned *axn, bool good_fcs)
{
	static uint8_t f[40];
	unsigned n = 0;
	const char *dst = "APRS  ", *src = "Q1ABC ";
	for (unsigned i = 0; i < 6; i++) {
		f[n++] = (uint8_t)(dst[i] << 1);
	}
	f[n++] = 0x60;
	for (unsigned i = 0; i < 6; i++) {
		f[n++] = (uint8_t)(src[i] << 1);
	}
	f[n++] = 0x60 | (9 << 1) | 1;
	f[n++] = 0x03;
	f[n++] = 0xF0;
	f[n++] = '!';
	f[n++] = '~';	// a flag byte inside the information field
	f[n++] = 'x';
	uint16_t c = crc_x25(f, n);
	unsigned k = 0;
	d[k++] = 0x7E;
	memcpy(d + k, f, n);
	k += n;
	d[k++] = (uint8_t)(c ^ (good_fcs ? 0 : 1));
	d[k++] = (uint8_t)(c >> 8);
	d[k++] = 0x7E;
	*ax = f;
	*axn = n;
	return k;
}

static void test_crc(void)
{
	CHECK(crc_x25((const uint8_t *)"123456789", 9) == 0x906E);	// the CRC-16/X.25 check value
}

static void test_hello_absent(void)
{
	optb_link_t l;
	nsent = 0;
	optb_init(&l, send, "RAD1");
	CHECK(optb_presence(&l) == OPTB_UNKNOWN);
	optb_start(&l, 0);
	CHECK(nsent == 1 && sent_len[0] == 9 && memcmp(sent[0], "\xA5\x5A\x02\x04" "RAD1\x06", 9) == 0);
	optb_aprs_rx(&l, true, 0);
	CHECK(nsent == 1);	// nothing but the hello before the board answers
	for (uint32_t t = 10; t <= 3000; t += 10) {
		optb_poll(&l, t);
	}
	CHECK(nsent == 25 && optb_presence(&l) == OPTB_ABSENT && l.give_ups == 1);
	for (uint32_t t = 3000; t <= 6000; t += 10) {
		optb_poll(&l, t);
	}
	CHECK(nsent == 25);	// nothing after
	// A new start tries again
	optb_start(&l, 6000);
	CHECK(nsent == 26 && last_type() == 0x02 && optb_presence(&l) == OPTB_UNKNOWN);
}

static void test_setup_and_state(void)
{
	optb_link_t l;
	nsent = 0;
	optb_init(&l, send, "RAD1");
	optb_start(&l, 0);
	optb_poll(&l, 50);
	ack(&l, 0x02, 60);
	CHECK(optb_presence(&l) == OPTB_PRESENT && memcmp(l.version, "110", 3) == 0);
	// Then the state frame, all zero, until acknowledged
	CHECK(nsent == 2 && sent_len[1] == 17 && last_type() == 0x0D && sent[1][4] == 0);
	optb_poll(&l, 300);
	optb_poll(&l, 320);
	CHECK(nsent == 3 && last_type() == 0x0D && l.resends == 1);
	ack(&l, 0x0D, 330);
	CHECK(nsent == 4 && last_type() == 0x12 && sent_len[3] == 19 && sent[3][4] == 0x01);
	ack(&l, 0x12, 340);
	CHECK(nsent == 4);
	// APRS receive on: a new state frame with byte 0 set; the same again sends nothing
	optb_aprs_rx(&l, true, 400);
	CHECK(nsent == 5 && last_type() == 0x0D && sent[4][4] == 1);
	ack(&l, 0x0D, 410);
	optb_aprs_rx(&l, true, 420);
	CHECK(nsent == 5);
	// A change while a state frame is out: sent again after its acknowledgment, with the new state
	optb_tx(&l, true, 500);
	CHECK(nsent == 6 && sent[5][9] == 1);
	optb_aprs_rx(&l, false, 510);
	CHECK(nsent == 6);
	ack(&l, 0x0D, 520);
	CHECK(nsent == 7 && last_type() == 0x0D && sent[6][4] == 0 && sent[6][9] == 1);
	ack(&l, 0x0D, 530);
	// An acknowledgment of a frame not out changes nothing
	ack(&l, 0x12, 540);
	CHECK(nsent == 7);
	// A frame never acknowledged is dropped after its tries
	optb_tx(&l, false, 600);
	for (uint32_t t = 610; t < 8000; t += 10) {
		optb_poll(&l, t);
	}
	CHECK(l.give_ups == 1 && optb_presence(&l) == OPTB_PRESENT && nsent == 8 + 19);
}

static void test_packets(void)
{
	optb_link_t l;
	uint8_t d[64];
	const uint8_t *ax, *got;
	unsigned axn;
	nsent = 0;
	optb_init(&l, send, "RAD1");
	unsigned n = make_packet(d, &ax, &axn, true);
	board_frame(&l, 0x0B, d, (uint8_t)n, 0);
	CHECK(l.packets == 1 && nsent == 1 && sent_len[0] == 10 &&
	      memcmp(sent[0], "\xA5\x5A\x01\x05\x0B\x00\x00\x00\x00\x06", 10) == 0);
	CHECK(optb_packet(&l, &got) == axn && memcmp(got, ax, axn) == 0);
	CHECK(optb_packet(&l, &got) == 0);
	// A bad FCS: acknowledged, dropped
	n = make_packet(d, &ax, &axn, false);
	board_frame(&l, 0x0B, d, (uint8_t)n, 0);
	CHECK(l.fcs_errors == 1 && nsent == 2 && optb_packet(&l, &got) == 0);
	// Two before the first is taken: the second dropped
	n = make_packet(d, &ax, &axn, true);
	board_frame(&l, 0x0B, d, (uint8_t)n, 0);
	board_frame(&l, 0x0B, d, (uint8_t)n, 0);
	CHECK(l.packets == 2 && l.overruns == 1 && optb_packet(&l, &got) == axn);
	// Too short, no opening flag
	board_frame(&l, 0x0B, d + 1, 10, 0);
	CHECK(l.fcs_errors == 2);
	// The board's status frame: acknowledged
	const uint8_t st[8] = { 0 };
	board_frame(&l, 0x03, st, 8, 0);
	CHECK(last_type() == 0x01 && sent[(nsent - 1u) % 64u][4] == 0x03);
}

static void test_resync(void)
{
	optb_link_t l;
	nsent = 0;
	optb_init(&l, send, "RAD1");
	optb_start(&l, 0);
	// Noise, a frame with a wrong end byte, a repeated A5, then a good acknowledgment
	const uint8_t junk[] = { 0x00, 0x13, 0xA5, 0x5A, 0x01, 0x01, 0x02, 0x07, 0xA5, 0xA5, 0x5A, 0x01, 0x05, 0x02,
				 '1', '1', '0', 0, 0x06 };
	feed(&l, junk, sizeof junk, 10);
	CHECK(optb_presence(&l) == OPTB_PRESENT && l.frames == 1 && l.bad == 3);
}

static uint8_t text[600];
static unsigned ntext, text_calls;

static void on_text(const uint8_t *p, uint16_t n)
{
	for (uint16_t i = 0; i < n && ntext < sizeof text; i++) {
		text[ntext++] = p[i];
	}
	text_calls++;
}

static void test_text(void)
{
	optb_link_t l;
	nsent = 0;
	optb_init(&l, send, "RAD1");
	// Module text before the setup's acknowledgment: not sent
	CHECK(!optb_send_text(&l, (const uint8_t *)"AT+VER?\r\n", 9));
	optb_start(&l, 0);
	ack(&l, 0x02, 10);
	ack(&l, 0x0D, 20);
	CHECK(!optb_send_text(&l, (const uint8_t *)"AT+VER?\r\n", 9));
	ack(&l, 0x12, 30);
	CHECK(l.setup_done);
	nwire = 0;
	CHECK(optb_send_text(&l, (const uint8_t *)"AT+VER?\r\n", 9));
	CHECK(nwire == 14 && memcmp(wire, "\xA5\x5A\x10\x09" "AT+VER?\r\n\x06", 14) == 0 && l.text_out == 1);
	// Empty, too long: refused
	uint8_t big[256] = { 0 };
	CHECK(!optb_send_text(&l, big, 0) && !optb_send_text(&l, big, 256));
	nwire = 0;
	CHECK(optb_send_text(&l, big, 255) && nwire == 260 && wire[3] == 255 && wire[259] == 0x06);
	// The board's text frames: dropped without a callback, then handed over whole, binary bytes and all, never
	// acknowledged
	board_frame(&l, 0x11, (const uint8_t *)"+VER:1\r\n", 8, 40);
	CHECK(l.text_in == 1 && text_calls == 0);
	optb_set_text(&l, on_text);
	unsigned before = nsent;
	board_frame(&l, 0x11, (const uint8_t *)"+ADATA:00,3\r\n", 13, 50);
	const uint8_t bin[5] = { 0xA5, 0x5A, 0x06, '\r', '\n' };
	board_frame(&l, 0x11, bin, 5, 60);
	CHECK(l.text_in == 3 && text_calls == 2 && ntext == 18 && memcmp(text, "+ADATA:00,3\r\n", 13) == 0 &&
	      memcmp(text + 13, bin, 5) == 0 && nsent == before);
}

int main(void)
{
	test_crc();
	test_hello_absent();
	test_setup_and_state();
	test_packets();
	test_resync();
	test_text();
	printf("# optbTest: %d checks, %s\n", checks, failures ? "FAILED" : "ok");
	return failures != 0;
}
