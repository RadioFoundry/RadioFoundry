// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// NXDN on an SCT3288's NXDN image (sct_nxdn.h)
#include "config.h"
#if CONFIG_NXDN	// the whole file
#include <string.h>
#include "sct_nxdn.h"
#include "sct_pkt.h"
#include "../../../core/air/air_session.h"
#include "../../../core/nxdn/nxdn.h"

#define F_CARRIER_READY	0x19u
#define F_WORK_MODE	0x18u
#define F_PROCESS_MODE	0x1Au
#define F_SYNC_MISS	0x2Fu
#define F_MODEL_SEL	0x2Bu	// bit 0: 4800 bit/s
#define F_PREAMBLE	0x46u
#define F_CALL_OPTION	0x47u
#define F_RAN		0x77u
#define F_FRAME		0x43u
#define TYPE_OPTION	0x03u	// the call option goes with this TYPE

// A frame record (DIGC_DATA_FRAME: PROP, 0, LEN, payload); payload[0] is the LICH with its parity bit
#define FRAME_PAYLOAD	30u	// LICH, SR, 8 bytes, two 10-byte FACCH1 blocks
#define FRAME_BLOCK0	10u
#define FRAME_BLOCK1	20u
#define SHORT_PAYLOAD	23u	// LICH, one 8-byte message (a UDCH or a short control frame), the rest
#define SACCH_PAYLOAD	10u	// a kind byte, a superframe's 9-byte SACCH message, put together by the chip
#define PROP_FAIL0	0x20u	// the block at FRAME_BLOCK0 failed its CRC
#define PROP_FAIL1	0x10u
#define PROP_FRAME	0xF0u	// a transmit frame with both blocks
#define PROP_SHORT	0x84u	// a transmit short frame
#define SHORT_MSG	1u
#define MSG_IDLE	0x0Fu	// the preamble frames' message (TS 1-A 6.4: IDLE)
#define TX_PREAMBLE	2u	// short frames before the header
#define LICH_HEADER	NXDN_LICH(NXDN_RF_RDCH, NXDN_USC_SACCH_NS, NXDN_STEAL_BOTH, 0)
#define LICH_VOICE	NXDN_LICH(NXDN_RF_RDCH, NXDN_USC_SACCH_SF, NXDN_STEAL_NONE, 0)
#define LICH_SHORT	NXDN_LICH(NXDN_RF_RDCH, NXDN_USC_UDCH, NXDN_STEAL_BOTH, 0)

enum { ST_OFF, ST_BOOTING, ST_SETUP, ST_READY };
enum { TXP_PRE, TXP_HEAD, TXP_VOICE, TXP_REL, TXP_DONE };

static const sct_nxdn_port_t *port;
static sct_pkt_t tx_pkt;	// the link's task builds every packet: off its stack
static struct {
	volatile uint8_t state;
	volatile bool wanted;
	bool rate9600;
	const nxdn_modem_events_t *ev;
	void *ev_ctx;
	uint16_t step;		// bring-up: byte offset in the board's set-up, then the generic steps
	uint8_t gen;
	uint32_t step_ms;
	volatile bool answer;	// a bring-up step went out and the chip hasn't answered yet
	bool in_call;
	uint32_t frame_ms;
	// Transmit
	volatile uint8_t tx;	// air_tx_state_t
	volatile bool go, end, abort;
	uint8_t phase;		// TXP_*
	uint8_t ran, part, pre;
	uint8_t call[NXDN_MODEM_MSG_BYTES], rel[NXDN_MODEM_MSG_BYTES];
	uint32_t req_ms;
	volatile bool request;
	// Frames decoded in the read loop, handed to the engine by the poll (the engine's work stays out of the bus read)
	nxdn_modem_frame_t q[SCT_NXDN_QUEUE];
	uint8_t qh, qt;
	sct_nxdn_stats_t st;
} s;

void sct_nxdn_init(const sct_nxdn_port_t *p)
{
	memset(&s, 0, sizeof s);
	port = p;
}

static bool send(sct_pkt_t *p)
{
	uint16_t n = sct_pkt_end(p, false);

	return n != 0u && port != NULL && port->send(p->buf, n, port->ctx);
}

static bool send1(uint8_t id, uint8_t v)
{

	sct_pkt_begin(&tx_pkt, SCT_NXDN_TYPE);
	sct_pkt_add1(&tx_pkt, id, v);
	return send(&tx_pkt);
}

static bool work_mode(uint8_t mode)
{
	const uint8_t d[3] = { mode, 0, 0 };

	sct_pkt_begin(&tx_pkt, SCT_NXDN_TYPE);
	sct_pkt_add(&tx_pkt, F_WORK_MODE, d, 3);
	return send(&tx_pkt);
}

