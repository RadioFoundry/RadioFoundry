// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// GPS receive ring and module detection for board GPS drivers (drivers/gps/gps_rx): sentences through the ring,
// found / present / absent after the listen time, ring overflow and UART errors in the counts, millisecond wrap
#include <stdio.h>
#include <string.h>
#include "gps/gps_rx/gps_rx.h"

static int failures;

#define CHECK(cond) do { if (!(cond)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); failures++; } } while (0)

static int sentences;
static char last[100];
static uint32_t last_ms;

static void on_sentence(const char *s, uint8_t len, uint32_t now_ms)
{
	sentences++;
	CHECK(strlen(s) == len);
	snprintf(last, sizeof last, "%s", s);
	last_ms = now_ms;
}

static void put(gps_rx_t *g, const char *s)
{
	for (; *s; s++) {
		gps_rx_byte(g, (uint8_t)*s);
	}
}

static const char gga[] = "$GPGGA,123519,4807.038,N,01131.000,E,1,08,0.9,545.4,M,46.9,M,,*47";

static void put_line(gps_rx_t *g, const char *body)
{
	char line[NMEA_LINE_LEN + 4];
	uint8_t x = 0;
	for (const char *c = body; *c; c++) {
		x ^= (uint8_t)*c;
	}
	snprintf(line, sizeof line, "$%s*%02X\r\n", body, x);
	put(g, line);
}

// A module's start, by the lengths a radio's counts gave: a greeting of 503 bytes in one run (its text is made up), two
// more lines, then each second the ten sentences of a GPS and BeiDou module without a fix, 268 bytes
static void module_start(gps_rx_t *g, bool starved, uint32_t *now)
{
	static const char *const pair[] = { "GNRMC,,V,,,,,,,,,,N", "GPTXT,01,01,01,ANTENNA OPEN" };
	static const char *const second[] = {
		"GNGGA,,,,,,0,00,25.5,,,,,,", "GNGLL,,,,,,V,N", "GPGSA,A,1,,,,,,,,,,,,,25.5,25.5,25.5",
		"BDGSA,A,1,,,,,,,,,,,,,25.5,25.5,25.5", "GPGSV,1,1,00", "BDGSV,1,1,00", "GNRMC,,V,,,,,,,,,,N",
		"GNVTG,,,,,,,,,N", "GNZDA,,,,,,", "GPTXT,01,01,01,ANTENNA OPEN",
	};
	for (int i = 0; i < 10; i++) {
		char body[64];
		snprintf(body, sizeof body, "GPTXT,01,01,02,%.*s", i == 0 ? 32 : 29, "ABCDEFGHIJKLMNOPQRSTUVWXYZABCDEFGHIJ");
		put_line(g, body);
		if (!starved) {
			(void)gps_rx_poll(g, *now += 50, NULL);
		}
	}
	CHECK(g->bytes == 503);
	(void)gps_rx_poll(g, *now += 50, NULL);
	for (int i = 0; i < 2; i++) {
		put_line(g, pair[i]);
		(void)gps_rx_poll(g, *now += 50, NULL);
	}
	for (int s = 0; s < 100; s++) {
		uint32_t b0 = g->bytes;
		for (unsigned i = 0; i < sizeof second / sizeof second[0]; i++) {
			put_line(g, second[i]);
			(void)gps_rx_poll(g, *now += 100, NULL);
		}
		CHECK(g->bytes - b0 == 268);
	}
}

// Kept off the CPU for the whole greeting, the task finds its first 255 bytes: the other 248 count as bad, and so does
// the line the full ring cut. 1007 good, 249 bad and 27361 bytes is what a radio showed after 100 s. Polled in time,
// the same bytes give no bad ones
static void test_greeting(void)
{
	static gps_rx_t g;
	uint32_t good, bad, n, lines, uart, dropped, now = 0;
	gps_rx_init(&g, now, 8000);
	module_start(&g, true, &now);
	gps_rx_counts(&g, &good, &bad, &n);
	gps_rx_errors(&g, &lines, &uart, &dropped);
	CHECK(good == 1007 && bad == 249 && n == 27361);
	CHECK(lines == 1 && uart == 0 && dropped == 248);

	now = 0;
	gps_rx_init(&g, now, 8000);
	module_start(&g, false, &now);
	gps_rx_counts(&g, &good, &bad, &n);
	CHECK(good == 1012 && bad == 0 && n == 27361);
}

