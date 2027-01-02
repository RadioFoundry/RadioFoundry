// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
#include <stddef.h>
#include <string.h>
#include "sct_dmr.h"
#include "sct_pkt.h"
#include "debuglink/dlog.h"
#include "dmr/call/dmr_lc.h"
#include "dmr/fec/dmrFec.h"

#define TXQ_DEPTH	8
#define LC_BYTES	9
// DMR_CALL_OPTION byte 0 bits 1-0: direct mode without the reverse channel, for both: the MS side of a repeater is
// bursts too
#define TRAFFIC_MASK	0x03
#define TRAFFIC_DIRECT	0x01
// DMR_CALL_OPTION byte 3 bit 5: frames that fail their FEC or CRC are reported (PROP bit 6), not dropped. Some
// trunked control channels send only CSBKs that fail the standard CRC
#define OPT3_REPORT_BAD	0x20
// REPORT_FIELD bits the engine needs: NEW_EVENT (7), DMR_FLC (6), DMR_CSBK (5), slot type and EMB (0)
#define REPORT_FIELD	0xE1
#define SCT_DMR_MODE_WAIT_MS	40	// the Packet Interface's answer time for a field
#define SCT_DMR_END_OUT_MS	800	// HAL_VF_REPEAT: a call's terminators are out by then: its superframe's rest goes first
#define SCT_DMR_ENDS		2	// ... and so many go out: the rest of a hang time passes without a burst
#define SCT_DMR_RESTART_MS	1000	// a chip that keeps restarting gets a start this often at most
#define WORK_MODE_RX		1
#define WORK_MODE_TX		2
#define WORK_MODE_DUPLEX	3	// both at once (HAL_VF_REPEAT)
#define CR_UNSENT	0xFF	// CARRIER_READY not sent since the chip went to receive
#define PLAY_FRAMES	4	// 72-bit frames a CHAN_D block holds for the vocoder (80 ms)
#define PLAY_FRAME_BYTES	9
#define PLAY_SYNC_MS	5	// a ring play's block after the chip's report
#define PLAY_Q		16	// frames held for the vocoder: a mode's frames come in bursts (YSF 5 each 100 ms)
#define PLAY_START	12	// frames held before the first blocks: past one YSF burst, so no later block runs short
#define VOCODER_IO_MCU_IN	0x08	// VOCODER_IO_SET bit 3: the decoder's frames come from the MCU
#define VOCODER_IO_MCU_OUT	0x10	// VOCODER_IO_SET bits 5-4 01: the encoder's frames go to the MCU
#define CHAN_D_CTL_LEN		0xFF	// CHAN_D with this length byte carries one control byte, not frames
#define CHAN_D_CTL_4FRAMES	0x00	// ... the encoder's block: four 9-byte frames (modem-sct.md 7)
#define REC_FRAMES		6	// encoder frames held for the MCU: a block (80 ms) and 40 ms of the MCU's lag
#define VOCODER_IO_DEMOD_OUT	0x04	// VOCODER_IO_SET bit 2: the demodulator's frames to the MCU, the decoder still plays
#define VOCODER_IO_MOD_IN	0x40	// VOCODER_IO_SET bit 6: the modulator's frames come from the MCU
// A play over the symbol ring's receive (section 7.1 of modem-sct.md): data memory words the chip clears on its own
#define W_DEC_RUN		0xF006u	// 2: the decoder takes a frame every 20 ms
#define W_DEC_IO		0x3D61u	// VOCODER_IO_SET's value as the chip keeps it
#define W_PLAY_IDX		0x2A93u
#define W_PLAY_RD		0x2A96u
#define W_PLAY_WR		0x36CEu
#define MEMORY_RW		0x3Fu
#define VF_FRAMES		32	// voice frames held (voice_frames): a full TX queue's and a block's
#define VF_BURST		(DMR_VOICE_BYTES / PLAY_FRAME_BYTES)
#define VF_BLOCK_MS		80	// a CHAN_D block: PLAY_FRAMES frames of 20 ms
#define VF_TX_PRIME		2	// blocks the modulator gets at the first voice burst, then one each VF_BLOCK_MS
// A voice burst waits this long past its time for the block with its frames. The chip reports four frames per 80 ms
// block and a burst takes three per 60 ms, so a burst's last frame comes up to a block after its time, plus the
// chip's delay: 70 ms measured on a radio (issue 1731). Less, and a burst that gave up took silence, and every
// burst after it carried frames from an earlier position
#define VF_RX_WAIT_MS		(VF_BLOCK_MS + 40)
// The host PCM stream (pcm_start, modem-sct.md 7.3). A block is field 0x00: `00 A0` (160 words) and the samples. The
// chip sends the microphone's in a report (TYPE 0x20), samples LSB first; the MCU sends the speaker's as a control
// write (TYPE 0), samples MSB first. The chip asks for each speaker block with a report of field 0x00 and one byte
#define PCM_FIELD		0x00
// No microphone block or speaker request this long while the stream is open (one each 20 ms): the stream stalled.
// Each stall sets the stream up again and counts a miss; three in a row are a fault even when the chip acks the setup
#define PCM_STALL_MS		200
#define PCM_COUNT_HI		0x00
#define PCM_COUNT_LO		0xA0
#define PCM_HDR			(SCT_HDR_BYTES + 3)	// header, field ID and count: 9 bytes before the samples
#define PCM_BYTES		(AUDIO_BLOCK_SAMPLES * 2)
#define PCM_AT			5	// the block's first word in the caller's buffer: the header's 9 bytes fit before it
#define PCM_CTL_MIC		0x01	// the switch's bits (sct_dmr_port_t.pcm_ctl)
#define PCM_CTL_SPK		0x02
#define PCM_REQ_WAITS		0x01
#define PCM_REQ_HALF		0x02
#define SPK_STALE_MAX		3
// Minimum spacing between speaker block writes with pcm_ctl: a request already queued when a block goes out (read
// on the next 2 ms poll, with slack for s.now in sct_dmr_pcm_run) would overwrite the first and lose both, while a
// longer window would hold a valid next-tick request after a late read (modem-sct.md 7.3)
#define PCM_SPK_MIN_MS		5u
_Static_assert(PCM_AT * 2 >= PCM_HDR && (PCM_AT + AUDIO_BLOCK_SAMPLES) * 2 + 1 <= HAL_DMR_PCM_WORDS * 2,
	       "the PCM packet fits the caller's buffer");

// The 72-bit air frame of AMBE+2 silence (a DMR voice burst's, FEC included)
static const uint8_t play_silence[PLAY_FRAME_BYTES] = { 0xB9, 0xE8, 0x81, 0x52, 0x61, 0x73, 0x00, 0x2A, 0x6B };

typedef enum { TX_IDLE, TX_ON, TX_ENDING, TX_DRAIN } tx_state_t;

// Voice frames held for one direction (voice_frames)
typedef struct {
	uint8_t head, n;
	uint32_t run;		// a bit a frame: which of two calls in a row it belongs to (vf_run_put, vf_run_tx)
	uint8_t buf[VF_FRAMES * PLAY_FRAME_BYTES];
} vf_ring_t;
_Static_assert(VF_FRAMES <= 32, "vf_ring_t.run has a bit for each frame");
#if CONFIG_SFR
#define VF_RINGS		2
#define REPEAT			(s.vf == HAL_VF_REPEAT)
#define VF_RX			(REPEAT ? 1 : 0)
#else
#define VF_RINGS		1
#define REPEAT			false
#define VF_RX			0
#endif
#define VF_TX			0

static struct {
	const sct_dmr_port_t *port;
	dmr_event_cb_t cb;
	void *cb_ctx;
	bool running;
	dmr_config_t cfg;
	int8_t cc_filter;
	int8_t rx_slot;		// 0 both

	// TX
	tx_state_t tx;
	int8_t tx_ts;
	dmr_tx_burst_t q[TXQ_DEPTH];
	uint8_t q_head, q_count;
	bool waiting;		// a frame is out: the next waits for its answer or its slot to pass
	uint32_t sent_ms;	// when it went (or when a paced voice burst was taken)
	uint32_t out_ms;	// when the last packet of any kind went (port probe_ms)
	uint32_t in_ms;		// when the last packet came
	bool resync;		// the chip answered with SCT_ACK_SLIPPED: the receive set-up goes again
	uint32_t resync_ms;	// ... the last such answer
	uint32_t next_ms;	// the next burst goes no earlier than this
	bool paced;		// next_ms is set
	bool voice_on;		// the chip runs the voice of this transmission
	bool tx_voice;		// ... and has, at some point: its bursts don't go by frames
	// The count of bursts may be off: a frame was refused or went late (tx_off), or the chip answers frames (tx_heard)
	// and owes some answers (tx_owed). With voice the chip then ends the transmission
	bool tx_off, tx_heard;
	uint16_t tx_owed;
	bool tx_free;		// the last item queued was a superframe's last voice burst, which takes no frame
	uint8_t voice_n;	// voice bursts since the voice's start, modulo a superframe (a host's can skip an index)
	uint32_t tx_hold;	// since when a terminator waits for a burst it is sure to reach (0: none does)
	uint32_t tx_first;	// when the first frame went
	uint32_t voice_ms;	// when the voice's start went
	uint32_t tx_lead;	// the frames before the voice
	uint32_t tx_last;	// after voice: the terminator's burst, counted from the key-up (0: not known)
	uint32_t tx_edges;	// the port's burst_edges() at the key-up
	uint32_t tx_sent;	// frames sent since
	const sct_codec_write_t *route;	// sct_dmr_codec_route: sent again after a start
	bool audio_tx;		// codec_tx went: codec_rx is due at the return to receive
	bool mic_off;		// codec_mic_off went: codec_mic_on is due at the return to receive
	bool lc_new;		// set_embedded_lc gave an LC not yet sent
	bool lc_hdr;		// a voice LC header went ahead of the call: the modulator takes the MCU's frames behind one
	bool lc_own;		// ... the frame out is one the driver added: no burst of the stack's
	uint8_t ends;		// HAL_VF_REPEAT: terminators sent since the call's header
	bool chip_full;		// ... the chip may hold a frame of ours: one went, at frame_ms, since it last said that all are out
	bool mode_slot;		// ... mode_wait is for the transmit slot's answer, not WORK_MODE's; here for the packing
	uint32_t frame_ms;
	uint8_t aux_mask;	// tx_aux
	uint8_t aux_n;
	bool aux_due;
	bool aux_have;
	bool aux_set;
	bool aux_zero;
	uint8_t aux_w[16];
	uint8_t emb_lc[LC_BYTES];
	uint8_t route_n;	// how many writes route has; here for the packing
	uint16_t f_info;	// burst F's info bits, of the last header sent: a call's algorithm and key ID, 0 none
	bool f_due;		// ... to send before its voice starts
	bool f_wait;		// ... sent at f_ms, not answered yet
	bool f_owed;		// ... its answer is late: the next frame answer is it
	bool f_held;		// the chip may hold a field other than 0
	bool f_was;		// ... before the one sent last: a refused field changes nothing
	uint32_t f_ms;
	uint32_t done_ms;	// TX_DRAIN: report TX_DONE by then if the chip stays silent
	bool drain_heard;	// ... a packet came since the drain began

	// RX
	uint8_t rx_cc;
	// Another repeater's outbound heard (cc_read): its color code read twice in a row, and until ours is read twice
	// in a row or the carrier comes back after a gap (the run of one other value, and the gap seen, kept for that)
	bool cc_other_seen;
	bool cc_gap;
	uint8_t cc_cr;		// the board's last carrier reading as cc_read sees it: 0 none, 1 there, 2 none since our transmission
	uint32_t cc_gone;	// ... when it went (cc_gap)
	uint8_t cc_own_reads;
	uint8_t cc_other_val;
	uint8_t cc_other_run;
	uint8_t sync;		// dmr_sync_family_t from the last DMR_SLOT_FOUND
	int8_t ts;
	bool slot_verified;	// a repeater's outbound: DMR_SLOT_FOUND said its slot numbering is settled, since the last return to receive
	bool fec_err;		// the last NEW_EVENT was a data sync with an FEC error
	bool mode_wait;		// transmit: WORK_MODE not answered yet, so no frame goes (since mode_ms)
	uint32_t mode_ms;
	uint8_t slot_hunt;		// DMR_SLOT_FOUND reports since the receiver started, none verified yet
	bool hunting;			// an unverified DMR_SLOT_FOUND on a repeater channel, at hunt_ms
	uint32_t hunt_ms;
	bool rehunted;			// that hunt was long and has been started over once
	uint32_t tick_ms[2];		// the last slot tick of TS1, TS2 (slot_tick)
	bool ticked[2];			// tick_ms holds one
	uint8_t at[2];			// the AT bit of the last CACH naming TS1, TS2 (DMR_TICK_AT_*, 0 none since lock_reset)
	uint32_t at_ms[2];		// when at[] last read busy (at_fresh)
	bool voice_start;	// the frame out is the one that starts a call's voice
	bool start_wait;	// the start's fields not all answered yet
	bool start_retried;	// ... and the one retry a refused one gets has gone
	bool start_timed;	// start_ms set: the first poll or packet after the start (time_start)
	uint32_t start_ms;	// when the start's wait began
	bool started;		// started (start called, stop not since): a restart of the chip starts the engine again
	sct_health_t health;	// whether the chip still answers (sct_health.h)
	bool restart;		// the chip restarted or refused the start: run it again from the poll
	uint32_t restart_ms;
	uint32_t rv_cut_ms;	// when calls played last ended without their terminator
	// A received voice call per slot (a repeater's outbound can carry one in each): while on, a voice burst is
	// reported in its slot every 60 ms
	struct {
		bool on;
		int8_t ts;		// the slot it came in (0: direct mode without a slot)
		uint8_t cc;		// its color code, from its start: a junk burst's slot type mid-call changes rx_cc
		uint8_t index;		// the next burst's index, 0..5 (A..F)
		uint8_t lc[LC_BYTES];	// its LC
		bool voiced;		// a voice burst of the call has gone to the stack (in the LC's padding)
		uint32_t next_ms;
		uint32_t hold_ms;	// none reported before this: after a header, until the next one is clearly not coming
		uint32_t slot_n;	// the slot count of its last burst to the stack
		bool lost;		// its sync lost beside a call on the other slot, at lost_ms (slot_lost)
		bool lc_due;		// HAL_VF_REPEAT: joined late, its LC goes up with its first voice burst
		bool ending;		// ... its terminator came at end_ms, and goes up behind the voice bursts still due
		uint32_t lost_ms;
		uint32_t end_ms;
	} rv[2];
	uint32_t counter;	// event counter for event args other than DMR_EV_BURST_RX, never 0
	uint32_t slot_last[2];	// the last DMR_EV_BURST_RX slot count given on each parity (TS1/none, TS2), 0 none
	uint32_t clk_n;		// slots (30 ms) counted to clk_ms: a running count, so the ms clock's wrap moves nothing
	uint32_t clk_ms;
	uint32_t now;
	bool cr_used;		// the board reports its carrier (sct_dmr_carrier)
	uint8_t cr_want;	// ... its last CARRIER_READY value
	uint32_t cr_seen;	// ... when it last said a carrier is there
	uint32_t cr_back;	// ... when it last said a carrier came (rx_acquiring)
	bool cr_back_kicked;	// SCT_DMR_CR_DEAF_MS used on that carrier
	bool cc_burst_read;	// a color code read counted since the last burst mark (cc_burst); here for the packing
	uint32_t cr_decoded;	// the chip last reported a sync, slot or frame of our color code
	uint32_t cr_good;	// ... a frame without an error
	uint32_t cr_gone;	// ... when it last said the carrier went (the loss may not have gone out: SCT_DMR_CR_HOLD_MS)
	uint8_t cr_sent;	// ... the chip's, CR_UNSENT after each WORK_MODE receive
	bool cr_settling;	// back from a transmission: the port's rx_ready goes out at cr_due
	bool cr_late;		// a repeater's outbound back after SCT_DMR_CR_LATE_MS or more: lost, then ready
	bool end_due;		// a direct mode call ended at end_ms: lost, then ready, if nothing follows (carrier_step)
	uint32_t end_ms;
	uint32_t cr_due;
	uint32_t cr_heard;	// the chip last reported a sync, a slot or a frame, or CARRIER_READY last said ready

	uint8_t option[5];	// DMR_CALL_OPTION: the port's, unless a bench poke changed a byte
	bool entered;		// the port's enter ran and its leave hasn't since (chip_enter)
	bool slot_due;		// a slot lock came while the start was out: sent at the start's answer

	// The vocoder playing frames the MCU gives it (play_begin): a block of PLAY_FRAMES being filled. Or the encoder's
	// frames for the MCU (rec_begin): a ring of REC_FRAMES, rec_n of them from rec_head. Never both, so one buffer
	bool play, rec;
	bool play_ring;			// the play runs beside the ring's receive (no loop-back)
	bool play_paced, play_closing, play_tail, play_lead;	// blocks going out every VF_BLOCK_MS (play_ms the next); play_end drains
	uint32_t play_ms;
	uint8_t play_n, rec_head, rec_n;
	bool raw_rx;			// sct_dmr_raw_rx on: the chip receives for the symbol ring
	uint8_t raw_ready;		// its CARRIER_READY
	bool raw_timed;			// raw_ms is set: the poll times the receive's start
	uint32_t raw_ms;
	union {
		uint8_t play_buf[PLAY_Q * PLAY_FRAME_BYTES];
		uint8_t rec_buf[REC_FRAMES * PLAY_FRAME_BYTES];
	};

	// Voice frames through the MCU (voice_frames): the vocoder route the chip has (VOCODER_IO_SET), a ring of
	// VF_FRAMES (frames received for the voice bursts reported, or queued ones for the modulator), the next block
	uint8_t vf;		// hal_vf_mode_t
	bool vf_feed;
	uint8_t vf_io;
	uint32_t vf_next;
	// Calls in one transmission (a repeater's hang time): the one whose bursts are being queued and the one on the air. The
	// blocks run ahead of the bursts, and must not take the next call's frames for the end of this one's
	bool vf_run_put, vf_run_tx;
	bool vf_put_voice;	// voice queued since the last terminator
	vf_ring_t vf_ring[VF_RINGS];	// the queued bursts' frames and the received ones: one ring but in HAL_VF_REPEAT

	// The host PCM stream (pcm_start): the caller's buffer, a speaker block made and not sent yet, a request from the
	// chip not answered yet
	bool pcm, pcm_ready, pcm_want;
	uint8_t spk_session;
	int8_t spk_half;
	uint8_t spk_stale;
	bool spk_sent;		// a speaker block went out at spk_sent_ms (PCM_SPK_MIN_MS)
	uint32_t spk_sent_ms;
	bool spk_owed;		// a request held by PCM_SPK_MIN_MS with spk_pull: answered once the window has passed
	// A transmission uses the stream's microphone (pcm_tx), and the board's codec outputs are muted for it now
	bool pcm_tx, pcm_muted;
	// With the board's task (pcm_wake): a microphone block waiting for it or in its callback, and the callback running
	volatile bool pcm_mic, pcm_busy;
	uint32_t pcm_heard_ms;	// the last microphone block, speaker request or prime (PCM_STALL_MS)
	bool pcm_timed;		// pcm_heard_ms set since the start (else by the next poll)
	uint32_t spk_ms;	// the board's speaker feed: its last block taken, or its start (SCT_DMR_SPK_STALL_MS)
	uint8_t spk_run;	// ... stalls since its last block taken (spk_watch)
	uint8_t pcm_stall_run;	// stalls since the last block or request: the setup's acks don't end the run
	int16_t *pcm_buf;
	audio_block_cb_t pcm_cb;
	void *pcm_ctx;

	// One field asked from the debug link (sct_dmr_field_begin)
	struct {
		uint8_t state;	// FIELD_*
		uint8_t id;
		bool read;
		bool codec;	// a codec register: answered by an ACK_MESSAGE, not by its own ID
		uint8_t n;
		uint8_t data[SCT_DMR_FIELD_MAX];
	} field;
	// The report log (sct_dmr_report_log): the field IDs the bench asked to see, SCT_DMR_LOG_ALL for every one
	uint8_t log_id[SCT_DMR_LOG_IDS];

	uint16_t mbc_crc[2];	// per slot: CRC register over an MBC's continuations before the last

	sct_dmr_stats_t st;
} s;

enum { FIELD_IDLE, FIELD_WAIT, FIELD_DONE, FIELD_REFUSED };

static void emit_flags(uint8_t kind, int8_t ts, uint8_t flags, uint32_t arg, const dmr_burst_t *b)
{
	if (s.cb == NULL)
		return;
	dmr_event_t ev = { .kind = kind, .ts = ts, .flags = flags, .arg = arg, .burst = b };

	s.cb(&ev, s.cb_ctx);
}

static void emit(uint8_t kind, int8_t ts, uint32_t arg, const dmr_burst_t *b)
{
	emit_flags(kind, ts, 0, arg, b);
}

// Received bursts' slot counts (DMR_EV_BURST_RX's arg). The chip counts no slots, and the stack reads a count's parity
// as the physical slot and its gaps as bursts lost (issue 1731), so the driver keeps one: a slot per 30 ms, odd on
// TS2, rising on each parity. A call's voice bursts, and any frame on its slot while it runs, step by exactly one
// burst from the header or LC that started it, whenever they go (a batch after a stalled task); other frames count
// from their air time. Only steps on one parity mean bursts: the clock's phase is not the air's
static void slot_clock(void)
{
	if ((int32_t)(s.now - s.clk_ms) < 0)
		return;		// a caller's time a little behind another's
	uint32_t k = (s.now - s.clk_ms) / (SCT_DMR_SLOT_MS / 2);

	s.clk_n += k;
	s.clk_ms += k * (SCT_DMR_SLOT_MS / 2);
}

static uint32_t air_slot(int8_t ts)
{
	uint32_t n;

	slot_clock();
	n = s.clk_n;
	if ((n & 1u) != (ts == 2 ? 1u : 0u))
		n++;
	return n != 0 ? n : 2u;	// never 0, the HAL's "none"
}

// The count for a burst on ts: want, or the next one on ts's parity after the last given, whichever is later
static uint32_t slot_take(int8_t ts, uint32_t want)
{
	uint8_t p = ts == 2 ? 1 : 0;

	if (s.slot_last[p] != 0 && (int32_t)(want - s.slot_last[p]) <= 0)
		want = s.slot_last[p] + 2u;
	if (want == 0)
		want = 2u;	// past the wrap: 0 is "none"
	s.slot_last[p] = want;
	return want;
}

