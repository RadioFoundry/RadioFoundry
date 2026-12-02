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

// The queue, one transmission's tones and the host output ring. With the TNC a host's window of frames waits: two
// frames of 256 bytes of information each, with no digipeater, fit one transmission even fully stuffed after a 300 ms
// TXDELAY (6144 symbols, 5.1 s: under the radio core's 6 s send limit); a received 256-byte frame escaped is up to
// 547 bytes
#if CONFIG_PACKET_TNC
#define QUEUE_LEN	4
#define TONES_BYTES	768
#define OUT_RING	1024
#else
#define QUEUE_LEN	2
#define TONES_BYTES	512		// 4096 symbols, 3.4 s
#if CONFIG_PACKET_RX
#define OUT_RING	512		// received frames, iGate lines
#else
#define OUT_RING	256		// only APRS's own lines to APRS-IS
#endif
#endif

#define TAIL_FLAGS	3
#define MIN_FLAGS	8
// The duty cycle, the stale frame drop and the extra tail are the TNC's only (packet.md 5): APRS sets none of them, so
// a build without the TNC leaves them out
#if CONFIG_PACKET_TNC
#define DUTY_SLOTS	16		// transmissions remembered for a duty cycle
#define DUTY_RECHECK_MS	1000u		// a job a duty cycle held is looked at again this much later
#endif

typedef struct {
	uint16_t len;
	uint8_t src;
	uint8_t tries;
	uint32_t queued_ms;
	uint8_t data[AX25_FRAME_MAX];
} qframe_t;

typedef struct {
	packet_src_cfg_t cfg;
	uint32_t next_ms;	// nothing of the source before (after a failed transmission)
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
	source_t src[PACKET_SRC_COUNT];
	qframe_t q[QUEUE_LEN];
	uint8_t qn;
	uint8_t taken;		// frames in the transmission under way
	uint8_t job_src;
	uint16_t job_ms;	// its keyed time
	uint8_t tones[TONES_BYTES];
	bool host_on, host_all;
	uint8_t ring[OUT_RING];
	uint16_t r_head, r_len;
	packet_view_t v;
#if CONFIG_PACKET_RX
	afsk_demod_t demod;
	bool rx_running;
	uint16_t rx_peak;
	uint32_t rx_start_fails, rx_retry_ms;	// starts the board refused; the next try (RX_RETRY_MS later)
	bool rx_retry_wait;			// the last start was refused: wait for rx_retry_ms
	uint32_t rx_now;
	uint32_t ch_rx_hz;			// the user's channel at the last poll (PACKET_RX_CHANNEL)
	int16_t rxbuf[160];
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
		if (board.bands[i].tx && hz >= board.bands[i].lo_hz && hz <= board.bands[i].hi_hz) {
			return true;
		}
	}
	return false;
}

// --- Sources and the queue ---

void packet_src_set(uint8_t src, const packet_src_cfg_t *c)
{
	if (src >= PACKET_SRC_COUNT) {
		return;
	}
	LOCK();
	if (memcmp(&pk.src[src].cfg, c, sizeof(*c)) != 0) {
		pk.src[src].cfg = *c;
		changed();
	}
	UNLOCK();
}

bool packet_send(uint8_t src, const uint8_t *frame, size_t n, uint32_t now_ms)
{
	if (src >= PACKET_SRC_COUNT || n == 0 || n > AX25_FRAME_MAX) {
		return false;
	}
	LOCK();
	bool ok = pk.qn < QUEUE_LEN;
	if (ok) {
		qframe_t *q = &pk.q[pk.qn++];
		memcpy(q->data, frame, n);
		q->len = (uint16_t)n;
		q->src = src;
		q->tries = 0;
		q->queued_ms = now_ms;
		changed();
	}
	UNLOCK();
	return ok;
}

// Keep the frames keep() says, from index from on (lock held)
static void queue_keep(uint8_t from, bool (*keep)(const qframe_t *q, const void *ctx), const void *ctx)
{
	uint8_t k = from;
	for (uint8_t i = from; i < pk.qn; i++) {
		if (!keep(&pk.q[i], ctx)) {
			continue;
		}
		if (k != i) {
			pk.q[k] = pk.q[i];
		}
		k++;
	}
	if (k != pk.qn) {
		pk.qn = k;
		changed();
	}
}

static bool other_src(const qframe_t *q, const void *ctx)
{
	return q->src != *(const uint8_t *)ctx;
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
	memmove(&pk.q[0], &pk.q[count], (size_t)(pk.qn - count) * sizeof(qframe_t));
	pk.qn = (uint8_t)(pk.qn - count);
}

