// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// FD6818 family (fd6818_io.h): transceiver and local oscillator jobs, for a board that composes its superhet itself.
// Independent of the board. The parts marked QA4818N are the 0x7813 part; the WX4818N class, on the same bus with
// another address format and register set, has its own driver (rf/wx4818n).
//
// A radio can use the chip in two roles on one 3-wire bus with separate enables: a transceiver (receives at an IF,
// transmits on the channel) and a local oscillator for it. One fd6818_job_t per chip; the board gives each its register
// bus (rf/rfbus/rfbus.h) and composes the superhet: superhet_rx_plan() says where the LO goes for a receive frequency,
// and the job sequences (fd6818_job_rx_run, fd6818_job_lo_run, fd6818_job_tx_run) set a chip up for its role in one call.
#ifndef FD6818_JOB_H
#define FD6818_JOB_H

#include <stdint.h>
#include <stdbool.h>
#include "rf/fd6818/fd6818_io.h"
#include "rf/superhet/superhet.h"

typedef struct {
	fd6818_io_t io;
	bool lo;		// a local oscillator (sub-band 0 has its own 0x1A value)
	uint8_t subband;	// last VCO sub-band written, FD6818_JOB_SUBBAND_NONE after attach
	uint16_t gpio;		// shadow of the output register 0x25 (transceivers)
	uint16_t r49;		// a transceiver's 0x49 (fd6818_job_init_trx), for the job sequences' fd6818_job_path
	uint16_t r13, r13_digital;	// a transceiver's 0x13 on an analog and a digital channel (fd6818_job_if_set)
	uint8_t if_subband;	// the VCO sub-band it receives its IF in (fd6818_job_if_set)
} fd6818_job_t;

// 0x03 values
#define FD6818_JOB_STATE_RX	0xBFF5u		// a transceiver receiving: the receive state with the microphone ADC
#define FD6818_JOB_STATE_LO	0xC1FEu		// a local oscillator running
#define FD6818_JOB_STATE_TX	0xC1FEu		// a transceiver transmitting (the same value)
// A transceiver transmitting on a digital channel: FD6818_JOB_STATE_TX with bit 9, the audio output's DAC (BK4819 map),
// on. That output is the baseband chip's receive input, which needs a steady DC level. Off in transmit, the DAC comes
// back in receive with an offset that takes over 100 ms to decay, and the baseband fails every frame it hears meanwhile
// (docs/spec/modem-sct.md 3)
#define FD6818_JOB_STATE_TX_DIGITAL	0xC3FEu

// 0x28 values (the PA driver and PA gain fields)
#define FD6818_JOB_OUT_RX	0x0005u		// a transceiver receiving
#define FD6818_JOB_OUT_LO	0x0020u		// a local oscillator feeding a receiver
#define FD6818_JOB_OUT_TX_VHF	0x0018u		// a transceiver transmitting below 200 MHz
#define FD6818_JOB_OUT_TX_UHF	0x0009u

#define FD6818_JOB_SUBBAND_NONE	0xFFu
#define FD6818_JOB_SUBBAND_IF	7u		// a transceiver receiving at its IF, unless the board says otherwise
// 0x13 on an analog and a digital channel, unless the board says otherwise (fd6818_job_if_set)
#define FD6818_JOB_R13_ANALOG	0x0396u
#define FD6818_JOB_R13_DIGITAL	0x0375u

#define FD6818_JOB_RSSI_FLOOR	0x46u		// the lowest gain code used as a threshold

// ---- Pure parts ----

