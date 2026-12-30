// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The packet layer (packet.h, docs/spec/packet.md): the frame queue and the transmission it builds, the receive path
// and the host's KISS output, shared by the sources (APRS, the KISS TNC).
#include "config.h"
#if CONFIG_PACKET
#include <string.h>
#include "packet/packet.h"
#include "packet/packet_tnc.h"
#include "packet/ax25.h"
#include "packet/hdlc.h"
#include "packet/afsk.h"
#include "packet/kiss.h"
#include "board.h"
#if CONFIG_PACKET_RX
#include "usbaudio/audio_mux.h"
#endif

// The queue, one transmission's tones and the host output ring. The queue packs its frames in one pool, each behind a
// QUEUE_HDR header, so a short frame takes only its own size. With the TNC a host's window of frames waits: two frames
// of 256 bytes of information each, with no digipeater, fit one transmission even fully stuffed after a 300 ms TXDELAY
// (6144 symbols, 5.1 s: under the radio core's 6 s send limit), and the pool holds QUEUE_LEN of the longest. Without
// it, the longest frame, then one of APRS's own: a message with a 3-hop path is 121 B. The ring holds frames for the
// host as they are (KISS escaping is done on the way out), each behind its 16-bit length
#if CONFIG_PACKET_TNC
#define QUEUE_LEN	4
#define QUEUE_HDR	8u		// length (16 bits), source, tries, when it was queued (32 bits), then the frame
#define QUEUE_POOL	(QUEUE_LEN * (QUEUE_HDR + AX25_FRAME_MAX))
#define TONES_BYTES	768
#define OUT_RING	1024
#else
#define QUEUE_LEN	2
#define QUEUE_HDR	4u		// length (16 bits), source, tries, then the frame
#define QUEUE_POOL	(2u * QUEUE_HDR + AX25_FRAME_MAX + 144u)
#define TONES_BYTES	512		// 4096 symbols, 3.4 s
#if CONFIG_PACKET_RX
#define OUT_RING	512		// received frames, iGate lines
#else
#define OUT_RING	256		// only APRS's own lines to APRS-IS
#endif
#endif
#define QH_SRC		2u		// the header's source byte
#define QH_TRIES	3u		// its tries byte
#define QH_QUEUED	4u		// its queued time (CONFIG_PACKET_TNC)
// Source slots: the TNC's only in a build with it
#define SRC_SLOTS	(CONFIG_PACKET_TNC ? (uint8_t)PACKET_SRC_COUNT : 1u)
#define RX_SPAN		160u		// mux samples demodulated before they are released (20 ms at 8 kHz)

#define TAIL_FLAGS	3
#define MIN_FLAGS	8
// The duty cycle, the stale frame drop and the extra tail are the TNC's only (packet.md 5): APRS sets none of them, so
// a build without the TNC leaves them out
#if CONFIG_PACKET_TNC
#define DUTY_SLOTS	16		// transmissions remembered for a duty cycle
#define DUTY_RECHECK_MS	1000u		// a job a duty cycle held is looked at again this much later
#endif

typedef struct {
	packet_src_cfg_t cfg;
	uint32_t next_ms;	// nothing of the source before (after a failed transmission)
	bool waiting;		// the last try was busy or failed: wait for next_ms
#if CONFIG_PACKET_TNC
	// The duty cycle: each transmission's start and keyed ms, and the time before which nothing more fits
	uint32_t duty_at[DUTY_SLOTS];
	uint16_t duty_ms[DUTY_SLOTS];
	uint8_t duty_next;
	bool duty_waiting;
	uint32_t duty_wait_ms;
#endif
	// Receive
	uint32_t listen_hz;
	packet_rx_fn sink;
} source_t;