static uint32_t air_slot_take(int8_t ts)
{
	uint8_t i = ts == 2 ? 1 : 0;

	if (s.rv[i].on) {	// in the call's count: ahead of it, the call's next bursts would read as lost
		s.rv[i].slot_n = slot_take(ts, s.rv[i].slot_n + 2u);
		return s.rv[i].slot_n;
	}
	return slot_take(ts, air_slot(ts));
}

static uint32_t next_counter(void)
{
	if (++s.counter == 0)
		s.counter = 1;
	return s.counter;
}

static bool send(sct_pkt_t *p)
{
	uint16_t n = sct_pkt_end(p, false);

	s.out_ms = s.now;
	return n != 0 && s.port != NULL && s.port->send(p->buf, n, s.port->ctx);
}

static void add_work_mode(sct_pkt_t *p, uint8_t mode)
{
	const uint8_t wm[3] = { mode, 0, 0 };

	sct_pkt_add(p, SCT_F_WORK_MODE, wm, 3);
}

// HAL_VF_REPEAT (modem-sct.md 7.6): full duplex from the start, so a transmission changes nothing for the receiver
static void add_rx_mode(sct_pkt_t *p)
{
	add_work_mode(p, REPEAT ? WORK_MODE_DUPLEX : WORK_MODE_RX);
}

// The receiver runs: in receive, and through our own transmissions in HAL_VF_REPEAT
static bool rx_on(void)
{
	return s.tx == TX_IDLE || REPEAT;
}

// DMR_CALL_SLOT for receive: 1, 2, or 3 for both; direct mode has no slot
static uint8_t rx_slot_byte(void)
{
	if (REPEAT)
		return 0;
	if (!s.cfg.repeater)
		return s.port->direct_slot;	// the Packet Interface: 0 for a mobile to mobile call; some chips want 3
	return (uint8_t)(s.rx_slot == 1 || s.rx_slot == 2 ? s.rx_slot : 3);
}

static bool send_rx_mode(void)
{
	sct_pkt_t p;

	s.cr_sent = CR_UNSENT;
	sct_pkt_begin(&p, SCT_TYPE_CONTROL);
	add_rx_mode(&p);
	if (!send(&p))
		return false;
	sct_pkt_begin(&p, SCT_TYPE_DMR);
	sct_pkt_add1(&p, SCT_F_DMR_CALL_SLOT, rx_slot_byte());
	return send(&p);
}

// The chip starts its slot lock over: no slot verified, no hunt, no CACH read
static void lock_reset(void)
{
	s.slot_verified = false;
	s.slot_hunt = 0;
	s.hunting = false;
	s.rehunted = false;
	s.at[0] = s.at[1] = 0;
}

// Receive again after a transmission: with rx_ready, CARRIER_READY waits for the receiver to settle. Nothing to do in
// HAL_VF_REPEAT, where the receiver never stopped
static void rx_after_tx(void)
{
	if (REPEAT)
		return;
	lock_reset();
	send_rx_mode();
	s.cr_settling = s.port->rx_ready != 0;
	s.cr_due = s.now + s.port->rx_settle_ms;
}

// The board's control fields for a transmission (tx_fields) in one packet. True if there are none or they went
static bool send_tx_fields(void)
{
	if (s.port->tx_fields == NULL)
		return true;
	const sct_field_t *f = NULL;
	uint8_t n = s.port->tx_fields(&f, s.port->ctx);

	if (n == 0 || f == NULL)
		return true;
	sct_pkt_t p;

	sct_pkt_begin(&p, SCT_TYPE_CONTROL);
	for (uint8_t i = 0; i < n; i++)
		sct_pkt_add(&p, f[i].id, f[i].data, f[i].len);
	return send(&p);
}

static void rx_voice_clear(void);

// CARRIER_READY lost; ready follows at the next step, so the chip starts over on what it hears then
static bool carrier_restart(void)
{
	sct_pkt_t p;

	sct_pkt_begin(&p, SCT_TYPE_CONTROL);
	sct_pkt_add1(&p, SCT_F_CARRIER_READY, 0);
	if (!send(&p))
		return false;
	s.cr_sent = 0;
	s.cr_heard = s.now;
	lock_reset();
	s.st.carrier_rearms++;
	return true;
}

// HAL_VF_REPEAT: a call of ours is still going out. The chip has one slot clock for both ways, so a new search for a
// talker stops what it sends for 240 ms or more and begins the superframe again. A frame it has taken by then stays in
// it, and from there on each one goes out in the next one's place: a header as the terminator before it, and at the
// call's end (all measured). So the search waits until the chip holds none, and a hang time gives it none
static bool call_out(void)
{
	if (!REPEAT || s.tx == TX_IDLE)
		return false;
	return s.lc_hdr || (s.chip_full && (int32_t)(s.now - s.frame_ms) < SCT_DMR_END_OUT_MS);
}

// HAL_VF_REPEAT: the chip reported a burst this recently, so its talker is there whatever the board reads: while ours go
// out that is only what falls between them, and late behind the talker's edges (a gap of 125 ms, measured). So it is in
// a data call, whose bursts are all reported; a voice call's LC comes once
static bool talker_there(uint16_t ms)
{
	return REPEAT && s.now - s.cr_good < ms;
}

// CARRIER_READY when the board's value differs from the chip's, in receive only. After a transmission, nothing until
// the receiver has settled, then the port's rx_ready (the chip calibrates on what it hears from there)
static void carrier_step(void)
{
	if (!s.running || !rx_on()) {
		s.end_due = false;
		return;
	}
	// The sender may follow its terminator on the same keying (a data header): only once nothing came after it
	if (s.end_due && (int32_t)(s.cr_decoded - s.end_ms) > 0)
		s.end_due = false;
	if (s.end_due && (int32_t)(s.now - s.end_ms) >= SCT_DMR_END_QUIET_MS) {
		s.end_due = false;
		if (!s.rv[0].on && !s.rv[1].on && s.cr_sent != 0 && s.cr_sent != CR_UNSENT && carrier_restart())
			return;	// ready at the next step
	}
	if (s.cr_settling) {
		if ((int32_t)(s.now - s.cr_due) < 0)
			return;
		s.cr_settling = false;
		s.cr_want = s.port->rx_ready;
		s.cr_seen = s.now;
		s.cr_sent = CR_UNSENT;
		s.cr_late = false;
		if (s.port->rx_rehunt && s.cr_used && s.cr_want != 0 && carrier_restart())
			return;	// ready at the next step
	} else if (s.cr_late) {
		// The chip stays deaf to an outbound that dropped and came back until a ready (sct_dmr_carrier)
		if (carrier_restart())
			s.cr_late = false;
		return;
	} else if (!s.port->cr_steady && s.cfg.repeater && !s.cr_back_kicked && s.cr_used && s.cr_want != 0 && s.cr_sent == s.cr_want &&
		   (int32_t)(s.cr_decoded - s.cr_back) < 0 && (int32_t)(s.now - s.cr_back) >= SCT_DMR_CR_DEAF_MS &&
		   !s.rv[0].on && !s.rv[1].on) {
		// The outbound back and the chip silent on it: deaf, as below, and a key-up now would wake an up repeater
		if (carrier_restart()) {
			s.cr_back_kicked = true;
			s.st.cr_deaf++;
		}
		return;
	} else if (!s.port->cr_steady && s.hunting && s.cr_used && s.cr_want != 0 && s.cr_sent == s.cr_want && !s.rv[0].on && !s.rv[1].on &&
		   (int32_t)(s.now - s.hunt_ms) >= SCT_DMR_HUNT_STALL_MS) {
		// The chip found the outbound and stopped reporting before verifying its slots (seen after a rekey): a key-up
		// would wait for a verify that never comes
		if (carrier_restart())
			s.st.hunt_stalls++;
		return;
	} else if (!s.port->cr_steady && s.cr_used && s.cr_want != 0 && s.cr_sent == s.cr_want && !s.rv[0].on &&
		   !s.rv[1].on && (int32_t)(s.now - s.cr_heard) >= SCT_DMR_CR_REARM_MS) {
		// Ready this long and the chip heard nothing: it may have set itself up on what it heard when ready went out
		// (modem-sct.md 3) and miss a call that came later
		carrier_restart();
		return;
	} else if (!s.cr_used || s.cr_want == s.cr_sent) {
		return;
	}
	// A direct-mode station sends one slot in two, so the reading drops between its bursts. Each "lost" makes the
	// chip look for sync again, so a loss goes out only once it has lasted SCT_DMR_CR_HOLD_MS
	if (s.cr_want == 0 && s.cr_sent != CR_UNSENT && s.cr_sent != 0 &&
	    ((int32_t)(s.now - s.cr_seen) < SCT_DMR_CR_HOLD_MS || talker_there(SCT_DMR_CR_HOLD_MS)))
		return;
	if (s.cr_want != 0 && call_out())
		return;
	sct_pkt_t p;

	sct_pkt_begin(&p, SCT_TYPE_CONTROL);
	sct_pkt_add1(&p, SCT_F_CARRIER_READY, s.cr_want);
	if (send(&p)) {
		s.cr_sent = s.cr_want;
		if (s.cr_want != 0) {
			s.cr_heard = s.now;
		} else {
			lock_reset();
		}
		s.st.carrier = s.cr_want;
		s.st.carrier_sent++;
		// The board's carrier gone for the hold ends a call the chip plays: on a weak signal the chip can miss the
		// terminators and say SYNC_LOST only seconds later, and the stack would hold the call that long. A call that
		// comes back is a late entry (the chip's next LC)
		if (s.cr_want == 0 && (s.rv[0].on || s.rv[1].on)) {
			rx_voice_clear();
			emit(DMR_EV_SYNC_LOST, s.ts, next_counter(), NULL);
			s.sync = DMR_SYNC_NONE;
		}
	}
}

static void send_config(sct_pkt_t *p, const dmr_config_t *cfg)
{
	uint8_t opt[5];
	uint8_t bcd[4];

	memcpy(opt, s.option, sizeof(opt));
	opt[0] = (uint8_t)((opt[0] & ~TRAFFIC_MASK) | TRAFFIC_DIRECT);
	opt[3] |= OPT3_REPORT_BAD;

	if (!s.port->call_option_at_boot)
		sct_pkt_add(p, SCT_F_DMR_CALL_OPTION, opt, 5);
	sct_pkt_add1(p, SCT_F_DMR_CC, (uint8_t)(cfg->cc >= 0 ? cfg->cc & 0x0F : (s.rx_cc & 0x0F)));
	sct_id_bcd(cfg->own_id, bcd);
	if (!s.port->no_own_id)
		sct_pkt_add(p, SCT_F_DMR_OWN_ID, bcd, 4);
}

// One codec write; its answer comes in a codec packet, which packet() skips, so it never reads as a frame's answer
static void codec_write(const sct_codec_write_t *w)
{
	uint8_t p[SCT_CODEC_PKT_BYTES];

	if (w == NULL)
		return;
	if (s.port->codec_internal) {
		sct_pkt_int_codec(p, w->reg, w->value);
		s.port->send(p, SCT_INT_CODEC_PKT_BYTES, s.port->ctx);
		return;
	}
	sct_pkt_codec(p, w);
	s.port->send(p, sizeof(p), s.port->ctx);
}

// The board's mute of the outputs that reach the modulation while the encoder or the PCM stream records for a
// transmission (codec_rec, rec_fields), or its undo. p: the caller's packet, free meanwhile
static void rec_mute(sct_pkt_t *p, bool on)
{
	const sct_codec_write_t *w = on ? s.port->codec_rec : s.port->codec_rec_end;
	const sct_field_t *f = on ? s.port->rec_fields : s.port->rec_end_fields;

	for (uint8_t i = 0; w != NULL && i < s.port->codec_rec_count; i++)
		codec_write(&w[i]);
	if (f == NULL || s.port->rec_field_count == 0)
		return;
	sct_pkt_begin(p, SCT_TYPE_CONTROL);
	for (uint8_t i = 0; i < s.port->rec_field_count; i++)
		sct_pkt_add(p, f[i].id, f[i].data, f[i].len);
	(void)send(p);
}

// The board's codec writes for transmit, and their undo once the chip is back in receive
static void audio_tx(void)
{
	if (s.port->codec_tx == NULL)
		return;
	for (uint8_t i = 0; i < (s.port->codec_tx_count != 0 ? s.port->codec_tx_count : 1); i++)
		codec_write(&s.port->codec_tx[i]);
	s.audio_tx = true;
}

static void route_send(const sct_codec_write_t *w, uint8_t n)
{
	for (uint8_t i = 0; i < n; i++)
		codec_write(&w[i]);
}

static void audio_rx(void)
{
	if (s.mic_off) {
		s.mic_off = false;
		codec_write(s.port->codec_mic_on);
	}
	if (!s.audio_tx)
		return;
	s.audio_tx = false;
	codec_write(s.port->codec_rx);
}

// --- Voice frames through the MCU (voice_frames) ---

static void vf_clear_ring(uint8_t i)
{
	s.vf_ring[i].head = 0;
	s.vf_ring[i].n = 0;
}

static void vf_clear(void)
{
	for (uint8_t i = 0; i < VF_RINGS; i++)
		vf_clear_ring(i);
	s.vf_feed = false;
	s.vf_run_put = s.vf_run_tx = s.vf_put_voice = false;
	if (s.vf == HAL_VF_CODEC && !s.play && !s.rec)
		s.play_n = s.rec_n = 0;	// the decoder's part block and the encoder's frames (rec_frame) of a call before
}

// One direction starts over: in HAL_VF_REPEAT the other one runs on
static void vf_clear_dir(uint8_t i)
{
	if (!REPEAT) {
		vf_clear();
		return;
	}
	vf_clear_ring(i);
	if (i == VF_TX) {
		s.vf_feed = false;
		s.vf_run_put = s.vf_run_tx = s.vf_put_voice = false;
	}
}

// With the ring full the oldest goes
static void vf_put(uint8_t i, const uint8_t *f)
{
	vf_ring_t *r = &s.vf_ring[i];

	if (r->n == VF_FRAMES) {
		r->head = (uint8_t)((r->head + 1u) % VF_FRAMES);
		r->n--;
		s.st.vf_lost++;
	}
	uint8_t at = (uint8_t)((r->head + r->n) % VF_FRAMES);

	memcpy(&r->buf[at * PLAY_FRAME_BYTES], f, PLAY_FRAME_BYTES);
	r->run = i == VF_TX && s.vf_run_put ? r->run | 1uL << at : r->run & ~(1uL << at);
	r->n++;
}

// The oldest frame to the modulator is another call's than the one on the air
static bool vf_other_run(void)
{
	const vf_ring_t *r = &s.vf_ring[VF_TX];

	return r->n != 0 && ((r->run >> r->head) & 1u) != (s.vf_run_tx ? 1u : 0u);
}

// The oldest frame, silence when none is in
static bool vf_take(uint8_t i, uint8_t *f)
{
	vf_ring_t *r = &s.vf_ring[i];

	if (r->n == 0) {
		memcpy(f, play_silence, PLAY_FRAME_BYTES);
		return false;
	}
	memcpy(f, &r->buf[r->head * PLAY_FRAME_BYTES], PLAY_FRAME_BYTES);
	r->head = (uint8_t)((r->head + 1u) % VF_FRAMES);
	r->n--;
	return true;
}

// The vocoder's route, sent when it changes. The block of four frames first, as the chip reports them in a call
static void vf_route(void)
{
	static const uint8_t block[3] = { SCT_F_CHAN_D, CHAN_D_CTL_LEN, CHAN_D_CTL_4FRAMES };
	bool codec = s.vf == HAL_VF_CODEC;
	uint8_t io = s.vf == HAL_VF_OFF ? 0u : s.tx != TX_IDLE ? (uint8_t)(VOCODER_IO_MOD_IN | (codec ? VOCODER_IO_MCU_OUT : 0u)) :
		(uint8_t)(VOCODER_IO_DEMOD_OUT | (codec ? VOCODER_IO_MCU_IN : 0u));
	sct_pkt_t p;

	if (REPEAT)
		io = VOCODER_IO_MOD_IN | VOCODER_IO_DEMOD_OUT;	// both ways, whether we send or not
	if (!s.running || s.start_wait || io == s.vf_io)
		return;
	if (io != 0) {
		sct_pkt_begin(&p, SCT_TYPE_CONTROL);
		sct_pkt_add_raw(&p, block, sizeof(block));
		if (!send(&p))
			return;
	}
	sct_pkt_begin(&p, SCT_TYPE_CONTROL);
	sct_pkt_add1(&p, SCT_F_VOCODER_IO_SET, io);
	if (send(&p))
		s.vf_io = io;
}

// The chip reports the frames of the one call it plays. Locked to a slot it still reports a call on the other, whose
// bursts take none of them. A call with no slot number yet (in rv[0]) is the one played while the locked slot has none
static bool vf_slot(uint8_t slot)
{
	return s.vf && (!s.cfg.repeater || s.rx_slot == 0 || s.rx_slot == slot + 1 ||
			(s.rv[slot].ts == 0 && !s.rv[!slot].on));
}

// A received voice burst's frames, from the blocks the chip reported; silence for a call that has none
static void vf_burst(dmr_burst_t *b, uint8_t slot)
{
	if (!s.vf)
		return;
	for (uint8_t i = 0; i < VF_BURST; i++) {
		uint8_t *f = &b->payload[i * PLAY_FRAME_BYTES];

		if (!vf_slot(slot))
			memcpy(f, play_silence, PLAY_FRAME_BYTES);
		else if (!vf_take(VF_RX, f))
			s.st.vf_rx_short++;
	}
}

// One block of four frames to the modulator, silence for any the stack hasn't queued
static void vf_block(void)
{
	sct_pkt_t p;
	uint8_t buf[PLAY_FRAMES * PLAY_FRAME_BYTES];

	for (uint8_t i = 0; i < PLAY_FRAMES; i++) {
		if (vf_other_run())
			memcpy(&buf[i * PLAY_FRAME_BYTES], play_silence, PLAY_FRAME_BYTES);	// the call's last frame is out
		else if (!vf_take(VF_TX, &buf[i * PLAY_FRAME_BYTES]))
			s.st.vf_tx_short++;
	}
	sct_pkt_begin(&p, SCT_TYPE_CONTROL);
	sct_pkt_add(&p, SCT_F_CHAN_D, buf, sizeof(buf));
	if (send(&p))
		s.st.vf_tx_blocks++;
}

// The modulator takes a block each VF_BLOCK_MS from the first voice burst on, by the MCU's clock, a few ahead
static void vf_feed_step(void)
{
	if (!s.vf_feed || (int32_t)(s.now - s.vf_next) < 0)
		return;
	vf_block();
	s.vf_next += VF_BLOCK_MS;
}

static void vf_feed_start(void)
{
	if (!s.vf || s.vf_feed)
		return;
	uint8_t old[PLAY_FRAME_BYTES];

	while (vf_other_run())
		(void)vf_take(VF_TX, old);	// left of a call whose terminator went before they did
	s.vf_feed = true;
	for (uint8_t i = 0; i < VF_TX_PRIME; i++)
		vf_block();
	s.vf_next = s.now + VF_BLOCK_MS;
}

// --- TX ---

static uint8_t frame_len(uint8_t kind)
{
	switch (kind) {
	case DMR_BURST_VOICE_LC_HEADER:
	case DMR_BURST_TERMINATOR_LC:
		return 9;	// the LC without its RS parity: the chip adds it
	case DMR_BURST_PI_HEADER:	// 10 octets like a CSBK: 9 is refused (NAK 06)
	case DMR_BURST_CSBK:
	case DMR_BURST_MBC_HEADER:
	case DMR_BURST_DATA_HEADER:
		return 10;
	case DMR_BURST_MBC_CONT:
	case DMR_BURST_RATE_12_DATA:
	case DMR_BURST_IDLE:
		return 12;
	case DMR_BURST_RATE_34_DATA:
		return 18;
	case DMR_BURST_RATE_1_DATA:
		return 24;
	default:
		return 0;
	}
}

static void q_pop(void)
{
	s.q_head = (uint8_t)((s.q_head + 1) % TXQ_DEPTH);
	s.q_count--;
}

static void slot_started(void)
{
	emit(DMR_EV_TX_SLOT_STARTED, s.tx_ts, next_counter(), NULL);
}

static bool send_frame(uint8_t prop, const uint8_t *data, uint8_t len)
{
	sct_pkt_t p;

	sct_pkt_begin(&p, SCT_TYPE_DMR);
	sct_pkt_add_frame(&p, prop, data, len);
	if (!send(&p))
		return false;
	s.st.tx_frames++;
	s.waiting = true;
	s.chip_full = true;
	s.frame_ms = s.now;
	s.sent_ms = s.now;
	if (s.tx_sent++ == 0)
		s.tx_first = s.now;
	s.tx_owed++;
	s.tx_last = 0;
	return true;
}

static void tx_reject(void);

// The link didn't take the frame that starts or ends the voice: the call can't go on, and the chip may not hear that it
// is over either, so the start runs again once the link is back
static void link_lost(void)
{
	tx_reject();
	s.restart = true;
}

// Burst F's field is out and not answered: a wait left from a transmission that ended counts no more
static bool f_out(void)
{
	return s.f_wait && s.tx != TX_IDLE;
}

// The answer to burst F's field, also one that comes after its voice started: taken for the voice start's, a refusal
// would end the call. False: nothing was owed, so the answer is a frame's
static bool f_answered(bool ok)
{
	if (s.tx == TX_IDLE || (!s.f_wait && !s.f_owed))
		return false;
	// A late answer can be the voice start's, with the field's lost: only one in time says what the chip holds. Else a
	// key it may hold stays marked, and the next clear call clears it
	if (s.f_wait)
		s.f_held = ok ? s.f_info != 0 : s.f_was;
	s.f_wait = false;
	s.f_owed = false;
	return true;
}

// Burst F's field, before the call's voice starts. No burst of its own: no slot is counted for it, and the call goes on
// when the chip refuses it
static bool send_burst_f(void)
{
	const uint8_t d[2] = { (uint8_t)(s.f_info >> 8), (uint8_t)s.f_info };
	sct_pkt_t p;

	sct_pkt_begin(&p, SCT_TYPE_DMR);
	sct_pkt_add_frame(&p, SCT_PROP_BURST_F, d, sizeof(d));
	if (!send(&p))
		return false;
	s.f_due = false;
	s.f_was = s.f_held;
	s.f_held = s.f_held || s.f_info != 0;
	s.f_wait = true;
	s.f_owed = false;
	s.tx_owed++;
	s.f_ms = s.now;
	return true;
}