void sct_nxdn_booted(uint32_t now_ms)
{
	if (!s.wanted)
		return;
	s.st.boots++;
	s.step = 0;
	s.gen = 0;
	s.answer = false;
	s.step_ms = now_ms;
	s.state = ST_SETUP;
}

bool sct_nxdn_wanted(void)
{
	return s.wanted;
}

// The generic steps after the board's set-up (the receive start): false when there are no more
static bool gen_step(uint8_t i)
{
	static const uint8_t option[5] = { 0x40, 0, 0, 0, 0 }, preamble[2] = { 0, 0x02 };

	switch (i) {
	case 0:
		sct_pkt_begin(&tx_pkt, TYPE_OPTION);
		sct_pkt_add(&tx_pkt, F_CALL_OPTION, option, 5);
		send(&tx_pkt);
		return true;
	case 1: send1(F_SYNC_MISS, 1); return true;
	case 2:
		sct_pkt_begin(&tx_pkt, 0);
		sct_pkt_add(&tx_pkt, F_PREAMBLE, preamble, 2);
		send(&tx_pkt);
		return true;
	case 3: send1(F_CARRIER_READY, 0); return true;
	case 4: work_mode(0); return true;
	case 5: send1(F_PROCESS_MODE, 2); return true;
	case 6: send1(F_RAN, 0); return true;	// every RAN: the engine filters
	case 7: send1(F_MODEL_SEL, s.rate9600 ? 0 : 1); return true;
	case 8: work_mode(1); return true;
	case 9: send1(F_CARRIER_READY, 2); return true;
	default: return false;
	}
}

static void setup_step(uint32_t now_ms)
{
	// Each step waits for the chip's answer: some writes (0x10) take it a second, and packets sent meanwhile overrun
	// its input, after which it answers nothing more. A write it doesn't answer gets the time out
	if (now_ms - s.step_ms < SCT_NXDN_STEP_MS || (s.answer && now_ms - s.step_ms < SCT_NXDN_ANSWER_MS))
		return;
	if (s.answer)
		s.st.unanswered++;
	s.step_ms = now_ms;
	s.answer = true;
	if (port->setup != NULL && s.step + 2u <= port->setup_len) {
		const uint8_t *r = &port->setup[s.step];
		uint8_t k = r[0];
	
		if (s.step + 2u + k <= port->setup_len) {
			sct_pkt_begin(&tx_pkt, r[1]);
			sct_pkt_add_raw(&tx_pkt, &r[2], k);
			send(&tx_pkt);
		}
		s.step = (uint16_t)(s.step + 2u + k);
		return;
	}
	if (gen_step(s.gen))
		s.gen++;
	else {
		s.answer = false;
		s.state = ST_READY;
	}
}

// One transmit frame: LICH, SR, then the two FACCH1 blocks. The chip asks for each next one (a `43` with no data)

static void tx_frame(uint8_t lich, const uint8_t *msg)
{
	uint8_t d[4 + FRAME_PAYLOAD] = { F_FRAME, PROP_FRAME, 0, FRAME_PAYLOAD };
	bool voice = lich == LICH_VOICE;

	d[4] = lich;
	// SR: the structure counts down over a superframe (TS 1-A 6.3); a header's single SACCH is the last part
	d[5] = (uint8_t)(((voice ? 3u - s.part : 0u) << 6) | (s.ran & 0x3Fu));
	memcpy(&d[4 + FRAME_BLOCK0], msg, NXDN_MODEM_MSG_BYTES);
	memcpy(&d[4 + FRAME_BLOCK1], msg, NXDN_MODEM_MSG_BYTES);
	sct_pkt_begin(&tx_pkt, SCT_NXDN_TYPE);
	sct_pkt_add_raw(&tx_pkt, d, 4u + d[3]);
	if (send(&tx_pkt))
		s.st.tx_frames++;
	if (voice)
		s.part = (uint8_t)((s.part + 1u) & 3u);
}

// A short frame: LICH, one 8-byte message
static void tx_short(const uint8_t *msg)
{
	uint8_t d[4 + SHORT_PAYLOAD] = { F_FRAME, PROP_SHORT, 0, SHORT_PAYLOAD, LICH_SHORT };

	memcpy(&d[4 + SHORT_MSG], msg, 8);
	sct_pkt_begin(&tx_pkt, SCT_NXDN_TYPE);
	sct_pkt_add_raw(&tx_pkt, d, sizeof d);
	if (send(&tx_pkt))
		s.st.tx_frames++;
}

static void tx_finish(void)
{
	work_mode(0);
	send1(F_RAN, 0);
	work_mode(1);
	s.phase = TXP_DONE;
	s.tx = AIR_TX_DONE;
}

