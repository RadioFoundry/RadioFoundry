// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The DMR voice call stack (see dmr_call.h). Two independent halves share this file: the RX side (rx_*: is a call
// on our slot, and do we play it) and the TX side (tx_*: from PTT to the modem's tx_done). RX bursts are ignored while
// the modem transmits (their status can't be trusted then, docs/spec/dmr-modem.md 6.5).
#include <string.h>
#include "dmr/call/dmr_call.h"
#include "config.h"
#include "dmr/fec/dmrCach.h"
#include "dmr/fec/dmrFec.h"
#include "fec/rx_seen.h"
#if CONFIG_SFR
#include "dmr/sfr.h"
#endif
#if CONFIG_SFR
#include "dmr/ambe/ambeFec.h"
#define SFR_DUALPATH_DEPTH	3	// bursts held: the repeat of the first comes 90 ms later, after the talker's next
#endif

// RX trace into the debug link's log (see dmr_call.h). Host tests that don't link dlog build with DMR_RX_TRACE=0
#ifndef DMR_RX_TRACE
#define DMR_RX_TRACE	CONFIG_DEBUGLINK
#endif
#if DMR_RX_TRACE
#include "debuglink/dlog.h"
#endif

const uint8_t dmr_ambe_silence[DMR_AMBE_FRAME_BYTES] = { 0xB9, 0xE8, 0x81, 0x52, 0x61, 0x73, 0x00, 0x2A, 0x6B };

#if (DMR_CALL_EVQ_DEPTH & (DMR_CALL_EVQ_DEPTH - 1)) != 0 || DMR_CALL_EVQ_DEPTH > 128
#error "DMR_CALL_EVQ_DEPTH must be a power of two up to 128"
#endif

enum { RXC_NONE, RXC_PLAY, RXC_OTHER };
enum { TX_NONE, TX_ACCESS, TX_WAKE, TX_WAKE_LISTEN, TX_PERMIT, TX_ON, TX_END, TX_DENIED, TX_DATA, TX_DATA_END };

#define VOICE_PERIOD_MS		60	// one burst per frame on our slot
#define DUPLICATE_MS		40	// no slot counter from the modem: the same burst index again within this is a repeat
#define SUPERFRAME_SLOTS	12	// a superframe by the slot counter: 6 bursts, 2 slots each

// --- Event queue: the modem callback is the only producer, dmr_call_poll() the only consumer ---

typedef struct {
	uint8_t kind;
	int8_t ts;
	bool has_burst;
	uint32_t arg;
	dmr_burst_t burst;
} evq_item_t;

static evq_item_t evq[DMR_CALL_EVQ_DEPTH];
static uint8_t evq_head;	// written by the producer
static uint8_t evq_tail;	// written by the consumer
static uint32_t evq_drops;
static dmr_call_stats_t stats;
static uint32_t evq_drops_base, tx_underruns_base;	// at the last dmr_call_reset_stats
static uint32_t tick_count;	// slot ticks, counted by the producer
static uint8_t tick_alt;	// consecutive ticks with the slot number alternating 1 / 2
static int8_t tick_ts;
// The last ticks' slot and flags (DMR_TICK_*), by tick number (tick_count after it) mod TICK_RING: dmr_call_tick_at
#define TICK_RING	8u
static uint8_t tick_ring[TICK_RING];
static uint32_t slc_good, slc_bad, slc_last;	// CACH short LCs (DMR_EV_SHORT_LC): good and bad CRCs, the last good
static void (*wake_fn)(void);	// dmr_call_set_wake; outlives dmr_call_init
static void (*wake_listen_fn)(bool listen);	// dmr_call_set_wake_listen; the same

// hal_dmr_modem_t.cach_ticks, only where a board in this build has such a modem (hal_traits.h)
#define MODEM_CACH_TICKS	(RFOUNDRY_PACKET_MODEM && s.modem->cach_ticks)

// --- Stack state ---

static struct {
	const hal_dmr_modem_t *modem;
	const dmr_voice_sink_t *sink;
	const dmr_voice_source_t *source;
	dmr_call_config_t cfg;
	bool configured;
	bool running;
	uint32_t now;		// time of the current / last poll
	dmr_call_view_t view;
	bool dirty;

	bool ptt;
	bool ptt_seen;		// PTT state as last handled by the poll

	// RX
	uint8_t rx;
	uint8_t call_lc[DMR_LC_BYTES];
	int8_t call_ts;
	bool rx_cc_known;	// view.rx_cc came from a burst that carries a color code (not burst A)
	bool have_index;
	uint8_t next_index;
	uint32_t last_voice_ms;	// last voice burst of the call played (arrival)
	uint32_t last_heard_ms;	// ... of the call, played or not, or its header
	uint32_t last_voice_slot;	// ... its slot counter from the modem, 0 = none
	uint32_t phase_slot;	// slot counter of the call's last voice burst whose slot is confirmed, 0 = none
	uint32_t last_rx_ms;	// last burst of the call (played or not)
	uint32_t rx_voice_slot;	// last voice burst received, including a call filtered out
	uint8_t rx_voice_index;	// its position in the superframe
	uint32_t last_activity_ms;	// last non-idle burst on our slot with our CC (or a slot not known yet)
	bool activity_seen;
	uint32_t slot_activity_ms;	// the same less terminators, via a repeater only with the slot known: looks
	bool slot_activity_seen;
	uint32_t cc_heard_ms;		// last burst with our CC, any slot or kind
	bool cc_heard;
	uint32_t last_data_ms;	// last data or CSBK burst accepted for receive (an ACK, SMS, ARS, IP)
	bool data_seen;
	uint32_t last_rpt_data_ms;	// repeater data matching the transmit CC and slot
	bool rpt_data_seen;
	uint32_t last_dmo_own_data_ms;
	bool dmo_own_data_seen;
	uint32_t last_any_ms;	// last burst of any kind / CC (polite to all)
	bool any_seen;
	bool tscc_seen;		// a trunked control channel's PDU heard (tscc_pdu), last at tscc_ms
	bool slc_trunk;		// the last short LC heard here names a trunked site's carrier
	uint32_t tscc_ms;
	uint32_t slc_n;		// short LCs counted (dmr_call_short_lc) when slc_trunk was last decided
	uint32_t slots_ms;	// last burst whose sync gave its slot number (TS1 / TS2 / BS), our CC
	bool slots_seen;
	uint32_t slot_rx_ms;	// last burst of ours with a known slot, sync or inherited: SFR start timing
	bool slot_rx_seen;
#if CONFIG_SFR
	sfrDedup_t sfr_dd;	// SFR user, both copies heard: the voice burst last taken, of either copy
#endif
#if CONFIG_SFR
	uint8_t vq_n;		// bursts in vq
#endif
	uint32_t last_call_end_ms;
	bool call_end_seen;
	bool rx_cut;			// the last call end was a reception's, not our transmission's (one to resume)
	bool rx_left;			// ... on another channel (dmr_call_moved): voice with no LC here isn't it
	bool rx_sync_cut;		// ... and the modem losing the channel ended it before its voice: the call may come back
					// with headers
	bool rx_voice_heard;		// the call being heard has had voice since its LC or PI header (a later cut is not at its start)
	uint8_t term_lc[DMR_LC_BYTES];	// the LC of the last call a terminator ended, and when
	uint32_t term_ms;
	bool term_seen;
	dmr_ta_t ta;
	// late entry
	bool le_active;
	bool le_pair;		// two consecutive voice bursts seen
	uint8_t le_last_index;
	int8_t le_ts;		// the slot of the bursts counted (digital monitor hears both)
	uint32_t le_last_ms;
	bool le_held;		// le_burst: the last burst, its LC taken before the pair was complete
	dmr_burst_t le_burst;
	uint32_t le_burst_slot;
	bool rx_presumed;	// the call being heard was opened without its LC (rx_presume)
	bool rx_resumed;	// ... and the call counted as resumed
	bool emg_wait;		// the call's emergency option came in one embedded LC only (emg_confirm)
#if CONFIG_DMR_TRUNK
	bool expect_f;		// a superframe of its voice went by and its LC couldn't be read
	bool le_whole;		// every burst since B heard: an LC sent in this superframe would have been read at F
	bool expect;		// expect_lc: whose voice this channel carries (dmr_call_expect)
	uint8_t expect_lc[DMR_LC_BYTES];
#endif
	// PI header heard before the call was (late entry after a missed voice LC header)
	bool pi_pending;
	bool call_direct;	// SFR user: the call is heard on the talker's own copy (sfr_direct)
	int8_t pi_pending_ts;
	uint32_t pi_pending_ms;
	uint8_t pi_pending_alg, pi_pending_key;
	uint32_t pi_pending_mi;
#if CONFIG_DMR_AES
	uint32_t pi_pending_slot;	// its slot counter from the modem, 0 = none
	// where the call's bursts sit in the PI header's keystream (dmr_crypt_fn)
	bool crypt_have;	// crypt_n is known
	uint32_t crypt_n;	// the last burst played, counted from burst A of superframe 0
	uint32_t crypt_pi_ms;	// the PI header heard
	uint32_t crypt_pi_slot;	// ... its slot counter from the modem, 0 = none
#endif

	// repeater outbound
	uint32_t rpt_last_ms;
	uint32_t rpt_other_ms;	// another system's outbound: a burst with base station sync and another color code
	bool rpt_seen;
	bool rpt_other;		// ... heard since our repeater's last burst (rpt_other_ms)
	dmr_config_t mc;	// what the modem was last configured with (mc_ok)
	bool mc_ok;
	uint32_t tick_seen;

	// TX
	uint8_t tx;
	uint8_t tx_lc[DMR_LC_BYTES];
	dmr_target_t tx_target_used;
	uint8_t headers_left;
	uint8_t voice_index;
	uint32_t queued;
	uint32_t started;
	uint8_t queue_cap;	// the modem's free queue space right after tx_begin
	bool stop_req;
	bool tot_hit;
	uint8_t tail_holds;		// superframe boundaries passed with the source's tail still to send (voice_source_t.busy)
	bool tail_read;		// the source had a tail after the release: read to the over's end (silence after a final tone)
	bool ceased;		// the reverse channel stopped this over (rc_heard)
	uint32_t rc_cease_ms;	// the last cease heard, | 1 (0: none)
	uint8_t stage[DMR_AMBE_FRAMES_PER_BURST][DMR_AMBE_FRAME_BYTES];
	uint8_t stage_n;
	// At the release, the frames the encoder already had (said before it), for what remains of the superframe
	uint8_t tail[5 * DMR_AMBE_FRAMES_PER_BURST][DMR_AMBE_FRAME_BYTES];
	uint8_t tail_n, tail_at;
	uint32_t tx_since;	// PTT handling start (access wait and time-out)
	uint32_t deadline;
	uint32_t wake_sent_ms;
	uint8_t wake_tries;
	bool wake_listening;	// wake_listen_fn was last told true
	bool slot_waiting;	// an aligned key-up is held for the modem's slot_verified, since slot_wait_ms
	uint32_t slot_wait_ms;
	bool rewoken;		// this key-up woke the repeater again after a voice start the modem gave up (tx_rewake)
	bool tx_listening;	// this over hears the repeater between its bursts (the modem's tx_listen)
	uint32_t tx_heard_ms;	// listening: the repeater's last burst heard during the over, or the over's first burst
	bool drop_wait;		// the repeater dropped under our over: drain before re-waking or reporting failure
	bool rpt_bursts;	// this channel's modem reports the repeater's bursts (BS sync), not only its slot numbers
	bool rx_echo;		// the call heard (RXC_OTHER) is our own over echoed by the repeater (own_echo)
	uint32_t permit_ms;	// the talk permit hold's start (TX_PERMIT)
	bool permit_done;	// this PTT press had its hold
	uint32_t tx_slot_ms;	// last TX slot started, before the modem FIFO drains any further
	uint32_t tx_end_ms;	// the last voice call of ours ended (DMR_CALL_OWN_ECHO_MS)
	bool tx_end_seen;
	uint32_t air_end_ms;	// any transmission of ours last ended (rx_settled_at_key)
	bool air_end_seen;
	bool key_listened;	// the board kept receiving from this key-up on (dmr_call_key_listening)
	uint32_t tx_progress_ms;	// the modem last took a burst (queued or started): none for long and it has stalled
	// talker alias (and GPS Info) in alternate superframes
	uint8_t tx_ta[DMR_TA_LC_MAX + 1][DMR_LC_BYTES];	// the alias LCs, then our GPS Info
	uint8_t tx_ta_n;	// LCs in the rotation (alias and GPS)
	uint8_t tx_gps_at;	// tx_ta index of the GPS Info, 0xFF none
	uint32_t tx_sf;		// superframes started in this transmission (never saturates: tx_superframe_lc)
#if CONFIG_DMR_AES
	bool tx_pi;		// a PI header still to send (tx_crypt_alg)
	bool tx_crypt;		// this over is encrypted with tx_mi
	uint32_t tx_mi;
	uint32_t tx_crypt_n;	// voice bursts queued in this over
#endif
	uint8_t tx_emb_cur;	// what the modem spreads now: 0 the voice LC, 1 + n rotation LC n
	bool tx_gps_set;	// dmr_call_set_tx_gps
	dmr_gps_t tx_gps;

	// reply window
	dmr_target_t reply;
	uint32_t reply_until;
	bool reply_set;

	// data (dmr_call_data_tx): the list being sent, and where received data bursts go
	dmr_data_source_t data;
	bool data_active;	// a list is being sent or its repeater woken (TX_WAKE / TX_WAKE_LISTEN / TX_DATA*)
	bool data_staged;	// data_stage taken from the list but not queued yet
	dmr_tx_burst_t data_stage;
	dmr_data_rx_fn data_rx;
	void *data_rx_ctx;
	dmr_rx_tap_fn rx_tap;
	void *rx_tap_ctx;
	rx_seen_t lc_seen;	// listen.accept_bad_crc: LCs that failed their check lately
} s;
#if CONFIG_SFR
// SFR user, dual-path RX: voice bursts taken but not played yet, oldest first (play order; s.vq_n of them). A burst waits
// while one of its frames failed the FEC and the other copy may still fix it. CPU only, so in the board's CPU RAM
static struct {
	dmr_burst_t b;
	uint32_t ms, slot;	// arrival, the modem's slot counter
	uint8_t bad;		// bit f: frame f failed the FEC
	bool wait;		// the other copy hasn't come yet
} vq[SFR_DUALPATH_DEPTH] RFOUNDRY_CPU_RAM;
#endif

// --- RX trace: one entry per burst event, packed into lines for the debug link's log ---
//
//   crx @<slot> <entry> <entry> ...
//   entry = <burst><ts><what>[<frames concealed before it>][/<slots since the previous entry>]
//   burst: A-F voice; data by type (never A-F): P PI header, H voice LC header, T terminator, K CSBK, M MBC header,
//          N MBC continuation, U data header, R rate 1/2, S rate 3/4, W rate 1, I idle, X other; L voice lost (event)
//   what:  p played, d repeat dropped, e not played (privacy, no key), x other CC, s other slot, o call not played
//          (filters), n no call yet (late entry waiting), t ignored while transmitting, h call (re)started from it,
//          k ended the call, - nothing to do
// The driver side logs the same entries ("drx", platform/cortexm/hrc/dmr_glue.c), so the two can be diffed.

#if DMR_RX_TRACE
#define TRACE_PER_LINE	10
#define TRACE_IDLE_MS	300	// flush a part line after this long without a burst

static struct {
	bool off;
	char line[72];
	uint8_t len, n;
	uint32_t last_slot, last_ms;
	char what;		// for the event being handled
	uint16_t lost;
} tr;

static void tr_put(char c)
{
	if (tr.len < sizeof(tr.line) - 1)
		tr.line[tr.len++] = c;
}

static void tr_put_u(uint32_t v)
{
	char t[10];
	int n = 0;

	do {
		t[n++] = (char)('0' + v % 10);
		v /= 10;
	} while (v && n < 10);
	while (n)
		tr_put(t[--n]);
}

static void tr_flush(void)
{
	if (tr.n) {
		tr.line[tr.len] = '\0';
		dlog("%s", tr.line);
	}
	tr.n = 0;
	tr.len = 0;
}

static void tr_begin(void)
{
	tr.what = '-';
	tr.lost = 0;
}

static void tr_add(char burst, int8_t ts, uint32_t slot, uint32_t now)
{
	if (tr.off)
		return;
	if (tr.n == 0) {
		tr.len = 0;
		tr_put('c');
		tr_put('r');
		tr_put('x');
		tr_put(' ');
		tr_put('@');
		tr_put_u(slot);
	}
	tr_put(' ');
	tr_put(burst);
	tr_put((char)('0' + (ts >= 0 && ts <= 2 ? ts : 9)));
	tr_put(tr.what);
	if (tr.lost)
		tr_put_u(tr.lost);
	if (tr.n) {
		tr_put('/');
		tr_put_u(slot - tr.last_slot);
	}
	tr.last_slot = slot;
	tr.last_ms = now;
	if (++tr.n >= TRACE_PER_LINE)
		tr_flush();
}

static char tr_burst(const dmr_burst_t *b)
{
	static const char data[11] = { 'P', 'H', 'T', 'K', 'M', 'N', 'U', 'R', 'S', 'I', 'W' };

	if (b->kind == DMR_BURST_VOICE)
		return (char)('A' + b->voice_index % 6);
	return b->kind < sizeof(data) ? data[b->kind] : 'X';
}

// TX trace: each data list (no PTT), so that an unattended transmission shows in the log among the RX lines. Logged
// even with the RX trace off: there are few of them
//   ctx <tag> n<bursts>          given to the stack (its repeater wake-up comes first when needed)
//   ctx <tag> end <err> <ms>     off the air (err: dmr_tx_error_t, 0 sent whole) after ms
static void tr_tx(const char *tag, bool end, uint32_t a, uint32_t b)
{
	tr_flush();
	if (end)
		dlog("ctx %s end %u %u", tag != NULL ? tag : "data", (unsigned)a, (unsigned)b);
	else
		dlog("ctx %s n%u", tag != NULL ? tag : "data", (unsigned)a);
}

