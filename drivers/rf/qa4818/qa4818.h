// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// QA4818N-class VHF/UHF transceiver: chip driver, independent of the board. The WX4818N class, on the same bus with
// another address format, has its own driver (rf/wx4818n).
//
// No data sheet was found. The register use is BK4819-like (frequency in 0x38/0x39, sub-audio in 0x07/0x08/0x51/0x52,
// noise and RSSI in 0x65/0x67) but the enables, the pages (0x7F) and the gain registers differ, so this is its own
// driver. What a register means is inferred (the only radio so far).
//
// A radio can use the chip in two roles on one 3-wire bus with separate enables: a transceiver (receives at an IF,
// transmits on the channel) and a local oscillator for it. One qa4818_t per chip; the board gives each its register
// bus (rf/rfbus/rfbus.h) and composes the superhet: superhet_rx_plan() says where the LO goes for a receive frequency,
// and the job sequences (qa4818_rx_run, qa4818_lo_run, qa4818_tx_run) set a chip up for its role in one call.
#ifndef QA4818_H
#define QA4818_H

#include <stdint.h>
#include <stdbool.h>
#include "rf/rfbus/rfbus.h"
#include "rf/superhet/superhet.h"

typedef enum { QA4818_TONE_NONE, QA4818_TONE_CTCSS, QA4818_TONE_DCS, QA4818_TONE_DCS_INV } qa4818_tone_t;

typedef struct {
	rfbus_t *bus;
	bool lo;		// a local oscillator (sub-band 0 has its own 0x1A value)
	uint8_t subband;	// last VCO sub-band written, QA4818_SUBBAND_NONE after attach
	uint16_t gpio;		// shadow of the output register 0x25 (transceivers)
	uint8_t page;		// the page page() selected last (the register tables end on page 0)
	uint16_t r49;		// a transceiver's 0x49 (qa4818_init_trx), for the job sequences' qa4818_path
	uint16_t r13, r13_digital;	// a transceiver's 0x13 on an analog and a digital channel (qa4818_if_set)
	uint8_t if_subband;	// the VCO sub-band it receives its IF in (qa4818_if_set)
} qa4818_t;

// Registers with a known use
#define QA4818_REG_RESET	0x00	// 0x8000 then 0: soft reset
#define QA4818_REG_ENABLE	0x03
#define QA4818_REG_CTCSS	0x07	// bits 12:0 tone word (Hz x 20.649), bits 15:13 which tone (0, then 1 latches)
#define QA4818_REG_DCS		0x08	// the 23-bit DCS word: bits 11:0, then bits 22:12 with bit 15 set
#define QA4818_REG_STATUS	0x0C	// bit 1: signal present
#define QA4818_REG_GPIO		0x25	// output pins (the radio's band switches)
#define QA4818_REG_FREQ_LO	0x38	// 10 Hz units, low 16 bits
#define QA4818_REG_FREQ_HI	0x39
#define QA4818_REG_DRIVE	0x40	// TX drive: band base + level (the BK4819 map's TX deviation: bit 12 on, 11:0 the amount)
#define QA4818_REG_SUBAUDIO	0x51	// sub-audio mode; low 7 bits a calibrated TX level
#define QA4818_REG_CSS_DETECT	0x52	// CTCSS detector thresholds
#define QA4818_REG_TONE_FLAGS	0x60	// tone flags (QA4818_TONE_*_HEARD; qa4818_tone_heard)
#define QA4818_CTCSS_HEARD	0x0001u	// 0x60: the CTCSS tone set is heard
#define QA4818_DCS_HEARD	0x0400u	// 0x60: the DCS code set is heard, normal polarity
#define QA4818_DCS_INV_HEARD	0x0800u	// 0x60: ... inverted. Bit 1 shows only at a carrier's start, for any code (measured)
#define QA4818_REG_TONE_GEN	0x70	// the TX tone generator: 0x8000 on, gain 14:8; 0 off
#define QA4818_REG_TONE_FREQ	0x71	// its tone: Hz x 10.32, halved (qa4818_tone_word)
#define QA4818_REG_VOICE	0x64	// voice amplitude, the VOX detector's input (BK4819 map)
#define QA4818_REG_NOISE	0x65	// bits 6:0
#define QA4818_REG_RSSI		0x67	// bits 8:0, half dB + 160 (inferred)
#define QA4818_REG_SQ		0x78	// gain code << 8 | 0xFF
#define QA4818_REG_PAGE		0x7F	// 0 or 1: which page 0x10-0x3F address