// The bursts of a transmission with voice can be counted: no frame lost or late, none of those out unanswered
static bool count_sure(void)
{
	return !s.tx_off && !(s.tx_heard && s.tx_owed != 0);
}

// The burst a terminator sent now goes out in, counted from the key-up: the chip sends it only after a whole superframe.
// 0: too close to that burst for the chip to be sure to take it, and it could go a superframe later
static uint32_t term_burst(void)
{
	uint32_t over = (s.port->burst_edges() - s.tx_edges) / 2u;
	uint32_t voice = over > s.tx_lead ? over - s.tx_lead : 1u;	// the voice's bursts over, or its first to come
	uint32_t last = s.tx_lead + (voice - 1u) / 6u * 6u + 7u;

	return last - over >= SCT_DMR_TERM_BURSTS ? last : 0;
}

static void add_mem_write(sct_pkt_t *p, uint16_t a, uint16_t v)
{
	const uint8_t f[5] = { MEMORY_RW, (uint8_t)(a >> 8), (uint8_t)a, (uint8_t)(v >> 8), (uint8_t)v };

	sct_pkt_add_raw(p, f, sizeof(f));
}

static __attribute__((noinline)) bool aux_send(void)
{
	const uint8_t *x = s.port->tx_aux;
	sct_pkt_t p;
	uint8_t k = s.aux_n < 4 ? s.aux_n : 3;
	uint16_t a = (uint16_t)((x[0] << 8 | x[1]) + k * 8);

	sct_pkt_begin(&p, SCT_TYPE_CONTROL);
	for (uint8_t i = 0; i < 8; i++)
		add_mem_write(&p, (uint16_t)(a + i), (uint16_t)(s.aux_w[2 * i] << 8 | s.aux_w[2 * i + 1]));
	add_mem_write(&p, (uint16_t)(x[2] << 8 | x[3]), (uint16_t)(k + 1));
	if (!send(&p))
		return false;
	s.aux_set = true;
	s.aux_zero = false;
	return true;
}

static __attribute__((noinline)) bool aux_clear(void)
{
	const uint8_t *x = s.port->tx_aux;
	sct_pkt_t p;

	sct_pkt_begin(&p, SCT_TYPE_CONTROL);
	add_mem_write(&p, (uint16_t)(x[2] << 8 | x[3]), 0);
	if (!send(&p))
		return false;
	s.aux_set = false;
	return true;
}

static bool aux_ok(void)
{
	return s.port->tx_aux_ok == NULL || s.port->tx_aux_ok();
}

// Whether this LC goes in a voice frame (tx_aux)
static bool lc_frame(bool first)
{
	uint8_t o = s.emb_lc[0] & 0x3Fu;

	// A repeater (HAL_VF_REPEAT) sends its talker's LC alone, and again when it learns it only during the call
	if (s.port->tx_aux == NULL || REPEAT)
		return true;
	if (first) {
		s.aux_mask = 0;
		s.aux_n = 0;
		s.aux_due = false;
		s.aux_have = false;
	}
	if (o >= 8) {
		if (first)
			return true;
		dmr_emb_lc_encode_bits(s.emb_lc, s.aux_w);	// not under aux_send's packet: the stack
		s.aux_have = true;
		s.aux_due = aux_ok();
		return false;
	}
	if (o >= 4 && s.aux_n < o - 3)
		s.aux_n = (uint8_t)(o - 3);
	if (!first && (s.aux_mask & (1u << o)) != 0)
		return false;
	s.aux_mask |= (uint8_t)(1u << o);
	if (o >= 4 && s.aux_have)
		s.aux_due = aux_ok();
	return true;
}

// HAL_VF_REPEAT: a call's first voice burst takes whole blocks along, so it waits until the bursts with their frames are
// queued behind it, or the call's end is
static bool voice_waits(void)
{
	if (!REPEAT || s.voice_on || s.tx != TX_ON || s.vf_ring[VF_TX].n >= VF_TX_PRIME * PLAY_FRAMES)
		return false;
	return s.q[(s.q_head + s.q_count - 1u) % TXQ_DEPTH].kind == DMR_BURST_VOICE;
}

// The next queued burst, when the chip is ready for it
static void tx_pump(void)
{
	if (s.tx_sent == 0 && (int32_t)(s.now - s.mode_ms) < (int32_t)s.port->tx_first_ms)
		return;	// the chip's transmitter settles after WORK_MODE TX (sct_dmr_port_t.tx_first_ms)
	// Refused at tx_begin: before the next burst, but not while a packet's answer is owed (it would be taken for its)
	if (s.aux_zero && !s.mode_wait && !f_out() && !s.waiting)
		s.aux_zero = !aux_clear();
	// Burst F's field as soon as the headers are through, not in the voice's slot: its answer then holds nothing up
	if (s.f_due && s.q_count != 0 && s.q[s.q_head].kind == DMR_BURST_VOICE && !s.mode_wait && !f_out() && !s.waiting &&
	    !send_burst_f()) {
		// The link didn't take it: the next poll tries again, and the voice waits, a slot at most
		if (s.paced && (int32_t)(s.now - s.next_ms) >= SCT_DMR_SLOT_MS)
			link_lost();
		return;
	}
	while (s.q_count != 0 && !s.mode_wait && !f_out() && !s.waiting) {
		const dmr_tx_burst_t *b = &s.q[s.q_head];
		int32_t due = s.paced ? (int32_t)(s.now - s.next_ms) : 0;
		uint32_t last = 0;

		// A terminator after voice goes by the burst line, not in its slot: the voice burst before it took no frame
		if (b->kind == DMR_BURST_TERMINATOR_LC && s.voice_on && s.port->burst_edges != NULL && count_sure() &&
		    (s.tx_free || due >= 0)) {
			last = term_burst();
			if (last == 0) {
				if (s.tx_hold == 0)
					s.tx_hold = s.now | 1u;
				if ((int32_t)(s.now - s.tx_hold) < SCT_DMR_TERM_HOLD_MS)
					return;
			}
		} else if (due < 0) {
			return;
		}
		// By the first frame, not the one before: the chip's bursts keep 60 ms, and small delays add up
		if (!s.voice_on && s.tx_sent != 0 &&
		    (int32_t)(s.now - s.tx_first - s.tx_sent * SCT_DMR_SLOT_MS) > SCT_DMR_LATE_MS)
			s.tx_off = true;	// the chip may have sent a burst without a frame meanwhile
		s.tx_free = false;
		s.tx_hold = 0;

		if (b->kind == DMR_BURST_VOICE) {
			// The LC for the embedded signaling goes with the call's first voice burst, and again at a burst A
			// after a new one. Every other voice burst is the chip's: take it in its slot
			bool first = !s.voice_on;
			bool lc = first || (s.lc_new && b->voice_index % 6 == 0);

			// The chip asks for the MCU's voice frames from a voice LC header on. Behind a voice start alone it takes
			// none and sends silence for the whole call (measured), so a call that comes without its header, joined
			// late, gets one here
			if (s.vf && first && !s.lc_hdr) {
				s.lc_hdr = s.lc_own = send_frame(DMR_BURST_VOICE_LC_HEADER, s.emb_lc, LC_BYTES);
				return;
			}
			if (voice_waits())
				return;
			if (lc) {
				s.lc_new = false;
				lc = lc_frame(first);
			} else if (s.aux_due && !first) {
				s.aux_due = !aux_send();	// refused: again at the next burst
			}
			if (!s.tx_voice)
				s.tx_lead = s.tx_sent;
			else if (first)
				s.tx_off = true;	// a second call: its bursts aren't counted from tx_lead
			s.voice_on = true;
			s.tx_voice = true;
			vf_feed_start();
			if (lc) {
				q_pop();
				s.voice_n = first ? 1u : (uint8_t)((s.voice_n + 1u) % 6u);
				s.voice_start = first;
				if (first)
					s.voice_ms = s.now;
				if (!send_frame(SCT_PROP_VOICE_LC, s.emb_lc, LC_BYTES)) {
					s.waiting = false;
					if (first)
						link_lost();
					else {
						s.lc_new = true;	// goes at the next burst A
						if ((s.emb_lc[0] & 0x3Fu) < 8)
							s.aux_mask &= (uint8_t)~(1u << (s.emb_lc[0] & 0x3Fu));
					}
				}
				return;
			}
			s.voice_n = (uint8_t)((s.voice_n + 1u) % 6u);
			s.tx_free = s.voice_n == 0;
			q_pop();
			s.st.tx_paced++;
			s.sent_ms = s.now;
			// A repeater's bursts keep the chip's pace exactly, over a call of minutes: counted from each poll they fell
			// behind by up to a poll each, while the blocks (vf_feed_step) went on in time and ran out of frames
			if (REPEAT && s.paced && (int32_t)(s.now - s.next_ms) < SCT_DMR_SLOT_MS)
				s.next_ms += SCT_DMR_SLOT_MS;
			else
				s.next_ms = s.now + SCT_DMR_SLOT_MS;
			s.paced = true;
			slot_started();
			continue;
		}
		bool gap = b->kind == DMR_BURST_EMPTY;

		gap = gap || (REPEAT && b->kind == DMR_BURST_TERMINATOR_LC && !s.lc_hdr && s.ends >= SCT_DMR_ENDS);
		// ... or an idle beacon's burst with a carrier there: the search for its talker waits until the chip holds none
		gap = gap || (REPEAT && b->kind == DMR_BURST_IDLE && s.cr_want != 0);
		if (gap) {	// a repeater's gap: its slot passes with nothing sent
			q_pop();
			s.sent_ms = s.now;
			s.next_ms = s.now + SCT_DMR_SLOT_MS;
			s.paced = true;
			slot_started();
			continue;
		}
		uint8_t n = frame_len(b->kind);

		if (n == 0 || b->len < n) {
			q_pop();	// nothing the chip can send (USBD) or a short payload
			continue;
		}
		uint8_t f[4];

		if (dmrFecPrivacyFieldOfHeader(b->kind, b->payload, b->len, f)) {
			s.f_info = dmrFecPrivacyFieldInfo((uint32_t)f[0] << 24 | (uint32_t)f[1] << 16 | (uint32_t)f[2] << 8 |
							  f[3]);
			s.f_due = s.f_info != 0 || s.f_held;
		}
		if (b->kind == DMR_BURST_VOICE_LC_HEADER && !s.lc_new)
			memcpy(s.emb_lc, b->payload, LC_BYTES);	// the embedded LC is the header's until told otherwise
		bool ends = b->kind == DMR_BURST_TERMINATOR_LC && s.voice_on;

		if (b->kind == DMR_BURST_VOICE_LC_HEADER)
			s.lc_hdr = true;
		if (b->kind == DMR_BURST_TERMINATOR_LC) {
			s.ends = s.lc_hdr ? 1u : (uint8_t)(s.ends + 1u);
			s.lc_hdr = false;
			if (REPEAT && s.voice_on) {	// no more blocks: silence behind the call would delay the next one's voice
				s.vf_feed = false;
				s.vf_run_tx = !s.vf_run_tx;
			}
			s.voice_on = false;
		}
		uint8_t data[24];

		memcpy(data, b->payload, n);
		q_pop();
		if (send_frame(b->kind & SCT_PROP_TYPE, data, n)) {
			s.tx_last = last;
		} else {
			s.waiting = false;
			if (ends)
				link_lost();
		}
		return;
	}
}

// The chip refused the transmission: back to receive, and the stack hears it wasn't sent
static void tx_reject(void)
{
	s.st.tx_rejected++;
	s.tx = TX_IDLE;
	vf_clear_dir(VF_TX);
	s.waiting = false;
	s.paced = false;
	s.voice_on = false;
	s.voice_start = false;
	s.mode_wait = false;
	s.q_count = 0;
	rx_after_tx();
	audio_rx();
	emit(DMR_EV_TX_REJECTED, s.tx_ts, next_counter(), NULL);
}

static void tx_finish(void)
{
	s.tx = TX_IDLE;
	vf_clear_dir(VF_TX);
	s.waiting = false;
	s.paced = false;
	s.voice_on = false;
	s.voice_start = false;
	s.q_count = 0;
	rx_after_tx();
	audio_rx();
	emit(DMR_EV_TX_DONE, s.tx_ts, next_counter(), NULL);
}

// The frame out has its slot: the next one goes a slot after it
static void frame_slot(void)
{
	s.voice_start = false;
	if (!s.waiting)
		return;
	s.waiting = false;
	s.next_ms = s.sent_ms + SCT_DMR_SLOT_MS;
	s.paced = true;
	if (!s.lc_own)
		slot_started();
	s.lc_own = false;
}

// The chip answered the frame out
static void frame_taken(void)
{
	if (s.waiting)
		s.st.tx_acks++;
	frame_slot();
}

// The transmission's last burst has ended, by the port's burst line. Without voice each frame goes out in a burst of its
// own, in order: the end is the fall that completes as many bursts as frames went. The chip's own voice bursts don't go
// by frames: after voice the end is the fall of the burst the terminator was sent for (term_burst)
static bool last_burst_over(void)
{
	uint32_t last = s.tx_voice ? s.tx_last : s.tx_sent;

	if (s.port->burst_edges == NULL || last == 0 || s.q_count != 0 || (s.tx != TX_ENDING && s.tx != TX_DRAIN))
		return false;
	if (s.tx_voice && !count_sure())
		return false;
	return s.port->burst_edges() - s.tx_edges >= 2u * last;
}

// The first harm the health keys count keeps its moment
static void health_mark(void)
{
	if (s.st.first_ms == 0) {
		s.st.first_ms = s.now != 0 ? s.now : 1u;
		s.st.first[0] = (uint8_t)s.tx;
		s.st.first[1] = s.q_count;
		s.st.first[2] = s.st.last_event;
		s.st.first[3] = s.st.last_nak;
	}
}

static void tx_step(void)
{
	if (s.tx == TX_IDLE)
		return;
	vf_feed_step();
	// Unanswered within the Packet Interface's time: the packet may be lost, but a transmission is under way
	if (s.mode_wait && (int32_t)(s.now - s.mode_ms) >= SCT_DMR_MODE_WAIT_MS) {
		s.mode_wait = false;
		s.st.mode_timeouts++;
		sct_health_miss(&s.health, s.now);
	}
	// A chip may answer only once its frames are on the air (ACK 0x0A, two slots or more after the send) and hold
	// the next frame meanwhile: unanswered, the next one goes a slot after it anyway
	if (s.waiting && (int32_t)(s.now - s.sent_ms) >= SCT_DMR_SLOT_MS) {
		s.st.tx_timeouts++;
		frame_slot();
	}
	if (s.f_wait && (int32_t)(s.now - s.f_ms) >= SCT_DMR_F_WAIT_MS) {
		s.f_wait = false;
		s.f_owed = true;
	}
	tx_pump();
	if (last_burst_over()) {
		s.st.tx_early++;
		tx_finish();
		return;
	}
	if (s.tx == TX_ENDING && s.q_count == 0 && !s.waiting) {
		if (REPEAT && !s.chip_full) {	// a hang time without bursts: the chip was done long ago
			tx_finish();
			return;
		}
		s.tx = TX_DRAIN;
		s.done_ms = s.now + SCT_DMR_DONE_MS;
		s.drain_heard = false;
	}
	if (s.tx == TX_DRAIN && (int32_t)(s.now - s.done_ms) >= 0) {
		if (!s.drain_heard && s.tx_sent != 0) {
			health_mark();
			s.st.drain_silent++;
			sct_health_miss(&s.health, s.now);	// a whole transmission with no packet from the chip
		}
		tx_finish();
	}
}

// --- RX ---

// TS 102 361-1 B.3.12 CRC masks of the 10-octet kinds
static uint16_t crc_mask(uint8_t kind)
{
	switch (kind) {
	case DMR_BURST_PI_HEADER:
		return DMR_CRC_MASK_PI;
	case DMR_BURST_CSBK:
		return DMR_CRC_MASK_CSBK;
	case DMR_BURST_MBC_HEADER:
		return DMR_CRC_MASK_MBC_HDR;
	case DMR_BURST_DATA_HEADER:
		return DMR_CRC_MASK_DATA_HDR;
	default:
		return 0;
	}
}

// A CACH to number the slots from: a repeater channel only. A direct mode sender with BS sync (a simplex hotspot) keys
// every other slot with no CACH, so the TC and PROP bit 7 are junk: numbered from them, its bursts landed on the other
// slot and the stack dropped them (issue 910). The verified flag tells no CACH apart: it came once or twice a call from
// such a sender. Unnumbered, the bursts go up with ts 0 (dmr-modem.md 2.3)
static bool cach_on_air(void)
{
	return s.cfg.repeater;
}

// A color code of the channel: the stack's filter (set_cc_filter), any with none. Another is the chip decoding noise
// or a slot it has misnumbered, so it counts neither as hearing the channel (carrier_step's rearm) nor for a call
static bool cc_heard(uint8_t cc)
{
	return s.cc_filter < 0 || cc == (uint8_t)s.cc_filter;
}

static void cc_read(uint8_t cc)
{
	s.rx_cc = cc;
	if (s.cfg.cc < 0)
		return;
	// DMR_CC and DMR_SLOT_TYPE can both come for one burst: its first read counts
	if (s.cc_burst_read)
		return;
	s.cc_burst_read = true;
	if (cc != (uint8_t)(s.cfg.cc & 0x0F)) {
		// one read alone may be a misread as a signal comes up
		s.cc_other_run = cc == s.cc_other_val && s.cc_other_run != 0 ? 2 : 1;
		s.cc_other_val = cc;
		if (s.cc_other_run == 2) {
			s.cc_other_seen = true;
			s.cc_own_reads = 0;
		}
	} else {
		s.cc_other_run = 0;
		if (s.cc_own_reads < 2 && (!s.cr_used || s.cr_want != 0))
			s.cc_own_reads++;
	}
}

// Another repeater's outbound: a color code not the channel's (as the stack's repeater check has it, digital monitor
// or not), and not ours twice since (a lone other read between aside), with the board's carrier present and no sync
// lost between. As that outbound ends, reads of ours come from what the chip makes of the noise
static bool cc_other_read(void)
{
	return s.cfg.cc >= 0 && s.cc_other_seen && s.cc_own_reads < 2;
}

// A burst's reports start with its slot or sync report (Packet Interface 2.5.1.6, 2.5.2.6): the next read is another
// burst's
static void cc_burst(void)
{
	s.cc_burst_read = false;
}

static void cc_reads_clear(void)
{
	s.cc_other_seen = false;
	s.cc_gap = false;
	s.cc_own_reads = 0;
	s.cc_other_run = 0;
	s.cc_burst_read = false;
}

static void rx_voice_clear(void)
{
	if (s.rv[0].on || s.rv[1].on)
		s.rv_cut_ms = s.now;
	s.rv[0].on = false;
	s.rv[1].on = false;
	s.rv[0].ending = s.rv[1].ending = false;
}

// Slot i lost its sync within SCT_DMR_OTHER_LC_MS: its call's LC under the other slot's label is its own
static bool rv_lost(uint8_t i)
{
	if (s.rv[i].lost && (int32_t)(s.now - s.rv[i].lost_ms) >= SCT_DMR_OTHER_LC_MS)
		s.rv[i].lost = false;
	return s.rv[i].lost;
}

static void rx_voice_start(uint8_t slot, int8_t ts, uint32_t slot_n)
{
	bool was = s.rv[slot].on;

	s.rv[slot].on = true;
	s.rv[slot].lost = false;	// its call again, from a frame of its own: nothing to take from the other slot
	s.rv[slot].ts = ts;
	if (!was && !(s.rv[!slot].on && vf_slot(!slot)))	// which of the two has the frames from here on
		vf_clear_dir(VF_RX);	// the frames of a call before
	s.rv[slot].cc = s.rx_cc;
	s.rv[slot].index = 0;
	// Burst A is on air a slot after the header, but its count comes half a slot later: the terminator is on air 61
	// slots after the last header, and counted from a slot after it the 61st burst fell due as it was reported: one
	// burst too many, now and then (HIL test_dmr_rx_counters). And none is reported for SCT_DMR_HDR_HOLD_MS: the chip
	// misses a header of the lead-in now and then, and bursts counted in its gap, before the next header started the
	// count again, were too many too. The ones due by then go together. The embedded LC path sets its own times
	s.rv[slot].next_ms = s.now + SCT_DMR_SLOT_MS + SCT_DMR_SLOT_MS / 2;
	s.rv[slot].hold_ms = s.now + SCT_DMR_HDR_HOLD_MS;
	s.rv[slot].slot_n = slot_n;	// the header's or LC's: burst A comes one burst after it
	s.rv[slot].voiced = false;
	s.rv[slot].lc_due = false;
	s.rv[slot].ending = false;
}

// HAL_VF_REPEAT: the next talker can key up within the carrier's hold (SCT_DMR_CR_HOLD_MS), and the chip looks for a call
// again only after a loss. The terminator says that this one is over: lost now, ready with the next carrier
static void rx_over(void)
{
	if (REPEAT && s.cr_used && s.cr_sent != 0 && s.cr_sent != CR_UNSENT && carrier_restart())
		s.cr_want = 0;
}

// HAL_VF_REPEAT: a call's terminator, held until its last voice bursts had their frames (rx_voice_step)
static void rx_ended(uint8_t i)
{
	dmr_burst_t b;

	memset(&b, 0, sizeof(b));
	b.kind = DMR_BURST_TERMINATOR_LC;
	b.sync = s.sync;
	b.cc = s.rv[i].cc;
	b.ts = s.rv[i].ts;
	b.in_step = b.crc_ok = b.lc_valid = true;
	b.len = LC_BYTES;
	memcpy(b.lc, s.rv[i].lc, LC_BYTES);
	memcpy(b.payload, s.rv[i].lc, LC_BYTES);
	s.rv[i].on = false;
	s.rv[i].ending = false;
	rx_over();
	emit(DMR_EV_BURST_RX, b.ts, slot_take(b.ts, s.rv[i].slot_n + 2u), &b);
}

