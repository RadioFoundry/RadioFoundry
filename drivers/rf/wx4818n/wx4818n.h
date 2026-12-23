// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// WX4818N-class VHF/UHF transceiver: chip driver, independent of the board.
//
// No data sheet was found; what a register means is inferred from its use. The chip sits on the same 3-wire bus as
// the QA4818N class (rf/qa4818) but takes the address as reg << 1 | read (rfbus_3w_attach_lsb), runs from one state
// register (0x56) and takes its frequency in Hz (0x69:0x68). Spec: docs/spec/rf-wx4818n.md.
//
// Like the QA4818N, a radio can use the chip as a transceiver (receives at an IF, transmits on the channel) or as a
// local oscillator for one. One wx4818n_t per chip. The values that differ between radios (the init tables, the
// 0x47 choice, the levels) come from the board; the sequences are the driver's.
#ifndef WX4818N_H
#define WX4818N_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include "rf/rfbus/rfbus.h"
#include "rf/superhet/superhet.h"

typedef enum { WX4818N_TONE_NONE, WX4818N_TONE_CTCSS, WX4818N_TONE_DCS, WX4818N_TONE_DCS_INV } wx4818n_tone_t;

typedef struct {
	rfbus_t *bus;
	bool lo;		// a local oscillator
	uint16_t gpio;		// shadow of the chip's outputs, one bit per 0x52 index
	uint16_t gpio_written;	// outputs written since attach: the others are written even when the shadow agrees
	uint16_t rssi_last;	// the last RSSI word read that was not 0 (wx4818n_status)
} wx4818n_t;

// Registers with a known use
#define WX4818N_REG_STATUS	0x0E	// bit 14 carrier; bit 0 CTCSS heard; bits 6 / 7 DCS heard (normal / inverted)
#define WX4818N_REG_NOISE	0x01	// bits 15:8 noise
#define WX4818N_REG_RSSI	0x02	// bits 9:0
#define WX4818N_REG_MIC		0x10	// analog microphone level
#define WX4818N_REG_TONE_FREQ	0x14	// tone generator (beep): Hz x 10.48576
#define WX4818N_REG_TX_MODE	0x2B	// 0x708D analog, 0xF08D digital
#define WX4818N_REG_SUB_CTRL	0x2C	// sub-audio detector mode
#define WX4818N_REG_SUB_MODE	0x2D	// sub-audio mode
#define WX4818N_REG_SUB_DATA	0x2E	// sub-audio data port: the top bits tag what the low bits are
#define WX4818N_REG_SUB_RESET	0x2F	// 0x0A0F idle; 0x8A0F then 0x0A0F restarts the detector
#define WX4818N_REG_ENABLE	0x30	// block enables; bits 6 and 5 the audio output (both clear: silent)
#define WX4818N_REG_DRIVE	0x31	// TX drive: level | 0x1000, 0 off
#define WX4818N_REG_SQ		0x49	// squelch threshold (also tagged init words)
#define WX4818N_REG_GPIO	0x52	// one output: index << 12 | 0x40 | level
#define WX4818N_REG_PROBE	0x57	// echoes the written value
#define WX4818N_REG_RUN		0x56
#define WX4818N_REG_OUT		0x5C	// output stage: 1 transmitting, 0 receiving or LO
#define WX4818N_REG_REV		0x51	// read once at init: a revision code the board may need (0x47, IF)
#define WX4818N_REG_FREQ_LO	0x68	// Hz, low 16 bits
#define WX4818N_REG_FREQ_HI	0x69	// Hz, high 16 bits

// 0x56 values
#define WX4818N_RUN_OFF		0u
#define WX4818N_RUN_RX		1u	// a transceiver receiving
#define WX4818N_RUN_TX		2u	// a transceiver transmitting
#define WX4818N_RUN_LO		6u	// a local oscillator running

#define WX4818N_VCO_SPLIT_HZ	390000000u	// the VCO range changes here (0x5E / 0x60)
#define WX4818N_RSSI_MASK	0x03FFu

// ---- Pure parts ----

// The frequency registers for hz: rounded to 10 Hz, then the 32-bit Hz word split high / low
void wx4818n_freq_regs(uint32_t hz, uint16_t *hi, uint16_t *lo);
// CTCSS word (0x2E) for a tone in Hz x 10: Hz x 20.97152 (2^21 / 100000), truncated
uint16_t wx4818n_ctcss_word(uint16_t hz_x10);
// The CTCSS detector's thresholds (0x2E, tag 0xE000) for a tone in Hz x 10, per tone of the standard set; a tone above
// the last gets the last's
uint16_t wx4818n_ctcss_detect(uint16_t hz_x10);
// The 0x2D mode word for a CTCSS word w (low tones and high tones differ)
uint16_t wx4818n_ctcss_mode(uint16_t w);
// The tone generator's word (0x14) for hz: Hz x 0x28F5 / 1000, truncated
uint16_t wx4818n_tone_word(uint16_t hz);
// The 0x52 word that sets output idx to on
uint16_t wx4818n_gpio_word(uint8_t idx, bool on);

