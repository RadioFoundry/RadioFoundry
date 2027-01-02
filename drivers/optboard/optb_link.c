// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The option board link (optb_link.h, docs/spec/optboard.md)
#include <string.h>
#include "optb_link.h"

#define SYNC0			0xA5u
#define SYNC1			0x5Au
#define END			0x06u
#define T_ACK			0x01u
#define T_HELLO			0x02u
#define T_STATUS		0x03u	// the board's status, acknowledged and ignored
#define T_PACKET		0x0Bu
#define T_STATE			0x0Du
#define T_SETUP			0x12u
#define T_TEXT_OUT		0x10u	// the Bluetooth module's text, radio to board
#define T_TEXT_IN		0x11u	// and board to radio
#define FLAG			0x7Eu
// The board answers a hello within about 100 ms of its start; 25 tries cover a board still booting
#define HELLO_MS		100u
#define HELLO_TRIES		25u
#define RESEND_MS		250u
#define RESEND_TRIES		20u
// Addresses (2 x 7 bytes), control and PID
#define AX25_MIN		16u
// A packet frame: the opening flag within its first bytes
#define FLAG_SEARCH		10u
// The state frame's bytes: APRS receive wanted, transmitting
#define ST_APRS_RX		0u
#define ST_TX			5u

enum { RX_SYNC0, RX_SYNC1, RX_TYPE, RX_LEN, RX_DATA, RX_END };

// The radio's frames other than acknowledgments, in the order they go out
static const uint8_t order[] = { T_HELLO, T_STATE, T_SETUP };
// Board features on; the rest the board's blank level settings
static const uint8_t setup[OPTB_SETUP_BYTES] = { 0x01, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
						  0xFF, 0x00, 0xFF };

static void send_frame(optb_link_t *l, uint8_t type, const uint8_t *data, uint8_t n)
{
	uint8_t f[4u + OPTB_SETUP_BYTES + 1u];
	f[0] = SYNC0;
	f[1] = SYNC1;
	f[2] = type;
	f[3] = n;
	memcpy(f + 4, data, n);
	f[4u + n] = END;
	l->send(f, (uint16_t)(5u + n));
}

static void send_ack(optb_link_t *l, uint8_t type)
{
	const uint8_t d[5] = { type, 0, 0, 0, 0 };
	send_frame(l, T_ACK, d, sizeof d);
}

static void send_out(optb_link_t *l, uint32_t now_ms)
{
	switch (l->out) {
	case T_HELLO:
		send_frame(l, T_HELLO, l->hello, sizeof l->hello);
		break;
	case T_STATE:
		send_frame(l, T_STATE, l->state, sizeof l->state);
		break;
	default:
		send_frame(l, T_SETUP, setup, sizeof setup);
		break;
	}
	l->sent_ms = now_ms;
	l->tries++;
}

static void next(optb_link_t *l, uint32_t now_ms)
{
	if (l->out != 0u || l->presence == OPTB_ABSENT) {
		return;
	}
	for (unsigned i = 0; i < sizeof order; i++) {
		uint8_t t = order[i];
		// Only the hello before the board answered it
		if ((l->want & (1u << t)) != 0u && (t == T_HELLO || l->presence == OPTB_PRESENT)) {
			l->want &= ~(1u << t);
			l->out = t;
			l->tries = 0;
			send_out(l, now_ms);
			return;
		}
	}
}

void optb_init(optb_link_t *l, void (*send)(const uint8_t *p, uint16_t n), const char *hello)
{
	memset(l, 0, sizeof *l);
	l->send = send;
	memcpy(l->hello, hello, sizeof l->hello);
}

void optb_start(optb_link_t *l, uint32_t now_ms)
{
	if (l->presence == OPTB_PRESENT || l->out == T_HELLO) {
		return;
	}
	l->presence = OPTB_UNKNOWN;
	l->want |= (1u << T_HELLO) | (1u << T_STATE) | (1u << T_SETUP);
	next(l, now_ms);
}

static void set_state(optb_link_t *l, unsigned i, bool on, uint32_t now_ms)
{
	if (l->state[i] != (on ? 1u : 0u)) {
		l->state[i] = on ? 1u : 0u;
		l->want |= 1u << T_STATE;	// sent again after the copy out, if one is
		next(l, now_ms);
	}
}

void optb_aprs_rx(optb_link_t *l, bool on, uint32_t now_ms)
{
	set_state(l, ST_APRS_RX, on, now_ms);
}

void optb_tx(optb_link_t *l, bool on, uint32_t now_ms)
{
	set_state(l, ST_TX, on, now_ms);
}

// CRC-16/X.25 (the AX.25 FCS): reflected 0x1021, init and final complement 0xFFFF
static uint16_t fcs(const uint8_t *p, uint16_t n)
{
	uint16_t c = 0xFFFFu;
	while (n-- != 0u) {
		c ^= *p++;
		for (unsigned b = 0; b < 8u; b++) {
			c = (c & 1u) != 0u ? (uint16_t)((c >> 1) ^ 0x8408u) : (uint16_t)(c >> 1);
		}
	}
	return (uint16_t)~c;
}