// A PI header in a call's lead-in (an encrypted call: headers, the PI header, then burst A). Burst A is on air a burst
// after it, not after the last header, so the voice count starts again from it as from a header. Counted from the
// header, the bursts went out a burst early: each waited for frames the chip hadn't reported yet, the ones the wait
// gave up on took silence, and from there every burst carried frames from an earlier position. Basic privacy plays
// that as a short delay; AES, whose keystream is per frame, plays noise (issue 1731)
static void rx_pi_lead_in(int8_t ts)
{
	uint8_t slot = ts == 2 ? 1 : 0;

	if (!s.rv[slot].on || s.rv[slot].voiced)
		return;
	s.rv[slot].next_ms = s.now + SCT_DMR_SLOT_MS + SCT_DMR_SLOT_MS / 2;
	if ((int32_t)(s.rv[slot].hold_ms - s.rv[slot].next_ms) < 0)
		s.rv[slot].hold_ms = s.rv[slot].next_ms;
}

// A frame the chip reports only because byte 3 bit 5 is set: kept for the control channels that need Accept invalid
// CRC (a CSBK or a multiple block one) while no call is playing on its slot, and for data blocks outside base station
// sync without a CACH (a chip may fail the last block of a packet with A set, modem-sct.md 6; the stack checks each
// packet's own CRC-32). Everything else it reports goes, as with the bit clear: in a call,
// or framed with base station sync and no CACH, the empty slot between bursts comes up as junk that would step the
// call's burst count or a packet's block count. Slotted (a CACH), a call on the other slot leaves this one's control
// channel alone, as on a composite control channel
static bool bad_frame_wanted(uint8_t prop, bool slotted, int8_t ts)
{
	uint8_t kind = prop & SCT_PROP_TYPE;
	bool call = slotted ? s.rv[ts == 2 ? 1 : 0].on : (s.rv[0].on || s.rv[1].on);

	if ((prop & SCT_PROP_VOICE) || call)
		return false;
	if (kind == DMR_BURST_RATE_12_DATA || kind == DMR_BURST_RATE_34_DATA || kind == DMR_BURST_RATE_1_DATA)
		return slotted || s.sync != DMR_SYNC_BS;
	return kind == DMR_BURST_CSBK || kind == DMR_BURST_MBC_HEADER || kind == DMR_BURST_MBC_CONT;
}

// Slot i's AT reading (at_heard). A busy one no report has repeated for SCT_DMR_AT_BUSY_MS is dropped: the chip doesn't
// report an unchanged CACH again, so after a lost idle report nothing else would end it, and a Tier III radio would
// send no request until the lock starts over
static uint8_t at_fresh(int i)
{
	if ((s.at[i] & DMR_TICK_AT_BUSY) && (int32_t)(s.now - s.at_ms[i]) >= SCT_DMR_AT_BUSY_MS)
		s.at[i] = 0;
	return s.at[i];
}

// A slot tick: from each DMR_SLOT_FOUND, and from a frame received on a slot with a CACH when no DMR_SLOT_FOUND gave
// that slot's. Once locked, the chip stops reporting DMR_SLOT_FOUND on a channel that keeps sending (a Tier III
// control channel), so its frames are the only ticks there: without them a Tier III access never reached its slot
// Each carries the AT bit of the last CACH naming its slot (at_heard)
static void slot_tick(int8_t ts, bool frame)
{
	if (ts == 1 || ts == 2) {
		uint8_t i = ts == 2 ? 1 : 0;

		if (frame && s.ticked[i] && s.now - s.tick_ms[i] < SCT_DMR_TICK_SAME_MS)
			return;
		s.tick_ms[i] = s.now;
		s.ticked[i] = true;
	}
	uint8_t at = (ts == 1 || ts == 2) && cach_on_air() ? at_fresh(ts - 1) : 0;

	emit_flags(DMR_EV_SLOT_TICK, ts, (uint8_t)(at | (cc_other_read() ? DMR_TICK_CC_OTHER : 0u)), air_slot(ts),
		   NULL);	// the received bursts' count space
}

static void rx_frame(const uint8_t *f, uint8_t flen)
{
	uint8_t prop = f[0];
	uint8_t n = f[1];
	const uint8_t *data = &f[2];
	dmr_burst_t b;
	uint32_t slot_n = 0;	// its slot count when not the air time's
	bool slotted = s.sync == DMR_SYNC_BS && cach_on_air();
	bool moved = false;	// labeled with the other slot: its time says nothing of either slot's

	(void)flen;
	memset(&b, 0, sizeof(b));
	b.sync = s.sync;
	b.cc = s.rx_cc;
	b.ts = s.ts;
	if (slotted)
		b.ts = (int8_t)((prop & SCT_PROP_TS2) ? 2 : 1);	// each frame's own slot: both slots come in turn
	b.in_step = true;
	bool end_restart = false;

	b.crc_ok = !s.fec_err && !(prop & SCT_PROP_BAD);
	if (!b.crc_ok)
		s.st.rx_fec++;
	else if (cc_heard(b.cc))
		s.cr_good = s.now;
	s.fec_err = false;	// this frame's, dropped or not: left set, it would fail the next good one
	s.st.rx_frames++;
	if ((prop & SCT_PROP_BAD) && !bad_frame_wanted(prop, slotted, b.ts))
		return;

	if ((prop & SCT_PROP_VOICE) != 0 || (prop & SCT_PROP_TYPE) == DMR_BURST_VOICE_LC_HEADER ||
	    (prop & SCT_PROP_TYPE) == DMR_BURST_TERMINATOR_LC) {
		// A voice call: its header, its terminator, or the LC of a superframe (a late entry, or a new talker without a
		// header). The chip plays the voice; the stack gets the LC to show the call
		bool embedded = (prop & SCT_PROP_VOICE) != 0;

		// A color code the channel doesn't use neither starts, restarts nor ends a call: under base station sync
		// with no CACH (a direct mode hotspot) the chip also decodes the empty slot between the sender's bursts, and
		// what it makes of the noise there had a call that never ended (modem-sct.md 6)
		if (n < LC_BYTES || !cc_heard(b.cc))
			return;
		uint8_t slot = b.ts == 2 ? 1 : 0;

		// Through a repeater, after a slot's sync loss beside a call on this slot, the lost call's terminators (its
		// LC, not this slot's call's) can come under this slot's label (measured), also once this slot's call ended.
		// They go to their own slot and keep the window open through the hang. Its other LCs so labeled start no call
		// here in the window, nor keep it open: a call with that LC on this slot comes once the window is over
		uint8_t o = slot ^ 1u;
		bool term = !embedded && (prop & SCT_PROP_TYPE) == DMR_BURST_TERMINATOR_LC;
		if (slotted && s.cfg.repeater && rv_lost(o) && memcmp(data, s.rv[o].lc, LC_BYTES) == 0) {
			if (s.rv[slot].on && memcmp(data, s.rv[slot].lc, LC_BYTES) == 0) {
				// This slot's own call has the same LC (one talkgroup on both slots): no telling them apart
				if (term)
					s.rv[o].lost = false;
			} else if (!term) {
				return;
			} else {
				s.rv[o].lost_ms = s.now;
				slot = o;
				b.ts = slot != 0 ? 2 : 1;
				moved = true;
			}
		}
		if (embedded && s.rv[slot].on && memcmp(data, s.rv[slot].lc, LC_BYTES) == 0)
			return;	// the running call's own LC from a superframe: nothing new
		// An LC after an FEC error event (with PROP bit 6 it was dropped above) starts no call and isn't kept as the
		// call's: the stack takes no LC with its CRC failed, and kept, it would hold back the chip's next report of
		// the same LC as a repeat, so the call would never show. A superframe's is dropped; a header goes to the
		// stack with its CRC failed and lc_valid clear, and the call starts from the next LC the chip reports (a late
		// entry). A terminator still ends the call: its slot type, which names it, has its own FEC
		if (!b.crc_ok && embedded)
			return;
		if (!b.crc_ok && (prop & SCT_PROP_TYPE) != DMR_BURST_TERMINATOR_LC) {
			b.kind = prop & SCT_PROP_TYPE;
			memcpy(b.lc, data, LC_BYTES);
			memcpy(b.payload, data, LC_BYTES);
			b.len = LC_BYTES;
			emit(DMR_EV_BURST_RX, b.ts, air_slot_take(b.ts), &b);
			return;
		}
		memcpy(b.lc, data, LC_BYTES);
		b.lc_valid = b.crc_ok;
		if (b.crc_ok)
			memcpy(s.rv[slot].lc, data, LC_BYTES);	// a failed terminator's isn't the call's
		if (REPEAT && embedded && !s.rv[slot].on) {
			// Joined late, with burst A's LC: its frames come with the next blocks, so it waits for them as the others do
			rx_voice_start(slot, b.ts, air_slot_take(b.ts));
			s.rv[slot].next_ms = s.now + SCT_DMR_SLOT_MS / 2;	// half a slot after its time on the air, as behind a header
			s.rv[slot].hold_ms = s.now;
			s.rv[slot].lc_due = true;
			return;
		}
		if (REPEAT && term && s.rv[slot].on) {
			if (s.rv[slot].ending)
				return;		// a repeat of it
			if ((int32_t)(s.now - s.rv[slot].next_ms) >= 0) {
				s.rv[slot].ending = true;
				s.rv[slot].end_ms = s.now;
				return;
			}
		}
		if (embedded) {
			// To the stack the next voice burst, with the LC embedded as a burst modem reports it, so the call is
			// taken as a late entry (a header here was a call heard from its start). A late entry's LC came with
			// burst A; a new talker's takes the place of the next burst, and the bursts go on from it
			if (!s.rv[slot].on) {
				slot_n = air_slot_take(b.ts);
				rx_voice_start(slot, b.ts, slot_n);
			} else {
				slot_n = slot_take(b.ts, s.rv[slot].slot_n + 2u);
				s.rv[slot].slot_n = slot_n;
			}
			b.cc = s.rv[slot].cc;	// a burst of the call the chip plays
			b.kind = DMR_BURST_VOICE;
			b.voice_index = s.rv[slot].index;
			b.len = DMR_VOICE_BYTES;
			vf_burst(&b, slot);
			s.rv[slot].index = (uint8_t)((s.rv[slot].index + 1) % 6);
			s.rv[slot].next_ms = s.now + SCT_DMR_SLOT_MS;
			s.rv[slot].hold_ms = s.now;
			s.rv[slot].voiced = true;
			s.st.rx_voice++;
		} else {
			b.kind = prop & SCT_PROP_TYPE;
			memcpy(b.payload, data, LC_BYTES);
			b.len = LC_BYTES;
			if (b.kind == DMR_BURST_TERMINATOR_LC) {
				if (s.rv[slot].on)
					rx_over();
				// Direct mode: the receiver ends a call by dropping the carrier, which starts the sync search
				// again. A sender keyed right after keeps the board's carrier up, so the chip stays on the ended
				// call's sync and misses a sender of the other family
				end_restart = s.rv[slot].on && !s.cfg.repeater && !s.rv[slot ^ 1].on && s.cr_used &&
					      s.cr_sent != 0 && s.cr_sent != CR_UNSENT;
				s.rv[slot].on = false;
			} else {
				// The chip voices the call from here on and says no more until it ends: the stack gets a voice
				// burst per slot, as it would from a burst modem, so it holds the call. A repeated header (when
				// the board has every one reported) starts the count again: the voice follows the last header
				slot_n = air_slot_take(b.ts);
				rx_voice_start(slot, b.ts, slot_n);
			}
		}
	} else {
		b.kind = prop & SCT_PROP_TYPE;
		if (b.kind == DMR_BURST_PI_HEADER)
			rx_pi_lead_in(b.ts);
		// A repeater slot carries one burst at a time: a control, idle or data burst on a slot whose call is played
		// ends that call (its terminator missed, or the call was a lost slot's under this label). Left on, its
		// bursts went on for good: a call on a control slot that carried none
		uint8_t k = b.ts == 2 ? 1 : 0;
		if (slotted && s.cfg.repeater && b.crc_ok && cc_heard(b.cc) && b.kind != DMR_BURST_PI_HEADER &&
		    s.rv[k].on) {
			s.rv[k].on = false;
			s.rv_cut_ms = s.now;
		}
		if (n > DMR_PAYLOAD_MAX)
			n = DMR_PAYLOAD_MAX;
		memcpy(b.payload, data, n);
		b.len = n;
		uint16_t mask = crc_mask(b.kind);

		// An MBC continuation comes as 12 octets with the CRC zeroed, and its CRC has no mask: left as it came,
		// every MBC failed the stack's check. That CRC is the last block's (LB set) and covers every
		// continuation: one before the last keeps its 12 octets, all data
		uint16_t *run = &s.mbc_crc[b.ts == 2];
		bool cont = b.kind == DMR_BURST_MBC_CONT && n == 12;

		if (b.kind == DMR_BURST_MBC_HEADER)
			*run = 0;
		if (cont && !(b.payload[0] & 0x80u)) {
			*run = fec_crc_ccitt_run(*run, b.payload, 12);
		} else if ((mask != 0 && n == 10) || cont) {
			// The chip checked and stripped the CRC; rebuild it so the burst reads as from any other modem. A
			// failed one is rebuilt inverted, so the stack's own check fails too (and the same octets repeat)
			uint16_t crc = (uint16_t)(~fec_crc_ccitt_run(cont ? *run : 0, b.payload, 10) ^ mask ^
						  (b.crc_ok ? 0u : 0xFFFFu));

			if (cont)
				*run = 0;

			b.payload[10] = (uint8_t)(crc >> 8);
			b.payload[11] = (uint8_t)crc;
			b.len = 12;
		}
	}
	emit(DMR_EV_BURST_RX, b.ts, slot_n != 0 ? slot_n : air_slot_take(b.ts), &b);
	if (slotted && !moved)
		slot_tick(b.ts, true);
	if (end_restart) {
		s.end_due = true;
		s.end_ms = s.now;
	}
}

// The voice bursts of a call the chip plays, one per 60 ms: no payload, or with voice_frames on the frames the chip
// reported, a burst waiting up to VF_RX_WAIT_MS for its block
static void rx_voice_step(void)
{
	for (uint8_t i = 0; i < 2; i++) {
		if (s.rv[i].on && (int32_t)(s.now - s.rv[i].hold_ms) < 0)
			continue;	// right after a header: maybe another comes
		for (int n = 0; s.rv[i].on && rx_on() && (int32_t)(s.now - s.rv[i].next_ms) >= 0 && n < 4; n++) {
			dmr_burst_t b;

			int32_t wait = VF_RX_WAIT_MS;

			if (s.rv[i].ending) {
				if ((int32_t)(s.rv[i].next_ms - s.rv[i].end_ms) > 0)
					break;		// past the call's last
				wait = VF_BLOCK_MS;	// the frames after its last whole block never come
			}
			if (vf_slot(i) && s.vf_ring[VF_RX].n < VF_BURST && (int32_t)(s.now - s.rv[i].next_ms) < wait)
				break;
			// Played on time (not caught up after a stall, nor held long for its voice frames): its time is its slot's,
			// within a quarter of the frame, so a tick never falls in the other slot's time
			bool on_time = n == 0 && (int32_t)(s.now - s.rv[i].next_ms) < SCT_DMR_SLOT_MS / 4;
			memset(&b, 0, sizeof(b));
			b.kind = DMR_BURST_VOICE;
			b.voice_index = s.rv[i].index;
			b.sync = s.sync;
			b.cc = s.rv[i].cc;	// the call's: a junk burst's slot type since then may have changed rx_cc
			b.ts = s.rv[i].ts;
			b.crc_ok = true;
			b.in_step = true;
			b.len = DMR_VOICE_BYTES;
			vf_burst(&b, i);
			if (s.rv[i].lc_due) {
				s.rv[i].lc_due = false;
				b.lc_valid = true;
				memcpy(b.lc, s.rv[i].lc, LC_BYTES);
			}
			s.rv[i].index = (uint8_t)((s.rv[i].index + 1) % 6);
			s.rv[i].next_ms += SCT_DMR_SLOT_MS;
			s.rv[i].slot_n = slot_take(b.ts, s.rv[i].slot_n + 2u);
			s.rv[i].voiced = true;
			s.st.rx_voice++;
			emit(DMR_EV_BURST_RX, b.ts, s.rv[i].slot_n, &b);
			// The chip reports no slot while it plays a call, and its voice isn't frames: each burst is its slot's
			// tick, or what waits for that slot (a Tier III disconnect sent mid call) waits for the call's end
			if (on_time && s.sync == DMR_SYNC_BS && cach_on_air())
				slot_tick(b.ts, true);
		}
		if (s.rv[i].on && s.rv[i].ending) {
			if ((int32_t)(s.rv[i].next_ms - s.rv[i].end_ms) > 0)
				rx_ended(i);
			continue;
		}
		if (s.rv[i].on && (int32_t)(s.now - s.rv[i].next_ms) >= (vf_slot(i) ? VF_RX_WAIT_MS : 0)) {
			s.rv[i].next_ms = s.now + SCT_DMR_SLOT_MS;	// fell behind (a stalled task): no burst storm
			if (rx_on()) {	// four bursts caught up and still late (keyed, none are due)
				health_mark();
				s.st.rx_late++;
			}
		}
	}
}

// A CACH's AT bit, for the slot its TC names (ETSI TS 102 361-1 4.5). Once the slot is verified the chip reports a CACH
// only when it differs from one reported before (Packet Interface 1.2.88), so a reading stands until the next report, a
// busy one for SCT_DMR_AT_BUSY_MS at most (at_fresh). Which earlier report it is compared with isn't documented: an idle
// report also ends the other slot's busy, so a withdrawn slot (TS 102 361-4 6.2.1.1.3) doesn't stay busy whichever it is
static void at_heard(uint8_t v)
{
	uint8_t i = (v & SCT_SLOT_TC) ? 1 : 0;

	if (v & SCT_SLOT_INVERTED) {	// the earlier reports had the slots swapped
		uint8_t t = s.at[0];
		uint32_t ms = s.at_ms[0];

		s.at[0] = s.at[1];
		s.at[1] = t;
		s.at_ms[0] = s.at_ms[1];
		s.at_ms[1] = ms;
	}
	if (v & SCT_SLOT_AT) {
		s.at[i] = DMR_TICK_AT_KNOWN | DMR_TICK_AT_BUSY;
		s.at_ms[i] = s.now;
	} else {
		s.at[i] = DMR_TICK_AT_KNOWN;
		s.at[i ^ 1u] &= (uint8_t)~DMR_TICK_AT_BUSY;
	}
}

static void rx_slot_found(uint8_t v)
{
	s.st.last_slot_found = v;
	if (v & SCT_SLOT_BS) {
		// Verified (SCT_SLOT_VERIFIED): the chip's slot numbering is settled, and only now does an aligned start
		// land on the slot asked; a report after that without the flag is a CACH that changed, not a new doubt
		// A hunt this long ends, about one time in three, with a verified slot that is the other one (modem-sct.md 6):
		// start it over, once
		// Only on a repeater channel: a direct mode sender with BS sync has no CACH, and the restart cut its call
		// (issue 910)
		if (s.cfg.repeater && !s.slot_verified && !(v & SCT_SLOT_VERIFIED) && !s.rehunted && s.tx == TX_IDLE &&
		    ++s.slot_hunt >= SCT_DMR_HUNT_LONG) {
			s.rehunted = true;
			s.slot_hunt = 0;
			s.hunting = false;
			s.at[0] = s.at[1] = 0;
			s.st.rehunts++;
			send_rx_mode();
			return;
		}
		if (v & SCT_SLOT_VERIFIED)
			s.slot_verified = true;
		s.hunting = s.cfg.repeater && !s.slot_verified && s.tx == TX_IDLE;
		s.hunt_ms = s.now;
		s.sync = DMR_SYNC_BS;
		s.ts = cach_on_air() ? (int8_t)((v & SCT_SLOT_TC) ? 2 : 1) : 0;	// TC: the outbound burst after the CACH
		if (s.ts != 0)
			at_heard(v);
		// A repeater's idle output reports no frames: the stack sees its CACH this way, or it would wake a
		// repeater that is up while a key-up waits for the verified report
		slot_tick(s.ts, false);
	} else {
		switch (v & 0x03) {
		case 1:
			s.sync = DMR_SYNC_TS1;
			s.ts = 1;
			break;
		case 2:
			s.sync = DMR_SYNC_TS2;
			s.ts = 2;
			break;
		default:
			s.sync = DMR_SYNC_MS;
			s.ts = 0;
			break;
		}
	}
}

// A frame refused. The one that starts a call's voice ends the transmission: no burst of the call would go out
static void frame_refused(uint8_t code)
{
	s.st.naks++;
	s.st.last_nak = code;
	if (s.tx_owed != 0)
		s.tx_owed--;
	if (f_answered(false))
		return;		// burst F's field: it has no burst, so the count stands
	s.tx_off = true;
	s.waiting = false;	// the next one may go
	s.lc_own = false;
	if (s.voice_start)
		tx_reject();
}

// One retry of a start the chip refused part of
static void start_refused(void)
{
	s.start_wait = false;
	if (!s.start_retried) {
		s.start_retried = true;
		s.restart = true;
	} else {
		sct_health_fail(&s.health, SCT_FAULT_MODE, s.now);	// refused twice: the chip is restarted
	}
}

static void x_rx_lock_slot(int8_t ts);

static void rx_ack(uint8_t id, uint8_t code)
{
	if (id == SCT_F_DATA_FRAME) {
		if (code == SCT_ACK_OK) {
			s.tx_heard = true;
			if (s.tx_owed != 0)
				s.tx_owed--;	// also one that comes after its slot
			if (!f_answered(true))
				frame_taken();
		} else
			frame_refused(code);
		return;
	}
	if (code != SCT_ACK_OK) {
		s.st.naks++;
		s.st.last_nak = code;
		if (s.start_wait)
			start_refused();
	} else if (id == SCT_F_DMR_CALL_SLOT && s.start_wait) {	// the last of the start
		s.start_wait = false;
		s.start_retried = false;
		sct_health_answer(&s.health, true, s.now);
		if (s.slot_due)
			x_rx_lock_slot(s.rx_slot);
	}
	if (id == (s.mode_slot ? SCT_F_DMR_CALL_SLOT : SCT_F_WORK_MODE) && s.mode_wait) {
		s.mode_wait = false;
		if (code != SCT_ACK_OK)
			tx_reject();
	}
}