#if CONFIG_PACKET_TNC
// A source's frames not on the air its stale_ms after they came are dropped (counted busy): the TNC's host retries
// them on its own timer (lock held)
static bool fresh(const qframe_t *q, const void *ctx)
{
	uint32_t now = *(const uint32_t *)ctx;
	uint32_t stale = pk.src[q->src].cfg.stale_ms;
	if (stale != 0 && now - q->queued_ms >= stale) {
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

static bool host_emit(uint8_t type, const uint8_t *data, size_t n)
{
	if (!pk.host_on) {
		return false;
	}
	size_t need = 3u;
	for (size_t i = 0; i < n; i++) {
		need += (data[i] == KISS_FEND || data[i] == KISS_FESC) ? 2u : 1u;
	}
	if (need + (type == KISS_FEND || type == KISS_FESC ? 1u : 0u) > (size_t)(OUT_RING - pk.r_len)) {
		pk.v.host_dropped++;
		return false;
	}
	ring_put(KISS_FEND);
	ring_put(type);
	for (size_t i = 0; i < n; i++) {
		if (data[i] == KISS_FEND) {
			ring_put(KISS_FESC);
			ring_put(KISS_TFEND);
		} else if (data[i] == KISS_FESC) {
			ring_put(KISS_FESC);
			ring_put(KISS_TFESC);
		} else {
			ring_put(data[i]);
		}
	}
	ring_put(KISS_FEND);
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
	while (n < max && pk.r_len > 0) {
		out[n++] = pk.ring[pk.r_head];
		pk.r_head = (uint16_t)((pk.r_head + 1u) % OUT_RING);
		pk.r_len--;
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

// The head frame's source can send now (lock held)
static bool head_ready(uint32_t now_ms)
{
	if (pk.qn == 0 || pk.taken != 0) {
		return false;
	}
	const source_t *s = &pk.src[pk.q[0].src];
#if CONFIG_PACKET_TNC
	if (s->duty_waiting && (int32_t)(now_ms - s->duty_wait_ms) < 0) {
		return false;
	}
#endif
	return s->cfg.block == PACKET_OK && (int32_t)(now_ms - s->next_ms) >= 0;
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
	uint8_t si = pk.q[0].src;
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
		while (ok && n < pk.qn && pk.q[n].src == si) {
			hdlc_enc_t keep = e;
			if (!hdlc_enc_frame(&e, pk.q[n].data, pk.q[n].len) || !hdlc_enc_flags(&e, tail)) {
				e = keep;
				break;
			}
			e.nbits -= 8u * (tail - 1u);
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
		uint8_t keep = 0;
		for (uint8_t i = 0; i < pk.taken && i < pk.qn; i++) {
			if (++pk.q[i].tries < s->cfg.tries) {
				pk.q[keep++] = pk.q[i];
			}
		}
		memmove(&pk.q[keep], &pk.q[pk.taken], (size_t)(pk.qn - pk.taken) * sizeof(qframe_t));
		pk.qn = (uint8_t)(pk.qn - pk.taken + keep);
		s->next_ms = now_ms + s->cfg.retry_ms;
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
	if (src >= PACKET_SRC_COUNT) {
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
	for (uint8_t i = PACKET_SRC_COUNT; i-- > 0;) {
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
	packet_rx_fn sinks[PACKET_SRC_COUNT];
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
	for (uint8_t i = 0; i < PACKET_SRC_COUNT; i++) {
		sinks[i] = ok ? pk.src[i].sink : NULL;
	}
	UNLOCK();
	// Outside the lock: a sink takes its own
	for (uint8_t i = 0; i < PACKET_SRC_COUNT; i++) {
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
	return h != NULL && h->rx_start != NULL && h->rx_read != NULL;
}

static bool rx_by_stream(void)
{
	return board.audio != NULL && board.audio_tap != NULL && (board.audio_tap->caps & AUDIO_TAP_FM_RX) != 0;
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
		audio_mux_aprs_rx(false);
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
	if (hz == PACKET_RX_CHANNEL) {
		hz = r->rx_hz;		// the user's channel as it is tuned now
	}
	bool want = hz != 0 && r->fm_rx && r->rx_hz != 0 && r->rx_hz == hz && (own || rx_by_stream());
	// The wait only after a refusal: an old rx_retry_ms compared 24.8 days later would read as in the future
	if (want && !pk.rx_running && (!pk.rx_retry_wait || (int32_t)(now_ms - pk.rx_retry_ms) >= 0)) {
		pk.rx_peak = 0;
		pk.rx_running = afsk_demod_init(&pk.demod, own ? h->rx_rate_hz : 8000u, demod_frame, NULL);
		if (pk.rx_running && own) {
			pk.rx_running = h->rx_start();
			pk.rx_retry_wait = !pk.rx_running;
			if (!pk.rx_running) {
				pk.rx_start_fails++;
				pk.rx_retry_ms = now_ms + RX_RETRY_MS;
			}
		} else if (pk.rx_running) {
			audio_mux_aprs_rx(true);
		}
	} else if (!want && pk.rx_running) {
		packet_rx_release();
	}
	if (!want) {
		pk.rx_retry_wait = false;	// a refusal's wait is for the try it followed, not a later one
	}
	if (pk.rx_running) {
		uint16_t n = (uint16_t)(sizeof(pk.rxbuf) / sizeof(pk.rxbuf[0]));
		uint16_t k;
		while ((k = own ? h->rx_read(pk.rxbuf, n) : (uint16_t)audio_mux_aprs_read(pk.rxbuf, n)) != 0) {
			packet_rx_audio(pk.rxbuf, k, now_ms);
		}
	}
}
#endif

void packet_poll(const packet_radio_t *r, uint32_t now_ms)
{
#if CONFIG_PACKET_TNC
	LOCK();
	queue_keep(pk.taken, fresh, &now_ms);
	UNLOCK();
	packet_tnc_poll(r, now_ms);
#endif
#if CONFIG_PACKET_RX
	rx_service(r, now_ms);
#else
	(void)r;
#endif
}
#endif