// The LOs' plan splits at 300 MHz (superhet_rx_plan, with the IF's spur band)
#define WX4818N_PLAN_SPLIT_HZ	300000000u

// ---- Probe and init ----

// Whether a WX4818N-class chip answers on bus (an rfbus_3w_attach_lsb bus): 0x50 = 1, 0x58 = 0xF1F0, then up to tries
// times 0x57 = 0xA888, 1 ms, read 0x57 back, 1 ms. Writes nothing a QA4818N-class chip has been seen to need
bool wx4818n_probe(rfbus_t *bus, unsigned tries);

void wx4818n_attach(wx4818n_t *c, rfbus_t *bus, bool lo);

// The board's init for one chip: 0x50 = 1 and 0x58 = 0xF1F0 (the driver's), then pre, then (r47_rev3 or r47_other not
// 0) 0x51 is read and 0x47 written with r47_rev3 when it reads 3, else r47_other; then post. The tables hold the
// calibration values, which differ between radios; post usually ends 0x56 = 0
typedef struct {
	const rfbus_regval_t *pre;
	size_t n_pre;
	uint16_t r47_rev3, r47_other;
	const rfbus_regval_t *post;
	size_t n_post;
} wx4818n_init_t;

// Returns what 0x51 read, or 0xFFFF when the table needs no 0x47 choice
uint16_t wx4818n_init(wx4818n_t *c, const wx4818n_init_t *t);

// ---- Register sequences ----

void wx4818n_run(wx4818n_t *c, uint16_t state);		// 0x56
// 0x56 = 0, then state: a retune or a mode change takes effect
void wx4818n_restart(wx4818n_t *c, uint16_t state);
// The VCO range for an LO or a transmitter on hz (0x5E, 0x60)
void wx4818n_vco(wx4818n_t *c, uint32_t hz);
// The frequency: 0x69 then 0x68 (an LO and a transmitter set the VCO range first, wx4818n_tune_lo)
void wx4818n_tune(wx4818n_t *c, uint32_t hz);
// An LO or transmitter: VCO range then frequency
void wx4818n_tune_lo(wx4818n_t *c, uint32_t hz);
// A local oscillator on: 0x5C = 0, 0x56 = 0 then 6
void wx4818n_lo_on(wx4818n_t *c);
// The receive (tx false) or transmit path, analog or digital
void wx4818n_path(wx4818n_t *c, bool tx, bool digital);
// The audio output on or off (0x30 bits 6 and 5; bit 6 alone leaves a faint hiss), the receiver running either way
void wx4818n_audio_out(wx4818n_t *c, bool on);
// The block enables (0x30) as w, the audio output bits kept as they are
void wx4818n_enables(wx4818n_t *c, uint16_t w);
// The audio mode words: 0x2A (analog 0x1081, digital 0x108C) and the 0x19 mode bits
void wx4818n_mode(wx4818n_t *c, bool digital);
// Squelch threshold (0x49)
void wx4818n_squelch(wx4818n_t *c, uint16_t code);
// Receive sub-audio: value is Hz x 10 (CTCSS) or the code (DCS). NONE writes nothing: the board ignores the tone flags
void wx4818n_rx_tone(wx4818n_t *c, wx4818n_tone_t type, uint16_t value);
// A transceiver's receiver on at its IF: the RX VCO range (0x58, 0x5F, 0x60), output stage, 0x56 = 0 then 1
void wx4818n_rx_on(wx4818n_t *c);
// A receiver tuned to the channel itself (no IF, wx4818n_tune(hz) first): the receive range for hz (0x58, 0x5F by
// the VCO split, 0x60), then 0x56 = 1. The output stage (0x5C) is the board's: such a board writes its own value
void wx4818n_rx_on_direct(wx4818n_t *c, uint32_t hz);
// Transmit sub-audio with its calibrated level (0x2E tag 0xC000); NONE sends the tone off. DCS inverts by the mode
// word: the code is never complemented
void wx4818n_tx_tone(wx4818n_t *c, wx4818n_tone_t type, uint16_t value, uint16_t level);
// The output stage (0x5C): transmitting, or receiving / an LO
void wx4818n_out(wx4818n_t *c, bool tx);
// Key the transmitter on hz, after wx4818n_tune(hz), the path, the output stage and the tone: VCO range, 0x2B, 0x56 =
// 2. The relock: a frequency near one of the VCO's weak points runs a short 0x60 sequence after the key-up
void wx4818n_tx_on(wx4818n_t *c, uint32_t hz, bool digital);
// TX drive (0x31, drive 0 turns it off) and the sub-audio level (0x2E tag 0xC000): the same calibrated drive and tone
// levels as the QA4818N class's 0x40 and 0x51 take
void wx4818n_tx_drive(wx4818n_t *c, uint16_t drive, uint16_t level);
// The sub-audio level for a channel: bits 9:7 are an octave, bits 6:0 a mantissa, so a 25 kHz channel's level is one
// octave up (twice the deviation, as on other radios); the top octave stops at its maximum
uint16_t wx4818n_sub_level(uint16_t level, bool wide);
// The factory's transmit words for a channel (WX4818N_CAL_*): the drive for hz's band and the tone's level, one
// octave up on a 25 kHz channel. Every board keying the chip from those words picks them here
void wx4818n_tx_words(const uint16_t cal[], uint32_t hz, bool dcs, bool wide, uint16_t *drive, uint16_t *level);
// The analog microphone level (0x10 = 0xA380 | word) and the transmit audio words (0x11 = 0, 0x18 = 0x0068); digital
// transmit has fixed values
void wx4818n_mic(wx4818n_t *c, bool digital, uint16_t word);
// The line's input words: gain at its linear top (0x10), the line input (0x11), 0x18 bit 13 around the voice filters
#define WX4818N_R10_LINE	0xA0A3u
#define WX4818N_R11_LINE	0x000Au
#define WX4818N_R18_LINE	0x2068u

