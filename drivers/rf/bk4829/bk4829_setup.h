// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The BK4829's chip descriptor and default set-up for the register map engine (rf/bk48xx/bk48xx.h,
// docs/spec/rf-bk4829.md): chip defaults only; boards define their own bk48xx_setup_t pointing to bk4829_chip and
// overriding only the radio-specific tuning they need.
#ifndef BK4829_SETUP_H
#define BK4829_SETUP_H

#include "rf/bk48xx/bk48xx.h"

#define BK4829_ID	0x4829u	// register 0x00

extern const bk48xx_chip_t bk4829_chip;
extern const bk48xx_setup_t bk4829_setup;

// 0x73 AFC words for this chip's power-on configuration (bit 4 disables AFC)
#define BK4829_AFC_ON	0x6681u
#define BK4829_AFC_OFF	(BK4829_AFC_ON | BK48XX_AFC_OFF)

// HR_C7000 RF_MODE bit 15 (receive IQ invert) with this chip's DMR output: clear
#define BK4829_SETUP_HRC7000_RX_INVERT	false

// FM transmit steps the tables don't hold, for a set-up on the engine. Sub-audio on transmit: CTCSS through the
// engine's 0x07 / 0x51 words, DCS through 0x51 bit 15, which sends the receive code too. True when it sends DCS,
// the only case with a turn-off tail
bool bk4829_setup_tx_tone(bk48xx_t *dev, bk48xx_tone_t tone, uint16_t value);
// The DCS turn-off tail, 134.4 Hz, on or off
void bk4829_setup_tx_tail(bk48xx_t *dev, bool on);
// During TX: the tone generator at hz and gain (0 = driver default) in place of the microphone (hz 0: microphone again)
void bk4829_setup_tone(bk48xx_t *dev, uint16_t hz, uint8_t gain);
// During TX: two tones (DTMF) in place of the microphone
void bk4829_setup_tones(bk48xx_t *dev, uint16_t f1, uint16_t f2);
// A tone or DTMF pair ends: generator off and 0x40 back to the chip's band word, which the tone deviation replaced
void bk4829_setup_tone_end(bk48xx_t *dev);
// The tone generator's output off and on again, the tone kept (a keyed CW tone)
void bk4829_setup_tone_key(bk48xx_t *dev, uint16_t hz, uint8_t gain, bool down);
// The receive sub-audio words 0x2E and 0x2F: one pair for DCS, the other for CTCSS and no tone
void bk4829_setup_css_words(bk48xx_t *dev, bool dcs);
// 0x28 bit 8, the receive audio gate: 0x0B40 open, 0x0A40 closed
void bk4829_setup_rx_gate(bk48xx_t *dev, bool open);

#endif