// DATA: a flag, the AX.25 frame (unstuffed bytes), its FCS low byte first, a flag
static void packet(optb_link_t *l, const uint8_t *d, uint16_t n)
{
	uint16_t i = 0, j = n;
	while (i < n && i < FLAG_SEARCH && d[i] != FLAG) {
		i++;
	}
	while (j > i + 1u && d[j - 1u] != FLAG) {
		j--;
	}
	// d[i] and d[j - 1] the flags
	if (i >= n || d[i] != FLAG || j < i + 2u || j - i - 2u < AX25_MIN + 2u) {
		l->fcs_errors++;
		return;
	}
	const uint8_t *f = d + i + 1u;
	uint16_t len = (uint16_t)(j - i - 2u - 2u);
	if (fcs(f, len) != (uint16_t)(f[len] | (f[len + 1u] << 8))) {
		l->fcs_errors++;
		return;
	}
	if (l->pkt_len != 0u) {
		l->overruns++;
		return;
	}
	memcpy(l->pkt, f, len);
	l->pkt_len = len;
	l->packets++;
}

static void frame(optb_link_t *l, uint32_t now_ms)
{
	const uint8_t *d = l->rx_data;
	l->frames++;
	switch (l->rx_type) {
	case T_ACK:
		if (l->rx_len == 0u) {
			break;
		}
		if (d[0] == T_HELLO && l->rx_len >= 5u) {
			memcpy(l->version, d + 1, sizeof l->version);
			l->presence = OPTB_PRESENT;
		}
		if (d[0] == T_SETUP && l->out == T_SETUP) {
			l->setup_done = true;
		}
		if (d[0] == l->out) {
			l->out = 0;
			next(l, now_ms);
		}
		break;
	case T_PACKET:
		packet(l, d, l->rx_len);
		send_ack(l, T_PACKET);	// a dropped packet too: the board would only send it again
		break;
	case T_STATUS:
		send_ack(l, T_STATUS);
		break;
	case T_TEXT_IN:
		l->text_in++;
		if (l->text != NULL && l->rx_len != 0u) {
			l->text(d, l->rx_len);
		}
		break;
	default:
		break;
	}
}

void optb_rx_byte(optb_link_t *l, uint8_t c, uint32_t now_ms)
{
	switch (l->rx_state) {
	case RX_SYNC0:
		if (c == SYNC0) {
			l->rx_state = RX_SYNC1;
		} else {
			l->bad++;
		}
		break;
	case RX_SYNC1:
		if (c == SYNC1) {
			l->rx_state = RX_TYPE;
		} else if (c != SYNC0) {
			l->bad++;
			l->rx_state = RX_SYNC0;
		}
		break;
	case RX_TYPE:
		l->rx_type = c;
		l->rx_state = RX_LEN;
		break;
	case RX_LEN:
		l->rx_len = c;
		l->rx_pos = 0;
		l->rx_state = c != 0u ? RX_DATA : RX_END;
		break;
	case RX_DATA:
		l->rx_data[l->rx_pos++] = c;
		if (l->rx_pos == l->rx_len) {
			l->rx_state = RX_END;
		}
		break;
	default:
		l->rx_state = RX_SYNC0;
		if (c == END) {
			frame(l, now_ms);
		} else {
			l->bad++;
			if (c == SYNC0) {
				l->rx_state = RX_SYNC1;
			}
		}
		break;
	}
}

void optb_poll(optb_link_t *l, uint32_t now_ms)
{
	if (l->out == 0u) {
		next(l, now_ms);
		return;
	}
	bool h = l->out == T_HELLO;
	if (now_ms - l->sent_ms < (h ? HELLO_MS : RESEND_MS)) {
		return;
	}
	if (l->tries < (h ? HELLO_TRIES : RESEND_TRIES)) {
		l->resends++;
		send_out(l, now_ms);
		return;
	}
	l->give_ups++;
	l->out = 0;
	if (h) {
		l->presence = OPTB_ABSENT;
		l->want = 0;
	}
	next(l, now_ms);
}

optb_presence_t optb_presence(const optb_link_t *l)
{
	return l->presence;
}

void optb_set_text(optb_link_t *l, void (*text)(const uint8_t *p, uint16_t n))
{
	l->text = text;
}

bool optb_send_text_parts(optb_link_t *l, const optb_part_t *parts, uint8_t count)
{
	uint32_t n = 0;
	for (uint8_t i = 0; i < count; i++) {
		n += parts[i].n;
	}
	if (!l->setup_done || n == 0u || n > OPTB_DATA_MAX) {
		return false;
	}
	const uint8_t h[4] = { SYNC0, SYNC1, T_TEXT_OUT, (uint8_t)n };
	const uint8_t e = END;
	l->send(h, sizeof h);
	for (uint8_t i = 0; i < count; i++) {
		if (parts[i].n != 0u) {
			l->send(parts[i].p, parts[i].n);
		}
	}
	l->send(&e, 1);
	l->text_out++;
	return true;
}

uint16_t optb_packet(optb_link_t *l, const uint8_t **frame)
{
	uint16_t n = l->pkt_len;
	*frame = l->pkt;
	l->pkt_len = 0;
	return n;
}
