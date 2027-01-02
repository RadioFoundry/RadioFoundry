// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// FD6818 register map and its access, shared by both sequence sets of the family: the superhet main and LO roles
// (fd6818.h) and the transceiver and LO jobs (fd6818_job.h). The family is the 0x6818 part and the 0x7813 part on
// the same map (docs/spec/rf-fd6818.md): the state at 0x03, a page select at 0x7F, not the BK48xx map.
#ifndef FD6818_IO_H
#define FD6818_IO_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include "rf/rfbus/rfbus.h"

#define FD6818_ID		0x6818u
#define FD6818_ID_7813		0x7813u

// Registers
#define FD6818_REG_RESET	0x00	// 0x8000 then 0: soft reset
#define FD6818_REG_REV		0x01
#define FD6818_REG_STATE	0x03	// block enables: one word sets the state
#define FD6818_REG_CAL		0x04	// bits 9:8 from 0 to 1: the ADC and offset calibration
#define FD6818_REG_CTCSS	0x07	// bit 13 the tone slot, 12:0 the tone word
#define FD6818_REG_DCS		0x08	// bit 15 the high 12 bits, 11:0 the code
#define FD6818_REG_STATUS	0x0C	// bit 1: squelch open; bit 9: synthesizer locked
#define FD6818_REG_BAND		0x1A
#define FD6818_REG_GPIO_OUT	0x25	// 15:8 output enables (low active), 7:0 levels
#define FD6818_REG_GPIO_SEL_LO	0x26	// GPIO 0-3 output select, a nibble each
#define FD6818_REG_GPIO_SEL_HI	0x27	// GPIO 4-7
#define FD6818_REG_PA		0x28	// 5:3 PA driver gain, 2:0 PA gain
#define FD6818_REG_VCO_2A	0x2A
#define FD6818_REG_FREQ_LO	0x38	// 10 Hz units, low 16 bits
#define FD6818_REG_FREQ_HI	0x39
#define FD6818_REG_BW_COMP	0x3A
#define FD6818_REG_VCO_3C	0x3C
#define FD6818_REG_VCO_3D	0x3D
#define FD6818_REG_DEV		0x40	// bit 12 deviation on, 11:8 coarse shift, 7:0 fine level
#define FD6818_REG_BW		0x43
#define FD6818_REG_AF		0x47	// bit 13 inverts, bits 11:8 the source
#define FD6818_REG_SUB		0x51	// sub-audio mode; 6:0 its TX level
#define FD6818_REG_SUB_DETECT	0x52	// tail and CTCSS detector thresholds
#define FD6818_REG_AUDIO_GAIN	0x53
#define FD6818_REG_TONE_FLAGS	0x60	// FD6818_*_HEARD
#define FD6818_REG_VOICE	0x64	// 9:0 voice amplitude
#define FD6818_REG_NOISE	0x65	// 7:0 noise
#define FD6818_REG_RSSI		0x67	// 8:0, half dB: dB = value / 2 - 160
#define FD6818_REG_TONE_CTRL	0x70	// 15 tone 1 on, 14:8 its gain; 7 tone 2 on, 6:0 its gain
#define FD6818_REG_TONE1	0x71
#define FD6818_REG_TONE2	0x72
#define FD6818_REG_AFC		0x73
#define FD6818_REG_RSSI_SQ	0x78	// 15:8 RSSI to open, 7:0 to close
#define FD6818_REG_DC		0x7E
#define FD6818_REG_PAGE		0x7F	// 1 = page 1

// 0x03 bits and states
#define FD6818_STATE_IDLE	0x0000u
#define FD6818_STATE_TX_DSP	0x0002u		// bit 1: the TX DSP, the tone generator's source
#define FD6818_STATE_CAL	0xBDF1u		// the receive link with the AF DAC off, for the calibration

#define FD6818_STATUS_LOCK	0x0200u		// 0x0C

