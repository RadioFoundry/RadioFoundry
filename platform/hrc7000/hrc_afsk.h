// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// HR_C7000 APRS AFSK for the boards (hrc_afsk.c, hal_afsk.h, docs/spec/aprs.md 5): transmit through the modem's prompt
// FIFO, receive from its FM receive audio (fm_rx_audio.h). The board supplies the audio routing.
#ifndef HRC_AFSK_H
#define HRC_AFSK_H

#include <stdint.h>
#include <stdbool.h>
#include "config.h"
#include "hal_afsk.h"
#include "modem/hrc7000/hrc7000.h"
#include "hal_audio_tap.h"

// The audio tap for host audio (hrc_audio_tap.c): FM transmit through the APRS transmitter, receive through its listen
// path. Built with USRP and the APRS transmitter, whose routing hooks it uses
#define HRC_AUDIO_TAP		(CONFIG_NET_USRP && CONFIG_APRS_AFSK && CONFIG_DMR)
// The host audio level that gives 1.5 kHz deviation (hal_audio_tap_t.fm_tx_nominal_peak)
#define HRC_TAP_NOMINAL_PEAK	16384
// The host audio's limit: 2.5 kHz, a 12.5 kHz channel's peak deviation (a 25 kHz channel's 5 kHz is beyond full scale)
#define HRC_TAP_PEAK_MAX	(HRC_TAP_NOMINAL_PEAK * 5 / 3)

typedef struct {
	// Transmit routing: on puts the prompt FIFO on the modulator with the microphone muted, off undoes it. Refuses
	// (false) when the radio isn't transmitting FM. Task level
	bool (*tx_route)(bool on);
	// Receive routing while APRS listens: the FM audio stays on the HR_C7000's input (fm_rx_audio.h). May be NULL
	void (*listen)(bool on);
	// The APRS decoder starts or stops reading, and no other FM reader (a host stream runs listen too): the board's
	// receive set for data, such as the RF chip's voice high-pass off (docs/spec/aprs.md 5.3). May be NULL
	void (*aprs_rx)(bool on);
	// PCM amplitude per level step (level 50 is the nominal 3 kHz peak; the modulator gain differs per board)
	int16_t amp_per_level;
	// The 1200 Hz tone's amplitude over the 2200 Hz tone's, Q12 (0: the same). A board whose transmit audio rises with
	// frequency sends 2200 Hz louder; this evens the two out on the air (docs/spec/aprs.md 5.2)
	uint16_t mark_q12;
	// The tones go out on the modem's own FM transmitter (MOD1, on the reference) because the RF chip modulates only its
	// microphone: hrc_afsk_attach() opens the modem's FM limiter, and tx_route uses hrc_afsk_modem_tx()
	bool modem_tx;
	// Host FM transmit audio (HRC_AUDIO_TAP): the level, in amp_per_level steps, a 1 kHz tone at HRC_TAP_NOMINAL_PEAK
	// plays at for 1.5 kHz peak deviation, measured on the radio (the tones' levels don't predict 1 kHz). 0: no FM
	// transmit for host audio
	int16_t tap_level;
} hrc_afsk_board_t;

#if CONFIG_APRS_AFSK
// Once, from the radio init, after the modem is attached
void hrc_afsk_attach(hrc7000_t *modem, const hrc_afsk_board_t *board);

// Receive works only with CONFIG_APRS_RX and the DMR glue's system interrupt (CONFIG_DMR); otherwise rx_start is NULL
extern const hal_afsk_t hrc_afsk;
// The same where the board's FM receive audio doesn't follow the squelch (hal_afsk_t.rx_ungated)
extern const hal_afsk_t hrc_afsk_ungated;

// For a modem_tx board, the modem's half of tx_route (task level). On: the modem's FM transmitter (wide: 25 kHz) plays
// the prompt FIFO, the microphone's input zeroed in the codec's mix, ring play held on for the tones whatever the
// speaker PCM asks (hrc_audio_pcm_ring_tones). Off: ring play back to the speaker PCM's and the codec back; the board
// then puts the modem back in FM with hrc_afsk_modem_fm()
void hrc_afsk_modem_tx(bool on, bool wide);
// The modem in FM outside the tones: receiving while APRS listens (wide: 25 kHz; its FM playback off, the board's
// speaker route decides), else idle
void hrc_afsk_modem_fm(bool listen, bool wide);
#if HRC_AUDIO_TAP
// The tap a board puts in its board_t (hrc_audio_tap.c)
extern const hal_audio_tap_t hrc_audio_tap;
extern const hal_audio_tap_t hrc_audio_tap_rx;	// no FM transmit: tap_level not measured
// The host's FM transmit audio (hal_audio_tap_t.fm_tx_inject) through the APRS transmitter: pull non-NULL starts it
// (false when the radio isn't transmitting FM or the tones play), NULL stops it. Radio task. The board's tx_end stops
// it with the tones (hrc_afsk.tx_stop)
bool hrc_afsk_inject(audio_tap_pull_t pull);
#endif
#endif

#endif