// 0x03 values
#define QA4818_ENABLE_OFF	0x0000u
#define QA4818_ENABLE_RX	0xBFF5u		// a transceiver receiving
#define QA4818_ENABLE_TX_DSP	0x0002u	// 0x03 bit 1, the transmit DSP (BK4819 map; the tone generator's source)
#define QA4818_ENABLE_LO	0xC1FEu		// a local oscillator running
#define QA4818_ENABLE_TX	0xC1FEu		// a transceiver transmitting (the same value)
// A transceiver transmitting on a digital channel: QA4818_ENABLE_TX with bit 9, the audio output's DAC (BK4819 map), on.
// That output is the baseband chip's receive input, which needs a steady DC level. Off in transmit, the DAC comes back
// in receive with an offset that takes over 100 ms to decay, and the baseband fails every frame it hears meanwhile
// (docs/spec/modem-sct.md 3)
#define QA4818_ENABLE_TX_DIGITAL	0xC3FEu

// 0x28 values (the output stage, inferred)
#define QA4818_OUT_RX		0x0005u		// a transceiver receiving
#define QA4818_OUT_LO		0x0020u		// a local oscillator feeding a receiver
#define QA4818_OUT_TX_VHF	0x0018u		// a transceiver transmitting below 200 MHz
#define QA4818_OUT_TX_UHF	0x0009u

#define QA4818_SUBBANDS		9u
#define QA4818_SUBBAND_NONE	0xFFu
#define QA4818_SUBBAND_IF	7u		// a transceiver receiving at its IF, unless the board says otherwise
// 0x13 on an analog and a digital channel, unless the board says otherwise (qa4818_if_set)
#define QA4818_R13_ANALOG	0x0396u
#define QA4818_R13_DIGITAL	0x0375u

#define QA4818_RSSI_FLOOR	0x46u		// the lowest gain code used as a threshold

// ---- Pure parts ----

// Frequency word in 10 Hz units, rounded to nearest
uint32_t qa4818_freq_word(uint32_t hz);
// The LOs' plan splits at 300 MHz (superhet_rx_plan); a local oscillator's VCO sub-band for its plan: 0 below the
// signal, else 2 from 160 MHz up, 3 under
#define QA4818_PLAN_SPLIT_HZ	300000000u
uint8_t qa4818_lo_subband(uint32_t lo_hz, bool above);
// The transceiver's VCO sub-band for transmitting on hz
uint8_t qa4818_tx_subband(uint32_t hz);
// CTCSS detector thresholds (0x52) for a tone in Hz x 10: per tone of the standard set, a catch-all otherwise
uint16_t qa4818_ctcss_detect(uint16_t hz_x10);
// The drive register (0x40) for transmitting on hz at drive level drive; wide: 25 kHz (one step less, which doubles
// the deviation: measured)
uint16_t qa4818_drive_word(uint32_t hz, bool wide, uint8_t drive);
// RSSI register reading to dBm (half dB + 160, inferred)
int16_t qa4818_rssi_dbm(uint16_t raw);
// A drive word (0x40) from a band base and a level: base | (level << 1) & 0xFF, one step (0x100) less for 25 kHz and
// one more when level << 1 carries
uint16_t qa4818_drive_raw(uint16_t base, uint8_t level, bool wide);
// The tone generator's word (0x71) for hz: Hz x 10.32, truncated, halved
uint16_t qa4818_tone_word(uint16_t hz);

// Whether the status's tone flags show the receive tone set (true for none)
bool qa4818_tone_heard(qa4818_tone_t type, uint16_t flags);
// The DCS polarity this decoder flags for a code sent as type. An LO above the signal (inverted) reverses the IF
// spectrum, so the decoder flags every code with the other polarity (measured: 023N flagged as 023I at VHF, where the
// LO is above; as 023N at UHF)
static inline qa4818_tone_t qa4818_tone_heard_as(qa4818_tone_t type, bool inverted)
{
	if (!inverted)
		return type;
	return type == QA4818_TONE_DCS ? QA4818_TONE_DCS_INV : type == QA4818_TONE_DCS_INV ? QA4818_TONE_DCS : type;
}
// The drive (0x40) while the tone generator sends on hz: fixed levels by band
uint16_t qa4818_tone_drive_word(uint32_t hz, bool wide);
// The drive (0x40) while the audio input pin sends on hz (DTMF): the band's base and a calibrated level
// (the caller's, from the calibration, by band)
uint16_t qa4818_line_drive_word(uint32_t hz, bool wide, uint8_t level);

// ---- Register sequences ----