#define TR_WHAT(c)	(tr.what = (c))
#define TR_LOST(n)	(tr.lost = (uint16_t)(tr.lost + (n)))
#define TR_TX(tag, end, a, b)	tr_tx(tag, end, a, b)
#else
#define TR_WHAT(c)	((void)(c))
#define TR_LOST(n)	((void)(n))
#define TR_TX(tag, end, a, b)	((void)(tag), (void)(end), (void)(a), (void)(b))
#endif

void dmr_call_set_rx_trace(bool on)
{
#if DMR_RX_TRACE
	tr.off = !on;
	if (!on)
		tr.n = 0;
#else
	(void)on;
#endif
}

static bool elapsed(uint32_t now, uint32_t since, bool valid, uint32_t ms)
{
	return !valid || (uint32_t)(now - since) >= ms;
}

static bool before(uint32_t now, uint32_t deadline)
{
	return (int32_t)(now - deadline) < 0;
}

static bool same_target(dmr_target_t a, dmr_target_t b)
{
	return a.id == b.id && a.private_call == b.private_call;
}

static uint16_t fade_ms(void)
{
	return s.cfg.fade_ms ? s.cfg.fade_ms : DMR_CALL_FADE_MS;
}

static uint8_t reply_window_s(bool private_call)
{
	return private_call && s.cfg.reply_window_private_s ? s.cfg.reply_window_private_s : s.cfg.reply_window_s;
}

static bool reply_running(uint32_t now)
{
	return s.reply_set && reply_window_s(s.reply.private_call) && before(now, s.reply_until) &&
		!same_target(s.reply, s.cfg.talk_target);
}

static dmr_target_t effective_target(uint32_t now)
{
	return reply_running(now) ? s.reply : s.cfg.talk_target;
}

static void set_reply(dmr_target_t t, uint32_t now)
{
	uint8_t w = reply_window_s(t.private_call);

	if (!w)
		return;
	s.reply = t;
	s.reply_until = now + (uint32_t)w * 1000u;
	s.reply_set = true;
	s.dirty = true;
}

static bool sfr_user(void)
{
	return CONFIG_SFR && s.cfg.sfr_user && !s.cfg.rmo;
}

// SFR user hearing both copies (first arrival or dual-path RX), and dual-path RX. A modem that decodes only one of the
// copies plays the one it found: waiting for the repeat would leave the call silent where the talker is in range
static bool sfr_both(void)
{
	return sfr_user() && (s.cfg.sfr_rx != DMR_SFR_RX_REPEATER || s.modem->rx_one_copy);
}

#if CONFIG_SFR
// A voice burst already played from the other copy. With one copy, a jump on the call's own slot is a gap
static bool sfr_voice_dup(uint8_t index, bool other_slot, uint32_t now)
{
	if (!sfr_both() || sfrDedupVoice(&s.sfr_dd, index % 6, now))
		return false;
	if (other_slot || !s.modem->rx_one_copy)
		return true;
	sfrDedupReset(&s.sfr_dd);
	(void)sfrDedupVoice(&s.sfr_dd, index % 6, now);
	return false;
}

static bool sfr_dualpath_rx(void)
{
	return sfr_user() && s.cfg.sfr_rx == DMR_SFR_RX_DUALPATH && !s.modem->rx_one_copy;	// no second copy to wait for
}
#endif

// Burst A has no color code on air (voice sync where B-F have the EMB): whatever CC the modem gives it is not the
// burst's (0x52 at A's report has held a junk one on the bench). Nor is that of a B-F whose EMB failed its check
// (crc_ok): its CC is noise, while its voice frames carry their own FEC
static bool cc_known(const dmr_burst_t *b)
{
	return !(b->kind == DMR_BURST_VOICE && (b->voice_index % 6 == 0 || !b->crc_ok));
}

// The slot number is known through a repeater (CACH), from TDMA direct mode sync, or for that superframe's
// follow-on voice bursts whose slot timing came from its sync
static bool ts_known(const dmr_burst_t *b)
{
	return b->ts != 0 &&
	       (s.cfg.rmo || b->sync == DMR_SYNC_BS || b->sync == DMR_SYNC_TS1 || b->sync == DMR_SYNC_TS2 ||
		(b->kind == DMR_BURST_VOICE && b->sync == DMR_SYNC_NONE &&
		 !elapsed(s.now, s.slots_ms, s.slots_seen, 6 * VOICE_PERIOD_MS)));
}

// A PI header heard with no call open that serves this burst's call: not on the other slot (a slot only guessed is no
// proof), unless both count, as for an SFR user, who hears one call on both. A terminator never asks for both: the last
// over's, repeated, would drop the next one's header
static bool pi_pending_on(const dmr_burst_t *b, bool both)
{
	return s.pi_pending && (both || s.pi_pending_ts == 0 || b->ts == s.pi_pending_ts || !ts_known(b));
}

// A burst of the talker's own copy, not the repeat. TS framing: the slot is in the sync, and the modem numbers the
// bursts without one (voice B-F) from it. BS framing: the talker's bursts carry MS sync. MS framing: the copies look
// alike, and the call stays on the slot of the copy heard first
static bool sfr_direct(const dmr_burst_t *b)
{
	switch (s.cfg.rx_sync) {
	case DMR_SYNC_TS1:
	case DMR_SYNC_TS2:
		return b->sync == s.cfg.tx_sync || (b->ts != 0 && b->ts == (int8_t)s.cfg.ts);
	case DMR_SYNC_BS:
		return b->sync == DMR_SYNC_MS;
	default:
		return false;
	}
}

// DMO start timing. An SFR user keys in step with the repeater's slots (the sync told their numbers) when they were
// heard lately, else on its own clock: an aligned start with no slot numbers to go by would wait for a slot that never
// comes and be refused. Everyone else: in step with a station heard within align_ms
static dmr_timing_t dmo_timing(uint32_t now, uint32_t align_ms)
{
	if (sfr_user())
		return elapsed(now, s.slot_rx_ms, s.slot_rx_seen, DMR_CALL_ALIGN_MS) ? DMR_TIMING_OWN : DMR_TIMING_ALIGNED;
	return elapsed(now, s.last_activity_ms, s.activity_seen, align_ms) ? DMR_TIMING_OWN : DMR_TIMING_ALIGNED;
}

static uint8_t tx_sync(void)
{
	return sfr_user() ? s.cfg.tx_sync : (uint8_t)DMR_SYNC_NONE;
}

static bool tx_listen_on = DMR_CALL_TX_LISTEN;

void dmr_call_set_tx_listen(bool on)
{
	tx_listen_on = on;
}

static bool transmitting(void)
{
	return s.tx == TX_WAKE || s.tx == TX_ON || s.tx == TX_END || s.tx == TX_DATA || s.tx == TX_DATA_END;
}

// Keyed, nothing on the air yet: the wake-up queued, or a voice start waiting for its slot
static bool tx_waiting(void)
{
	return s.tx == TX_WAKE || (s.tx == TX_ON && s.started == 0);
}

// --- Modem event callback (producer) ---

static void on_event(const dmr_event_t *ev, void *ctx)
{
	(void)ctx;
	if (ev->kind == DMR_EV_SLOT_TICK) {
		int8_t ts = ev->ts;

		// Another color code's CACHs are another repeater's: they don't make ours up
		if ((ts == 1 || ts == 2) && tick_ts != 0 && ts != tick_ts && !(ev->flags & DMR_TICK_CC_OTHER)) {
			if (tick_alt < 255)
				tick_alt++;
		} else {
			tick_alt = 0;
		}
		tick_ts = ts;
		tick_ring[(tick_count + 1u) % TICK_RING] = (uint8_t)((uint8_t)(ts & 3) | (uint8_t)(ev->flags << 2));
		__atomic_store_n(&tick_count, tick_count + 1, __ATOMIC_RELEASE);
		return;
	}
	if (ev->kind == DMR_EV_SHORT_LC) {
		if (dmrShortLcCrc8(ev->arg) == ev->flags) {
			__atomic_store_n(&slc_last, ev->arg & 0x0FFFFFFFu, __ATOMIC_RELAXED);
			__atomic_store_n(&slc_good, slc_good + 1, __ATOMIC_RELEASE);
		} else {
			__atomic_store_n(&slc_bad, slc_bad + 1, __ATOMIC_RELAXED);
		}
		return;
	}

	uint8_t head = evq_head;
	uint8_t tail = __atomic_load_n(&evq_tail, __ATOMIC_ACQUIRE);

	if ((uint8_t)(head - tail) >= DMR_CALL_EVQ_DEPTH) {
		evq_drops++;
		return;
	}
	evq_item_t *it = &evq[head & (DMR_CALL_EVQ_DEPTH - 1)];

	it->kind = ev->kind;
	it->ts = ev->ts;
	it->arg = ev->arg | (ev->kind == DMR_EV_RC ? (uint32_t)ev->flags << 16 : 0u);
	it->has_burst = ev->kind == DMR_EV_BURST_RX && ev->burst != NULL;
	if (it->has_burst)
		it->burst = *ev->burst;
	__atomic_store_n(&evq_head, (uint8_t)(head + 1), __ATOMIC_RELEASE);
	// The end of a transmission: the receiver goes back at the next poll, and a reply can start 30 ms after the last
	// burst. Queued first, so the poll the wake brings sees it
	if ((ev->kind == DMR_EV_TX_DONE || ev->kind == DMR_EV_TX_REJECTED) && wake_fn != NULL)
		wake_fn();
}

static void evq_reset(void)
{
	evq_head = evq_tail = 0;
	tick_alt = 0;
	tick_ts = 0;
}

// --- RX side ---

static void sink_lost(uint8_t frames)
{
	stats.rx_lost_frames += frames;
	TR_LOST(frames);
	if (s.sink && s.sink->lost)
		while (frames--)
			s.sink->lost(s.sink->ctx);
}

static void le_reset(void)
{
	s.le_active = false;
	s.le_pair = false;
	s.le_held = false;
}

bool dmr_call_talks_to_group(uint32_t tg)
{
	return (!s.cfg.talk_target.private_call && tg == s.cfg.talk_target.id) ||
		(s.cfg.listen.base_group != 0 && tg == s.cfg.listen.base_group);
}

static bool group_listened(uint32_t tg, uint32_t now)
{
	const dmr_listen_filter_t *f = &s.cfg.listen;

	if (f->hear_all || tg == DMR_ID_ALL_CALL || dmr_call_talks_to_group(tg))
		return true;
	if (reply_running(now) && !s.reply.private_call && tg == s.reply.id)
		return true;
	for (uint16_t i = 0; f->groups && i < f->group_count; i++)
		if (f->groups[i] == tg)
			return true;
	return f->group_ok && f->group_ok(tg, f->group_ctx);
}

// Our own call echoed by the repeater, which trails our terminator by a few bursts, or replays an over it heard while
// down once a wake-up in the same key-up starts it. Later, with no key-up, our ID as the source is a parrot or test
// service playing the call back, or a clone of the ID, and plays like any other (#294). Only a repeater (or a single
// frequency repeater) echoes us: on plain simplex only the key-up counts, as a hotspot's parrot can answer within the
// window. The window closes once the echo's terminator ends it (rx_burst): a call from our ID after that is a new one
static bool own_echo_open(uint32_t now)
{
	return s.tx != TX_NONE ||
	       ((s.cfg.rmo || sfr_user()) && !elapsed(now, s.tx_end_ms, s.tx_end_seen, DMR_CALL_OWN_ECHO_MS));
}

static bool own_echo(const dmr_lc_t *l, uint32_t now)
{
	return l->src == s.cfg.own_id && own_echo_open(now);
}

static bool rx_accept(const dmr_lc_t *l, uint32_t now)
{
	if (s.cfg.listen.none || own_echo(l, now))
		return false;
	if (l->flco == DMR_FLCO_GROUP_VOICE)
		return group_listened(l->dst, now);
	return l->dst == s.cfg.own_id || l->dst == DMR_ID_ALL_CALL || s.cfg.listen.hear_all;
}

static void dual_flush(void);

static void rx_end(uint32_t now)
{
	if (s.rx == RXC_NONE)
		return;
	if (s.rx == RXC_PLAY) {
		dual_flush();
		if (s.sink && s.sink->end)
			s.sink->end(s.sink->ctx);
		s.view.last_heard = s.view.caller;
		s.view.last_heard_ms = now;
		dmr_target_t t = { .id = s.view.caller.group ? s.view.caller.dst : s.view.caller.src,
				   .private_call = !s.view.caller.group };
		if (s.view.caller.group || s.view.caller.to_us)
			set_reply(t, now);
	}
	s.last_call_end_ms = now;
	s.call_end_seen = true;
	s.rx_cut = true;
	s.rx_sync_cut = false;
	s.rx = RXC_NONE;
	s.rx_presumed = false;
	s.have_index = false;
	le_reset();
	s.dirty = true;
}

// The call that faded or lost its sync a moment ago, back with its own LC: one call with a hole in it, not two (a
// terminator did end it). By late entry after either end; by its headers only after the modem lost the channel before
// any voice (a receiver restart at the call's start), as headers after a fade or a lost terminator are the same
// talker's next over. A burst with no slot number (ts 0) matches either slot, both ways: a receiver resynchronizing
// (reports out of step) numbers no slot. An SFR user hears one call on both. Only the books: it plays as any call does
static bool rx_resuming(const uint8_t lc[DMR_LC_BYTES], const dmr_burst_t *b, uint32_t now)
{
	return s.rx_cut && !elapsed(now, s.last_call_end_ms, s.call_end_seen, DMR_CALL_RESUME_MS) &&
	       (b->ts == s.call_ts || s.call_ts == 0 || b->ts == 0 || sfr_user()) &&
	       memcmp(lc, s.call_lc, DMR_LC_BYTES) == 0 &&
	       (!s.term_seen || elapsed(now, s.term_ms, true, DMR_CALL_RESUME_MS) ||
		memcmp(lc, s.term_lc, DMR_LC_BYTES) != 0);
}

// Two LCs of one call to one target: what differs is the talker or the service options
static bool same_dst(const uint8_t a[DMR_LC_BYTES], const uint8_t b[DMR_LC_BYTES])
{
	return ((a[0] ^ b[0]) & 0x3F) == 0 && memcmp(a + 3, b + 3, 3) == 0;
}

// An LC to lc's target that failed its checksum still says the call is encrypted: a muted over beats noise
static bool bad_lc_privacy(const dmr_burst_t *b, uint8_t lc[DMR_LC_BYTES])
{
	if (!b->lc_bad || !(b->lc[2] & DMR_SVC_PRIVACY) || !same_dst(b->lc, lc))
		return false;
	lc[2] |= DMR_SVC_PRIVACY;
	return true;
}

// On a channel granted to one call (dmr_call_expect)
static bool expected(void)
{
#if CONFIG_DMR_TRUNK
	return s.expect;
#else
	return false;
#endif
}

// Whose voice this is when no LC says so: the call that faded a moment ago (its LC can stay unreadable for seconds on
// a weak signal), or the call this channel was granted to. Its own LC settles it as soon as one is read (rx_lc). Not
// right after a terminator, whose call's last bursts can be reported behind it
static bool rx_presume(uint8_t lc[DMR_LC_BYTES], const dmr_burst_t *b, uint32_t now)
{
	if (s.term_seen && !elapsed(now, s.term_ms, true, fade_ms()))
		return false;
	// Nor while the voice may be our own over coming back, or after a PI header: the call it begins is encrypted
	if (own_echo_open(now) || (pi_pending_on(b, sfr_user()) && !elapsed(now, s.pi_pending_ms, true, DMR_CALL_RESUME_MS)))
		return false;
	// Through a repeater a burst with no slot number may be the other slot's call
	if (s.cfg.rmo && !(ts_known(b) && b->ts == s.cfg.ts))
		return false;
#if CONFIG_DMR_TRUNK
	// A grant doesn't say whether the call is encrypted, its LC does: a target last heard in the clear plays at once,
	// one last heard encrypted waits for an LC, any other for its first superframe's LC
	bool known = same_dst(s.expect_lc, s.call_lc);
	if (s.expect && (known ? !(s.call_lc[2] & DMR_SVC_PRIVACY) : s.expect_f)) {
		memcpy(lc, s.expect_lc, DMR_LC_BYTES);
		return true;
	}
#endif
	memcpy(lc, s.call_lc, DMR_LC_BYTES);
	if (s.cfg.listen.any_cc && !s.rx_cc_known)
		return false;
	return !s.rx_left && (!s.cfg.listen.both_ts || ts_known(b)) && cc_known(b) && b->cc == s.view.rx_cc &&
	       rx_resuming(lc, b, now);
}

// The call's physical slot (other_slot): from the call's voice bursts, through a repeater only from numbered ones. There
// a burst with no slot number yet (the TC not locked after a receiver restart) may be the other slot's, and one such
// burst, carrying this call's LC, set the phase there: the call's own bursts were dropped until it faded (bench, a slot
// change). The call's slot label only from a burst whose slot is known (a direct mode label can be a guess)
static void phase_note(const dmr_burst_t *b, uint32_t slot)
{
	if (s.rx == RXC_NONE || slot == 0 || (s.cfg.rmo && !ts_known(b)))
		return;
	s.phase_slot = slot;
	if (sfr_user() && (b->ts != 0 || b->voice_index % 6 == 0)) {	// the copy heard, whichever its header came on
		s.call_ts = b->ts;
		s.call_direct = sfr_direct(b);
	}
	if (s.call_ts == 0 && ts_known(b))
		s.call_ts = b->ts;
}

// The emergency option from an embedded LC counts once a second embedded LC agrees, one superframe later: its 5-bit
// checksum lets a corrupted LC through now and then (issue 1652), and a false emergency alert is loud
static void emg_confirm(void)
{
	if (!s.emg_wait)
		return;
	s.emg_wait = false;
	s.view.caller.emergency = true;
	stats.rx_emergency_calls++;
	s.dirty = true;
}

// The PI header of an over that ended: the next one has its own
static void rx_pi_drop(void)
{
	dmr_caller_t *c = &s.view.caller;

	c->pi_header = false;
	c->pi_alg = c->pi_key = 0;
	c->pi_mi = 0;
#if CONFIG_DMR_AES
	s.crypt_have = false;
#endif
}