// Frequency word in 10 Hz units, rounded to nearest
uint32_t fd6818_job_freq_word(uint32_t hz);
// The LOs' plan splits at 300 MHz (superhet_rx_plan); a local oscillator's VCO sub-band for its plan: 0 below the
// signal, else 2 from 160 MHz up, 3 under
#define FD6818_JOB_PLAN_SPLIT_HZ	300000000u
uint8_t fd6818_job_lo_subband(uint32_t lo_hz, bool above);
// The transceiver's VCO sub-band for transmitting on hz
uint8_t fd6818_job_tx_subband(uint32_t hz);
// CTCSS detector thresholds (0x52) for a tone in Hz x 10: per tone of the standard set, a catch-all otherwise
uint16_t fd6818_job_ctcss_detect(uint16_t hz_x10);
// The drive register (0x40) for transmitting on hz at drive level drive; wide: 25 kHz (one step less, which doubles
// the deviation: measured)
uint16_t fd6818_job_drive_word(uint32_t hz, bool wide, uint8_t drive);
// A drive word (0x40) from a band base and a level: base | (level << 1) & 0xFF, one step (0x100) less for 25 kHz and
// one more when level << 1 carries
uint16_t fd6818_job_drive_raw(uint16_t base, uint8_t level, bool wide);
// The tone generator's word (0x71) for hz: Hz x 10.32, truncated, halved
uint16_t fd6818_job_tone_word(uint16_t hz);

// Whether the status's tone flags show the receive tone set (true for none)
bool fd6818_job_tone_heard(fd6818_tone_t type, uint16_t flags);
// The DCS polarity this decoder flags for a code sent as type. An LO above the signal (inverted) reverses the IF
// spectrum, so the decoder flags every code with the other polarity (measured: 023N flagged as 023I at VHF, where the
// LO is above; as 023N at UHF)
static inline fd6818_tone_t fd6818_job_tone_heard_as(fd6818_tone_t type, bool inverted)
{
	if (!inverted)
		return type;
	return type == FD6818_TONE_DCS ? FD6818_TONE_DCS_INV : type == FD6818_TONE_DCS_INV ? FD6818_TONE_DCS : type;
}
// The drive (0x40) for a tone or audio input pin on hz: the band's base and the board's level
uint16_t fd6818_job_line_drive_word(uint32_t hz, bool wide, uint8_t level);

// ---- Register sequences ----

// Whether a QA4818N answers on bus (an rfbus_3w_attach bus): 0x7F = 0, then up to tries times read 0x00 (0x7813 for
// this chip) and wait 1 ms. A board with more than one RF chip type probes this first
bool fd6818_job_probe(rfbus_t *bus, unsigned tries);
void fd6818_job_attach(fd6818_job_t *c, rfbus_t *bus, bool lo);
// Power-on init: reset, constants, VCO calibration at 435.125 MHz (with two 20 ms waits), off
void fd6818_job_init_lo(fd6818_job_t *c);
// gpio: the output register's initial value. r49: the radio's 0x49 value (models differ)
void fd6818_job_init_trx(fd6818_job_t *c, uint16_t gpio, uint16_t r49);
// A transceiver's IF values from the next set-up on, for a radio whose receiver needs others than the defaults above
void fd6818_job_if_set(fd6818_job_t *c, uint8_t if_subband, uint16_t r13, uint16_t r13_digital);

