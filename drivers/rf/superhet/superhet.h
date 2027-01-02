// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The two RF chips of a superheterodyne radio, whichever parts a board has: the main transceiver (receives at the IF,
// transmits on the channel) and the local oscillator. A chip driver that can fill a role provides the ops for it
// (bk4819_superhet_main, fd6818_superhet_lo, at1141_superhet_lo, ...); superhet_chips.h detects a radio's chips and
// binds each to its ops with the driver's device, and the board calls only these. Generic: no radio, no pin, no IF
// frequency in here.
#ifndef SUPERHET_H
#define SUPERHET_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

typedef enum { SUPERHET_TONE_NONE, SUPERHET_TONE_CTCSS, SUPERHET_TONE_DCS, SUPERHET_TONE_DCS_INV } superhet_tone_t;
typedef enum { SUPERHET_AF_MUTE, SUPERHET_AF_FM, SUPERHET_AF_DMR } superhet_af_t;

// The main transceiver. Every op is required but gpio and rx_hpf_off. States: idle, receive, transmit; the driver
// goes through idle between them as its chip needs
typedef struct {
	void (*idle)(void *chip);
	void (*rx)(void *chip);					// receive at the frequency set
	void (*to_if)(void *chip, uint32_t if_hz);		// idle, tuned to the IF
	void (*bandwidth)(void *chip, bool wide);		// analog receive: 25 kHz or 12.5 kHz
	void (*rx_tone)(void *chip, superhet_tone_t type, uint16_t value);	// Hz x 10, or the 9-bit DCS code
	void (*af)(void *chip, superhet_af_t af);
	void (*af_gain)(void *chip, uint8_t gain);		// 0..15
	// FM transmit: words written while still receiving (pa_gain 0..15, for chips with a PA gain), the tune into TX,
	// the end back to receive on the TX frequency
	void (*tx_prepare)(void *chip, superhet_tone_t type, uint16_t value, uint32_t hz, uint8_t pa_gain);
	void (*tx_tune)(void *chip, uint32_t hz);
	void (*tx_end)(void *chip);
	bool (*tail)(void *chip, bool on);			// turn-off tail on (false: none for this transmission) / off
	void (*tone)(void *chip, uint16_t hz, uint8_t gain);	// TX tone in place of the microphone; hz 0 = stop
	bool (*tone_on)(void *chip);
	void (*tone_key)(void *chip, bool down);
	void (*dtmf)(void *chip, uint16_t low_hz, uint16_t high_hz);	// low 0 = stop
	// FM transmit with the microphone off (true) or back (false): the carrier and its sub-audio stay, for a modulator
	// outside the chip (APRS AFSK on the reference oscillator). While a tone or the tail runs it is kept for their end;
	// nothing outside the TX state
	void (*mic_off)(void *chip, bool off);
	// DMR: the digital set (af_gain = the AF gain the modem hears), its end, the TX words, the per-burst tune
	void (*dmr_enter)(void *chip, uint8_t af_gain);
	void (*dmr_leave)(void *chip);
	void (*dmr_tx_prepare)(void *chip, uint8_t pa_gain);
	void (*burst)(void *chip, uint32_t hz, bool tx);
	void (*gpio)(void *chip, uint8_t pin, bool high);	// NULL: the chip's GPIOs aren't driven
	// Analog receive without the voice band's 300 Hz high-pass (off true), or with it again, for a data demodulator
	// (APRS). NULL: the chip's filter stays
	void (*rx_hpf_off)(void *chip, bool off);
} superhet_main_ops_t;

// The local oscillator
typedef struct {
	void (*tune)(void *chip, uint32_t hz);		// run at hz; the frequency is written only when it changed
	void (*off)(void *chip);			// stopped for a transmission, the frequency kept
	void (*resume)(void *chip);			// running again, not retuned
	void (*gpio)(void *chip, uint8_t pin, bool high);	// NULL: the chip's GPIOs aren't driven
} superhet_lo_ops_t;

typedef struct {
	const superhet_main_ops_t *ops;
	void *chip;
} superhet_main_t;

typedef struct {
	const superhet_lo_ops_t *ops;
	void *chip;
} superhet_lo_t;

static inline void superhet_main_gpio(const superhet_main_t *m, uint8_t pin, bool high)
{
	if (m->ops->gpio != NULL) {
		m->ops->gpio(m->chip, pin, high);
	}
}

static inline void superhet_main_rx_hpf_off(const superhet_main_t *m, bool off)
{
	if (m->ops != NULL && m->ops->rx_hpf_off != NULL) {	// no ops: the chips weren't found
		m->ops->rx_hpf_off(m->chip, off);
	}
}

static inline void superhet_lo_gpio(const superhet_lo_t *lo, uint8_t pin, bool high)
{
	if (lo->ops->gpio != NULL) {
		lo->ops->gpio(lo->chip, pin, high);
	}
}

// ---- The receive plan and whole set-ups, for chips a board drives a job at a time ----

// A band where the LO's usual side lands on a spur of the IF (from_hz 0: none)
typedef struct {
	uint32_t from_hz, to_hz;
} superhet_spur_t;

typedef struct {
	uint32_t lo_hz;
	bool lo_above;		// the LO above the signal: the IF spectrum reversed
	bool flipped;		// the spur moved the LO off its usual side
} superhet_rx_plan_t;

// Where the LO goes for receiving hz at if_hz: below (hz - IF) when that is at least split_hz, else above. Inside spur
// (NULL: none) the LO goes above instead, or below again where above would be under split_hz
static inline void superhet_rx_plan(uint32_t hz, uint32_t if_hz, uint32_t split_hz, const superhet_spur_t *spur,
				    superhet_rx_plan_t *p)
{
	bool below = hz >= if_hz && hz - if_hz >= split_hz;
	p->flipped = false;
	if (below && spur != NULL && spur->from_hz != 0 && hz >= spur->from_hz && hz <= spur->to_hz) {
		p->flipped = true;
		below = hz + if_hz < split_hz;
	}
	p->lo_hz = below ? hz - if_hz : hz + if_hz;
	p->lo_above = !below;
}

// A transceiver's whole receive set-up at its IF
typedef struct {
	uint32_t if_hz;
	superhet_tone_t tone;	// NONE on a digital channel
	uint16_t tone_value;	// Hz x 10, or the 9-bit DCS code
	bool digital;
	bool wide;		// 25 kHz
	bool inverted;		// the plan's lo_above: a DMR demodulator takes the other polarity
	uint8_t gain;		// the board's receive gain code
} superhet_rx_t;

// A transceiver's whole transmit set-up, keyed at its end
typedef struct {
	uint32_t hz;		// the channel: the band's choices
	uint32_t synth_hz;	// what the synthesizer is set to (the channel with the reference trim)
	superhet_tone_t tone;	// NONE on a digital channel
	uint16_t tone_value;
	bool digital;
	bool wide;
	uint8_t drive;		// FM: the calibrated drive level
	uint8_t cal_ctcss, cal_dcs;	// the calibrated sub-audio levels
	uint8_t mic_gain, mic_cal;	// the analog microphone's gain step and calibration
} superhet_tx_t;

static inline bool superhet_tone_dcs(superhet_tone_t type)
{
	return type == SUPERHET_TONE_DCS || type == SUPERHET_TONE_DCS_INV;
}

// The sub-audio's calibrated level for t: cal_dcs for a DCS code, else cal_ctcss
static inline uint8_t superhet_tx_level(const superhet_tx_t *t)
{
	return superhet_tone_dcs(t->tone) ? t->cal_dcs : t->cal_ctcss;
}

#endif
