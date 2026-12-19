// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// hal_dmr_modem on an SCT baseband in layer 2 mode (docs/spec/modem-sct.md 4). The chip does layer 1 and 2: FEC,
// bursts, sync, slot timing and the voice frames from its own vocoder. The stack gives each burst's information bits
// as one DIGC_DATA_FRAME, paced at one per 60 ms by the chip's answers, and hears decoded bursts the same way.
//
// What differs from a burst-level modem:
// - Voice bursts carry no AMBE bits here. The first voice burst of a call (and burst A after set_embedded_lc) sends
//   the LC for the embedded signaling; the chip voices the call from its microphone path. Later voice bursts only
//   pace the queue: they are taken one per 60 ms and reported as sent.
// - The chip reports a received voice call once (its LC header, or the LC from the first superframe for a late
//   entry); it doesn't report each voice burst. Both reach the stack as a voice LC header with lc_valid, and from
//   there the driver reports a voice burst without payload every 60 ms until the terminator or the chip's sync
//   lost, so the stack holds the call as it does on other modems. The voice itself goes from the chip to the codec,
//   not through the MCU (the board sets CAP_MODEM_VOICE).
// - CSBK, data header and MBC header are reported with the CRC the chip checked, rebuilt and masked, so the stack
//   sees 12 bytes as from other modems. The chip gives a PI header as 9 bytes without its CRC, like an LC.
//
// No RTOS calls and no waits: the board's modem task feeds packets in (sct_dmr_packet) and calls sct_dmr_poll, so
// the host tests drive it with a fake chip.
#ifndef SCT_DMR_H
#define SCT_DMR_H

#include <stdint.h>
#include <stdbool.h>
#include "hal_dmr_modem.h"
#include "sct_pkt.h"
#include "sct_health.h"

typedef struct {
	// One built packet to the chip, at task level. False if the bus failed
	bool (*send)(const uint8_t *buf, uint16_t len, void *ctx);
	void *ctx;
	// DMR_CALL_OPTION (docs/spec/modem-sct.md 4): byte 0 how the board wires the chip (squelch by the chip, IQ or
	// baseband, RF control), byte 1 IQ transmit and the voice delay, byte 2 good CACH before a verified slot and
	// LC header repeats, byte 3 which repeated messages are reported, byte 4 reserved. The traffic mode (byte 0
	// bits 1-0) is the driver's
	uint8_t call_option[5];
	// REPORT_FIELD bits beyond the driver's own (NEW_EVENT, FLC, CSBK, slot type and EMB)
	uint8_t report_field;
	// Optional: the CARRIER_READY value that says the receiver is ready (1, or 2 when the demodulated phase is
	// reversed), sent rx_settle_ms after each return to receive from a transmission, whatever the board reads. A
	// reply can start 30 ms after the last burst, before the board's first carrier reading, and the chip looks for
	// sync only from CARRIER_READY on (modem-sct.md 3). 0: only the board's readings go out
	uint8_t rx_ready;
	uint8_t rx_settle_ms;
	// Optional: a running count of the chip's burst line edges, rising and falling, from the board's interrupt (any
	// start value: the engine takes differences within a transmission); a board whose RF outlasts the line's fall
	// counts that fall only once the burst is off the air. With it, a transmission without voice ends at the fall of
	// its last burst, not at the chip's "far end done" about 17 ms later, and the receiver is back
	// that much sooner (modem-sct.md 3)
	uint32_t (*burst_edges)(void);
	// Optional: more fields for the start packet (TYPE 0x05), sent in order after the driver's: settings the
	// board takes from its calibration, for example. A field whose length is wrong fails start
	const sct_field_t *start_fields;
	uint8_t start_count;
	// Optional: codec writes sent when a transmission begins (codec_tx, codec_tx_count of them, 0 = one) and one
	// when the chip goes back to receive (codec_rx), such as muting an output while transmitting. Answered by a codec
	// packet, which the engine ignores
	const sct_codec_write_t *codec_tx;
	uint8_t codec_tx_count;
	const sct_codec_write_t *codec_rx;
	// Optional: a codec write that silences the microphone when the call is ending (tx_release), and its undo at
	// the return to receive
	const sct_codec_write_t *codec_mic_off;
	const sct_codec_write_t *codec_mic_on;
	// Optional: codec writes sent before the encoder runs for another air mode's transmission (rec_begin), and their
	// undo after (rec_end), codec_rec_count of each: the work mode's loop-back plays the encoded microphone on the
	// codec's outputs, and any output that reaches the RF chip's modulation is muted while the RF chip sends that mode
	const sct_codec_write_t *codec_rec;
	const sct_codec_write_t *codec_rec_end;
	uint8_t codec_rec_count;
	// Optional: codec writes sent at each start, after the start packet: a codec setting the chip's own set-up
	// doesn't make, such as a filter with less delay (modem-sct.md 5)
	const sct_codec_write_t *codec_start;
	uint8_t codec_start_count;
	// Optional: control fields (TYPE 0) sent as each transmission begins, before its first packet, as the board's
	// state has them then: a setting that differs by band, for example. Also sent once at start, so that a
	// transmission's are never the chip's first (modem-sct.md 5). Returns how many (0: none)
	uint8_t (*tx_fields)(const sct_field_t **fields, void *ctx);
	// Optional: the data memory word of the chip's host PCM switch (modem-sct.md 7.3): bit 0 sends
	// the microphone to the MCU, bit 1 plays the MCU's blocks on the speaker. 0: none, and pcm_start can't
	uint16_t pcm_ctl;
	// With pcm_ctl: the board's task that runs the PCM stream's callback (sct_dmr_pcm_run), so a slow one (a
	// vocoder) doesn't hold up the packets. pcm_wake asks for a run, from the task that feeds packets; pcm_wait
	// returns once no run is under way (sct_dmr_pcm_busy), and pcm_stop calls it so the caller's buffer is free when
	// it returns. NULL: pcm_start can't
	// Optional (needs pcm_ctl): the speaker feed. While recording, and while a host stream (a P25 or NXDN transmission
	// on the air tap) plays through the chip's DAC, the chip asks for a speaker block each frame and gets 160 samples
	// (8 kHz) from this, zero-filled past what it returns; with spk_codec/spk_codec_end the codec writes that put the
	// speaker data on the RF chip's entry and take it off again
	uint16_t (*spk_pull)(int16_t *s, uint16_t n, void *ctx);
	const sct_codec_write_t *spk_codec, *spk_codec_end;
	uint8_t spk_codec_count;
	void (*pcm_wake)(void *ctx);
	void (*pcm_wait)(void *ctx);
	// Optional: true once the chip has booted (start fails before). NULL: always
	bool (*ready)(void *ctx);
	// Optional: a recursive lock around the engine, taken by every entry (the stack's task calls the hal functions,
	// the modem task feeds packets). Events are sent with it held. NULL: one task only
	void (*lock)(void *ctx);
	void (*unlock)(void *ctx);
} sct_dmr_port_t;