// The next frame on a request: the preamble, the header, the voice frames (the chip adds the voice), the release
static void tx_next(void)
{
	uint8_t idle[8] = { MSG_IDLE };

	if (s.end && s.phase < TXP_REL) {
		s.phase = TXP_REL;
		s.tx = AIR_TX_ENDING;
	}
	switch (s.phase) {
	case TXP_PRE:
		idle[1] = (uint8_t)(TX_PREAMBLE - 1u - s.pre);	// the frames still to come before the header
		tx_short(idle);
		if (++s.pre >= TX_PREAMBLE)
			s.phase = TXP_HEAD;
		break;
	case TXP_HEAD:
		tx_frame(LICH_HEADER, s.call);
		s.phase = TXP_VOICE;
		break;
	case TXP_VOICE:
		tx_frame(LICH_VOICE, s.call);
		break;
	case TXP_REL:
		tx_short(s.rel);
		s.phase = TXP_DONE;
		break;
	default:
		tx_finish();
		break;
	}
}

static void tx_poll(uint32_t now_ms)
{
	if (s.abort) {
		s.abort = s.go = s.end = false;
		if (s.tx == AIR_TX_ON || s.tx == AIR_TX_ENDING)
			tx_finish();
		else
			s.tx = AIR_TX_DONE;
		return;
	}
	if (s.go) {
		s.go = false;
		s.part = s.pre = 0;
		s.phase = TXP_PRE;
		s.request = false;
		send1(F_RAN, s.ran);
		work_mode(2);
		tx_next();
		s.req_ms = now_ms;
		return;
	}
	if (s.tx != AIR_TX_ON && s.tx != AIR_TX_ENDING)
		return;
	if (s.request) {
		s.request = false;
		s.req_ms = now_ms;
		s.st.tx_requests++;
		tx_next();
		return;
	}
	if (now_ms - s.req_ms >= SCT_NXDN_TX_WAIT_MS)
		tx_finish();
}

void sct_nxdn_poll(uint32_t now_ms)
{
	if (port == NULL)
		return;
	if (s.state == ST_SETUP) {
		setup_step(now_ms);
		return;
	}
	if (s.state != ST_READY)
		return;
	tx_poll(now_ms);
	while (s.qt != s.qh) {
		if (s.ev != NULL && s.ev->frame != NULL)
			s.ev->frame(&s.q[s.qt], s.ev_ctx);
		s.qt = (uint8_t)((s.qt + 1u) % SCT_NXDN_QUEUE);
	}
	if (s.in_call && now_ms - s.frame_ms >= SCT_NXDN_LOST_MS) {
		s.in_call = false;
		s.st.losts++;
		if (s.ev != NULL && s.ev->lost != NULL)
			s.ev->lost(s.ev_ctx);
	}
}

bool sct_nxdn_report(uint8_t prop, const uint8_t *payload, uint8_t len, nxdn_modem_frame_t *f)
{
	memset(f, 0, sizeof *f);
	f->ran = -1;
	if (len == SACCH_PAYLOAD) {
		// The chip's whole superframe SACCH: the frame it came with was a superframe voice frame
		f->lich = LICH_VOICE;
		memcpy(f->msg[0], &payload[1], SACCH_PAYLOAD - 1u);
		f->sacch[0] = true;
		f->nmsg = 1;
		return true;
	}
	if (len < SHORT_PAYLOAD)
		return false;
	f->lich = (uint8_t)(payload[0] & 0x7Fu);
	uint8_t usc = NXDN_LICH_USC(f->lich), opt = NXDN_LICH_OPT(f->lich);

	if (len < FRAME_PAYLOAD) {
		// One message (a short control frame or a UDCH); a CRC flag drops it
		if (prop & (PROP_FAIL0 | PROP_FAIL1))
			f->fails = 1;
		else {
			memcpy(f->msg[0], &payload[SHORT_MSG], 8);
			f->nmsg = 1;
		}
		return true;
	}
	if (usc == NXDN_USC_SACCH_SF_IDLE && opt == NXDN_STEAL_BOTH)
		return true;	// an idle FACCH1 frame (TS 1-B 4.1.2.1)
	// FACCH1 in the halves the LICH names (TS 1-A 4.4)
	if (opt == NXDN_STEAL_BOTH || opt == NXDN_STEAL_FIRST) {
		if (prop & PROP_FAIL0)
			f->fails++;
		else
			memcpy(f->msg[f->nmsg++], &payload[FRAME_BLOCK0], NXDN_MODEM_MSG_BYTES);
	}
	if (opt == NXDN_STEAL_BOTH || opt == NXDN_STEAL_SECOND) {
		if (prop & PROP_FAIL1)
			f->fails++;
		else
			memcpy(f->msg[f->nmsg++], &payload[FRAME_BLOCK1], NXDN_MODEM_MSG_BYTES);
	}
	return true;
}

