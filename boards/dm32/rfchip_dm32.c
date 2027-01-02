// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The DM-32UV's RF chip layer (rfchip_dm32.h, docs/spec/hardware-dm32.md 8.4, 8.10)
#include "rfchip_dm32.h"
#include "rf/bk4819/bk4819_setup.h"
#include "rf/bk4829/bk4829_setup.h"
#include "hal_traits.h"

#define TBL_N(t)		(uint8_t)(sizeof(t) / sizeof((t)[0]))
#define RF_PROBE_HZ		145000000u	// in band on both sections
#define RF_LOCK_MS		20u		// the probe's wait for the lock bit after the tune
// Set-up B on this board, on top of the shared tables: 0x7D = 0xE92C (receive digital gain 9, the analog mic step
// set-up A's 0xE35E uses), RF chip GPIO 5 as function 1, and the 0x28 receive gate while the FM audio is wanted
#define FD_7D_B			0xE92Cu
#define FD_GPIO5_FN		1u

// Receive gain (0x13) and squelch calibration measured through a cable on the DM-32UV (hardware-dm32.md 8.4):
// full gain from 761 MHz, where the receiver's own noise rules. Squelch levels 1, 5 and 9 open below l1, l5 and l9
static const bk48xx_rx_band_t dm32_rx_band[] = {
	{ 0, 0x037E, { 52, 42, 28 }, { 65, 59, 52 } },
	{ 300, 0x037E, { 52, 44, 31 }, { 65, 59, 52 } },
	{ 761, 0x03FF, { 52, 42, 28 }, { 65, 59, 52 } },
};

#ifdef DM32_DMR_AF_LEVEL
_Static_assert(DM32_DMR_AF_LEVEL >= 0 && DM32_DMR_AF_LEVEL <= 15, "DM32_DMR_AF_LEVEL is 0x48 bits 3:0 (0-15)");
#endif

const bk48xx_setup_t dm32_bk4819_setup = {
	.chip = &bk4819_chip_direct,
	.rx_band = dm32_rx_band, .rx_band_n = TBL_N(dm32_rx_band),
#ifdef DM32_DMR_AF_LEVEL
	.dmr_vol = (uint16_t)(0xBBB0u | DM32_DMR_AF_LEVEL),
#endif
};

// P25 and NXDN receive on the DM-32UV's BK4829 section (hardware-dm32.md 8.10): lower AF level into the modem,
// full receive gain, higher squelch noise thresholds, AFC off, and 15 Hz TX DC filter
static const bk48xx_regval_t dm32_air[] = {
	{ BK48XX_REG_VOLUME, 0xB2F2 }, { BK48XX_REG_GAIN, 0x03FF }, { BK48XX_REG_SQ_NOISE, 0x3630 },
	{ BK48XX_REG_AFC, BK4829_AFC_OFF }, { BK48XX_REG_DC_FILTER, 0xB03Fu },
};
_Static_assert(sizeof(dm32_air) / sizeof(dm32_air[0]) <= BK48XX_AIR_WORDS, "more air words than bk48xx_t saves");

const bk48xx_setup_t dm32_bk4829_setup = {
	.chip = &bk4829_chip,
	.dmr_vol = 0xB2FFu,
	.bw_air = 0x3028u,
	.air = dm32_air, .air_n = TBL_N(dm32_air),
};

// Which RF section the radio has (hardware-dm32.md 8.10), by the chip's ID: the classic section's BK4819 (set-up A)
// or the newer one's BK4829 (set-up B), each listed in BOARD_RF_CHIPS. The set-up's synthesizer lock is checked too;
// no lock, or an ID not listed, blocks transmitting: on the wrong set-up the newer section transmitted 74 MHz off. A
// chip that doesn't answer the ID read falls back to the lock alone: set-up B locks both sections, so A goes first
uint8_t rfchip_detect(bk48xx_t *fd, rfbus_t *bus, const bk48xx_setup_t *setup_b, bk48xx_id_t *chip)
{
	const bk48xx_part_t parts[] = {
		{ RFOUNDRY_RF_BK4819 ? BK48XX_ID_BK4819 : 0u, &dm32_bk4819_setup },
		{ RFOUNDRY_RF_BK4829 ? BK48XX_ID_BK4829 : 0u, setup_b },
	};
	*chip = bk48xx_id_start(bus, NULL);
	uint8_t i = bk48xx_detect_id(fd, bus, chip->id, parts, 2, RF_PROBE_HZ, RF_LOCK_MS);
#if RFOUNDRY_RF_ID_BY_LOCK
	if (i == RFCHIP_NONE && bk48xx_id_answered(chip->id) && chip->id != parts[0].id && chip->id != parts[1].id) {
		const bk48xx_setup_t *const v[] = { &dm32_bk4819_setup, setup_b };
		i = bk48xx_detect(fd, bus, v, 2, RF_PROBE_HZ, RF_LOCK_MS);
	}
#endif
	bk48xx_set_state(fd, BK48XX_STATE_IDLE);
	if (i == RFCHIP_B) {
		bk48xx_set_rx_gain_mic(fd, FD_7D_B);
		bk48xx_gpio5_function(fd, FD_GPIO5_FN);
	}
	return i;
}

void rfchip_css_words(bk48xx_t *fd, bool rf_b, bool dcs)
{
	if (rf_b) {
		bk4829_setup_css_words(fd, dcs);
	}
}

void rfchip_rx_gate(bk48xx_t *fd, bool rf_b, bool open)
{
	if (rf_b) {
		bk4829_setup_rx_gate(fd, open);
	}
}

void rfchip_volume(bk48xx_t *fd, uint16_t word)
{
	bk48xx_set_volume(fd, word);
}

void rfchip_status(bk48xx_t *fd, uint16_t *r67, uint16_t *r65, uint16_t *r0c)
{
	bk48xx_status(fd, r67, r65, r0c);
}
