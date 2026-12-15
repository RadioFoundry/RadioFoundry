// SPDX-License-Identifier: MIT
// Host test for the RT-4D host link codec: KISS escaping round-trip, AX.25 FCS and HDLC bit-stuffing.
//   cc -DRT4D_HOST_TEST -I boards/rt4d tests/host/kissTest.c boards/rt4d/host_link.c -o /tmp/kissTest && /tmp/kissTest
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "host_link.h"
#include "rt4d_data.h"
#include "rt4d_tlv.h"

#define CMD_RT4D_TLV_FOR_TEST 0x0Du
#define CHECK_COUNT(cond, msg) do { \
	if (!(cond)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, msg); return 1; } \
} while (0)

static uint8_t sent[2048];
static size_t sent_len;
static uint8_t wire[2048];

static void capture(const uint8_t *data, size_t len, void *ctx)
{
	(void)ctx;
	assert(sent_len + len <= sizeof(sent));
	memcpy(sent + sent_len, data, len);
	sent_len += len;
}


static rt4d_tlv_rx_t *g_rx;
static uint8_t g_type, g_seq, g_ack_seq, g_ack_status;
static int g_complete, g_acks;

static void tlv_sink(const uint8_t *frame, size_t len, void *ctx)
{
	(void)ctx;
	rt4d_tlv_frag_t f;
	if (!rt4d_tlv_parse(frame, len, &f)) {
		return;
	}
	if (f.type == RT4D_TLV_ACK) {
		if (rt4d_data_ack_parse(frame, len, &g_ack_seq, &g_ack_status)) {
			g_acks++;
		}
		return;
	}
	int r = rt4d_data_receive(g_rx, frame, len);
	if (r == 1) {
		g_complete++;
		g_type = g_rx->type;
		g_seq = g_rx->seq;
	}
}

static void feed_polled(const uint8_t *data, size_t len)
{
	while (len > 0u) {
		size_t n = len > 256u ? 256u : len;
		rt4d_host_feed(data, n);
		rt4d_host_poll();
		data += n;
		len -= n;
	}
}

static bool tlv_kiss_send(const uint8_t *frame, size_t len, void *ctx)
{
	(void)ctx;
	return rt4d_host_send_tlv(frame, len);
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

	// K1 vendor TLV command: a 1300-byte payload sent as three TLV fragments through rt4d_data_send,
	// each wrapped in a KISS 0x0D frame, reassembled on the host side; then an ACK back.
	static uint8_t payload[1300];
	for (size_t i = 0; i < sizeof(payload); i++) {
		payload[i] = (uint8_t)(i * 13u + 5u);
	}
	static uint8_t reassembled[1300];
	static rt4d_tlv_rx_t rx;
	rt4d_tlv_rx_init(&rx, reassembled, sizeof(reassembled));
	g_rx = &rx;
	g_complete = 0;
	g_acks = 0;
	sent_len = 0;
	rt4d_host_init(capture, NULL, NULL);
	rt4d_host_set_tlv_handler(tlv_sink, NULL);
	uint8_t scratch[RT4D_HOST_TLV_MAX];
	CHECK_COUNT(rt4d_data_send(RT4D_TLV_TAK_PACKET, 0x55u, payload, sizeof(payload),
				    RT4D_DATA_DMR_MTU, tlv_kiss_send, NULL, scratch, sizeof(scratch)) == 3u,
		    "TLV send fragment count");
	size_t wire_n = sent_len;
	CHECK_COUNT(wire_n > 1300 && wire_n < sizeof(wire), "KISS TLV wire length");
	memcpy(wire, sent, wire_n);
	CHECK_COUNT(g_complete == 0, "no reassembly before host feed");
	feed_polled(wire, wire_n);
	CHECK_COUNT(g_complete == 1 && g_type == RT4D_TLV_TAK_PACKET && g_seq == 0x55u,
		    "TLV reassembled callback");
	CHECK_COUNT(memcmp(reassembled, payload, sizeof(payload)) == 0, "TLV payload roundtrip");
	// Parse the raw KISS frames on the wire ourselves, including a FEND inside a TLV payload.
	uint8_t ack[RT4D_DATA_ACK_LEN];
	CHECK_COUNT(rt4d_data_ack_build(ack, 0x55u, 0x02u) == sizeof(ack), "ACK build");
	// Force escaped bytes in the TLV ACK payload by wrapping a control TLV whose payload contains FEND/FESC.
	uint8_t esc_tlv[RT4D_DATA_ACK_LEN + 3];
	uint8_t esc_payload[3] = { 0xC0u, 0xDBu, 0x7Eu };
	size_t esc_n = rt4d_tlv_build_fragment(esc_tlv, sizeof(esc_tlv), RT4D_TLV_CONTROL, 7u,
					       esc_payload, sizeof(esc_payload), sizeof(esc_payload), 0, 1);
	CHECK_COUNT(esc_n == RT4D_TLV_OVERHEAD + sizeof(esc_payload), "escaped TLV build");
	sent_len = 0;
	CHECK_COUNT(rt4d_host_send_tlv(esc_tlv, esc_n), "send escaped TLV");
	wire_n = sent_len;
	memcpy(wire, sent, wire_n);
	// Wire form must not contain raw FEND/FESC in the payload.
	CHECK_COUNT(wire_n > 2 && wire[0] == 0xC0 && wire[1] == CMD_RT4D_TLV_FOR_TEST, "KISS TLV command");
	for (size_t i = 2; i + 1 < wire_n; i++) {
		CHECK_COUNT(wire[i] != 0xC0u, "raw FEND escaped");
	}
	// Feed it into a fresh host parser and confirm the TLV escapes round-trip.
	static rt4d_tlv_rx_t erx;
	static uint8_t eout[16];
	rt4d_tlv_rx_init(&erx, eout, sizeof(eout));
	g_rx = &erx;
	g_complete = 0;
	feed_polled(wire, wire_n);
	CHECK_COUNT(g_complete == 1 && memcmp(eout, esc_payload, 3) == 0, "escaped TLV roundtrip");
	// ACK builder/parse through the K1 command.
	sent_len = 0;
	CHECK_COUNT(rt4d_host_send_tlv(ack, sizeof(ack)), "send ACK TLV");
	wire_n = sent_len;
	memcpy(wire, sent, wire_n);
	rt4d_host_init(capture, NULL, NULL);
	rt4d_host_set_tlv_handler(tlv_sink, NULL);
	g_rx = &rx;
	feed_polled(wire, wire_n);
	CHECK_COUNT(g_acks == 1 && g_ack_seq == 0x55u && g_ack_status == 0x02u, "ACK roundtrip");
	CHECK_COUNT(!rt4d_host_send_tlv(NULL, 1) && !rt4d_host_send_tlv(ack, 0) &&
		    !rt4d_host_send_tlv(ack, RT4D_HOST_TLV_MAX + 1u), "TLV length validation");
	puts("kissTest: ok");
	return 0;
}