void fd6818_job_enable(fd6818_job_t *c, uint16_t value);
// 0x47, the AF output: bits 11:8 what goes out, 1 the voice audio, 3 the tone generator (a
// beep), 8 the demodulator for a DMR baseband; bit 13 inverts it. DMR receive inverts where the LO is above the signal
// and the IF spectrum is reversed (superhet_rx_plan_t lo_above), so the baseband hears one polarity on both bands
#define FD6818_JOB_AF_VOICE		0x6140u
#define FD6818_JOB_AF_DMR		0x4840u
#define FD6818_JOB_AF_INVERT	0x2000u
#define FD6818_JOB_AF_BEEP		0x6341u	// bit 0: the TX audio filters bypassed, so their high-pass leaves low tones
#define FD6818_JOB_AF_SILENT	0x6041u	// FD6818_JOB_AF_BEEP with nothing out (bits 11:8 clear): the tone runs unheard
// A transceiver's receiver on (its front-end constants, the AF output for a digital or analog channel, inverted with
// the IF spectrum, then FD6818_JOB_STATE_RX); its transmitter on (FD6818_JOB_STATE_TX)
void fd6818_job_rx_on(fd6818_job_t *c, bool digital, bool inverted);
// The receive AF output word (0x47) fd6818_job_rx_on writes
uint16_t fd6818_job_af_rx(bool digital, bool inverted);
// In receive: a beep tone of hz from the tone generator to the AF output instead of the receiver, at tone gain 0..127;
// hz 0 puts back af (fd6818_job_af_rx) and stops the generator
void fd6818_job_beep(fd6818_job_t *c, uint16_t hz, uint8_t gain, uint16_t af);
// 0x47 alone: what the AF output carries (FD6818_JOB_AF_*)
void fd6818_job_af_out(fd6818_job_t *c, uint16_t af);
// digital: a digital channel's transmission, the AF DAC kept on (FD6818_JOB_STATE_TX_DIGITAL)
void fd6818_job_tx_on(fd6818_job_t *c, bool digital);
// A local oscillator on (through off)
void fd6818_job_lo_on(fd6818_job_t *c);
void fd6818_job_out(fd6818_job_t *c, uint16_t value);			// 0x28
// Sub-band (skipped when unchanged) then frequency
void fd6818_job_tune(fd6818_job_t *c, uint8_t subband, uint32_t hz);
// Output register: bits in mask take val's; written when it changes
void fd6818_job_gpio(fd6818_job_t *c, uint16_t mask, uint16_t val);
// Bench access to one register on page pg (0 or 1): writes val when write, then returns the register as read back.
// The page the driver selected last is restored. The caller holds the bus lock
uint16_t fd6818_job_reg(fd6818_job_t *c, uint8_t pg, uint8_t reg, uint16_t val, bool write);

// The FM (analog) or DMR (digital) path of a transceiver, receive or transmit (both write it): mixer and filter
// constants, and for FM the 12.5 / 25 kHz choice (0x73; wide: 25 kHz)
void fd6818_job_path(fd6818_job_t *c, bool tx, bool digital, bool wide, uint16_t r49);
// The receive-only part, after fd6818_job_path(); then the gain code (0x4F, 0x78)
void fd6818_job_rx_setup(fd6818_job_t *c, bool digital, bool wide);
void fd6818_job_gain(fd6818_job_t *c, uint8_t code);
// Receive sub-audio: value is Hz x 10 (CTCSS) or the code (DCS)
void fd6818_job_rx_tone(fd6818_job_t *c, fd6818_tone_t type, uint16_t value);
// FM transmit, after fd6818_job_path(tx): the TX constants and output stage for hz, then the tone (cal_ctcss / cal_dcs: the
// calibrated 0x51 levels, low 7 bits), then the voice audio constants, the drive (0x40) and its 0x51 level (level:
// cal_ctcss or cal_dcs as the tone is). Keyed by fd6818_job_tx_on()
void fd6818_job_fm_tx(fd6818_job_t *c, uint32_t hz);
// DMR transmit, after fd6818_job_path(tx, digital): the output stage for hz, the digital TX constants, sub-audio off and
// drive word 0 (the baseband modulates; the board switches its PA per burst). Keyed by fd6818_job_tx_on() for the call
void fd6818_job_dmr_tx(fd6818_job_t *c, uint32_t hz);
void fd6818_job_tx_tone(fd6818_job_t *c, fd6818_tone_t type, uint16_t value, uint8_t cal_ctcss, uint8_t cal_dcs);
void fd6818_job_tx_drive(fd6818_job_t *c, uint32_t hz, bool wide, uint8_t drive, uint8_t level);
// The analog microphone's level, after fd6818_job_fm_tx(): 0x18 = 0x125 | gain << 11 and page 1 0x17 = 0x200 | cal << 3.
// gain is a code 0..15 (its levels don't rise in code order), cal 0..0x3F the microphone AGC's target: a high one
// brings every code to the same level. Digital transmit has fixed values (fd6818_job_dmr_tx)
#define FD6818_JOB_MIC_GAIN_DEFAULT	4u
void fd6818_job_mic_level(fd6818_job_t *c, uint8_t gain, uint8_t cal);
// Drive off (0x40 = 0, 0x51 level 0), at the end of a transmission
void fd6818_job_tx_drive_off(fd6818_job_t *c);

