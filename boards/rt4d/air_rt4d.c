// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// RT-4D air interface provider (hal_air.h): P25/NXDN symbol streams through the patched HF6853 baseband.
//
// RX: the HF6853 cave emits 5F5F frames carrying one 30 ms block of packed hard dibits (144 symbols at 4800 sym/s,
// 72 at 2400 sym/s). The baseband parser queues each 36-byte record; this provider turns it into AIR_EV_RX chunks.
// TX: air transmit chunks (144 symbols = 36 bytes) are fed to the HF6853 0xB5 symbol feeder, paced by its extended
// free-space ACK and the 4-level LUT/mode commands.
#include "config.h"
#if CONFIG_AIR
#include "air_rt4d.h"

#include <stddef.h>
#include <string.h>

#include "air/air_syms.h"
#include "baseband_rt4d.h"
#include "dmr_rt4d.h"
#include "audio_hal.h"
#include "sim_rt4d.h"
#include "hal_time.h"
#include "rf_rt4d.h"

#define TX_CHUNK_SYMS	144u
#define TX_CHUNK_BYTES	(TX_CHUNK_SYMS / 4u)
#define TX_DEPTH	3u

#define B5_SIZE		46u
#define B5_B1_LEN	26u

static const uint8_t b1_payload[B5_B1_LEN] = {
	0x01, 0x01, 0x03, 0x17, 0xd9, 0x6c, 0x48, 0x17, 0xd9, 0x6c, 0x48, 0x19, 0xef,
	0x7b, 0x08, 0x19, 0xef, 0x7b, 0x08, 0x1c, 0x03, 0x3f, 0xd8, 0x1c, 0x03, 0x3f,
};

typedef struct {
	bool open;
	bool mode2400;
	air_event_cb_t cb;
	void *ctx;
	const air_profile_t *prof;
	uint32_t rx_next_us;
	bool rx_have_next;

	// Transmit queue
	uint8_t tx_data[TX_DEPTH][TX_CHUNK_BYTES];
	uint8_t tx_syms[TX_DEPTH];
	uint8_t tx_head, tx_count;
	bool tx_ending;
	uint8_t tx_space_due;
	bool tx_started_pending;
	bool tx_running;
	bool tx_started;
	uint8_t tx_free;
	uint8_t tx_last_syms;
	uint32_t tx_idle_ms;
	bool tx_done_pending;
	uint8_t tx_done_arg;
	bool tx_abort_pending;
	uint16_t tx_lead_syms;
} rt4d_air_t;

static rt4d_air_t s;
static uint32_t s_rx_frames;
static rt4d_air_rx_tap_fn s_rx_tap;
static void *s_rx_tap_ctx;

void rt4d_air_set_rx_tap(rt4d_air_rx_tap_fn fn, void *ctx)
{
	s_rx_tap = fn;
	s_rx_tap_ctx = ctx;
}

bool rt4d_air_open(void)
{
	return s.open;
}

uint32_t rt4d_air_rx_frames(void)
{
	return s_rx_frames;
}

static void air_event(uint8_t kind, uint32_t t_us, uint32_t arg, const air_chunk_t *chunk)
{
	air_event_t ev = { .kind = kind, .t_us = t_us, .arg = arg, .chunk = chunk };

	if (s.cb != NULL) {
		s.cb(&ev, s.ctx);
	}
}

static uint32_t now_us(void)
{
	return hal_micros();
}

static uint32_t fit(const air_profile_t *p)
{
	if (p == NULL || p->levels != 4 || p->timing != AIR_TIMING_CONTINUOUS) {
		return 0;
	}
	if (p->sym_rate != 4800u && p->sym_rate != 2400u) {
		return 0;
	}
	// The HF6853 demodulator slices hard dibits and its modulator uses its own shaping/LUT.
	return AIR_FIT_RX | AIR_FIT_TX | AIR_FIT_SHAPE_APPROX;
}

static bool send_payload(uint8_t cmd, const void *payload, uint16_t len, uint16_t timeout_ms)
{
	uint8_t f[64];
	uint16_t n = rt4d_baseband_build(f, cmd, 1u, 1u, payload, len);
	return n != 0u && rt4d_baseband_send(f, n, timeout_ms);
}

