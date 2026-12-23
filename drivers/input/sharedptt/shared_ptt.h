// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// PTT on a pin the programming cable's serial line shares (docs/spec/hardware-dm32.md 6.2). Every 0 bit the host sends
// pulls the pin low, so a pin read low while bytes are arriving is serial data, not a press. A real press holds the line
// low, which the UART sees as a break, never as a good byte. A low pin counts as pressed only once no good byte has
// arrived for SHARED_PTT_QUIET_MS, and it has read low (and not gated) for SHARED_PTT_HOLD_MS. The hold is time, not
// scans: a key scan that ran late catches up with scans back to back, and two of them in the same millisecond can land
// on the low bits of a host byte that starts a burst after a quiet gap, before the UART has reported it (seen during
// PPP, hardware-dm32.md 6.2). The hold also counts only quiet time: a held key grounds the line, so after its break and
// bounce the UART receives nothing more. Noise on the line (a square too slow for the UART's baud rate, in step with
// the key scan) reads low on scan after scan with flagged characters and no good byte, so each flagged character starts
// the hold over: noise never presses, and a bouncing key presses once its contact has settled (issue #877).
//
// The radio's own transmission can get into the cable (a coiled cable near the antenna): the line then reads low and
// the UART receives garbage, flagged characters, none of them good. Gated as above, that is a press, and a press keeps
// the radio transmitting: a latch that held a radio keyed for a minute with nothing touched. So, while the radio
// transmits, no new press starts on the line (one held when it keyed stays held). And a held press ends, keyed or
// not, at a good byte or at a flagged character after its own break and bounce: a finger on the key grounds the line,
// and a grounded line receives nothing. A good byte that ends a held press while the radio transmits is the radio's
// own RF as well. The press then counts as released until the pin reads high, so the radio neither keys again into its
// own RF nor reads the line as latched. A character therefore means the key is up and the line is picking up noise or
// data. After noise the pin counts as released until it reads high.
// RF that holds a released line steadily low, with no character, still reads as held: the TX time-out ends that.
//
// The radio's own sound reaches the line as well: on a hand mic the speaker and the PTT line share a ground, and the
// start tone after a press made characters and high reads that ended each press as noise before the radio keyed
// (issue #1764); measured, the line read high for 100 ms and more while the tone played with the key held. So while
// the board reports its own sound playing (shared_ptt_line_t.sound), and SHARED_PTT_SOUND_TAIL_MS after, a held press
// stays held whatever the line does, and the key is judged once the sound is over. Only a held press: noise never
// starts one, sound or not. A release during the sound counts when it ends; the sounds of a press are short (a start
// tone, a talk permit). Received audio is not the radio's own sound: a press refused on a busy channel would stay held
// after its release until the call ended.
//
// The line can also latch low: the radio starting to send while the host still sends clamps it until a power cycle, and
// a chip reset doesn't release it (docs/spec/gotchas.md 16.5). It reads just like a held key, but it starts differently:
// a key goes down on a line that has idled high, a latch at the end of the traffic. So a new press needs the pin to
// have idled high since start-up and to have read high since the last exchange (a good byte and a send of the radio's
// own, both after the last high read), and not to have gone low right after the radio's own serial send. A good byte
// alone doesn't count: a key's bounce as it closes can frame one (a short low pulse is a start bit followed by ones),
// and a hand mic can send one as its key goes down. Taken for a latch, such a press never keyed the radio and flashed
// the stuck LEDs 2 s later (hardware-db25d.md 3.3). A line that stays low that way is stuck (shared_ptt_stuck): no
// press, until the pin reads high. A key held from power-on reads the same way, and counts once it has been released.
//
// Idled high since start-up is the arm of drivers/input/plugptt (PLUG_PTT_ARM_MS high, after PLUG_PTT_SETTLE_MS): the
// line is often on a connector, and with a cable or a mic in it can read high while the pads and what is plugged in
// come up, then rest low. A press is a fall from idle high, never a level found at start-up (docs/spec/gotchas.md
// 16.3).
#ifndef SHARED_PTT_H
#define SHARED_PTT_H

