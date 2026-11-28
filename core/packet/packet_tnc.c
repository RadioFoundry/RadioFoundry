// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The KISS TNC (packet_tnc.h, docs/spec/packet.md 5). Its state is under the layer's lock (packet_lock), held for
// short copies only: the layer's own calls (packet_src_set, packet_send ...) are made after it is let go.
#include "config.h"
#if CONFIG_PACKET_TNC
#include <string.h>
#include "packet/packet_tnc.h"
#include "packet/kiss.h"
#include "board.h"

static struct {
	packet_tnc_cfg_t cfg;
	uint8_t block;
	uint32_t ch_rx_hz, ch_tx_hz;
	bool ch_narrow;
	uint8_t txdelay, persist, slot, txtail;		// the host's KISS parameters: 10 ms units, persistence 0-255
} tnc RFOUNDRY_CPU_RAM;

// The host's parameters as at start-up and at every change of mode (lock held)
static void params_default(void)
{
	tnc.txdelay = tnc.cfg.txdelay;
	tnc.persist = 63;
	tnc.slot = 10;
	tnc.txtail = 0;
}

// Where and how the host's frames go, from the state (lock held)
static void source_cfg(packet_src_cfg_t *c, uint32_t *listen)
{
	memset(c, 0, sizeof(*c));
	c->block = tnc.cfg.on ? tnc.block : PACKET_NO_FREQ;
	c->hz = tnc.ch_tx_hz;
	c->narrow = tnc.ch_narrow;
	c->level = tnc.cfg.level;
	c->power = 0;			// the radio's current level, as PTT
	c->txdelay = tnc.txdelay;
	c->txtail = tnc.txtail;
	c->on_channel = true;
	c->persist = tnc.persist;
	c->slot_ms = (uint16_t)(tnc.slot * 10u);
	c->tries = 1;			// the host retries
	c->stale_ms = PACKET_TNC_STALE_MS;
	c->duty_ms = PACKET_TNC_DUTY_MS;
	*listen = tnc.cfg.on && tnc.cfg.rx ? PACKET_RX_CHANNEL : 0u;
}

// To the layer (no lock held)
static void push(const packet_src_cfg_t *c, uint32_t listen)
{
	packet_src_set(PACKET_SRC_TNC, c);
	packet_rx_listen(PACKET_SRC_TNC, listen, NULL);
}

void packet_tnc_init(uint32_t now_ms)
{
	(void)now_ms;
	packet_src_cfg_t c;
	uint32_t listen;
	memset(&tnc, 0, sizeof(tnc));
	tnc.block = PACKET_NO_FREQ;	// until the first poll has seen the channel
	params_default();
	source_cfg(&c, &listen);
	push(&c, listen);
}

void packet_tnc_config(const packet_tnc_cfg_t *c)
{
	packet_src_cfg_t sc;
	uint32_t listen;
	packet_lock();
	bool turned = c->on != tnc.cfg.on;
	bool same = memcmp(&tnc.cfg, c, sizeof(*c)) == 0;
	tnc.cfg = *c;
	if (turned) {
		params_default();
		tnc.block = PACKET_NO_FREQ;
	}
	source_cfg(&sc, &listen);
	packet_unlock();
	if (turned) {
		// Nothing queued in one mode goes out in the other: another source's frames would key on the packet
		// channel, and the host's where that source sends
		for (uint8_t s = 0; s < PACKET_SRC_COUNT; s++) {
			packet_flush(s);
		}
		packet_host_all(c->on);
	}
	if (!same) {
		push(&sc, listen);
	}
}

bool packet_tnc_on(void)
{
	return tnc.cfg.on;	// one byte: no lock
}

void packet_tnc_view(packet_tnc_view_t *v)
{
	packet_lock();
	v->on = tnc.cfg.on;
	v->block = tnc.block;
	v->hz = tnc.ch_rx_hz;
	packet_unlock();
}

// Why the host's frames can't go on the user's channel (lock held)
static uint8_t channel_block(const packet_radio_t *r)
{
	if (!tnc.cfg.me_ok) {
		return PACKET_NO_CALL;
	}
	if (!r->ch_fm) {
		return PACKET_NOT_FM;
	}
	if (r->ch_tx_hz == 0) {
		return PACKET_NO_FREQ;
	}
	if (!packet_amateur_hz(r->ch_tx_hz) || !packet_band_tx(r->ch_tx_hz)) {
		return PACKET_NOT_AMATEUR;
	}
	if (board.afsk == NULL || board.afsk->tx_start == NULL) {
		return PACKET_NO_AFSK;
	}
	if (r->scanning) {
		return PACKET_SCANNING;
	}
	return PACKET_OK;
}

void packet_tnc_poll(const packet_radio_t *r, uint32_t now_ms)
{
	(void)now_ms;
	packet_src_cfg_t c;
	uint32_t listen;
	bool moved = false;
	packet_lock();
	if (tnc.cfg.on) {
		uint8_t b = channel_block(r);
		moved = b != tnc.block || r->ch_tx_hz != tnc.ch_tx_hz || r->ch_narrow != tnc.ch_narrow;
		tnc.block = b;
		tnc.ch_tx_hz = r->ch_tx_hz;
		tnc.ch_narrow = r->ch_narrow;
		tnc.ch_rx_hz = r->rx_hz;
		source_cfg(&c, &listen);
	}
	packet_unlock();
	if (moved) {
		push(&c, listen);
	}
}

bool packet_tnc_frame(const uint8_t *frame, size_t n, uint32_t now_ms)
{
	ax25_frame_t f;
	bool decoded = ax25_decode(frame, n, &f);
	packet_lock();
	// Any frame type, still from our callsign (station identification), while the channel can take it. No burst limit:
	// the duty cycle bounds the air time
	bool ok = tnc.cfg.on && decoded && tnc.cfg.me_ok && strcmp(f.src.call, tnc.cfg.me.call) == 0 &&
		  tnc.block == PACKET_OK;
	packet_unlock();
	ok = ok && packet_send(PACKET_SRC_TNC, frame, n, now_ms);
	packet_host_in(ok);
	return ok;
}

void packet_tnc_param(uint8_t cmd, uint8_t value)
{
	packet_src_cfg_t c;
	uint32_t listen;
	packet_lock();
	bool on = tnc.cfg.on;
	if (on) {
		switch (cmd) {
		case KISS_CMD_TXDELAY: tnc.txdelay = value < 5 ? 5 : value > 100 ? 100 : value; break;
		case KISS_CMD_PERSIST: tnc.persist = value; break;
		case KISS_CMD_SLOTTIME: tnc.slot = value < 1 ? 1 : value > 25 ? 25 : value; break;
		case KISS_CMD_TXTAIL: tnc.txtail = value > 10 ? 10 : value; break;
		default: break;
		}
		source_cfg(&c, &listen);
	}
	packet_unlock();
	if (on) {
		push(&c, listen);
	}
}
#endif
