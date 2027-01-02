// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The noise reduction chip: its commands are still to be measured, so there is no driver and the chip stays asleep: no
// voice leaves the mic yet
#include "pins.h"
#include "hw.h"
#include "nr.h"

nr_stat_t nr_stat = {.asleep = true, .tx_mode = 0xFFu, .rx_mode = 0xFFu};

void nr_pins(void)
{
	mcu_pin_out(PIN_NR_SCL, false, false);
	mcu_pin_out(PIN_NR_SDA, false, false);
	mcu_pin_in(PIN_NR_PRESENT, MCU_PULL_DOWN);
}

void nr_detect(void)
{
}

void nr_levels(uint8_t tx, uint8_t rx)
{
	(void)tx;
	(void)rx;
}

void nr_poll(bool tx, bool rx)
{
	(void)tx;
	(void)rx;
}