static struct {
	source_t src[SRC_SLOTS];
	uint8_t q[QUEUE_POOL];	// the queue's frames back to back (QUEUE_HDR each), oldest first
	uint16_t q_used;
	uint8_t qn;
	uint8_t taken;		// frames in the transmission under way
	uint8_t job_src;
	uint16_t job_ms;	// its keyed time
	uint8_t tones[TONES_BYTES];
	bool host_on, host_all;
	uint8_t ring[OUT_RING];		// frames for the host, each a 16-bit length, the type byte and the data
	uint16_t r_head, r_len;
	uint16_t o_left;		// packet_host_output: bytes of the frame under way still to encode
	uint8_t o_esc;			// its escape's second byte, still to send (0: none)
	bool o_mid;			// its closing FEND still to send
	packet_view_t v;
#if CONFIG_PACKET_RX
	afsk_demod_t demod;
	bool rx_running;
	uint16_t rx_peak;
	uint32_t rx_start_fails, rx_retry_ms;	// starts the board refused; the next try (RX_RETRY_MS later)
	bool rx_retry_wait;			// the last start was refused: wait for rx_retry_ms
	uint32_t rx_now;
	uint32_t ch_rx_hz;			// the user's channel at the last poll (PACKET_RX_CHANNEL)
	bool rx_on_channel;			// the receive path listens on the user's channel (PACKET_RX_CHANNEL)
#endif
} pk RFOUNDRY_CPU_RAM;	// CPU only, where the APRS engine kept the queue, tones and ring before (aprs.c)

static void nolock(void) {}
static void (*lock_fn)(void) = nolock;
static void (*unlock_fn)(void) = nolock;
#define LOCK()		lock_fn()
#define UNLOCK()	unlock_fn()

static inline void changed(void)
{
	pk.v.serial++;
}

void packet_set_lock(void (*lock)(void), void (*unlock)(void))
{
	lock_fn = lock != NULL ? lock : nolock;
	unlock_fn = unlock != NULL ? unlock : nolock;
}

void packet_lock(void)
{
	LOCK();
}

void packet_unlock(void)
{
	UNLOCK();
}

void packet_get_view(packet_view_t *v)
{
	LOCK();
	*v = pk.v;
	UNLOCK();
}

void packet_init(uint32_t now_ms)
{
	memset(&pk, 0, sizeof(pk));
#if CONFIG_PACKET_TNC
	packet_tnc_init(now_ms);
#else
	(void)now_ms;
#endif
}

// --- Bands ---

bool packet_amateur_hz(uint32_t hz)
{
	return (hz >= 144000000u && hz <= 148000000u) || (hz >= 222000000u && hz <= 225000000u) ||
	       (hz >= 420000000u && hz <= 450000000u) || (hz >= 902000000u && hz <= 928000000u);
}

bool packet_band_tx(uint32_t hz)
{
	for (uint8_t i = 0; i < board_band_count(); i++) {
		if (board_bands()[i].tx && hz >= board_bands()[i].lo_hz && hz <= board_bands()[i].hi_hz) {
			return true;
		}
	}
	return false;
}

// --- Sources and the queue ---

void packet_src_set(uint8_t src, const packet_src_cfg_t *c)
{
	if (src >= SRC_SLOTS) {
		return;
	}
	LOCK();
	if (memcmp(&pk.src[src].cfg, c, sizeof(*c)) != 0) {
		pk.src[src].cfg = *c;
		changed();
	}
	UNLOCK();
}

// --- The queue: frames packed in one pool (lock held) ---

static uint16_t q_len(size_t at)
{
	return (uint16_t)(pk.q[at] | (pk.q[at + 1u] << 8));
}

// Offset of frame i (i == qn: the end)
static size_t q_at(uint8_t i)
{
	size_t at = 0;
	while (i-- > 0u) {
		at += QUEUE_HDR + q_len(at);
	}
	return at;
}

// Room for the next frame's data, after its header: 0 when the queue is full (lock held)
static size_t q_room(void)
{
	size_t left = QUEUE_POOL - pk.q_used;
	return (pk.qn >= QUEUE_LEN || left <= QUEUE_HDR) ? 0u : left - QUEUE_HDR;
}