static void rx_status(uint8_t code)
{
	switch (code) {
	case SCT_ACK_OK:
		break;
	case SCT_ACK_RESET_READY:
		if (s.waiting || f_out()) {	// a frame out: its refusal (a frame the chip can't send is answered so)
			frame_refused(code);
			break;
		}
		// The chip answers the start and a new configuration with this. Later, it restarted under us: what the
		// start set is gone
		if (s.running && (int32_t)(s.now - s.restart_ms) >= SCT_DMR_RESTART_MS) {
			s.st.chip_restarts++;
			health_mark();
			s.restart = true;
		}
		break;
	case SCT_ACK_SLIPPED:
		// The link's word framing was a byte out (sct_link.c): what went since was lost. Once the answers stop,
		// the start goes again (resync_step)
		s.resync = true;
		s.resync_ms = s.now;
		if (s.waiting || f_out()) {
			s.st.tx_timeouts++;
			s.tx_off = true;	// what was out is lost
			if (s.waiting)
				s.f_owed = false;	// the frame out is lost too
			frame_refused(code);
			break;
		}
		s.st.naks++;
		s.st.last_nak = code;
		s.tx_off = true;	// may be a refusal of a frame sent before
		break;
	case SCT_ACK_FAR_DONE: {
		// The frames sent have gone on the air. After the last one (a slot after it at the soonest, so not an
		// earlier frame's, and not the voice start's own) that ends the transmission, also when it comes before the drain
		bool last = s.tx == TX_DRAIN || (s.tx == TX_ENDING && s.q_count == 0);

		frame_taken();
		if ((int32_t)(s.now - s.frame_ms) >= SCT_DMR_SLOT_MS)
			s.chip_full = false;	// not an earlier frame's
		if (last && (int32_t)(s.now - s.sent_ms) >= SCT_DMR_SLOT_MS &&
		    (int32_t)(s.now - s.voice_ms) > SCT_DMR_VOICE_DONE_MS)
			tx_finish();
		break;
	}
	default:
		if (s.waiting || f_out() || (s.f_owed && s.tx != TX_IDLE)) {
			s.st.tx_timeouts++;
			frame_refused(code);
			break;
		}
		s.st.naks++;
		s.st.last_nak = code;
		s.tx_off = true;	// may be a refusal of a frame sent before
		if (s.start_wait)
			start_refused();
		break;
	}
}

// slot_sync: slot k (0: TS 1) lost sync while the other slot carries a call. Only k's call ends; the receiver keeps
// its sync and the stack its call. False: no call on the other slot, so the loss is the whole receiver's
static bool slot_lost(uint8_t k)
{
	if (!s.rv[k ^ 1u].on)
		return false;
	if (s.rv[k].on) {
		s.rv[k].on = false;
		s.rv[k].lost = true;
		s.rv[k].lost_ms = s.now;
		s.rv_cut_ms = s.now;
	}
	return true;
}

static void rx_event(uint8_t code)
{
	s.st.last_event = code;
	switch (code) {
	case SCT_EV_DATA_SYNC_FEC:
		s.fec_err = true;
		cc_burst();
		break;
	case SCT_EV_DATA_SYNC:
	case SCT_EV_VOICE_SYNC:
		s.fec_err = false;
		cc_burst();
		break;
	case SCT_EV_SYNC_LOST_TS2:
	case SCT_EV_SYNC_LOST:
	case SCT_EV_CARRIER_LOST:
		if (code == SCT_EV_SYNC_LOST_TS2 && !s.port->slot_sync)
			break;
		// A direct channel's call is on one slot the engine doesn't know, and the chip searches both: the loss of
		// either leaves the call, which its terminator or the carrier's loss ends
		if (code != SCT_EV_CARRIER_LOST && s.port->slot_sync && !s.cfg.repeater && (s.rv[0].on || s.rv[1].on))
			break;
		if (code != SCT_EV_CARRIER_LOST && s.port->slot_sync && slot_lost(code == SCT_EV_SYNC_LOST_TS2))
			break;
		lock_reset();
		s.cc_own_reads = 0;
		for (uint8_t i = 0; i < 2; i++)
			if (s.rv[i].on && s.rv[i].ending)
				rx_ended(i);	// its terminator came: over, not lost
		rx_voice_clear();
		if (rx_on())
			emit(DMR_EV_SYNC_LOST, s.ts, next_counter(), NULL);
		s.sync = DMR_SYNC_NONE;
		break;
	case SCT_EV_UNSUPPORTED_CALL:
	case SCT_EV_WRONG_VOCODER:
		s.st.rx_unsupported++;
		break;
	default:
		break;
	}
}

// The engine has a packet of its own out or queued (a frame, the start, WORK_MODE): a general-error ACK may be its
static bool engine_busy(void)
{
	return s.waiting || f_out() || s.start_wait || s.mode_wait || s.q_count != 0;
}

// The answer to the field a board asked for. Not the engine's: a refusal isn't counted as a NAK. A general-error ACK
// is the field's only while the engine has nothing out; otherwise the engine gets it and the field times out
static bool field_answer(uint8_t id, const uint8_t *d, uint8_t n, bool ack)
{
	if (s.field.state != FIELD_WAIT)
		return false;
	if (s.field.codec) {
		if (id != SCT_F_ACK)
			return false;
		s.field.state = d[0] == SCT_ACK_OK ? FIELD_DONE : FIELD_REFUSED;
		return true;
	}
	if (id == SCT_F_ACK && !ack && !engine_busy() && d[0] != SCT_ACK_OK && d[0] != SCT_ACK_FAR_DONE && d[0] != SCT_ACK_RESET_READY) {
		s.field.state = FIELD_REFUSED;	// the chip's general error for a packet it couldn't take
		return true;
	}
	if (id != s.field.id)
		return false;
	if (ack == s.field.read)
		return false;
	if (ack) {
		s.field.state = d[0] == SCT_ACK_OK ? FIELD_DONE : FIELD_REFUSED;
		return true;
	}
	s.field.n = n < sizeof(s.field.data) ? n : (uint8_t)sizeof(s.field.data);
	memcpy(s.field.data, d, s.field.n);
	s.field.state = FIELD_DONE;
	return true;
}

static bool log_wanted(uint8_t id)
{
	for (uint8_t i = 0; i < SCT_DMR_LOG_IDS; i++) {
		if (s.log_id[i] == id || s.log_id[i] == SCT_DMR_LOG_ALL)
			return true;
	}
	return false;
}

#if CONFIG_DEBUGLINK
// One reported field as hex lines in the debug link's log, LOG_LINE_BYTES a line (a dlog line holds 80 characters).
// Out of line, so its line buffer is on the stack only while a field is logged
#define LOG_LINE_BYTES	24
static __attribute__((noinline)) void log_field(uint8_t type, uint8_t id, const uint8_t *d, uint8_t n)
{
	static const char hexd[] = "0123456789abcdef";
	char hex[2 * LOG_LINE_BYTES + 1];
	uint8_t at = 0;

	do {
		uint8_t k = (uint8_t)(n - at < LOG_LINE_BYTES ? n - at : LOG_LINE_BYTES);

		for (uint8_t i = 0; i < k; i++) {
			hex[2 * i] = hexd[d[at + i] >> 4];
			hex[2 * i + 1] = hexd[d[at + i] & 0x0F];
		}
		hex[2 * k] = '\0';
		dlog("sct %02x %02x %u+%u %s", type, id, n, at, hex);
		at = (uint8_t)(at + k);
	} while (at < n);
}
#endif

// The encoder's block (rec_begin): whole frames into the ring; with the ring full the oldest goes
static void rec_put(const uint8_t *d, uint8_t n)
{
	for (uint8_t at = 0; (uint8_t)(n - at) >= PLAY_FRAME_BYTES; at = (uint8_t)(at + PLAY_FRAME_BYTES)) {
		if (s.rec_n == REC_FRAMES) {
			s.rec_head = (uint8_t)((s.rec_head + 1u) % REC_FRAMES);
			s.rec_n--;
			s.st.rec_lost++;
		}
		memcpy(&s.rec_buf[((s.rec_head + s.rec_n) % REC_FRAMES) * PLAY_FRAME_BYTES], d + at, PLAY_FRAME_BYTES);
		s.rec_n++;
		s.st.rec_frames++;
	}
}

// A raw write (an ID the length table doesn't know) can be a request answered by a report, such as a data memory
// read (`20 3F <word>`). The walk stops at that ID, since its length can't be told; when it is the ID a raw write
// waits on, the rest of the packet is the answer. Any other unknown ID stays a bad packet
static bool raw_answer(const sct_fields_t *it)
{
	uint8_t id = it->p[0];

	if (s.field.state != FIELD_WAIT || s.field.read || id != s.field.id || sct_field_len(id) != SCT_LEN_UNKNOWN ||
	    (it->type & SCT_TYPE_READ) == 0 || it->left < 2u)
		return false;
	uint16_t n = (uint16_t)(it->left - 1u);
#if CONFIG_DEBUGLINK
	if (s.log_id[0] != 0 && log_wanted(id))
		log_field(it->type, id, it->p + 1, (uint8_t)(n > 255u ? 255u : n));
#endif
	s.field.n = n < sizeof(s.field.data) ? (uint8_t)n : (uint8_t)sizeof(s.field.data);
	memcpy(s.field.data, it->p + 1, s.field.n);
	s.field.state = FIELD_DONE;
	return true;
}

// Whether a speaker block goes on this request
static bool spk_due(uint8_t st)
{
	int8_t half = (st & PCM_REQ_HALF) != 0;

	if (s.spk_half < 0)
		s.spk_half = half;
	if (half != s.spk_half) {
		if (++s.spk_stale < SPK_STALE_MAX)
			return false;
		s.spk_half = half;
	}
	s.spk_stale = 0;
	return (st & PCM_REQ_WAITS) == 0;
}

// A second speaker write before the chip has taken the first replaces it and loses both (modem-sct.md 7.3).
// True: a write went out less than PCM_SPK_MIN_MS ago, so this one waits. The caller keeps the request (pcm_want or
// spk_owed) and spk_owed_step answers it once the window has passed. spk_half stays the half expected after the last
// write, so a repeat of the half just answered is still turned away
static bool spk_recent(void)
{
	if (s.port->pcm_ctl == 0 || !s.spk_sent)
		return false;
	if ((uint32_t)(s.now - s.spk_sent_ms) >= PCM_SPK_MIN_MS) {
		s.spk_sent = false;
		return false;
	}
	return true;
}

static bool spk_hold_if_recent(void)
{
	if (!spk_recent())
		return false;
	s.st.spk_held++;
	return true;
}

// One speaker block per request: a second write before the chip has taken the first replaces it, and both are lost.
// always_inline: keeps spk_answer's call stack from growing on the modem task
static inline __attribute__((always_inline)) void spk_send_pkt(const uint8_t *pkt)
{
	if (s.port->send(pkt, PCM_HDR + PCM_BYTES + 1, s.port->ctx)) {
		s.st.pcm_spk++;
		s.spk_half ^= 1;
		s.spk_sent = true;
		s.spk_sent_ms = s.now;
	}
}

// The speaker block the callback left in the caller's buffer, framed in place as the control write that plays it:
// the samples MSB first, the header in the words before them, the pad after
static void pcm_frame(void)
{
	int16_t *blk = s.pcm_buf + PCM_AT;
	uint8_t *b = (uint8_t *)blk;

	for (uint16_t i = 0; i < AUDIO_BLOCK_SAMPLES; i++) {
		uint16_t v = (uint16_t)blk[i];

		b[2 * i] = (uint8_t)(v >> 8);
		b[2 * i + 1] = (uint8_t)v;
	}
	static const uint8_t hdr[PCM_HDR] = { SCT_SYNC0, SCT_SYNC1, SCT_SYNC2, (3 + PCM_BYTES) >> 8,
					      (uint8_t)(3 + PCM_BYTES), SCT_TYPE_CONTROL, PCM_FIELD, PCM_COUNT_HI,
					      PCM_COUNT_LO };
	memcpy(b - PCM_HDR, hdr, PCM_HDR);
	b[PCM_BYTES] = 0;	// the pad: the packet is odd
	s.pcm_ready = true;
}

static void pcm_send(void)
{
	const uint8_t *b = (const uint8_t *)(s.pcm_buf + PCM_AT) - PCM_HDR;

	s.pcm_ready = s.pcm_want = false;
	spk_send_pkt(b);
}

// Playback asks for a block only once it has taken one: a silent one starts it
static void pcm_prime(void)
{
	s.pcm_heard_ms = s.now;
	memset(s.pcm_buf + PCM_AT, 0, PCM_BYTES);
	pcm_frame();
	pcm_send();
}

// The chip's playback of the MCU's blocks (pcm_play_io) runs now: outside a transmission
static bool pcm_playing(void)
{
	return s.port->pcm_ctl == 0 && s.port->pcm_play_io != 0 && !s.pcm_tx;
}

static uint8_t pcm_io(void)
{
	return pcm_playing() ? s.port->pcm_play_io : s.port->pcm_rec_io;
}

static void spk_answer(void);
static void play_sync(void);
// A transmission on the stream (pcm_tx) with the board's speaker feed: the chip's DAC carries the board's samples
// (sct_dmr_port_t.spk_pull) in place of the callback's speaker blocks
static bool spk_feed(void)
{
	return s.pcm_tx && s.port->spk_pull != NULL;
}

static void spk_feed_req(uint8_t st)
{
	if (!spk_due(st)) {
		s.st.spk_held++;
		return;
	}
	if (spk_hold_if_recent())
		s.spk_owed = true;
	else
		spk_answer();
}

// Poll: a request held by PCM_SPK_MIN_MS gets its block once the window has passed
static void spk_owed_step(void)
{
	if (spk_recent())
		return;
	if (s.spk_owed) {
		s.spk_owed = false;
		if (spk_feed() || (s.rec && s.port->spk_pull != NULL))
			spk_answer();
	} else if (s.pcm_want && s.pcm_ready && !spk_feed()) {
		pcm_send();
	}
}

// A chip restart is due for an open PCM stream (matching sct_dmr_restart_due): hold off new vocoder wakes so
// vocoder_task cannot starve the restart
static bool pcm_restart_pending(void)
{
	return !s.pcm_tx && sct_health_due_soon(&s.health, s.now);
}

// A report of the PCM stream: a microphone block (to the callback, whose speaker block goes on the chip's next
// request) or a request. False: not one
static bool pcm_report(const sct_fields_t *it)
{
	if (!s.pcm || (it->type & SCT_TYPE_READ) == 0 || it->left < 2 || it->p[0] != PCM_FIELD)
		return false;
	bool req = it->left == 2;
	if (!req && (it->left < 3 + PCM_BYTES || it->p[1] != PCM_COUNT_HI || it->p[2] != PCM_COUNT_LO))
		return false;
	// Clear stream/silent faults from this live PCM packet before checking whether a persistent fault still needs a
	// restart, so recovered audio is not dropped and half-duplex playback does not stall
	s.pcm_heard_ms = s.now;
	s.pcm_timed = true;
	s.pcm_stall_run = 0;
	sct_health_stream_end(&s.health, true, s.now);
	if (req) {
		if (spk_feed()) {
			spk_feed_req(it->p[1]);
		} else if (s.port->pcm_ctl != 0 && !spk_due(it->p[1])) {
			s.pcm_want = false;
		} else if (s.pcm_ready) {
			if (spk_hold_if_recent())
				s.pcm_want = true;	// sent by spk_owed_step once the window has passed
			else
				pcm_send();
		} else {
			s.pcm_want = true;	// answered by the next block made
			s.st.pcm_spk_wait++;
		}
		if (pcm_playing() && !s.pcm_mic && !pcm_restart_pending()) {
			// No microphone in playback: the request paces the callback, which makes the block after this one
			memset(s.pcm_buf + PCM_AT, 0, PCM_BYTES);
			s.pcm_mic = true;
			s.port->pcm_wake(s.port->ctx);
		}
		return true;
	}
	int16_t *blk = s.pcm_buf + PCM_AT;
	const uint8_t *d = it->p + 3;

	if (s.pcm_mic) {
		s.st.pcm_mic_lost++;	// the board's task still has the previous one: the buffer is its
		return true;
	}
	if (pcm_restart_pending())
		return true;
	if (s.pcm_ready) {
		s.st.pcm_spk_lost++;	// overwritten below: the chip never asked for it
		s.pcm_ready = false;
	}
	for (uint16_t i = 0; i < AUDIO_BLOCK_SAMPLES; i++)
		blk[i] = (int16_t)(d[2 * i] | (d[2 * i + 1] << 8));
	s.st.pcm_mic++;
	s.pcm_mic = true;
	s.port->pcm_wake(s.port->ctx);
	return true;
}

static void lock(void);
static void unlock(void);

// The port's enter before the engine's first packet to the chip (DMR, play, record, PCM, ring), its leave once none
// of them is left: a chip the board keeps in another mode between DMR uses (FM audio through it) is taken out of it
// and put back. False: enter refused, and the start that wanted the chip fails
static bool chip_enter(void)
{
	if (s.entered)
		return true;
	if (s.port->enter != NULL && !s.port->enter(s.port->ctx))
		return false;
	s.entered = true;
	return true;
}

static void chip_leave(void)
{
	if (!s.entered || s.started || s.play || s.rec || s.pcm || s.raw_rx)
		return;
	s.entered = false;
	if (s.port->leave != NULL)
		s.port->leave(s.port->ctx);
}

// The callback outside the lock: the packets keep flowing meanwhile, and a microphone block that comes before it
// ends is dropped (pcm_report), so the buffer is the callback's alone. A stop meanwhile (x_pcm_stop) leaves the block
// unsent, and pcm_stop waits for the end (pcm_wait)
void sct_dmr_pcm_run(void)
{
	lock();
	if (!s.pcm || !s.pcm_mic || (s.port->ready != NULL && !s.port->ready(s.port->ctx))) {
		s.pcm_mic = false;
		unlock();
		return;
	}
	int16_t *blk = s.pcm_buf + PCM_AT;

	s.pcm_busy = true;	// pcm_start refuses until the end, so the callback and its buffer stay as they are
	unlock();
	s.pcm_cb(blk, blk, s.pcm_ctx);
	lock();
	s.pcm_busy = false;
	if (s.pcm && !spk_feed()) {
		pcm_frame();
		if (s.pcm_want && !spk_hold_if_recent())
			pcm_send();	// held: pcm_want stays, and spk_owed_step sends once the window has passed
	}
	s.pcm_mic = false;
	unlock();
}

bool sct_dmr_pcm_busy(void)
{
	return s.pcm_busy;
}

// The board's speaker feed (sct_dmr_port_t.spk_pull): one block a request, from the board's samples
static void spk_answer(void);
static bool spk_request(const sct_fields_t *it)
{
	if (!s.rec || s.port->spk_pull == NULL || (it->type & SCT_TYPE_READ) == 0 || it->left != 2 ||
	    it->p[0] != PCM_FIELD)
		return false;
	spk_feed_req(it->p[1]);
	return true;
}

static void spk_answer(void)
{
	static const uint8_t hdr[PCM_HDR] = { SCT_SYNC0, SCT_SYNC1, SCT_SYNC2, (3 + PCM_BYTES) >> 8,
					      (uint8_t)(3 + PCM_BYTES), SCT_TYPE_CONTROL, PCM_FIELD, PCM_COUNT_HI,
					      PCM_COUNT_LO };
	// One buffer for the samples and the packet: they come in a byte after the header and go big endian into place
	// in order, each written over bytes already read
	int16_t w[(PCM_HDR + 1 + PCM_BYTES + 1) / 2];
	uint8_t *pkt = (uint8_t *)w;
	int16_t *blk = w + (PCM_HDR + 1) / 2;

	s.spk_ms = s.now;
	s.spk_run = 0;
	uint16_t n = s.port->spk_pull(blk, AUDIO_BLOCK_SAMPLES, s.port->ctx);

	memcpy(pkt, hdr, PCM_HDR);
	for (uint16_t i = 0; i < AUDIO_BLOCK_SAMPLES; i++) {
		uint16_t v = i < n ? (uint16_t)blk[i] : 0;

		pkt[PCM_HDR + 2 * i] = (uint8_t)(v >> 8);
		pkt[PCM_HDR + 2 * i + 1] = (uint8_t)v;
	}
	pkt[PCM_HDR + PCM_BYTES] = 0;
	spk_send_pkt(pkt);
	if (n < AUDIO_BLOCK_SAMPLES)
		s.st.pcm_spk_wait++;
}

// The first poll or packet after a start times it: s.now can be old at the start (the first one waits out the boot),
// and the chip's answer to it would look like a restart
static void time_start(void)
{
	if (!s.start_wait || s.start_timed)
		return;
	s.start_timed = true;
	s.start_ms = s.now;
	s.restart_ms = s.now;
}

