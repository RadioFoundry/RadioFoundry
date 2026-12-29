// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// FM transmit steps for a BK4829 set-up on the bk48xx.h engine that its tables don't hold (bk4829_setup.h)
#include <stddef.h>
#include "bk4829_setup.h"
#include "rf/subaudio/subaudio.h"

#define TAIL_X10	1344u	// the DCS turn-off tone, 134.4 Hz

#define REG_STATE	0x30u
#define REG_DEVIATION	0x40u
#define REG_TONE	0x70u	// bit 15 tone 1 on, 14:8 its gain; bit 7 tone 2 on, 6:0 its gain
#define REG_TONE1_FREQ	0x71u	// tone 2 at 0x72
#define STATE_TX_MIC	0xC1FEu
#define STATE_TX_TONE	0xC3FAu	// the tone generator in place of the microphone
#define DEV_TX		0x050Au
#define DEV_TONE	0x043Cu
#define DEV_KEEP	0xF000u
#define TONE_GAIN	0x17u
#define DTMF_GAIN	0x45u

bool bk4829_setup_tx_tone(bk48xx_t *dev, bk48xx_tone_t tone, uint16_t value)
{
	if (tone == BK48XX_TONE_DCS || tone == BK48XX_TONE_DCS_INV) {
		bk48xx_set_rx_tone(dev, tone, value);
		return true;
	}
	bk48xx_set_tx_ctcss(dev, tone == BK48XX_TONE_CTCSS ? value : 0u);
	return false;
}

void bk4829_setup_tx_tail(bk48xx_t *dev, bool on)
{
	bk48xx_set_tx_ctcss(dev, on ? TAIL_X10 : 0u);
}

// Straight to the bus: the engine's cached 0x30 stays the TX state it set
static void deviation(bk48xx_t *dev, uint16_t d)
{
	uint16_t v = rfbus_read(dev->bus, REG_DEVIATION);
	rfbus_write(dev->bus, REG_DEVIATION, (uint16_t)((v & DEV_KEEP) | d));
}

static void tones(bk48xx_t *dev, uint16_t f1, uint8_t g1, uint16_t f2, uint8_t g2)
{
	rfbus_write(dev->bus, REG_TONE1_FREQ, subaudio_tone_word(f1, true));
	rfbus_write(dev->bus, (uint8_t)(REG_TONE1_FREQ + 1u), subaudio_tone_word(f2, true));
	rfbus_write(dev->bus, REG_TONE, (uint16_t)((f1 != 0u ? 0x8000u : 0u) | (uint16_t)(g1 & 0x7Fu) << 8 |
						   (f2 != 0u ? 0x80u : 0u) | (g2 & 0x7Fu)));
}

void bk4829_setup_tone(bk48xx_t *dev, uint16_t hz, uint8_t gain)
{
	if (hz == 0) {
		rfbus_write(dev->bus, REG_TONE, 0);
		deviation(dev, DEV_TX);
		rfbus_write(dev->bus, REG_STATE, STATE_TX_MIC);
		return;
	}
	deviation(dev, DEV_TONE);
	tones(dev, hz, gain != 0u ? gain : TONE_GAIN, 0, 0);
	rfbus_write(dev->bus, REG_STATE, STATE_TX_TONE);
}

void bk4829_setup_tones(bk48xx_t *dev, uint16_t f1, uint16_t f2)
{
	deviation(dev, DEV_TONE);
	tones(dev, f1, DTMF_GAIN, f2, DTMF_GAIN);
	rfbus_write(dev->bus, REG_STATE, STATE_TX_TONE);
}

void bk4829_setup_tone_end(bk48xx_t *dev)
{
	bk4829_setup_tone(dev, 0, 0);
	const bk48xx_chip_t *c = dev->setup->chip;
	uint16_t r1a, r40;
	if (c->band_words != NULL && c->band_words(dev->freq_10hz, &r1a, &r40)) {
		bk48xx_write(dev, BK48XX_REG_BAND_B, r40);
	}
}

void bk4829_setup_tone_key(bk48xx_t *dev, uint16_t hz, uint8_t gain, bool down)
{
	if (down) {
		bk4829_setup_tone(dev, hz, gain);
	} else {
		rfbus_write(dev->bus, REG_TONE, 0x0000);
	}
}

void bk4829_setup_css_words(bk48xx_t *dev, bool dcs)
{
	bk48xx_write(dev, 0x2E, dcs ? 0x9608u : 0x8608u);
	bk48xx_write(dev, 0x2F, dcs ? 0x9890u : 0x1890u);
}

void bk4829_setup_rx_gate(bk48xx_t *dev, bool open)
{
	bk48xx_write(dev, 0x28, open ? 0x0B40u : 0x0A40u);
}