// A voice LC (header, or embedded) for our slot: a new call, or a new talker on the call being heard
static void rx_lc(const uint8_t lc[DMR_LC_BYTES], const dmr_burst_t *b, bool late, uint32_t now)
{
	dmr_lc_t l;

	if (!dmr_lc_is_voice(lc))
		return;
	if (s.rx != RXC_NONE && memcmp(lc, s.call_lc, DMR_LC_BYTES) == 0) {
		s.rx_presumed = false;
		emg_confirm();	// the embedded LC that agrees, or a header, which counts at once
		return;
	}
	dmr_lc_unpack(lc, &l);
	if (s.rx != RXC_NONE && s.rx_presumed && !expected()) {
		// Taken for the faded call, and somebody else's: that one stays ended
		stats.rx_calls_resumed -= s.rx_resumed;
		rx_end(now);
		s.rx_cut = false;
	}

	bool continuing = s.rx != RXC_NONE;
	bool new_talker = !continuing || l.src != s.view.caller.src;
	s.rx_left &= continuing;
	bool resumed = !continuing && (late || s.rx_sync_cut) && rx_resuming(lc, b, now);
	// The LC of a call opened without one: it plays on, unless this one is to somebody else
	bool settled = s.rx_presumed && s.rx == RXC_PLAY && same_dst(lc, s.call_lc) && rx_accept(&l, now);

	s.rx_presumed = false;
#if CONFIG_DMR_TRUNK
	if (s.expect && same_dst(lc, s.expect_lc))
		memcpy(s.expect_lc, lc, DMR_LC_BYTES);
#endif
	if (s.rx == RXC_PLAY && !settled) {
		dual_flush();
		if (s.sink && s.sink->end)
			s.sink->end(s.sink->ctx);
	}

	// The next over, the terminator before it missed: only by its header, as an embedded LC can be a corrupted one. With
	// no voice since a PI header, that one is this over's (its first LC header missed)
	bool next_over = continuing && !late && s.rx_voice_heard && memcmp(lc, s.call_lc, DMR_LC_BYTES) != 0;

	memcpy(s.call_lc, lc, DMR_LC_BYTES);
	s.call_ts = b->ts;
	s.last_rx_ms = now;
	if (!continuing) {
		s.term_seen &= late;	// a header after a terminator begins the next over
		s.call_direct = sfr_direct(b);
		s.rx_resumed = resumed;
		s.rx_voice_heard = false;
		s.phase_slot = 0;
	}
	if (new_talker) {
		dmr_ta_reset(&s.ta);
		s.view.caller.gps_valid = false;
	}

	dmr_caller_t *c = &s.view.caller;
	c->src = l.src;
	c->dst = l.dst;
	c->group = l.flco == DMR_FLCO_GROUP_VOICE;
	c->to_us = !c->group && l.dst == s.cfg.own_id;
	c->fid = l.fid;
	c->svc = l.svc;
	bool was_encrypted = continuing && !next_over && c->encrypted;

	// (a call opened without its LC was only taken for encrypted: its own LC or a PI header says)
	c->encrypted = (l.svc & DMR_SVC_PRIVACY) != 0 || (was_encrypted && (!settled || c->pi_header));
	// From a header (FEC and CRC), at once; from an embedded LC, once the next one agrees
	s.emg_wait = late && (l.svc & DMR_SVC_EMERGENCY) != 0;
	c->emergency = !late && (l.svc & DMR_SVC_EMERGENCY) != 0;
	c->late_entry = late;
	memcpy(c->alias, s.ta.text, sizeof(c->alias));
	c->alias_complete = s.ta.complete;
	// A resumed call keeps its PI header: the talker sends one per over, and the keystream runs on from it
	if (next_over || (!continuing && !resumed))
		rx_pi_drop();
	if (!continuing) {
		// Only to a call whose LC says it is encrypted: a stray PI header must not send a clear call through the hook
		// A late entry can take two superframes to find its LC. No longer: the header could be another over's
		// A resumed call that has this header already counts from when it was first heard
		if (pi_pending_on(b, sfr_user()) && (l.svc & DMR_SVC_PRIVACY) != 0 &&
		    !(resumed && c->pi_header && c->pi_mi == s.pi_pending_mi) &&
		    !elapsed(now, s.pi_pending_ms, true, fade_ms() + (late ? 12 * VOICE_PERIOD_MS : 0))) {
			c->pi_header = true;	// heard just before the call was acquired
			c->pi_alg = s.pi_pending_alg;
			c->pi_key = s.pi_pending_key;
			c->pi_mi = s.pi_pending_mi;
#if CONFIG_DMR_AES
			s.crypt_pi_ms = s.pi_pending_ms;
			s.crypt_pi_slot = s.pi_pending_slot;
			s.crypt_have = false;
#endif
			c->encrypted = true;
		}
#if CONFIG_SFR
		sfrDedupReset(&s.sfr_dd);
#endif
		if (resumed) {
			stats.rx_calls_resumed++;
		} else {
			s.view.call_start_ms = now;
			stats.rx_calls++;
			if (late)
				stats.rx_late_entries++;
			if (!c->group)
				stats.rx_private_calls++;
			if (c->emergency)
				stats.rx_emergency_calls++;
			if (c->encrypted)
				stats.rx_encrypted_calls++;
		}
	} else if (c->encrypted && !was_encrypted) {
		stats.rx_encrypted_calls++;
	}
	s.pi_pending = false;
	// The call's color code and slot as far as this burst tells them; rx_burst fills in the rest from the next ones
	s.rx_cc_known = cc_known(b);
	s.view.rx_cc = s.rx_cc_known ? b->cc : s.cfg.cc;
	s.view.rx_ts = ts_known(b) ? (uint8_t)b->ts : 0;

	s.rx = rx_accept(&l, now) ? RXC_PLAY : RXC_OTHER;
	s.rx_echo = s.rx == RXC_OTHER && own_echo(&l, now);
	if (s.rx == RXC_PLAY && !continuing && !resumed)
		stats.rx_calls_played++;
	if (s.rx == RXC_PLAY && !settled && s.sink && s.sink->begin)
		s.sink->begin(c, s.sink->ctx);
	le_reset();
	s.dirty = true;
}

// The terminator of a call opened without its LC says who talked: the call ends under that name
static void rx_named(const uint8_t lc[DMR_LC_BYTES], const dmr_lc_t *l)
{
	dmr_caller_t *c = &s.view.caller;

	memcpy(s.call_lc, lc, DMR_LC_BYTES);
	if (l->src != c->src) {
		dmr_ta_reset(&s.ta);
		memcpy(c->alias, s.ta.text, sizeof(c->alias));
		c->alias_complete = false;
		c->gps_valid = false;
	}
	c->src = l->src;
	c->svc = l->svc;
	if ((l->svc & DMR_SVC_PRIVACY) && !c->encrypted) {
		c->encrypted = true;
		stats.rx_encrypted_calls++;
	}
	c->emergency = (l->svc & DMR_SVC_EMERGENCY) != 0;
}

// The listen rules changed with the RF unchanged (a scan stop on another channel of the same frequency, color code and
// slot, a new talk target): a call being heard as not ours may be ours now. A call already playing keeps playing
static void rx_recheck(uint32_t now)
{
	dmr_lc_t l;

	dmr_lc_unpack(s.call_lc, &l);
	if (!rx_accept(&l, now))
		return;
	s.rx = RXC_PLAY;
	stats.rx_calls_played++;
	if (s.sink && s.sink->begin)
		s.sink->begin(&s.view.caller, s.sink->ctx);
	s.dirty = true;
}

#if CONFIG_DMR_AES
// The burst number (from burst A of superframe 0, the one after the PI header) of burst i about to play: the next one
// with that index, plus whole superframes when the slot counter (2 slots a burst) or the time (60 ms a burst) says some
// went by unheard. The first burst after the PI header is placed by its distance from it, to the nearest burst with its
// index (a late entry starts a superframe or two in): by the slot counter up to a superframe, whenever the task gets to
// the burst (one held up for 240 ms isn't a superframe in), and by the time past that. A receiver restarted after 13
// quiet slots has no slot interrupts until it finds the sync again, and the counter stands still
static void crypt_advance(uint8_t i, uint32_t now, uint32_t slot)
{
	int32_t est;
	uint32_t n;

	if (!s.crypt_have) {
		uint32_t gap = slot - s.crypt_pi_slot;
		bool by_slot = slot != 0 && s.crypt_pi_slot != 0 && gap <= SUPERFRAME_SLOTS;

		est = (int32_t)(by_slot ? gap / 2 : (now - s.crypt_pi_ms) / VOICE_PERIOD_MS) - 1;
		n = i;
		while ((int32_t)n + 3 <= est)
			n += 6;
	} else {
		uint8_t d = (uint8_t)((i + 6 - s.crypt_n % 6) % 6);

		if (d == 0)
			d = 6;	// the same index again and not a repeat: a whole superframe went by
		// Unsigned: a slot counter that restarted gives a huge difference. Past the resume window it is not a gap
		// in this call, so the time decides
		uint32_t gap = slot - s.last_voice_slot;

		est = slot != 0 && s.last_voice_slot != 0 && gap <= 2u * (DMR_CALL_RESUME_MS / VOICE_PERIOD_MS + 6u)
			? (int32_t)(gap / 2)
			: (int32_t)((now - s.last_voice_ms + VOICE_PERIOD_MS / 2) / VOICE_PERIOD_MS);
		n = s.crypt_n + d;
		while ((int32_t)(n - s.crypt_n) + 3 <= est)
			n += 6;
	}
	s.crypt_n = n;
	s.crypt_have = true;
}

static bool crypt_rx(uint8_t v[DMR_VOICE_BYTES], uint8_t i)
{
	const dmr_caller_t *c = &s.view.caller;
	struct dmr_crypt_pos pos = { .alg = c->pi_alg, .key_id = c->pi_key, .mi = c->pi_mi,
				     .superframe = s.crypt_n / 6, .voice_index = i };

	return s.cfg.crypt(v, &pos, false, s.cfg.crypt_ctx);
}
#endif

// slot: the modem's slot counter for the burst (0 = none). Bursts may arrive in batches, so a repeat is told by the
// burst index and the slot counter, never by arrival time (that is only the fallback for a modem without a counter)
static void rx_play(const dmr_burst_t *b, uint32_t now, uint32_t slot)
{
	uint8_t i = b->voice_index % 6;

	if (s.have_index) {
		uint8_t missing = (uint8_t)((i + 6 - s.next_index) % 6);

		if (missing == 5) {
			// The index of the burst just played (or just concealed for a voice-lost report): the same burst
			// again unless a whole superframe went by
			bool repeat = slot != 0 && s.last_voice_slot != 0
				? (uint32_t)(slot - s.last_voice_slot) < SUPERFRAME_SLOTS
				: (uint32_t)(now - s.last_voice_ms) < DUPLICATE_MS;

			if (repeat) {
				stats.rx_dup_dropped++;
				TR_WHAT('d');
				return;
			}
		}
		sink_lost((uint8_t)(missing * DMR_AMBE_FRAMES_PER_BURST));
	}
#if CONFIG_DMR_AES
	if (s.view.caller.pi_header)
		crypt_advance(i, now, slot);
#endif
	s.next_index = (uint8_t)((i + 1) % 6);
	s.have_index = true;
	s.last_voice_ms = now;
	s.last_voice_slot = slot;

	// Not the EMB PI bit: that is the pre-emption and power control indicator (a reverse channel), not privacy
	bool enc = (s.view.caller.svc & DMR_SVC_PRIVACY) || s.view.caller.pi_header;

	if (enc && !s.view.caller.encrypted) {
		s.view.caller.encrypted = true;
		stats.rx_encrypted_calls++;
		s.dirty = true;
	}
	uint8_t v[DMR_VOICE_BYTES];
	bool pi = s.view.caller.pi_header;

	memcpy(v, b->payload, DMR_VOICE_BYTES);
	// A PI header: an MI-based scheme (docs/spec/gotchas.md 6.4) the static key hook can't undo, the crypt hook may.
	// No key: never play the scrambled voice
#if CONFIG_DMR_AES
	bool drop = pi ? !s.cfg.crypt || !crypt_rx(v, i) : !s.cfg.privacy;
#else
	bool drop = pi || !s.cfg.privacy;
#endif
	if (enc && drop) {
		stats.rx_enc_dropped++;
		TR_WHAT('e');
		sink_lost(DMR_AMBE_FRAMES_PER_BURST);
		return;
	}
	if (enc && !pi)
		s.cfg.privacy(v, i, false, s.cfg.privacy_ctx);
	stats.rx_voice_bursts++;
	TR_WHAT('p');
	if (s.sink && s.sink->frame)
		for (int f = 0; f < DMR_AMBE_FRAMES_PER_BURST; f++)
			s.sink->frame(&v[f * DMR_AMBE_FRAME_BYTES], s.sink->ctx);
}

#if CONFIG_SFR
// Bit f set: frame f of a voice burst failed the FEC (its C0 word, the one the vocoder can't do without)
static uint8_t frames_bad(const uint8_t v[DMR_VOICE_BYTES])
{
	uint8_t bits[AMBE_PARAM_BITS];
	uint8_t bad = 0;

	for (int f = 0; f < DMR_AMBE_FRAMES_PER_BURST; f++) {
		ambe_fec_result_t r;

		ambeFecDecode(&v[f * DMR_AMBE_FRAME_BYTES], bits, &r);
		if (r.c0_failed)
			bad |= (uint8_t)(1u << f);
	}
	return bad;
}

static void dual_pop(void)
{
	rx_play(&vq[0].b, vq[0].ms, vq[0].slot);
	s.vq_n--;
	memmove(&vq[0], &vq[1], s.vq_n * sizeof(vq[0]));
}

// Play the held bursts that are ready, in order: the head's other copy came, or it waited long enough
static void dual_drain(uint32_t now)
{
	while (s.vq_n && (!vq[0].wait || elapsed(now, vq[0].ms, true, DMR_SFR_DUALPATH_MS)))
		dual_pop();
}

static void dual_flush(void)
{
	while (s.vq_n)
		dual_pop();
	s.vq_n = 0;
}

// A voice burst of the call to play. Encrypted voice can't be checked (the FEC is over the scrambled bits): played
static void dual_take(const dmr_burst_t *b, uint32_t now, uint32_t slot)
{
	bool enc = (s.view.caller.svc & DMR_SVC_PRIVACY) || s.view.caller.pi_header;
	uint8_t bad = enc ? 0 : frames_bad(b->payload);

	if (bad == 0 && s.vq_n == 0) {
		rx_play(b, now, slot);
		return;
	}
	if (s.vq_n == SFR_DUALPATH_DEPTH)
		dual_pop();
	vq[s.vq_n].b = *b;
	vq[s.vq_n].ms = now;
	vq[s.vq_n].slot = slot;
	vq[s.vq_n].bad = bad;
	vq[s.vq_n].wait = bad != 0;
	s.vq_n++;
	if (bad)
		stats.rx_sfr_held++;
	dual_drain(now);
}

// The other copy of a burst already taken: a frame that failed the FEC in the held one is taken from it if it decodes
static void dual_other(const dmr_burst_t *b, uint32_t now)
{
	for (uint8_t k = 0; k < s.vq_n; k++) {
		if (!vq[k].wait || vq[k].b.voice_index % 6 != b->voice_index % 6)
			continue;
		uint8_t other = frames_bad(b->payload);

		for (int f = 0; f < DMR_AMBE_FRAMES_PER_BURST; f++) {
			uint8_t m = (uint8_t)(1u << f);

			if ((vq[k].bad & m) && !(other & m)) {
				memcpy(&vq[k].b.payload[f * DMR_AMBE_FRAME_BYTES], &b->payload[f * DMR_AMBE_FRAME_BYTES],
				       DMR_AMBE_FRAME_BYTES);
				vq[k].bad &= (uint8_t)~m;
				stats.rx_sfr_fixed++;
			}
		}
		vq[k].wait = false;
		break;
	}
	dual_drain(now);
}
#else
static void dual_flush(void)
{
}
#endif

// A voice burst of a call being played: straight to the sink, or through the dual-path RX queue
static void rx_voice(const dmr_burst_t *b, uint32_t now, uint32_t slot)
{
#if CONFIG_SFR
	if (sfr_dualpath_rx()) {
		dual_take(b, now, slot);
		return;
	}
#endif
	rx_play(b, now, slot);
}

