// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The Bluetooth module tunnel (core/hostlink/bt_tunnel.c, docs/spec/debuglink.md 3.32): bytes both ways, the escapes
// however the host's chunks split them, rates out of range, the end by the host and by its silence; and the debug
// link's operation that starts it (core/debuglink/debuglink_bt.c) with its refusals. The module's UART, the host link's
// state and the clock are faked
#include <stdio.h>
#include <string.h>
// board's hook changes per test: defined writable, the code under test sees it const
#define board board_as_declared
#include "board.h"
#undef board
#include "debuglink/debuglink.h"
#include "debuglink/debuglink_proto.h"
#include "hostlink/bt_tunnel.h"
#include "hostlink/hostlink.h"

static int failures, checks;

#define CHECK(cond)                                                                                                \
	do {                                                                                                       \
		checks++;                                                                                          \
		if (!(cond)) {                                                                                     \
			failures++;                                                                                \
			printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                                     \
		}                                                                                                  \
	} while (0)

// --- fakes ---

static uint8_t sent[600];	// what the module's UART was given
static size_t sent_n;
static uint32_t baud, now;
static int opens, closes, supplies, supply;
static bool can_open;
static const char *from_module;

static bool uart_open(void)
{
	opens += can_open;
	return can_open;
}

static void uart_close(void)
{
	closes++;
}

static void uart_baud(uint32_t b)
{
	baud = b;
}

static void uart_supply(bool on)
{
	supplies++;
	supply = on;
}

static size_t uart_read(uint8_t *buf, size_t max)
{
	size_t n = 0;

	while (n < max && *from_module != '\0') {
		buf[n++] = (uint8_t)*from_module++;
	}
	return n;
}

static size_t uart_write(const uint8_t *buf, size_t len)
{
	if (len > sizeof(sent) - sent_n) {
		len = sizeof(sent) - sent_n;
	}
	memcpy(&sent[sent_n], buf, len);
	sent_n += len;
	return len;
}

static const hal_bt_uart_t uart = { uart_open, uart_close, uart_baud, uart_supply, uart_read, uart_write };

board_t board;
static hostlink_mode_t mode;
static bool remote, network;

uint32_t hal_millis(void)
{
	return now;
}

hostlink_mode_t hostlink_mode(void)
{
	return mode;
}

bool hostlink_remote(void)
{
	return remote;
}

bool hostlink_network_mode(void)
{
	return network;
}

static void reset(void)
{
	if (bt_tunnel_active()) {
		(void)bt_tunnel_in((const uint8_t *)"\x10" "Q", 2, now);
	}
	sent_n = 0;
	baud = 0;
	opens = closes = supplies = supply = 0;
	can_open = true;
	from_module = "";
	mode = HOSTLINK_IDLE;
	remote = network = false;
	board.bt_uart = &uart;
}

static void start(void)
{
	reset();
	CHECK(bt_tunnel_start(&uart, now) && bt_tunnel_active() && opens == 1);
}

static bool got(const void *want, size_t n)
{
	return sent_n == n && memcmp(sent, want, n) == 0;
}

// --- tests ---

static void test_bytes(void)
{
	uint8_t buf[8], all[256], esc[257];
	size_t n = 0;

	start();
	CHECK(bt_tunnel_in((const uint8_t *)"AT+VER?\r\n", 9, now) == 9 && got("AT+VER?\r\n", 9));
	from_module = "\r\n+VER:1\r\n";
	CHECK(bt_tunnel_out(buf, sizeof(buf), now) == 8 && memcmp(buf, "\r\n+VER:1", 8) == 0);
	CHECK(bt_tunnel_out(buf, sizeof(buf), now) == 2 && bt_tunnel_out(buf, sizeof(buf), now) == 0);
	// Every byte value, the escape doubled
	for (int i = 0; i < 256; i++) {
		all[i] = (uint8_t)i;
		esc[n++] = (uint8_t)i;
		if (i == (int)BT_TUNNEL_ESC) {
			esc[n++] = (uint8_t)i;
		}
	}
	sent_n = 0;
	CHECK(bt_tunnel_in(esc, n, now) == n && got(all, sizeof(all)));
	CHECK(baud == 0 && supplies == 0 && bt_tunnel_active());
}