#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>

#include "input/plugptt/plug_ptt.h"

// Longer than the gap between the debug link's requests while a host polls, short against a press
#define SHARED_PTT_QUIET_MS	50u
// Longer than a host byte (87 us at 115200) plus a late scan's catch-up, short against a press
#define SHARED_PTT_HOLD_MS	20u
// For this long after a press is reported, flagged characters still count as its own (the break and the key's bounce)
#define SHARED_PTT_SETTLE_MS	50u
// A low read this soon after the radio's own serial send may be the clamp: longer than a key scan plus the clamp's few ms
#define SHARED_PTT_TX_GUARD_MS	20u
// Low this long without being able to count as a press: the line is stuck. Longer than a key held across a power-on
#define SHARED_PTT_STUCK_MS	2000u
// The radio's own sound (shared_ptt_line_t.sound) and this long after it: a held press stays held, whatever the pin
// reads. The amplifier's switch-off and the last of the audio still in its buffers come after the sound ends
#define SHARED_PTT_SOUND_TAIL_MS	100u

// What the serial line has received, and whether the radio transmits, as of the scan
typedef struct {
	bool rx_seen;		// a good byte has ever arrived
	uint32_t rx_ms;		// when the last one did (the same millisecond clock as now_ms, wrapping)
	uint32_t flagged;	// characters the UART flagged (break, framing, parity, overrun), a running count
	bool keyed;		// the radio is transmitting
	bool tx_seen;		// the radio has sent on the line
	uint32_t tx_ms;		// when it last did (same clock): now while a send is under way
	// The speaker plays the radio's own sound (a beep, a sidetone), never received audio. On a hand mic in the jack
	// the speaker and the PTT line share a ground, so the sound reaches the line: characters, and high reads with the
	// key held (issue #1764). A board that can't tell leaves it false
	bool sound;
} shared_ptt_line_t;

enum { SHARED_PTT_UP, SHARED_PTT_LOW, SHARED_PTT_PRESSED, SHARED_PTT_NOISE };

typedef struct {
	plug_ptt_t arm;		// armed: the pin has idled high since start-up
	uint32_t ignored;	// scans with the pin low inside the quiet time, while the radio transmitted, or with a flagged
				// character during the hold (diagnostics)
	uint32_t low_ms;	// LOW: when the pin was first read low outside the quiet time, or the last flagged character
				// since; PRESSED: when it was reported
	uint32_t high_rx_ms;	// the line's rx_ms at the last scan that read the pin high
	uint32_t high_tx_ms;	// the line's tx_ms at the same scan
	uint32_t stuck_ms;	// when the pin was first read low unable to count as a press (stuck_timing)
	uint16_t flagged;	// the line's flagged count (its low half) as of low_ms in LOW; at the press, moved on while it
				// settles
	uint8_t state;		// UP; LOW (held, not yet SHARED_PTT_HOLD_MS); PRESSED; NOISE (a held press ended by noise:
				// released until the pin reads high)
	uint8_t noise_releases;	// held presses ended by a flagged character, up to 255 (diagnostics)
	uint32_t sound_ms;	// when the line last reported the radio's own sound (sound_seen)
	uint32_t sound_kept;	// scans a held press stayed held through the sound's characters or highs (diagnostics)
	bool high_rx_seen;	// the line's rx_seen at the last scan that read the pin high
	bool high_tx_seen;	// the line's tx_seen at the same scan
	bool after_send;	// went low right after the radio's own serial send: no press until it reads high
	bool stuck_timing;	// stuck_ms is running
	bool sound_seen;	// sound_ms is set
} shared_ptt_t;

// pin_low: the PTT pin as read now
bool shared_ptt_pressed(shared_ptt_t *s, bool pin_low, const shared_ptt_line_t *line, uint32_t now_ms);
// The line has stayed low for SHARED_PTT_STUCK_MS without being able to count as a press, as of the last scan
bool shared_ptt_stuck(const shared_ptt_t *s, uint32_t now_ms);