// Whether a QA4818N answers on bus (an rfbus_3w_attach bus): 0x7F = 0, then up to tries times read 0x00 (0x7813 for
// this chip) and wait 1 ms. A board with more than one RF chip type probes this first
#define QA4818_ID		0x7813u
bool qa4818_probe(rfbus_t *bus, unsigned tries);
void qa4818_attach(qa4818_t *c, rfbus_t *bus, bool lo);
// Power-on init: reset, constants, VCO calibration at 435.125 MHz (with two 20 ms waits), off
void qa4818_init_lo(qa4818_t *c);
// gpio: the output register's initial value. r49: the radio's 0x49 value (models differ)
void qa4818_init_trx(qa4818_t *c, uint16_t gpio, uint16_t r49);
// A transceiver's IF values from the next set-up on, for a radio whose receiver needs others than the defaults above
void qa4818_if_set(qa4818_t *c, uint8_t if_subband, uint16_t r13, uint16_t r13_digital);

void qa4818_enable(qa4818_t *c, uint16_t value);
// 0x47, the AF output (BK4819 map; inferred): bits 11:8 what goes out, 1 the voice audio, 3 the tone generator (a
// beep), 8 the demodulator for a DMR baseband; bit 13 inverts it. DMR receive inverts where the LO is above the signal
// and the IF spectrum is reversed (superhet_rx_plan_t lo_above), so the baseband hears one polarity on both bands
#define QA4818_AF_VOICE		0x6140u
#define QA4818_AF_DMR		0x4840u
#define QA4818_AF_INVERT	0x2000u
#define QA4818_AF_BEEP		0x6341u	// bit 0: the TX audio filters bypassed, so their high-pass leaves low tones
#define QA4818_AF_SILENT	0x6041u	// QA4818_AF_BEEP with nothing out (bits 11:8 clear): the tone runs unheard
// A transceiver's receiver on (its front-end constants, the AF output for a digital or analog channel, inverted with
// the IF spectrum, then QA4818_ENABLE_RX); its transmitter on (QA4818_ENABLE_TX)
void qa4818_rx_on(qa4818_t *c, bool digital, bool inverted);
// The receive AF output word (0x47) qa4818_rx_on writes
uint16_t qa4818_af_rx(bool digital, bool inverted);
// In receive: a beep tone of hz from the tone generator to the AF output instead of the receiver, at tone gain 0..127;
// hz 0 puts back af (qa4818_af_rx) and stops the generator
void qa4818_beep(qa4818_t *c, uint16_t hz, uint8_t gain, uint16_t af);
// 0x47 alone: what the AF output carries (QA4818_AF_*)
void qa4818_af_out(qa4818_t *c, uint16_t af);
// digital: a digital channel's transmission, the AF DAC kept on (QA4818_ENABLE_TX_DIGITAL)
void qa4818_tx_on(qa4818_t *c, bool digital);
// A local oscillator on (through off)
void qa4818_lo_on(qa4818_t *c);
void qa4818_out(qa4818_t *c, uint16_t value);			// 0x28
// Sub-band (skipped when unchanged) then frequency
void qa4818_tune(qa4818_t *c, uint8_t subband, uint32_t hz);
// Output register: bits in mask take val's; written when it changes
void qa4818_gpio(qa4818_t *c, uint16_t mask, uint16_t val);
// Bench access to one register on page pg (0 or 1): writes val when write, then returns the register as read back.
// The page the driver selected last is restored. The caller holds the bus lock
uint16_t qa4818_reg(qa4818_t *c, uint8_t pg, uint8_t reg, uint16_t val, bool write);

// The FM (analog) or DMR (digital) path of a transceiver, receive or transmit (both write it): mixer and filter
// constants, and for FM the 12.5 / 25 kHz choice (0x73; wide: 25 kHz)
void qa4818_path(qa4818_t *c, bool tx, bool digital, bool wide, uint16_t r49);
// The receive-only part, after qa4818_path(); then the gain code (0x4F, 0x78)
void qa4818_rx_setup(qa4818_t *c, bool digital, bool wide);
void qa4818_gain(qa4818_t *c, uint8_t code);
// Receive sub-audio: value is Hz x 10 (CTCSS) or the code (DCS)
void qa4818_rx_tone(qa4818_t *c, qa4818_tone_t type, uint16_t value);
// FM transmit, after qa4818_path(tx): the TX constants and output stage for hz, then the tone (cal_ctcss / cal_dcs: the
// calibrated 0x51 levels, low 7 bits), then the voice audio constants, the drive (0x40) and its 0x51 level (level:
// cal_ctcss or cal_dcs as the tone is). Keyed by qa4818_tx_on()
void qa4818_fm_tx(qa4818_t *c, uint32_t hz);
// DMR transmit, after qa4818_path(tx, digital): the output stage for hz, the digital TX constants, sub-audio off and
// drive word 0 (the baseband modulates; the board switches its PA per burst). Keyed by qa4818_tx_on() for the call
void qa4818_dmr_tx(qa4818_t *c, uint32_t hz);
void qa4818_tx_tone(qa4818_t *c, qa4818_tone_t type, uint16_t value, uint8_t cal_ctcss, uint8_t cal_dcs);
void qa4818_tx_drive(qa4818_t *c, uint32_t hz, bool wide, uint8_t drive, uint8_t level);
// The analog microphone's level, after qa4818_fm_tx(): 0x18 = 0x125 | gain << 11 and page 1 0x17 = 0x200 | cal << 3.
// gain is a code 0..15 (its levels don't rise in code order), cal 0..0x3F the microphone AGC's target: a high one
// brings every code to the same level. Digital transmit has fixed values (qa4818_dmr_tx)
#define QA4818_MIC_GAIN_DEFAULT	4u
void qa4818_mic_level(qa4818_t *c, uint8_t gain, uint8_t cal);
// Drive off (0x40 = 0, 0x51 level 0), at the end of a transmission
void qa4818_tx_drive_off(qa4818_t *c);

