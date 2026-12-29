// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The DM-32UV's RF chip layer: every chip access radio_dm32.c makes outside the shared engine calls, in one place so
// the host tests trace it (boards/dm32/tests/dm32RfchipTest.c, docs/spec/hardware-dm32.md 8.10). Pure: chip driver
// calls only
#ifndef RFCHIP_DM32_H
#define RFCHIP_DM32_H

#include <stdint.h>
#include <stdbool.h>
#include "rf/bk48xx/bk48xx.h"
#include "rf/bk48xx/bk48xx_id.h"

#define RFCHIP_A	0u	// classic section: BK4819, set-up A
#define RFCHIP_B	1u	// newer section: BK4829, set-up B
#define RFCHIP_NONE	2u	// no set-up for the chip, or no lock: no transmitting

extern const bk48xx_setup_t dm32_bk4819_setup;
extern const bk48xx_setup_t dm32_bk4829_setup;

// The chip's ID and revision, the set-up by the ID (and its synthesizer lock), then idle and set-up B's board words.
// setup_b: the board's BK4829 set-up
uint8_t rfchip_detect(bk48xx_t *fd, rfbus_t *bus, const bk48xx_setup_t *setup_b, bk48xx_id_t *chip);
// Set-up B's two receive sub-audio words: DCS one pair, CTCSS and no tone the other. Nothing on set-up A
void rfchip_css_words(bk48xx_t *fd, bool rf_b, bool dcs);
// Set-up B's 0x28 receive gate. Nothing on set-up A
void rfchip_rx_gate(bk48xx_t *fd, bool rf_b, bool open);
// The FM AF output level (0x48)
void rfchip_volume(bk48xx_t *fd, uint16_t word);
// RSSI (0x67), noise (0x65) and sub-audio status (0x0C), in that order
void rfchip_status(bk48xx_t *fd, uint16_t *r67, uint16_t *r65, uint16_t *r0c);

#endif