// What the gate saw, for an accessory that misbehaves on the line (a hand mic that keys and drops, issue #1764). The
// debug link and such an accessory share the jack, so the log can't be watched live: it keeps the first
// SHARED_PTT_LOG_N changes after start-up, and its counters run on, to be read once the cable is back in. A change is
// any of the pin, the gate's report and state or the radio keying, and, with the pin low, a good byte, a flagged
// character or a send of the radio's own. Traffic on a high line (the debug link reading the log) is no event: it shows
// on the next one. It costs about 600 bytes of RAM: a board keeps one only in a CONFIG_BENCH_DIAG build
#define SHARED_PTT_LOG_N	64u

enum {
	SHARED_PTT_EV_LOW = 0x01u,	// the pin read low
	SHARED_PTT_EV_PRESSED = 0x02u,	// the gate reported a press
	SHARED_PTT_EV_KEYED = 0x04u,	// the radio transmitted
	SHARED_PTT_EV_STATE = 0x18u,	// the gate's state (SHARED_PTT_UP ... SHARED_PTT_NOISE) << 3
	SHARED_PTT_EV_AFTER_SEND = 0x20u,
	SHARED_PTT_EV_STUCK = 0x40u,	// stuck_timing
	SHARED_PTT_EV_ARMED = 0x80u,	// the pin has idled high since start-up
};

typedef struct {
	uint32_t ms;		// the scan's clock
	uint8_t bits;		// SHARED_PTT_EV_*
	uint8_t flagged;	// flagged characters since the event before, up to 255
	uint8_t rx;		// 1: a good byte arrived since the event before
	uint8_t tx;		// 1: the radio sent since the event before; 2: the radio's own sound plays (added to it)
} shared_ptt_ev_t;

typedef struct {
	shared_ptt_ev_t ev[SHARED_PTT_LOG_N];
	uint8_t n;
	bool started;
	uint8_t last_bits;
	uint32_t last_flagged, last_rx_ms, last_tx_ms;	// the line as of the last event
	bool last_rx_seen, last_tx_seen;
	// From start-up, whether the log is full or not
	uint32_t scans_low;	// scans with the pin low
	uint32_t pin_falls;	// high to low between scans
	uint32_t presses;	// reports that went from released to pressed
	uint32_t flag_ends;	// held presses ended by a flagged character (the gate's NOISE state), "nr"
	uint32_t data_ends;	// held presses ended by a good byte while the radio transmitted (NOISE too), "dr"
	uint32_t stuck;		// times the line was low unable to count as a press (stuck timing started)
	uint32_t after_send;	// lows taken as the radio's own send (after_send set)
	uint32_t data_lows;	// scans with the pin low inside the quiet time after a good byte
	uint32_t keyed_lows;	// scans with the pin low while the radio transmitted, no press held
	uint32_t sound_scans;	// scans with the radio's own sound
	// A held press as its sound ends: how long the line stays high after (what SHARED_PTT_SOUND_TAIL_MS must cover)
	uint32_t snd_off_ms;	// the first scan without the sound, a press held (snd_off_timing)
	uint32_t tail_max_ms;	// the longest time from there to the first low read, the press still held
	uint32_t tail_ends;	// presses that ended with the line still high after their sound
	uint32_t tails;		// sounds that ended under a held press
	bool snd_off_timing;
	bool last_sound;
} shared_ptt_log_t;

// After shared_ptt_pressed on the same scan, with its arguments and its result
void shared_ptt_log(shared_ptt_log_t *l, const shared_ptt_t *s, bool pin_low, const shared_ptt_line_t *line,
		    bool pressed, uint32_t now_ms);
// Text line i of the log for the debug link: 0 the counters, 1 the sound tails, then the events three a line, times in ms
// from the first event. False past the end
bool shared_ptt_log_line(const shared_ptt_log_t *l, uint8_t i, char *buf, size_t len);

#endif
