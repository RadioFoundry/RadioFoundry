// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// RadioFoundry BT01 mic firmware: the battery meter (batt.c)
#ifndef BATT_H
#define BATT_H
#include <stdint.h>
#include <stdbool.h>
void batt_poll(void);
bool batt_known(void);		// a reading was taken
uint16_t batt_cv(void);		// the battery in 0.01 V
uint8_t batt_pct(void);		// time left, 0-100 %; reads high while charging
bool batt_low(void);		// 10 % or less
uint8_t batt_curve(uint16_t raw);	// the percentage at a raw reading
#endif
