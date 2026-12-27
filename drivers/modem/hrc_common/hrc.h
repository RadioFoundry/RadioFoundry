// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// What the HR_C6000 and HR_C5000 DMR / FM baseband chips have in common: the configuration port, the register pages
// and the chip description the shared DMR slot engine (hrc6000_dmr.h) works through. Each chip's own set-up and FM
// modes are in its driver (drivers/modem/hrc6000, drivers/modem/hrc5000). Nothing here knows which chip it is: the
// differences are the fields and functions of hrc_chip_t, filled in by the chip's driver.
// The board supplies one function that runs a whole chip-select-framed transaction and makes it atomic with respect
// to the chip's interrupt handlers.
#ifndef HRC_H
#define HRC_H

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

typedef struct {
	// CS low, hdr_len header bytes, then len data bytes, CS high. tx NULL sends 0xFF; rx NULL discards what comes back
	bool (*transfer)(void *ctx, const uint8_t *hdr, uint8_t hdr_len, const uint8_t *tx, uint8_t *rx, uint16_t len);
	void (*delay_ms)(uint32_t ms);
	void (*delay_us)(uint32_t us);	// busy wait
	void *ctx;
	// Voice port (V_SPI, modem-hrc6000.md 1 and 1.1): one page 3 frame, write (buf sent) or read (buf filled).
	// Atomic like transfer, callable from the modem ISRs. NULL: page 3 over the config port (unverified on air)
	bool (*voice)(void *ctx, bool write, uint8_t *buf, uint8_t len);
} hrc_bus_t;

// Register pages. HRC_PAGE_SYS is the configuration page, which the chip's description maps to the page it really
// sits on (the HR_C6000: 4, the HR_C5000: 0)
enum { HRC_PAGE_AUX = 1, HRC_PAGE_DATA = 2, HRC_PAGE_VOCODER = 3, HRC_PAGE_SYS = 4 };

// The system interrupt mask (0x81) in DMR: post access, received data, PHY
#define HRC_INT_MASK_DMR	0x19u

typedef struct hrc hrc_t;

// What differs between the chips, as far as the shared code is concerned
typedef struct {
	uint8_t cfg_page;		// the page HRC_PAGE_SYS is on
	bool id_low_first;		// 4:0x14-0x16 take the DMR ID least significant byte first
	bool mcu_crc;			// CRC_MCU_Control: a burst's CRC can be sent as given (else the chip makes its own)
	bool sync_reg;			// the sync type register 0x5F exists
	bool mode_per_channel;		// 4:0x10 depends on the channel (repeater or not) and is rewritten when it changes
	// The receiver finds BS sync only with 4:0x10 ISRepeater set, and MS or direct mode sync only with it clear: on a
	// direct channel the engine hunts both while nothing is received (BS-framed direct senders, a simplex hotspot)
	bool bs_by_mode;
	// 0x41 bit 3 (CC_Match_Ctrl) deframes bursts of any color code: with the color code filter off the receiver
	// takes every call as it comes, no 0x1F rewrites or restarts to follow a new code (modem-hrc6000.md 5.4)
	bool cc_any_rx;
	// The physical layer mode gives no receive records: the air interface only transmits, unless the board's FM copy
	// receives (hrc6000_air_fit_tap; modem-hrc6000.md 10.7)
	bool air_tx_only;
	uint8_t (*dmr_mode)(bool repeater);		// 4:0x10 for DMR
	// Page 2 address of the receive tap's soft values for the burst just deframed (modem-hrc6000.md 5.8): the middle
	// 68 values, then the 196 info bits; 0: none known (no soft combining, dmr-modem.md 2.2.1)
	uint16_t soft_tap;
	// Bytes of a data / control burst's page 2 payload the MCU writes when the chip adds the CRC itself (kind is a
	// DMR_BURST_*); 0: the burst goes as given
	uint8_t (*crc_len)(uint8_t kind);
	// The low bits of reg 0x50 for voice burst index 0..5 (A..F): the embedded LC's LCSS where the MCU supplies it
	uint8_t (*voice_lcss)(uint8_t voice_index);
	// What the chip needs at the start and end of a DMR transmission, beyond the burst registers: access_reg is the
	// channel access policy byte. Either may be NULL
	void (*tx_begin)(hrc_t *dev, uint8_t access_reg);
	void (*tx_end)(hrc_t *dev);
	bool (*set_mic_gain)(hrc_t *dev, uint8_t gain);	// the DMR microphone gain, in the chip's own steps
	// Enter DMR from FM or from power-on: the chip's DMR set-up for layer 2 receive, with the DMR modulation pair
	bool (*dmr_enter)(hrc_t *dev, uint8_t mod2, uint8_t mod1, uint8_t mic_gain);
	// Received voice that the chip doesn't announce per burst (the HR_C5000): the engine starts the chip's decoder
	// when a call begins, reads the voice port at the timeslot ticks and stops the decoder when the call ends.
	// rx_voice_read reads the voice port, one burst's three AMBE+2 air frames (27 bytes), and nothing else (it may run
	// from an interrupt above the modem level); false if the read failed. Both NULL: voice comes with the per-burst
	// reports (the HR_C6000). At the tick, 4:0x52 bit 2 of such a chip is the TC of the last burst received, 1 = TS2
	// starting, and changes only in slots opened for receive: the repeater slot lock keeps both slots open
	bool (*rx_voice_read)(hrc_t *dev, uint8_t out[27]);
	void (*rx_decode)(hrc_t *dev, bool on);
	// Page 2 address of the last CACH short LC the chip assembled (36 bits, MSB first: 28 bits then the CRC-8); 0 =
	// not known for this chip, none reported
	uint8_t slc_rx_addr;
	// Page 2 addresses of the receive tap: each burst received, as the chip deframed it (fields not in air order:
	// a voice-layout burst is its 48-bit sync / EMB / RC field, then the voice bits), one area per slot; 0 = none.
	// tap_field: that field's byte offset in an area (after the CACH where the chip puts one first)
	uint8_t tap_addr[2];
	uint8_t tap_field;
} hrc_chip_t;