static void packet(const uint8_t *pkt, uint16_t len, uint32_t now_ms)
{
	sct_fields_t it;
	uint8_t id, n;
	const uint8_t *d;
	bool ack;

	s.now = now_ms;
	time_start();
	if (!sct_fields_begin(&it, pkt, len, false)) {
		s.st.rx_bad++;
		return;
	}
	if (it.type & SCT_TYPE_CODEC) {
		// A codec register's answer: not the DMR side's, only an ACK_MESSAGE for a codec write sent as a field
		while (s.field.state == FIELD_WAIT && s.field.codec && sct_fields_next(&it, &id, &d, &n, &ack))
			(void)field_answer(id, d, n, ack);
		return;
	}
	if (spk_request(&it) || pcm_report(&it)) {
		s.pcm_heard_ms = now_ms;
		s.pcm_timed = true;
		s.pcm_stall_run = 0;
		sct_health_stream_end(&s.health, true, now_ms);
		return;
	}
	while (sct_fields_next(&it, &id, &d, &n, &ack)) {
		if (s.play_ring && !ack && id == SCT_F_CHAN_D && n == PLAY_FRAMES * PLAY_FRAME_BYTES)
			play_sync();
#if CONFIG_DEBUGLINK
		if (!ack && s.log_id[0] != 0 && log_wanted(id))
			log_field(it.type, id, d, n);
#endif
		if (field_answer(id, d, n, ack)) {
			sct_health_answer(&s.health, false, now_ms);
			continue;
		}
		if (ack || id == SCT_F_ACK)
			sct_health_answer(&s.health, false, now_ms);
		if (id == SCT_F_ACK) {
			rx_status(d[0]);
			continue;
		}
		if (ack) {
			rx_ack(id, d[0]);
			continue;
		}
		if (id == SCT_F_CHAN_D && s.rec) {
			rec_put(d, n);
			continue;
		}
		if (id == SCT_F_CHAN_D && s.vf == HAL_VF_CODEC && s.running && s.tx != TX_IDLE) {
			rec_put(d, n);	// the encoder's, for rec_frame
			continue;
		}
		if (id == SCT_F_CHAN_D && s.vf && s.running && rx_on()) {
			for (uint8_t at = 0; (uint8_t)(n - at) >= PLAY_FRAME_BYTES; at = (uint8_t)(at + PLAY_FRAME_BYTES))
				vf_put(VF_RX, d + at);
			s.st.vf_rx += n / PLAY_FRAME_BYTES;
			continue;
		}
		if (!s.running)
			continue;
		switch (id) {
		case SCT_F_DMR_CC:
			cc_read(d[0] & 0x0F);
			if (cc_heard(s.rx_cc))
				s.cr_heard = s.cr_decoded = now_ms;
			break;
		case SCT_F_DMR_SLOT_TYPE:
			cc_read(d[0] >> 4);
			if (cc_heard(s.rx_cc))
				s.cr_heard = s.cr_decoded = now_ms;
			break;
		case SCT_F_DMR_SLOT_FOUND:
			s.cr_heard = s.cr_decoded = now_ms;
			cc_burst();
			rx_slot_found(d[0]);
			break;
		case SCT_F_NEW_EVENT:
			rx_event(d[0]);
			break;
		case SCT_F_DATA_FRAME:
			if (cc_heard(s.rx_cc))
				s.cr_heard = s.cr_decoded = now_ms;
			if (rx_on())
				rx_frame(d, n);
			break;
		default:
			break;
		}
	}
	if (it.left != 0 && !raw_answer(&it))
		s.st.rx_bad++;
	tx_step();
	rx_voice_step();
	vf_route();
}


// --- hal_dmr_modem ---

// The board's start fields of one packet type (TYPE 5 or TYPE 0), in its order
// The vocoder plays the MCU's frames with no call on the air (modem-sct.md 7): the work mode's audio loop-back with
// layer 2 processing, then the decoder's input from the MCU. Without the loop-back the chip refuses the frames
// unless a DMR call it receives has started the decoder. The frames go four to a CHAN_D block, as the chip reports
// them in a call; the chip acknowledges each block

// The decoder's words with each block: the chip clears them on its own events
static void add_ring_play(sct_pkt_t *p)
{
	add_mem_write(p, W_DEC_IO, VOCODER_IO_MCU_IN | VOCODER_IO_DEMOD_OUT);
	add_mem_write(p, W_DEC_RUN, 2u);
}

// The decoder for a ring play: fed by the MCU while the demodulator runs, a block's size, its words
static void add_ring_play_setup(sct_pkt_t *p)
{
	static const uint8_t block[3] = { SCT_F_CHAN_D, CHAN_D_CTL_LEN, CHAN_D_CTL_4FRAMES };

	sct_pkt_add1(p, SCT_F_VOCODER_IO_SET, VOCODER_IO_MCU_IN | VOCODER_IO_DEMOD_OUT);
	sct_pkt_add_raw(p, block, sizeof(block));
	add_ring_play(p);
}

static bool play_block(bool first)
{
	sct_pkt_t p;

	sct_pkt_begin(&p, SCT_TYPE_CONTROL);
	if (first && s.play_ring) {
		add_mem_write(&p, W_PLAY_IDX, 0u);
		add_mem_write(&p, W_PLAY_RD, 0u);
		add_mem_write(&p, W_PLAY_WR, 0u);
	}
	sct_pkt_add(&p, SCT_F_CHAN_D, s.play_buf, PLAY_FRAMES * PLAY_FRAME_BYTES);
	if (s.play_ring)
		add_ring_play(&p);	// cleared at the play's end, so never on the DMR engine's own blocks
	s.play_n -= PLAY_FRAMES;
	memmove(s.play_buf, &s.play_buf[PLAY_FRAMES * PLAY_FRAME_BYTES], (size_t)s.play_n * PLAY_FRAME_BYTES);
	if (!send(&p))
		return false;
	s.st.play_blocks++;
	return true;
}

static bool raw_rx_send(sct_pkt_t *p);
static bool raw_rx_begin(void);
static void add_start_fields(sct_pkt_t *p, bool dmr, bool vocoder);

static void play_abort(void);
static bool play_begin(void)
{
	static const uint8_t idle[3] = { 0, 0, 0 }, loop[3] = { 0x03, 0x03, 0x00 };
	sct_pkt_t p;

	if (s.play && s.play_closing)
		play_abort();	// the last call's tail: the new call's frames take over
	if (s.port == NULL || s.running || s.rec || s.pcm || (s.port->ready != NULL && !s.port->ready(s.port->ctx)) ||
	    !chip_enter())
		return false;
	s.play_n = 0;
	s.play_paced = s.play_closing = s.play_tail = s.play_lead = false;
	s.play_ring = s.raw_rx;
	if (s.play_ring) {
		// The ring keeps the chip's receive: no work mode change
		sct_pkt_begin(&p, SCT_TYPE_CONTROL);
		add_ring_play_setup(&p);
		s.play = send(&p);
		s.play_ring = s.play;
		return s.play;
	}
	sct_pkt_begin(&p, SCT_TYPE_DMR);
	sct_pkt_add1(&p, SCT_F_CARRIER_READY, 0);
	sct_pkt_add(&p, SCT_F_WORK_MODE, idle, 3);
	sct_pkt_add1(&p, SCT_F_PROCESS_MODE, 0x02);
	if (!send(&p))
		return false;
	sct_pkt_begin(&p, SCT_TYPE_DMR);
	sct_pkt_add(&p, SCT_F_WORK_MODE, loop, 3);
	if (!send(&p))
		return false;
	sct_pkt_begin(&p, SCT_TYPE_CONTROL);
	sct_pkt_add1(&p, SCT_F_VOCODER_IO_SET, VOCODER_IO_MCU_IN);
	s.play = send(&p);
	return s.play;
}

static bool x_play_begin(void)
{
	bool ok = play_begin();

	if (!ok && s.port != NULL)
		chip_leave();
	return ok;
}

static void play_step(void);
static void x_play_frame(const uint8_t ambe72[PLAY_FRAME_BYTES])
{
	if (!s.play_ring) {
		// A loop-back play, or the DMR side's own call through the MCU: the chip takes each block as it comes
		if (!s.play && !(s.vf == HAL_VF_CODEC && s.running && s.tx == TX_IDLE))
			return;
		memcpy(&s.play_buf[s.play_n * PLAY_FRAME_BYTES], ambe72, PLAY_FRAME_BYTES);
		if (++s.play_n == PLAY_FRAMES)
			play_block(false);
		return;
	}
	if (s.play_closing)
		return;
	if (s.play_n == PLAY_Q) {	// the oldest goes
		memmove(s.play_buf, &s.play_buf[PLAY_FRAME_BYTES], (PLAY_Q - 1) * PLAY_FRAME_BYTES);
		s.play_n--;
		s.st.play_lost++;
	}
	memcpy(&s.play_buf[s.play_n++ * PLAY_FRAME_BYTES], ambe72, PLAY_FRAME_BYTES);
	play_step();
}

// The play's closing packets. Not inlined: its packet and play_block's are never on the stack at once
static __attribute__((noinline)) void play_end_send(void)
{
	static const uint8_t idle[3] = { 0, 0, 0 };
	sct_pkt_t p;

	sct_pkt_begin(&p, SCT_TYPE_CONTROL);
	sct_pkt_add1(&p, SCT_F_VOCODER_IO_SET, 0);
	if (s.play_ring)
		add_mem_write(&p, W_DEC_RUN, 0u);
	send(&p);
	bool ring = s.play_ring;

	s.play_ring = false;
	if (ring && s.raw_rx)
		return;
	if (s.raw_rx) {
		raw_rx_send(&p);	// a ring session still on: back to its receive (the ring re-arms the words it finds cleared)
		return;
	}
	sct_pkt_begin(&p, SCT_TYPE_DMR);
	sct_pkt_add(&p, SCT_F_WORK_MODE, idle, 3);
	send(&p);
	if (!s.play)
		chip_leave();
}

// Silence fills a short block: play_block takes PLAY_FRAMES
static void play_pad(void)
{
	while (s.play_n < PLAY_FRAMES)
		memcpy(&s.play_buf[s.play_n++ * PLAY_FRAME_BYTES], play_silence, PLAY_FRAME_BYTES);
}

static void play_pad_block(void)
{
	play_pad();
	play_block(false);
}

// A ring play reads its blocks from two buffers in turn, and a block written over the one playing garbles both.
// Frames are held and go one block per VF_BLOCK_MS, timed by the chip's report of each block it starts (play_sync).
// The end drains what is held, padded with silence, then one silent block while the last one plays
static void play_step(void)
{
	if (!s.play || !s.play_ring)
		return;
	if (!s.play_paced) {
		if (s.play_n < PLAY_START && !(s.play_closing && s.play_n != 0)) {
			if (s.play_closing) {
				s.play = false;
				play_end_send();
			}
			return;
		}
		// Both buffers filled at once from a known start
		s.play_paced = true;
		play_pad();	// a play that closed with fewer than a block's frames
		play_block(true);
		if (s.play_n >= PLAY_FRAMES)
			play_block(false);
		else
			play_pad_block();
		s.play_ms = s.now + VF_BLOCK_MS + VF_BLOCK_MS / 2;
		s.play_lead = true;
		return;
	}
	if ((int32_t)(s.now - s.play_ms) < 0)
		return;
	if (s.play_closing && s.play_n == 0) {
		if (s.play_tail) {
			s.play = false;
			play_end_send();
			return;
		}
		s.play_tail = true;
	}
	// A block every turn keeps the buffers in step: short of frames, silence fills it
	if (s.play_n < PLAY_FRAMES && !s.play_closing)
		s.st.play_late++;
	play_pad_block();
	s.play_ms += VF_BLOCK_MS;
	if ((int32_t)(s.now - s.play_ms) >= 0)
		s.play_ms = s.now + VF_BLOCK_MS / 2;	// the poll stalled a block or more
}

// The chip's report as it starts a block of a ring play: the next block goes into the other buffer. The first report
// after the opening blocks is for the first of them
static void play_sync(void)
{
	if (!s.play_paced || s.play_closing)
		return;
	if (s.play_lead) {
		s.play_lead = false;
		s.play_ms = s.now + VF_BLOCK_MS + PLAY_SYNC_MS;
		return;
	}
	s.play_ms = s.now + PLAY_SYNC_MS;
}

static void play_abort(void)
{
	s.play = false;
	s.play_n = 0;
	play_end_send();
}

static void x_play_end(void)
{
	if (!s.play || s.play_closing)
		return;
	if (!s.play_ring) {
		s.play = false;
		if (s.play_n != 0)
			play_pad_block();
		play_end_send();
		return;
	}
	s.play_closing = true;
	play_step();
}

// The encoder makes frames from the microphone with no call on the air (modem-sct.md 7.2): the block size first,
// then the work mode's loop-back, which runs the encoder, and its output to the MCU. The chip reports each block of
// four frames as a CHAN_D (packet()); its modulator stays idle, so nothing reaches the RF chip from here
static bool pcm_switch(uint8_t bits);
static bool rec_begin(void)
{
	static const uint8_t idle[3] = { 0, 0, 0 }, loop[3] = { 0x03, 0x03, 0x00 };
	static const uint8_t block[3] = { SCT_F_CHAN_D, CHAN_D_CTL_LEN, CHAN_D_CTL_4FRAMES };
	sct_pkt_t p;

	if (s.play && s.play_closing)
		play_abort();	// a call's tail gives way to a transmission
	if (s.port == NULL || s.running || s.play || s.pcm || (s.port->ready != NULL && !s.port->ready(s.port->ctx)) ||
	    !chip_enter())
		return false;
	s.rec_head = s.rec_n = 0;
	rec_mute(&p, true);
	sct_pkt_begin(&p, SCT_TYPE_CONTROL);
	sct_pkt_add_raw(&p, block, sizeof(block));
	add_start_fields(&p, false, true);	// the encoder runs only with a digital vocoder selected, every time: a ring
						// session's one has not always held until a key-up
	if (!send(&p))
		goto refused;
	sct_pkt_begin(&p, SCT_TYPE_DMR);
	sct_pkt_add1(&p, SCT_F_CARRIER_READY, 0);
	sct_pkt_add(&p, SCT_F_WORK_MODE, idle, 3);
	sct_pkt_add1(&p, SCT_F_PROCESS_MODE, 0x02);
	if (!send(&p))
		goto refused;
	// A ring session: its receive first, as for the PCM stream (pcm_setup)
	if (s.raw_rx && !raw_rx_send(&p))
		goto refused;
	sct_pkt_begin(&p, SCT_TYPE_DMR);
	sct_pkt_add(&p, SCT_F_WORK_MODE, loop, 3);
	if (!send(&p))
		goto refused;
	sct_pkt_begin(&p, SCT_TYPE_CONTROL);
	sct_pkt_add1(&p, SCT_F_VOCODER_IO_SET, VOCODER_IO_MCU_OUT);
	s.rec = send(&p);
	if (s.rec && s.raw_rx) {
		sct_pkt_begin(&p, SCT_TYPE_DMR);
		sct_pkt_add1(&p, SCT_F_CARRIER_READY, s.raw_ready);
		s.rec = send(&p);
	}
	if (s.rec && s.port->spk_pull != NULL && s.port->pcm_ctl != 0) {
		for (uint8_t i = 0; i < s.port->spk_codec_count; i++)
			codec_write(&s.port->spk_codec[i]);
		pcm_switch(PCM_CTL_SPK);
	}
	if (s.rec)
		return true;
refused:
	rec_mute(&p, false);
	return false;
}

static bool x_rec_begin(void)
{
	bool ok = rec_begin();

	if (!ok && s.port != NULL)
		chip_leave();
	return ok;
}

static bool x_rec_frame(uint8_t ambe72[PLAY_FRAME_BYTES])
{
	if ((!s.rec && !(s.vf == HAL_VF_CODEC && s.running && s.tx != TX_IDLE)) || s.rec_n == 0)
		return false;
	memcpy(ambe72, &s.rec_buf[s.rec_head * PLAY_FRAME_BYTES], PLAY_FRAME_BYTES);
	s.rec_head = (uint8_t)((s.rec_head + 1u) % REC_FRAMES);
	s.rec_n--;
	return true;
}

static void x_rec_end(void)
{
	static const uint8_t idle[3] = { 0, 0, 0 };
	sct_pkt_t p;

	if (!s.rec)
		return;
	s.rec = false;
	s.rec_n = 0;
	if (s.port->spk_pull != NULL && s.port->pcm_ctl != 0) {
		pcm_switch(0);
		for (uint8_t i = 0; i < s.port->spk_codec_count; i++)
			codec_write(&s.port->spk_codec_end[i]);
	}
	sct_pkt_begin(&p, SCT_TYPE_CONTROL);
	sct_pkt_add1(&p, SCT_F_VOCODER_IO_SET, 0);
	send(&p);
	if (s.raw_rx) {
		raw_rx_send(&p);	// a ring session still on: back to its receive
	} else {
		sct_pkt_begin(&p, SCT_TYPE_DMR);
		sct_pkt_add(&p, SCT_F_WORK_MODE, idle, 3);
		send(&p);
	}
	rec_mute(&p, false);
	chip_leave();
}

// The switch's word in the chip's data memory: MEMORY_RW (0x3F), TYPE 0, the address and the word MSB first. An ID
// the length table doesn't know: raw bytes
static bool pcm_switch(uint8_t bits)
{
	s.spk_sent = s.spk_owed = false;
	if (bits & PCM_CTL_SPK) {
		if (++s.spk_session == 0)
			s.spk_session = 1;
		s.spk_half = -1;
		s.spk_stale = 0;
		s.spk_ms = s.now;
	}
	const uint8_t w[5] = { 0x3F, (uint8_t)(s.port->pcm_ctl >> 8), (uint8_t)s.port->pcm_ctl,
			       (bits & PCM_CTL_SPK) ? s.spk_session : 0, bits };
	sct_pkt_t p;

	sct_pkt_begin(&p, SCT_TYPE_CONTROL);
	sct_pkt_add_raw(&p, w, sizeof(w));
	return send(&p);
}

// The record path's codec writes (codec_rec, codec_rec_end) for a transmission on the stream's microphone. In the
// stream's work mode the codec's outputs carry more than the MCU's speaker blocks (the room's sound went out at about
// three times the deviation with silence written), and they reach the RF chip's modulation, so they are muted from
// before key-up to after release, as the record path does
static void spk_codec(bool on)
{
	if (s.port->spk_pull == NULL)
		return;
	for (uint8_t i = 0; i < s.port->spk_codec_count; i++)
		codec_write(on ? &s.port->spk_codec[i] : &s.port->spk_codec_end[i]);
}

static void pcm_mute(sct_pkt_t *p, bool on)
{
	if (on == s.pcm_muted)
		return;
	s.pcm_muted = on;
	if (on) {
		rec_mute(p, true);
		spk_codec(true);
	} else {
		spk_codec(false);
		rec_mute(p, false);
	}
}

// Full duplex with no call on the air (modem-sct.md 7.3): the work mode that runs both the microphone's and the
// speaker's task with the modulator idle and no loop-back, the vocoder's frames off the PCM path (VOCODER_IO_SET 0:
// the speaker block shares its index with the encoder's PCM input), then the switch. The chip asks for the first
// speaker block on its own. Without the switch, the looped-back work mode and the recorder's VOCODER_IO_SET
// receiving: a ring session receives, perhaps a call (YSF VW starts the stream at its header), and the stream only
// plays: the work mode stays the receive's, since a change loses part of the call. The ring's stop at a key-up sets the
// stream's
static bool pcm_setup(bool receiving)
{
	static const uint8_t idle[3] = { 0, 0, 0 }, duplex[3] = { 0x03, 0x00, 0x00 }, looped[3] = { 0x03, 0x03, 0x00 };
	sct_pkt_t p;

	s.pcm_ready = s.pcm_want = false;
	s.pcm_muted = false;	// after a chip reset the codec's state is unknown: written again
	pcm_mute(&p, s.pcm_tx);
	if (!receiving) {
		sct_pkt_begin(&p, SCT_TYPE_DMR);
		sct_pkt_add1(&p, SCT_F_CARRIER_READY, 0);
		sct_pkt_add(&p, SCT_F_WORK_MODE, idle, 3);
		sct_pkt_add1(&p, SCT_F_PROCESS_MODE, 0x02);
		if (!send(&p))
			return false;
		// A ring session: the chip's receive first, so the demodulator stays on the air under the stream's work mode
		if (s.raw_rx && !raw_rx_send(&p))
			return false;
		sct_pkt_begin(&p, SCT_TYPE_DMR);
		sct_pkt_add(&p, SCT_F_WORK_MODE, s.port->pcm_ctl != 0 ? duplex : looped, 3);
		if (!send(&p))
			return false;
	}
	sct_pkt_begin(&p, SCT_TYPE_CONTROL);
	sct_pkt_add1(&p, SCT_F_VOCODER_IO_SET, s.port->pcm_ctl != 0 ? 0 : pcm_io());
	if (!send(&p))
		return false;
	if (s.raw_rx && !receiving) {
		// The carrier lost above stops the demodulator: ready again
		sct_pkt_begin(&p, SCT_TYPE_DMR);
		sct_pkt_add1(&p, SCT_F_CARRIER_READY, s.raw_ready);
		if (!send(&p))
			return false;
	}
	if (pcm_playing())
		pcm_prime();
	return s.port->pcm_ctl == 0 || pcm_switch(PCM_CTL_MIC | PCM_CTL_SPK);
}

// The callback runs with the lock held (sct_dmr_packet), so once the entry has it (m_pcm_stop) none runs
static void x_pcm_stop(void)
{
	static const uint8_t idle[3] = { 0, 0, 0 };
	sct_pkt_t p;

	s.pcm = s.pcm_ready = s.pcm_want = false;
	if (!s.pcm_busy)
		s.pcm_mic = false;	// else the run that has it clears it
	if (s.port->pcm_ctl != 0) {
		pcm_switch(0);
	} else {
		sct_pkt_begin(&p, SCT_TYPE_CONTROL);
		sct_pkt_add1(&p, SCT_F_VOCODER_IO_SET, 0);
		send(&p);
	}
	if (s.raw_rx) {
		raw_rx_send(&p);	// a ring session still on: back to its receive
	} else {
		sct_pkt_begin(&p, SCT_TYPE_DMR);
		sct_pkt_add(&p, SCT_F_WORK_MODE, idle, 3);
		send(&p);
	}
	s.pcm_tx = false;
	pcm_mute(&p, false);
	sct_health_stream_end(&s.health, false, s.now);
	chip_leave();
}

static void x_pcm_tx(bool on)
{
	uint8_t was = pcm_io();
	sct_pkt_t p;

	s.pcm_tx = on;
	if (!s.pcm)
		return;
	s.pcm_heard_ms = s.spk_ms = s.now;	// the direction that starts here has the whole stall time
	s.spk_run = 0;
	if (s.port->spk_pull != NULL) {
		// Switching between callback playback and spk_pull abandons any pending RX speaker block or request;
		// reset spk_half when an unanswered request is dropped so TX does not reject the next half as stale,
		// while keeping spk_sent intact so a write already in the chip's buffer is not overwritten
		if (s.pcm_want || s.spk_owed)
			s.spk_half = -1;
		s.pcm_ready = s.pcm_want = s.spk_owed = false;
	}
	pcm_mute(&p, on);
	if (pcm_io() != was) {	// playback and the recorder share the chip's buffer: one at a time
		s.pcm_ready = s.pcm_want = false;
		sct_pkt_begin(&p, SCT_TYPE_CONTROL);
		sct_pkt_add1(&p, SCT_F_VOCODER_IO_SET, pcm_io());
		if (send(&p) && pcm_playing() && !s.pcm_mic)
			pcm_prime();
	}
}

// The stream's direction without the switch, set again: playback that stopped asking, also primed, or a recorder that
// gives no blocks. A whole setup would drop the carrier
static void pcm_replay(void)
{
	sct_pkt_t p;

	s.pcm_ready = s.pcm_want = false;
	sct_pkt_begin(&p, SCT_TYPE_CONTROL);
	sct_pkt_add1(&p, SCT_F_VOCODER_IO_SET, pcm_io());
	if (send(&p) && pcm_playing())
		pcm_prime();
}