// ---- FM TX tones, in place of the microphone (the board mutes the microphone itself) ----
// The modulator's audio for a tone, during FM TX: page 1 0x19, for the audio input pin (line) 0x18 and page 1 0x17 bit
// 0 as well, the drive r40, page 1 0x1B = 5 (the tone path, inferred). The set-up before a 1750 Hz burst (line false)
// or DTMF synthesized on an MCU pin (line true)
void qa4818_tx_aux(qa4818_t *c, bool line, uint16_t r40);
// The audio input pin as qa4818_tx_aux(true) sets it, with the digital path's page 1 0x1B (0x07FF): the transmit
// high-pass moves from about 250 Hz down to about 100 Hz and the signal inverts in the band (measured off air), for a
// modem's baseband on the pin
void qa4818_tx_line_digital(qa4818_t *c, uint16_t r40);
// After qa4818_tx_aux(false): the tone generator on at hz (0x71, then 0x70)
void qa4818_tone_start(qa4818_t *c, uint16_t hz);
// The tone generator on (the tone set last) or off, the rest unchanged: keying a tone
void qa4818_tone_gen(qa4818_t *c, bool on);
// The microphone again after either: page 1 0x1B = 4, the microphone's level (qa4818_mic_level), the tone generator
// off, the voice drive r40 and its 0x51 level
void qa4818_tx_mic(qa4818_t *c, uint16_t r40, uint8_t level, uint8_t gain, uint8_t cal);

// ---- Jobs: a role's whole set-up in one call ----
// A transceiver receiving: tune to the IF, the path, the receive part, the tone generator off, sub-audio, gain, output
// stage, receiver on
void qa4818_rx_run(qa4818_t *c, const superhet_rx_t *r);
// A local oscillator running at hz on VCO sub-band subband (qa4818_lo_subband for a receive plan)
void qa4818_lo_run(qa4818_t *c, uint8_t subband, uint32_t hz);
// A transceiver keyed: FM (the path, TX constants, microphone level, sub-audio, the voice drive by t->drive and the
// tone's calibrated level) or DMR (the digital path, drive 0: the baseband modulates)
void qa4818_tx_run(qa4818_t *c, const superhet_tx_t *t);

typedef struct {
	bool signal;		// 0x0C bit 1
	uint8_t noise;		// 0x65 bits 6:0
	uint16_t rssi;		// 0x67 bits 8:0
	uint16_t tone_flags;	// 0x60
} qa4818_status_t;

// Noise for the core's squelch (hal_radio_t status, larger = more noise): 0x65 bits 6:0 plus an offset. Without a
// signal the raw value reads 48-50 (measured on a radio, 145.5 MHz), inside the core's levels (open below 64, loosest,
// down to 40), so every level opened on noise. The offset puts the floor above the loosest level, as for the FD6818
// (fd6818.h)
#define QA4818_NOISE_OFFSET	25u
static inline uint8_t qa4818_noise(uint8_t raw)
{
	return (uint8_t)((raw & 0x7Fu) + QA4818_NOISE_OFFSET);
}

void qa4818_status(qa4818_t *c, qa4818_status_t *st);
// The signal flag and RSSI alone (two reads), for a check between status polls
void qa4818_carrier(qa4818_t *c, bool *signal, uint16_t *rssi);
// The microphone's amplitude (0x64), with the chip transmitting or receiving and its microphone ADC on
uint16_t qa4818_voice(qa4818_t *c);

#endif
