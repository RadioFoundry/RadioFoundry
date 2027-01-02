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

// The chip drops a GPS Info LC given mid-call, and with it the over's terminator and the next overs' headers: the core
// leaves the position out of our overs (hal_dmr_modem_t.tx_no_gps_lc). A board.mk flag for the chips that do this
#ifndef SCT_NO_GPS_LC
#define SCT_NO_GPS_LC	0
#endif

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
	bool no_own_id;		// the chip refuses DMR_OWN_ID: not sent
	bool chip_squelch;	// CALL_OPTION squelch on: rx_ready goes out at each start, no board carrier
	// The board sends DMR_CALL_OPTION itself when it sets the chip up, which then refuses it and drops the whole
	// packet with it: the engine never sends it
	bool call_option_at_boot;
	// The board's carrier reading stays steady while the chip squelches itself: no deaf, hunt-stall or re-arm restarts,
	// which judge the chip by that reading
	bool cr_steady;
	// The chip reports sync lost per slot, NEW_EVENT 8 for slot 1 and 17 for slot 2: a loss on one slot leaves a call
	// on the other one. On a direct channel, where the chip searches both slots, a loss on either leaves the call
	bool slot_sync;
	// DMR_CALL_SLOT for receive on a direct channel: 0 (the Packet Interface's mobile to mobile value), or 3 (both
	// slots) for a chip that wants it
	uint8_t direct_slot;
	// Optional: ms from WORK_MODE TX to the first frame, for a transmitter that needs to settle (0: at once)
	uint16_t tx_first_ms;
	// Optional: the CARRIER_READY value that says the receiver is ready (1, or 2 when the demodulated phase is
	// reversed), sent rx_settle_ms after each return to receive from a transmission, whatever the board reads. A
	// reply can start 30 ms after the last burst, before the board's first carrier reading, and the chip looks for
	// sync only from CARRIER_READY on (modem-sct.md 3). 0: only the board's readings go out
	uint8_t rx_ready;
	uint8_t rx_settle_ms;
	// Optional: the chip keeps its verified slot through a transmission and reports no slot again; lost, then rx_ready,
	// after each makes it hunt again
	bool rx_rehunt;
	// Optional: a running count of the chip's burst line edges, rising and falling, from the board's interrupt (any
	// start value: the engine takes differences within a transmission); a board whose RF outlasts the line's fall
	// counts that fall only once the burst is off the air. With it, a transmission ends at the fall of its last
	// burst, not at the chip's "far end done" about 17 ms later, and the receiver is back that much sooner; a voice
	// call whose last fall can't be told ends at "far end done" (modem-sct.md 5)
	uint32_t (*burst_edges)(void);
	// Optional: more fields for the start packet (TYPE 0x05), sent in order after the driver's: settings the
	// board takes from its calibration, for example. A field whose length is wrong fails start
	const sct_field_t *start_fields;
	uint8_t start_count;
	// Optional: codec writes sent when a transmission begins (codec_tx, codec_tx_count of them, 0 = one) and one
	// when the chip goes back to receive (codec_rx), such as muting an output while transmitting. Answered by a codec
	// packet, which the engine ignores. codec_internal: every codec write of the port goes to the chip's own codec
	// (sct_pkt_int_codec, page unused)
	bool codec_internal;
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
	// Optional: the same as fields of the chip's own (CONTROL type), rec_field_count of each, for a board whose output
	// to the modulation is the chip's DAC
	const sct_field_t *rec_fields;
	const sct_field_t *rec_end_fields;
	uint8_t rec_field_count;
	// Optional: codec writes for HAL_VF_REPEAT, sent at its start, and their undo at the stop, codec_repeat_count of
	// each. In full duplex the chip's left output plays the received voice and the right one carries the modulation
	// (the datasheet, 5.1): an output of the left that reaches the RF chip's modulation is muted
	const sct_codec_write_t *codec_repeat;
	const sct_codec_write_t *codec_repeat_end;
	uint8_t codec_repeat_count;
	// Optional: codec writes sent at each start, after the start packet: a codec setting the chip's own set-up
	// doesn't make, such as a filter with less delay (modem-sct.md 5)
	const sct_codec_write_t *codec_start;
	uint8_t codec_start_count;
	// Optional: control fields (TYPE 0) sent as each transmission begins, before its first packet, as the board's
	// state has them then: a setting that differs by band, for example. Also sent once at start, so that a
	// transmission's are never the chip's first (modem-sct.md 5). Returns how many (0: none)
	uint8_t (*tx_fields)(const sct_field_t **fields, void *ctx);
	// Optional: transmit path values, and when they apply. NULL: none
	const uint8_t *tx_aux;
	bool (*tx_aux_ok)(void);
	// Optional: the data memory word of the chip's host PCM switch (modem-sct.md 7.3): bit 0 sends the microphone to
	// the MCU, bit 1 plays the MCU's blocks on the speaker. 0: none, and pcm_start can't
	uint16_t pcm_ctl;
	// Optional, without pcm_ctl: the VOCODER_IO_SET value that starts the chip's own microphone recorder in the
	// looped-back work mode (modem-sct.md 7.3), which sends the same microphone blocks; no speaker blocks then. 0: none
	uint8_t pcm_rec_io;
	// Optional, with pcm_rec_io: the VOCODER_IO_SET value that plays the MCU's blocks on the speaker, used outside a
	// transmission. The chip then asks for each block and sends no microphone: each request runs the callback on a
	// silent one. 0: none, the recorder alone
	uint8_t pcm_play_io;
	// Optional (needs pcm_ctl): the speaker feed. While recording, and while a host stream (a P25, NXDN or YSF
	// transmission on the air tap) plays through the chip's DAC, the chip asks for a speaker block each frame and gets
	// 160 samples (8 kHz) from this, zero-filled past what it returns; with spk_codec/spk_codec_end the codec writes
	// that put the speaker data on the RF chip's entry and take it off again
	uint16_t (*spk_pull)(int16_t *s, uint16_t n, void *ctx);
	const sct_codec_write_t *spk_codec, *spk_codec_end;
	uint8_t spk_codec_count;
	// With pcm_ctl or pcm_rec_io: the board's task that runs the PCM stream's callback (sct_dmr_pcm_run), so a slow
	// one (a vocoder) doesn't hold up the packets. pcm_wake asks for a run, from the task that feeds packets; pcm_wait
	// returns once no run is under way (sct_dmr_pcm_busy), and pcm_stop calls it so the caller's buffer is free when
	// it returns. NULL: pcm_start can't
	void (*pcm_wake)(void *ctx);
	void (*pcm_wait)(void *ctx);
	// Optional: true once the chip has booted (start fails before). NULL: always
	bool (*ready)(void *ctx);
	// Optional: a chip the board keeps in another mode between DMR uses (FM audio through it). enter takes it out of
	// that mode before the engine's first packet of a DMR start, play, record, PCM stream or ring session; false fails
	// that start. leave puts it back once none of them is left. Both run with the engine's lock held and may wait for
	// the chip. After a chip boot enter runs again; false is then a fault, and the start stands for the next boot
	bool (*enter)(void *ctx);
	void (*leave)(void *ctx);
	// Optional: a recursive lock around the engine, taken by every entry (the stack's task calls the hal functions,
	// the modem task feeds packets). Events are sent with it held. NULL: one task only
	void (*lock)(void *ctx);
	void (*unlock)(void *ctx);
	// Optional: in receive with nothing out, a READ of WORK_MODE once nothing has gone to or come from the chip for
	// this long (a call heard keeps the chip reporting, so none in a call). On a byte-wide link the answer shows a
	// slipped word framing (sct_link.c), so it is set right before the next transmission needs it. 0: none
	uint16_t probe_ms;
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
	uint32_t probes;	// WORK_MODE reads sent while idle (port probe_ms)
	uint32_t resyncs;	// starts sent again after a slipped link (SCT_ACK_SLIPPED)
	uint8_t last_nak;
	uint8_t last_event;	// the last NEW_EVENT code
	uint8_t last_slot_found;
	uint8_t carrier;	// the last CARRIER_READY sent (0 lost, 1 ready, 2 ready with the phase reversed)
	uint32_t carrier_sent;	// CARRIER_READY packets sent
	uint32_t cr_deaf;	// lost, then ready: a carrier back with nothing decoded (SCT_DMR_CR_DEAF_MS)
	uint32_t hunt_stalls;	// lost, then ready: a hunt that stopped reporting (SCT_DMR_HUNT_STALL_MS)
	uint32_t carrier_rearms; // lost, then ready again: ready held SCT_DMR_CR_REARM_MS with nothing heard, or a late carrier
	bool sending;		// a frame is out, its answer not in yet
	// The host port is polled, so no interrupt can be lost; what the health keys count (hal_dmr_modem_t.health)
	// is the same harm seen from here
	uint32_t drain_silent;	// transmissions with frames sent, ended by the drain time-out with no packet meanwhile
	uint32_t rx_late;	// received voice bursts skipped: the poll came five bursts late or more (a stalled task)
	uint32_t play_blocks;	// voice blocks of frames the MCU gave the vocoder to play (play_frame)
	uint32_t play_lost;	// ... frames dropped from a full queue (PLAY_Q)
	uint32_t play_late;	// ... blocks padded with silence: fewer than a block's frames held when one was due
	uint32_t rec_frames;	// frames the encoder gave the MCU (rec_begin)
	uint32_t rec_lost;	// ... of them dropped: the MCU took none for REC_FRAMES frames
	uint32_t vf_rx;		// voice frames the chip reported in calls (voice_frames on)
	uint32_t vf_rx_short;	// ... frames of the bursts reported that hadn't come: silence in their place
	uint32_t vf_tx_blocks;	// blocks of queued frames sent to the modulator
	uint32_t vf_tx_short;	// ... frames in them the stack hadn't queued: silence in their place
	uint32_t vf_lost;	// frames dropped with the ring full
	uint8_t vf_io;		// the vocoder route sent (VOCODER_IO_SET), bit 7 set while voice_frames is on
	uint32_t pcm_mic;	// microphone blocks the chip sent (pcm_start), each given to the callback
	uint32_t pcm_spk;	// speaker blocks sent to the chip, each on its request
	uint32_t pcm_spk_lost;	// ... made but never sent: no request came before the next block replaced it
	uint32_t pcm_spk_wait;	// requests that found no block made yet (answered with the next one)
	uint32_t pcm_mic_lost;	// microphone blocks dropped: the callback was still on the previous one (pcm_wake)
				// (a few at an over's end are normal: the callback is held through the tail)
	uint32_t pcm_stalls;	// the stream set up or primed again: nothing from it for PCM_STALL_MS
	uint32_t spk_stalls;	// the board's speaker feed (spk_pull) switched on again: no block taken for SCT_DMR_SPK_STALL_MS
	uint32_t spk_held;	// ... speaker requests that took none: wrong half or chip held one (spk_pull), or within PCM_SPK_MIN_MS
	uint32_t spk_setups;	// ... a stall that outlasted SCT_DMR_SPK_SWITCHES switches: the stream set up again
	uint32_t first_ms;	// the poll time of the first of either, 0 none yet
	uint8_t first[4];	// ... then: the transmission's state, its queued frames, the last event and NAK codes
} sct_dmr_stats_t;

