// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The SCT3288 NXDN image driver (drivers/modem/sct/sct_nxdn.c) on a fake chip: the image switch, the bring-up, frame
// reports to decoded frames, the transmit sequence the chip's requests pace
#include <stdio.h>
#include <string.h>
#include "modem/sct/sct_nxdn.h"
#include "modem/sct/sct_pkt.h"
#include "air/air_session.h"

static int fails, checks;
#define CHECK(c) do { checks++; if (!(c)) { fails++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

// What the driver sent: each packet's TYPE and body
static struct {
	uint8_t type, body[64];
	uint16_t len;
} sent[256];
static int nsent, images, image_nxdn;
static bool answering = true, answer_due;	// the fake chip answers each packet, as the chip does

static bool f_send(const uint8_t *buf, uint16_t len, void *ctx)
{
	sct_fields_t it;

	if (nsent < 256 && sct_fields_begin(&it, buf, len, false)) {
		sent[nsent].type = it.type;
		sent[nsent].len = it.left < 64 ? it.left : 64;
		memcpy(sent[nsent].body, it.p, sent[nsent].len);
		nsent++;
	}
	answer_due = true;
	return true;
}

static void f_image(bool nxdn, void *ctx)
{
	images++;
	image_nxdn = nxdn;
}

static const uint8_t board_setup[] = { 2, 0x00, 0x2D, 0x04, 1, 0x23, 0x33 };
static const sct_nxdn_port_t port = { f_send, f_image, NULL, board_setup, sizeof board_setup };

static nxdn_modem_frame_t last;
static int nframes, nlost;
static void ev_frame(const nxdn_modem_frame_t *f, void *ctx) { last = *f; nframes++; }
static void ev_lost(void *ctx) { nlost++; }
static const nxdn_modem_events_t ev = { ev_frame, ev_lost };

// A chip report: TYPE 0x30, fields as given
static uint16_t report(uint8_t *out, const uint8_t *body, uint16_t n)
{
	out[0] = SCT_SYNC0; out[1] = SCT_SYNC1; out[2] = SCT_SYNC2;
	out[3] = (uint8_t)(n >> 8); out[4] = (uint8_t)n; out[5] = 0x30;
	memcpy(&out[6], body, n);
	return (uint16_t)(6 + n);
}

static int find(uint8_t id, int from)
{
	for (int i = from; i < nsent; i++)
		if (sent[i].len != 0 && sent[i].body[0] == id)
			return i;
	return -1;
}

static uint32_t now;
static void answer(void)
{
	uint8_t pkt[16], body[2] = { 0x2D, 0x00 };
	uint16_t n = report(pkt, body, 2);

	pkt[5] = 0x00;
	answer_due = false;
	sct_nxdn_packet(pkt, n, now);
}

static void run(uint32_t ms)
{
	for (uint32_t t = 0; t < ms; t += 5) {
		now += 5;
		sct_nxdn_poll(now);
		if (answering && answer_due)
			answer();
	}
}

static void test_bringup(void)
{
	const hal_nxdn_modem_t *m = &sct_nxdn_modem;

	sct_nxdn_init(&port);
	CHECK(m->begin(false, &ev, NULL));
	CHECK(images == 1 && image_nxdn);
	CHECK(sct_nxdn_wanted());
	run(100);
	CHECK(nsent == 0);			// nothing before the image runs
	uint8_t vc[10] = { 1 }, rel[10] = { 8 };
	CHECK(!m->tx_begin(vc, rel, 5) && !m->ready());	// not ready
	// A chip that doesn't answer: each step waits for its answer, then goes on after the time out
	answering = false;
	sct_nxdn_booted(now);
	run(SCT_NXDN_ANSWER_MS - 50);
	CHECK(nsent == 1);
	run(100);
	sct_nxdn_stats_t st;
	sct_nxdn_stats(&st);
	CHECK(nsent == 2 && st.unanswered == 1);
	answering = true;
	nsent = 0;
	sct_nxdn_booted(now);
	run(600);
	CHECK(sent[0].type == 0x00 && sent[0].body[0] == 0x2D && sent[0].body[1] == 0x04);
	CHECK(sent[1].type == 0x23 && sent[1].body[0] == 0x33);
	int i = find(0x47, 0);
	CHECK(i >= 0 && sent[i].type == 0x03);
	i = find(0x2B, 0);
	CHECK(i >= 0 && sent[i].type == SCT_NXDN_TYPE && sent[i].body[1] == 1);	// 4800 bit/s
	i = find(0x19, i);
	CHECK(i >= 0 && sent[i].body[1] == 2);	// the last step: carrier ready
	CHECK(m->ready());
	CHECK(m->tx_begin(vc, rel, 5));
	m->tx_abort();
	run(10);
	m->tx_clear();
}

// A packet from the chip, then the poll that hands its frames on
static bool rx_pkt(const uint8_t *pkt, uint16_t n)
{
	bool ok = sct_nxdn_packet(pkt, n, now);

	sct_nxdn_poll(now);
	return ok;
}