typedef struct {
	uint32_t tx_frames;	// DIGC_DATA_FRAMEs sent
	uint32_t tx_acks;	// ... answered by the chip within their slot
	uint32_t tx_timeouts;	// ... not answered within it (the next one went anyway)
	uint32_t tx_paced;	// voice bursts taken without a frame
	uint32_t tx_early;	// transmissions ended at the burst line's last fall (port burst_edges)
	uint32_t rx_frames;	// data frames reported
	uint32_t rx_fec;	// ... failed: PROP bit 6, or an FEC error event before them
	uint32_t rx_voice;	// voice bursts reported for calls the chip plays
	uint32_t rx_bad;	// packets or fields that didn't parse
	uint32_t naks;		// ACK_MESSAGE codes other than OK, ready and far-end done
	uint32_t mode_timeouts;	// transmit WORK_MODE not answered in time (the frames went anyway)
	uint32_t tx_rejected;	// transmissions the chip refused
	uint32_t chip_restarts;	// ACK 0x01 while running: the start was run again
	uint32_t rx_unsupported; // NEW_EVENT 14 and 15: a call the chip can't play
	uint32_t rehunts;	// long slot hunts started over
	uint8_t last_nak;
	uint8_t last_event;	// the last NEW_EVENT code
	uint8_t last_slot_found;
	uint8_t carrier;	// the last CARRIER_READY sent (0 lost, 1 ready, 2 ready with the phase reversed)
	uint32_t carrier_sent;	// CARRIER_READY packets sent
	uint32_t carrier_rearms; // lost, then ready again: ready held SCT_DMR_CR_REARM_MS with nothing heard, or a late carrier
	bool sending;		// a frame is out, its answer not in yet
	// The host port is polled, so no interrupt can be lost; what the health keys count (hal_dmr_modem_t.health)
	// is the same harm seen from here
	uint32_t drain_silent;	// transmissions with frames sent, ended by the drain time-out with no packet meanwhile
	uint32_t rx_late;	// received voice bursts skipped: the poll came five bursts late or more (a stalled task)
	uint32_t play_blocks;	// voice blocks of frames the MCU gave the vocoder to play (play_frame)
	uint32_t rec_frames;	// frames the encoder gave the MCU (rec_begin)
	uint32_t rec_lost;	// ... of them dropped: the MCU took none for REC_FRAMES frames
	uint32_t vf_rx;		// voice frames the chip reported in calls (voice_frames on)
	uint32_t vf_rx_short;	// ... frames of the bursts reported that hadn't come: silence in their place
	uint32_t vf_tx_blocks;	// blocks of queued frames sent to the modulator
	uint32_t vf_tx_short;	// ... frames in them the stack hadn't queued: silence in their place
	uint32_t vf_lost;	// frames dropped with the ring full
	uint8_t vf_io;		// the vocoder route sent (VOCODER_IO_SET), bit 7 set while voice_frames is on
	uint32_t rx_calls_noise; // calls ended after a re-arm the chip didn't report again (SCT_DMR_CR_CALL_REARM_MS)
	uint32_t pcm_mic;	// microphone blocks the chip sent (pcm_start), each given to the callback
	uint32_t pcm_spk;	// speaker blocks sent to the chip, each on its request
	uint32_t pcm_spk_lost;	// ... made but never sent: no request came before the next block replaced it
	uint32_t pcm_spk_wait;	// requests that found no block made yet (answered with the next one)
	uint32_t pcm_mic_lost;	// microphone blocks dropped: the callback was still on the previous one (pcm_wake)
	uint32_t pcm_stalls;	// the stream set up again: nothing from it for PCM_STALL_MS
	uint32_t first_ms;	// the poll time of the first of either, 0 none yet
	uint8_t first[4];	// ... then: the transmission's state, its queued frames, the last event and NAK codes
} sct_dmr_stats_t;

