// SPDX-License-Identifier: MIT
// Host test for the RT-4D host link codec: KISS escaping round-trip, AX.25 FCS and HDLC bit-stuffing.
//   cc -DRT4D_HOST_TEST -I boards/rt4d tests/host/kissTest.c boards/rt4d/host_link.c -o /tmp/kissTest && /tmp/kissTest
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "host_link.h"

static uint8_t sent[2048];
static size_t sent_len;

static void capture(const uint8_t *data, size_t len, void *ctx)
{
	(void)ctx;
	assert(sent_len + len <= sizeof(sent));
	memcpy(sent + sent_len, data, len);
	sent_len += len;
}

static uint8_t got[RT4D_KISS_MAX_FRAME];
static size_t got_len;

static void sink(const uint8_t *frame, size_t len, void *ctx)
{
	(void)ctx;
	assert(len <= sizeof(got));
	memcpy(got, frame, len);
	got_len = len;
}

int main(void)
{
	// CRC-16/X.25 check value for "123456789".
	assert(rt4d_ax25_fcs((const uint8_t *)"123456789", 9) == 0x906Eu);

	// A frame containing both escaped bytes survives a KISS round-trip.
	const uint8_t ax25[] = { 0x82, 0xA0, 0xC0, 0xDB, 0x00, 0xFF, 0xC0, 0xDB };
	sent_len = 0;
	got_len = 0;
	rt4d_host_init(capture, sink, NULL);
	rt4d_host_send_frame(ax25, sizeof(ax25));

	uint8_t copy[sizeof(sent)];
	memcpy(copy, sent, sent_len);
	rt4d_host_feed(copy, sent_len);
	rt4d_host_poll();

	assert(got_len == sizeof(ax25));
	assert(memcmp(got, ax25, sizeof(ax25)) == 0);

	// Framing tolerates repeated FENDs and a parameter command between data frames.
	const uint8_t script[] = {
		0xC0, 0xC0, 0x00, 0x11, 0x22, 0xC0,
		0xC0, 0x01, 0x20, 0xC0,		// TXDELAY 320 ms
		0xC0, 0x00, 0x33, 0xC0
	};
	got_len = 0;
	rt4d_host_feed(script, sizeof(script));
	rt4d_host_poll();
	assert(got_len == 1u && got[0] == 0x33u);

	// HDLC: five ones get a stuffed zero. 0xFF -> 111110 111 -> 0xFB 0x80.
	uint8_t stuffed[8];
	size_t n = rt4d_hdlc_stuff((const uint8_t[]){ 0xFF }, 1, stuffed, sizeof(stuffed));
	assert(n == 2u);
	assert(stuffed[0] == 0xFBu && stuffed[1] == 0x80u);

	puts("kissTest: ok");
	return 0;
}