static void test_rx(void)
{
	uint8_t body[48], pkt[64];
	uint16_t n;

	nframes = nlost = 0;
	// A header: VCALL in both FACCH1 blocks, RAN 5
	memset(body, 0, sizeof body);
	body[0] = 0x77; body[1] = 5; body[2] = 0x43; body[3] = 0x00; body[4] = 0; body[5] = 30;
	body[6] = 0x40; body[7] = 5;
	body[6 + 10] = 0x01; body[6 + 12] = 0x20; body[6 + 13] = 0x12; body[6 + 14] = 0x34; body[6 + 16] = 0x00; body[6 + 17] = 0x64;
	memcpy(&body[6 + 20], &body[6 + 10], 10);
	n = report(pkt, body, 36);
	CHECK(rx_pkt(pkt, n));
	CHECK(nframes == 1 && last.ran == 5 && last.lich == 0x40 && last.nmsg == 2 && last.fails == 0);
	CHECK(last.msg[0][0] == 1 && last.msg[1][3] == 0x12 && !last.sacch[0]);
	// The second block failed its CRC
	body[3] = 0x10;
	n = report(pkt, body, 36);
	rx_pkt(pkt, n);
	CHECK(nframes == 2 && last.nmsg == 1 && last.fails == 1);
	// A superframe voice frame carries no FACCH1
	body[3] = 0; body[6] = 0x56;
	n = report(pkt, body, 36);
	rx_pkt(pkt, n);
	CHECK(nframes == 3 && last.nmsg == 0);
	// The chip's superframe SACCH
	uint8_t sac[] = { 0x77, 5, 0x43, 0, 0, 10, 0x00, 0x01, 0x20, 0x12, 0x34, 0x00, 0x64, 0, 0, 0 };
	n = report(pkt, sac, sizeof sac);
	rx_pkt(pkt, n);
	CHECK(nframes == 4 && last.sacch[0] && last.nmsg == 1 && last.msg[0][0] == 1 && last.lich == 0x56);
	// A short frame with a TX_REL
	memset(body, 0, sizeof body);
	body[0] = 0x77; body[1] = 5; body[2] = 0x43; body[5] = 23; body[6] = 0x48; body[7] = 0x08;
	n = report(pkt, body, 6 + 23);
	rx_pkt(pkt, n);
	CHECK(nframes == 5 && last.nmsg == 1 && last.msg[0][0] == 0x08);
	// Silence: the signal went, once
	run(SCT_NXDN_LOST_MS + 50);
	CHECK(nlost == 1);
	run(SCT_NXDN_LOST_MS + 50);
	CHECK(nlost == 1);
	// More frames than the queue holds before a poll: the rest dropped and counted
	sct_nxdn_stats_t st;
	body[0] = 0x77; body[2] = 0x43; body[5] = 23; body[6] = 0x48;
	n = report(pkt, body, 6 + 23);
	for (int i = 0; i < 5; i++)
		sct_nxdn_packet(pkt, n, now);
	sct_nxdn_poll(now);
	sct_nxdn_stats(&st);
	CHECK(nframes == 8 && st.dropped == 2);
	// A write's answer is no frame
	uint8_t ack[] = { 0x19, 0x00 };
	n = report(pkt, ack, 2);
	pkt[5] = SCT_NXDN_TYPE;
	CHECK(rx_pkt(pkt, n) && nframes == 8);
}

static void request(void)
{
	uint8_t body[1] = { 0x43 }, pkt[16];
	uint16_t n = report(pkt, body, 1);

	pkt[5] = 0x20;
	sct_nxdn_packet(pkt, n, now);
	run(5);
}

static void test_tx(void)
{
	const hal_nxdn_modem_t *m = &sct_nxdn_modem;
	uint8_t vc[10] = { 1, 0, 0x20, 0x12, 0x34, 0x00, 0x64 }, rel[10] = { 8, 0, 0x20, 0x12, 0x34, 0x00, 0x64 };

	CHECK(m->tx_begin(vc, rel, 9));
	CHECK(m->tx_state() == AIR_TX_PRIMING);
	CHECK(m->tx_go());
	nsent = 0;
	run(5);
	int i = find(0x77, 0), w = find(0x18, 0), f = find(0x43, 0);
	CHECK(i >= 0 && sent[i].body[1] == 9);
	CHECK(w >= 0 && sent[w].body[1] == 2);			// WORK_MODE transmit
	CHECK(f > w && sent[f].body[4] == 0x48 && sent[f].body[5] == 0x0F);	// the first preamble frame
	nframes = 0;
	request();					// the second preamble frame
	CHECK(find(0x43, f + 1) > f);
	f = find(0x43, f + 1);
	request();					// the header
	f = find(0x43, f + 1);
	CHECK(f >= 0 && sent[f].body[4] == 0x40 && sent[f].body[5] == 9 && sent[f].body[4 + 10] == 1 &&
	      sent[f].body[4 + 20] == 1);
	request();					// voice frames
	request();
	f = find(0x43, f + 1);
	CHECK(f >= 0 && sent[f].body[4] == 0x56 && (sent[f].body[5] & 0x3F) == 9);
	CHECK(m->tx_state() == AIR_TX_ON);
	m->tx_end();
	run(5);
	request();
	CHECK(m->tx_state() == AIR_TX_ENDING);
	f = find(0x43, f + 2);
	int last43 = -1;
	for (int j = 0; j < nsent; j++)
		if (sent[j].body[0] == 0x43)
			last43 = j;
	CHECK(last43 >= 0 && sent[last43].body[4] == 0x48 && sent[last43].body[5] == 0x08);	// TX_REL
	request();
	CHECK(m->tx_state() == AIR_TX_DONE);
	m->tx_clear();
	CHECK(m->tx_state() == AIR_TX_IDLE);
	// A chip that stops asking: the transmission ends itself
	CHECK(m->tx_begin(vc, rel, 9) && m->tx_go());
	run(SCT_NXDN_TX_WAIT_MS + 50);
	CHECK(m->tx_state() == AIR_TX_DONE);
	m->tx_clear();
	// While transmitting, frames heard are not passed on (none come: the chip transmits)
	m->end();
	CHECK(!image_nxdn && !sct_nxdn_wanted());
}

int main(void)
{
	test_bringup();
	test_rx();
	test_tx();
	printf("sctNxdnTest: %d checks, %d failed\n", checks, fails);
	return fails != 0;
}