// The next frame's n bytes, already in place after its header, become part of the queue (lock held)
static void q_commit(uint8_t src, size_t n, uint32_t now_ms)
{
	uint8_t *h = &pk.q[pk.q_used];
	h[0] = (uint8_t)(n & 0xFFu);
	h[1] = (uint8_t)(n >> 8);
	h[QH_SRC] = src;
	h[QH_TRIES] = 0;
#if CONFIG_PACKET_TNC
	memcpy(&h[QH_QUEUED], &now_ms, sizeof(now_ms));
#else
	(void)now_ms;
#endif
	pk.q_used = (uint16_t)(pk.q_used + QUEUE_HDR + n);
	pk.qn++;
	changed();
}

bool packet_send(uint8_t src, const uint8_t *frame, size_t n, uint32_t now_ms)
{
	if (src >= SRC_SLOTS || n == 0 || n > AX25_FRAME_MAX) {
		return false;
	}
	LOCK();
	bool ok = n <= q_room();
	if (ok) {
		memcpy(&pk.q[pk.q_used + QUEUE_HDR], frame, n);
		q_commit(src, n, now_ms);
	}
	UNLOCK();
	return ok;
}

bool packet_send_ax25(uint8_t src, const ax25_frame_t *f, uint32_t now_ms)
{
	if (src >= SRC_SLOTS) {
		return false;
	}
	LOCK();
	size_t room = q_room();
	size_t n = ax25_encode(f, &pk.q[pk.q_used + QUEUE_HDR], room < AX25_FRAME_MAX ? room : AX25_FRAME_MAX);
	if (n != 0) {
		q_commit(src, n, now_ms);
	}
	UNLOCK();
	return n != 0;
}

// Keep the frames keep() says, from index from on (lock held); keep gets each frame's header
static void queue_keep(uint8_t from, bool (*keep)(const uint8_t *h, const void *ctx), const void *ctx)
{
	size_t rd = q_at(from), wr = rd;
	uint8_t k = from;
	for (uint8_t i = from; i < pk.qn; i++) {
		size_t sz = QUEUE_HDR + q_len(rd);
		if (keep(&pk.q[rd], ctx)) {
			if (wr != rd) {
				memmove(&pk.q[wr], &pk.q[rd], sz);
			}
			wr += sz;
			k++;
		}
		rd += sz;
	}
	if (k != pk.qn) {
		pk.q_used = (uint16_t)wr;
		pk.qn = k;
		changed();
	}
}

static bool other_src(const uint8_t *h, const void *ctx)
{
	return h[QH_SRC] != *(const uint8_t *)ctx;
}

void packet_flush(uint8_t src)
{
	LOCK();
	queue_keep(pk.taken, other_src, &src);	// the frames of a transmission under way stay
	UNLOCK();
}

static void queue_drop(uint8_t count)
{
	if (count > pk.qn) {
		count = pk.qn;
	}
	size_t at = q_at(count);
	memmove(&pk.q[0], &pk.q[at], pk.q_used - at);
	pk.q_used = (uint16_t)(pk.q_used - at);
	pk.qn = (uint8_t)(pk.qn - count);
}

#if CONFIG_PACKET_TNC
// A source's frames not on the air its stale_ms after they came are dropped (counted busy): the TNC's host retries
// them on its own timer (lock held)
static bool fresh(const uint8_t *h, const void *ctx)
{
	uint32_t now = *(const uint32_t *)ctx;
	uint32_t stale = pk.src[h[QH_SRC]].cfg.stale_ms;
	uint32_t queued;
	memcpy(&queued, &h[QH_QUEUED], sizeof(queued));
	if (stale != 0 && now - queued >= stale) {
		pk.v.rf_busy++;
		return false;
	}
	return true;
}

// --- The duty cycle (lock held) ---

static uint32_t duty_used(const source_t *s, uint32_t now_ms)
{
	uint32_t sum = 0;
	for (uint8_t i = 0; i < DUTY_SLOTS; i++) {
		if (s->duty_ms[i] != 0 && now_ms - s->duty_at[i] < PACKET_DUTY_WINDOW_MS) {
			sum += s->duty_ms[i];
		}
	}
	return sum;
}