static void test_escapes(void)
{
	static const uint8_t in[] = { 'a', 0x10, 'B', 0x00, 0x10, 0x0E, 0x00,	// 921600: out of range
		'b', 0x10, 'B', 0x80, 0x25, 0, 0, 0x10, 0x10, 0x10, 'P', 0, 'c', 0x10, 'x', 'd' };

	// Whole, then split after each byte in turn, then a byte at a time
	for (size_t cut = 0; cut <= sizeof(in); cut++) {
		start();
		CHECK(bt_tunnel_in(in, cut, now) == cut);
		CHECK(bt_tunnel_in(&in[cut], sizeof(in) - cut, now) == sizeof(in) - cut);
		CHECK(got("ab\x10" "cd", 5) && baud == 9600u && supplies == 1 && supply == 0 && bt_tunnel_active());
	}
	start();
	for (size_t i = 0; i < sizeof(in); i++) {
		CHECK(bt_tunnel_in(&in[i], 1, now) == 1);
	}
	CHECK(got("ab\x10" "cd", 5) && baud == 9600u && supplies == 1);
	CHECK(bt_tunnel_in((const uint8_t *)"\x10P\x01", 3, now) == 3 && supply == 1);
	// A rate and a supply value that look like escapes: 0x1010 + 0x10000 = 69648 baud
	CHECK(bt_tunnel_in((const uint8_t *)"\x10" "B\x10\x10\x01\0" "\x10P\x10" "e", 10, now) == 10);
	CHECK(baud == 0x11010u && supply == 1 && sent[sent_n - 1] == 'e');
}

static void test_end(void)
{
	uint8_t buf[8];

	start();
	CHECK(bt_tunnel_in((const uint8_t *)"a\x10Q\xA5Z", 5, now) == 3);	// the rest is the protocols'
	CHECK(got("a", 1) && !bt_tunnel_active() && closes == 1);
	CHECK(bt_tunnel_in((const uint8_t *)"b", 1, now) == 0 && got("a", 1));
	from_module = "x";
	CHECK(bt_tunnel_out(buf, sizeof(buf), now) == 0);
	// A new one starts clean, also after an escape cut short
	CHECK(bt_tunnel_start(&uart, now) && !bt_tunnel_start(&uart, now) && opens == 2);
	CHECK(bt_tunnel_in((const uint8_t *)"\x10" "B\x01", 3, now) == 3);
	now += BT_TUNNEL_IDLE_MS;
	CHECK(bt_tunnel_out(buf, sizeof(buf), now) == 0 && !bt_tunnel_active() && closes == 2);
	CHECK(bt_tunnel_start(&uart, now) && bt_tunnel_in((const uint8_t *)"\x10\x10", 2, now) == 2 && got("a\x10", 2));
	can_open = false;
	reset();
	can_open = false;
	CHECK(!bt_tunnel_start(&uart, now) && !bt_tunnel_active() && !bt_tunnel_start(NULL, now));
}

// The host's bytes hold the tunnel, the module's don't; the clock may wrap
static void test_idle(void)
{
	uint8_t buf[8];

	now = UINT32_MAX - 5000u;
	start();
	for (int i = 0; i < 4; i++) {
		now += BT_TUNNEL_IDLE_MS - 1u;
		(void)bt_tunnel_out(buf, sizeof(buf), now);
		CHECK(bt_tunnel_active() && bt_tunnel_in((const uint8_t *)"k", 1, now) == 1);
	}
	now += BT_TUNNEL_IDLE_MS - 1u;
	from_module = "abc";
	CHECK(bt_tunnel_out(buf, sizeof(buf), now) == 3 && bt_tunnel_active());
	now++;
	from_module = "abc";
	CHECK(bt_tunnel_out(buf, sizeof(buf), now) == 0 && !bt_tunnel_active() && closes == 1);
}

static uint8_t cmd(const uint8_t *req, uint16_t len)
{
	uint8_t out[64] = { 0xEE };

	CHECK(debuglink_cmd_bt(req, len, out, sizeof(out)) == 1);
	return out[0];
}

static void test_command(void)
{
	static const uint8_t op[] = { DL_BT_OP_TUNNEL, 0 }, lines[] = { DL_BT_OP_LINES, 0, 0, 0, 0 };

	reset();
	CHECK(cmd(op, 1) == DL_ST_OK && bt_tunnel_active() && opens == 1);
	CHECK(cmd(op, 1) == DL_ST_BUSY && opens == 1);
	reset();
	CHECK(cmd(op, 2) == DL_ST_BAD_ARG);
	CHECK(cmd(lines, sizeof(lines)) == DL_ST_UNAVAILABLE && cmd(lines, 0) == DL_ST_UNAVAILABLE);	// no BT_HOSTLINK
	remote = true;
	CHECK(cmd(op, 1) == DL_ST_REFUSED);
	remote = false;
	network = true;
	CHECK(cmd(op, 1) == DL_ST_REFUSED);
	network = false;
	mode = HOSTLINK_CPS;
	CHECK(cmd(op, 1) == DL_ST_BUSY);
	mode = HOSTLINK_IDLE;
	can_open = false;
	CHECK(cmd(op, 1) == DL_ST_BUSY);
	board.bt_uart = NULL;
	CHECK(cmd(op, 1) == DL_ST_UNAVAILABLE && opens == 0 && !bt_tunnel_active());
}

int main(void)
{
	test_bytes();
	test_escapes();
	test_end();
	test_idle();
	test_command();
	printf("btTunnelTest: %d checks, %d failures\n", checks, failures);
	return failures != 0;
}