// Voice with no call: start one from the embedded LC once two consecutive bursts were seen (a lone burst is noise).
// An LC that comes with the first burst is held with it until the next one makes the pair, then both are played: the
// HR_C7000 reports voice only once it has the LC, so its first burst carries it (HIL 2026-10-15: dropping it made the
// call wait for the next LC at F, 13 bursts instead of 18).
// The stale LC (a modem's sticky LC buffer still holding the previous call's) is the driver's to filter: lc_valid on
// a voice burst is an LC of this reception (docs/spec/dmr-modem.md 2.4, 6.1). Checking again here against the
// previous call's LC cost a whole superframe more whenever the same talker called again (HIL 2026-10-10: a late entry
// played from the fourth superframe heard instead of the third)
static void rx_late_entry(const dmr_burst_t *b, bool lc_ok, uint32_t now, uint32_t slot)
{
	uint8_t i = b->voice_index % 6;

	TR_WHAT('n');
	bool held = false;
	uint32_t held_slot = s.le_burst_slot;
	bool next = s.le_active && i == (s.le_last_index + 1) % 6;

	if (!s.le_active || elapsed(now, s.le_last_ms, true, fade_ms()) ||
	    (s.cfg.listen.both_ts && ts_known(b) && s.le_ts == 0 && (s.le_burst_slot == 0 || MODEM_CACH_TICKS))) {
		// ... or no telling whether the burst before was on this slot. A count made from the CACHs places none
		le_reset();
		next = false;
		s.le_active = true;
		s.le_ts = b->ts;
	} else if (s.cfg.listen.both_ts && ts_known(b) &&
		   (s.le_ts != 0 ? b->ts != s.le_ts : ((slot - s.le_burst_slot) & 1u) != 0)) {
		return;	// both slots heard: the slot counted first, so a pair or a held burst never spans the two calls
	} else if (next) {
		s.le_pair = true;
		held = s.le_held;
	}
	s.le_held = false;
	if (s.le_ts == 0 && ts_known(b))
		s.le_ts = s.le_burst.ts = b->ts;	// joined before the modem numbered the slots: both on this one
	s.le_burst_slot = slot;
	s.le_last_index = i;
	s.le_last_ms = now;
#if CONFIG_DMR_TRUNK
	s.le_whole = i <= 1 || (s.le_whole && next);
	s.expect_f |= i == 5 && s.le_whole && !lc_ok;
	if (!lc_ok)
		bad_lc_privacy(b, s.expect_lc);
#endif

	const dmr_burst_t *from = b;	// the burst whose LC starts the call
	const uint8_t *lc = b->lc;
	uint8_t plc[DMR_LC_BYTES];
	bool presumed = false;

	if (!lc_ok || !dmr_lc_is_voice(b->lc)) {
		if (held) {
			from = &s.le_burst;
			lc = from->lc;
			presumed = s.rx_presumed;
		} else {
			if (!rx_presume(plc, b, now))
				return;
			lc = plc;
			presumed = true;
		}
	}
	// The call a terminator just ended: its last voice bursts reported after the terminator (the modem's reports come
	// in batches) are not a new call. HIL 2026-10-10: one bench call counted as two or three, the extra ones without
	// voice of their own
	if (s.term_seen && !elapsed(now, s.term_ms, true, fade_ms()) && memcmp(lc, s.term_lc, DMR_LC_BYTES) == 0) {
		stats.rx_term_dropped++;
		return;
	}

	if (!s.le_pair) {
		s.le_burst = *b;
		memcpy(s.le_burst.lc, lc, DMR_LC_BYTES);
		s.le_held = true;
		s.rx_presumed = presumed;
		return;
	}
	rx_lc(lc, from, true, now);
	s.rx_presumed = presumed;
	s.have_index = false;
	TR_WHAT('o');
	if (s.rx == RXC_PLAY) {
		if (held)
			rx_play(&s.le_burst, now, held_slot);
		rx_play(b, now, slot);
	}
#if DMR_RX_TRACE
	if (tr.what == 'p')
		tr.what = 'h';
#endif
}

static void rx_embedded(const dmr_burst_t *b, uint32_t now)
{
	uint8_t flco = b->lc[0] & 0x3F;

	if (dmr_lc_is_voice(b->lc)) {
		if (memcmp(b->lc, s.call_lc, DMR_LC_BYTES) != 0) {
			rx_lc(b->lc, b, true, now);	// a new talker without a header (repeater)
			s.have_index = false;
		} else {
			s.rx_presumed = false;
			if (s.rx != RXC_NONE)
				emg_confirm();
		}
	} else if (flco >= DMR_FLCO_TA_HEADER && flco <= DMR_FLCO_TA_BLOCK3) {
#if CONFIG_DMR_TALKER_ALIAS
		bool was = s.ta.complete;

		if (dmr_ta_push(&s.ta, b->lc)) {
			memcpy(s.view.caller.alias, s.ta.text, sizeof(s.view.caller.alias));
			s.view.caller.alias_complete = s.ta.complete;
			if (s.ta.complete && !was)
				stats.rx_alias_complete++;
			s.dirty = true;
		}
#endif
	} else if (flco == DMR_FLCO_GPS) {
#if CONFIG_DMR_GPS
		dmr_gps_t g;

		if (dmr_gps_decode(b->lc, &g)) {
			stats.rx_gps++;
			if (!s.view.caller.gps_valid || memcmp(&g, &s.view.caller.gps, sizeof(g)) != 0) {
				s.view.caller.gps = g;
				s.view.caller.gps_valid = true;
				s.dirty = true;
			}
		}
#endif
	}
}

// A PI header (data type 0, TS 102 361-1 7.1.2): 80 bits of privacy information and a CRC-CCITT masked 0x6969. It
// marks the call as protected. Its octets are read in the DMRA layout (alg, 0x10, key ID, 32-bit MI, 3 more,
// docs/spec/dmr-voice.md 5.1) for the screens, the debug link and the MI-based schemes (dmr_crypt_fn); the static key
// schemes need none of it. It comes between the voice LC header and burst A, so the call it belongs to is usually
// running; if not (header missed), it is held for the late entry
static uint32_t pi_mi(const uint8_t *p)
{
	return ((uint32_t)p[3] << 24) | ((uint32_t)p[4] << 16) | ((uint32_t)p[5] << 8) | p[6];
}

// By its own CRC where the burst has it: a modem just retuned can report an idle burst as a PI header with no CRC error
static bool pi_header_ok(const dmr_burst_t *b)
{
	return b->len >= 12 ? dmr_crc16_ok(b->payload, DMR_CRC_MASK_PI) : b->crc_ok && b->len >= 10;
}

static void rx_pi_header(const dmr_burst_t *b, uint32_t now, uint32_t slot)
{
	(void)slot;	// placing AES voice only
	if (!pi_header_ok(b))
		return;
	stats.rx_pi_headers++;
	uint32_t mi = pi_mi(b->payload);

	if (s.rx == RXC_NONE) {
		// The same MI again is the same header reported again: the keystream runs from the first
		if (!s.pi_pending || mi != s.pi_pending_mi ||
		    elapsed(now, s.pi_pending_ms, true, DMR_CALL_RESUME_MS)) {
			s.pi_pending_ms = now;
#if CONFIG_DMR_AES
			s.pi_pending_slot = slot;	// always the same report's as the time
#endif
		}
		s.pi_pending = true;
		s.pi_pending_ts = ts_known(b) ? b->ts : 0;
		s.pi_pending_alg = b->payload[0];
		s.pi_pending_key = b->payload[2];
		s.pi_pending_mi = mi;
		return;
	}

	dmr_caller_t *c = &s.view.caller;

	if (c->pi_header && s.rx_voice_heard && c->pi_mi == mi)
		return;		// the call's own, reported again in its voice: the keystream runs on
	if (!c->encrypted)
		stats.rx_encrypted_calls++;
	c->pi_header = true;
	c->pi_alg = b->payload[0];
	c->pi_key = b->payload[2];
	c->pi_mi = mi;
	c->encrypted = true;
	s.rx_voice_heard = false;	// a new header: its over's voice is still to come
#if CONFIG_DMR_AES
	s.crypt_have = false;	// a new MI: superframe 0 starts at the next burst A
	s.crypt_pi_ms = now;
	s.crypt_pi_slot = slot;
#endif
	s.dirty = true;
}

// A voice burst's embedded LC: checked, or under the channel's Accept invalid CRC one whose checksum failed the same way
// lately (a header's LC counts: the same 9 octets). Only the FLCOs taken here go through the table
static bool rx_emb_lc_ok(const dmr_burst_t *b)
{
	// The all-zero LC passes the embedded LC's checksum but names nobody: taken, the caller became 0 to 0
	static const uint8_t zero[DMR_LC_BYTES];
	if (memcmp(b->lc, zero, DMR_LC_BYTES) == 0)
		return false;
	if (b->lc_valid)
		return true;
	if (!b->lc_bad || !s.cfg.listen.accept_bad_crc ||
	    (!dmr_lc_is_voice(b->lc) &&
	     ((b->lc[0] & 0x3F) < DMR_FLCO_TA_HEADER || (b->lc[0] & 0x3F) > DMR_FLCO_GPS)) ||
	    !rx_seen(&s.lc_seen, b->lc, DMR_LC_BYTES))
		return false;
	stats.rx_lc_taken++;
	return true;
}

static bool rx_header_lc(const dmr_burst_t *b, uint8_t mask, uint8_t lc[DMR_LC_BYTES])
{
	// The LC from the burst's own info bits (the modem's LC buffer may still hold the previous call, gotcha 1.4)
	bool full = b->len >= DMR_LC_FULL_BYTES;
	if (full ? dmr_lc_decode_full(b->payload, mask, lc) >= 0 || dmr_lc_decode_full(b->payload, 0, lc) >= 0 :
		   b->lc_valid && b->crc_ok) {
		if (!full) {
			memcpy(lc, b->lc, DMR_LC_BYTES);
		}
		return true;
	}
	// The channel's Accept invalid CRC: an LC that fails its check is taken when the same LC failed lately (a system
	// that sends every LC that way repeats it; noise rarely does). The RS code is systematic: the LC is the first 9
	const uint8_t *raw = full ? b->payload : b->lc;
	if (!s.cfg.listen.accept_bad_crc) {
		return false;
	}
	memcpy(lc, raw, DMR_LC_BYTES);
	dmr_lc_to_standard(lc);
	if (!rx_seen(&s.lc_seen, lc, DMR_LC_BYTES)) {
		return false;
	}
	stats.rx_lc_taken++;
	return true;
}

// A burst of another color code than ours (the modem doesn't filter with any_cc, polite to all or two CCs). Burst A, or a
// B-F whose EMB failed its check, is never filtered on its color code (cc_known: every A was dropped here once, three
// frames concealed per superframe, and a dropped bad-EMB burst lost three good frames each time)
static bool cc_other(const dmr_burst_t *b)
{
	return !s.cfg.listen.any_cc && cc_known(b) && b->cc != s.cfg.cc &&
	       !(sfr_user() && s.cfg.cc2 >= 0 && b->cc == s.cfg.cc2);
}

// A burst (not idle) of our color code on our slot or one not known yet. Listen-before-talk and the scan count both.
// A dual watch look counts the slot not known only on a direct channel: through a repeater the CACH names the slot a
// few bursts on, and until then the burst may be the other slot's call
static void activity(uint32_t now, bool slot_known, bool terminator)
{
	s.last_activity_ms = now;
	s.activity_seen = true;
	// (a repeater's call hang repeats the finished call's terminator: no call for the dual watch's looks)
	if (!terminator && (slot_known || !s.cfg.rmo || s.cfg.listen.both_ts || sfr_user())) {
		s.slot_activity_ms = now;
		s.slot_activity_seen = true;
	}
}

// Our repeater heard between our bursts
static void tx_repeater_heard(uint32_t now)
{
	stats.rx_bs_in_tx++;
	s.tx_heard_ms = now;
	s.rpt_last_ms = now;
	s.rpt_seen = s.rpt_bursts = true;
}

// A PDU only a trunked site's control channel sends (TS 102 361-4): an Aloha or a broadcast from a BS, its CRC good.
// No conventional mode transmits onto a TSCC, and the site drops what does (docs/spec/dmr-modem.md 1.7)
static bool tscc_pdu(const dmr_burst_t *b)
{
	if (b->sync != DMR_SYNC_BS || b->len < 12 || b->payload[1] != 0)	// FID 0
		return false;
	uint8_t op = b->payload[0] & 0x3F;

	if (op != DMR_CSBKO_C_ALOHA && op != DMR_CSBKO_C_BCAST)
		return false;
	if (b->kind == DMR_BURST_CSBK)
		return dmr_crc16_ok(b->payload, DMR_CRC_MASK_CSBK);
	return b->kind == DMR_BURST_MBC_HEADER && dmr_crc16_ok(b->payload, DMR_CRC_MASK_MBC_HEADER);
}

static bool rx_voice_gap(const dmr_burst_t *b, uint32_t now, uint32_t slot, const evq_item_t *next)
{
	if (!s.rx_voice_heard || sfr_both())
		return false;
	// Allow missing voice accounted for by the index. Any extra opportunity could have carried a new header.
	unsigned steps = (b->voice_index % 6 + 5u - (unsigned)s.rx_voice_index) % 6 + 1;
	uint32_t slots = slot - s.rx_voice_slot;
	bool counter_valid = slot && s.rx_voice_slot && (int32_t)slots >= 0;

	if (counter_valid && slots >= 2 * (steps + 1))
		return true;
	if (!elapsed(now, s.last_heard_ms, true, (steps + (counter_valid ? 2u : 1u)) * VOICE_PERIOD_MS))
		return false;
	// A stalled task can deliver several consecutive bursts in one poll. Trust the count across that delay
	// only when the next burst in this batch confirms the same cadence. A lone counter can stall in silence.
	return !(counter_valid && slots == 2 && steps == 1 && next && next->has_burst &&
		 next->burst.kind == DMR_BURST_VOICE && next->arg == slot + 2 && !cc_other(&next->burst) &&
		 next->burst.voice_index == (b->voice_index + 1) % 6);
}

static void rx_burst(const dmr_burst_t *b, uint32_t now, uint32_t slot, const evq_item_t *next)
{
	// Digital monitor widens RX, not the evidence that our repeater is up.
	bool own_bs = b->sync == DMR_SYNC_BS && cc_known(b) && b->cc == s.cfg.cc;
	bool lc_ok;

	if (transmitting()) {
		stats.rx_in_tx++;
		if (own_bs)
			tx_repeater_heard(now);
		TR_WHAT('t');
		return;
	}
	s.last_any_ms = now;
	s.any_seen = true;
	// Before the slot and color code filters: a control channel on the other slot counts where the modem passes it
	if (tscc_pdu(b) && (b->cc == s.cfg.cc || s.cfg.access == DMR_ACCESS_POLITE_ALL)) {
		s.tscc_ms = now;
		s.tscc_seen = true;
	}
	if (b->sync == DMR_SYNC_BS && cc_known(b))
		s.rpt_other = !own_bs;
	if (s.rpt_other)
		s.rpt_other_ms = now;

	if (cc_other(b)) {
		stats.rx_cc_dropped++;
		TR_WHAT('x');
		return;
	}
	s.cc_heard_ms = now;
	s.cc_heard = true;
	if (own_bs) {
		s.rpt_last_ms = now;
		s.rpt_seen = true;
		s.rpt_bursts = true;
	}
	if (s.rx_tap && s.rx_tap(b, now, s.rx_tap_ctx))
		return;
	bool slot_known = ts_known(b);

	// Only a sync renews the slot numbers, so sync-less bursts inherit them for one superframe and no longer
	if (slot_known && b->sync != DMR_SYNC_MS && b->sync != DMR_SYNC_NONE) {
		s.slots_ms = now;
		s.slots_seen = true;
	}
	if (slot_known && b->sync != DMR_SYNC_MS) {
		s.slot_rx_ms = now;
		s.slot_rx_seen = true;
	}
	// An SFR user hearing only the repeat drops the talker's own copy; one hearing both takes either slot. A one-copy
	// modem's limit is its voice decoder: with the repeat asked for, data comes from the repeat there too
	bool rpt_data = b->kind != DMR_BURST_VOICE && b->kind > DMR_BURST_TERMINATOR_LC && s.cfg.sfr_rx == DMR_SFR_RX_REPEATER;
	if (sfr_user() && (!sfr_both() || rpt_data) && sfr_direct(b)) {
		stats.rx_sfr_direct++;
		TR_WHAT('s');
		return;
	}
	// Once a call is active, slot-counter parity is its physical slot. Some modems relabel that slot mid-call (#509).
	bool have_call_phase = s.rx != RXC_NONE && slot != 0 && s.phase_slot != 0;
	bool other_slot = have_call_phase
		? ((slot - s.phase_slot) & 1u) != 0
		: (!sfr_user() && !s.cfg.listen.both_ts && slot_known && b->ts != s.cfg.ts) ||
			  (s.rx != RXC_NONE && b->ts != 0 && s.call_ts != 0 && b->ts != s.call_ts);

	// With MS framing the slot of the copy found is all that tells the copies of data apart. A one-copy modem's call ends
	// by the terminator of its own copy: the other one can be the last over's, in the repeater's hang time. With the
	// call's LC and its voice quiet for three bursts (a repeater that lost the talker sends it too), it is this
	// over's (its own terminator missed)
	uint8_t lc[DMR_LC_BYTES];
	bool other_term = s.rx != RXC_NONE && b->kind == DMR_BURST_TERMINATOR_LC && sfr_user() && s.modem->rx_one_copy &&
			  (other_slot || sfr_direct(b) != s.call_direct) &&
			  !(s.rx_voice_heard && elapsed(now, s.last_heard_ms, true, 3 * VOICE_PERIOD_MS) &&
			    b->crc_ok && rx_header_lc(b, DMR_RS_MASK_TERMINATOR, lc) && memcmp(lc, s.call_lc, DMR_LC_BYTES) == 0);
	if (other_term || (other_slot && (!sfr_both() || (rpt_data && s.cfg.rx_sync == DMR_SYNC_MS)))) {
		stats.rx_ts_dropped++;
		TR_WHAT('s');
		return;
	}
	if (b->kind != DMR_BURST_IDLE && (b->kind != DMR_BURST_PI_HEADER || pi_header_ok(b))) {
		activity(now, b->ts != 0 || have_call_phase, b->kind == DMR_BURST_TERMINATOR_LC);
	}
	if (b->rssi_dbm != 0 && b->rssi_dbm != s.view.rssi_dbm) {
		int d = b->rssi_dbm - s.view.rssi_dbm;

		if (d >= 2 || d <= -2)
			s.dirty = true;
		s.view.rssi_dbm = b->rssi_dbm;
	}

	switch (b->kind) {
	case DMR_BURST_VOICE_LC_HEADER:
		if (rx_header_lc(b, DMR_RS_MASK_VOICE_HEADER, lc)) {
			bool was = s.rx != RXC_NONE && memcmp(lc, s.call_lc, DMR_LC_BYTES) == 0;

			rx_lc(lc, b, false, now);
			if (s.rx != RXC_NONE) {
				s.last_rx_ms = now;
				// The other copy of the call's header: its voice may be playing already
				if (was && sfr_both() && !elapsed(now, s.last_heard_ms, true, 3 * VOICE_PERIOD_MS))
					break;
				if (was && s.rx_voice_heard)
					rx_pi_drop();	// the same caller's next over, the terminator before it missed
				s.rx_voice_heard = false;
#if CONFIG_SFR
				if (sfr_user()) {	// the next over can be found on the other copy
					s.call_ts = b->ts;
					s.call_direct = sfr_direct(b);
					sfrDedupReset(&s.sfr_dd);
				}
#endif
				s.have_index = true;
				s.next_index = 0;
				s.last_voice_ms = s.last_heard_ms = now;
				s.last_voice_slot = slot;
				TR_WHAT(was ? '-' : (s.rx == RXC_PLAY ? 'h' : 'o'));
			}
		}
		break;
	case DMR_BURST_TERMINATOR_LC:
		// The end of an over that never opened: its PI header isn't the next one's. Not a call's on the other slot, nor
		// one on a slot not known: through a repeater it can be the other slot's, and an SFR user hears the last
		// over's in the hang time
		if (s.rx == RXC_NONE &&
		    (!pi_pending_on(b, false) || ((s.cfg.rmo || sfr_user()) && (s.pi_pending_ts == 0 || !slot_known))))
			break;
		if (!rx_header_lc(b, DMR_RS_MASK_TERMINATOR, lc))
			break;
		if (s.rx == RXC_NONE) {
			s.pi_pending = false;
		} else {
			dmr_lc_t l;

			dmr_lc_unpack(lc, &l);
			if (s.rx_presumed && same_dst(lc, s.call_lc))
				rx_named(lc, &l);	// the end of a call whose LC was never read
			// Our own terminator echoed by the repeater ends only a call from our ID with its LC: a parrot's (#294)
			if (l.src == s.cfg.own_id && memcmp(lc, s.call_lc, DMR_LC_BYTES) != 0)
				break;
			// Through a repeater only the call's own terminator ends it (the timeout does the rest)
			if (s.cfg.rmo && memcmp(lc, s.call_lc, DMR_LC_BYTES) != 0)
				break;
			// The echo of our over ended: what our ID sends next is a new call, a parrot's playback (own_echo)
			if (s.rx == RXC_OTHER && s.rx_echo && s.tx == TX_NONE)
				s.tx_end_seen = false;
			memcpy(s.term_lc, s.call_lc, DMR_LC_BYTES);
			s.term_ms = now;
			s.term_seen = true;
#if CONFIG_DMR_TRUNK
			if ((s.expect_lc[0] & 0x3F) == DMR_FLCO_GROUP_VOICE)
				memset(s.expect_lc + 6, 0, 3);	// the next talker is anybody
#endif
			stats.rx_end_term++;
			rx_end(now);
			TR_WHAT('k');
		}
		break;
	case DMR_BURST_VOICE:
#if CONFIG_SFR
		if (sfr_voice_dup(b->voice_index, other_slot, now)) {
			if (s.rx != RXC_NONE)
				s.last_rx_ms = now;
			stats.rx_sfr_dup++;
#if CONFIG_SFR
			if (s.rx == RXC_PLAY && sfr_dualpath_rx())
				dual_other(b, now);
#endif
			TR_WHAT('d');
			break;
		}
#endif
		if (s.rx != RXC_NONE && rx_voice_gap(b, now, slot, next)) {
			rx_end(now);
			s.rx_cut = false;	// A header could have been lost. Never presume the previous caller here.
		}
		s.rx_voice_index = b->voice_index % 6;
		s.rx_voice_slot = slot;
		lc_ok = rx_emb_lc_ok(b);
		if (s.rx == RXC_NONE) {
			rx_late_entry(b, lc_ok, now, slot);
			s.rx_voice_heard = s.rx != RXC_NONE;	// a late entry opens its call on voice
			s.last_heard_ms = now;
#if CONFIG_SFR
			if (s.rx_voice_heard && sfr_both())
				(void)sfrDedupVoice(&s.sfr_dd, b->voice_index % 6, now);	// the other copy's isn't new
#endif
			phase_note(b, slot);
			break;
		}
		s.last_rx_ms = s.last_heard_ms = now;
		s.rx_voice_heard = true;
		phase_note(b, slot);
		if (lc_ok)
			rx_embedded(b, now);
		else if (s.rx_presumed && bad_lc_privacy(b, s.call_lc))
			s.view.caller.svc |= DMR_SVC_PRIVACY;
		TR_WHAT('o');
		if (s.rx == RXC_PLAY)
			rx_voice(b, now, slot);
		break;
	default:
		// Any other burst on the call's slot keeps the call (a PI header precedes the voice of a call too; bench
		// 2026-10-10: headers read late came as type 0, and eight of them outlast the fade time)
		if (s.rx != RXC_NONE && b->kind != DMR_BURST_IDLE)
			s.last_rx_ms = now;
		if (b->kind == DMR_BURST_PI_HEADER)
			rx_pi_header(b, now, slot);
		if (b->kind >= DMR_BURST_CSBK && b->kind <= DMR_BURST_USBD && b->kind != DMR_BURST_IDLE) {
			s.last_data_ms = now;	// the view shows RX for it (data_receiving)
			s.data_seen = true;
			if (s.cfg.rmo && b->cc == s.cfg.cc && b->ts == s.cfg.ts) {
				s.last_rpt_data_ms = now;
				s.rpt_data_seen = true;
			} else if (!s.cfg.rmo && b->cc == s.cfg.cc && (!slot_known || b->ts == s.cfg.ts)) {
				s.last_dmo_own_data_ms = now;
				s.dmo_own_data_seen = true;
			}
			if (s.data_rx)
				s.data_rx(b, now, s.data_rx_ctx);
		}
		break;
	}
	// The call's color code and slot when the burst that started it (a late entry at A, simplex) didn't give them
	if (s.rx != RXC_NONE && b->kind == DMR_BURST_VOICE) {
		if (!s.rx_cc_known && cc_known(b)) {
			s.rx_cc_known = true;
			s.view.rx_cc = b->cc;
			s.dirty = true;
		}
		if (s.view.rx_ts == 0 && slot_known) {
			s.view.rx_ts = (uint8_t)b->ts;
			s.dirty = true;
		}
	}
}