// After the last frame, how long to wait for the chip's "far end done" before reporting TX_DONE anyway
#define SCT_DMR_DONE_MS		600
#define SCT_DMR_SLOT_MS		60
// A received frame this close after its slot's tick gives no tick of its own (slot_tick)
#define SCT_DMR_TICK_SAME_MS	(SCT_DMR_SLOT_MS * 3 / 4)
// After a voice header, no voice burst is reported for this long: two headers of the lead-in missed (180 ms) and a
// little more. The bursts due by then (A at 90 ms, B, C) go together
#define SCT_DMR_HDR_HOLD_MS	(3 * SCT_DMR_SLOT_MS + SCT_DMR_SLOT_MS / 2)
#define SCT_DMR_HUNT_LONG	12	// DMR_SLOT_FOUND reports without the verified flag before a hunt is started over
// How long the board's carrier must stay lost before CARRIER_READY 0 goes out: a voice superframe
#define SCT_DMR_CR_HOLD_MS	360
// CARRIER_READY ready this long with nothing heard (no sync, slot or frame): lost, then ready again (modem-sct.md 3)
#define SCT_DMR_CR_REARM_MS	2000
// A call the chip plays with no header or LC of it this long, ready standing: lost, then ready again. A real call is
// reported again as a late entry; one not reported within SCT_DMR_CR_CALL_CHECK_MS was set up on noise and ends
// (modem-sct.md 3)
#define SCT_DMR_CR_CALL_REARM_MS	30000
#define SCT_DMR_CR_CALL_CHECK_MS	1500
// The ready after a transmission covers a reply this soon; a carrier first heard later gets lost, then ready again
#define SCT_DMR_CR_LATE_MS	100
// A call cut this soon before the stack ends its own still has the receiver restarted (rx_call_ended)
#define SCT_DMR_REJOIN_MS	1000
// The start's last field unanswered this long: the chip doesn't take the mode (a fault, sct_health.h). It answers in
// about 120 ms
#define SCT_DMR_START_WAIT_MS	1000

void sct_dmr_init(const sct_dmr_port_t *port);
extern const hal_dmr_modem_t sct_dmr_modem;