struct hrc {
	const hrc_bus_t *bus;
	const hrc_chip_t *chip;
	bool rx_iq_straight;	// HR_C6000: 4:0x01 bit 6 clear, receive I and Q not swapped (hrc6000_rx_iq_swap)
	uint8_t mic_in;		// HR_C6000: the 4:0xE0 input bits the microphone is wired to, 0 = LINEIN1 (hrc6000_mic_input)
};

// Bind a chip driver's description to a bus. Called by hrc6000_attach and hrc5000_attach, not by the boards. The shared
// code reads the description through hrc_chip(): in an image that is the build's constant, not the one bound here
void hrc_attach(hrc_t *dev, const hrc_bus_t *bus, const hrc_chip_t *chip);

// The chip's description. An image has one chip (RFOUNDRY_HRC_CHIP, from the driver in the board's BOARD_DIRS): its
// description is a constant there, and the link (LTO=1) leaves out nearly all of what only the other chip does. Host
// tests run both
#ifdef RFOUNDRY_HRC_CHIP
extern const hrc_chip_t RFOUNDRY_HRC_CHIP;
#endif
static inline const hrc_chip_t *hrc_chip(const hrc_t *dev)
{
#ifdef RFOUNDRY_HRC_CHIP
	(void)dev;
	return &RFOUNDRY_HRC_CHIP;
#else
	return dev->chip;
#endif
}

// The chip's voice is read at the ticks (rx_voice_read). A constant for the compiler too (Makefile): the link reads the
// description only after choosing the functions to keep, and most of the receive code is one chip's or the other's
static inline bool hrc_voice_at_ticks(const hrc_t *dev)
{
#ifdef RFOUNDRY_HRC_VOICE_AT_TICKS
	(void)dev;
	return RFOUNDRY_HRC_VOICE_AT_TICKS;
#else
	return dev->chip->rx_voice_read != NULL;
#endif
}

// --- Register access (the page is the caller's: HRC_PAGE_SYS is mapped to the chip's configuration page) ---
bool hrc_write(hrc_t *dev, uint8_t page, uint8_t reg, uint8_t val);
bool hrc_read(hrc_t *dev, uint8_t page, uint8_t reg, uint8_t *val);
bool hrc_write_burst(hrc_t *dev, uint8_t page, uint8_t reg, const uint8_t *data, uint16_t len);
bool hrc_read_burst(hrc_t *dev, uint8_t page, uint8_t reg, uint8_t *data, uint16_t len);
// 11-bit address write (page 1 tone table)
bool hrc_write_ext(hrc_t *dev, uint8_t page, uint16_t addr, uint8_t val);
// 11-bit address burst, read or write (the 1.2K RAMs: page 2 writes the TX RAM, reads the RX RAM)
bool hrc_ram(hrc_t *dev, uint8_t page, uint16_t addr, uint8_t *buf, uint16_t len, bool write);

// --- Shared operations ---

// The radio's own DMR ID (4:0x14-0x16), in the chip's byte order
bool hrc_set_dmr_id(hrc_t *dev, uint32_t id);
// Two-point modulation amplitudes from calibration (4:0x45 Mod2, 4:0x46 Mod1)
bool hrc_set_mod_gain(hrc_t *dev, uint8_t mod2, uint8_t mod1);
// The DMR microphone gain, through the chip's own register
bool hrc_set_mic_gain(hrc_t *dev, uint8_t gain);
// The codec's microphone input (4:0xE0 bit 6), the register's other bits kept: off while a TX tone or the sub-audio
// tail goes out, so nothing said reaches the air
bool hrc_mic(hrc_t *dev, bool on);
// The vocoder buffer flush (modem-hrc6000.md 3, step 5): 128 bytes of 0x7F to page 3
bool hrc_flush_vocoder(hrc_t *dev);
// The prompt tone FIFO (modem-hrc6000.md 8.1): 16-bit samples at 8 kHz to the codec's DAC, 64 deep, drained by the
// chip's own clock. In FM mode (4:0x10 bit 7) it reaches the line out where I2S PCM doesn't (8). Checked on the
// HR_C6000; the HR_C5000's is not known
#define HRC_PROMPT_CHUNK	32	// samples a write
#define HRC_PROMPT_DEPTH	64	// samples the FIFO holds
// On or off (4:0x06 bit 1)
bool hrc_prompt_on(hrc_t *dev, bool on);
// Room for HRC_PROMPT_CHUNK more samples (4:0x88 bit 0 clear). False when the read fails
bool hrc_prompt_room(hrc_t *dev);
// HRC_PROMPT_CHUNK samples, big endian, to page 3 address 0x00
bool hrc_prompt_write(hrc_t *dev, const int16_t *s);
// The MS-sourced data sync pattern for page 1 0x04 (ETSI TS 102 361-1; the chip sends the voice sync as its inverse)
extern const uint8_t hrc_ms_data_sync[6];

#endif