// --- TX side ---

static void source_end(void)
{
	if (s.source && s.source->end)
		s.source->end(s.source->ctx);
}

static bool tx_put(uint8_t kind, uint8_t index, bool host_crc, const uint8_t *payload, uint8_t len);

// The over's end: terminator, then let the modem drain (tx_done)
static void tx_terminate(uint32_t now, uint32_t inflight)
{
	uint8_t full[DMR_LC_FULL_BYTES];

	dmr_lc_encode_full(s.tx_lc, DMR_RS_MASK_TERMINATOR, full);
	for (int t = 0; t < DMR_CALL_TX_TERMINATORS; t++)
		tx_put(DMR_BURST_TERMINATOR_LC, 0, true, full, sizeof(full));
	s.modem->tx_end();
	source_end();
	s.tx = TX_END;
	s.deadline = now + (inflight + DMR_CALL_TX_TERMINATORS) * VOICE_PERIOD_MS + DMR_CALL_TX_DONE_GUARD_MS;
	s.dirty = true;
}

static void data_end(uint8_t err);
static void wake_listen(bool listen);

static void tx_deny(uint8_t err)
{
	if (s.data_active) {	// a burst list, not PTT: its owner hears about it, nothing is shown
		data_end(err);
		return;
	}
	stats.tx_denied++;
	if (s.tx == TX_WAKE || s.tx == TX_ON || s.tx == TX_END)
		s.modem->tx_abort();
	if (s.tx == TX_ON || s.tx == TX_END) {	// the bursts already sent are still echoed by the repeater
		s.tx_end_ms = s.now;
		s.tx_end_seen = true;
	}
	if (s.tx == TX_ON)
		source_end();
	s.tx = s.ptt ? TX_DENIED : TX_NONE;
	s.view.tx_error = err;
	s.dirty = true;
}

static bool repeater_up(uint32_t now)
{
	return s.rpt_seen && !elapsed(now, s.rpt_last_ms, true, DMR_CALL_REPEATER_HOLD_MS);
}

// A trunked site's control channel on this frequency: one of its PDUs heard lately, or, while its outbound is up, the
// carrier's short LC naming a trunked site. The CACH is the carrier's, so the short LC also covers the slot the modem
// doesn't pass. Never on the trunked system's own channel
static bool tscc_heard(uint32_t now)
{
	if (s.cfg.trunked)
		return false;
	return !elapsed(now, s.tscc_ms, s.tscc_seen, DMR_CALL_TSCC_HOLD_MS) || (s.slc_trunk && repeater_up(now));
}

// Conventional access onto a trunked control channel: refused, except impolite (an emergency)
static bool tscc_refuses(uint32_t now)
{
	return s.cfg.access != DMR_ACCESS_IMPOLITE && tscc_heard(now);
}

// Our own over echoed by the repeater (the voice restarted after it dropped under us) doesn't make the channel busy
static bool voice_channel_busy(uint32_t now)
{
	bool call = s.rx != RXC_NONE && !(s.rx == RXC_OTHER && s.rx_echo);

	switch (s.cfg.access) {
	case DMR_ACCESS_POLITE_CC:
		return call || (s.cfg.rmo ?
				!elapsed(now, s.last_rpt_data_ms, s.rpt_data_seen, DMR_CALL_LBT_RMO_MS) :
				!elapsed(now, s.last_dmo_own_data_ms, s.dmo_own_data_seen, DMR_CALL_LBT_DMO_MS));
	case DMR_ACCESS_POLITE_ALL:
		return call || !elapsed(now, s.last_any_ms, s.any_seen, DMR_CALL_LBT_DMO_MS);
	default:
		return false;
	}
}

static uint32_t tx_inflight(void)
{
	uint32_t n = s.queued - s.started;
	uint8_t space = s.modem->tx_queue_space();

	if (s.queue_cap >= space && (uint32_t)(s.queue_cap - space) < n)
		n = (uint32_t)(s.queue_cap - space);	// a driver that doesn't report every TX slot
	return n;
}

static bool tx_timed_out(uint32_t now)
{
	return s.cfg.tot_s && elapsed(now, s.tx_since, true, (uint32_t)s.cfg.tot_s * 1000u);
}

static bool tx_put(uint8_t kind, uint8_t index, bool host_crc, const uint8_t *payload, uint8_t len)
{
	dmr_tx_burst_t tb;

	memset(&tb, 0, sizeof(tb));
	tb.kind = kind;
	tb.voice_index = index;
	tb.host_crc = host_crc;
	tb.sync_override = tx_sync();
	tb.len = len;
	memcpy(tb.payload, payload, len);
	if (!s.modem->tx_queue(&tb))
		return false;
	s.queued++;
	s.tx_progress_ms = s.now;
	return true;
}

// What bursts B-E of the superframe about to start carry: the voice LC, or with a talker alias set, one alias LC in
// every other superframe (LC, header, LC, block 1, ... docs/spec/dmr-modem.md 4). Our GPS Info, when set, is one more
// LC at the end of that rotation (LC, GPS, LC, GPS ... without an alias).
// The first DMR_CALL_TX_ALIAS_LEAD_SF superframes carry the voice LC alone (issue 898). A receiver that loses the
// start of an over (headers and superframe 1 gone at key-up or in a fade) late-enters on the first embedded LC it
// decodes. One network logged a call whose source and talkgroup were the bytes of our alias header: it had taken the
// alias header of superframe 2 for the call's LC, ignoring its FLCO (its log had our GPS Info of superframe 4 before
// the alias of superframe 6; a good call shows the alias first). We can't fix such a receiver, but we can make the LC
// it lands on the voice LC unless it lost more than a second of the over.
// tx_sf used to saturate at 255: from 92 s into an over every superframe then carried the same rotation LC and the
// voice LC was never sent again, the same trap for anyone joining a long over. It counts on now (32 bits: 49 years).
// Given to the modem before burst A is queued: it takes a new embedded LC at the next burst A it sets up
static void tx_superframe_lc(void)
{
	uint8_t want = 0;

	if (s.tx_ta_n && s.tx_sf >= DMR_CALL_TX_ALIAS_LEAD_SF && ((s.tx_sf - DMR_CALL_TX_ALIAS_LEAD_SF) & 1) == 0)
		want = (uint8_t)(1 + ((s.tx_sf - DMR_CALL_TX_ALIAS_LEAD_SF) / 2) % s.tx_ta_n);
	if (want == s.tx_emb_cur)
		return;
	s.modem->set_embedded_lc(want ? s.tx_ta[want - 1] : s.tx_lc);
	s.tx_emb_cur = want;
	if (want && want - 1 == s.tx_gps_at)
		stats.tx_gps_lcs++;
	else if (want)
		stats.tx_alias_lcs++;
}

// After PTT was let go: the source still has a tail (an end tone) to send. A time-out or a repeater drop under the
// over ends it at once
static bool tx_source_tail(void)
{
	return !s.drop_wait && !s.tot_hit && s.source && s.source->busy && s.source->busy(s.source->ctx);
}

// At a superframe boundary after PTT was let go: whether the tail goes on first. A tail that doesn't end is cut after
// DMR_CALL_TX_TAIL_HOLDS boundaries
static bool tx_tail_hold(void)
{
	return s.tail_holds < DMR_CALL_TX_TAIL_HOLDS && tx_source_tail();
}

// PTT release or the time-out: the call ends at the next superframe boundary and carries silence until then
static void tx_stop(void)
{
	if (s.stop_req)
		return;
	s.stop_req = true;
	// What the encoder holds now was said before the release: it goes out in the rest of the superframe (none left
	// at its boundary), and nothing taken later does
	s.tail_n = s.tail_at = 0;
	if (s.tx == TX_ON && s.headers_left == 0 && s.voice_index != 0 && s.source && s.source->next) {
		unsigned room = (6u - s.voice_index) * DMR_AMBE_FRAMES_PER_BURST - s.stage_n;

		while (s.tail_n < room && s.source->next(s.tail[s.tail_n], s.source->ctx))
			s.tail_n++;
	}
	if (RFOUNDRY_PACKET_MODEM && s.modem->tx_release != NULL)
		s.modem->tx_release();
}

#if CONFIG_DMR_AES
// Our PI header (docs/spec/dmr-voice.md 5.1): algorithm, 0x10, key ID, MI, then the destination ID (calls measured on
// air carried 00 00 01 to TG 1; unconfirmed whether it is the destination or a constant), the CRC masked 0x6969
static void tx_pi_header(uint8_t pi[12])
{
	uint32_t dst = s.tx_target_used.id & DMR_ID_MAX;

	pi[0] = s.cfg.tx_crypt_alg;
	pi[1] = 0x10;
	pi[2] = s.cfg.tx_crypt_key_id;
	pi[3] = (uint8_t)(s.tx_mi >> 24);
	pi[4] = (uint8_t)(s.tx_mi >> 16);
	pi[5] = (uint8_t)(s.tx_mi >> 8);
	pi[6] = (uint8_t)s.tx_mi;
	pi[7] = (uint8_t)(dst >> 16);
	pi[8] = (uint8_t)(dst >> 8);
	pi[9] = (uint8_t)dst;
	dmr_crc16_append(pi, DMR_CRC_MASK_PI);
}
#endif

static void tx_fill(uint32_t now)
{
	while (s.tx == TX_ON) {
		uint32_t inflight = tx_inflight();

		if (inflight >= (s.cfg.tx_ahead ? s.cfg.tx_ahead : DMR_CALL_TX_MAX_INFLIGHT) || s.modem->tx_queue_space() == 0)
			return;
		if (s.headers_left) {
			uint8_t full[DMR_LC_FULL_BYTES];

			dmr_lc_encode_full(s.tx_lc, DMR_RS_MASK_VOICE_HEADER, full);
			if (!tx_put(DMR_BURST_VOICE_LC_HEADER, 0, true, full, sizeof(full)))
				return;
			s.headers_left--;
			continue;
		}
#if CONFIG_DMR_AES
		if (s.tx_pi) {
			uint8_t pi[12];

			tx_pi_header(pi);
			if (!tx_put(DMR_BURST_PI_HEADER, 0, true, pi, sizeof(pi)))
				return;
			s.tx_pi = false;
			stats.tx_pi_headers++;
			continue;
		}
#endif
		if (s.voice_index == 0) {
			// Wait for real slot timing before committing a boundary burst on a timed call.
			if (s.cfg.tot_s && !s.started)
				return;
			if (s.tot_hit || (s.stop_req && !tx_tail_hold())) {
				tx_terminate(now, inflight);
				return;
			}
			if (s.cfg.tot_s) {
				// A queued A can't be recalled. Count from the air, not FIFO space.
				uint32_t pending = s.queued > s.started ? s.queued - s.started : 0;
				uint32_t last = before(now, s.tx_slot_ms + VOICE_PERIOD_MS) ? s.tx_slot_ms : now;

				if (tx_timed_out(last + (pending + 1) * VOICE_PERIOD_MS)) {
					s.tot_hit = true;
					tx_terminate(now, inflight);
					return;
				}
			}
		}
		// Once the call is ending, what the encoder held at the release, then silence: nothing said after it goes out.
		// A source with a tail to send (an end tone, tx_tail_hold) is read on to the end: it mutes the mic after it
		while (s.stop_req && s.stage_n < DMR_AMBE_FRAMES_PER_BURST && s.tail_at < s.tail_n)
			memcpy(s.stage[s.stage_n++], s.tail[s.tail_at++], DMR_AMBE_FRAME_BYTES);
		if (s.stop_req && !s.tail_read && tx_source_tail())
			s.tail_read = true;
		bool from_source = !s.stop_req || s.tail_read;
		while (from_source && s.stage_n < DMR_AMBE_FRAMES_PER_BURST && s.source && s.source->next &&
		       s.source->next(s.stage[s.stage_n], s.source->ctx))
			s.stage_n++;
		if (from_source && s.stage_n < DMR_AMBE_FRAMES_PER_BURST && inflight > 1)
			return;	// not due yet: wait for the encoder
		while (s.stage_n < DMR_AMBE_FRAMES_PER_BURST) {
			memcpy(s.stage[s.stage_n++], dmr_ambe_silence, DMR_AMBE_FRAME_BYTES);
			if (!s.stop_req)
				s.view.tx_underruns++;
		}

		if (s.voice_index == 0)
			tx_superframe_lc();

		uint8_t v[DMR_VOICE_BYTES];

		memcpy(v, s.stage, DMR_VOICE_BYTES);
#if CONFIG_DMR_AES
		if (s.tx_crypt) {
			struct dmr_crypt_pos pos = { .alg = s.cfg.tx_crypt_alg, .key_id = s.cfg.tx_crypt_key_id,
						     .mi = s.tx_mi, .superframe = s.tx_crypt_n / 6,
						     .voice_index = s.voice_index };

			if (!s.cfg.crypt || !s.cfg.crypt(v, &pos, true, s.cfg.crypt_ctx)) {
				// The key went away under the over: never send the voice in the clear
				for (int f = 0; f < DMR_AMBE_FRAMES_PER_BURST; f++)
					memcpy(&v[f * DMR_AMBE_FRAME_BYTES], dmr_ambe_silence, DMR_AMBE_FRAME_BYTES);
			}
		} else
#endif
		if (s.cfg.privacy && (s.cfg.tx_svc & DMR_SVC_PRIVACY)) {
			s.cfg.privacy(v, s.voice_index, true, s.cfg.privacy_ctx);
		}
		if (!tx_put(DMR_BURST_VOICE, s.voice_index, false, v, DMR_VOICE_BYTES))
			return;	// keep the staged frames for the next try
#if CONFIG_DMR_AES
		s.tx_crypt_n++;
#endif
		s.stage_n = 0;
		if (s.voice_index == 0)
			s.tx_sf++;
		if (s.voice_index == 0 && s.stop_req)
			s.tail_holds++;		// a superframe sent for the source's tail (tx_tail_hold)
		s.voice_index = (uint8_t)((s.voice_index + 1) % 6);
	}
}