// One packet from the chip (as sct_rx_feed gives it), at task level. Events go to the stack from here
void sct_dmr_packet(const uint8_t *pkt, uint16_t len, uint32_t now_ms);
// The PCM stream's callback on the microphone block waiting, if one is (pcm_wake): from the board's task, never
// with the lock held
void sct_dmr_pcm_run(void);
bool sct_dmr_pcm_busy(void);
// Pacing and timeouts. Call it every few ms while the modem runs (every 10 ms at the least)
void sct_dmr_poll(uint32_t now_ms);
// The board's carrier detection, as CARRIER_READY's value: 0 no carrier, 1 a carrier, 2 a carrier whose
// demodulated phase is reversed. The chip looks for sync only after it hears that a carrier came up, so a board
// calls this at each change, or every status poll (repeats cost nothing). The engine sends a change while it
// receives (a loss only once it has lasted SCT_DMR_CR_HOLD_MS, since a direct-mode station is silent between its
// bursts), and the current value again at each return to receive (after a transmission, the port's rx_ready once the
// receiver has settled, when it sets one); it never sends one while it transmits. A board
// that never calls it relies on the chip's own squelch (docs/spec/modem-sct.md 3)
void sct_dmr_carrier(uint8_t ready);
// The chip has DMR sync now: from its DMR_SLOT_FOUND until sync or carrier lost. A DMR signal, not noise over the
// board's carrier threshold
bool sct_dmr_synced(void);

// Field access for a board, such as the debug link's CHIP_REG (docs/spec/modem-sct.md 8): one field to the chip in a
// packet of TYPE `type`, or a query for it (read: the data is ignored). One at a time; false when the engine isn't
// running or has a packet of its own out or queued (a frame, the start, WORK_MODE). A write of an ID the length
// table doesn't know (sct_field_len) goes out as the ID and the bytes given. sct_dmr_field_poll: 0 no answer yet, 1 answered (a query's
// data in out, at most cap bytes of the first SCT_DMR_FIELD_MAX; *n the bytes copied), -1 refused. The caller waits
// between polls and cancels if the answer never comes. A field the engine also sends is overwritten at its next set-up
#define SCT_DMR_FIELD_MAX	16	// the longest answer kept: the version queries' text (Q_SW_VER "V2.01.01PF")
bool sct_dmr_field_begin(uint8_t type, uint8_t id, const uint8_t *data, uint8_t n, bool read);
int sct_dmr_field_poll(uint8_t *out, uint8_t cap, uint8_t *n);
void sct_dmr_field_cancel(void);
// The report log, for bench work on fields the engine doesn't use (a vocoder's frames, a report not yet known): each
// field the chip reports with a listed ID goes to the debug link's log as hex lines, "sct <type> <id> <len>+<offset>
// <bytes>", at most 24 bytes a line. Up to SCT_DMR_LOG_IDS IDs, or SCT_DMR_LOG_ALL for every field (busy: a received
// call reports a field each burst); ID 0 isn't logged. Off at the engine's init. sct_dmr_report_log: on adds the ID
// (false when the list is full), off removes it, off with SCT_DMR_LOG_ALL clears the list. Answers aren't logged
#define SCT_DMR_LOG_IDS	4
#define SCT_DMR_LOG_ALL	0xFFu
bool sct_dmr_report_log(uint8_t id, bool on);
bool sct_dmr_report_logged(uint8_t id);
// A byte of DMR_CALL_OPTION (five bytes, too long for CHIP_REG's value): read it, or change it and send the field at
// once when in receive. Lasts until the engine's next init
bool sct_dmr_call_option(uint8_t byte, uint8_t *value, bool write);

void sct_dmr_get_stats(sct_dmr_stats_t *out);
// The chip's health (sct_health.h): the engine counts its answers and the requests it left unanswered (WORK_MODE, a
// board's field, a transmission without a packet back) and finds a fault there or in a start the chip didn't take.
// The board's modem task asks sct_dmr_restart_due on each pass (true: a fault, its back-off over, no transmission
// under way), then resets and boots the chip without the engine's lock held and calls sct_dmr_restarted with the
// boot's result. The engine then starts again as it was (its configuration and slot lock), if it was started; the
// stack's filters are kept in the engine and need nothing. hal_dmr_modem_t.health says fault and recovers to the core
bool sct_dmr_restart_due(uint32_t now_ms);
void sct_dmr_restarted(bool booted, uint32_t now_ms);
void sct_dmr_get_health(sct_health_t *out);
// A request the board sent itself and waited on (analog mode, a codec write), answered or not: outside DMR the engine
// sends nothing, so the board's own requests are what shows a chip gone silent there
void sct_dmr_board_answer(bool answered, uint32_t now_ms);
void sct_dmr_reset_stats(void);

#endif