// The ring's receive has run for RAW_STEADY_MS. A chip given the stream's short set-up straight after the receive's
// start stopped answering about one time in ten
#define RAW_STEADY_MS	500
static bool raw_rx_steady(void)
{
	return s.raw_rx && s.raw_timed && (int32_t)(s.now - s.raw_ms) >= RAW_STEADY_MS;
}

static bool x_pcm_start(int16_t *buf, audio_block_cb_t cb, void *ctx)
{
	if (s.play && s.play_closing)
		play_abort();
	if (s.port == NULL || (s.port->pcm_ctl == 0 && s.port->pcm_rec_io == 0) || s.port->pcm_wake == NULL ||
	    s.port->pcm_wait == NULL || buf == NULL || cb == NULL || s.running || s.play || s.rec ||
	    s.pcm || s.pcm_busy || (s.port->ready != NULL && !s.port->ready(s.port->ctx)) || !chip_enter())
		return false;
	s.pcm_mic = false;
	s.pcm_buf = buf;
	s.pcm_cb = cb;
	s.pcm_ctx = ctx;
	s.pcm_timed = false;	// s.now can be old here: the poll times it
	s.pcm_stall_run = 0;
	s.pcm = pcm_setup(raw_rx_steady() && s.port->pcm_ctl == 0 && pcm_playing());
	if (!s.pcm)
		x_pcm_stop();	// whatever went is undone
	return s.pcm;
}

// The board's start fields of one packet: the DMR ones (TYPE 5) or the control ones (TYPE 0), VOCODER_SEL alone or
// all but it
static bool board_vocoder(void)
{
	for (uint8_t i = 0; i < s.port->start_count; i++) {
		if (s.port->start_fields[i].id == SCT_F_VOCODER_SEL)
			return true;
	}
	return false;
}

static void add_start_fields(sct_pkt_t *p, bool dmr, bool vocoder)
{
	for (uint8_t i = 0; i < s.port->start_count; i++) {
		const sct_field_t *f = &s.port->start_fields[i];

		if (sct_field_is_dmr(f->id) == dmr && (f->id == SCT_F_VOCODER_SEL) == vocoder)
			sct_pkt_add(p, f->id, f->data, f->len);
	}
}

// The bus refused the start's packets: a fault, and the chip is restarted (sct_dmr_restart_due), which starts the
// engine again. The start stands meanwhile: the core counts DMR as started and refuses PTT for the fault
// (dmr_modem_health_t), where a refused start would leave DMR off until the next channel change. A packet that
// couldn't be built (a board's start field of the wrong length) is no fault of the chip: the start fails
static bool start_failed(const sct_pkt_t *p)
{
	s.start_wait = false;
	s.running = false;
	if (p != NULL && p->bad) {
		s.started = false;
		chip_leave();
		return false;
	}
	sct_health_fail(&s.health, SCT_FAULT_MODE, s.now);
	return true;
}

// The board's codec writes for full duplex, or their undo (sct_dmr_port_t.codec_repeat)
static void repeat_codec(bool on)
{
	const sct_codec_write_t *w = on ? s.port->codec_repeat : s.port->codec_repeat_end;

	for (uint8_t i = 0; w != NULL && i < s.port->codec_repeat_count; i++)
		codec_write(&w[i]);
}

// Starts DMR on the chip. standing is true when the engine itself repeats a start the core already made (after a
// chip boot, sct_dmr_restarted, or a resync, sct_dmr_poll): the core counts DMR as on, so a failure here must stay a
// fault that the next chip restart retries, as start_failed does. With standing false (the core's own start) a
// failure is reported to the core, which then counts DMR as off.
static bool start_engine(const dmr_config_t *cfg, dmr_event_cb_t cb, void *ctx, bool standing)
{
	if (s.port == NULL)
		return false;
	// The chip is still booting: nothing is sent. The start stands, and sct_dmr_restarted starts the engine after the boot
	bool up = s.port->ready == NULL || s.port->ready(s.port->ctx);
	sct_pkt_t p;

	if (s.play)
		play_abort();	// the DMR side takes the chip back
	if (s.rec)
		x_rec_end();
	if (s.pcm)
		x_pcm_stop();
	s.pcm_tx = false;
	s.cfg = *cfg;
	s.rv[0].lost = s.rv[1].lost = false;
	s.resync = false;
	s.cb = cb;
	s.cb_ctx = ctx;
	s.tx = TX_IDLE;
	s.q_count = 0;
	s.waiting = false;
	s.mode_wait = false;
	s.voice_start = false;
	s.restart = false;
	s.restart_ms = s.now;
	s.start_wait = true;
	s.vf_io = 0;	// a start resets the chip's route
	vf_clear();
	s.start_retried = false;
	s.start_timed = false;	// s.now can be old here (the first start waits out the boot): time_start sets the times
	s.started = true;
	s.sync = DMR_SYNC_NONE;
	lock_reset();
	cc_reads_clear();
	s.ts = 0;
	s.rx_slot = 0;
	s.slot_due = false;
	rx_voice_clear();
	s.cr_settling = false;
	s.cr_late = false;
	if (!up) {
		s.start_wait = false;
		s.running = false;
		return true;
	}
	if (!chip_enter()) {
		// The port refused enter, so nothing can be sent. A standing start becomes a fault, and the next chip
		// restart tries again. Without this, started would clear and DMR would stay off with no fault shown
		if (standing)
			return start_failed(NULL);
		s.start_wait = false;
		s.running = false;
		s.started = false;
		return false;
	}
	sct_pkt_begin(&p, SCT_TYPE_CONTROL);
	// A vocoder change puts the chip back in its default processing mode: the layer 2 frames of a transmission are
	// then refused (status 6). So a board's VOCODER_SEL goes first
	add_start_fields(&p, false, true);
	sct_pkt_add1(&p, SCT_F_PROCESS_MODE, 0x02);	// layer 2
	sct_pkt_add1(&p, SCT_F_REPORT_FIELD, (uint8_t)(REPORT_FIELD | s.port->report_field));
	add_start_fields(&p, false, false);
	if (!send(&p))
		return start_failed(&p);
	sct_pkt_begin(&p, SCT_TYPE_DMR);
	send_config(&p, cfg);
	add_start_fields(&p, true, false);
	if (!send(&p))
		return start_failed(&p);
	s.running = send_rx_mode();
	if (s.running && s.port->chip_squelch) {
		s.cr_settling = true;	// the chip's own squelch: rx_ready after each start too
		s.cr_due = s.now;
	}
	audio_rx();	// a start in the middle of a transmission
	if (!s.running)
		return start_failed(NULL);
	for (uint8_t i = 0; s.running && i < s.port->codec_start_count; i++)
		codec_write(&s.port->codec_start[i]);
	if (s.running && REPEAT)
		repeat_codec(true);
	if (s.running && s.route != NULL)
		route_send(s.route, s.route_n);	// the chip may come from a reset, which took it off
	// The tx_fields once now as well: the first transmission after the chip's boot whose own came first went out
	// 0.65 ms late on the repeater's slot grid, every later one on time (modem-sct.md 5)
	if (s.running)
		send_tx_fields();
	return s.running;
}

static bool x_start(const dmr_config_t *cfg, dmr_event_cb_t cb, void *ctx)
{
	return start_engine(cfg, cb, ctx, false);
}

static void x_stop(void)
{
	sct_pkt_t p;

	if (s.vf_io != 0) {
		sct_pkt_begin(&p, SCT_TYPE_CONTROL);
		sct_pkt_add1(&p, SCT_F_VOCODER_IO_SET, 0);
		send(&p);
		s.vf_io = 0;
	}
	vf_clear();
	s.running = false;
	s.started = false;
	rx_voice_clear();
	s.tx = TX_IDLE;
	s.q_count = 0;
	s.waiting = false;
	sct_pkt_begin(&p, SCT_TYPE_DMR);
	add_work_mode(&p, 0);
	send(&p);
	audio_rx();
	if (REPEAT)
		repeat_codec(false);
	chip_leave();
}

static void x_configure(const dmr_config_t *cfg)
{
	sct_pkt_t p;

	s.cfg = *cfg;
	cc_reads_clear();	// another channel's, maybe
	s.restart_ms = s.now;	// the chip answers these with ACK 0x01 too: not a restart
	s.rv[0].lost = s.rv[1].lost = false;	// another channel or slot: what was lost there means nothing here
						// (a slot's loss outlives anything else on the same channel)
	sct_pkt_begin(&p, SCT_TYPE_DMR);
	send_config(&p, cfg);
	send(&p);
}

static void x_rx_restart(void)
{
	lock_reset();
	s.cc_own_reads = 0;	// the same channel: another repeater heard on it still is
	s.sync = DMR_SYNC_NONE;
	s.fec_err = false;
	s.rv[0].lost = s.rv[1].lost = false;	// as x_configure
	if (s.tx == TX_IDLE)
		send_rx_mode();
}

// The receiver is on another frequency: another repeater heard on the last one says nothing of this one
static void x_rx_moved(void)
{
	cc_reads_clear();
}

// The stack ended its call (a slot or channel change, digital monitor off, a fade) while the engine plays one, or cut
// one within SCT_DMR_REJOIN_MS (the chip can answer the new slot lock first). The chip reports a call's LC once, and
// after a slot change perhaps nothing more of a call (modem-sct.md 6), so the calls played end and the receiver starts
// over: a call still on the air comes again with its LC, which the stack takes as a late entry. Otherwise the receiver
// and its verified slot stay as they are
static void x_rx_call_ended(void)
{
	if (!s.running || s.start_wait || s.tx != TX_IDLE)
		return;
	if (!s.rv[0].on && !s.rv[1].on && (uint32_t)(s.now - s.rv_cut_ms) >= SCT_DMR_REJOIN_MS)
		return;
	// The same channel: a slot's loss stays known, as its call's terminators may still come under the other's label
	bool lost0 = s.rv[0].lost, lost1 = s.rv[1].lost;
	rx_voice_clear();
	x_rx_restart();
	s.rv[0].lost = lost0;
	s.rv[1].lost = lost1;
}

static bool x_slot_verified(void)
{
	return s.slot_verified;
}

static void x_rx_lock_slot(int8_t ts)
{
	s.rx_slot = ts;
	// A second DMR_CALL_SLOT before the chip answered the start's is refused, and that refusal fails the start
	s.slot_due = s.start_wait;
	if (s.tx == TX_IDLE && s.running && !s.start_wait) {
		sct_pkt_t p;

		sct_pkt_begin(&p, SCT_TYPE_DMR);
		sct_pkt_add1(&p, SCT_F_DMR_CALL_SLOT, rx_slot_byte());
		send(&p);
	}
}

static bool x_tx_begin(dmr_timing_t timing, int8_t ts, dmr_access_t access)
{
	(void)access;	// the chip has no polite access of its own; the stack's channel check stands
	if (!s.running || s.tx != TX_IDLE)
		return false;
	sct_pkt_t p;
	// TX on the slot asked; with aligned timing, take the TX timing from what is received. A repeater's bursts go between
	// the talker's, which are the chip's first slot in direct mode
	uint8_t slot = (uint8_t)(0x80 | (timing == DMR_TIMING_ALIGNED ? 0x40 : 0) |
				 (REPEAT ? 2 : !s.cfg.repeater ? 0 : ts == 2 ? 2 : 1));

	if (!send_tx_fields())
		return false;
	if (s.aux_set)
		s.aux_zero = !aux_clear();	// an earlier over's, whatever this transmission is
	audio_tx();
	// In full duplex since the start (HAL_VF_REPEAT), the chip has the slot to answer, not a work mode
	s.mode_slot = REPEAT;
	s.mode_wait = true;	// before the send: its answer can be the next thing in
	s.mode_ms = s.now;
	// The slot first: the Packet Interface's transmit sequence, and WORK_MODE is what starts it
	sct_pkt_begin(&p, SCT_TYPE_DMR);
	sct_pkt_add1(&p, SCT_F_DMR_CALL_SLOT, slot);
	bool sent = send(&p);

	if (sent && !REPEAT) {
		sct_pkt_begin(&p, SCT_TYPE_CONTROL);
		add_work_mode(&p, WORK_MODE_TX);
		sent = send(&p);
	}
	if (!sent) {
		s.mode_wait = false;
		audio_rx();
		return false;
	}
	s.tx = TX_ON;
	s.tx_voice = false;
	s.voice_start = false;
	s.tx_off = REPEAT;	// calls and gaps follow each other in one transmission: no count of bursts tells its end
	s.tx_heard = s.tx_free = false;
	s.tx_owed = 0;
	s.tx_hold = 0;
	s.voice_ms = s.now - SCT_DMR_VOICE_DONE_MS - 1u;	// none yet
	s.tx_sent = 0;
	s.tx_last = 0;
	s.tx_edges = s.port->burst_edges != NULL ? s.port->burst_edges() : 0;
	if (!REPEAT) {
		rx_voice_clear();
		s.cr_want = 0;	// the board's next reading after the transmission says what is there
		// What comes back after it is what was there before, unless that had already gone: a wake-up brings ours up
		if (s.cc_gap && (int32_t)(s.now - s.cc_gone) >= SCT_DMR_CR_LATE_MS)
			cc_reads_clear();
		s.cc_gap = false;
		s.cc_cr = 2;
	}
	s.tx_ts = (int8_t)(ts == 2 ? 2 : 1);
	s.q_count = 0;
	s.waiting = false;
	s.paced = false;
	s.voice_on = false;
	s.lc_new = false;
	s.lc_hdr = s.lc_own = false;
	s.ends = 0;
	s.chip_full = false;
	s.f_info = 0;
	s.f_due = s.f_held;
	s.f_wait = false;
	s.f_owed = false;
	vf_clear_dir(VF_TX);
	vf_route();
	return true;
}

static bool x_tx_queue(const dmr_tx_burst_t *b)
{
	if (s.tx == TX_IDLE || s.tx == TX_DRAIN || s.q_count >= TXQ_DEPTH)
		return false;
	s.q[(s.q_head + s.q_count) % TXQ_DEPTH] = *b;
	s.q_count++;
	// The voice goes to the modulator ahead of the bursts: their frames, as queued
	if (s.vf && b->kind == DMR_BURST_VOICE && b->len >= DMR_VOICE_BYTES) {
		s.vf_put_voice = true;
		for (uint8_t i = 0; i < VF_BURST; i++)
			vf_put(VF_TX, &b->payload[i * PLAY_FRAME_BYTES]);
	} else if (REPEAT && b->kind == DMR_BURST_TERMINATOR_LC && s.vf_put_voice) {
		s.vf_put_voice = false;		// the first of a call: the next voice queued is another call's
		s.vf_run_put = !s.vf_run_put;
	}
	tx_pump();
	return true;
}

static uint8_t x_tx_queue_space(void)
{
	return (uint8_t)(TXQ_DEPTH - s.q_count);
}

static void x_tx_end(void)
{
	if (s.tx == TX_ON)
		s.tx = TX_ENDING;
	tx_step();
}

static void x_tx_release(void)
{
	if (s.tx == TX_IDLE || s.mic_off || s.port->codec_mic_off == NULL)
		return;
	s.mic_off = true;
	codec_write(s.port->codec_mic_off);
}

static void x_tx_abort(void)
{
	if (s.tx == TX_IDLE)
		return;
	s.tx = TX_IDLE;
	s.q_count = 0;
	s.waiting = false;
	s.voice_on = false;
	s.voice_start = false;	// a refusal of its frame, still to come, is no frame of the next transmission
	vf_clear_dir(VF_TX);
	if (REPEAT)
		send_rx_mode();	// the work mode again: what the chip was sending stops
	rx_after_tx();
	audio_rx();
}

static void x_set_embedded_lc(const uint8_t lc[9])
{
	memcpy(s.emb_lc, lc, LC_BYTES);
	s.lc_new = true;
}

static void x_set_cc_filter(int8_t cc)
{
	// The chip's color code is its TX color code too, so it stays at the channel's; with -1 the stack filters
	s.cc_filter = cc;
}

static bool x_is_transmitting(void)
{
	return s.tx != TX_IDLE;
}

// --- Locked entries ---

static void lock(void)
{
	if (s.port != NULL && s.port->lock != NULL)
		s.port->lock(s.port->ctx);
}

static void unlock(void)
{
	if (s.port != NULL && s.port->unlock != NULL)
		s.port->unlock(s.port->ctx);
}

bool sct_dmr_synced(void)
{
	lock();
	bool on = s.running && s.sync != DMR_SYNC_NONE;
	unlock();
	return on;
}

void sct_dmr_packet(const uint8_t *pkt, uint16_t len, uint32_t now_ms)
{
	lock();
	if (s.tx == TX_DRAIN)
		s.drain_heard = true;
	s.in_ms = now_ms;
	packet(pkt, len, now_ms);
	unlock();
}

// After a slipped link, in receive: the start again. What went meanwhile was lost or, a byte out, taken as something
// else; the start sets the chip up whole, and one refused twice has the chip restarted (start_refused)
static void resync_step(void)
{
	if (!s.resync || !s.running || s.tx != TX_IDLE || s.start_wait || s.mode_wait ||
	    (int32_t)(s.now - s.resync_ms) < SCT_DMR_RESYNC_MS)
		return;
	s.resync = false;
	s.st.resyncs++;
	s.restart = true;
	s.restart_ms = s.now - SCT_DMR_RESTART_MS;	// at once
}

// A READ of WORK_MODE, which the chip answers with the mode: nothing to the engine, only to the link (port probe_ms).
// Only with no call: the chip quiet as well, no voice played, the board's carrier (if it reports one) gone for as
// long. One in a call heard stops the chip's reports of the call
static void probe_step(void)
{
	int32_t quiet = s.port != NULL ? (int32_t)s.port->probe_ms : 0;

	if (quiet == 0 || !s.running || s.tx != TX_IDLE || s.start_wait || s.mode_wait || s.field.state == FIELD_WAIT ||
	    (int32_t)(s.now - s.out_ms) < quiet || (int32_t)(s.now - s.in_ms) < quiet || s.rv[0].on || s.rv[1].on ||
	    (s.cr_used && (s.cr_want != 0 || (int32_t)(s.now - s.cr_seen) < quiet)))
		return;
	sct_pkt_t p;
	const uint8_t id = SCT_F_WORK_MODE;

	sct_pkt_begin(&p, SCT_TYPE_READ);
	sct_pkt_add_raw(&p, &id, 1);
	if (send(&p))
		s.st.probes++;
}

// The PCM stream stalled (PCM_STALL_MS): set up again at once, so the voice comes back within a stall's time
// when the chip still runs. Not while the chip boots: sct_dmr_restarted sets the stream up after the boot. Without
// the switch one direction runs at a time: playback, or the recorder in a transmission (else the over goes out silent)
static void pcm_watch(void)
{
	if (s.pcm && !s.pcm_timed) {
		s.pcm_timed = true;
		s.pcm_heard_ms = s.now;
	}
	if (!s.pcm || (s.port->ready != NULL && !s.port->ready(s.port->ctx)) ||
	    (s.port->pcm_ctl == 0 && (pcm_playing() ? s.pcm_mic : !s.pcm_tx)) || (int32_t)(s.now - s.pcm_heard_ms) < PCM_STALL_MS)
		return;
	s.st.pcm_stalls++;
	s.pcm_heard_ms = s.now;
	if (s.pcm_stall_run >= SCT_HEALTH_MISSES) {
		// No setup went out that the chip could have missed: no miss, but the fault again if something ended it
		sct_health_fail(&s.health, SCT_FAULT_STREAM, s.now);
		return;
	}
	sct_health_miss(&s.health, s.now);
	s.pcm_stall_run++;
	if (s.pcm_stall_run >= SCT_HEALTH_MISSES) {
		// Left to the restart: only the stream, its close or a restart ends this fault, not a setup's or a codec write's ack
		sct_health_fail(&s.health, SCT_FAULT_STREAM, s.now);
		return;
	}
	if (s.port->pcm_ctl == 0)
		pcm_replay();
	else
		pcm_setup(false);
}

// The chip stopped taking the board's speaker blocks in a transmission while the microphone's still come, so pcm_watch
// sees a live stream. The switch again first (pcm_switch); a stop that outlasts SCT_DMR_SPK_SWITCHES of
// those gets the stream's whole setup: on the radio a stop that the switch alone didn't end had ended the transmission.
// The carrier has no modulation until then
static void spk_watch(void)
{
	if (s.pcm && s.pcm_stall_run >= SCT_HEALTH_MISSES)
		return;		// left to the restart (pcm_watch)
	if (s.port->pcm_ctl == 0 || !((s.pcm && spk_feed()) || (s.rec && s.port->spk_pull != NULL)) ||
	    (s.port->ready != NULL && !s.port->ready(s.port->ctx)) || (int32_t)(s.now - s.spk_ms) < SCT_DMR_SPK_STALL_MS)
		return;
	s.st.spk_stalls++;
	if (++s.spk_run > SCT_DMR_SPK_SWITCHES && s.pcm) {
		s.st.spk_setups++;
		s.spk_run = 0;
		pcm_setup(false);
		s.spk_ms = s.now;
		return;
	}
	pcm_switch(s.pcm ? PCM_CTL_MIC | PCM_CTL_SPK : PCM_CTL_SPK);
}

void sct_dmr_poll(uint32_t now_ms)
{
	lock();
	s.now = now_ms;
	slot_clock();	// often enough that the ms clock never wraps between two counts
	resync_step();
	if (s.restart && s.running && (int32_t)(now_ms - s.restart_ms) >= SCT_DMR_RESTART_MS) {
		dmr_config_t c = s.cfg;
		bool retried = s.start_retried;
		int8_t slot = s.rx_slot;	// the start clears the lock, and the stack sets it only on its own start

		s.restart = false;
		if (s.tx != TX_IDLE)
			tx_reject();
		// Also for a start that stands as a fault, as in sct_dmr_restarted: the next restart locks the slot
		if (start_engine(&c, s.cb, s.cb_ctx, true) && slot != 0)
			x_rx_lock_slot(slot);
		s.start_retried = retried;
	}
	// The start never answered: the chip doesn't take the mode. The engine stays started; a restart of the chip
	// (sct_dmr_restarted) runs the start again
	time_start();
	if (s.start_wait && (int32_t)(now_ms - s.start_ms) >= SCT_DMR_START_WAIT_MS) {
		s.start_wait = false;
		sct_health_fail(&s.health, SCT_FAULT_MODE, now_ms);
	}
	if (s.raw_rx && !s.raw_timed) {
		s.raw_timed = true;
		s.raw_ms = now_ms;
	}
	pcm_watch();
	spk_watch();
	spk_owed_step();
	play_step();
	tx_step();
	rx_voice_step();
	vf_route();
	carrier_step();
	probe_step();
	unlock();
}