static void duty_note(source_t *s, uint32_t now_ms, uint16_t ms)
{
	s->duty_at[s->duty_next] = now_ms;
	s->duty_ms[s->duty_next] = ms;
	s->duty_next = (uint8_t)((s->duty_next + 1u) % DUTY_SLOTS);
}
#endif

// --- The host's KISS output (lock held) ---

static bool ring_put(uint8_t b)
{
	if (pk.r_len >= OUT_RING) {
		return false;
	}
	pk.ring[(pk.r_head + pk.r_len) % OUT_RING] = b;
	pk.r_len++;
	return true;
}

static uint8_t ring_get(void)
{
	uint8_t b = pk.ring[pk.r_head];
	pk.r_head = (uint16_t)((pk.r_head + 1u) % OUT_RING);
	pk.r_len--;
	return b;
}

static void ring_skip(size_t n)
{
	pk.r_head = (uint16_t)((pk.r_head + n) % OUT_RING);
	pk.r_len = (uint16_t)(pk.r_len - n);
}

// One frame into the ring, whole or not at all: its length (type and data), the type, the data. KISS escaping is done
// on the way out, so a frame takes its own size here, not up to twice that
static bool host_emit(uint8_t type, const uint8_t *data, size_t n)
{
	if (!pk.host_on) {
		return false;
	}
	if (3u + n > (size_t)(OUT_RING - pk.r_len)) {
		pk.v.host_dropped++;
		return false;
	}
	ring_put((uint8_t)((n + 1u) & 0xFFu));
	ring_put((uint8_t)((n + 1u) >> 8));
	ring_put(type);
	for (size_t i = 0; i < n; i++) {
		ring_put(data[i]);
	}
	pk.v.host_out++;
	return true;
}

void packet_host_set(bool on)
{
	LOCK();
	pk.host_on = on;
	UNLOCK();
}

void packet_host_all(bool all)
{
	LOCK();
	pk.host_all = all;
	UNLOCK();
}

bool packet_host_emit(uint8_t type, const uint8_t *data, size_t n)
{
	LOCK();
	bool ok = host_emit(type, data, n);
	UNLOCK();
	return ok;
}

size_t packet_host_output(uint8_t *out, size_t max)
{
	LOCK();
	size_t n = 0;
	while (n < max) {
		if (pk.o_esc != 0) {
			out[n++] = pk.o_esc;
			pk.o_esc = 0;
		} else if (pk.o_left > 0) {
			uint8_t b = ring_get();
			pk.o_left--;
			if (b == KISS_FEND || b == KISS_FESC) {
				out[n++] = KISS_FESC;
				pk.o_esc = b == KISS_FEND ? KISS_TFEND : KISS_TFESC;
			} else {
				out[n++] = b;
			}
		} else if (pk.o_mid) {
			out[n++] = KISS_FEND;
			pk.o_mid = false;
		} else if (pk.r_len >= 2u) {
			pk.o_left = ring_get();
			pk.o_left = (uint16_t)(pk.o_left | (ring_get() << 8));
			pk.o_mid = true;
			out[n++] = KISS_FEND;
		} else {
			break;
		}
	}
	UNLOCK();
	return n;
}

size_t packet_host_frame_take(uint8_t *out, size_t max)
{
	LOCK();
	size_t n = 0;
	// A frame packet_host_output has begun is the serial host's to finish: cut there, the host would take the next
	// FEND as the end of a short frame
	bool begun = pk.o_left > 0 || pk.o_esc != 0 || pk.o_mid;
	while (!begun && n == 0 && pk.r_len >= 2u) {
		size_t len = ring_get();
		len |= (size_t)ring_get() << 8;
		if (len > max) {
			ring_skip(len);
			pk.v.host_dropped++;
			continue;
		}
		for (size_t i = 0; i < len; i++) {
			out[i] = ring_get();
		}
		n = len;
	}
	UNLOCK();
	return n;
}

void packet_host_in(bool ok)
{
	LOCK();
	pk.v.host_in++;
	if (!ok) {
		pk.v.host_dropped++;
	}
	changed();
	UNLOCK();
}

