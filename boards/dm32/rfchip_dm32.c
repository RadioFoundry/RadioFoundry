// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The DM-32UV's RF chip layer (rfchip_dm32.h)
#include "rfchip_dm32.h"
#include "rf/bk4819/bk4819_setup.h"
#include "rf/bk4829/bk4829_setup.h"
#include "hal_traits.h"

#define RF_PROBE_HZ		145000000u	// in band on both sections
#define RF_LOCK_MS		20u		// the probe's wait for the lock bit after the tune
// Set-up B on this board, on top of the shared tables: 0x7D = 0xE92C (receive digital gain 9, the analog mic step
// set-up A's 0xE35E uses), RF chip GPIO 5 as function 1, and the 0x28 receive gate while the FM audio is wanted
#define FD_7D_B			0xE92Cu
#define FD_GPIO5_FN		1u

// Which RF section the radio has (hardware-dm32.md 8.10), by the chip's ID: the classic section's BK4819 (set-up A)
// or the newer one's BK4829 (set-up B), each listed in BOARD_RF_CHIPS. The set-up's synthesizer lock is checked too;
// no lock, or an ID not listed, blocks transmitting: on the wrong set-up the newer section transmitted 74 MHz off. A
// chip that doesn't answer the ID read falls back to the lock alone: set-up B locks both sections, so A goes first
uint8_t rfchip_detect(bk48xx_t *fd, rfbus_t *bus, const bk48xx_setup_t *setup_b, bk48xx_id_t *chip)
{
	const bk48xx_setup_t *const v[] = { &bk4819_setup_direct, setup_b };
	static const uint16_t ids[] = { RFOUNDRY_RF_BK4819 ? BK48XX_ID_BK4819 : 0u,
					RFOUNDRY_RF_BK4829 ? BK48XX_ID_BK4829 : 0u };
	*chip = bk48xx_id_start(bus);
	uint8_t i = bk48xx_detect_id(fd, bus, chip->id, ids, v, 2, RF_PROBE_HZ, RF_LOCK_MS);
#if RFOUNDRY_RF_ID_BY_LOCK
	if (i == RFCHIP_NONE && bk48xx_id_answered(chip->id) && chip->id != ids[0] && chip->id != ids[1]) {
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