static void tx_start_voice(uint32_t now)
{
	wake_listen(false);	// listened through the slot verify (slot_unverified): back to the transmit set-up
	rx_end(now);	// keying over a call (impolite): it ends here, and its caller becomes the reply target

	dmr_target_t t = effective_target(now);
	dmr_lc_t l = {
		.flco = t.private_call ? DMR_FLCO_UNIT_VOICE : DMR_FLCO_GROUP_VOICE,
		.fid = s.cfg.tx_fid,
		.svc = s.cfg.tx_svc,
		.dst = t.id & DMR_ID_MAX,
		.src = s.cfg.own_id & DMR_ID_MAX,
	};
	dmr_timing_t timing;

	if (s.cfg.rmo)
		timing = DMR_TIMING_ALIGNED;
	else	// DMO: answer in step with a station just heard, else on our own timing
		timing = dmo_timing(now, DMR_CALL_ALIGN_MS);
	// Our own check is done; through a repeater the modem must not refuse because of the hang time (gotcha 1.8). An
	// SFR's hang (idle bursts on its outbound slot) is the same
	dmr_access_t access = s.cfg.rmo || sfr_user() ? DMR_ACCESS_IMPOLITE : s.cfg.access;

	// Whether the over is encrypted, and its MI, before anything goes out: an over that must be and can't be is
	// refused here, by the layer that builds the bursts
#if CONFIG_DMR_AES
	bool crypt = s.cfg.tx_crypt_alg != 0 && s.cfg.crypt != NULL && s.cfg.crypt_mi != NULL;
	uint32_t mi = crypt ? s.cfg.crypt_mi(now, s.cfg.crypt_ctx) : 0;

	if (crypt && mi == 0)
		crypt = false;	// no MI to use (dmr_crypt_mi_fn): never one the receiver could share with another over
#else
	bool crypt = false;
#endif
	if ((s.cfg.tx_crypt_required || s.cfg.tx_crypt_alg != 0) && !crypt) {
		tx_deny(DMR_TX_ERR_CRYPT);
		return;
	}
	if (!s.modem->tx_begin(timing, (int8_t)s.cfg.ts, access)) {
		tx_deny(DMR_TX_ERR_REJECTED);
		return;
	}
	// The repeater's outbound heard between our bursts: a drop under our over is seen (DMR_CALL_TX_DROP_MS)
	// A modem that hears the repeater only at times between our bursts listens for its RC, but the over doesn't
	// count on hearing it (tx_listen_gaps)
	s.tx_listening = tx_listen_on && s.cfg.rmo && s.modem->tx_listen_split != NULL && s.modem->tx_listen_split() &&
			 !s.modem->tx_listen_gaps;
	s.tx_heard_ms = now;	// the drop check's reference until the repeater is heard
	dmr_lc_pack(&l, s.tx_lc);
	s.modem->set_embedded_lc(s.tx_lc);
	s.tx_emb_cur = 0;
	s.tx_sf = 0;
	s.tx_ta_n = 0;
#if CONFIG_DMR_TALKER_ALIAS
	s.tx_ta_n = (uint8_t)dmr_ta_encode(s.cfg.tx_alias, s.cfg.tx_alias_format, s.tx_ta);
#endif
	s.tx_gps_at = 0xFF;
#if CONFIG_DMR_GPS
	// Not on an encrypted over: the embedded LC is sent in the clear, and the position would be too
	if (s.tx_gps_set && !crypt && !(s.modem->tx_no_gps_lc != NULL && s.modem->tx_no_gps_lc())) {
		dmr_gps_encode(&s.tx_gps, s.tx_ta[s.tx_ta_n]);
		s.tx_gps_at = s.tx_ta_n++;
	}
#endif
	s.queue_cap = s.modem->tx_queue_space();
	s.headers_left = DMR_CALL_TX_HEADERS;
#if CONFIG_DMR_AES
	s.tx_crypt = crypt;
	s.tx_pi = crypt;
	s.tx_mi = mi;
	s.tx_crypt_n = 0;
#endif
	s.voice_index = 0;
	s.queued = s.started = 0;
	s.stop_req = false;
	s.view.tx_released = false;
	s.tot_hit = false;
	s.tail_holds = 0;
	s.tail_n = s.tail_at = 0;	// a cease (rc_cease) ends the over without tx_stop
	s.tail_read = false;
	s.ceased = false;
	s.rc_cease_ms = 0;
	s.stage_n = 0;
	s.tx = TX_ON;
	stats.tx_calls++;
	s.tx_progress_ms = now;
	s.tx_target_used = t;
	s.view.tx_error = DMR_TX_OK;

	dmr_caller_t *c = &s.view.caller;
	memset(c, 0, sizeof(*c));
	c->src = l.src;
	c->dst = l.dst;
	c->group = !t.private_call;
	c->fid = l.fid;
	c->svc = l.svc;
	c->encrypted = (l.svc & DMR_SVC_PRIVACY) != 0;
	c->emergency = (l.svc & DMR_SVC_EMERGENCY) != 0;
	s.view.call_start_ms = now;
	s.dirty = true;

	if (s.source && s.source->begin)
		s.source->begin(s.source->ctx);
	tx_fill(now);
}

static void wake_listen(bool listen)
{
	if (s.wake_listening != listen) {
		s.wake_listening = listen;
		if (RFOUNDRY_PACKET_MODEM && wake_listen_fn != NULL)
			wake_listen_fn(listen);
	}
}

static void tx_wakeup(uint32_t now)
{
	uint8_t tries = s.cfg.wakeup_attempts ? s.cfg.wakeup_attempts : DMR_CALL_WAKEUP_ATTEMPTS;
	uint8_t csbk[12];

	s.slot_waiting = false;
	if (s.wake_tries >= tries) {
		if (!s.data_active)	// a list's end decides (data_end)
			s.wake_listening = false;	// as when the repeater answers a short press
		tx_deny(DMR_TX_ERR_NO_REPEATER);
		return;
	}
	wake_listen(false);
	dmr_csbk_bs_activation(s.cfg.own_id, csbk);
	// Our own timing: no repeater is heard, so there is nothing to align to. On the timing the modem last had (a
	// repeater that just dropped), the HR_C6000 sent nothing at all: no repeater left for its passive timing to follow
	if (!s.modem->tx_begin(DMR_TIMING_OWN, (int8_t)s.cfg.ts, DMR_ACCESS_IMPOLITE)) {
		tx_deny(DMR_TX_ERR_REJECTED);
		return;
	}
	s.queue_cap = s.modem->tx_queue_space();
	s.queued = s.started = 0;
	tx_put(DMR_BURST_CSBK, 0, true, csbk, sizeof(csbk));
	s.modem->tx_end();
	s.wake_tries++;
	s.view.wake_sent++;
	s.wake_sent_ms = now;
	s.tx = TX_WAKE;
	s.deadline = now + DMR_CALL_TX_DONE_GUARD_MS;
	s.dirty = true;
}

static void tx_start_data(uint32_t now);
static void tx_access(uint32_t now);

// Through a repeater, a voice start the modem gave up before its first burst (no slot timing: the repeater dropped as
// we keyed in its hang, or the outbound was never heard) wakes the repeater again, once per key-up, instead of being
// refused (issue 524)
static bool tx_rewake(uint32_t now)
{
	bool dropped = s.drop_wait && s.tx == TX_END;	// the over ended when the repeater dropped under it

	if (!s.cfg.rmo || !(s.tx == TX_ON || dropped) || (s.started != 0 && !dropped) || s.rewoken || !s.ptt ||
	    (!s.data_active && tx_timed_out(now)))
		return false;
	s.rewoken = true;
	s.drop_wait = false;
	s.wake_tries = 0;	// a whole wake-up, not what is left of the one at PTT
	if (!dropped)
		source_end();
	s.rpt_seen = false;
	tick_alt = 0;
	s.tx = TX_ACCESS;
	s.dirty = true;
	tx_access(now);
	return true;
}

// Receiving from at least a wake-up's listen before this key-up on through it (dmr_call_key_listening): the receiver
// has heard whatever outbound there is
static bool rx_settled_at_key(void)
{
	return s.key_listened &&
	       (!s.air_end_seen || (int32_t)(s.tx_since - s.air_end_ms) >= (int32_t)DMR_CALL_WAKEUP_LISTEN_MS);
}

// Through a repeater an aligned start before the modem has settled the outbound's slot numbering can go out on the
// other slot, so it waits, and a modem that never settles it is denied rather than sent on a guess. It waits
// listening: a board whose tx() leaves the receiver deaf (dmr_wake_listen) heard no outbound to settle it from, and
// the repeater, unheard, then counted as dropped and took a wake-up. True: hold (or denied just now)
static bool slot_unverified(uint32_t now)
{
	if (!s.cfg.rmo || !RFOUNDRY_PACKET_MODEM || s.modem->slot_verified == NULL || s.modem->slot_verified()) {
		s.slot_waiting = false;
		return false;
	}
	if (!s.slot_waiting) {
		s.slot_waiting = true;
		s.slot_wait_ms = now;
	}
	if (elapsed(now, s.slot_wait_ms, true, DMR_CALL_SLOT_VERIFY_MS)) {
		s.slot_waiting = false;
		if (!s.data_active)	// a list's end decides (data_end)
			s.wake_listening = false;
		tx_deny(DMR_TX_ERR_NO_REPEATER);
	} else if (!s.wake_listening && RFOUNDRY_PACKET_MODEM && wake_listen_fn != NULL) {
		wake_listen(true);
		// Keyed deaf, the chip lost the outbound and does not look for it again by itself (600 ms unheard); after a
		// wake-up burst its return to receive does
		if (s.modem->rx_restart != NULL)
			s.modem->rx_restart();
	}
	return true;
}

// On a board keyed deaf (dmr_wake_listen) the repeater counts as up through a slot verify that listens: the receiver,
// just back, takes 200-380 ms to hear the outbound again, longer than DMR_CALL_REPEATER_HOLD_MS. Up at key-up, or
// echoing our own over that just ended (deaf through that over, the radio has not heard the repeater since). Not
// heard within a wake-up's listen, it is woken
static bool access_repeater_up(uint32_t now)
{
	if (repeater_up(now))
		return true;
	if (!RFOUNDRY_PACKET_MODEM || wake_listen_fn == NULL)
		return false;
	// A carrier the modem has not decoded yet (rx_acquiring) may be the outbound back after a rekey: listened for
	bool acquiring = s.modem->rx_acquiring != NULL && s.modem->rx_acquiring();

	if (s.slot_waiting)	// a receiver settled before the key-up needs no listen: an outbound it lost has dropped
		return s.wake_listening && (!rx_settled_at_key() || acquiring) &&
		       !elapsed(now, s.slot_wait_ms, true, DMR_CALL_WAKEUP_LISTEN_MS);
	return acquiring || (!s.drop_wait && !elapsed(now, s.tx_end_ms, s.tx_end_seen, DMR_CALL_OWN_ECHO_MS));
}

static void permit_begin(uint32_t now)
{
	s.permit_ms = now;
	s.permit_done = true;
	s.view.permit_seq++;
	s.dirty = true;
}

static void tx_access(uint32_t now)
{
	if (tscc_refuses(now)) {	// at once: a control channel doesn't end like a call
		tx_deny(DMR_TX_ERR_TRUNKED);
		return;
	}
	if (s.data_active) {	// the list's owner did the listen before talk
		if (s.cfg.rmo && !access_repeater_up(now)) {
			s.slot_waiting = false;
			tx_wakeup(now);	// the repeater dropped while the list waited for the slot: wake it, as voice does
		} else if (!slot_unverified(now)) {
			tx_start_data(now);
		}
		return;
	}
	if (voice_channel_busy(now)) {
		if (elapsed(now, s.tx_since, true, s.cfg.access_wait_ms))
			tx_deny(DMR_TX_ERR_BUSY);
		return;
	}
	if (s.cfg.rmo && !access_repeater_up(now)) {
		s.slot_waiting = false;
		tx_wakeup(now);
	} else if (slot_unverified(now)) {
		return;		// no permit until admitted: the verify can still end in a deny or a wake-up
	} else if (s.cfg.permit_hold_ms != 0 && !s.permit_done) {
		s.tx = TX_PERMIT;	// admitted: the talk permit sounds now, while we still receive
		permit_begin(now);
	} else {
		tx_start_voice(now);
	}
}

// --- Data TX: a burst list from the data service, one burst per frame on our slot (dmr-modem.md 2.6) ---

static void data_end(uint8_t err)
{
	if (transmitting())
		s.modem->tx_abort();
	dmr_data_source_t d = s.data;

	s.data_active = false;
	s.data_staged = false;
	s.tx = TX_NONE;
	// PTT pressed during the list: its over goes on with the board the list keyed, so a board left listening after a
	// wake-up is keyed again; otherwise the transmitter comes off with the phase (radio_sm)
	if (s.ptt)
		wake_listen(false);
	else
		s.wake_listening = false;
	s.dirty = true;
	TR_TX(d.tag, true, err, s.now - s.tx_since);
	if (d.done)
		d.done(err, d.ctx);
	if (s.ptt)
		s.ptt_seen = false;	// handled at the poll's PTT check
}

static void tx_data_fill(uint32_t now)
{
	while (s.tx == TX_DATA && s.modem->tx_queue_space() > 0) {
		if (!s.data_staged) {
			if (!s.data.next || !s.data.next(&s.data_stage, s.data.ctx)) {
				s.modem->tx_end();
				s.tx = TX_DATA_END;
				s.deadline = now + (tx_inflight() + 1u) * VOICE_PERIOD_MS + DMR_CALL_TX_DONE_GUARD_MS;
				s.dirty = true;
				return;
			}
			s.data_staged = true;
		}
		if (s.data_stage.sync_override == DMR_SYNC_NONE)
			s.data_stage.sync_override = tx_sync();
		if (!s.modem->tx_queue(&s.data_stage))
			return;	// kept staged for the next poll
		s.data_staged = false;
		s.queued++;
	}
}

static void tx_start_data(uint32_t now)
{
	dmr_timing_t timing;

	wake_listen(false);

	if (s.cfg.rmo)
		timing = DMR_TIMING_ALIGNED;
	else	// DMO: in step with a station just heard (an ACK to its data), else on our own timing. The modem keeps the
		// slot timing of a reception only briefly (the HR_C6000 engine: 390 ms), so not DMR_CALL_ALIGN_MS here: an
		// aligned start after that waits for a slot that never comes and is refused (found by dmrDataChainTest)
		timing = dmo_timing(now, DMR_CALL_DATA_ALIGN_MS);
	if (!s.modem->tx_begin(timing, (int8_t)s.cfg.ts, DMR_ACCESS_IMPOLITE)) {
		tx_deny(DMR_TX_ERR_REJECTED);
		return;
	}
	s.queue_cap = s.modem->tx_queue_space();
	s.queued = s.started = 0;
	s.view.tx_released = false;
	s.tx_listening = false;	// not the last voice over's: no repeater burst comes between ours, its slot numbers count
	s.tx = TX_DATA;
	s.deadline = now + DMR_CALL_DATA_TIMEOUT_MS + (uint32_t)s.data.count * VOICE_PERIOD_MS;
	s.dirty = true;
	tx_data_fill(now);
}

// The modem's driver found its chip not answering and is restarting it: nothing it is given would go on the air
static bool modem_fault(void)
{
	dmr_modem_health_t h;

	if (s.modem == NULL || s.modem->health == NULL)
		return false;
	memset(&h, 0, sizeof h);
	s.modem->health(&h);
	return h.fault;
}

bool dmr_call_modem_fault(void)
{
	return modem_fault();
}

static void tx_ptt_pressed(uint32_t now)
{
	if (s.tx != TX_NONE)
		return;		// a transmission is ending: tx_finished() restarts if PTT is still held
	s.view.tx_released = false;	// a new transmission: access, a wake-up or a permit wait are not the last one's tail
	if (!s.modem || !s.running || !s.configured) {
		s.tx = TX_DENIED;
		s.view.tx_error = DMR_TX_ERR_NO_MODEM;
		s.dirty = true;
		return;
	}
	if (modem_fault()) {
		s.tx = TX_DENIED;
		s.view.tx_error = DMR_TX_ERR_MODEM_FAULT;
		s.dirty = true;
		return;
	}
	s.view.tx_error = DMR_TX_OK;
	s.tx_since = now;
	s.key_listened = s.wake_listening;
	s.wake_tries = 0;
	s.rewoken = false;
	s.drop_wait = false;
	s.permit_done = false;
	s.slot_waiting = false;
	s.tx = TX_ACCESS;
	s.dirty = true;
	tx_access(now);
}

static void tx_ptt_released(void)
{
	switch (s.tx) {
	case TX_ACCESS:
		if (s.data_active)
			break;	// a burst list waiting for its slot, not PTT's: it goes on
		/* fall through */
	case TX_PERMIT:
	case TX_DENIED:
		s.tx = TX_NONE;
		s.wake_listening = false;	// listening in the slot verify: the transmitter comes off with the phase (radio_sm)
		break;
	case TX_WAKE:
	case TX_WAKE_LISTEN:
		break;		// a short press still wakes the repeater, as other radios do; tx_poll ends it once up
	case TX_ON:
		tx_stop();
		s.view.tx_released = true;
		break;
	default:
		break;
	}
	s.dirty = true;
}

