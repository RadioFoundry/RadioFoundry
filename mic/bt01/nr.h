// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// RadioFoundry BT01 mic test firmware: the mic's optional noise-reduction chip (nr.c)
#ifndef BT01_NR_H
#define BT01_NR_H

#include <stdint.h>
#include <stdbool.h>

void nr_pins(void);			// at boot: both bus lines low, the presence line pulled down
void nr_detect(void);			// once, after start-up: is the chip there (presence high twice, 5 ms apart)
void nr_levels(uint8_t tx, uint8_t rx);	// the radio's noise-reduction levels (item 09)
void nr_poll(bool tx, bool rx);		// every main loop pass: transmit/receive state to the chip, sleep when idle

typedef struct {
	bool present, asleep;
	uint8_t tx_mode, rx_mode;	// 0xFF: never set
	uint32_t writes, addr_acks, last_cmd;
} nr_stat_t;
extern nr_stat_t nr_stat;

#endif