// A terminator after voice goes at least this many burst falls before the one that ends its burst: 120 ms or more before
// it, less the few ms by which a board's count runs behind the line (burst_edges). Sent less than about 95 ms before the
// line's fall (measured; from 65 ms on in some calls), it goes a superframe later
#define SCT_DMR_TERM_BURSTS	3
// A frame before the voice, or the voice's start, this much behind the first frame's 60 ms grid may have missed its
// burst. The chip took each frame 36 ms or more after it came (measured), so one 30 ms behind is still in time
#define SCT_DMR_LATE_MS		30
// A terminator waits no longer than this for the next superframe (120 ms at most), should the burst line stand still
#define SCT_DMR_TERM_HOLD_MS	180
// The voice's start gets an ACK 0x0A of its own up to this long after it, and the terminator's comes a superframe later at
// the soonest: one in this time doesn't end the call
#define SCT_DMR_VOICE_DONE_MS	150
// After the last frame, how long to wait for the chip's "far end done" before reporting TX_DONE anyway
#define SCT_DMR_DONE_MS		600
#define SCT_DMR_F_WAIT_MS	20	// burst F's field unanswered: the voice starts without its answer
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
// A repeater's outbound back after a gap this long, kept from the chip by the hold: lost, then ready again
#define SCT_DMR_CR_LATE_MS	100
// A direct mode call's terminator: lost, then ready, once nothing was decoded this long after it (the sender's next
// burst on the same keying comes a slot after it)
#define SCT_DMR_END_QUIET_MS	(SCT_DMR_SLOT_MS * 3 / 2)
// rx_acquiring: a carrier back this recently and its slots not verified yet
#define SCT_DMR_CR_ACQUIRE_MS	1000
// On a repeater channel, a carrier back this long with nothing decoded: lost, then ready, once (seen after a rekey)
#define SCT_DMR_CR_DEAF_MS	300
// A repeater's outbound gives a slot report every few slots while the chip hunts; none this long after an unverified
// one: the hunt stalled, lost, then ready
#define SCT_DMR_HUNT_STALL_MS	300
// A CACH's AT busy is dropped after this long without another report of it (modem-sct.md 6): longer than an inbound
// message a slot is withdrawn for (a UDT, 5 bursts: 300 ms), well inside the 10 s a Tier III request may take
#define SCT_DMR_AT_BUSY_MS	1000
// The board's speaker feed modulates the carrier: this long without a block taken (one each 20 ms), the chip's switch is
// written again. A board that ends the transmission itself (hal_baseband_t.tx_failed) waits for several of these
#define SCT_DMR_SPK_STALL_MS	100
// Switches written for one stall before the stream's whole setup goes out instead
#define SCT_DMR_SPK_SWITCHES	2
// A call cut this soon before the stack ends its own still has the receiver restarted (rx_call_ended)
#define SCT_DMR_REJOIN_MS	1000
// After a slot's sync loss beside a call on the other slot (slot_sync), this long the lost call's terminators under the
// other slot's label are taken as its own (rx_frame); each one starts it again
#define SCT_DMR_OTHER_LC_MS	2000
// The start's last field unanswered this long: the chip doesn't take the mode (a fault, sct_health.h). It answers in
// about 120 ms
#define SCT_DMR_START_WAIT_MS	1000
// After the last SCT_ACK_SLIPPED answer, the quiet time before the start is sent again: the link realigns on the
// first, and the packets sent before that are answered meanwhile
#define SCT_DMR_RESYNC_MS	60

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
// A field query waits for its answer: a board that sends packets of its own (a receive tap) holds them meanwhile, so
// its writes don't clock out the answer
bool sct_dmr_field_busy(void);
// The encoder gives the MCU its frames (rec_begin): the symbol ring then holds its requests, whose re-arm would put the
// chip back in receive
bool sct_dmr_recording(void);
// A request of the board's own (a receive tap's read) answered or left unanswered in its time: counted in the chip's
// health like the engine's, so a chip that stops answering in FM, where the engine sends nothing, is restarted too
void sct_dmr_board_request(bool answered, uint32_t now_ms);
void sct_dmr_field_cancel(void);
// The chip's receiver for a reader of its symbol ring (sct_ring.h), only while the engine is stopped: on starts DMR
// receive with the chip's squelch off, no reports and CARRIER_READY at ready (1, or 2 with the phase reversed); off
// returns the chip to WORK_MODE 0. False: the engine runs, or the bus refused a packet
bool sct_dmr_raw_rx(bool on, uint8_t ready);
// Codec writes that move the chip's audio to other pins of the codec than the voice set-up's, for as long as the board
// wants it (crossband repeat between FM and DMR, modem-sct.md 7.7): sent now, and again after each start. Their
// undo is a call with it; w NULL: from now on nothing is sent again. w stays the caller's, and unchanged meanwhile
void sct_dmr_codec_route(const sct_codec_write_t *w, uint8_t n);
// The vocoder plays the MCU's frames (hal_dmr_modem play_begin): its loop-back takes the chip's receiver, so the
// symbol ring gets nothing meanwhile
bool sct_dmr_playing(void);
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
// The board's modem task asks sct_dmr_restart_due on each pass (true: a fault, its back-off over, no DMR, PCM, or
// encoder-loopback transmission under way, and no unlocked PCM callback in flight), then resets and boots the chip
// without the engine's lock held and calls sct_dmr_restarted with the boot's result. While a restart is due for an
// open PCM stream (outside pcm_tx), PCM reports stop waking the vocoder task. The engine then starts again as it was
// (its configuration and slot lock), if it was started; the stack's filters are kept in the engine and need nothing.
// hal_dmr_modem_t.health says fault and recovers to the core
bool sct_dmr_restart_due(uint32_t now_ms);
void sct_dmr_restarted(bool booted, uint32_t now_ms);
void sct_dmr_get_health(sct_health_t *out);
// A request the board sent itself and waited on (analog mode, a codec write), answered or not: outside DMR the engine
// sends nothing, so the board's own requests are what shows a chip gone silent there
void sct_dmr_board_answer(bool answered, uint32_t now_ms);
void sct_dmr_reset_stats(void);

#endif