static void frame_report(uint8_t prop, const uint8_t *payload, uint8_t len, int8_t ran, uint32_t now_ms)
{
	nxdn_modem_frame_t f;

	if (!sct_nxdn_report(prop, payload, len, &f))
		return;
	f.ran = ran;
	s.st.frames++;
	if (f.nmsg != 0u && f.sacch[0])
		s.st.sacch++;
	s.in_call = true;
	s.frame_ms = now_ms;
	if (s.tx != AIR_TX_IDLE)
		return;
	uint8_t h = (uint8_t)((s.qh + 1u) % SCT_NXDN_QUEUE);

	if (h == s.qt) {
		s.st.dropped++;
		return;
	}
	s.q[s.qh] = f;
	s.qh = h;
}

bool sct_nxdn_packet(const uint8_t *pkt, uint16_t len, uint32_t now_ms)
{
	sct_fields_t it;
	int8_t ran = -1;
	bool ok = true;

	if (!sct_fields_begin(&it, pkt, len, false)) {
		s.st.bad++;
		return false;
	}
	s.answer = false;
	while (it.left != 0u) {
		const uint8_t *d;
		uint8_t id = it.p[0], n;
		bool ack;

		if (id == F_FRAME && it.left == 1u) {
			// The chip took a frame and wants the next
			s.request = true;
			break;
		}
		if (id == F_FRAME && it.left >= 4u && it.p[2] == 0u && it.p[3] + 4u <= it.left) {
			frame_report(it.p[1], &it.p[4], it.p[3], ran, now_ms);
			n = (uint8_t)(4u + it.p[3]);
			it.p += n;
			it.left = (uint16_t)(it.left - n);
			continue;
		}
		if (id == F_RAN && it.left >= 3u && it.p[2] == F_FRAME) {
			// A received frame: its RAN, then the frame record
			ran = (int8_t)(it.p[1] & 0x3Fu);
			it.p += 2;
			it.left = (uint16_t)(it.left - 2u);
			continue;
		}
		if (!sct_fields_next(&it, &id, &d, &n, &ack)) {
			s.st.bad++;
			ok = false;
			break;
		}
		if (ack && d[0] != SCT_ACK_OK)
			s.st.refused++;
	}
	return ok;
}

void sct_nxdn_stats(sct_nxdn_stats_t *out)
{
	*out = s.st;
	out->state = (uint8_t)s.state;
	out->tx = (uint8_t)s.tx;
}

// ── hal_nxdn_modem_t: the radio core's task ──
static bool m_begin(bool rate9600, const nxdn_modem_events_t *ev, void *ctx)
{
	if (port == NULL)
		return false;
	s.ev = NULL;
	s.rate9600 = rate9600;
	s.ev_ctx = ctx;
	s.ev = ev;
	s.in_call = false;
	s.qh = s.qt = 0;
	s.tx = AIR_TX_IDLE;
	s.go = s.end = s.abort = false;
	if (s.wanted && s.state != ST_OFF) {
		// The image already runs (a new channel or rate): the receive start again
		s.gen = 0;
		s.step = port->setup_len;
		s.state = ST_SETUP;
		return true;
	}
	s.wanted = true;
	s.state = ST_BOOTING;
	port->image(true, port->ctx);
	return true;
}

static void m_end(void)
{
	s.ev = NULL;
	s.wanted = false;
	s.state = ST_OFF;
	if (port != NULL)
		port->image(false, port->ctx);
}

static void m_play(bool on)
{
	(void)on;	// the board's speaker path follows the squelch (the radio core opens it)
}

static bool m_ready(void)
{
	return s.state == ST_READY;
}

static bool m_tx_begin(const uint8_t *vcall, const uint8_t *rel, uint8_t ran)
{
	if (s.state != ST_READY || s.tx != AIR_TX_IDLE)
		return false;
	memcpy(s.call, vcall, sizeof s.call);
	memcpy(s.rel, rel, sizeof s.rel);
	s.ran = ran;
	s.end = s.abort = false;
	s.tx = AIR_TX_PRIMING;
	return true;
}

static bool m_tx_go(void)
{
	if (s.tx != AIR_TX_PRIMING)
		return false;
	s.tx = AIR_TX_ON;
	s.go = true;
	return true;
}

static void m_tx_end(void)
{
	s.end = true;
}

static void m_tx_abort(void)
{
	s.abort = true;
}

static uint8_t m_tx_state(void)
{
	return s.tx;
}

static void m_tx_clear(void)
{
	if (s.tx == AIR_TX_DONE)
		s.tx = AIR_TX_IDLE;
}

const hal_nxdn_modem_t sct_nxdn_modem = {
	m_begin, m_end, m_play, m_tx_begin, m_tx_go, m_tx_end, m_tx_abort, m_tx_state, m_tx_clear, m_ready,
};
#endif	// CONFIG_NXDN