// --- The radio task: transmit ---

// The wait after a busy or failed try ends here, once: an old next_ms compared 24.8 days later would read as in the
// future (lock held)
static void wait_end(source_t *s, uint32_t now_ms)
{
	if (s->waiting && (int32_t)(now_ms - s->next_ms) >= 0) {
		s->waiting = false;
	}
}

// The head frame's source can send now (lock held)
static bool head_ready(uint32_t now_ms)
{
	if (pk.qn == 0 || pk.taken != 0) {
		return false;
	}
	source_t *s = &pk.src[pk.q[QH_SRC]];
	wait_end(s, now_ms);
#if CONFIG_PACKET_TNC
	if (s->duty_waiting && (int32_t)(now_ms - s->duty_wait_ms) < 0) {
		return false;
	}
#endif
	return s->cfg.block == PACKET_OK && !s->waiting;
}

bool packet_tx_pending(uint32_t now_ms)
{
	LOCK();
	bool p = head_ready(now_ms);
	UNLOCK();
	return p;
}

bool packet_tx_take(packet_job_t *job, uint32_t now_ms)
{
	LOCK();
	if (!head_ready(now_ms)) {
		UNLOCK();
		return false;
	}
	uint8_t si = pk.q[QH_SRC];
	source_t *s = &pk.src[si];
	const packet_src_cfg_t *c = &s->cfg;
#if CONFIG_PACKET_TNC
	uint16_t tail = (uint16_t)(TAIL_FLAGS + (c->txtail != 0 ? hdlc_flags_for_ms((uint16_t)(c->txtail * 10u), AFSK_BAUD, 0) : 0u));
#else
	uint16_t tail = TAIL_FLAGS;
#endif
	uint16_t flags = hdlc_flags_for_ms((uint16_t)(c->txdelay * 10u), AFSK_BAUD, MIN_FLAGS);
	hdlc_enc_t e;
	uint8_t n = 0;
	for (;;) {
		hdlc_enc_init(&e, pk.tones, sizeof(pk.tones));
		bool ok = hdlc_enc_flags(&e, flags);
		n = 0;
		// The source's frames back to back, one flag between them, as many as fit with the tail. A flag leaves the
		// NRZI level as it found it and resets the stuffing count, so taking the tail's extra flags back off is exact
		size_t at = 0;
		while (ok && n < pk.qn && pk.q[at + QH_SRC] == si) {
			hdlc_enc_t keep = e;
			uint16_t len = q_len(at);
			if (!hdlc_enc_frame(&e, &pk.q[at + QUEUE_HDR], len) || !hdlc_enc_flags(&e, tail)) {
				e = keep;
				break;
			}
			e.nbits -= 8u * (tail - 1u);
			at += QUEUE_HDR + len;
			n++;
		}
		if (n > 0 || flags <= MIN_FLAGS) {
			break;
		}
		flags = MIN_FLAGS;	// a long preamble and a long frame: shorten the preamble
	}
	if (n == 0) {
		queue_drop(1);		// can't fit at all
		pk.v.rf_failed++;
		changed();
		UNLOCK();
		return false;
	}
	hdlc_enc_flags(&e, (uint16_t)(tail - 1u));	// room checked above
	uint16_t ms = (uint16_t)((e.nbits * 1000u + AFSK_BAUD - 1u) / AFSK_BAUD);
#if CONFIG_PACKET_TNC
	if (c->duty_ms != 0) {
		// The duty cycle: a transmission that would pass it waits, checked again a second later
		if (duty_used(s, now_ms) + ms > c->duty_ms) {
			if (!s->duty_waiting) {
				pk.v.duty_holds++;
				changed();
			}
			s->duty_waiting = true;
			s->duty_wait_ms = now_ms + DUTY_RECHECK_MS;
			UNLOCK();
			return false;
		}
		s->duty_waiting = false;
	}
#endif
	job->hz = c->hz;
	job->narrow = c->narrow;
	job->level = c->level;
	job->power = c->power;
	job->tones = pk.tones;
	job->nbits = (uint16_t)e.nbits;
	job->on_channel = c->on_channel;
	job->settle_ms = c->settle_ms;
	job->persist = c->persist;
	job->slot_ms = c->slot_ms;
	pk.taken = n;
	pk.job_src = si;
	pk.job_ms = ms;
	pk.v.rf_active = true;
	changed();
	UNLOCK();
	return true;
}