// ---- FM TX tones, in place of the microphone (the board mutes the microphone itself) ----
// The modulator's audio for a tone, during FM TX: page 1 0x19, for the audio input pin (line) 0x18 and page 1 0x17 bit
// 0 as well, the drive r40, page 1 0x1B = 5 (the TX pre-emphasis bypassed as well). The set-up before a 1750 Hz burst (line false)
// or DTMF synthesized on an MCU pin (line true)
void fd6818_job_tx_aux(fd6818_job_t *c, bool line, uint16_t r40);
// The audio input pin as fd6818_job_tx_aux(true) sets it, with the digital path's page 1 0x1B (0x07FF): the transmit
// high-pass moves from about 250 Hz down to about 100 Hz and the signal inverts in the band (measured off air), for a
// modem's baseband on the pin
void fd6818_job_tx_line_digital(fd6818_job_t *c, uint16_t r40);
// After fd6818_job_tx_aux(false): the tone generator on at hz (0x71, then 0x70)
void fd6818_job_tone_start(fd6818_job_t *c, uint16_t hz);
// The tone generator on (the tone set last) or off, the rest unchanged: keying a tone
void fd6818_job_tone_gen(fd6818_job_t *c, bool on);
// The microphone again after either: page 1 0x1B = 4, the microphone's level (fd6818_job_mic_level), the tone generator
// off, the voice drive r40 and its 0x51 level
void fd6818_job_tx_mic(fd6818_job_t *c, uint16_t r40, uint8_t level, uint8_t gain, uint8_t cal);

// ---- Jobs: a role's whole set-up in one call ----
// A transceiver receiving: tune to the IF, the path, the receive part, the tone generator off, sub-audio, gain, output
// stage, receiver on
void fd6818_job_rx_run(fd6818_job_t *c, const superhet_rx_t *r);
// A local oscillator running at hz on VCO sub-band subband (fd6818_job_lo_subband for a receive plan)
void fd6818_job_lo_run(fd6818_job_t *c, uint8_t subband, uint32_t hz);
// A transceiver keyed: FM (the path, TX constants, microphone level, sub-audio, the voice drive by t->drive and the
// tone's calibrated level) or DMR (the digital path, drive 0: the baseband modulates)
void fd6818_job_tx_run(fd6818_job_t *c, const superhet_tx_t *t);

typedef struct {
	bool signal;		// 0x0C bit 1
	uint8_t noise;		// 0x65 bits 6:0
	uint16_t rssi;		// 0x67 bits 8:0
	uint16_t tone_flags;	// 0x60
} fd6818_job_status_t;

// Noise for the core's squelch (hal_radio_t status, larger = more noise): 0x65 bits 6:0 plus an offset. Without a
// signal the raw value reads 48-50 (measured on a radio, 145.5 MHz), inside the core's levels (open below 64, loosest,
// down to 40), so every level opened on noise. The offset puts the floor above the loosest level, as for the FD6818
// (bk48xx.h)
#define FD6818_JOB_NOISE_OFFSET	25u
static inline uint8_t fd6818_job_noise(uint8_t raw)
{
	return (uint8_t)((raw & 0x7Fu) + FD6818_JOB_NOISE_OFFSET);
}

void fd6818_job_status(fd6818_job_t *c, fd6818_job_status_t *st);
// The signal flag and RSSI alone (two reads), for a check between status polls
void fd6818_job_carrier(fd6818_job_t *c, bool *signal, uint16_t *rssi);
// The microphone's amplitude (0x64), with the chip transmitting or receiving and its microphone ADC on
uint16_t fd6818_job_voice(fd6818_job_t *c);

#endif