static bool send_b5(const uint8_t *payload, uint16_t len, uint16_t timeout_ms)
{
	if (!send_payload(0xB5u, payload, len, timeout_ms)) {
		return false;
	}
	uint8_t cmd = 0, *pl = NULL;
	uint16_t plen = 0;
	const uint8_t *cp = NULL;
	if (rt4d_baseband_last_reply(&cmd, &cp, &plen) && cmd == 0xB5u && plen >= 1u && cp != NULL) {
		s.tx_free = cp[0];
	}
	(void)pl;
	return true;
}

static bool send_b5_opt(uint8_t opt, uint8_t a, uint8_t b, bool has_b)
{
	uint8_t p[3] = { opt, a, b };
	return send_b5(p, has_b ? 3u : 2u, 40u);
}

static bool hf_be(bool start)
{
	uint8_t p[4] = { 0x01u, 0x01u, 0x00u, start ? 0x01u : 0x00u };
	return send_payload(0xBEu, p, sizeof(p), 40u);
}

static bool hf_b5_stock(bool start)
{
	uint8_t p[4] = { start ? 0x01u : 0x00u, 0x01u, 0x00u, 0x02u };
	return send_payload(0xB5u, p, sizeof(p), 40u);
}

static bool hf_init_once(bool mode2400)
{
	uint8_t v = 1u;
	if (!send_payload(0xB0u, &v, 1u, 60u)) {
		return false;
	}
	if (!send_payload(0xB1u, b1_payload, sizeof(b1_payload), 60u)) {
		return false;
	}
	if (!send_b5_opt(5u, mode2400 ? 1u : 0u, 0u, false)) {
		return false;
	}
	return true;
}

static bool hf_init(bool mode2400)
{
	// Retry across the HF6853 boot window instead of giving up after the first 60 ms timeout. A failed
	// init used to leave VFO auto-detect in ACQUIRE forever while the UI had already fallen back to FM.
	for (uint8_t attempt = 0; attempt < 12u; attempt++) {
		if (hf_init_once(mode2400)) {
			return true;
		}
		hal_delay_ms(50);
	}
	return false;
}

static void txq_reset(void)
{
	s.tx_head = 0u;
	s.tx_count = 0u;
	s.tx_ending = false;
	s.tx_space_due = 0u;
	s.tx_started_pending = false;
	s.tx_running = false;
	s.tx_started = false;
	s.tx_last_syms = 0u;
	s.tx_done_pending = false;
	s.tx_abort_pending = false;
	s.tx_free = 127u;
}

static bool txq_push(const air_tx_chunk_t *c)
{
	if (!s.open || c == NULL || c->nsyms == 0u || c->nsyms > TX_CHUNK_SYMS || s.tx_count >= TX_DEPTH ||
	    s.tx_ending) {
		return false;
	}
	uint8_t slot = (uint8_t)((s.tx_head + s.tx_count) % TX_DEPTH);
	memset(s.tx_data[slot], 0, TX_CHUNK_BYTES);
	memcpy(s.tx_data[slot], c->syms, (size_t)((c->nsyms + 3u) / 4u));
	s.tx_syms[slot] = (uint8_t)c->nsyms;
	s.tx_count++;
	if (c->flags & AIR_TX_LAST) {
		s.tx_ending = true;
		s.tx_last_syms = (uint8_t)c->nsyms;
	}
	return true;
}

static bool txq_send_one(void)
{
	if (s.tx_count == 0u) {
		return false;
	}
	uint8_t slot = s.tx_head;
	uint8_t syms = s.tx_syms[slot];
	uint8_t payload[1u + TX_CHUNK_BYTES];

	payload[0] = 2u;
	memcpy(payload + 1u, s.tx_data[slot], TX_CHUNK_BYTES);
	if (!send_b5(payload, (uint16_t)(1u + ((syms + 3u) / 4u)), 20u)) {
		return false;
	}
	s.tx_head = (uint8_t)((s.tx_head + 1u) % TX_DEPTH);
	s.tx_count--;
	s.tx_space_due++;
	return true;
}

static bool tx_begin(void)
{
	if (!s.open) {
		return false;
	}
	// Calibration/TX init and initial FIFO fill in the radio task.
	if (!hf_init(s.mode2400)) {
		return false;
	}
	// Fill up to the FIFO's initial capacity, then start the digital calibration transmitter.
	for (uint8_t i = 0; i < TX_DEPTH && s.tx_count > 0u; i++) {
		if (!txq_send_one()) {
			return false;
		}
	}
	if (!hf_b5_stock(true)) {
		return false;
	}
	s.tx_running = true;
	s.tx_started = false;
	s.tx_started_pending = true;
	s.tx_idle_ms = hal_millis();
	return true;
}