void packet_tx_done(packet_tx_result_t r, uint32_t now_ms)
{
	LOCK();
	if (pk.taken == 0) {
		UNLOCK();
		return;
	}
	source_t *s = &pk.src[pk.job_src];
#if CONFIG_PACKET_TNC
	// Keyed time counts toward a duty cycle, also when the transmission was cut short
	if (s->cfg.duty_ms != 0 && (r == PACKET_TX_SENT || r == PACKET_TX_ABORTED || r == PACKET_TX_TIMEOUT)) {
		duty_note(s, now_ms, pk.job_ms);
	}
#endif
	if (r == PACKET_TX_SENT) {
		pk.v.rf_sent++;
	} else if (r == PACKET_TX_BUSY) {
		pk.v.rf_busy++;
	} else {
		pk.v.rf_failed++;
		pk.v.rf_fail = (uint8_t)r;
	}
	if (r == PACKET_TX_SENT || s->cfg.tries <= 1) {
		queue_drop(pk.taken);	// sent, or a source whose frames get one try (the TNC's host retries)
	} else {
		// The frames sent keep their places unless out of tries; the rest move up behind them
		uint8_t keep = 0;
		size_t rd = 0, wr = 0;
		for (uint8_t i = 0; i < pk.qn; i++) {
			size_t sz = QUEUE_HDR + q_len(rd);
			if (i >= pk.taken || ++pk.q[rd + QH_TRIES] < s->cfg.tries) {
				memmove(&pk.q[wr], &pk.q[rd], sz);
				wr += sz;
				keep++;
			}
			rd += sz;
		}
		pk.q_used = (uint16_t)wr;
		pk.qn = keep;
		s->next_ms = now_ms + s->cfg.retry_ms;
		s->waiting = true;
	}
	pk.taken = 0;
	pk.job_ms = 0;
	pk.v.rf_active = false;
	changed();
	UNLOCK();
}

uint8_t packet_job_power(const packet_job_t *job, uint8_t current)
{
	uint8_t p = job->power;
	if (p == 0 || board.power_count == 0) {
		return current;
	}
	return p <= board.power_count ? (uint8_t)(p - 1u) : (uint8_t)(board.power_count - 1u);
}

// --- Receive ---

void packet_rx_listen(uint8_t src, uint32_t hz, packet_rx_fn sink)
{
	if (src >= SRC_SLOTS) {
		return;
	}
	LOCK();
	pk.src[src].listen_hz = hz;
	pk.src[src].sink = sink;
	UNLOCK();
}

#if CONFIG_PACKET_RX
// Where the receive path listens: the highest source that asks (lock held). PACKET_RX_CHANNEL stays as it is
static uint32_t want_hz(void)
{
	for (uint8_t i = SRC_SLOTS; i-- > 0;) {
		if (pk.src[i].listen_hz != 0) {
			return pk.src[i].listen_hz;
		}
	}
	return 0;
}

void packet_rx_frame(const uint8_t *frame, size_t n, uint32_t now_ms)
{
	ax25_frame_t f;
	bool decoded = ax25_decode(frame, n, &f);
	bool ui = decoded && f.control == AX25_CONTROL_UI && f.pid == AX25_PID_NONE;
	packet_rx_fn sinks[SRC_SLOTS];
	LOCK();
	// With every frame for the host (the TNC) anything well formed counts; else UI with no layer 3 only (APRS)
	bool ok = pk.host_all ? decoded : ui;
	if (ok) {
		pk.v.rx_frames++;
		host_emit(KISS_CMD_DATA, frame, n);
	} else {
		pk.v.rx_bad++;
	}
	changed();
	for (uint8_t i = 0; i < SRC_SLOTS; i++) {
		sinks[i] = ok ? pk.src[i].sink : NULL;
	}
	UNLOCK();
	// Outside the lock: a sink takes its own
	for (uint8_t i = 0; i < SRC_SLOTS; i++) {
		if (sinks[i] != NULL) {
			sinks[i](frame, n, now_ms);
		}
	}
}

