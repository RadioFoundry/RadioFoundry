// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Radio: what the core asks of the RF side, whatever chips the board has.
// The board composes its RF chip, modem / audio chip, band and PA switching and calibration behind this.
#ifndef HAL_RADIO_H
#define HAL_RADIO_H

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
#include "hal_traits.h"

// RADIO_MODE_P25 and RADIO_MODE_NXDN are a channel's modes only (the radio core runs them with the board in
// RADIO_MODE_DMR, its modem chip's digital mode, docs/spec/p25.md 7, docs/spec/nxdn.md 6): set_mode never gets them
typedef enum { RADIO_MODE_FM, RADIO_MODE_DMR, RADIO_MODE_P25, RADIO_MODE_NXDN } radio_mode_t;
typedef enum { RADIO_BW_12K5, RADIO_BW_25K } radio_bw_t;

typedef enum { TONE_NONE, TONE_CTCSS, TONE_DCS, TONE_DCS_INV } tone_type_t;
// hal_radio_t.dmr_keying
typedef struct {
	bool last_direct;	// the last DMR burst was keyed straight from RX
	uint32_t direct, idle;	// bursts keyed straight from RX and through idle since boot
} hal_dmr_keying_t;

typedef struct {
	uint8_t type;		// tone_type_t
	uint16_t value;		// CTCSS: Hz x 10 (1000 = 100.0 Hz). DCS: the code as written, octal digits (023 -> 0x13 = 19 = 023 octal)
} subtone_t;

// Resident VFO extended-mode detection notice for the UI (RT-4D): displayed in the VFO for the cooldown below.
#define RADIO_VFO_DETECT_NONE	0u
#define RADIO_VFO_DETECT_YSF	1u
#define RADIO_VFO_DETECT_M17	2u
#define RADIO_VFO_DETECT_DSTAR	3u
#define RADIO_VFO_DETECT_MS	20000u	// UI display cooldown after the last detection/sync

typedef struct {
	int16_t rssi_dbm;
	uint8_t noise;		// chip noise reading, larger = more noise (1 dB units where the chip allows); UINT8_MAX when it can't hear
	bool carrier;		// the chip's own squelch says carrier (if it has one)
	bool tone_ok;		// the RX sub-audio tone or code matches (true when none is set)
	uint8_t vfo_detected;	// RADIO_VFO_DETECT_*: last extended mode detected in the VFO (0 none)
	uint32_t vfo_detected_ms;	// hal_millis() timestamp of that notice (0 none)
} radio_status_t;

// hal_radio_t.speaker_outputs / speaker_select: a speaker the radio has besides the one in its body, which the user
// turns on in Settings > Sound. A hand microphone's speaker is wired to the microphone connector and switched by the
// board; the body speaker keeps playing either way
#define SPK_OUT_HANDSET		(1u << 0)	// the hand microphone's speaker (a speaker microphone)