static void tx_abort(void)
{
	if (!s.open) {
		return;
	}
	s.tx_abort_pending = true;
	s.tx_running = false;
	s.tx_ending = false;
	s.tx_count = 0u;
}

static void tx_end(void)
{
	s.tx_ending = true;
}

static void tx_close_radio(void)
{
	if (s.tx_running) {
		(void)hf_b5_stock(false);
	}
	s.tx_running = false;
	s.tx_count = 0u;
}

static bool open_air(const air_profile_t *p, air_event_cb_t cb, void *ctx)
{
	if (s.open || cb == NULL || fit(p) == 0u) {
		return false;
	}
	s.mode2400 = p->sym_rate == 2400u;
	rt4d_audio_hal_set_mode(s.mode2400);
	s.prof = p;
	s.cb = cb;
	s.ctx = ctx;
	s.rx_have_next = false;
	s.rx_next_us = 0u;
	txq_reset();
	if (rt4d_sim_hf_quiet(hal_millis())) {
		// On-chip receive simulation: AT32 parser/VFO/P25/NXDN/audio paths run on synthetic frames; keep the
		// real HF6853 quiet (no calibration stream/RF traffic) while the simulator supplies D1 06/D1 08 frames.
		(void)rt4d_baseband_ensure_init();
		rt4d_audio_set(true);
		s.open = true;
		return true;
	}
	rt4d_baseband_init();
	rt4d_audio_set(true);
	hal_delay_ms(60);	// baseband boot after PB1 release
	if (!hf_init(s.mode2400)) {
		return false;
	}
	uint8_t rx_on[3] = { 6u, 1u, s.mode2400 ? 1u : 0u };
	if (!send_b5(rx_on, 3u, 40u) || !hf_be(true)) {
		return false;
	}
	s.open = true;
	return true;
}

static void close_air(void)
{
	if (!s.open) {
		return;
	}
	tx_close_radio();
	if (!rt4d_sim_hf_quiet(hal_millis())) {
		uint8_t off[3] = { 6u, 0u, 0u };
		(void)send_b5(off, 3u, 30u);
		(void)hf_be(false);
	}
	s.open = false;
	s.cb = NULL;
	s.ctx = NULL;
	s.rx_have_next = false;
	rt4d_audio_set(false);
}

static void rx_restart(void)
{
	s.rx_have_next = false;
}

// Standalone calibration RX stream for VFO auto-detect (not an air session: s.open stays false, so
// rt4d_air_service only drains baseband frames and the VFO service consumes the 5F5F symbol records).
bool rt4d_air_calibration_start(bool mode2400)
{
	if (rt4d_sim_hf_quiet(hal_millis())) {
		(void)rt4d_baseband_ensure_init();
		rt4d_audio_hal_set_mode(mode2400);
		rt4d_audio_set(true);
		return true;
	}
	bool booted = rt4d_baseband_ensure_init();
	rt4d_audio_hal_set_mode(mode2400);
	rt4d_audio_set(true);
	if (booted) {
		hal_delay_ms(60);	// settle after the boot wait in rt4d_baseband_init
	}
	for (uint8_t attempt = 0; attempt < 3u; attempt++) {
		if (!hf_init(mode2400)) {
			hal_delay_ms(50);
			continue;
		}
		uint8_t rx_on[3] = { 6u, 1u, mode2400 ? 1u : 0u };
		if (send_b5(rx_on, 3u, 40u) && hf_be(true)) {
			return true;
		}
		hal_delay_ms(50);
	}
	return false;
}

void rt4d_air_calibration_stop(void)
{
	if (rt4d_sim_hf_quiet(hal_millis())) {
		return;
	}
	uint8_t off[3] = { 6u, 0u, 0u };
	(void)send_b5(off, 3u, 30u);
	(void)hf_be(false);
}

static uint8_t tx_space(void)
{
	return s.open && !s.tx_ending && s.tx_count < TX_DEPTH ? (uint8_t)(TX_DEPTH - s.tx_count) : 0u;
}

