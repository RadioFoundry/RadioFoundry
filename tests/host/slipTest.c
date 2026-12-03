// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// SLIP framing (core/usbaudio/slip.c, RFC 1055): the frame slip_send writes in pieces, and the decoder
#include <stdio.h>
#include <string.h>
#include "usbaudio/slip.h"

static int failures;
static int checks;
#define CHECK(c) do { checks++; if (!(c)) { failures++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

static uint8_t wire[1024];
static size_t wire_len;
static size_t room = SIZE_MAX;	// what the port takes before it is full
static int puts_n;
static size_t biggest;

static size_t put(const uint8_t *buf, size_t len)
{
	size_t n = len < room ? len : room;
	room -= n;
	memcpy(&wire[wire_len], buf, n);
	wire_len += n;
	puts_n++;
	if (len > biggest) {
		biggest = len;
	}
	return n;
}

static void clear(void)
{
	wire_len = 0;
	room = SIZE_MAX;
	puts_n = 0;
	biggest = 0;
}

static void test_encode(void)
{
	static const uint8_t in[] = { 0x01, SLIP_END, 0x02, SLIP_ESC, 0x03 };
	static const uint8_t want[] = { SLIP_END, 0x01, SLIP_ESC, SLIP_ESC_END, 0x02, SLIP_ESC, SLIP_ESC_ESC, 0x03,
					SLIP_END };
	clear();
	CHECK(slip_send(in, sizeof in, put) == sizeof want);
	CHECK(wire_len == sizeof want && memcmp(wire, want, sizeof want) == 0);
	CHECK(slip_len(in, sizeof in) == sizeof want);
	// An empty datagram is END END
	clear();
	CHECK(slip_send(in, 0, put) == 2 && wire[0] == SLIP_END && wire[1] == SLIP_END && slip_len(in, 0) == 2);
	// A long one goes in pieces no larger than SLIP_PIECE, every byte escaped
	uint8_t all_end[300];
	memset(all_end, SLIP_END, sizeof all_end);
	clear();
	CHECK(slip_send(all_end, sizeof all_end, put) == 2 + 2 * sizeof all_end);
	CHECK(biggest <= SLIP_PIECE && puts_n >= (int)((2 + 2 * sizeof all_end) / SLIP_PIECE));
	CHECK(slip_len(all_end, sizeof all_end) == 2 + 2 * sizeof all_end);
	// A port that fills part way: the count says how far it got, and nothing more is offered
	clear();
	room = 40;
	CHECK(slip_send(all_end, sizeof all_end, put) == 40 && wire_len == 40);
}

static void test_decode(void)
{
	uint8_t buf[256];
	slip_dec_t d;
	slip_dec_init(&d, buf, sizeof buf);

	// Every byte value survives a round trip
	uint8_t in[256];
	for (int i = 0; i < 256; i++) {
		in[i] = (uint8_t)i;
	}
	clear();
	slip_send(in, sizeof in, put);
	size_t got = 0;
	for (size_t i = 0; i < wire_len; i++) {
		size_t n = slip_dec_byte(&d, wire[i]);
		if (n != 0) {
			got = n;
			CHECK(i == wire_len - 1);
		}
	}
	CHECK(got == sizeof in && memcmp(buf, in, sizeof in) == 0 && d.frames == 1 && !d.open);

	// Bytes before an opening END are ignored; END END is no frame
	static const uint8_t noise[] = { 0x55, 0x66, SLIP_END, SLIP_END, 0x41, SLIP_END };
	size_t last = 0;
	for (size_t i = 0; i < sizeof noise; i++) {
		size_t n = slip_dec_byte(&d, noise[i]);
		if (n != 0) {
			last = n;
		}
	}
	CHECK(last == 1 && buf[0] == 0x41 && d.frames == 2 && d.dropped == 0);

	// A bad escape drops the frame at its END
	static const uint8_t bad[] = { SLIP_END, 0x41, SLIP_ESC, 0x42, 0x43, SLIP_END };
	for (size_t i = 0; i < sizeof bad; i++) {
		CHECK(slip_dec_byte(&d, bad[i]) == 0);
	}
	CHECK(d.dropped == 1 && d.frames == 2 && !d.open);
	// So does an ESC right before the END
	static const uint8_t esc_end[] = { SLIP_END, 0x41, SLIP_ESC, SLIP_END };
	for (size_t i = 0; i < sizeof esc_end; i++) {
		CHECK(slip_dec_byte(&d, esc_end[i]) == 0);
	}
	CHECK(d.dropped == 2);

	// Longer than the buffer: dropped whole, and the next frame is fine
	uint8_t small[4];
	slip_dec_init(&d, small, sizeof small);
	static const uint8_t longer[] = { SLIP_END, 1, 2, 3, 4, 5, SLIP_END, SLIP_END, 7, 8, SLIP_END };
	last = 0;
	for (size_t i = 0; i < sizeof longer; i++) {
		size_t n = slip_dec_byte(&d, longer[i]);
		if (n != 0) {
			last = n;
		}
	}
	CHECK(d.dropped == 1 && d.frames == 1 && last == 2 && small[0] == 7 && small[1] == 8);
	// A reset (a time-out) drops a frame in progress
	CHECK(slip_dec_byte(&d, SLIP_END) == 0 && slip_dec_byte(&d, 9) == 0 && d.open);
	slip_dec_reset(&d);
	CHECK(!d.open && d.len == 0 && slip_dec_byte(&d, 9) == 0 && d.len == 0);
}

int main(void)
{
	test_encode();
	test_decode();
	printf("# slipTest: %d checks, %s\n", checks, failures ? "FAILED" : "PASSED");
	return failures != 0;
}