// 0x60 tone flags
#define FD6818_CTCSS_HEARD	0x0001u
#define FD6818_DCS_HEARD	0x0400u		// normal polarity
#define FD6818_DCS_INV_HEARD	0x0800u

#define FD6818_DCS_RATE		0x0AD7u		// 0x07: 134.4 Hz, the DCS bit rate
#define FD6818_CTCSS_SLOT1	0x2000u		// 0x07 bit 13: the second tone slot

typedef enum { FD6818_TONE_NONE, FD6818_TONE_CTCSS, FD6818_TONE_DCS, FD6818_TONE_DCS_INV } fd6818_tone_t;

// The register bus with the page the driver selected last. page1_or is added to a page-1 register's address: 0x80
// where the bus maps page 1 above 0x7F, 0 where 7-bit addresses reach it through the page select alone
typedef struct {
	rfbus_t *bus;
	uint8_t page;
	uint8_t page1_or;
} fd6818_io_t;

static inline void fd6818_io_attach(fd6818_io_t *io, rfbus_t *bus)
{
	io->bus = bus;
	io->page = 0;
	io->page1_or = 0;
}

// One register on the page selected; a write of the page select records the page
void fd6818_io_wr(fd6818_io_t *io, uint8_t reg, uint16_t val);
uint16_t fd6818_io_rd(fd6818_io_t *io, uint8_t reg);
void fd6818_io_table(fd6818_io_t *io, const rfbus_regval_t *t, size_t n);

static inline void fd6818_io_page(fd6818_io_t *io, uint8_t page)
{
	fd6818_io_wr(io, FD6818_REG_PAGE, page);
}

static inline void fd6818_io_reset(fd6818_io_t *io)
{
	fd6818_io_wr(io, FD6818_REG_RESET, 0x8000);
	fd6818_io_wr(io, FD6818_REG_RESET, 0x0000);
}

// Bench access to one register on page pg (0 or 1): writes val when write, then returns the register as read back.
// The page selected last is restored. The caller holds the bus lock
uint16_t fd6818_io_reg(fd6818_io_t *io, uint8_t pg, uint8_t reg, uint16_t val, bool write);
// The ADC and offset calibration: the calibration state, 0x04 bits 9:8 from 0 (from) to 1 (to), wait_ms, then idle
void fd6818_io_cal(fd6818_io_t *io, uint16_t from, uint16_t to, uint32_t wait_ms);
// The GPIO output word: bits in mask take val's. shadow holds the word last written; an unchanged one isn't written.
// Page 0's register whatever page is selected (page 1 has an audio value at the address), and the page is restored
void fd6818_io_gpio(fd6818_io_t *io, uint16_t *shadow, uint16_t mask, uint16_t val);

// A frequency word in 10 Hz units to 0x38 / 0x39
static inline void fd6818_io_freq(fd6818_io_t *io, uint32_t word)
{
	fd6818_io_wr(io, FD6818_REG_FREQ_LO, (uint16_t)(word & 0xFFFFu));
	fd6818_io_wr(io, FD6818_REG_FREQ_HI, (uint16_t)(word >> 16));
}

// A 23-bit DCS word to 0x08: the low 12 bits, then the high 11 with bit 15
static inline void fd6818_io_dcs(fd6818_io_t *io, uint32_t word)
{
	fd6818_io_wr(io, FD6818_REG_DCS, (uint16_t)(word & 0xFFFu));
	fd6818_io_wr(io, FD6818_REG_DCS, (uint16_t)(0x8000u | ((word >> 12) & 0x7FFu)));
}

// The 0x7813 part's VCO sub-bands, 0 the highest: 0x3C, 0x3D, 0x1A, 0x2A, and the 0x40 the LO set of fd6818.h writes with them
#define FD6818_SUBBANDS		9u
typedef struct {
	uint16_t r3c, r3d, r1a, r2a, r40;
} fd6818_subband_t;
extern const fd6818_subband_t fd6818_subbands[FD6818_SUBBANDS];

#endif
