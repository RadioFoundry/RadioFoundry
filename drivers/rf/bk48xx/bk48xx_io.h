// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// BK48xx register map and shared low-level primitives (docs/spec/rf-bk48xx.md): shared by both the direct-conversion
// table engine (bk48xx.h) and the superhet BK4819 driver (rf/bk4819/bk4819.h). Pure register helpers and tiny bus
// state only — no mode tables, AM gain loop, or air-session buffers.
#ifndef BK48XX_IO_H
#define BK48XX_IO_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include "rf/rfbus/rfbus.h"

typedef rfbus_regval_t bk48xx_regval_t;

// Shared BK48xx register addresses
#define BK48XX_REG_CTCSS_FREQ	0x07
#define BK48XX_REG_DCS_CODE	0x08	// DCS word, low then high 12 bits (bit 15 marks the high half)
#define BK48XX_REG_CSS_STATUS	0x0C	// b10 CTCSS, b14 DCS normal, b15 DCS inverted detected; b9 synthesizer locked
#define BK48XX_CSS_PLL_LOCK	0x0200u
#define BK48XX_CSS_WEAK		0x0080u	// weak_rssi: the receive filter is at its weak-signal width (0x43 bits 11:9)
#define BK48XX_REG_GAIN		0x13	// receiver gain
#define BK48XX_REG_BAND_A	0x1A
#define BK48XX_REG_DEC_IN	0x24	// tone decoder input selects; 0 while transmitting FM, back at RX
#define BK48XX_REG_STATE	0x30
#define BK48XX_REG_POWER	0x37	// block enables
#define BK48XX_REG_FREQ_LO	0x38	// 10 Hz units, low 16 bits
#define BK48XX_REG_FREQ_HI	0x39
#define BK48XX_REG_BAND_B	0x40
#define BK48XX_REG_BANDWIDTH	0x43
#define BK48XX_REG_AF		0x47	// AF output select
#define BK48XX_REG_VOLUME	0x48
#define BK48XX_REG_AM_4A	0x4A
#define BK48XX_REG_SQ_NOISE	0x4F	// squelch noise thresholds: noise_sq_th_out 14:8, noise_sq_th_in 6:0
#define BK48XX_REG_TX_AUDIO	0x50	// TX audio: b15 mute, b9:0 the limit
#define BK48XX_REG_SUBAUDIO	0x51
#define BK48XX_REG_CSS_THRESH	0x52
#define BK48XX_REG_NOISE	0x65
#define BK48XX_REG_RSSI		0x67
#define BK48XX_REG_GLITCH	0x6A	// glitch count, low byte
#define BK48XX_REG_TONE1	0x71
#define BK48XX_REG_AFC		0x73
#define BK48XX_AFC_OFF		0x0010u	// 0x73 bit 4: AFC off
#define BK48XX_REG_DC_FILTER	0x7E	// AGC fix mode and index, DC filter bandwidths

// Common 0x30 state words
#define BK48XX_STATE_IDLE	0x0000u
#define BK48XX_STATE_RX		0xBFF1u
#define BK48XX_STATE_TX		0xC1FEu

typedef enum { BK48XX_TONE_NONE, BK48XX_TONE_CTCSS, BK48XX_TONE_DCS, BK48XX_TONE_DCS_INV } bk48xx_tone_t;

// Lean per-chip register bus state (12 bytes): bus, last frequency, cached 0x30 state, and this chip's idle word
typedef struct {
	rfbus_t *bus;
	uint32_t freq_10hz;
	uint16_t state;
	uint16_t idle;
} bk48xx_io_t;

static inline void bk48xx_io_attach(bk48xx_io_t *io, rfbus_t *bus, uint16_t idle)
{
	io->bus = bus;
	io->freq_10hz = 0;
	io->state = 0;
	io->idle = idle;
}

static inline void bk48xx_io_wr(bk48xx_io_t *io, uint8_t reg, uint16_t val)
{
	rfbus_write(io->bus, reg, val);
	if (reg == BK48XX_REG_STATE) {
		io->state = val;
	}
}

static inline uint16_t bk48xx_io_rd(const bk48xx_io_t *io, uint8_t reg)
{
	return rfbus_read(io->bus, reg);
}

// Frequency in 10 Hz units (rounded to nearest) written to 0x38 / 0x39; returns the 10 Hz word
uint32_t bk48xx_io_write_freq_bus(rfbus_t *bus, uint32_t hz);
// 9-bit DCS code written to 0x08 (low 12 bits, then high 12 marked by bit 15)
void bk48xx_io_dcs_bus(rfbus_t *bus, uint16_t code);

static inline void bk48xx_io_write_freq(bk48xx_io_t *io, uint32_t hz)
{
	io->freq_10hz = bk48xx_io_write_freq_bus(io->bus, hz);
}

static inline void bk48xx_io_set_freq(bk48xx_io_t *io, uint32_t hz)
{
	bk48xx_io_wr(io, BK48XX_REG_STATE, io->idle);
	bk48xx_io_write_freq(io, hz);
}

// Transition 0x30 via io->idle (never RX <-> TX directly); BK48XX_STATE_IDLE maps to io->idle
void bk48xx_io_set_state(bk48xx_io_t *io, uint16_t state);

// --- Pure helpers shared across BK48xx and FD6818 status reads ---

bool bk48xx_tone_found(uint16_t r0c, bk48xx_tone_t type);

static inline uint16_t bk48xx_rssi_raw(uint16_t r67) { return (uint16_t)((r67 & 0x1FFu) >> 1); }
static inline int16_t bk48xx_rssi_dbm(uint16_t r67) { return (int16_t)((int16_t)bk48xx_rssi_raw(r67) - 160); }

#define BK48XX_NOISE_OFFSET	25u
static inline uint8_t bk48xx_noise_plus(uint16_t r65, uint8_t offset)
{
	uint16_t n = (uint16_t)((r65 & 0xFFu) + offset);
	return n > 255u ? 255u : (uint8_t)n;
}
static inline uint8_t bk48xx_noise(uint16_t r65) { return bk48xx_noise_plus(r65, BK48XX_NOISE_OFFSET); }

bool bk48xx_sql_carrier(uint16_t r65, uint16_t r6a, uint16_t r67, bool wide);

static inline void bk48xx_read_status(rfbus_t *bus, uint16_t *r67, uint16_t *r65)
{
	*r67 = rfbus_read(bus, BK48XX_REG_RSSI);
	*r65 = rfbus_read(bus, BK48XX_REG_NOISE);
}

static inline uint16_t bk48xx_read_glitch(rfbus_t *bus) { return rfbus_read(bus, BK48XX_REG_GLITCH); }

#endif