// What a board's line input changes besides 0x10, 0x11 and 0x18 (zero: nothing)
typedef struct {
	uint16_t mic_word;	// 0x10 when the line goes off; 0 keeps the line word (its gain settles over hundreds of ms)
	bool digital_bit;	// 0x19 bit 2 with the line, the analog word without it
	uint16_t r30_line;	// 0x30 with the line and without it; 0 leaves 0x30 alone
	uint16_t r30_mic;
} wx4818n_line_t;

// The audio input pin into the modulator instead of the microphone, in FM transmit: the line words, then the board's
// extras. Off: 0x11 and 0x18 back to the analog microphone's (wx4818n_mic)
void wx4818n_line_in(wx4818n_t *c, bool on, const wx4818n_line_t *l);
// Compander (0x1A, 0x1B), receive or transmit
void wx4818n_compander(wx4818n_t *c, bool on, bool tx);
// A beep from the tone generator at hz, in receive; hz 0 stops it and puts back the receive audio words of a digital
// or analog channel (0x2A, 0x19, 0x18), which the beep changed
void wx4818n_beep(wx4818n_t *c, uint16_t hz, bool digital);
// The sub-audio detector restarted (after its tone was lost)
void wx4818n_tone_reset(wx4818n_t *c);
// Output idx (0..15) on or off; written when it changes (each output's first write always)
void wx4818n_gpio(wx4818n_t *c, uint8_t idx, bool on);
// Several outputs at once: the bits of mask take val's, idx = bit number
void wx4818n_gpio_mask(wx4818n_t *c, uint16_t mask, uint16_t val);