void sct_dmr_carrier(uint8_t ready)
{
	lock();
	s.cr_used = true;
	if (rx_on()) {		// while transmitting the receiver hears this radio: kept at "lost"
		bool was = s.cr_want != 0;

		s.cr_want = ready <= 2 ? ready : 1;
		if (ready == 0 && was)
			s.cr_gone = s.now;
		if (ready != 0 && !was) {
			s.cr_back = s.now;
			s.cr_back_kicked = false;
		}
		// The first reading after our transmission counts too: the outbound heard before it may have gone meanwhile
		if (ready == 0 && s.cc_cr != 0) {
			s.cc_own_reads = 0;
			s.cc_gap = true;
			s.cc_gone = s.now;
		} else if (ready != 0 && s.cc_cr == 0) {
			// A new outbound, maybe our repeater's: its ticks count until another color code is read in it, so a
			// late or missing read doesn't hold our repeater back
			if (s.cc_gap && (int32_t)(s.now - s.cc_gone) >= SCT_DMR_CR_LATE_MS)
				cc_reads_clear();
			s.cc_gap = false;
		}
		s.cc_cr = ready != 0 ? 1u : 0u;
		if (ready != 0) {
			// A repeater's outbound back after a gap the hold kept from the chip (it dropped and keyed again): the
			// chip stays deaf to it until a ready, so lost, then ready. Direct mode: gaps inside one station's call;
			// a repeater role (HAL_VF_REPEAT) hears one after the other, and only a gap between two is this long.
			// The readings can have one inside a data call, but its bursts go on (the chip may miss one of them)
			if ((s.cfg.repeater || REPEAT) && !was && s.cr_sent != 0 && s.cr_sent != CR_UNSENT && !s.rv[0].on && !s.rv[1].on &&
			    (int32_t)(s.now - s.cr_gone) >= SCT_DMR_CR_LATE_MS && !talker_there(SCT_DMR_CR_LATE_MS + SCT_DMR_SLOT_MS))
				s.cr_late = true;
			s.cr_seen = s.now;
		}
	}
	carrier_step();
	unlock();
}

// No position in our overs on a chip built without it, or one whose software version isn't known (yet) to take it
static bool x_tx_no_gps_lc(void)
{
	return SCT_NO_GPS_LC || (s.port != NULL && s.port->tx_aux != NULL && !aux_ok());
}

static bool x_rx_acquiring(void)
{
	return s.running && s.cr_used && s.tx == TX_IDLE && s.cr_want != 0 && !s.slot_verified &&
	       (int32_t)(s.now - s.cr_back) < SCT_DMR_CR_ACQUIRE_MS;
}

#define LOCKED_VOID(name, params, args) \
	static void m_##name params { lock(); x_##name args; unlock(); }
#define LOCKED(type, name, params, args) \
	static type m_##name params { lock(); type r = x_##name args; unlock(); return r; }

LOCKED(bool, start, (const dmr_config_t *cfg, dmr_event_cb_t cb, void *ctx), (cfg, cb, ctx))
LOCKED_VOID(stop, (void), ())
LOCKED_VOID(configure, (const dmr_config_t *cfg), (cfg))
LOCKED_VOID(rx_restart, (void), ())
LOCKED_VOID(rx_moved, (void), ())
LOCKED_VOID(rx_lock_slot, (int8_t ts), (ts))
LOCKED_VOID(rx_call_ended, (void), ())
LOCKED(bool, slot_verified, (void), ())
LOCKED(bool, rx_acquiring, (void), ())
LOCKED(bool, tx_begin, (dmr_timing_t timing, int8_t ts, dmr_access_t access), (timing, ts, access))
LOCKED(bool, tx_queue, (const dmr_tx_burst_t *b), (b))
LOCKED(uint8_t, tx_queue_space, (void), ())
LOCKED_VOID(tx_end, (void), ())
LOCKED_VOID(tx_abort, (void), ())
LOCKED_VOID(tx_release, (void), ())
LOCKED_VOID(set_embedded_lc, (const uint8_t lc[9]), (lc))
LOCKED_VOID(set_cc_filter, (int8_t cc), (cc))
LOCKED(bool, is_transmitting, (void), ())
LOCKED(bool, play_begin, (void), ())
LOCKED_VOID(play_frame, (const uint8_t ambe72[PLAY_FRAME_BYTES]), (ambe72))
LOCKED_VOID(play_end, (void), ())
LOCKED(bool, rec_begin, (void), ())
LOCKED(bool, rec_frame, (uint8_t ambe72[PLAY_FRAME_BYTES]), (ambe72))
LOCKED_VOID(rec_end, (void), ())
LOCKED(bool, pcm_start, (int16_t *buf, audio_block_cb_t cb, void *ctx), (buf, cb, ctx))
LOCKED_VOID(pcm_tx, (bool on), (on))
// The voice frames through the MCU or the chip's own vocoder alone; the route follows at the next poll
static void x_voice_frames(uint8_t mode)
{
	if (s.vf == mode)
		return;
	s.vf = mode;
	vf_clear();
	vf_route();
}

LOCKED_VOID(voice_frames, (uint8_t mode), (mode))

static void m_pcm_stop(void)
{
	lock();
	if (s.pcm)
		x_pcm_stop();
	unlock();
	if (s.pcm_busy)
		s.port->pcm_wait(s.port->ctx);
}

static void m_health(dmr_modem_health_t *h)
{
	lock();
	memset(h, 0, sizeof(*h));
	h->stalls = s.st.drain_silent;
	h->stuck = s.st.rx_late;
	h->fault = s.health.fault != SCT_FAULT_NONE;
	h->recovers = s.health.recovers;
	h->first_ms = s.st.first_ms;
	for (unsigned i = 0; i < 4u; i++)
		h->first_regs[i] = s.st.first[i];
	unlock();
}

// The chip's receiver for a reader of its symbol ring (sct_ring.h) while the engine is stopped: layer 2 with no
// reports, the chip's squelch off and CARRIER_READY held at ready (a loss would stop the demodulator), receive. Off:
// WORK_MODE 0, as the engine's stop leaves it
#define CALL_OPT_CHIP_SQUELCH	0x40u
// The chip in DMR receive for the symbol ring (sct_dmr_raw_rx), under the lock; p the caller's packet buffer
static bool raw_rx_send(sct_pkt_t *p)
{
	uint8_t opt[5];
	bool ok;

	s.raw_timed = false;
	memcpy(opt, s.option, sizeof(opt));
	opt[0] = (uint8_t)((opt[0] & ~(CALL_OPT_CHIP_SQUELCH | TRAFFIC_MASK)) | TRAFFIC_DIRECT);
	sct_pkt_begin(p, SCT_TYPE_CONTROL);
	sct_pkt_add1(p, SCT_F_PROCESS_MODE, 0x02);
	sct_pkt_add1(p, SCT_F_REPORT_FIELD, 0);
	ok = send(p);
	if (!s.port->call_option_at_boot) {
		sct_pkt_begin(p, SCT_TYPE_DMR);
		sct_pkt_add(p, SCT_F_DMR_CALL_OPTION, opt, sizeof(opt));
		ok = ok && send(p);
	}
	sct_pkt_begin(p, SCT_TYPE_CONTROL);
	add_work_mode(p, 1);
	ok = ok && send(p);
	sct_pkt_begin(p, SCT_TYPE_DMR);
	sct_pkt_add1(p, SCT_F_DMR_CALL_SLOT, 0);
	ok = ok && send(p);
	sct_pkt_begin(p, SCT_TYPE_CONTROL);
	sct_pkt_add1(p, SCT_F_CARRIER_READY, s.raw_ready);
	ok = ok && send(p);
	return ok;
}

// The ring's receive from any state of the chip, with what the vocoder was doing over it. Under the lock
static bool raw_rx_begin(void)
{
	sct_pkt_t p;
	bool ok;

	// The board's vocoder now, not at a key-up: an FM channel left the analog one (encoder, section 7.2). A
	// vocoder change resets the processing mode, which the ring's receive sets next
	if (!s.play && !s.rec && board_vocoder()) {
		sct_pkt_begin(&p, SCT_TYPE_CONTROL);
		add_start_fields(&p, false, true);
		(void)send(&p);
	}
	ok = raw_rx_send(&p);
	if (ok && s.rec) {
		// The encoder's loop-back again over the ring's receive, as its start does
		static const uint8_t loop[3] = { 0x03, 0x03, 0x00 };

		sct_pkt_begin(&p, SCT_TYPE_DMR);
		sct_pkt_add(&p, SCT_F_WORK_MODE, loop, 3);
		ok = send(&p);
		sct_pkt_begin(&p, SCT_TYPE_CONTROL);
		sct_pkt_add1(&p, SCT_F_VOCODER_IO_SET, VOCODER_IO_MCU_OUT);
		ok = ok && send(&p);
		sct_pkt_begin(&p, SCT_TYPE_DMR);
		sct_pkt_add1(&p, SCT_F_CARRIER_READY, s.raw_ready);
		ok = ok && send(&p);
	} else if (ok && s.play && !s.play_ring) {
		// The ring's work mode ended the loop-back: the play goes on beside the ring
		s.play_ring = true;
		sct_pkt_begin(&p, SCT_TYPE_CONTROL);
		add_ring_play_setup(&p);
		ok = send(&p);
	}
	return ok;
}

void sct_dmr_codec_route(const sct_codec_write_t *w, uint8_t n)
{
	lock();
	if (s.port != NULL) {
		if (w != NULL)
			route_send(w, n);
		s.route = w;
		s.route_n = n;
	}
	unlock();
}

bool sct_dmr_raw_rx(bool on, uint8_t ready)
{
	sct_pkt_t p;
	bool ok;

	lock();
	if (s.port == NULL || s.started || (on && !chip_enter())) {
		unlock();
		return false;
	}
	s.raw_rx = on;
	s.raw_ready = ready;
	if (!on) {
		// While the vocoder plays, its loop-back owns the work mode: the play's end leaves the chip idle. So does the
		// encoder's, until its stop. The PCM stream gets its own work mode back: the recorder stops in the ring's
		ok = s.play || s.rec;
		if (s.pcm) {
			static const uint8_t duplex[3] = { 0x03, 0x00, 0x00 }, looped[3] = { 0x03, 0x03, 0x00 };

			sct_pkt_begin(&p, SCT_TYPE_DMR);
			sct_pkt_add(&p, SCT_F_WORK_MODE, s.port->pcm_ctl != 0 ? duplex : looped, 3);
			ok = send(&p);
		} else if (!ok) {
			sct_pkt_begin(&p, SCT_TYPE_CONTROL);
			add_work_mode(&p, 0);
			ok = send(&p);
		}
	} else if (s.pcm) {
		ok = pcm_setup(false);	// the stream again, now over the ring's receive
	} else {
		ok = raw_rx_begin();
	}
	chip_leave();
	unlock();
	return ok;
}

bool sct_dmr_playing(void)
{
	return s.play;
}

// The core takes the hooks below only from a board with the trait (hal_traits.h): without it they do nothing
#if !RFOUNDRY_PACKET_MODEM
#error "the SCT modem is a packet modem: set BOARD_PACKET_MODEM := y in the board's board.mk"
#endif

const hal_dmr_modem_t sct_dmr_modem = {
	.start = m_start,
	.stop = m_stop,
	.configure = m_configure,
	.rx_restart = m_rx_restart,
	.rx_moved = m_rx_moved,
	.rx_lock_slot = m_rx_lock_slot,
	.rx_call_ended = m_rx_call_ended,
	.slot_verified = m_slot_verified,
	.rx_acquiring = m_rx_acquiring,
	.tx_begin = m_tx_begin,
	.tx_queue = m_tx_queue,
	.tx_queue_space = m_tx_queue_space,
	.tx_end = m_tx_end,
	.tx_abort = m_tx_abort,
	.tx_release = m_tx_release,
	.set_embedded_lc = m_set_embedded_lc,
	.tx_no_gps_lc = x_tx_no_gps_lc,
	.set_cc_filter = m_set_cc_filter,
	.is_transmitting = m_is_transmitting,
	.health = m_health,
	.play_begin = m_play_begin,
	.play_frame = m_play_frame,
	.play_end = m_play_end,
	.rec_begin = m_rec_begin,
	.rec_frame = m_rec_frame,
	.rec_end = m_rec_end,
	.pcm_start = m_pcm_start,
	.pcm_stop = m_pcm_stop,
	.pcm_tx = m_pcm_tx,
	.voice_frames = m_voice_frames,
#if CONFIG_SFR
	.voice_ahead = 3,	// two blocks of four frames at the first burst (VF_TX_PRIME): 2.7 bursts
#endif
	.ms_sync_only = true,
	.clears_crc9 = true,	// modem-sct.md 6
	.cach_ticks = true,	// DMR_SLOT_FOUND, sent for each CACH heard (rx_slot_found)
};

void sct_dmr_init(const sct_dmr_port_t *port)
{
	memset(&s, 0, sizeof(s));
	s.port = port;
	s.cc_filter = -1;
	s.cr_sent = CR_UNSENT;
	if (port != NULL)
		memcpy(s.option, port->call_option, sizeof(s.option));
}

// The chip's flash is never written from here. TYPE 0x03 is the flash erase and write class (its queries, the
// identity answers, are reads) and TYPE 0x04 the program class: writes of the one and anything of the other refused. A MEMORY_RW write (0x3F) reaches any data address, the I/O registers from 0xF000 up included (the
// flash port among them): refused there. An ID the length table doesn't know goes out with its bytes as given, and
// the chip may read a MEMORY_RW field inside them: such a write is refused when its bytes hold 0x3F
#define IO_BASE			0xF000u

static bool field_safe(uint8_t type, uint8_t id, const uint8_t *data, uint8_t n, bool read)
{
	uint8_t cls = (uint8_t)(type & 0x0Fu);

	bool query = read || (type & SCT_TYPE_READ) != 0u;

	if ((type & (SCT_TYPE_CODEC | SCT_TYPE_AMBE_BYPASS)) == 0u &&
	    ((cls == SCT_TYPE_DPMR && !query) || cls == SCT_TYPE_PROGRAM)) {
		return false;
	}
	if (query) {
		return true;	// a query (a MEMORY_RW read is TYPE 0x20 with the address)
	}
	if (id == MEMORY_RW) {
		return n >= 2u && (uint16_t)(data[0] << 8 | data[1]) < IO_BASE;
	}
	if (sct_field_len(id) == SCT_LEN_UNKNOWN) {
		for (uint8_t i = 0; i < n; i++) {
			if (data[i] == MEMORY_RW) {
				return false;
			}
		}
	}
	return true;
}

bool sct_dmr_field_begin(uint8_t type, uint8_t id, const uint8_t *data, uint8_t n, bool read)
{
	sct_pkt_t p;
	bool ok;

	if (!field_safe(type, id, data, n, read)) {
		return false;
	}
	lock();
	sct_pkt_begin(&p, read ? (uint8_t)(type | SCT_TYPE_READ) : type);
	// A codec register (TYPE SCT_TYPE_CODEC) is no field: register and value as given, whatever the field table says
	if (read || (type & SCT_TYPE_CODEC) != 0u || sct_field_len(id) == SCT_LEN_UNKNOWN) {
		sct_pkt_add_raw(&p, &id, 1);	// a query, a codec register, or an ID the length table doesn't know: the bytes as given
		if (!read)
			sct_pkt_add_raw(&p, data, n);
	} else {
		sct_pkt_add(&p, id, data, n);
	}
	s.field.state = FIELD_WAIT;
	s.field.id = id;
	s.field.read = read;
	s.field.codec = !read && (type & SCT_TYPE_CODEC) != 0u;
	s.field.n = 0;
	// Not only while the engine runs: the bench reaches the chip in any mode once the board has booted it (FM, or a
	// voice mode the chip doesn't demodulate, whose engine is stopped)
	ok = !engine_busy() && send(&p);
	if (!ok)
		s.field.state = FIELD_IDLE;
	unlock();
	return ok;
}

bool sct_dmr_report_log(uint8_t id, bool on)
{
	bool ok = false;

	if (id == 0)
		return !on;	// never listed: 0 marks a free place
	lock();
	if (!on && id == SCT_DMR_LOG_ALL) {
		memset(s.log_id, 0, sizeof(s.log_id));
		ok = true;
	}
	for (uint8_t i = 0; !ok && i < SCT_DMR_LOG_IDS; i++) {
		if (s.log_id[i] == id) {
			if (!on) {	// close the gap, so the list stays packed and log_id[0] says whether any is on
				memmove(&s.log_id[i], &s.log_id[i + 1], SCT_DMR_LOG_IDS - 1u - i);
				s.log_id[SCT_DMR_LOG_IDS - 1u] = 0;
			}
			ok = true;
		}
	}
	for (uint8_t i = 0; !ok && on && id != 0 && i < SCT_DMR_LOG_IDS; i++) {
		if (s.log_id[i] == 0) {
			s.log_id[i] = id;
			ok = true;
		}
	}
	unlock();
	return ok || !on;
}

bool sct_dmr_report_logged(uint8_t id)
{
	return id != 0 && log_wanted(id);
}

int sct_dmr_field_poll(uint8_t *out, uint8_t cap, uint8_t *n)
{
	int r = 0;

	lock();
	if (s.field.state == FIELD_DONE || s.field.state == FIELD_REFUSED) {
		r = s.field.state == FIELD_DONE ? 1 : -1;
		*n = s.field.n < cap ? s.field.n : cap;
		if (*n != 0)
			memcpy(out, s.field.data, *n);
		s.field.state = FIELD_IDLE;
	}
	unlock();
	return r;
}

void sct_dmr_board_request(bool answered, uint32_t now_ms)
{
	lock();
	if (answered)
		sct_health_answer(&s.health, false, now_ms);
	else
		sct_health_miss(&s.health, now_ms);
	unlock();
}

bool sct_dmr_recording(void)
{
	lock();
	bool rec = s.rec;
	unlock();
	return rec;
}

bool sct_dmr_field_busy(void)
{
	lock();
	bool busy = s.field.state == FIELD_WAIT;
	unlock();
	return busy;
}

void sct_dmr_field_cancel(void)
{
	lock();
	if (s.field.state == FIELD_WAIT)
		sct_health_miss(&s.health, s.now);	// never answered
	s.field.state = FIELD_IDLE;
	unlock();
}

bool sct_dmr_restart_due(uint32_t now_ms)
{
	lock();
	// An open PCM stream carries P25, NXDN or YSF voice: its restarts skip the back-off's longer waits. Never during
	// a transmission (tx, pcm_tx or rec) or while the vocoder task runs its unlocked callback (pcm_busy)
	bool due = s.port != NULL && s.tx == TX_IDLE && !s.pcm_tx && !s.rec && !s.pcm_busy &&
		   (s.pcm ? sct_health_due_soon(&s.health, now_ms) : sct_health_due(&s.health, now_ms));
	unlock();
	return due;
}

void sct_dmr_restarted(bool booted, uint32_t now_ms)
{
	lock();
	s.now = now_ms;
	sct_health_tried(&s.health, booted, now_ms);
	s.field.state = FIELD_IDLE;	// whatever was asked went with the chip's state
	if (booted)
		s.entered = false;	// the chip is back in the mode the board set it up in
	if (s.tx != TX_IDLE)
		tx_reject();	// begun during the boot (the lock isn't held then): the chip that took it is gone
	if (!booted) {
		s.running = false;	// nothing goes to a chip that didn't boot; started stays, so the next restart starts
	} else if (s.started) {
		dmr_config_t c = s.cfg;
		int8_t slot = s.rx_slot;	// the start clears the slot lock, so keep it to lock again

		s.running = false;
		// Also for a start that stands as a fault: nothing is sent then, and the next restart locks the slot
		if (start_engine(&c, s.cb, s.cb_ctx, true) && slot != 0)
			x_rx_lock_slot(slot);
	} else {
		// Not started (FM): nothing is asked that the chip could answer, so the boot is its answer. Kept, the fault
		// would restart the chip every 30 s
		sct_health_answer(&s.health, true, now_ms);
	}
	// The PCM stream again: the switch clears at every chip reset
	if (booted && s.pcm && chip_enter()) {
		s.pcm_heard_ms = now_ms;
		s.pcm_timed = true;
		s.pcm_stall_run = 0;
		pcm_setup(false);
	} else if (booted && s.raw_rx && !s.started && chip_enter()) {
		// Its fields and buffers went with the chip's state: set up again, from the opening blocks
		s.play_ring = s.play_paced = s.play_tail = s.play_lead = false;
		(void)raw_rx_begin();
	}
	unlock();
}

void sct_dmr_get_health(sct_health_t *out)
{
	lock();
	*out = s.health;
	unlock();
}

void sct_dmr_board_answer(bool answered, uint32_t now_ms)
{
	lock();
	if (answered)
		sct_health_answer(&s.health, false, now_ms);
	else
		sct_health_miss(&s.health, now_ms);
	unlock();
}

bool sct_dmr_call_option(uint8_t byte, uint8_t *value, bool write)
{
	if (byte >= sizeof(s.option))
		return false;
	lock();
	if (write) {
		s.option[byte] = *value;
		if (s.running && s.tx == TX_IDLE) {
			sct_pkt_t p;

			sct_pkt_begin(&p, SCT_TYPE_DMR);
			send_config(&p, &s.cfg);
			send(&p);
		}
	}
	*value = s.option[byte];
	unlock();
	return true;
}

void sct_dmr_get_stats(sct_dmr_stats_t *out)
{
	lock();
	*out = s.st;
	out->sending = s.waiting;
	out->vf_io = s.vf ? s.vf_io | 0x80u : s.vf_io;
	unlock();
}

void sct_dmr_reset_stats(void)
{
	lock();	// the counters are the poll's, as in sct_dmr_get_stats
	memset(&s.st, 0, sizeof(s.st));
	unlock();
}