// The start-up lasts the listen time, a module heard or not, and the millisecond counter may wrap in it
static void test_starting(void)
{
	static gps_rx_t g;
	gps_rx_init(&g, 0xFFFFF000u, 8000);
	CHECK(gps_rx_starting(&g, 0xFFFFF000u));
	put(&g, gga);
	put(&g, "\r\n");
	CHECK(gps_rx_poll(&g, 0xFFFFF014u, NULL) == GPS_RX_FOUND);
	CHECK(gps_rx_starting(&g, 0xFFFFF000u + 7999u));
	CHECK(!gps_rx_starting(&g, 0xFFFFF000u + 8000u));
}

int main(void)
{
	test_greeting();
	test_starting();
	static gps_rx_t g;
	uint32_t good, bad, n;

	// Listening, then absent once the listen time has passed with nothing valid
	gps_rx_init(&g, 1000, 5000);
	CHECK(gps_rx_poll(&g, 1000, on_sentence) == GPS_RX_LISTENING);
	put(&g, "noise $GPRMC,1*00\r\n");	// bad checksum: not a module
	CHECK(gps_rx_poll(&g, 5999, on_sentence) == GPS_RX_LISTENING);
	CHECK(gps_rx_poll(&g, 6000, on_sentence) == GPS_RX_ABSENT);
	CHECK(sentences == 0);
	gps_rx_counts(&g, &good, &bad, &n);
	CHECK(good == 0 && bad == 1 && n == 19);

	// The first valid sentence: found once, then present; every sentence to the callback with the poll's time
	gps_rx_init(&g, 0, 5000);
	put(&g, "\r\n");
	put(&g, gga);
	put(&g, "\r\n");
	CHECK(gps_rx_poll(&g, 20, on_sentence) == GPS_RX_FOUND);
	CHECK(sentences == 1 && strcmp(last, gga) == 0 && last_ms == 20);
	CHECK(gps_rx_poll(&g, 40, on_sentence) == GPS_RX_PRESENT);
	CHECK(gps_rx_poll(&g, 60000, on_sentence) == GPS_RX_PRESENT);	// never absent once heard
	put(&g, gga);
	put(&g, "\n");
	CHECK(gps_rx_poll(&g, 60020, NULL) == GPS_RX_PRESENT);	// no callback is fine
	gps_rx_counts(&g, &good, &bad, &n);
	CHECK(good == 2 && bad == 0);

	// A full ring drops bytes and counts them; UART errors count as bad
	gps_rx_init(&g, 0, 5000);
	for (uint32_t i = 0; i < GPS_RX_RING + 10u; i++) {
		gps_rx_byte(&g, 'x');
	}
	gps_rx_error(&g);
	gps_rx_counts(&g, &good, &bad, &n);
	CHECK(n == GPS_RX_RING + 10u && bad == 11u + 1u);	// the ring keeps RING - 1
	CHECK(gps_rx_poll(&g, 10, on_sentence) == GPS_RX_LISTENING);
	CHECK(g.tail == g.head);
	// Recovers: the ring wraps and the next sentence still comes through whole
	sentences = 0;
	put(&g, "\n");
	put(&g, gga);
	put(&g, "\n");
	CHECK(gps_rx_poll(&g, 20, on_sentence) == GPS_RX_FOUND && sentences == 1);

	// The millisecond counter wrapping during the listen time
	gps_rx_init(&g, 0xFFFFF000u, 5000);
	CHECK(gps_rx_poll(&g, 0x00000100u, NULL) == GPS_RX_LISTENING);
	CHECK(gps_rx_poll(&g, 0x00000388u, NULL) == GPS_RX_ABSENT);

	printf("gpsRxTest: %s (%d failures)\n", failures ? "FAILED" : "passed", failures);
	return failures ? 1 : 0;
}