// ---- Jobs: a role's whole set-up in one call ----
// The channel's receive and transmit bandwidth word (0x48). With the wide FM word a digital channel's receiver lets the
// next channel through
#define WX4818N_R48_NARROW	0x082Eu	// 12.5 kHz FM
#define WX4818N_R48_WIDE	0x9826u	// 25 kHz FM
#define WX4818N_R48_DIGITAL	0x09EEu
// What differs between radios in them: the band table written before each path (0x53 steps), the channel's 0x48 by
// bandwidth (then 0x49 = 0x704F, 0x43 = 0x1A40) and the analog microphone's level word (0x10)
typedef struct {
	const rfbus_regval_t *band;
	size_t n_band;
	uint16_t r48_narrow, r48_wide, r48_digital;
	uint16_t mic_word;
	// The factory's own transmit words (the chip's calibration block): drive above 300 MHz, below 200 MHz, 200 to 300
	// MHz, the CTCSS (and no-tone) level, the DCS level, then a flag, nonzero when the block was read and valid. They
	// are 16-bit: the QA4818N's calibration bytes are too small for this chip (a tone that never decoded at them).
	// NULL, or a zero flag: t->drive and the tone's calibrated byte
	const uint16_t *tx_cal;
} wx4818n_board_t;
#define WX4818N_CAL_DRIVE_UHF	0u	// above 300 MHz
#define WX4818N_CAL_DRIVE_VHF	1u	// below 200 MHz
#define WX4818N_CAL_DRIVE_220	2u	// 200 to 300 MHz
#define WX4818N_CAL_CTCSS	3u	// and no tone
#define WX4818N_CAL_DCS		4u
#define WX4818N_CAL_VALID	5u
#define WX4818N_CAL_WORDS	6u
// DMR's demodulator polarity (0x29); analog takes the normal one
#define WX4818N_POL_NORMAL	0x1090u
#define WX4818N_POL_INVERTED	0x10B0u		// the IF spectrum reversed (the LO above the signal)
// The channel's words alone: 0x48 by bandwidth (b's), 0x49 = 0x704F, 0x43 = 0x1A40
void wx4818n_chan(wx4818n_t *c, const wx4818n_board_t *b, bool digital, bool wide);
// A transceiver receiving at its IF: off, IF, band, path, mode, channel words, squelch (the gain code), sub-audio,
// compander off, polarity, receiver on
void wx4818n_rx_run(wx4818n_t *c, const wx4818n_board_t *b, const superhet_rx_t *r);
// A local oscillator running at hz
void wx4818n_lo_run(wx4818n_t *c, uint32_t hz);
// The FM drive and sub-audio level wx4818n_tx_run writes for t: the factory's words when b has them, else t's
void wx4818n_tx_levels(const wx4818n_board_t *b, const superhet_tx_t *t, uint16_t *drive, uint16_t *level);
// A transceiver keyed on t->synth_hz: band, path, mode, channel words, output stage, microphone, sub-audio, the drive
// (FM: t->drive with the tone's calibrated level; DMR: 0, the baseband modulates, as the QA4818N class takes it)
void wx4818n_tx_run(wx4818n_t *c, const wx4818n_board_t *b, const superhet_tx_t *t);

typedef struct {
	bool carrier;		// 0x0E bit 14
	uint16_t flags;		// 0x0E
	uint8_t noise;		// 0x01 bits 15:8
	uint16_t rssi;		// 0x02 bits 9:0
} wx4818n_status_t;

#define WX4818N_CARRIER		0x4000u
#define WX4818N_CTCSS_HEARD	0x0001u
#define WX4818N_DCS_HEARD	0x0040u
#define WX4818N_DCS_INV_HEARD	0x0080u

void wx4818n_status(wx4818n_t *c, wx4818n_status_t *st);
// The RSSI word (0x02) in dBm: quarter-dB steps, 652 at 0 dBm (-163 dBm at 0)
int16_t wx4818n_rssi_dbm(uint16_t rssi);
// A DMR signal for the baseband's sync search (modem-sct.md 3): the carrier flag follows the analog squelch, so a
// digital signal shows as the noise reading falling
bool wx4818n_dmr_carrier(const wx4818n_status_t *st);
bool wx4818n_tone_heard(wx4818n_tone_t type, uint16_t flags);

// The noise reading (0x01 bits 15:8) on the core's squelch scale (radio_squelch.h). The squelch decides on the noise
// reading alone (how far a signal quiets the receiver), never on the RSSI. The raw reading falls from 72-85 with no
// signal to 0 within 30-35 dB of signal, unevenly: a curve per band straightens it into steps of equal quieting, so
// the nine levels sit evenly apart. A point's position is the carrier level, in tenths of a dB, that gave its reading
// on the radio measured; only the spacing matters, and another radio's levels open at its own signal levels.
// WX4818N_SQL_L1_POS .. WX4818N_SQL_L9_POS span levels 1 to 9 on that axis. Points by falling raw
typedef struct {
	uint8_t raw;
	int16_t pos;		// the curve's position: the measured carrier level, tenths of a dB
} wx4818n_noise_pt_t;

#define WX4818N_SQL_L1_POS	(-1330)		// just over the floor: the reading first moves near -1400 (VHF), -1360 (UHF)
#define WX4818N_SQL_L9_POS	(-1170)

extern const wx4818n_noise_pt_t wx4818n_noise_vhf[];
extern const wx4818n_noise_pt_t wx4818n_noise_uhf[];
extern const size_t wx4818n_noise_vhf_n, wx4818n_noise_uhf_n;

// raw on the curve c (n points), as the core's noise reading: under 64 from level 1's position, under 40 from level 9's
uint8_t wx4818n_noise_level(const wx4818n_noise_pt_t *c, size_t n, uint8_t raw);
// The driver's curve for rx_hz (VHF below 300 MHz, UHF above)
uint8_t wx4818n_noise_db(uint32_t rx_hz, uint8_t raw);
// Bench access to one register: writes val when write, then returns the register as read back
uint16_t wx4818n_reg(wx4818n_t *c, uint8_t reg, uint16_t val, bool write);

#endif