typedef struct {
	void (*init)(void);
	void (*set_mode)(radio_mode_t mode);
	// Tune and receive. Out-of-band frequencies are refused (false)
	bool (*rx)(uint32_t hz, radio_bw_t bw, const subtone_t *rx_tone);
	// Transmit FM (or key up for DMR) on hz at a board power level index. False: not allowed here
	bool (*tx)(uint32_t hz, radio_bw_t bw, uint8_t power, const subtone_t *tx_tone);
	// Back to receive with the last rx() settings
	void (*tx_off)(void);
	// Optional (DMR): the end of a DMR transmission, once the stack is off the air. Ends it as tx_off() does, but
	// leaves the receiver as the last burst's switch left it when that is on the last rx() settings: a reply can come
	// 30 ms after our terminator, in our own timeslot, and a receive set-up then misses it. The modem glue implements
	// it (hrc_dmr_tx_end, stm32_hrc_dmr_tx_end). False: nothing done, the core calls tx_off(). NULL = always tx_off()
	bool (*dmr_tx_end)(void);
	// Optional (DMR): for a board whose tx() leaves the receiver deaf between bursts (RF chips held on the transmit
	// frequency). true: a repeater wake-up burst has gone, or a key-up waits for the modem's slot_verified: receive on
	// the last rx() settings; false: back to the transmit set-up of the last tx(), for the next burst. true while not
	// keyed (just before tx(), through a repeater): that tx() only arms and the receiver stays on until false.
	// NULL: the modem switches between bursts by itself.
	// Called only where board.mk says BOARD_PACKET_MODEM := y (hal_traits.h)
	void (*dmr_wake_listen)(bool listen);
	void (*status)(radio_status_t *st);
	// Optional: a check of the receiver between status polls, for a board that watches it faster than the squelch runs
	// (one that shuts its speaker the moment an FM carrier goes). The radio task calls it again after the ms it returns,
	// 0 = at its next tick (RADIO_TICK_MS). Short; NULL = none
	uint8_t (*rx_watch)(void);
	// Speaker path (amp and mute) for received audio
	void (*audio)(bool on);
	// Optional: keep the speaker silent while audio() stays on, for a mute that must not stop the FM receive audio
	// reaching a decoder. A board whose decoder reads that audio through the path audio() gates (an I2S tap behind the
	// FM feed-through) needs it; without it the core mutes with audio(false)
	void (*speaker_mute)(bool mute);
	// Optional: speakers the radio has besides its own, which the user switches on beside it (SPK_OUT_* above). The
	// radio's own speaker is never in the set and always plays. 0 with speaker_select NULL: only its own speaker
	uint8_t speaker_outputs;
	// With speaker_outputs: the ones that play now, a subset of it. Called from the UI and at start-up, and the board
	// drives them from its own speaker path, so a sound already playing moves without a gap
	void (*speaker_select)(uint8_t outputs);
	// Optional: receive audio from a signal is open: FM squelch open or monitor, or a DMR, P25 or NXDN call playing
	// (the green LED's state). Local beeps don't set it. For a board whose own noise reaches the audio only with a
	// carrier present, such as backlight PWM through the synthesizer
	void (*rx_open)(bool on);
	// Optional: received audio level 0..100 % (radios whose volume knob is read by the MCU, not wired to the amp)
	void (*volume)(uint8_t percent);
	// With volume: true when that level also scales the PCM speaker path (beeps, DMR voice). False: beeps on the PCM
	// path would ignore it, so the core caps each beep at the volume percent (radio_beep_level)
	bool volume_pcm;
	// Optional, for a board without PCM speaker audio (board.audio NULL): sound a beep tone of hz at level 1..100 to
	// the speaker, whatever the squelch; 0 = off. Level 0 with hz: the tone runs but stays off the speaker
	// (beep_lead_ms). The core times each tone to the millisecond. Ignored while the radio transmits. Used only where
	// config.mk says BOARD_NO_PCM := y (hal_traits.h)
	void (*beep_tone)(uint16_t hz, uint8_t level);
	// With beep_tone: ms each tone runs silent before it sounds, for a tone that takes time to settle (a pattern's
	// shorter gap before a tone is stretched to it); 0 = none
	uint8_t beep_lead_ms;
	// Optional, with volume_pcm: the gain volume(percent) gives the PCM path at the speaker, in tenths of a dB from
	// any fixed point (percent 1..100). Without volume, on a radio whose analog knob the MCU reads
	// (hal_power_t.volume): the gain the knob gives the PCM path at that position. The core plays a beep softer above
	// volume step RADIO_BEEP_VOLUME_STEP by the gain added over that step's, so beeps stop getting louder there while
	// voice still does (radio_beep_pcm_level). NULL: beeps follow the volume to the top
	int16_t (*volume_db10)(uint8_t percent);
	// Optional: during FM TX, send a single audio tone of hz instead of the microphone (1750 Hz burst, roger beep);
	// 0 = the microphone again. False when the board can't (not in FM TX)
	bool (*tx_tone)(uint16_t hz);
	// Optional, with tx_tone: key the tone on and off without giving the microphone back (Morse keying, the hotspot's
	// CW ID): false = a silent carrier, true = the tone again. Only while a tone set with tx_tone runs. Without it the
	// core keys with tx_tone(hz) / tx_tone(0), which lets the microphone through in the gaps
	bool (*tx_tone_key)(bool down);
	// Optional, with tx_tone: the tone being sent is also heard on the speaker (the modem's sidetone) while on is true.
	// The core turns it on with the FM start tone on air, off when that tone ends or the transmission does. A board
	// without it plays the start tone's speaker copy with the beep engine
	void (*tx_tone_side)(bool on);
	// Optional (CONFIG_DTMF): during FM TX, send the DTMF pair of digit ('0'-'9', '*', '#', 'A'-'D'; hal_dtmf.h)
	// instead of the microphone until called again; 0 = the microphone again. A new digit replaces the one sounding.
	// False when the board can't (not in FM TX, not a digit). The core never mixes it with tx_tone
	bool (*tx_dtmf)(char digit);
	// Optional: the turn-off tail of the TX tone tx() set, at the end of an FM transmission (DCS: the 134.4 Hz tone that
	// closes the receivers' squelch before the carrier drops). on: start it; false when there is none (no DCS, or the
	// chip can't), and the core unkeys at once. off: stop it, still keyed. The core keeps the carrier up
	// RADIO_SUBTONE_TAIL_MS between the two, then calls tx_off(), which also ends a tail still running. PTT is up for
	// the tail, so the microphone is off from on until off or tx_off()
	bool (*tx_tail)(bool on);
	// Optional: receiver power saving. true = receiver off (no status until woken), false = receive again with the
	// last rx() settings
	void (*rx_sleep)(bool sleep);
	// rx_sleep also works on a DMR channel (a trunked system's power save, dmr-trunking.md 7.13): the modem keeps
	// running, the receiver is off; waking tunes back and the core restarts the modem's receive
	bool rx_sleep_dmr;
	// The DMR keying takes the receiver: from tx() to tx_off() nothing is heard, between bursts too. The hotspot then
	// keys for each transmission of the modem instead of staying armed between them
	bool dmr_tx_deaf;
	// Optional (CAP_AM_RX): tune and receive AM (the air band) instead of FM. Receive only: the core never calls tx()
	// while AM is on. The board leaves AM at the next rx() or set_mode(). No sub-audio in AM (the core takes
	// tone_ok as true). In AM status() reports noise on the squelch's scale (larger = weaker) from whichever of its
	// receiver's readings tells a carrier from an empty channel in AM, with its own scale and receiver gain taken into
	// account. False: out of band or the board can't. NULL = no AM on this radio
	bool (*rx_am)(uint32_t hz, radio_bw_t bw);
	// Optional: the microphone gain of FM and digital voice transmissions, db relative to the board's own levels (the
	// Mic gain setting, -10..+10; core/radio/mic_gain.h), to the nearest step the board's gain has. The board only
	// stores it and applies it at the next transmission start, so any task may call it. NULL = no gain in the board's
	// audio path: the digital modes then scale the samples before the vocoder and FM stays as it is
	void (*mic_gain)(int8_t db);
	// Optional: dB of gain on the mic PCM before DMR's vocoder encoder, at the setting's middle step, for a board
	// whose mic reaches the PCM quieter than other radios send it: one radio's digital voice decoded 13 dB under
	// another maker's handheld's (measured off air), so the far end heard it faint. The core applies it with a peak
	// limiter (radio/mic_gain.h), so a shout isn't clipped by it. 0 = as the board gives it. Not P25's yet: its voice
	// path keeps the step alone
	int8_t mic_pcm_db;
	// Optional: dB of gain on decoded digital voice (DMR, NXDN, P25) before it reaches the speaker, for a board whose
	// speaker path plays it quieter than its FM: a call's speech decodes well under full scale. The core applies it with
	// a peak limiter (radio/voice_gain.h), so loud speech isn't clipped; beeps mixed in afterwards keep their level.
	// 0 = as decoded
	int8_t spk_voice_db;
	// Optional: the reference oscillator trim, parts per billion (the Freq trim setting, -10000..+10000 in steps of
	// 100; core/radio/ref_trim.h). Positive raises the reference. It moves receive and transmit together, FM and DMR. Any task may call it. The board applies
	// it now (false) or at the next tune (true: the caller asks the radio task for one, radio_req_retune). NULL = the
	// radio has no trim
	bool (*ref_trim)(int16_t ppb);
	// Optional, both or neither: the PA drive, in the board's own units (its power control DAC counts), for transmit
	// power calibration with a wattmeter (docs/testing/power-calibration.md). tx_drive_level: the drive the board uses
	// for a power level at a transmit frequency, 0 when it has none (no calibration, out of band). tx_drive: the drive
	// for the next transmission instead of its level's, from the next tx() until tx_off() (one transmission); 0 = the
	// level's again. False: over the board's hardware limit. Any task may call it
	uint16_t (*tx_drive_level)(uint32_t hz, uint8_t level);
	bool (*tx_drive)(uint16_t drive);
	// Optional, with CONFIG_IMBE and RFOUNDRY_P25_VOICE_LEND: memory the P25 voice path borrows while a P25 channel
	// runs (8-byte aligned, at least sizeof(p25_voice_mem_t) = 3960 B). acquire returns NULL when unavailable;
	// release gives it back. Called in the radio task around the voice path's begin/end. Lets a board with no spare
	// RAM overlay another idle buffer (the RT-4D lends the storage sector buffer and defers jobs while it is held).
	void *(*p25_voice_acquire)(size_t *len);
	void (*p25_voice_release)(void);
	// Optional: a high-level DMR baseband gets the channel's air parameters here, because rx() carries only the
	// frequency. Called from dmr_configure() when a DMR channel is set up, before its first rx(). NULL = the board
	// uses the core's burst modem (board.dmr) instead.
	void (*dmr_channel)(uint32_t rx_hz, uint32_t tx_hz, uint8_t cc, uint8_t slot, uint16_t talkgroup,
			    bool high_power);
	// Optional (VFO modulation auto-detect): called after tune() sets the receiver up. on is true in the analog
	// FM VFO (not AM, broadcast FM or hotspot): the board may listen for digital syncs (DMR/P25/NXDN) and hand
	// off receive automatically; false asks it to leave auto-detect and restore the normal analog path. The board
	// still owns the actual RF/audio switches and returns to FM on its own dwell/re-arm.
	void (*vfo_auto)(bool on, uint32_t rx_hz);
	// Optional: the radio core gives the board, once at start, a question to ask as it keys each DMR burst: does an SFR
	// repeat right now (a channel's or the VFO's repeater role, or the hotspot's SFR mode)? While it does, the board may
	// key straight from RX, keeping the synthesizer locked for the inbound slot, at the cost of a carrier error it
	// corrects only roughly; otherwise it keys every burst its normal way. The answer is read from the state itself at
	// that moment, nothing is copied to the board, so it can't go stale. The question is a few reads of single flags,
	// safe from an interrupt. NULL = no such mode
	void (*dmr_direct_query)(bool (*sfr_repeats)(void));
	// Optional: how the board keyed DMR bursts, for the debug link's view and HIL tests: the last one straight from RX
	// (dmr_direct_query), and the bursts keyed each way since boot
	void (*dmr_keying)(hal_dmr_keying_t *k);
	// Optional, for the PA drive sweep (radio/pa_sweep.h; needs tx_drive_level). tx_drive_top: during an FM
	// transmission, the drive of the board's highest power level at its frequency (the sweep's ceiling counts from it);
	// 0 otherwise, which refuses the sweep. tx_drive_now: during an FM transmission, the PA drive at once (0: the PA
	// off, the exciter on); false otherwise or over the board's hardware limit. tx_mark: a small step of the carrier's
	// frequency, -1, 0 (none) or +1, the sweep's timing marker; NULL: the sweep runs without one. Called from the
	// debug link's task while the radio task keeps the transmission
	uint16_t (*tx_drive_top)(void);
	bool (*tx_drive_now)(uint16_t drive);
	bool (*tx_mark)(int8_t step);
	// Optional diagnostic traffic-key override (for a board's simulator/test key): fill key for alg/kid and return
	// true; false means none so the core falls back to its codeplug traffic keys. alg: P25 ALGID (0x84) or NXDN
	// cipher (3). NULL = codeplug only
	bool (*traffic_key)(uint8_t alg, uint16_t kid, uint8_t key[32]);
} hal_radio_t;

#endif