static void tx_finished(uint32_t now)
{
	s.tx = TX_NONE;
	s.tx_end_ms = now;
	s.tx_end_seen = true;
	s.air_end_ms = now;
	s.air_end_seen = true;
	set_reply(s.tx_target_used, now);
	s.last_call_end_ms = now;
	s.call_end_seen = true;
	s.rx_cut = false;	// a reply with headers after our over is a new call, not the one before resumed
	s.rx_sync_cut = false;
	s.dirty = true;
	if (s.drop_wait && s.rewoken) {
		s.drop_wait = false;
		tx_deny(DMR_TX_ERR_NO_REPEATER);
	} else if (s.tot_hit || s.ceased) {
		s.tx = s.ptt ? TX_DENIED : TX_NONE;
		s.view.tx_error = s.ceased ? DMR_TX_ERR_CEASED : DMR_TX_ERR_TIMEOUT;
	} else if (s.ptt) {
		tx_ptt_pressed(now);	// pressed again while the last one was ending
	}
}

static void tx_poll(uint32_t now)
{
	if (!s.data_active && s.tx >= TX_ACCESS && s.tx <= TX_PERMIT && tx_timed_out(now)) {
		tx_deny(DMR_TX_ERR_TIMEOUT);
		return;
	}
	switch (s.tx) {
	case TX_ACCESS:
		tx_access(now);
		break;
	case TX_WAKE:
		if (!before(now, s.deadline)) {	// tx_done never came: listen anyway
			wake_listen(true);
			s.tx = TX_WAKE_LISTEN;
			s.deadline = now + DMR_CALL_WAKEUP_LISTEN_MS;
		}
		break;
	case TX_WAKE_LISTEN:
		if (s.rpt_seen && (int32_t)(s.rpt_last_ms - s.wake_sent_ms) >= 0 && repeater_up(now)) {
			s.dirty = true;
			if (!s.ptt && !s.data_active) {
				s.tx = TX_NONE;	// PTT let go during the wake-up: the repeater is up, nothing more to send
				s.view.wake_admits++;	// but the user hears that it would have gone through
				s.wake_listening = false;	// the transmitter comes off with the phase (radio_sm), not keyed again
				break;
			}
			// Here, while the receiver is still on: the transmit set-up that wake_listen(false) restores can be deaf
			if (slot_unverified(now))
				break;
			wake_listen(false);
			s.tx = TX_ACCESS;
			tx_access(now);
		} else if (!before(now, s.deadline))
			tx_wakeup(now);
		break;
	case TX_PERMIT: {
		uint32_t held = now - s.permit_ms;

		if (voice_channel_busy(now) || tscc_refuses(now) || (s.cfg.rmo && !repeater_up(now))) {
			// A call began in the hold: access again, as if it had been there at PTT (through a repeater the key-up
			// is impolite, so it would go over the call). A new permit plays once the channel is free. The hold can
			// outlast DMR_CALL_REPEATER_HOLD_MS: a repeater that dropped in it is woken again, not keyed blind
			s.tx = TX_ACCESS;
			s.permit_done = false;
			s.dirty = true;
			tx_access(now);
		} else if (held >= DMR_CALL_PERMIT_MAX_MS ||
		    (held >= s.cfg.permit_hold_ms && !(s.cfg.permit_busy != NULL && s.cfg.permit_busy())))
			tx_start_voice(now);
		break;
	}
	case TX_ON: {
		// PTT release and the time-out end the call at a superframe boundary, which only a modem that sends bursts
		// reaches: one without slot timing would hold us here, keyed, for good. Through a repeater, before the first
		// slot, the modem's own aligned-start timeout (1.5 s and a tick) must come first, so its refusal wakes the
		// repeater (tx_rewake): with an encoder slow to start, the last burst queued is the headers at the start
		uint32_t stall_ms = DMR_CALL_TX_STALL_MS;

		if (tx_timed_out(now)) {
			// If slot timing slipped with a new A still in flight, abort instead of draining it.
			if (!s.started || (s.voice_index && s.queued >= s.started + s.voice_index)) {
				tx_deny(DMR_TX_ERR_TIMEOUT);
				break;
			}
			tx_stop();
			s.tot_hit = true;
		}

		// Listening through a repeater, no burst of its for DMR_CALL_TX_DROP_MS while our voice goes out: it dropped
		// as we keyed (its hang ended, issue 538) and takes nothing but a wake-up now. End the over, wake it (at
		// DMR_EV_TX_DONE, tx_rewake), and start again once per key-up. Another drop ends the over with an error.
		// Ended with its terminator, not aborted: the HR_C5000's first burst after a voice burst cut short went out
		// with a payload no receiver decoded, and the wake-up's CSBK was lost
		// The same before our first burst: an aligned start waits for the repeater's slot, and a repeater that dropped
		// as we keyed (its last bursts taken as the answer to our wake-up) gives none. Wake it again then, not at the
		// modem's own timeout (1.5 s, longer than a short key-up). Later than under the over: after our wake-up the
		// HR_C5000 at times hears nothing of a repeater that is up until the modem searches again (every 240 ms), and
		// woken again at 240 ms, the repeater that had answered got a second wake-up and our voice came 0.7 s late
		if (s.tx_listening && s.started == 0 && !s.rewoken && s.ptt &&
		    elapsed(now, s.tx_heard_ms, true, DMR_CALL_TX_START_DROP_MS)) {
			stats.tx_rpt_drops++;
			s.modem->tx_abort();
			if (tx_rewake(now))
				break;
		}
		if (s.tx_listening && s.started != 0 && s.ptt && !s.stop_req &&
		    elapsed(now, s.tx_heard_ms, true, DMR_CALL_TX_DROP_MS)) {
			stats.tx_rpt_drops++;
			s.tx_end_ms = now;	// what the repeater sends from our ID next is this over's echo (rx_accept)
			s.tx_end_seen = true;
			s.drop_wait = true;
			s.stop_req = true;
			tx_fill(now);
			break;
		}
		if (s.cfg.rmo && s.started == 0)
			stall_ms += DMR_CALL_TX_ALIGN_GRACE_MS;
		if (elapsed(now, s.tx_progress_ms, true, stall_ms)) {
			// Through a repeater, a start that never got a slot (no timing at all, so the modem's own wait never ran
			// out): wake the repeater again, as for a start the modem gave up (tx_rewake)
			if (s.cfg.rmo && s.started == 0 && !s.rewoken && s.ptt) {
				s.modem->tx_abort();
				if (tx_rewake(now))
					break;
			}
			tx_deny(DMR_TX_ERR_STALLED);
			break;
		}
		tx_fill(now);
		break;
	}
	case TX_END:
		if (!before(now, s.deadline)) {
			s.modem->tx_abort();	// tx_done overdue
			if (!tx_rewake(now))
				tx_finished(now);
		}
		break;
	case TX_DATA:
		if (!before(now, s.deadline))
			tx_deny(DMR_TX_ERR_TIMEOUT);
		else
			tx_data_fill(now);
		break;
	case TX_DATA_END:
		if (!before(now, s.deadline))
			data_end(DMR_TX_OK);	// tx_done overdue: the bursts went (data_end aborts the modem)
		break;
	default:
		break;
	}
}

// --- Events (consumer) ---

// The reverse channel (ETSI TS 102 361-2 6.3; TS 102 361-4 6.4.14, 6.4.15.2): while our voice goes out, a cease command
// or cease request ends the over after burst F with a terminator (tx_fill's stop_req), and PTT must be released before
// the next. A dedicated RC burst (BPTC, CRC-7 and color code checked) is obeyed the first time: the sender may send it
// only once (-2 6.3.5). One embedded in a voice burst F is checked by its 7-bit CRC alone, which an ordinary burst F's
// null fragment passes once in 128, so it needs a second within DMR_CALL_RC_CONFIRM_MS; the site repeats it every
// 360 ms. So does a dedicated one the modem is less sure of (DMR_RC_WEAK). A cease request is handled like a cease
// command, under the same rule. Power commands are only counted: the radio keeps the power it was set to
static void rc_heard(uint32_t arg, uint32_t now)
{
	int c = dmrFecRcInfoDecode((uint16_t)(arg & 0x7FFu));

	if (c < 0) {
		stats.rc_bad++;
		return;
	}
	stats.rc_good++;
	stats.rc_last = (uint8_t)c;
	if ((c != DMR_RC_CEASE && c != DMR_RC_CEASE_REQUEST) || s.tx != TX_ON || s.stop_req)
		return;
	bool confirm = ((arg >> 16) & (DMR_RC_EMBEDDED | DMR_RC_WEAK)) != 0;

	if (!confirm || (s.rc_cease_ms != 0 && (uint32_t)(now - s.rc_cease_ms) <= DMR_CALL_RC_CONFIRM_MS)) {
		s.stop_req = true;
		s.ceased = true;
		stats.rc_ceased++;
		s.dirty = true;
	}
	s.rc_cease_ms = now | 1u;
}

static void handle_event(evq_item_t *it, const evq_item_t *next, uint32_t now)
{
	switch (it->kind) {
	case DMR_EV_BURST_RX:
		if (it->has_burst) {
#if DMR_RX_TRACE
			tr_begin();
#endif
			if (it->burst.lc_bad && s.cfg.listen.accept_bad_crc)
				dmr_lc_to_standard(it->burst.lc);
			rx_burst(&it->burst, now, it->arg, next);
#if DMR_RX_TRACE
			tr_add(tr_burst(&it->burst), it->ts, it->arg, now);
#endif
		}
		break;
	case DMR_EV_VOICE_LOST:
#if DMR_RX_TRACE
		tr_begin();
#endif
		if (s.rx == RXC_PLAY && !transmitting() && (it->ts == 0 || s.call_ts == 0 || it->ts == s.call_ts)) {
			// The next burst is concealed now; if it still comes, the repeat rule drops it (same index)
			sink_lost(DMR_AMBE_FRAMES_PER_BURST);
			if (s.have_index)
				s.next_index = (uint8_t)((s.next_index + 1) % 6);
		}
#if DMR_RX_TRACE
		tr_add('L', it->ts, it->arg, now);
#endif
		break;
	case DMR_EV_TX_SLOT_STARTED:
		if (transmitting()) {
			s.started++;
			s.tx_slot_ms = now;
			s.tx_progress_ms = now;
			if (s.tx == TX_ON && s.started == 1)
				s.tx_heard_ms = now;	// the drop check's reference until the repeater is heard
		}
		break;
	case DMR_EV_RC:
		rc_heard(it->arg, now);
		break;
	case DMR_EV_ACTIVITY:
		// A burst the driver keeps (a call not joined yet) counts as one delivered of our color code
		s.cc_heard_ms = now;
		s.cc_heard = true;
		if (transmitting()) {
			stats.rx_in_tx++;
			if (s.cfg.rmo)
				tx_repeater_heard(now);
			break;
		}
		if (it->ts == 0 || it->ts == s.cfg.ts || s.cfg.listen.both_ts || sfr_user()) {
			activity(now, it->ts != 0, false);
		}
		break;
	case DMR_EV_TX_REJECTED:
		if (tx_rewake(now))
			break;
		if (transmitting())
			tx_deny(DMR_TX_ERR_REJECTED);
		break;
	case DMR_EV_TX_DONE:
		s.air_end_ms = now;
		s.air_end_seen = true;
		if (tx_rewake(now)) {
			break;
		} else if (s.tx == TX_END) {
			tx_finished(now);
		} else if (s.tx == TX_DATA_END) {
			data_end(DMR_TX_OK);
		} else if (s.tx == TX_WAKE && s.started != 0) {
			// Only once our CSBK went: a refused voice start's DMR_EV_TX_DONE follows its DMR_EV_TX_REJECTED, after
			// tx_rewake already sent us here
			wake_listen(true);
			s.tx = TX_WAKE_LISTEN;
			s.deadline = now + DMR_CALL_WAKEUP_LISTEN_MS;
		} else if (s.tx == TX_WAKE && !s.modem->is_transmitting()) {
			// Our CSBK's transmission ended without its slot (not a stale DMR_EV_TX_DONE: ours would still be
			// sending): it never went on air. The next try at once, not after DMR_CALL_TX_DONE_GUARD_MS
			stats.tx_wake_lost++;
			s.tx = TX_WAKE_LISTEN;
			s.deadline = now;
		}
		break;
	case DMR_EV_SYNC_LOST:
#if CONFIG_DMR_AES
		// The slot counter stood still from the loss until the sync is found again: a PI header from before it is
		// no longer a place to count slots from (crypt_advance)
		s.crypt_pi_slot = s.pi_pending_slot = 0;
#endif
		s.le_burst_slot = 0;	// a restart can move the slot counter to the other slot: it places nothing before it
		if (!transmitting()) {
			bool cut = s.rx != RXC_NONE;
			bool at_start = cut && !s.rx_voice_heard;
			if (cut)
				stats.rx_end_sync++;
			rx_end(now);
			if (at_start) {
				// Lost before any voice: a receiver restart at the call's start, its headers may come back. A
				// call lost later (its terminator missed) and the same talker's next over are two calls. A second
				// loss with no call open keeps the first one's (rx_end clears it)
				s.rx_sync_cut = true;
			}
		}
		break;
	default:
		break;
	}
}

// --- API ---

void dmr_call_config_default(dmr_call_config_t *cfg)
{
	memset(cfg, 0, sizeof(*cfg));
	cfg->cc = 1;
	cfg->ts = 1;
	cfg->talk_target.id = 9;
	cfg->access = DMR_ACCESS_POLITE_CC;
	cfg->reply_window_s = DMR_CALL_REPLY_WINDOW_S;
	cfg->wakeup_attempts = DMR_CALL_WAKEUP_ATTEMPTS;
	cfg->fade_ms = DMR_CALL_FADE_MS;
	cfg->cc2 = -1;
}

void dmr_call_init(const hal_dmr_modem_t *modem)
{
	memset(&s, 0, sizeof(s));
	evq_reset();
	evq_drops = 0;
	memset(&stats, 0, sizeof(stats));
	evq_drops_base = tx_underruns_base = 0;
	tick_count = 0;
	s.slc_n = slc_good;	// a short LC from before is no carrier of ours
	s.modem = modem;
	dmr_call_config_default(&s.cfg);
	s.view.cc = s.cfg.cc;
	s.view.ts = s.cfg.ts;
}

void dmr_call_set_voice(const dmr_voice_sink_t *sink, const dmr_voice_source_t *source)
{
	s.sink = sink;
	s.source = source;
}

// Through a repeater the modem keeps to our slot, unless the monitor hears both or a trunked control channel is
// received on both
static int8_t lock_slot(void)
{
	return s.cfg.rmo && !s.cfg.listen.both_ts && !s.cfg.both_slots ? (int8_t)s.cfg.ts : 0;
}

static void modem_config(dmr_config_t *mc)
{
	mc->own_id = s.cfg.own_id;
	mc->cc = (int8_t)s.cfg.cc;
	mc->access = s.cfg.access;
	mc->repeater = s.cfg.rmo;
}

static int8_t modem_cc_filter(void)
{
	bool two_cc = sfr_user() && s.cfg.cc2 >= 0 && s.cfg.cc2 != s.cfg.cc;	// an ERDM user: the stack filters

	return (s.cfg.listen.any_cc || s.cfg.access == DMR_ACCESS_POLITE_ALL || two_cc) ? -1 : (int8_t)s.cfg.cc;
}

static void modem_apply(void)
{
	dmr_config_t mc;

	modem_config(&mc);
	// A slot change on the same channel (a trunked call on the control channel's carrier, the other slot of a
	// repeater) keeps the modem's sync: a restart would search again and miss the call's start
	if (!s.mc_ok || mc.own_id != s.mc.own_id || mc.cc != s.mc.cc || mc.access != s.mc.access ||
	    mc.repeater != s.mc.repeater) {
		s.modem->configure(&mc);
		s.mc = mc;
		s.mc_ok = true;
	}
	s.modem->set_cc_filter(modem_cc_filter());
	s.modem->rx_lock_slot(lock_slot());
}

static void view_update(uint32_t now);

static void call_moved(void)
{
	// The call heard there ends now, in the view too: the same color code and slot here aren't that call
	rx_end(s.now);
	s.rx_left = true;
	s.pi_pending = false;
	s.tscc_seen = s.slc_trunk = false;	// the carrier there is another one
	uint32_t slc, bad;
	s.slc_n = dmr_call_short_lc(&slc, &bad);
	le_reset();	// nor is a burst held there the first half of a pair here
	view_update(s.now);
}

void dmr_call_moved(void)
{
	// Bursts still in the queue were heard there too
	for (uint8_t i = evq_tail; i != __atomic_load_n(&evq_head, __ATOMIC_ACQUIRE); i++)
		evq[i & (DMR_CALL_EVQ_DEPTH - 1)].has_burst = false;
	call_moved();
	if (s.modem != NULL && s.modem->rx_moved != NULL)
		s.modem->rx_moved();
}