static void demod_frame(const uint8_t *frame, size_t n, void *ctx)
{
	(void)ctx;
	packet_rx_frame(frame, n, pk.rx_now);
}

void packet_rx_audio(const int16_t *s, size_t n, uint32_t now_ms)
{
	pk.rx_now = now_ms;
	for (size_t i = 0; i < n; i++) {
		uint16_t m = (uint16_t)(s[i] < 0 ? -(int32_t)s[i] : s[i]);
		if (m > pk.rx_peak) {
			pk.rx_peak = m;
		}
	}
	afsk_demod(&pk.demod, s, n);
}

void packet_rx_stats(packet_rx_stats_t *out)
{
	out->peak = pk.rx_peak;
	out->bits = pk.demod.bits;
	out->frames = pk.demod.frames;
	out->fcs_errors = afsk_demod_fcs_errors(&pk.demod);
	out->aborts = afsk_demod_aborts(&pk.demod);
	out->start_fails = pk.rx_start_fails;
}
#endif

#if CONFIG_PACKET_RX
// The receive audio: the board's own AFSK receive path, else FM receive audio on the shared PCM stream (boards whose
// audio tap has AUDIO_TAP_FM_RX: 8 kHz, audio_mux.h)
static bool rx_by_board(void)
{
	const hal_afsk_t *h = board.afsk;
	return h != NULL && h->rx_start != NULL && (h->rx_read != NULL || h->rx_frame != NULL);
}

static bool rx_by_stream(void)
{
#if RFOUNDRY_APRS_TAP
	return board.audio != NULL && board.audio_tap != NULL && (board.audio_tap->caps & AUDIO_TAP_FM_RX) != 0;
#else
	return false;	// the stream isn't built for packet receive on this board
#endif
}
#endif

bool packet_can_receive(void)
{
#if CONFIG_PACKET_RX
	return rx_by_board() || rx_by_stream();
#else
	return false;
#endif
}

// A start the board refused (no memory, its audio path busy) is tried again this much later, not on every tick: each
// try routes the receiver and back
#define RX_RETRY_MS	1000u

// Stop the receive path now (radio task). The radio core calls it before it tunes away: the path holds the board's FM
// receive audio (on the HR_C7000 the copy interrupt, which air_take refuses to share), and packet_poll would only let
// go of it later in the same poll, after a P25, NXDN or YSF engine's start had failed
void packet_rx_release(void)
{
#if CONFIG_PACKET_RX
	if (!pk.rx_running) {
		return;
	}
	if (rx_by_board()) {
		if (board.afsk->rx_stop != NULL) {
			board.afsk->rx_stop();
		}
	} else {
#if RFOUNDRY_APRS_TAP
		audio_mux_aprs_rx(false);
#endif
	}
	pk.rx_running = false;
#endif
}

uint32_t packet_rx_freq(void)
{
#if CONFIG_PACKET_RX
	LOCK();
	uint32_t hz = want_hz();
	UNLOCK();
	if (hz == PACKET_RX_CHANNEL) {
		hz = pk.ch_rx_hz;
	}
	return packet_can_receive() ? hz : 0u;
#else
	return 0u;
#endif
}

bool packet_rx_dcd(void)
{
#if CONFIG_PACKET_RX
	return pk.rx_running && afsk_demod_dcd(&pk.demod);
#else
	return false;
#endif
}

bool packet_rx_listening(void)
{
#if CONFIG_PACKET_RX
	return pk.rx_running;
#else
	return false;
#endif
}

