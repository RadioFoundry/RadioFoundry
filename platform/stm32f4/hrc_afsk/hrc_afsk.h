// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// APRS AFSK through the HR_C6000's modulator offset (hal_afsk.h, docs/spec/aprs.md 5.2) on the STM32F4 radios: the MCU
// synthesizes the tones and writes them as 0x04 (the MOD1 offset, which moves an FM carrier linearly: modem-hrc6000.md
// 8.1) at eight samples a symbol, from the TIM6 interrupt. Phase continuous at every symbol, the space tone above the
// mark by the 6 dB an octave of FM pre-emphasis, as a radio's microphone path would send them. A board adds
// platform/stm32f4/hrc_afsk to BOARD_DIRS to use it (TIM6 is then this module's), calls stm32_hrc_afsk_init and points
// board.afsk at stm32_hrc_afsk.
#ifndef STM32_HRC_AFSK_H
#define STM32_HRC_AFSK_H

#include <stdint.h>
#include <stdbool.h>
#include "config.h"
#include "hal_afsk.h"
#include "modem/hrc_common/hrc.h"

typedef struct {
	// Task, FM transmit keyed: the microphone off the air for the packet (the modulator keeps running); false when
	// the board can't now (not keyed in FM)
	bool (*begin)(void);
	// Task: the microphone back
	void (*end)(void);
	// 0x04 steps of the space tone's peak at the nominal level (hal_afsk.h level 50)
	uint8_t nominal_steps;
} stm32_hrc_afsk_board_t;

#if CONFIG_APRS_AFSK
void stm32_hrc_afsk_init(hrc_t *dev, const stm32_hrc_afsk_board_t *b);
extern const hal_afsk_t stm32_hrc_afsk;	// transmit only
// The transmit operations, for a board that puts its own receive path beside them in one hal_afsk_t
bool stm32_hrc_afsk_tx_start(const uint8_t *tones, uint16_t nbits, uint16_t baud, uint16_t mark_hz, uint16_t space_hz,
			     uint8_t level);
bool stm32_hrc_afsk_tx_busy(void);
void stm32_hrc_afsk_tx_stop(void);
// Since start: samples written, writes the bus refused, the longest interrupt in µs (a board's bring-up view)
void stm32_hrc_afsk_stats(uint32_t *samples, uint32_t *failed, uint32_t *max_us);
// Bench: the lower tone's amplitude in % of the higher one's (0: the pre-emphasis ratio, the default), set when set;
// returns the one in force
uint8_t stm32_hrc_afsk_twist(uint8_t pct, bool set);
#endif

#endif