void dmr_call_configure(const dmr_call_config_t *cfg)
{
	// End reception before dropping its reply, even when the next memory has the same modem settings.
	bool moved = cfg->memory && s.cfg.memory && cfg->memory != s.cfg.memory;
	bool rf_change = !s.configured || moved || cfg->cc != s.cfg.cc || cfg->ts != s.cfg.ts || cfg->rmo != s.cfg.rmo ||
			 cfg->access != s.cfg.access || cfg->crypt_ctx != s.cfg.crypt_ctx ||
			 cfg->tx_crypt_alg != s.cfg.tx_crypt_alg || cfg->tx_crypt_key_id != s.cfg.tx_crypt_key_id ||
			 cfg->own_id != s.cfg.own_id || cfg->sfr_user != s.cfg.sfr_user || cfg->tx_sync != s.cfg.tx_sync ||
			 cfg->rx_sync != s.cfg.rx_sync || cfg->sfr_rx != s.cfg.sfr_rx || cfg->cc2 != s.cfg.cc2 ||
			 cfg->both_slots != s.cfg.both_slots;
	// Digital monitor on or off widens or narrows what the modem passes, on the same channel: the call being heard
	// and the reply window stay (a call heard as not ours plays at once, rx_recheck)
	bool filter_change = cfg->listen.any_cc != s.cfg.listen.any_cc || cfg->listen.both_ts != s.cfg.listen.both_ts;
	// A trunked system off a call on the same channel and slot (a lent TSCC slot): that call isn't heard any more
	bool silenced = cfg->listen.none && !s.cfg.listen.none && s.rx != RXC_NONE;
	bool target_change = !same_target(cfg->talk_target, s.cfg.talk_target);

	if (rf_change && s.configured) {
		if (s.data_active && s.modem)
			data_end(DMR_TX_ERR_REJECTED);
		if (transmitting() && s.modem)
			s.modem->tx_abort();
		if (s.tx == TX_ON)
			source_end();
		if (s.tx != TX_NONE)
			s.tx = s.ptt ? TX_DENIED : TX_NONE;
		rx_end(s.now);
		call_moved();
		s.rpt_seen = s.rpt_bursts = s.rpt_other = false;
		s.rpt_data_seen = false;
		s.dmo_own_data_seen = false;
	}
	s.cfg = *cfg;
	if (s.cfg.ts != 2)
		s.cfg.ts = 1;
	s.cfg.cc &= 0x0F;
	if (s.cfg.reply_window_s > 30)
		s.cfg.reply_window_s = 30;
	if (s.cfg.reply_window_private_s > 30)
		s.cfg.reply_window_private_s = 30;
	s.cfg.tx_alias[DMR_TA_TEXT_MAX] = '\0';
	if (rf_change || target_change)
		s.reply_set = false;	// temporary state ends with the channel (docs/ux 1)
#if CONFIG_DMR_TRUNK
	s.expect = false;
#endif
	s.configured = true;
	s.view.cc = s.cfg.cc;
	s.view.ts = s.cfg.ts;
	s.view.rmo = s.cfg.rmo;
	s.dirty = true;
	// Digital monitor off with a call heard on the other slot or in another color code: only the channel's slot and
	// code are heard now (the modem's slot lock and code filter, the burst filter here), so that call ends, and one
	// still on the channel's slot and code is reported again. Only a known slot (rx_ts): a direct mode label can be a
	// guess, and nothing drops such a call after the change, so ending it would only cut it and join it again
	bool slot_left = !s.cfg.listen.both_ts && s.view.rx_ts != 0 && s.view.rx_ts != s.cfg.ts && !sfr_user();
	bool cc_left = !s.cfg.listen.any_cc && s.rx_cc_known && s.view.rx_cc != s.cfg.cc &&
		       !(sfr_user() && s.cfg.cc2 >= 0 && s.view.rx_cc == s.cfg.cc2);
	bool narrowed = (filter_change && !rf_change && s.rx != RXC_NONE && (slot_left || cc_left)) ||
			(silenced && !rf_change);
	if (narrowed) {
		rx_end(s.now);
		call_moved();	// not heard any more: voice with no LC now is another call's
	}
	if (s.running && (rf_change || filter_change))
		modem_apply();
	// The call ended above may still be on the air: the modem reports it again, with its LC (issue 1759)
	if (s.running && (rf_change || narrowed) && s.modem->rx_call_ended)
		s.modem->rx_call_ended();
	if (!rf_change && s.rx == RXC_OTHER)
		rx_recheck(s.now);
}

#if CONFIG_DMR_TRUNK
void dmr_call_expect(bool group, uint32_t dst, uint32_t src)
{
	dmr_lc_t l = { .flco = group ? DMR_FLCO_GROUP_VOICE : DMR_FLCO_UNIT_VOICE, .dst = dst, .src = src };

	uint8_t lc[sizeof(s.expect_lc)];
	dmr_lc_pack(&l, lc);
	if (memcmp(lc, s.expect_lc, sizeof(lc)) != 0) {
		s.pi_pending = false;	// the last call's
		if (s.rx == RXC_NONE)
			le_reset();
	}
	memcpy(s.expect_lc, lc, sizeof(lc));
	s.expect = true;
	s.expect_f = false;
}
#endif

bool dmr_call_start(void)
{
	dmr_config_t mc;

	if (!s.modem)
		return false;
	if (s.running)
		return true;
	evq_reset();
	le_reset();	// the slot count starts over
	modem_config(&mc);
	if (!s.modem->start(&mc, on_event, NULL))
		return false;
	s.running = true;
	s.mc = mc;
	s.mc_ok = true;
	s.modem->set_cc_filter(modem_cc_filter());
	s.modem->rx_lock_slot(lock_slot());
	s.dirty = true;
	return true;
}

void dmr_call_stop(void)
{
	if (!s.running)
		return;
	if (s.data_active)
		data_end(DMR_TX_ERR_REJECTED);
	if (transmitting())
		s.modem->tx_abort();
	if (s.tx == TX_ON)
		source_end();
	s.tx = TX_NONE;
	s.wake_listening = false;
	rx_end(s.now);
	s.rpt_data_seen = false;
	s.dmo_own_data_seen = false;
	s.modem->stop();
	s.running = false;
	s.view.state = DMR_CALL_STATE_IDLE;	// the poll doesn't update the view of a stopped stack
	s.view.phase = DMR_CALL_PHASE_IDLE;
	evq_reset();
	s.dirty = true;
}

void dmr_call_ptt(bool down)
{
	s.ptt = down;
}

void dmr_call_set_tx_gps(const dmr_gps_t *gps)
{
	s.tx_gps_set = gps != NULL;
	if (gps)
		s.tx_gps = *gps;
}

// The view changes only when a window was running: a scan calls this on every step
void dmr_call_reply_cancel(void)
{
	if (s.reply_set) {
		s.reply_set = false;
		s.dirty = true;
	}
}

// Data or CSBK bursts heard lately on our slot: RX in the view, though no call is running (they don't set s.rx)
static bool data_receiving(uint32_t now)
{
	return !elapsed(now, s.last_data_ms, s.data_seen, fade_ms());
}

static void view_update(uint32_t now)
{
	dmr_call_view_t *v = &s.view;
	uint8_t state, phase;

	if (transmitting() || s.tx == TX_WAKE_LISTEN || s.tx == TX_PERMIT)
		state = DMR_CALL_STATE_TX;
	else
		state = s.rx != RXC_NONE || data_receiving(now) ? DMR_CALL_STATE_RX : DMR_CALL_STATE_IDLE;

	switch (s.tx) {
	case TX_ACCESS:		// a burst list waiting for the slot is the list's, as during its wake-up
		phase = s.data_active ? DMR_CALL_PHASE_TX_DATA : DMR_CALL_PHASE_TX_ACCESS;
		break;
	case TX_PERMIT:		// still receiving: not on air yet
		phase = DMR_CALL_PHASE_TX_PERMIT;
		break;
	case TX_WAKE:
	case TX_WAKE_LISTEN:
		phase = s.data_active ? DMR_CALL_PHASE_TX_DATA : DMR_CALL_PHASE_TX_WAKEUP;
		break;
	case TX_ON:
		phase = DMR_CALL_PHASE_TX_VOICE;
		break;
	case TX_END:
		phase = DMR_CALL_PHASE_TX_ENDING;
		break;
	case TX_DENIED:
		phase = DMR_CALL_PHASE_TX_DENIED;
		break;
	case TX_DATA:
	case TX_DATA_END:
		phase = DMR_CALL_PHASE_TX_DATA;
		break;
	default:
		phase = s.rx == RXC_PLAY ? DMR_CALL_PHASE_RX_VOICE
					 : (s.rx == RXC_OTHER ? DMR_CALL_PHASE_RX_BUSY : DMR_CALL_PHASE_IDLE);
		break;
	}

	bool reply = reply_running(now);
	uint8_t reply_s = reply ? (uint8_t)((s.reply_until - now + 999u) / 1000u) : 0;
	dmr_target_t target = effective_target(now);
	bool rpt = s.cfg.rmo && repeater_up(now);
	bool tscc = tscc_heard(now);
	uint32_t call_ms = 0;

	if ((state != DMR_CALL_STATE_IDLE) && (s.rx != RXC_NONE || s.tx == TX_ON || s.tx == TX_END))
		call_ms = now - v->call_start_ms;

	if (state != v->state || phase != v->phase || reply != v->reply_active || reply_s != v->reply_s ||
	    !same_target(target, v->tx_target) || rpt != v->repeater_up || tscc != v->tscc ||
	    call_ms / 1000u != v->call_ms / 1000u ||
	    evq_drops != v->evq_overflows)
		s.dirty = true;
	v->state = state;
	v->phase = phase;
	v->reply_active = reply;
	v->reply_s = reply_s;
	v->tx_target = target;
	v->repeater_up = rpt;
	v->tscc = tscc;
	v->call_ms = call_ms;
	v->evq_overflows = evq_drops;
	if (s.dirty) {
		v->serial++;
		s.dirty = false;
	}
}

static void ptt_check(uint32_t now_ms)
{
	if (s.ptt != s.ptt_seen) {
		s.ptt_seen = s.ptt;
		if (s.ptt)
			tx_ptt_pressed(now_ms);
		else
			tx_ptt_released();
	}
}

void dmr_call_poll(uint32_t now_ms)
{
	s.now = now_ms;
	if (s.reply_set && !before(now_ms, s.reply_until)) {
		s.reply_set = false;	// run out: its deadline is not compared again (24.8 days later it would read as ahead)
	}
	if (s.running) {
		uint8_t head = __atomic_load_n(&evq_head, __ATOMIC_ACQUIRE);

		while (evq_tail != head) {
			uint8_t next = (uint8_t)(evq_tail + 1);
			const evq_item_t *following = next == head ? NULL : &evq[next & (DMR_CALL_EVQ_DEPTH - 1)];

			handle_event(&evq[evq_tail & (DMR_CALL_EVQ_DEPTH - 1)], following, now_ms);
			__atomic_store_n(&evq_tail, next, __ATOMIC_RELEASE);
		}

		uint32_t tc = __atomic_load_n(&tick_count, __ATOMIC_ACQUIRE);

		if (tc != s.tick_seen) {
			s.tick_seen = tc;
			// Slot number toggling: a repeater's CACH. Not while a transmission waits for its first slot: the
			// modem's slot numbers then come from the timing it last had, and kept a repeater that had dropped
			// "up", so the start was never woken (issue 524)
			// Nor where the modem gives the repeater's bursts (receiving, or listening between ours): they say it is
			// up, its slot numbers don't. The modem keeps those running on the timing it last had, and a repeater
			// that had dropped counted as up for a key-up 0.6 s later, or as answering a wake-up (issue 538)
			// And never on their own: they only hold a repeater its bursts already showed up (through our over, when
			// nothing between our bursts is heard). The HR_C6000 labels slots from its CACH TC reads, which noise
			// gives too: on a duplex channel with nothing on its output, a repeater no burst had ever shown came up
			// from them 7 to 19 s after the channel was selected, and a key-up then skipped its wake-up (issue 721)
			// A modem whose ticks are CACHs heard (cach_ticks) reports no idle bursts: there they are the repeater's
			// only sign, and noise doesn't give them. A CACH has no color code, so not while another system's
			// outbound is what was last heard: with the CACHs alone it counted as ours (issue 2004)
			bool other = s.rpt_other && !elapsed(now_ms, s.rpt_other_ms, true, DMR_CALL_REPEATER_HOLD_MS);

			if (s.cfg.rmo && tick_alt > 3 && (MODEM_CACH_TICKS || repeater_up(now_ms)) && !tx_waiting() && !other &&
			    !(s.rpt_bursts && !MODEM_CACH_TICKS && (!transmitting() || s.tx_listening))) {
				s.rpt_last_ms = now_ms;
				s.rpt_seen = true;
			}
		}
		// A new short LC (modems that report it): whether this carrier is a trunked site's (tscc_heard)
		uint32_t slc, bad, n = dmr_call_short_lc(&slc, &bad);

		if (n != s.slc_n) {
			uint8_t slco = (uint8_t)((slc >> 24) & 0x0Fu);

			s.slc_n = n;
			s.slc_trunk = slco == DMR_SLCO_C_SYS_PARMS || slco == DMR_SLCO_P_SYS_PARMS;
		}
	}

#if DMR_RX_TRACE
	if (tr.n && elapsed(now_ms, tr.last_ms, true, TRACE_IDLE_MS))
		tr_flush();
#endif

#if CONFIG_SFR
	if (s.vq_n)
		dual_drain(now_ms);
#endif
	// Fade: no burst on the call for a while ends it. The call may still be on the air past a gap (a receiver restart
	// on a filter change, digital monitor on or off): the modem reports it again, with its LC
	if (s.rx != RXC_NONE && elapsed(now_ms, s.last_rx_ms, true, fade_ms())) {
		stats.rx_end_fade++;
		rx_end(now_ms);
		if (s.running && s.modem->rx_call_ended)
			s.modem->rx_call_ended();
	}
	if (s.le_active && elapsed(now_ms, s.le_last_ms, true, fade_ms()))
		le_reset();

	ptt_check(now_ms);
	if (s.running) {
		tx_poll(now_ms);
		// A burst list that ended under a held PTT (data_end): its over starts in this poll. Off the air for a poll,
		// the stack lets the radio task release the board's keying, and that over went out unkeyed
		ptt_check(now_ms);
	}
	view_update(now_ms);
}

const dmr_call_view_t *dmr_call_view(void)
{
	return &s.view;
}

bool dmr_call_channel_clear(uint32_t now_ms)
{
	if (transmitting() || s.rx != RXC_NONE)
		return false;
	if (!s.cfg.rmo)
		return elapsed(now_ms, s.last_activity_ms, s.activity_seen, DMR_CALL_LBT_DMO_MS);
	return elapsed(now_ms, s.last_activity_ms, s.activity_seen, DMR_CALL_LBT_RMO_MS) &&
	       elapsed(now_ms, s.last_call_end_ms, s.call_end_seen, DMR_CALL_RMO_HANG_MS);
}

bool dmr_call_last_activity(uint32_t *ms, bool slot_known)
{
	*ms = slot_known ? s.slot_activity_ms : s.last_activity_ms;
	return slot_known ? s.slot_activity_seen : s.activity_seen;
}

bool dmr_call_last_heard(uint32_t *ms)
{
	*ms = s.cc_heard_ms;
	return s.cc_heard;
}

void dmr_call_tx_alias(char out[DMR_TA_TEXT_MAX + 1])
{
	memcpy(out, s.cfg.tx_alias, DMR_TA_TEXT_MAX + 1);
	out[DMR_TA_TEXT_MAX] = '\0';
}

void dmr_call_get_stats(dmr_call_stats_t *out)
{
	*out = stats;
	out->tx_underruns = s.view.tx_underruns - tx_underruns_base;
	out->evq_overflows = evq_drops - evq_drops_base;
}

void dmr_call_reset_stats(void)
{
	memset(&stats, 0, sizeof(stats));
	tx_underruns_base = s.view.tx_underruns;
	evq_drops_base = evq_drops;
}

void dmr_call_set_wake_listen(void (*fn)(bool listen))
{
	wake_listen_fn = fn;
}

// Told before the board keys: its tx() then only arms, and the first burst's wake_listen(false) keys
void dmr_call_key_listening(void)
{
	if (s.cfg.rmo && RFOUNDRY_PACKET_MODEM && wake_listen_fn != NULL) {
		s.wake_listening = true;
		wake_listen_fn(true);
	}
}

void dmr_call_key_refused(void)
{
	wake_listen(false);
}

void dmr_call_set_wake(void (*fn)(void))
{
	wake_fn = fn;
}

void dmr_call_set_data_rx(dmr_data_rx_fn fn, void *ctx)
{
	s.data_rx = fn;
	s.data_rx_ctx = ctx;
}

bool dmr_call_data_tx(const dmr_data_source_t *src)
{
	if (!s.modem || !s.running || !s.configured || s.tx != TX_NONE || s.ptt || s.data_active || src == NULL ||
	    src->next == NULL || modem_fault())
		return false;
	s.data = *src;
	s.data_active = true;
	s.data_staged = false;
	s.tx_since = s.now;
	s.key_listened = s.wake_listening;
	s.wake_tries = 0;
	s.view.tx_released = false;	// a new transmission: a wake-up isn't the last call's tail
	s.dirty = true;
	TR_TX(src->tag, false, src->count, 0);
	if (s.cfg.rmo && !repeater_up(s.now)) {
		tx_wakeup(s.now);
	} else if (s.cfg.rmo) {
		s.slot_waiting = false;
		s.tx = TX_ACCESS;	// through the repeater only once the modem has settled the slot numbering (slot_unverified)
		tx_access(s.now);
	} else {
		tx_start_data(s.now);
	}
	return true;
}

bool dmr_call_data_busy(void)
{
	return s.data_active;
}

void dmr_call_set_rx_tap(dmr_rx_tap_fn fn, void *ctx)
{
	s.rx_tap = fn;
	s.rx_tap_ctx = ctx;
}

uint32_t dmr_call_ticks(int8_t *ts)
{
	if (ts)
		*ts = tick_ts;
	return __atomic_load_n(&tick_count, __ATOMIC_ACQUIRE);
}

uint32_t dmr_call_short_lc(uint32_t *slc, uint32_t *bad)
{
	uint32_t n = __atomic_load_n(&slc_good, __ATOMIC_ACQUIRE);
	*slc = __atomic_load_n(&slc_last, __ATOMIC_RELAXED);
	*bad = __atomic_load_n(&slc_bad, __ATOMIC_RELAXED);
	return n;
}

uint8_t dmr_call_tick_at(uint32_t n, int8_t *ts)
{
	uint32_t now = __atomic_load_n(&tick_count, __ATOMIC_ACQUIRE);
	if (n == 0 || n > now || now - n >= TICK_RING - 1u) {
		*ts = 0;	// not counted yet, or written over (one entry kept spare for the producer)
		return 0;
	}
	uint8_t v = tick_ring[n % TICK_RING];
	*ts = (int8_t)(v & 3u);
	return (uint8_t)(v >> 2);
}