static void rx_record(const uint8_t frame[RT4D_TAP_BYTES])
{
	if (!s.open || s.prof == NULL) {
		return;
	}
	s_rx_frames++;
	uint16_t nsyms = s.mode2400 ? 72u : 144u;
	uint16_t bytes = (uint16_t)(nsyms / 4u);
	uint32_t dur = (uint32_t)(((uint64_t)nsyms * 1000000u) / s.prof->sym_rate);
	uint32_t t = now_us();
	uint8_t flags = 0u;

	if (!s.rx_have_next) {
		t -= dur;
	} else {
		int32_t late = (int32_t)(t - s.rx_next_us);
		if (late > (int32_t)(dur * 2u) || late < -(int32_t)dur) {
			flags |= AIR_CHUNK_GAP;
			t = s.rx_next_us != 0u ? s.rx_next_us : (uint32_t)(t - dur);
		} else {
			t = s.rx_next_us;
		}
	}
	s.rx_next_us = t + dur;
	s.rx_have_next = true;
	air_chunk_t c;
	memset(&c, 0, sizeof(c));
	c.t_us = t + dur;	// center of the block's first symbol is one block back
	c.nsyms = nsyms;
	c.sync_at = -1;
	c.flags = flags;
	c.hard = frame;
	c.soft = NULL;
	(void)bytes;
	// t_us of symbol 0 is the start of this block
	c.t_us = t;
	if (s_rx_tap != NULL) {
		s_rx_tap(frame, nsyms, s_rx_tap_ctx);
	}
	air_event(AIR_EV_RX, t, 0u, &c);
}

void rt4d_air_service(void)
{
	rt4d_baseband_poll();
	if (!s.open) {
		return;
	}
	uint8_t frame[RT4D_TAP_BYTES];
	while (rt4d_baseband_rx_pop(frame)) {
		rx_record(frame);
	}
	if (!s.tx_running) {
		if (s.tx_done_pending) {
			bool ab = s.tx_abort_pending;
			s.tx_done_pending = false;
			s.tx_abort_pending = false;
			air_event(AIR_EV_TX_DONE, now_us(), ab ? 0u : 0u, NULL);
		}
		return;
	}
	uint32_t now_ms = hal_millis();
	if (s.tx_started_pending) {
		s.tx_started_pending = false;
		s.tx_started = true;
		s.tx_idle_ms = now_ms;
		air_event(AIR_EV_TX_STARTED, now_us(), 0u, NULL);
	}
	while (s.tx_space_due > 0u) {
		s.tx_space_due--;
		air_event(AIR_EV_TX_SPACE, now_us(), 0u, NULL);
	}
	if (s.tx_abort_pending) {
		s.tx_abort_pending = false;
		tx_close_radio();
		air_event(AIR_EV_TX_DONE, now_us(), 0u, NULL);
		return;
	}
	// Feed queued chunks when the baseband FIFO has room.
	while (s.tx_count > 0u) {
		if (s.tx_free < TX_CHUNK_BYTES) {
			// Query the extended ACK free count without changing the mode.
			(void)send_b5_opt(5u, s.mode2400 ? 1u : 0u, 0u, false);
		}
		if (s.tx_free < TX_CHUNK_BYTES) {
			break;
		}
		if (!txq_send_one()) {
			break;
		}
		while (s.tx_space_due > 0u) {
			s.tx_space_due--;
			air_event(AIR_EV_TX_SPACE, now_us(), 0u, NULL);
		}
		s.tx_idle_ms = now_ms;
	}
	if (s.tx_ending && s.tx_count == 0u) {
		// Poll free space until the final chunk has been consumed, then allow one half-slot to drain.
		(void)send_b5_opt(5u, s.mode2400 ? 1u : 0u, 0u, false);
		if (s.tx_free >= 127u) {
			if ((uint32_t)(now_ms - s.tx_idle_ms) >= 30u) {
				tx_close_radio();
				air_event(AIR_EV_TX_DONE, now_us(), 0u, NULL);
				return;
			}
		} else {
			s.tx_idle_ms = now_ms;
		}
		if ((uint32_t)(now_ms - s.tx_idle_ms) > 1000u) {
			tx_close_radio();
			air_event(AIR_EV_TX_DONE, now_us(), 1u, NULL);
		}
	}
}

const hal_air_t rt4d_air = {
	.fit = fit,
	.open = open_air,
	.close = close_air,
	.rx_restart = rx_restart,
	.tx_begin = tx_begin,
	.tx_queue = txq_push,
	.tx_space = tx_space,
	.tx_end = tx_end,
	.tx_abort = tx_abort,
	.now_us = now_us,
	.slot_clock = NULL,
	.slot_slew = NULL,
	.rx_load = NULL,
	.rx_counts = NULL,
	.tx_chunk_syms = TX_CHUNK_SYMS,
	.tx_queue_depth = TX_DEPTH,
	.tx_lead_ms = 20u,
	.time_accuracy_us = 2000u,
};
#endif