bool packet_rx_squelch_hold(void)
{
#if CONFIG_PACKET_RX
	// On a packet frequency nobody talks, so the hold costs nothing. On the user's channel (the TNC) it is a voice
	// channel too: held after every voice transmission, the speaker played 300 ms of noise after each one and could
	// cover the start of the reply (a tester's report, 2026-12). There only a packet under way holds it
	return pk.rx_running && (!pk.rx_on_channel || afsk_demod_dcd(&pk.demod));
#else
	return false;
#endif
}

#if CONFIG_PACKET_RX
// The receive path: on while receiving FM on the frequency a source listens on (radio task, outside the lock)
static void rx_service(const packet_radio_t *r, uint32_t now_ms)
{
	const hal_afsk_t *h = board.afsk;
	bool own = rx_by_board();
	pk.ch_rx_hz = r->rx_hz;
	LOCK();
	uint32_t hz = want_hz();
	UNLOCK();
	pk.rx_on_channel = hz == PACKET_RX_CHANNEL;
	if (pk.rx_on_channel) {
		hz = r->rx_hz;		// the user's channel as it is tuned now
	}
	bool want = hz != 0 && r->fm_rx && r->rx_hz != 0 && r->rx_hz == hz && (own || rx_by_stream());
	// The wait only after a refusal: an old rx_retry_ms compared 24.8 days later would read as in the future
	if (want && !pk.rx_running && (!pk.rx_retry_wait || (int32_t)(now_ms - pk.rx_retry_ms) >= 0)) {
		pk.rx_peak = 0;
		// A rate over AFSK_RATE_MAX fails the init: counted and retried later, as a refused start. A board that only
		// decodes frames has no audio rate: the demodulator is set up all the same, and idle
		bool ok = afsk_demod_init(&pk.demod, own && h->rx_rate_hz != 0 ? h->rx_rate_hz : 8000u, demod_frame, NULL);
		if (ok && own) {
			ok = h->rx_start();
		} else if (ok) {
#if RFOUNDRY_APRS_TAP
			audio_mux_aprs_rx(true);
#endif
		}
		pk.rx_running = ok;
		pk.rx_retry_wait = !ok;
		if (!ok) {
			pk.rx_start_fails++;
			pk.rx_retry_ms = now_ms + RX_RETRY_MS;
		}
	} else if (!want && pk.rx_running) {
		packet_rx_release();
	}
	if (!want) {
		pk.rx_retry_wait = false;	// a refusal's wait is for the try it followed, not a later one
	}
	if (pk.rx_running && own) {
		int16_t buf[64];	// 8 ms at 8 kHz; the mux's audio is read in place
		const uint8_t *frame;
		uint16_t k;
		while (h->rx_read != NULL && (k = h->rx_read(buf, (uint16_t)(sizeof(buf) / sizeof(buf[0])))) != 0) {
			packet_rx_audio(buf, k, now_ms);
		}
		while (h->rx_frame != NULL && (k = h->rx_frame(&frame)) != 0) {
			packet_rx_frame(frame, k, now_ms);
		}
	}
#if RFOUNDRY_APRS_TAP
	else if (pk.rx_running) {
		const int16_t *pcm;
		uint32_t k;
		while ((k = audio_mux_aprs_peek(&pcm)) != 0) {
			k = k < RX_SPAN ? k : RX_SPAN;	// the writer gets the space back a span at a time
			packet_rx_audio(pcm, k, now_ms);
			audio_mux_aprs_consume(k);
		}
	}
#endif
}
#endif

void packet_poll(const packet_radio_t *r, uint32_t now_ms)
{
	LOCK();
	for (uint8_t i = 0; i < SRC_SLOTS; i++) {
		wait_end(&pk.src[i], now_ms);	// also with nothing queued, so a stamp never ages past the compare
	}
#if CONFIG_PACKET_TNC
	queue_keep(pk.taken, fresh, &now_ms);
#endif
	UNLOCK();
#if CONFIG_PACKET_TNC
	packet_tnc_poll(r, now_ms);
#endif
#if CONFIG_PACKET_RX
	rx_service(r, now_ms);
#else
	(void)r;
#endif
}
#endif
